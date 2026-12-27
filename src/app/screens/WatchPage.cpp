// Watch page details below the player: metadata, channel, rating, comments and description.

#include "app/App.hpp"
#include "app/ui/Motion.hpp"
#include "app/ui/Strings.hpp"
#include "app/ui/Theme.hpp"
#include "app/ui/Touch.hpp"
#include "app/ui/text/TextLayout.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <optional>
#include <vector>

namespace sloptube::app {
namespace {

using innertube::Comment;
using innertube::Rating;
using innertube::toggled;

constexpr std::string_view kBullet = " • ";
constexpr float kChannelRowHeight = 48;  // dp
constexpr float kActionHeight = 36;      // dp, comment action row and rating pill.
constexpr float kActionIcon = 18;        // dp
constexpr float kRowHeight = 48;         // dp, header and input rows of sheets.
constexpr float kEstimatedComment = 120; // dp, height assumed for rows not yet drawn.
constexpr int kCollapsedCommentLines = 4;
constexpr int kExpandedCommentLines = 400;
constexpr int kDescriptionLines = 1000;
// Ids of comments shown optimistically before the server has assigned them one.
constexpr std::string_view kLocalCommentPrefix = "local:";

[[nodiscard]] std::optional<std::int64_t> parseTimestampSeconds(std::string_view token) {
    // Strip trailing/leading punctuation commonly attached to timestamps (e.g. "4:30,", "(4:30)").
    while (!token.empty() && !std::isdigit(static_cast<unsigned char>(token.front()))) {
        token.remove_prefix(1);
    }
    while (!token.empty() && !std::isdigit(static_cast<unsigned char>(token.back()))) {
        token.remove_suffix(1);
    }
    if (token.size() < 4 || token.size() > 8) {
        return std::nullopt;
    }
    std::int64_t parts[3]{0, 0, 0};
    int count = 0;
    std::size_t pos = 0;
    while (pos <= token.size() && count < 3) {
        const std::size_t colon = token.find(':', pos);
        const std::string_view part =
            colon == std::string_view::npos ? token.substr(pos) : token.substr(pos, colon - pos);
        if (part.empty() || part.size() > 2) {
            return std::nullopt;
        }
        std::int64_t value = 0;
        for (const char ch : part) {
            if (!std::isdigit(static_cast<unsigned char>(ch))) {
                return std::nullopt;
            }
            value = value * 10 + (ch - '0');
        }
        if (count > 0 && part.size() != 2) {
            return std::nullopt;
        }
        parts[count++] = value;
        if (colon == std::string_view::npos) {
            break;
        }
        pos = colon + 1;
    }
    if (count == 2) {
        if (parts[1] >= 60) {
            return std::nullopt;
        }
        return parts[0] * 60 + parts[1];
    }
    if (count == 3) {
        if (parts[1] >= 60 || parts[2] >= 60) {
            return std::nullopt;
        }
        return parts[0] * 3600 + parts[1] * 60 + parts[2];
    }
    return std::nullopt;
}

void drawTinyHeartBadge(ImDrawList* list, ImVec2 center, float size) {
    const float r = size * 0.28f;
    const ImU32 ring = IM_COL32(0x0f, 0x0f, 0x0f, 0xff);
    const ImU32 red = IM_COL32(0xff, 0x00, 0x33, 0xff);
    const auto drawShape = [&](ImU32 col, float pad) {
        const float rr = r + pad;
        const ImVec2 left{center.x - rr * 0.82f, center.y - rr * 0.35f};
        const ImVec2 right{center.x + rr * 0.82f, center.y - rr * 0.35f};
        const ImVec2 tip{center.x, center.y + rr * 1.95f};
        list->AddCircleFilled(left, rr, col, 10);
        list->AddCircleFilled(right, rr, col, 10);
        list->AddTriangleFilled({left.x - rr * 0.78f, left.y + rr * 0.42f},
                                {right.x + rr * 0.78f, right.y + rr * 0.42f}, tip, col);
    };
    drawShape(ring, size * 0.11f);
    drawShape(red, 0.0f);
}

void drawTinyPinIcon(ImDrawList* list, ImVec2 center, float size, ImU32 col) {
    const float u = size / 12.0f;
    // Slight diagonal pushpin silhouette (head, bar, needle).
    list->AddLine({center.x - 1.5f * u, center.y - 3.5f * u},
                  {center.x + 2.5f * u, center.y - 1.5f * u}, col, 1.5f * u);
    list->AddLine({center.x + 0.5f * u, center.y - 2.5f * u},
                  {center.x - 1.5f * u, center.y + 1.5f * u}, col, 1.5f * u);
    list->AddLine({center.x - 3.2f * u, center.y + 0.6f * u},
                  {center.x + 0.6f * u, center.y + 2.6f * u}, col, 1.5f * u);
    list->AddLine({center.x - 1.3f * u, center.y + 1.6f * u},
                  {center.x - 2.7f * u, center.y + 4.4f * u}, col, 1.2f * u);
}
constexpr float kPopFrom = 0.6f; // Scale the rating icon pops from.
// The header, as measured on the official app.
constexpr float kTitleTop = 18;          // dp from the player to the title.
constexpr float kMetaTop = 9;            // dp from the title to "@handle  likes  views  date".
constexpr float kMetaSpacing = 7;        // dp between the line's parts.
constexpr float kActionsTop = 16.5f;     // dp from that line to the action row.
constexpr float kActionsHeight = 32;     // dp
constexpr float kOwnerAvatar = 32;       // dp
constexpr float kOwnerGap = 8;           // dp from the avatar to the subscription pill.
constexpr float kBellPillWidth = 57;     // dp
constexpr float kBellX = 21;             // dp from the pill's left edge to the bell's centre.
constexpr float kBellChevronX = 39;      // dp to the chevron's centre.
constexpr float kBellIcon = 15.5f;       // dp
constexpr float kChevronIcon = 17.5f;    // dp
constexpr float kSubscribePadding = 14;  // dp each side of "Subscribe".
constexpr float kActionsRight = 20.5f;   // dp from the right edge to the centre of "more".
constexpr float kActionsSpacing = 40.7f; // dp between icon centres.
constexpr float kTeaserHeight = 81;      // dp, the comments card.
constexpr float kTeaserTitleTop = 10.5f; // dp above "Comments".
constexpr float kTeaserTextGap = 9.5f;   // dp from "Comments" to the comment.
constexpr float kTeaserTextSize = 13;    // sp
constexpr float kTeaserAvatar = 22;      // dp
constexpr float kTeaserAvatarX = 14;     // dp from the card's left edge.
constexpr float kTeaserTextX = 8.5f;     // dp from the avatar to the comment.
constexpr float kCardTop = 16;           // dp from the action row to the comments card.

std::string formatCompactCount(std::int64_t count) {
    if (count < 0) {
        return {};
    }
    if (count < 1000) {
        return std::to_string(count);
    }
    const auto formatUnit = [](double value, char suffix) {
        const std::int64_t tenths = static_cast<std::int64_t>(std::round(value * 10.0));
        const std::int64_t whole = tenths / 10;
        const std::int64_t frac = tenths % 10;
        if (whole >= 100 || frac == 0) {
            return std::to_string(whole) + suffix;
        }
        return std::to_string(whole) + '.' + std::to_string(frac) + suffix;
    };
    if (count < 1'000'000) {
        return formatUnit(static_cast<double>(count) / 1000.0, 'K');
    }
    return formatUnit(static_cast<double>(count) / 1'000'000.0, 'M');
}

bool tappedWithin(Frame& frame, ImVec2 min, ImVec2 max, ImVec2 clipMin, ImVec2 clipMax) {
    return frame.touch.tapped({std::max(min.x, clipMin.x), std::max(min.y, clipMin.y)},
                              {std::min(max.x, clipMax.x), std::min(max.y, clipMax.y)});
}

std::string replyLabel(std::int64_t count) {
    if (count == 1) {
        return std::string(tr(Text::OneReply));
    }
    return std::vformat(tr(Text::ReplyCount), std::make_format_args(count));
}

} // namespace

// --- Watch header --------------------------------------------------------------------------------

float App::drawWatchHeader(Frame& frame, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    const float gutter = c.dp(theme::kGutter);
    const float textWidth = width - gutter * 2;
    innertube::Watch* info = m_watch.info ? &*m_watch.info : nullptr;
    const std::string& title =
        info ? info->title : (m_watch.details ? m_watch.details->title : m_watch.item.title);

    // As measured on the official app: the title, then one line of "@handle  likes  views  date
    // more" opening the description.
    float y = origin.y + c.dp(kTitleTop);
    const float top = origin.y;
    y += c.with(theme::kHeadingWeight)
             .paragraph({origin.x + gutter, y}, textWidth, theme::kWatchTitleSize,
                        theme::kTextPrimary, title, 2);
    y += c.dp(kMetaTop);
    {
        const float right = origin.x + width - gutter;
        const float spacing = c.dp(kMetaSpacing);
        const std::string_view more = tr(Text::More);
        const float moreWidth = info ? medium.measure(theme::kCaptionSize, more).x : 0;
        float x = origin.x + gutter;
        // Segments are dropped whole once the line is full, "more" always fits.
        const auto segment = [&](const Canvas& font, ImU32 color, std::string_view text) {
            const float segmentWidth = font.measure(theme::kCaptionSize, text).x;
            if (text.empty() || x + segmentWidth > right - moreWidth - spacing) {
                return;
            }
            font.text({x, y}, theme::kCaptionSize, color, text);
            x += segmentWidth + spacing;
        };
        if (!m_watch.error.empty()) {
            std::string_view errText = friendlyError(m_watch.error);
            if (std::string_view(m_watch.error).starts_with("player: ")) {
                errText = std::string_view(m_watch.error).substr(8);
            }
            const float errH = c.paragraph({x, y}, textWidth, theme::kCaptionSize,
                                           theme::kTextSecondary, errText, 8);
            y += std::max(0.0f, errH - c.lineHeight(theme::kCaptionSize));
        } else if (info) {
            segment(medium, theme::kTextPrimary, info->channel.handle);
            if (info->likesAllowed && !info->likes.empty()) {
                segment(c, theme::kTextSecondary,
                        info->likes + ' ' + std::string(tr(Text::LikesSuffix)));
            }
            segment(c, theme::kTextSecondary, info->views);
            segment(c, theme::kTextSecondary, info->date);
            medium.text({x, y}, theme::kCaptionSize, theme::kTextPrimary, more);
        } else {
            c.line({x, y}, textWidth, theme::kCaptionSize, theme::kTextSecondary,
                   m_watch.item.detail);
        }
    }
    y += c.lineHeight(theme::kCaptionSize);
    if (info && frame.touch.tapped({origin.x, top}, {origin.x + width, y})) {
        openSheet(Sheet::Description);
    }
    if (m_watch.details && (!m_watch.details->debugInfo.empty() || m_player.networkDebug().find("sabr[") != std::string::npos)) {
        y += 4.0f;
        const std::string diag = m_player.networkDebug() + " " + m_watch.details->debugInfo;
        y += c.paragraph({origin.x + gutter, y}, textWidth, theme::kCaptionSize,
                         theme::kTextSecondary, diag, 10);
    }
    y += c.dp(kActionsTop);

    // One row: the channel's avatar and subscription, then like, dislike, share, save and more as
    // bare icons on the right.
    {
        const float height = c.dp(kActionsHeight);
        const float centerY = y + height * 0.5f;
        const float avatar = c.dp(kOwnerAvatar);
        const ImVec2 avatarCenter{origin.x + gutter + avatar * 0.5f, centerY};
        const innertube::ChannelSummary* channel = info ? &info->channel : nullptr;
        drawAvatar(frame, channel ? channel->avatar : itemAvatar(frame, m_watch.item),
                   channel ? channel->name : m_watch.item.channel, avatarCenter, kOwnerAvatar);
        const std::string channelId = channel ? channel->id : m_watch.item.channelId;
        const std::string channelName = channel ? channel->name : m_watch.item.channel;
        if (!channelId.empty() &&
            frame.touch.tapped({origin.x, y},
                               {avatarCenter.x + avatar * 0.5f + c.dp(4), y + height})) {
            later([this, channelId, channelName] { openChannel(channelId, channelName); });
        }

        // Subscribed: a bell pill; otherwise "Subscribe".
        const float pillX = avatarCenter.x + avatar * 0.5f + c.dp(kOwnerGap);
        if (info && info->channel.canSubscribe) {
            auto& owner = info->channel;
            if (owner.subscribed) {
                const ImVec2 pillMin{pillX, y};
                const ImVec2 pillMax{pillX + c.dp(kBellPillWidth), y + height};
                c.rect(pillMin, pillMax, theme::kSurface, kActionsHeight * 0.5f);
                drawPressed(frame, pillMin, pillMax, kActionsHeight * 0.5f);
                c.icon(Icon::Bell, {pillX + c.dp(kBellX), centerY}, kBellIcon, theme::kTextPrimary);
                c.icon(Icon::ChevronDown, {pillX + c.dp(kBellChevronX), centerY}, kChevronIcon,
                       theme::kTextPrimary);
                if (frame.touch.tapped(pillMin, pillMax)) {
                    toggleSubscription(owner);
                }
            } else {
                const std::string_view label = tr(Text::Subscribe);
                const float pillWidth =
                    medium.measure(theme::kBodySize, label).x + c.dp(kSubscribePadding) * 2;
                drawSubscribeButton(frame, owner, {pillX, y}, {pillX + pillWidth, y + height});
            }
        }

        // The icons, right to left from "more".
        float x = origin.x + width - c.dp(kActionsRight);
        constexpr float kCountTextSize = 11.0f;
        const auto action = [&](Icon icon, bool pop = false, std::string_view subLabel = {},
                                bool active = false) {
            const ImVec2 center{x, centerY};
            const float slot = c.dp(kActionsSpacing) * 0.5f;
            x -= c.dp(kActionsSpacing);
            {
                motion::Layer layer(c.list());
                c.icon(icon, center, theme::kIconSize, theme::kTextPrimary);
                const float scale =
                    pop && m_watch.likePopAt >= 0
                        ? kPopFrom + (1 - kPopFrom) *
                                         motion::easeOutBack(motion::progress(
                                             frame.time, m_watch.likePopAt, motion::kPopDuration))
                        : 1;
                layer.end({}, 1, scale, center);
            }
            if (!subLabel.empty()) {
                const float textWidth = c.measure(kCountTextSize, subLabel).x;
                const ImU32 labelColor = active ? theme::kTextPrimary : theme::kTextSecondary;
                c.text({center.x - textWidth * 0.5f, centerY + c.dp(theme::kIconSize * 0.5f + 1.0f)},
                       kCountTextSize, labelColor, subLabel);
            }
            return frame.touch.tapped({center.x - slot, y}, {center.x + slot, y + height});
        };
        if (m_watch.likePopAt >= 0 && frame.time - m_watch.likePopAt < motion::kPopDuration) {
            frame.animating = true;
        }
        if (action(Icon::MoreHorizontal)) {
            later([this, item = m_watch.item] { openItemActions(item); });
        }
        if (action(Icon::Save)) {
            later([this, id = m_watch.item.id] { openSave(id); });
        }
        if (action(m_watch.audioOnly ? Icon::HeadphonesFilled : Icon::Headphones, false, {},
                   m_watch.audioOnly)) {
            m_watch.audioOnly = !m_watch.audioOnly;
            m_player.setVideoHidden(!m_onScreen || m_watch.audioOnly);
        }
        if (info && info->likesAllowed) {
            const bool disliked = info->rating == Rating::Dislike;
            const std::string dislikeLabel =
                m_watch.voteDislikes ? formatCompactCount(*m_watch.voteDislikes) : std::string();
            if (action(disliked ? Icon::ThumbDownFilled : Icon::ThumbDown, disliked,
                       dislikeLabel, disliked)) {
                const Rating next = toggled(info->rating, Rating::Dislike);
                if (m_session.signedIn() && m_watch.voteDislikes) {
                    *m_watch.voteDislikes += (next == Rating::Dislike) ? 1 : -1;
                    *m_watch.voteDislikes = std::max<std::int64_t>(0, *m_watch.voteDislikes);
                }
                if (m_session.signedIn() && info->rating == Rating::Like && m_watch.voteLikes) {
                    *m_watch.voteLikes = std::max<std::int64_t>(0, *m_watch.voteLikes - 1);
                }
                rateVideo(next);
            }
            const bool liked = info->rating == Rating::Like;
            const std::string likeLabel =
                m_watch.voteLikes ? formatCompactCount(*m_watch.voteLikes) : std::string();
            if (action(liked ? Icon::ThumbUpFilled : Icon::ThumbUp, liked, likeLabel, liked)) {
                const Rating next = toggled(info->rating, Rating::Like);
                if (m_session.signedIn() && m_watch.voteLikes) {
                    *m_watch.voteLikes += (next == Rating::Like) ? 1 : -1;
                    *m_watch.voteLikes = std::max<std::int64_t>(0, *m_watch.voteLikes);
                }
                if (m_session.signedIn() && info->rating == Rating::Dislike && m_watch.voteDislikes) {
                    *m_watch.voteDislikes = std::max<std::int64_t>(0, *m_watch.voteDislikes - 1);
                }
                rateVideo(next);
            }
        }
        y += height + c.dp(kCardTop);
    }

    // A live stream's chat, in place of comments: the newest message, the whole chat on a tap.
    if (m_watch.details && m_watch.details->live) {
        const float padding = gutter;
        const ImVec2 cardMin{origin.x + gutter, y};
        const ImVec2 cardMax{origin.x + width - gutter, y + padding * 2.5f +
                                                            c.lineHeight(theme::kBodySize) +
                                                            c.lineHeight(theme::kCaptionSize)};
        c.rect(cardMin, cardMax, theme::kSurface, theme::kCardRadius);
        drawPressed(frame, cardMin, cardMax, theme::kCardRadius);
        medium.text({cardMin.x + padding, y + padding}, theme::kBodySize, theme::kTextPrimary,
                    tr(Text::LiveChat));
        const float lineY = y + padding * 1.5f + c.lineHeight(theme::kBodySize);
        const auto& chat = m_watch.chat;
        if (chat && !chat->messages.empty()) {
            const auto& newest = chat->messages.back();
            c.line({cardMin.x + padding, lineY}, cardMax.x - cardMin.x - padding * 2,
                   theme::kCaptionSize, theme::kTextSecondary, newest.author + "  " + newest.text);
        } else {
            c.rect({cardMin.x + padding, lineY}, {cardMax.x - padding * 4, lineY + c.dp(10)},
                   theme::kPlaceholder, 4);
        }
        if (frame.touch.tapped(cardMin, cardMax)) {
            later([this] { openLiveChat(); });
        }
        y = cardMax.y + gutter;
    } else if (info && !info->commentsToken.empty()) {
        // Comments teaser card, as measured on the official app.
        const float padding = gutter;
        const float avatar = c.dp(kTeaserAvatar);
        const float preview = c.lineHeight(kTeaserTextSize) * 2;
        const ImVec2 cardMin{origin.x + gutter, y};
        const ImVec2 cardMax{origin.x + width - gutter, y + c.dp(kTeaserHeight)};
        c.rect(cardMin, cardMax, theme::kSurface, theme::kCardRadius);
        drawPressed(frame, cardMin, cardMax, theme::kCardRadius);
        float cy = y + c.dp(kTeaserTitleTop);
        medium.text({cardMin.x + padding, cy}, theme::kBodySize, theme::kTextPrimary,
                    tr(Text::Comments));
        c.text({cardMin.x + padding + medium.measure(theme::kBodySize, tr(Text::Comments)).x +
                    gutter * 0.6f,
                cy},
               theme::kBodySize, theme::kTextSecondary, info->commentCount);
        cy += c.lineHeight(theme::kBodySize) + c.dp(kTeaserTextGap);
        const auto& comments = m_watch.comments;
        if (comments && !comments->comments.empty()) {
            const Comment& first = comments->comments.front();
            const float avatarX = cardMin.x + c.dp(kTeaserAvatarX);
            drawAvatar(frame, first.avatar, first.author,
                       {avatarX + avatar * 0.5f, cy + preview * 0.5f}, kTeaserAvatar);
            const float textX = avatarX + avatar + c.dp(kTeaserTextX);
            c.paragraph({textX, cy}, cardMax.x - padding - textX, kTeaserTextSize,
                        theme::kTextPrimary, first.text, 2);
        } else if (comments && comments->loading) {
            c.rect({cardMin.x + padding, cy}, {cardMax.x - padding * 4, cy + c.dp(10)},
                   theme::kPlaceholder, 4);
        }
        if (frame.touch.tapped(cardMin, cardMax)) {
            openSheet(Sheet::Comments);
        }
        y = cardMax.y + gutter;
    }
    return y - origin.y;
}

void App::drawChannelRow(Frame& frame, innertube::ChannelSummary& channel, ImVec2 origin,
                         float width) {
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    const float gutter = c.dp(theme::kGutter);
    const float height = c.dp(kChannelRowHeight);
    const float avatar = c.dp(theme::kAvatarSize);
    const float centerY = origin.y + height * 0.5f;

    const std::string_view label = channel.subscribed ? tr(Text::Subscribed) : tr(Text::Subscribe);
    const float buttonWidth = medium.measure(theme::kBodySize, label).x + gutter * 3;
    const ImVec2 buttonMax{origin.x + width - gutter, centerY + c.dp(theme::kButtonHeight) * 0.5f};
    const ImVec2 buttonMin{buttonMax.x - buttonWidth, buttonMax.y - c.dp(theme::kButtonHeight)};
    drawSubscribeButton(frame, channel, buttonMin, buttonMax);

    const ImVec2 rowMax{buttonMin.x - gutter, origin.y + height};
    drawPressed(frame, origin, rowMax);
    drawAvatar(frame, channel.avatar, channel.name, {origin.x + gutter + avatar * 0.5f, centerY},
               theme::kAvatarSize);
    const float textX = origin.x + gutter * 2 + avatar;
    const float textWidth = rowMax.x - textX;
    const float lines = c.lineHeight(theme::kBodySize) + c.lineHeight(theme::kCaptionSize);
    medium.line({textX, centerY - lines * 0.5f}, textWidth, theme::kBodySize, theme::kTextPrimary,
                channel.name);
    c.line({textX, centerY - lines * 0.5f + c.lineHeight(theme::kBodySize)}, textWidth,
           theme::kCaptionSize, theme::kTextSecondary, channel.subscribers);
    if (!channel.id.empty() && frame.touch.tapped(origin, rowMax)) {
        later([this, id = channel.id, name = channel.name] { openChannel(id, name); });
    }
}

void App::drawSubscribeButton(Frame& frame, innertube::ChannelSummary& channel, ImVec2 min,
                              ImVec2 max) {
    const std::string_view label = channel.subscribed ? tr(Text::Subscribed) : tr(Text::Subscribe);
    if (pillButton(frame, label, min, max, !channel.subscribed)) {
        toggleSubscription(channel);
    }
}

// --- Account actions
// ------------------------------------------------------------------------------

void App::rateVideo(Rating rating) {
    if (!m_session.signedIn()) {
        showToast(tr(Text::SignInToAct));
        return;
    }
    auto& info = *m_watch.info;
    const Rating previous = info.rating;
    info.rating = rating;
    if (rating != Rating::None) {
        m_watch.likePopAt = now();
    }
    m_tasks.run([this, videoId = info.videoId, rating, previous] {
        auto result = m_api.rate(videoId, rating);
        if (result) {
            return;
        }
        m_tasks.post([this, videoId, previous] {
            if (m_watch.info && m_watch.info->videoId == videoId) {
                m_watch.info->rating = previous;
            }
            showToast(tr(Text::ActionFailed));
        });
    });
}

void App::toggleSubscription(innertube::ChannelSummary& channel) {
    if (!m_session.signedIn()) {
        showToast(tr(Text::SignInToAct));
        return;
    }
    // The same channel may be shown on the watch page and on channel pages in the stack.
    const auto apply = [this](const std::string& id, bool subscribed) {
        if (m_watch.info && m_watch.info->channel.id == id) {
            m_watch.info->channel.subscribed = subscribed;
        }
        for (auto& screen : m_stack) {
            if (screen.channel && screen.channel->channel.summary.id == id) {
                screen.channel->channel.summary.subscribed = subscribed;
            }
        }
    };
    const bool subscribed = !channel.subscribed;
    apply(channel.id, subscribed);
    m_tasks.run([this, channel, subscribed, apply] {
        if (m_api.setSubscribed(channel, subscribed)) {
            return;
        }
        m_tasks.post([this, id = channel.id, subscribed, apply] {
            apply(id, !subscribed);
            showToast(tr(Text::ActionFailed));
        });
    });
}

// --- Comments
// --------------------------------------------------------------------------------------

void App::loadComments(const std::shared_ptr<CommentList>& list, std::string token) {
    if (token.empty() || list->loading) {
        return;
    }
    list->loading = true;
    list->error.clear();
    m_tasks.run([this, target = std::weak_ptr(list), token = std::move(token),
                 post = list->postComments] {
        auto page = post ? m_api.postComments(token) : m_api.comments(token);
        m_tasks.post([target, page = std::move(page)]() mutable {
            const auto list = target.lock();
            if (!list) {
                return;
            }
            list->loading = false;
            list->loaded = true;
            if (!page) {
                list->error = std::move(page.error().message);
                return;
            }
            // Replies pages restate the parent first; it is already shown.
            for (auto& comment : page->comments) {
                const bool duplicate = std::ranges::any_of(
                    list->comments, [&](const Comment& known) { return known.id == comment.id; });
                if (!duplicate) {
                    list->comments.push_back(std::move(comment));
                }
            }
            list->heights.resize(list->comments.size(), 0);
            list->expanded.resize(list->comments.size(), false);
            list->continuation = std::move(page->continuation);
        });
    });
}

void App::openReplies(const Comment& parent) {
    if (!m_stack.empty() && m_stack.back().post) {
        openPostReplies(parent);
        return;
    }
    // The parent leads the replies view, fully expanded.
    m_watch.replyParent = parent;
    m_watch.replies = std::make_shared<CommentList>();
    m_watch.replies->comments.push_back(parent);
    m_watch.replies->heights.push_back(0);
    m_watch.replies->expanded.push_back(true);
    loadComments(m_watch.replies, parent.repliesToken);
}

void App::rateComment(const std::shared_ptr<CommentList>& list, std::size_t index, Rating rating) {
    if (list->postComments) {
        showToast(tr(Text::PostActionUnavailable));
        return;
    }
    if (!m_session.signedIn()) {
        showToast(tr(Text::SignInToAct));
        return;
    }
    Comment& comment = list->comments[index];
    const Rating previous = comment.rating;
    comment.rating = rating;
    m_tasks.run([this, target = std::weak_ptr(list), videoId = m_watch.info->videoId,
                 commentId = comment.id, rating, previous] {
        if (m_api.rateComment(videoId, commentId, rating)) {
            return;
        }
        m_tasks.post([this, target, commentId, previous] {
            if (const auto list = target.lock()) {
                for (auto& known : list->comments) {
                    if (known.id == commentId) {
                        known.rating = previous;
                    }
                }
            }
            showToast(tr(Text::ActionFailed));
        });
    });
}

void App::submitComment() {
    const std::string text(m_draft.data());
    if (text.empty() || !m_watch.info) {
        return;
    }
    if (!m_session.signedIn()) {
        showToast(tr(Text::SignInToAct));
        return;
    }
    m_draft.fill(0);
    ImGui::ClearActiveID();

    // Shown immediately, as the official app does, and withdrawn if the post fails.
    const auto accounts = m_session.accounts();
    if (accounts.empty()) {
        return; // Signed out meanwhile.
    }
    const auto& me = accounts[std::min(m_session.activeAccount(), accounts.size() - 1)];
    Comment local{
        .id = std::string(kLocalCommentPrefix) +
              std::to_string(static_cast<std::int64_t>(now() * 1000)),
        .author = me.handle.empty() ? me.name : me.handle,
        .avatar = me.photo,
        .text = text,
        .published = std::string(tr(Text::Posted)),
    };
    const bool reply = m_watch.replyParent.has_value();
    const auto list = reply ? m_watch.replies : m_watch.comments;
    if (!list) {
        return;
    }
    const auto at = list->comments.begin() + (reply ? 1 : 0); // Replies stay under the parent.
    list->comments.insert(at, local);
    list->heights.insert(list->heights.begin() + (reply ? 1 : 0), 0);
    list->expanded.insert(list->expanded.begin() + (reply ? 1 : 0), false);
    list->scroller.reset();

    m_tasks.run([this, target = std::weak_ptr(list), videoId = m_watch.info->videoId,
                 parentId = reply ? m_watch.replyParent->id : std::string(), text,
                 localId = local.id] {
        const auto result = parentId.empty() ? m_api.postComment(videoId, text)
                                             : m_api.reply(videoId, parentId, text);
        if (result) {
            return;
        }
        m_tasks.post([this, target, localId] {
            if (const auto list = target.lock()) {
                for (std::size_t i = 0; i < list->comments.size(); ++i) {
                    if (list->comments[i].id == localId) {
                        const auto offset = static_cast<std::ptrdiff_t>(i);
                        list->comments.erase(list->comments.begin() + offset);
                        list->heights.erase(list->heights.begin() + offset);
                        list->expanded.erase(list->expanded.begin() + offset);
                        break;
                    }
                }
            }
            showToast(tr(Text::ActionFailed));
        });
    });
}

bool App::drawCommentInput(Frame& frame, ImVec2 origin, float width, std::string_view hint) {
    const Canvas& c = frame.canvas;
    const float gutter = c.dp(theme::kGutter);
    const float height = c.dp(kRowHeight);
    const float avatar = c.dp(theme::kSmallAvatarSize);
    const float centerY = origin.y + height * 0.5f;

    const auto accounts = m_session.accounts();
    if (!accounts.empty()) {
        const auto& me = accounts[std::min(m_session.activeAccount(), accounts.size() - 1)];
        drawAvatar(frame, me.photo, me.name, {origin.x + gutter + avatar * 0.5f, centerY},
                   theme::kSmallAvatarSize);
    }
    const bool hasText = m_draft[0] != 0;
    const float send = hasText ? c.dp(48) : 0;
    const float fieldX = origin.x + gutter * 2 + avatar;
    const float fieldHeight = c.dp(theme::kSearchFieldHeight);

    if (!m_session.signedIn()) {
        const ImVec2 fieldMin{fieldX, centerY - fieldHeight * 0.5f};
        const ImVec2 fieldMax{origin.x + width - gutter, centerY + fieldHeight * 0.5f};
        c.rect(fieldMin, fieldMax, theme::kSurface, theme::kPillRadius);
        c.text({fieldMin.x + gutter, centerY - c.lineHeight(theme::kBodySize) * 0.5f},
               theme::kBodySize, theme::kTextSecondary, hint);
        if (frame.touch.tapped(fieldMin, fieldMax)) {
            showToast(tr(Text::SignInToAct));
        }
        return false;
    }

    ImGui::SetCursorScreenPos({fieldX, centerY - fieldHeight * 0.5f});
    ImGui::SetNextItemWidth(origin.x + width - gutter - send - fieldX);
    ImGui::PushFont(nullptr, c.dp(theme::kBodySize));
    ImGui::PushStyleColor(ImGuiCol_FrameBg,        theme::kSurface);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, theme::kSurface);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive,  theme::kSurface);
    ImGui::PushStyleColor(ImGuiCol_Text,           theme::kTextPrimary);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled,   theme::kTextSecondary);
    const std::string hintText(hint);
    bool submitted = ImGui::InputTextWithHint("##comment", hintText.c_str(), m_draft.data(),
                                              m_draft.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::PopStyleColor(5);
    ImGui::PopFont();
    if (hasText && iconButton(frame, Icon::Send, {origin.x + width - gutter - send * 0.5f, centerY},
                              theme::kLink)) {
        submitted = true;
    }
    return submitted;
}

