#include "app/media/LiveSource.hpp"

#include "app/media/Log.hpp"
#include "app/util/Guard.hpp"
#include "core/http/Client.hpp"
#include "core/innertube/ClientProfile.hpp"

#include <android/log.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <string_view>

namespace sloptube::app::media {
namespace {

using namespace std::chrono_literals;

constexpr std::string_view kSequenceParameter = "&sq=";
// Every segment carries an emsg box whose text names its sequence number.
constexpr std::string_view kSequenceField = "Sequence-Number: ";
constexpr std::size_t kSequenceSearchBytes = 4096;
constexpr std::ptrdiff_t kReadAheadSegments = 6;
constexpr std::ptrdiff_t kBriefReadAheadSegments = 1;
constexpr int kFetchWorkers = 2;
// A segment past the edge is held by the server until it exists, then sent; one asked for too
// early is answered with no content. A stream that keeps failing has ended.
constexpr auto kRetryDelay = 2s;

std::int64_t sequenceOf(std::string_view segment) {
    const std::string_view head = segment.substr(0, kSequenceSearchBytes);
    const auto at = head.find(kSequenceField);
    if (at == std::string_view::npos) {
        return -1;
    }
    const std::string_view digits = head.substr(at + kSequenceField.size());
    std::int64_t value = -1;
    std::from_chars(digits.data(), digits.data() + digits.size(), value);
    return value;
}

void addClientHeaders(http::Request& req, std::string_view url) {
    if (url.find("c=VISIONOS") != std::string_view::npos) {
        req.headers.push_back(
            "User-Agent: " + innertube::userAgent(innertube::ClientKind::VisionOs));
    } else if (url.find("c=ANDROID_VR") != std::string_view::npos) {
        req.headers.push_back(
            "User-Agent: " + innertube::userAgent(innertube::ClientKind::AndroidVr));
    } else if (url.find("c=IOS") != std::string_view::npos) {
        req.headers.push_back(
            "User-Agent: " + innertube::userAgent(innertube::ClientKind::Ios));
    } else if (url.find("c=TVHTML5") != std::string_view::npos ||
               url.find("c=TV_TIZEN") != std::string_view::npos) {
        req.headers.push_back(
            "User-Agent: Mozilla/5.0 (SMART-TV; Linux; Tizen 2.4.0) AppleWebKit/538.1 (KHTML, like Gecko) Version/2.4.0 TV Safari/538.1");
        req.headers.push_back("Origin: https://www.youtube.com");
        req.headers.push_back("Referer: https://www.youtube.com/");
    } else if (url.find("c=MWEB") != std::string_view::npos) {
        req.headers.push_back(
            "User-Agent: " + innertube::userAgent(innertube::ClientKind::Mweb));
        req.headers.push_back("Origin: https://m.youtube.com");
        req.headers.push_back("Referer: https://m.youtube.com/");
    } else if (url.find("c=WEB") != std::string_view::npos) {
        req.headers.push_back("Origin: https://www.youtube.com");
        req.headers.push_back("Referer: https://www.youtube.com/");
    }
}

std::string queryParam(std::string_view url, std::string_view key) {
    const auto pos = url.find(key);
    if (pos == std::string_view::npos) {
        return "none";
    }
    const auto start = pos + key.size();
    const auto end = url.find('&', start);
    return std::string(url.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
}

} // namespace

LiveSource::LiveSource(const http::Client& http, std::string url, std::int64_t first, int maxMisses,
                       UrlRefresher refresher)
    : m_http(http)
    , m_url(std::move(url))
    , m_initial(first)
    , m_maxMisses(maxMisses)
    , m_refresher(std::move(refresher))
    , m_urlUpdatedAt(std::chrono::steady_clock::now()) {
    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "live: init c=%s pot=%s n=%s first=%lld",
                        queryParam(m_url, "&c=").c_str(),
                        m_url.find("&pot=") != std::string::npos ? "Y" : "N",
                        m_url.find("&n=") != std::string::npos ? "Y" : "N",
                        static_cast<long long>(m_initial));
    if (m_initial >= 0) {
        m_nextConsume = m_initial;
        m_nextFetch = m_initial;
        m_initialized = true;
    }
    m_fetchers.reserve(kFetchWorkers);
    for (int i = 0; i < kFetchWorkers; ++i) {
        m_fetchers.emplace_back([this, i] {
            if (!guarded("live source", [this, i] { fetchLoop(i); })) {
                {
                    const std::scoped_lock lock(m_mutex);
                    m_ended = true;
                }
                m_changed.notify_all();
            }
        });
    }
}

LiveSource::~LiveSource() {
    cancel();
    for (auto& t : m_fetchers) {
        if (t.joinable()) {
            t.join();
        }
    }
}

void LiveSource::cancel() {
    {
        const std::scoped_lock lock(m_mutex); // Pairs with waiters so the wake-up is not lost.
        m_cancelled = true;
    }
    m_changed.notify_all();
}

void LiveSource::setBriefReadAhead(bool brief) {
    {
        const std::scoped_lock lock(m_mutex);
        m_brief = brief;
    }
    m_changed.notify_all();
}

std::optional<Segment> LiveSource::take(bool wait) {
    std::unique_lock lock(m_mutex);
    if (wait) {
        m_changed.wait(lock, [&] {
            return m_cancelled || m_ended ||
                   (m_initialized && m_ready.contains(m_nextConsume));
        });
    }
    if (m_cancelled || !m_initialized) {
        return std::nullopt;
    }
    const auto it = m_ready.find(m_nextConsume);
    if (it == m_ready.end()) {
        return std::nullopt;
    }
    Segment segment{.sequence = it->first, .data = std::move(it->second)};
    m_ready.erase(it);
    ++m_nextConsume;
    lock.unlock();
    m_changed.notify_all(); // Room for the fetchers.
    return segment;
}

bool LiveSource::ended() const {
    const std::scoped_lock lock(m_mutex);
    return m_ended && (!m_initialized || !m_ready.contains(m_nextConsume));
}

std::string LiveSource::urlCopy() const {
    const std::scoped_lock lock(m_mutex);
    return m_url;
}

bool LiveSource::maybeRefreshUrl(bool force403) {
    if (!m_refresher || m_maxMisses != kLiveMaxMisses || m_cancelled) {
        return false;
    }
    const auto now = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point lastUpdated;
    {
        const std::scoped_lock lock(m_mutex);
        lastUpdated = m_urlUpdatedAt;
    }
    const auto age = now - lastUpdated;
    if (!force403 && age < 20s) {
        return false;
    }
    if (force403 && age < 3s) {
        return false;
    }
    bool expected = false;
    if (!m_refreshing.compare_exchange_strong(expected, true)) {
        return false;
    }
    std::string fresh = m_refresher();
    bool updated = false;
    if (!fresh.empty() && !m_cancelled) {
        const std::scoped_lock lock(m_mutex);
        m_url = std::move(fresh);
        m_urlUpdatedAt = std::chrono::steady_clock::now();
        updated = true;
    }
    m_refreshing = false;
    if (updated) {
        __android_log_print(ANDROID_LOG_INFO, kLogTag, "live: url refreshed (%s)",
                            force403 ? "403" : "preventive");
    }
    return updated;
}

std::int64_t LiveSource::headSequence() const {
    // Without a sequence number the server sends the newest segment.
    const std::string base = urlCopy();
    std::string url = base;
    if (url.find("&rn=") == std::string::npos) {
        url += "&rn=0";
    }
    http::Request req{
        .method = http::Method::Post,
        .url = std::move(url),
        .body = {'x', '\0'},
        .cancelled = &m_cancelled,
    };
    addClientHeaders(req, base);
    auto response = m_http.send(req);
    if (!response || !response->ok()) {
        return -1;
    }
    return sequenceOf(response->body);
}

std::optional<std::string> LiveSource::fetchSegment(std::int64_t sequence,
                                                    std::int64_t requestNumber,
                                                    long* statusOut) const {
    const std::string base = urlCopy();
    std::string url = base;
    url += kSequenceParameter;
    url += std::to_string(sequence);
    if (url.find("&rn=") == std::string::npos) {
        url += "&rn=";
        url += std::to_string(requestNumber);
    }
    http::Request req{
        .method = http::Method::Post,
        .url = std::move(url),
        .body = {'x', '\0'},
        .cancelled = &m_cancelled,
    };
    addClientHeaders(req, base);
    auto response = m_http.send(req);
    const long status = response ? response->status : -1L;
    if (statusOut) {
        *statusOut = status;
    }
    if (response && response->ok() && !response->body.empty()) {
        return std::move(response->body);
    }
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "live: seg %lld miss status=%ld bytes=%zu",
                        static_cast<long long>(sequence),
                        status,
                        response ? response->body.size() : std::size_t{0});
    return std::nullopt;
}

