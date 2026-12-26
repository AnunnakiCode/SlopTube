#include "app/ui/Views.hpp"
#include "app/media/VideoSurface.hpp"

#include "app/ui/Avatars.hpp"
#include "app/ui/Motion.hpp"
#include "app/ui/Strings.hpp"
#include "app/ui/Theme.hpp"
#include "app/ui/Thumbnails.hpp"
#include "app/ui/Touch.hpp"
#include "core/http/Client.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <unordered_map>

namespace sloptube::app {
namespace {

using innertube::Item;
using innertube::ItemKind;

constexpr float kTextGap = 4;     // dp between stacked text blocks.
constexpr float kIconTarget = 48; // dp, minimum touch target.
constexpr float kTitleLines = 2;
constexpr float kShelfMenuWidth = 24; // dp of a tile's ••• beside its title.
constexpr float kChipSpacing = 8;     // dp between chips, as on the official app.
constexpr float kShelfTitleGap = 15;  // dp from a tile's thumbnail to its title, as measured.
// Feed cards, as measured on the official app.
constexpr float kCardTextX = 57;       // dp from the card's left edge to its title.
constexpr float kCardMenuInset = 36;   // dp from the right edge to the centre of •••.
constexpr float kCardMenuGap = 16;     // dp between the title and •••.
constexpr float kCardMetaGap = 6;      // dp between the title and the metadata.
constexpr float kCardMetaSpacing = 10; // dp between metadata segments.
constexpr float kViewsIcon = 8;        // dp, the ▷ before the views.
constexpr std::string_view kDetailSeparator = " • ";
constexpr float kRowTitleLines = 3;
constexpr float kStatusWidth = 280;  // dp, width of centred status messages.
constexpr float kRippleSpeed = 2.5f; // Ripple radius growth, in rectangle diagonals per second.
constexpr ImU32 kRipple = IM_COL32(0xff, 0xff, 0xff, 0x24);
constexpr ImU32 kShimmer = IM_COL32(0xff, 0xff, 0xff, 0x10);
constexpr int kSkeletonRows = 6;

struct CardMetrics {
    float thumbnail;
    float height;
};

CardMetrics cardMetrics(const Frame& frame, float width) {
    const Canvas& c = frame.canvas;
    const float thumbnail = width * theme::kAspect16x9;
    const float text = c.dp(theme::kGutter) + c.lineHeight(theme::kTitleSize) * kTitleLines +
                       c.dp(kTextGap) + c.lineHeight(theme::kCaptionSize);
    return {thumbnail, thumbnail + text + c.dp(theme::kCardSpacing)};
}

// A channel among search results, as measured on the official app: a large avatar beside the name,
// handle and subscribers, then a button to the channel.
constexpr float kChannelPadding = 20; // dp, above the avatar and below the button
constexpr float kChannelGap = 13;     // dp, between the avatar and the button

float channelCardHeight(const Frame& frame) {
    return frame.dp(kChannelPadding * 2 + theme::kLargeAvatarSize + kChannelGap +
                    theme::kButtonHeight);
}

float rowHeight(const Frame& frame) {
    return frame.dp(theme::kRowThumbnailWidth * theme::kAspect16x9 + theme::kGutter);
}

void drawBadge(Frame& frame, std::string_view text, ImVec2 thumbnailMax) {
    if (text.empty()) {
        return;
    }
    const Canvas& c = frame.canvas;
    const Canvas label = c.with(theme::kLabelWeight);
    const ImVec2 extent = label.measure(theme::kCaptionSize, text);
    const float padding = c.dp(theme::kBadgePadding);
    const ImVec2 max{thumbnailMax.x - c.dp(theme::kBadgeMargin),
                     thumbnailMax.y - c.dp(theme::kBadgeMargin)};
    const ImVec2 min{max.x - extent.x - padding * 2, max.y - extent.y - padding};
    c.rect(min, max, theme::kBadge, theme::kBadgePadding);
    label.text({min.x + padding, min.y + padding * 0.5f}, theme::kCaptionSize, IM_COL32_WHITE,
               text);
}

// The official app's compact metadata: the views without their unit, the age abbreviated
// ("288 k vues • il y a 6 heures" -> "288 k", "il y a 6 h").
struct CompactMeta {
    std::string views; // Empty when the detail has none.
    std::string age;
};

CompactMeta compactMeta(std::string_view source) {
    // The server separates numbers from their units with no-break spaces ("283\u00A0k\u00A0vues").
    std::string detail(source);
    for (const std::string_view space : {"\xC2\xA0", "\xE2\x80\xAF"}) {
        for (auto at = detail.find(space); at != std::string::npos; at = detail.find(space, at)) {
            detail.replace(at, space.size(), " ");
        }
    }
    const std::string_view text = detail;
    CompactMeta meta;
    std::string_view rest = text;
    if (const auto separator = text.find(kDetailSeparator); separator != std::string_view::npos) {
        std::string_view views = text.substr(0, separator);
        rest = text.substr(separator + kDetailSeparator.size());
        for (const std::string_view unit : {" de vues", " vues", " vue", " views", " view"}) {
            if (views.ends_with(unit)) {
                meta.views = views.substr(0, views.size() - unit.size());
                break;
            }
        }
        if (meta.views.empty()) {
            rest = text; // Not a view count ("1,4 k spectateurs"): kept whole.
        }
    }
    meta.age = rest;
    constexpr std::array<std::pair<std::string_view, std::string_view>, 13> kUnits{{
        {" secondes", " s"},
        {" seconde", " s"},
        {" minutes", " min"},
        {" minute", " min"},
        {" heures", " h"},
        {" heure", " h"},
        {" jours", " j"},
        {" jour", " j"},
        {" semaines", " sem."},
        {" semaine", " sem."},
        {" ans", " a"},
        {" an", " a"},
        {" mois", " m."},
    }};
    for (const auto& [unit, shortUnit] : kUnits) {
        if (meta.age.ends_with(unit)) {
            meta.age.replace(meta.age.size() - unit.size(), unit.size(), shortUnit);
            break;
        }
    }
    return meta;
}

} // namespace

void drawCompactMeta(Frame& frame, const Item& item, std::string_view channel, ImVec2 at,
                     float width) {
    // The channel, then ▷ and the views, then the age, spaced apart without separators.
    const Canvas& c = frame.canvas;
    const Canvas label = c.with(theme::kLabelWeight);
    const float right = at.x + width;
    float x = at.x;
    const auto segment = [&](std::string_view text) {
        if (text.empty() || x >= right) {
            return;
        }
        label.line({x, at.y}, right - x, theme::kCaptionSize, theme::kTextSecondary, text);
        x += label.measure(theme::kCaptionSize, text).x + c.dp(kCardMetaSpacing);
    };
    const CompactMeta meta = compactMeta(item.detail);
    segment(channel);
    if (!meta.views.empty() && x < right) {
        const float size = c.dp(kViewsIcon);
        const float centerY = at.y + c.lineHeight(theme::kCaptionSize) * 0.5f;
        c.list()->AddTriangle({x, centerY - size * 0.5f}, {x, centerY + size * 0.5f},
                              {x + size * 0.9f, centerY}, theme::kTextSecondary, c.dp(1.2f));
        x += size + c.dp(2);
        segment(meta.views);
    }
    segment(meta.age);
}

std::string compactDetail(std::string_view detail) {
    const CompactMeta meta = compactMeta(detail);
    if (meta.views.empty()) {
        return meta.age;
    }
    return meta.views + " \u00B7 " + meta.age;
}

namespace {

bool drawCard(Frame& frame, const Item& item, ImVec2 origin, float width, bool* muteTapped = nullptr) {
    const Canvas& c = frame.canvas;
    const CardMetrics metrics = cardMetrics(frame, width);
    drawPressed(frame, origin, {origin.x + width, origin.y + metrics.height});

    if (item.kind == ItemKind::Playlist) {
        const float gutter = c.dp(theme::kGutter);
        const float stackTop = origin.y + c.dp(4);
        c.list()->AddRectFilled({origin.x + gutter + c.dp(16), stackTop},
                                {origin.x + width - gutter - c.dp(16), stackTop + c.dp(6)},
                                IM_COL32(0x3a, 0x3a, 0x3a, 0xff), c.dp(6),
                                ImDrawFlags_RoundCornersTop);
        c.list()->AddRectFilled({origin.x + gutter + c.dp(8), stackTop + c.dp(5)},
                                {origin.x + width - gutter - c.dp(8), stackTop + c.dp(12)},
                                IM_COL32(0x5c, 0x5c, 0x5c, 0xff), c.dp(8),
                                ImDrawFlags_RoundCornersTop);
        const ImVec2 thumbMin{origin.x + gutter, stackTop + c.dp(10)};
        const float thumbW = std::max(1.0f, width - gutter * 2.0f);
        const ImVec2 thumbMax{origin.x + width - gutter, thumbMin.y + thumbW * theme::kAspect16x9};
        drawThumbnail(frame, imageUrl(item), thumbMin, thumbMax, 10.0f);

        if (innertube::isMix(item.id) || item.badge == "Mix") {
            const Canvas label = c.with(theme::kLabelWeight);
            const std::string_view mixText = tr(Text::MixBadge);
            const ImVec2 extent = label.measure(theme::kCaptionSize, mixText);
            const float padX = c.dp(6);
            const float padY = c.dp(3);
            const float iconSize = c.dp(14);
            const float gap = c.dp(4);
            const float pillW = padX * 2 + iconSize + gap + extent.x;
            const float pillH = std::max(extent.y, iconSize) + padY * 2;
            const ImVec2 bMax{thumbMax.x - c.dp(theme::kBadgeMargin),
                              thumbMax.y - c.dp(theme::kBadgeMargin)};
            const ImVec2 bMin{bMax.x - pillW, bMax.y - pillH};
            c.rect(bMin, bMax, IM_COL32(0x0f, 0x0f, 0x0f, 0xd8), 4.0f);
            c.icon(Icon::Mix, {bMin.x + padX + iconSize * 0.5f, (bMin.y + bMax.y) * 0.5f}, 14.0f,
                   IM_COL32_WHITE);
            label.text({bMin.x + padX + iconSize + gap, (bMin.y + bMax.y - extent.y) * 0.5f},
                       theme::kCaptionSize, IM_COL32_WHITE, mixText);
        } else {
            drawBadge(frame, item.badge, thumbMax);
        }

        const float top = thumbMax.y + c.dp(10);
        const float textX = origin.x + gutter;
        const float menuX = origin.x + width - c.dp(22);
        const float textWidth = std::max(1.0f, menuX - c.dp(kCardMenuGap) - textX);
        const float titleHeight =
            c.with(Weight::Bold)
                .paragraph({textX, top}, textWidth, theme::kTitleSize, theme::kTextPrimary,
                           item.title, static_cast<int>(kTitleLines));
        c.icon(Icon::MoreVertical, {menuX, top + c.lineHeight(theme::kTitleSize) * 0.5f}, 20,
               theme::kTextPrimary);
        const float subY = top + titleHeight + c.dp(4);
        if (innertube::isMix(item.id)) {
            std::string_view sub = !item.channel.empty() ? item.channel : item.detail;
            if (const auto sep = sub.find(kDetailSeparator); sep != std::string_view::npos) {
                sub = sub.substr(0, sep);
            }
            c.line({textX, subY}, textWidth, theme::kCaptionSize, theme::kTextSecondary, sub);
        } else {
            drawCompactMeta(frame, item, item.channel, {textX, subY}, textWidth);
        }
        const float target = c.dp(kIconTarget) * 0.5f;
        return frame.touch.tapped({menuX - target, top - c.dp(8)}, {menuX + target, top + target * 2});
    }

    const ImVec2 thumbnailMax{origin.x + width, origin.y + metrics.thumbnail};
    const std::string thumbUrl = imageUrl(item);
    drawThumbnail(frame, thumbUrl, origin, thumbnailMax, 0);
    const Texture* thumbTex = frame.thumbnails.get(thumbUrl, 0);
    const ImU32 resolvedAmbient =
        (thumbTex != nullptr) ? theme::resolveThumbAmbientColor(thumbTex->ambientColor) : 0;
    if (thumbTex != nullptr && resolvedAmbient != 0) {
        const float fade = std::clamp(
            std::chrono::duration<float>(frame.now - thumbTex->readyAt).count() /
                motion::kFadeDuration,
            0.0f, 1.0f);
        const float alphaScale = motion::easeOutCubic(fade);
        const ImU32 rgb = resolvedAmbient & ~IM_COL32_A_MASK;
        const auto withA = [&](float a) -> ImU32 {
            return rgb | (static_cast<ImU32>(std::clamp(a * alphaScale, 0.0f, 255.0f))
                          << IM_COL32_A_SHIFT);
        };
        const float featherY = std::max(origin.y, thumbnailMax.y - c.dp(14));
        c.list()->AddRectFilledMultiColor({origin.x, featherY}, thumbnailMax, withA(0.0f),
                                          withA(0.0f), withA(64.0f), withA(64.0f));
        const float bodyH = std::max(0.0f, (origin.y + metrics.height) - thumbnailMax.y);
        const float y0 = thumbnailMax.y;
        const float y1 = y0 + bodyH * 0.30f;
        const float y2 = y0 + bodyH * 0.62f;
        const float y3 = y0 + bodyH;
        c.list()->AddRectFilledMultiColor({origin.x, y0}, {origin.x + width, y1}, withA(158.0f),
                                          withA(158.0f), withA(88.0f), withA(88.0f));
        c.list()->AddRectFilledMultiColor({origin.x, y1}, {origin.x + width, y2}, withA(88.0f),
                                          withA(88.0f), withA(30.0f), withA(30.0f));
        c.list()->AddRectFilledMultiColor({origin.x, y2}, {origin.x + width, y3}, withA(30.0f),
                                          withA(30.0f), withA(0.0f), withA(0.0f));
    }
        bool previewActive = false;
    ImVec2 muteCenter{};
    if (frame.preview != nullptr && frame.preview->videoId == item.id &&
        frame.preview->surface != nullptr && frame.preview->surface->hasFrame()) {
        previewActive = true;
        const float zoom = frame.preview->surface->fillZoom(origin, thumbnailMax);
        frame.preview->surface->draw(c.list(), origin, thumbnailMax, zoom);
        if (frame.preview->progress >= 0.0f) {
            const float barH = c.dp(3);
            const float fillW = width * std::clamp(frame.preview->progress, 0.0f, 1.0f);
            c.list()->AddRectFilled({origin.x, thumbnailMax.y - barH}, thumbnailMax,
                                    IM_COL32(255, 255, 255, 70));
            c.list()->AddRectFilled({origin.x, thumbnailMax.y - barH},
                                    {origin.x + fillW, thumbnailMax.y},
                                    IM_COL32(255, 0, 51, 255));
        }
        muteCenter = {thumbnailMax.x - c.dp(22), origin.y + c.dp(22)};
        const float pillR = c.dp(15);
        c.list()->AddCircleFilled(muteCenter, pillR, IM_COL32(0, 0, 0, 155));
        const float u = c.dp(1);
        c.list()->AddRectFilled({muteCenter.x - 6 * u, muteCenter.y - 3 * u},
                                {muteCenter.x - 2.5f * u, muteCenter.y + 3 * u},
                                IM_COL32_WHITE);
        c.list()->AddTriangleFilled({muteCenter.x - 3 * u, muteCenter.y - 3 * u},
                                    {muteCenter.x + 2 * u, muteCenter.y - 6.5f * u},
                                    {muteCenter.x + 2 * u, muteCenter.y + 6.5f * u},
                                    IM_COL32_WHITE);
        c.list()->AddTriangleFilled({muteCenter.x - 3 * u, muteCenter.y - 3 * u},
                                    {muteCenter.x + 2 * u, muteCenter.y + 6.5f * u},
                                    {muteCenter.x - 3 * u, muteCenter.y + 3 * u},
                                    IM_COL32_WHITE);
        if (frame.preview->muted) {
            c.list()->AddLine({muteCenter.x + 4 * u, muteCenter.y - 3 * u},
                              {muteCenter.x + 8 * u, muteCenter.y + 3 * u}, IM_COL32_WHITE,
                              1.6f * u);
            c.list()->AddLine({muteCenter.x + 8 * u, muteCenter.y - 3 * u},
                              {muteCenter.x + 4 * u, muteCenter.y + 3 * u}, IM_COL32_WHITE,
                              1.6f * u);
        } else {
            c.list()->AddLine({muteCenter.x + 4.5f * u, muteCenter.y - 3 * u},
                              {muteCenter.x + 5.5f * u, muteCenter.y + 3 * u}, IM_COL32_WHITE,
                              1.6f * u);
            c.list()->AddLine({muteCenter.x + 7 * u, muteCenter.y - 5 * u},
                              {muteCenter.x + 8 * u, muteCenter.y + 5 * u}, IM_COL32_WHITE,
                              1.6f * u);
        }
    }
    if (!previewActive && item.kind == ItemKind::Video && !innertube::isMix(item.id)) {
        float progress = item.watchProgress;
        if (frame.watchProgress != nullptr && !item.id.empty()) {
            if (const auto it = frame.watchProgress->find(item.id); it != frame.watchProgress->end()) {
                progress = std::max(progress, it->second);
            }
        }
        progress = std::clamp(progress, 0.0f, 1.0f);
        if (progress > 0.0f) {
            const float barH = c.dp(3.0f);
            const float fillW = width * progress;
            c.list()->AddRectFilled({origin.x, thumbnailMax.y - barH}, thumbnailMax,
                                    IM_COL32(255, 255, 255, 70));
            c.list()->AddRectFilled({origin.x, thumbnailMax.y - barH},
                                    {origin.x + fillW, thumbnailMax.y},
                                    IM_COL32(255, 0, 51, 255));
        }
    }
    drawBadge(frame, item.badge, thumbnailMax);

    // As measured on the official app: the avatar 12 dp from the edge and below the picture, the
    // title in bold from 57 dp, ••• centred 36 dp from the right edge.
    const float gutter = c.dp(theme::kGutter);
    const float avatar = c.dp(theme::kAvatarSize);
    const float top = thumbnailMax.y + gutter;
    drawAvatar(frame, itemAvatar(frame, item), item.channel,
               {origin.x + gutter + avatar * 0.5f, top + avatar * 0.5f}, theme::kAvatarSize);

    const float textX = origin.x + c.dp(kCardTextX);
    const float menuX = origin.x + width - c.dp(kCardMenuInset);
    const float textWidth = menuX - c.dp(kCardMenuGap) - textX;
    const float titleHeight =
        c.with(Weight::Bold)
            .paragraph({textX, top}, textWidth, theme::kTitleSize, theme::kTextPrimary, item.title,
                       static_cast<int>(kTitleLines));
    c.icon(Icon::MoreHorizontal, {menuX, top + c.lineHeight(theme::kTitleSize) * 0.5f}, 20,
           theme::kTextPrimary);

    drawCompactMeta(frame, item, item.channel, {textX, top + titleHeight + c.dp(kCardMetaGap)},
                    textWidth);

    if (previewActive && muteTapped != nullptr) {
        const float muteHit = c.dp(22);
        if (frame.touch.tapped({muteCenter.x - muteHit, muteCenter.y - muteHit},
                               {muteCenter.x + muteHit, muteCenter.y + muteHit})) {
            *muteTapped = true;
            if (frame.preview->toggleMute != nullptr) {
                *frame.preview->toggleMute = true;
            }
            return false;
        }
    }
    const float target = c.dp(kIconTarget) * 0.5f;
    return frame.touch.tapped({menuX - target, top - c.dp(8)}, {menuX + target, top + target * 2});
}

// Returns whether its button was tapped (the rest of the card is hit-tested by the list).
bool drawChannelCard(Frame& frame, const Item& item, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    const Canvas heading = c.with(theme::kHeadingWeight);
    const float gutter = c.dp(theme::kGutter);
    const float avatar = c.dp(theme::kLargeAvatarSize);
    const float top = origin.y + c.dp(kChannelPadding);
    drawAvatar(frame, item.avatar, item.title,
               {origin.x + gutter + avatar * 0.5f, top + avatar * 0.5f}, theme::kLargeAvatarSize);

    const float textX = origin.x + gutter * 2 + avatar;
    const float textWidth = origin.x + width - gutter - textX;
    const float textHeight =
        c.lineHeight(theme::kHeadlineSize) + c.lineHeight(theme::kCaptionSize) * 2;
    float y = top + (avatar - textHeight) * 0.5f;
    heading.line({textX, y}, textWidth, theme::kHeadlineSize, theme::kTextPrimary, item.title);
    y += c.lineHeight(theme::kHeadlineSize);
    c.line({textX, y}, textWidth, theme::kCaptionSize, theme::kTextSecondary, item.channel);
    y += c.lineHeight(theme::kCaptionSize);
    c.line({textX, y}, textWidth, theme::kCaptionSize, theme::kTextSecondary, item.detail);

    const float buttonTop = top + avatar + c.dp(kChannelGap);
    return pillButton(frame, tr(Text::GoToChannel), {origin.x + gutter, buttonTop},
                      {origin.x + width - gutter, buttonTop + c.dp(theme::kButtonHeight)}, false);
}

void drawRow(Frame& frame, const Item& item, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    const float gutter = c.dp(theme::kGutter);
    const float height = rowHeight(frame);
    drawPressed(frame, origin, {origin.x + width, origin.y + height});

    const ImVec2 thumbnailMin{origin.x + gutter, origin.y};
    const ImVec2 thumbnailMax{thumbnailMin.x + c.dp(theme::kRowThumbnailWidth),
                              thumbnailMin.y +
                                  c.dp(theme::kRowThumbnailWidth) * theme::kAspect16x9};
    if (item.kind == ItemKind::Channel) {
        drawAvatar(
            frame, item.avatar, item.title,
            {(thumbnailMin.x + thumbnailMax.x) * 0.5f, (thumbnailMin.y + thumbnailMax.y) * 0.5f},
            theme::kLargeAvatarSize);
    } else {
        drawThumbnail(frame, imageUrl(item), thumbnailMin, thumbnailMax, theme::kCornerRadius);
        if (item.kind == ItemKind::Video && !innertube::isMix(item.id)) {
            float progress = item.watchProgress;
            if (frame.watchProgress != nullptr && !item.id.empty()) {
                if (const auto it = frame.watchProgress->find(item.id);
                    it != frame.watchProgress->end()) {
                    progress = std::max(progress, it->second);
                }
            }
            progress = std::clamp(progress, 0.0f, 1.0f);
            if (progress > 0.0f) {
                const float barH = c.dp(3.0f);
                const float fillW = (thumbnailMax.x - thumbnailMin.x) * progress;
                c.list()->PushClipRect(thumbnailMin, thumbnailMax, true);
                c.list()->AddRectFilled({thumbnailMin.x, thumbnailMax.y - barH}, thumbnailMax,
                                        IM_COL32(255, 255, 255, 70));
                c.list()->AddRectFilled({thumbnailMin.x, thumbnailMax.y - barH},
                                        {thumbnailMin.x + fillW, thumbnailMax.y},
                                        IM_COL32(255, 0, 51, 255));
                c.list()->PopClipRect();
            }
        }
        drawBadge(frame, item.badge, thumbnailMax);
    }

    const float textX = thumbnailMax.x + gutter;
    const float textWidth = origin.x + width - gutter - textX;
    float y = origin.y;
    y += c.paragraph({textX, y}, textWidth, theme::kBodySize, theme::kTextPrimary, item.title,
                     static_cast<int>(kRowTitleLines - 1));
    y += c.dp(kTextGap);
    c.line({textX, y}, textWidth, theme::kCaptionSize, theme::kTextSecondary, item.channel);
    y += c.lineHeight(theme::kCaptionSize);
    c.line({textX, y}, textWidth, theme::kCaptionSize, theme::kTextSecondary, item.detail);
}

} // namespace

void drawDurationBadge(Frame& frame, std::string_view text, ImVec2 thumbnailMax) {
    drawBadge(frame, text, thumbnailMax);
}

void drawWatchProgress(Frame& frame, const Item& item, ImVec2 thumbnailMin, ImVec2 thumbnailMax,
                       float roundingDp) {
    if (item.kind != ItemKind::Video || innertube::isMix(item.id)) {
        return;
    }
    float progress = item.watchProgress;
    if (frame.watchProgress != nullptr && !item.id.empty()) {
        if (const auto it = frame.watchProgress->find(item.id); it != frame.watchProgress->end()) {
            progress = std::max(progress, it->second);
        }
    }
    progress = std::clamp(progress, 0.0f, 1.0f);
    if (progress <= 0.0f) {
        return;
    }
    const Canvas& c = frame.canvas;
    const float barH = c.dp(3.0f);
    const float width = thumbnailMax.x - thumbnailMin.x;
    if (width <= 0.0f) {
        return;
    }
    const float fillW = width * progress;
    if (roundingDp > 0.0f) {
        c.list()->PushClipRect(thumbnailMin, thumbnailMax, true);
    }
    c.list()->AddRectFilled({thumbnailMin.x, thumbnailMax.y - barH}, thumbnailMax,
                            IM_COL32(255, 255, 255, 70));
    c.list()->AddRectFilled({thumbnailMin.x, thumbnailMax.y - barH},
                            {thumbnailMin.x + fillW, thumbnailMax.y},
                            IM_COL32(255, 0, 51, 255));
    if (roundingDp > 0.0f) {
        c.list()->PopClipRect();
    }
}

std::string imageUrl(const Item& item) {
    if (!item.thumbnail.empty()) {
        return item.thumbnail;
    }
    switch (item.kind) {
    case ItemKind::Video:
    case ItemKind::Short:
    case ItemKind::Live:
        return thumbnailUrl(item.id);
    case ItemKind::Channel:
    case ItemKind::Playlist:
        break;
    }
    return {};
}

std::string formatDuration(std::int64_t seconds) {
    seconds = std::max<std::int64_t>(seconds, 0);
    const auto hours = seconds / 3600;
    const auto minutes = (seconds / 60) % 60;
    const auto rest = seconds % 60;
    if (hours > 0) {
        return std::format("{}:{:02}:{:02}", hours, minutes, rest);
    }
    return std::format("{}:{:02}", minutes, rest);
}

void drawThumbnail(Frame& frame, const std::string& url, ImVec2 min, ImVec2 max, float roundingDp,
                   int maxWidth) {
    const Canvas& c = frame.canvas;
    const Texture* texture = frame.thumbnails.get(url, maxWidth);
    const float fade = texture == nullptr
                           ? 0
                           : std::chrono::duration<float>(frame.now - texture->readyAt).count() /
                                 motion::kFadeDuration;
    if (fade < 1) {
        c.rect(min, max, theme::kPlaceholder, roundingDp);
    }
    if (texture == nullptr) {
        return;
    }
    if (fade < 1) {
        frame.animating = true;
    }
    // Centre-crop the image to the box's aspect ratio (strips 4:3 letterboxing).
    const float boxAspect = (max.x - min.x) / std::max(max.y - min.y, 1.0f);
    const float imageAspect =
        static_cast<float>(texture->width) / static_cast<float>(std::max(texture->height, 1));
    ImVec2 uv0{0, 0};
    ImVec2 uv1{1, 1};
    if (imageAspect < boxAspect) {
        const float visible = imageAspect / boxAspect;
        uv0.y = (1 - visible) * 0.5f;
        uv1.y = 1 - uv0.y;
    } else {
        const float visible = boxAspect / imageAspect;
        uv0.x = (1 - visible) * 0.5f;
        uv1.x = 1 - uv0.x;
    }
    c.list()->AddImageRounded(texture->ref(), min, max, uv0, uv1,
                              motion::withAlpha(IM_COL32_WHITE, motion::easeOutCubic(fade)),
                              c.dp(roundingDp));
}

void drawAvatar(Frame& frame, const std::string& url, std::string_view name, ImVec2 center,
                float sizeDp) {
    const Canvas& c = frame.canvas;
    const float radius = c.dp(sizeDp) * 0.5f;
    const int pixels = static_cast<int>(radius * 2);
    const Texture* texture = url.empty() ? nullptr : frame.thumbnails.get(avatarUrl(url, pixels));
    if (texture == nullptr) {
        c.avatar(center, sizeDp, name);
        return;
    }
    const float fade =
        std::chrono::duration<float>(frame.now - texture->readyAt).count() / motion::kFadeDuration;
    if (fade < 1) {
        c.avatar(center, sizeDp, name);
        frame.animating = true;
    }
    c.list()->AddImageRounded(texture->ref(), {center.x - radius, center.y - radius},
                              {center.x + radius, center.y + radius}, {0, 0}, {1, 1},
                              motion::withAlpha(IM_COL32_WHITE, motion::easeOutCubic(fade)),
                              radius);
}

const std::string& itemAvatar(Frame& frame, const Item& item) {
    return item.avatar.empty() ? frame.avatars.get(item) : item.avatar;
}

void drawPressed(Frame& frame, ImVec2 min, ImVec2 max, float roundingDp) {
    if (!frame.touch.pressed(min, max)) {
        return;
    }
    const Canvas& c = frame.canvas;
    const float diagonal = std::hypot(max.x - min.x, max.y - min.y);
    const float t = frame.touch.pressDuration() * kRippleSpeed;
    c.rect(min, max, motion::withAlpha(theme::kSurfacePressed, std::min(t * 2, 1.0f) * 0.5f),
           roundingDp);
    c.list()->PushClipRect(min, max, true);
    c.list()->AddCircleFilled(frame.touch.start(), diagonal * motion::easeOutCubic(t), kRipple);
    c.list()->PopClipRect();
    frame.animating = true;
}

struct ShortGridMetrics {
    float padX;
    float gap;
    float colWidth;
    float cardHeight;
    float rowStride;
};

ShortGridMetrics shortGridMetrics(const Canvas& c, float width) {
    const float padX = c.dp(8);
    const float gap = c.dp(8);
    const float colWidth = std::max(1.0f, (width - padX * 2.0f - gap) * 0.5f);
    const float cardHeight = colWidth * 1.62f;
    return {padX, gap, colWidth, cardHeight, cardHeight + gap};
}

bool drawShortGridCard(Frame& frame, const Item& item, ImVec2 min, ImVec2 max, bool hasMenu) {
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    drawThumbnail(frame, imageUrl(item), min, max, 10.0f);

    const float cardH = max.y - min.y;
    const float gradTop = max.y - cardH * 0.42f;
    c.list()->AddRectFilledMultiColor({min.x, gradTop}, max, IM_COL32(0, 0, 0, 0),
                                      IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 185),
                                      IM_COL32(0, 0, 0, 185));

