#pragma once

#include "app/media/HttpSource.hpp"
#include "app/media/LiveSource.hpp"
#include "core/innertube/Sabr.hpp"
#include "core/innertube/Types.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace sloptube::http {
class Client;
}

namespace sloptube::app::media {

// Fetches fragmented MP4/WebM segments from YouTube's SABR (UMP) endpoint.
// Prepends the cached init segment to each media segment so every delivered
// Segment is a standalone container for AMediaExtractor.
class SabrSource : public Source {
public:
    using PoTokenRefresher = std::function<std::string(std::string_view videoId, bool force)>;

    SabrSource(const http::Client& http, const innertube::Player& player,
               const innertube::Format& format, std::int64_t startMs, NetworkStats& stats,
               PoTokenRefresher poTokenRefresher = {});
    ~SabrSource() override;

    SabrSource(const SabrSource&) = delete;
    SabrSource& operator=(const SabrSource&) = delete;

    [[nodiscard]] std::optional<Segment> take(bool wait);
    [[nodiscard]] bool ended() const;
    [[nodiscard]] bool failed() const { return m_failed.load(); }

    void seek(std::int64_t targetMs);
    void cancel() override;
    void setBriefReadAhead(bool brief) override;

private:
    void fetchLoop();
    [[nodiscard]] std::size_t readAheadSegments() const;
    [[nodiscard]] std::string buildPostUrl(std::int64_t rn) const;

    const http::Client& m_http;
    NetworkStats& m_stats;
    innertube::SabrFormatSpec m_format;
    std::set<int> m_allowedItags;
    int m_activeItag = 0;
    std::string m_ustreamerConfigBytes;
    std::string m_videoId;
    PoTokenRefresher m_poTokenRefresher;
    std::string m_poTokenBytes;
    std::string m_cpn;
    std::string m_clientVersion;
    int m_clientId = 2;
    std::string m_cookie;
    std::string m_visitorData;

    mutable std::mutex m_mutex;
    std::condition_variable m_changed;
    std::string m_url;
    std::string m_playbackCookie;
    std::map<int, std::string> m_sabrContexts;
    std::set<int> m_activeContexts;

    std::string m_initSegment;
    std::deque<Segment> m_ready;
    std::set<std::int64_t> m_writtenSeqs;
    std::int64_t m_playerTimeMs = 0;
    std::int64_t m_bufferedStartMs = 0;
    std::int64_t m_lastEndMs = 0;
    std::int64_t m_firstSeq = 0;
    std::int64_t m_lastSeq = 0;
    std::int64_t m_rn = 0;
    std::uint64_t m_seekGen = 0;
    bool m_ended = false;
    bool m_brief = false;
    std::atomic<bool> m_cancelled = false;
    std::atomic<bool> m_fetchAbort = false;
    std::atomic<bool> m_failed = false;
    std::thread m_fetcher;
};

} // namespace sloptube::app::media
