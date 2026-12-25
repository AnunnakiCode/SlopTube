#pragma once

#include "app/ui/Fonts.hpp"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <string_view>

// Visual constants. Colours were sampled from reference screenshots of the official app's dark
// theme; dimensions are in density-independent pixels (dp) or scale-independent pixels (sp).
namespace sloptube::app::theme {

// The colours that change with the appearance (dark or light), side by side.
struct Palette {
    ImU32 background;
    ImU32 surface;
    ImU32 surfaceRaised; // Bottom sheets.
    ImU32 toast;
    ImU32 surfacePressed;
    ImU32 placeholder;
    ImU32 textPrimary;
    ImU32 textSecondary;
    ImU32 textOnLight; // Text over a fill of textPrimary.
    ImU32 link;
    ImU32 outline;
    ImU32 divider;
};

inline constexpr Palette kDarkPalette{
    .background = IM_COL32(0x0f, 0x0f, 0x0f, 0xff),
    .surface = IM_COL32(0x27, 0x27, 0x27, 0xff),
    .surfaceRaised = IM_COL32(0x21, 0x21, 0x21, 0xff),
    .toast = IM_COL32(0xf1, 0xf1, 0xf1, 0xf0),
    .surfacePressed = IM_COL32(0x3f, 0x3f, 0x3f, 0xff),
    .placeholder = IM_COL32(0x1f, 0x1f, 0x1f, 0xff),
    .textPrimary = IM_COL32(0xf1, 0xf1, 0xf1, 0xff),
    .textSecondary = IM_COL32(0xaa, 0xaa, 0xaa, 0xff),
    .textOnLight = IM_COL32(0x0f, 0x0f, 0x0f, 0xff),
    .link = IM_COL32(0x3e, 0xa6, 0xff, 0xff),
    .outline = IM_COL32(0x4c, 0x4c, 0x4c, 0xff),
    .divider = IM_COL32(0xff, 0xff, 0xff, 0x1a),
};

inline constexpr Palette kAmoledPalette{
    .background = IM_COL32(0x00, 0x00, 0x00, 0xff),
    .surface = IM_COL32(0x14, 0x14, 0x14, 0xff),
    .surfaceRaised = IM_COL32(0x12, 0x12, 0x12, 0xff),
    .toast = IM_COL32(0xf1, 0xf1, 0xf1, 0xf0),
    .surfacePressed = IM_COL32(0x28, 0x28, 0x28, 0xff),
    .placeholder = IM_COL32(0x12, 0x12, 0x12, 0xff),
    .textPrimary = IM_COL32(0xf1, 0xf1, 0xf1, 0xff),
    .textSecondary = IM_COL32(0xaa, 0xaa, 0xaa, 0xff),
    .textOnLight = IM_COL32(0x00, 0x00, 0x00, 0xff),
    .link = IM_COL32(0x3e, 0xa6, 0xff, 0xff),
    .outline = IM_COL32(0x38, 0x38, 0x38, 0xff),
    .divider = IM_COL32(0xff, 0xff, 0xff, 0x16),
};

inline constexpr Palette kLightPalette{
    .background = IM_COL32(0xff, 0xff, 0xff, 0xff),
    .surface = IM_COL32(0xf2, 0xf2, 0xf2, 0xff),
    .surfaceRaised = IM_COL32(0xff, 0xff, 0xff, 0xff),
    .toast = IM_COL32(0x0f, 0x0f, 0x0f, 0xf0),
    .surfacePressed = IM_COL32(0xe5, 0xe5, 0xe5, 0xff),
    .placeholder = IM_COL32(0xf2, 0xf2, 0xf2, 0xff),
    .textPrimary = IM_COL32(0x0f, 0x0f, 0x0f, 0xff),
    .textSecondary = IM_COL32(0x60, 0x60, 0x60, 0xff),
    .textOnLight = IM_COL32(0xff, 0xff, 0xff, 0xff),
    .link = IM_COL32(0x06, 0x5f, 0xd4, 0xff),
    .outline = IM_COL32(0xd0, 0xd0, 0xd0, 0xff),
    .divider = IM_COL32(0x00, 0x00, 0x00, 0x1a),
};

// The colours in use: dark until apply() says otherwise. The packaging script reads the literal
// kBackground below for the colour of the Android window, so it stays in this form.
inline ImU32 kBackground = IM_COL32(0x0f, 0x0f, 0x0f, 0xff);
inline ImU32 kSurface = kDarkPalette.surface;
inline ImU32 kSurfaceRaised = kDarkPalette.surfaceRaised;
inline ImU32 kToast = kDarkPalette.toast;
inline ImU32 kSurfacePressed = kDarkPalette.surfacePressed;
inline ImU32 kPlaceholder = kDarkPalette.placeholder;
inline ImU32 kTextPrimary = kDarkPalette.textPrimary;
inline ImU32 kTextSecondary = kDarkPalette.textSecondary;
inline ImU32 kTextOnLight = kDarkPalette.textOnLight;
inline ImU32 kLink = kDarkPalette.link;
inline ImU32 kOutline = kDarkPalette.outline;
inline ImU32 kDivider = kDarkPalette.divider;

inline int hexDigitValue(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return 10 + (ch - 'a');
    }
    if (ch >= 'A' && ch <= 'F') {
        return 10 + (ch - 'A');
    }
    return -1;
}