    bool menuTapped = false;
    if (hasMenu) {
        const ImVec2 menuCenter{max.x - c.dp(16), min.y + c.dp(18)};
        c.icon(Icon::MoreVertical, {menuCenter.x + c.dp(0.8f), menuCenter.y + c.dp(0.8f)}, 18,
               IM_COL32(0, 0, 0, 140));
        c.icon(Icon::MoreVertical, menuCenter, 18, IM_COL32(255, 255, 255, 240));
        const ImVec2 menuMin{max.x - c.dp(36), min.y};
        const ImVec2 menuMax{max.x, min.y + c.dp(38)};
        menuTapped = frame.touch.tapped(menuMin, menuMax);
    }

    const float pad = c.dp(10);
    const float innerW = std::max(1.0f, (max.x - min.x) - pad * 2.0f);
    float bottomY = max.y - pad;

    if (!item.detail.empty()) {
        std::string_view views(item.detail);
        if (const auto sep = views.find(" · "); sep != std::string_view::npos) {
            views = views.substr(0, sep);
        } else if (const auto dot = views.find(" • "); dot != std::string_view::npos) {
            views = views.substr(0, dot);
        }
        const float viewsH = c.lineHeight(theme::kCaptionSize);
        bottomY -= viewsH;
        c.line({min.x + pad, bottomY}, innerW, theme::kCaptionSize, IM_COL32(235, 235, 235, 255),
               views);
        bottomY -= c.dp(2);
    }

