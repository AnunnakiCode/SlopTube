#pragma once

#include <media/NdkMediaDataSource.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace sloptube::http {
class Client;
}

namespace sloptube::app::media {

// Network observations shared by every source of a player and kept across videos.
class NetworkStats {
public:
    void addTransfer(std::int64_t bytes, std::chrono::steady_clock::duration elapsed);

    // Smoothed download throughput in bits per second; 0 until something was measured.
    [[nodiscard]] std::int64_t bandwidthBps() const { return m_bandwidthBps; }

    // Whether a demuxer is waiting for data that has not arrived yet.
    [[nodiscard]] bool starved() const { return m_waitingReads > 0; }
    [[nodiscard]] long lastStatus() const { return m_lastStatus.load(); }
    [[nodiscard]] std::int64_t lastKbps() const { return m_lastKbps.load(); }
    [[nodiscard]] std::int64_t lastBlockIndex() const { return m_lastBlockIndex.load(); }
    [[nodiscard]] std::int64_t readBlock() const { return m_readBlockStat.load(); }
    [[nodiscard]] std::int64_t fetchingBlock() const { return m_fetchingBlockStat.load(); }
    [[nodiscard]] int waitingReads() const { return m_waitingReads.load(); }
    [[nodiscard]] int sabrItag() const { return m_sabrItag.load(); }
    [[nodiscard]] int sabrStatus() const { return m_sabrStatus.load(); }
    [[nodiscard]] int sabrParts() const { return m_sabrParts.load(); }
    [[nodiscard]] int sabrInitLen() const { return m_sabrInitLen.load(); }
    [[nodiscard]] int sabrSegLen() const { return m_sabrSegLen.load(); }
    [[nodiscard]] int sabrErr() const { return m_sabrErr.load(); }
    [[nodiscard]] int sabrDemux() const { return m_sabrDemux.load(); }
    [[nodiscard]] int sabrPotLen() const { return m_sabrPotLen.load(); }
    [[nodiscard]] int sabrCfgLen() const { return m_sabrCfgLen.load(); }
    [[nodiscard]] int sabrGotItag() const { return m_sabrGotItag.load(); }
    [[nodiscard]] int sabrGotInit() const { return m_sabrGotInit.load(); }
    [[nodiscard]] int sabrGotItag2() const { return m_sabrGotItag2.load(); }
    [[nodiscard]] int sabrVSeq() const { return m_sabrVSeq.load(); }
    [[nodiscard]] int sabrVReady() const { return m_sabrVReady.load(); }
    [[nodiscard]] int sabrVEndSec() const { return m_sabrVEndSec.load(); }
    [[nodiscard]] int sabrVEnded() const { return m_sabrVEnded.load(); }
    [[nodiscard]] int sabrProt() const { return m_sabrProt.load(); }
    [[nodiscard]] int sabrEot() const { return m_sabrEot.load(); }
    [[nodiscard]] int sabrBo() const { return m_sabrBo.load(); }
    [[nodiscard]] int sabrPotRefreshes() const { return m_sabrPotRefreshes.load(); }
    [[nodiscard]] int sabrCookieSent() const { return m_sabrCookieSent.load(); }
    [[nodiscard]] int sabrMwebDiag() const { return m_sabrMwebDiag.load(); }
    [[nodiscard]] int sabrVDemux() const { return m_sabrVDemux.load(); }

private:
    friend class HttpSource;
    friend class SabrSource;
    friend class Player;

