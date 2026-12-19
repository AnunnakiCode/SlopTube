#include "app/media/SabrSource.hpp"

#include "app/media/Log.hpp"
#include "app/util/Guard.hpp"
#include "core/http/Client.hpp"
#include "core/innertube/ClientProfile.hpp"

#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <random>
#include <string_view>

namespace sloptube::app::media {
namespace {

using namespace std::chrono_literals;

constexpr std::size_t kReadAheadSegments = 4;
constexpr std::size_t kBriefReadAheadSegments = 1;
constexpr int kMaxIdleRequests = 24;
constexpr int kMaxRedirects = 3;

std::string generateSabrCpn() {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
    thread_local std::mt19937_64 rng{std::random_device{}()};
    std::uniform_int_distribution<std::size_t> dist(0, 63);
    std::string out;
    out.reserve(16);
    for (int i = 0; i < 16; ++i) {
        out.push_back(kAlphabet[dist(rng)]);
    }
    return out;
}

std::string stripQueryParam(std::string_view url, std::string_view name) {
    std::string out(url);
    const std::string key = std::string(name) + "=";
    std::size_t pos = 0;
    while ((pos = out.find(key, pos)) != std::string::npos) {
        if (pos > 0 && (out[pos - 1] == '?' || out[pos - 1] == '&')) {
            const char sep = out[pos - 1];
            const std::size_t end = out.find('&', pos);
            if (end == std::string::npos) {
                out.erase(pos - 1);
                break;
            }
            if (sep == '?') {
                out.erase(pos, end - pos + 1);
            } else {
                out.erase(pos - 1, end - (pos - 1));
            }
        } else {
            pos += key.size();
        }
    }
    return out;
}

} // namespace

SabrSource::SabrSource(const http::Client& http, const innertube::Player& player,
                       const innertube::Format& format, std::int64_t startMs, NetworkStats& stats,
                       PoTokenRefresher poTokenRefresher)
    : m_http(http)
    , m_stats(stats)
    , m_format{
          .itag = format.itag,
          .lastModified = format.lastModified,
          .xtags = format.xtags,
          .width = format.width,
          .height = format.height,
          .bitrate = format.bitrate,
          .isAudio = !format.hasVideo(),
          .isDrc = format.drc,
          .audioTrackId = format.audioTrackId,
      }
    , m_ustreamerConfigBytes(innertube::decodeBase64(player.videoPlaybackUstreamerConfig))
    , m_videoId(player.sabrPoTokenBinding.empty() ? player.details.id : player.sabrPoTokenBinding)
    , m_poTokenRefresher(std::move(poTokenRefresher))
    , m_poTokenBytes(innertube::decodeBase64(player.poToken))
    , m_cpn(player.cpn)
    , m_clientVersion(player.sabrClientVersion.empty() ? "2.20261020.00.00"
                                                       : player.sabrClientVersion)
    , m_clientId(player.sabrClientId > 0 ? player.sabrClientId : 2)
    , m_cookie(player.sabrCookie)
    , m_visitorData(player.sabrVisitorData)
    , m_url(player.serverAbrStreamingUrl)
    , m_playerTimeMs(std::max<std::int64_t>(startMs, 0))
    , m_bufferedStartMs(std::max<std::int64_t>(startMs, 0)) {
    m_stats.m_sabrItag = m_format.itag;
    m_stats.m_sabrPotLen = static_cast<int>(m_poTokenBytes.size());
    m_stats.m_sabrPotRefreshes = 0;
    m_stats.m_sabrCookieSent = m_cookie.empty() ? 0 : 1;
    m_stats.m_sabrMwebDiag = player.sabrMwebDiag;
    m_stats.m_sabrCfgLen = static_cast<int>(m_ustreamerConfigBytes.size());
    m_stats.m_sabrStatus = 0;
    m_stats.m_sabrParts = 0;
    m_stats.m_sabrInitLen = 0;
    m_stats.m_sabrSegLen = 0;
    m_stats.m_sabrErr = 0;
    m_stats.m_sabrDemux = -1;
    m_stats.m_sabrGotItag = 0;
    m_stats.m_sabrGotInit = -1;
    m_stats.m_sabrGotItag2 = 0;
    if (!m_format.isAudio) {
        m_stats.m_sabrVSeq = -1;
        m_stats.m_sabrVReady = 0;
        m_stats.m_sabrVEndSec = 0;
        m_stats.m_sabrVEnded = 0;
        m_stats.m_sabrVDemux = -1;
    }
    m_allowedItags.insert(m_format.itag);
    for (const auto& f : player.formats) {
        if (!f.sabr) {
            continue;
        }
        const bool sameKind = m_format.isAudio ? (!f.hasVideo() && f.hasAudio())
                                               : (f.hasVideo() && !f.hasAudio());
        if (!sameKind) {
            continue;
        }
        const bool codecOk = m_format.isAudio
            ? (f.mimeType.find("mp4a.40.2") != std::string::npos ||
               f.mimeType.find("opus") != std::string::npos ||
               f.mimeType.find("mp4a.40.5") != std::string::npos)
            : (f.mimeType.find("avc1") != std::string::npos ||
               f.mimeType.find("vp9") != std::string::npos ||
               f.mimeType.find("vp09") != std::string::npos);
        if (codecOk) {
            m_allowedItags.insert(f.itag);
        }
    }
    m_fetcher = std::thread([this] {
        if (!guarded("sabr source", [this] { fetchLoop(); })) {
            {
                const std::scoped_lock lock(m_mutex);
                m_ended = true;
                m_failed = true;
            }
            m_changed.notify_all();
        }
    });
}

SabrSource::~SabrSource() {
    cancel();
    if (m_fetcher.joinable()) {
        m_fetcher.join();
    }
}

void SabrSource::cancel() {
    {
        const std::scoped_lock lock(m_mutex);
        m_cancelled = true;
        m_fetchAbort = true;
    }
    m_changed.notify_all();
}

void SabrSource::setBriefReadAhead(bool brief) {
    {
        const std::scoped_lock lock(m_mutex);
        m_brief = brief;
    }
    m_changed.notify_all();
}

void SabrSource::seek(std::int64_t targetMs) {
    {
        const std::scoped_lock lock(m_mutex);
        ++m_seekGen;
        m_fetchAbort = true;
        m_ready.clear();
        m_writtenSeqs.clear();
        m_playerTimeMs = std::max<std::int64_t>(targetMs, 0);
        m_bufferedStartMs = m_playerTimeMs;
        m_lastEndMs = 0;
        m_firstSeq = 0;
        m_lastSeq = 0;
        m_ended = false;
        m_failed = false;
    }
    m_changed.notify_all();
}

std::optional<Segment> SabrSource::take(bool wait) {
    std::unique_lock lock(m_mutex);
    if (wait) {
        ++m_stats.m_waitingReads;
        m_changed.wait(lock, [&] {
            return m_cancelled || m_ended || !m_ready.empty();
        });
        --m_stats.m_waitingReads;
    }
    if (m_cancelled || m_ready.empty()) {
        return std::nullopt;
    }
    Segment seg = std::move(m_ready.front());
    m_ready.pop_front();
    if (!m_format.isAudio) {
        m_stats.m_sabrVReady = static_cast<int>(m_ready.size());
    }
    lock.unlock();
    m_changed.notify_all();
    return seg;
}

bool SabrSource::ended() const {
    const std::scoped_lock lock(m_mutex);
    return m_ended && m_ready.empty();
}

std::size_t SabrSource::readAheadSegments() const {
    return m_brief ? kBriefReadAheadSegments : kReadAheadSegments;
}

std::string SabrSource::buildPostUrl(std::int64_t rn) const {
    std::string url = stripQueryParam(m_url, "cpn");
    url = stripQueryParam(url, "rn");
    if (url.find("alr=") == std::string::npos) {
        url += (url.find('?') == std::string::npos) ? "?alr=yes" : "&alr=yes";
    }
    url += (url.find('?') == std::string::npos) ? "?cpn=" : "&cpn=";
    url += m_cpn;
    url += "&rn=";
    url += std::to_string(rn);
    return url;
}

void SabrSource::fetchLoop() {
    auto sessionStart = std::chrono::steady_clock::now();
    int idleCount = 0;
    int redirects = 0;
    int transportFailures = 0;
    int potRefreshes = 0;
    int sessionRestarts = 0;

    while (!m_cancelled) {
        innertube::SabrRequestParams params;
        std::string postUrl;
        std::uint64_t seekGen = 0;
        {
            std::unique_lock lock(m_mutex);
            m_changed.wait(lock, [&] {
                return m_cancelled || (!m_ended && m_ready.size() < readAheadSegments());
            });
            if (m_cancelled) {
                break;
            }
            if (m_ended) {
                continue;
            }
            m_fetchAbort = false;
            seekGen = m_seekGen;
            postUrl = buildPostUrl(m_rn++);
            params.ustreamerConfigBytes = m_ustreamerConfigBytes;
            params.format = m_format;
            if (m_activeItag > 0 && m_activeItag != params.format.itag) {
                params.format.itag = m_activeItag;
                params.format.lastModified = 0;
                params.format.xtags.clear();
            }
            params.hasInitSegment = !m_initSegment.empty();
            params.playerTimeMs = m_lastEndMs > 0 ? m_lastEndMs : m_playerTimeMs;
            params.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - sessionStart)
                                   .count();
            params.bandwidthEstimate = m_format.bitrate > 0 ? m_format.bitrate * 2 : 0;
            if (m_lastEndMs > m_bufferedStartMs && m_lastSeq > 0) {
                params.hasBufferedRange = true;
                params.bufferedStartMs = m_bufferedStartMs;
                params.bufferedDurationMs = m_lastEndMs - m_bufferedStartMs;
                params.bufferedStartSeq = std::max<std::int64_t>(m_firstSeq, 1);
                params.bufferedEndSeq = m_lastSeq;
            }
            params.clientId = m_clientId;
            params.clientVersion = m_clientVersion;
            params.poTokenBytes = m_poTokenBytes;
            params.playbackCookie = m_playbackCookie;
            for (const auto& [ctxType, ctxVal] : m_sabrContexts) {
                if (m_activeContexts.contains(ctxType)) {
                    params.sabrContexts.emplace_back(ctxType, ctxVal);
                } else {
                    params.unsentSabrContexts.push_back(ctxType);
                }
            }
        }

        const std::string body = innertube::buildSabrPlaybackRequest(params);
        std::vector<std::string> headers{
            "Content-Type: application/x-protobuf",
            "Accept: application/vnd.yt-ump",
            "Accept-Encoding: identity",
            "User-Agent: " + innertube::userAgent(innertube::ClientKind::Mweb),
            "Origin: https://www.youtube.com",
            "Referer: https://www.youtube.com/",
        };
        if (!m_cookie.empty()) {
            headers.push_back("Cookie: " + m_cookie);
        }
        if (!m_visitorData.empty()) {
            headers.push_back("X-Goog-Visitor-Id: " + m_visitorData);
        }

        const auto start = std::chrono::steady_clock::now();
        auto response = m_http.send({
            .method = http::Method::Post,
            .url = postUrl,
            .headers = headers,
            .body = body,
            .retryOnStall = true,
            .cancelled = &m_fetchAbort,
        });

        m_stats.m_lastStatus = response ? response->status : -1;
        m_stats.m_sabrStatus = static_cast<int>(m_stats.m_lastStatus.load());
        if (!response || !response->ok()) {
            bool needRetrySleep = false;
            {
                const std::scoped_lock lock(m_mutex);
                if (m_cancelled) {
                    break;
                }
                if (seekGen != m_seekGen) {
                    idleCount = 0;
                    continue;
                }
                ++transportFailures;
                if (transportFailures >= 4) {
                    __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                        "sabr itag %d HTTP failed status=%ld", m_format.itag,
                                        m_stats.m_lastStatus.load());
                    m_ended = true;
                    m_failed = true;
                    m_changed.notify_all();
                    continue;
                }
                needRetrySleep = true;
            }
            if (needRetrySleep) {
                std::this_thread::sleep_for(500ms);
            }
            continue;
        }
        transportFailures = 0;