    if (!item.title.empty()) {
        const float titleSize = theme::kBodySize;
        const int lines = std::clamp(medium.lineCount(innerW, titleSize, item.title, 2), 1, 2);
        const float titleH = medium.lineHeight(titleSize) * static_cast<float>(lines);
        medium.paragraph({min.x + pad, bottomY - titleH}, innerW, titleSize,
                         IM_COL32(255, 255, 255, 255), item.title, 2);
    }

    return menuTapped;
}

void drawSkeleton(Frame& frame, ItemStyle style, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const float width = max.x - min.x;
    const float gutter = c.dp(theme::kGutter);
    const float line = c.lineHeight(theme::kBodySize) * 0.7f;
    ImDrawList* list = c.list();
    list->PushClipRect(min, max, true);

    float y = min.y;
    for (int row = 0; row < kSkeletonRows && y < max.y; ++row) {
        if (style == ItemStyle::Card) {
            const float thumbnail = width * theme::kAspect16x9;
            c.rect({min.x, y}, {max.x, y + thumbnail}, theme::kPlaceholder);
            const float top = y + thumbnail + gutter;
            const float avatar = c.dp(theme::kAvatarSize);
            list->AddCircleFilled({min.x + gutter + avatar * 0.5f, top + avatar * 0.5f},
                                  avatar * 0.5f, theme::kPlaceholder);
            const float textX = min.x + gutter * 2 + avatar;
            c.rect({textX, top}, {max.x - gutter * 2, top + line}, theme::kPlaceholder, 4);
            c.rect({textX, top + line * 1.6f}, {textX + (max.x - textX) * 0.55f, top + line * 2.6f},
                   theme::kPlaceholder, 4);
            y += cardMetrics(frame, width).height;
        } else if (style == ItemStyle::ShortGrid) {
            const ShortGridMetrics grid = shortGridMetrics(c, width);
            const ImVec2 leftMin{min.x + grid.padX, y};
            const ImVec2 leftMax{leftMin.x + grid.colWidth, y + grid.cardHeight};
            const ImVec2 rightMin{leftMax.x + grid.gap, y};
            const ImVec2 rightMax{rightMin.x + grid.colWidth, y + grid.cardHeight};
            c.rect(leftMin, leftMax, theme::kPlaceholder, 10.0f);
            c.rect(rightMin, rightMax, theme::kPlaceholder, 10.0f);
            y += grid.rowStride;
        } else {
            const float thumbWidth = c.dp(theme::kRowThumbnailWidth);
            c.rect({min.x + gutter, y},
                   {min.x + gutter + thumbWidth, y + thumbWidth * theme::kAspect16x9},
                   theme::kPlaceholder, theme::kCornerRadius);
            const float textX = min.x + gutter * 2 + thumbWidth;
            c.rect({textX, y}, {max.x - gutter, y + line}, theme::kPlaceholder, 4);
            c.rect({textX, y + line * 1.6f}, {textX + (max.x - textX) * 0.5f, y + line * 2.6f},
                   theme::kPlaceholder, 4);
            y += rowHeight(frame);
        }
    }

    // A soft diagonal band sweeping across every placeholder.
    const float phase =
        static_cast<float>(std::fmod(frame.time, motion::kShimmerPeriod)) / motion::kShimmerPeriod;
    const float band = width * 0.4f;
    const float x = min.x - band + (width + band * 2) * phase;
    list->AddRectFilledMultiColor({x - band, min.y}, {x, max.y}, IM_COL32(0, 0, 0, 0), kShimmer,
                                  kShimmer, IM_COL32(0, 0, 0, 0));
    list->AddRectFilledMultiColor({x, min.y}, {x + band, max.y}, kShimmer, IM_COL32(0, 0, 0, 0),
                                  IM_COL32(0, 0, 0, 0), kShimmer);
    list->PopClipRect();
    frame.animating = true;
}

