#include "app/ui/Thumbnails.hpp"

#include "app/util/TaskQueue.hpp"
#include "core/http/Client.hpp"

#include <android/imagedecoder.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <vector>

namespace sloptube::app {

// An image decoded on a worker, waiting for its upload on the UI thread.
struct Decoded {
    std::vector<std::uint8_t> pixels;
    int width = 0;
    int height = 0;
    ImU32 ambientColor = 0;
};

namespace {

// 480x360 frame that every video has; the 16:9 picture sits inside its letterbox.
constexpr std::string_view kThumbnailPrefix = "https://i.ytimg.com/vi/";
constexpr std::string_view kThumbnailSuffix = "/hqdefault.jpg";

// Avatar URLs carry their size as "=s<pixels>" followed by more options or the end.
constexpr std::string_view kAvatarSizeMarker = "=s";

// Requests not drawn for this many frames are abandoned (~1.5 s at 60 fps).
constexpr std::uint64_t kAbandonAfterFrames = 90;

// Texture uploads per frame: up to 4 keeps fast scrolls snappy without stalling frames.
constexpr int kUploadsPerFrame = 4;

// Dedicated threads for local disk-cache reads/decodes (never wait on HTTP).
constexpr std::size_t kDiskWorkerCount = 2;

// Bounded disk cache for encoded thumbnails and avatars.
constexpr std::uintmax_t kMaxCacheBytes = 40ULL * 1024ULL * 1024ULL;
constexpr std::uintmax_t kTrimTargetBytes = 30ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaxEntryBytes = 2ULL * 1024ULL * 1024ULL;

std::filesystem::path cachePathForUrl(const std::filesystem::path& cacheDir,
                                      std::string_view url) {
    // FNV-1a 64-bit hash: fast, stable across runs, zero extra dependencies.
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char ch : url) {
        hash ^= static_cast<std::uint64_t>(ch);
        hash *= 1099511628211ULL;
    }
    return cacheDir / std::format("{:016x}.img", hash);
}

bool readFile(const std::filesystem::path& path, std::string& out) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz == 0 || sz > kMaxEntryBytes) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out.resize(static_cast<std::size_t>(sz));
    in.read(out.data(), static_cast<std::streamsize>(sz));
    return in.gcount() == static_cast<std::streamsize>(sz);
}

void writeFileAtomic(const std::filesystem::path& path, const std::string& data) {
    if (data.empty() || data.size() > kMaxEntryBytes) {
        return;
    }
    std::error_code ec;
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return;
        }
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!out) {
            std::filesystem::remove(tmp, ec);
            return;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
    }
}

void pruneCache(const std::filesystem::path& cacheDir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(cacheDir, ec)) {
        return;
    }
    struct Item {
        std::filesystem::path path;
        std::uintmax_t size = 0;
        std::filesystem::file_time_type mtime;
    };
    std::vector<Item> items;
    std::uintmax_t total = 0;
    for (const auto& entry : std::filesystem::directory_iterator(cacheDir, ec)) {
        if (ec || !entry.is_regular_file(ec)) {
            continue;
        }
        const auto ext = entry.path().extension();
        if (ext == ".tmp") {
            std::filesystem::remove(entry.path(), ec);
            continue;
        }
        const auto sz = entry.file_size(ec);
        if (ec) {
            continue;
        }
        const auto mt = entry.last_write_time(ec);
        if (ec) {
            continue;
        }
        total += sz;
        items.push_back({entry.path(), sz, mt});
    }
    if (total <= kMaxCacheBytes) {
        return;
    }
    std::ranges::sort(items, [](const Item& a, const Item& b) { return a.mtime < b.mtime; });
    for (const auto& item : items) {
        if (total <= kTrimTargetBytes) {
            break;
        }
        std::filesystem::remove(item.path, ec);
        if (!ec) {
            total -= item.size;
        }
    }
}