float App::drawComment(Frame& frame, const std::shared_ptr<CommentList>& list, std::size_t index,
                       ImVec2 origin, float width, bool allowReplies) {
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    const float gutter = c.dp(theme::kGutter);
    const float avatar = c.dp(theme::kSmallAvatarSize);
    const ImVec2 clipMin = c.list()->GetClipRectMin();
    const ImVec2 clipMax = c.list()->GetClipRectMax();
    Comment& comment = list->comments[index];

    float y = origin.y + gutter * 0.75f;
    drawAvatar(frame, comment.avatar, comment.author,
               {origin.x + gutter + avatar * 0.5f, y + avatar * 0.5f}, theme::kSmallAvatarSize);
    const float textX = origin.x + gutter * 2 + avatar;
    const float textWidth = origin.x + width - gutter - textX;
    if (!comment.pinnedBy.empty()) {
        const float pinLineH = c.lineHeight(theme::kCaptionSize);
        drawTinyPinIcon(c.list(), {textX + c.dp(5.5f), y + pinLineH * 0.5f}, c.dp(11.0f),
                        theme::kTextSecondary);
        c.line({textX + c.dp(15.0f), y}, std::max(0.0f, textWidth - c.dp(15.0f)),
               theme::kCaptionSize, theme::kTextSecondary, comment.pinnedBy);
        y += pinLineH + c.dp(2.0f);
    }
    c.line({textX, y}, textWidth, theme::kCaptionSize, theme::kTextSecondary,
           comment.author + std::string(kBullet) + comment.published);
    y += c.lineHeight(theme::kCaptionSize) + c.dp(2);

    const bool expanded = list->expanded[index];
    const int maxLines = expanded ? kExpandedCommentLines : kCollapsedCommentLines;
    const float bodyTop = y;
    const float lineH = c.lineHeight(theme::kBodySize);
    const std::int64_t videoDurSec = m_player.durationUs() / 1'000'000LL;

    // Draw comment text with word wrapping and clickable blue timestamp pills (e.g. "4:30").
    bool hitTimestamp = false;
    bool hitLineLimit = false;
    int lineIdx = 0;
    float curX = textX;
    float curY = y;
    const float maxRight = textX + textWidth;
    const float spaceW = c.measure(theme::kBodySize, " ").x;
    std::size_t pos = 0;
    while (pos < comment.text.size() && lineIdx < maxLines) {
        if (comment.text[pos] == '\n') {
            curX = textX;
            curY += lineH;
            ++lineIdx;
            ++pos;
            continue;
        }
        if (comment.text[pos] == ' ' || comment.text[pos] == '\t') {
            if (curX > textX) {
                curX += spaceW;
            }
            ++pos;
            continue;
        }
        std::size_t end = pos;
        while (end < comment.text.size() && comment.text[end] != ' ' &&
               comment.text[end] != '\t' && comment.text[end] != '\n') {
            ++end;
        }
        const std::string_view word(comment.text.data() + pos, end - pos);
        const auto tsOpt = parseTimestampSeconds(word);
        const bool isTimestamp =
            tsOpt.has_value() && (videoDurSec <= 0 || *tsOpt <= videoDurSec);
        const float padX = isTimestamp ? c.dp(4.0f) : 0.0f;
        const float wordW = c.measure(theme::kBodySize, word).x;
        const float drawW = wordW + padX * 2.0f;

        if (curX > textX && curX + drawW > maxRight) {
            if (lineIdx + 1 >= maxLines) {
                hitLineLimit = true;
                break;
            }
            curX = textX;
            curY += lineH;
            ++lineIdx;
        }

        if (isTimestamp) {
            // Trim punctuation outside the pill so "4:30," highlights cleanly as "[4:30],".
            std::size_t lead = 0;
            while (lead < word.size() && !std::isdigit(static_cast<unsigned char>(word[lead]))) {
                ++lead;
            }
            std::size_t trail = word.size();
            while (trail > lead && !std::isdigit(static_cast<unsigned char>(word[trail - 1]))) {
                --trail;
            }
            const std::string_view pre = word.substr(0, lead);
            const std::string_view core = word.substr(lead, trail - lead);
            const std::string_view post = word.substr(trail);
            if (!pre.empty()) {
                c.text({curX, curY}, theme::kBodySize, theme::kTextPrimary, pre);
                curX += c.measure(theme::kBodySize, pre).x;
            }
            const float coreW = c.measure(theme::kBodySize, core).x;
            const ImVec2 pillMin{curX, curY + c.dp(1.0f)};
            const ImVec2 pillMax{curX + coreW + padX * 2.0f, curY + lineH - c.dp(1.0f)};
            c.list()->AddRectFilled(pillMin, pillMax, IM_COL32(0x3e, 0xa6, 0xff, 0x38), c.dp(4.0f),
                                    ImDrawFlags_RoundCornersAll);
            c.text({curX + padX, curY}, theme::kBodySize, IM_COL32(0x63, 0xb8, 0xff, 0xff), core);
            if (tappedWithin(frame, {pillMin.x - c.dp(4.0f), pillMin.y - c.dp(3.0f)},
                             {pillMax.x + c.dp(4.0f), pillMax.y + c.dp(3.0f)}, clipMin, clipMax)) {
                hitTimestamp = true;
                const std::int64_t targetUs = *tsOpt * 1'000'000LL;
                later([this, targetUs] { m_player.seek(targetUs); });
            }
            curX += coreW + padX * 2.0f;
            if (!post.empty()) {
                c.text({curX, curY}, theme::kBodySize, theme::kTextPrimary, post);
                curX += c.measure(theme::kBodySize, post).x;
            }
        } else {
            c.text({curX, curY}, theme::kBodySize, theme::kTextPrimary, word);
            curX += wordW;
        }
        pos = end;
    }
    const float body = (pos > 0 ? (curY - y + lineH) : 0.0f);
    y += body;
    const bool truncated = !expanded && (hitLineLimit || pos < comment.text.size());
    if (truncated) {
        c.text({textX, y}, theme::kBodySize, theme::kTextSecondary, tr(Text::ReadMore));
        y += lineH;
    }
    if (!hitTimestamp && (truncated || expanded) &&
        tappedWithin(frame, {textX, bodyTop}, {origin.x + width, y}, clipMin, clipMax)) {
        list->expanded[index] = !expanded;
    }

    // Actions: like (with count), dislike, reply.
    const float actions = c.dp(kActionHeight);
    const float slot = c.dp(40);
    const float centerY = y + actions * 0.5f;
    const bool liked = comment.rating == Rating::Like;
    const bool disliked = comment.rating == Rating::Dislike;
    float x = textX - c.dp(8);
    const ImVec2 likeMin{x, y};
    c.icon(liked ? Icon::ThumbUpFilled : Icon::ThumbUp,
           {x + c.dp(kActionIcon) * 0.5f + c.dp(8), centerY}, kActionIcon, theme::kTextPrimary);
    x += c.dp(kActionIcon) + c.dp(14);
    c.text({x, centerY - c.lineHeight(theme::kCaptionSize) * 0.5f}, theme::kCaptionSize,
           theme::kTextSecondary, comment.likes);
    x += c.measure(theme::kCaptionSize, comment.likes).x + c.dp(8);
    if (tappedWithin(frame, likeMin, {x, y + actions}, clipMin, clipMax)) {
        later([this, list, index, rating = toggled(comment.rating, Rating::Like)] {
            rateComment(list, index, rating);
        });
    }
    const ImVec2 dislikeMin{x, y};
    c.icon(disliked ? Icon::ThumbDownFilled : Icon::ThumbDown, {x + slot * 0.5f, centerY},
           kActionIcon, theme::kTextPrimary);
    x += slot;
    if (tappedWithin(frame, dislikeMin, {x, y + actions}, clipMin, clipMax)) {
        later([this, list, index, rating = toggled(comment.rating, Rating::Dislike)] {
            rateComment(list, index, rating);
        });
    }
    const ImVec2 replyMin{x, y};
    c.icon(Icon::Comment, {x + slot * 0.5f, centerY}, kActionIcon, theme::kTextPrimary);
    x += slot;
    const bool canReply = !comment.id.starts_with(kLocalCommentPrefix);
    if (canReply && tappedWithin(frame, replyMin, {x, y + actions}, clipMin, clipMax)) {
        later([this, comment, allowReplies, post = list->postComments] {
            if (post) {
                showToast(tr(Text::PostActionUnavailable));
                return;
            }
            if (allowReplies) {
                openReplies(comment);
            }
            ImGui::SetKeyboardFocusHere(); // Applies to the reply field drawn next frame.
        });
    }
    static std::string s_heartTooltipId;
    static double s_heartTooltipUntil = 0.0;
    if (comment.creatorHeart) {
        const float heartAvatarSize = 18.0f;
        const ImVec2 heartCenter{x + c.dp(14.0f), centerY};
        if (!comment.creatorHeartAvatar.empty()) {
            drawAvatar(frame, comment.creatorHeartAvatar, "", heartCenter, heartAvatarSize);
        } else {
            c.list()->AddCircleFilled(heartCenter, c.dp(heartAvatarSize * 0.5f),
                                      IM_COL32(0x28, 0x2a, 0x2f, 0xff), 16);
        }
        drawTinyHeartBadge(c.list(),
                           {heartCenter.x + c.dp(heartAvatarSize * 0.34f),
                            heartCenter.y + c.dp(heartAvatarSize * 0.28f)},
                           c.dp(9.5f));
        const ImVec2 heartTapMin{x, y};
        const ImVec2 heartTapMax{x + c.dp(34.0f), y + actions};
        if (tappedWithin(frame, heartTapMin, heartTapMax, clipMin, clipMax)) {
            if (s_heartTooltipId == comment.id && frame.time < s_heartTooltipUntil) {
                s_heartTooltipId.clear();
            } else {
                s_heartTooltipId = comment.id;
                s_heartTooltipUntil = frame.time + 2.8;
            }
        }
        if (s_heartTooltipId == comment.id) {
            if (frame.time < s_heartTooltipUntil) {
                frame.animating = true;
                std::string tipText = comment.creatorHeartTooltip;
                if (tipText.empty()) {
                    const std::string creator =
                        m_watch.info && !m_watch.info->channel.handle.empty()
                            ? m_watch.info->channel.handle
                            : (m_watch.info && !m_watch.info->channel.name.empty()
                                   ? m_watch.info->channel.name
                                   : "Creator");
                    tipText = creator + " hearted this";
                }
                const float tipFont = theme::kBodySize;
                const float tipPadX = c.dp(12.0f);
                const float tipPadY = c.dp(8.0f);
                const float heartSpace = c.dp(16.0f);
                const float textW = c.measure(tipFont, tipText).x;
                const float textH = c.lineHeight(tipFont);
                const float bubbleW =
                    std::min(width - gutter * 2.0f, textW + tipPadX * 2.0f + heartSpace);
                const float bubbleH = textH + tipPadY * 2.0f;
                const float bubbleBottom = heartCenter.y - c.dp(15.0f);
                const float bubbleTop = bubbleBottom - bubbleH;
                const float minLeft = origin.x + gutter;
                const float maxRight = origin.x + width - gutter;
                const float bubbleLeft =
                    std::clamp(heartCenter.x - bubbleW * 0.65f, minLeft, maxRight - bubbleW);
                const float bubbleRight = bubbleLeft + bubbleW;
                ImDrawList* dl = c.list();
                dl->AddRectFilled({bubbleLeft, bubbleTop}, {bubbleRight, bubbleBottom},
                                  IM_COL32(0xf2, 0xf2, 0xf2, 0xff), c.dp(8.0f),
                                  ImDrawFlags_RoundCornersAll);
                const float triX = std::clamp(heartCenter.x, bubbleLeft + c.dp(12.0f),
                                              bubbleRight - c.dp(12.0f));
                dl->AddTriangleFilled({triX - c.dp(6.0f), bubbleBottom - 0.5f},
                                      {triX + c.dp(6.0f), bubbleBottom - 0.5f},
                                      {triX, bubbleBottom + c.dp(6.5f)},
                                      IM_COL32(0xf2, 0xf2, 0xf2, 0xff));
                c.line({bubbleLeft + tipPadX, bubbleTop + tipPadY},
                       std::max(0.0f, bubbleW - tipPadX * 2.0f - heartSpace), tipFont,
                       IM_COL32(0x12, 0x12, 0x12, 0xff), tipText);
                const ImVec2 hPos{bubbleRight - tipPadX - c.dp(5.0f),
                                  bubbleTop + bubbleH * 0.5f - c.dp(0.5f)};
                const float hr = c.dp(3.4f);
                const ImU32 red = IM_COL32(0xff, 0x00, 0x33, 0xff);
                dl->AddCircleFilled({hPos.x - hr * 0.8f, hPos.y - hr * 0.35f}, hr, red, 10);
                dl->AddCircleFilled({hPos.x + hr * 0.8f, hPos.y - hr * 0.35f}, hr, red, 10);
                dl->AddTriangleFilled({hPos.x - hr * 1.58f, hPos.y + hr * 0.05f},
                                      {hPos.x + hr * 1.58f, hPos.y + hr * 0.05f},
                                      {hPos.x, hPos.y + hr * 1.95f}, red);
            } else {
                s_heartTooltipId.clear();
            }
        }
    }
    y += actions;

    if (allowReplies && comment.replyCount > 0) {
        const float rowBottom = y + c.dp(kActionHeight);
        const float rowCenterY = y + c.dp(6) + c.lineHeight(theme::kBodySize) * 0.5f;

        // Curved gray thread connector line dropping from under the avatar to "N respuestas".
        const float lineX = origin.x + gutter + avatar * 0.5f;
        const float lineTop = origin.y + gutter * 0.75f + avatar + c.dp(4.0f);
        const float curveR = std::min(c.dp(12.0f), std::max(c.dp(4.0f), (rowCenterY - lineTop) * 0.45f));
        const float lineEndX = textX - c.dp(8.0f);
        if (rowCenterY > lineTop + c.dp(2.0f)) {
            ImDrawList* dl = c.list();
            dl->PathClear();
            dl->PathLineTo({lineX, lineTop});
            dl->PathLineTo({lineX, rowCenterY - curveR});
            dl->PathArcTo({lineX + curveR, rowCenterY - curveR}, curveR, 3.14159265f,
                          1.57079632f, 10);
            if (lineEndX > lineX + curveR) {
                dl->PathLineTo({lineEndX, rowCenterY});
            }
            dl->PathStroke(IM_COL32(0x4a, 0x4d, 0x54, 0xff), c.dp(1.4f), 0);
        }

        const std::string label = replyLabel(comment.replyCount);
        const float labelWidth = medium.measure(theme::kBodySize, label).x;
        medium.text({textX, y + c.dp(6)}, theme::kBodySize, theme::kTextPrimary, label);
        c.icon(Icon::ChevronDown,
               {textX + labelWidth + c.dp(10), rowCenterY},
               14, theme::kLink);
        if (tappedWithin(frame, {textX - c.dp(8), y}, {textX + labelWidth + c.dp(24), rowBottom},
                         clipMin, clipMax)) {
            later([this, comment] { openReplies(comment); });
        }
        y = rowBottom;
    }
    return y + gutter * 0.5f - origin.y;
}