    std::atomic<std::int64_t> m_bandwidthBps = 0;
    std::atomic<int> m_waitingReads = 0;
    std::atomic<long> m_lastStatus = 0;
    std::atomic<std::int64_t> m_lastKbps = 0;
    std::atomic<std::int64_t> m_lastBlockIndex = -1;
    std::atomic<std::int64_t> m_readBlockStat = 0;
    std::atomic<std::int64_t> m_fetchingBlockStat = -1;
    std::atomic<int> m_sabrItag = 0;
    std::atomic<int> m_sabrStatus = 0;
    std::atomic<int> m_sabrParts = 0;
    std::atomic<int> m_sabrInitLen = 0;
    std::atomic<int> m_sabrSegLen = 0;
    std::atomic<int> m_sabrErr = 0;
    std::atomic<int> m_sabrDemux = -1;
    std::atomic<int> m_sabrPotLen = 0;
    std::atomic<int> m_sabrCfgLen = 0;
    std::atomic<int> m_sabrGotItag = 0;
    std::atomic<int> m_sabrGotInit = -1;
    std::atomic<int> m_sabrGotItag2 = 0;
    std::atomic<int> m_sabrVSeq = -1;
    std::atomic<int> m_sabrVReady = 0;
    std::atomic<int> m_sabrVEndSec = 0;
    std::atomic<int> m_sabrVEnded = 0;
    std::atomic<int> m_sabrProt = -1;
    std::atomic<int> m_sabrEot = 0;
    std::atomic<int> m_sabrBo = 0;
    std::atomic<int> m_sabrPotRefreshes = 0;
    std::atomic<int> m_sabrCookieSent = 0;
    std::atomic<int> m_sabrMwebDiag = 0;
    std::atomic<int> m_sabrVDemux = -1;
};

// A download feeding a demuxer, cancelled when the session it belongs to stops.
class Source {
public:
    virtual ~Source() = default;

    // Unblocks pending reads; subsequent reads fail.
    virtual void cancel() = 0;

    // Reads ahead only the minimum while `brief`, as for a video that is not playing yet.
    virtual void setBriefReadAhead(bool brief) = 0;
};

// Random-access view of a remote file for AMediaExtractor. Data is fetched in fixed-size blocks
// through ranged requests, with a background thread reading ahead of the playback position.
class HttpSource : public Source {
public:
    // `size` and `bitrate` may be 0 when unknown; the bitrate sizes the read-ahead window.
    HttpSource(const http::Client& http, std::string url, std::int64_t size, std::int64_t bitrate,
               NetworkStats& stats);
    ~HttpSource() override;

    HttpSource(const HttpSource&) = delete;
    HttpSource& operator=(const HttpSource&) = delete;

    [[nodiscard]] AMediaDataSource* dataSource() const { return m_dataSource; }

    void cancel() override;
    void setBriefReadAhead(bool brief) override;
    [[nodiscard]] bool failed() const { return m_failed.load(); }
    // Furthest contiguous byte position downloaded ahead of the read block, in [0, 1].
    [[nodiscard]] double bufferedFraction() const;

private:
    using Block = std::string; // Response bodies are moved in without copying.

    [[nodiscard]] ssize_t readAt(std::int64_t offset, void* buffer, std::size_t size);
    [[nodiscard]] const Block* waitForBlock(std::int64_t index, std::unique_lock<std::mutex>& lock);
    void prefetchLoop();
    [[nodiscard]] bool fetch(std::int64_t index, Block& out) const;
    void evict();
    [[nodiscard]] std::int64_t readAheadBlocks() const; // Under m_mutex.

    const http::Client& m_http;
    std::string m_url;
    std::int64_t m_size;
    std::int64_t m_readAheadBlocks;
    NetworkStats& m_stats;
    AMediaDataSource* m_dataSource = nullptr;

    mutable std::mutex m_mutex;
    std::condition_variable m_changed;
    std::map<std::int64_t, Block> m_blocks;
    std::int64_t m_readBlock = 0;          // Block most recently requested by the extractor.
    std::int64_t m_lastBlock = -1;         // Index of the final block once known, else -1.
    std::atomic<bool> m_cancelled = false; // Also stops the prefetcher.
    std::atomic<bool> m_fetchAbort = false;
    std::int64_t m_fetchingIndex = -1;
    std::atomic<bool> m_failed = false;
    bool m_brief = false;
    std::thread m_prefetcher;
};

} // namespace sloptube::app::media
