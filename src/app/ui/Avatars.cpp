#include "app/ui/Avatars.hpp"

#include "app/util/TaskQueue.hpp"
#include "core/innertube/Api.hpp"

#include <fstream>

#ifdef __ANDROID__
#include <android/log.h>
#define AV_LOG(...) __android_log_print(ANDROID_LOG_INFO, "SlopTubeAvatar", __VA_ARGS__)
#else
#define AV_LOG(...) ((void)0)
#endif

namespace sloptube::app {
namespace {

using innertube::Item;
using innertube::ItemKind;

// A lookup is one or two small anonymous requests (~15 KB for the uploader, ~30 KB for the
// avatar); three keep a screenful resolving quickly without starving thumbnails of workers.
constexpr int kMaxInFlight = 8;
// Older requests are dropped: their rows have most likely scrolled away.
constexpr std::size_t kMaxQueued = 64;
// The cache file holds one "<key> <url>" line per lookup. Past this many lines it is rewritten
// from the map (keeping the newest URL of each key), or started over when the map itself is
// that large.
constexpr std::size_t kMaxCacheLines = 4000;

} // namespace

Avatars::Avatars(innertube::Api& api, TaskQueue& tasks, std::filesystem::path cacheFile)
    : m_api(api)
    , m_tasks(tasks)
    , m_cacheFile(std::move(cacheFile)) {
    load();
}

static std::string channelNameKey(std::string_view name) {
    // Home metadata rows sometimes fold "<Channel>\xc2\xa0  <views>  <date>" into item.channel.
    // Cut at NBSP, bullet (•), or two consecutive spaces so it matches Watch/Post names.
    std::size_t end = name.size();
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto c = static_cast<unsigned char>(name[i]);
        if (c == 0xC2 && i + 1 < name.size() && static_cast<unsigned char>(name[i + 1]) == 0xA0) {
            end = i;
            break;
        }
        if (c == 0xE2 && i + 2 < name.size() && static_cast<unsigned char>(name[i + 1]) == 0x80 &&
            static_cast<unsigned char>(name[i + 2]) == 0xA2) {
            end = i;
            break;
        }
        if (name[i] == ' ' && i + 1 < name.size() && name[i + 1] == ' ') {
            end = i;
            break;
        }
    }
    while (end > 0 && (name[end - 1] == ' ' || name[end - 1] == '\t' || name[end - 1] == '\r' ||
                       name[end - 1] == '\n')) {
        --end;
    }
    if (end == 0) {
        return {};
    }
    std::string k = "n:";
    k.reserve(end + 2);
    for (std::size_t i = 0; i < end; ++i) {
        const char ch = name[i];
        k.push_back((ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') ? '_' : ch);
    }
    return k;
}

const std::string& Avatars::get(const Item& item) {
    static const std::string kNone;
    const bool byChannel = !item.channelId.empty();
    if (byChannel) {
        if (const auto it = m_urls.find(item.channelId); it != m_urls.end() && !it->second.empty()) {
            return it->second;
        }
    }
    const std::string nKey = channelNameKey(item.channel);
    if (!nKey.empty()) {
        if (const auto it = m_urls.find(nKey); it != m_urls.end() && !it->second.empty()) {
            return it->second;
        }
    }
    if (!item.id.empty()) {
        if (const auto it = m_urls.find(item.id); it != m_urls.end() && !it->second.empty()) {
            return it->second;
        }
    }
    if (!byChannel && item.kind != ItemKind::Video) {
        return kNone;
    }
    const std::string& key = byChannel ? item.channelId : item.id;
    const auto [found, inserted] = m_urls.try_emplace(key);
    if (inserted) {
        AV_LOG("queue ch=%s cid=%s id=%s",
               item.channel.c_str(), item.channelId.c_str(), item.id.c_str());
        m_queue.push_back({.key = key, .channelId = item.channelId});
        if (m_queue.size() > kMaxQueued) {
            AV_LOG("drop key=%s", m_queue.front().key.c_str());
            m_urls.erase(m_queue.front().key); // Forget it so it can be requested again later.
            m_queue.pop_front();
        }
        pump();
    }
    return found->second;
}

void Avatars::remember(const std::string& key, std::string url) {
    if (key.empty() || url.empty()) {
        return;
    }
    auto& known = m_urls[key];
    if (known != url) {
        known = std::move(url);
        store(key, known);
    }
}

void Avatars::pump() {
    while (m_inFlight < kMaxInFlight && !m_queue.empty()) {
        Lookup lookup = std::move(m_queue.back());
        m_queue.pop_back();
        ++m_inFlight;
        m_tasks.run([this, lookup = std::move(lookup), alive = std::weak_ptr(m_alive)]() mutable {
            const bool hadCid = !lookup.channelId.empty();
            std::string url;
            std::string resolvedName;
            if (!hadCid) {
                lookup.channelId = m_api.videoChannel(lookup.key).value_or("");
            }
            if (!lookup.channelId.empty()) {
                url = m_api.channelAvatar(lookup.channelId).value_or("");
            }
            if (url.empty() && !hadCid) {
                // MWEB /player often returns no channelId on Home videos; /next (TV) returns both.
                if (auto w = m_api.watch(lookup.key)) {
                    if (!w->channel.id.empty()) {
                        lookup.channelId = std::move(w->channel.id);
                    }
                    resolvedName = std::move(w->channel.name);
                    if (!w->channel.avatar.empty()) {
                        url = std::move(w->channel.avatar);
                    }
                }
            }
            AV_LOG("res key=%s hadCid=%s cid=%s ok=%s",
                   lookup.key.c_str(),
                   hadCid ? "Y" : "N",
                   lookup.channelId.c_str(),
                   url.empty() ? "NO" : "YES");
            m_tasks.post([this, alive, lookup = std::move(lookup), url = std::move(url),
                          resolvedName = std::move(resolvedName)] {
                if (alive.expired()) {
                    return;
                }
                --m_inFlight;
                if (!url.empty()) {
                    remember(lookup.channelId, url);
                    if (lookup.key != lookup.channelId) {
                        remember(lookup.key, url);
                    }
                    if (!resolvedName.empty()) {
                        remember(channelNameKey(resolvedName), url);
                    }
                }
                pump();
            });
        });
    }
}

void Avatars::load() {
    std::ifstream file(m_cacheFile);
    std::string key;
    std::string url;
    std::size_t lines = 0;
    while (file >> key >> url) {
        m_urls[key] = std::move(url);
        ++lines;
    }
    if (lines <= kMaxCacheLines) {
        return;
    }
    if (m_urls.size() > kMaxCacheLines) {
        m_urls.clear();
    }
    std::ofstream compacted(m_cacheFile, std::ios::trunc);
    for (const auto& [known, avatar] : m_urls) {
        compacted << known << ' ' << avatar << '\n';
    }
}

void Avatars::store(const std::string& key, const std::string& url) {
    // Appended on a worker: lookups land in bursts while scrolling, and the UI thread must not
    // wait on storage. Appends of one short line do not interleave.
    m_tasks.run([file = m_cacheFile, line = key + ' ' + url + '\n'] {
        std::ofstream(file, std::ios::app) << line;
    });
}

} // namespace sloptube::app