void App::drawCommentList(Frame& frame, const std::shared_ptr<CommentList>& list, ImVec2 min,
                          ImVec2 max, bool allowReplies, const ListHeader& header) {
    const Canvas& c = frame.canvas;
    const float width = max.x - min.x;
    const float estimate = c.dp(kEstimatedComment);
    const bool more = list->loading || !list->continuation.empty();
    const float footer = more ? c.dp(56) : 0;

    float content = header.height + footer;
    for (const float height : list->heights) {
        content += height > 0 ? height : estimate;
    }
    list->scroller.update(frame.touch, min, max, content, frame.seconds, c.dp(1));
    frame.animating |= list->scroller.moving();
    const float offset = list->scroller.offset();

    c.list()->PushClipRect(min, max, true);
    float y = min.y - offset;
    if (header.draw && y + header.height > min.y) {
        header.draw(frame, {min.x, y}, width);
    }
    y += header.height;
    for (std::size_t i = 0; i < list->comments.size(); ++i) {
        float height = list->heights[i] > 0 ? list->heights[i] : estimate;
        if (y + height >= min.y && y < max.y) {
            height = drawComment(frame, list, i, {min.x, y}, width, allowReplies);
            list->heights[i] = height;
        }
        y += height;
    }
    if (list->comments.empty() && !list->loading) {
        const std::string_view message =
            !list->error.empty() ? friendlyError(list->error) : tr(Text::Nothing);
        c.paragraph({min.x + c.dp(theme::kGutter), y + c.dp(24)}, width - c.dp(theme::kGutter) * 2,
                    theme::kBodySize, theme::kTextSecondary, message, 3, TextAlign::Center);
    }
    if (more && y < max.y) {
        c.spinner({min.x + width * 0.5f, y + footer * 0.5f}, theme::kSpinnerSize,
                  theme::kTextSecondary, frame.time);
        frame.animating = true;
    }
    c.list()->PopClipRect();

    if (!list->loading && !list->continuation.empty() && offset + (max.y - min.y) * 2 >= content) {
        loadComments(list, list->continuation);
    }
}

