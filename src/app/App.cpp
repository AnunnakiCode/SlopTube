#include "app/App.hpp"

#include "app/DataFiles.hpp"
#include "app/ui/Motion.hpp"
#include "app/ui/Strings.hpp"
#include "app/ui/Theme.hpp"
#include "app/util/Files.hpp"
#include "core/innertube/Storyboard.hpp"

#include <GLES3/gl3.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/looper.h>
#include <android_native_app_glue.h>
#include <imgui.h>
#include <imgui_impl_android.h>
#include <imgui_impl_opengl3.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cstdio>
#include <charconv>
#include <cmath>
#include <fstream>
#include <filesystem>
#include <format>
#include <ranges>
#include <random>
#include <thread>
#include <tuple>
#include <android/log.h>

namespace sloptube::app {
namespace {

using innertube::Item;
using innertube::ItemKind;

// Home endless round-robin rotation state (used only when m_homeChipIndex == 0 / "All").
// Takes 1 page per eligible chip at a time so deep scrolling stays mixed across topics,
// skipping Mixes, Live streams, and pure Music chips.
int g_homeRefillChipIndex = 0;
int g_homeLastRotatedChip = 0;
int g_homeEmptyAppendStreak = 0;
std::vector<innertube::Page> g_homeChipCursors;
std::vector<bool> g_homeChipExhausted;
constexpr std::string_view kRefillChipSentinel = "__REFILL_CHIP__";
constexpr int kMaxEmptyAppendStreak = 3;

void resetHomeRotationState() {
    g_homeRefillChipIndex = 0;
    g_homeLastRotatedChip = 0;
    g_homeEmptyAppendStreak = 0;
    g_homeChipCursors.clear();
    g_homeChipExhausted.clear();
}

bool isSkippedAutoRefillChip(std::string_view title) {
    std::string lower;
    lower.reserve(title.size());
    for (unsigned char ch : title) {
        if (ch >= 'A' && ch <= 'Z') {
            lower.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else {
            lower.push_back(static_cast<char>(ch));
        }
    }
    return lower.find("mix") != std::string::npos ||
           lower.find("directo") != std::string::npos ||
           lower.find("en vivo") != std::string::npos ||
           lower.find("live") != std::string::npos ||
           lower.find("music") != std::string::npos ||
           lower.find("mÃºsica") != std::string::npos ||
           lower.find("musica") != std::string::npos;
}

constexpr std::size_t kWorkerThreads = 8;
constexpr std::size_t kThumbnailCapacity = 160;
constexpr int kThumbnailDecodeWidth = 640; // Sharp on phones, 4x less decode/upload than 1280.
constexpr std::string_view kWordmarkAccent = "Slop";
constexpr std::string_view kWordmarkRest = "Tube";


// Account feeds behind the tabs; Shorts and You are loaded separately.
constexpr std::array<std::pair<Tab, innertube::Feed>, 3> kTabFeedSources{{
    {Tab::Home, innertube::Feed::Home},
    {Tab::Subscriptions, innertube::Feed::Subscriptions},
    {Tab::You, innertube::Feed::Playlists},
}};

constexpr float kSectionSpacing = 24; // dp
// Seek preview, measured on the official app: the time in a 31 dp pill whose bottom is 36 dp
// above the bar, over the dimmed storyboard frame.
constexpr float kTimePillHeight = 31;  // dp
constexpr float kTimePillPadding = 16; // dp on each side of the time.
constexpr float kTimePillGap = 36;     // dp between the pill and the bar.
constexpr float kTimePillSize = 16;    // sp
constexpr ImU32 kTimePill = IM_COL32(0x00, 0x00, 0x00, 0x99);
constexpr ImU32 kScrubDim = IM_COL32(0x00, 0x00, 0x00, 0x4d);
constexpr float kChapterTitleGap = 8; // dp between the chapter title and the time pill.
// The bar is split at chapters by gaps, wider while seeking, as in the official app.
constexpr float kChapterGap = 2;        // dp
constexpr float kSeekingChapterGap = 3; // dp
constexpr std::string_view kChapterSeparator = " • ";
// Speeds of the player menu, as the official app offers them.
constexpr std::array<float, 8> kSpeeds{0.25f, 0.5f, 0.75f, 1, 1.25f, 1.5f, 1.75f, 2};

std::string generateCpn() {
    constexpr std::string_view chars =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

    std::random_device random;
    std::uniform_int_distribution<int> distribution(0, 63);

    std::string cpn;
    cpn.reserve(16);

    for (int i = 0; i < 16; ++i) {
        cpn += chars[distribution(random)];
    }

    return cpn;
}

// "Normal" for 1, else "1.5x" (the official app's wording).
std::string speedLabel(float speed) {
    if (speed == 1) {
        return std::string(tr(Text::NormalSpeed));
    }
    std::string label = std::format("{:g}x", speed);
    return label;
}

// A broadcast's time row: a red dot before "LIVE".
constexpr float kLiveDot = 8;    // dp
constexpr float kLiveDotGap = 6; // dp
// Precise seeking, as in the official app: pulling 45 dp up from where a seek along
// the bar began opens a film strip of square 72 dp frames under a 3 dp line, pulling as far down
// closes it. Above the strip: the time, then a 56 dp play button.
constexpr float kFinePull = 45;             // dp
constexpr float kFilmstripFrame = 72;       // dp
constexpr float kFilmstripLine = 3;         // dp
constexpr float kFilmstripMargin = 10;      // dp under the strip.
constexpr float kFineSpacing = 12;          // dp between the strip, the time and the play button.
constexpr float kFineTimePaddingX = 12;     // dp
constexpr float kFineTimePaddingY = 6;      // dp
constexpr float kFinePlayButton = 56;       // dp
constexpr std::int64_t kFineFrameMs = 2000; // A frame's span when the video has no storyboard.

constexpr float kSkipOffset = 96;            // dp from play/pause to the previous and next buttons.
constexpr float kTopButtonSpacing = 48;      // dp between buttons along the player's top edge.
constexpr float kSubtitlesOverControls = 44; // dp from the player's bottom, clear of the time.
constexpr float kSubtitlesMargin = 12;       // dp from the player's bottom.
constexpr ImU32 kDisabledControl = IM_COL32(0xff, 0xff, 0xff, 0x4d);
constexpr float kHoldSeconds = 0.4f; // Press duration that starts the speed-up.
constexpr float kHeldSpeed = 2;
constexpr float kSpeedPillTop = 16; // dp from the top of the video.
// Fullscreen pinch, as in the official app: a pinch settling near the zoom that fills the screen
// snaps to it, one settling nearer the fitted size goes back to it, any other zoom stays.
constexpr float kMaxZoom = 8;            // Times the fitted size.
constexpr float kFillSnap = 1.15f;       // Zooms up to this much past filling snap to filling.
constexpr float kZoomPillTop = 40;       // dp from the top of the screen.
constexpr double kZoomPillSeconds = 2;   // The "zoomed to fill" pill stays this long.
constexpr float kZoomBadgeSize = 40;     // dp, circled zoom factor shown while pinching.
constexpr float kZoomBadgeStroke = 1.5f; // dp

// "01:59", minutes always on two digits as in the official app's seek pills.
std::string pillTime(std::int64_t timeMs) {
    const std::int64_t seconds = timeMs / 1000;
    return seconds >= 3600
               ? std::format("{}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60)
               : std::format("{:02}:{:02}", seconds / 60, seconds % 60);
}

// The progress bar over [x0, x1], filled up to `filledX`, split at the chapters.
void drawProgressBar(const Canvas& c, float x0, float x1, float y0, float y1, float filledX,
                     float bufferedX, std::span<const innertube::Chapter> chapters,
                     std::int64_t durationMs, float gapDp, ImU32 fillColor = theme::kAccent) {
    const auto xAt = [&](std::int64_t ms) {
        return x0 + (x1 - x0) * std::clamp(static_cast<float>(ms) / static_cast<float>(durationMs),
                                           0.0f, 1.0f);
    };
    const std::size_t segments = std::max<std::size_t>(chapters.size(), 1);
    const float halfGap = c.dp(gapDp) * 0.5f;
    for (std::size_t i = 0; i < segments; ++i) {
        const float from = i == 0 ? x0 : xAt(chapters[i].startMs) + halfGap;
        const float to = i + 1 >= segments ? x1 : xAt(chapters[i + 1].startMs) - halfGap;
        if (to <= from) {
            continue;
        }
        c.rect({from, y0}, {to, y1}, theme::kTrack);
        if (bufferedX > from) {
            c.rect({from, y0}, {std::min(to, bufferedX), y1}, IM_COL32(255, 255, 255, 145));
        }
        if (filledX > from) {
            c.rect({from, y0}, {std::min(to, filledX), y1}, fillColor);
        }
    }
}

constexpr float kScreenSlide = 0.2f; // Fraction of the width a pushed screen slides in from.
// The top bar, as measured on the official app.
constexpr float kBarIconInset = 24;        // dp from the right edge to the last icon's centre.
constexpr float kBarIconSpacing = 48;      // dp between icon centres.
constexpr float kAccountsPillPadding = 14; // dp inside "Accounts".
constexpr float kAccountsPillExtra = 50;   // dp of "Accounts" besides its label (chevron).
constexpr float kChipRadius = 8;           // dp

} // namespace

App::App(android_app* native)
    : m_platform(native)
    , m_http({.caPath = std::string(Platform::trustedCertificates())})
    , m_session(m_http, m_platform.dataDirectory() / kSessionFile)
    , m_api(m_http, m_session, m_platform.locale())
    , m_density(m_platform.density())
    , m_touch(theme::kTouchSlop * m_density)
    , m_player(m_http, [looper = native->looper] { ALooper_wake(looper); })
    , m_previewPlayer(m_http, [looper = native->looper] { ALooper_wake(looper); })
    , m_tasks(kWorkerThreads, [looper = native->looper] { ALooper_wake(looper); }) {
    setLanguage(languageForChoice(m_settings.language, m_platform.locale().language));
        theme::deviceDark = AConfiguration_getUiModeNight(native->config) == ACONFIGURATION_UI_MODE_NIGHT_YES;
    for (auto& feed : m_tabFeeds) {
        feed = std::make_shared<Feed>();
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    // A frame interrupted by an exception is recovered (abandonFrame), never stopped on.
    io.ConfigErrorRecovery = true;
    io.ConfigErrorRecoveryEnableAssert = false;
    io.ConfigErrorRecoveryEnableTooltip = false;

    // The interface size (Settings, and Android's text size) sets the density everything uses.
    m_settings = Settings::load(m_platform.dataDirectory() / kSettingsFile);
    setLanguage(languageForChoice(m_settings.language, m_platform.locale().language));
    theme::applyMode(m_settings.appearance);
    theme::applyAccent(m_settings.accent, m_settings.accentHex);
    theme::applyThumbAmbient(m_settings.thumbAmbient, m_settings.thumbAmbientHex);
    if (!m_settings.region.empty()) {
        m_api.setRegion(m_settings.region);
    }
    m_api.setPoTokenProvider([](std::string_view sessionId, std::string_view videoId) {
        auto [playerTok, streamTok] = mintPoToken(sessionId, videoId);
        return innertube::Api::PoTokenPair{std::move(playerTok), std::move(streamTok)};
    });
    auto sabrPotRefresher = [](std::string_view videoId, bool force) {
        return mintPoToken(force ? "!force:" : "", videoId).second;
    };
    m_player.setPoTokenRefresher(sabrPotRefresher);
    m_player.setStableVolume(m_settings.stableVolume);
    m_previewPlayer.setStableVolume(m_settings.stableVolume);
    m_previewPlayer.setPoTokenRefresher(sabrPotRefresher);
    m_api.setJsCipherDecoder([](std::string_view playerUrl, std::string_view playerJs,
                                std::string_view paramType, std::string_view value) {
        return decodePlayerParam(playerUrl, playerJs, paramType, value);
    });
    applyScale();
    // Glyphs are rasterised on demand at any size, so the fonts follow later scale changes.
    m_fonts = loadFonts(*io.Fonts, theme::kTitleSize * m_density, m_platform.locale().language,
                        m_platform.locale().region, m_emoji, m_settings.fontFamily);
    m_thumbnails =
        std::make_unique<Thumbnails>(m_http, m_tasks, kThumbnailDecodeWidth, kThumbnailCapacity,
                                     m_platform.dataDirectory() / "thumb_cache");
    m_avatars =
        std::make_unique<Avatars>(m_api, m_tasks, m_platform.dataDirectory() / kAvatarCacheFile);
    m_videoSurface = std::make_unique<media::VideoSurface>(m_display.eglDisplay());
    m_previewSurface = std::make_unique<media::VideoSurface>(m_display.eglDisplay());
    m_previewPlayer.setMuted(true);
    m_subtitles = std::make_unique<Subtitles>(m_http, m_api, m_tasks,
                                              m_platform.dataDirectory() / kSubtitlesFile,
                                              m_platform.locale().language);
    m_downloads = std::make_unique<Downloads>(m_http, m_api, m_tasks,
                                              m_platform.dataDirectory() / kDownloadsDirectory);
    ImGui_ImplOpenGL3_Init("#version 300 es");

    applySettings();
    loadSeenNotifications();
    loadWatchProgress();
    // An update downloaded earlier is installed by now, or no longer wanted.
    std::error_code removeError;
    std::filesystem::remove(m_platform.dataDirectory() / kUpdateFile, removeError);
    if (m_settings.checkUpdates) {
        checkForUpdate(false);
    }
    if (auto history = readText(m_platform.dataDirectory() / kSearchHistoryFile)) {
        for (const auto line : std::views::split(*history, '\n')) {
            if (!line.empty()) {
                m_searchHistory.emplace_back(line.begin(), line.end());
            }
        }
    }
    // Java events (media buttons, picture-in-picture, notification taps) arrive on Java threads.
    setBridgeHandler([this](BridgeEvent event) {
    m_tasks.post(
        [this, event = std::move(event)]() mutable {
            onBridgeEvent(std::move(event));
        });
});

setYouTubeCookiesHandler([this](std::string cookies) {
    m_tasks.post([this, cookies = std::move(cookies)]() mutable {
        m_youtubeCookies = std::move(cookies);

        __android_log_print(
            ANDROID_LOG_INFO,
            "SlopTubeTracking",
            "COOKIES RECEIVED: %s",
            m_youtubeCookies.empty() ? "NO" : "YES");
        const auto cookiesPath = m_platform.dataDirectory() / "youtube_cookies.txt";
        if (!m_youtubeCookies.empty()) {
            std::ofstream out(cookiesPath, std::ios::trunc);
            out << m_youtubeCookies;
        } else {
            std::error_code removeError;
            std::filesystem::remove(cookiesPath, removeError);
        }
        if (!m_youtubeCookies.empty()) {
            syncSearchHistory(true);
        }
        if (!m_youtubeCookies.empty() && m_session.signedIn()) {
            if (m_homeChips.empty()) {
                load(m_tabFeeds[std::to_underlying(Tab::Home)], [this, cookies = m_youtubeCookies] {
                    return m_api.feed(innertube::Feed::Home, cookies);
                });
            }
            m_tasks.run([this, cookies = m_youtubeCookies] {
                (void)m_api.subscriptions(0, cookies, true);
                (void)m_api.liveSubscriptions(cookies);
            });
        }
    });
});

reloadAccountFeeds();
refreshProfile();
}

App::~App() {
    setYouTubeCookiesHandler(nullptr);
    setBridgeHandler(nullptr);
    m_platform.stopPlayback();
    m_signIn.cancelled->store(true);
    stopFeedPreview();
    m_videoSurface->release();
    m_player.close();
    ImGui_ImplOpenGL3_Shutdown();
    if (m_display.hasSurface()) {
        ImGui_ImplAndroid_Shutdown();
    }
    ImGui::DestroyContext();
}

void App::applyScale() {
    // Android's own text size counts too: whoever made the phone's text bigger wants this. Above
    // the cap, a phone screen no longer holds the layouts.
    constexpr float kMaxScale = 1.45f;
    const float scale = std::clamp(kInterfaceScales[static_cast<std::size_t>(std::clamp(
                                       m_settings.interfaceSize, 0, kInterfaceSizes - 1))] *
                                       std::max(1.0f, m_platform.fontScale()),
                                   1.0f, kMaxScale);
    m_density = m_platform.density() * scale;
    m_touch.setSlop(theme::kTouchSlop * m_density);

    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    ImGui::StyleColorsDark(&style);
    style.ScaleAllSizes(m_density);
    style.FontSizeBase = theme::kTitleSize * m_density;
    style.FrameRounding = theme::kPillRadius * m_density;
    style.FramePadding = {theme::kGutter * m_density, theme::kGutter * 0.5f * m_density};
    style.Colors[ImGuiCol_FrameBg] = ImGui::ColorConvertU32ToFloat4(theme::kSurface);
    style.Colors[ImGuiCol_FrameBgHovered] = style.Colors[ImGuiCol_FrameBg];
    style.Colors[ImGuiCol_FrameBgActive] = style.Colors[ImGuiCol_FrameBg];
    style.Colors[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(theme::kTextPrimary);
    style.Colors[ImGuiCol_TextDisabled] = ImGui::ColorConvertU32ToFloat4(theme::kTextSecondary);
    style.Colors[ImGuiCol_NavCursor] = {0, 0, 0, 0};
    // The navigation icons are rasterised at their exact pixel size.
    m_icons =
        std::make_unique<VectorIcons>(static_cast<int>(std::lround(theme::kIconSize * m_density)));
}

void App::onWindowCreated(ANativeWindow* window) {
    m_onScreen = true;
    m_player.setVideoHidden(m_watch.audioOnly);
    m_display.attach(window);
    ImGui_ImplAndroid_Init(window);
    onInsetsChanged();

    // Refresh YouTube watch history silently when returning to the app without wiping items.
    if (m_session.signedIn() && !m_historyShelf->loading) {
        if (!m_historyShelf->page.items.empty()) {
            m_historyShelf->refreshing = true;
        }
        load(m_historyShelf, [this] {
            return m_api.feed(innertube::Feed::History);
        });
    }
}

void App::onWindowDestroyed() {
    // Playback goes on in the background (Settings::backgroundPlay, onStop), unseen.
    m_onScreen = false;
    m_player.setVideoHidden(true);
    ImGui_ImplAndroid_Shutdown();
    m_display.detach();
}

void App::onInsetsChanged() {
    m_insets = m_platform.systemBarInsets();
}

void App::onPause() {
    // Playback goes on into picture-in-picture, or stops when the app is gone (onStop).
}

std::int32_t App::onInput(const AInputEvent* event) {
    if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION) {
        m_touch.onMotionEvent(event);
        ImGui_ImplAndroid_HandleInputEvent(event);
        return 1;
    }
    if (AInputEvent_getType(event) != AINPUT_EVENT_TYPE_KEY) {
        return 0;
    }
    // The device's own buttons are the system's: volume, media keys, camera...
    switch (AKeyEvent_getKeyCode(event)) {
    case AKEYCODE_VOLUME_UP:
    case AKEYCODE_VOLUME_DOWN:
    case AKEYCODE_VOLUME_MUTE:
    case AKEYCODE_MUTE:
    case AKEYCODE_MEDIA_PLAY_PAUSE:
    case AKEYCODE_MEDIA_PLAY:
    case AKEYCODE_MEDIA_PAUSE:
    case AKEYCODE_MEDIA_NEXT:
    case AKEYCODE_MEDIA_PREVIOUS:
    case AKEYCODE_MEDIA_STOP:
    case AKEYCODE_HEADSETHOOK:
    case AKEYCODE_CAMERA:
    case AKEYCODE_POWER:
        return 0;
    default:
        break;
    }
    if (AKeyEvent_getKeyCode(event) == AKEYCODE_BACK) {
        if (!canGoBack()) {
            return 0; // Let the system close the activity.
        }
        if (AKeyEvent_getAction(event) == AKEY_EVENT_ACTION_UP) {
            goBack();
        }
        return 1;
    }
    ImGui_ImplAndroid_HandleInputEvent(event);
    if (AKeyEvent_getAction(event) == AKEY_EVENT_ACTION_DOWN) {
        if (const char32_t c = m_platform.unicodeChar(event); c >= U' ') {
            ImGui::GetIO().AddInputCharacter(static_cast<unsigned>(c));
        }
    }
    return 1;
}

// --- Navigation ---------------------------------------------------------------------------------

bool App::canGoBack() const {
    return m_languageDialogOpen || m_languageConfirmOpen ||
           m_appearanceDialogOpen || m_appearanceConfirmOpen || m_locationDialogOpen ||
           m_accentDialogOpen || m_fontDialogOpen || m_ambientDialogOpen || m_miniStyleDialogOpen ||
           m_seekStepDialogOpen ||
           m_searchFiltersModalOpen || !m_searchDeleteTarget.empty() ||
           m_fullscreen || m_watch.menu != PlayerMenu::None || m_sheet.kind != Sheet::None ||
           !m_stack.empty() || m_tab != Tab::Home || m_mini.watch.has_value();
}

void App::goBack() {
        if (m_languageConfirmOpen) {
        m_languageConfirmOpen = false;
        return;
    }

    if (m_appearanceConfirmOpen) {
    m_appearanceConfirmOpen = false;
    return;
  }
    if (m_accentDialogOpen) {
        m_accentDialogOpen = false;
        return;
    }
    if (m_fontDialogOpen) {
        m_fontDialogOpen = false;
        return;
    }
    if (m_ambientDialogOpen) {
        m_ambientDialogOpen = false;
        return;
    }
    if (m_miniStyleDialogOpen) {
        m_miniStyleDialogOpen = false;
        return;
    }
    if (m_seekStepDialogOpen) {
        m_seekStepDialogOpen = false;
        return;
    }
   if (m_appearanceDialogOpen) {
    m_appearanceDialogOpen = false;
    return;
 }
    
    if (!m_stack.empty() && m_stack.back().route == Route::Search && m_searchTyping &&
        !m_stack.back().argument.empty()) {
        m_searchTyping = false;
        ImGui::ClearActiveID();
        return;
    }
    if (!m_searchDeleteTarget.empty()) {
        m_searchDeleteTarget.clear();
        return;
    }
    if (m_searchFiltersModalOpen) {
        if (m_searchFilterDropdown >= 0) {
            m_searchFilterDropdown = -1;
        } else {
            m_searchFiltersModalOpen = false;
        }
        return;
    }
    if (m_locationDialogOpen) {
        m_locationDialogOpen = false;
        return;
    }
    if (m_languageDialogOpen) {
        m_languageDialogOpen = false;
        m_langScrollIdle = 99.0f;
        m_langLastOffset = 0.0f;
        return;
    }
    if (m_watch.menu != PlayerMenu::None) {
        switch (m_watch.menu) {
        case PlayerMenu::Translations:
            m_watch.menu = PlayerMenu::Subtitles;
            break;
        case PlayerMenu::Quality:
        case PlayerMenu::AudioTrack:
        case PlayerMenu::Speed:
            m_watch.menu = PlayerMenu::Settings;
            break;
        default:
            m_watch.menu = PlayerMenu::None;
            break;
        }
        m_watch.menuScroller.reset();
        return;
    }
    if (m_fullscreen) {
        setFullscreen(false);
        return;
    }
    if (m_sheet.kind != Sheet::None) {
        if (m_watch.replies && m_sheet.kind == Sheet::Comments) {
            m_watch.replies.reset();
            m_watch.replyParent.reset();
        } else if (m_save.creating && m_sheet.kind == Sheet::Save) {
            m_save.creating = false;
            ImGui::ClearActiveID();
        } else {
            closeSheet();
        }
        return;
    }
    if (m_stack.empty()) {
        if (m_tab == Tab::Home && m_mini.watch) {
            closeMiniPlayer();
            return;
        }
        selectTab(Tab::Home);
        return;
    }
    if (const auto& post = m_stack.back().post; post && post->replies) {
        post->replies.reset();
        return;
    }
    switch (m_stack.back().route) {
    case Route::Watch: {
        // Like the official app, leaving the watch page keeps the video in the mini player.
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        minimizeVideo({0, m_insets.top},
                      {display.x, m_insets.top + display.x * theme::kAspect16x9});
        return;
    }
    case Route::SignIn:
        m_signIn.cancelled->store(true);
        break;
    default:
        break;
    }
    m_stack.pop_back();
}

void App::selectTab(Tab tab) {
    while (!m_stack.empty()) {
        goBack();
    }
    if (tab == m_tab) {
        m_tabFeeds[std::to_underlying(tab)]->scroller.reset(); // Re-tap scrolls to top.
    } else {
        m_tabShownAt = now();
        if (m_tab == Tab::Shorts) {
            closeVideo();
            m_player.closeStandby();
            m_shorts.playing.clear();
            m_shorts.standby.clear();
        }
    }
    m_tab = tab;
}

void App::push(Screen screen) {
    screen.openedAt = now();
    m_sheet = SheetState{};
    m_stack.push_back(std::move(screen));
}

void App::later(std::function<void()> action) {
    m_tasks.post(std::move(action));
}

void App::openItem(Item item, VideoSource source) {
    switch (item.kind) {
    case ItemKind::Video:
    case ItemKind::Short:
    case ItemKind::Live:
        if (!source.isQueue && !m_stack.empty() && m_stack.back().route == Route::Playlist &&
            source.feed == m_stack.back().feed) {
            source.isQueue = true;
            source.isMix = innertube::isMix(m_stack.back().argument);
            source.title = m_stack.back().title;
            source.playlistId = m_stack.back().argument;
        }
        openVideo(item, std::move(source));
        break;
    case ItemKind::Playlist: {
        if (innertube::isMix(item.id)) {
            openMix(item.id, item.title);
            break;
        }
        Screen screen{.route = Route::Playlist, .argument = item.id, .title = item.title};
        load(screen.feed, [this, id = item.id] { return m_api.playlist(id); });
        push(std::move(screen));
        break;
    }
    case ItemKind::Channel:
        openChannel(item.id, item.title);
        break;
    }
}

void App::stopFeedPreview() {
    m_previewFetchingId.clear();
    if (!m_previewVideoId.empty() || m_previewPlayer.state() != media::PlayerState::Idle) {
        if (m_previewSurface) {
            m_previewSurface->release();
        }
        m_previewPlayer.close();
        m_previewVideoId.clear();
    }
}

void App::openVideo(Item item, VideoSource source, bool recordHistory) {
    stopFeedPreview();
    closeMiniPlayer();
    const bool sameQueue = m_watch.source.feed && m_watch.source.feed == source.feed;
    const bool keepQueueSheet = sameQueue && m_sheet.kind == Sheet::Queue;
    const auto prevRepeat = sameQueue ? m_watch.queueRepeat : WatchState::QueueRepeat::Off;
    Scroller prevQueueScroller = sameQueue ? m_watch.queueScroller : Scroller{};
    if (!m_stack.empty() && m_stack.back().route == Route::Watch) {
        if (recordHistory) {
            m_watchHistory.emplace_back(m_watch.item, m_watch.source);
        }
        closeVideo();
        if (!keepQueueSheet) {
            m_stack.pop_back();
        }
    }
    const std::string id = item.id;
    if (m_sheet.kind == Sheet::Queue && !source.isQueue) {
        m_sheet = SheetState{};
    }
    m_watch = WatchState{.item = std::move(item), .source = std::move(source)};
    m_player.setVideoHidden(!m_onScreen);
    m_watch.queueRepeat = prevRepeat;
    m_watch.queueScroller = prevQueueScroller;
    // Immediately move/prepend the opened video to the front of the local History shelf.
    if (m_session.signedIn() && !m_watch.item.id.empty() && m_watch.item.kind == ItemKind::Video) {
        auto& historyItems = m_historyShelf->page.items;
        std::erase_if(historyItems,
                      [&](const Item& existing) { return existing.id == m_watch.item.id; });
        historyItems.insert(historyItems.begin(), m_watch.item);
        m_historyShelf->loaded = true;
    }
    if (auto local = m_downloads->localCaptions(id)) {
        m_subtitles->openLocal(id, std::move(*local));
    } else {
        m_subtitles->open(id);
    }

    if (keepQueueSheet && !m_stack.empty() && m_stack.back().route == Route::Watch) {
        m_stack.back().argument = id;
        m_stack.back().feed = std::make_shared<Feed>();
        load(m_stack.back().feed, [this, id] { return fetchWatch(id); });
    } else {
        Screen screen{.route = Route::Watch, .argument = id};
        // One `next` request yields both the page details and the related videos.
        load(screen.feed, [this, id] { return fetchWatch(id); });
        push(std::move(screen));
    }
    m_player.closeStandby(); // Only Shorts preload.
    m_shorts.standby.clear();
    startPlayback(id);
}

void App::openMix(const std::string& playlistId, std::string title) {
    // Its first video plays with the mix as the list it came from, so "next" and autoplay go on
    // through the mix.
    m_tasks.run([this, playlistId, title = std::move(title)]() mutable {
        auto queue = m_api.mix(playlistId);
        m_tasks.post([this, playlistId, title = std::move(title), queue = std::move(queue)]() mutable {
            if (!queue) {
                showToast(friendlyError(queue.error().message));
                return;
            }
            auto feed = std::make_shared<Feed>();
            feed->loaded = true;
            feed->page = std::move(*queue);
            openVideo(feed->page.items.front(),
                      VideoSource{.feed = feed,
                                  .index = 0,
                                  .isQueue = true,
                                  .isMix = true,
                                  .title = title.empty() ? std::string(tr(Text::MixDefaultTitle))
                                                         : std::move(title),
                                  .playlistId = playlistId});
            openSheet(Sheet::Queue);
        });
    });
}

Result<innertube::Page> App::fetchWatch(const std::string& videoId) {
    auto watch = m_api.watch(videoId);
    if (!watch) {
        return std::unexpected(watch.error());
    }
    auto related = std::move(watch->related);
    m_tasks.post([this, videoId, watch = std::move(*watch)]() mutable {
        applyWatch(videoId, std::move(watch));
    });
    return related;
}

void App::applyWatch(const std::string& videoId, innertube::Watch watch) {
    if (m_watch.item.id != videoId) {
        return;
    }
    m_avatars->remember(watch.channel.id, watch.channel.avatar);
    m_avatars->remember(videoId, watch.channel.avatar);
    if (!watch.channel.name.empty() && !watch.channel.avatar.empty()) {
        std::string nKey = "n:" + watch.channel.name;
        for (char& ch : nKey) {
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') ch = '_';
        }
        m_avatars->remember(nKey, watch.channel.avatar);
    }
    m_watch.comments = std::make_shared<CommentList>();
    loadComments(m_watch.comments, watch.commentsToken);
    m_watch.info = std::move(watch);
    m_watch.voteLikes.reset();
    m_watch.voteDislikes.reset();
    m_tasks.run([this, videoId] {
        auto counts = m_api.voteCounts(videoId);
        if (!counts) {
            return;
        }
        m_tasks.post([this, videoId, counts = *counts] {
            if (m_watch.item.id != videoId) {
                return;
            }
            if (counts.likes >= 0) {
                m_watch.voteLikes = counts.likes;
            }
            if (counts.dislikes >= 0) {
                m_watch.voteDislikes = counts.dislikes;
            }
        });
    });
}

void App::loadStoryboard(const std::string& videoId) {
    m_tasks.run([this, videoId] {
        auto storyboard = m_api.storyboard(videoId);
        if (!storyboard) {
            return; // Scrubbing then shows the time alone.
        }
        m_tasks.post([this, videoId, storyboard = std::move(*storyboard)]() mutable {
            if (m_watch.item.id == videoId) {
                m_watch.storyboard = std::move(storyboard);
            }
        });
    });
}

std::size_t App::chapterAt(std::int64_t timeMs) const {
    if (!m_watch.info) {
        return 0;
    }
    const auto& chapters = m_watch.info->chapters;
    const auto after = std::ranges::upper_bound(chapters, timeMs, {}, &innertube::Chapter::startMs);
    return after == chapters.begin() ? 0 : static_cast<std::size_t>(after - chapters.begin() - 1);
}

void App::drawScrubPreview(Frame& frame, ImVec2 min, ImVec2 max, std::int64_t timeMs, float barY,
                           std::string_view label) {
    const Canvas& c = frame.canvas;
    // The largest frames: they are stretched over the whole player.
    auto preview = innertube::storyboardFrame(m_watch.storyboard, std::numeric_limits<int>::max(),
                                              timeMs, m_player.durationUs() / 1000);
    const Texture* sheet = preview ? m_thumbnails->get(preview->url, preview->sheetWidth) : nullptr;
    if (sheet) {
        m_watch.shownPreview = preview;
    } else if (m_watch.shownPreview) {
        preview = m_watch.shownPreview;
        sheet = m_thumbnails->get(preview->url, preview->sheetWidth);
        frame.animating = true; // Until the wanted sheet arrives.
    }
    if (preview && sheet) {
        const float aspect =
            static_cast<float>(preview->width) / static_cast<float>(preview->height);
        float width = max.x - min.x;
        float height = width / aspect;
        if (height > max.y - min.y) {
            height = max.y - min.y;
            width = height * aspect;
        }
        const ImVec2 at{(min.x + max.x - width) * 0.5f, (min.y + max.y - height) * 0.5f};
        const auto u = [&](int x) {
            return static_cast<float>(x) / static_cast<float>(sheet->width);
        };
        const auto v = [&](int y) {
            return static_cast<float>(y) / static_cast<float>(sheet->height);
        };
        c.rect(min, max, IM_COL32_BLACK);
        c.list()->AddImage(sheet->ref(), at, {at.x + width, at.y + height},
                           {u(preview->x), v(preview->y)},
                           {u(preview->x + preview->width), v(preview->y + preview->height)});
    }
    c.rect(min, max, kScrubDim);

    const std::string time = label.empty() ? pillTime(timeMs) : std::string(label);
    const Canvas medium = c.with(Weight::Medium);
    const ImVec2 extent = medium.measure(kTimePillSize, time);
    const float width = extent.x + c.dp(kTimePillPadding) * 2;
    const ImVec2 pillMin{(min.x + max.x - width) * 0.5f,
                         barY - c.dp(kTimePillGap) - c.dp(kTimePillHeight)};
    const ImVec2 pillMax{pillMin.x + width, pillMin.y + c.dp(kTimePillHeight)};
    c.list()->AddRectFilled(pillMin, pillMax, kTimePill, c.dp(kTimePillHeight) * 0.5f);
    medium.text(
        {pillMin.x + c.dp(kTimePillPadding), pillMin.y + (c.dp(kTimePillHeight) - extent.y) * 0.5f},
        kTimePillSize, theme::kTextPrimary, time);
    if (m_watch.info && !m_watch.info->chapters.empty()) {
        const float gutter = c.dp(theme::kGutter);
        medium.line(
            {min.x + gutter, pillMin.y - c.dp(kChapterTitleGap) - c.lineHeight(theme::kBodySize)},
            max.x - min.x - gutter * 2, theme::kBodySize, theme::kTextPrimary,
            m_watch.info->chapters[chapterAt(timeMs)].title, TextAlign::Center);
    }
}

void App::drawFineSeek(Frame& frame, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    ImDrawList* list = c.list();
    const std::int64_t durationMs = m_player.durationUs() / 1000;
    const float size = c.dp(kFilmstripFrame);
    const int sizePx = static_cast<int>(size);
    std::int64_t stepMs = innertube::storyboardInterval(m_watch.storyboard, sizePx, durationMs);
    if (stepMs <= 0) {
        stepMs = kFineFrameMs;
    }
    c.rect(min, max, theme::kScrim);

    // Frame k shows [k, k + 1) steps; the strip moves so the line marks m_watch.fineMs.
    const float centreX = (min.x + max.x) * 0.5f;
    const float top = max.y - c.dp(kFilmstripMargin) - size;
    const float offset = static_cast<float>(m_watch.fineMs) / static_cast<float>(stepMs);
    const auto first = static_cast<std::int64_t>(std::floor(offset - (centreX - min.x) / size));
    const auto last = static_cast<std::int64_t>(std::ceil(offset + (max.x - centreX) / size));
    list->PushClipRect({min.x, top}, {max.x, top + size}, true);
    for (std::int64_t k = std::max<std::int64_t>(first, 0); k <= last && k * stepMs < durationMs;
         ++k) {
        const float x = centreX + (static_cast<float>(k) - offset) * size;
        const ImVec2 at{x, top};
        const ImVec2 to{x + size, top + size};
        const auto preview =
            innertube::storyboardFrame(m_watch.storyboard, sizePx, k * stepMs, durationMs);
        const Texture* sheet =
            preview ? m_thumbnails->get(preview->url, preview->sheetWidth) : nullptr;
        if (!sheet) {
            c.rect(at, to, theme::kPlaceholder);
            frame.animating |= preview.has_value(); // Until the sheet arrives.
            continue;
        }
        // Square frames: the middle of each 16:9 cell.
        const int crop = std::min(preview->width, preview->height);
        const auto u = [&](int px) {
            return static_cast<float>(px) / static_cast<float>(sheet->width);
        };
        const auto v = [&](int px) {
            return static_cast<float>(px) / static_cast<float>(sheet->height);
        };
        const int left = preview->x + (preview->width - crop) / 2;
        const int upper = preview->y + (preview->height - crop) / 2;
        list->AddImage(sheet->ref(), at, to, {u(left), v(upper)},
                       {u(left + crop), v(upper + crop)});
    }
    list->PopClipRect();
    const float line = c.dp(kFilmstripLine);
    c.rect({centreX - line * 0.5f, top}, {centreX + line * 0.5f, top + size}, IM_COL32_WHITE);

    // The time, then play, centred above the strip; close in the corner.
    const std::string time = pillTime(m_watch.fineMs);
    const ImVec2 extent = c.measure(kTimePillSize, time);
    const float timeHeight = c.lineHeight(kTimePillSize) + c.dp(kFineTimePaddingY) * 2;
    const ImVec2 timeMin{centreX - extent.x * 0.5f - c.dp(kFineTimePaddingX),
                         top - c.dp(kFineSpacing) - timeHeight};
    const ImVec2 timeMax{centreX + extent.x * 0.5f + c.dp(kFineTimePaddingX),
                         timeMin.y + timeHeight};
    c.rect(timeMin, timeMax, theme::kOverlayButton, c.dp(theme::kPillRadius));
    c.text({timeMin.x + c.dp(kFineTimePaddingX), timeMin.y + c.dp(kFineTimePaddingY)},
           kTimePillSize, theme::kTextPrimary, time);
    const float radius = c.dp(kFinePlayButton) * 0.5f;
    const ImVec2 play{centreX, timeMin.y - c.dp(kFineSpacing) - radius};
    list->AddCircleFilled(play, radius, theme::kOverlayButton);
    c.icon(Icon::Play, play, theme::kIconSize, theme::kTextPrimary);
    if (frame.touch.tapped({play.x - radius, play.y - radius},
                           {play.x + radius, play.y + radius})) {
        closeFineSeek(true);
    } else if (iconButton(frame, Icon::Close,
                          {max.x - c.dp(theme::kTopBarHeight) * 0.5f,
                           min.y + c.dp(theme::kTopBarHeight) * 0.5f},
                          theme::kTextPrimary)) {
        closeFineSeek(m_watch.fineResume);
    }
}

void App::closeFineSeek(bool play) {
    m_watch.fine = false;
    m_player.setPaused(!play);
    m_watch.controlsShownAt = now();
}

void App::startPlayback(const std::string& videoId) {
    loadStoryboard(videoId);

    // Downloaded videos play from disk, with or without a connection.
    if (auto local = m_downloads->localPlayer(videoId)) {
        m_watch.details = local->details;
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        m_player.open(std::move(*local), static_cast<int>(std::min(display.x, display.y)));
        return;
    }

    m_tasks.run([this, id = videoId, cookies = m_youtubeCookies,
                 signedIn = m_session.signedIn()] {
        auto player = m_api.player(id, cookies);
        const bool needAuthTracking = player && (!cookies.empty() || signedIn);
        std::string cpn;
        if (needAuthTracking) {
            cpn = player->cpn;
            // Clear fallback URLs so the first ping waits for the authenticated ones
            // fetched in parallel below (without blocking video startup).
            player->playbackTrackingUrl.clear();
            player->watchtimeTrackingUrl.clear();
        }

        m_tasks.post([this, id, needAuthTracking, cpn, cookies,
                      player = std::move(player)] {
            if (m_watch.item.id != id) {
                return;
            }

            if (!player) {
                m_watch.error = player.error().message;
                return;
            }

            beginPlayback(std::move(*player));

            if (needAuthTracking) {
                const std::uint64_t generation = m_trackingGeneration;
                m_tasks.run([this, id, generation, cpn, cookies] {
                    auto tracking = m_api.playbackTracking(id, cpn, cookies);
                    m_tasks.post([this, id, generation, tracking = std::move(tracking)] {
                        if (m_watch.item.id != id || generation != m_trackingGeneration) {
                            return;
                        }
                        if (tracking) {
                            m_playbackTrackingUrl = std::move(tracking->playbackTrackingUrl);
                            m_watchtimeTrackingUrl = std::move(tracking->watchtimeTrackingUrl);
                            m_lastTrackingAt = 0.0;
                            __android_log_print(ANDROID_LOG_INFO, "SlopTubeTracking",
                                                "Using authenticated (%s) tracking URLs (async)",
                                                m_youtubeCookies.empty() ? "TV" : "MWEB+Cookies");
                        } else {
                            __android_log_print(ANDROID_LOG_ERROR, "SlopTubeTracking",
                                                "Authenticated tracking URLs failed: %s",
                                                tracking.error().message.c_str());
                        }
                    });
                });
            }
        });
    });
}

void App::beginPlayback(innertube::Player player) {
    ++m_trackingGeneration;
    
    m_watch.details = player.details;

    // Save YouTube playback tracking data before moving the player.
    m_playbackTrackingUrl = std::move(player.playbackTrackingUrl);
    m_watchtimeTrackingUrl = std::move(player.watchtimeTrackingUrl);
    m_atrUrl = std::move(player.atrUrl);

    const auto logParameterNames = [](const char* label, const std::string& url) {
        std::string names;
        const auto query = url.find('?');

        if (query == std::string::npos) {
            __android_log_print(ANDROID_LOG_INFO, "SlopTubeTracking",
                                "%s: NO QUERY", label);
            return;
        }

        std::string_view remaining(url.data() + query + 1, url.size() - query - 1);

        while (!remaining.empty()) {
            const auto end = remaining.find('&');
            const auto item = remaining.substr(0, end);
            const auto equals = item.find('=');
            const auto name = item.substr(0, equals);

            if (!names.empty()) names += ", ";
            names += name;

            if (end == std::string_view::npos) break;
            remaining.remove_prefix(end + 1);
        }

        __android_log_print(ANDROID_LOG_INFO, "SlopTubeTracking",
                            "%s PARAMS: %s", label, names.c_str());
    };

    logParameterNames("PLAYBACK", m_playbackTrackingUrl);
    logParameterNames("WATCHTIME", m_watchtimeTrackingUrl);

    logParameterNames("ATR", m_atrUrl);

    __android_log_print(
    ANDROID_LOG_INFO,
    "SlopTubeTracking",
    "ATR URL: %s",
    m_atrUrl.empty() ? "EMPTY" : "PRESENT");

    m_trackingDurationSeconds = player.details.durationSeconds;
    m_trackingCpn = std::move(player.cpn);

    m_lastTrackedPositionSeconds = 0;
    m_lastTrackingAt = 0;

    m_trackingPending = false;
    m_trackingSent = false;
    m_trackingFinalSent = false;
    m_wasPlayingForTracking = false;


    std::int64_t resumeSeconds = 0;
    const std::int64_t durationSec = m_trackingDurationSeconds;
    if (durationSec > 0 && m_watch.item.kind == innertube::ItemKind::Video &&
        !m_watch.item.id.empty()) {
        if (const auto it = m_watchProgress.find(m_watch.item.id); it != m_watchProgress.end()) {
            resumeSeconds = it->second.positionSeconds;
        }
        if (resumeSeconds <= 0 && m_watch.item.resumeSeconds > 0) {
            resumeSeconds = m_watch.item.resumeSeconds;
        }
        if (resumeSeconds <= 0 && m_watch.item.watchProgress > 0.0f &&
            m_watch.item.watchProgress < 0.98f) {
            resumeSeconds = static_cast<std::int64_t>(
                static_cast<double>(m_watch.item.watchProgress) * static_cast<double>(durationSec));
        }
    }

    m_player.setLiveRefresher(
        [this, cookies = m_youtubeCookies](std::string_view vid) -> std::optional<innertube::Player> {
            auto res = m_api.player(vid, cookies);
            if (!res) {
                return std::nullopt;
            }
            return std::move(*res);
        });
    m_player.open(std::move(player), screenLines());
    if (m_player.qualities().empty()) {
        m_watch.error = tr(Text::PlaybackFailed);
    } else if (resumeSeconds >= 5 && durationSec > 10 && resumeSeconds < durationSec - 5) {
        m_player.seek(resumeSeconds * 1'000'000LL);
    }
}



void App::loadWatchProgress() {
    auto text = readText(m_platform.dataDirectory() / "watch_progress.txt");
    if (!text) {
        return;
    }
    for (const auto lineRange : std::views::split(*text, '\n')) {
        std::string_view line(lineRange.begin(), lineRange.end());
        if (line.empty()) {
            continue;
        }
        const auto tab1 = line.find('\t');
        if (tab1 == std::string_view::npos) {
            continue;
        }
        const auto tab2 = line.find('\t', tab1 + 1);
        if (tab2 == std::string_view::npos) {
            continue;
        }
        const std::string_view id = line.substr(0, tab1);
        const std::string_view posSv = line.substr(tab1 + 1, tab2 - tab1 - 1);
        const std::string_view durSv = line.substr(tab2 + 1);
        std::int64_t pos = 0;
        std::int64_t dur = 0;
        const auto [p1, ec1] = std::from_chars(posSv.data(), posSv.data() + posSv.size(), pos);
        const auto [p2, ec2] = std::from_chars(durSv.data(), durSv.data() + durSv.size(), dur);
        if (ec1 == std::errc{} && ec2 == std::errc{} && !id.empty() && dur > 0 && pos > 0) {
            pos = std::clamp<std::int64_t>(pos, 0, dur);
            std::string key(id);
            m_watchProgress[key] = {.positionSeconds = pos, .durationSeconds = dur};
            m_watchProgressFractions[key] =
                std::clamp(static_cast<float>(pos) / static_cast<float>(dur), 0.0f, 1.0f);
            m_watchProgressOrder.push_back(std::move(key));
        }
    }
}

void App::persistWatchProgress() {
    std::ofstream out(m_platform.dataDirectory() / "watch_progress.txt", std::ios::trunc);
    if (!out) {
        return;
    }
    for (const std::string& id : m_watchProgressOrder) {
        if (const auto it = m_watchProgress.find(id); it != m_watchProgress.end()) {
            out << id << '\t' << it->second.positionSeconds << '\t' << it->second.durationSeconds
                << '\n';
        }
    }
}

void App::recordWatchProgress(std::string_view videoId, std::int64_t positionSeconds,
                              std::int64_t durationSeconds, bool saveDisk) {
    if (videoId.empty() || durationSeconds <= 0) {
        return;
    }
    positionSeconds = std::clamp<std::int64_t>(positionSeconds, 0, durationSeconds);
    std::string key(videoId);
    if (positionSeconds < 5 && !m_watchProgress.contains(key)) {
        return;
    }
    if (positionSeconds >= durationSeconds - 5) {
        positionSeconds = durationSeconds;
    }
    m_watchProgress[key] = {.positionSeconds = positionSeconds, .durationSeconds = durationSeconds};
    m_watchProgressFractions[key] =
        std::clamp(static_cast<float>(positionSeconds) / static_cast<float>(durationSeconds),
                   0.0f, 1.0f);

    if (const auto it = std::ranges::find(m_watchProgressOrder, key);
        it != m_watchProgressOrder.end()) {
        m_watchProgressOrder.erase(it);
    }
    m_watchProgressOrder.push_back(std::move(key));
    constexpr std::size_t kMaxWatchProgressEntries = 500;
    while (m_watchProgressOrder.size() > kMaxWatchProgressEntries) {
        m_watchProgress.erase(m_watchProgressOrder.front());
        m_watchProgressFractions.erase(m_watchProgressOrder.front());
        m_watchProgressOrder.erase(m_watchProgressOrder.begin());
    }
    if (saveDisk) {
        persistWatchProgress();
    }
}

void App::trackPlayback() {
    const auto state = m_player.state();
    const bool playing = state == media::PlayerState::Playing;
    const bool paused = state == media::PlayerState::Paused;
    const bool ended = state == media::PlayerState::Ended;
    const bool justPaused = paused && m_wasPlayingForTracking;

    m_wasPlayingForTracking = playing;

    if (!m_watch.item.id.empty() && m_watch.item.kind == innertube::ItemKind::Video &&
        m_trackingDurationSeconds > 0 && (playing || justPaused || ended)) {
        const double t = now();
        if (justPaused || ended || t - m_lastWatchProgressAt >= 2.0) {
            m_lastWatchProgressAt = t;
            const std::int64_t pos =
                ended ? m_trackingDurationSeconds
                      : std::max<std::int64_t>(0, m_player.positionUs() / 1'000'000);
            const bool saveDisk = justPaused || ended || (t - m_lastWatchProgressSavedAt >= 10.0);
            if (saveDisk) {
                m_lastWatchProgressSavedAt = t;
            }
            recordWatchProgress(m_watch.item.id, pos, m_trackingDurationSeconds, saveDisk);
        }
    }

    if (m_trackingPending) {
        return;
    }

    if (!playing && !justPaused && !(ended && !m_trackingFinalSent)) {
        return;
    }

    if (m_playbackTrackingUrl.empty() ||
        m_trackingCpn.empty() ||
        (!m_session.signedIn() && m_youtubeCookies.empty())) {
        return;
    }

    const double currentTime = now();

    if (!ended &&
        !justPaused &&
        m_lastTrackingAt > 0 &&
        currentTime - m_lastTrackingAt < 15.0) {
        return;
    }

    const std::int64_t duration = m_trackingDurationSeconds;
    const std::int64_t position = ended
        ? duration
        : std::max<std::int64_t>(0, m_player.positionUs() / 1'000'000);
    const std::int64_t startPosition = m_lastTrackedPositionSeconds;
    const bool sendPlayback = !m_trackingSent;

    m_lastTrackingAt = currentTime;
    m_trackingPending = true;

    const std::uint64_t generation = m_trackingGeneration;
    const std::string playbackUrl = m_playbackTrackingUrl;
    const std::string watchtimeUrl = m_watchtimeTrackingUrl;
    const std::string cpn = m_trackingCpn;
    const std::string youtubeCookies = m_youtubeCookies;

    m_tasks.run([this, playbackUrl, watchtimeUrl, cpn, youtubeCookies, duration,
                 startPosition, position, ended, justPaused, sendPlayback, generation] {
        auto result = m_api.trackPlayback(
            playbackUrl,
            watchtimeUrl,
            cpn,
            duration,
            startPosition,
            position,
            youtubeCookies,
            sendPlayback,
            justPaused);

        const bool success = static_cast<bool>(result);
        const std::string error = success ? std::string{} : result.error().message;

        m_tasks.post([this, success, error, startPosition, position, ended,
                      sendPlayback, generation] {
            if (generation != m_trackingGeneration) {
                return;
            }

            m_trackingPending = false;

            if (success) {
                m_lastTrackedPositionSeconds =
                    std::max(m_lastTrackedPositionSeconds, position);
                if (sendPlayback) {
                    m_trackingSent = true;
                }
                if (ended) {
                    m_trackingFinalSent = true;
                }
            }

            __android_log_print(
                success ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR,
                "SlopTubeTracking",
                "RESULT: %s start=%lld position=%lld %s",
                success ? "SUCCESS" : "FAILED",
                static_cast<long long>(startPosition),
                static_cast<long long>(position),
                error.c_str());
        });
    });
}

void App::flushPlaybackTracking(bool isPaused) {
    if (m_playbackTrackingUrl.empty() ||
        m_trackingCpn.empty() ||
        (!m_session.signedIn() && m_youtubeCookies.empty())) {
        return;
    }

    const std::int64_t duration = m_trackingDurationSeconds;
    const std::int64_t position =
        std::max<std::int64_t>(0, m_player.positionUs() / 1'000'000);
    const std::int64_t startPosition = m_lastTrackedPositionSeconds;
    const bool sendPlayback = !m_trackingSent;

    if (!sendPlayback && startPosition >= position) {
        return;
    }

    const std::string playbackUrl = m_playbackTrackingUrl;
    const std::string watchtimeUrl = m_watchtimeTrackingUrl;
    const std::string cpn = m_trackingCpn;
    const std::string youtubeCookies = m_youtubeCookies;

    m_tasks.run([this, playbackUrl, watchtimeUrl, cpn, youtubeCookies, duration,
                 startPosition, position, sendPlayback, isPaused] {
        auto result = m_api.trackPlayback(
            playbackUrl,
            watchtimeUrl,
            cpn,
            duration,
            startPosition,
            position,
            youtubeCookies,
            sendPlayback,
            isPaused);
        if (!result) {
            __android_log_print(
                ANDROID_LOG_ERROR,
                "SlopTubeTracking",
                "FLUSH FAILED: %s",
                result.error().message.c_str());
        }
    });
}

int App::screenLines() const {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    return static_cast<int>(std::min(display.x, display.y));
}

void App::playPrevious() {
    if (m_watchHistory.empty()) {
        return;
    }
    auto [item, source] = std::move(m_watchHistory.back());
    m_watchHistory.pop_back();
    openVideo(std::move(item), std::move(source), false);
}

std::optional<std::pair<Item, VideoSource>> App::nextVideo() const {
    const auto firstPlayable =
        [&](const std::shared_ptr<Feed>& feed,
            std::size_t from) -> std::optional<std::pair<Item, VideoSource>> {
        const auto& items = feed->page.items;
        for (std::size_t index = from; index < items.size(); ++index) {
            const Item& item = items[index];
            if ((item.kind == ItemKind::Video || item.kind == ItemKind::Live) &&
                item.id != m_watch.item.id) {
                VideoSource src{.feed = feed, .index = index};
                if (feed == m_watch.source.feed && m_watch.source.isQueue) {
                    src.isQueue = true;
                    src.isMix = m_watch.source.isMix;
                    src.title = m_watch.source.title;
                    src.playlistId = m_watch.source.playlistId;
                }
                return std::pair{item, std::move(src)};
            }
        }
        return std::nullopt;
    };
    if (const auto& feed = m_watch.source.feed) {
        // The list may have been reloaded since; find the video again by id.
        const auto& items = feed->page.items;
        std::size_t index = m_watch.source.index;
        if (index >= items.size() || items[index].id != m_watch.item.id) {
            const auto found = std::ranges::find(items, m_watch.item.id, &Item::id);
            index = static_cast<std::size_t>(found - items.begin());
        }
        if (index < items.size()) {
            if (auto next = firstPlayable(feed, index + 1)) {
                return next;
            }
            if (m_watch.source.isQueue && m_watch.queueRepeat == WatchState::QueueRepeat::All) {
                if (auto wrapped = firstPlayable(feed, 0)) {
                    return wrapped;
                }
            }
        }
    }
    if (!m_stack.empty() && m_stack.back().route == Route::Watch) {
        return firstPlayable(m_stack.back().feed, 0); // Related videos.
    }
    return std::nullopt;
}

void App::closeVideo(bool keepSession) {
    if (!m_watch.item.id.empty() && m_watch.item.kind == innertube::ItemKind::Video &&
        m_trackingDurationSeconds > 0) {
        const std::int64_t pos =
            m_player.state() == media::PlayerState::Ended
                ? m_trackingDurationSeconds
                : std::max<std::int64_t>(0, m_player.positionUs() / 1'000'000);
        recordWatchProgress(m_watch.item.id, pos, m_trackingDurationSeconds, true);
    }
    flushPlaybackTracking(true);
    ++m_trackingGeneration;
    m_trackingPending = false;
    m_trackingSent = false;
    m_trackingFinalSent = false;
    m_wasPlayingForTracking = false;
    m_lastTrackedPositionSeconds = 0;
    m_lastTrackingAt = 0;
    m_playbackTrackingUrl.clear();
    m_watchtimeTrackingUrl.clear();
    m_trackingCpn.clear();

    m_mini.watch.reset();
    m_subtitles->close();
    m_speedHeld = false;
    m_player.setSpeed(m_speed);
    m_watch.item.id.clear(); // Drops stream and metadata results still in flight.
    m_videoSurface->release();
    if (!keepSession) {
        m_player.close();
    }
}

void App::beginSignIn() {
    m_signIn.cancelled->store(true);
    m_signIn = SignInState{};
    push(Screen{.route = Route::SignIn});

    m_tasks.run([this, cancelled = m_signIn.cancelled] {
        auto code = m_session.beginSignIn();
        if (!code) {
            m_tasks.post([this, cancelled] {
                if (!cancelled->load()) {
                    m_signIn.failed = true;
                }
            });
            return;
        }
        m_tasks.post([this, cancelled, code = *code] {
            if (!cancelled->load()) {
                m_signIn.code = code;
            }
        });

        auto interval = code->pollInterval;
        while (!cancelled->load()) {
            std::this_thread::sleep_for(interval);
            const auto state = m_session.pollSignIn(*code);
            if (!state || *state == auth::PollState::Pending) {
                continue;
            }
            if (*state == auth::PollState::SlowDown) {
                interval *= 2;
                continue;
            }
            const bool authorized = *state == auth::PollState::Authorized;
            m_tasks.post([this, cancelled, authorized] {
                if (cancelled->load()) {
                    return;
                }
                if (authorized) {
                    onSignedIn();
                } else {
                    m_signIn.failed = true;
                }
            });
            return;
        }
    });
}

void App::onSignedIn() {
    syncSearchHistory(true);
    m_signIn.cancelled->store(true);
    if (!m_stack.empty() && m_stack.back().route == Route::SignIn) {
        m_stack.pop_back();
    }
    reloadAccountFeeds();
    refreshProfile();
    syncSearchHistory(true);
    selectTab(Tab::Home);
}

void App::reloadAccountFeeds() {
    for (auto& feed : m_tabFeeds) {
        feed = std::make_shared<Feed>();
    }
    m_historyShelf = std::make_shared<Feed>();
    m_historyShelf->scroller = Scroller(Axis::Horizontal);
    m_shorts = ShortsState{};
    m_posts = std::make_shared<PostFeed>();
    const bool signedIn = m_session.signedIn();
    // Home first: the launch animation waits for it.
    if (signedIn) {
        for (const auto& [tab, source] : kTabFeedSources) {
            load(m_tabFeeds[std::to_underlying(tab)],
                 [this, source, cookies = m_youtubeCookies] {
                     return m_api.feed(source, cookies);
                 });
        }
    }
    load(m_tabFeeds[std::to_underlying(Tab::Shorts)],
         [this, cookies = m_youtubeCookies] { return m_api.shorts(cookies); });
    if (!signedIn) {
        return;
    }
    load(m_historyShelf, [this] { return m_api.feed(innertube::Feed::History); });
}

// --- Data ---------------------------------------------------------------------------------------

void App::load(const std::shared_ptr<Feed>& feed, PageRequest request) {
    if (!feed->request) {
        feed->request = request; // Only the first page's request is replayed on retry.
    }
    feed->loading = true;
    feed->error.clear();
    const bool wasRefreshing = feed->refreshing;
    const bool append = !wasRefreshing && feed->loaded && !feed->page.items.empty();
    m_tasks.run([this, target = std::weak_ptr(feed), request = std::move(request), append] {
        auto result = request();
        if (!result) {
            // One silent retry after a short pause absorbs brief Wi-Fi or server hiccups.
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            result = request();
        }
        m_tasks.post([this, target, append, result = std::move(result)]() mutable {
            const auto feed = target.lock();
            if (!feed) {
                return;
            }
            const bool finishedRefresh = feed->refreshing;
            feed->loading = false;
            feed->refreshing = false;
            feed->loaded = true;
            if (finishedRefresh) {
                feed->scroller.setOffset(0.0f);
            }
            const bool isHome = (feed == m_tabFeeds[std::to_underlying(Tab::Home)]);
            auto ensureChipStateSize = [&]() {
                if (g_homeChipCursors.size() != m_homeChips.size()) {
                    g_homeChipCursors.assign(m_homeChips.size(), innertube::Page{});
                }
                if (g_homeChipExhausted.size() != m_homeChips.size()) {
                    g_homeChipExhausted.assign(m_homeChips.size(), false);
                }
            };
            auto pickNextHomeChip = [&]() -> bool {
                if (!isHome || m_homeChipIndex != 0 || m_homeChips.size() <= 1) {
                    return false;
                }
                ensureChipStateSize();
                const std::size_t n = m_homeChips.size();
                const std::size_t count = n - 1; // indices 1..n-1
                const std::size_t start = static_cast<std::size_t>(std::max(0, g_homeLastRotatedChip));
                for (std::size_t step = 0; step < count; ++step) {
                    const std::size_t idx = 1 + ((start + step) % count);
                    if (m_homeChips[idx].token.empty() || g_homeChipExhausted[idx] ||
                        isSkippedAutoRefillChip(m_homeChips[idx].title)) {
                        continue;
                    }
                    g_homeRefillChipIndex = static_cast<int>(idx);
                    g_homeLastRotatedChip = static_cast<int>(idx);
                    feed->page.continuation = std::string(kRefillChipSentinel);
                    return true;
                }
                return false;
            };
            if (!result) {
                if (append && isHome && m_homeChipIndex == 0 && g_homeRefillChipIndex > 0) {
                    ensureChipStateSize();
                    const auto idx = static_cast<std::size_t>(g_homeRefillChipIndex);
                    if (idx < g_homeChipExhausted.size()) {
                        g_homeChipExhausted[idx] = true;
                    }
                    g_homeRefillChipIndex = 0;
                    if (pickNextHomeChip()) {
                        // Skip a failing background chip source and keep Home scrolling.
                        feed->error.clear();
                        if (g_homeEmptyAppendStreak < kMaxEmptyAppendStreak) {
                            ++g_homeEmptyAppendStreak;
                            loadMore(feed);
                        }
                        return;
                    }
                }
                feed->error = std::move(result.error().message);
                if (append) {
                    // Stop the bottom pagination spinner from looping on a failing continuation.
                    feed->page.continuation.clear();
                }
                return;
            }
            if (feed->keep) {
                std::erase_if(result->items, [&](const auto& item) { return !feed->keep(item); });
                if (result->items.empty()) {
                    result->continuation.clear();
                }
            }
            if (feed == m_tabFeeds[std::to_underlying(Tab::Home)]) {
                std::erase_if(result->items, [](const innertube::Item& item) {
                    return item.kind == innertube::ItemKind::Channel ||
                           item.kind == innertube::ItemKind::Short;
                });
                if (!result->chips.empty() && (!append || g_homeRefillChipIndex == 0)) {
                    m_homeChips = result->chips;
                }
                if (!append) {
                    m_posts->cards.clear();
                    m_posts->requested = false;
                }
                for (auto& post : result->posts) {
                    const bool exists = std::ranges::any_of(
                        m_posts->cards, [&](const PostCard& c) { return c.post.id == post.id; });
                    if (!post.avatar.empty()) {
                        if (!post.channelId.empty()) {
                            m_avatars->remember(post.channelId, post.avatar);
                        }
                        if (!post.author.empty()) {
                            std::string nKey = "n:" + post.author;
                            for (char& ch : nKey) {
                                if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') ch = '_';
                            }
                            m_avatars->remember(nKey, post.avatar);
                        }
                    }
                    if (!exists) {
                        m_posts->cards.push_back(PostCard{.post = std::move(post)});
                    }
                }
            }
            if (feed == m_tabFeeds[std::to_underlying(Tab::Subscriptions)] &&
                !result->items.empty()) {
                const auto seenPath = m_platform.dataDirectory() / kNotifiedFile;
                std::error_code ec;
                if (!std::filesystem::exists(seenPath, ec)) {
                    std::ofstream out(seenPath, std::ios::trunc);
                    for (const auto& item : result->items) {
                        if (item.kind == innertube::ItemKind::Video ||
                            item.kind == innertube::ItemKind::Live) {
                            out << item.id << '\n';
                        }
                    }
                }
            }
            for (const auto& item : result->items) {
                if (!item.avatar.empty()) {
                    if (!item.channelId.empty()) {
                        m_avatars->remember(item.channelId, item.avatar);
                    }
                    if (!item.channel.empty()) {
                        std::string nKey = "n:" + item.channel;
                        for (char& ch : nKey) {
                            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') ch = '_';
                        }
                        m_avatars->remember(nKey, item.avatar);
                    }
                }
            }
            if (append) {
                const bool wasRefill = (feed->page.continuation == kRefillChipSentinel ||
                                        feed->page.continuation == "__REFILL__");
                const bool wasBackgroundChip =
                    (isHome && m_homeChipIndex == 0 && g_homeRefillChipIndex > 0);
                const bool hasNewToken = !result->continuation.empty() &&
                                         result->continuation != feed->page.continuation;
                std::string savedNextCont;
                innertube::Endpoint savedNextSource = result->source;
                if (wasBackgroundChip) {
                    savedNextCont = result->continuation;
                }
                bool addedAny = false;
                if (result->items.empty() && !(isHome && hasNewToken)) {
                    feed->page.continuation.clear();
                } else {
                    const std::size_t beforeCount = feed->page.items.size();
                    innertube::appendPage(feed->page, std::move(*result));
                    addedAny = feed->page.items.size() > beforeCount;
                }
                if (isHome && m_homeChipIndex == 0) {
                    if (addedAny) {
                        g_homeEmptyAppendStreak = 0;
                    }
                    if (wasBackgroundChip) {
                        ensureChipStateSize();
                        const auto idx = static_cast<std::size_t>(g_homeRefillChipIndex);
                        if (idx < g_homeChipCursors.size()) {
                            const bool sameAsOld =
                                (!savedNextCont.empty() &&
                                 savedNextCont == g_homeChipCursors[idx].continuation);
                            if (savedNextCont.empty() || sameAsOld) {
                                g_homeChipExhausted[idx] = true;
                                g_homeChipCursors[idx] = innertube::Page{};
                            } else {
                                g_homeChipCursors[idx] = innertube::Page{
                                    .continuation = std::move(savedNextCont),
                                    .source = savedNextSource,
                                };
                            }
                        }
                        // Round-robin: rotate immediately to a different eligible chip next page.
                        g_homeRefillChipIndex = 0;
                        if (!pickNextHomeChip()) {
                            feed->page.continuation.clear();
                        }
                    } else if (feed->page.continuation.empty()) {
                        if (!pickNextHomeChip() && addedAny && !wasRefill) {
                            feed->page.continuation = "__REFILL__";
                        }
                    }
                    // If filtering/dedupe left this page empty while more sources remain, immediately
                    // chain the next request (capped so a broken endpoint cannot loop).
                    if (!addedAny && !feed->page.continuation.empty() &&
                        g_homeEmptyAppendStreak < kMaxEmptyAppendStreak) {
                        ++g_homeEmptyAppendStreak;
                        loadMore(feed);
                    }
                }
            } else {
                if (isHome) {
                    resetHomeRotationState();
                    std::vector<Item> unique;
                    unique.reserve(result->items.size());
                    for (auto& item : result->items) {
                        const bool dup = std::ranges::any_of(unique, [&](const Item& existing) {
                            return existing.kind == item.kind && existing.id == item.id;
                        });
                        if (!dup) {
                            unique.push_back(std::move(item));
                        }
                    }
                    result->items = std::move(unique);
                }
                feed->page = std::move(*result);
            }
        });
    });
}

void App::selectHomeChip(int index) {
    if (m_homeChips.empty()) {
        return;
    }
    if (m_homeChipIndex == index && index != 0) {
        index = 0;
    }
    m_homeChipDir = (index > m_homeChipIndex) ? 1 : (index < m_homeChipIndex ? -1 : 0);
    m_homeChipIndex = index;
    resetHomeRotationState();
    m_homeChipsScrollToSelected = true;
    m_homeChipAnimStart = -1.0;
    const std::string token =
        (index >= 0 && static_cast<std::size_t>(index) < m_homeChips.size())
            ? m_homeChips[static_cast<std::size_t>(index)].token
            : std::string();
    auto& feed = m_tabFeeds[std::to_underlying(Tab::Home)];
    feed = std::make_shared<Feed>();
    load(feed, [this, token, cookies = m_youtubeCookies] {
        return m_api.homeChip(token, cookies);
    });
}

void App::loadMore(const std::shared_ptr<Feed>& feed) {
    if (feed == m_tabFeeds[std::to_underlying(Tab::Home)] && m_homeChipIndex == 0) {
        if (feed->page.continuation == kRefillChipSentinel &&
            g_homeRefillChipIndex > 0 &&
            static_cast<std::size_t>(g_homeRefillChipIndex) < m_homeChips.size()) {
            const auto idx = static_cast<std::size_t>(g_homeRefillChipIndex);
            if (idx < g_homeChipCursors.size() && !g_homeChipCursors[idx].continuation.empty()) {
                innertube::Page cursor{
                    .continuation = g_homeChipCursors[idx].continuation,
                    .source = g_homeChipCursors[idx].source,
                };
                load(feed, [this, cursor = std::move(cursor), cookies = m_youtubeCookies] {
                    return m_api.continuation(cursor, cookies);
                });
                return;
            }
            const std::string token = m_homeChips[idx].token;
            if (!token.empty()) {
                load(feed, [this, token, cookies = m_youtubeCookies] {
                    return m_api.homeChip(token, cookies);
                });
                return;
            }
        }
        if (feed->page.continuation == "__REFILL__") {
            load(feed, [this, cookies = m_youtubeCookies] {
                return m_api.feed(innertube::Feed::Home, cookies);
            });
            return;
        }
    }
    innertube::Page cursor{.continuation = feed->page.continuation, .source = feed->page.source};
    load(feed, [this, cursor = std::move(cursor), cookies = m_youtubeCookies] {
        return m_api.continuation(cursor, cookies);
    });
}

// --- Frame --------------------------------------------------------------------------------------

bool App::frame() {
    m_tasks.drainMainThread();
    updateAutoplay();
    syncPlayback();
    trackPlayback();
    // A newer release found at launch is offered once the launch animation is over, on a free
    // screen.
    if (m_update.available && !m_update.offered && m_splash.finished &&
        m_sheet.kind == Sheet::None && m_onScreen && !m_pictureInPicture) {
        m_update.offered = true;
        openSheet(Sheet::Update);
    }
    if (m_watch.details && m_watch.details->live && watching() && m_onScreen) {
        pollLiveChat();
    }
    if (!m_display.hasSurface()) {
        return false;
    }

    const auto now = std::chrono::steady_clock::now();
    const float seconds = std::chrono::duration<float>(now - m_lastFrame).count();
    m_lastFrame = now;
    m_touch.beginFrame();
    m_thumbnails->beginFrame();
    m_videoSurface->update(m_player.imageReader());
    if (!m_previewVideoId.empty()) {
        m_previewSurface->update(m_previewPlayer.imageReader());
    }

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplAndroid_NewFrame();
    ImGui::NewFrame();
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(display);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);

    Frame frame{
        .canvas = Canvas(ImGui::GetWindowDrawList(), m_fonts, m_density),
        .touch = m_touch,
        .thumbnails = *m_thumbnails,
        .avatars = *m_avatars,
        .now = now,
        .time = std::chrono::duration<double>(now - m_start).count(),
        .seconds = seconds,
        .watchProgress = &m_watchProgressFractions,
    };
    const ImVec2 min{0, m_insets.top};
    const ImVec2 max{display.x, display.y - m_insets.bottom};
    frame.animating |= m_thumbnails->uploading(); // Images still to upload, a few per frame.
    if (m_pictureInPicture) {
        drawPictureInPicture(frame, display);
    } else {
        drawInterface(frame, min, max, display);
    }

    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::Render();

    glViewport(0, 0, static_cast<GLsizei>(display.x), static_cast<GLsizei>(display.y));
    const ImVec4 clear = ImGui::ColorConvertU32ToFloat4(theme::kBackground);
    glClearColor(clear.x, clear.y, clear.z, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    m_display.present();

    const bool typing = ImGui::GetIO().WantTextInput;
    m_platform.setKeyboardVisible(typing);
    m_typing = typing;
    // ImGui hands queued input events out over several frames: keys typed in one burst.
    const bool inputQueued = !ImGui::GetCurrentContext()->InputEventsQueue.empty();
    return frame.animating || m_touch.down() || inputQueued;
}

void App::abandonFrame() {
    const ImGuiContext* context = ImGui::GetCurrentContext();
    if (context != nullptr && context->WithinFrameScope) {
        ImGui::EndFrame(); // Error recovery pops what the interrupted frame left pushed.
    }
    m_touch.setBlocked(false);
}

void App::drawInterface(Frame& frame, ImVec2 min, ImVec2 max, ImVec2 display) {
    // Modal sheets are drawn first on a top layer so they get input before the screen beneath,
    // which only sees touches that started outside them.
    ImDrawList* list = frame.canvas.list();
    const bool languageModal = m_languageDialogOpen || m_languageConfirmOpen;
const bool appearanceModal = m_appearanceDialogOpen || m_appearanceConfirmOpen;
const bool locationModal = m_locationDialogOpen;
const bool accentModal = m_accentDialogOpen;
const bool fontModal = m_fontDialogOpen;
const bool ambientModal = m_ambientDialogOpen;
const bool miniStyleModal = m_miniStyleDialogOpen;
const bool seekStepModal = m_seekStepDialogOpen;
const bool modal = m_sheet.modal() || languageModal || appearanceModal || locationModal ||
                   accentModal || fontModal || ambientModal || miniStyleModal || seekStepModal ||
                   m_searchFiltersModalOpen || !m_searchDeleteTarget.empty();

if (modal) {
    list->ChannelsSplit(2);
    list->ChannelsSetCurrent(1);

    if (m_sheet.modal()) {
        drawSheet(frame, {min.x, max.y - modalSheetHeight(frame.canvas, max.y - min.y)}, max);
    }

        if (languageModal) {
        drawLanguageDialog(frame, min, max);
    }

    if (appearanceModal) {
        drawAppearanceDialog(frame, min, max);
    }

    if (locationModal) {
        drawLocationDialog(frame, min, max);
    }

    if (accentModal) {
        drawAccentDialog(frame, min, max);
    }

    if (fontModal) {
        drawFontDialog(frame, min, max);
    }

    if (ambientModal) {
        drawAmbientDialog(frame, min, max);
    }

    if (miniStyleModal) {
        drawMiniStyleDialog(frame, min, max);
    }

    if (seekStepModal) {
        drawSeekStepDialog(frame, min, max);
    }

    if (m_searchFiltersModalOpen) {
        drawSearchFiltersModal(frame, min, max);
    }

    if (!m_searchDeleteTarget.empty()) {
        drawSearchDeleteDialog(frame, min, max);
    }

    list->ChannelsSetCurrent(0);
    m_touch.setBlocked(true);
}
    // The mini player floats over everything else and claims the gestures that start on it,
    // including once the window has moved away from where the drag started.
    if (m_mini.watch && (m_mini.dragging || m_touch.startedIn(m_mini.min, m_mini.max))) {
        m_touch.setBlocked(true);
    }
    // Nothing under the launch animation reacts to touch.
    const bool splash = !m_splash.finished;
    if (splash) {
        m_touch.setBlocked(true);
    }
    if (m_stack.empty()) {
        drawTab(frame, min, max);
    } else {
        drawScreen(frame, m_stack.back(), min, max);
    }
    m_touch.setBlocked(modal || splash);
    if (m_mini.watch) {
        drawMiniPlayer(frame, min, max);
    }
    m_touch.setBlocked(splash);
    if (modal) {
        list->ChannelsMerge();
    }
    drawToast(frame, min, max);
    drawSplash(frame, display);
    m_touch.setBlocked(false);
}

// --- Screens ------------------------------------------------------------------------------------

void App::drawScreen(Frame& frame, Screen& screen, ImVec2 min, ImVec2 max) {
    // Entry transition: pages slide in from the side, the watch page rises, both fading in.
    const float shown = motion::easeOutCubic(
        motion::progress(frame.time, screen.openedAt, motion::kScreenDuration));
    if (shown < 1) {
        frame.animating = true;
    }
    // Like the official app, the navigation bar stays under every page except the player and
    // sign-in.
    const bool navigation = screen.route != Route::Watch && screen.route != Route::SignIn;
    const float nav = navigation ? frame.dp(theme::kBottomBarHeight) : 0;
    ImVec2 screenMax{max.x, max.y - nav};
    float fade = 1;
    if (screen.route == Route::Watch) {
        // Dragging the video down slides the page away over the screen beneath, which is drawn
        // but not interactive.
        const float videoBottom = min.y + (max.x - min.x) * theme::kAspect16x9;
        const float pull =
            pullWatch(frame, min, {max.x, videoBottom - frame.dp(theme::kScrubZone)});
        if (pull > 0) {
            const bool blocked = m_touch.blocked();
            m_touch.setBlocked(true);
            if (m_stack.size() > 1) {
                drawScreen(frame, m_stack[m_stack.size() - 2], min, max);
            } else {
                drawTab(frame, min, max);
            }
            m_touch.setBlocked(blocked);
            fade = 1 - std::min(pull / (max.y - min.y), 1.0f);
            min.y += pull;
            screenMax.y += pull;
        }
    }
    motion::Layer layer(frame.canvas.list());
    switch (screen.route) {
    case Route::Search:
        drawSearch(frame, screen, min, screenMax);
        break;
    case Route::Watch:
        drawWatch(frame, screen, min, screenMax);
        break;
    case Route::Playlist:
    case Route::History:
        drawFeedScreen(frame, screen, min, screenMax);
        break;
    case Route::SignIn:
        drawSignIn(frame, min, screenMax);
        break;
    case Route::Channel:
        drawChannel(frame, screen, min, screenMax);
        break;
    case Route::Post:
        drawPost(frame, screen, min, screenMax);
        break;
    case Route::Downloads:
        drawDownloads(frame, screen, min, screenMax);
        break;
    case Route::Settings:
        drawSettings(frame, screen, min, screenMax);
        break;
    case Route::Notifications:
        drawNotifications(frame, screen, min, screenMax);
        break;
    case Route::AllSubscriptions:
        drawFeedScreen(frame, screen, min, screenMax);
        break;
    }
    if (screen.route == Route::Watch) {
        if (m_mini.restoring && shown < 1.0f) {
            const float screenW = std::max(1.0f, max.x - min.x);
            const float miniW = std::max(1.0f, m_mini.restoreFromMax.x - m_mini.restoreFromMin.x);
            const float startScale = std::clamp(miniW / screenW, 0.35f, 0.95f);
            const float scale = std::lerp(startScale, 1.0f, shown);
            const ImVec2 startCenter{
                (m_mini.restoreFromMin.x + m_mini.restoreFromMax.x) * 0.5f,
                (m_mini.restoreFromMin.y + m_mini.restoreFromMax.y) * 0.5f};
            const ImVec2 targetCenter{
                (min.x + max.x) * 0.5f, min.y + screenW * theme::kAspect16x9 * 0.5f};
            const ImVec2 offset{
                std::lerp(startCenter.x - targetCenter.x, 0.0f, shown),
                std::lerp(startCenter.y - targetCenter.y, 0.0f, shown)};
            layer.end(offset, (0.35f + 0.65f * shown) * fade, scale, targetCenter);
        } else {
            m_mini.restoring = false;
            const ImVec2 pivot{(min.x + max.x) * 0.5f, min.y + (max.y - min.y) * 0.25f};
            const float scale = std::lerp(0.94f, 1.0f, shown);
            const ImVec2 offset{0.0f, (1.0f - shown) * (max.y - min.y) * 0.08f};
            layer.end(offset, std::clamp(shown * 1.15f, 0.0f, 1.0f) * fade, scale, pivot);
        }
    } else {
        const ImVec2 offset{(1 - shown) * (max.x - min.x) * kScreenSlide, 0};
        layer.end(offset, shown * fade);
    }
    if (navigation) {
        ImDrawList* navList = frame.canvas.list();
        navList->PushClipRect({min.x, 0}, {max.x, max.y}, true);
        drawNavigationBar(frame, {min.x, screenMax.y}, max.x - min.x);
        navList->PopClipRect();
        frame.canvas.rect({min.x, max.y}, {max.x, max.y + m_insets.bottom}, theme::kBackground);
    }
}

void App::drawFeed(Frame& frame, std::shared_ptr<Feed> feed, ItemStyle style, ImVec2 min,
                   ImVec2 max, const ListHeader& header, std::span<const ListInsert> inserts) {
    if (feed->page.items.empty() && !header.draw) {
        if (feed->error.starts_with(http::kTransportError)) {
            drawOffline(frame, feed, min, max);
            return;
        }
        if (drawFeedStatus(frame, *feed, {min.x, min.y + m_listTop},
                           {max.x, max.y - m_listBottom}) &&
            feed->request) {
            load(feed, feed->request);
        }
        return;
    }
    // Under the tab bars, the list starts below the top bar and ends above the navigation bar.
    ListHeader padded = header;
    padded.top += m_listTop;
    padded.bottom += m_listBottom;
    const bool allowPreview = style == ItemStyle::Card && m_watch.item.id.empty() &&
                              m_stack.empty() &&
                              (m_tab == Tab::Home || m_tab == Tab::Subscriptions);
    if (!allowPreview && !m_previewVideoId.empty()) {
        stopFeedPreview();
    }
    CardPreview cardPreview;
    bool toggleMute = false;
    const CardPreview* prevPtr = frame.preview;
    if (allowPreview && !m_previewVideoId.empty()) {
        const auto st = m_previewPlayer.state();
        if (st == media::PlayerState::Failed || st == media::PlayerState::Ended) {
            if (st == media::PlayerState::Failed) {
                m_previewFailedId = m_previewVideoId;
            }
            stopFeedPreview();
        } else if (st != media::PlayerState::Idle) {
            const auto dur = m_previewPlayer.durationUs();
            cardPreview.videoId = m_previewVideoId;
            cardPreview.surface = m_previewSurface.get();
            cardPreview.progress = (!m_previewPlayer.live() && dur > 0)
                                       ? static_cast<float>(m_previewPlayer.positionUs()) /
                                             static_cast<float>(dur)
                                       : -1.0f;
            cardPreview.muted = m_previewMuted;
            cardPreview.toggleMute = &toggleMute;
            frame.preview = &cardPreview;
            frame.animating = true;
        }
    }

    std::optional<std::size_t> menu;
    std::optional<std::size_t> centered;
    const auto tapped = drawList(
        frame, *feed, style, min, max, padded, [this, feed] { loadMore(feed); }, inserts, &menu,
        allowPreview ? &centered : nullptr);
    frame.preview = prevPtr;

    // YouTube-style dark-mode pull-to-refresh (#181818 disc + white rotating arc/arrow).
    if (allowPreview && feed->request) {
        const float dt = std::clamp(frame.seconds, 0.0f, 0.05f);
        const float threshold = frame.dp(56.0f);
        const float maxPull = frame.dp(104.0f);
        const bool atTop = feed->scroller.offset() <= 1.0f;
        const bool draggingDown =
            frame.touch.dragging() && frame.touch.startedIn(min, max) &&
            frame.touch.position().y > frame.touch.start().y + frame.dp(4.0f);

        if (atTop && draggingDown && !feed->refreshing) {
            const float raw = frame.touch.position().y - frame.touch.start().y;
            feed->pullDistance = maxPull * (1.0f - std::exp(-raw / (maxPull * 1.15f)));
            feed->pullActive = true;
            feed->refreshAnim = std::clamp(feed->pullDistance / threshold, 0.0f, 1.0f);
            frame.animating = true;
        } else if (feed->pullActive && !frame.touch.dragging()) {
            if (feed->pullDistance >= threshold && !feed->loading) {
                feed->refreshing = true;
                feed->refreshAnim = 1.0f;
                if (m_tab == Tab::Home && m_homeChipIndex >= 0 &&
                    static_cast<std::size_t>(m_homeChipIndex) < m_homeChips.size() &&
                    !m_homeChips[static_cast<std::size_t>(m_homeChipIndex)].token.empty()) {
                    const std::string token =
                        m_homeChips[static_cast<std::size_t>(m_homeChipIndex)].token;
                    load(feed, [this, token, cookies = m_youtubeCookies] {
                        return m_api.homeChip(token, cookies);
                    });
                } else {
                    load(feed, feed->request);
                }
            }
            feed->pullActive = false;
        }

        if (!feed->pullActive) {
            if (feed->refreshing) {
                feed->pullDistance += (threshold - feed->pullDistance) * std::min(1.0f, dt * 12.0f);
                feed->refreshAnim = std::min(1.0f, feed->refreshAnim + dt * 8.0f);
                frame.animating = true;
            } else {
                feed->pullDistance *= std::max(0.0f, 1.0f - dt * 14.0f);
                if (feed->pullDistance < 0.5f) {
                    feed->pullDistance = 0.0f;
                }
                feed->refreshAnim = std::max(0.0f, feed->refreshAnim - dt * 7.0f);
                if (feed->refreshAnim > 0.01f) {
                    frame.animating = true;
                }
            }
        }

        if (feed->refreshAnim > 0.01f || feed->refreshing) {
            const float progress = std::clamp(feed->pullDistance / threshold, 0.0f, 1.0f);
            const float scale = feed->refreshing
                                    ? 1.0f
                                    : std::clamp(feed->refreshAnim, 0.0f, 1.0f);
            const float radius = frame.dp(20.0f) * scale;
            const float cx = (min.x + max.x) * 0.5f;
            const float cy = min.y + m_listTop + header.height + frame.dp(24.0f) * progress;
            ImDrawList* dl = frame.canvas.list();

            // Soft drop shadow + solid YouTube dark charcoal disc (#181818).
            const int alpha = static_cast<int>(255.0f * std::min(1.0f, feed->refreshAnim * 1.15f));
            const ImU32 shadowCol = IM_COL32(0, 0, 0, static_cast<int>(alpha * 0.45f));
            const ImU32 discCol = IM_COL32(24, 24, 24, alpha);
            const ImU32 arcCol = IM_COL32(255, 255, 255, alpha);

            dl->AddCircleFilled({cx, cy + frame.dp(3.0f) * scale}, radius + frame.dp(2.0f) * scale,
                                shadowCol, 32);
            dl->AddCircleFilled({cx, cy}, radius, discCol, 32);

            const float iconRadius = frame.dp(8.5f) * scale;
            const float stroke = std::max(1.5f, frame.dp(2.2f) * scale);
            constexpr float kTwoPi = 6.2831853f;
            if (feed->refreshing) {
                const float start = static_cast<float>(std::fmod(frame.time * 5.2, kTwoPi));
                dl->PathArcTo({cx, cy}, iconRadius, start, start + 4.35f, 24);
                dl->PathStroke(arcCol, stroke);
            } else {
                const float sweep = 0.7f + 4.0f * progress;
                const float start = -1.5707963f + progress * 3.8f;
                const float end = start + sweep;
                dl->PathArcTo({cx, cy}, iconRadius, start, end, 24);
                dl->PathStroke(arcCol, stroke);
                // Small triangular arrowhead at leading tip of the arc while pulling.
                const ImVec2 tip{cx + std::cos(end) * iconRadius, cy + std::sin(end) * iconRadius};
                const float tangentX = -std::sin(end);
                const float tangentY = std::cos(end);
                const float normalX = std::cos(end);
                const float normalY = std::sin(end);
                const float head = frame.dp(3.6f) * scale;
                const ImVec2 p1{tip.x + tangentX * head, tip.y + tangentY * head};
                const ImVec2 p2{tip.x - tangentX * head * 0.45f + normalX * head * 0.85f,
                                tip.y - tangentY * head * 0.45f + normalY * head * 0.85f};
                const ImVec2 p3{tip.x - tangentX * head * 0.45f - normalX * head * 0.85f,
                                tip.y - tangentY * head * 0.45f - normalY * head * 0.85f};
                dl->AddTriangleFilled(p1, p2, p3, arcCol);
            }
        }
    }

    if (toggleMute) {
        m_previewMuted = !m_previewMuted;
        m_previewPlayer.setMuted(m_previewMuted);
    }
    if (allowPreview && centered && *centered < feed->page.items.size()) {
        const std::string& candId = feed->page.items[*centered].id;
        if (candId != m_previewCandidateId) {
            m_previewCandidateId = candId;
            m_previewCandidateAt = frame.now;
            m_previewFailedId.clear();
            if (candId != m_previewVideoId) {
                stopFeedPreview();
            }
        }
        if (!m_previewCandidateId.empty() && m_previewCandidateId != m_previewVideoId &&
            m_previewCandidateId != m_previewFetchingId &&
            m_previewCandidateId != m_previewFailedId) {
            if (!feed->scroller.moving() &&
                (frame.now - m_previewCandidateAt) >= std::chrono::milliseconds(50)) {
                m_previewFetchingId = m_previewCandidateId;
                m_tasks.run([this, id = m_previewCandidateId] {
                    auto res = m_api.player(id);
                    m_tasks.post([this, id, res = std::move(res)]() mutable {
                        if (m_previewFetchingId == id) {
                            m_previewFetchingId.clear();
                        }
                        if (id != m_previewCandidateId || !m_watch.item.id.empty() ||
                            !m_stack.empty() ||
                            (m_tab != Tab::Home && m_tab != Tab::Subscriptions)) {
                            return;
                        }
                        if (!res) {
                            m_previewFailedId = id;
                            return;
                        }
                        stopFeedPreview();
                        m_previewVideoId = id;
                        m_previewPlayer.setMuted(m_previewMuted);
                        m_previewPlayer.open(std::move(*res), 360);
                    });
                });
            } else if (!feed->scroller.moving()) {
                frame.animating = true;
            }
        }
    }
    if (tapped) {
        later([this, item = feed->page.items[*tapped],
               source = VideoSource{.feed = feed, .index = *tapped}] { openItem(item, source); });
    }
    if (menu) {
        later([this, item = feed->page.items[*menu]] { openItemActions(item); });
    }
}

void App::drawTab(Frame& frame, ImVec2 min, ImVec2 max) {
    const float width = max.x - min.x;
    const float bar = frame.dp(theme::kTopBarHeight);
    const float nav = frame.dp(theme::kBottomBarHeight);
    const ImVec2 contentMin{min.x, min.y + bar};
    const ImVec2 contentMax{max.x, max.y - nav};

    // As the official app, scrolling a feed down slides both bars away and scrolling up brings
    // them back: the feed runs under them.
    const bool collapsing = m_tab != Tab::Shorts && m_session.signedIn();
    if (!collapsing || m_barTab != m_tab) {
        m_barShift = 0;
        m_barScroll = m_tabFeeds[std::to_underlying(m_tab)]->scroller.offset();
        m_barTab = m_tab;
    }
    const float topShift = m_barShift;
    const float navShift = bar > 0 ? m_barShift / bar * nav : 0;
    // Taps and drags starting on a bar are the bar's.
    Touch& touch = frame.touch;
    const bool wasBlocked = touch.blocked();
    const ImVec2 start = touch.start();
    // The navigation bar stays fixed at contentMax.y (line 2494), so never add navShift here.
    const bool onBars = start.y < min.y + bar - topShift || start.y >= contentMax.y;
    if (collapsing && (touch.down() || touch.hasTap()) && onBars) {
        touch.setBlocked(true);
    }

    const float shown =
        m_tabShownAt < 0 ? 1 : motion::progress(frame.time, m_tabShownAt, motion::kFadeDuration);
    if (shown < 1) {
        frame.animating = true;
    }
    motion::Layer layer(frame.canvas.list());
    if (collapsing) {
        m_listTop = bar;
        m_listBottom = nav;
    }
    const ImVec2 feedMin = collapsing ? min : contentMin;
    const ImVec2 feedMax = collapsing ? max : contentMax;
    switch (m_tab) {
    case Tab::Home:
    case Tab::Subscriptions:
        if (!m_session.signedIn()) {
            drawSignInPrompt(frame, contentMin, contentMax);
        } else if (m_tab == Tab::Subscriptions) {
            drawSubscriptions(frame, feedMin, feedMax);
        } else {
            const bool showHomeExtras = (m_tab == Tab::Home && m_homeChipIndex == 0);
            auto shelves = showHomeExtras ? shortsShelves(frame.canvas, width)
                                          : std::vector<ListInsert>{};
            if (showHomeExtras) {
                loadPosts();
                addPostInserts(frame.canvas, width, shelves);
            }
            ListHeader homeHeader;
            if (m_tab == Tab::Home && !m_homeChips.empty()) {
                const Canvas& hc = frame.canvas;
                homeHeader.height = hc.dp(theme::kChipHeight + 16);
                homeHeader.draw = [&](Frame& f, ImVec2 top, float w) {
                    const Canvas& c = f.canvas;

                    const Canvas medium = c.with(Weight::Medium);
                    const float chipsTop = top.y + c.dp(8);
                    const ImVec2 chipsMin{top.x, chipsTop};
                    const ImVec2 chipsMax{top.x + w, chipsTop + c.dp(theme::kChipHeight)};
                    float chipsWidth = c.dp(12);
                    float selectedCenterX = 0.0f;
                    for (std::size_t i = 0; i < m_homeChips.size(); ++i) {
                        const bool isSel = m_homeChipIndex == static_cast<int>(i);
                        const float chipW =
                            medium.measure(theme::kBodySize, m_homeChips[i].title).x +
                            c.dp(theme::kGutter) * 2 + (isSel ? c.dp(6.0f) : 0.0f);
                        if (isSel) {
                            selectedCenterX = chipsWidth + chipW * 0.5f;
                        }
                        chipsWidth += chipW + c.dp(8);
                    }
                    chipsWidth += c.dp(12);
                    if (m_homeChipsScrollToSelected) {
                        const float maxScroll = std::max(0.0f, chipsWidth - w);
                        m_homeChipsTargetOffset = std::clamp(selectedCenterX - w * 0.5f, 0.0f, maxScroll);
                        m_homeChipsScrollToSelected = false;
                        m_homeChipsAnimating = true;
                    }
                    if (f.touch.pressed(chipsMin, chipsMax)) {
                        m_homeChipsAnimating = false;
                    }
                    m_homeChipsScroller.update(f.touch, chipsMin, chipsMax, chipsWidth, f.seconds,
                                               c.dp(1));
                    if (m_homeChipsAnimating) {
                        float cur = m_homeChipsScroller.offset();
                        const bool moving =
                            motion::approach(cur, m_homeChipsTargetOffset, f.seconds, 12.0f);
                        m_homeChipsScroller.setOffset(cur);
                        f.animating |= moving;
                        if (!moving) {
                            m_homeChipsAnimating = false;
                        }
                    }
                    f.animating |= m_homeChipsScroller.moving();
                    c.list()->PushClipRect(chipsMin, chipsMax, true);
                    float x = top.x + c.dp(12) - m_homeChipsScroller.offset();
                    for (std::size_t i = 0; i < m_homeChips.size(); ++i) {
                        const bool selected = m_homeChipIndex == static_cast<int>(i);
                        if (chipButton(f, m_homeChips[i].title, {x, chipsTop}, selected, x) &&
                            !m_homeChipsScroller.moving()) {
                            later([this, i] { selectHomeChip(static_cast<int>(i)); });
                        }
                    }
                    c.list()->PopClipRect();
                };
            }
            const auto& homeFeed = m_tabFeeds[std::to_underlying(Tab::Home)];
            if (m_homeChipDir != 0) {
                if (m_homeChipAnimStart < 0.0 && !homeFeed->loading) {
                    m_homeChipAnimStart = frame.time;
                }
                if (m_homeChipAnimStart >= 0.0) {
                    const float p = motion::progress(frame.time, m_homeChipAnimStart, 0.24f);
                    const float eased = motion::easeOutCubic(p);
                    homeHeader.contentOffsetX =
                        static_cast<float>(m_homeChipDir) * frame.dp(34.0f) * (1.0f - eased);
                    homeHeader.contentAlpha = 0.25f + 0.75f * eased;
                    if (p < 1.0f) {
                        frame.animating = true;
                    } else {
                        m_homeChipAnimStart = -1.0;
                        m_homeChipDir = 0;
                    }
                }
            }
            drawFeed(frame, homeFeed, ItemStyle::Card, feedMin,
                     feedMax, homeHeader, shelves);
        }
        break;
    case Tab::You:
        drawYou(frame, feedMin, feedMax);
        break;
    case Tab::Shorts:
        // Full bleed under the status bar, as in the official app.
        drawShorts(frame, {min.x, 0}, contentMax);
        break;
    }
    m_listTop = 0;
    m_listBottom = 0;
    layer.end({}, motion::easeOutCubic(shown));
    touch.setBlocked(wasBlocked);
    if (m_tab == Tab::Shorts) {
        drawNavigationBar(frame, {min.x, contentMax.y + navShift}, width);
        return;
    }

    if (collapsing) {
        const Scroller& scroller = m_tabFeeds[std::to_underlying(m_tab)]->scroller;
        const float offset = scroller.offset();
        // Follows the scroll, never hidden at the very top of the feed.
        m_barShift =
            std::clamp(m_barShift + offset - m_barScroll, 0.0f, std::clamp(offset, 0.0f, bar));
        m_barScroll = offset;
        // Once the feed rests, a bar half gone finishes hiding or showing.
        if (!touch.down() && !scroller.moving() && m_barShift > 0 && m_barShift < bar) {
            float hidden = m_barShift / bar;
            frame.animating |=
                motion::approach(hidden, hidden > 0.5f && offset >= bar ? 1 : 0, frame.seconds);
            m_barShift = hidden * bar;
        }
    }

    // Bars are drawn last so scrolled content slides underneath them; the top one slides under
    // the status bar, the navigation bar off the bottom.
    ImDrawList* list = frame.canvas.list();
    list->PushClipRect({min.x, min.y}, {max.x, max.y}, true);
    drawHomeBar(frame, {min.x, -topShift}, width);
    list->PopClipRect();
    frame.canvas.rect({min.x, 0}, {max.x, min.y}, theme::kBackground);
    list->PushClipRect({min.x, 0}, {max.x, max.y}, true);
    drawNavigationBar(frame, {min.x, contentMax.y}, width);
    list->PopClipRect();
    frame.canvas.rect({min.x, max.y}, {max.x, max.y + m_insets.bottom}, theme::kBackground);
}

void App::openSearch() {
    m_query.fill(0);
    m_focusSearch = true;
    m_searchTyping = true;
    m_filtersOpen = false;
    syncSearchHistory(true);
    push(Screen{.route = Route::Search});
}

void App::drawHomeBar(Frame& frame, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    const float height = m_insets.top + c.dp(theme::kTopBarHeight);
    c.rect(origin, {origin.x + width, origin.y + height}, theme::kBackground);
    const float centerY = origin.y + m_insets.top + c.dp(theme::kTopBarHeight) * 0.5f;

    const float marginX = c.dp(theme::kGutter);
    if (m_tab == Tab::You) {
        const Canvas medium = c.with(Weight::Medium);
        const std::string_view label = tr(Text::Accounts);
        const float pillH = c.dp(theme::kChipHeight);
        const float pillWidth =
            medium.measure(theme::kCaptionSize, label).x + c.dp(kAccountsPillExtra);
        const ImVec2 pillMin{origin.x + marginX, centerY - pillH * 0.5f};
        const ImVec2 pillMax{pillMin.x + pillWidth, pillMin.y + pillH};
        c.rect(pillMin, pillMax, theme::kSurface, kChipRadius);
        drawPressed(frame, pillMin, pillMax, kChipRadius);
        medium.text({pillMin.x + c.dp(kAccountsPillPadding),
                     centerY - c.lineHeight(theme::kCaptionSize) * 0.5f},
                    theme::kCaptionSize, theme::kTextPrimary, label);
        c.icon(Icon::ChevronDown, {pillMax.x - c.dp(kAccountsPillPadding + 6), centerY}, 16,
               theme::kTextPrimary);
        if (frame.touch.tapped(pillMin, pillMax) && m_session.signedIn()) {
            later([this] { openSheet(Sheet::Accounts); });
        }
    } else {
        const Canvas bold = c.with(Weight::Bold);
        const float wordSize = theme::kWordmarkSize * 1.02f;
        const ImVec2 accent = bold.measure(wordSize, kWordmarkAccent);
        const ImVec2 at{origin.x + marginX, centerY - accent.y * 0.5f};
        bold.text(at, wordSize, IM_COL32(0xf4, 0xf5, 0xf7, 0xff), kWordmarkAccent);
        bold.text({at.x + accent.x, at.y}, wordSize, theme::kAccent, kWordmarkRest);
    }

    float right = origin.x + width - c.dp(kBarIconInset);
    const auto nextIcon = [&] {
        const float x = right;
        right -= c.dp(kBarIconSpacing);
        return x;
    };
    if (m_tab == Tab::You) {
        if (iconButton(frame, Icon::Settings, {nextIcon(), centerY}, theme::kTextPrimary)) {
            later([this] { openSettings(); });
        }
    }
    if (iconButton(frame, Icon::Search, {nextIcon(), centerY}, theme::kTextPrimary)) {
        later([this] { openSearch(); });
    }
    if (m_session.signedIn()) {
        const ImVec2 bell{nextIcon(), centerY};
        if (iconButton(frame, Icon::Bell, bell, theme::kTextPrimary)) {
            later([this] { openNotifications(); });
        }
        drawUnreadBadge(c, bell, unreadNotifications());
    }
}

void App::drawTitleBar(Frame& frame, std::string_view title, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    const float height = m_insets.top + c.dp(theme::kTopBarHeight);
    c.rect(origin, {origin.x + width, origin.y + height}, theme::kBackground);
    const float centerY = origin.y + m_insets.top + c.dp(theme::kTopBarHeight) * 0.5f;
    const float icon = c.dp(theme::kTopBarHeight) * 0.5f;
    if (iconButton(frame, Icon::Back, {origin.x + icon, centerY}, theme::kTextPrimary)) {
        later([this] { goBack(); });
    }
    // Page titles are bold, as on the official app.
    const float textX = origin.x + icon * 2 + c.dp(theme::kGutter);
    c.with(theme::kHeadingWeight)
        .line({textX, centerY - c.lineHeight(theme::kSectionSize) * 0.5f},
              origin.x + width - textX - c.dp(theme::kGutter), theme::kSectionSize,
              theme::kTextPrimary, title);
}

void App::drawSignInPrompt(Frame& frame, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const float gutter = c.dp(theme::kGutter) * 2;
    const float width = max.x - min.x - gutter * 2;
    float y = min.y + (max.y - min.y) * 0.3f;
    y += c.paragraph({min.x + gutter, y}, width, theme::kBodySize, theme::kTextSecondary,
                     tr(Text::SignInPrompt), 4);
    y += c.dp(theme::kGutter);
    const float button = c.measure(theme::kBodySize, tr(Text::SignIn)).x + c.dp(40);
    const float x = (min.x + max.x - button) * 0.5f;
    if (pillButton(frame, tr(Text::SignIn), {x, y}, {x + button, y + c.dp(theme::kButtonHeight)},
                   true)) {
        later([this] { beginSignIn(); });
    }
}

void App::drawYou(Frame& frame, ImVec2 min, ImVec2 max) {
    if (!m_session.signedIn()) {
        drawSignInPrompt(frame, min, max);
        return;
    }
    const Canvas& c = frame.canvas;
    const float rowHeight = c.dp(48);
    const float shelf = shelfHeight(frame);
    const float spacing = c.dp(kSectionSpacing);
    const float chips = c.dp(theme::kChipHeight) + c.dp(theme::kGutter);

    // As the official app: the profile, "History ›" and its shelf, then "Library" with its chips
    // above the playlists.
    ListHeader header{
        .height = m_profileHeight + rowHeight + shelf + spacing + rowHeight + chips,
        .draw =
            [&](Frame& f, ImVec2 top, float width) {
                m_profileHeight = drawAccountHeader(f, top, width);
                const ImVec2 origin{top.x, top.y + m_profileHeight};
                if (textRow(f, tr(Text::History), origin, width)) {
                    later([this] {
                        Screen screen{.route = Route::History,
                                      .title = std::string(tr(Text::History))};
                        if (!m_historyShelf->page.items.empty()) {
                            screen.feed->page = m_historyShelf->page;
                            screen.feed->loaded = true;
                            screen.feed->refreshing = true;
                        }
                        load(screen.feed, [this] { return m_api.feed(innertube::Feed::History); });
                        push(std::move(screen));
                    });
                }
                const ImVec2 shelfOrigin{origin.x, origin.y + rowHeight};
                std::optional<std::size_t> menu;
                if (m_historyShelf->page.items.empty()) {
                    drawFeedStatus(f, *m_historyShelf, shelfOrigin,
                                   {origin.x + width, shelfOrigin.y + shelf});
                } else if (const auto tapped =
                               drawShelf(f, *m_historyShelf, shelfOrigin, width, &menu)) {
                    later([this, item = m_historyShelf->page.items[*tapped],
                           source = VideoSource{.feed = m_historyShelf, .index = *tapped}] {
                        openItem(item, source);
                    });
                }
                if (menu) {
                    later([this, item = m_historyShelf->page.items[*menu]] {
                        openItemActions(item);
                    });
                }
                const float libraryY = shelfOrigin.y + shelf + spacing;
                const Canvas heading = f.canvas.with(theme::kHeadingWeight);
                const ImVec2 extent = heading.measure(theme::kSectionSize, tr(Text::Library));
                heading.text({origin.x + c.dp(theme::kShelfSpacing),
                              libraryY + (rowHeight - extent.y) * 0.5f},
                             theme::kSectionSize, theme::kTextPrimary, tr(Text::Library));
                // "Recent" keeps the server's order; "Playlists" sorts them by title.
                float x = origin.x + c.dp(theme::kShelfSpacing);
                const float chipsY = libraryY + rowHeight;
                for (const bool byTitle : {false, true}) {
                    const bool selected = m_libraryByTitle == byTitle;
                    if (chipButton(f, tr(byTitle ? Text::Playlists : Text::Recent), {x, chipsY},
                                   selected, x) &&
                        !selected) {
                        later([this, byTitle] { sortLibrary(byTitle); });
                    }
                }
            },
    };
    drawFeed(frame, m_tabFeeds[std::to_underlying(Tab::You)], ItemStyle::Row, min, max, header);
}

void App::sortLibrary(bool byTitle) {
    m_libraryByTitle = byTitle;
    auto& feed = *m_tabFeeds[std::to_underlying(Tab::You)];
    if (byTitle) {
        std::ranges::stable_sort(feed.page.items, {}, &innertube::Item::title);
    } else {
        feed = Feed{};
        for (const auto& [tab, kind] : kTabFeedSources) {
            if (tab == Tab::You) {
                load(m_tabFeeds[std::to_underlying(Tab::You)],
                     [this, feedKind = kind] { return m_api.feed(feedKind); });
            }
        }
    }
}

void App::drawSignIn(Frame& frame, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const float width = max.x - min.x;
    drawTitleBar(frame, tr(Text::SignIn), {min.x, 0}, width);

    const float gutter = c.dp(theme::kGutter) * 2;
    const float textWidth = width - gutter * 2;
    float y = min.y + c.dp(theme::kTopBarHeight) + gutter;
    const ImVec2 center{(min.x + max.x) * 0.5f, 0};

    if (m_signIn.failed) {
        c.paragraph({min.x + gutter, y}, textWidth, theme::kBodySize, theme::kTextSecondary,
                    tr(Text::SignInFailed), 3);
        y += c.dp(48);
        const float button = c.measure(theme::kBodySize, tr(Text::Retry)).x + c.dp(40);
        if (pillButton(frame, tr(Text::Retry), {center.x - button * 0.5f, y},
                       {center.x + button * 0.5f, y + c.dp(theme::kButtonHeight)}, true)) {
            later([this] {
                m_stack.pop_back();
                beginSignIn();
            });
        }
        return;
    }
    if (!m_signIn.code) {
        c.spinner({center.x, (min.y + max.y) * 0.5f}, theme::kSpinnerSize, theme::kTextSecondary,
                  frame.time);
        frame.animating = true;
        return;
    }

    const auto& code = *m_signIn.code;
    y += c.paragraph({min.x + gutter, y}, textWidth, theme::kBodySize, theme::kTextSecondary,
                     tr(Text::SignInStep), 3);
    const ImVec2 urlExtent = c.measure(theme::kTitleSize, code.verificationUrl);
    c.text({center.x - urlExtent.x * 0.5f, y + c.dp(8)}, theme::kTitleSize, theme::kLink,
           code.verificationUrl);
    y += c.dp(8) + urlExtent.y + c.dp(16);
    y += c.paragraph({min.x + gutter, y}, textWidth, theme::kBodySize, theme::kTextSecondary,
                     tr(Text::SignInCode), 2);

    const ImVec2 codeExtent = c.measure(theme::kCodeSize, code.userCode);
    y += c.dp(16);
    c.rect({center.x - codeExtent.x * 0.5f - c.dp(16), y - c.dp(8)},
           {center.x + codeExtent.x * 0.5f + c.dp(16), y + codeExtent.y + c.dp(8)}, theme::kSurface,
           theme::kCornerRadius);
    c.text({center.x - codeExtent.x * 0.5f, y}, theme::kCodeSize, theme::kTextPrimary,
           code.userCode);
    y += codeExtent.y + c.dp(40);

    const float button = c.measure(theme::kBodySize, tr(Text::OpenPage)).x + c.dp(40);
    if (pillButton(frame, tr(Text::OpenPage), {center.x - button * 0.5f, y},
                   {center.x + button * 0.5f, y + c.dp(theme::kButtonHeight)}, true)) {
        m_platform.openYouTubeLogin(code.verificationUrl, code.userCode);
    }
    y += c.dp(theme::kButtonHeight) + c.dp(32);

    c.spinner({center.x, y}, theme::kSpinnerSize * 0.7f, theme::kTextSecondary, frame.time);
    frame.animating = true;
    const ImVec2 waitExtent = c.measure(theme::kCaptionSize, tr(Text::Waiting));
    c.text({center.x - waitExtent.x * 0.5f, y + c.dp(24)}, theme::kCaptionSize,
           theme::kTextSecondary, tr(Text::Waiting));
}

void App::drawFeedScreen(Frame& frame, Screen& screen, ImVec2 min, ImVec2 max) {
    const float bar = frame.dp(theme::kTopBarHeight);
    drawFeed(frame, screen.feed, ItemStyle::Row, {min.x, min.y + bar + frame.dp(8)}, max);
    drawTitleBar(frame, screen.title, {min.x, 0}, max.x - min.x);
}

void App::drawWatch(Frame& frame, Screen& screen, ImVec2 min, ImVec2 max) {
    // Fullscreen: the player covers the whole display and nothing else is drawn.
    if (m_fullscreen) {
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        frame.canvas.rect({0, 0}, display, IM_COL32_BLACK);
        drawPlayer(frame, {0, 0}, display);
        return;
    }
    const Canvas& c = frame.canvas;
    const float width = max.x - min.x;
    const float videoHeight = width * theme::kAspect16x9;
    const ImVec2 belowVideo{min.x, min.y + videoHeight};
    c.rect({min.x, min.y - m_insets.top}, {max.x, belowVideo.y}, IM_COL32_BLACK);

    // Sheets cover everything below the player and take input first (top draw channel).
    ImDrawList* list = c.list();
    const bool sheet = m_sheet.kind == Sheet::Comments || m_sheet.kind == Sheet::Description ||
                       m_sheet.kind == Sheet::Queue || m_sheet.kind == Sheet::LiveChat;
    const bool sheetReady = m_sheet.kind == Sheet::Queue
                                ? (m_watch.source.isQueue && m_watch.source.feed != nullptr)
                                : (m_sheet.kind == Sheet::LiveChat ? m_watch.chat != nullptr
                                                                   : m_watch.info.has_value());
    const bool blocked = m_touch.blocked();
    if (sheet && sheetReady) {
        list->ChannelsSplit(2);
        list->ChannelsSetCurrent(1);
        drawSheet(frame, belowVideo, max);
        list->ChannelsSetCurrent(0);
        if (frame.touch.startedIn(belowVideo, max)) {
            m_touch.setBlocked(true);
        }
    }
    const bool hasQueue = m_watch.source.isQueue && m_watch.source.feed != nullptr &&
                          !m_watch.source.feed->page.items.empty();
    const bool showQueueBar = hasQueue && !sheet;
    const ImVec2 barMin{min.x + c.dp(12), max.y - c.dp(70)};
    const ImVec2 barMax{max.x - c.dp(12), max.y - c.dp(12)};
    if (showQueueBar && frame.touch.startedIn(barMin, barMax)) {
        m_touch.setBlocked(true);
    }
    const bool menuSheet = m_watch.menu != PlayerMenu::None && !sheet;
    if (menuSheet && frame.touch.startedIn(belowVideo, max)) {
        m_touch.setBlocked(true);
    }
    const bool covered =
        sheet && m_sheet.closingAt < 0 && frame.time - m_sheet.openedAt > motion::kSheetDuration;
    if (!covered) {
        if (!m_watch.audioOnly && m_settings.ambientMode && theme::isDark &&
            m_videoSurface != nullptr && m_videoSurface->hasFrame()) {
            if (m_insets.top > 0.0f) {
                m_videoSurface->drawAmbient(list, {min.x, min.y - m_insets.top},
                                            {max.x, min.y}, true);
            }
            const float ambientHeight = std::min(max.y - belowVideo.y, videoHeight * 1.25f);
            m_videoSurface->drawAmbient(list, belowVideo,
                                        {max.x, belowVideo.y + ambientHeight}, false);
        }
        ListHeader header{
            .height = m_watch.headerHeight,
            .draw = [this](Frame& f, ImVec2 origin,
                           float w) { m_watch.headerHeight = drawWatchHeader(f, origin, w); },
        };
        if (header.height == 0) {
            header.height = c.dp(theme::kTopBarHeight) * 4; // First frame estimate.
        }
        drawFeed(frame, screen.feed, ItemStyle::Card, belowVideo, max, header);
    }
    m_touch.setBlocked(blocked);
    if (showQueueBar) {
        drawQueueBar(frame, barMin, barMax);
    }
    drawPlayer(frame, min, {max.x, belowVideo.y});
    if (sheet && sheetReady) {
        list->ChannelsMerge();
    }
    if (menuSheet) {
        drawPlayerMenu(frame, belowVideo, max, true);
    }
}

void App::drawPlayer(Frame& frame, ImVec2 min, ImVec2 max) {
    const theme::DarkScope darkColours;
    constexpr float kButtonInset = 28; // dp from the player's edges to corner button centres.
    const Canvas& c = frame.canvas;
    ImDrawList* list = c.list();

    // Turning the phone sideways while watching goes fullscreen, as in the official app.
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (display.x <= display.y) {
        m_rotationEntersFullscreen = true;
    } else if (!m_fullscreen && m_rotationEntersFullscreen) {
        setFullscreen(true);
    }

    list->PushClipRect(min, max, true);
    if (m_watch.audioOnly) {
        list->AddRectFilled(min, max, IM_COL32(0, 0, 0, 255));
        if (!m_watch.item.thumbnail.empty()) {
            const float boxW = max.x - min.x;
            const float boxH = max.y - min.y;
            const Texture* tex =
                frame.thumbnails.get(m_watch.item.thumbnail, static_cast<int>(boxW));
            if (tex != nullptr && tex->id != 0 && tex->width > 0 && tex->height > 0) {
                const float boxAspect = boxH > 0.0f ? boxW / boxH : 16.0f / 9.0f;
                const float texAspect =
                    static_cast<float>(tex->width) / static_cast<float>(tex->height);
                ImVec2 uv0{0.0f, 0.0f};
                ImVec2 uv1{1.0f, 1.0f};
                if (texAspect > boxAspect) {
                    const float keep = boxAspect / texAspect;
                    uv0.x = (1.0f - keep) * 0.5f;
                    uv1.x = 1.0f - uv0.x;
                } else {
                    const float keep = texAspect / boxAspect;
                    uv0.y = (1.0f - keep) * 0.5f;
                    uv1.y = 1.0f - uv0.y;
                }
                list->AddImage(tex->ref(), min, max, uv0, uv1);
            }
        }
        list->AddRectFilled(min, max, IM_COL32(0, 0, 0, 96));
        if (!m_watch.controlsVisible) {
            const ImVec2 center{(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f};
            list->AddCircleFilled(center, c.dp(24.0f), IM_COL32(0, 0, 0, 140), 32);
            c.icon(Icon::HeadphonesFilled, center, 24.0f, IM_COL32(255, 255, 255, 235));
        }
    } else if (m_fullscreen) {
        drawZoomableVideo(frame, min, max);
    } else {
        m_videoSurface->draw(list, min, max);
    }
    if (const auto error = m_subtitles->takeError()) {
        showToast(tr(*error));
    }
    if (m_player.live()) {
    }
    // Subtitles rise above the controls while those are shown.
    m_subtitles->draw(c, min, max,
                      max.y -
                          c.dp(m_watch.controlsVisible ? kSubtitlesOverControls : kSubtitlesMargin),
                      m_fullscreen, m_player.positionUs());
    if (m_watch.menu != PlayerMenu::None && m_fullscreen) {
        drawPlayerMenu(frame, min, max, false);
        list->PopClipRect();
        return;
    }
    // A video that cannot play says so on the video itself, with a way to try again.
    if (!m_watch.error.empty() || m_player.state() == media::PlayerState::Failed) {
        if (!m_watch.autoRetried && !m_watch.item.id.empty()) {
            m_watch.autoRetried = true;
            later([this] {
                m_watch.error.clear();
                m_api.resetVisitorData();
                m_videoSurface->release();
                m_player.close();
                startPlayback(m_watch.item.id);
            });
            list->PopClipRect();
            return;
        }
        const float gutter = c.dp(theme::kGutter);
        const float centerY = (min.y + max.y) * 0.5f;
        const float textHeight = c.paragraph(
            {min.x + gutter * 2, centerY - c.dp(theme::kButtonHeight)}, max.x - min.x - gutter * 4,
            theme::kBodySize, theme::kTextPrimary, tr(Text::CannotPlay), 2, TextAlign::Center);
        const float button = c.measure(theme::kBodySize, tr(Text::Retry)).x + c.dp(40);
        const ImVec2 buttonMin{(min.x + max.x - button) * 0.5f,
                               centerY - c.dp(theme::kButtonHeight) + textHeight + gutter};
        if (pillButton(frame, tr(Text::Retry), buttonMin,
                       {buttonMin.x + button, buttonMin.y + c.dp(theme::kButtonHeight)}, true)) {
            later([this] {
                m_watch.error.clear();
                m_api.resetVisitorData();
                m_videoSurface->release();
                m_player.close();
                startPlayback(m_watch.item.id);
            });
        }
        list->PopClipRect();
        return;
    }
    // A live stream's bar spans what it keeps, up to its edge.
    const auto live = liveTimeline();
    const auto durationMs =
        live ? live->durationMs : static_cast<std::int64_t>(m_player.durationUs() / 1000);
    const auto playedMs =
        live ? live->playedMs : static_cast<std::int64_t>(m_player.positionUs() / 1000);
    const float width = max.x - min.x;
    const auto toX = [&](std::int64_t ms) {
        return durationMs > 0 ? min.x + width * std::clamp(static_cast<float>(ms) /
                                                               static_cast<float>(durationMs),
                                                           0.0f, 1.0f)
                              : min.x;
    };
    const auto toMs = [&](float x) {
        return static_cast<std::int64_t>(std::clamp((x - min.x) / width, 0.0f, 1.0f) *
                                         static_cast<float>(durationMs));
    };

    // Easy seek: dragging the video while holding it for 2x seeks instead, with a pulse.
    if (m_speedHeld && durationMs > 0 && !m_watch.seek && m_touch.dragging() &&
        m_touch.startedIn(min, max)) {
        m_watch.seek = SeekState{.targetMs = playedMs,
                                 .fromMs = playedMs,
                                 .origin = m_touch.position(),
                                 .easy = true,
                                 .chapter = chapterAt(playedMs)};
        m_platform.haptic(Haptic::Seek);
    }
    if (holdForSpeed(frame, min, max, min.y + c.dp(kSpeedPillTop))) {
        m_watch.controlsVisible = false;
    }

    const auto state = m_player.state();
    const bool loading = state == media::PlayerState::Loading || m_player.buffering() ||
                         (state == media::PlayerState::Idle && m_watch.error.empty());
    const ImVec2 center{(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f};
    const bool playing = state == media::PlayerState::Playing;

    if (playing && m_watch.controlsVisible && !m_watch.seek &&
        frame.time - m_watch.controlsShownAt > theme::kControlsTimeout) {
        m_watch.controlsVisible = false;
    }

    // Seeking owns drags that start near the bottom edge, and every drag of precise seeking.
    const ImVec2 scrubMin{min.x, max.y - c.dp(theme::kScrubZone)};
    if (!m_watch.seek && durationMs > 0 && m_touch.dragging() &&
        m_touch.startedIn(m_watch.fine ? min : scrubMin, max)) {
        const std::int64_t from = m_watch.fine ? m_watch.fineMs : playedMs;
        m_watch.seek = SeekState{.targetMs = from,
                                 .fromMs = playedMs,
                                 .origin = m_touch.start(),
                                 .chapter = chapterAt(from)};
    }
    if (m_watch.seek && m_touch.dragging()) {
        SeekState& seek = *m_watch.seek;
        const ImVec2 at = m_touch.position();
        const float pull = c.dp(kFinePull);
        if (m_watch.fine) {
            // The strip follows the finger: a frame's width is one storyboard interval.
            std::int64_t stepMs = innertube::storyboardInterval(
                m_watch.storyboard, static_cast<int>(c.dp(kFilmstripFrame)), durationMs);
            if (stepMs <= 0) {
                stepMs = kFineFrameMs;
            }
            seek.targetMs -= static_cast<std::int64_t>(
                m_touch.dragDelta().x / c.dp(kFilmstripFrame) * static_cast<float>(stepMs));
            if (at.y - seek.origin.y > pull) {
                closeFineSeek(m_watch.fineResume);
                seek.origin = at;
            }
        } else if (seek.easy) {
            seek.targetMs = seek.fromMs + static_cast<std::int64_t>((at.x - seek.origin.x) / width *
                                                                    static_cast<float>(durationMs));
        } else {
            seek.targetMs = toMs(at.x);
            if (seek.origin.y - at.y > pull && !live) { // Lives have no storyboard.
                m_watch.fine = true;
                m_watch.fineResume = playing;
                m_usedFineSeek = true;
                m_player.setPaused(true);
                seek.origin = at;
                m_platform.haptic(Haptic::Seek);
            }
        }
        seek.targetMs = std::clamp<std::int64_t>(seek.targetMs, 0, durationMs);
        if (m_watch.fine) {
            m_watch.fineMs = seek.targetMs;
        } else if (seek.undo.update(std::abs(toX(seek.targetMs) - toX(seek.fromMs)) / c.dp(1),
                                    frame.time)) {
            m_platform.haptic(Haptic::Click);
        }
        if (const std::size_t chapter = chapterAt(seek.targetMs); chapter != seek.chapter) {
            seek.chapter = chapter;
            m_platform.haptic(Haptic::Tick);
        }
        m_watch.controlsShownAt = frame.time;
        frame.animating = true;
    } else if (m_watch.seek) {
        if (!m_watch.seek->undo.armed(frame.time)) {
            if (live) {
                seekLive(m_watch.seek->targetMs);
            } else {
                m_player.seek(m_watch.seek->targetMs * 1000);
            }
        }
        m_watch.seek.reset();
        m_watch.shownPreview.reset();
    }
    if (m_watch.fine && !m_watch.seek) {
        m_watch.fineMs = std::clamp<std::int64_t>(m_watch.fineMs, 0, durationMs);
    }

    // While seeking, the official app shows the storyboard frame at the finger over the video,
    // with the time in a pill, and hides every other control.
    const bool seeking = m_watch.seek.has_value();
    const bool hideControls = seeking || m_watch.fine;
    const float barY = max.y - c.dp(theme::kProgressHeight);
    if (m_watch.fine) {
        drawFineSeek(frame, min, max);
    } else if (seeking) {
        const SeekState& seek = *m_watch.seek;
        const bool undo = seek.undo.armed(frame.time);
        // A live stream's time is how far behind live it is.
        std::string label;
        if (undo) {
            label = tr(Text::ReleaseToCancel);
        } else if (live) {
            label = '-' + formatDuration((durationMs - seek.targetMs) / 1000);
        }
        drawScrubPreview(frame, min, max, seek.targetMs, barY, label);
        if (!seek.easy && !undo && !m_usedFineSeek && !m_watch.storyboard.levels.empty()) {
            const float gutter = c.dp(theme::kGutter);
            c.line({min.x + gutter,
                    barY - c.dp(kTimePillGap) * 0.5f - c.lineHeight(theme::kCaptionSize) * 0.5f},
                   width - gutter * 2, theme::kCaptionSize, theme::kTextPrimary,
                   tr(Text::PullUpForPrecise), TextAlign::Center);
        }
    }
    // The autoplay countdown replaces the controls once the video has ended.
    const bool repeatOne = m_watch.source.isQueue && m_watch.queueRepeat == WatchState::QueueRepeat::One;
    const bool autoplaying = !repeatOne && m_watch.endedAt >= 0 && m_settings.autoplay &&
                             !m_watch.autoplayCancelled && nextVideo().has_value();
    if (autoplaying) {
        drawAutoplay(frame, min, max);
    } else if (m_watch.controlsVisible && !hideControls) {
        c.rect(min, max, theme::kScrim);
        // Clean smoked-obsidian glass squircle (no horizontal seam, tight soft shadow).
        const auto drawGlassSquircle = [&](ImVec2 pos, float sizeDp, float roundDp, bool hero) {
            const float half = c.dp(sizeDp) * 0.5f;
            const float round = c.dp(roundDp);
            const ImVec2 bMin{pos.x - half, pos.y - half};
            const ImVec2 bMax{pos.x + half, pos.y + half};
            // Tight soft shadow behind the squircle.
            const float pad1 = c.dp(hero ? 2.5f : 1.8f);
            const float pad2 = c.dp(hero ? 5.0f : 3.5f);
            list->AddRectFilled({bMin.x - pad2, bMin.y - pad2 + c.dp(1.5f)},
                                {bMax.x + pad2, bMax.y + pad2 + c.dp(2.0f)},
                                IM_COL32(0, 0, 0, hero ? 26 : 18), round + pad2);
            list->AddRectFilled({bMin.x - pad1, bMin.y - pad1 + c.dp(1.0f)},
                                {bMax.x + pad1, bMax.y + pad1 + c.dp(1.5f)},
                                IM_COL32(0, 0, 0, hero ? 44 : 30), round + pad1);
            // Smooth dark smoked translucent glass fill.
            list->AddRectFilled(bMin, bMax,
                                hero ? IM_COL32(34, 38, 46, 190) : IM_COL32(16, 18, 24, 182),
                                round);
            // Subtle inner glass tint (full rounded rect, no harsh horizontal seam).
            const float inset = std::max(1.0f, c.dp(1.4f));
            list->AddRect(
                {bMin.x + inset, bMin.y + inset},
                {bMax.x - inset, bMax.y - inset},
                IM_COL32(255, 255, 255, hero ? 30 : 18),
                std::max(1.0f, round - inset), std::max(1.0f, c.dp(1.0f)), 0);
            // Thin silver/ice specular rim border.
            list->AddRect(bMin, bMax,
                          hero ? IM_COL32(230, 240, 255, 195) : IM_COL32(215, 230, 255, 125),
                          round, std::max(1.0f, c.dp(hero ? 1.3f : 1.0f)), 0);
        };
        const auto drawHollowDoubleChevron = [&](ImVec2 pos, float dir, ImU32 col) {
            const float stroke = std::max(1.0f, c.dp(1.65f));
            const float h = c.dp(5.8f);
            const float triW = c.dp(6.4f);
            const float gap = c.dp(0.8f);
            // Two crisp side-by-side hollow triangles (no overlap).
            const float firstBaseX = pos.x - dir * (triW + gap * 0.5f);
            const float firstTipX = firstBaseX + dir * triW;
            const float secondBaseX = firstTipX + dir * gap;
            const float secondTipX = secondBaseX + dir * triW;
            const auto drawTri = [&](float baseX, float tipX) {
                const ImVec2 p0{baseX, pos.y - h};
                const ImVec2 p1{tipX, pos.y};
                const ImVec2 p2{baseX, pos.y + h};
                list->AddLine(p0, p1, col, stroke);
                list->AddLine(p1, p2, col, stroke);
                list->AddLine(p2, p0, col, stroke);
            };
            drawTri(firstBaseX, firstTipX);
            drawTri(secondBaseX, secondTipX);
        };
        if (!loading) {
            const float heroSize = 58.0f;
            const float heroHalf = c.dp(heroSize) * 0.5f;
            drawGlassSquircle(center, heroSize, 17.0f, true);
            if (playing) {
                // Rounded plump pill-shaped white pause bars.
                const float barW = c.dp(6.5f);
                const float barH = c.dp(22.0f);
                const float gap = c.dp(3.6f);
                list->AddRectFilled({center.x - gap - barW, center.y - barH * 0.5f},
                                    {center.x - gap, center.y + barH * 0.5f},
                                    theme::kTextPrimary, barW * 0.5f);
                list->AddRectFilled({center.x + gap, center.y - barH * 0.5f},
                                    {center.x + gap + barW, center.y + barH * 0.5f},
                                    theme::kTextPrimary, barW * 0.5f);
            } else {
                const float ox = c.dp(2.0f);
                list->AddTriangleFilled({center.x - c.dp(8.0f) + ox, center.y - c.dp(10.5f)},
                                        {center.x - c.dp(8.0f) + ox, center.y + c.dp(10.5f)},
                                        {center.x + c.dp(10.0f) + ox, center.y},
                                        theme::kTextPrimary);
            }
            if (m_touch.tapped({center.x - heroHalf, center.y - heroHalf},
                               {center.x + heroHalf, center.y + heroHalf})) {
                m_player.setPaused(playing);
                if (state == media::PlayerState::Ended) {
                    m_player.seek(0);
                    m_player.setPaused(false);
                }
                m_watch.controlsShownAt = frame.time;
            }
        }
        // Previous and next flank play/pause in matching dark smoked-glass squircles.
        const auto skipButton = [&](float direction, bool enabled) {
            const ImVec2 position{center.x + direction * c.dp(kSkipOffset), center.y};
            const float half = c.dp(21.0f);
            drawGlassSquircle(position, 42.0f, 12.0f, false);
            const ImU32 col = enabled ? theme::kTextPrimary : IM_COL32(255, 255, 255, 165);
            drawHollowDoubleChevron(position, direction, col);
            if (!enabled) {
                return false;
            }
            return m_touch.tapped({position.x - half, position.y - half},
                                  {position.x + half, position.y + half});
        };
        if (skipButton(-1.0f, !m_watchHistory.empty())) {
            later([this] { playPrevious(); });
        }
        const auto next = nextVideo();
        if (skipButton(1.0f, next.has_value())) {
            later([this, next] { openVideo(next->first, next->second); });
        }
    }
    // The bar: filled up to the playing position and split at chapters; while seeking, a larger
    // handle follows the finger and the fill stays where playback is.
    const std::span<const innertube::Chapter> chapters =
        m_watch.info ? std::span<const innertube::Chapter>(m_watch.info->chapters)
                     : std::span<const innertube::Chapter>();
    if ((m_watch.controlsVisible || seeking) && !m_watch.fine && durationMs > 0) {
        const std::int64_t bufferedMs = live
                                            ? playedMs
                                            : std::clamp<std::int64_t>(
                                                  m_player.bufferedUs() / 1000, playedMs, durationMs);
        drawProgressBar(c, min.x, max.x, barY, max.y, toX(playedMs), toX(bufferedMs),
                        chapters, durationMs, seeking ? kSeekingChapterGap : kChapterGap);
        const ImVec2 thumbCenter{seeking ? toX(m_watch.seek->targetMs) : toX(playedMs),
                                 barY + c.dp(theme::kProgressHeight) * 0.5f};
        const float thumbR = c.dp(seeking ? theme::kScrubHandle : theme::kProgressHandle);
        const ImU32 accentGlow = (theme::kAccent & 0x00ffffffu) | (0x48u << 24);
        list->AddCircleFilled(thumbCenter, thumbR + c.dp(4.0f), accentGlow);
        list->AddCircleFilled(thumbCenter, thumbR, theme::kAccent);
    } else if (!m_fullscreen && !m_watch.fine && durationMs > 0) {
        // Passive chapter-split progress bar matching YouTube's 2 dp height and softer white tone.
        const float passiveY = max.y - c.dp(2.0f);
        const float playedX = toX(playedMs);
        drawProgressBar(c, min.x, max.x, passiveY, max.y, playedX, playedX, chapters, durationMs,
                        kChapterGap, IM_COL32(255, 255, 255, 190));
    }
    if (m_watch.controlsVisible && !hideControls && !autoplaying) {
        // Controls stay clear of a display cutout beside a fullscreen video.
        const float left = min.x + (m_fullscreen ? m_insets.left : 0);
        const float right = max.x - (m_fullscreen ? m_insets.right : 0);
        float timeX = left + c.dp(theme::kGutter);
        const float pillH = c.dp(23.0f);
        const float pillPadX = c.dp(10.0f);
        const float pillCenterY = barY - c.dp(18.0f);
        const float lineH = c.lineHeight(theme::kCaptionSize);
        const float textY = pillCenterY - lineH * 0.5f;
        std::string time;
        float dotSpace = 0.0f;
        if (live) {
            dotSpace = c.dp(kLiveDot + kLiveDotGap);
            time = tr(Text::Live);
            if (!live->atEdge) {
                time += "  -" + formatDuration((live->durationMs - live->playedMs) / 1000);
            }
        } else {
            time = formatDuration(playedMs / 1000) + " / " + formatDuration(durationMs / 1000);
            if (!chapters.empty()) {
                time += kChapterSeparator;
                time += chapters[chapterAt(playedMs)].title;
            }
        }
        // Smoked-glass capsule with thin silver/ice rim behind timestamp / LIVE badge.
        const float maxPillW = std::max(c.dp(40.0f), right - c.dp(kButtonInset * 2 + 6.0f) - timeX);
        const float textW = std::min(c.measure(theme::kCaptionSize, time).x,
                                     std::max(0.0f, maxPillW - pillPadX * 2.0f - dotSpace));
        const ImVec2 pillMin{timeX, pillCenterY - pillH * 0.5f};
        const ImVec2 pillMax{timeX + pillPadX * 2.0f + dotSpace + textW, pillCenterY + pillH * 0.5f};
        const float pillRound = pillH * 0.5f;
        list->AddRectFilled({pillMin.x - c.dp(1.5f), pillMin.y - c.dp(0.5f)},
                            {pillMax.x + c.dp(1.5f), pillMax.y + c.dp(1.5f)},
                            IM_COL32(0, 0, 0, 28), pillRound + c.dp(1.5f));
        list->AddRectFilled(pillMin, pillMax, IM_COL32(16, 18, 24, 182), pillRound);
        list->AddRect(pillMin, pillMax, IM_COL32(220, 236, 255, 125),
                      pillRound, std::max(1.0f, c.dp(1.0f)), 0);
        if (live) {
            list->AddCircleFilled({pillMin.x + pillPadX + c.dp(kLiveDot) * 0.5f, pillCenterY},
                                  c.dp(kLiveDot) * 0.5f,
                                  live->atEdge ? theme::kAccent : theme::kTextSecondary);
            if (!live->atEdge &&
                m_touch.tapped({pillMin.x, pillMin.y - c.dp(8.0f)},
                               {pillMax.x, pillMax.y + c.dp(8.0f)})) {
                seekLive(live->durationMs);
                m_watch.controlsShownAt = frame.time;
            }
        }
        c.line({pillMin.x + pillPadX + dotSpace, textY}, textW + c.dp(2.0f),
               theme::kCaptionSize, theme::kTextPrimary, time);

        // Compact top-right dark smoked-glass squircles (no horizontal seam).
        const auto drawTopSquircle = [&](ImVec2 pos) {
            const float half = c.dp(17.0f);
            const float round = c.dp(10.0f);
            const ImVec2 bMin{pos.x - half, pos.y - half};
            const ImVec2 bMax{pos.x + half, pos.y + half};
            list->AddRectFilled({bMin.x - c.dp(1.5f), bMin.y - c.dp(0.5f)},
                                {bMax.x + c.dp(1.5f), bMax.y + c.dp(1.5f)},
                                IM_COL32(0, 0, 0, 26), round + c.dp(1.5f));
            list->AddRectFilled(bMin, bMax, IM_COL32(16, 18, 24, 182), round);
            list->AddRect(bMin, bMax, IM_COL32(215, 230, 255, 125),
                          round, std::max(1.0f, c.dp(1.0f)), 0);
        };
        const ImVec2 settingsButton{right - c.dp(kButtonInset), min.y + c.dp(kButtonInset)};
        const float topHit = c.dp(22.0f);
        drawTopSquircle(settingsButton);
        // Minimal horizontal sliders/tune icon replacing the gear inside the player overlay.
        {
            const float stroke = std::max(1.0f, c.dp(1.55f));
            const float halfW = c.dp(8.0f);
            const float dy = c.dp(5.2f);
            const float knobR = c.dp(2.3f);
            const float kx[3] = {c.dp(-3.2f), c.dp(3.2f), c.dp(-1.8f)};
            const float ky[3] = {-dy, 0.0f, dy};
            for (int row = 0; row < 3; ++row) {
                const float y = settingsButton.y + ky[row];
                const float x = settingsButton.x + kx[row];
                list->AddLine({settingsButton.x - halfW, y}, {x - knobR, y},
                              theme::kTextPrimary, stroke);
                list->AddLine({x + knobR, y}, {settingsButton.x + halfW, y},
                              theme::kTextPrimary, stroke);
                list->AddCircle({x, y}, knobR, theme::kTextPrimary, 16, stroke);
            }
        }
        if (m_touch.tapped({settingsButton.x - topHit, settingsButton.y - topHit},
                           {settingsButton.x + topHit, settingsButton.y + topHit})) {
            m_watch.menu = PlayerMenu::Settings;
            m_watch.menuScroller.reset();
        }
        // Greyed out while tracks load and for videos without any.
        const auto& subtitles = *m_subtitles;
        const ImVec2 captionsButton{right - c.dp(kButtonInset + kTopButtonSpacing),
                                    min.y + c.dp(kButtonInset)};
        drawTopSquircle(captionsButton);
        if (subtitles.captions().tracks.empty()) {
            c.icon(Icon::Captions, captionsButton, 19.0f, IM_COL32(255, 255, 255, 165));
        } else {
            c.icon(subtitles.selection() ? Icon::CaptionsOn : Icon::Captions,
                   captionsButton, 19.0f, theme::kTextPrimary);
            if (m_touch.tapped({captionsButton.x - topHit, captionsButton.y - topHit},
                               {captionsButton.x + topHit, captionsButton.y + topHit})) {
                m_watch.menu = PlayerMenu::Subtitles;
                m_watch.menuScroller.reset();
            }
        }
        // Bare diagonal-expand / shrink arrows for fullscreen at bottom-right.
        const ImVec2 fsButton{right - c.dp(kButtonInset), barY - c.dp(18)};
        {
            const float stroke = std::max(1.0f, c.dp(1.85f));
            const float arm = c.dp(4.6f);
            const float ext = c.dp(7.2f);
            const ImVec2 tr{fsButton.x + ext, fsButton.y - ext};
            const ImVec2 bl{fsButton.x - ext, fsButton.y + ext};
            if (!m_fullscreen) {
                list->AddLine({fsButton.x + c.dp(2.0f), fsButton.y - c.dp(2.0f)}, tr,
                              theme::kTextPrimary, stroke);
                list->AddLine(tr, {tr.x - arm, tr.y}, theme::kTextPrimary, stroke);
                list->AddLine(tr, {tr.x, tr.y + arm}, theme::kTextPrimary, stroke);
                list->AddLine({fsButton.x - c.dp(2.0f), fsButton.y + c.dp(2.0f)}, bl,
                              theme::kTextPrimary, stroke);
                list->AddLine(bl, {bl.x + arm, bl.y}, theme::kTextPrimary, stroke);
                list->AddLine(bl, {bl.x, bl.y - arm}, theme::kTextPrimary, stroke);
            } else {
                const ImVec2 inTr{fsButton.x + c.dp(2.0f), fsButton.y - c.dp(2.0f)};
                const ImVec2 inBl{fsButton.x - c.dp(2.0f), fsButton.y + c.dp(2.0f)};
                list->AddLine(tr, inTr, theme::kTextPrimary, stroke);
                list->AddLine(inTr, {inTr.x + arm, inTr.y}, theme::kTextPrimary, stroke);
                list->AddLine(inTr, {inTr.x, inTr.y - arm}, theme::kTextPrimary, stroke);
                list->AddLine(bl, inBl, theme::kTextPrimary, stroke);
                list->AddLine(inBl, {inBl.x - arm, inBl.y}, theme::kTextPrimary, stroke);
                list->AddLine(inBl, {inBl.x, inBl.y + arm}, theme::kTextPrimary, stroke);
            }
        }
        if (m_touch.tapped({fsButton.x - topHit, fsButton.y - topHit},
                           {fsButton.x + topHit, fsButton.y + topHit})) {
            setFullscreen(!m_fullscreen);
            m_watch.controlsShownAt = frame.time;
        }
    }
    if (loading) {
        c.spinner(center, theme::kSpinnerSize * 1.4f, theme::kTextPrimary, frame.time);
        frame.animating = true;
    }
    list->PopClipRect();

    // Precise seeking keeps the video for itself: only its buttons react.
    if (m_touch.tapped(min, max) && !m_watch.fine) {
        const float tapX = m_touch.position().x;
        const float boxW = max.x - min.x;
        const int side = tapX < min.x + boxW * 0.38f ? -1 : (tapX > max.x - boxW * 0.38f ? 1 : 0);
        constexpr double kDoubleTapWindow = 0.30; // seconds
        if (side != 0 && durationMs > 0 && side == m_watch.lastTapSide &&
            frame.time - m_watch.lastTapAt <= kDoubleTapWindow) {
            const std::int64_t stepMs = static_cast<std::int64_t>(m_settings.seekStepSeconds) * 1000;
            const std::int64_t targetMs = std::clamp<std::int64_t>(
                playedMs + static_cast<std::int64_t>(side) * stepMs, 0, durationMs);
            if (live) {
                seekLive(targetMs);
            } else {
                m_player.seek(targetMs * 1000);
            }
            m_watch.lastTapAt = frame.time; // Chain rapid taps silently.
            m_watch.controlsShownAt = frame.time;
            m_watch.controlsVisible = false;
        } else {
            m_watch.lastTapSide = side;
            m_watch.lastTapAt = frame.time;
            m_watch.controlsVisible = !m_watch.controlsVisible;
            m_watch.controlsShownAt = frame.time;
        }
    }
    // While playing, video frames wake the loop: the clock and the auto-hide follow them.
}

bool App::holdForSpeed(Frame& frame, ImVec2 min, ImVec2 max, float pillTop) {
    // A drag (scrubbing, pulling the video down) is not a hold: pressed() ends past the slop.
    const bool pressing = m_touch.pressed(min, max);
    // A broadcast plays at the edge: 2x would run out of stream within seconds.
    if (!m_speedHeld && pressing && m_player.state() == media::PlayerState::Playing &&
        !m_player.live()) {
        if (m_touch.pressDuration() >= kHoldSeconds) {
            m_speedHeld = true;
            m_player.setSpeed(kHeldSpeed);
            m_platform.haptic(Haptic::LongPress); // The official app vibrates as 2x starts.
        } else {
            frame.animating = true; // Wake up when the hold is long enough.
        }
    }
    if (m_speedHeld && !pressing) {
        m_speedHeld = false;
        m_player.setSpeed(m_speed);
        std::ignore = m_touch.tapped(min, max); // The release ends the hold, nothing else.
    }
    if (!m_speedHeld) {
        return false;
    }

    // "2x ▸▸" pill, top centre, as in the official app.
    drawPill(frame.canvas, (min.x + max.x) * 0.5f, pillTop, tr(Text::HeldSpeed), Icon::FastForward);
    frame.animating = true;
    return true;
}

void App::drawPill(const Canvas& c, float centreX, float top, std::string_view label,
                   std::optional<Icon> icon) {
    constexpr float kIcon = 16;   // dp
    constexpr float kHeight = 32; // dp
    const float gap = c.dp(4);
    const float padding = c.dp(theme::kGutter);
    const float textWidth = c.measure(theme::kBodySize, label).x;
    const float width = padding * 2 + textWidth + (icon ? gap + c.dp(kIcon) : 0);
    const ImVec2 pillMin{centreX - width * 0.5f, top};
    const ImVec2 pillMax{pillMin.x + width, top + c.dp(kHeight)};
    c.rect(pillMin, pillMax, theme::kBadge, theme::kPillRadius);
    const float centerY = (pillMin.y + pillMax.y) * 0.5f;
    c.text({pillMin.x + padding, centerY - c.lineHeight(theme::kBodySize) * 0.5f}, theme::kBodySize,
           theme::kTextPrimary, label);
    if (icon) {
        c.icon(*icon, {pillMin.x + padding + textWidth + gap + c.dp(kIcon) * 0.5f, centerY}, kIcon,
               theme::kTextPrimary);
    }
}

void App::drawZoomableVideo(Frame& frame, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const float fill = m_videoSurface->fillZoom(min, max);
    float zoom = m_zoom;
    bool pinching = false;
    if (m_touch.startedIn(min, max)) {
        if (const auto scale = m_touch.pinchScale()) {
            zoom = std::clamp(m_zoom * *scale, 1.0f, kMaxZoom);
            pinching = true;
            frame.animating = true;
        } else if (const auto ended = m_touch.pinchEnded()) {
            const float settled = m_zoom * *ended;
            if (settled < (1 + fill) * 0.5f) {
                m_zoom = 1;
            } else if (settled <= fill * kFillSnap) {
                m_zoom = fill;
                m_zoomedToFillAt = frame.time;
            } else {
                m_zoom = std::min(settled, kMaxZoom);
            }
            // The official app clicks as the video settles fitted or filling, not at a free zoom.
            if (m_zoom == 1 || m_zoom == fill) {
                m_platform.haptic(Haptic::Click);
            }
            zoom = m_zoom;
        }
    }
    m_videoSurface->draw(c.list(), min, max, zoom);

    const float centreX = (min.x + max.x) * 0.5f;
    const float top = min.y + c.dp(kZoomPillTop);
    const bool nearFill = zoom > (1 + fill) * 0.5f && zoom <= fill * kFillSnap;
    // A tick as the pinch reaches the zoom that snaps to fill.
    if (pinching && nearFill && !m_pinchNearFill) {
        m_platform.haptic(Haptic::Tick);
    }
    m_pinchNearFill = pinching && nearFill;
    if (pinching && !nearFill && zoom > 1) {
        // Circled factor, e.g. "2.7x".
        const float radius = c.dp(kZoomBadgeSize) * 0.5f;
        const ImVec2 centre{centreX, top + radius};
        c.list()->AddCircle(centre, radius, theme::kTextPrimary, 0, c.dp(kZoomBadgeStroke));
        const std::string label = std::format("{:.1f}x", zoom);
        const ImVec2 size = c.measure(theme::kBodySize, label);
        c.text({centre.x - size.x * 0.5f, centre.y - c.lineHeight(theme::kBodySize) * 0.5f},
               theme::kBodySize, theme::kTextPrimary, label);
    } else if ((pinching && nearFill) || (m_zoom == fill && m_zoomedToFillAt >= 0 &&
                                          frame.time - m_zoomedToFillAt < kZoomPillSeconds)) {
        drawPill(c, centreX, top, tr(Text::ZoomedToFill));
        frame.animating = true;
    }
}

void App::drawPlayerMenu(Frame& frame, ImVec2 min, ImVec2 max, bool bottomSheet) {
    std::vector<MenuRow> rows;
    switch (m_watch.menu) {
    case PlayerMenu::None:
        return;
    case PlayerMenu::Settings: {
        std::vector<PlayerMenu> targets;
        const auto qualities = m_player.qualities();
        const std::optional<std::size_t> current = m_player.currentQuality();
        std::string quality(tr(Text::Quality));
        if (current && *current < qualities.size()) {
            quality += " · ";
            if (m_player.autoQuality()) {
                quality +=
                    std::string(tr(Text::AutoQuality)) + " (" + qualities[*current].label + ')';
            } else {
                quality += qualities[*current].label;
            }
        }
        rows.push_back({std::move(quality), false, true, false, Icon::Tune});
        targets.push_back(PlayerMenu::Quality);

        const auto audioTracks = m_player.audioTracks();
        if (audioTracks.size() > 1) {
            std::string audioLabel(tr(Text::AudioTrack));
            if (const auto currentAudio = m_player.currentAudioTrack();
                currentAudio && *currentAudio < audioTracks.size()) {
                audioLabel += " · " + audioTracks[*currentAudio].label;
            }
            rows.push_back({std::move(audioLabel), false, true, false, Icon::Mic});
            targets.push_back(PlayerMenu::AudioTrack);
        }

        if (!m_player.live()) {
            rows.push_back(
                {std::string(tr(Text::PlaybackSpeed)) + " · " + speedLabel(m_speed), false, true, false, Icon::Speed});
            targets.push_back(PlayerMenu::Speed);
        }
        rows.push_back({std::string(tr(Text::StableVolume)), m_settings.stableVolume, false, true, Icon::StableVolume});
        targets.push_back(PlayerMenu::StableVolume);
        rows.push_back({std::string(tr(Text::AmbientMode)), m_settings.ambientMode, false, true, Icon::AmbientMode});
        targets.push_back(PlayerMenu::AmbientMode);
        if (const auto tapped = drawMenu(frame, min, max, tr(Text::Settings), rows, bottomSheet)) {
            if (targets[*tapped] == PlayerMenu::StableVolume) {
                m_settings.stableVolume = !m_settings.stableVolume;
                m_player.setStableVolume(m_settings.stableVolume);
                m_previewPlayer.setStableVolume(m_settings.stableVolume);
                m_settings.save(m_platform.dataDirectory() / kSettingsFile);
            } else if (targets[*tapped] == PlayerMenu::AmbientMode) {
                m_settings.ambientMode = !m_settings.ambientMode;
                m_settings.save(m_platform.dataDirectory() / kSettingsFile);
            } else {
                m_watch.menu = targets[*tapped];
                m_watch.menuScroller.reset();
            }
        }
        break;
    }
    case PlayerMenu::StableVolume:
    case PlayerMenu::AmbientMode:
        break;
    case PlayerMenu::AudioTrack: {
        const auto audioTracks = m_player.audioTracks();
        const std::optional<std::size_t> currentAudio = m_player.currentAudioTrack();
        for (std::size_t index = 0; index < audioTracks.size(); ++index) {
            rows.push_back({audioTracks[index].label, currentAudio == index});
        }
        if (const auto tapped = drawMenu(frame, min, max, tr(Text::AudioTrack), rows, bottomSheet)) {
            m_player.selectAudioTrack(*tapped);
            m_watch.menu = PlayerMenu::None;
        }
        break;
    }
    case PlayerMenu::Speed: {
        for (const float speed : kSpeeds) {
            rows.push_back({speedLabel(speed), speed == m_speed});
        }
        if (const auto tapped = drawMenu(frame, min, max, tr(Text::PlaybackSpeed), rows, bottomSheet)) {
            m_speed = kSpeeds[*tapped];
            m_player.setSpeed(m_speed);
            m_watch.menu = PlayerMenu::None;
        }
        break;
    }
    case PlayerMenu::Quality: {
        const auto qualities = m_player.qualities();
        const std::optional<std::size_t> current = m_player.currentQuality();
        const bool automatic = m_player.autoQuality();
        MenuRow& autoRow = rows.emplace_back(std::string(tr(Text::AutoQuality)), automatic);
        if (automatic && current) {
            autoRow.label += " (" + qualities[*current].label + ')';
        }
        for (std::size_t index = 0; index < qualities.size(); ++index) {
            rows.push_back({qualities[index].label, !automatic && current == index});
        }
        if (const auto tapped = drawMenu(frame, min, max, tr(Text::Quality), rows, bottomSheet)) {
            m_player.selectQuality(*tapped == 0 ? std::nullopt : std::optional{*tapped - 1});
            m_watch.menu = PlayerMenu::None;
        }
        break;
    }
    case PlayerMenu::Subtitles: {
        // Off, each track, then auto-translate when the server can translate.
        const auto& captions = m_subtitles->captions();
        const auto& selection = m_subtitles->selection();
        rows.push_back({std::string(tr(Text::SubtitlesOff)), !selection});
        for (std::size_t index = 0; index < captions.tracks.size(); ++index) {
            const auto& track = captions.tracks[index];
            std::string label = track.name;
            if (label.empty()) {
                label = track.language;
                if (track.autoGenerated) {
                    label += " (" + std::string(tr(Text::AutoGenerated)) + ')';
                }
            }
            rows.push_back({std::move(label), selection && selection->track == index &&
                                                  selection->translateTo.empty()});
        }
        const bool translatable =
            !captions.translations.empty() &&
            std::ranges::any_of(captions.tracks, &innertube::CaptionTrack::translatable);
        if (translatable) {
            MenuRow& translate =
                rows.emplace_back(std::string(tr(Text::AutoTranslate)), false, true);
            if (selection && !selection->translateTo.empty()) {
                translate.selected = true;
                for (const auto& language : captions.translations) {
                    if (language.code == selection->translateTo) {
                        translate.label += " (" + language.name + ')';
                    }
                }
            }
        }
        if (const auto tapped = drawMenu(frame, min, max, tr(Text::Subtitles), rows, bottomSheet)) {
            if (*tapped == 0) {
                m_subtitles->select(std::nullopt);
            } else if (*tapped <= captions.tracks.size()) {
                m_subtitles->select(innertube::CaptionSelection{.track = *tapped - 1});
            } else {
                m_watch.menu = PlayerMenu::Translations;
                m_watch.menuScroller.reset();
                break;
            }
            m_watch.menu = PlayerMenu::None;
        }
        break;
    }
    case PlayerMenu::Translations: {
        const auto& captions = m_subtitles->captions();
        const auto& selection = m_subtitles->selection();
        for (const auto& language : captions.translations) {
            rows.push_back({language.name, selection && selection->translateTo == language.code});
        }
        if (const auto tapped = drawMenu(frame, min, max, tr(Text::AutoTranslate), rows, bottomSheet)) {
            // Translate the track on screen, else the one in the language picked before.
            innertube::CaptionChoice choice = innertube::choiceOf(captions, selection);
            if (choice.language.empty()) {
                const auto source =
                    std::ranges::find_if(captions.tracks, &innertube::CaptionTrack::translatable);
                choice.language = source->language; // The menu row requires one.
            }
            choice.translateTo = captions.translations[*tapped].code;
            m_subtitles->select(innertube::resolve(captions, choice));
            m_watch.menu = PlayerMenu::None;
        }
        break;
    }
    }
}

std::optional<std::size_t> App::drawMenu(Frame& frame, ImVec2 min, ImVec2 max,
                                         std::string_view title, std::span<const MenuRow> rows,
                                         bool bottomSheet) {
    const float kRowHeight = bottomSheet ? 48.0f : 40.0f; // dp
    constexpr float kWidth = 260;                         // dp
    constexpr float kRadio = 8;                           // dp, radio button radius.
    const Canvas& c = frame.canvas;
    if (bottomSheet) {
        c.list()->AddRectFilled(min, {max.x, max.y + m_insets.bottom}, IM_COL32(0, 0, 0, 145));
    } else {
        c.rect(min, max, theme::kBadge);
    }

    // A title row, then the rows, scrolling when they do not fit.
    const float gutter = c.dp(theme::kGutter);
    const float rowHeight = c.dp(kRowHeight);
    const float sideMargin = bottomSheet ? c.dp(10.0f) : gutter;
    const float bottomMargin = bottomSheet ? c.dp(10.0f) : 0.0f;
    const float handlePad = bottomSheet ? c.dp(16.0f) : 0.0f;
    const float bottomPad = bottomSheet ? c.dp(8.0f) : 0.0f;
    const float content = rowHeight * static_cast<float>(rows.size());
    const float maxHeight = max.y - min.y - (bottomSheet ? (bottomMargin + c.dp(12.0f)) : gutter);
    const float height = std::min(handlePad + rowHeight + content + bottomPad, maxHeight);
    const float width = bottomSheet ? std::min(c.dp(520.0f), max.x - min.x - sideMargin * 2.0f)
                                    : std::min(c.dp(kWidth), max.x - min.x - gutter * 2);
    const ImVec2 panelMin{
        (min.x + max.x - width) * 0.5f,
        bottomSheet ? (max.y - bottomMargin - height) : (min.y + max.y - height) * 0.5f};
    const ImVec2 panelMax{panelMin.x + width, panelMin.y + height};
    if (bottomSheet) {
        c.list()->AddRectFilled(panelMin, panelMax, theme::kSurfaceRaised, c.dp(18.0f));
        const float handleW = c.dp(36.0f);
        const float handleH = c.dp(4.0f);
        const float cx = (panelMin.x + panelMax.x) * 0.5f;
        const float cy = panelMin.y + c.dp(9.0f);
        c.list()->AddRectFilled({cx - handleW * 0.5f, cy - handleH * 0.5f},
                                {cx + handleW * 0.5f, cy + handleH * 0.5f},
                                theme::kTrack, handleH * 0.5f);
    } else {
        c.rect(panelMin, panelMax, theme::kSurfaceRaised, theme::kCornerRadius);
    }

    const auto textY = [&](float rowTop, float size) {
        return rowTop + (rowHeight - c.lineHeight(size)) * 0.5f;
    };
    const float titleTop = panelMin.y + handlePad;
    c.text({panelMin.x + gutter, textY(titleTop, bottomSheet ? theme::kBodySize : theme::kCaptionSize)},
           bottomSheet ? theme::kBodySize : theme::kCaptionSize,
           bottomSheet ? theme::kTextPrimary : theme::kTextSecondary, title);

    const ImVec2 listMin{panelMin.x, titleTop + rowHeight};
    const ImVec2 listMax{panelMax.x, panelMax.y - bottomPad};
    m_watch.menuScroller.update(m_touch, listMin, listMax, content, frame.seconds, c.dp(1));
    frame.animating |= m_watch.menuScroller.moving();
    ImDrawList* list = c.list();
    list->PushClipRect(listMin, listMax, true);
    std::optional<std::size_t> tapped;
    for (std::size_t row = 0; row < rows.size(); ++row) {
        const float top =
            listMin.y + rowHeight * static_cast<float>(row) - m_watch.menuScroller.offset();
        if (top + rowHeight < listMin.y || top > listMax.y) {
            continue;
        }
        const ImVec2 rowMin{panelMin.x, std::max(top, listMin.y)};
        const ImVec2 rowMax{panelMax.x, std::min(top + rowHeight, listMax.y)};
        const MenuRow& entry = rows[row];
        drawPressed(frame, rowMin, rowMax);
        const float leadRadius = entry.icon ? c.dp(11.0f) : c.dp(kRadio);
        const ImVec2 radio{panelMin.x + gutter + leadRadius, top + rowHeight * 0.5f};
        const float labelX = radio.x + leadRadius + gutter;
        if (entry.icon) {
            c.icon(*entry.icon, radio, 20.0f, theme::kTextPrimary);
        }
        if (entry.toggle) {
            const float trackW = c.dp(36.0f);
            const float trackH = c.dp(20.0f);
            const ImVec2 tMin{panelMax.x - gutter - trackW, radio.y - trackH * 0.5f};
            const ImVec2 tMax{panelMax.x - gutter, radio.y + trackH * 0.5f};
            list->AddRectFilled(tMin, tMax,
                                entry.selected ? IM_COL32(150, 150, 155, 255) : theme::kTrack,
                                trackH * 0.5f);
            const float thumbR = trackH * 0.5f - c.dp(2.5f);
            const float thumbX = entry.selected ? (tMax.x - c.dp(2.5f) - thumbR)
                                                : (tMin.x + c.dp(2.5f) + thumbR);
            list->AddCircleFilled({thumbX, radio.y}, thumbR,
                                  entry.selected ? theme::kTextPrimary : IM_COL32(190, 190, 195, 255));
            c.line({labelX, textY(top, theme::kBodySize)},
                   tMin.x - labelX - gutter,
                   theme::kBodySize, theme::kTextPrimary, entry.label);
        } else {
            if (entry.submenu) {
                c.icon(Icon::ChevronRight, {panelMax.x - gutter - c.dp(kRadio), radio.y},
                       theme::kIconSize, theme::kTextSecondary);
            }
            if (!entry.icon) {
                if (!entry.submenu || entry.selected) {
                    list->AddCircle(radio, c.dp(kRadio),
                                    entry.selected ? theme::kTextPrimary : theme::kTrack, 0,
                                    c.dp(theme::kIconStroke));
                }
                if (entry.selected) {
                    list->AddCircleFilled(radio, c.dp(kRadio) * 0.5f, theme::kTextPrimary);
                }
            }
            c.line({labelX, textY(top, theme::kBodySize)},
                   panelMax.x - labelX - gutter - (entry.submenu ? c.dp(kRadio * 2) : 0),
                   theme::kBodySize, theme::kTextPrimary, entry.label);
        }
        if (m_touch.tapped(rowMin, rowMax)) {
            tapped = row;
        }
    }
    list->PopClipRect();
    // Taps on the title are swallowed; taps outside the panel close it.
    if (!m_touch.tapped(panelMin, panelMax) && m_touch.tapped(min, max)) {
        m_watch.menu = PlayerMenu::None;
    }
    return tapped;
}

void App::drawLanguageDialog(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr float kWidth = 304.0f;
    constexpr float kPadding = 22.0f;
    constexpr int kChoices = 9;

    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    ImDrawList* list = c.list();

    // Darken the screen behind the dialog (Material modal scrim).
    list->AddRectFilled(min, max, IM_COL32(0x00, 0x00, 0x00, 0x88));

    const float gutter = c.dp(theme::kGutter);
    const float dp = c.dp(1.0f);
    const float width = std::min(c.dp(kWidth), max.x - min.x - gutter * 3.0f);
    const float pad = c.dp(kPadding);

    const float titleH = c.lineHeight(theme::kSheetTitleSize);
    const float headerH = pad + titleH + c.dp(16.0f);
    const float footerH = c.dp(50.0f);
    const float sectionH = c.dp(32.0f);
    const float rowH = c.dp(62.0f);
    const float contentHeight = sectionH * 2.0f + rowH * static_cast<float>(kChoices + 1) + c.dp(8.0f);

    const float maxDialogH = max.y - min.y - gutter * 4.0f;
    const float height = std::min(maxDialogH, headerH + contentHeight + footerH);

    const ImVec2 panelMin{(min.x + max.x - width) * 0.5f,
                          (min.y + max.y - height) * 0.5f};
    const ImVec2 panelMax{panelMin.x + width, panelMin.y + height};

    c.rect(panelMin, panelMax, theme::kSurfaceRaised, c.dp(4.0f));

    const Language activeLang = languageForChoice(m_settings.language, m_platform.locale().language);

    const std::string_view dialogTitle = tr(Text::LanguageDialogTitle);
    const std::string_view allHeader = tr(Text::LanguageAll);
    const std::string_view cancelLabel = tr(Text::Cancel);
    std::string_view currentHeader = "Idioma actual";
    switch (activeLang) {
    case Language::English:
        currentHeader = "Current language";
        break;
    case Language::French:
        currentHeader = "Langue actuelle";
        break;
    case Language::Spanish:
        currentHeader = "Idioma actual";
        break;
    case Language::Portuguese:
        currentHeader = "Idioma atual";
        break;
    case Language::German:
        currentHeader = "Aktuelle Sprache";
        break;
    case Language::Italian:
        currentHeader = "Lingua attuale";
        break;
    case Language::Indonesian:
        currentHeader = "Bahasa saat ini";
        break;
    case Language::Polish:
        currentHeader = "Obecny język";
        break;
    }

    // Header title + subtle bottom divider.
    medium.text({panelMin.x + pad, panelMin.y + pad}, theme::kSheetTitleSize, theme::kTextPrimary,
                dialogTitle);
    const float headerBottom = panelMin.y + headerH;
    list->AddLine({panelMin.x, headerBottom}, {panelMax.x, headerBottom}, theme::kDivider,
                  std::max(1.0f, dp));

    const ImVec2 listMin{panelMin.x, headerBottom};
    const ImVec2 listMax{panelMax.x, panelMax.y - footerH};

    m_languageScroller.update(m_touch, listMin, listMax, contentHeight, frame.seconds, dp);
    frame.animating |= m_languageScroller.moving();

    const float curOffset = m_languageScroller.offset();
    const bool moved = std::abs(curOffset - m_langLastOffset) > 0.5f;
    m_langLastOffset = curOffset;
    if (m_languageScroller.moving() || moved) {
        m_langScrollIdle = 0.0f;
    } else if (m_langScrollIdle < 10.0f) {
        m_langScrollIdle += std::max(0.0f, frame.seconds);
    }

    const auto labelForChoice = [&](int choice) -> std::pair<std::string_view, std::string_view> {
        switch (choice) {
        case 0:
            switch (activeLang) {
            case Language::English:
                return {"Phone default", "System default"};
            case Language::French:
                return {"Téléphone", "Par défaut du système"};
            case Language::Spanish:
                return {"Teléfono", "Predeterminado del sistema"};
            case Language::Portuguese:
                return {"Telefone", "Padrão do sistema"};
            case Language::German:
                return {"Telefon", "Systemstandard"};
            case Language::Italian:
                return {"Telefono", "Predefinito del sistema"};
            case Language::Indonesian:
                return {"Ponsel", "Default sistem"};
            case Language::Polish:
                return {"Telefon", "Domyślny systemu"};
            }
            break;
        case 1:
            switch (activeLang) {
            case Language::English:
                return {"English", "English"};
            case Language::French:
                return {"anglais", "English"};
            case Language::Spanish:
                return {"inglés", "English"};
            case Language::Portuguese:
                return {"inglês", "English"};
            case Language::German:
                return {"Englisch", "English"};
            case Language::Italian:
                return {"inglese", "English"};
            case Language::Indonesian:
                return {"Inggris", "English"};
            case Language::Polish:
                return {"angielski", "English"};
            }
            break;
        case 2:
            switch (activeLang) {
            case Language::English:
                return {"French", "Français"};
            case Language::French:
                return {"français", "Français"};
            case Language::Spanish:
                return {"francés", "Français"};
            case Language::Portuguese:
                return {"francês", "Français"};
            case Language::German:
                return {"Französisch", "Français"};
            case Language::Italian:
                return {"francese", "Français"};
            case Language::Indonesian:
                return {"Prancis", "Français"};
            case Language::Polish:
                return {"francuski", "Français"};
            }
            break;
        case 3:
            switch (activeLang) {
            case Language::English:
                return {"Spanish", "Español"};
            case Language::French:
                return {"espagnol", "Español"};
            case Language::Spanish:
                return {"español", "Español"};
            case Language::Portuguese:
                return {"espanhol", "Español"};
            case Language::German:
                return {"Spanisch", "Español"};
            case Language::Italian:
                return {"spagnolo", "Español"};
            case Language::Indonesian:
                return {"Spanyol", "Español"};
            case Language::Polish:
                return {"hiszpański", "Español"};
            }
            break;
        case 4:
            switch (activeLang) {
            case Language::English:
                return {"Portuguese", "Português"};
            case Language::French:
                return {"portugais", "Português"};
            case Language::Spanish:
                return {"portugués", "Português"};
            case Language::Portuguese:
                return {"português", "Português"};
            case Language::German:
                return {"Portugiesisch", "Português"};
            case Language::Italian:
                return {"portoghese", "Português"};
            case Language::Indonesian:
                return {"Portugis", "Português"};
            case Language::Polish:
                return {"portugalski", "Português"};
            }
            break;
        case 5:
            switch (activeLang) {
            case Language::English:
                return {"German", "Deutsch"};
            case Language::French:
                return {"allemand", "Deutsch"};
            case Language::Spanish:
                return {"alemán", "Deutsch"};
            case Language::Portuguese:
                return {"alemão", "Deutsch"};
            case Language::German:
                return {"Deutsch", "Deutsch"};
            case Language::Italian:
                return {"tedesco", "Deutsch"};
            case Language::Indonesian:
                return {"Jerman", "Deutsch"};
            case Language::Polish:
                return {"niemiecki", "Deutsch"};
            }
            break;
        case 6:
            switch (activeLang) {
            case Language::English:
                return {"Italian", "Italiano"};
            case Language::French:
                return {"italien", "Italiano"};
            case Language::Spanish:
                return {"italiano", "Italiano"};
            case Language::Portuguese:
                return {"italiano", "Italiano"};
            case Language::German:
                return {"Italienisch", "Italiano"};
            case Language::Italian:
                return {"italiano", "Italiano"};
            case Language::Indonesian:
                return {"Italia", "Italiano"};
            case Language::Polish:
                return {"włoski", "Italiano"};
            }
            break;
        case 7:
            switch (activeLang) {
            case Language::English:
                return {"Indonesian", "Indonesia"};
            case Language::French:
                return {"indonésien", "Indonesia"};
            case Language::Spanish:
                return {"indonesio", "Indonesia"};
            case Language::Portuguese:
                return {"indonésio", "Indonesia"};
            case Language::German:
                return {"Indonesisch", "Indonesia"};
            case Language::Italian:
                return {"indonesiano", "Indonesia"};
            case Language::Indonesian:
                return {"Indonesia", "Indonesia"};
            case Language::Polish:
                return {"indonezyjski", "Indonesia"};
            }
            break;
        default:
            switch (activeLang) {
            case Language::English:
                return {"Polish", "Polski"};
            case Language::French:
                return {"polonais", "Polski"};
            case Language::Spanish:
                return {"polaco", "Polski"};
            case Language::Portuguese:
                return {"polonês", "Polski"};
            case Language::German:
                return {"Polnisch", "Polski"};
            case Language::Italian:
                return {"polacco", "Polski"};
            case Language::Indonesian:
                return {"Polandia", "Polski"};
            case Language::Polish:
                return {"polski", "Polski"};
            }
            break;
        }
        return {"English", "English"};
    };

    const float radius = c.dp(9.0f);
    const float radioX = panelMin.x + pad + radius;
    const float textX = radioX + radius + c.dp(20.0f);
    const float titleLineH = c.lineHeight(theme::kTitleSize);
    const float subLineH = c.lineHeight(theme::kBodySize);
    const float captionH = c.lineHeight(theme::kCaptionSize);

    list->PushClipRect(listMin, listMax, true);

    float y = listMin.y - curOffset;

    const auto drawSectionTitle = [&](std::string_view heading) {
        if (y + sectionH >= listMin.y && y <= listMax.y) {
            c.text({panelMin.x + pad, y + (sectionH - captionH) * 0.5f + c.dp(2.0f)},
                   theme::kCaptionSize, theme::kTextSecondary, heading);
        }
        y += sectionH;
    };

    const auto drawLanguageItem = [&](int choice, bool forceSelected) {
        const float top = y;
        const float bot = y + rowH;
        y += rowH;
        if (bot < listMin.y || top > listMax.y) {
            return;
        }
        const ImVec2 rowMin{panelMin.x, std::max(top, listMin.y)};
        const ImVec2 rowMax{panelMax.x, std::min(bot, listMax.y)};
        drawPressed(frame, rowMin, rowMax);

        const ImVec2 radio{radioX, top + rowH * 0.5f};
        const bool selected = forceSelected || (m_settings.language == choice);
        list->AddCircle(radio, radius, selected ? theme::kLink : theme::kTextSecondary, 24,
                        c.dp(1.8f));
        if (selected) {
            list->AddCircleFilled(radio, radius * 0.52f, theme::kLink, 20);
        }

        const auto [primaryLabel, secondaryLabel] = labelForChoice(choice);
        const float blockH = titleLineH + c.dp(3.0f) + subLineH;
        const float textTop = top + (rowH - blockH) * 0.5f;
        medium.text({textX, textTop}, theme::kTitleSize, theme::kTextPrimary, primaryLabel);
        c.text({textX, textTop + titleLineH + c.dp(3.0f)}, theme::kBodySize,
               theme::kTextSecondary, secondaryLabel);

        if (!m_languageScroller.moving() && m_touch.tapped(rowMin, rowMax)) {
            m_settings.language = choice;
            m_languagePending = choice;
            m_languageDialogOpen = false;
            m_languageConfirmOpen = false;
            m_langScrollIdle = 99.0f;
            m_langLastOffset = 0.0f;
            later([this, choice] {
                setLanguage(languageForChoice(choice, m_platform.locale().language));
                applySettings();
            });
        }
    };

    // "Idioma actual" section.
    drawSectionTitle(currentHeader);
    drawLanguageItem(std::clamp(m_settings.language, 0, kChoices - 1), true);

    // "Todos los idiomas" scrollable section.
    drawSectionTitle(allHeader);
    for (int i = 0; i < kChoices; ++i) {
        drawLanguageItem(i, false);
    }

    // Thin right-edge scrollbar shown only while scrolling, fading out smoothly when stopped.
    const float viewH = listMax.y - listMin.y;
    if (contentHeight > viewH + 1.0f) {
        constexpr float kHoldSeconds = 2.50f;
        constexpr float kFadeSeconds = 0.50f;
        float barAlpha = 0.0f;
        if (m_langScrollIdle < kHoldSeconds) {
            barAlpha = 1.0f;
            frame.animating = true;
        } else if (m_langScrollIdle < kHoldSeconds + kFadeSeconds) {
            barAlpha = 1.0f - (m_langScrollIdle - kHoldSeconds) / kFadeSeconds;
            frame.animating = true;
        }
        if (barAlpha > 0.01f) {
            const float thumbH = std::clamp(viewH * (viewH / contentHeight), c.dp(36.0f), c.dp(72.0f));
            const float maxOff = std::max(1.0f, contentHeight - viewH);
            const float frac = std::clamp(curOffset / maxOff, 0.0f, 1.0f);
            const float thumbY = listMin.y + (viewH - thumbH) * frac;
            const float barW = c.dp(3.0f);
            const ImU32 baseCol = theme::kTextSecondary;
            const unsigned int baseA = (baseCol >> IM_COL32_A_SHIFT) & 0xFFu;
            const unsigned int scaledA = static_cast<unsigned int>(static_cast<float>(baseA) * barAlpha * 0.65f);
            const ImU32 barCol = (baseCol & ~(0xFFu << IM_COL32_A_SHIFT)) | (scaledA << IM_COL32_A_SHIFT);
            list->AddRectFilled({panelMax.x - barW - c.dp(4.0f), thumbY},
                                {panelMax.x - c.dp(4.0f), thumbY + thumbH}, barCol,
                                barW * 0.5f);
        }
    }

    list->PopClipRect();

    // Footer divider + plain right-aligned "Cancelar" text button.
    list->AddLine({panelMin.x, listMax.y}, {panelMax.x, listMax.y}, theme::kDivider,
                  std::max(1.0f, dp));

    const float cancelW = medium.measure(theme::kBodySize, cancelLabel).x + c.dp(24.0f);
    const float cancelH = c.dp(36.0f);
    const ImVec2 cancelMax{panelMax.x - c.dp(12.0f), panelMax.y - (footerH - cancelH) * 0.5f};
    const ImVec2 cancelMin{cancelMax.x - cancelW, cancelMax.y - cancelH};
    drawPressed(frame, cancelMin, cancelMax);
    medium.text({cancelMin.x + c.dp(12.0f),
                 cancelMin.y + (cancelH - c.lineHeight(theme::kBodySize)) * 0.5f},
                theme::kBodySize, theme::kTextPrimary, cancelLabel);
    if (m_touch.tapped(cancelMin, cancelMax)) {
        m_languageDialogOpen = false;
        m_languageConfirmOpen = false;
        m_langScrollIdle = 99.0f;
        m_langLastOffset = 0.0f;
    }
}

void App::drawAppearanceDialog(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr float kWidth = 286.0f;
    constexpr float kPadding = 24.0f;

    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    ImDrawList* list = c.list();

    // Darken the screen behind the dialog (Material modal scrim).
    list->AddRectFilled(min, max, IM_COL32(0x00, 0x00, 0x00, 0x88));

    const float gutter = c.dp(theme::kGutter);
    const float width = std::min(c.dp(kWidth), max.x - min.x - gutter * 4.0f);
    const float pad = c.dp(kPadding);

    // Compact Material dialog matching YouTube's Appearance modal.
    const float rowH = c.dp(46.0f);
    const float titleH = c.lineHeight(theme::kSheetTitleSize);
    const float footerH = c.dp(52.0f);
    const float height = pad + titleH + c.dp(14.0f) + rowH * 4.0f + footerH;

    const ImVec2 panelMin{(min.x + max.x - width) * 0.5f,
                          (min.y + max.y - height) * 0.5f};
    const ImVec2 panelMax{panelMin.x + width, panelMin.y + height};

    c.rect(panelMin, panelMax, theme::kSurfaceRaised, c.dp(4.0f));

    float y = panelMin.y + pad;
    std::string_view dialogTitle = "Apariencia";
    std::string_view cancelLabel = "CANCELAR";
    if (m_settings.language == 1) {
        dialogTitle = "Appearance";
        cancelLabel = "CANCEL";
    } else if (m_settings.language == 2) {
        dialogTitle = "Apparence";
        cancelLabel = "ANNULER";
    }
    medium.text({panelMin.x + pad, y}, theme::kSheetTitleSize, theme::kTextPrimary, dialogTitle);
    y += titleH + c.dp(14.0f);

    const float radius = c.dp(9.0f);
    const float radioX = panelMin.x + pad + radius;
    const float textX = radioX + radius + c.dp(20.0f);
    for (int i = 0; i < 4; ++i) {
        const ImVec2 rowMin{panelMin.x, y};
        const ImVec2 rowMax{panelMax.x, y + rowH};

        std::string_view label;
        switch (i) {
        case 0:
            label = (m_settings.language == 1)
                        ? "Use device theme"
                        : (m_settings.language == 2 ? "Utiliser le thème de l'appareil"
                                                    : "Usar tema del dispositivo");
            break;
        case 1:
            label = (m_settings.language == 1)
                        ? "Light theme"
                        : (m_settings.language == 2 ? "Thème clair" : "Tema claro");
            break;
        case 2:
            label = (m_settings.language == 1)
                        ? "Dark theme"
                        : (m_settings.language == 2 ? "Thème sombre" : "Tema oscuro");
            break;
        default:
            label = (m_settings.language == 1)
                        ? "AMOLED theme"
                        : (m_settings.language == 2 ? "Thème AMOLED" : "Tema AMOLED");
            break;
        }

        drawPressed(frame, rowMin, rowMax);

        const ImVec2 radio{radioX, y + rowH * 0.5f};
        const bool selected = m_settings.appearance == i;
        list->AddCircle(radio, radius, selected ? theme::kLink : theme::kTextSecondary, 24,
                        c.dp(1.8f));
        if (selected) {
            list->AddCircleFilled(radio, radius * 0.52f, theme::kLink, 20);
        }

        const float lineH = c.lineHeight(theme::kTitleSize);
        c.text({textX, y + (rowH - lineH) * 0.5f}, theme::kTitleSize, theme::kTextPrimary,
               label);

        if (m_touch.tapped(rowMin, rowMax)) {
            m_settings.appearance = i;
            m_appearancePending = i;
            m_appearanceDialogOpen = false;
            m_appearanceConfirmOpen = false;
            later([this] {
                applySettings();
                theme::applyMode(m_settings.appearance);
            });
        }
        y += rowH;
    }

    // Plain right-aligned text action ("CANCELAR") like YouTube's Material dialog.
    const float cancelW = medium.measure(theme::kBodySize, cancelLabel).x + c.dp(20.0f);
    const float cancelH = c.dp(36.0f);
    const ImVec2 cancelMax{panelMax.x - c.dp(12.0f), panelMax.y - c.dp(10.0f)};
    const ImVec2 cancelMin{cancelMax.x - cancelW, cancelMax.y - cancelH};
    drawPressed(frame, cancelMin, cancelMax);
    medium.text({cancelMin.x + c.dp(10.0f),
                 cancelMin.y + (cancelH - c.lineHeight(theme::kBodySize)) * 0.5f},
                theme::kBodySize, theme::kTextPrimary, cancelLabel);
    if (m_touch.tapped(cancelMin, cancelMax)) {
        m_appearanceDialogOpen = false;
        m_appearanceConfirmOpen = false;
    }
}

void App::drawAccentDialog(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr float kWidth = 286.0f;
    constexpr float kPadding = 24.0f;

    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    ImDrawList* list = c.list();

    list->AddRectFilled(min, max, IM_COL32(0x00, 0x00, 0x00, 0x88));

    const float gutter = c.dp(theme::kGutter);
    const float width = std::min(c.dp(kWidth), max.x - min.x - gutter * 4.0f);
    const float pad = c.dp(kPadding);

    const float titleH = c.lineHeight(theme::kSheetTitleSize);
    const float cellH = c.dp(80.0f);
    const float hexLabelH = c.lineHeight(theme::kCaptionSize);
    const float hexBoxH = c.dp(42.0f);
    const float footerH = c.dp(50.0f);
    const float height =
        pad + titleH + c.dp(16.0f) + cellH * 2.0f + c.dp(8.0f) + hexLabelH + c.dp(8.0f) +
        hexBoxH + c.dp(10.0f) + footerH;

    const bool typing = ImGui::GetIO().WantTextInput;
    const float centerY = typing ? (min.y + (max.y - min.y) * 0.30f) : ((min.y + max.y) * 0.5f);
    float topY = centerY - height * 0.5f;
    topY = std::clamp(topY, min.y + c.dp(16.0f), std::max(min.y + c.dp(16.0f), max.y - height - c.dp(16.0f)));
    const ImVec2 panelMin{(min.x + max.x - width) * 0.5f, topY};
    const ImVec2 panelMax{panelMin.x + width, panelMin.y + height};
    c.rect(panelMin, panelMax, theme::kSurfaceRaised, c.dp(12.0f));

    float y = panelMin.y + pad;
    std::string_view dialogTitle = "Color de acento";
    std::string_view customLabel = "Personalizado (HEX)";
    std::string_view cancelLabel = "CANCELAR";
    std::string_view applyLabel = "APLICAR";
    constexpr std::array<std::string_view, 6> kNamesEs{"Rojo", "Azul", "Morado", "Verde", "Naranja", "Rosa"};
    constexpr std::array<std::string_view, 6> kNamesEn{"Red", "Blue", "Purple", "Green", "Orange", "Pink"};
    constexpr std::array<std::string_view, 6> kNamesFr{"Rouge", "Bleu", "Violet", "Vert", "Orange", "Rose"};
    const auto* names = &kNamesEs;
    if (m_settings.language == 1) {
        dialogTitle = "Accent color";
        customLabel = "Custom (HEX)";
        cancelLabel = "CANCEL";
        applyLabel = "APPLY";
        names = &kNamesEn;
    } else if (m_settings.language == 2) {
        dialogTitle = "Couleur d'accentuation";
        customLabel = "Personnalisé (HEX)";
        cancelLabel = "ANNULER";
        applyLabel = "APPLIQUER";
        names = &kNamesFr;
    }
    medium.text({panelMin.x + pad, y}, theme::kSheetTitleSize, theme::kTextPrimary, dialogTitle);
    y += titleH + c.dp(16.0f);

    const float innerW = width - pad * 2.0f;
    const float colW = innerW / 3.0f;
    const float r = c.dp(22.0f);
    for (int i = 0; i < theme::kAccentCount; ++i) {
        const int row = i / 3;
        const int col = i % 3;
        const float cx = panelMin.x + pad + colW * (static_cast<float>(col) + 0.5f);
        const float cy = y + cellH * static_cast<float>(row) + r + c.dp(4.0f);
        const ImVec2 hitMin{cx - colW * 0.45f, y + cellH * static_cast<float>(row)};
        const ImVec2 hitMax{cx + colW * 0.45f, y + cellH * static_cast<float>(row + 1) - c.dp(6.0f)};

        const bool selected = (m_settings.accent == i);
        list->AddCircleFilled({cx, cy}, r, theme::kAccentColors[static_cast<std::size_t>(i)], 32);
        if (selected) {
            list->AddCircle({cx, cy}, r + c.dp(3.0f), theme::kTextPrimary, 32, c.dp(2.0f));
            const float s = c.dp(6.5f);
            const ImVec2 p0{cx - s, cy + c.dp(0.5f)};
            const ImVec2 p1{cx - s * 0.22f, cy + s * 0.78f};
            const ImVec2 p2{cx + s * 1.05f, cy - s * 0.65f};
            list->AddLine(p0, p1, IM_COL32(0xff, 0xff, 0xff, 0xff), c.dp(2.4f));
            list->AddLine(p1, p2, IM_COL32(0xff, 0xff, 0xff, 0xff), c.dp(2.4f));
        }
        const std::string_view label = (*names)[static_cast<std::size_t>(i)];
        const float lw = c.measure(theme::kCaptionSize, label).x;
        c.text({cx - lw * 0.5f, cy + r + c.dp(8.0f)}, theme::kCaptionSize,
               selected ? theme::kTextPrimary : theme::kTextSecondary, label);

        if (m_touch.tapped(hitMin, hitMax)) {
            m_settings.accent = i;
            m_accentDialogOpen = false;
            later([this] {
                theme::applyAccent(m_settings.accent, m_settings.accentHex);
                applySettings();
            });
        }
    }
    y += cellH * 2.0f + c.dp(8.0f);

    // Custom HEX divider + label
    const float labelW = c.measure(theme::kCaptionSize, customLabel).x;
    c.text({panelMin.x + pad, y}, theme::kCaptionSize, theme::kTextSecondary, customLabel);
    const float lineY = y + hexLabelH * 0.5f;
    if (panelMin.x + pad + labelW + c.dp(10.0f) < panelMax.x - pad) {
        list->AddLine({panelMin.x + pad + labelW + c.dp(10.0f), lineY},
                      {panelMax.x - pad, lineY}, theme::kDivider, std::max(1.0f, c.dp(1.0f)));
    }
    y += hexLabelH + c.dp(8.0f);

    ImU32 parsedHex = 0;
    const bool validHex = theme::parseHexColor(std::string_view(m_accentHexBuf.data()), parsedHex);
    const ImVec2 boxMin{panelMin.x + pad, y};
    const ImVec2 boxMax{panelMax.x - pad, y + hexBoxH};
    list->AddRect(boxMin, boxMax,
                  validHex ? theme::kOutline : IM_COL32(0xe1, 0x3b, 0x3b, 0xcc),
                  c.dp(8.0f), std::max(1.0f, c.dp(1.2f)), 0);

    const ImVec2 previewCenter{boxMin.x + c.dp(20.0f), boxMin.y + hexBoxH * 0.5f};
    const float previewR = c.dp(10.0f);
    if (validHex) {
        list->AddCircleFilled(previewCenter, previewR, parsedHex, 24);
    } else {
        list->AddCircle(previewCenter, previewR, theme::kOutline, 24, c.dp(1.5f));
    }

    // Embedded borderless ImGui input for HEX code
    const ImVec2 inputPos{boxMin.x + c.dp(40.0f), boxMin.y + c.dp(4.0f)};
    const float inputW = std::max(c.dp(60.0f), boxMax.x - inputPos.x - c.dp(8.0f));
    ImGui::SetNextWindowPos(inputPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize({inputW, hexBoxH - c.dp(8.0f)}, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::kTextPrimary);
    if (ImGui::Begin("##accent_hex_input", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground)) {
        ImGui::SetCursorPosY(std::max(0.0f, (hexBoxH - c.dp(8.0f) - ImGui::GetFontSize()) * 0.5f));
        ImGui::SetNextItemWidth(inputW);
        ImGui::InputText("##hex", m_accentHexBuf.data(), m_accentHexBuf.size());
    }
    ImGui::End();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(2);

    const float btnH = c.dp(36.0f);
    const float applyW = medium.measure(theme::kBodySize, applyLabel).x + c.dp(20.0f);
    const ImVec2 applyMax{panelMax.x - c.dp(12.0f), panelMax.y - c.dp(10.0f)};
    const ImVec2 applyMin{applyMax.x - applyW, applyMax.y - btnH};
    drawPressed(frame, applyMin, applyMax);
    medium.text({applyMin.x + c.dp(10.0f),
                 applyMin.y + (btnH - c.lineHeight(theme::kBodySize)) * 0.5f},
                theme::kBodySize, validHex ? theme::kAccent : theme::kTextSecondary, applyLabel);
    if (validHex && m_touch.tapped(applyMin, applyMax)) {
        const std::string normalized = theme::formatHexColor(parsedHex);
        m_settings.accent = theme::kAccentCustomIndex;
        m_settings.accentHex = normalized;
        m_accentDialogOpen = false;
        later([this] {
            theme::applyAccent(m_settings.accent, m_settings.accentHex);
            applySettings();
        });
    }

    const float cancelW = medium.measure(theme::kBodySize, cancelLabel).x + c.dp(20.0f);
    const ImVec2 cancelMax{applyMin.x - c.dp(6.0f), panelMax.y - c.dp(10.0f)};
    const ImVec2 cancelMin{cancelMax.x - cancelW, cancelMax.y - btnH};
    drawPressed(frame, cancelMin, cancelMax);
    medium.text({cancelMin.x + c.dp(10.0f),
                 cancelMin.y + (btnH - c.lineHeight(theme::kBodySize)) * 0.5f},
                theme::kBodySize, theme::kTextPrimary, cancelLabel);
    if (m_touch.tapped(cancelMin, cancelMax)) {
        m_accentDialogOpen = false;
    }
}

void App::drawFontDialog(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr float kWidth = 286.0f;
    constexpr float kPadding = 24.0f;

    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    ImDrawList* list = c.list();

    list->AddRectFilled(min, max, IM_COL32(0x00, 0x00, 0x00, 0x88));

    const float gutter = c.dp(theme::kGutter);
    const float width = std::min(c.dp(kWidth), max.x - min.x - gutter * 4.0f);
    const float pad = c.dp(kPadding);

    const float rowH = c.dp(46.0f);
    const float titleH = c.lineHeight(theme::kSheetTitleSize);
    const float noteH = c.lineHeight(theme::kCaptionSize);
    const float footerH = c.dp(52.0f);
    const float height = pad + titleH + c.dp(4.0f) + noteH + c.dp(12.0f) + rowH * 4.0f + footerH;

    const ImVec2 panelMin{(min.x + max.x - width) * 0.5f,
                          (min.y + max.y - height) * 0.5f};
    const ImVec2 panelMax{panelMin.x + width, panelMin.y + height};
    c.rect(panelMin, panelMax, theme::kSurfaceRaised, c.dp(8.0f));

    float y = panelMin.y + pad;
    std::string_view dialogTitle = "Tipo de fuente";
    std::string_view note = "Se aplica al reiniciar la app";
    std::string_view cancelLabel = "CANCELAR";
    if (m_settings.language == 1) {
        dialogTitle = "Font style";
        note = "Applies on app restart";
        cancelLabel = "CANCEL";
    } else if (m_settings.language == 2) {
        dialogTitle = "Police";
        note = "S'applique au redémarrage";
        cancelLabel = "ANNULER";
    }
    medium.text({panelMin.x + pad, y}, theme::kSheetTitleSize, theme::kTextPrimary, dialogTitle);
    y += titleH + c.dp(4.0f);
    c.text({panelMin.x + pad, y}, theme::kCaptionSize, theme::kTextSecondary, note);
    y += noteH + c.dp(12.0f);

    constexpr std::array<std::string_view, 4> kFonts{"Roboto", "Serif", "Condensed", "Monospace"};
    const float radius = c.dp(9.0f);
    const float radioX = panelMin.x + pad + radius;
    const float textX = radioX + radius + c.dp(20.0f);
    for (int i = 0; i < 4; ++i) {
        const ImVec2 rowMin{panelMin.x, y};
        const ImVec2 rowMax{panelMax.x, y + rowH};
        drawPressed(frame, rowMin, rowMax);

        const ImVec2 radio{radioX, y + rowH * 0.5f};
        const bool selected = (m_settings.fontFamily == i);
        list->AddCircle(radio, radius, selected ? theme::kAccent : theme::kTextSecondary, 24,
                        c.dp(1.8f));
        if (selected) {
            list->AddCircleFilled(radio, radius * 0.52f, theme::kAccent, 20);
        }
        const float lineH = c.lineHeight(theme::kTitleSize);
        c.text({textX, y + (rowH - lineH) * 0.5f}, theme::kTitleSize, theme::kTextPrimary,
               kFonts[static_cast<std::size_t>(i)]);

        if (m_touch.tapped(rowMin, rowMax)) {
            m_settings.fontFamily = i;
            m_fontDialogOpen = false;
            later([this] { applySettings(); });
        }
        y += rowH;
    }

    const float cancelW = medium.measure(theme::kBodySize, cancelLabel).x + c.dp(20.0f);
    const float cancelH = c.dp(36.0f);
    const ImVec2 cancelMax{panelMax.x - c.dp(12.0f), panelMax.y - c.dp(10.0f)};
    const ImVec2 cancelMin{cancelMax.x - cancelW, cancelMax.y - cancelH};
    drawPressed(frame, cancelMin, cancelMax);
    medium.text({cancelMin.x + c.dp(10.0f),
                 cancelMin.y + (cancelH - c.lineHeight(theme::kBodySize)) * 0.5f},
                theme::kBodySize, theme::kTextPrimary, cancelLabel);
    if (m_touch.tapped(cancelMin, cancelMax)) {
        m_fontDialogOpen = false;
    }
}

void App::drawAmbientDialog(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr float kWidth = 286.0f;
    constexpr float kPadding = 24.0f;

    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    ImDrawList* list = c.list();

    list->AddRectFilled(min, max, IM_COL32(0x00, 0x00, 0x00, 0x88));

    const float gutter = c.dp(theme::kGutter);
    const float width = std::min(c.dp(kWidth), max.x - min.x - gutter * 4.0f);
    const float pad = c.dp(kPadding);

    const float titleH = c.lineHeight(theme::kSheetTitleSize);
    const float cellH = c.dp(80.0f);
    const float hexLabelH = c.lineHeight(theme::kCaptionSize);
    const float hexBoxH = c.dp(42.0f);
    const float footerH = c.dp(50.0f);
    const float height =
        pad + titleH + c.dp(16.0f) + cellH * 2.0f + c.dp(8.0f) + hexLabelH + c.dp(8.0f) +
        hexBoxH + c.dp(10.0f) + footerH;

    const bool typing = ImGui::GetIO().WantTextInput;
    const float centerY = typing ? (min.y + (max.y - min.y) * 0.30f) : ((min.y + max.y) * 0.5f);
    float topY = centerY - height * 0.5f;
    topY = std::clamp(topY, min.y + c.dp(16.0f), std::max(min.y + c.dp(16.0f), max.y - height - c.dp(16.0f)));
    const ImVec2 panelMin{(min.x + max.x - width) * 0.5f, topY};
    const ImVec2 panelMax{panelMin.x + width, panelMin.y + height};
    c.rect(panelMin, panelMax, theme::kSurfaceRaised, c.dp(12.0f));

    float y = panelMin.y + pad;
    std::string_view dialogTitle = "Color de ambiente";
    std::string_view customLabel = "Personalizado (HEX)";
    std::string_view cancelLabel = "CANCELAR";
    std::string_view applyLabel = "APLICAR";
    constexpr std::array<std::string_view, 6> kNamesEs{"Auto", "Ninguno", "Acento", "Rojo", "Morado", "Verde"};
    constexpr std::array<std::string_view, 6> kNamesEn{"Auto", "None", "Accent", "Red", "Purple", "Green"};
    constexpr std::array<std::string_view, 6> kNamesFr{"Auto", "Aucun", "Accent", "Rouge", "Violet", "Vert"};
    const auto* names = &kNamesEs;
    if (m_settings.language == 1) {
        dialogTitle = "Ambient color";
        customLabel = "Custom (HEX)";
        cancelLabel = "CANCEL";
        applyLabel = "APPLY";
        names = &kNamesEn;
    } else if (m_settings.language == 2) {
        dialogTitle = "Couleur d'ambiance";
        customLabel = "Personnalisé (HEX)";
        cancelLabel = "ANNULER";
        applyLabel = "APPLIQUER";
        names = &kNamesFr;
    }
    medium.text({panelMin.x + pad, y}, theme::kSheetTitleSize, theme::kTextPrimary, dialogTitle);
    y += titleH + c.dp(16.0f);

    const float innerW = width - pad * 2.0f;
    const float colW = innerW / 3.0f;
    const float r = c.dp(22.0f);
    for (int i = 0; i < 6; ++i) {
        const int row = i / 3;
        const int col = i % 3;
        const float cx = panelMin.x + pad + colW * (static_cast<float>(col) + 0.5f);
        const float cy = y + cellH * static_cast<float>(row) + r + c.dp(4.0f);
        const ImVec2 hitMin{cx - colW * 0.45f, y + cellH * static_cast<float>(row)};
        const ImVec2 hitMax{cx + colW * 0.45f, y + cellH * static_cast<float>(row + 1) - c.dp(6.0f)};

        const bool selected = (m_settings.thumbAmbient == i);
        if (i == theme::kThumbAmbientAuto) {
            list->AddCircleFilled({cx, cy}, r, IM_COL32(0x7c, 0x3a, 0xed, 0xff), 32);
            list->PathArcTo({cx, cy}, r * 0.58f, -0.5f, 1.8f, 20);
            list->PathStroke(IM_COL32(0x3e, 0xa6, 0xff, 0xff), c.dp(7.0f), 0);
            list->PathArcTo({cx, cy}, r * 0.58f, 1.8f, 3.6f, 20);
            list->PathStroke(IM_COL32(0xf9, 0x73, 0x16, 0xff), c.dp(7.0f), 0);
        } else if (i == theme::kThumbAmbientNone) {
            list->AddCircleFilled({cx, cy}, r, IM_COL32(0x16, 0x16, 0x16, 0xff), 32);
            list->AddCircle({cx, cy}, r, theme::kOutline, 32, c.dp(2.0f));
            const float d = r * 0.68f;
            list->AddLine({cx - d, cy - d}, {cx + d, cy + d}, theme::kOutline, c.dp(2.0f));
        } else if (i == theme::kThumbAmbientAccent) {
            list->AddCircleFilled({cx, cy}, r, theme::kAccent, 32);
        } else {
            list->AddCircleFilled({cx, cy}, r, theme::kThumbAmbientColors[static_cast<std::size_t>(i - 3)], 32);
        }

        if (selected) {
            list->AddCircle({cx, cy}, r + c.dp(3.0f), theme::kTextPrimary, 32, c.dp(2.0f));
            const float s = c.dp(6.5f);
            const ImVec2 p0{cx - s, cy + c.dp(0.5f)};
            const ImVec2 p1{cx - s * 0.22f, cy + s * 0.78f};
            const ImVec2 p2{cx + s * 1.05f, cy - s * 0.65f};
            list->AddLine(p0, p1, IM_COL32(0xff, 0xff, 0xff, 0xff), c.dp(2.4f));
            list->AddLine(p1, p2, IM_COL32(0xff, 0xff, 0xff, 0xff), c.dp(2.4f));
        }
        const std::string_view label = (*names)[static_cast<std::size_t>(i)];
        const float lw = c.measure(theme::kCaptionSize, label).x;
        c.text({cx - lw * 0.5f, cy + r + c.dp(8.0f)}, theme::kCaptionSize,
               selected ? theme::kTextPrimary : theme::kTextSecondary, label);

        if (m_touch.tapped(hitMin, hitMax)) {
            m_settings.thumbAmbient = i;
            m_ambientDialogOpen = false;
            later([this] {
                theme::applyThumbAmbient(m_settings.thumbAmbient, m_settings.thumbAmbientHex);
                applySettings();
            });
        }
    }
    y += cellH * 2.0f + c.dp(8.0f);

    // Custom HEX divider + label
    const float labelW = c.measure(theme::kCaptionSize, customLabel).x;
    c.text({panelMin.x + pad, y}, theme::kCaptionSize, theme::kTextSecondary, customLabel);
    const float lineY = y + hexLabelH * 0.5f;
    if (panelMin.x + pad + labelW + c.dp(10.0f) < panelMax.x - pad) {
        list->AddLine({panelMin.x + pad + labelW + c.dp(10.0f), lineY},
                      {panelMax.x - pad, lineY}, theme::kDivider, std::max(1.0f, c.dp(1.0f)));
    }
    y += hexLabelH + c.dp(8.0f);

    ImU32 parsedHex = 0;
    const bool validHex = theme::parseHexColor(std::string_view(m_ambientHexBuf.data()), parsedHex);
    const ImVec2 boxMin{panelMin.x + pad, y};
    const ImVec2 boxMax{panelMax.x - pad, y + hexBoxH};
    list->AddRect(boxMin, boxMax,
                  validHex ? theme::kOutline : IM_COL32(0xe1, 0x3b, 0x3b, 0xcc),
                  c.dp(8.0f), std::max(1.0f, c.dp(1.2f)), 0);

    const ImVec2 previewCenter{boxMin.x + c.dp(20.0f), boxMin.y + hexBoxH * 0.5f};
    const float previewR = c.dp(10.0f);
    if (validHex) {
        list->AddCircleFilled(previewCenter, previewR, parsedHex, 24);
    } else {
        list->AddCircle(previewCenter, previewR, theme::kOutline, 24, c.dp(1.5f));
    }

    const ImVec2 inputPos{boxMin.x + c.dp(40.0f), boxMin.y + c.dp(4.0f)};
    const float inputW = std::max(c.dp(60.0f), boxMax.x - inputPos.x - c.dp(8.0f));
    ImGui::SetNextWindowPos(inputPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize({inputW, hexBoxH - c.dp(8.0f)}, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::kTextPrimary);
    if (ImGui::Begin("##ambient_hex_input", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground)) {
        ImGui::SetCursorPosY(std::max(0.0f, (hexBoxH - c.dp(8.0f) - ImGui::GetFontSize()) * 0.5f));
        ImGui::SetNextItemWidth(inputW);
        ImGui::InputText("##hex", m_ambientHexBuf.data(), m_ambientHexBuf.size());
    }
    ImGui::End();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(2);

    const float btnH = c.dp(36.0f);
    const float applyW = medium.measure(theme::kBodySize, applyLabel).x + c.dp(20.0f);
    const ImVec2 applyMax{panelMax.x - c.dp(12.0f), panelMax.y - c.dp(10.0f)};
    const ImVec2 applyMin{applyMax.x - applyW, applyMax.y - btnH};
    drawPressed(frame, applyMin, applyMax);
    medium.text({applyMin.x + c.dp(10.0f),
                 applyMin.y + (btnH - c.lineHeight(theme::kBodySize)) * 0.5f},
                theme::kBodySize, validHex ? theme::kAccent : theme::kTextSecondary, applyLabel);
    if (validHex && m_touch.tapped(applyMin, applyMax)) {
        const std::string normalized = theme::formatHexColor(parsedHex);
        m_settings.thumbAmbient = theme::kThumbAmbientCustom;
        m_settings.thumbAmbientHex = normalized;
        m_ambientDialogOpen = false;
        later([this] {
            theme::applyThumbAmbient(m_settings.thumbAmbient, m_settings.thumbAmbientHex);
            applySettings();
        });
    }

    const float cancelW = medium.measure(theme::kBodySize, cancelLabel).x + c.dp(20.0f);
    const ImVec2 cancelMax{applyMin.x - c.dp(6.0f), panelMax.y - c.dp(10.0f)};
    const ImVec2 cancelMin{cancelMax.x - cancelW, cancelMax.y - btnH};
    drawPressed(frame, cancelMin, cancelMax);
    medium.text({cancelMin.x + c.dp(10.0f),
                 cancelMin.y + (btnH - c.lineHeight(theme::kBodySize)) * 0.5f},
                theme::kBodySize, theme::kTextPrimary, cancelLabel);
    if (m_touch.tapped(cancelMin, cancelMax)) {
        m_ambientDialogOpen = false;
    }
}

void App::drawMiniStyleDialog(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr float kWidth = 286.0f;
    constexpr float kPadding = 24.0f;

    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    ImDrawList* list = c.list();

    list->AddRectFilled(min, max, IM_COL32(0x00, 0x00, 0x00, 0x88));

    const float gutter = c.dp(theme::kGutter);
    const float width = std::min(c.dp(kWidth), max.x - min.x - gutter * 4.0f);
    const float pad = c.dp(kPadding);

    const float titleH = c.lineHeight(theme::kSheetTitleSize);
    const float rowH = c.dp(48.0f);
    const float footerH = c.dp(50.0f);
    const float height = pad + titleH + c.dp(14.0f) + rowH * 4.0f + footerH;

    const ImVec2 panelMin{(min.x + max.x - width) * 0.5f, (min.y + max.y - height) * 0.5f};
    const ImVec2 panelMax{panelMin.x + width, panelMin.y + height};
    c.rect(panelMin, panelMax, theme::kSurfaceRaised, c.dp(12.0f));

    float y = panelMin.y + pad;
    std::string_view dialogTitle = "Tipo de mini reproductor";
    std::string_view cancelLabel = "CANCELAR";
    constexpr std::array<std::string_view, 4> kNamesEs{"Flotante", "Barra clásica", "Píldora flotante", "Compacto"};
    constexpr std::array<std::string_view, 4> kNamesEn{"Floating", "Classic bar", "Floating pill", "Compact"};
    constexpr std::array<std::string_view, 4> kNamesFr{"Flottant", "Barre classique", "Pilule flottante", "Compact"};
    const auto* names = &kNamesEs;
    if (m_settings.language == 1) {
        dialogTitle = "Mini player style";
        cancelLabel = "CANCEL";
        names = &kNamesEn;
    } else if (m_settings.language == 2) {
        dialogTitle = "Style du mini-lecteur";
        cancelLabel = "ANNULER";
        names = &kNamesFr;
    }

    medium.text({panelMin.x + pad, y}, theme::kSheetTitleSize, theme::kTextPrimary, dialogTitle);
    y += titleH + c.dp(14.0f);

    for (int i = 0; i < kMiniPlayerStyles; ++i) {
        const ImVec2 rowMin{panelMin.x, y};
        const ImVec2 rowMax{panelMax.x, y + rowH};
        drawPressed(frame, rowMin, rowMax);
        const bool selected = (m_settings.miniPlayerStyle == i);
        const ImVec2 radioCenter{panelMin.x + pad + c.dp(10.0f), y + rowH * 0.5f};
        const float outerR = c.dp(9.5f);
        list->AddCircle(radioCenter, outerR, selected ? theme::kAccent : theme::kTextSecondary, 24,
                        c.dp(2.0f));
        if (selected) {
            list->AddCircleFilled(radioCenter, outerR * 0.52f, theme::kAccent, 20);
        }
        const float textX = panelMin.x + pad + c.dp(34.0f);
        c.text({textX, y + (rowH - c.lineHeight(theme::kTitleSize)) * 0.5f}, theme::kTitleSize,
               theme::kTextPrimary, (*names)[static_cast<std::size_t>(i)]);
        if (m_touch.tapped(rowMin, rowMax)) {
            m_settings.miniPlayerStyle = i;
            m_miniStyleDialogOpen = false;
            later([this] { applySettings(); });
        }
        y += rowH;
    }

    const float cancelW = medium.measure(theme::kBodySize, cancelLabel).x + c.dp(20.0f);
    const float cancelH = c.dp(36.0f);
    const ImVec2 cancelMax{panelMax.x - c.dp(12.0f), panelMax.y - c.dp(10.0f)};
    const ImVec2 cancelMin{cancelMax.x - cancelW, cancelMax.y - cancelH};
    drawPressed(frame, cancelMin, cancelMax);
    medium.text({cancelMin.x + c.dp(10.0f),
                 cancelMin.y + (cancelH - c.lineHeight(theme::kBodySize)) * 0.5f},
                theme::kBodySize, theme::kTextPrimary, cancelLabel);
    if (m_touch.tapped(cancelMin, cancelMax)) {
        m_miniStyleDialogOpen = false;
    }
}

void App::drawSeekStepDialog(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr float kWidth = 286.0f;
    constexpr float kPadding = 24.0f;

    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    ImDrawList* list = c.list();

    list->AddRectFilled(min, max, IM_COL32(0x00, 0x00, 0x00, 0x88));

    const float gutter = c.dp(theme::kGutter);
    const float width = std::min(c.dp(kWidth), max.x - min.x - gutter * 4.0f);
    const float pad = c.dp(kPadding);

    std::string_view dialogTitle = "Presionar dos veces para avanzar o retroceder";
    std::string_view cancelLabel = "CANCELAR";
    if (m_settings.language == 1) {
        dialogTitle = "Double-tap to seek";
        cancelLabel = "CANCEL";
    } else if (m_settings.language == 2) {
        dialogTitle = "Appuyer deux fois pour avancer ou reculer";
        cancelLabel = "ANNULER";
    }

    const float titleW = width - pad * 2.0f;
    const float titleH = static_cast<float>(
        medium.lineCount(titleW, theme::kSheetTitleSize, dialogTitle, 2)) *
        medium.lineHeight(theme::kSheetTitleSize);
    const float rowH = c.dp(46.0f);
    const float footerH = c.dp(50.0f);
    const float height = pad + titleH + c.dp(14.0f) +
                         rowH * static_cast<float>(kSeekSteps.size()) + footerH;

    const ImVec2 panelMin{(min.x + max.x - width) * 0.5f, (min.y + max.y - height) * 0.5f};
    const ImVec2 panelMax{panelMin.x + width, panelMin.y + height};
    c.rect(panelMin, panelMax, theme::kSurfaceRaised, c.dp(12.0f));

    float y = panelMin.y + pad;
    medium.paragraph({panelMin.x + pad, y}, titleW, theme::kSheetTitleSize, theme::kTextPrimary,
                     dialogTitle, 2);
    y += titleH + c.dp(14.0f);

    for (const int seconds : kSeekSteps) {
        const ImVec2 rowMin{panelMin.x, y};
        const ImVec2 rowMax{panelMax.x, y + rowH};
        drawPressed(frame, rowMin, rowMax);
        const bool selected = (m_settings.seekStepSeconds == seconds);
        const ImVec2 radioCenter{panelMin.x + pad + c.dp(10.0f), y + rowH * 0.5f};
        const float outerR = c.dp(9.5f);
        list->AddCircle(radioCenter, outerR, selected ? theme::kAccent : theme::kTextSecondary, 24,
                        c.dp(2.0f));
        if (selected) {
            list->AddCircleFilled(radioCenter, outerR * 0.52f, theme::kAccent, 20);
        }
        const float textX = panelMin.x + pad + c.dp(34.0f);
        const std::string label = std::to_string(seconds);
        c.text({textX, y + (rowH - c.lineHeight(theme::kTitleSize)) * 0.5f}, theme::kTitleSize,
               theme::kTextPrimary, label);
        if (m_touch.tapped(rowMin, rowMax)) {
            m_settings.seekStepSeconds = seconds;
            m_seekStepDialogOpen = false;
            later([this] { applySettings(); });
        }
        y += rowH;
    }

    const float cancelW = medium.measure(theme::kBodySize, cancelLabel).x + c.dp(20.0f);
    const float cancelH = c.dp(36.0f);
    const ImVec2 cancelMax{panelMax.x - c.dp(12.0f), panelMax.y - c.dp(10.0f)};
    const ImVec2 cancelMin{cancelMax.x - cancelW, cancelMax.y - cancelH};
    drawPressed(frame, cancelMin, cancelMax);
    medium.text({cancelMin.x + c.dp(10.0f),
                 cancelMin.y + (cancelH - c.lineHeight(theme::kBodySize)) * 0.5f},
                theme::kBodySize, theme::kTextPrimary, cancelLabel);
    if (m_touch.tapped(cancelMin, cancelMax)) {
        m_seekStepDialogOpen = false;
    }
}

namespace {

struct CountryEntry {
    std::string_view code;
    std::string_view name;
};

constexpr std::array<CountryEntry, 111> kYoutubeCountries{{
    {"DE", "Alemania"},
    {"SA", "Arabia Saudita"},
    {"DZ", "Argelia"},
    {"AR", "Argentina"},
    {"AM", "Armenia"},
    {"AU", "Australia"},
    {"AT", "Austria"},
    {"AZ", "Azerbaiyán"},
    {"BH", "Bahrein"},
    {"BD", "Bangladés"},
    {"BE", "Bélgica"},
    {"BY", "Bielorrusia"},
    {"BO", "Bolivia"},
    {"BA", "Bosnia y Herzegovina"},
    {"BR", "Brasil"},
    {"BG", "Bulgaria"},
    {"KH", "Camboya"},
    {"CA", "Canadá"},
    {"QA", "Catar"},
    {"CL", "Chile"},
    {"CY", "Chipre"},
    {"CO", "Colombia"},
    {"KR", "Corea del Sur"},
    {"CR", "Costa Rica"},
    {"HR", "Croacia"},
    {"DK", "Dinamarca"},
    {"EC", "Ecuador"},
    {"EG", "Egipto"},
    {"SV", "El Salvador"},
    {"AE", "Emiratos Árabes Unidos"},
    {"SK", "Eslovaquia"},
    {"SI", "Eslovenia"},
    {"ES", "España"},
    {"US", "Estados Unidos"},
    {"EE", "Estonia"},
    {"PH", "Filipinas"},
    {"FI", "Finlandia"},
    {"FR", "Francia"},
    {"GE", "Georgia"},
    {"GH", "Ghana"},
    {"GR", "Grecia"},
    {"GT", "Guatemala"},
    {"HN", "Honduras"},
    {"HK", "Hong Kong"},
    {"HU", "Hungría"},
    {"IN", "India"},
    {"ID", "Indonesia"},
    {"IQ", "Irak"},
    {"IE", "Irlanda"},
    {"IS", "Islandia"},
    {"IL", "Israel"},
    {"IT", "Italia"},
    {"JM", "Jamaica"},
    {"JP", "Japón"},
    {"JO", "Jordania"},
    {"KZ", "Kazajistán"},
    {"KE", "Kenia"},
    {"KW", "Kuwait"},
    {"LA", "Laos"},
    {"LV", "Letonia"},
    {"LB", "Líbano"},
    {"LY", "Libia"},
    {"LI", "Liechtenstein"},
    {"LT", "Lituania"},
    {"LU", "Luxemburgo"},
    {"MK", "Macedonia del Norte"},
    {"MY", "Malasia"},
    {"MT", "Malta"},
    {"MA", "Marruecos"},
    {"MX", "México"},
    {"MD", "Moldavia"},
    {"ME", "Montenegro"},
    {"NP", "Nepal"},
    {"NI", "Nicaragua"},
    {"NG", "Nigeria"},
    {"NO", "Noruega"},
    {"NZ", "Nueva Zelanda"},
    {"OM", "Omán"},
    {"NL", "Países Bajos"},
    {"PK", "Pakistán"},
    {"PA", "Panamá"},
    {"PG", "Papúa Nueva Guinea"},
    {"PY", "Paraguay"},
    {"PE", "Perú"},
    {"PL", "Polonia"},
    {"PT", "Portugal"},
    {"PR", "Puerto Rico"},
    {"GB", "Reino Unido"},
    {"CZ", "República Checa"},
    {"DO", "República Dominicana"},
    {"RO", "Rumania"},
    {"RU", "Rusia"},
    {"SN", "Senegal"},
    {"RS", "Serbia"},
    {"SG", "Singapur"},
    {"LK", "Sri Lanka"},
    {"ZA", "Sudáfrica"},
    {"SE", "Suecia"},
    {"CH", "Suiza"},
    {"TH", "Tailandia"},
    {"TW", "Taiwán"},
    {"TZ", "Tanzania"},
    {"TN", "Túnez"},
    {"TR", "Türkiye"},
    {"UA", "Ucrania"},
    {"UG", "Uganda"},
    {"UY", "Uruguay"},
    {"VE", "Venezuela"},
    {"VN", "Vietnam"},
    {"YE", "Yemen"},
    {"ZW", "Zimbabue"},
}};

} // namespace

std::string_view App::currentLocationName() const {
    const std::string_view code =
        m_settings.region.empty() ? std::string_view(m_platform.locale().region)
                                  : std::string_view(m_settings.region);
    for (const auto& entry : kYoutubeCountries) {
        if (entry.code == code) {
            return entry.name;
        }
    }
    return code.empty() ? std::string_view("Estados Unidos") : code;
}

void App::drawLocationDialog(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr float kWidth = 304.0f;
    constexpr float kPadding = 22.0f;

    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    ImDrawList* list = c.list();

    // Darken the screen behind the dialog (Material modal scrim).
    list->AddRectFilled(min, max, IM_COL32(0x00, 0x00, 0x00, 0x88));

    const float gutter = c.dp(theme::kGutter);
    const float dp = c.dp(1.0f);
    const float width = std::min(c.dp(kWidth), max.x - min.x - gutter * 3.0f);
    const float pad = c.dp(kPadding);

    const float titleH = c.lineHeight(theme::kSheetTitleSize);
    const float headerH = pad + titleH + c.dp(16.0f);
    const float footerH = c.dp(50.0f);
    const float rowH = c.dp(48.0f);
    const float contentHeight = rowH * static_cast<float>(kYoutubeCountries.size());

    const float maxDialogH = max.y - min.y - gutter * 4.0f;
    const float height = std::min(maxDialogH, headerH + contentHeight + footerH);

    const ImVec2 panelMin{(min.x + max.x - width) * 0.5f,
                          (min.y + max.y - height) * 0.5f};
    const ImVec2 panelMax{panelMin.x + width, panelMin.y + height};

    c.rect(panelMin, panelMax, theme::kSurfaceRaised, c.dp(4.0f));

    std::string_view dialogTitle = "Ubicación";
    std::string_view cancelLabel = "CANCELAR";
    if (m_settings.language == 1) {
        dialogTitle = "Location";
        cancelLabel = "CANCEL";
    } else if (m_settings.language == 2) {
        dialogTitle = "Zone géographique";
        cancelLabel = "ANNULER";
    }

    medium.text({panelMin.x + pad, panelMin.y + pad}, theme::kSheetTitleSize, theme::kTextPrimary,
                dialogTitle);
    const float headerBottom = panelMin.y + headerH;
    list->AddLine({panelMin.x, headerBottom}, {panelMax.x, headerBottom}, theme::kDivider,
                  std::max(1.0f, dp));

    const ImVec2 listMin{panelMin.x, headerBottom};
    const ImVec2 listMax{panelMax.x, panelMax.y - footerH};

    m_locationScroller.update(m_touch, listMin, listMax, contentHeight, frame.seconds, dp);
    frame.animating |= m_locationScroller.moving();

    const std::string_view activeCode =
        m_settings.region.empty() ? std::string_view(m_platform.locale().region)
                                  : std::string_view(m_settings.region);

    const float radius = c.dp(9.0f);
    const float radioX = panelMin.x + pad + radius;
    const float textX = radioX + radius + c.dp(20.0f);
    const float lineH = c.lineHeight(theme::kTitleSize);

    list->PushClipRect(listMin, listMax, true);

    for (std::size_t i = 0; i < kYoutubeCountries.size(); ++i) {
        const float top = listMin.y + rowH * static_cast<float>(i) - m_locationScroller.offset();
        const float bot = top + rowH;
        if (bot < listMin.y || top > listMax.y) {
            continue;
        }

        const ImVec2 rowMin{panelMin.x, std::max(top, listMin.y)};
        const ImVec2 rowMax{panelMax.x, std::min(bot, listMax.y)};
        drawPressed(frame, rowMin, rowMax);

        const auto& entry = kYoutubeCountries[i];
        const bool selected = (entry.code == activeCode);
        const ImVec2 radio{radioX, top + rowH * 0.5f};
        list->AddCircle(radio, radius, selected ? theme::kLink : theme::kTextSecondary, 24,
                        c.dp(1.8f));
        if (selected) {
            list->AddCircleFilled(radio, radius * 0.52f, theme::kLink, 20);
        }

        c.text({textX, top + (rowH - lineH) * 0.5f}, theme::kTitleSize, theme::kTextPrimary,
               entry.name);

        if (!m_locationScroller.moving() && m_touch.tapped(rowMin, rowMax)) {
            m_settings.region = std::string(entry.code);
            m_api.setRegion(m_settings.region);
            m_locationDialogOpen = false;
            later([this] { applySettings(); });
        }
    }

    // Subtle right-edge scrollbar for the scrollable country list.
    const float viewH = listMax.y - listMin.y;
    if (contentHeight > viewH + 1.0f) {
        const float thumbH = std::max(c.dp(24.0f), viewH * (viewH / contentHeight));
        const float maxOff = std::max(1.0f, contentHeight - viewH);
        const float frac = std::clamp(m_locationScroller.offset() / maxOff, 0.0f, 1.0f);
        const float thumbY = listMin.y + (viewH - thumbH) * frac;
        const float barW = c.dp(3.0f);
        list->AddRectFilled({panelMax.x - barW - c.dp(4.0f), thumbY},
                            {panelMax.x - c.dp(4.0f), thumbY + thumbH}, theme::kTextSecondary,
                            barW * 0.5f);
    }

    list->PopClipRect();

    // Footer divider + plain right-aligned "CANCELAR" action.
    list->AddLine({panelMin.x, listMax.y}, {panelMax.x, listMax.y}, theme::kDivider,
                  std::max(1.0f, dp));

    const float cancelW = medium.measure(theme::kBodySize, cancelLabel).x + c.dp(24.0f);
    const float cancelH = c.dp(36.0f);
    const ImVec2 cancelMax{panelMax.x - c.dp(12.0f), panelMax.y - (footerH - cancelH) * 0.5f};
    const ImVec2 cancelMin{cancelMax.x - cancelW, cancelMax.y - cancelH};
    drawPressed(frame, cancelMin, cancelMax);
    medium.text({cancelMin.x + c.dp(12.0f),
                 cancelMin.y + (cancelH - c.lineHeight(theme::kBodySize)) * 0.5f},
                theme::kBodySize, theme::kTextPrimary, cancelLabel);
    if (m_touch.tapped(cancelMin, cancelMax)) {
        m_locationDialogOpen = false;
    }
}

void App::setFullscreen(bool fullscreen) {
    m_fullscreen = fullscreen;
    m_platform.setFullscreen(fullscreen);
    if (!fullscreen) {
        m_rotationEntersFullscreen = false; // Until the display is seen in portrait again.
        m_zoom = 1;                         // Each fullscreen session starts fitted.
    }
}

} // namespace sloptube::app
