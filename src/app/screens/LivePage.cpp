// Live streams: the chat, and moving through what the stream keeps (rewinding, back to live).

#include "app/App.hpp"
#include "app/ui/Strings.hpp"
#include "app/ui/Theme.hpp"

#include <algorithm>

namespace sloptube::app {
namespace {

constexpr std::size_t kChatKept = 100; // Messages kept, newest last.
constexpr double kChatMinPoll = 1;     // s; the server asks for 3-5 s.
constexpr double kChatMaxPoll = 10;
constexpr double kChatRetry = 5;      // s after a failed poll.
constexpr int kChatMessageLines = 6;  // Longer messages are clamped.
constexpr float kChatAvatar = 24;     // dp
constexpr float kChatSpacing = 6;     // dp between messages.
constexpr float kChatFollowSlack = 4; // dp from the bottom still counted as following.
// Within this of the edge counts as live: playback starts a few segments behind it anyway.
constexpr std::int64_t kLiveEdgeSlackMs = 30'000;

} // namespace

std::optional<App::LiveTimeline> App::liveTimeline() const {
    if (!m_player.live()) {
        return std::nullopt;
    }
    const auto window = m_player.liveWindow();
    if (!window) {
        return LiveTimeline{}; // Not known yet: shown as live, without a bar.
    }
    const std::int64_t position =
        std::clamp(m_player.positionUs(), window->startUs, window->edgeUs);
    return LiveTimeline{
        .durationMs = (window->edgeUs - window->startUs) / 1000,
        .playedMs = (position - window->startUs) / 1000,
        .atEdge = (window->edgeUs - position) / 1000 < kLiveEdgeSlackMs,
    };
}

void App::seekLive(std::int64_t timelineMs) {
    if (const auto window = m_player.liveWindow()) {
        m_player.seek(window->startUs + timelineMs * 1000);
    }
}

void App::openLiveChat() {
    pollLiveChat();
    if (m_watch.chat) {
        m_watch.chat->following = true;
        openSheet(Sheet::LiveChat);
    }
}

void App::pollLiveChat() {
    if (!m_watch.details || !m_watch.details->live) {
        return;
    }
    if (!m_watch.chat) {
        // The uploader comes with the stream (or the page, whichever is in first).
        std::string channelId = m_watch.details->channelId;
        if (channelId.empty() && m_watch.info) {
            channelId = m_watch.info->channel.id;
        }
        if (channelId.empty()) {
            return;
        }
        m_watch.chat = std::make_shared<LiveChat>();
        m_watch.chat->token = innertube::Api::liveChatToken(channelId, m_watch.details->id);
    }
    const auto chat = m_watch.chat;
    if (chat->polling || chat->token.empty() || now() < chat->nextPollAt) {
        return;
    }
    chat->polling = true;
    m_tasks.run([this, target = std::weak_ptr(chat), token = chat->token] {
        auto page = m_api.liveChat(token);
        m_tasks.post([this, target, page = std::move(page)]() mutable {
            const auto chat = target.lock();
            if (!chat) {
                return;
            }
            chat->polling = false;
            if (!page) {
                chat->failed = chat->messages.empty();
                chat->nextPollAt = now() + kChatRetry;
                return;
            }
            chat->failed = false;
            for (auto& message : page->messages) {
                chat->messages.push_back(std::move(message));
            }
            if (chat->messages.size() > kChatKept) {
                const std::size_t dropped = chat->messages.size() - kChatKept;
                chat->messages.erase(chat->messages.begin(),
                                     chat->messages.begin() + static_cast<std::ptrdiff_t>(dropped));
                chat->heights.erase(chat->heights.begin(),
                                    chat->heights.begin() + static_cast<std::ptrdiff_t>(std::min(
                                                                dropped, chat->heights.size())));
            }
            chat->token = std::move(page->continuation);
            chat->nextPollAt =
                now() + std::clamp(page->pollMs / 1000.0, kChatMinPoll, kChatMaxPoll);
        });
    });
}

namespace {
float measureInlineLines(const Canvas& c, const Canvas& medium, float textWidth,
                         std::string_view author, std::string_view text, float authorGap,
                         int maxLines) {
    const float lineH = c.lineHeight(theme::kBodySize);
    const float authorW = std::min(textWidth * 0.6f, medium.measure(theme::kBodySize, author).x);
    float curX = authorW + authorGap;
    int lines = 1;
    const float spaceW = c.measure(theme::kBodySize, " ").x;
    std::size_t pos = 0;
    while (pos < text.size() && lines <= maxLines) {
        if (text[pos] == '\n') {
            if (lines >= maxLines) break;
            curX = 0.0f;
            ++lines;
            ++pos;
            continue;
        }
        if (text[pos] == ' ' || text[pos] == '\t') {
            if (curX > 0.0f) curX += spaceW;
            ++pos;
            continue;
        }
        std::size_t end = pos;
        while (end < text.size() && text[end] != ' ' && text[end] != '\t' && text[end] != '\n') {
            ++end;
        }
        const std::string_view word(text.data() + pos, end - pos);
        const float w = c.measure(theme::kBodySize, word).x;
        if (curX > 0.0f && curX + w > textWidth) {
            if (lines >= maxLines) break;
            curX = 0.0f;
            ++lines;
        }
        curX += w;
        pos = end;
    }
    return lineH * static_cast<float>(lines);
}

void drawInlineMessage(const Canvas& c, const Canvas& medium, ImVec2 origin, float textWidth,
                       std::string_view author, std::string_view text, float authorGap,
                       int maxLines) {
    const float lineH = c.lineHeight(theme::kBodySize);
    const float maxRight = origin.x + textWidth;
    const float authorMaxW = textWidth * 0.6f;
    medium.line(origin, authorMaxW, theme::kBodySize, IM_COL32(0x9e, 0xa3, 0xad, 0xff), author);
    const float authorW = std::min(authorMaxW, medium.measure(theme::kBodySize, author).x);
    float curX = origin.x + authorW + authorGap;
    float curY = origin.y;
    int lines = 1;
    const float spaceW = c.measure(theme::kBodySize, " ").x;
    std::size_t pos = 0;
    while (pos < text.size() && lines <= maxLines) {
        if (text[pos] == '\n') {
            if (lines >= maxLines) break;
            curX = origin.x;
            curY += lineH;
            ++lines;
            ++pos;
            continue;
        }
        if (text[pos] == ' ' || text[pos] == '\t') {
            if (curX > origin.x) curX += spaceW;
            ++pos;
            continue;
        }
        std::size_t end = pos;
        while (end < text.size() && text[end] != ' ' && text[end] != '\t' && text[end] != '\n') {
            ++end;
        }
        const std::string_view word(text.data() + pos, end - pos);
        const float w = c.measure(theme::kBodySize, word).x;
        if (curX > origin.x && curX + w > maxRight) {
            if (lines >= maxLines) break;
            curX = origin.x;
            curY += lineH;
            ++lines;
        }
        const float avail = std::max(0.0f, maxRight - curX);
        if (w > avail && curX == origin.x) {
            c.line({curX, curY}, avail, theme::kBodySize, theme::kTextPrimary, word);
            curX = maxRight;
        } else {
            c.text({curX, curY}, theme::kBodySize, theme::kTextPrimary, word);
            curX += w;
        }
        pos = end;
    }
}
} // namespace

void App::drawLiveChat(Frame& frame, ImVec2 min, ImVec2 max) {
    const Canvas& c = frame.canvas;
    const Canvas medium = c.with(Weight::Medium);
    const float gutter = c.dp(theme::kGutter);
    const float row = c.dp(theme::kTopBarHeight);
    const float centerY = min.y + row * 0.5f + c.dp(8);
    c.with(theme::kHeadingWeight)
        .text({min.x + gutter, centerY - c.lineHeight(theme::kSectionSize) * 0.5f},
              theme::kSectionSize, theme::kTextPrimary, tr(Text::LiveChat));
    if (iconButton(frame, Icon::Close, {max.x - row * 0.5f, centerY}, theme::kTextPrimary)) {
        later([this] { closeSheet(); });
    }
    const float dividerY = min.y + row + c.dp(6);
    c.list()->AddLine({min.x, dividerY}, {max.x, dividerY}, IM_COL32(0xff, 0xff, 0xff, 0x1a),
                      c.dp(1.0f));

    const ImVec2 listMin{min.x, dividerY + c.dp(2)};
    const auto chat = m_watch.chat;
    if (!chat || chat->messages.empty()) {
        Feed status{.loading = !chat || !chat->failed,
                    .loaded = chat && chat->failed,
                    .error = chat && chat->failed ? std::string(tr(Text::LiveChatUnavailable))
                                                  : std::string()};
        drawFeedStatus(frame, status, listMin, max, ItemStyle::Row);
        frame.animating = true; // Until the first messages.
        return;
    }

    // Compact YouTube-style inline rows: [small avatar] @author  message, plus colored Super Chat cards.
    constexpr float kInlineAvatar = 24.0f; // dp
    constexpr float kRowGap = 8.0f;        // dp
    const float avatar = c.dp(kInlineAvatar);
    const float rightPad = gutter;
    const float textX = min.x + gutter + avatar + c.dp(10.0f);
    const float textWidth = std::max(c.dp(40.0f), max.x - rightPad - textX);
    const float authorGap = c.dp(7.0f);
    const float spacing = c.dp(kRowGap);
    const float superPad = c.dp(10.0f);
    const float superCardW = std::max(c.dp(80.0f), max.x - min.x - gutter * 2.0f);
    const float superHeaderH = c.dp(44.0f);

    std::vector<float>& heights = chat->heights;
    if (chat->measuredWidth != textWidth) {
        heights.clear();
        chat->measuredWidth = textWidth;
    }
    for (std::size_t i = heights.size(); i < chat->messages.size(); ++i) {
        const auto& msg = chat->messages[i];
        if (!msg.amount.empty()) {
            const float bodyW = std::max(c.dp(40.0f), superCardW - superPad * 2.0f);
            const int lines =
                msg.text.empty()
                    ? 0
                    : std::max(1, c.lineCount(bodyW, theme::kBodySize, msg.text, kChatMessageLines));
            const float bodyH = lines > 0 ? c.lineHeight(theme::kBodySize) * lines + superPad * 1.4f
                                          : 0.0f;
            heights.push_back(superHeaderH + bodyH + spacing * 1.25f);
        } else {
            const float msgH = measureInlineLines(c, medium, textWidth, msg.author, msg.text,
                                                  authorGap, kChatMessageLines);
            heights.push_back(std::max(avatar, msgH) + spacing);
        }
    }

    float content = spacing;
    for (const float height : heights) {
        content += height;
    }
    const float limit = std::max(0.0f, content - (max.y - listMin.y));
    const bool touchingList =
        frame.touch.pressed(listMin, max) ||
        (frame.touch.dragging() && frame.touch.startedIn(listMin, max));
    if (touchingList && frame.touch.dragging() &&
        frame.touch.position().y - frame.touch.start().y > c.dp(4.0f)) {
        chat->following = false;
    }
    if (chat->following && !touchingList) {
        chat->scroller.setOffset(limit);
    }
    chat->scroller.update(frame.touch, listMin, max, content, frame.seconds, c.dp(1));
    frame.animating |= chat->scroller.moving();
    if (!touchingList && limit > 0.0f &&
        chat->scroller.offset() >= limit - c.dp(kChatFollowSlack)) {
        chat->following = true;
    } else if (chat->scroller.offset() < limit - c.dp(kChatFollowSlack + 6.0f)) {
        chat->following = false;
    }

    ImDrawList* dl = c.list();
    dl->PushClipRect(listMin, max, true);
    float y = listMin.y + spacing - chat->scroller.offset();
    for (std::size_t i = 0; i < chat->messages.size(); ++i) {
        const auto& message = chat->messages[i];
        if (y + heights[i] > listMin.y && y < max.y) {
            if (!message.amount.empty()) {
                // Colored Super Chat card (two-tone cyan/teal with dark readable text).
                const float cardH = heights[i] - spacing * 1.25f;
                const ImVec2 cardMin{min.x + gutter, y};
                const ImVec2 cardMax{cardMin.x + superCardW, y + cardH};
                const ImVec2 headerMax{cardMax.x, cardMin.y + superHeaderH};
                const float rad = c.dp(10.0f);
                const bool hasBody = cardH > superHeaderH + 1.0f;
                dl->AddRectFilled(cardMin, headerMax, IM_COL32(0x00, 0xb8, 0xd4, 0xff), rad,
                                  hasBody ? ImDrawFlags_RoundCornersTop
                                          : ImDrawFlags_RoundCornersAll);
                if (hasBody) {
                    dl->AddRectFilled({cardMin.x, headerMax.y}, cardMax,
                                      IM_COL32(0x00, 0xe5, 0xff, 0xff), rad,
                                      ImDrawFlags_RoundCornersBottom);
                }
                const float sAvatar = c.dp(28.0f);
                drawAvatar(frame, message.avatar, message.author,
                           {cardMin.x + superPad + sAvatar * 0.5f,
                            cardMin.y + superHeaderH * 0.5f},
                           28.0f);
                const float sTextX = cardMin.x + superPad + sAvatar + c.dp(10.0f);
                const float sTextW = std::max(0.0f, cardMax.x - superPad - sTextX);
                const ImU32 darkInk = IM_COL32(0x0f, 0x11, 0x16, 0xff);
                c.line({sTextX, cardMin.y + c.dp(7.0f)}, sTextW, theme::kCaptionSize,
                       IM_COL32(0x0f, 0x11, 0x16, 0xcc), message.author);
                medium.line({sTextX, cardMin.y + c.dp(7.0f) + c.lineHeight(theme::kCaptionSize)},
                            sTextW, theme::kBodySize, darkInk, message.amount);
                if (hasBody) {
                    c.paragraph({cardMin.x + superPad, headerMax.y + superPad * 0.7f},
                                superCardW - superPad * 2.0f, theme::kBodySize, darkInk,
                                message.text, kChatMessageLines);
                }
            } else {
                const float rowCenterY = y + std::max(avatar, heights[i] - spacing) * 0.5f;
                drawAvatar(frame, message.avatar, message.author,
                           {min.x + gutter + avatar * 0.5f, y + avatar * 0.5f}, kInlineAvatar);
                const float textTop =
                    (heights[i] - spacing <= avatar)
                        ? (rowCenterY - c.lineHeight(theme::kBodySize) * 0.5f)
                        : y + c.dp(2.0f);
                drawInlineMessage(c, medium, {textX, textTop}, textWidth, message.author,
                                  message.text, authorGap, kChatMessageLines);
            }
        }
        y += heights[i];
    }
    dl->PopClipRect();

    // Floating scroll-to-bottom button (↓) when user scrolls up.
    if (!chat->following && limit > c.dp(24.0f)) {
        const float btnR = c.dp(19.0f);
        const ImVec2 btnCenter{(min.x + max.x) * 0.5f, max.y - c.dp(28.0f)};
        dl->AddCircleFilled(btnCenter, btnR, IM_COL32(0x22, 0x24, 0x29, 0xf0), 24);
        dl->AddCircle(btnCenter, btnR, IM_COL32(0xff, 0xff, 0xff, 0x2e), 24, c.dp(1.0f));
        const float a = c.dp(5.5f);
        const ImU32 arrowCol = theme::kTextPrimary;
        dl->AddLine({btnCenter.x, btnCenter.y - a}, {btnCenter.x, btnCenter.y + a}, arrowCol,
                    c.dp(2.0f));
        dl->AddLine({btnCenter.x - a, btnCenter.y + a * 0.1f},
                    {btnCenter.x, btnCenter.y + a}, arrowCol, c.dp(2.0f));
        dl->AddLine({btnCenter.x + a, btnCenter.y + a * 0.1f},
                    {btnCenter.x, btnCenter.y + a}, arrowCol, c.dp(2.0f));
        if (frame.touch.tapped({btnCenter.x - btnR, btnCenter.y - btnR},
                               {btnCenter.x + btnR, btnCenter.y + btnR})) {
            chat->following = true;
            chat->scroller.setOffset(limit);
        }
    }
}

} // namespace sloptube::app
