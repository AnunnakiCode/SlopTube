// Mini player: dragging the watch page's video down (or pressing Back) shrinks it into a floating
// window that keeps playing over the rest of the app. The window can be dragged and snaps to the
// nearest corner; a tap shows its controls (close, play/pause, reopen).

#include "app/App.hpp"
#include "app/ui/Motion.hpp"
#include "app/ui/Theme.hpp"

namespace sloptube::app {
namespace {

constexpr float kWidthFraction = 0.5f;     // Of the screen width.
constexpr float kMargin = 12;              // dp between the window and the screen's edges and bars.
constexpr float kMinimizeFraction = 0.18f; // Of the screen height a pull must reach to minimise.
constexpr float kMinimizeFling = 800;      // dp/s of a downward fling that minimises regardless.
constexpr float kSnapRate = 14;            // Exponential rate of the corner snap and pull release.
constexpr float kFlingLead = 0.15f;        // s of fling velocity added when picking a corner.
constexpr float kProgressHeight = 2;       // dp
constexpr float kShadow = 6;               // dp
constexpr ImU32 kShadowColor = IM_COL32(0, 0, 0, 0x80);

ImVec2 lerp(ImVec2 a, ImVec2 b, float t) {
    return {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t)};
}

} // namespace

float App::pullWatch(Frame& frame, ImVec2 videoMin, ImVec2 videoMax) {
    // Not while a drag seeks: easy seek starts from a hold, precise seeking takes every drag.
    const bool allowed = !m_fullscreen && m_watch.menu == PlayerMenu::None &&
                         m_sheet.kind == Sheet::None && !m_speedHeld && !m_watch.seek &&
                         !m_watch.fine;
    const ImVec2 travel{frame.touch.position().x - frame.touch.start().x,
                        frame.touch.position().y - frame.touch.start().y};
    if (allowed && frame.touch.dragging() && frame.touch.startedIn(videoMin, videoMax) &&
        (m_mini.pull > 0 || (travel.y > 0 && travel.y > std::abs(travel.x)))) {
        m_mini.pull = std::max(0.0f, travel.y);
        frame.animating = true;
        return m_mini.pull;
    }
    if (m_mini.pull <= 0) {
        return 0;
    }
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const auto fling = frame.touch.flingVelocity();
    if (m_mini.pull > display.y * kMinimizeFraction ||
        (fling && fling->y > frame.dp(kMinimizeFling))) {
        const float pull = m_mini.pull;
        m_mini.pull = 0;
        later([this, videoMin, videoMax, pull] {
            minimizeVideo({videoMin.x, videoMin.y + pull}, {videoMax.x, videoMax.y + pull});
        });
        return pull;
    }
    // Released too early: spring back.
    if (motion::approach(m_mini.pull, 0, frame.seconds, kSnapRate)) {
        frame.animating = true;
    }
    return m_mini.pull;
}

void App::minimizeVideo(ImVec2 videoMin, ImVec2 videoMax) {
    if (m_stack.empty() || m_stack.back().route != Route::Watch) {
        return;
    }
    m_sheet = SheetState{};
    m_mini.watch = std::move(m_stack.back());
    m_stack.pop_back();
    m_mini.pull = 0;
    m_mini.minimizedAt = now();
    m_mini.fromMin = videoMin;
    m_mini.fromMax = videoMax;
    m_mini.controls = false;
    m_mini.dragging = false;
}

void App::restoreVideo() {
    if (!m_mini.watch) {
        return;
    }
    m_mini.restoreFromMin = m_mini.min;
    m_mini.restoreFromMax = m_mini.max;
    m_mini.restoring = true;
    Screen watch = std::move(*m_mini.watch);
    m_mini.watch.reset();
    push(std::move(watch));
}

void App::closeMiniPlayer() {
    if (!m_mini.watch) {
        return;
    }
    closeVideo();
    m_watchHistory.clear();
}