void App::drawCommentsSheet(Frame& frame, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const float gutter = c.dp(theme::kGutter);
    const float width = max.x - min.x;
    const float row = c.dp(kRowHeight);
    const bool replies = m_watch.replies != nullptr;
    auto& info = *m_watch.info;

    // Header (drawn after the list, below, so it stays on top; laid out here).
    const float headerTop = min.y + c.dp(12);
    const float chipsTop = headerTop + row;
    const float inputTop = chipsTop + (replies ? 0 : c.dp(theme::kChipHeight) + gutter);
    const float listTop = inputTop + row + c.dp(4);

    if (!m_watch.comments) {
        m_watch.comments = std::make_shared<CommentList>();
        loadComments(m_watch.comments,
                     m_watch.newestFirst ? info.newestCommentsToken : info.commentsToken);
    }
    const auto& list = replies ? m_watch.replies : m_watch.comments;

    // Input first, so the list underneath never steals its taps.
    if (drawCommentInput(frame, {min.x, inputTop}, width,
                         tr(replies ? Text::AddReply : Text::AddComment))) {
        later([this] { submitComment(); });
    }
    c.list()->AddLine({min.x, listTop - c.dp(1)}, {max.x, listTop - c.dp(1)}, theme::kDivider);
    // Rows clamp their hit boxes to the list's clip rectangle, so the header keeps its taps.
    drawCommentList(frame, list, {min.x, listTop}, max, !replies);

    // Header row.
    const float centerY = headerTop + row * 0.5f;
    float titleX = min.x + gutter * 1.5f;
    if (replies) {
        if (iconButton(frame, Icon::Back, {min.x + row * 0.5f, centerY}, theme::kTextPrimary)) {
            later([this] {
                m_watch.replies.reset();
                m_watch.replyParent.reset();
            });
        }
        titleX = min.x + row + gutter;
    }
    const std::string_view title = tr(replies ? Text::Replies : Text::Comments);
    const Canvas heading = c.with(theme::kHeadingWeight);
    heading.text({titleX, centerY - c.lineHeight(theme::kSheetTitleSize) * 0.5f},
                 theme::kSheetTitleSize, theme::kTextPrimary, title);
    if (!replies) {
        c.text({titleX + heading.measure(theme::kSheetTitleSize, title).x + gutter,
                centerY - c.lineHeight(theme::kBodySize) * 0.5f},
               theme::kBodySize, theme::kTextSecondary, info.commentCount);
    }
    if (iconButton(frame, Icon::Close, {max.x - row * 0.5f, centerY}, theme::kTextPrimary)) {
        later([this] { closeSheet(); });
    }

    // Sort chips.
    if (!replies) {
        float x = min.x + gutter;
        for (const bool newest : {false, true}) {
            const std::string_view label = tr(newest ? Text::NewestComments : Text::TopComments);
            const bool selected = m_watch.newestFirst == newest;
            if (chipButton(frame, label, {x, chipsTop}, selected, x) && !selected) {
                later([this, newest] {
                    m_watch.newestFirst = newest;
                    m_watch.comments = std::make_shared<CommentList>();
                    loadComments(m_watch.comments, newest ? m_watch.info->newestCommentsToken
                                                          : m_watch.info->commentsToken);
                });
            }
        }
    }
}

