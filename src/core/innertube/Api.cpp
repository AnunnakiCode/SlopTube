#include "core/innertube/Api.hpp"

#include "core/auth/Session.hpp"
#include "core/http/Client.hpp"
#include "core/innertube/Parser.hpp"
#include "core/util/Protobuf.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <ctime>
#include <utility>
#include <vector>
#include <random>
#include <android/log.h>

namespace sloptube::innertube {
namespace {

constexpr std::string_view kBaseUrl = "https://youtubei.googleapis.com/youtubei/v1/";
constexpr std::string_view kQuery = "?prettyPrint=false";

constexpr std::array<std::string_view, 20> kEndpointPaths{
    "browse",
    "next",
    "player",
    "search",
    "like/like",
    "like/dislike",
    "like/removelike",
    "subscription/subscribe",
    "subscription/unsubscribe",
    "comment/create_comment",
    "comment/create_comment_reply",
    "comment/perform_comment_action",
    "account/accounts_list",
    "playlist/get_add_to_playlist",
    "browse/edit_playlist",
    "playlist/create",
    "reel/reel_watch_sequence",
    "browse",
    "live_chat/get_live_chat",
    "navigation/resolve_url",
};
static_assert(kEndpointPaths.size() == std::to_underlying(Endpoint::ResolveUrl) + 1);

constexpr std::string_view kAddVideoAction = "ACTION_ADD_VIDEO";
constexpr std::string_view kRemoveVideoAction = "ACTION_REMOVE_VIDEO_BY_VIDEO_ID";

constexpr std::array<Endpoint, 3> kRatingEndpoints{
    Endpoint::RemoveLike,
    Endpoint::Like,
    Endpoint::Dislike,
};

constexpr std::string_view kAccountsRequestType = "ACCOUNTS_LIST_REQUEST_TYPE_CHANNEL_SWITCHER";

// Comment params are protobuf messages (field numbers as the web client encodes them).
namespace comment_params {
constexpr std::uint32_t kVideoId = 2;
constexpr std::uint32_t kCommentId = 4;
constexpr std::uint32_t kOptions = 5;
constexpr std::uint32_t kOptionsIndex = 1;
constexpr std::uint32_t kVariant = 10;
constexpr std::uint64_t kVariantValue = 7;

constexpr std::uint32_t kActionType = 1;
constexpr std::uint32_t kActionSurface = 2;
constexpr std::uint32_t kActionCommentId = 3;
constexpr std::uint32_t kActionVideoId = 5;
constexpr std::uint64_t kActionSurfaceValue = 2;
// Indexed by Rating: clearing a vote, like, dislike.
constexpr std::array<std::uint64_t, 3> kActionTypes{6, 5, 4};
} // namespace comment_params

constexpr std::string_view kFailedAction = "STATUS_FAILED";
constexpr std::string_view kSucceeded = "STATUS_SUCCEEDED";

constexpr std::array<std::string_view, 5> kFeedBrowseIds{
    "FEwhat_to_watch", "FEsubscriptions", "FEhistory", "FEplaylist_aggregation", "FEchannels",
};
static_assert(kFeedBrowseIds.size() == std::to_underlying(Feed::Channels) + 1);

// Search filter selecting Shorts; with an empty query the server picks them for the user. The TV
// client now mixes long videos in and gives a single page, so only its shorts are kept, and the
// first one seeds the Shorts sequence (MWEB), which continues without end like the official
// Shorts tab.
constexpr std::string_view kShortsSearchParams = "EgIQCQ==";

// Sequence parameters, as the official web client sends them: the seed short, then constant
// options.
namespace reel_params {
constexpr std::uint32_t kVideoId = 1;
constexpr std::uint32_t kOptions = 5;
constexpr std::uint32_t kOptionsSurface = 3;
constexpr std::uint64_t kOptionsSurfaceValue = 5;
constexpr std::uint32_t kPageSize = 10;
constexpr std::uint64_t kPageSizeValue = 25;
constexpr std::uint32_t kFlags = 13;
constexpr std::uint64_t kFlagsValue = 0;
} // namespace reel_params

std::string reelSequenceParams(std::string_view seedVideoId) {
    using namespace reel_params;
    protobuf::Writer options;
    options.varint(kOptionsSurface, kOptionsSurfaceValue);
    protobuf::Writer params;
    params.bytes(kVideoId, seedVideoId)
        .message(kOptions, options)
        .varint(kPageSize, kPageSizeValue)
        .varint(kFlags, kFlagsValue);
    return protobuf::base64Url(params.data());
}

// The channel's search tab, queried for nothing: the smallest page (about 30 KB, against
// several hundred for the home tab) that still carries the header with the avatar.
constexpr std::string_view kChannelSearchTabParams = "EgZzZWFyY2jyBgQKAloA";

// A channel's posts tab (MWEB: about 20 KB without posts, 70-150 KB for its latest 10).
constexpr std::string_view kPostsTabParams = "EgVwb3N0c_IGBAoCSgA%3D";
// Home feed posts: a handful of channels, the newest few posts of each, so the requests stay
// few and run once in the background.
constexpr std::size_t kPostChannels = 16;
constexpr std::size_t kPostsPerChannel = 2;

// Search filter params (field numbers and values of the web client's filter menu): sort, then a
// message of filters.
namespace search_params {
constexpr std::uint32_t kSort = 1;
constexpr std::uint64_t kSortPopular = 3;
constexpr std::uint32_t kFilters = 2;
constexpr std::uint32_t kDate = 1;
constexpr std::uint32_t kType = 2;
constexpr std::uint32_t kDuration = 3;
constexpr std::uint32_t kHd = 4;
constexpr std::uint32_t kSubtitles = 5;
constexpr std::uint32_t kCreativeCommons = 6;
constexpr std::uint32_t kThreeD = 7;
constexpr std::uint32_t kLive = 8;
constexpr std::uint32_t kPurchased = 9;
constexpr std::uint32_t kFourK = 14;
constexpr std::uint32_t kThreeSixty = 15;
constexpr std::uint32_t kLocation = 23;
constexpr std::uint32_t kHdr = 25;
constexpr std::uint32_t kVr180 = 26;
// Indexed by the enums; 0 leaves the filter out.
constexpr std::array<std::uint64_t, 6> kDates{0, 1, 2, 3, 4, 5};
constexpr std::array<std::uint64_t, 6> kTypes{0, 1, 9, 2, 3, 4};
constexpr std::array<std::uint64_t, 4> kDurations{0, 4, 5, 2};
} // namespace search_params

std::string searchParams(const SearchFilters& filters) {
    using namespace search_params;
    protobuf::Writer inner;
    const auto add = [&](std::uint32_t field, std::uint64_t value) {
        if (value != 0) {
            inner.varint(field, value);
        }
    };
    add(kDate, kDates[std::to_underlying(filters.date)]);
    add(kType, kTypes[std::to_underlying(filters.type)]);
    add(kDuration, kDurations[std::to_underlying(filters.duration)]);
    add(kHd, filters.hd ? 1 : 0);
    add(kSubtitles, filters.subtitles ? 1 : 0);
    add(kLive, filters.live ? 1 : 0);
    add(kFourK, filters.fourK ? 1 : 0);
    add(kCreativeCommons, filters.creativeCommons ? 1 : 0);
    add(kThreeSixty, filters.threeSixty ? 1 : 0);
    add(kVr180, filters.vr180 ? 1 : 0);
    add(kThreeD, filters.threeD ? 1 : 0);
    add(kHdr, filters.hdr ? 1 : 0);
    add(kLocation, filters.location ? 1 : 0);
    add(kPurchased, filters.purchased ? 1 : 0);
    protobuf::Writer params;
    if (filters.popular) {
        params.varint(kSort, kSortPopular);
    }
    if (!inner.data().empty()) {
        params.message(kFilters, inner);
    }
    return protobuf::base64(params.data());
}

// Search completions via client=firefox: compact plain JSON array without JSONP.
constexpr std::string_view kSuggestionsUrl =
    "https://suggestqueries.google.com/complete/search?client=firefox&ds=yt&oe=utf-8";

std::string percentEncoded(std::string_view text) {
    constexpr std::string_view kHex = "0123456789ABCDEF";
    std::string out;
    for (const char ch : text) {
        const auto byte = static_cast<unsigned char>(ch);
        if (std::isalnum(byte) != 0 || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out += ch;
        } else {
            out += '%';
            out += kHex[byte >> 4];
            out += kHex[byte & 0x0F];
        }
    }
    return out;
}

// A channel's tabs (MWEB), as its home tab links to them; the same for every channel.
constexpr std::array<std::string_view, 4> kChannelTabParams{
    "EgZ2aWRlb3PyBgQKAjoA",
    "EgZzaG9ydHPyBgUKA5oBAA%3D%3D",
    "EgdzdHJlYW1z8gYECgJ6AA%3D%3D",
    "EglwbGF5bGlzdHPyBgoKCEIGCgIQaCIA",
};
static_assert(kChannelTabParams.size() == std::to_underlying(ChannelTab::Playlists) + 1);

// Live chat token: a message holding, URL-escaped, the base64 of the stream's ids, plus options
// (as the web client's own token decodes).
namespace chat_params {
constexpr std::uint32_t kRoot = 119693434;
constexpr std::uint32_t kStream = 3;
constexpr std::uint32_t kVideoIds = 1;
constexpr std::uint32_t kVideoIdsInner = 5;
constexpr std::uint32_t kChannelId = 1;
constexpr std::uint32_t kVideoId = 2;
constexpr std::uint32_t kVideo = 3;
constexpr std::uint32_t kVideoField = 48687757;
constexpr std::uint32_t kVideoFieldId = 1;
constexpr std::uint32_t kStreamFlag = 4;
constexpr std::uint32_t kFlag = 6;
constexpr std::uint32_t kView = 16;
constexpr std::uint32_t kViewMode = 1;
constexpr std::uint64_t kAllMessages = 1; // Rather than "Top chat" (4).
constexpr std::uint32_t kViewOption = 3;
constexpr std::uint64_t kViewOptionValue = 2;
} // namespace chat_params

// Browse ids of a playlist page are the playlist id with this prefix.
constexpr std::string_view kPlaylistBrowsePrefix = "VL";

// Metadata uses the TV client: its responses are compact JSON and it accepts the OAuth token.
constexpr ClientKind kMetadataClient = ClientKind::Tv;

// Of the clients with fully downloadable streams, only Android lists subtitle tracks, and their
// timedtext addresses work without a proof-of-origin token.
constexpr ClientKind kCaptionsClient = ClientKind::Android;
// VISIONOS, MWEB and TV send no storyboards; Android and iOS do.
constexpr ClientKind kStoryboardClient = ClientKind::Android;

// Endpoints that only read, so a stalled request can be sent again; actions never are.
constexpr bool isRead(Endpoint endpoint) {
    switch (endpoint) {
    case Endpoint::Browse:
    case Endpoint::Next:
    case Endpoint::Player:
    case Endpoint::Search:
    case Endpoint::Accounts:
    case Endpoint::AddToPlaylistOptions:
    case Endpoint::ReelSequence:
    case Endpoint::ChannelTab:
    case Endpoint::LiveChat:
    case Endpoint::ResolveUrl:
        return true;
    default:
        return false;
    }
}

json::Writer openBody() {
    json::Writer body;
    body.beginObject();
    return body;
}

Result<std::string> tvSignatureTimestamp(const http::Client& http) {
    const auto fetch = [&](std::string url) -> std::string {
        http::Request request{
            .method = http::Method::Get,
            .url = std::move(url),
            .headers = {"User-Agent: " + userAgent(ClientKind::Tv)},
            .retryOnStall = true,
        };

        auto response = http.send(request);
        if (!response || !response->ok()) {
            return {};
        }

        return response->body;
    };

    const std::string page = fetch("https://www.youtube.com/tv");

    if (page.empty()) {
        return fail("TV player: could not load YouTube TV page");
    }

    std::size_t search = 0;

    while ((search = page.find("/s/player/", search)) != std::string::npos) {
        const auto end = page.find(".js", search);

        if (end == std::string::npos || end - search > 200) {
            search += 10;
            continue;
        }

        const std::string path = page.substr(search, end + 3 - search);

        if (path.find("tv-player") == std::string::npos) {
            search = end + 3;
            continue;
        }

        std::string url = "https://www.youtube.com" + path;
        const std::string javascript = fetch(std::move(url));

        const auto key = javascript.find("signatureTimestamp");

        if (key != std::string::npos) {
            const auto colon = javascript.find(':', key);

            if (colon != std::string::npos) {
                auto start = javascript.find_first_of("0123456789", colon);

                if (start != std::string::npos && start - colon < 10) {
                    auto finish = start;

                    while (finish < javascript.size() &&
                           std::isdigit(static_cast<unsigned char>(javascript[finish]))) {
                        ++finish;
                    }

                    if (finish > start) {
                        return javascript.substr(start, finish - start);
                    }
                }
            }
        }

        search = end + 3;
    }

    return fail("TV player: signatureTimestamp not found");
}

std::string_view extractInitialJson(std::string_view html, std::string_view marker) {
    auto pos = html.find(marker);
    while (pos != std::string_view::npos) {
        auto brace = html.find('{', pos + marker.size());
        if (brace == std::string_view::npos || brace - pos > 40) {
            pos = html.find(marker, pos + marker.size());
            continue;
        }
        int depth = 0;
        bool inString = false;
        bool escaped = false;
        for (std::size_t i = brace; i < html.size(); ++i) {
            const char ch = html[i];
            if (inString) {
                if (escaped) {
                    escaped = false;
                } else if (ch == '\\') {
                    escaped = true;
                } else if (ch == '"') {
                    inString = false;
                }
                continue;
            }
            if (ch == '"') {
                inString = true;
            } else if (ch == '{') {
                ++depth;
            } else if (ch == '}') {
                --depth;
                if (depth == 0) {
                    return html.substr(brace, i - brace + 1);
                }
            }
        }
        break;
    }
    return {};
}

std::string_view extractInitialPlayerResponse(std::string_view html) {
    return extractInitialJson(html, "ytInitialPlayerResponse");
}

std::string_view extractCookie(std::string_view cookies, std::string_view name) {
    while (!cookies.empty()) {
        const auto sep = cookies.find(';');
        auto part = cookies.substr(0, sep);
        while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) {
            part.remove_prefix(1);
        }
        const auto eq = part.find('=');
        if (eq != std::string_view::npos && part.substr(0, eq) == name) {
            auto val = part.substr(eq + 1);
            while (!val.empty() && (val.back() == ' ' || val.back() == '\t')) {
                val.remove_suffix(1);
            }
            return val;
        }
        if (sep == std::string_view::npos) {
            break;
        }
        cookies.remove_prefix(sep + 1);
    }
    return {};
}

std::string sha1Hex(std::string_view input) {
    constexpr auto rotl = [](std::uint32_t v, int bits) -> std::uint32_t {
        return (v << bits) | (v >> (32 - bits));
    };

    std::vector<std::uint8_t> msg(input.begin(), input.end());
    const std::uint64_t bitLen = static_cast<std::uint64_t>(msg.size()) * 8ULL;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) {
        msg.push_back(0x00);
    }
    for (int i = 7; i >= 0; --i) {
        msg.push_back(static_cast<std::uint8_t>((bitLen >> (i * 8)) & 0xFF));
    }

    std::uint32_t h0 = 0x67452301;
    std::uint32_t h1 = 0xEFCDAB89;
    std::uint32_t h2 = 0x98BADCFE;
    std::uint32_t h3 = 0x10325476;
    std::uint32_t h4 = 0xC3D2E1F0;

    for (std::size_t chunk = 0; chunk < msg.size(); chunk += 64) {
        std::array<std::uint32_t, 80> w{};
        for (int i = 0; i < 16; ++i) {
            const std::size_t idx = chunk + static_cast<std::size_t>(i) * 4;
            w[i] = (static_cast<std::uint32_t>(msg[idx]) << 24) |
                   (static_cast<std::uint32_t>(msg[idx + 1]) << 16) |
                   (static_cast<std::uint32_t>(msg[idx + 2]) << 8) |
                   static_cast<std::uint32_t>(msg[idx + 3]);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }

        std::uint32_t a = h0;
        std::uint32_t b = h1;
        std::uint32_t c = h2;
        std::uint32_t d = h3;
        std::uint32_t e = h4;

        for (int i = 0; i < 80; ++i) {
            std::uint32_t f = 0;
            std::uint32_t k = 0;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDC;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6;
            }
            const std::uint32_t temp = rotl(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = temp;
        }

        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }

    constexpr std::string_view kHex = "0123456789abcdef";
    std::string out;
    out.reserve(40);
    for (const std::uint32_t h : {h0, h1, h2, h3, h4}) {
        for (int shift = 28; shift >= 0; shift -= 4) {
            out += kHex[(h >> shift) & 0xF];
        }
    }
    return out;
}

std::string sapisidAuthorization(std::string_view cookies,
                                 std::string_view origin = "https://www.youtube.com") {
    auto sapisid = extractCookie(cookies, "SAPISID");
    if (sapisid.empty()) {
        sapisid = extractCookie(cookies, "__Secure-3PAPISID");
    }
    if (sapisid.empty()) {
        return {};
    }
    const std::string ts = std::to_string(static_cast<long long>(std::time(nullptr)));
    const std::string digest = sha1Hex(ts + " " + std::string(sapisid) + " " + std::string(origin));
    return "SAPISIDHASH " + ts + "_" + digest;
}

std::string chipTextLower(json::Element node) {
    std::string out;
    if (const auto s = json::string(node, "/text/simpleText"); !s.empty()) {
        out = s;
    } else {
        simdjson::dom::array runs;
        if (!node.at_pointer("/text/runs").get_array().get(runs)) {
            for (const auto run : runs) {
                out += json::string(run, "/text");
            }
        }
    }
    std::ranges::transform(out, out.begin(),
                           [](char ch) { return ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch; });
    return out;
}

} // namespace

Api::Api(const http::Client& http, auth::Session& session, Locale locale)
    : m_http(http)
    , m_session(session)
    , m_locale(std::move(locale)) {}

Result<Page> Api::feed(Feed feed, std::string_view youtubeCookies) {
    if ((feed == Feed::Subscriptions || feed == Feed::Home) && !youtubeCookies.empty()) {
        // BilaiTube's exact WEB desktop InnerTube request for FEsubscriptions.
        constexpr std::string_view kWebVersion = "2.20260708.00.00";
        auto body = openBody();
        body.beginObject("context")
            .beginObject("client")
            .field("hl", m_locale.language)
            .field("gl", m_locale.region)
            .field("clientName", "WEB")
            .field("clientVersion", kWebVersion)
            .field("originalUrl", "https://www.youtube.com")
            .field("platform", "DESKTOP")
            .field("utcOffsetMinutes", std::int64_t{0})
            .endObject()
            .beginObject("request")
            .beginArray("internalExperimentFlags")
            .endArray()
            .field("useSsl", true)
            .endObject()
            .beginObject("user")
            .field("lockedSafetyMode", false)
            .endObject()
            .endObject()
            .field("browseId", kFeedBrowseIds[std::to_underlying(feed)])
            .endObject();

        http::Request request{
            .method = http::Method::Post,
            .url = "https://www.youtube.com/youtubei/v1/browse?prettyPrint=false",
            .headers =
                {
                    std::string(http::kJsonContentType),
                    "Origin: https://www.youtube.com",
                    "Referer: https://www.youtube.com",
                    "X-Origin: https://www.youtube.com",
                    "X-YouTube-Client-Name: 1",
                    "X-YouTube-Client-Version: " + std::string(kWebVersion),
                    "DNT: 1",
                    "Cookie: " + std::string(youtubeCookies),
                },
            .body = body.take(),
            .retryOnStall = true,
        };
        if (const auto auth = sapisidAuthorization(youtubeCookies); !auth.empty()) {
            request.headers.push_back("Authorization: " + auth);
        }
        Page webPage;
        if (auto response = m_http.send(request); response && response->ok()) {
            if (auto root = json::parse(response->body)) {
                webPage = parser::channelTab(*root, std::nullopt);
            }
        }
        __android_log_print(ANDROID_LOG_INFO, "SlopTubeSubs",
                            "BilaiTube WEB FEsubscriptions items=%zu cont=%s",
                            webPage.items.size(),
                            webPage.continuation.empty() ? "NO" : "YES");
        if (!webPage.items.empty()) {
            webPage.source = Endpoint::ChannelTab;
            return webPage;
        }
    }
    return browse(kFeedBrowseIds[std::to_underlying(feed)]);
}

Result<Page> Api::homeChip(std::string_view token, std::string_view youtubeCookies) {
    if (token.empty()) {
        return feed(Feed::Home, youtubeCookies);
    }
    Page cursor{.continuation = std::string(token), .source = Endpoint::ChannelTab};
    return continuation(cursor, youtubeCookies);
}