        const auto elapsed = std::chrono::steady_clock::now() - start;
        const double sec = std::chrono::duration<double>(elapsed).count();
        if (sec > 0.0 && !response->body.empty()) {
            m_stats.m_lastKbps = static_cast<std::int64_t>(
                static_cast<double>(response->body.size()) / 1024.0 / sec);
            m_stats.addTransfer(static_cast<std::int64_t>(response->body.size()), elapsed);
        }

        innertube::SabrResponse parsed = innertube::parseSabrUmpResponse(response->body);
        m_stats.m_sabrParts = static_cast<int>(parsed.segments.size());

        std::int64_t backoffMs = 0;
        const std::int64_t responseBackoffMs = parsed.backoffMs;
        bool shouldRotateRefresh = false;
        {
            const std::scoped_lock lock(m_mutex);
            if (m_cancelled) {
                break;
            }
            if (seekGen != m_seekGen) {
                // Seek happened while this POST was in flight; discard old segments.
                idleCount = 0;
                continue;
            }
            if (parsed.playbackCookie) {
                m_playbackCookie = std::move(*parsed.playbackCookie);
            }
            for (const auto& upd : parsed.contextUpdates) {
                if (upd.scope == 2) {
                    // SABR_CONTEXT_SCOPE_REQUEST must not leak into subsequent requests.
                    continue;
                }
                if (!(upd.writePolicy == 2 && m_sabrContexts.contains(upd.type))) {
                    m_sabrContexts[upd.type] = upd.value;
                    if (upd.sendByDefault) {
                        m_activeContexts.insert(upd.type);
                    }
                }
            }
            for (const int t : parsed.startSendingContexts) {
                m_activeContexts.insert(t);
            }
            for (const int t : parsed.stopSendingContexts) {
                m_activeContexts.erase(t);
            }
            for (const int t : parsed.discardContexts) {
                m_activeContexts.erase(t);
                m_sabrContexts.erase(t);
            }
            if (!parsed.redirectUrl.empty()) {
                ++redirects;
                if (redirects <= kMaxRedirects) {
                    m_url = std::move(parsed.redirectUrl);
                }
            }

            int added = 0;
            for (auto& seg : parsed.segments) {
                if (m_stats.m_sabrGotItag == 0) {
                    m_stats.m_sabrGotItag = seg.itag;
                    m_stats.m_sabrGotInit = seg.initSegment ? 1 : 0;
                } else if (m_stats.m_sabrGotItag2 == 0 && seg.itag != m_stats.m_sabrGotItag) {
                    m_stats.m_sabrGotItag2 = seg.itag;
                }
                if (!m_allowedItags.contains(seg.itag)) {
                    continue;
                }
                if (m_activeItag == 0 || (seg.initSegment && seg.itag != m_activeItag)) {
                    m_activeItag = seg.itag;
                } else if (seg.itag != m_activeItag) {
                    continue;
                }
                const bool looksLikeInit =
                    (seg.data.size() >= 8 && seg.data.substr(4, 4) == "ftyp") ||
                    (seg.data.size() >= 4 &&
                     static_cast<unsigned char>(seg.data[0]) == 0x1Au &&
                     static_cast<unsigned char>(seg.data[1]) == 0x45u &&
                     static_cast<unsigned char>(seg.data[2]) == 0xDFu &&
                     static_cast<unsigned char>(seg.data[3]) == 0xA3u);
                if (seg.initSegment || (m_initSegment.empty() && looksLikeInit)) {
                    m_initSegment = std::move(seg.data);
                    m_stats.m_sabrInitLen = static_cast<int>(m_initSegment.size());
                    continue;
                }
                if (m_writtenSeqs.contains(seg.sequenceNumber)) {
                    continue;
                }
                if (m_initSegment.empty()) {
                    continue;
                }
                std::string combined;
                combined.reserve(m_initSegment.size() + seg.data.size());
                combined.append(m_initSegment);
                combined.append(seg.data);
                m_stats.m_sabrSegLen = static_cast<int>(seg.data.size());
                m_ready.push_back(Segment{.sequence = seg.sequenceNumber,
                                          .data = std::move(combined),
                                          .startUs = seg.startMs * 1000});
                if (!m_format.isAudio) {
                    m_stats.m_sabrVSeq = static_cast<int>(seg.sequenceNumber);
                    m_stats.m_sabrVReady = static_cast<int>(m_ready.size());
                }
                m_writtenSeqs.insert(seg.sequenceNumber);
                if (m_firstSeq == 0 || seg.sequenceNumber < m_firstSeq) {
                    m_firstSeq = seg.sequenceNumber;
                }
                m_lastSeq = std::max(m_lastSeq, seg.sequenceNumber);
                m_lastEndMs = std::max(m_lastEndMs, seg.startMs + seg.durationMs);
                if (!m_format.isAudio) {
                    m_stats.m_sabrVEndSec = static_cast<int>(m_lastEndMs / 1000);
                }
                m_stats.m_lastBlockIndex = seg.sequenceNumber;
                ++added;
            }

            const bool protExhausted =
                (parsed.protectionStatus == 3) && (!m_poTokenRefresher || potRefreshes >= 2);
            if (parsed.hasError || protExhausted ||
                (parsed.reloadRequested && (sessionRestarts >= 5 || m_lastEndMs <= 0 || parsed.endOfTrack))) {
                m_stats.m_sabrErr = parsed.hasError
                                        ? static_cast<int>(parsed.errorCode != 0 ? parsed.errorCode : -3)
                                        : (protExhausted ? -4 : -2);
                __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                    "sabr itag %d error=%s code=%lld reload=%d prot=%d potRefreshes=%d",
                                    m_format.itag,
                                    parsed.errorType.c_str(),
                                    static_cast<long long>(parsed.errorCode),
                                    parsed.reloadRequested ? 1 : 0,
                                    parsed.protectionStatus,
                                    potRefreshes);
                m_ended = true;
                m_failed = true;
            } else if (parsed.reloadRequested) {
                // Rotate cleanly instead of failing immediately when the server asks to reload.
                m_cpn = generateSabrCpn();
                m_rn = 0;
                m_playbackCookie.clear();
                m_sabrContexts.clear();
                m_activeContexts.clear();
                m_writtenSeqs.clear();
                m_playerTimeMs = m_lastEndMs;
                m_bufferedStartMs = m_lastEndMs;
                m_firstSeq = 0;
                m_lastSeq = 0;
                sessionStart = std::chrono::steady_clock::now();
                potRefreshes = 0;
                ++sessionRestarts;
                idleCount = 0;
                parsed.backoffMs = 0;
            } else if (added > 0) {
                idleCount = 0;
                sessionRestarts = 0;
                potRefreshes = 0;
            } else {
                ++idleCount;
                const bool stalledResponse =
                    (parsed.protectionStatus == 3) || (responseBackoffMs >= 3000);
                if (stalledResponse && m_lastEndMs > 0 &&
                    idleCount >= 2 && sessionRestarts < 5 && !parsed.endOfTrack) {
                    // Rotate to a fresh SABR session (new cpn / rn / empty cookie)
                    // anchored at m_lastEndMs to continue past a stalled empty backoff window.
                    m_cpn = generateSabrCpn();
                    m_rn = 0;
                    m_playbackCookie.clear();
                    m_sabrContexts.clear();
                    m_activeContexts.clear();
                    m_writtenSeqs.clear();
                    m_playerTimeMs = m_lastEndMs;
                    m_bufferedStartMs = m_lastEndMs;
                    m_firstSeq = 0;
                    m_lastSeq = 0;
                    sessionStart = std::chrono::steady_clock::now();
                    ++sessionRestarts;
                    idleCount = 0;
                    parsed.backoffMs = 0;
                    shouldRotateRefresh = (sessionRestarts == 1);
                } else if (idleCount >= kMaxIdleRequests && parsed.redirectUrl.empty()) {
                    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                                        "sabr itag %d stalled after %d empty responses (eot=%d)",
                                        m_format.itag, idleCount, parsed.endOfTrack ? 1 : 0);
                    m_ended = true;
                }
            }
            backoffMs = std::min<std::int64_t>(parsed.backoffMs, 5000);
            if (added == 0 && backoffMs == 0 && !m_ended && parsed.redirectUrl.empty()) {
                backoffMs = 300;
            }
        }
        if (!m_format.isAudio) {
            m_stats.m_sabrVEnded = m_ended ? 1 : 0;
            if (parsed.protectionStatus >= 0) {
                m_stats.m_sabrProt = parsed.protectionStatus;
            }
            if (parsed.endOfTrack) {
                m_stats.m_sabrEot = 1;
            }
            m_stats.m_sabrBo = static_cast<int>(responseBackoffMs);
        }
        const bool shouldRefresh =
            (((parsed.protectionStatus == 3) || shouldRotateRefresh) &&
             potRefreshes < 2);
        if (shouldRefresh && m_poTokenRefresher && !m_videoId.empty() && !m_cancelled) {
            const bool force = (parsed.protectionStatus == 3) || shouldRotateRefresh;
            const std::string refreshed = m_poTokenRefresher(m_videoId, force);
            std::string decoded = innertube::decodeBase64(refreshed);
            ++potRefreshes;
            if (!m_format.isAudio) {
                m_stats.m_sabrPotRefreshes = potRefreshes;
            }
            if (!decoded.empty()) {
                const std::scoped_lock lock(m_mutex);
                const bool changed = (decoded != m_poTokenBytes);
                m_poTokenBytes = std::move(decoded);
                m_stats.m_sabrPotLen = static_cast<int>(m_poTokenBytes.size());
                if (changed && parsed.backoffMs == 0) {
                    backoffMs = 0;
                } else if (!changed && parsed.protectionStatus == 3 && potRefreshes >= 2) {
                    m_stats.m_sabrErr = -4;
                    m_ended = true;
                    m_failed = true;
                    backoffMs = 0;
                }
            } else if (parsed.protectionStatus == 3 && potRefreshes >= 2) {
                const std::scoped_lock lock(m_mutex);
                m_stats.m_sabrErr = -4;
                m_ended = true;
                m_failed = true;
                backoffMs = 0;
            }
        }
        m_changed.notify_all();

        if (backoffMs > 0 && !m_cancelled && !m_fetchAbort) {
            std::this_thread::sleep_for(std::chrono::milliseconds(backoffMs));
        }
    }
}

} // namespace sloptube::app::media