// --- Description
// -----------------------------------------------------------------------------------

void App::drawDescriptionSheet(Frame& frame, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    const Canvas heading = c.with(theme::kHeadingWeight);
    const float gutter = c.dp(theme::kGutter);
    const float width = max.x - min.x;
    const float row = c.dp(kRowHeight);
    auto& info = *m_watch.info;

    const float headerTop = min.y + c.dp(10);
    const ImVec2 bodyMin{min.x, headerTop};
    if (m_sheet.closingAt >= 0) {
        m_watch.descSelecting = false;
        m_watch.descDragHandle = WatchState::DescDragHandle::None;
        m_watch.descLongPressHandled = false;
        m_watch.descMenuExpanded = false;
    }
    if (!frame.touch.down()) {
        m_watch.descDragHandle = WatchState::DescDragHandle::None;
        if (!m_watch.descSelecting) {
            m_watch.descLongPressHandled = false;
        }
    } else if (m_watch.descSelecting && m_watch.descDragHandle == WatchState::DescDragHandle::None) {
        const float hitR = c.dp(24);
        const ImVec2 sMin{m_watch.descStartHandleCenter.x - hitR,
                          m_watch.descStartHandleCenter.y - hitR};
        const ImVec2 sMax{m_watch.descStartHandleCenter.x + hitR,
                          m_watch.descStartHandleCenter.y + hitR};
        const ImVec2 eMin{m_watch.descEndHandleCenter.x - hitR,
                          m_watch.descEndHandleCenter.y - hitR};
        const ImVec2 eMax{m_watch.descEndHandleCenter.x + hitR,
                          m_watch.descEndHandleCenter.y + hitR};
        if (frame.touch.startedIn(sMin, sMax)) {
            m_watch.descDragHandle = WatchState::DescDragHandle::Start;
            m_watch.descMenuExpanded = false;
            m_platform.haptic(Haptic::Tick);
        } else if (frame.touch.startedIn(eMin, eMax)) {
            m_watch.descDragHandle = WatchState::DescDragHandle::End;
            m_watch.descMenuExpanded = false;
            m_platform.haptic(Haptic::Tick);
        }
    }
    auto& scroller = m_watch.descriptionScroller;
    if (m_watch.descDragHandle == WatchState::DescDragHandle::None) {
        scroller.update(frame.touch, bodyMin, max, m_watch.descriptionHeight, frame.seconds,
                        c.dp(1));
    }
    frame.animating |= scroller.moving();

    const auto stripSuffix = [](std::string_view text, std::initializer_list<std::string_view> suffixes) {
        for (const std::string_view suffix : suffixes) {
            if (text.ends_with(suffix)) {
                text.remove_suffix(suffix.size());
                break;
            }
        }
        while (!text.empty() && text.back() == ' ') {
            text.remove_suffix(1);
        }
        return std::string(text);
    };

    const std::string likeStat =
        m_watch.voteLikes ? formatCompactCount(*m_watch.voteLikes)
                          : stripSuffix(info.likes, {" \"Me gusta\"", " Me gusta", " likes", " like"});
    const std::string viewStat =
        stripSuffix(info.views, {" de visualizaciones", " visualizaciones", " views", " view"});
    std::string dateStat = info.date;
    std::string dateSub;
    std::string fullDate = info.date;
    if (m_watch.details && m_watch.details->publishDate.size() >= 10) {
        const std::string_view iso(m_watch.details->publishDate);
        if (iso[4] == '-' && iso[7] == '-') {
            static constexpr std::array<std::string_view, 12> kMonths{
                "ene", "feb", "mar", "abr", "may", "jun",
                "jul", "ago", "sep", "oct", "nov", "dic"};
            const int month = std::stoi(std::string(iso.substr(5, 2)));
            const int day = std::stoi(std::string(iso.substr(8, 2)));
            if (month >= 1 && month <= 12 && day >= 1 && day <= 31) {
                dateStat = std::string(iso.substr(0, 4));
                dateSub = std::to_string(day) + " " + std::string(kMonths[static_cast<std::size_t>(month - 1)]);
                fullDate = dateSub + " " + dateStat;
            }
        }
    } else if (std::string_view(dateStat).starts_with("hace ")) {
        dateStat.erase(0, 5);
        dateSub = "Atrás";
    }

    c.list()->PushClipRect(bodyMin, max, true);
    const float top = bodyMin.y + c.dp(8) - scroller.offset();
    float y = top;

    // Video title directly at the top (leaving room on the right for the close button).
    const float titleWidth = std::max(1.0f, width - gutter * 2 - row);
    y += heading.paragraph({min.x + gutter, y}, titleWidth, theme::kWatchTitleSize,
                           theme::kTextPrimary, info.title, 4);
    y += c.dp(10);

    // Compact channel attribution line below the title.
    if (!info.channel.name.empty()) {
        constexpr float kMiniAvatar = 22.0f;
        const float avPx = c.dp(kMiniAvatar);
        const float lineH = std::max(avPx, c.lineHeight(theme::kBodySize));
        const ImVec2 rowMin{min.x + gutter, y};
        const ImVec2 rowMax{max.x - gutter, y + lineH};
        drawAvatar(frame, info.channel.avatar, info.channel.name,
                   {rowMin.x + avPx * 0.5f, y + lineH * 0.5f}, kMiniAvatar);
        medium.line({rowMin.x + avPx + c.dp(8), y + (lineH - c.lineHeight(theme::kBodySize)) * 0.5f},
                    rowMax.x - (rowMin.x + avPx + c.dp(8)), theme::kBodySize, theme::kTextPrimary,
                    info.channel.name);
        if (!info.channel.id.empty() &&
            tappedWithin(frame, rowMin, rowMax, bodyMin, max)) {
            later([this, id = info.channel.id, name = info.channel.name] {
                openChannel(id, name);
            });
        }
        y += lineH + c.dp(14);
    } else {
        y += c.dp(4);
    }

    // 3 single-line stat columns: Likes, Views, Time/Date.
    const std::array<std::pair<std::string_view, std::string_view>, 3> facts{{
        {likeStat, tr(Text::Likes)},
        {viewStat, "Vistas"},
        {dateStat, dateSub},
    }};
    const float column = (width - gutter * 2) / static_cast<float>(facts.size());
    const float statH = medium.lineHeight(theme::kTitleSize);
    const float subH = c.lineHeight(theme::kCaptionSize);
    for (std::size_t i = 0; i < facts.size(); ++i) {
        const float x = min.x + gutter + column * static_cast<float>(i);
        medium.line({x, y}, column - c.dp(6), theme::kTitleSize, theme::kTextPrimary,
                    facts[i].first, TextAlign::Center);
        if (!facts[i].second.empty()) {
            c.line({x, y + statH + c.dp(2)}, column - c.dp(6), theme::kCaptionSize,
                   theme::kTextSecondary, facts[i].second, TextAlign::Center);
        }
    }
    y += statH + subH + c.dp(16);

    // Description inside a rounded surface card with inline text selection.
    const std::string& description =
        !info.description.empty() ? info.description
                                  : (m_watch.details ? m_watch.details->description : info.title);
    const float cardPad = c.dp(14);
    const float textW = std::max(1.0f, width - gutter * 2 - cardPad * 2);
    const int lines =
        std::max(1, c.lineCount(textW, theme::kBodySize, description, kDescriptionLines));
    const float lineAdv = c.lineHeight(theme::kBodySize);
    const float cardH = static_cast<float>(lines) * lineAdv + cardPad * 2;
    const ImVec2 cardMin{min.x + gutter, y};
    const ImVec2 cardMax{max.x - gutter, y + cardH};
    c.rect(cardMin, cardMax, theme::kSurface, theme::kCardRadius);
    if (!m_watch.descSelecting) {
        drawPressed(frame, cardMin, cardMax, theme::kCardRadius);
    }

    struct DescLine {
        std::size_t start = 0;
        std::size_t end = 0;
        float lineY = 0;
    };
    const ImVec2 textOrigin{cardMin.x + cardPad, cardMin.y + cardPad};
    ImFont* bodyFont = m_fonts.get(Weight::Regular);
    const float bodyPx = c.dp(theme::kBodySize);
    std::vector<DescLine> wrappedLines;
    if (!description.empty() && bodyFont != nullptr) {
        text::wrapLines(bodyFont, bodyPx, description, textW, kDescriptionLines,
                        [&](std::string_view wrapped, bool) {
                            const std::size_t off =
                                static_cast<std::size_t>(wrapped.data() - description.data());
                            const float ly =
                                textOrigin.y + static_cast<float>(wrappedLines.size()) * lineAdv;
                            wrappedLines.push_back({off, off + wrapped.size(), ly});
                        });
    }

    const auto nextUtf8 = [&](std::size_t pos) {
        if (pos >= description.size()) {
            return description.size();
        }
        ++pos;
        while (pos < description.size() &&
               (static_cast<unsigned char>(description[pos]) & 0xC0) == 0x80) {
            ++pos;
        }
        return pos;
    };

    const auto prevUtf8 = [&](std::size_t pos) {
        if (pos == 0) {
            return std::size_t{0};
        }
        --pos;
        while (pos > 0 && (static_cast<unsigned char>(description[pos]) & 0xC0) == 0x80) {
            --pos;
        }
        return pos;
    };

    const auto pointToOffset = [&](ImVec2 pt) -> std::size_t {
        if (wrappedLines.empty() || bodyFont == nullptr) {
            return 0;
        }
        std::size_t lineIdx = 0;
        if (pt.y >= wrappedLines.back().lineY + lineAdv) {
            lineIdx = wrappedLines.size() - 1;
        } else {
            for (std::size_t li = 0; li < wrappedLines.size(); ++li) {
                if (pt.y < wrappedLines[li].lineY + lineAdv) {
                    lineIdx = li;
                    break;
                }
            }
        }
        const DescLine& dl = wrappedLines[lineIdx];
        std::size_t bestOff = dl.start;
        float bestDist = std::abs(pt.x - textOrigin.x);
        std::size_t cur = dl.start;
        while (cur < dl.end) {
            const std::size_t nxt = std::min(dl.end, nextUtf8(cur));
            const float w = bodyFont->CalcTextSizeA(bodyPx, FLT_MAX, 0,
                                                    description.data() + dl.start,
                                                    description.data() + nxt)
                                .x;
            const float dist = std::abs(pt.x - (textOrigin.x + w));
            if (dist < bestDist) {
                bestDist = dist;
                bestOff = nxt;
            }
            cur = nxt;
        }
        return bestOff;
    };

    const auto isWordBreak = [](char ch) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u <= ' ') {
            return true;
        }
        return ch == '.' || ch == ',' || ch == ';' || ch == ':' || ch == '!' || ch == '?' ||
               ch == '(' || ch == ')' || ch == '[' || ch == ']' || ch == '"' || ch == 0x27;
    };

    const auto selectWordAt = [&](std::size_t hit) {
        if (description.empty()) {
            return;
        }
        std::size_t anchor = std::min(hit, description.size() - 1);
        if (isWordBreak(description[anchor]) && anchor > 0 &&
            !isWordBreak(description[prevUtf8(anchor)])) {
            anchor = prevUtf8(anchor);
        }
        if (isWordBreak(description[anchor])) {
            m_watch.descSelStart = anchor;
            m_watch.descSelEnd = nextUtf8(anchor);
            return;
        }
        std::size_t ws = anchor;
        while (ws > 0) {
            const std::size_t pv = prevUtf8(ws);
            if (isWordBreak(description[pv])) {
                break;
            }
            ws = pv;
        }
        std::size_t we = nextUtf8(anchor);
        while (we < description.size() && !isWordBreak(description[we])) {
            we = nextUtf8(we);
        }
        m_watch.descSelStart = ws;
        m_watch.descSelEnd = we;
    };

    const auto offsetToVisual = [&](std::size_t offset, bool isEnd) -> ImVec2 {
        if (wrappedLines.empty() || bodyFont == nullptr) {
            return textOrigin;
        }
        const DescLine* chosen = &wrappedLines.back();
        for (std::size_t li = 0; li < wrappedLines.size(); ++li) {
            const DescLine& dl = wrappedLines[li];
            if (isEnd ? (offset <= dl.end) : (offset < dl.end || li + 1 == wrappedLines.size())) {
                chosen = &dl;
                break;
            }
        }
        const std::size_t clamped = std::clamp(offset, chosen->start, chosen->end);
        const float w = clamped > chosen->start
                            ? bodyFont->CalcTextSizeA(bodyPx, FLT_MAX, 0,
                                                      description.data() + chosen->start,
                                                      description.data() + clamped)
                                  .x
                            : 0.0f;
        return {textOrigin.x + w, chosen->lineY};
    };

    const bool pressingCard = frame.touch.pressed(cardMin, cardMax) && cardMin.y < max.y &&
                              cardMax.y > bodyMin.y &&
                              m_watch.descDragHandle == WatchState::DescDragHandle::None;
    if (pressingCard && !m_watch.descLongPressHandled && frame.touch.pressDuration() >= 0.38f &&
        !wrappedLines.empty()) {
        m_watch.descLongPressHandled = true;
        m_watch.descSelecting = true;
        m_watch.descMenuExpanded = false;
        selectWordAt(pointToOffset(frame.touch.position()));
        m_platform.haptic(Haptic::LongPress);
    }

    if (m_watch.descSelecting && m_watch.descDragHandle != WatchState::DescDragHandle::None &&
        frame.touch.down() && !wrappedLines.empty()) {
        ImVec2 dragPt = frame.touch.position();
        dragPt.y -= c.dp(18);
        const std::size_t hit = pointToOffset(dragPt);
        if (m_watch.descDragHandle == WatchState::DescDragHandle::Start) {
            if (hit < m_watch.descSelEnd) {
                m_watch.descSelStart = hit;
            } else if (hit > m_watch.descSelEnd) {
                m_watch.descSelStart = m_watch.descSelEnd;
                m_watch.descSelEnd = hit;
                m_watch.descDragHandle = WatchState::DescDragHandle::End;
            }
        } else {
            if (hit > m_watch.descSelStart) {
                m_watch.descSelEnd = hit;
            } else if (hit < m_watch.descSelStart) {
                m_watch.descSelEnd = m_watch.descSelStart;
                m_watch.descSelStart = hit;
                m_watch.descDragHandle = WatchState::DescDragHandle::Start;
            }
        }
        frame.animating = true;
    }

    if (m_watch.descSelecting) {
        m_watch.descSelStart = std::min(m_watch.descSelStart, description.size());
        m_watch.descSelEnd = std::min(m_watch.descSelEnd, description.size());
        if (m_watch.descSelEnd <= m_watch.descSelStart) {
            m_watch.descSelecting = false;
        }
    }

    if (m_watch.descSelecting && bodyFont != nullptr) {
        constexpr ImU32 kSelHighlight = IM_COL32(0x8A, 0xB4, 0xF8, 0x60);
        for (const DescLine& dl : wrappedLines) {
            if (dl.end <= m_watch.descSelStart || dl.start >= m_watch.descSelEnd) {
                continue;
            }
            const std::size_t hlStart = std::max(dl.start, m_watch.descSelStart);
            const std::size_t hlEnd = std::min(dl.end, m_watch.descSelEnd);
            const float x0 = textOrigin.x +
                             (hlStart > dl.start
                                  ? bodyFont->CalcTextSizeA(bodyPx, FLT_MAX, 0,
                                                            description.data() + dl.start,
                                                            description.data() + hlStart)
                                        .x
                                  : 0.0f);
            const float x1 = textOrigin.x +
                             bodyFont->CalcTextSizeA(bodyPx, FLT_MAX, 0,
                                                     description.data() + dl.start,
                                                     description.data() + hlEnd)
                                 .x;
            c.list()->AddRectFilled({x0, dl.lineY}, {std::max(x0 + c.dp(4), x1), dl.lineY + lineAdv},
                                    kSelHighlight, c.dp(2));
        }
    }

    c.paragraph(textOrigin, textW, theme::kBodySize, theme::kTextPrimary, description,
                kDescriptionLines);
    y = cardMax.y + c.dp(18);

    // Channel card + outlined Videos / Información pills.
    drawChannelRow(frame, info.channel, {min.x, y}, width);
    y += c.dp(kChannelRowHeight) + c.dp(8);

    if (!info.channel.id.empty()) {
        const float pillH = c.dp(40);
        const float pillPad = c.dp(24);
        const float iconGap = c.dp(8);
        const float iconSize = 18.0f;
        float px = min.x + gutter;
        const auto outlinePill = [&](Icon icon, std::string_view label) {
            const float labelW = medium.measure(theme::kBodySize, label).x;
            const float pillW = pillPad * 2 + c.dp(iconSize) + iconGap + labelW;
            const ImVec2 pMin{px, y};
            const ImVec2 pMax{px + pillW, y + pillH};
            c.list()->AddRect(pMin, pMax, theme::kDivider, pillH * 0.5f, c.dp(1.2f));
            drawPressed(frame, pMin, pMax, pillH * 0.5f);
            c.icon(icon, {pMin.x + pillPad + c.dp(iconSize) * 0.5f, y + pillH * 0.5f},
                   iconSize, theme::kTextPrimary);
            medium.text({pMin.x + pillPad + c.dp(iconSize) + iconGap,
                         y + (pillH - medium.lineHeight(theme::kBodySize)) * 0.5f},
                        theme::kBodySize, theme::kTextPrimary, label);
            px += pillW + c.dp(10);
            return tappedWithin(frame, pMin, pMax, bodyMin, max);
        };
        if (outlinePill(Icon::Play, "Videos")) {
            later([this, id = info.channel.id, name = info.channel.name] {
                openChannel(id, name);
            });
        }
        if (outlinePill(Icon::Link, "Información")) {
            later([this, id = info.channel.id, name = info.channel.name] {
                openChannel(id, name);
            });
        }
        y += pillH + c.dp(20);
    } else {
        y += c.dp(10);
    }

    // Video details section (no divider above, larger heading like YouTube).
    y += c.dp(10);
    heading.text({min.x + gutter, y}, theme::kSheetTitleSize, theme::kTextPrimary,
                 "Detalles del video");
    y += heading.lineHeight(theme::kSheetTitleSize) + c.dp(12);

    const auto detailRow = [&](Icon icon, std::string_view label, std::string_view value) {
        if (value.empty()) {
            return;
        }
        const float rowH = c.dp(40);
        const float cy = y + rowH * 0.5f;
        c.icon(icon, {min.x + gutter + c.dp(10), cy}, 18.0f, theme::kTextSecondary);
        const float labelX = min.x + gutter + c.dp(36);
        c.text({labelX, cy - c.lineHeight(theme::kBodySize) * 0.5f}, theme::kBodySize,
               theme::kTextSecondary, label);
        const float valueW = medium.measure(theme::kBodySize, value).x;
        medium.line({max.x - gutter - valueW, cy - medium.lineHeight(theme::kBodySize) * 0.5f},
                    std::max(1.0f, max.x - gutter - labelX), theme::kBodySize,
                    theme::kTextPrimary, value);
        y += rowH;
    };
    detailRow(Icon::History, "Fecha", fullDate);
    detailRow(Icon::Play, "Vistas", viewStat);
    detailRow(Icon::ThumbUp, tr(Text::Likes), likeStat);

    y += gutter * 2;
    c.list()->PopClipRect();
    m_watch.descriptionHeight = y - top + gutter;

    if (m_watch.descSelecting && !wrappedLines.empty() && bodyFont != nullptr) {
        constexpr ImU32 kHandleBlue = IM_COL32(0x8A, 0xB4, 0xF8, 0xFF);
        constexpr ImU32 kMenuBg = IM_COL32(0x28, 0x29, 0x2E, 0xFA);
        constexpr ImU32 kMenuBorder = IM_COL32(0x48, 0x49, 0x4F, 0xFF);
        const ImVec2 startTop = offsetToVisual(m_watch.descSelStart, false);
        const ImVec2 endTop = offsetToVisual(m_watch.descSelEnd, true);
        const float r = c.dp(10.5f);

        const auto drawTeardrop = [&](ImVec2 anchor, bool isLeft) {
            const float dir = isLeft ? -1.0f : 1.0f;
            const ImVec2 center{anchor.x + dir * r, anchor.y + r};
            if (anchor.y >= bodyMin.y && anchor.y <= max.y + r * 2) {
                c.list()->AddCircleFilled(center, r, kHandleBlue);
                c.list()->AddTriangleFilled(anchor, {anchor.x + dir * r, anchor.y},
                                            {anchor.x, anchor.y + r}, kHandleBlue);
            }
            return center;
        };
        m_watch.descStartHandleCenter =
            drawTeardrop({startTop.x, startTop.y + lineAdv}, true);
        m_watch.descEndHandleCenter =
            drawTeardrop({endTop.x, endTop.y + lineAdv}, false);

        const std::string_view selected =
            std::string_view(description)
                .substr(m_watch.descSelStart, m_watch.descSelEnd - m_watch.descSelStart);

        const auto urlEncode = [](std::string_view raw) {
            static constexpr char kHex[] = "0123456789ABCDEF";
            std::string out;
            out.reserve(raw.size() * 2);
            for (const unsigned char ch : raw) {
                if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
                    out.push_back(static_cast<char>(ch));
                } else if (ch == ' ') {
                    out.push_back('+');
                } else {
                    out.push_back('%');
                    out.push_back(kHex[ch >> 4]);
                    out.push_back(kHex[ch & 0x0F]);
                }
            }
            return out;
        };

        if (m_watch.descDragHandle != WatchState::DescDragHandle::None && frame.touch.down()) {
            // Magnifying loupe above the dragged handle.
            const std::size_t focusOff =
                m_watch.descDragHandle == WatchState::DescDragHandle::Start ? m_watch.descSelStart
                                                                            : m_watch.descSelEnd;
            const DescLine* focusLine = &wrappedLines.back();
            const bool isEndFocus = m_watch.descDragHandle == WatchState::DescDragHandle::End;
            for (std::size_t li = 0; li < wrappedLines.size(); ++li) {
                const DescLine& dl = wrappedLines[li];
                if (isEndFocus ? (focusOff <= dl.end)
                               : (focusOff < dl.end || li + 1 == wrappedLines.size())) {
                    focusLine = &dl;
                    break;
                }
            }
            const float loupeW = c.dp(170);
            const float loupeH = c.dp(46);
            const float loupeX = std::clamp(
                frame.touch.position().x - loupeW * 0.5f, min.x + gutter,
                std::max(min.x + gutter, max.x - gutter - loupeW));
            const float loupeY = std::max(min.y + c.dp(4), frame.touch.position().y - c.dp(68));
            const ImVec2 lMin{loupeX, loupeY};
            const ImVec2 lMax{loupeX + loupeW, loupeY + loupeH};
            c.list()->AddRectFilled(lMin, lMax, IM_COL32(0x22, 0x23, 0x28, 0xFC), loupeH * 0.5f);
            c.list()->AddRect(lMin, lMax, IM_COL32(0x52, 0x54, 0x5E, 0xFF), loupeH * 0.5f,
                              c.dp(1.2f));
            c.list()->PushClipRect({lMin.x + c.dp(10), lMin.y}, {lMax.x - c.dp(10), lMax.y}, true);
            const float zoomSp = theme::kBodySize * 1.25f;
            const float zoomPx = c.dp(zoomSp);
            const std::size_t clampedFocus =
                std::clamp(focusOff, focusLine->start, focusLine->end);
            const float focusW =
                clampedFocus > focusLine->start
                    ? bodyFont->CalcTextSizeA(zoomPx, FLT_MAX, 0,
                                              description.data() + focusLine->start,
                                              description.data() + clampedFocus)
                          .x
                    : 0.0f;
            const float drawX = (lMin.x + lMax.x) * 0.5f - focusW;
            const float drawY = lMin.y + (loupeH - c.lineHeight(zoomSp)) * 0.5f;
            if (focusLine->end > m_watch.descSelStart && focusLine->start < m_watch.descSelEnd) {
                const std::size_t hs = std::max(focusLine->start, m_watch.descSelStart);
                const std::size_t he = std::min(focusLine->end, m_watch.descSelEnd);
                const float hx0 =
                    drawX + (hs > focusLine->start
                                 ? bodyFont->CalcTextSizeA(zoomPx, FLT_MAX, 0,
                                                           description.data() + focusLine->start,
                                                           description.data() + hs)
                                       .x
                                 : 0.0f);
                const float hx1 =
                    drawX + bodyFont->CalcTextSizeA(zoomPx, FLT_MAX, 0,
                                                    description.data() + focusLine->start,
                                                    description.data() + he)
                                .x;
                c.list()->AddRectFilled({hx0, drawY}, {hx1, drawY + c.lineHeight(zoomSp)},
                                        IM_COL32(0x8A, 0xB4, 0xF8, 0x60), c.dp(2));
            }
            c.text({drawX, drawY}, zoomSp, theme::kTextPrimary,
                   std::string_view(description)
                       .substr(focusLine->start, focusLine->end - focusLine->start));
            const float caretX = (lMin.x + lMax.x) * 0.5f;
            c.list()->AddRectFilled({caretX - c.dp(1), drawY},
                                    {caretX + c.dp(1), drawY + c.lineHeight(zoomSp)}, kHandleBlue);
            c.list()->PopClipRect();
        } else if (!m_watch.descMenuExpanded) {
            const float pillH = c.dp(42);
            const float btnPad = c.dp(16);
            const std::string_view copyLabel = "Copiar";
            const std::string_view allLabel = "Seleccionar todo";
            const float copyW = medium.measure(theme::kBodySize, copyLabel).x + btnPad * 2;
            const float allW = medium.measure(theme::kBodySize, allLabel).x + btnPad * 2;
            const float moreW = c.dp(42);
            const float pillW = copyW + allW + moreW + c.dp(2);
            float pillX = (startTop.x + endTop.x) * 0.5f - pillW * 0.5f;
            pillX =
                std::clamp(pillX, min.x + gutter, std::max(min.x + gutter, max.x - gutter - pillW));
            float pillY = startTop.y - pillH - c.dp(10);
            if (pillY < bodyMin.y + c.dp(4)) {
                pillY = std::min(max.y - pillH - c.dp(8), endTop.y + lineAdv + r * 2 + c.dp(10));
            }
            const ImVec2 pillMin{pillX, pillY};
            const ImVec2 pillMax{pillX + pillW, pillY + pillH};
            c.list()->AddRectFilled(pillMin, pillMax, kMenuBg, pillH * 0.5f);
            c.list()->AddRect(pillMin, pillMax, kMenuBorder, pillH * 0.5f, c.dp(1));

            const ImVec2 copyMin = pillMin;
            const ImVec2 copyMax{pillMin.x + copyW, pillMax.y};
            drawPressed(frame, copyMin, copyMax, pillH * 0.5f);
            medium.text({copyMin.x + btnPad,
                         pillMin.y + (pillH - medium.lineHeight(theme::kBodySize)) * 0.5f},
                        theme::kBodySize, theme::kTextPrimary, copyLabel);

            c.list()->AddRectFilled({copyMax.x, pillMin.y + c.dp(9)},
                                    {copyMax.x + c.dp(1), pillMax.y - c.dp(9)}, kMenuBorder);

            const ImVec2 allMin{copyMax.x + c.dp(1), pillMin.y};
            const ImVec2 allMax{allMin.x + allW, pillMax.y};
            drawPressed(frame, allMin, allMax, pillH * 0.5f);
            medium.text({allMin.x + btnPad,
                         pillMin.y + (pillH - medium.lineHeight(theme::kBodySize)) * 0.5f},
                        theme::kBodySize, theme::kTextPrimary, allLabel);

            c.list()->AddRectFilled({allMax.x, pillMin.y + c.dp(9)},
                                    {allMax.x + c.dp(1), pillMax.y - c.dp(9)}, kMenuBorder);

            const ImVec2 moreMin{allMax.x + c.dp(1), pillMin.y};
            const ImVec2 moreMax = pillMax;
            drawPressed(frame, moreMin, moreMax, pillH * 0.5f);
            c.icon(Icon::MoreVertical, {(moreMin.x + moreMax.x) * 0.5f, pillMin.y + pillH * 0.5f},
                   18.0f, theme::kTextPrimary);

            if (frame.touch.tapped(copyMin, copyMax)) {
                m_platform.copyToClipboard(selected);
                m_platform.haptic(Haptic::Click);
                showToast("Copiado");
                m_watch.descSelecting = false;
            } else if (frame.touch.tapped(allMin, allMax)) {
                m_watch.descSelStart = 0;
                m_watch.descSelEnd = description.size();
                m_platform.haptic(Haptic::Tick);
            } else if (frame.touch.tapped(moreMin, moreMax)) {
                m_watch.descMenuExpanded = true;
                m_platform.haptic(Haptic::Click);
            } else if (m_watch.descLongPressHandled && !frame.touch.down()) {
                (void)frame.touch.tapped(bodyMin, max);
                m_watch.descLongPressHandled = false;
            } else if (!m_watch.descLongPressHandled && frame.touch.tapped(bodyMin, max)) {
                m_watch.descSelecting = false;
            }
        } else {
            const float itemH = c.dp(44);
            const float menuW = c.dp(186);
            const float menuH = itemH * 4;
            float menuX = std::clamp(endTop.x - menuW * 0.5f, min.x + gutter,
                                     std::max(min.x + gutter, max.x - gutter - menuW));
            float menuY = startTop.y - menuH - c.dp(8);
            if (menuY < bodyMin.y + c.dp(4)) {
                menuY = std::min(max.y - menuH - c.dp(8), endTop.y + lineAdv + r * 2 + c.dp(8));
            }
            const ImVec2 mMin{menuX, menuY};
            const ImVec2 mMax{menuX + menuW, menuY + menuH};
            c.list()->AddRectFilled(mMin, mMax, kMenuBg, c.dp(16));
            c.list()->AddRect(mMin, mMax, kMenuBorder, c.dp(16), c.dp(1));

            const auto menuRow = [&](int idx, std::string_view label) {
                const ImVec2 rMin{mMin.x, mMin.y + static_cast<float>(idx) * itemH};
                const ImVec2 rMax{mMax.x, rMin.y + itemH};
                drawPressed(frame, rMin, rMax, c.dp(12));
                if (!label.empty()) {
                    medium.text({rMin.x + c.dp(18),
                                 rMin.y + (itemH - medium.lineHeight(theme::kBodySize)) * 0.5f},
                                theme::kBodySize, theme::kTextPrimary, label);
                } else {
                    c.icon(Icon::Back, {rMin.x + c.dp(28), rMin.y + itemH * 0.5f}, 18.0f,
                           theme::kTextPrimary);
                }
                return frame.touch.tapped(rMin, rMax);
            };
            if (menuRow(0, "Copiar")) {
                m_platform.copyToClipboard(selected);
                m_platform.haptic(Haptic::Click);
                showToast("Copiado");
                m_watch.descSelecting = false;
                m_watch.descMenuExpanded = false;
            } else if (menuRow(1, "Compartir")) {
                m_platform.share(info.title, selected);
                m_platform.haptic(Haptic::Click);
                m_watch.descSelecting = false;
                m_watch.descMenuExpanded = false;
            } else if (menuRow(2, "Búsqueda web")) {
                m_platform.openUrl("https://www.google.com/search?q=" + urlEncode(selected));
                m_platform.haptic(Haptic::Click);
                m_watch.descSelecting = false;
                m_watch.descMenuExpanded = false;
            } else if (menuRow(3, "")) {
                m_watch.descMenuExpanded = false;
                m_platform.haptic(Haptic::Click);
            } else if (frame.touch.tapped(bodyMin, max)) {
                m_watch.descSelecting = false;
                m_watch.descMenuExpanded = false;
            }
        }
    }

    const float closeCenterY = headerTop + row * 0.45f;
    if (iconButton(frame, Icon::Close, {max.x - row * 0.5f, closeCenterY}, theme::kTextPrimary)) {
        later([this] { closeSheet(); });
    }
}