inline bool parseHexColor(std::string_view text, ImU32& outColor) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
    }
    if (!text.empty() && text.front() == '#') {
        text.remove_prefix(1);
    }
    if (text.size() != 6) {
        return false;
    }
    std::array<int, 6> digits{};
    for (std::size_t i = 0; i < 6; ++i) {
        const int v = hexDigitValue(text[i]);
        if (v < 0) {
            return false;
        }
        digits[i] = v;
    }
    const int r = (digits[0] << 4) | digits[1];
    const int g = (digits[2] << 4) | digits[3];
    const int b = (digits[4] << 4) | digits[5];
    outColor = IM_COL32(r, g, b, 0xff);
    return true;
}

inline std::string formatHexColor(ImU32 col) {
    const unsigned int r = (col >> IM_COL32_R_SHIFT) & 0xffu;
    const unsigned int g = (col >> IM_COL32_G_SHIFT) & 0xffu;
    const unsigned int b = (col >> IM_COL32_B_SHIFT) & 0xffu;
    char buf[8]{};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return std::string(buf);
}

inline constexpr int kAccentCount = 6;
inline constexpr int kAccentCustomIndex = 6;
inline constexpr std::array<ImU32, kAccentCount> kAccentColors{{
    IM_COL32(0xff, 0x00, 0x33, 0xff), // 0: Rojo YouTube
    IM_COL32(0x3e, 0xa6, 0xff, 0xff), // 1: Azul
    IM_COL32(0xa8, 0x55, 0xf7, 0xff), // 2: Morado
    IM_COL32(0x22, 0xc5, 0x5e, 0xff), // 3: Verde
    IM_COL32(0xf9, 0x73, 0x16, 0xff), // 4: Naranja
    IM_COL32(0xec, 0x48, 0x99, 0xff), // 5: Rosa
}};
inline ImU32 accentCustomColor = IM_COL32(0x00, 0xe5, 0xff, 0xff);
inline ImU32 kAccent = kAccentColors[0];
inline int accentIndex = 0;

inline void applyAccent(int index, std::string_view customHex = {}) {
    if (!customHex.empty()) {
        ImU32 parsed = 0;
        if (parseHexColor(customHex, parsed)) {
            accentCustomColor = parsed;
        }
    }
    if (index == kAccentCustomIndex) {
        accentIndex = kAccentCustomIndex;
        kAccent = accentCustomColor;
    } else {
        accentIndex = std::clamp(index, 0, kAccentCount - 1);
        kAccent = kAccentColors[static_cast<std::size_t>(accentIndex)];
    }
}

