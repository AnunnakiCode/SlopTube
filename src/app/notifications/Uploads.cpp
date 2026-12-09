#include "app/notifications/Uploads.hpp"

#include "app/DataFiles.hpp"
#include "app/platform/Platform.hpp"
#include "core/auth/Session.hpp"
#include "core/http/Client.hpp"

#include <android/log.h>

#include <algorithm>
#include <ctime>
#include <fstream>
#include <unordered_set>

namespace sloptube::app {
namespace {

// More at once is a flood, not news.
constexpr std::size_t kMaxNotified = 5;
// Ids remembered across checks: far more than one feed page holds.
constexpr std::size_t kRemembered = 500;

std::vector<std::string> readLines(const std::filesystem::path& path) {
    std::vector<std::string> lines;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty()) {
            lines.push_back(std::move(line));
        }
    }
    return lines;
}

void writeStatus(const std::filesystem::path& dataDirectory, const std::string& detail) {
    std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    char timeBuf[16]{};
    std::strftime(timeBuf, sizeof(timeBuf), "%H:%M", &tm);
    std::ofstream out(dataDirectory / "uploads_status.txt", std::ios::trunc);
    out << timeBuf << " — " << detail << '\n';
}

} // namespace

std::vector<Upload> newUploads(const std::filesystem::path& dataDirectory,
                               innertube::Locale locale) {
    std::string youtubeCookies;
    if (std::ifstream cookieIn(dataDirectory / "youtube_cookies.txt"); cookieIn) {
        std::getline(cookieIn, youtubeCookies, '\0');
    }

    // A copy of the session: a token refreshed here is saved there, so the app's file is never
    // written by two processes, nor overwritten with what the app changed meanwhile.
    const std::filesystem::path sessionCopy = dataDirectory / kUploadsSessionFile;
    std::error_code error;
    std::filesystem::copy_file(dataDirectory / kSessionFile, sessionCopy,
                               std::filesystem::copy_options::overwrite_existing, error);

    const http::Client http({.caPath = std::string(Platform::trustedCertificates())});
    auth::Session session(http, sessionCopy);
    if (!session.signedIn() && youtubeCookies.empty()) {
        __android_log_print(ANDROID_LOG_INFO, "SlopTubeUploads", "not signed in and no cookies");
        writeStatus(dataDirectory, "sin sesión ni cookies");
        return {};
    }

    innertube::Api api(http, session, std::move(locale));
    auto page = api.feed(innertube::Feed::Subscriptions, youtubeCookies);
    if (!page) {
        __android_log_print(ANDROID_LOG_WARN, "SlopTubeUploads", "feed failed: %s",
                            page.error().message.c_str());
        writeStatus(dataDirectory, "error al consultar feed");
        return {};
    }

    const std::filesystem::path seenFile = dataDirectory / kNotifiedFile;
    const bool firstCheck = !std::filesystem::exists(seenFile, error);
    std::vector<std::string> seen = readLines(seenFile);
    const std::unordered_set<std::string> known(seen.begin(), seen.end());

    std::vector<Upload> uploads;
    for (const innertube::Item& item : page->items) {
        if ((item.kind != innertube::ItemKind::Video && item.kind != innertube::ItemKind::Live) ||
            known.contains(item.id)) {
            continue;
        }
        seen.push_back(item.id);
        if (!firstCheck && uploads.size() < kMaxNotified) {
            uploads.push_back({.videoId = item.id, .title = item.title, .channel = item.channel});
        }
    }
    if (seen.size() > kRemembered) {
        seen.erase(seen.begin(), seen.end() - static_cast<std::ptrdiff_t>(kRemembered));
    }
    std::ofstream out(seenFile, std::ios::trunc);
    for (const std::string& id : seen) {
        out << id << '\n';
    }
    writeStatus(dataDirectory,
                "feed: " + std::to_string(page->items.size()) +
                    ", nuevos: " + std::to_string(uploads.size()));
    __android_log_print(ANDROID_LOG_INFO, "SlopTubeUploads",
                        "feed=%zu cookies=%zu first=%d new=%zu",
                        page->items.size(), youtubeCookies.size(), firstCheck ? 1 : 0,
                        uploads.size());
    return uploads;
}

} // namespace sloptube::app