bool decode(const std::string& encoded, int maxWidth, Decoded& out) {
    AImageDecoder* decoder = nullptr;
    if (AImageDecoder_createFromBuffer(encoded.data(), encoded.size(), &decoder) !=
        ANDROID_IMAGE_DECODER_SUCCESS) {
        return false;
    }
    const AImageDecoderHeaderInfo* info = AImageDecoder_getHeaderInfo(decoder);
    const std::int32_t sourceWidth = AImageDecoderHeaderInfo_getWidth(info);
    const std::int32_t sourceHeight = AImageDecoderHeaderInfo_getHeight(info);
    out.width = std::min(sourceWidth, maxWidth);
    out.height = sourceHeight * out.width / std::max(sourceWidth, 1);

    AImageDecoder_setAndroidBitmapFormat(decoder, ANDROID_BITMAP_FORMAT_RGBA_8888);
    AImageDecoder_setTargetSize(decoder, out.width, out.height);
    const std::size_t stride = AImageDecoder_getMinimumStride(decoder);
    out.pixels.resize(stride * static_cast<std::size_t>(out.height));
    const bool ok = AImageDecoder_decodeImage(decoder, out.pixels.data(), stride,
                                              out.pixels.size()) == ANDROID_IMAGE_DECODER_SUCCESS;
    AImageDecoder_delete(decoder);
    if (!ok || stride != static_cast<std::size_t>(out.width) * 4) {
        return false;
    }
    if (out.width > 8 && out.height > 8) {
        const int yStart = out.height * 14 / 100;
        const int yEnd = out.height * 86 / 100;
        const int xStart = out.width * 6 / 100;
        const int xEnd = out.width * 94 / 100;
        const int step = std::max(1, out.width / 24);
        double sumR = 0.0;
        double sumG = 0.0;
        double sumB = 0.0;
        double totalWeight = 0.0;
        for (int y = yStart; y < yEnd; y += step) {
            const std::size_t row = static_cast<std::size_t>(y) * stride;
            for (int x = xStart; x < xEnd; x += step) {
                const std::size_t idx = row + static_cast<std::size_t>(x) * 4;
                const float r = static_cast<float>(out.pixels[idx]) / 255.0f;
                const float g = static_cast<float>(out.pixels[idx + 1]) / 255.0f;
                const float b = static_cast<float>(out.pixels[idx + 2]) / 255.0f;
                const float mx = std::max({r, g, b});
                const float mn = std::min({r, g, b});
                const float l = (mx + mn) * 0.5f;
                const float d = mx - mn;
                const float s = d <= 0.0001f ? 0.0f : d / (1.0f - std::abs(2.0f * l - 1.0f));
                const float mid = 1.0f - std::abs(l - 0.5f) * 2.0f;
                const double w =
                    (l < 0.06f || l > 0.97f) ? 0.02 : (0.12 + static_cast<double>(s * mid));
                sumR += static_cast<double>(out.pixels[idx]) * w;
                sumG += static_cast<double>(out.pixels[idx + 1]) * w;
                sumB += static_cast<double>(out.pixels[idx + 2]) * w;
                totalWeight += w;
            }
        }
        if (totalWeight > 0.0) {
            const float rf = static_cast<float>(sumR / totalWeight) / 255.0f;
            const float gf = static_cast<float>(sumG / totalWeight) / 255.0f;
            const float bf = static_cast<float>(sumB / totalWeight) / 255.0f;
            const float mx = std::max({rf, gf, bf});
            const float mn = std::min({rf, gf, bf});
            float l = (mx + mn) * 0.5f;
            const float d = mx - mn;
            float s = d <= 0.0001f ? 0.0f : d / (1.0f - std::abs(2.0f * l - 1.0f));
            float h = 0.0f;
            if (d > 0.0001f) {
                if (mx == rf) {
                    h = (gf - bf) / d + (gf < bf ? 6.0f : 0.0f);
                } else if (mx == gf) {
                    h = (bf - rf) / d + 2.0f;
                } else {
                    h = (rf - gf) / d + 4.0f;
                }
                h /= 6.0f;
            }
            s = std::min(s * 1.35f, 0.90f);
            l = std::clamp(l, 0.28f, 0.44f);
            const float q = l < 0.5f ? l * (1.0f + s) : l + s - l * s;
            const float p2 = 2.0f * l - q;
            const auto hue2rgb = [&](float t) -> float {
                if (t < 0.0f) t += 1.0f;
                if (t > 1.0f) t -= 1.0f;
                if (t < 1.0f / 6.0f) return p2 + (q - p2) * 6.0f * t;
                if (t < 0.5f) return q;
                if (t < 2.0f / 3.0f) return p2 + (q - p2) * (2.0f / 3.0f - t) * 6.0f;
                return p2;
            };
            const float outR = s <= 0.0001f ? l : hue2rgb(h + 1.0f / 3.0f);
            const float outG = s <= 0.0001f ? l : hue2rgb(h);
            const float outB = s <= 0.0001f ? l : hue2rgb(h - 1.0f / 3.0f);
            out.ambientColor = IM_COL32(static_cast<int>(std::clamp(outR * 255.0f, 0.0f, 255.0f)),
                                        static_cast<int>(std::clamp(outG * 255.0f, 0.0f, 255.0f)),
                                        static_cast<int>(std::clamp(outB * 255.0f, 0.0f, 255.0f)),
                                        255);
        }
    }
    return true;
}

} // namespace