Result<Page> Api::subscriptions(int filter, std::string_view youtubeCookies, bool forceRefresh) {
    if (filter == 4) {
        return liveSubscriptions(youtubeCookies, forceRefresh);
    }
    auto checkSubsCache = [&](Page& out) -> bool {
        if (forceRefresh) {
            return false;
        }
        const std::scoped_lock lock(m_subsCacheMutex);
        const auto now = std::chrono::steady_clock::now();
        if (m_subsCacheReady && (now - m_cachedSubsAt) < std::chrono::minutes(3)) {
            out = m_cachedSubsPage;
            return true;
        }
        return false;
    };

    Page cached;
    if (checkSubsCache(cached)) {
        return cached;
    }

    const std::scoped_lock scanLock(m_subsScanMutex);
    if (checkSubsCache(cached)) {
        return cached;
    }

    auto page = feed(Feed::Subscriptions, youtubeCookies);
    if (!page) {
        const std::scoped_lock lock(m_subsCacheMutex);
        if (m_subsCacheReady && !m_cachedSubsPage.items.empty()) {
            return m_cachedSubsPage;
        }
        return page;
    }
    const int maxExtra = forceRefresh ? 1 : 3;
    for (int extra = 0; extra < maxExtra && !page->continuation.empty(); ++extra) {
        Page cursor{.continuation = page->continuation, .source = page->source};
        auto next = continuation(cursor, youtubeCookies);
        if (!next || next->items.empty()) {
            page->continuation.clear();
            break;
        }
        page->continuation = std::move(next->continuation);
        for (auto& item : next->items) {
            const bool seen = std::ranges::any_of(
                page->items, [&](const auto& existing) { return existing.id == item.id; });
            if (!seen) {
                page->items.push_back(std::move(item));
            }
        }
    }
    if (!page->items.empty()) {
        const std::scoped_lock lock(m_subsCacheMutex);
        if (forceRefresh && m_subsCacheReady) {
            for (auto& oldItem : m_cachedSubsPage.items) {
                const bool seen = std::ranges::any_of(
                    page->items, [&](const auto& existing) { return existing.id == oldItem.id; });
                if (!seen) {
                    page->items.push_back(std::move(oldItem));
                }
            }
        }
        m_cachedSubsPage = *page;
        m_subsCacheReady = true;
        m_cachedSubsAt = std::chrono::steady_clock::now();
    }
    return page;
}