// Thumbnail ambient glow under Home/feed cards:
// 0 Auto, 1 None, 2 Accent, 3 Red, 4 Purple, 5 Green, 6 Custom HEX.
inline constexpr int kThumbAmbientAuto = 0;
inline constexpr int kThumbAmbientNone = 1;
inline constexpr int kThumbAmbientAccent = 2;
inline constexpr int kThumbAmbientRed = 3;
inline constexpr int kThumbAmbientPurple = 4;
inline constexpr int kThumbAmbientGreen = 5;
inline constexpr int kThumbAmbientCustom = 6;
inline constexpr std::array<ImU32, 3> kThumbAmbientColors{{
    IM_COL32(0xff, 0x00, 0x33, 0xff), // 3: Rojo
    IM_COL32(0xa8, 0x55, 0xf7, 0xff), // 4: Morado
    IM_COL32(0x22, 0xc5, 0x5e, 0xff), // 5: Verde
}};
inline int thumbAmbientMode = 0;
inline ImU32 thumbAmbientCustomColor = IM_COL32(0x00, 0xe5, 0xff, 0xff);

inline void applyThumbAmbient(int mode, std::string_view customHex = {}) {
    if (!customHex.empty()) {
        ImU32 parsed = 0;
        if (parseHexColor(customHex, parsed)) {
            thumbAmbientCustomColor = parsed;
        }
    }
    thumbAmbientMode = std::clamp(mode, 0, kThumbAmbientCustom);
}

inline ImU32 resolveThumbAmbientColor(ImU32 autoColor) {
    switch (thumbAmbientMode) {
    case kThumbAmbientAuto:
        return autoColor;
    case kThumbAmbientNone:
        return 0;
    case kThumbAmbientAccent:
        return kAccent;
    case kThumbAmbientRed:
        return kThumbAmbientColors[0];
    case kThumbAmbientPurple:
        return kThumbAmbientColors[1];
    case kThumbAmbientGreen:
        return kThumbAmbientColors[2];
    case kThumbAmbientCustom:
        return thumbAmbientCustomColor;
    default:
        return autoColor;
    }
}
// Measured on the official app (Galaxy A14): the unread count on the bell.
inline constexpr ImU32 kBadgeRed = IM_COL32(0xe1, 0x00, 0x2d, 0xff);
inline constexpr ImU32 kBadge = IM_COL32(0x00, 0x00, 0x00, 0xcc);
inline constexpr ImU32 kScrim = IM_COL32(0x00, 0x00, 0x00, 0x66);
inline constexpr ImU32 kTrack = IM_COL32(0xff, 0xff, 0xff, 0x4d);
// Round buttons and labels over the video (the official app's white at 30 %).
inline constexpr ImU32 kOverlayButton = IM_COL32(0xff, 0xff, 0xff, 0x4d);

// Whether the phone is in its dark mode, read when the app starts.
inline bool deviceDark = true;
// Whether the dark colours are the ones in use.
inline bool isDark = true;
// Whether pure black AMOLED dark colours are in use.
inline bool isAmoled = false;

inline void apply(bool dark, bool amoled = false) {
    const Palette& palette = dark ? (amoled ? kAmoledPalette : kDarkPalette) : kLightPalette;
    isDark = dark;
    isAmoled = dark && amoled;
    kBackground = palette.background;
    kSurface = palette.surface;
    kSurfaceRaised = palette.surfaceRaised;
    kToast = palette.toast;
    kSurfacePressed = palette.surfacePressed;
    kPlaceholder = palette.placeholder;
    kTextPrimary = palette.textPrimary;
    kTextSecondary = palette.textSecondary;
    kTextOnLight = palette.textOnLight;
    kLink = palette.link;
    kOutline = palette.outline;
    kDivider = palette.divider;
}