std::optional<std::size_t> drawList(Frame& frame, Feed& feed, ItemStyle style, ImVec2 min,
                                    ImVec2 max, const ListHeader& header,
                                    const std::function<void()>& nearEnd,
                                    std::span<const ListInsert> inserts,
                                    std::optional<std::size_t>* menu,
                                    std::optional<std::size_t>* centeredCard) {
    const float width = max.x - min.x;
    const float viewport = max.y - min.y;
    const float cardHeight =
        style == ItemStyle::Card ? cardMetrics(frame, width).height : rowHeight(frame);
    const float channelHeight = style == ItemStyle::Card ? channelCardHeight(frame) : cardHeight;
    const auto itemHeight = [&](const Item& item) {
        return item.kind == ItemKind::Channel ? channelHeight : cardHeight;
    };
    const bool more = feed.loading || !feed.page.continuation.empty();
    const float footer = more ? frame.dp(kIconTarget) : 0;
    const auto count = feed.page.items.size();
    // Inserts only count once the items above them exist.
    while (!inserts.empty() && inserts.back().after > count) {
        inserts = inserts.first(inserts.size() - 1);
    }
    float insertsHeight = 0;
    for (const auto& insert : inserts) {
        insertsHeight += insert.height;
    }
    const ShortGridMetrics shortGrid = shortGridMetrics(frame.canvas, width);
    float itemsHeight = 0;
    if (style == ItemStyle::ShortGrid) {
        const std::size_t rows = (count + 1) / 2;
        itemsHeight = rows > 0 ? static_cast<float>(rows) * shortGrid.rowStride : 0.0f;
    } else {
        for (const Item& item : feed.page.items) {
            itemsHeight += itemHeight(item);
        }
    }
    const float content =
        header.top + header.height + itemsHeight + insertsHeight + footer + header.bottom;

    feed.scroller.update(frame.touch, min, max, content, frame.seconds, frame.dp(1));
    frame.animating |= feed.scroller.moving();
    const float offset = feed.scroller.offset();

    ImDrawList* list = frame.canvas.list();
    list->PushClipRect(min, max, true);

    if (header.draw && offset < header.top + header.height) {
        header.draw(frame, {min.x, min.y + header.top - offset}, width);
    }
    motion::Layer contentLayer(list);

    // Items and inserts are laid out top to bottom; an insert sits below `after` items.
    float y = min.y + header.top + header.height - offset;
    std::size_t nextInsert = 0;
    const auto drawInsertsBefore = [&](std::size_t index) {
        for (; nextInsert < inserts.size() && inserts[nextInsert].after <= index; ++nextInsert) {
            const auto& insert = inserts[nextInsert];
            if (y < max.y && y + insert.height > min.y) {
                insert.draw(frame, {min.x, y}, width);
            }
            y += insert.height;
        }
    };

    std::optional<std::size_t> tapped;
    std::optional<std::size_t> bestCenter;
    float bestCenterDist = 1e9f;
    const float readingY = min.y + (max.y - min.y) * 0.45f;
    if (style == ItemStyle::ShortGrid) {
        for (std::size_t index = 0; index < count && y < max.y; index += 2) {
            drawInsertsBefore(index);
            const ImVec2 rowOrigin{min.x, y};
            y += shortGrid.rowStride;
            if (rowOrigin.y >= max.y || rowOrigin.y + shortGrid.cardHeight <= min.y) {
                continue;
            }
            for (std::size_t col = 0; col < 2 && index + col < count; ++col) {
                const std::size_t itemIndex = index + col;
                const float x = min.x + shortGrid.padX +
                                static_cast<float>(col) * (shortGrid.colWidth + shortGrid.gap);
                const ImVec2 cardMin{x, rowOrigin.y};
                const ImVec2 cardMax{x + shortGrid.colWidth, rowOrigin.y + shortGrid.cardHeight};
                if (drawShortGridCard(frame, feed.page.items[itemIndex], cardMin, cardMax,
                                      menu != nullptr) &&
                    menu != nullptr) {
                    *menu = itemIndex;
                    continue;
                }
                const ImVec2 hitMin{cardMin.x, std::max(cardMin.y, min.y)};
                const ImVec2 hitMax{cardMax.x, std::min(cardMax.y, max.y)};
                if (frame.touch.tapped(hitMin, hitMax)) {
                    tapped = itemIndex;
                }
            }
        }
    } else {
        for (std::size_t index = 0; index < count && y < max.y; ++index) {
            drawInsertsBefore(index);
            const Item& item = feed.page.items[index];
            const float height = itemHeight(item);
            const ImVec2 origin{min.x, y};
            y += height;
            if (origin.y >= max.y || y <= min.y) {
                continue;
            }
            if (item.kind == ItemKind::Channel && style == ItemStyle::Card) {
                if (drawChannelCard(frame, item, origin, width)) {
                    tapped = index;
                }
            } else if (style == ItemStyle::Card) {
                if (item.kind == ItemKind::Video || item.kind == ItemKind::Live) {
                    const float midY = (origin.y + y) * 0.5f;
                    const float dist = std::abs(midY - readingY);
                    if (midY >= min.y && midY <= max.y && dist < bestCenterDist) {
                        bestCenterDist = dist;
                        bestCenter = index;
                    }
                }
                bool muteTapped = false;
                if (drawCard(frame, item, origin, width, &muteTapped) && menu != nullptr) {
                    *menu = index;
                    continue; // The ••• took the tap.
                }
                if (muteTapped) {
                    continue; // The speaker button took the tap.
                }
            } else {
                drawRow(frame, item, origin, width);
            }
            const ImVec2 hitMin{origin.x, std::max(origin.y, min.y)};
            const ImVec2 hitMax{origin.x + width, std::min(y, max.y)};
            if (frame.touch.tapped(hitMin, hitMax)) {
                tapped = index;
            }
        }
    }
    drawInsertsBefore(count);

    const float footerTop = min.y - offset + content - header.bottom - footer;
    if (more && footerTop < max.y) {
        frame.canvas.spinner({min.x + width * 0.5f, footerTop + footer * 0.5f}, theme::kSpinnerSize,
                             theme::kTextSecondary, frame.time);
        frame.animating = true;
    }
    contentLayer.end({header.contentOffsetX, 0.0f}, header.contentAlpha);
    list->PopClipRect();

    if (!feed.loading && !feed.page.continuation.empty() && offset + viewport * 4 >= content &&
        nearEnd) {
        nearEnd();
    }
    if (centeredCard != nullptr) {
        *centeredCard = bestCenter;
    }
    return tapped;
}

