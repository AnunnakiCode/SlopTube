#include "app/ui/Scroller.hpp"

#include "app/ui/Touch.hpp"

#include <algorithm>
#include <cmath>

namespace sloptube::app {
namespace {

constexpr float kVerticalFriction = 2.1f;
constexpr float kHorizontalFriction = 2.8f;
constexpr float kStopSpeedDp = 10.0f;
constexpr float kBoostStartDp = 600.0f;
constexpr float kBoostSpanDp = 2000.0f;
constexpr float kMaxBoost = 1.45f;
constexpr float kCarryMinDp = 350.0f;
constexpr float kCarryFactor = 0.65f;
constexpr float kMaxVelocityDp = 9000.0f;

} // namespace

void Scroller::update(const Touch& touch, ImVec2 min, ImVec2 max, float contentExtent,
                      float seconds, float density) {
    const bool vertical = m_axis == Axis::Vertical;
    const auto along = [vertical](ImVec2 v) { return vertical ? v.y : v.x; };
    const auto across = [vertical](ImVec2 v) { return vertical ? v.x : v.y; };
    const float safeDensity = std::max(density, 1.0f);

    if (touch.dragging() && touch.startedIn(min, max)) {
        const ImVec2 travel{touch.position().x - touch.start().x,
                            touch.position().y - touch.start().y};
        // Claim the gesture only when it moves mostly along this axis, so a horizontal shelf
        // inside a vertical list does not steal vertical scrolls (and vice versa).
        if (m_tracking || std::abs(along(travel)) >= std::abs(across(travel))) {
            if (!m_tracking) {
                m_carryVelocity = m_velocity;
                m_tracking = true;
            }
            m_velocity = 0;
            m_offset -= along(touch.dragDelta());
        }
    } else if (m_tracking) {
        m_tracking = false;
        if (const auto fling = touch.flingVelocity()) {
            const float raw = -along(*fling);
            const float speedDp = std::abs(raw) / safeDensity;
            const float boostT = std::clamp((speedDp - kBoostStartDp) / kBoostSpanDp, 0.0f, 1.0f);
            float velocity = raw * (1.0f + (kMaxBoost - 1.0f) * boostT);
            if (speedDp > kCarryMinDp && m_carryVelocity != 0.0f &&
                (velocity > 0.0f) == (m_carryVelocity > 0.0f)) {
                velocity += m_carryVelocity * kCarryFactor;
            }
            const float maxVelocity = kMaxVelocityDp * safeDensity;
            m_velocity = std::clamp(velocity, -maxVelocity, maxVelocity);
        }
        m_carryVelocity = 0;
    } else {
        m_carryVelocity = 0;
    }

    if (!m_tracking && m_velocity != 0) {
        const float friction = vertical ? kVerticalFriction : kHorizontalFriction;
        m_offset += m_velocity * seconds;
        m_velocity *= std::exp(-friction * seconds);
        if (std::abs(m_velocity) < kStopSpeedDp * safeDensity) {
            m_velocity = 0;
        }
    }

    const float limit = std::max(0.0f, contentExtent - along({max.x - min.x, max.y - min.y}));
    if (m_offset < 0 || m_offset > limit) {
        m_offset = std::clamp(m_offset, 0.0f, limit);
        m_velocity = 0;
        m_carryVelocity = 0;
    }
}

void Scroller::reset() {
    m_offset = 0;
    m_velocity = 0;
    m_carryVelocity = 0;
    m_tracking = false;
}

} // namespace sloptube::app
