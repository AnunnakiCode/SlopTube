#pragma once

#include <array>
#include <filesystem>
#include <string>

namespace sloptube::app {

// How much bigger the whole interface is drawn for each Settings::interfaceSize.
inline constexpr std::array<float, 3> kInterfaceScales{1.0f, 1.15f, 1.3f};
inline constexpr int kInterfaceSizes = static_cast<int>(kInterfaceScales.size());
// Settings::language: 0 follows the phone, then English, French, Spanish, Portuguese, German,
// Italian, Indonesian and Polish.
inline constexpr int kLanguageChoices = 9;
// Settings::appearance: 0 follows the phone, 1 light, 2 dark, 3 AMOLED.
inline constexpr int kAppearanceChoices = 4;
inline constexpr int kAccentChoices = 7;
inline constexpr int kThumbAmbientChoices = 7;
inline constexpr int kFontChoices = 4;
// Settings::miniPlayerStyle: 0 floating, 1 classic bar, 2 floating pill, 3 compact.
inline constexpr int kMiniPlayerStyles = 4;
// Settings::seekStepSeconds choices for double-tap skip.
inline constexpr std::array<int, 6> kSeekSteps{5, 10, 15, 20, 30, 60};

// Preferences of the Settings screen, kept in the data directory.
struct Settings {
    bool backgroundPlay = true;      // Playback goes on when the app leaves the screen.
    bool pictureInPicture = true;    // ...in a small window over other apps.
    bool autoplay = true;            // The next video plays when one ends.
    bool stableVolume = false;       // Levels quiet/loud audio smoothly.
    bool ambientMode = true;         // Diffused glow matching the video behind the watch page.
    bool uploadNotifications = true; // New uploads of subscriptions are notified.
    bool checkUpdates = true;        // Release builds look for a newer release at launch.
    // Text and buttons: 0 normal, 1 large, 2 extra large (kInterfaceScales).
    int interfaceSize = 0;
    // Language: 0 phone, 1 en, 2 fr, 3 es, 4 pt, 5 de, 6 it, 7 id, 8 pl.
    int language = 0;
    // Appearance: 0 follows the phone, 1 light, 2 dark, 3 AMOLED.
    int appearance = 0;
    // Accent colour: 0 red, 1 blue, 2 purple, 3 green, 4 orange, 5 pink, 6 custom HEX.
    int accent = 0;
    std::string accentHex = "#00E5FF";
    // Thumbnail ambient colour: 0 auto, 1 none, 2 accent, 3 red, 4 purple, 5 green, 6 custom HEX.
    int thumbAmbient = 0;
    std::string thumbAmbientHex = "#00E5FF";
    // Font family: 0 Roboto, 1 Serif, 2 Condensed, 3 Monospace.
    int fontFamily = 0;
    // Hide the central '+' Create button on the bottom navigation bar.
    bool hideCreateButton = false;
    // Mini player style: 0 floating, 1 classic bar, 2 floating pill, 3 compact.
    int miniPlayerStyle = 0;
    // Double-tap seek step in seconds (5, 10, 15, 20, 30, 60).
    int seekStepSeconds = 10;
    // Region override (ISO 3166-1 alpha-2, e.g. "PE", "US"); empty uses device locale.
    std::string region;

    // Defaults for anything missing or unreadable.
    [[nodiscard]] static Settings load(const std::filesystem::path& file);
    void save(const std::filesystem::path& file) const;
};

} // namespace sloptube::app