// --- Mix / Playlist queue bar & sheet -------------------------------------------------------------

void App::drawQueueBar(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr ImU32 kBarBg = IM_COL32(0x16, 0x16, 0x1a, 0xe8);
    constexpr float kBarRadius = 14.0f;
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    c.list()->AddRectFilled(min, max, kBarBg, c.dp(kBarRadius));
    c.list()->AddRect(min, max, IM_COL32(0xff, 0xff, 0xff, 0x1a), c.dp(kBarRadius), c.dp(1));
    drawPressed(frame, min, max, kBarRadius);

    const float centerY = (min.y + max.y) * 0.5f;
    c.icon(Icon::Mix, {min.x + c.dp(24), centerY}, 20, theme::kTextPrimary);
    c.icon(Icon::ChevronUp, {max.x - c.dp(24), centerY}, 18, theme::kTextPrimary);

    std::string nextTitle;
    if (const auto next = nextVideo()) {
        nextTitle = next->first.title;
    } else if (m_watch.source.feed && !m_watch.source.feed->page.items.empty()) {
        nextTitle = m_watch.source.feed->page.items.front().title;
    } else {
        nextTitle = m_watch.item.title;
    }
    const std::string queueTitle =
        m_watch.source.title.empty() ? std::string(tr(Text::MixDefaultTitle)) : m_watch.source.title;

    const float textX = min.x + c.dp(50);
    const float textWidth = std::max(1.0f, max.x - c.dp(46) - textX);
    const float line1H = medium.lineHeight(theme::kBodySize);
    const float line2H = c.lineHeight(theme::kCaptionSize);
    const float totalTextH = line1H + c.dp(2) + line2H;
    const float textTop = centerY - totalTextH * 0.5f;

    medium.line({textX, textTop}, textWidth, theme::kBodySize, theme::kTextPrimary,
                std::string(tr(Text::UpNextPrefix)) + nextTitle);
    c.line({textX, textTop + line1H + c.dp(2)}, textWidth, theme::kCaptionSize,
           theme::kTextSecondary, queueTitle);

    if (frame.touch.tapped(min, max)) {
        later([this] { openSheet(Sheet::Queue); });
    }
}

