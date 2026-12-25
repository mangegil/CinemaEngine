#pragma once

#include <algorithm>
#include <cmath>

namespace Cinema::Camera::AutoMotionRadialPolicy
{
    // BF5 repairs a decomposition-only failure observed at runtime:
    //   Zoom base = 4096, Move offset = -3815, composed ~= 281.
    // The rendered pose is sane, but the internal channels are nearly saturated
    // in opposite directions. Rebase only when cancellation is extreme; preserve
    // both current and target composed radii exactly.
    inline constexpr float kMinDistance = 32.0F;
    inline constexpr float kMaxDistance = 4096.0F;
    inline constexpr float kCancellationMoveThreshold = 1024.0F;
    inline constexpr float kCancellationBaseThreshold = 2048.0F;
    inline constexpr float kHealthyComposedCeiling = 1536.0F;

    struct RebaseResult final
    {
        float base{};
        float target{};
        float move{};
        bool changed{};
    };

    [[nodiscard]] inline bool ShouldNormalize(float baseDistance, float targetDistance, float moveOffset) noexcept
    {
        if (!std::isfinite(baseDistance) || !std::isfinite(targetDistance) || !std::isfinite(moveOffset)) return false;
        const float composed = std::clamp(baseDistance + moveOffset, kMinDistance, kMaxDistance);
        const float targetComposed = std::clamp(targetDistance + moveOffset, kMinDistance, kMaxDistance);
        if (std::abs(moveOffset) < kCancellationMoveThreshold) return false;

        const bool inwardCancellation =
            baseDistance >= kCancellationBaseThreshold && moveOffset < 0.0F &&
            composed <= kHealthyComposedCeiling;
        const bool outwardCancellation =
            baseDistance <= kMinDistance * 2.0F && moveOffset > kCancellationMoveThreshold &&
            targetComposed >= kCancellationBaseThreshold;
        return inwardCancellation || outwardCancellation;
    }

    [[nodiscard]] inline RebaseResult Normalize(float baseDistance, float targetDistance, float moveOffset) noexcept
    {
        RebaseResult out{ baseDistance, targetDistance, moveOffset, false };
        if (!ShouldNormalize(baseDistance, targetDistance, moveOffset)) return out;
        out.base = std::clamp(baseDistance + moveOffset, kMinDistance, kMaxDistance);
        out.target = std::clamp(targetDistance + moveOffset, kMinDistance, kMaxDistance);
        out.move = 0.0F;
        out.changed = true;
        return out;
    }
}