void LiveSource::fetchLoop(int workerId) {
    if (workerId == 0) {
        bool needHead = false;
        {
            const std::scoped_lock lock(m_mutex);
            needHead = !m_initialized;
        }
        if (needHead) {
            const std::int64_t head = headSequence();
            const std::scoped_lock lock(m_mutex);
            if (head >= 0) {
                m_edge = head;
                const std::int64_t start =
                    std::max<std::int64_t>(head - kLiveStartBehindSegments, 0);
                m_nextConsume = start;
                m_nextFetch = start;
            } else {
                __android_log_print(ANDROID_LOG_ERROR, kLogTag, "live: no edge segment");
                m_ended = true;
            }
            m_initialized = true;
            m_changed.notify_all();
        }
    } else {
        std::unique_lock lock(m_mutex);
        m_changed.wait(lock, [&] { return m_cancelled || m_ended || m_initialized; });
    }

    while (true) {
        std::int64_t seq = -1;
        std::int64_t rn = 0;
        {
            std::unique_lock lock(m_mutex);
            m_changed.wait(lock, [&] {
                if (m_cancelled || m_ended) {
                    return true;
                }
                const std::ptrdiff_t limit =
                    m_brief ? kBriefReadAheadSegments : kReadAheadSegments;
                const std::ptrdiff_t buffered =
                    static_cast<std::ptrdiff_t>(m_ready.size()) + m_inFlight;
                if (buffered >= limit || m_nextFetch < 0) {
                    return false;
                }
                // Only worker 0 fetches at or past the live edge so edge probes stay ordered.
                if (workerId > 0 && (m_brief || (m_inFlight > 0 && m_edge >= 0 &&
                                      m_nextFetch >= m_edge))) {
                    return false;
                }
                return true;
            });
            if (m_cancelled || m_ended) {
                return;
            }
            seq = m_nextFetch++;
            rn = m_requestNumber++;
            ++m_inFlight;
        }

        maybeRefreshUrl(false);

        int misses = 0;
        bool delivered = false;
        while (!m_cancelled && misses < m_maxMisses) {
            long status = 0;
            if (auto body = fetchSegment(seq, rn, &status)) {
                {
                    const std::scoped_lock lock(m_mutex);
                    m_ready.emplace(seq, std::move(*body));
                    --m_inFlight;
                }
                m_changed.notify_all();
                delivered = true;
                break;
            }
            if (status == 403 && maybeRefreshUrl(true)) {
                rn = m_requestNumber++;
                continue;
            }
            ++misses;
            std::unique_lock lock(m_mutex);
            if (m_ended ||
                m_changed.wait_for(lock, kRetryDelay, [&] { return m_cancelled.load(); })) {
                --m_inFlight;
                m_changed.notify_all();
                return;
            }
            rn = m_requestNumber++;
        }

        if (!delivered) {
            __android_log_print(ANDROID_LOG_INFO, kLogTag, "live: ended at segment %lld",
                                static_cast<long long>(seq));
            {
                const std::scoped_lock lock(m_mutex);
                --m_inFlight;
                m_ended = true;
            }
            m_changed.notify_all();
            return;
        }
    }
}

} // namespace sloptube::app::media