void App::drawQueueSheet(Frame& frame, ImVec2 min, ImVec2 max) {
    constexpr ImU32 kQueueHighlight = IM_COL32(0x11, 0x16, 0x2c, 0xff);
    if (!m_watch.source.feed) {
        return;
    }
    const Canvas& c = frame.canvas;
    const Canvas heading = c.with(theme::kHeadingWeight);
    const Canvas medium = c.with(Weight::Medium);
    const float gutter = c.dp(theme::kGutter);
    const float width = max.x - min.x;
    const float row = c.dp(kRowHeight);
    const auto& feed = m_watch.source.feed;
    auto& items = feed->page.items;

    std::size_t activeIndex = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (items[i].id == m_watch.item.id) {
            activeIndex = i;
            break;
        }
    }

    const float headerTop = min.y + c.dp(14);
    const float controlsTop = headerTop + c.dp(48);
    const float listTop = controlsTop + c.dp(42);

    // Header: Mix icon + title + subtitle + X close button.
    const float titleLineH = heading.lineHeight(theme::kSheetTitleSize);
    c.icon(Icon::Mix, {min.x + c.dp(24), headerTop + titleLineH * 0.5f}, 20, theme::kTextPrimary);
    const std::string queueTitle =
        m_watch.source.title.empty() ? std::string(tr(Text::MixDefaultTitle)) : m_watch.source.title;
    heading.line({min.x + c.dp(44), headerTop}, std::max(1.0f, width - c.dp(92)),
                 theme::kSheetTitleSize, theme::kTextPrimary, queueTitle);
    const std::string subtitle =
        m_watch.source.isMix
            ? std::string(tr(Text::MixSubtitle))
            : std::format("{}/{}", activeIndex + 1, std::max<std::size_t>(1, items.size()));
    c.line({min.x + c.dp(18), headerTop + titleLineH + c.dp(3)}, std::max(1.0f, width - c.dp(66)),
           theme::kCaptionSize, theme::kTextSecondary, subtitle);
    if (iconButton(frame, Icon::Close, {max.x - row * 0.5f, headerTop + c.dp(16)},
                   theme::kTextPrimary)) {
        later([this] { closeSheet(); });
    }

    // Controls row: repeat toggle (Off -> All -> One) + more menu.
    const float controlsCenterY = controlsTop + c.dp(20);
    const ImVec2 loopCenter{min.x + c.dp(26), controlsCenterY};
    const bool repeatActive = m_watch.queueRepeat != WatchState::QueueRepeat::Off;
    const Icon repeatIcon =
        m_watch.queueRepeat == WatchState::QueueRepeat::One ? Icon::RepeatOne : Icon::Repeat;
    c.icon(repeatIcon, loopCenter, 26, repeatActive ? theme::kTextPrimary : theme::kTextSecondary);
    if (frame.touch.tapped({min.x + c.dp(4), controlsTop},
                           {min.x + c.dp(50), controlsTop + c.dp(40)})) {
        m_watch.queueRepeat = m_watch.queueRepeat == WatchState::QueueRepeat::One
                                  ? WatchState::QueueRepeat::Off
                                  : WatchState::QueueRepeat::One;
    }
    const float headerMenuX = max.x - c.dp(20);
    c.icon(Icon::MoreVertical, {headerMenuX, controlsCenterY}, 18, theme::kTextPrimary);
    if (frame.touch.tapped({headerMenuX - c.dp(20), controlsTop},
                           {max.x, controlsTop + c.dp(40)})) {
        later([this, item = m_watch.item] { openItemActions(item); });
    }

    // Scrollable queue track list.
    const ImVec2 listMin{min.x, listTop};
    const bool canRate = m_watch.info && m_watch.info->likesAllowed;
    const float normalRowH = c.dp(104);
    const float activeRowH = canRate ? c.dp(118) : normalRowH;
    const auto rowHeightFor = [&](std::size_t idx) {
        return items[idx].id == m_watch.item.id ? activeRowH : normalRowH;
    };
    float totalHeight = c.dp(8);
    for (std::size_t i = 0; i < items.size(); ++i) {
        totalHeight += rowHeightFor(i);
    }

    // Drag on the left '=' handle to reorder tracks 1:1 with the finger.
    float dragVisualY = 0;
    if (frame.touch.dragging()) {
        if (!m_watch.queueDragIndex &&
            frame.touch.startedIn({min.x, listTop}, {min.x + c.dp(38), max.y})) {
            float scanY = listTop + c.dp(4) - m_watch.queueScroller.offset();
            const float startY = frame.touch.start().y;
            for (std::size_t i = 0; i < items.size(); ++i) {
                const float h = rowHeightFor(i);
                if (startY >= scanY && startY < scanY + h) {
                    m_watch.queueDragIndex = i;
                    m_watch.queueDragGrabOffset = startY - scanY;
                    break;
                }
                scanY += h;
            }
        }
        if (m_watch.queueDragIndex && *m_watch.queueDragIndex < items.size()) {
            const std::size_t dragIdx = *m_watch.queueDragIndex;
            const float dragH = rowHeightFor(dragIdx);
            dragVisualY = std::clamp(frame.touch.position().y - m_watch.queueDragGrabOffset,
                                     listTop, max.y - dragH);
            const float dragCenterY = dragVisualY + dragH * 0.5f;

            float dragSlotY = listTop + c.dp(4) - m_watch.queueScroller.offset();
            for (std::size_t i = 0; i < dragIdx; ++i) {
                dragSlotY += rowHeightFor(i);
            }
            if (dragIdx > 0) {
                const float prevCenterY = dragSlotY - rowHeightFor(dragIdx - 1) * 0.5f;
                if (dragCenterY < prevCenterY) {
                    std::swap(items[dragIdx], items[dragIdx - 1]);
                    m_watch.queueDragIndex = dragIdx - 1;
                }
            }
            if (*m_watch.queueDragIndex + 1 < items.size()) {
                const std::size_t curIdx = *m_watch.queueDragIndex;
                const float nextCenterY = dragSlotY + dragH + rowHeightFor(curIdx + 1) * 0.5f;
                if (dragCenterY > nextCenterY) {
                    std::swap(items[curIdx], items[curIdx + 1]);
                    m_watch.queueDragIndex = curIdx + 1;
                }
            }
        }
    } else {
        m_watch.queueDragIndex.reset();
    }

    if (!m_watch.queueDragIndex) {
        m_watch.queueScroller.update(frame.touch, listMin, max, totalHeight, frame.seconds,
                                     c.dp(1));
    }
    frame.animating |= m_watch.queueScroller.moving() || m_watch.queueDragIndex.has_value();

    c.list()->PushClipRect(listMin, max, true);
    const float thumbW = c.dp(156);
    const float thumbH = thumbW * theme::kAspect16x9;
    const auto drawQueueRow = [&](std::size_t i, float rowY, bool isDragging) {
        const innertube::Item& item = items[i];
        const bool isCurrent = item.id == m_watch.item.id;
        const float rowH = isCurrent ? activeRowH : normalRowH;
        const ImVec2 rowMin{min.x, rowY};
        const ImVec2 rowMax{max.x, rowY + rowH};
        if (rowMax.y < listTop || rowMin.y >= max.y) {
            return;
        }
        if (isDragging) {
            c.rect(rowMin, rowMax, IM_COL32(0x28, 0x2a, 0x3a, 0xf2));
            c.list()->AddRect(rowMin, rowMax, IM_COL32(0xff, 0xff, 0xff, 0x24), 0.0f, c.dp(1));
        } else if (isCurrent) {
            c.rect(rowMin, rowMax, kQueueHighlight);
        }
        if (!m_watch.queueDragIndex) {
            drawPressed(frame, rowMin, rowMax);
        }

        const float thumbTop = rowY + c.dp(8);
        const ImVec2 thumbMin{min.x + c.dp(30), thumbTop};
        const ImVec2 thumbMax{thumbMin.x + thumbW, thumbTop + thumbH};
        c.icon(Icon::DragHandle, {min.x + c.dp(15), thumbTop + thumbH * 0.5f}, 14,
               isDragging ? theme::kTextPrimary : theme::kTextSecondary);
        drawThumbnail(frame, imageUrl(item), thumbMin, thumbMax, 8.0f);

        if (isCurrent) {
            const float padX = c.dp(6);
            const float padY = c.dp(3);
            const float eqSize = c.dp(13);
            const ImVec2 bMax{thumbMax.x - c.dp(theme::kBadgeMargin),
                              thumbMax.y - c.dp(theme::kBadgeMargin)};
            const ImVec2 bMin{bMax.x - eqSize - padX * 2, bMax.y - eqSize - padY * 2};
            c.rect(bMin, bMax, theme::kBadge, 4.0f);
            c.icon(Icon::Equalizer, {(bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f}, 13,
                   IM_COL32_WHITE);
        } else {
            drawDurationBadge(frame, item.badge, thumbMax);
        }

        const float textX = thumbMax.x + gutter;
        const float menuX = max.x - c.dp(20);
        const float textWidth = std::max(1.0f, menuX - c.dp(12) - textX);
        float ty = thumbTop;
        ty += medium.paragraph({textX, ty}, textWidth, theme::kBodySize, theme::kTextPrimary,
                               item.title, 2);
        ty += c.dp(2);
        c.line({textX, ty}, textWidth, theme::kCaptionSize, theme::kTextSecondary, item.channel);
        ty += c.lineHeight(theme::kCaptionSize);
        c.line({textX, ty}, textWidth, theme::kCaptionSize, theme::kTextSecondary, item.detail);

        bool actionHandled = false;
        if (isCurrent && canRate && !m_watch.queueDragIndex) {
            const float rateY = ty + c.lineHeight(theme::kCaptionSize) + c.dp(14);
            const bool liked = m_watch.info->rating == Rating::Like;
            const bool disliked = m_watch.info->rating == Rating::Dislike;
            const ImVec2 likeCenter{textX + c.dp(10), rateY};
            const ImVec2 dislikeCenter{textX + c.dp(52), rateY};
            c.icon(liked ? Icon::ThumbUpFilled : Icon::ThumbUp, likeCenter, 17,
                   theme::kTextPrimary);
            c.icon(disliked ? Icon::ThumbDownFilled : Icon::ThumbDown, dislikeCenter, 17,
                   theme::kTextPrimary);
            if (tappedWithin(frame, {likeCenter.x - c.dp(18), rateY - c.dp(16)},
                             {likeCenter.x + c.dp(18), rateY + c.dp(16)}, listMin, max)) {
                rateVideo(toggled(m_watch.info->rating, Rating::Like));
                actionHandled = true;
            } else if (tappedWithin(frame, {dislikeCenter.x - c.dp(18), rateY - c.dp(16)},
                                    {dislikeCenter.x + c.dp(18), rateY + c.dp(16)}, listMin,
                                    max)) {
                rateVideo(toggled(m_watch.info->rating, Rating::Dislike));
                actionHandled = true;
            }
        }

        c.icon(Icon::MoreVertical, {menuX, thumbTop + c.dp(12)}, 18, theme::kTextPrimary);
        if (!actionHandled && !m_watch.queueDragIndex &&
            tappedWithin(frame, {menuX - c.dp(20), rowMin.y}, {max.x, rowMax.y}, listMin, max)) {
            later([this, item] { openItemActions(item); });
            actionHandled = true;
        }
        if (!actionHandled && !m_watch.queueDragIndex &&
            tappedWithin(frame, rowMin, rowMax, listMin, max) && !m_watch.queueScroller.moving()) {
            later([this, item, feed, i] {
                openVideo(item, VideoSource{.feed = feed,
                                            .index = i,
                                            .isQueue = true,
                                            .isMix = m_watch.source.isMix,
                                            .title = m_watch.source.title,
                                            .playlistId = m_watch.source.playlistId});
            });
        }
    };

    float y = listTop + c.dp(4) - m_watch.queueScroller.offset();
    for (std::size_t i = 0; i < items.size(); ++i) {
        const float rowH = rowHeightFor(i);
        if (m_watch.queueDragIndex && *m_watch.queueDragIndex == i) {
            // Leave an empty slot where the dragged row will drop.
            c.rect({min.x, y}, {max.x, y + rowH}, IM_COL32(0x00, 0x00, 0x00, 0x40));
        } else {
            drawQueueRow(i, y, false);
        }
        y += rowH;
    }
    if (m_watch.queueDragIndex && *m_watch.queueDragIndex < items.size()) {
        drawQueueRow(*m_watch.queueDragIndex, dragVisualY, true);
    }
    c.list()->PopClipRect();
}

} // namespace sloptube::app
