#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sloptube::innertube {

struct SabrFormatSpec {
    int itag = 0;
    std::int64_t lastModified = 0;
    std::string xtags;
    int width = 0;
    int height = 0;
    std::int64_t bitrate = 0;
    bool isAudio = false;
    bool isDrc = false;
    std::string audioTrackId;
};

struct SabrRequestParams {
    std::string ustreamerConfigBytes; // Raw decoded bytes from videoPlaybackUstreamerConfig.
    SabrFormatSpec format;
    std::int64_t playerTimeMs = 0;
    std::int64_t elapsedMs = 0;
    float playbackRate = 1.0f;
    std::int64_t bandwidthEstimate = 0;
    bool hasInitSegment = false;
    bool hasBufferedRange = false;
    std::int64_t bufferedStartMs = 0;
    std::int64_t bufferedDurationMs = 0;
    std::int64_t bufferedStartSeq = 0;
    std::int64_t bufferedEndSeq = 0;
    int clientId = 2; // 2 = MWEB.
    std::string clientVersion;
    std::string poTokenBytes; // Raw decoded bytes from streamToken.
    std::string playbackCookie;
    std::vector<std::pair<int, std::string>> sabrContexts;
    std::vector<int> unsentSabrContexts;
};

struct SabrMediaSegment {
    int itag = 0;
    std::int64_t sequenceNumber = 0;
    std::int64_t startMs = 0;
    std::int64_t durationMs = 0;
    bool initSegment = false;
    std::string data;
};

struct SabrContextUpdate {
    int type = 0;
    int scope = 0; // 2 = SABR_CONTEXT_SCOPE_REQUEST
    std::string value;
    bool sendByDefault = false;
    int writePolicy = -1;
};

struct SabrResponse {
    std::vector<SabrMediaSegment> segments;
    std::int64_t backoffMs = 0;
    std::optional<std::string> playbackCookie;
    std::string redirectUrl;
    std::string errorType;
    std::int64_t errorCode = 0;
    bool hasError = false;
    bool reloadRequested = false;
    std::string reloadToken;
    int protectionStatus = 0;
    bool endOfTrack = false;
    std::vector<SabrContextUpdate> contextUpdates;
    std::vector<int> startSendingContexts;
    std::vector<int> stopSendingContexts;
    std::vector<int> discardContexts;
};

// Decodes standard or URL-safe base64 (with or without '=' padding).
[[nodiscard]] std::string decodeBase64(std::string_view input);

// Builds a serialized VideoPlaybackAbrRequest protobuf payload.
[[nodiscard]] std::string buildSabrPlaybackRequest(const SabrRequestParams& params);

// Parses an application/vnd.yt-ump binary response body.
[[nodiscard]] SabrResponse parseSabrUmpResponse(std::string_view body);

} // namespace sloptube::innertube
