#pragma once

#include <jni.h>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

// The native half of the Java bridge (android/java): events Java receives on native code's
// behalf, and string conversions both directions need.
namespace sloptube::app {

// The commands of PlaybackService.nativeMediaCommand, in the same order.
enum class MediaCommand : std::uint8_t {
    Play,
    Pause,
    Next,
    Previous,
    Seek,
    Stop,
};

struct BridgeEvent {
    enum class Kind : std::uint8_t {
        OpenVideo,                 // A notification was tapped.
        PictureInPicture,          // The activity entered or left picture-in-picture.
        PictureInPictureDismissed, // The user closed the picture-in-picture window.
        Media,                     // Notification, lock screen, headset or Bluetooth control.
        UpdateFailed,              // Installing an update failed or was declined.
        VoiceSearch,               // Android's speech recognizer heard a query.
    };

    Kind kind = Kind::Media;
    std::string videoId;                       // OpenVideo.
    bool active = false;                       // PictureInPicture.
    MediaCommand command = MediaCommand::Play; // Media.
    std::int64_t positionMs = 0;               // Media: Seek.
    std::string reason;                        // UpdateFailed, as Android words it.
    std::string query;                         // VoiceSearch.
};

// Events arrive on Java threads, so `handler` must be thread-safe. Events sent while no handler
// is set (before the app starts) wait for the next one.
void setBridgeHandler(std::function<void(BridgeEvent)> handler);
void setYouTubeCookiesHandler(std::function<void(std::string)> handler);

// NewStringUTF takes modified UTF-8, which emoji (four-byte sequences) break.
[[nodiscard]] jstring javaString(JNIEnv* env, std::string_view utf8);
[[nodiscard]] std::string nativeString(JNIEnv* env, jstring text);

// Mints a (playerRequestPoToken, streamingDataPoToken) pair via Android WebView BotGuard.
[[nodiscard]] std::pair<std::string, std::string> mintPoToken(std::string_view sessionId,
                                                              std::string_view videoId);

// Decodes an `n` or `sig` parameter locally using player.js inside Android WebView.
[[nodiscard]] std::string decodePlayerParam(std::string_view playerUrl,
                                            std::string_view playerJs,
                                            std::string_view paramType,
                                            std::string_view value);

} // namespace sloptube::app
