// Floating Liquid Glass bottom navigation bar matching the dark smoked-glass capsule design:
// 4 stretched tabs (Home, Shorts, Subscriptions, You), deep dark translucent charcoal fill,
// subtle neutral glass rim, borderless frosted active pill, and coral-red active highlight.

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
constexpr float kBarTopLift = 10.0f;  // dp, gives the capsule a plush ~56dp height
constexpr float kBarBottomPad = 2.0f; // dp above gesture inset
constexpr float kPillInsetX = 6.0f;   // dp horizontal inset inside outer capsule
constexpr float kPillInsetY = 5.0f;   // dp vertical inset for active tab pill
constexpr float kAvatarRing = 1.5f;   // dp
constexpr float kRingGap = 1.5f;      // dp

constexpr ImU32 kGlassBase = IM_COL32(0x14, 0x15, 0x18, 0xf2);
constexpr ImU32 kGlassInnerGlow = IM_COL32(0xff, 0xff, 0xff, 0x0a);
constexpr ImU32 kGlassBorder = IM_COL32(0xff, 0xff, 0xff, 0x2c);
constexpr ImU32 kActivePillFill = IM_COL32(0xff, 0xff, 0xff, 0x12);
constexpr ImU32 kPressedPillFill = IM_COL32(0xff, 0xff, 0xff, 0x0c);
constexpr ImU32 kActiveCoral = IM_COL32(0xff, 0x45, 0x3a, 0xff);

} // namespace

void App::drawNavigationBar(Frame& frame, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    ImDrawList* dl = c.list();
    const float height = c.dp(theme::kBottomBarHeight);
    const ImVec2 areaMax{origin.x + width, origin.y + height + m_insets.bottom};

    // Subtle bottom vignette so content behind the floating capsule fades cleanly into the gesture
    // bar without a hard edge.
    const ImU32 fadeTop = IM_COL32(0x0f, 0x0f, 0x0f, 0x00);
    const ImU32 fadeBot = IM_COL32(0x0f, 0x0f, 0x0f, 0xe8);
    dl->AddRectFilledMultiColor({origin.x, origin.y - c.dp(14)}, areaMax, fadeTop, fadeTop, fadeBot,
                                fadeBot);

    const float padX = c.dp(kBarMarginX);
    const ImVec2 pillMin{origin.x + padX, origin.y - c.dp(kBarTopLift)};
    const ImVec2 pillMax{origin.x + width - padX, origin.y + height - c.dp(kBarBottomPad)};
    const float pillW = pillMax.x - pillMin.x;
    const float pillH = pillMax.y - pillMin.y;
    const float pillR = pillH * 0.5f;

    // Deep smoked-glass capsule without harsh horizontal seams.
    dl->AddRectFilled(pillMin, pillMax, kGlassBase, pillR, ImDrawFlags_RoundCornersAll);
    dl->AddRectFilled({pillMin.x + c.dp(1.0f), pillMin.y + c.dp(1.0f)},
                      {pillMax.x - c.dp(1.0f), pillMax.y - c.dp(1.0f)}, kGlassInnerGlow,
                      std::max(0.0f, pillR - c.dp(1.0f)), ImDrawFlags_RoundCornersAll);
    dl->AddRect(pillMin, pillMax, kGlassBorder, pillR, c.dp(1.0f), ImDrawFlags_RoundCornersAll);

    const auto accounts = m_session.accounts();
    const float insetX = c.dp(kPillInsetX);
    const float insetY = c.dp(kPillInsetY);
    const float innerW = pillW - insetX * 2.0f;
    const float slotW = innerW / static_cast<float>(kSlots.size());
    const float iconY = pillMin.y + pillH * 0.37f;
    const float labelY = pillMin.y + pillH * 0.76f;

    for (std::size_t index = 0; index < kSlots.size(); ++index) {
        const NavSlot& item = kSlots[index];
        const float x = pillMin.x + insetX + slotW * static_cast<float>(index);
        const ImVec2 slotMin{x + c.dp(2.0f), pillMin.y + insetY};
        const ImVec2 slotMax{x + slotW - c.dp(2.0f), pillMax.y - insetY};
        const float centerX = x + slotW * 0.5f;

        const bool selected = (m_tab == item.tab);
        const bool pressed = frame.touch.pressed(slotMin, slotMax);
        const float slotR = (slotMax.y - slotMin.y) * 0.5f;

        if (selected || pressed) {
            dl->AddRectFilled(slotMin, slotMax, selected ? kActivePillFill : kPressedPillFill,
                              slotR, ImDrawFlags_RoundCornersAll);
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
