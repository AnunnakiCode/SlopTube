// Settings: a list of categories, each opening a page of its own: general (appearance & size),
// languages, playback, notifications, updates and the search history.

#include "app/App.hpp"
#include "app/DataFiles.hpp"
#include "app/ui/Strings.hpp"
#include "app/ui/Theme.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include "core/BuildInfo.hpp"
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <numbers>
#include <string_view>

namespace sloptube::app {
namespace {

// Every category has a page of its own: the screen's argument names it, and an empty argument
// is the main list.
constexpr std::string_view kAppearancePage = "appearance";
constexpr std::string_view kLanguagePage = "language";
constexpr std::string_view kPlayerPage = "player";
constexpr std::string_view kNotificationsPage = "notifications";
constexpr std::string_view kUpdatesPage = "updates";
constexpr std::string_view kPrivacyPage = "privacy";

enum class SettingIcon {
    General,
    Languages,
    Notifications,
    Privacy,
    Playback,
    Updates,
};

std::string_view localizedGeneralLabel(int language) {
    // 0: follow phone (defaulting to Spanish for es-PE), 1: English, 2: French, 3: Spanish
    if (language == 1) {
        return "General";
    }
    if (language == 2) {
        return "Général";
    }
    return "General";
}

std::string_view localizedMediaPrefsLabel(int language) {
    if (language == 1) {
        return "Video and audio preferences";
    }
    if (language == 2) {
        return "Préférences vidéo et audio";
    }
    return "Preferencias de video y audio";
}

void drawSettingIcon(ImDrawList* dl, SettingIcon icon, ImVec2 center, float dp, ImU32 color) {
    const float stroke = std::max(1.25f, 1.65f * dp);
    const float r = 9.0f * dp;

    switch (icon) {
    case SettingIcon::General: {
        // Gear outline: inner circle + outer ring with 6 rounded teeth.
        dl->AddCircle(center, 3.2f * dp, color, 20, stroke);
        constexpr int kTeeth = 6;
        constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;
        for (int i = 0; i < kTeeth; ++i) {
            const float a = kTwoPi * static_cast<float>(i) / static_cast<float>(kTeeth);
            const float c = std::cos(a);
            const float s = std::sin(a);
            dl->AddLine({center.x + c * 6.2f * dp, center.y + s * 6.2f * dp},
                        {center.x + c * 9.0f * dp, center.y + s * 9.0f * dp}, color, stroke * 1.35f);
        }
        dl->AddCircle(center, 6.4f * dp, color, 24, stroke);
        break;
    }
    case SettingIcon::Languages: {
        // Minimal globe icon (circle + equator + meridian).
        dl->AddCircle(center, r, color, 24, stroke);
        dl->AddLine({center.x - r, center.y}, {center.x + r, center.y}, color, stroke);
        std::array<ImVec2, 24> meridian{};
        constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;
        for (int i = 0; i < 24; ++i) {
            const float a = kTwoPi * static_cast<float>(i) / 24.0f;
            meridian[static_cast<std::size_t>(i)] = {center.x + std::cos(a) * 4.4f * dp,
                                                     center.y + std::sin(a) * r};
        }
        dl->AddPolyline(meridian.data(), static_cast<int>(meridian.size()), color, stroke,
                        ImDrawFlags_Closed);
        break;
    }
    case SettingIcon::Notifications: {
        // Clean bell outline + clapper dot.
        const float topY = center.y - 8.0f * dp;
        const float botY = center.y + 4.5f * dp;
        const std::array<ImVec2, 6> bell{{
            {center.x - 6.8f * dp, botY},
            {center.x - 5.2f * dp, topY + 3.0f * dp},
            {center.x, topY},
            {center.x + 5.2f * dp, topY + 3.0f * dp},
            {center.x + 6.8f * dp, botY},
            {center.x - 7.8f * dp, botY},
        }};
        dl->AddLine(bell[0], bell[1], color, stroke);
        dl->AddLine(bell[1], bell[2], color, stroke);
        dl->AddLine(bell[2], bell[3], color, stroke);
        dl->AddLine(bell[3], bell[4], color, stroke);
        dl->AddLine({center.x - 7.8f * dp, botY}, {center.x + 7.8f * dp, botY}, color, stroke);
        dl->AddCircleFilled({center.x, center.y + 7.5f * dp}, 1.6f * dp, color, 12);
        break;
    }
    case SettingIcon::Privacy: {
        // Shield outline with keyhole dot.
        const std::array<ImVec2, 5> shield{{
            {center.x, center.y - 9.0f * dp},
            {center.x + 7.5f * dp, center.y - 6.0f * dp},
            {center.x + 6.5f * dp, center.y + 2.5f * dp},
            {center.x, center.y + 9.0f * dp},
            {center.x - 6.5f * dp, center.y + 2.5f * dp},
        }};
        const std::array<ImVec2, 6> closed{{
            shield[0],
            shield[1],
            shield[2],
            shield[3],
            shield[4],
            {center.x - 7.5f * dp, center.y - 6.0f * dp},
        }};
        dl->AddPolyline(closed.data(), static_cast<int>(closed.size()), color, stroke,
                        ImDrawFlags_Closed);
        dl->AddCircle(center, 2.0f * dp, color, 16, stroke);
        break;
    }
    case SettingIcon::Playback: {
        // Play triangle outline (same clean style as YouTube's Reproducción).
        const ImVec2 p0{center.x - 5.0f * dp, center.y - 7.0f * dp};
        const ImVec2 p1{center.x + 7.5f * dp, center.y};
        const ImVec2 p2{center.x - 5.0f * dp, center.y + 7.0f * dp};
        dl->AddTriangle(p0, p1, p2, color, stroke);
        break;
    }
    case SettingIcon::Updates: {
        // Circular arrow / download indicator.
        dl->AddCircle(center, r, color, 24, stroke);
        dl->AddLine({center.x, center.y - 4.5f * dp}, {center.x, center.y + 4.0f * dp}, color,
                    stroke);
        dl->AddLine({center.x - 3.5f * dp, center.y + 0.8f * dp}, {center.x, center.y + 4.3f * dp},
                    color, stroke);
        dl->AddLine({center.x + 3.5f * dp, center.y + 0.8f * dp}, {center.x, center.y + 4.3f * dp},
                    color, stroke);
        break;
    }
    }
}

} // namespace

void App::openSettings() {
    push(Screen{.route = Route::Settings, .title = std::string(tr(Text::Settings))});
}

void App::applySettings() {
    m_settings.save(m_platform.dataDirectory() / kSettingsFile);
    // The job is (re)scheduled every launch: the system drops it when the app is updated.
    m_platform.setUploadNotifications(m_settings.uploadNotifications);
}

void App::drawSettings(Frame& frame, Screen& screen, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    const Canvas heading = c.with(theme::kHeadingWeight);
    const float width = max.x - min.x;
    const float bar = c.dp(theme::kTopBarHeight);
    const float row = c.dp(kSettingRowHeight);
    const ImVec2 contentMin{min.x, min.y + bar};
    const std::string_view page = screen.argument;

    struct Toggle {
        Text label;
        Text detail;
        bool Settings::* value;
    };

    // The first three belong to the player, the last one to notifications.
    constexpr std::array<Toggle, 4> kToggles{{
        {Text::BackgroundPlay, Text::BackgroundPlayDetail, &Settings::backgroundPlay},
        {Text::PictureInPicture, Text::PictureInPictureDetail, &Settings::pictureInPicture},
        {Text::Autoplay, Text::AutoplayDetail, &Settings::autoplay},
        {Text::UploadNotifications, Text::UploadNotificationsDetail,
         &Settings::uploadNotifications},
    }};

    const float gutter = c.dp(theme::kGutter);
    const float dp = c.dp(1.0f);
    const float captionHeight = c.lineHeight(theme::kCaptionSize);
    const float sectionHeaderHeight = c.lineHeight(theme::kSectionSize) + gutter * 1.5f;
    const float chipBlock = row + c.dp(theme::kChipHeight) + gutter;

    // Main list: 4 general rows + divider + section header + 1 playback row (+ optional updates) + footer.
    const float mainRows = build::kChecksForUpdates ? 6.0f : 5.0f;
    float content = row * mainRows + sectionHeaderHeight + gutter * 5.0f + captionHeight;
    if (page == kAppearancePage) {
        // Theme + Location + Accent + Font + Ambient + Hide Create + Mini player style rows.
        content = row * 7 + gutter * 2;
    } else if (page == kLanguagePage) {
        content = chipBlock + gutter * 2;
    } else if (page == kPlayerPage) {
        content = row * 4 + gutter * 2;
    } else if (page == kNotificationsPage) {
        content = row * 2 + gutter * 2;
    } else if (page == kPrivacyPage) {
        content = row + gutter * 2;
    } else if (page == kUpdatesPage) {
        content = row * 2 + gutter * 2;
    }
    screen.feed->scroller.update(frame.touch, contentMin, max, content, frame.seconds, c.dp(1));
    frame.animating |= screen.feed->scroller.moving();

    c.list()->PushClipRect(contentMin, max, true);
    float y = contentMin.y - screen.feed->scroller.offset();

    const auto toggleRow = [&](const Toggle& toggle) {
        bool& value = m_settings.*toggle.value;
        if (switchRow(frame, tr(toggle.label), tr(toggle.detail), {min.x, y}, width, value) &&
            !screen.feed->scroller.moving()) {
            value = !value;
            later([this] { applySettings(); });
        }
        y += row;
    };

    // Clean YouTube-style settings row: left outline icon + single-line title, no internal dividers.
    const auto iconPageRow = [&](std::string_view titleText, SettingIcon icon,
                                 std::string_view target) {
        const ImVec2 rowMin{min.x, y};
        const ImVec2 rowMax{max.x, y + row};
        drawPressed(frame, rowMin, rowMax);
        const ImVec2 iconCenter{min.x + gutter + c.dp(12.0f), y + row * 0.5f};
        drawSettingIcon(c.list(), icon, iconCenter, dp, theme::kTextPrimary);
        const float textX = min.x + gutter + c.dp(40.0f);
        medium.text({textX, y + (row - c.lineHeight(theme::kTitleSize)) * 0.5f},
                    theme::kTitleSize, theme::kTextPrimary, titleText);
        if (!screen.feed->scroller.moving() && frame.touch.tapped(rowMin, rowMax)) {
            const std::string titleCopy(titleText);
            later([this, titleCopy, target] {
                push(Screen{.route = Route::Settings,
                            .argument = std::string(target),
                            .title = titleCopy});
            });
        }
        y += row;
    };

    const auto drawDivider = [&]() {
        y += gutter * 0.5f;
        c.list()->AddLine({min.x, y}, {max.x, y}, theme::kDivider, std::max(1.0f, dp));
        y += gutter * 0.5f;
    };

    if (page == kAppearancePage) {
        if (switchRow(frame, tr(Text::ThemeSetting), tr(Text::ThemeSettingDetail),
                      {min.x, y}, width, std::nullopt) &&
            !screen.feed->scroller.moving()) {
            m_appearancePending = m_settings.appearance;
            m_appearanceDialogOpen = true;
        }
        y += row;
        const std::string_view locTitle =
            (m_settings.language == 1)
                ? "Location"
                : (m_settings.language == 2 ? "Zone géographique" : "Ubicación");
        if (switchRow(frame, locTitle, currentLocationName(), {min.x, y}, width, std::nullopt) &&
            !screen.feed->scroller.moving()) {
            m_locationDialogOpen = true;
        }
        y += row;

        // Color de acento row with live circular color dot on the right.
        const std::string_view accentTitle =
            (m_settings.language == 1)
                ? "Accent color"
                : (m_settings.language == 2 ? "Couleur d'accentuation" : "Color de acento");
        constexpr std::array<std::string_view, 6> kAccentEs{"Rojo", "Azul", "Morado", "Verde", "Naranja", "Rosa"};
        constexpr std::array<std::string_view, 6> kAccentEn{"Red", "Blue", "Purple", "Green", "Orange", "Pink"};
        constexpr std::array<std::string_view, 6> kAccentFr{"Rouge", "Bleu", "Violet", "Vert", "Orange", "Rose"};
        std::string_view accentDetail;
        if (m_settings.accent == theme::kAccentCustomIndex) {
            accentDetail = m_settings.accentHex;
        } else {
            const std::size_t aIdx = static_cast<std::size_t>(std::clamp(m_settings.accent, 0, theme::kAccentCount - 1));
            accentDetail =
                (m_settings.language == 1) ? kAccentEn[aIdx] : (m_settings.language == 2 ? kAccentFr[aIdx] : kAccentEs[aIdx]);
        }
        if (switchRow(frame, accentTitle, accentDetail, {min.x, y}, width, std::nullopt) &&
            !screen.feed->scroller.moving()) {
            const std::string seed = (m_settings.accent == theme::kAccentCustomIndex)
                                         ? m_settings.accentHex
                                         : theme::formatHexColor(theme::kAccent);
            std::snprintf(m_accentHexBuf.data(), m_accentHexBuf.size(), "%s", seed.c_str());
            m_accentDialogOpen = true;
        }
        c.list()->AddCircleFilled({max.x - gutter - c.dp(12.0f), y + row * 0.5f},
                                  c.dp(11.0f), theme::kAccent, 24);
        y += row;

        // Tipo de fuente row.
        const std::string_view fontTitle =
            (m_settings.language == 1)
                ? "Font style"
                : (m_settings.language == 2 ? "Police" : "Tipo de fuente");
        constexpr std::array<std::string_view, 4> kFontNames{"Roboto", "Serif", "Condensed", "Monospace"};
        const std::size_t fIdx = static_cast<std::size_t>(std::clamp(m_settings.fontFamily, 0, 3));
        const std::string_view fontDetail = kFontNames[fIdx];
        if (switchRow(frame, fontTitle, fontDetail, {min.x, y}, width, std::nullopt) &&
            !screen.feed->scroller.moving()) {
            m_fontDialogOpen = true;
        }
        y += row;

        // Color de ambiente row (glow under thumbnails).
        const std::string_view ambientTitle =
            (m_settings.language == 1)
                ? "Ambient color"
                : (m_settings.language == 2 ? "Couleur d'ambiance" : "Color de ambiente");
        constexpr std::array<std::string_view, 6> kAmbEs{"Auto", "Ninguno", "Acento", "Rojo", "Morado", "Verde"};
        constexpr std::array<std::string_view, 6> kAmbEn{"Auto", "None", "Accent", "Red", "Purple", "Green"};
        constexpr std::array<std::string_view, 6> kAmbFr{"Auto", "Aucun", "Accent", "Rouge", "Violet", "Vert"};
        std::string_view ambientDetail;
        if (m_settings.thumbAmbient == theme::kThumbAmbientCustom) {
            ambientDetail = m_settings.thumbAmbientHex;
        } else {
            const std::size_t ambIdx = static_cast<std::size_t>(std::clamp(m_settings.thumbAmbient, 0, 5));
            ambientDetail =
                (m_settings.language == 1) ? kAmbEn[ambIdx] : (m_settings.language == 2 ? kAmbFr[ambIdx] : kAmbEs[ambIdx]);
        }
        if (switchRow(frame, ambientTitle, ambientDetail, {min.x, y}, width, std::nullopt) &&
            !screen.feed->scroller.moving()) {
            const ImU32 seedColor =
                (m_settings.thumbAmbient == theme::kThumbAmbientCustom)
                    ? theme::thumbAmbientCustomColor
                    : (m_settings.thumbAmbient == theme::kThumbAmbientAccent ? theme::kAccent
                                                                             : theme::thumbAmbientCustomColor);
            const std::string seed = (m_settings.thumbAmbient == theme::kThumbAmbientCustom)
                                         ? m_settings.thumbAmbientHex
                                         : theme::formatHexColor(seedColor);
            std::snprintf(m_ambientHexBuf.data(), m_ambientHexBuf.size(), "%s", seed.c_str());
            m_ambientDialogOpen = true;
        }
        {
            const ImVec2 dotCenter{max.x - gutter - c.dp(12.0f), y + row * 0.5f};
            const float dotR = c.dp(11.0f);
            if (m_settings.thumbAmbient == theme::kThumbAmbientAuto) {
                c.list()->AddCircleFilled(dotCenter, dotR, IM_COL32(0x7c, 0x3a, 0xed, 0xff), 24);
                c.list()->PathArcTo(dotCenter, dotR * 0.55f, -0.5f, 1.8f, 16);
                c.list()->PathStroke(IM_COL32(0x3e, 0xa6, 0xff, 0xff), c.dp(3.5f), 0);
                c.list()->PathArcTo(dotCenter, dotR * 0.55f, 1.8f, 3.6f, 16);
                c.list()->PathStroke(IM_COL32(0xf9, 0x73, 0x16, 0xff), c.dp(3.5f), 0);
            } else if (m_settings.thumbAmbient == theme::kThumbAmbientNone) {
                c.list()->AddCircle(dotCenter, dotR, theme::kOutline, 24, c.dp(1.8f));
                const float d = dotR * 0.68f;
                c.list()->AddLine({dotCenter.x - d, dotCenter.y - d},
                                  {dotCenter.x + d, dotCenter.y + d}, theme::kOutline, c.dp(1.8f));
            } else {
                c.list()->AddCircleFilled(dotCenter, dotR, theme::resolveThumbAmbientColor(0), 24);
            }
        }
        y += row;

        // Ocultar botón Crear (+) toggle row.
        const std::string_view hideCreateTitle =
            (m_settings.language == 1)
                ? "Hide Create (+) button"
                : (m_settings.language == 2 ? "Masquer le bouton Créer (+)" : "Ocultar botón Crear (+)");
        const std::string_view hideCreateDetail =
            (m_settings.language == 1)
                ? "Removes the central button from the bottom bar"
                : (m_settings.language == 2 ? "Retire le bouton central de la barre"
                                            : "Quita el botón central de la barra inferior");
        if (switchRow(frame, hideCreateTitle, hideCreateDetail, {min.x, y}, width,
                      m_settings.hideCreateButton) &&
            !screen.feed->scroller.moving()) {
            m_settings.hideCreateButton = !m_settings.hideCreateButton;
            later([this] { applySettings(); });
        }
        y += row;

        // Tipo de mini reproductor row.
        const std::string_view miniTitle =
            (m_settings.language == 1)
                ? "Mini player style"
                : (m_settings.language == 2 ? "Style du mini-lecteur" : "Tipo de mini reproductor");
        constexpr std::array<std::string_view, 4> kMiniEs{"Flotante", "Barra clásica", "Píldora flotante", "Compacto"};
        constexpr std::array<std::string_view, 4> kMiniEn{"Floating", "Classic bar", "Floating pill", "Compact"};
        constexpr std::array<std::string_view, 4> kMiniFr{"Flottant", "Barre classique", "Pilule flottante", "Compact"};
        const std::size_t mIdx =
            static_cast<std::size_t>(std::clamp(m_settings.miniPlayerStyle, 0, kMiniPlayerStyles - 1));
        const std::string_view miniDetail =
            (m_settings.language == 1) ? kMiniEn[mIdx] : (m_settings.language == 2 ? kMiniFr[mIdx] : kMiniEs[mIdx]);
        if (switchRow(frame, miniTitle, miniDetail, {min.x, y}, width, std::nullopt) &&
            !screen.feed->scroller.moving()) {
            m_miniStyleDialogOpen = true;
        }
        y += row;
    } else if (page == kLanguagePage) {
        // Open the language picker without changing the current language.
        if (switchRow(frame, tr(Text::LanguageSetting), tr(Text::LanguageSettingDetail),
                      {min.x, y}, width, std::nullopt) &&
            !screen.feed->scroller.moving()) {
            m_languagePending = m_settings.language;
            m_languageDialogOpen = true;
        }
        y += row;
    } else if (page == kPlayerPage) {
        for (std::size_t i = 0; i < 3; ++i) {
            toggleRow(kToggles[i]);
        }
        std::string_view seekTitle = "Presionar dos veces para avanzar o retroceder";
        std::string seekDetail = std::to_string(m_settings.seekStepSeconds) + " segundos";
        if (m_settings.language == 1) {
            seekTitle = "Double-tap to seek";
            seekDetail = std::to_string(m_settings.seekStepSeconds) + " seconds";
        } else if (m_settings.language == 2) {
            seekTitle = "Appuyer deux fois pour avancer ou reculer";
            seekDetail = std::to_string(m_settings.seekStepSeconds) + " secondes";
        }
        if (switchRow(frame, seekTitle, seekDetail, {min.x, y}, width, std::nullopt) &&
            !screen.feed->scroller.moving()) {
            m_seekStepDialogOpen = true;
        }
        y += row;
    } else if (page == kNotificationsPage) {
        toggleRow(kToggles[3]);
    } else if (page == kUpdatesPage) {
        if (switchRow(frame, tr(Text::CheckUpdatesAutomatically), tr(Text::CheckUpdatesDetail),
                      {min.x, y}, width, m_settings.checkUpdates) &&
            !screen.feed->scroller.moving()) {
            m_settings.checkUpdates = !m_settings.checkUpdates;
            later([this] { applySettings(); });
        }
        y += row;
        const std::string current =
            std::vformat(tr(Text::CurrentVersion), std::make_format_args(build::kVersion));
        if (switchRow(frame,
                      tr(m_update.checking ? Text::CheckingForUpdates : Text::CheckForUpdates),
                      current, {min.x, y}, width, std::nullopt) &&
            !screen.feed->scroller.moving()) {
            later([this] { checkForUpdate(true); });
        }
        y += row;
    } else if (page == kPrivacyPage) {
        // The search history, kept on the phone only.
        const bool empty = m_searchHistory.empty();
        if (switchRow(frame, tr(Text::ClearSearchHistory),
                      tr(empty ? Text::SearchHistoryEmpty : Text::ClearSearchHistoryDetail),
                      {min.x, y}, width, std::nullopt) &&
            !empty) {
            m_searchHistory.clear();
            std::error_code error;
            std::filesystem::remove(m_platform.dataDirectory() / kSearchHistoryFile, error);
            showToast(tr(Text::SearchHistoryCleared));
        }
        y += row;
    } else {
        // Section 1: General (Theme & Size), Languages, Notifications, Privacy.
        iconPageRow(localizedGeneralLabel(m_settings.language), SettingIcon::General,
                    kAppearancePage);
        iconPageRow(tr(Text::SectionLanguages), SettingIcon::Languages, kLanguagePage);
        iconPageRow(tr(Text::SectionNotifications), SettingIcon::Notifications, kNotificationsPage);
        iconPageRow(tr(Text::SectionPrivacy), SettingIcon::Privacy, kPrivacyPage);

        // Single clean group divider, then "Preferencias de video y audio".
        drawDivider();
        y += gutter * 0.5f;
        heading.text({min.x + gutter, y}, theme::kSectionSize, theme::kTextPrimary,
                     localizedMediaPrefsLabel(m_settings.language));
        y += c.lineHeight(theme::kSectionSize) + gutter * 0.5f;

        iconPageRow(tr(Text::SectionPlayer), SettingIcon::Playback, kPlayerPage);

        if (build::kChecksForUpdates) {
            drawDivider();
            iconPageRow(tr(Text::SectionUpdates), SettingIcon::Updates, kUpdatesPage);
        }

        y += gutter * 2;
        const std::string version =
            std::string(build::kAppName) + ' ' + std::string(build::kVersion);
        c.line({min.x + gutter, y}, width - gutter * 2, theme::kCaptionSize, theme::kTextSecondary,
               version, TextAlign::Center);
    }
    c.list()->PopClipRect();

    // The title is drawn from the language in use, so changing it here updates it at once.
    std::string barTitle(tr(Text::Settings));
    if (page == kAppearancePage) {
        barTitle = std::string(localizedGeneralLabel(m_settings.language));
    } else if (page == kLanguagePage) {
        barTitle = std::string(tr(Text::SectionLanguages));
    } else if (page == kPlayerPage) {
        barTitle = std::string(tr(Text::SectionPlayer));
    } else if (page == kNotificationsPage) {
        barTitle = std::string(tr(Text::SectionNotifications));
    } else if (page == kUpdatesPage) {
        barTitle = std::string(tr(Text::SectionUpdates));
    } else if (page == kPrivacyPage) {
        barTitle = std::string(tr(Text::SectionPrivacy));
    }
    drawTitleBar(frame, barTitle, {min.x, 0}, width);
}

} // namespace sloptube::app