Result<Page> Api::liveSubscriptions(std::string_view youtubeCookies, bool /*forceRefresh*/) {
    auto checkCache = [&](Page& out) -> bool {
        const std::scoped_lock lock(m_liveCacheMutex);
        const auto now = std::chrono::steady_clock::now();
        if (m_liveCacheReady && (now - m_cachedLiveAt) < std::chrono::minutes(10)) {
            out = m_cachedLivePage;
            return true;
        }
        return false;
    };

    Page cachedChannelLives;
    if (checkCache(cachedChannelLives)) {
        Page combined;
        if (auto base = feed(Feed::Subscriptions, youtubeCookies)) {
            combined = std::move(*base);
        }
        for (auto& item : cachedChannelLives.items) {
            const bool seen = std::ranges::any_of(combined.items, [&](const auto& existing) {
                return existing.id == item.id ||
                       (!item.title.empty() && existing.title == item.title &&
                        existing.channel == item.channel);
            });
            if (!seen) {
                combined.items.push_back(std::move(item));
            }
        }
        combined.continuation.clear();
        return combined;
    }

    const std::scoped_lock scanLock(m_liveScanMutex);
    if (checkCache(cachedChannelLives)) {
        Page combined;
        if (auto base = feed(Feed::Subscriptions, youtubeCookies)) {
            combined = std::move(*base);
        }
        for (auto& item : cachedChannelLives.items) {
            const bool seen = std::ranges::any_of(combined.items, [&](const auto& existing) {
                return existing.id == item.id ||
                       (!item.title.empty() && existing.title == item.title &&
                        existing.channel == item.channel);
            });
            if (!seen) {
                combined.items.push_back(std::move(item));
            }
        }
        combined.continuation.clear();
        return combined;
    }

    Page combined;
    if (auto base = feed(Feed::Subscriptions, youtubeCookies)) {
        combined = std::move(*base);
        for (int extra = 0; extra < 2 && !combined.continuation.empty(); ++extra) {
            Page cursor{.continuation = combined.continuation, .source = combined.source};
            auto next = continuation(cursor, youtubeCookies);
            if (!next || next->items.empty()) {
                combined.continuation.clear();
                break;
            }
            combined.continuation = std::move(next->continuation);
            for (auto& item : next->items) {
                const bool seen = std::ranges::any_of(
                    combined.items, [&](const auto& existing) { return existing.id == item.id; });
                if (!seen) {
                    combined.items.push_back(std::move(item));
                }
            }
        }
    }

    Page channelLivesOnly;
    std::vector<Item> allChannels;
    if (auto channels = feed(Feed::Channels); channels && !channels->items.empty()) {
        allChannels = std::move(channels->items);
        std::string chCont = std::move(channels->continuation);
        const Endpoint chSrc = channels->source;
        for (int cp = 0; cp < 4 && !chCont.empty() && allChannels.size() < 180; ++cp) {
            Page cursor{.continuation = chCont, .source = chSrc};
            auto nextCh = continuation(cursor);
            if (!nextCh || nextCh->items.empty()) {
                break;
            }
            chCont = std::move(nextCh->continuation);
            for (auto& c : nextCh->items) {
                allChannels.push_back(std::move(c));
            }
        }
    }
    if (!allChannels.empty()) {
        const std::size_t limit = std::min<std::size_t>(allChannels.size(), 180);
        std::atomic<std::size_t> nextIndex{0};
        std::mutex mergeMutex;
        const std::size_t workerCount = std::min<std::size_t>(10, limit);
        std::vector<std::thread> workers;
        workers.reserve(workerCount);
        for (std::size_t w = 0; w < workerCount; ++w) {
            workers.emplace_back([&] {
                constexpr std::string_view kWebVersion = "2.20260708.00.00";
                const std::string auth =
                    youtubeCookies.empty() ? std::string() : sapisidAuthorization(youtubeCookies);
                while (true) {
                    const std::size_t idx = nextIndex.fetch_add(1);
                    if (idx >= limit) {
                        break;
                    }
                    const auto& ch = allChannels[idx];
                    if (ch.id.empty()) {
                        continue;
                    }
                    Page streamsPage;
                    bool webOk = false;
                    if (!youtubeCookies.empty()) {
                        auto body = openBody();
                        body.beginObject("context")
                            .beginObject("client")
                            .field("hl", m_locale.language)
                            .field("gl", m_locale.region)
                            .field("clientName", "WEB")
                            .field("clientVersion", kWebVersion)
                            .field("originalUrl", "https://www.youtube.com")
                            .field("platform", "DESKTOP")
                            .field("utcOffsetMinutes", std::int64_t{0})
                            .endObject()
                            .beginObject("request")
                            .beginArray("internalExperimentFlags")
                            .endArray()
                            .field("useSsl", true)
                            .endObject()
                            .beginObject("user")
                            .field("lockedSafetyMode", false)
                            .endObject()
                            .endObject()
                            .field("browseId", ch.id)
                            .field("params", "EgdzdHJlYW1z8gYECgJ6AA==")
                            .endObject();

                        http::Request req{
                            .method = http::Method::Post,
                            .url = "https://www.youtube.com/youtubei/v1/browse?prettyPrint=false",
                            .headers =
                                {
                                    std::string(http::kJsonContentType),
                                    "Origin: https://www.youtube.com",
                                    "Referer: https://www.youtube.com",
                                    "X-Origin: https://www.youtube.com",
                                    "X-YouTube-Client-Name: 1",
                                    "X-YouTube-Client-Version: " + std::string(kWebVersion),
                                    "DNT: 1",
                                    "Cookie: " + std::string(youtubeCookies),
                                },
                            .body = body.take(),
                            .retryOnStall = true,
                        };
                        if (!auth.empty()) {
                            req.headers.push_back("Authorization: " + auth);
                        }
                        if (auto resp = m_http.send(req); resp && resp->ok()) {
                            if (auto root = json::parse(resp->body)) {
                                streamsPage = parser::channelTab(*root, std::nullopt);
                                webOk = true;
                            }
                        }
                    }
                    if (!webOk) {
                        if (auto fallback = channelTab(ch.id, ChannelTab::Live)) {
                            streamsPage = std::move(*fallback);
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    }
                    if (streamsPage.items.empty()) {
                        continue;
                    }
                    std::vector<Item> liveItems;
                    for (auto& item : streamsPage.items) {
                        if (item.kind != ItemKind::Live) {
                            continue;
                        }
                        if (item.channel.empty()) {
                            item.channel = ch.title;
                        }
                        if (item.channelId.empty()) {
                            item.channelId = ch.id;
                        }
                        if (item.avatar.empty()) {
                            item.avatar = ch.avatar;
                        }
                        liveItems.push_back(std::move(item));
                    }
                    if (!liveItems.empty()) {
                        const std::scoped_lock lock(mergeMutex);
                        for (auto& item : liveItems) {
                            channelLivesOnly.items.push_back(item);
                            const bool seen = std::ranges::any_of(
                                combined.items, [&](const auto& existing) {
                                    return existing.id == item.id ||
                                           (!item.title.empty() && existing.title == item.title &&
                                            existing.channel == item.channel);
                                });
                            if (!seen) {
                                combined.items.push_back(std::move(item));
                            }
                        }
                    }
                }
            });
        }
        for (auto& t : workers) {
            t.join();
        }
    }

    combined.continuation.clear();
    if (!allChannels.empty()) {
        const std::scoped_lock lock(m_liveCacheMutex);
        m_cachedLivePage = std::move(channelLivesOnly);
        m_liveCacheReady = true;
        m_cachedLiveAt = std::chrono::steady_clock::now();
    }
    return combined;
}
Result<Page> Api::search(std::string_view query, const SearchFilters& filters) {
    auto body = openBody();
    body.field("query", query);
    if (filters != SearchFilters{}) {
        body.field("params", searchParams(filters));
    }
    return pageRequest(Endpoint::Search, std::move(body));
}

Result<std::vector<std::string>> Api::searchSuggestions(std::string_view query,
                                                        const std::atomic<bool>* cancelled) {
    std::string url(kSuggestionsUrl);
    url += "&hl=" + percentEncoded(m_locale.language);
    url += "&gl=" + percentEncoded(m_locale.region);
    url += "&q=" + percentEncoded(query);
    auto response = m_http.send({.url = url, .retryOnStall = false, .cancelled = cancelled});
    if (!response) {
        return std::unexpected(response.error());
    }
    if (!response->ok()) {
        return fail("suggestions: HTTP " + std::to_string(response->status));
    }
    std::string& body = response->body;
    if (body.starts_with(")]}'")) {
        const auto nl = body.find('\n');
        if (nl != std::string::npos) {
            body.erase(0, nl + 1);
        }
    }
    auto root = json::parse(body);
    if (!root) {
        return std::unexpected(root.error());
    }
    // client=firefox: ["query", ["suggestion", ...]]
    // client=youtube: ["query", [["suggestion", 0, [...]], ...], {...}]
    std::vector<std::string> suggestions;
    simdjson::dom::array entries;
    if (!root->at_pointer("/1").get_array().get(entries)) {
        for (const auto entry : entries) {
            std::string_view direct;
            if (!entry.get_string().get(direct) && !direct.empty()) {
                suggestions.emplace_back(direct);
            } else if (auto text = json::string(entry, "/0"); !text.empty()) {
                suggestions.emplace_back(text);
            }
        }
    }
    return suggestions;
}

Result<Api::SyncedSearchHistory> Api::accountSearchHistory(std::string_view youtubeCookies) {
    if (youtubeCookies.empty() && !m_session.signedIn()) {
        return SyncedSearchHistory{};
    }
    auto parseSuggestList = [](std::string& body) -> Result<SyncedSearchHistory> {
        if (body.starts_with(")]}'")) {
            const auto nl = body.find('\n');
            if (nl != std::string::npos) {
                body.erase(0, nl + 1);
            }
        }
        const auto start = body.find('[');
        const auto end = body.rfind(']');
        if (start == std::string::npos || end == std::string::npos || end <= start) {
            return fail("search history: invalid payload");
        }
        if (start > 0 || end + 1 < body.size()) {
            body = body.substr(start, end - start + 1);
        }
        auto root = json::parse(body);
        if (!root) {
            return std::unexpected(root.error());
        }
        SyncedSearchHistory out;
        simdjson::dom::array entries;
        if (!root->at_pointer("/1").get_array().get(entries)) {
            for (const auto entry : entries) {
                std::string text;
                std::string_view direct;
                if (!entry.get_string().get(direct)) {
                    text = std::string(direct);
                } else {
                    text = json::string(entry, "/0");
                }
                if (!text.empty() && std::ranges::find(out.queries, text) == out.queries.end()) {
                    const auto du = json::string(entry, "/3/du");
                    if (du.empty()) {
                        continue; // Skip generic/trending prompts that are not personal search history.
                    }
                    out.deleteUrls.emplace(text, std::string(du));
                    out.queries.push_back(std::move(text));
                }
            }
        }
        return out;
    };
    const std::string querySuffix =
        "&ds=yt&xhr=t&q=&hl=" + percentEncoded(m_locale.language) + "&gl=" + percentEncoded(m_locale.region);
    if (!youtubeCookies.empty()) {
        http::Request req{
            .url = "https://suggestqueries-clients6.youtube.com/complete/search?client=youtube" + querySuffix,
            .headers =
                {
                    "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                    "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
                    "Cookie: " + std::string(youtubeCookies),
                },
            .retryOnStall = false,
        };
        if (auto response = m_http.send(req); response && response->ok()) {
            if (auto parsed = parseSuggestList(response->body); parsed && !parsed->queries.empty()) {
                __android_log_print(ANDROID_LOG_INFO, "SlopTubeSearchSync",
                                    "web cookies synced=%zu", parsed->queries.size());
                return parsed;
            }
        } else {
            __android_log_print(ANDROID_LOG_WARN, "SlopTubeSearchSync",
                                "web cookies failed status=%ld",
                                response ? response->status : -1L);
        }
    }
    if (m_session.signedIn()) {
        if (auto authorization = m_session.authorization(); authorization) {
            http::Request req{
                .url = "https://suggestqueries-clients6.youtube.com/complete/search?client=youtube-lr" + querySuffix,
                .headers =
                    {
                        "User-Agent: " + userAgent(ClientKind::Tv),
                        "Authorization: " + *authorization,
                    },
                .retryOnStall = false,
            };
            if (auto response = m_http.send(req); response && response->ok()) {
                return parseSuggestList(response->body);
            }
        }
    }
    return SyncedSearchHistory{};
}

void Api::deleteAccountSearch(std::string_view deleteUrl, std::string_view youtubeCookies) {
    if (deleteUrl.empty() || youtubeCookies.empty()) {
        return;
    }
    std::string url = deleteUrl.starts_with("http")
                          ? std::string(deleteUrl)
                          : "https://suggestqueries-clients6.youtube.com" + std::string(deleteUrl);
    http::Request req{
        .url = std::move(url),
        .headers =
            {
                "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
                "Cookie: " + std::string(youtubeCookies),
            },
        .retryOnStall = false,
    };
    (void)m_http.send(req);
}

Result<Page> Api::shorts(std::string_view youtubeCookies) {
    auto fillTitles = [&](Page& page) {
        std::erase_if(page.items, [&](Item& item) {
            if (!item.title.empty()) {
                return false;
            }
            auto details = openBody();
            details.field("videoId", item.id);
            auto player = checked(Endpoint::Player, ClientKind::Mweb, std::move(details));
            if (player) {
                bool crawlable = true;
                const bool hasCrawlable =
                    !(*player).at_pointer("/videoDetails/isCrawlable").get_bool().get(crawlable);
                if (json::boolean(*player, "/microformat/playerMicroformatRenderer/isUnlisted") ||
                    json::boolean(*player, "/videoDetails/isUnlisted") ||
                    (hasCrawlable && !crawlable)) {
                    return true;
                }
                parser::videoDetails(*player, item);
            }
            return false;
        });
    };

    if (!youtubeCookies.empty()) {
        // 1) Official authenticated WEB seedless Shorts feed.
        constexpr std::string_view kWebVersion = "2.20260708.00.00";
        auto body = openBody();
        body.beginObject("context")
            .beginObject("client")
            .field("hl", m_locale.language)
            .field("gl", m_locale.region)
            .field("clientName", "WEB")
            .field("clientVersion", kWebVersion)
            .field("originalUrl", "https://www.youtube.com/shorts")
            .field("platform", "DESKTOP")
            .field("utcOffsetMinutes", std::int64_t{0})
            .endObject()
            .beginObject("request")
            .beginArray("internalExperimentFlags")
            .endArray()
            .field("useSsl", true)
            .endObject()
            .beginObject("user")
            .field("lockedSafetyMode", false)
            .endObject()
            .endObject()
            .field("inputType", "REEL_WATCH_INPUT_TYPE_SEEDLESS")
            .endObject();

        http::Request request{
            .method = http::Method::Post,
            .url = "https://www.youtube.com/youtubei/v1/reel/reel_watch_sequence?prettyPrint=false",
            .headers =
                {
                    std::string(http::kJsonContentType),
                    "Origin: https://www.youtube.com",
                    "Referer: https://www.youtube.com/shorts",
                    "X-Origin: https://www.youtube.com",
                    "X-YouTube-Client-Name: 1",
                    "X-YouTube-Client-Version: " + std::string(kWebVersion),
                    "DNT: 1",
                    "Cookie: " + std::string(youtubeCookies),
                },
            .body = body.take(),
            .retryOnStall = true,
        };
        if (const auto auth = sapisidAuthorization(youtubeCookies); !auth.empty()) {
            request.headers.push_back("Authorization: " + auth);
        }
        if (auto response = m_http.send(request); response && response->ok()) {
            if (auto root = json::parse(response->body)) {
                Page page = parser::reelSequence(*root);
                fillTitles(page);
                if (!page.items.empty()) {
                    page.source = Endpoint::ReelSequence;
                    if (page.continuation.empty()) {
                        page.continuation = reelSequenceParams(page.items.back().id);
                    }
                    return page;
                }
            }
        }
    }

    // 2) Personalized Home / Subscriptions Shorts fallback when signed in.
    if (!youtubeCookies.empty() || m_session.signedIn()) {
        Page combined;
        if (auto home = feed(Feed::Home, youtubeCookies)) {
            for (auto& item : home->items) {
                if (item.kind == ItemKind::Short) {
                    combined.items.push_back(std::move(item));
                }
            }
        }
        if (combined.items.size() < 6) {
            if (auto subs = feed(Feed::Subscriptions, youtubeCookies)) {
                for (auto& item : subs->items) {
                    if (item.kind == ItemKind::Short) {
                        combined.items.push_back(std::move(item));
                    }
                }
            }
        }
        if (!combined.items.empty()) {
            combined.continuation = reelSequenceParams(combined.items.back().id);
            combined.source = Endpoint::ReelSequence;
            return combined;
        }
    }

    // 3) Signed-out / fallback search Shorts.
    auto body = openBody();
    body.field("query", "").field("params", kShortsSearchParams);
    auto page = pageRequest(Endpoint::Search, std::move(body));
    if (!page) {
        return page;
    }
    std::erase_if(page->items, [](const Item& item) { return item.kind != ItemKind::Short; });
    if (page->items.empty()) {
        return fail("search: no shorts");
    }
    page->continuation = reelSequenceParams(page->items.front().id);
    page->source = Endpoint::ReelSequence;
    return page;
}

Result<Page> Api::reelSequence(std::string_view token, std::string_view youtubeCookies) {
    Page page;
    bool loaded = false;
    if (!youtubeCookies.empty()) {
        constexpr std::string_view kWebVersion = "2.20260708.00.00";
        auto body = openBody();
        body.beginObject("context")
            .beginObject("client")
            .field("hl", m_locale.language)
            .field("gl", m_locale.region)
            .field("clientName", "WEB")
            .field("clientVersion", kWebVersion)
            .field("originalUrl", "https://www.youtube.com/shorts")
            .field("platform", "DESKTOP")
            .field("utcOffsetMinutes", std::int64_t{0})
            .endObject()
            .beginObject("request")
            .beginArray("internalExperimentFlags")
            .endArray()
            .field("useSsl", true)
            .endObject()
            .beginObject("user")
            .field("lockedSafetyMode", false)
            .endObject()
            .endObject()
            .field("sequenceParams", token)
            .endObject();

        http::Request request{
            .method = http::Method::Post,
            .url = "https://www.youtube.com/youtubei/v1/reel/reel_watch_sequence?prettyPrint=false",
            .headers =
                {
                    std::string(http::kJsonContentType),
                    "Origin: https://www.youtube.com",
                    "Referer: https://www.youtube.com/shorts",
                    "X-Origin: https://www.youtube.com",
                    "X-YouTube-Client-Name: 1",
                    "X-YouTube-Client-Version: " + std::string(kWebVersion),
                    "DNT: 1",
                    "Cookie: " + std::string(youtubeCookies),
                },
            .body = body.take(),
            .retryOnStall = true,
        };
        if (const auto auth = sapisidAuthorization(youtubeCookies); !auth.empty()) {
            request.headers.push_back("Authorization: " + auth);
        }
        if (auto response = m_http.send(request); response && response->ok()) {
            if (auto root = json::parse(response->body)) {
                page = parser::reelSequence(*root);
                loaded = !page.items.empty();
            }
        }
    }
    if (!loaded) {
        auto body = openBody();
        body.field("sequenceParams", token);
        auto root = checked(Endpoint::ReelSequence, ClientKind::Mweb, std::move(body));
        if (!root) {
            return std::unexpected(root.error());
        }
        page = parser::reelSequence(*root);
    }
    page.source = Endpoint::ReelSequence;
    // Sequence entries carry no title; the uploader's MWEB `player` (~13 KB) does. Shorts it
    // cannot describe are dropped.
    std::erase_if(page.items, [&](Item& item) {
        auto details = openBody();
        details.field("videoId", item.id);
        auto player = checked(Endpoint::Player, ClientKind::Mweb, std::move(details));
        if (player) {
            bool crawlable = true;
            const bool hasCrawlable =
                !(*player).at_pointer("/videoDetails/isCrawlable").get_bool().get(crawlable);
            if (json::boolean(*player, "/microformat/playerMicroformatRenderer/isUnlisted") ||
                json::boolean(*player, "/videoDetails/isUnlisted") ||
                (hasCrawlable && !crawlable)) {
                return true;
            }
            parser::videoDetails(*player, item);
        }
        return false;
    });
    if (page.continuation.empty() && !page.items.empty()) {
        page.continuation = reelSequenceParams(page.items.back().id);
    }
    return page;
}

Result<Page> Api::playlist(std::string_view playlistId) {
    std::string browseId(kPlaylistBrowsePrefix);
    browseId += playlistId;
    return browse(browseId);
}

Result<Page> Api::mix(std::string_view playlistId) {
    // Asked with the mix alone, `next` starts it: its "Up next" shelf is the queue.
    auto body = openBody();
    body.field("playlistId", playlistId);
    auto root = checked(Endpoint::Next, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    Page page = parser::mixQueue(*root);
    if (page.items.empty()) {
        return fail("mix: empty");
    }
    return page;
}

Result<Api::VoteCounts> Api::voteCounts(std::string_view videoId) {
    if (videoId.empty()) {
        return fail("votes: empty videoId");
    }
    std::string url = "https://returnyoutubedislikeapi.com/votes?videoId=";
    url += videoId;
    http::Request request{
        .method = http::Method::Get,
        .url = std::move(url),
        .retryOnStall = true,
    };
    auto response = m_http.send(request);
    if (!response || !response->ok()) {
        return fail("votes: request failed");
    }
    auto root = json::parse(response->body);
    if (!root) {
        return std::unexpected(root.error());
    }
    VoteCounts counts;
    std::int64_t likes = -1;
    std::int64_t dislikes = -1;
    if (!(*root)["likes"].get_int64().get(likes)) {
        counts.likes = likes;
    }
    if (!(*root)["dislikes"].get_int64().get(dislikes)) {
        counts.dislikes = dislikes;
    }
    return counts;
}

Result<Watch> Api::watch(std::string_view videoId) {
    const auto attempt = [&](ClientKind client) {
        auto body = openBody();
        body.field("videoId", videoId);
        return checked(Endpoint::Next, client, std::move(body));
    };
    auto root = attempt(kMetadataClient);
    if (!root) {
        {
            const std::scoped_lock lock(m_visitorMutex);
            m_visitorData.clear();
        }
        root = attempt(kMetadataClient);
    }
    if (!root) {
        return std::unexpected(root.error());
    }
    return parser::watch(*root);
}

Result<CommentPage> Api::comments(std::string_view token) {
    // MWEB returns creatorHeartRenderer on video comments (just like post comments);
    // TVHTML5 omits it. Try MWEB first and fall back to TV if MWEB rejects the token.
    {
        auto body = openBody();
        body.field("continuation", token);
        if (auto root = checked(Endpoint::Next, ClientKind::Mweb, std::move(body))) {
            auto page = parser::comments(*root);
            if (!page.comments.empty() || !page.continuation.empty()) {
                return page;
            }
        }
    }
    auto body = openBody();
    body.field("continuation", token);
    auto root = checked(Endpoint::Next, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return parser::comments(*root);
}

Result<Channel> Api::channel(std::string_view channelId) {
    const auto attempt = [&](ClientKind client, bool allowOAuth) {
        auto body = openBody();
        body.field("browseId", channelId);
        return checked(Endpoint::Browse, client, std::move(body), allowOAuth);
    };
    auto root = attempt(kMetadataClient, true);
    if (!root) {
        {
            const std::scoped_lock lock(m_visitorMutex);
            m_visitorData.clear();
        }
        root = attempt(kMetadataClient, true);
    }
    if (!root && m_session.signedIn()) {
        root = attempt(kMetadataClient, false);
    }
    if (!root) {
        return std::unexpected(root.error());
    }
    auto result = parser::channel(*root);
    result.summary.id = channelId;
    // The description, links and tabs come from the mobile site; the page shows without them.
    auto about = openBody();
    about.field("browseId", channelId);
    if (const auto page = checked(Endpoint::ChannelTab, ClientKind::Mweb, std::move(about))) {
        parser::channelAbout(*page, result);
    }
    return result;
}

Result<Page> Api::channelTab(std::string_view channelId, ChannelTab tab,
                               std::string_view youtubeCookies) {
    if (!youtubeCookies.empty()) {
        constexpr std::string_view kWebVersion = "2.20260708.00.00";
        constexpr std::array<std::string_view, 4> kWebTabParams{
            "EgZ2aWRlb3PyBgQKAjoA",
            "EgZzaG9ydHPyBgUKA5oBAA==",
            "EgdzdHJlYW1z8gYECgJ6AA==",
            "EglwbGF5bGlzdHPyBgoKCEIGCgIQaCIA",
        };
        auto body = openBody();
        body.beginObject("context")
            .beginObject("client")
            .field("hl", m_locale.language)
            .field("gl", m_locale.region)
            .field("clientName", "WEB")
            .field("clientVersion", kWebVersion)
            .field("originalUrl", "https://www.youtube.com")
            .field("platform", "DESKTOP")
            .field("utcOffsetMinutes", std::int64_t{0})
            .endObject()
            .beginObject("request")
            .beginArray("internalExperimentFlags")
            .endArray()
            .field("useSsl", true)
            .endObject()
            .beginObject("user")
            .field("lockedSafetyMode", false)
            .endObject()
            .endObject()
            .field("browseId", channelId)
            .field("params", kWebTabParams[std::to_underlying(tab)])
            .endObject();

        http::Request request{
            .method = http::Method::Post,
            .url = "https://www.youtube.com/youtubei/v1/browse?prettyPrint=false",
            .headers =
                {
                    std::string(http::kJsonContentType),
                    "Origin: https://www.youtube.com",
                    "Referer: https://www.youtube.com",
                    "X-Origin: https://www.youtube.com",
                    "X-YouTube-Client-Name: 1",
                    "X-YouTube-Client-Version: " + std::string(kWebVersion),
                    "DNT: 1",
                    "Cookie: " + std::string(youtubeCookies),
                },
            .body = body.take(),
            .retryOnStall = true,
        };
        if (const auto auth = sapisidAuthorization(youtubeCookies); !auth.empty()) {
            request.headers.push_back("Authorization: " + auth);
        }
        if (auto response = m_http.send(request); response && response->ok()) {
            if (auto root = json::parse(response->body)) {
                Page webPage = parser::channelTab(*root, std::nullopt);
                if (!webPage.items.empty()) {
                    webPage.source = Endpoint::ChannelTab;
                    return webPage;
                }
            }
        }
    }
    auto body = openBody();
    body.field("browseId", channelId).field("params", kChannelTabParams[std::to_underlying(tab)]);
    auto root = checked(Endpoint::ChannelTab, ClientKind::Mweb, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    Page page = parser::channelTab(*root, tab);
    page.source = Endpoint::ChannelTab;
    return page;
}

std::string Api::liveChatToken(std::string_view channelId, std::string_view videoId) {
    using namespace chat_params;
    protobuf::Writer ids;
    ids.bytes(kChannelId, channelId).bytes(kVideoId, videoId);
    protobuf::Writer idsOuter;
    idsOuter.message(kVideoIdsInner, ids);
    protobuf::Writer video;
    video.bytes(kVideoFieldId, videoId);
    protobuf::Writer videoOuter;
    videoOuter.message(kVideoField, video);
    protobuf::Writer stream;
    stream.message(kVideoIds, idsOuter).message(kVideo, videoOuter).varint(kStreamFlag, 1);
    std::string escaped;
    for (const char ch : protobuf::base64Url(stream.data())) {
        escaped += ch == '=' ? std::string_view("%3D") : std::string_view(&ch, 1);
    }
    protobuf::Writer view;
    view.varint(kViewMode, kAllMessages).varint(kViewOption, kViewOptionValue);
    protobuf::Writer inner;
    inner.bytes(kStream, escaped).varint(kFlag, 1).message(kView, view);
    protobuf::Writer root;
    root.message(kRoot, inner);
    return protobuf::base64Url(root.data());
}

Result<ChatPage> Api::liveChat(std::string_view token) {
    auto body = openBody();
    body.field("continuation", token);
    auto root = checked(Endpoint::LiveChat, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return parser::liveChat(*root);
}

Result<std::string> Api::channelIdOf(std::string_view handle) {
    std::string url = "https://www.youtube.com/";
    url += handle.starts_with('@') ? "" : "@";
    url += handle;
    auto body = openBody();
    body.field("url", url);
    auto root = checked(Endpoint::ResolveUrl, ClientKind::Mweb, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    const auto id = json::string(*root, "/endpoint/browseEndpoint/browseId");
    if (id.empty()) {
        return fail("resolve: no channel");
    }
    return std::string(id);
}

Result<std::string> Api::channelAvatar(std::string_view channelId) {
    auto body = openBody();
    body.field("browseId", channelId).field("params", kChannelSearchTabParams).field("query", "");
    auto root = checked(Endpoint::Browse, ClientKind::Mweb, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return parser::channelAvatar(*root);
}

Result<Storyboard> Api::storyboard(std::string_view videoId) {
    auto body = openBody();
    body.field("videoId", videoId);
    auto root = checked(Endpoint::Player, kStoryboardClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return parser::storyboard(
        json::string(*root, "/storyboards/playerStoryboardSpecRenderer/spec"));
}

Result<std::string> Api::videoChannel(std::string_view videoId) {
    auto body = openBody();
    body.field("videoId", videoId);
    auto root = checked(Endpoint::Player, ClientKind::Mweb, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    const auto channelId = parser::videoChannel(*root);
    if (channelId.empty()) {
        return fail("player: no channel");
    }
    return std::string(channelId);
}

Result<PostPage> Api::channelPosts(std::string_view channelId) {
    auto body = openBody();
    body.field("browseId", channelId).field("params", kPostsTabParams);
    auto root = checked(Endpoint::Browse, ClientKind::Mweb, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return parser::posts(*root);
}

Result<Post> Api::postDetail(std::string_view detailParams) {
    auto body = openBody();
    body.field("browseId", parser::kPostDetailBrowseId).field("params", detailParams);
    auto root = checked(Endpoint::Browse, ClientKind::Mweb, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    auto page = parser::posts(*root);
    if (page.posts.empty()) {
        return fail("post: not found");
    }
    auto result = std::move(page.posts.front());
    result.commentsToken = std::move(page.continuation);
    return result;
}

Result<CommentPage> Api::postComments(std::string_view token) {
    auto body = openBody();
    body.field("continuation", token);
    auto root = checked(Endpoint::Browse, ClientKind::Mweb, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return parser::comments(*root);
}

Result<std::vector<Post>> Api::subscriptionPosts(std::span<const std::string> preferred) {
    std::vector<std::string> channels;
    const auto add = [&](std::string_view id) {
        if (!id.empty() && channels.size() < kPostChannels &&
            std::ranges::find(channels, id) == channels.end()) {
            channels.emplace_back(id);
        }
    };
    for (const auto& id : preferred) {
        add(id);
    }
    if (channels.size() < kPostChannels) {
        if (auto subscribed = feed(Feed::Channels)) {
            for (const auto& item : subscribed->items) {
                add(item.id);
            }
        }
    }

    auto postAgeHours = [](std::string_view published) -> std::int64_t {
        if (published.empty()) {
            return 24 * 365;
        }
        std::string lower;
        lower.reserve(published.size());
        for (unsigned char ch : published) {
            lower.push_back(ch < 0x80 ? static_cast<char>(std::tolower(ch)) : static_cast<char>(ch));
        }
        std::int64_t n = 0;
        bool hasDigit = false;
        for (char ch : lower) {
            if (ch >= '0' && ch <= '9') {
                n = n * 10 + (ch - '0');
                hasDigit = true;
            } else if (hasDigit) {
                break;
            }
        }
        if (!hasDigit || n <= 0) {
            n = 1;
        }
        if (lower.contains("seg") || lower.contains("sec") || lower.contains("min")) {
            return 0;
        }
        if (lower.contains("hora") || lower.contains("hour") || lower.contains("hr")) {
            return n;
        }
        if (lower.contains("día") || lower.contains("dia") || lower.contains("day")) {
            return n * 24;
        }
        if (lower.contains("semana") || lower.contains("week") || lower.contains("sem")) {
            return n * 24 * 7;
        }
        if (lower.contains("mes") || lower.contains("month")) {
            return n * 24 * 30;
        }
        if (lower.contains("año") || lower.contains("ano") || lower.contains("year")) {
            return n * 24 * 365;
        }
        return 24 * 365;
    };

    std::vector<std::vector<Post>> perChannel;
    Error lastError{"posts: no subscribed channel"};
    for (const auto& id : channels) {
        auto page = channelPosts(id);
        if (!page) {
            lastError = std::move(page.error());
            continue;
        }
        // Keep only recent posts (<= ~1 month old) so stale 9-month / 2-year posts are dropped.
        std::erase_if(page->posts, [&](const Post& p) {
            return postAgeHours(p.published) > 24 * 31;
        });
        if (page->posts.empty()) {
            continue;
        }
        if (page->posts.size() > kPostsPerChannel) {
            page->posts.resize(kPostsPerChannel);
        }
        perChannel.push_back(std::move(page->posts));
    }
    if (perChannel.empty()) {
        return std::unexpected(std::move(lastError));
    }
    // Round robin: every channel's newest post first, then sort by recency.
    std::vector<Post> result;
    for (std::size_t round = 0; round < kPostsPerChannel; ++round) {
        for (auto& posts : perChannel) {
            if (round < posts.size()) {
                result.push_back(std::move(posts[round]));
            }
        }
    }
    std::ranges::stable_sort(result, [&](const Post& a, const Post& b) {
        return postAgeHours(a.published) < postAgeHours(b.published);
    });
    return result;
}

Result<std::vector<Account>> Api::accounts() {
    auto body = openBody();
    body.field("requestType", kAccountsRequestType);
    auto root = checked(Endpoint::Accounts, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return parser::accounts(*root);
}

Result<std::vector<PlaylistOption>> Api::saveOptions(std::string_view videoId) {
    auto body = openBody();
    body.singletonArray("videoIds", videoId);
    auto root = checked(Endpoint::AddToPlaylistOptions, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return parser::saveOptions(*root);
}

Result<void> Api::setSaved(std::string_view playlistId, std::string_view videoId, bool saved) {
    auto body = openBody();
    body.field("playlistId", playlistId).beginArray("actions").beginObject();
    body.field("action", saved ? kAddVideoAction : kRemoveVideoAction)
        .field(saved ? "addedVideoId" : "removedVideoId", videoId)
        .endObject()
        .endArray();
    auto root = checked(Endpoint::EditPlaylist, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    if (json::string(*root, "/status") != kSucceeded) {
        return fail("edit_playlist: " + std::string(json::string(*root, "/status")));
    }
    return {};
}

Result<std::string> Api::createPlaylist(std::string_view title, Privacy privacy,
                                        std::string_view videoId) {
    auto body = openBody();
    body.field("title", title).field("privacyStatus", kPrivacyNames[std::to_underlying(privacy)]);
    body.singletonArray("videoIds", videoId);
    auto root = checked(Endpoint::CreatePlaylist, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    const auto id = json::string(*root, "/playlistId");
    if (id.empty()) {
        return fail("playlist/create: no playlist id");
    }
    return std::string(id);
}

Result<void> Api::rate(std::string_view videoId, Rating rating) {
    auto body = openBody();
    body.beginObject("target").field("videoId", videoId).endObject();
    auto root =
        checked(kRatingEndpoints[std::to_underlying(rating)], kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return {};
}

Result<void> Api::setSubscribed(const ChannelSummary& channel, bool subscribed) {
    auto body = openBody();
    body.singletonArray("channelIds", channel.id);
    if (subscribed && !channel.subscribeParams.empty()) {
        body.field("params", channel.subscribeParams);
    }
    auto root = checked(subscribed ? Endpoint::Subscribe : Endpoint::Unsubscribe, kMetadataClient,
                        std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return {};
}

Result<void> Api::rateComment(std::string_view videoId, std::string_view commentId, Rating rating) {
    using namespace comment_params;
    protobuf::Writer action;
    action.varint(kActionType, kActionTypes[std::to_underlying(rating)])
        .varint(kActionSurface, kActionSurfaceValue)
        .bytes(kActionCommentId, commentId)
        .bytes(kActionVideoId, videoId);
    auto body = openBody();
    body.singletonArray("actions", protobuf::base64Url(action.data()));
    auto root = checked(Endpoint::CommentAction, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    if (json::string(*root, "/actionResults/0/status") == kFailedAction) {
        return fail("comment: " +
                    std::string(json::string(*root, "/actionResults/0/feedbackText/runs/0/text")));
    }
    return {};
}

Result<void> Api::postComment(std::string_view videoId, std::string_view text) {
    using namespace comment_params;
    protobuf::Writer params;
    params.bytes(kVideoId, videoId)
        .message(kOptions, protobuf::Writer().varint(kOptionsIndex, 0))
        .varint(kVariant, kVariantValue);
    auto body = openBody();
    body.field("createCommentParams", protobuf::base64Url(params.data()))
        .field("commentText", text);
    auto root = checked(Endpoint::CreateComment, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return {};
}

Result<void> Api::reply(std::string_view videoId, std::string_view commentId,
                        std::string_view text) {
    using namespace comment_params;
    protobuf::Writer params;
    params.bytes(kVideoId, videoId)
        .bytes(kCommentId, commentId)
        .message(kOptions, protobuf::Writer().varint(kOptionsIndex, 0))
        .varint(kVariant, kVariantValue);
    auto body = openBody();
    body.field("createReplyParams", protobuf::base64Url(params.data())).field("commentText", text);
    auto root = checked(Endpoint::CreateReply, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return {};
}

Result<Page> Api::continuation(const Page& page, std::string_view youtubeCookies) {
    if (page.source == Endpoint::ReelSequence) {
        return reelSequence(page.continuation, youtubeCookies);
    }
    if (page.source == Endpoint::ChannelTab) {
        if (!youtubeCookies.empty()) {
            constexpr std::string_view kWebVersion = "2.20260708.00.00";
            auto body = openBody();
            body.beginObject("context")
                .beginObject("client")
                .field("hl", m_locale.language)
                .field("gl", m_locale.region)
                .field("clientName", "WEB")
                .field("clientVersion", kWebVersion)
                .field("originalUrl", "https://www.youtube.com")
                .field("platform", "DESKTOP")
                .field("utcOffsetMinutes", std::int64_t{0})
                .endObject()
                .beginObject("request")
                .beginArray("internalExperimentFlags")
                .endArray()
                .field("useSsl", true)
                .endObject()
                .beginObject("user")
                .field("lockedSafetyMode", false)
                .endObject()
                .endObject()
                .field("continuation", page.continuation)
                .endObject();

            http::Request request{
                .method = http::Method::Post,
                .url = "https://www.youtube.com/youtubei/v1/browse?prettyPrint=false",
                .headers =
                    {
                        std::string(http::kJsonContentType),
                        "Origin: https://www.youtube.com",
                        "Referer: https://www.youtube.com",
                        "X-Origin: https://www.youtube.com",
                        "X-YouTube-Client-Name: 1",
                        "X-YouTube-Client-Version: " + std::string(kWebVersion),
                        "DNT: 1",
                        "Cookie: " + std::string(youtubeCookies),
                    },
                .body = body.take(),
                .retryOnStall = true,
            };
            if (const auto auth = sapisidAuthorization(youtubeCookies); !auth.empty()) {
                request.headers.push_back("Authorization: " + auth);
            }
            if (auto response = m_http.send(request); response && response->ok()) {
                if (auto root = json::parse(response->body)) {
                    Page next = parser::channelTab(*root, std::nullopt);
                    __android_log_print(ANDROID_LOG_INFO, "SlopTubeSubs",
                                        "BilaiTube WEB cont items=%zu next=%s",
                                        next.items.size(),
                                        next.continuation.empty() ? "NO" : "YES");
                    next.source = Endpoint::ChannelTab;
                    return next;
                }
            } else {
                __android_log_print(ANDROID_LOG_ERROR, "SlopTubeSubs",
                                    "BilaiTube WEB cont HTTP %ld",
                                    response ? response->status : -1L);
            }
        }
        auto body = openBody();
        body.field("continuation", page.continuation);
        auto root = checked(Endpoint::ChannelTab, ClientKind::Mweb, std::move(body));
        if (!root) {
            return std::unexpected(root.error());
        }
        Page next = parser::channelTab(*root, std::nullopt);
        next.source = Endpoint::ChannelTab;
        return next;
    }
    auto body = openBody();
    body.field("continuation", page.continuation);
    return pageRequest(page.source, std::move(body));
}

namespace {

std::string decipherWithOps(std::string_view input,
                            const std::vector<Api::CipherOp>& ops) {
    std::string s(input);
    for (const auto& op : ops) {
        switch (op.kind) {
        case Api::CipherOp::Kind::Reverse:
            std::reverse(s.begin(), s.end());
            break;
        case Api::CipherOp::Kind::Splice:
            if (op.index > 0 && static_cast<std::size_t>(op.index) < s.size()) {
                s.erase(0, static_cast<std::size_t>(op.index));
            }
            break;
        case Api::CipherOp::Kind::Swap:
            if (!s.empty() && op.index >= 0) {
                const auto idx = static_cast<std::size_t>(op.index) % s.size();
                std::swap(s[0], s[idx]);
            }
            break;
        }
    }
    return s;
}

bool isJsIdentChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '$';
}

std::string extractFiveDigitSts(std::string_view js) {
    for (const std::string_view key : {"signatureTimestamp:", "sts:"}) {
        std::size_t pos = 0;
        while ((pos = js.find(key, pos)) != std::string_view::npos) {
            pos += key.size();
            while (pos < js.size() && (js[pos] == ' ' || js[pos] == '\t')) {
                ++pos;
            }
            if (pos + 5 <= js.size()) {
                bool allDigits = true;
                for (std::size_t k = 0; k < 5; ++k) {
                    if (js[pos + k] < '0' || js[pos + k] > '9') {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits && (pos + 5 == js.size() || js[pos + 5] < '0' || js[pos + 5] > '9')) {
                    return std::string(js.substr(pos, 5));
                }
            }
        }
    }
    return {};
}

} // namespace

namespace {

std::string urlEncodeSimple(std::string_view in) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(in.size() + 16);
    for (const unsigned char c : in) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

std::string urlDecodeSimple(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            const int hi = hex(in[i + 1]);
            const int lo = hex(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(in[i]);
    }
    return out;
}

std::string extractNParam(std::string_view url) {
    for (const std::string_view pat : {"?n=", "&n="}) {
        if (const auto pos = url.find(pat); pos != std::string_view::npos) {
            const auto start = pos + pat.size();
            const auto end = url.find('&', start);
            return std::string(url.substr(start, end == std::string_view::npos ? end : end - start));
        }
    }
    return {};
}

void replaceNParam(std::string& url, std::string_view rawOldN, std::string_view newN) {
    if (rawOldN.empty() || newN.empty()) {
        return;
    }
    const std::string encodedNew = urlEncodeSimple(newN);
    for (const std::string_view pat : {"?n=", "&n="}) {
        const std::string needle = std::string(pat) + std::string(rawOldN);
        if (const auto pos = url.find(needle); pos != std::string::npos) {
            url.replace(pos + pat.size(), rawOldN.size(), encodedNew);
            return;
        }
    }
}

void appendPoTokenParam(std::string& url, std::string_view pot) {
    if (pot.empty() || url.empty() ||
        url.find("?pot=") != std::string::npos ||
        url.find("&pot=") != std::string::npos) {
        return;
    }
    url += (url.find('?') == std::string::npos) ? "?pot=" : "&pot=";
    url += urlEncodeSimple(pot);
}

} // namespace

std::string Api::pipepipeDecode(std::string_view playerId,
                                std::string_view paramType,
                                std::string_view value) {
    if (playerId.empty() || value.empty()) {
        return {};
    }
    const std::string cacheKey =
        std::string(playerId) + ":" + std::string(paramType) + ":" + std::string(value);
    {
        const std::scoped_lock lock(m_cipherMutex);
        if (const auto it = m_decodeCache.find(cacheKey); it != m_decodeCache.end()) {
            return it->second;
        }
    }

    const std::string reqUrl = "https://api.pipepipe.dev/decoder/decode?player=" +
                               urlEncodeSimple(playerId) + "&" + std::string(paramType) + "=" +
                               urlEncodeSimple(value);
    http::Request req{
        .method = http::Method::Get,
        .url = reqUrl,
        .headers = {"User-Agent: PipePipe/4.9.0"},
        .retryOnStall = true,
    };
    auto resp = m_http.send(req);
    if (!resp || !resp->ok()) {
        return {};
    }
    auto root = json::parse(resp->body);
    if (!root) {
        return {};
    }
    if (json::string(*root, "/type") != "result") {
        return {};
    }
    simdjson::dom::array responses;
    if ((*root)["responses"].get_array().get(responses) || responses.size() == 0) {
        return {};
    }
    json::Element first = responses.at(0);
    if (json::string(first, "/type") != "result") {
        return {};
    }
    json::Element data;
    if (first["data"].get(data)) {
        return {};
    }
    std::string_view decodedView;
    if (data[value].get_string().get(decodedView) || decodedView.empty()) {
        return {};
    }
    std::string decoded(decodedView);
    {
        const std::scoped_lock lock(m_cipherMutex);
        m_decodeCache.emplace(cacheKey, decoded);
    }
    return decoded;
}

Api::CipherManifest Api::ensureCipherManifest(std::string_view videoId,
                                              std::string_view preferredJsUrl) {
    {
        const std::scoped_lock lock(m_cipherMutex);
        if (!m_cipherManifest.signatureTimestamp.empty() &&
            (!m_cipherManifest.playerId.empty() || !m_cipherManifest.ops.empty())) {
            return m_cipherManifest;
        }
    }

    // 0. Query PipePipe decoder API for latest playerId + signatureTimestamp, then still
    //    parse base.js locally so `sig` works even if PipePipe decode rate-limits.
    std::string ppPlayerId;
    std::string ppSts;
    {
        http::Request ppReq{
            .method = http::Method::Get,
            .url = "https://api.pipepipe.dev/decoder/latest-player",
            .headers = {"User-Agent: PipePipe/4.9.0"},
            .retryOnStall = true,
        };
        if (auto ppResp = m_http.send(ppReq); ppResp && ppResp->ok()) {
            if (auto ppRoot = json::parse(ppResp->body)) {
                const auto pId = json::string(*ppRoot, "/player");
                const auto stsInt = json::integer(*ppRoot, "/signatureTimestamp");
                if (!pId.empty() && stsInt > 0) {
                    ppPlayerId = std::string(pId);
                    ppSts = std::to_string(stsInt);
                }
            }
        }
    }

    std::string baseJsUrl;
    if (!preferredJsUrl.empty()) {
        baseJsUrl = preferredJsUrl[0] == '/'
                        ? ("https://www.youtube.com" + std::string(preferredJsUrl))
                        : std::string(preferredJsUrl);
    } else if (!ppPlayerId.empty()) {
        baseJsUrl = "https://www.youtube.com/s/player/" + ppPlayerId +
                    "/player_ias.vflset/en_US/base.js";
    }
    // 1. Fast path: iframe_api (~1 KB) -> /s/player/<id>/
    if (baseJsUrl.empty()) {
        http::Request req{
            .method = http::Method::Get,
            .url = "https://www.youtube.com/iframe_api",
            .headers = {"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                        "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"},
            .retryOnStall = true,
        };
        if (auto resp = m_http.send(req); resp && resp->status == 200) {
            std::string body = resp->body;
            // Unescape \/ if present
            std::string clean;
            clean.reserve(body.size());
            for (std::size_t i = 0; i < body.size(); ++i) {
                if (body[i] == '\\' && i + 1 < body.size() && body[i + 1] == '/') {
                    clean.push_back('/');
                    ++i;
                } else {
                    clean.push_back(body[i]);
                }
            }
            if (const auto pos = clean.find("/s/player/"); pos != std::string::npos) {
                const auto idStart = pos + std::string_view("/s/player/").size();
                const auto idEnd = clean.find('/', idStart);
                if (idEnd != std::string::npos && idEnd > idStart) {
                    baseJsUrl = "https://www.youtube.com/s/player/" +
                                clean.substr(idStart, idEnd - idStart) +
                                "/player_ias.vflset/en_US/base.js";
                }
            }
        }
    }

    // 2. Fallback: embed page -> "jsUrl":"/s/player/.../base.js"
    if (baseJsUrl.empty() && !videoId.empty()) {
        http::Request req{
            .method = http::Method::Get,
            .url = "https://www.youtube.com/embed/" + std::string(videoId),
            .headers = {"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                        "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"},
            .retryOnStall = true,
        };
        if (auto resp = m_http.send(req); resp && resp->status == 200) {
            constexpr std::string_view kKey = "\"jsUrl\":\"";
            if (const auto pos = resp->body.find(kKey); pos != std::string::npos) {
                const auto start = pos + kKey.size();
                if (const auto end = resp->body.find('"', start); end != std::string::npos) {
                    const auto rel = resp->body.substr(start, end - start);
                    if (!rel.empty()) {
                        baseJsUrl = rel[0] == '/' ? ("https://www.youtube.com" + rel) : rel;
                    }
                }
            }
        }
    }

    if (baseJsUrl.empty()) {
        return {};
    }

    http::Request jsReq{
        .method = http::Method::Get,
        .url = baseJsUrl,
        .headers = {"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                    "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"},
        .retryOnStall = true,
    };
    auto jsResp = m_http.send(jsReq);
    if (!jsResp || jsResp->status != 200 || jsResp->body.empty()) {
        if (!ppPlayerId.empty() && !ppSts.empty()) {
            CipherManifest ppManifest;
            ppManifest.playerId = ppPlayerId;
            ppManifest.signatureTimestamp = ppSts;
            const std::scoped_lock lock(m_cipherMutex);
            m_cipherManifest = ppManifest;
            return ppManifest;
        }
        return {};
    }

    const std::string_view js(jsResp->body);
    CipherManifest manifest;
    manifest.playerId = ppPlayerId;
    manifest.playerUrl = baseJsUrl;
    manifest.playerJs = jsResp->body;
    if (manifest.playerId.empty()) {
        if (const auto pos = baseJsUrl.find("/s/player/"); pos != std::string::npos) {
            const auto idStart = pos + std::string_view("/s/player/").size();
            const auto idEnd = baseJsUrl.find('/', idStart);
            if (idEnd != std::string::npos && idEnd > idStart) {
                manifest.playerId = baseJsUrl.substr(idStart, idEnd - idStart);
            }
        }
    }
    manifest.signatureTimestamp = extractFiveDigitSts(js);
    if (manifest.signatureTimestamp.empty()) {
        manifest.signatureTimestamp = ppSts;
    }
    if (manifest.signatureTimestamp.empty()) {
        return {};
    }

    // Find cipher callsite: a=a.split("");...return a.join("")
    std::string_view callsite;
    for (const std::string_view splitPat : {".split(\"\")", ".split('')"}) {
        std::size_t pos = 0;
        while ((pos = js.find(splitPat, pos)) != std::string_view::npos) {
            const auto windowEnd = std::min(js.size(), pos + 500);
            const auto chunk = js.substr(pos, windowEnd - pos);
            const std::string_view joinPat =
                (splitPat == ".split(\"\")") ? ".join(\"\")" : ".join('')";
            const auto joinPos = chunk.find(joinPat);
            if (joinPos != std::string_view::npos && chunk.find("return ") < joinPos) {
                callsite = chunk.substr(0, joinPos);
                break;
            }
            pos += splitPat.size();
        }
        if (!callsite.empty()) {
            break;
        }
    }

    if (!callsite.empty()) {
        // Find container object name from first <container>.<fn>(<arg>,<num>)
        std::string containerName;
        std::size_t stmtPos = 0;
        while (stmtPos < callsite.size()) {
            const auto semi = callsite.find(';', stmtPos);
            const auto stmt = callsite.substr(
                stmtPos, semi == std::string_view::npos ? semi : semi - stmtPos);
            const auto dot = stmt.find('.');
            const auto paren = stmt.find('(', dot == std::string_view::npos ? 0 : dot);
            if (dot != std::string_view::npos && paren != std::string_view::npos && dot > 0) {
                std::size_t start = dot;
                while (start > 0 && isJsIdentChar(stmt[start - 1])) {
                    --start;
                }
                if (start < dot) {
                    containerName = std::string(stmt.substr(start, dot - start));
                    break;
                }
            }
            if (semi == std::string_view::npos) break;
            stmtPos = semi + 1;
        }

        if (!containerName.empty()) {
            std::string declNeedle = "var " + containerName + "={";
            auto declPos = js.find(declNeedle);
            if (declPos == std::string::npos) {
                declNeedle = "let " + containerName + "={";
                declPos = js.find(declNeedle);
            }
            if (declPos == std::string::npos) {
                declNeedle = "const " + containerName + "={";
                declPos = js.find(declNeedle);
            }
            if (declPos == std::string::npos) {
                declNeedle = ";" + containerName + "={";
                declPos = js.find(declNeedle);
            }
            if (declPos != std::string::npos) {
                const auto defStart = declPos + declNeedle.size();
                const auto defEnd = js.find("};", defStart);
                if (defEnd != std::string_view::npos && defEnd - defStart < 2000) {
                    const auto def = js.substr(defStart, defEnd - defStart);
                    std::string swapFn;
                    std::string spliceFn;
                    std::string reverseFn;

                    // Parse "<fnName>:function(...){...}" entries inside container object
                    std::size_t fnPos = 0;
                    while ((fnPos = def.find(":function(", fnPos)) != std::string_view::npos) {
                        std::size_t nameStart = fnPos;
                        while (nameStart > 0 && isJsIdentChar(def[nameStart - 1])) {
                            --nameStart;
                        }
                        const auto fnName = def.substr(nameStart, fnPos - nameStart);
                        const auto braceOpen = def.find('{', fnPos);
                        const auto braceClose = def.find('}', braceOpen == std::string_view::npos ? fnPos : braceOpen);
                        if (braceOpen != std::string_view::npos && braceClose != std::string_view::npos && !fnName.empty()) {
                            const auto fnBody = def.substr(braceOpen, braceClose - braceOpen + 1);
                            if (fnBody.find('%') != std::string_view::npos) {
                                swapFn = std::string(fnName);
                            } else if (fnBody.find("splice") != std::string_view::npos) {
                                spliceFn = std::string(fnName);
                            } else if (fnBody.find("reverse") != std::string_view::npos) {
                                reverseFn = std::string(fnName);
                            }
                            fnPos = braceClose + 1;
                        } else {
                            fnPos += 10;
                        }
                    }

                    // Walk callsite statements and build ops
                    std::size_t p = 0;
                    while (p < callsite.size()) {
                        const auto semi = callsite.find(';', p);
                        const auto stmt = callsite.substr(p, semi == std::string_view::npos ? semi : semi - p);
                        const auto dot = stmt.find('.');
                        const auto paren = stmt.find('(', dot == std::string_view::npos ? 0 : dot);
                        if (dot != std::string_view::npos && paren != std::string_view::npos && paren > dot + 1) {
                            const auto called = stmt.substr(dot + 1, paren - dot - 1);
                            int argVal = 0;
                            if (const auto comma = stmt.find(',', paren); comma != std::string_view::npos) {
                                const auto closeP = stmt.find(')', comma);
                                if (closeP != std::string_view::npos) {
                                    for (std::size_t k = comma + 1; k < closeP; ++k) {
                                        if (stmt[k] >= '0' && stmt[k] <= '9') {
                                            argVal = argVal * 10 + (stmt[k] - '0');
                                        }
                                    }
                                }
                            }
                            if (!swapFn.empty() && called == swapFn) {
                                manifest.ops.push_back({CipherOp::Kind::Swap, argVal});
                            } else if (!spliceFn.empty() && called == spliceFn) {
                                manifest.ops.push_back({CipherOp::Kind::Splice, argVal});
                            } else if (!reverseFn.empty() && called == reverseFn) {
                                manifest.ops.push_back({CipherOp::Kind::Reverse, 0});
                            }
                        }
                        if (semi == std::string_view::npos) break;
                        p = semi + 1;
                    }
                }
            }
        }
    }

    {
        const std::scoped_lock lock(m_cipherMutex);
        m_cipherManifest = manifest;
    }
    return manifest;
}

namespace {

struct CachedPlayerEntry {
    Player player;
    std::chrono::steady_clock::time_point expiresAt;
};

std::mutex g_playerCacheMutex;
std::unordered_map<std::string, CachedPlayerEntry> g_playerCache;
constexpr std::size_t kPlayerCacheMax = 16;
constexpr auto kPlayerCacheTtl = std::chrono::minutes(5);

std::string makePlayerCacheKey(std::string_view videoId, std::string_view youtubeCookies) {
    std::string key(videoId);
    key += ':';
    key += std::to_string(std::hash<std::string_view>{}(youtubeCookies));
    return key;
}

} // namespace

Result<Player> Api::player(std::string_view videoId, std::string_view youtubeCookies) {
    const std::string cacheKey = makePlayerCacheKey(videoId, youtubeCookies);
    {
        const auto now = std::chrono::steady_clock::now();
        std::scoped_lock lock(g_playerCacheMutex);
        if (auto it = g_playerCache.find(cacheKey); it != g_playerCache.end()) {
            if (now < it->second.expiresAt) {
                return it->second.player;
            }
            g_playerCache.erase(it);
        }
    }
    auto fetchFresh = [&]() -> Result<Player> {
    constexpr std::string_view chars =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

    std::random_device random;
    std::uniform_int_distribution<int> distribution(0, 63);

    std::string cpn;
    cpn.reserve(16);

    for (int i = 0; i < 16; ++i) {
        cpn += chars[distribution(random)];
    }

    std::string failures;
    std::optional<Player> bestFallback;
    bool bestFallbackHasPot = false;
    std::string bestFallbackTag;
    const auto saveFallback = [&](Player&& p, bool hasPot, std::string tag) {
        const auto isSabrTag = [](const std::string& t) {
            return t == "mweb_sabr" || t == "web_sabr";
        };
        const bool incomingSabr = isSabrTag(tag);
        const bool currentSabr = isSabrTag(bestFallbackTag);
        // Prefer direct non-SABR streams over mweb_sabr/web_sabr (which stall near ~1:09 on prot=3).
        if (!bestFallback || (currentSabr && !incomingSabr) ||
            (currentSabr == incomingSabr && hasPot && !bestFallbackHasPot)) {
            bestFallback = std::move(p);
            bestFallbackHasPot = hasPot;
            bestFallbackTag = std::move(tag);
        }
    };
    const auto hasHdFormats = [](const Player& p) -> bool {
        return p.formats.size() > 2 ||
               std::ranges::any_of(p.formats, [](const Format& f) { return f.height > 360; });
    };
    const auto probeStream = [this](const Player& p,
                                    const std::vector<std::string>& hdrs,
                                    long& statusOut) -> bool {
        if (p.formats.empty()) {
            statusOut = 0;
            return false;
        }
        auto directIt = std::ranges::find_if(p.formats, [](const Format& f) {
            return !f.url.empty() && f.itag == 140;
        });
        if (directIt == p.formats.end()) {
            directIt = std::ranges::find_if(p.formats, [](const Format& f) {
                return !f.url.empty() && f.itag != 18;
            });
        }
        if (directIt == p.formats.end()) {
            directIt = std::ranges::find_if(p.formats, [](const Format& f) {
                return !f.url.empty();
            });
        }
        if (directIt == p.formats.end()) {
            statusOut = 0;
            return false;
        }
        const auto& firstFmt = *directIt;
        const std::string_view probeRange =
            firstFmt.contentLength > 2097152
                ? "2097152-2097153"
                : (firstFmt.contentLength > 1048576 ? "1048576-1048577" : "0-1");
        std::string probeUrl = firstFmt.url;
        probeUrl += (probeUrl.find('?') == std::string::npos) ? "?range=" : "&range=";
        probeUrl += probeRange;
        if (auto probe = m_http.send({.url = probeUrl, .headers = hdrs})) {
            statusOut = probe->status;
            return probe->ok();
        }
        statusOut = 0;
        return false;
    };

    // Optional parallel race: launch VisionOs and IosProducer together and take the first HD winner.
    bool racedPrimary = false;
    {
        struct RaceState {
            std::mutex mtx;
            std::condition_variable cv;
            std::optional<Result<Player>> winner;
            std::optional<Player> fallback;
            std::string failures;
            int remaining = 2;
        };
        auto state = std::make_shared<RaceState>();
        const std::string vidCopy(videoId);
        const std::string cpnCopy(cpn);
        const auto launchRace = [this, state, vidCopy, cpnCopy](ClientKind client) {
            std::thread([this, state, vidCopy, cpnCopy, client]() {
                auto recordFailure = [&](std::string msg) {
                    std::scoped_lock lock(state->mtx);
                    state->failures += clientProfile(client).name;
                    state->failures += ": ";
                    state->failures += msg;
                    state->failures += "; ";
                };
                if (client == ClientKind::VisionOs) {
                    bool needVisionVisitor = false;
                    const auto now = std::chrono::steady_clock::now();
                    {
                        const std::scoped_lock lock(m_visitorMutex);
                        needVisionVisitor = m_visionOsVisitorData.empty() ||
                                            (now - m_visionOsVisitorAt) >= std::chrono::minutes(8);
                    }
                    if (needVisionVisitor) {
                        std::string fresh = fetchSwJsVisitorData();
                        if (fresh.empty()) {
                            fresh = fetchVisionOsVisitorData();
                        }
                        if (!fresh.empty()) {
                            const std::scoped_lock lock(m_visitorMutex);
                            m_visionOsVisitorData = std::move(fresh);
                            m_visionOsVisitorAt = now;
                        }
                    }
                }
                auto tryOne = [&]() -> Result<Player> {
                    auto body = openBody();
                    body.field("videoId", vidCopy)
                        .field("cpn", cpnCopy)
                        .field("contentCheckOk", true)
                        .field("racyCheckOk", true);
                    auto root = post(Endpoint::Player, client, std::move(body));
                    if (!root) {
                        return std::unexpected(root.error());
                    }
                    auto parsed = parser::player(*root);
                    if (parsed) {
                        parsed->cpn = cpnCopy;
                        return parsed;
                    }
                    return std::unexpected(parsed.error());
                };
                auto parsed = tryOne();
                if (!parsed && client == ClientKind::VisionOs) {
                    std::string fresh = fetchSwJsVisitorData();
                    if (fresh.empty()) {
                        fresh = fetchVisionOsVisitorData();
                    }
                    if (!fresh.empty()) {
                        {
                            const std::scoped_lock lock(m_visitorMutex);
                            m_visionOsVisitorData = std::move(fresh);
                            m_visionOsVisitorAt = std::chrono::steady_clock::now();
                        }
                        parsed = tryOne();
                    }
                }
                if (parsed) {
                    const std::vector<std::string> hdrs{"User-Agent: " + userAgent(client)};
                    long streamStatus = 0;
                    bool probed = false;
                    if (!parsed->formats.empty()) {
                        auto directIt = std::ranges::find_if(parsed->formats, [](const Format& f) {
                            return !f.url.empty() && f.itag == 140;
                        });
                        if (directIt == parsed->formats.end()) {
                            directIt = std::ranges::find_if(parsed->formats, [](const Format& f) {
                                return !f.url.empty();
                            });
                        }
                        if (directIt != parsed->formats.end()) {
                            const auto& firstFmt = *directIt;
                            const std::string_view probeRange =
                                firstFmt.contentLength > 2097152
                                    ? "2097152-2097153"
                                    : (firstFmt.contentLength > 1048576 ? "1048576-1048577" : "0-1");
                            std::string probeUrl = firstFmt.url;
                            probeUrl += (probeUrl.find('?') == std::string::npos) ? "?range=" : "&range=";
                            probeUrl += probeRange;
                            if (auto probe = m_http.send({.url = probeUrl, .headers = hdrs})) {
                                streamStatus = probe->status;
                                probed = probe->ok();
                            }
                        }
                    }
                    if (probed) {
                        const bool isHd = parsed->formats.size() > 2 ||
                                          std::ranges::any_of(parsed->formats, [](const Format& f) {
                                              return f.height > 360;
                                          });
                        if (isHd) {
                            std::scoped_lock lock(state->mtx);
                            if (!state->winner) {
                                state->winner = std::move(parsed);
                            }
                            --state->remaining;
                            state->cv.notify_one();
                            return;
                        }
                        {
                            std::scoped_lock lock(state->mtx);
                            if (!state->fallback) {
                                state->fallback = std::move(*parsed);
                            }
                        }
                        recordFailure("360p-only");
                    } else {
                        recordFailure("stream HTTP " + std::to_string(streamStatus));
                    }
                } else if (parsed.error().message.starts_with("LOGIN_REQUIRED")) {
                    recordFailure("LOGIN_REQUIRED");
                } else {
                    recordFailure(parsed.error().message);
                }
                {
                    std::scoped_lock lock(state->mtx);
                    --state->remaining;
                    state->cv.notify_one();
                }
            }).detach();
        };
        launchRace(ClientKind::VisionOs);
        launchRace(ClientKind::IosProducer);
        {
            std::unique_lock lock(state->mtx);
            state->cv.wait(lock, [&] { return state->winner.has_value() || state->remaining == 0; });
            if (state->winner) {
                return std::move(*state->winner);
            }
            failures += state->failures;
            if (state->fallback) {
                saveFallback(std::move(*state->fallback), false, "NO_POT");
            }
        }
        racedPrimary = true;
    }

    for (const auto client : playerFallbackOrder()) {
        if (racedPrimary && (client == ClientKind::VisionOs || client == ClientKind::IosProducer)) {
            continue;
        }
        if (client == ClientKind::VisionOs) {
            bool needVisionVisitor = false;
            const auto now = std::chrono::steady_clock::now();
            {
                const std::scoped_lock lock(m_visitorMutex);
                needVisionVisitor = m_visionOsVisitorData.empty() ||
                                    (now - m_visionOsVisitorAt) >= std::chrono::minutes(8);
            }
            if (needVisionVisitor) {
                std::string fresh = fetchSwJsVisitorData();
                if (fresh.empty()) {
                    fresh = fetchVisionOsVisitorData();
                }
                if (!fresh.empty()) {
                    const std::scoped_lock lock(m_visitorMutex);
                    m_visionOsVisitorData = std::move(fresh);
                    m_visionOsVisitorAt = now;
                }
            }
        }
        auto tryClient = [&]() -> Result<Player> {
            auto body = openBody();
            body.field("videoId", videoId)
                .field("cpn", cpn)
                .field("contentCheckOk", true)
                .field("racyCheckOk", true);

            auto root = post(Endpoint::Player, client, std::move(body));
            if (!root) {
                return std::unexpected(root.error());
            }
            auto parsed = parser::player(*root);
            if (parsed) {
                parsed->cpn = cpn;
                return parsed;
            }
            return std::unexpected(parsed.error());
        };

        auto parsed = tryClient();
        if (!parsed && client == ClientKind::VisionOs) {
            // Refresh VisionOS visitorData via sw.js_data / visitor_id if cached one was flagged.
            std::string fresh = fetchSwJsVisitorData();
            if (fresh.empty()) {
                fresh = fetchVisionOsVisitorData();
            }
            if (!fresh.empty()) {
                {
                    const std::scoped_lock lock(m_visitorMutex);
                    m_visionOsVisitorData = std::move(fresh);
                    m_visionOsVisitorAt = std::chrono::steady_clock::now();
                }
                parsed = tryClient();
            }
        }
        if (parsed) {
            long streamStatus = 0;
            if (probeStream(*parsed, {"User-Agent: " + userAgent(client)}, streamStatus)) {
                if (hasHdFormats(*parsed)) {
                    return parsed;
                }
                saveFallback(std::move(*parsed), false, "NO_POT");
                failures += clientProfile(client).name;
                failures += ": 360p-only; ";
            } else {
                failures += clientProfile(client).name;
                failures += ": stream HTTP " + std::to_string(streamStatus) + "; ";
            }
            continue;
        }
        failures += clientProfile(client).name;
        failures += ": ";
        if (parsed.error().message.starts_with("LOGIN_REQUIRED")) {
            failures += "LOGIN_REQUIRED";
        } else {
            failures += parsed.error().message;
        }
        failures += "; ";
    }

    // Fallback 1: ANDROID reel/reel_item_watch (BilaiTube approach for muxed formats).
    {
        const auto& android = clientProfile(ClientKind::Android);
        std::string androidVisitor;
        {
            const std::scoped_lock lock(m_visitorMutex);
            androidVisitor = !m_visitorData.empty() ? m_visitorData : m_visionOsVisitorData;
        }
        auto body = openBody();
        body.beginObject("playerRequest")
            .field("videoId", videoId)
            .field("cpn", cpn)
            .field("contentCheckOk", true)
            .field("racyCheckOk", true)
            .endObject()
            .field("disablePlayerResponse", false)
            .beginObject("context")
            .beginObject("client")
            .field("clientName", android.name)
            .field("clientVersion", android.version)
            .field("osName", android.osName)
            .field("osVersion", android.osVersion)
            .field("androidSdkVersion", std::int64_t{android.androidSdkVersion})
            .field("hl", m_locale.language)
            .field("gl", m_locale.region);
        if (!androidVisitor.empty()) {
            body.field("visitorData", androidVisitor);
        }
        body.endObject().endObject().endObject();

        std::vector<std::string> headers{
            std::string(http::kJsonContentType),
            "User-Agent: " + userAgent(ClientKind::Android),
            "X-Goog-Api-Format-Version: 2",
        };
        if (!androidVisitor.empty()) {
            headers.push_back("X-Goog-Visitor-Id: " + androidVisitor);
        }
        http::Request req{
            .method = http::Method::Post,
            .url = "https://youtubei.googleapis.com/youtubei/v1/reel/reel_item_watch" +
                   std::string(kQuery),
            .headers = std::move(headers),
            .body = body.take(),
            .retryOnStall = true,
        };
        if (auto resp = m_http.send(req); resp && resp->ok()) {
            if (auto root = json::parse(resp->body)) {
                json::Element pr;
                if (!(*root)["playerResponse"].get(pr)) {
                    if (auto parsed = parser::player(pr)) {
                        parsed->cpn = cpn;
                        bool streamOk = false;
                        long streamStatus = 0;
                        if (!parsed->formats.empty()) {
                            const auto& firstFmt = parsed->formats.front();
                            const std::string_view probeRange =
                                firstFmt.contentLength > 2097152 ? "2097152-2097153" : (firstFmt.contentLength > 1048576 ? "1048576-1048577" : "0-1");
                            std::string probeUrl = firstFmt.url;
                            probeUrl += (probeUrl.find('?') == std::string::npos) ? "?range=" : "&range=";
                            probeUrl += probeRange;
                            if (auto probe = m_http.send({
                                    .url = probeUrl,
                                    .headers = {"User-Agent: " + userAgent(ClientKind::Android)},
                                })) {
                                streamStatus = probe->status;
                                streamOk = probe->ok();
                            }
                        }
                        if (streamOk) {
                            if (hasHdFormats(*parsed)) {
                                return parsed;
                            }
                            saveFallback(std::move(*parsed), false, "NO_POT");
                            failures += "ANDROID_REEL: 360p-only; ";
                        }
                        failures += "ANDROID_REEL: stream HTTP " + std::to_string(streamStatus) + "; ";
                    } else {
                        failures += "ANDROID_REEL: ";
                        if (parsed.error().message.starts_with("LOGIN_REQUIRED")) {
                            failures += "LOGIN_REQUIRED";
                        } else {
                            failures += parsed.error().message;
                        }
                        failures += "; ";
                    }
                } else {
                    failures += "ANDROID_REEL: no playerResponse; ";
                }
            }
        } else {
            failures += "ANDROID_REEL: HTTP ";
            failures += resp ? std::to_string(resp->status) : resp.error().message;
            failures += "; ";
        }
    }

    // Keep failures concise in debugInfo when all mobile/VR clients only said LOGIN_REQUIRED.
    std::string webFailures;
    // Fallback 2: TV_SAMSUNG (Playlet/BlueTube TV_DOWNGRADED 5.20260114 + LIVING_ROOM_PO_TOKEN_ID).
    {
        std::string sessionVisitor;
        std::string livingRoomPotId;
        ensureTvSessionData(sessionVisitor, livingRoomPotId);
        if (sessionVisitor.empty()) {
            const std::scoped_lock lock(m_visitorMutex);
            sessionVisitor = !m_visitorData.empty() ? m_visitorData : m_visionOsVisitorData;
        }
        if (sessionVisitor.empty()) {
            sessionVisitor = fetchSwJsVisitorData();
            if (!sessionVisitor.empty()) {
                const std::scoped_lock lock(m_visitorMutex);
                m_visitorData = sessionVisitor;
            }
        }
        std::string webVisitor;
        {
            const std::scoped_lock lock(m_visitorMutex);
            webVisitor = !m_visitorData.empty() ? m_visitorData : m_visionOsVisitorData;
        }
        if (webVisitor.empty()) {
            webVisitor = fetchSwJsVisitorData();
            if (!webVisitor.empty()) {
                const std::scoped_lock lock(m_visitorMutex);
                m_visitorData = webVisitor;
            }
        }
        PoTokenPair mwebPoToken;
        if (m_poTokenProvider && !videoId.empty()) {
            const std::string_view sessionBinding = webVisitor.empty() ? videoId : std::string_view(webVisitor);
            mwebPoToken = m_poTokenProvider(sessionBinding, videoId);
        }
        PoTokenPair poToken = mwebPoToken;
        if (m_poTokenProvider && !livingRoomPotId.empty()) {
            poToken = m_poTokenProvider(livingRoomPotId, videoId);
        }
        const std::string potTag =
            (poToken.streamToken.empty() ? ",no-pot" : ",pot") +
            std::string(livingRoomPotId.empty() ? ",no-lr" : ",lr");
        auto manifest = ensureCipherManifest(videoId);
        std::string tvStsValue = manifest.signatureTimestamp;
        if (tvStsValue.empty()) {
            if (auto tvSts = tvSignatureTimestamp(m_http); tvSts && !tvSts->empty()) {
                tvStsValue = *tvSts;
            }
        }
        const auto jsDecodeCached = [this, &manifest](std::string_view paramType,
                                                      std::string_view value) -> std::string {
            if (!m_jsCipherDecoder || manifest.playerJs.empty() || value.empty()) {
                return {};
            }
            const std::string keyId = !manifest.playerId.empty() ? manifest.playerId : manifest.playerUrl;
            const std::string cacheKey = keyId + ":" + std::string(paramType) + ":" + std::string(value);
            {
                const std::scoped_lock lock(m_cipherMutex);
                if (const auto it = m_decodeCache.find(cacheKey); it != m_decodeCache.end()) {
                    return it->second;
                }
            }
            std::string decoded = m_jsCipherDecoder(manifest.playerUrl, manifest.playerJs, paramType, value);
            if (!decoded.empty()) {
                const std::scoped_lock lock(m_cipherMutex);
                m_decodeCache.emplace(cacheKey, decoded);
            }
            return decoded;
        };
        const auto decipher = [this, &manifest, &jsDecodeCached](std::string_view sig) -> std::string {
            if (auto out = jsDecodeCached("sig", sig); !out.empty()) {
                return out;
            }
            if (!manifest.ops.empty()) {
                if (auto out = decipherWithOps(sig, manifest.ops); !out.empty()) {
                    return out;
                }
            }
            if (!manifest.playerId.empty()) {
                return pipepipeDecode(manifest.playerId, "sig", sig);
            }
            return {};
        };
        const auto deobfuscateN = [this, &manifest, &jsDecodeCached](Player& p) -> std::string {
            if (manifest.playerId.empty() && manifest.playerJs.empty()) {
                return "no-pid";
            }
            std::string cachedOldN;
            std::string cachedNewN;
            int totalN = 0;
            int replacedN = 0;
            auto transformN = [&](std::string& url) {
                const auto rawOldN = extractNParam(url);
                if (rawOldN.empty()) {
                    return;
                }
                ++totalN;
                const auto decodedInput = urlDecodeSimple(rawOldN);
                if (decodedInput != cachedOldN) {
                    cachedOldN = decodedInput;
                    cachedNewN = jsDecodeCached("n", decodedInput);
                    if ((cachedNewN.empty() || cachedNewN == decodedInput) && !manifest.playerId.empty()) {
                        cachedNewN = pipepipeDecode(manifest.playerId, "n", decodedInput);
                    }
                }
                if (!cachedNewN.empty() && cachedNewN != decodedInput) {
                    replaceNParam(url, rawOldN, cachedNewN);
                    ++replacedN;
                }
            };
            if (!p.serverAbrStreamingUrl.empty()) {
                transformN(p.serverAbrStreamingUrl);
            }
            for (auto& fmt : p.formats) {
                transformN(fmt.url);
            }
            if (replacedN == 0 && totalN > 0) {
                const std::scoped_lock lock(m_cipherMutex);
                m_cipherManifest = {};
            }
            std::string nSample;
            if (!cachedOldN.empty() && !cachedNewN.empty()) {
                nSample = "," + cachedOldN.substr(0, 4) + "->" + cachedNewN.substr(0, 4);
            }
            return "pid=" + manifest.playerId + ",n=" + std::to_string(replacedN) + "/" +
                   std::to_string(totalN) + nSample;
        };

        auto tryTvSamsung = [&](bool withOAuth, const char* tag) -> Result<Player> {
            std::string tvVisitor = sessionVisitor;
            std::string_view vdSrc = "tv";
            if (withOAuth) {
                const std::scoped_lock lock(m_visitorMutex);
                if (!m_visitorData.empty()) {
                    tvVisitor = m_visitorData;
                    vdSrc = "app";
                }
            }
            if (tvVisitor.empty()) {
                vdSrc = "none";
            }
            auto body = openBody();
            body.field("videoId", videoId)
                .field("cpn", cpn)
                .field("contentCheckOk", true)
                .field("racyCheckOk", true)
                .beginObject("playbackContext")
                .beginObject("contentPlaybackContext")
                .field("html5Preference", "HTML5_PREF_WANTS")
                .field("lactMilliseconds", std::int64_t{60000})
                .field("isInlinePlaybackNoAd", true);
            if (!tvStsValue.empty()) {
                body.field("signatureTimestamp", std::stoll(tvStsValue));
            }
            body.endObject()
                .beginObject("devicePlaybackCapabilities")
                .field("supportXhr", false)
                .endObject()
                .endObject()
                .beginObject("context")
                .beginObject("client")
                .field("clientName", "TVHTML5")
                .field("clientVersion", "5.20260707")
                .field("clientScreen", "WATCH")
                .field("deviceMake", "Samsung")
                .field("deviceModel", "SmartTV")
                .field("osName", "Tizen")
                .field("osVersion", "2.4.0")
                .field("hl", m_locale.language)
                .field("gl", m_locale.region);
            if (!tvVisitor.empty()) {
                body.field("visitorData", tvVisitor);
            }
            body.endObject()
                .beginObject("user")
                .field("enableSafetyMode", false)
                .field("lockedSafetyMode", false)
                .endObject()
                .endObject();
            // Omit serviceIntegrityDimensions.poToken on TV_TIZEN (matches MediaServiceCore TokenPolicy.NONE).
            body.endObject();

            std::vector<std::string> headers{
                std::string(http::kJsonContentType),
                "User-Agent: Mozilla/5.0 (SMART-TV; Linux; Tizen 2.4.0) AppleWebKit/538.1 "
                "(KHTML, like Gecko) Version/2.4.0 TV Safari/538.1",
                "X-YouTube-Client-Name: 7",
                "X-YouTube-Client-Version: 5.20260707",
                "Origin: https://www.youtube.com",
            };
            if (!tvVisitor.empty()) {
                headers.push_back("X-Goog-Visitor-Id: " + tvVisitor);
            }
            bool sentOAuth = false;
            if (withOAuth && m_session.signedIn()) {
                if (auto auth = m_session.authorization()) {
                    headers.push_back("Authorization: " + *auth);
                    sentOAuth = true;
                }
            }
            http::Request req{
                .method = http::Method::Post,
                .url = "https://www.youtube.com/youtubei/v1/player" + std::string(kQuery),
                .headers = std::move(headers),
                .body = body.take(),
                .retryOnStall = true,
            };
            auto resp = m_http.send(req);
            if (!resp || !resp->ok()) {
                failures += std::string(tag) + ": HTTP ";
                failures += resp ? std::to_string(resp->status) : resp.error().message;
                failures += "; ";
                return fail("tv");
            }
            auto root = json::parse(resp->body);
            if (!root) {
                failures += std::string(tag) + ": json error; ";
                return fail("tv");
            }
            auto parsed = parser::player(*root, decipher);
            if (!parsed) {
                failures += std::string(tag) + ": ";
                if (parsed.error().message.starts_with("LOGIN_REQUIRED")) {
                    failures += "LOGIN_REQUIRED";
                } else {
                    failures += parsed.error().message;
                }
                failures += "; ";
                return fail("tv");
            }
            parsed->cpn = cpn;
            auto rawNParsed = *parsed;
            const std::string nStat = deobfuscateN(*parsed);
            const std::vector<std::string> tvStreamHeaders{
                "User-Agent: Mozilla/5.0 (SMART-TV; Linux; Tizen 2.4.0) "
                "AppleWebKit/538.1 (KHTML, like Gecko) Version/2.4.0 TV Safari/538.1",
                "Origin: https://www.youtube.com",
                "Referer: https://www.youtube.com/tv",
            };
            const auto dropItag18IfAdaptive = [](Player& pl) {
                const bool hasAdaptive = std::ranges::any_of(pl.formats, [](const Format& f) {
                    return !f.url.empty() && f.itag != 18;
                });
                if (hasAdaptive) {
                    std::erase_if(pl.formats, [](const Format& f) { return f.itag == 18; });
                }
            };
            // Variant 0: JS sig, NO &pot= (MediaServiceCore TV_TIZEN uses TokenPolicy.NONE).
            long noPotStatus = 0;
            if (probeStream(*parsed, tvStreamHeaders, noPotStatus)) {
                dropItag18IfAdaptive(*parsed);
                return parsed;
            }
            long bareStatus = 0;
            if (probeStream(*parsed, {}, bareStatus)) {
                dropItag18IfAdaptive(*parsed);
                return parsed;
            }
            long r0Status = 0;
            int r0Itag = 0;
            for (const auto& f : parsed->formats) {
                if (!f.url.empty() && f.itag != 18) {
                    r0Itag = f.itag;
                    std::string r0Url = f.url + ((f.url.find('?') == std::string::npos) ? "?range=0-1" : "&range=0-1");
                    if (auto r0 = m_http.send({.url = r0Url, .headers = tvStreamHeaders})) {
                        r0Status = r0->status;
                    }
                    break;
                }
            }
            std::string urlDiag;
            long hdrRangeStatus = 0;
            {
                std::string sampleUrl;
                for (const auto& f : parsed->formats) {
                    if (!f.url.empty() && f.itag != 18) {
                        sampleUrl = f.url;
                        break;
                    }
                }
                if (sampleUrl.empty()) {
                    for (const auto& f : parsed->formats) {
                        if (!f.url.empty()) {
                            sampleUrl = f.url;
                            break;
                        }
                    }
                }
                if (!sampleUrl.empty()) {
                    auto hdrs = tvStreamHeaders;
                    hdrs.push_back("Range: bytes=0-1");
                    if (auto hr = m_http.send({.url = sampleUrl, .headers = hdrs})) {
                        hdrRangeStatus = hr->status;
                    }
                    const auto getParam = [](std::string_view u, std::string_view key) -> std::string {
                        const std::string needle1 = "?" + std::string(key) + "=";
                        const std::string needle2 = "&" + std::string(key) + "=";
                        auto pos = u.find(needle1);
                        if (pos == std::string_view::npos) pos = u.find(needle2);
                        if (pos == std::string_view::npos) return {};
                        pos += key.size() + 2;
                        const auto end = u.find('&', pos);
                        return std::string(u.substr(pos, end == std::string_view::npos ? end : (end - pos)));
                    };
                    const auto cVal = getParam(sampleUrl, "c");
                    const auto ipVal = getParam(sampleUrl, "ip");
                    const char* ipType = ipVal.empty() ? "none" : (ipVal.find(':') != std::string::npos || ipVal.find("%3A") != std::string::npos || ipVal.find("%3a") != std::string::npos ? "v6" : "v4");
                    const bool hasSig = !getParam(sampleUrl, "sig").empty() || !getParam(sampleUrl, "signature").empty();
                    const bool hasN = !getParam(sampleUrl, "n").empty();
                    const bool hasPot = !getParam(sampleUrl, "pot").empty();
                    std::size_t scCount = 0;
                    for (std::size_t pos = 0; (pos = resp->body.find("signatureCipher", pos)) != std::string::npos; pos += 15) {
                        ++scCount;
                    }
                    urlDiag = "c=" + (cVal.empty() ? "none" : cVal) +
                              ",ip=" + ipType +
                              ",sig=" + (hasSig ? "1" : "0") +
                              ",n=" + (hasN ? "1" : "0") +
                              ",pot=" + (hasPot ? "1" : "0") +
                              ",sc=" + std::to_string(scCount) +
                              ",hr=" + std::to_string(hdrRangeStatus);
                }
            }
            if (r0Itag == 0) {
                for (const auto& f : parsed->formats) {
                    if (!f.url.empty()) {
                        r0Itag = f.itag;
                        std::string r0Url = f.url + ((f.url.find('?') == std::string::npos) ? "?range=0-1" : "&range=0-1");
                        if (auto r0 = m_http.send({.url = r0Url, .headers = tvStreamHeaders})) {
                            r0Status = r0->status;
                        }
                        break;
                    }
                }
            }
            long rawNStatus = 0;
            if (probeStream(rawNParsed, tvStreamHeaders, rawNStatus)) {
                dropItag18IfAdaptive(rawNParsed);
                return rawNParsed;
            }
            long ppnStatus = 0;
            if (!manifest.playerId.empty()) {
                auto ppnParsed = rawNParsed;
                std::string oldN;
                std::string newN;
                for (auto& f : ppnParsed.formats) {
                    const auto rawParam = extractNParam(f.url);
                    if (rawParam.empty()) {
                        continue;
                    }
                    const auto decIn = urlDecodeSimple(rawParam);
                    if (decIn != oldN) {
                        oldN = decIn;
                        newN = pipepipeDecode(manifest.playerId, "n", decIn);
                    }
                    if (!newN.empty() && newN != decIn) {
                        replaceNParam(f.url, rawParam, newN);
                    }
                }
                if (probeStream(ppnParsed, tvStreamHeaders, ppnStatus)) {
                    dropItag18IfAdaptive(ppnParsed);
                    return ppnParsed;
                }
            }
            // Variant A: JS sig + video-bound &pot=
            auto withPot = *parsed;
            for (auto& fmt : withPot.formats) {
                appendPoTokenParam(fmt.url, poToken.streamToken);
            }
            long streamStatus = 0;
            if (probeStream(withPot, tvStreamHeaders, streamStatus)) {
                return withPot;
            }
            // Variant B: JS sig + visitorData-bound &pot= (playerToken)
            long sesPotStatus = 0;
            if (!poToken.playerToken.empty()) {
                auto withSesPot = *parsed;
                for (auto& fmt : withSesPot.formats) {
                    appendPoTokenParam(fmt.url, poToken.playerToken);
                }
                if (probeStream(withSesPot, tvStreamHeaders, sesPotStatus)) {
                    return withSesPot;
                }
            }
            // Variant C: PipePipe sig + video-bound/visitorData-bound &pot=
            long ppStatus = 0;
            if (!manifest.playerId.empty()) {
                const auto ppDecipher = [this, &manifest](std::string_view sig) -> std::string {
                    return pipepipeDecode(manifest.playerId, "sig", sig);
                };
                if (auto ppParsed = parser::player(*root, ppDecipher)) {
                    ppParsed->cpn = cpn;
                    (void)deobfuscateN(*ppParsed);
                    auto ppVid = *ppParsed;
                    for (auto& fmt : ppVid.formats) {
                        appendPoTokenParam(fmt.url, poToken.streamToken);
                    }
                    if (probeStream(ppVid, tvStreamHeaders, ppStatus)) {
                        return ppVid;
                    }
                    if (!poToken.playerToken.empty()) {
                        for (auto& fmt : ppParsed->formats) {
                            appendPoTokenParam(fmt.url, poToken.playerToken);
                        }
                        if (probeStream(*ppParsed, tvStreamHeaders, ppStatus)) {
                            return ppParsed;
                        }
                    }
                }
            }
            failures += std::string(tag) + ": r0=" + std::to_string(r0Status) +
                        "@" + std::to_string(r0Itag) +
                        " " + urlDiag +
                        " (sts=" + (tvStsValue.empty() ? "none" : tvStsValue) +
                        ",vd=" + std::string(vdSrc) +
                        ",oa=" + (sentOAuth ? "y" : "n") +
                        "," + nStat + "); ";
            return fail("tv");
        };

        int mwebAnonDiag = 0;
        for (const bool withCookies : {false, true}) {
            if (withCookies && youtubeCookies.empty()) {
                continue;
            }
            const auto& mweb = clientProfile(ClientKind::Mweb);
            auto body = openBody();
            body.field("videoId", videoId)
                .field("cpn", cpn)
                .field("contentCheckOk", true)
                .field("racyCheckOk", true);
            if (!manifest.signatureTimestamp.empty()) {
                body.beginObject("playbackContext")
                    .beginObject("contentPlaybackContext")
                    .field("signatureTimestamp", std::stoll(manifest.signatureTimestamp))
                    .endObject()
                    .endObject();
            }
            body.beginObject("context")
                .beginObject("client")
                .field("clientName", mweb.name)
                .field("clientVersion", mweb.version)
                .field("osName", "Android")
                .field("osVersion", mweb.osVersion)
                .field("platform", "MOBILE")
                .field("hl", m_locale.language)
                .field("gl", m_locale.region);
            if (!withCookies && !webVisitor.empty()) {
                body.field("visitorData", webVisitor);
            }
            body.endObject()
                .endObject();
            if (!withCookies && !webVisitor.empty() && !mwebPoToken.playerToken.empty()) {
                body.beginObject("serviceIntegrityDimensions")
                    .field("poToken", mwebPoToken.playerToken)
                    .endObject();
            }
            body.endObject();

            std::vector<std::string> headers{
                std::string(http::kJsonContentType),
                "User-Agent: " + userAgent(ClientKind::Mweb),
                "X-YouTube-Client-Name: " + std::to_string(mweb.id),
                "X-YouTube-Client-Version: " + std::string(mweb.version),
                "Origin: https://www.youtube.com",
                "X-Origin: https://www.youtube.com",
                "Referer: https://www.youtube.com/",
            };
            if (withCookies) {
                headers.push_back("Cookie: " + std::string(youtubeCookies));
                if (const auto auth = sapisidAuthorization(youtubeCookies, "https://www.youtube.com");
                    !auth.empty()) {
                    headers.push_back("Authorization: " + auth);
                }
            }
            if (!withCookies && !webVisitor.empty()) {
                headers.push_back("X-Goog-Visitor-Id: " + webVisitor);
            }
            http::Request req{
                .method = http::Method::Post,
                .url = "https://www.youtube.com/youtubei/v1/player" + std::string(kQuery),
                .headers = std::move(headers),
                .body = body.take(),
                .retryOnStall = true,
            };
            if (auto resp = m_http.send(req); resp && resp->ok()) {
                if (auto root = json::parse(resp->body)) {
                    if (auto parsed = parser::player(*root, decipher)) {
                        parsed->cpn = cpn;
                        parsed->poToken = mwebPoToken.streamToken;
                        parsed->sabrClientVersion = std::string(mweb.version);
                        parsed->sabrClientId = 2;
                        parsed->sabrCookie = withCookies ? std::string(youtubeCookies) : std::string();
                        if (const auto respVd = std::string(parser::visitorData(*root)); !respVd.empty()) {
                            parsed->sabrVisitorData = respVd;
                        } else if (!withCookies) {
                            parsed->sabrVisitorData = webVisitor;
                        }
                        parsed->sabrMwebDiag = withCookies ? mwebAnonDiag : 5;
                        if (withCookies && !mwebPoToken.streamToken.empty()) {
                            // Keep content-bound (videoId) PoToken with session cookies.
                            parsed->sabrPoTokenBinding.clear();
                            parsed->sabrMwebDiag = 13;
                        }
                        const std::string nStat = deobfuscateN(*parsed);
                        for (auto& fmt : parsed->formats) {
                            if (!fmt.url.empty()) {
                                appendPoTokenParam(fmt.url, mwebPoToken.streamToken);
                            }
                        }
                        long streamStatus = 0;
                        bool streamOk = false;
                        const auto directIt = std::ranges::find_if(parsed->formats, [](const Format& f) {
                            return !f.url.empty();
                        });
                        if (directIt != parsed->formats.end()) {
                            const auto& firstFmt = *directIt;
                            const std::string_view probeRange =
                                firstFmt.contentLength > 2097152 ? "2097152-2097153" : (firstFmt.contentLength > 1048576 ? "1048576-1048577" : "0-1");
                            std::string probeUrl = firstFmt.url;
                            probeUrl += (probeUrl.find('?') == std::string::npos) ? "?range=" : "&range=";
                            probeUrl += probeRange;
                            if (auto probe = m_http.send({
                                    .url = probeUrl,
                                    .headers = {"User-Agent: " + userAgent(ClientKind::Mweb)},
                                })) {
                                streamStatus = probe->status;
                                streamOk = probe->ok();
                            }
                        } else if (!parsed->serverAbrStreamingUrl.empty() &&
                                   !parsed->videoPlaybackUstreamerConfig.empty() &&
                                   !mwebPoToken.streamToken.empty()) {
                            streamStatus = 200;
                            streamOk = true;
                        }
                        if (streamOk) {
                            const bool hasSabrHd = !parsed->serverAbrStreamingUrl.empty() &&
                                                   !parsed->videoPlaybackUstreamerConfig.empty() &&
                                                   std::ranges::any_of(parsed->formats, [](const Format& f) {
                                                       return f.sabr && f.height > 360;
                                                   });
                            const bool hasDirectHd = std::ranges::any_of(parsed->formats, [](const Format& f) {
                                return !f.url.empty() && f.height > 360;
                            });
                            if (hasDirectHd) {
                                return parsed;
                            }
                            if (hasSabrHd) {
                                // Prefer direct non-SABR HD from WEB/WEB_SAFARI/EMBEDDED/TV below;
                                // keep MWEB SABR as fallback if none return a direct stream.
                                saveFallback(std::move(*parsed), !parsed->poToken.empty(), "mweb_sabr");
                                continue;
                            }
                            if (!withCookies) { mwebAnonDiag = 4; }
                            saveFallback(std::move(*parsed), !mwebPoToken.streamToken.empty(), nStat + (mwebPoToken.streamToken.empty() ? ",no-pot" : ",pot"));
                        } else if (!withCookies) {
                            mwebAnonDiag = 3;
                        }
                        failures += "MWEB: stream HTTP " + std::to_string(streamStatus) + " (" + nStat + (mwebPoToken.streamToken.empty() ? ",no-pot" : ",pot") + "); ";
                    } else {
                        if (!withCookies) { mwebAnonDiag = 2; }
                        const auto errMsg = json::string(*root, "/error/message");
                        failures += "MWEB: ";
                        failures += !errMsg.empty() ? std::string(errMsg) : parsed.error().message;
                        failures += "; ";
                    }
                }
            } else {
                if (!withCookies) { mwebAnonDiag = 1; }
                failures += "MWEB: HTTP ";
                if (resp) {
                    failures += std::to_string(resp->status);
                    if (auto errRoot = json::parse(resp->body)) {
                        if (const auto msg = json::string(*errRoot, "/error/message"); !msg.empty()) {
                            failures += " (" + std::string(msg) + ")";
                        }
                    }
                } else {
                    failures += resp.error().message;
                }
                failures += "; ";
            }
        }

        if (!youtubeCookies.empty()) {
            // Fallback 4: WEB client with cookies + SAPISIDHASH (same headers as channelTab) + sig/n decode.
            constexpr std::string_view kWebVersion = "2.20260708.00.00";
            auto webBody = openBody();
            webBody.field("videoId", videoId)
                .field("cpn", cpn)
                .field("contentCheckOk", true)
                .field("racyCheckOk", true);
            if (!manifest.signatureTimestamp.empty()) {
                webBody.beginObject("playbackContext")
                    .beginObject("contentPlaybackContext")
                    .field("signatureTimestamp", std::stoll(manifest.signatureTimestamp))
                    .endObject()
                    .endObject();
            }
            webBody.beginObject("context")
                .beginObject("client")
                .field("hl", m_locale.language)
                .field("gl", m_locale.region)
                .field("clientName", "WEB")
                .field("clientVersion", kWebVersion)
                .field("originalUrl", "https://www.youtube.com")
                .field("platform", "DESKTOP")
                .field("utcOffsetMinutes", std::int64_t{0});
            // Do not send TV_SAMSUNG visitorData on logged-in WEB /player requests.
            webBody.endObject()
                .beginObject("request")
                .beginArray("internalExperimentFlags")
                .endArray()
                .field("useSsl", true)
                .endObject()
                .beginObject("user")
                .field("lockedSafetyMode", false)
                .endObject()
                .endObject();
            if (!mwebPoToken.playerToken.empty()) {
                webBody.beginObject("serviceIntegrityDimensions")
                    .field("poToken", mwebPoToken.playerToken)
                    .endObject();
            }
            webBody.endObject();

            std::vector<std::string> webHeaders{
                std::string(http::kJsonContentType),
                "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
                "Origin: https://www.youtube.com",
                "Referer: https://www.youtube.com",
                "X-Origin: https://www.youtube.com",
                "X-YouTube-Client-Name: 1",
                "X-YouTube-Client-Version: " + std::string(kWebVersion),
                "DNT: 1",
                "Cookie: " + std::string(youtubeCookies),
            };
            // Let logged-in cookies govern WEB /player identity rather than TV_SAMSUNG visitorData.
            if (const auto auth = sapisidAuthorization(youtubeCookies); !auth.empty()) {
                webHeaders.push_back("Authorization: " + auth);
            }
            http::Request webReq{
                .method = http::Method::Post,
                .url = "https://www.youtube.com/youtubei/v1/player" + std::string(kQuery),
                .headers = std::move(webHeaders),
                .body = webBody.take(),
                .retryOnStall = true,
            };
            if (auto wResp = m_http.send(webReq); wResp && wResp->ok()) {
                if (auto wRoot = json::parse(wResp->body)) {
                    if (auto parsed = parser::player(*wRoot, decipher)) {
                        parsed->cpn = cpn;
                        const std::string nStat = deobfuscateN(*parsed);
                        for (auto& fmt : parsed->formats) {
                            appendPoTokenParam(fmt.url, mwebPoToken.streamToken);
                        }
                        long streamStatus = 0;
                        bool streamOk = false;
                        const auto directIt = std::ranges::find_if(parsed->formats, [](const Format& f) {
                            return !f.url.empty();
                        });
                        if (directIt != parsed->formats.end()) {
                            const auto& firstFmt = *directIt;
                            const std::string_view probeRange =
                                firstFmt.contentLength > 2097152 ? "2097152-2097153" : (firstFmt.contentLength > 1048576 ? "1048576-1048577" : "0-1");
                            std::string probeUrl = firstFmt.url;
                            probeUrl += (probeUrl.find('?') == std::string::npos) ? "?range=" : "&range=";
                            probeUrl += probeRange;
                            if (auto probe = m_http.send({
                                    .url = probeUrl,
                                    .headers = {
                                        "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
                                        "Origin: https://www.youtube.com",
                                        "Referer: https://www.youtube.com/",
                                    },
                                })) {
                                streamStatus = probe->status;
                                streamOk = probe->ok();
                            }
                        } else if (!parsed->serverAbrStreamingUrl.empty() &&
                                   !parsed->videoPlaybackUstreamerConfig.empty() &&
                                   !mwebPoToken.streamToken.empty()) {
                            parsed->poToken = mwebPoToken.streamToken;
                            parsed->sabrClientVersion = std::string(kWebVersion);
                            parsed->sabrClientId = 1;
                            parsed->sabrCookie = std::string(youtubeCookies);
                            if (const auto respVd = std::string(parser::visitorData(*wRoot)); !respVd.empty()) {
                                parsed->sabrVisitorData = respVd;
                            }
                            // Keep content-bound (videoId) PoToken with session cookies.
                            parsed->sabrPoTokenBinding.clear();
                            parsed->sabrMwebDiag = 14;
                            streamStatus = 200;
                            streamOk = true;
                        }
                        if (streamOk) {
                            const bool hasDirectHd = std::ranges::any_of(parsed->formats, [](const Format& f) {
                                return !f.url.empty() && f.height > 360;
                            });
                            if (hasDirectHd) {
                                return parsed;
                            }
                            saveFallback(std::move(*parsed), !mwebPoToken.streamToken.empty(), "web_sabr");
                        }
                        failures += "WEB_AUTH: stream HTTP " + std::to_string(streamStatus) +
                                    " (" + nStat + potTag + "); ";
                    } else {
                        failures += "WEB_AUTH: " + parsed.error().message + "; ";
                    }
                }
            } else {
                failures += "WEB_AUTH: HTTP ";
                if (wResp) {
                    failures += std::to_string(wResp->status);
                    if (auto errRoot = json::parse(wResp->body)) {
                        if (const auto msg = json::string(*errRoot, "/error/message"); !msg.empty()) {
                            failures += " (" + std::string(msg) + ")";
                        }
                    }
                } else {
                    failures += wResp.error().message;
                }
                failures += "; ";
            }
        }

        // Try WEB_SAFARI (cookies + SAPISIDHASH + PoToken + Safari UA for non-SABR HD).
        if (!youtubeCookies.empty()) {
            constexpr std::string_view kSafariUa =
                "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 "
                "(KHTML, like Gecko) Version/15.5 Safari/605.1.15,gzip(gfe)";
            constexpr std::string_view kSafariVer = "2.20260708.00.00";
            auto body = openBody();
            body.field("videoId", videoId)
                .field("cpn", cpn)
                .field("contentCheckOk", true)
                .field("racyCheckOk", true);
            if (!manifest.signatureTimestamp.empty()) {
                body.beginObject("playbackContext")
                    .beginObject("contentPlaybackContext")
                    .field("signatureTimestamp", std::stoll(manifest.signatureTimestamp))
                    .endObject()
                    .endObject();
            }
            body.beginObject("context")
                .beginObject("client")
                .field("hl", m_locale.language)
                .field("gl", m_locale.region)
                .field("clientName", "WEB")
                .field("clientVersion", kSafariVer)
                .field("platform", "DESKTOP");
            if (!sessionVisitor.empty()) {
                body.field("visitorData", sessionVisitor);
            }
            body.endObject()
                .beginObject("user")
                .field("lockedSafetyMode", false)
                .endObject()
                .endObject();
            if (!mwebPoToken.playerToken.empty()) {
                body.beginObject("serviceIntegrityDimensions")
                    .field("poToken", mwebPoToken.playerToken)
                    .endObject();
            }
            body.endObject();

            std::vector<std::string> headers{
                std::string(http::kJsonContentType),
                "User-Agent: " + std::string(kSafariUa),
                "Origin: https://www.youtube.com",
                "Referer: https://www.youtube.com/",
                "X-YouTube-Client-Name: 1",
                "X-YouTube-Client-Version: " + std::string(kSafariVer),
                "Cookie: " + std::string(youtubeCookies),
            };
            if (!sessionVisitor.empty()) {
                headers.push_back("X-Goog-Visitor-Id: " + sessionVisitor);
            }
            if (const auto auth = sapisidAuthorization(youtubeCookies, "https://www.youtube.com");
                !auth.empty()) {
                headers.push_back("Authorization: " + auth);
            }
            http::Request req{
                .method = http::Method::Post,
                .url = "https://www.youtube.com/youtubei/v1/player" + std::string(kQuery),
                .headers = std::move(headers),
                .body = body.take(),
                .retryOnStall = true,
            };
            if (auto resp = m_http.send(req); resp && resp->ok()) {
                if (auto root = json::parse(resp->body)) {
                    if (auto parsed = parser::player(*root, decipher)) {
                        parsed->cpn = cpn;
                        const std::string nStat = deobfuscateN(*parsed);
                        for (auto& fmt : parsed->formats) {
                            appendPoTokenParam(fmt.url, mwebPoToken.streamToken);
                        }
                        long streamStatus = 0;
                        if (probeStream(*parsed,
                                        {"User-Agent: " + std::string(kSafariUa),
                                         "Origin: https://www.youtube.com",
                                         "Referer: https://www.youtube.com/"},
                                        streamStatus)) {
                            if (hasHdFormats(*parsed)) {
                                return parsed;
                            }
                            saveFallback(std::move(*parsed), !mwebPoToken.streamToken.empty(),
                                         "SAFARI(" + nStat + potTag + ")");
                        } else {
                            webFailures += "SAFARI: stream HTTP " + std::to_string(streamStatus) +
                                           " (" + nStat + potTag + "); ";
                        }
                    } else {
                        webFailures += "SAFARI: " + parsed.error().message + "; ";
                    }
                }
            } else {
                webFailures += "SAFARI: HTTP ";
                webFailures += resp ? std::to_string(resp->status) : resp.error().message;
                webFailures += "; ";
            }
        }

        // Try TV_TIZEN first (matches MediaServiceCore PhoneSourcePlanner.java: second after VISIONOS).
        if (m_session.signedIn()) {
            if (auto p = tryTvSamsung(true, "TV_TIZEN_AUTH")) {
                return p;
            }
        }
        if (auto p = tryTvSamsung(false, "TV_TIZEN")) {
            return p;
        }

        // Try WEB_EMBEDDED_PLAYER with embed page identity (encryptedHostFlags + visitorData),
        // matching MediaServiceCore YtCfgService.EmbedIdentity / QueryBuilder.kt.
        {
            constexpr std::string_view kEmbedUa =
                "Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 "
                "(KHTML, like Gecko) Version/26.0 Safari/605.1.15";
            std::string encryptedHostFlags;
            std::string embedVisitorData;
            const auto extractJsonString = [](std::string_view html, std::string_view key) -> std::string {
                const std::string rawNeedle = "\"" + std::string(key) + "\":\"";
                if (const std::size_t pos = html.find(rawNeedle); pos != std::string_view::npos) {
                    const std::size_t valStart = pos + rawNeedle.size();
                    const std::size_t valEnd = html.find('"', valStart);
                    if (valEnd != std::string_view::npos && valEnd > valStart) {
                        return std::string(html.substr(valStart, valEnd - valStart));
                    }
                }
                const std::string escNeedle = "\\\"" + std::string(key) + "\\\":\\\"";
                if (const std::size_t pos = html.find(escNeedle); pos != std::string_view::npos) {
                    const std::size_t valStart = pos + escNeedle.size();
                    const std::size_t valEnd = html.find("\\\"", valStart);
                    if (valEnd != std::string_view::npos && valEnd > valStart) {
                        return std::string(html.substr(valStart, valEnd - valStart));
                    }
                }
                return {};
            };
            if (auto embedPage = m_http.send({
                    .method = http::Method::Get,
                    .url = "https://www.youtube.com/embed/" + std::string(videoId) + "?html5=1",
                    .headers = {"User-Agent: " + std::string(kEmbedUa)},
                });
                embedPage && embedPage->ok()) {
                encryptedHostFlags = extractJsonString(embedPage->body, "encryptedHostFlags");
                embedVisitorData = extractJsonString(embedPage->body, "VISITOR_DATA");
                if (embedVisitorData.empty()) {
                    embedVisitorData = extractJsonString(embedPage->body, "visitorData");
                }
            }

            auto body = openBody();
            body.field("videoId", videoId)
                .field("cpn", cpn)
                .field("contentCheckOk", true)
                .field("racyCheckOk", true);
            if (!manifest.signatureTimestamp.empty() || !encryptedHostFlags.empty()) {
                body.beginObject("playbackContext")
                    .beginObject("contentPlaybackContext");
                if (!manifest.signatureTimestamp.empty()) {
                    body.field("signatureTimestamp", std::stoll(manifest.signatureTimestamp));
                }
                if (!encryptedHostFlags.empty()) {
                    body.field("encryptedHostFlags", encryptedHostFlags);
                }
                body.endObject()
                    .endObject();
            }
            body.beginObject("context")
                .beginObject("client")
                .field("hl", m_locale.language)
                .field("gl", m_locale.region)
                .field("clientName", "WEB_EMBEDDED_PLAYER")
                .field("clientVersion", "2.20260708.00.00")
                .field("clientScreen", "EMBED")
                .field("platform", "DESKTOP");
            if (!embedVisitorData.empty()) {
                body.field("visitorData", embedVisitorData);
            }
            body.endObject()
                .beginObject("thirdParty")
                .field("embedUrl", "https://www.reddit.com/")
                .endObject()
                .beginObject("user")
                .field("lockedSafetyMode", false)
                .endObject()
                .endObject();
            body.endObject();

            const std::string embedReferer = "https://www.youtube.com/embed/" + std::string(videoId) + "?html5=1";
            std::vector<std::string> headers{
                std::string(http::kJsonContentType),
                "User-Agent: " + std::string(kEmbedUa),
                "Origin: https://www.youtube.com",
                "Referer: " + embedReferer,
                "X-YouTube-Client-Name: 56",
                "X-YouTube-Client-Version: 2.20260708.00.00",
            };
            if (!embedVisitorData.empty()) {
                headers.push_back("X-Goog-Visitor-Id: " + embedVisitorData);
            }
            http::Request req{
                .method = http::Method::Post,
                .url = "https://www.youtube.com/youtubei/v1/player" + std::string(kQuery),
                .headers = std::move(headers),
                .body = body.take(),
                .retryOnStall = true,
            };
            if (auto resp = m_http.send(req); resp && resp->ok()) {
                if (auto root = json::parse(resp->body)) {
                    if (auto parsed = parser::player(*root, decipher)) {
                        parsed->cpn = cpn;
                        const std::string nStat = deobfuscateN(*parsed);
                        long streamStatus = 0;
                        if (probeStream(*parsed,
                                        {"User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) "
                                         "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 "
                                         "Safari/605.1.15",
                                         "Origin: https://www.youtube.com",
                                         "Referer: " + embedReferer},
                                        streamStatus)) {
                            if (hasHdFormats(*parsed)) {
                                return parsed;
                            }
                            saveFallback(std::move(*parsed), false,
                                         "WEB_EMB(" + nStat + ",no-pot)");
                        } else {
                            failures += "WEB_EMB: stream HTTP " + std::to_string(streamStatus) +
                                        " (" + nStat + potTag + "); ";
                        }
                    } else {
                        failures += "WEB_EMB: " + parsed.error().message + " (fl=" + (encryptedHostFlags.empty() ? "0" : "1") + ",vd=" + (embedVisitorData.empty() ? "0" : "1") + "); ";
                    }
                }
            } else {
                failures += "WEB_EMB: HTTP ";
                failures += resp ? std::to_string(resp->status) : resp.error().message;
                failures += "; ";
            }
        }

        // Try TVHTML5_SIMPLY (youtube-source 2026 non-SABR client).
        {
            auto body = openBody();
            body.field("videoId", videoId)
                .field("cpn", cpn)
                .field("contentCheckOk", true)
                .field("racyCheckOk", true)
                .beginObject("attestationRequest")
                .field("omitBotguardData", true)
                .endObject();
            if (!manifest.signatureTimestamp.empty()) {
                body.beginObject("playbackContext")
                    .beginObject("contentPlaybackContext")
                    .field("signatureTimestamp", std::stoll(manifest.signatureTimestamp))
                    .endObject()
                    .endObject();
            }
            body.beginObject("context")
                .beginObject("client")
                .field("clientName", "TVHTML5_SIMPLY")
                .field("clientVersion", "1.0")
                .field("hl", m_locale.language)
                .field("gl", m_locale.region);
            if (!sessionVisitor.empty()) {
                body.field("visitorData", sessionVisitor);
            }
            body.endObject()
                .endObject();
            if (!poToken.playerToken.empty()) {
                body.beginObject("serviceIntegrityDimensions")
                    .field("poToken", poToken.playerToken)
                    .endObject();
            }
            body.endObject();

            std::vector<std::string> headers{
                std::string(http::kJsonContentType),
                "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
                "X-YouTube-Client-Name: 74",
                "X-YouTube-Client-Version: 1.0",
                "Origin: https://www.youtube.com",
                "Referer: https://www.youtube.com/",
            };
            // TVHTML5_SIMPLY does not support auth (matches MediaServiceCore AppClient.kt:156).
            if (!sessionVisitor.empty()) {
                headers.push_back("X-Goog-Visitor-Id: " + sessionVisitor);
            }
            http::Request req{
                .method = http::Method::Post,
                .url = "https://www.youtube.com/youtubei/v1/player" + std::string(kQuery),
                .headers = std::move(headers),
                .body = body.take(),
                .retryOnStall = true,
            };
            if (auto resp = m_http.send(req); resp && resp->ok()) {
                if (auto root = json::parse(resp->body)) {
                    if (auto parsed = parser::player(*root, decipher)) {
                        parsed->cpn = cpn;
                        const std::string nStat = deobfuscateN(*parsed);
                        for (auto& fmt : parsed->formats) {
                            appendPoTokenParam(fmt.url, poToken.streamToken);
                        }
                        long streamStatus = 0;
                        if (probeStream(*parsed,
                                        {"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
                                         "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 "
                                         "Safari/537.36",
                                         "Origin: https://www.youtube.com",
                                         "Referer: https://www.youtube.com/"},
                                        streamStatus)) {
                            if (hasHdFormats(*parsed)) {
                                return parsed;
                            }
                            saveFallback(std::move(*parsed), !poToken.streamToken.empty(),
                                         "TV_SIMPLY(" + nStat + potTag + ")");
                        } else {
                            failures += "TV_SIMPLY: stream HTTP " + std::to_string(streamStatus) +
                                        " (" + nStat + potTag + "); ";
                        }
                    } else {
                        failures += "TV_SIMPLY: " + parsed.error().message + "; ";
                    }
                }
            } else {
                failures += "TV_SIMPLY: HTTP ";
                failures += resp ? std::to_string(resp->status) : resp.error().message;
                failures += "; ";
            }
        }

        // Try TVHTML5 Cobalt (kmep-main 7.20260707.07.00 on www.youtube.com) first, then Tizen.
        {
            auto body = openBody();
            body.field("videoId", videoId)
                .field("cpn", cpn)
                .field("contentCheckOk", true)
                .field("racyCheckOk", true)
                .beginObject("playbackContext")
                .beginObject("contentPlaybackContext")
                .field("html5Preference", "HTML5_PREF_WANTS");
            if (!manifest.signatureTimestamp.empty()) {
                body.field("signatureTimestamp", std::stoll(manifest.signatureTimestamp));
            }
            body.endObject()
                .endObject()
                .beginObject("context")
                .beginObject("client")
                .field("clientName", "TVHTML5")
                .field("clientVersion", "7.20260707.07.00")
                .field("hl", m_locale.language)
                .field("gl", m_locale.region);
            if (!sessionVisitor.empty()) {
                body.field("visitorData", sessionVisitor);
            }
            body.endObject()
                .endObject();
            if (!poToken.playerToken.empty()) {
                body.beginObject("serviceIntegrityDimensions")
                    .field("poToken", poToken.playerToken)
                    .endObject();
            }
            body.endObject();

            std::vector<std::string> headers{
                std::string(http::kJsonContentType),
                "User-Agent: Mozilla/5.0 (ChromiumStylePlatform) Cobalt/25.lts.30.1034943-gold "
                "(unlike Gecko), Unknown_TV_Unknown_0/Unknown (Unknown, Unknown)",
                "X-YouTube-Client-Name: 7",
                "X-YouTube-Client-Version: 7.20260707.07.00",
                "Origin: https://www.youtube.com",
                "Referer: https://www.youtube.com/tv",
            };
            if (!sessionVisitor.empty()) {
                headers.push_back("X-Goog-Visitor-Id: " + sessionVisitor);
            }
            if (!youtubeCookies.empty()) {
                headers.push_back("Cookie: " + std::string(youtubeCookies));
                if (const auto auth = sapisidAuthorization(youtubeCookies, "https://www.youtube.com");
                    !auth.empty()) {
                    headers.push_back("Authorization: " + auth);
                }
            }
            http::Request req{
                .method = http::Method::Post,
                .url = "https://www.youtube.com/youtubei/v1/player" + std::string(kQuery),
                .headers = std::move(headers),
                .body = body.take(),
                .retryOnStall = true,
            };
            if (auto resp = m_http.send(req); resp && resp->ok()) {
                if (auto root = json::parse(resp->body)) {
                    if (auto parsed = parser::player(*root, decipher)) {
                        parsed->cpn = cpn;
                        const std::string nStat = deobfuscateN(*parsed);
                        for (auto& fmt : parsed->formats) {
                            appendPoTokenParam(fmt.url, poToken.streamToken);
                        }
                        long streamStatus = 0;
                        if (probeStream(*parsed,
                                        {"User-Agent: Mozilla/5.0 (ChromiumStylePlatform) "
                                         "Cobalt/25.lts.30.1034943-gold (unlike Gecko), "
                                         "Unknown_TV_Unknown_0/Unknown (Unknown, Unknown)"},
                                        streamStatus)) {
                            if (hasHdFormats(*parsed)) {
                                return parsed;
                            }
                            saveFallback(std::move(*parsed), !poToken.streamToken.empty(), nStat + potTag);
                        } else {
                            failures += "TV_COBALT: stream HTTP " + std::to_string(streamStatus) +
                                        " (" + nStat + potTag + "); ";
                        }
                    } else {
                        failures += "TV_COBALT: " + parsed.error().message + "; ";
                    }
                }
            } else {
                failures += "TV_COBALT: HTTP ";
                failures += resp ? std::to_string(resp->status) : resp.error().message;
                failures += "; ";
            }
        }

        if (bestFallback) {
            std::string out;
            const auto appendTag = [&](std::string_view key, std::size_t maxLen) {
                const auto kPos = failures.find(key);
                if (kPos != std::string::npos) {
                    const auto end = failures.find(';', kPos);
                    const auto len = (end == std::string::npos) ? maxLen : std::min(maxLen, end - kPos + 1);
                    out += failures.substr(kPos, len) + " ";
                }
            };
            appendTag("VISIONOS:", 100);
            appendTag("TV_TIZEN_AUTH:", 140);
            appendTag("TV_TIZEN:", 120);
            appendTag("WEB_EMB:", 120);
            appendTag("TV_SIMPLY:", 80);
            appendTag("TV_COBALT:", 80);
            appendTag("WEB_AUTH:", 80);
            if (out.empty()) {
                out = failures;
            }
            bestFallback->details.debugInfo = "fb[" + bestFallbackTag + "]: " + out;
            return std::move(*bestFallback);
        }
    }

    return fail("player: " + failures);
    };
    Result<Player> result = fetchFresh();
    if (result && !result->details.live && (!result->formats.empty() || !result->serverAbrStreamingUrl.empty())) {
        const auto now = std::chrono::steady_clock::now();
        std::scoped_lock lock(g_playerCacheMutex);
        if (g_playerCache.size() >= kPlayerCacheMax &&
            g_playerCache.find(cacheKey) == g_playerCache.end()) {
            auto oldest = g_playerCache.begin();
            for (auto it = g_playerCache.begin(); it != g_playerCache.end(); ++it) {
                if (it->second.expiresAt < oldest->second.expiresAt) {
                    oldest = it;
                }
            }
            g_playerCache.erase(oldest);
        }
        g_playerCache[cacheKey] = CachedPlayerEntry{*result, now + kPlayerCacheTtl};
    }
    return result;
}


Result<PlaybackTracking> Api::playbackTracking(
    std::string_view videoId,
    std::string_view cpn,
    std::string_view youtubeCookies) {

    // When web cookies are available, fetch the watch page HTML with the user's cookies
    // and extract ytInitialPlayerResponse so the tracking URLs belong to the signed-in session.
    if (!youtubeCookies.empty()) {
        constexpr std::string_view kWebUserAgent =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
            "(KHTML, like Gecko) Chrome/141.0.0.0 Safari/537.36";

        http::Request request{
            .method = http::Method::Get,
            .url = "https://www.youtube.com/watch?v=" + std::string(videoId) +
                   "&bpctr=9999999999&has_verified=1",
            .headers =
                {
                    "User-Agent: " + std::string(kWebUserAgent),
                    "Accept-Language: " + m_locale.language + ";q=0.9,en;q=0.8",
                    "Cookie: " + std::string(youtubeCookies),
                },
            .retryOnStall = true,
        };

        auto response = m_http.send(request);
        if (!response) {
            __android_log_print(ANDROID_LOG_ERROR, "SlopTubeTracking",
                                "Watch page request failed: %s",
                                response.error().message.c_str());
        } else if (!response->ok()) {
            __android_log_print(ANDROID_LOG_ERROR, "SlopTubeTracking",
                                "Watch page HTTP %ld", response->status);
        } else {
            const bool loggedIn =
                response->body.find("\"LOGGED_IN\":true") != std::string::npos;
            __android_log_print(loggedIn ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR,
                                "SlopTubeTracking",
                                "Watch page LOGGED_IN=%s (body=%zu)",
                                loggedIn ? "true" : "false",
                                response->body.size());
            const auto playerJson = extractInitialPlayerResponse(response->body);
            if (playerJson.empty()) {
                __android_log_print(ANDROID_LOG_ERROR, "SlopTubeTracking",
                                    "ytInitialPlayerResponse not found (body=%zu)",
                                    response->body.size());
            } else {
                std::string playerDoc(playerJson);
                if (auto root = json::parse(playerDoc)) {
                    if (auto parsed = parser::playbackTracking(*root)) {
                        return parsed;
                    } else {
                        __android_log_print(ANDROID_LOG_ERROR, "SlopTubeTracking",
                                            "Watch page tracking parse failed: %s",
                                            parsed.error().message.c_str());
                    }
                }
            }
        }
    }

    // Fallback to TV client OAuth when cookies are unavailable or MWEB did not return URLs.
    std::int64_t timestamp = 0;
    bool hasTimestamp = false;

    if (auto signatureTimestamp = tvSignatureTimestamp(m_http)) {
        const auto [ptr, ec] = std::from_chars(
            signatureTimestamp->data(),
            signatureTimestamp->data() + signatureTimestamp->size(),
            timestamp);

        hasTimestamp = ec == std::errc{} &&
                       ptr == signatureTimestamp->data() + signatureTimestamp->size();
    }

    auto body = openBody();

    body.field("videoId", videoId)
        .field("cpn", cpn)
        .field("contentCheckOk", true)
        .field("racyCheckOk", true);

    if (hasTimestamp) {
        body.beginObject("playbackContext")
            .beginObject("contentPlaybackContext")
            .field("html5Preference", "HTML5_PREF_WANTS")
            .field("signatureTimestamp", timestamp)
            .endObject()
            .endObject();
    }

    auto root = checked(Endpoint::Player, ClientKind::Tv, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }

    return parser::playbackTracking(*root);
}


Result<void> Api::trackPlayback(
    std::string_view playbackTrackingUrl,
    std::string_view watchtimeTrackingUrl,
    std::string_view cpn,
    std::int64_t durationSeconds,
    std::int64_t startPositionSeconds,
    std::int64_t positionSeconds,
    std::string_view youtubeCookies,
    bool sendPlayback,
    bool isPaused) {
    if (playbackTrackingUrl.empty() || cpn.empty()) {
        return fail("playback tracking: missing URL or CPN");
    }

    if (watchtimeTrackingUrl.empty()) {
        return fail("playback tracking: watchtime URL is empty");
    }

    // YouTube incluye la duración original en el parámetro len.
    // Conservamos ese valor para construir las peticiones.
    double videoLength = static_cast<double>(durationSeconds);

    const auto lenPos = playbackTrackingUrl.find("len=");
    if (lenPos != std::string_view::npos) {
        const auto start = lenPos + 4;
        const auto end = playbackTrackingUrl.find('&', start);
        const auto value = playbackTrackingUrl.substr(
            start,
            end == std::string_view::npos
                ? playbackTrackingUrl.size() - start
                : end - start);

        try {
            videoLength = std::stod(std::string(value));
        } catch (...) {
            return fail("playback tracking: invalid len parameter");
        }
    }

    // Utilizar la posición real alcanzada en el reproductor (en directos len puede ser 0).
    const bool hasFiniteLength = videoLength > 1.0;
    const auto maxPosition = hasFiniteLength
        ? static_cast<std::int64_t>(videoLength)
        : std::max<std::int64_t>(positionSeconds, 0);
    const auto watchedPosition = std::clamp(positionSeconds, std::int64_t{0}, maxPosition);
    const std::string watchedTime = std::to_string(watchedPosition);

    std::string visitorData;
    {
        const std::scoped_lock lock(m_visitorMutex);
        visitorData = m_visitorData;
    }

    const auto sendTracking = [&](std::string_view baseUrl,
                                  bool isWatchtime) -> Result<void> {
        if (baseUrl.empty()) {
            return {};
        }

        std::string url(baseUrl);

        const auto fragmentPos = url.find('#');
        std::string fragment;

        if (fragmentPos != std::string::npos) {
            fragment = url.substr(fragmentPos);
            url.resize(fragmentPos);
        }

        const auto queryPos = url.find('?');
        const std::string path = url.substr(0, queryPos);
        std::string query;
        bool hasEl = false;

        if (queryPos != std::string::npos) {
            std::string_view existing(
                url.data() + queryPos + 1,
                url.size() - queryPos - 1);

            while (!existing.empty()) {
                const auto separator = existing.find('&');
                const auto item = existing.substr(0, separator);
                const auto equals = item.find('=');
                const auto key = item.substr(0, equals);

                if (key == "el") {
                    hasEl = true;
                }

                if (key != "cpn" && key != "ver" &&
                    key != "cmt" && key != "st" &&
                    key != "et" && key != "state" &&
                    key != "final") {
                    if (!query.empty()) {
                        query += '&';
                    }
                    query += item;
                }

                if (separator == std::string_view::npos) {
                    break;
                }

                existing.remove_prefix(separator + 1);
            }
        }

        const auto append = [&](std::string_view parameter) {
            if (!query.empty()) {
                query += '&';
            }
            query += parameter;
        };

        const bool useCookies = !youtubeCookies.empty();
        const auto& activeProfile =
            clientProfile(useCookies ? ClientKind::Mweb : ClientKind::Tv);
        const std::int64_t rtSeconds = std::max<std::int64_t>(1, watchedPosition);

        append("ver=2");
        append("cpn=" + std::string(cpn));
        append("cmt=" + watchedTime);
        append("rt=" + std::to_string(rtSeconds));
        append("lact=" + std::to_string(rtSeconds * 1000));
        append("fmt=18");
        append("fs=0");
        append("volume=100");
        append("muted=0");
        append(useCookies ? "c=WEB" : "c=" + std::string(activeProfile.name));
        append("cver=" + std::string(activeProfile.version));
        if (!hasEl) {
            append(useCookies ? "el=detailpage" : "el=leanback");
        }

        if (isWatchtime) {
            const auto startPosition = std::clamp(
                startPositionSeconds,
                std::int64_t{0},
                maxPosition);

            if (startPosition >= watchedPosition) {
                return {};
            }

            append("st=" + std::to_string(startPosition));
            append("et=" + watchedTime);
            append("rti=" + std::to_string(rtSeconds));
            append("rtn=" + std::to_string(rtSeconds + 15));
            append(isPaused ? "state=paused" : "state=playing");
            if (hasFiniteLength && watchedPosition >= maxPosition - 1) {
                append("final=1");
            }
        } else if (watchedPosition > 0) {
            append("final=1");
        }

        url = path + '?' + query + fragment;

        constexpr std::string_view kWebUserAgent =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
            "(KHTML, like Gecko) Chrome/141.0.0.0 Safari/537.36";

        http::Request request{
            .method = http::Method::Get,
            .url = std::move(url),
            .headers =
                {
                    "User-Agent: " +
                        (useCookies ? std::string(kWebUserAgent)
                                    : userAgent(activeProfile.kind)),
                    "Origin: https://www.youtube.com",
                    useCookies ? "Referer: https://www.youtube.com/"
                               : "Referer: https://www.youtube.com/tv",
                },
            .retryOnStall = false,
        };

        if (!visitorData.empty()) {
            request.headers.push_back("X-Goog-Visitor-Id: " + visitorData);
        }

        if (useCookies) {
            request.headers.push_back("Cookie: " + std::string(youtubeCookies));
        } else if (m_session.signedIn()) {
            auto authorization = m_session.authorization();
            if (!authorization) {
                return std::unexpected(authorization.error());
            }

            request.headers.push_back("Authorization: " + *authorization);
        }

        auto response = m_http.send(request);

        if (!response) {
            return std::unexpected(response.error());
        }

        if (!response->ok()) {
            __android_log_print(
                ANDROID_LOG_ERROR,
                "SlopTubeTracking",
                "%s HTTP FAILED: %ld",
                isWatchtime ? "WATCHTIME" : "PLAYBACK",
                response->status);

            return fail(
                "playback tracking: HTTP " +
                std::to_string(response->status));
        }

        __android_log_print(
            ANDROID_LOG_INFO,
            "SlopTubeTracking",
            "%s HTTP STATUS: %ld",
            isWatchtime ? "WATCHTIME" : "PLAYBACK",
            response->status);

        return {};
    };

    if (sendPlayback) {
        auto playback = sendTracking(playbackTrackingUrl, false);

        if (!playback) {
            return std::unexpected(playback.error());
        }
    }

    if (!watchtimeTrackingUrl.empty()) {
        auto watchtime = sendTracking(watchtimeTrackingUrl, true);

        if (!watchtime) {
            return std::unexpected(watchtime.error());
        }
    }

    return {};
}

Result<Captions> Api::captions(std::string_view videoId) {
    auto body = openBody();
    body.field("videoId", videoId).field("contentCheckOk", true).field("racyCheckOk", true);
    auto root = post(Endpoint::Player, kCaptionsClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    return parser::captions(*root);
}

Result<Page> Api::browse(std::string_view browseId) {
    auto body = openBody();
    body.field("browseId", browseId);
    return pageRequest(Endpoint::Browse, std::move(body));
}

Result<Page> Api::pageRequest(Endpoint endpoint, json::Writer body) {
    auto root = checked(endpoint, kMetadataClient, std::move(body));
    if (!root) {
        return std::unexpected(root.error());
    }
    auto page = parser::page(*root);
    page.source = endpoint;
    return page;
}

Result<json::Element> Api::checked(Endpoint endpoint, ClientKind client, json::Writer body,
                                   bool allowOAuth) {
    auto root = post(endpoint, client, std::move(body), allowOAuth);
    if (!root) {
        return std::unexpected(root.error());
    }
    if (const auto message = parser::errorMessage(*root); !message.empty()) {
        return fail("innertube: " + std::string(message));
    }
    return root;
}

void Api::resetVisitorData() {
    const std::scoped_lock lock(m_visitorMutex);
    m_visitorData.clear();
    m_visionOsVisitorData.clear();
    m_visionOsVisitorAt = {};
}

std::string Api::fetchVisionOsVisitorData() {
    const auto& profile = clientProfile(ClientKind::VisionOs);
    auto body = openBody();
    body.beginObject("context")
        .beginObject("client")
        .field("clientName", profile.name)
        .field("clientVersion", profile.version)
        .field("clientScreen", "WATCH")
        .field("platform", "MOBILE")
        .field("deviceMake", profile.deviceMake)
        .field("deviceModel", profile.deviceModel)
        .field("osName", profile.osName)
        .field("osVersion", profile.osVersion)
        .field("hl", m_locale.language)
        .field("gl", m_locale.region)
        .field("utcOffsetMinutes", std::int64_t{0})
        .endObject()
        .beginObject("request")
        .beginArray("internalExperimentFlags")
        .endArray()
        .field("useSsl", true)
        .endObject()
        .beginObject("user")
        .field("lockedSafetyMode", false)
        .endObject()
        .endObject()
        .endObject();

    http::Request request{
        .method = http::Method::Post,
        .url = std::string(kBaseUrl) + "visitor_id" + std::string(kQuery),
        .headers =
            {
                std::string(http::kJsonContentType),
                "User-Agent: " + userAgent(ClientKind::VisionOs),
                "X-Goog-Api-Format-Version: 2",
            },
        .body = body.take(),
        .retryOnStall = true,
    };
    if (auto response = m_http.send(request)) {
        if (auto root = json::parse(response->body)) {
            if (auto vd = std::string(parser::visitorData(*root)); !vd.empty()) {
                return vd;
            }
        }
    }
    return {};
}

std::string Api::ensureWebDatasyncId(std::string_view youtubeCookies) {
    if (youtubeCookies.empty()) {
        return {};
    }
    const auto now = std::chrono::steady_clock::now();
    {
        const std::scoped_lock lock(m_visitorMutex);
        if (!m_webDatasyncId.empty() &&
            m_webDatasyncCookie == youtubeCookies &&
            (now - m_webDatasyncAt) < std::chrono::hours(6)) {
            return m_webDatasyncId;
        }
    }
    http::Request req{
        .method = http::Method::Get,
        .url = "https://m.youtube.com/",
        .headers =
            {
                "Accept: text/html",
                "User-Agent: " + userAgent(ClientKind::Mweb),
                "Cookie: " + std::string(youtubeCookies),
            },
        .retryOnStall = true,
    };
    auto resp = m_http.send(req);
    if (!resp || !resp->ok()) {
        return {};
    }
    auto extract = [&](std::string_view key) -> std::string {
        const std::string needle = "\"" + std::string(key) + "\":\"";
        const auto pos = resp->body.find(needle);
        if (pos == std::string::npos) {
            return {};
        }
        const auto start = pos + needle.size();
        const auto end = resp->body.find('"', start);
        if (end == std::string::npos || end <= start) {
            return {};
        }
        return resp->body.substr(start, end - start);
    };
    std::string dsId = extract("DATASYNC_ID");
    if (dsId.empty()) {
        dsId = extract("datasyncId");
    }
    if (const auto sep = dsId.find("||"); sep != std::string::npos) {
        dsId.resize(sep);
    }
    if (!dsId.empty()) {
        const std::scoped_lock lock(m_visitorMutex);
        m_webDatasyncId = dsId;
        m_webDatasyncCookie = std::string(youtubeCookies);
        m_webDatasyncAt = now;
    }
    return dsId;
}

std::string Api::fetchSwJsVisitorData() {
    // From YoutubeExplode-prime: resolve fresh visitorData via sw.js_data.
    http::Request swReq{
        .method = http::Method::Get,
        .url = "https://www.youtube.com/sw.js_data",
        .headers =
            {
                "Accept: application/json",
                "User-Agent: com.google.android.youtube/20.10.38 (Linux; U; ANDROID 11) gzip",
            },
        .retryOnStall = true,
    };
    auto swResp = m_http.send(swReq);
    if (!swResp) {
        return {};
    }
    if (swResp->body.starts_with(")]}'")) {
        swResp->body.erase(0, 4);
    }
    auto swRoot = json::parse(swResp->body);
    if (!swRoot) {
        return {};
    }
    return std::string(json::string(*swRoot, "/0/2/0/0/13"));
}

void Api::ensureTvSessionData(std::string& visitorOut, std::string& livingRoomPotIdOut) {
    const auto now = std::chrono::steady_clock::now();
    {
        const std::scoped_lock lock(m_visitorMutex);
        if (!m_livingRoomPoTokenId.empty() &&
            (now - m_tvSessionAt) < std::chrono::hours(6)) {
            visitorOut = m_tvVisitorData;
            livingRoomPotIdOut = m_livingRoomPoTokenId;
            return;
        }
    }
    http::Request req{
        .method = http::Method::Get,
        .url = "https://www.youtube.com/tv",
        .headers =
            {
                "Accept: */*",
                "Accept-Language: *",
                "User-Agent: Mozilla/5.0(SMART-TV; Linux; Tizen 4.0.0.2) AppleWebkit/605.1.15 "
                "(KHTML, like Gecko) SamsungBrowser/9.2 TV Safari/605.1.15",
                "Referer: https://www.youtube.com/tv",
            },
        .retryOnStall = true,
    };
    auto resp = m_http.send(req);
    if (!resp || !resp->ok()) {
        return;
    }
    const auto extractJsonField = [&](std::string_view key) -> std::string {
        const std::string needle = "\"" + std::string(key) + "\":\"";
        const auto pos = resp->body.find(needle);
        if (pos == std::string::npos) {
            return {};
        }
        const auto start = pos + needle.size();
        const auto end = resp->body.find('"', start);
        if (end == std::string::npos || end <= start) {
            return {};
        }
        return resp->body.substr(start, end - start);
    };
    const std::string lr = extractJsonField("LIVING_ROOM_PO_TOKEN_ID");
    const std::string vd = extractJsonField("visitorData");
    {
        const std::scoped_lock lock(m_visitorMutex);
        if (!lr.empty()) {
            m_livingRoomPoTokenId = lr;
        }
        if (!vd.empty()) {
            m_tvVisitorData = vd;
        }
        m_tvSessionAt = now;
        visitorOut = m_tvVisitorData;
        livingRoomPotIdOut = m_livingRoomPoTokenId;
    }
}

Result<json::Element> Api::post(Endpoint endpoint, ClientKind client, json::Writer body,
                                bool allowOAuth) {
    const auto& profile = clientProfile(client);
    std::string visitorData;
    {
        const std::scoped_lock lock(m_visitorMutex);
        visitorData = (client == ClientKind::VisionOs && m_visitorData.empty()) ? m_visionOsVisitorData : m_visitorData;
    }

    body.beginObject("context").beginObject("client");
    body.field("clientName", profile.name)
        .field("clientVersion", profile.version)
        .field("hl", m_locale.language)
        .field("gl", m_locale.region);
    if (!profile.deviceMake.empty()) {
        body.field("deviceMake", profile.deviceMake).field("deviceModel", profile.deviceModel);
    }
    if (!profile.osName.empty()) {
        body.field("osName", profile.osName).field("osVersion", profile.osVersion);
    }
    if (profile.androidSdkVersion != 0) {
        body.field("androidSdkVersion", std::int64_t{profile.androidSdkVersion});
    }
    if (client == ClientKind::VisionOs) {
        body.field("clientScreen", "WATCH")
            .field("platform", "MOBILE")
            .field("utcOffsetMinutes", std::int64_t{0});
    }
    if (!visitorData.empty()) {
        body.field("visitorData", visitorData);
    }
    body.endObject();
    if (client == ClientKind::VisionOs) {
        body.beginObject("request")
            .beginArray("internalExperimentFlags")
            .endArray()
            .field("useSsl", true)
            .endObject()
            .beginObject("user")
            .field("lockedSafetyMode", false)
            .endObject();
    }
    body.endObject().endObject();

    std::vector<std::string> headers{
        std::string(http::kJsonContentType),
        "User-Agent: " + userAgent(client),
    };
    if (client == ClientKind::VisionOs) {
        headers.push_back("X-Goog-Api-Format-Version: 2");
    } else {
        headers.push_back("X-YouTube-Client-Name: " + std::to_string(profile.id));
        headers.push_back("X-YouTube-Client-Version: " + std::string(profile.version));
        if (!visitorData.empty()) {
            headers.push_back("X-Goog-Visitor-Id: " + visitorData);
        }
    }

    http::Request request{
        .method = http::Method::Post,
        .url = std::string(kBaseUrl) + std::string(kEndpointPaths[std::to_underlying(endpoint)]) +
               std::string(kQuery),
        .headers = std::move(headers),
        .body = body.take(),
        .retryOnStall = isRead(endpoint),
    };
    if (allowOAuth && profile.acceptsOAuth && m_session.signedIn()) {
        auto authorization = m_session.authorization();
        if (!authorization) {
            return std::unexpected(authorization.error());
        }
        request.headers.push_back("Authorization: " + *authorization);
    }

    auto response = m_http.send(request);
    if (!response) {
        return std::unexpected(response.error());
    }
    auto root = json::parse(response->body);
    if (!root) {
        return fail("innertube: HTTP " + std::to_string(response->status) + ", " +
                    root.error().message);
    }

    // Remember the visitor identity the server assigns; keeping it stable avoids bot checks.
    if (visitorData.empty()) {
        if (const auto assigned = parser::visitorData(*root); !assigned.empty()) {
            const std::scoped_lock lock(m_visitorMutex);
            if (client == ClientKind::VisionOs) {
                m_visionOsVisitorData = assigned;
            } else {
                m_visitorData = assigned;
            }
        }
    }
    return root;
}

void appendPage(Page& page, Page next) {
    std::vector<Item> unique;
    unique.reserve(next.items.size());
    for (auto& item : next.items) {
        const auto matches = [&](const Item& existing) {
            return existing.kind == item.kind && existing.id == item.id;
        };
        if (!std::ranges::any_of(page.items, matches) && !std::ranges::any_of(unique, matches)) {
            unique.push_back(std::move(item));
        }
    }
    next.items = std::move(unique);
    const bool sameToken = !next.continuation.empty() && next.continuation == page.continuation;
    if (next.continuation.empty() || sameToken) {
        page.continuation.clear();
    } else if (!next.items.empty() || !next.posts.empty() ||
               page.source == Endpoint::ChannelTab) {
        page.continuation = std::move(next.continuation);
    } else {
        page.continuation.clear();
    }
    page.items.insert(page.items.end(), std::make_move_iterator(next.items.begin()),
                      std::make_move_iterator(next.items.end()));
}

} // namespace sloptube::innertube
