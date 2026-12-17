#pragma once

#include "core/innertube/ClientProfile.hpp"
#include "core/innertube/Types.hpp"
#include "core/json/Json.hpp"
#include "core/util/Result.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace sloptube::http {
class Client;
}

namespace sloptube::auth {
class Session;
}

namespace sloptube::innertube {

enum class Feed : std::uint8_t {
    Home,
    Subscriptions,
    History,
    Playlists,
    Channels, // Subscribed channels, alphabetically.
};

struct Locale {
    std::string language = "en"; // ISO 639-1, e.g. "fr".
    std::string region = "US";   // ISO 3166-1 alpha-2, e.g. "FR".
};

class Api {
public:
    Api(const http::Client& http, auth::Session& session, Locale locale);
    void setRegion(std::string region) { m_locale.region = std::move(region); }
    [[nodiscard]] const std::string& region() const { return m_locale.region; }
    void resetVisitorData();

    [[nodiscard]] Result<Page> feed(Feed feed, std::string_view youtubeCookies = {});
    [[nodiscard]] Result<Page> homeChip(std::string_view token, std::string_view youtubeCookies = {});
    [[nodiscard]] Result<Page> subscriptions(int filter, std::string_view youtubeCookies = {},
                                             bool forceRefresh = false);
    [[nodiscard]] Result<Page> liveSubscriptions(std::string_view youtubeCookies = {},
                                                 bool forceRefresh = false);
    [[nodiscard]] Result<Page> search(std::string_view query, const SearchFilters& filters = {});
    // Completions of a partly typed query, best first (the suggestion service, not InnerTube).
    [[nodiscard]] Result<std::vector<std::string>> searchSuggestions(
        std::string_view query, const std::atomic<bool>* cancelled = nullptr);
    struct SyncedSearchHistory {
        std::vector<std::string> queries;
        std::unordered_map<std::string, std::string> deleteUrls;
    };
    // Recent searches synced from the signed-in YouTube account (newest first).
    [[nodiscard]] Result<SyncedSearchHistory> accountSearchHistory(
        std::string_view youtubeCookies = {});
    void deleteAccountSearch(std::string_view deleteUrl, std::string_view youtubeCookies);
    // Shorts picked for the signed-in account (or popular ones when signed out).
    [[nodiscard]] Result<Page> shorts(std::string_view youtubeCookies = {});
    [[nodiscard]] Result<Page> playlist(std::string_view playlistId);
    // The videos a mix plays, in order, from the first (see isMix).
    [[nodiscard]] Result<Page> mix(std::string_view playlistId);
    [[nodiscard]] Result<Watch> watch(std::string_view videoId);
    struct VoteCounts {
        std::int64_t likes = -1;
        std::int64_t dislikes = -1;
    };
    [[nodiscard]] Result<VoteCounts> voteCounts(std::string_view videoId);
    // First page from a Watch comments token, or the next page / replies from a Comment token.
    [[nodiscard]] Result<CommentPage> comments(std::string_view token);
    [[nodiscard]] Result<Channel> channel(std::string_view channelId);
    // One tab of a channel, read anonymously through MWEB. Empty when the channel has no such
    // tab (the server answers with the home tab instead).
    [[nodiscard]] Result<Page> channelTab(std::string_view channelId, ChannelTab tab,
                                          std::string_view youtubeCookies = {});
    // Channel id of a handle ("@name").
    [[nodiscard]] Result<std::string> channelIdOf(std::string_view handle);
    // Avatar of any channel without signing in; cheap enough to resolve feed avatars lazily.
    [[nodiscard]] Result<std::string> channelAvatar(std::string_view channelId);
    // Uploader of a video, for feeds whose items do not link to it (one small anonymous request).
    [[nodiscard]] Result<std::string> videoChannel(std::string_view videoId);
    // Seek-preview sheets of a video.
    [[nodiscard]] Result<Storyboard> storyboard(std::string_view videoId);
    [[nodiscard]] Result<std::vector<Account>> accounts();
    // Playlists of the signed-in account that "Save" offers for `videoId`.
    [[nodiscard]] Result<std::vector<PlaylistOption>> saveOptions(std::string_view videoId);
    // Next page of `page`; requires a non-empty `page.continuation`.
    [[nodiscard]] Result<Page> continuation(const Page& page, std::string_view youtubeCookies = {});
    [[nodiscard]] Result<Player> player(std::string_view videoId, std::string_view youtubeCookies = {});
    [[nodiscard]] Result<PlaybackTracking> playbackTracking(
        std::string_view videoId,
        std::string_view cpn,
        std::string_view youtubeCookies = {});

    // Sends playback tracking to YouTube.
    [[nodiscard]] Result<void> trackPlayback(
        std::string_view playbackTrackingUrl,
        std::string_view watchtimeTrackingUrl,
        std::string_view cpn,
        std::int64_t durationSeconds,
        std::int64_t startPositionSeconds,
        std::int64_t positionSeconds,
        std::string_view youtubeCookies,
        bool sendPlayback,
        bool isPaused = false);

    // Subtitle tracks of a video, and the languages they can be translated into.
    [[nodiscard]] Result<Captions> captions(std::string_view videoId);

    // Community posts are read anonymously through MWEB: the TV client has none, and posts need
    // no account.
    [[nodiscard]] Result<PostPage> channelPosts(std::string_view channelId);

    // A post's own page: the post and its comments token (`Post::detailParams`).
    [[nodiscard]] Result<Post> postDetail(std::string_view detailParams);

