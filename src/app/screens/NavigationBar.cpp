// Floating Liquid Glass bottom navigation bar: 4 stretched tabs (Home, Shorts, Subscriptions,
// You) inside a dark slate-blue translucent glass capsule with specular rim and coral-red active
// highlight.

#include "app/App.hpp"
#include "app/ui/Strings.hpp"
#include "app/ui/Theme.hpp"

#include <algorithm>
#include <array>

namespace sloptube::app {
namespace {

struct NavSlot {
    Glyph outline;
    Glyph filled;
    Text label;
    Tab tab;
};

constexpr std::array kSlots{
    NavSlot{Glyph::HomeOutline, Glyph::HomeFilled, Text::Home, Tab::Home},
    NavSlot{Glyph::ShortsOutline, Glyph::ShortsFilled, Text::Shorts, Tab::Shorts},
    NavSlot{Glyph::SubscriptionsOutline, Glyph::SubscriptionsFilled, Text::Subscriptions,
            Tab::Subscriptions},
    NavSlot{Glyph::YouOutline, Glyph::YouFilled, Text::You, Tab::You},
};

constexpr float kBarMarginX = 12.0f;  // dp
constexpr float kBarTopLift = 4.0f;   // dp, floats slightly above the reserved bar band
constexpr float kBarBottomPad = 2.0f; // dp above gesture inset
constexpr float kPillInset = 4.0f;    // dp padding inside the outer capsule for active pill
constexpr float kAvatarRing = 1.5f;   // dp
constexpr float kRingGap = 1.5f;      // dp

constexpr ImU32 kGlassBase = IM_COL32(0x16, 0x1e, 0x2a, 0xe8);
constexpr ImU32 kGlassTopSheen = IM_COL32(0x7c, 0x98, 0xb8, 0x24);
constexpr ImU32 kGlassBorder = IM_COL32(0xc4, 0xd8, 0xee, 0x6e);
constexpr ImU32 kGlassTopRim = IM_COL32(0xff, 0xff, 0xff, 0x36);
constexpr ImU32 kActivePillFill = IM_COL32(0xff, 0xff, 0xff, 0x1a);
constexpr ImU32 kActivePillBorder = IM_COL32(0xff, 0xff, 0xff, 0x24);
constexpr ImU32 kActiveCoral = IM_COL32(0xff, 0x45, 0x3a, 0xff);

} // namespace

void App::drawNavigationBar(Frame& frame, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    ImDrawList* dl = c.list();
    const float height = c.dp(theme::kBottomBarHeight);
    const ImVec2 areaMax{origin.x + width, origin.y + height + m_insets.bottom};

    const bool inShorts = (m_tab == Tab::Shorts);
    const ImU32 fadeTop = inShorts ? IM_COL32(0x0f, 0x0f, 0x0f, 0x00) : IM_COL32(0x0f, 0x0f, 0x0f, 0x00);
    const ImU32 fadeBot = inShorts ? IM_COL32(0x0f, 0x0f, 0x0f, 0xd8) : IM_COL32(0x0f, 0x0f, 0x0f, 0xd8);
    dl->AddRectFilledMultiColor({origin.x, origin.y - c.dp(10)}, areaMax, fadeTop, fadeTop, fadeBot,
                                fadeBot);

    const float padX = c.dp(kBarMarginX);
    const ImVec2 pillMin{origin.x + padX, origin.y - c.dp(kBarTopLift)};
    const ImVec2 pillMax{origin.x + width - padX, origin.y + height - c.dp(kBarBottomPad)};
    const float pillW = pillMax.x - pillMin.x;
    const float pillH = pillMax.y - pillMin.y;
    const float pillR = pillH * 0.5f;

    // Outer Liquid Glass capsule: translucent slate-blue base + upper glossy sheen + specular rim.
    dl->AddRectFilled(pillMin, pillMax, kGlassBase, pillR, ImDrawFlags_RoundCornersAll);
    dl->AddRectFilled(pillMin, {pillMax.x, pillMin.y + pillH * 0.50f}, kGlassTopSheen, pillR,
                      ImDrawFlags_RoundCornersTop);
    dl->AddRect(pillMin, pillMax, kGlassBorder, pillR, ImDrawFlags_RoundCornersAll, c.dp(1.2f));
    dl->AddRect({pillMin.x + c.dp(1.2f), pillMin.y + c.dp(1.2f)},
                {pillMax.x - c.dp(1.2f), pillMax.y - c.dp(1.2f)}, kGlassTopRim,
                std::max(0.0f, pillR - c.dp(1.2f)), ImDrawFlags_RoundCornersTop, c.dp(0.8f));

    const auto accounts = m_session.accounts();
    const float inset = c.dp(kPillInset);
    const float innerW = pillW - inset * 2.0f;
    const float slotW = innerW / static_cast<float>(kSlots.size());
    const float iconY = pillMin.y + pillH * 0.37f;
    const float labelY = pillMin.y + pillH * 0.77f;

    for (std::size_t index = 0; index < kSlots.size(); ++index) {
        const NavSlot& item = kSlots[index];
        const float x = pillMin.x + inset + slotW * static_cast<float>(index);
        const ImVec2 slotMin{x, pillMin.y + inset};
        const ImVec2 slotMax{x + slotW, pillMax.y - inset};
        const float centerX = x + slotW * 0.5f;

        const bool selected = (m_tab == item.tab);
        const bool pressed = frame.touch.pressed(slotMin, slotMax);
        const float slotR = (slotMax.y - slotMin.y) * 0.5f;

        if (selected || pressed) {
            dl->AddRectFilled(slotMin, slotMax,
                              selected ? kActivePillFill : IM_COL32(0xff, 0xff, 0xff, 0x10),
                              slotR, ImDrawFlags_RoundCornersAll);
            if (selected) {
                dl->AddRect(slotMin, slotMax, kActivePillBorder, slotR,
                            ImDrawFlags_RoundCornersAll, c.dp(0.8f));
            }
            if (pressed) {
                frame.animating = true;
            }
        }

        const ImU32 inkColor = selected ? kActiveCoral : IM_COL32_WHITE;
        const ImVec2 iconCenter{centerX, iconY};
        if (item.tab == Tab::You && !accounts.empty()) {
            const auto& me = accounts[std::min(m_session.activeAccount(), accounts.size() - 1)];
            drawAvatar(frame, me.photo, me.name, iconCenter, theme::kIconSize);
            if (selected) {
                dl->AddCircle(iconCenter,
                              c.dp(theme::kIconSize * 0.5f + kRingGap + kAvatarRing * 0.5f),
                              kActiveCoral, 0, c.dp(kAvatarRing));
            }
        } else {
            m_icons->draw(dl, selected ? item.filled : item.outline, iconCenter, inkColor);
        }

        const std::string_view label = tr(item.label);
        const ImVec2 extent = c.measure(theme::kNavLabelSize, label);
        c.text({centerX - extent.x * 0.5f, labelY - extent.y * 0.5f}, theme::kNavLabelSize,
               inkColor, label);

        if (frame.touch.tapped(slotMin, slotMax)) {
            later([this, tab = item.tab] { selectTab(tab); });
        }
    }
}

} // namespace sloptube::app