// Settings::appearance: 0 follows the phone, 1 light, 2 dark, 3 AMOLED.
inline void applyMode(int mode) {
    if (mode == 3) {
        apply(true, true);
    } else {
        apply(mode == 0 ? deviceDark : mode == 2, false);
    }
}

// While alive, the dark colours are used whatever the theme: for what is drawn over a video.
class DarkScope {
public:
    DarkScope() : m_wasDark(isDark), m_wasAmoled(isAmoled) { apply(true, m_wasAmoled); }
    ~DarkScope() { apply(m_wasDark, m_wasAmoled); }
    DarkScope(const DarkScope&) = delete;
    DarkScope& operator=(const DarkScope&) = delete;

private:
    bool m_wasDark;
    bool m_wasAmoled;
};

// Layout (dp).
inline constexpr float kTopBarHeight = 48;
inline constexpr float kBottomBarHeight = 48;
inline constexpr float kGutter = 12;
inline constexpr float kAvatarSize = 36;
inline constexpr float kIconSize = 24;
inline constexpr float kIconStroke = 2;
inline constexpr float kCornerRadius = 8;
inline constexpr float kCardRadius = 12;
inline constexpr float kSheetRadius = 12;
inline constexpr float kSmallAvatarSize = 24;
inline constexpr float kLargeAvatarSize = 72;
inline constexpr float kChipHeight = 32;
inline constexpr float kPillRadius = 18;
inline constexpr float kCardSpacing = 16;
inline constexpr float kRowThumbnailWidth = 160;
inline constexpr float kShelfThumbnailWidth = 144; // As measured on the official app.
inline constexpr float kShelfSpacing = 16;         // dp between tiles, and before the first.
inline constexpr float kBadgeMargin = 6;
inline constexpr float kBadgePadding = 4;
inline constexpr float kSearchFieldHeight = 36;
inline constexpr float kButtonHeight = 36;
inline constexpr float kProgressHeight = 3;
inline constexpr float kProgressHandle = 6;
// Seeking along a progress bar, measured on the official app: a touch band over the bar and a
// 20 dp red handle under the finger.
inline constexpr float kScrubZone = 32;
inline constexpr float kScrubHandle = 10; // Radius.
inline constexpr float kPlayButtonSize = 56;
inline constexpr float kTouchSlop = 8;
inline constexpr float kSpinnerSize = 28;

// Typography (sp), measured on the official app, whose text is the system Roboto: channel names
// 24 Bold; sheet titles 20 Bold; shelf headers and the watch title 18 Bold; card titles 16
// SemiBold with their metadata 12 Medium; buttons, chips and names 14 Medium; body text 14 and
// other metadata 12 Regular; navigation labels 10 Regular.
inline constexpr float kWordmarkSize = 20;
inline constexpr float kHeadlineSize = 24;
inline constexpr float kSheetTitleSize = 20;
inline constexpr float kSectionSize = 18;
inline constexpr float kWatchTitleSize = 18;
inline constexpr float kTitleSize = 16;
inline constexpr float kBodySize = 14;
inline constexpr float kCaptionSize = 12;
inline constexpr float kNavLabelSize = 10;
inline constexpr float kCodeSize = 32;

inline constexpr Weight kHeadingWeight = Weight::Bold;   // Headline, sheet, section, watch title.
inline constexpr Weight kTitleWeight = Weight::SemiBold; // Card titles.
inline constexpr Weight kLabelWeight = Weight::Medium;   // Buttons, chips, names.

inline constexpr float kAspect16x9 = 9.0f / 16.0f;

// Motion.
inline constexpr float kScrollFriction = 4.0f;  // Exponential velocity decay per second.
inline constexpr float kScrollStopSpeed = 20;   // dp/s below which a fling stops.
inline constexpr float kControlsTimeout = 3.0f; // Seconds before player controls auto-hide.
inline constexpr double kDoubleTap = 0.3;       // Seconds between the taps of a double tap.

} // namespace sloptube::app::theme