void App::drawMiniPlayer(Frame& frame, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    ImDrawList* list = c.list();
    const int style = m_settings.miniPlayerStyle; // 0 floating, 1 classic bar, 2 floating pill, 3 compact.
    const auto state = m_player.state();
    const bool playing = state == media::PlayerState::Playing;
    const float duration = static_cast<float>(m_player.durationUs());
    const float fraction = (duration > 0)
                               ? std::clamp(static_cast<float>(m_player.positionUs()) / duration, 0.0f, 1.0f)
                               : 0.0f;

    // Styles 1 (Barra clásica) and 2 (Píldora flotante): horizontal docked/pill bar above bottom nav.
    const auto drawAudioOnlyThumb = [&](ImVec2 boxMin, ImVec2 boxMax, float radius) {
        if (!m_watch.item.thumbnail.empty()) {
            const float boxW = boxMax.x - boxMin.x;
            const float boxH = boxMax.y - boxMin.y;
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
                list->AddImageRounded(tex->ref(), boxMin, boxMax, uv0, uv1, IM_COL32_WHITE,
                                      radius, ImDrawFlags_RoundCornersAll);
            }
        }
        c.rect(boxMin, boxMax, IM_COL32(0, 0, 0, 72), radius);
    };

    if (style == 1 || style == 2) {
        const bool pill = (style == 2);
        const float barH = c.dp(pill ? 60.0f : 56.0f);
        const float sideMargin = pill ? c.dp(12.0f) : 0.0f;
        const float bottomGap = pill ? c.dp(12.0f) : 0.0f;
        const float radius = pill ? (barH * 0.5f) : 0.0f;
        const float navTop = max.y - c.dp(theme::kBottomBarHeight);

        const ImVec2 targetMin{min.x + sideMargin, navTop - bottomGap - barH};
        const ImVec2 targetMax{max.x - sideMargin, navTop - bottomGap};

        const float shrink = motion::easeOutCubic(
            motion::progress(frame.time, m_mini.minimizedAt, 0.22f));
        if (shrink < 1.0f) {
            frame.animating = true;
        }
        const ImVec2 barMin = lerp(m_mini.fromMin, targetMin, shrink);
        const ImVec2 barMax = lerp(m_mini.fromMax, targetMax, shrink);
        m_mini.min = barMin;
        m_mini.max = barMax;
        m_mini.dragging = false;

        if (pill) {
            const float sh = c.dp(4.0f);
            c.rect({barMin.x, barMin.y + c.dp(2.0f)}, {barMax.x, barMax.y + sh}, kShadowColor, radius);
        }
        c.rect(barMin, barMax, theme::kSurfaceRaised, radius);
        if (pill) {
            list->AddRect(barMin, barMax, IM_COL32(0xff, 0xff, 0xff, 0x24), radius,
                          std::max(1.0f, c.dp(1.0f)), ImDrawFlags_RoundCornersAll);
        } else {
            list->AddLine(barMin, {barMax.x, barMin.y}, theme::kDivider, std::max(1.0f, c.dp(1.0f)));
        }

        // Left video thumbnail/surface: full-capsule rounded clip for Píldora flotante.
        const float thumbInset = pill ? c.dp(6.0f) : 0.0f;
        const float thumbLeft = pill ? c.dp(8.0f) : 0.0f;
        const float thumbH = std::max(1.0f, (barMax.y - barMin.y) - thumbInset * 2.0f);
        const float thumbW = thumbH / theme::kAspect16x9;
        const ImVec2 thumbMin{barMin.x + thumbLeft, barMin.y + thumbInset};
        const ImVec2 thumbMax{thumbMin.x + thumbW, thumbMin.y + thumbH};
        const float thumbR = pill ? (thumbH * 0.5f) : 0.0f;
        const float thumbZoom = pill ? m_videoSurface->fillZoom(thumbMin, thumbMax) : 1.0f;
        c.rect(thumbMin, thumbMax, IM_COL32_BLACK, thumbR);
        if (m_watch.audioOnly) {
            drawAudioOnlyThumb(thumbMin, thumbMax, thumbR);
        } else {
            m_videoSurface->draw(list, thumbMin, thumbMax, thumbZoom, thumbR);
        }
        if (state == media::PlayerState::Loading || m_player.buffering()) {
            c.spinner({(thumbMin.x + thumbMax.x) * 0.5f, (thumbMin.y + thumbMax.y) * 0.5f},
                      c.dp(20.0f), theme::kTextPrimary, frame.time);
            frame.animating = true;
        }

        // Right controls: Play/Pause + Close.
        const float midY = (barMin.y + barMax.y) * 0.5f;
        const float closeX = barMax.x - c.dp(pill ? 28.0f : 20.0f);
        const float playX = closeX - c.dp(40.0f);
        if (iconButton(frame, Icon::Close, {closeX, midY}, theme::kTextPrimary)) {
            later([this] { closeMiniPlayer(); });
            return;
        }
        if (iconButton(frame, playing ? Icon::Pause : Icon::Play, {playX, midY}, theme::kTextPrimary)) {
            m_player.setPaused(playing);
            return;
        }

        // Middle title + channel text.
        const float textX = thumbMax.x + c.dp(10.0f);
        const float textW = std::max(1.0f, (playX - c.dp(22.0f)) - textX);
        const std::string titleText =
            !m_watch.item.title.empty()
                ? m_watch.item.title
                : (m_watch.details ? m_watch.details->title : std::string{});
        const std::string channelText =
            !m_watch.item.channel.empty()
                ? m_watch.item.channel
                : (m_watch.details ? m_watch.details->channel : std::string{});
        const float titleH = c.lineHeight(theme::kBodySize);
        const float subH = c.lineHeight(theme::kCaptionSize);
        const float totalTextH = titleH + c.dp(2.0f) + subH;
        const float textTop = midY - totalTextH * 0.5f;
        medium.line({textX, textTop}, textW, theme::kBodySize, theme::kTextPrimary, titleText);
        c.line({textX, textTop + titleH + c.dp(2.0f)}, textW, theme::kCaptionSize,
               theme::kTextSecondary, channelText);

        // Progress bar along bottom edge (inset cleanly inside the rounded pill).
        if (duration > 0) {
            const float progInset = pill ? (radius * 0.85f) : 0.0f;
            const float progH = c.dp(kProgressHeight);
            const float progY = barMax.y - progH - (pill ? c.dp(2.5f) : 0.0f);
            const float progL = barMin.x + progInset;
            const float progR = barMax.x - progInset;
            c.rect({progL, progY}, {progR, progY + progH}, theme::kTrack);
            c.rect({progL, progY}, {std::lerp(progL, progR, fraction), progY + progH}, theme::kAccent);
        }

        if (frame.touch.tapped(barMin, barMax)) {
            later([this] { restoreVideo(); });
        }
        return;
    }

    // Styles 0 (Flotante) and 3 (Compacto): draggable corner-snapping video window.
    const bool compact = (style == 3);
    const float widthFrac = compact ? 0.36f : kWidthFraction;
    const float cornerRad = compact ? c.dp(12.0f) : c.dp(theme::kCornerRadius);
    const float margin = c.dp(kMargin);
    const ImVec2 size{(max.x - min.x) * widthFrac,
                      (max.x - min.x) * widthFrac * theme::kAspect16x9};
    const float left = min.x + margin;
    const float right = max.x - margin - size.x;
    const float top = min.y + c.dp(theme::kTopBarHeight) + margin;
    const float bottom = max.y - c.dp(theme::kBottomBarHeight) - margin - size.y;
    const std::array<ImVec2, 4> corners{ImVec2{left, top}, ImVec2{right, top}, ImVec2{left, bottom},
                                        ImVec2{right, bottom}};
    if (m_mini.position.x < 0) {
        m_mini.position = corners[m_mini.corner];
    }

    if (frame.touch.dragging() && !m_mini.dragging &&
        frame.touch.startedIn(m_mini.min, m_mini.max)) {
        m_mini.dragging = true;
        m_mini.grabbed = m_mini.position;
    }
    if (m_mini.dragging) {
        if (frame.touch.down()) {
            m_mini.position = {m_mini.grabbed.x + frame.touch.position().x - frame.touch.start().x,
                               m_mini.grabbed.y + frame.touch.position().y - frame.touch.start().y};
        } else {
            m_mini.dragging = false;
            ImVec2 aim = m_mini.position;
            if (const auto fling = frame.touch.flingVelocity()) {
                aim.x += fling->x * kFlingLead;
                aim.y += fling->y * kFlingLead;
            }
            float nearest = std::numeric_limits<float>::max();
            for (std::size_t i = 0; i < corners.size(); ++i) {
                const float distance = std::hypot(corners[i].x - aim.x, corners[i].y - aim.y);
                if (distance < nearest) {
                    nearest = distance;
                    m_mini.corner = i;
                }
            }
        }
        frame.animating = true;
    } else {
        const ImVec2 target = corners[m_mini.corner];
        const bool movingX =
            motion::approach(m_mini.position.x, target.x, frame.seconds, kSnapRate);
        const bool movingY =
            motion::approach(m_mini.position.y, target.y, frame.seconds, kSnapRate);
        frame.animating |= movingX || movingY;
    }

    const float shrink = motion::easeOutCubic(
        motion::progress(frame.time, m_mini.minimizedAt, 0.24f));
    if (shrink < 1) {
        frame.animating = true;
    }
    const ImVec2 windowMin = lerp(m_mini.fromMin, m_mini.position, shrink);
    const ImVec2 windowMax =
        lerp(m_mini.fromMax, {m_mini.position.x + size.x, m_mini.position.y + size.y}, shrink);
    m_mini.min = windowMin;
    m_mini.max = windowMax;

    const float shadow = c.dp(kShadow);
    c.rect({windowMin.x - shadow * 0.5f, windowMin.y},
           {windowMax.x + shadow * 0.5f, windowMax.y + shadow}, kShadowColor, cornerRad);
    c.rect(windowMin, windowMax, IM_COL32_BLACK, cornerRad);
    if (m_watch.audioOnly) {
        drawAudioOnlyThumb(windowMin, windowMax, cornerRad);
    } else {
        m_videoSurface->draw(list, windowMin, windowMax, 1.0f, cornerRad);
    }

    if (duration > 0) {
        const float barTop = windowMax.y - c.dp(kProgressHeight);
        c.rect({windowMin.x, barTop}, windowMax, theme::kTrack);
        c.rect({windowMin.x, barTop}, {std::lerp(windowMin.x, windowMax.x, fraction), windowMax.y},
               theme::kAccent);
    }
    if (state == media::PlayerState::Loading || m_player.buffering()) {
        c.spinner({(windowMin.x + windowMax.x) * 0.5f, (windowMin.y + windowMax.y) * 0.5f},
                  theme::kSpinnerSize, theme::kTextPrimary, frame.time);
        frame.animating = true;
    }

    list->AddRect(windowMin, windowMax, IM_COL32(0xff, 0xff, 0xff, 0x28),
                  cornerRad, c.dp(1.0f), ImDrawFlags_RoundCornersAll);

    const float inset = c.dp(compact ? 14.0f : 18.0f);
    const ImVec2 closePos{windowMax.x - inset, windowMin.y + inset};
    list->AddCircleFilled(closePos, c.dp(compact ? 10.0f : 12.0f), IM_COL32(0, 0, 0, 0x72));
    if (iconButton(frame, Icon::Close, closePos, theme::kTextPrimary)) {
        later([this] { closeMiniPlayer(); });
        return;
    }

    if (!compact && state != media::PlayerState::Loading && !m_player.buffering()) {
        const ImVec2 center{(windowMin.x + windowMax.x) * 0.5f, (windowMin.y + windowMax.y) * 0.5f};
        list->AddCircleFilled(center, c.dp(18.0f), IM_COL32(0, 0, 0, 0x62));
        if (iconButton(frame, playing ? Icon::Pause : Icon::Play, center, theme::kTextPrimary)) {
            m_player.setPaused(playing);
            return;
        }
    }

    if (!m_mini.dragging && frame.touch.tapped(windowMin, windowMax)) {
        later([this] { restoreVideo(); });
        return;
    }
}

} // namespace sloptube::app