float shelfHeight(const Frame& frame) {
    const Canvas& c = frame.canvas;
    return c.dp(theme::kShelfThumbnailWidth * theme::kAspect16x9 + kShelfTitleGap + kTextGap) +
           c.lineHeight(theme::kBodySize) * kTitleLines + c.lineHeight(theme::kCaptionSize);
}

std::optional<std::size_t> drawShelf(Frame& frame, Feed& feed, ImVec2 origin, float width,
                                     std::optional<std::size_t>* menu) {
    const Canvas& c = frame.canvas;
    const float gutter = c.dp(theme::kShelfSpacing);
    const float tile = c.dp(theme::kShelfThumbnailWidth);
    const float menuWidth = menu != nullptr ? c.dp(kShelfMenuWidth) : 0;
    const float stride = tile + gutter;
    const float height = shelfHeight(frame);
    const ImVec2 max{origin.x + width, origin.y + height};
    const auto count = feed.page.items.size();

    feed.scroller.update(frame.touch, origin, max, gutter + static_cast<float>(count) * stride,
                         frame.seconds, c.dp(1));
    frame.animating |= feed.scroller.moving();

    std::optional<std::size_t> tapped;
    c.list()->PushClipRect(origin, max, true);
    for (std::size_t index = 0; index < count; ++index) {
        const float x =
            origin.x + gutter + static_cast<float>(index) * stride - feed.scroller.offset();
        if (x + tile < origin.x) {
            continue;
        }
        if (x >= max.x) {
            break;
        }
        const Item& item = feed.page.items[index];
        const ImVec2 thumbnailMax{x + tile, origin.y + tile * theme::kAspect16x9};
        drawThumbnail(frame, imageUrl(item), {x, origin.y}, thumbnailMax, theme::kCornerRadius);
        if (item.kind == ItemKind::Video && !innertube::isMix(item.id)) {
            float progress = item.watchProgress;
            if (frame.watchProgress != nullptr && !item.id.empty()) {
                if (const auto it = frame.watchProgress->find(item.id);
                    it != frame.watchProgress->end()) {
                    progress = std::max(progress, it->second);
                }
            }
            progress = std::clamp(progress, 0.0f, 1.0f);
            if (progress > 0.0f) {
                const float barH = c.dp(3.0f);
                const float fillW = tile * progress;
                c.list()->PushClipRect({x, origin.y}, thumbnailMax, true);
                c.list()->AddRectFilled({x, thumbnailMax.y - barH}, thumbnailMax,
                                        IM_COL32(255, 255, 255, 70));
                c.list()->AddRectFilled({x, thumbnailMax.y - barH},
                                        {x + fillW, thumbnailMax.y},
                                        IM_COL32(255, 0, 51, 255));
                c.list()->PopClipRect();
            }
        }
        drawBadge(frame, item.badge, thumbnailMax);
        const float titleY = thumbnailMax.y + c.dp(kShelfTitleGap);
        float y = titleY;
        y += c.with(theme::kTitleWeight)
                 .paragraph({x, y}, tile - menuWidth, theme::kBodySize, theme::kTextPrimary,
                            item.title, static_cast<int>(kTitleLines));
        c.with(theme::kLabelWeight)
            .line({x, y}, tile - menuWidth, theme::kCaptionSize, theme::kTextSecondary,
                  item.channel);
        // ••• beside the title, as on the official app.
        const ImVec2 menuMin{x + tile - menuWidth, titleY - c.dp(kTextGap)};
        const ImVec2 menuMax{x + tile + gutter * 0.5f, titleY + c.lineHeight(theme::kBodySize) * 2};
        if (menu != nullptr) {
            c.icon(Icon::MoreHorizontal,
                   {x + tile - menuWidth * 0.5f + c.dp(4),
                    titleY + c.lineHeight(theme::kBodySize) * 0.5f},
                   18, theme::kTextPrimary);
        }
        if (menu != nullptr && frame.touch.tapped(menuMin, menuMax)) {
            *menu = index;
        } else if (frame.touch.tapped({x, origin.y}, {x + tile, max.y})) {
            tapped = index;
        }
    }
    c.list()->PopClipRect();
    return tapped;
}

