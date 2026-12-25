#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace Cinema::Camera::AutoMotionAssistPolicy
{
    // BF11: cooperative Auto Motion. Orbit may temporarily hand radial position
    // ownership to a transient Move assist before falling back to BOUNCE.
    // The helper is deliberately bounded by the OCamera P32A2.5 framing-floor
    // lesson: never solve a wall by collapsing the camera into the participant
    // cluster.
    inline constexpr std::array<float, 4> kProbeDistances{ 16.0F, 32.0F, 56.0F, 88.0F };
    inline constexpr float kMinAssistSpeed = 90.0F;
    inline constexpr float kMaxAssistSpeed = 420.0F;
    inline constexpr float kPreferredAssistSeconds = 0.65F;
    inline constexpr float kMaxAssistSeconds = 1.25F;
    inline constexpr float kTargetEpsilon = 0.75F;
    inline constexpr float kTangentLookAhead = 24.0F;
    inline constexpr float kMinimumFramingFloor = 90.0F;
    inline constexpr float kFramingFloorScale = 0.55F;

    [[nodiscard]] constexpr float FramingFloor(float startRadius) noexcept
    {
        return std::max(kMinimumFramingFloor, std::max(0.0F, startRadius) * kFramingFloorScale);
    }

    [[nodiscard]] constexpr bool CloserRadiusAllowed(float radius, float startRadius) noexcept
    {
        return radius + 0.001F >= FramingFloor(startRadius);
    }

    [[nodiscard]] inline float Score(
        float tangentClearRatio,
        float radialClearRatio,
        float displacement,
        bool sameDirectionAsPrevious = false) noexcept
    {
        const float tangent = std::clamp(tangentClearRatio, 0.0F, 1.0F);
        const float radial = std::clamp(radialClearRatio, 0.0F, 1.0F);
        const float economy = 1.0F / (1.0F + std::max(0.0F, displacement) * 0.025F);
        return tangent * 2.60F + radial * 2.10F + economy * 0.45F + (sameDirectionAsPrevious ? 0.20F : 0.0F);
    }
}