std::string thumbnailUrl(std::string_view videoId) {
    std::string url(kThumbnailPrefix);
    url += videoId;
    url += kThumbnailSuffix;
    return url;
}

std::string avatarUrl(std::string_view url, int pixels) {
    const auto at = url.rfind(kAvatarSizeMarker);
    if (at == std::string_view::npos) {
        return std::string(url);
    }
    auto end = at + kAvatarSizeMarker.size();
    while (end < url.size() && url[end] >= '0' && url[end] <= '9') {
        ++end;
    }
    std::string result(url.substr(0, at + kAvatarSizeMarker.size()));
    result += std::to_string(pixels);
    result += url.substr(end);
    return result;
}

Thumbnails::Thumbnails(const http::Client& http, TaskQueue& tasks, int decodeWidth,
                       std::size_t capacity, std::filesystem::path cacheDir)
    : m_http(http)
    , m_tasks(tasks)
    , m_decodeWidth(decodeWidth)
    , m_capacity(capacity)
    , m_cacheDir(std::move(cacheDir)) {
    if (!m_cacheDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(m_cacheDir, ec);
        m_diskWorkers.reserve(kDiskWorkerCount);
        for (std::size_t i = 0; i < kDiskWorkerCount; ++i) {
            m_diskWorkers.emplace_back([this] { diskWorkerLoop(); });
        }
        enqueueDisk([dir = m_cacheDir] { pruneCache(dir); });
    }
}

Thumbnails::~Thumbnails() {
    {
        const std::scoped_lock lock(m_diskMutex);
        m_stopping = true;
    }
    m_diskCv.notify_all();
    for (auto& worker : m_diskWorkers) {
        worker.join();
    }
    for (auto& [url, entry] : m_entries) {
        entry.cancelled->store(true);
        glDeleteTextures(1, &entry.texture.id);
    }
}

void Thumbnails::enqueueDisk(std::function<void()> task) {
    {
        const std::scoped_lock lock(m_diskMutex);
        m_diskQueue.push_back(std::move(task));
    }
    m_diskCv.notify_one();
}

void Thumbnails::diskWorkerLoop() {
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock lock(m_diskMutex);
            m_diskCv.wait(lock, [this] { return m_stopping || !m_diskQueue.empty(); });
            if (m_stopping && m_diskQueue.empty()) {
                return;
            }
            // LIFO: serve the images most recently visible on screen first.
            task = std::move(m_diskQueue.back());
            m_diskQueue.pop_back();
        }
        task();
    }
}

void Thumbnails::beginFrame() {
    ++m_frame;
    // The images on screen most recently first, a few per frame.
    for (int uploaded = 0; uploaded < kUploadsPerFrame && !m_decoded.empty(); ++uploaded) {
        const auto lastUsed = [&](const auto& pending) {
            const auto entry = m_entries.find(pending.first);
            return entry == m_entries.end() ? 0 : entry->second.lastUsedFrame;
        };
        const auto next = std::ranges::max_element(
            m_decoded, [&](const auto& a, const auto& b) { return lastUsed(a) < lastUsed(b); });
        upload(next->first, *next->second);
        m_decoded.erase(next);
    }
    for (auto& [url, entry] : m_entries) {
        if (entry.texture.id == 0 && m_frame - entry.lastUsedFrame > kAbandonAfterFrames) {
            entry.cancelled->store(true);
        }
    }
    std::erase_if(m_entries, [](const auto& item) {
        return item.second.texture.id == 0 && item.second.cancelled->load();
    });
    evict();
}