bool iconButton(Frame& frame, Icon icon, ImVec2 center, ImU32 color) {
    const float half = frame.dp(kIconTarget) * 0.5f;
    const ImVec2 min{center.x - half, center.y - half};
    const ImVec2 max{center.x + half, center.y + half};
    if (frame.touch.pressed(min, max)) {
        const float grow = motion::easeOutCubic(frame.touch.pressDuration() * 6);
        frame.canvas.list()->AddCircleFilled(center, half * 0.8f * grow, theme::kSurfacePressed);
        frame.animating = true;
    }
    frame.canvas.icon(icon, center, theme::kIconSize, color);
    return frame.touch.tapped(min, max);
}

bool pillButton(Frame& frame, std::string_view label, ImVec2 min, ImVec2 max, bool primary) {
    const Canvas& c = frame.canvas;
    const bool pressed = frame.touch.pressed(min, max);
    const ImU32 fill = primary ? theme::kTextPrimary : theme::kSurface;
    motion::Layer layer(c.list());
    c.rect(min, max, fill, theme::kPillRadius);
    drawPressed(frame, min, max, theme::kPillRadius);
    const Canvas text = c.with(theme::kLabelWeight);
    const ImVec2 extent = text.measure(theme::kBodySize, label);
    text.text({(min.x + max.x - extent.x) * 0.5f, (min.y + max.y - extent.y) * 0.5f},
              theme::kBodySize, primary ? theme::kTextOnLight : theme::kTextPrimary, label);
    layer.end({}, 1, pressed ? motion::kPressScale : 1,
              {(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f});
    return frame.touch.tapped(min, max);
}

bool textRow(Frame& frame, std::string_view label, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    const Canvas heading = c.with(theme::kHeadingWeight);
    const float height = frame.dp(kIconTarget);
    const ImVec2 max{origin.x + width, origin.y + height};
    drawPressed(frame, origin, max);
    const float margin = c.dp(theme::kShelfSpacing); // Section titles line up with the shelves.
    const ImVec2 extent = heading.measure(theme::kSectionSize, label);
    heading.text({origin.x + margin, origin.y + (height - extent.y) * 0.5f}, theme::kSectionSize,
                 theme::kTextPrimary, label);
    c.icon(Icon::ChevronRight,
           {origin.x + margin + extent.x + c.dp(theme::kIconSize) * 0.6f, origin.y + height * 0.5f},
           theme::kIconSize * 0.8f, theme::kTextPrimary);
    return frame.touch.tapped(origin, max);
}

std::string_view friendlyError(std::string_view error) {
    if (error.starts_with(http::kTransportError)) {
        return tr(Text::NoConnection);
    }
    // The app's own messages start with a lowercase tag and a colon ("player: ...").
    const auto colon = error.find(": ");
    const bool technical =
        colon != std::string_view::npos && colon > 0 && colon < 24 &&
        std::ranges::all_of(
            error.substr(0, colon),
            [](char ch) {
                return (ch >= 'a' && ch <= 'z') || ch == '_' || ch == '/' || ch == ' ';
            });
    return technical ? tr(Text::SomethingWentWrong) : error;
}

namespace {
struct ChipAnimState {
    float selectMix = 0.0f;
    float pressScale = 1.0f;
    bool initialized = false;
};

[[nodiscard]] ImU32 lerpChipColor(ImU32 a, ImU32 b, float t) {
    const float u = std::clamp(t, 0.0f, 1.0f);
    const auto chan = [&](int shift) -> ImU32 {
        const float ca = static_cast<float>((a >> shift) & 0xffU);
        const float cb = static_cast<float>((b >> shift) & 0xffU);
        return static_cast<ImU32>(std::lround(ca + (cb - ca) * u)) & 0xffU;
    };
    return (chan(IM_COL32_R_SHIFT) << IM_COL32_R_SHIFT) |
           (chan(IM_COL32_G_SHIFT) << IM_COL32_G_SHIFT) |
           (chan(IM_COL32_B_SHIFT) << IM_COL32_B_SHIFT) |
           (chan(IM_COL32_A_SHIFT) << IM_COL32_A_SHIFT);
}
} // namespace

bool chipButton(Frame& frame, std::string_view label, ImVec2 origin, bool selected, float& x) {
    static std::unordered_map<std::size_t, ChipAnimState> s_chipAnims;
    ChipAnimState& anim = s_chipAnims[std::hash<std::string_view>{}(label)];
    if (!anim.initialized) {
        anim.selectMix = selected ? 1.0f : 0.0f;
        anim.pressScale = 1.0f;
        anim.initialized = true;
    }

    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    const float gutter = c.dp(theme::kGutter);
    const float height = c.dp(theme::kChipHeight);
    const float extra = c.dp(6.0f) * anim.selectMix;
    const float width = medium.measure(theme::kBodySize, label).x + gutter * 2 + extra;
    const ImVec2 max{origin.x + width, origin.y + height};

    const bool pressed = frame.touch.pressed(origin, max);
    frame.animating |=
        motion::approach(anim.selectMix, selected ? 1.0f : 0.0f, frame.seconds, 16.0f);
    frame.animating |=
        motion::approach(anim.pressScale, pressed ? motion::kPressScale : 1.0f, frame.seconds, 22.0f);

    const float cx = (origin.x + max.x) * 0.5f;
    const float cy = (origin.y + max.y) * 0.5f;
    const float halfW = width * 0.5f * anim.pressScale;
    const float halfH = height * 0.5f * anim.pressScale;
    const ImVec2 drawMin{cx - halfW, cy - halfH};
    const ImVec2 drawMax{cx + halfW, cy + halfH};
    const float chipR = c.dp(10.0f) * anim.pressScale;
    ImDrawList* list = c.list();

    // Brushed metallic silver fill when selected; deep obsidian dark fill when unselected.
    const int fillStart = list->VtxBuffer.Size;
    list->AddRectFilled(drawMin, drawMax, IM_COL32(0xff, 0xff, 0xff, 0xff), chipR,
                        ImDrawFlags_RoundCornersAll);
    const int fillEnd = list->VtxBuffer.Size;
    const float spanX = std::max(1.0f, drawMax.x - drawMin.x);
    const float spanY = std::max(1.0f, drawMax.y - drawMin.y);
    for (int vi = fillStart; vi < fillEnd; ++vi) {
        ImDrawVert& v = list->VtxBuffer[vi];
        const float u = std::clamp((v.pos.x - drawMin.x) / spanX, 0.0f, 1.0f);
        const float t = std::clamp((v.pos.y - drawMin.y) / spanY, 0.0f, 1.0f);
        const float sheen = std::clamp(0.55f * (1.0f - t) + 0.45f * (1.0f - std::abs(u - 0.36f) * 1.6f),
                                       0.0f, 1.0f);
        const ImU32 silverCol =
            lerpChipColor(IM_COL32(0x8a, 0x90, 0x99, 0xff), IM_COL32(0xee, 0xf0, 0xf4, 0xff), sheen);
        const ImU32 darkCol =
            lerpChipColor(IM_COL32(0x0d, 0x0e, 0x11, 0xff), IM_COL32(0x1b, 0x1d, 0x22, 0xff), 1.0f - t);
        v.col = lerpChipColor(darkCol, silverCol, anim.selectMix);
    }

    // Crisp metallic silver rim (subtle top sheen fading slightly at the bottom).
    const int rimStart = list->VtxBuffer.Size;
    const float borderW = c.dp(anim.selectMix > 0.5f ? 1.15f : 1.25f) * anim.pressScale;
    list->AddRect(drawMin, drawMax, IM_COL32(0xff, 0xff, 0xff, 0xff), chipR, borderW,
                  ImDrawFlags_RoundCornersAll);
    const int rimEnd = list->VtxBuffer.Size;
    for (int vi = rimStart; vi < rimEnd; ++vi) {
        ImDrawVert& v = list->VtxBuffer[vi];
        const float t = std::clamp((v.pos.y - drawMin.y) / spanY, 0.0f, 1.0f);
        const ImU32 inactiveRim =
            lerpChipColor(IM_COL32(0xc4, 0xc9, 0xd1, 0xf0), IM_COL32(0x6e, 0x73, 0x7c, 0xd8), t);
        const ImU32 activeRim =
            lerpChipColor(IM_COL32(0xff, 0xff, 0xff, 0xf2), IM_COL32(0x9a, 0xa0, 0xa8, 0xe0), t);
        v.col = lerpChipColor(inactiveRim, activeRim, anim.selectMix);
    }

    if (anim.selectMix > 0.01f) {
        const float barW = c.dp(2.4f) * anim.pressScale;
        const float barH = c.dp(16.0f) * anim.selectMix * anim.pressScale;
        const float barX = drawMin.x + c.dp(7.5f) * anim.pressScale;
        const float barY = cy - barH * 0.5f;
        const ImU32 barCol = motion::withAlpha(theme::kAccent, anim.selectMix);
        list->AddRectFilled({barX, barY}, {barX + barW, barY + barH}, barCol, barW * 0.5f,
                            ImDrawFlags_RoundCornersAll);
    }

    drawPressed(frame, drawMin, drawMax, chipR);
    const ImU32 textCol =
        lerpChipColor(IM_COL32(0xf2, 0xf4, 0xf7, 0xff), IM_COL32(0x0d, 0x0f, 0x13, 0xff), anim.selectMix);
    const float textX = drawMin.x + (gutter + extra) * anim.pressScale;
    const float textY = cy - c.lineHeight(theme::kBodySize) * 0.5f;
    medium.text({textX, textY}, theme::kBodySize, textCol, label);

    x += width + c.dp(kChipSpacing);
    return frame.touch.tapped(origin, max);
}

bool switchRow(Frame& frame, std::string_view label, std::string_view detail, ImVec2 origin,
               float width, std::optional<bool> on) {
    constexpr float kTrackWidth = 36; // dp, as Material switches.
    constexpr float kTrackHeight = 20;
    constexpr float kKnob = 7;
    const Canvas& c = frame.canvas;
    const float gutter = c.dp(theme::kGutter);
    const float height = c.dp(kSettingRowHeight);
    const ImVec2 max{origin.x + width, origin.y + height};
    drawPressed(frame, origin, max);

    const float trackWidth = on ? c.dp(kTrackWidth) + gutter : 0;
    const float textWidth = width - gutter * 2 - trackWidth;
    const float textHeight = c.lineHeight(theme::kBodySize) + c.lineHeight(theme::kCaptionSize);
    const float textTop = origin.y + (height - textHeight) * 0.5f;
    c.line({origin.x + gutter, textTop}, textWidth, theme::kBodySize, theme::kTextPrimary, label);
    c.line({origin.x + gutter, textTop + c.lineHeight(theme::kBodySize)}, textWidth,
           theme::kCaptionSize, theme::kTextSecondary, detail);

    if (on) {
        const float centerY = origin.y + height * 0.5f;
        const ImVec2 trackMin{max.x - gutter - c.dp(kTrackWidth),
                              centerY - c.dp(kTrackHeight) * 0.5f};
        const ImVec2 trackMax{max.x - gutter, centerY + c.dp(kTrackHeight) * 0.5f};
        c.rect(trackMin, trackMax, *on ? theme::kAccent : theme::kTrack, kTrackHeight * 0.5f);
        const float knobX =
            *on ? trackMax.x - c.dp(kTrackHeight) * 0.5f : trackMin.x + c.dp(kTrackHeight) * 0.5f;
        c.list()->AddCircleFilled({knobX, centerY}, c.dp(kKnob), theme::kTextPrimary);
    }
    return frame.touch.tapped(origin, max);
}

bool drawFeedStatus(Frame& frame, const Feed& feed, ImVec2 min, ImVec2 max, ItemStyle style) {
    const Canvas& c = frame.canvas;
    const ImVec2 center{(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f};
    if (feed.loading && feed.page.items.empty()) {
        drawSkeleton(frame, style, min, max);
        return false;
    }
    if (feed.error.empty() && (!feed.loaded || !feed.page.items.empty())) {
        return false;
    }

    const float width = std::min(c.dp(kStatusWidth), max.x - min.x);
    const std::string_view message =
        feed.error.empty() ? tr(Text::Nothing) : friendlyError(feed.error);
    const float textHeight =
        c.paragraph({center.x - width * 0.5f, center.y - c.dp(kIconTarget)}, width,
                    theme::kBodySize, theme::kTextSecondary, message, 4);
    if (feed.error.empty()) {
        return false;
    }
    const float buttonWidth = c.measure(theme::kBodySize, tr(Text::Retry)).x + c.dp(32);
    const ImVec2 buttonMin{center.x - buttonWidth * 0.5f,
                           center.y - c.dp(kIconTarget) + textHeight + c.dp(theme::kGutter)};
    return pillButton(frame, tr(Text::Retry), buttonMin,
                      {buttonMin.x + buttonWidth, buttonMin.y + c.dp(theme::kButtonHeight)}, true);
}

} // namespace sloptube::app