    // A page of a post's comments: the first from `Post::commentsToken`, then continuations and
    // replies.
    [[nodiscard]] Result<CommentPage> postComments(std::string_view token);

    // Recent posts of subscribed channels, interleaved channel by channel: the `preferred`
    // channels first (those of the subscriptions feed, by latest activity), then the others.
    [[nodiscard]] Result<std::vector<Post>>
    subscriptionPosts(std::span<const std::string> preferred);

    // Chat of a live stream: the first page's token is built from the ids, without the `next`
    // response (only WEB's carries it, at about 760 KB). Read anonymously through TV.
    [[nodiscard]] static std::string liveChatToken(std::string_view channelId,
                                                   std::string_view videoId);
    [[nodiscard]] Result<ChatPage> liveChat(std::string_view token);

    // Actions on the signed-in account.
    [[nodiscard]] Result<void> setSaved(std::string_view playlistId, std::string_view videoId,
                                        bool saved);
    // Creates a playlist holding `videoId`; returns its id.
    [[nodiscard]] Result<std::string> createPlaylist(std::string_view title, Privacy privacy,
                                                     std::string_view videoId);
    [[nodiscard]] Result<void> rate(std::string_view videoId, Rating rating);
    [[nodiscard]] Result<void> setSubscribed(const ChannelSummary& channel, bool subscribed);
    [[nodiscard]] Result<void> rateComment(std::string_view videoId, std::string_view commentId,
                                           Rating rating);
    [[nodiscard]] Result<void> postComment(std::string_view videoId, std::string_view text);
    [[nodiscard]] Result<void> reply(std::string_view videoId, std::string_view commentId,
                                     std::string_view text);

    struct CipherOp {
        enum class Kind { Reverse, Splice, Swap };
        Kind kind;
        int index = 0;
    };
    struct CipherManifest {
        std::string playerId;
        std::string playerUrl;
        std::string playerJs;
        std::string signatureTimestamp;
        std::vector<CipherOp> ops;
    };
    [[nodiscard]] std::string pipepipeDecode(std::string_view playerId,
                                             std::string_view paramType,
                                             std::string_view value);

    struct PoTokenPair {
        std::string playerToken;
        std::string streamToken;
    };
    using PoTokenProvider = std::function<PoTokenPair(std::string_view sessionId,
                                                      std::string_view videoId)>;
    void setPoTokenProvider(PoTokenProvider provider) { m_poTokenProvider = std::move(provider); }
    using JsCipherDecoder = std::function<std::string(std::string_view playerUrl,
                                                      std::string_view playerJs,
                                                      std::string_view paramType,
                                                      std::string_view value)>;
    void setJsCipherDecoder(JsCipherDecoder decoder) { m_jsCipherDecoder = std::move(decoder); }

private:
    // Sends `body` (an open object holding the endpoint-specific fields) with the client context
    // appended. The returned element is valid until the next JSON parse on the calling thread.
    [[nodiscard]] Result<json::Element> post(Endpoint endpoint, ClientKind client,
                                             json::Writer body, bool allowOAuth = true);
    [[nodiscard]] Result<Page> browse(std::string_view browseId);
    [[nodiscard]] Result<Page> pageRequest(Endpoint endpoint, json::Writer body);
    // A page of the Shorts sequence, each short completed with its title and uploader.
    [[nodiscard]] Result<Page> reelSequence(std::string_view token,
                                            std::string_view youtubeCookies = {});
    // Metadata request whose response must not carry an error object.
    [[nodiscard]] Result<json::Element> checked(Endpoint endpoint, ClientKind client,
                                                json::Writer body, bool allowOAuth = true);

    const http::Client& m_http;
    auth::Session& m_session;
    Locale m_locale;
    [[nodiscard]] CipherManifest ensureCipherManifest(std::string_view videoId,
                                                std::string_view preferredJsUrl = {});

    std::mutex m_visitorMutex;
    std::mutex m_cipherMutex;
    CipherManifest m_cipherManifest;
    std::unordered_map<std::string, std::string> m_decodeCache;
    [[nodiscard]] std::string fetchVisionOsVisitorData();
    [[nodiscard]] std::string fetchSwJsVisitorData();
    void ensureTvSessionData(std::string& visitorOut, std::string& livingRoomPotIdOut);
    [[nodiscard]] std::string ensureWebDatasyncId(std::string_view youtubeCookies);

    std::string m_visitorData;
    std::string m_tvVisitorData;
    std::string m_livingRoomPoTokenId;
    std::chrono::steady_clock::time_point m_tvSessionAt{};
    std::string m_webDatasyncId;
    std::string m_webDatasyncCookie;
    std::chrono::steady_clock::time_point m_webDatasyncAt{};
    std::string m_visionOsVisitorData;
    std::chrono::steady_clock::time_point m_visionOsVisitorAt{};
    PoTokenProvider m_poTokenProvider;
    JsCipherDecoder m_jsCipherDecoder;
    std::mutex m_subsScanMutex;
    std::mutex m_subsCacheMutex;
    Page m_cachedSubsPage;
    bool m_subsCacheReady = false;
    std::chrono::steady_clock::time_point m_cachedSubsAt{};
    std::mutex m_liveScanMutex;
    std::mutex m_liveCacheMutex;
    Page m_cachedLivePage;
    bool m_liveCacheReady = false;
    std::chrono::steady_clock::time_point m_cachedLiveAt{};
};

// Appends the continuation page `next` to `page`. Some feeds (the account's playlists) answer
// every continuation with their first page again, so items already present are dropped and a
// page bringing nothing new ends the feed.
void appendPage(Page& page, Page next);

} // namespace sloptube::innertube