const Texture* Thumbnails::get(const std::string& url, int maxWidth) {
    if (url.empty()) {
        return nullptr;
    }
    auto [found, inserted] = m_entries.try_emplace(url);
    Entry& entry = found->second;
    entry.lastUsedFrame = m_frame;
    if (!inserted) {
        return entry.texture.id != 0 ? &entry.texture : nullptr;
    }

    entry.cancelled = std::make_shared<std::atomic<bool>>(false);
    const int width = maxWidth > 0 ? maxWidth : m_decodeWidth;
    auto cancelled = entry.cancelled;
    auto alive = std::weak_ptr(m_alive);

    auto fetchFromNetwork = [this, url, cancelled, alive, width, cacheDir = m_cacheDir,
                             &http = m_http, &tasks = m_tasks] {
        if (cancelled->load()) {
            return;
        }
        auto response = http.send({.url = url});
        if (!response || !response->ok() || cancelled->load()) {
            return;
        }
        std::string encoded = std::move(response->body);
        if (!cacheDir.empty()) {
            writeFileAtomic(cachePathForUrl(cacheDir, url), encoded);
        }
        if (cancelled->load()) {
            return;
        }
        auto decoded = std::make_shared<Decoded>();
        if (!decode(encoded, width, *decoded)) {
            return;
        }
        tasks.post([this, url, alive, decoded] {
            if (!alive.expired()) {
                m_decoded.emplace_back(url, decoded);
            }
        });
    };

    if (!m_diskWorkers.empty()) {
        enqueueDisk([this, url, cancelled, alive, width, cacheDir = m_cacheDir,
                     &tasks = m_tasks, fetchFromNetwork = std::move(fetchFromNetwork)]() mutable {
            if (cancelled->load()) {
                return;
            }
            const auto cachePath = cachePathForUrl(cacheDir, url);
            std::string encoded;
            if (readFile(cachePath, encoded)) {
                auto decoded = std::make_shared<Decoded>();
                if (decode(encoded, width, *decoded)) {
                    tasks.post([this, url, alive, decoded] {
                        if (!alive.expired()) {
                            m_decoded.emplace_back(url, decoded);
                        }
                    });
                    return;
                }
                std::error_code ec;
                std::filesystem::remove(cachePath, ec);
            }
            if (!cancelled->load()) {
                tasks.run(std::move(fetchFromNetwork));
            }
        });
    } else {
        m_tasks.run(std::move(fetchFromNetwork));
    }
    return nullptr;
}

void Thumbnails::upload(const std::string& url, const Decoded& decoded) {
    // The entry may have been abandoned and re-requested, and the retry already landed.
    const auto target = m_entries.find(url);
    if (target == m_entries.end() || target->second.texture.id != 0) {
        return;
    }
    Texture& texture = target->second.texture;
    glGenTextures(1, &texture.id);
    glBindTexture(GL_TEXTURE_2D, texture.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, decoded.width, decoded.height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, decoded.pixels.data());
    texture.width = decoded.width;
    texture.height = decoded.height;
    texture.ambientColor = decoded.ambientColor;
    texture.readyAt = std::chrono::steady_clock::now();
}

void Thumbnails::evict() {
    std::size_t loaded = 0;
    for (const auto& [url, entry] : m_entries) {
        loaded += entry.texture.id != 0 ? 1 : 0;
    }
    while (loaded > m_capacity) {
        auto oldest = m_entries.end();
        for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
            if (it->second.texture.id != 0 && it->second.lastUsedFrame != m_frame &&
                (oldest == m_entries.end() ||
                 it->second.lastUsedFrame < oldest->second.lastUsedFrame)) {
                oldest = it;
            }
        }
        if (oldest == m_entries.end()) {
            return; // Everything loaded is on screen.
        }
        glDeleteTextures(1, &oldest->second.texture.id);
        m_entries.erase(oldest);
        --loaded;
    }
}

} // namespace sloptube::app
