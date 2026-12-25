#pragma once

#include <algorithm>
#include <cmath>

namespace Cinema::Camera::OrbitControlBasis
{
    // BF26B: Auto Rotation is applied after the native Orbit pose. When both
    // local yaw and local pitch are non-zero, the rendered screen frame is
    // rolled relative to Orbit's yaw/pitch tangent frame even though neither
    // control is a Roll command. Orbit input must therefore be expressed in the
    // rendered screen tangent frame before it is integrated into spherical
    // yaw/pitch coordinates.
    [[nodiscard]] inline float ScreenRoll(float localYaw, float localPitch) noexcept
    {
        if (!std::isfinite(localYaw) || !std::isfinite(localPitch)) return 0.0F;
        // Project rendered screen-up onto the fixed-radius Orbit tangent plane.
        // In the base {right, up} tangent basis its components are:
        //   right = sin(localYaw) * sin(localPitch)
        //   up    = cos(localPitch)
        // atan2 therefore gives the exact 2D roll of the projected screen frame.
        return std::atan2(
            std::sin(localYaw) * std::sin(localPitch),
            std::cos(localPitch));
    }

    inline void CompensateOrbitDelta(
        float currentPitch,
        float localYaw,
        float localPitch,
        float& yawDelta,
        float& pitchDelta) noexcept
    {
        if (!std::isfinite(currentPitch) || !std::isfinite(yawDelta) || !std::isfinite(pitchDelta)) return;
        const float roll = ScreenRoll(localYaw, localPitch);
        if (!std::isfinite(roll) || std::abs(roll) <= 0.00001F) return;

        // Spherical Orbit tangent metric:
        //   screen/right displacement = -cos(pitch) * dYaw
        //   screen/up displacement    = dPitch
        // Rotate that 2D tangent vector by the rendered screen-roll, then map
        // it back to yaw/pitch deltas. This keeps horizontal RMB/Auto Orbit H
        // visually horizontal after Auto Rotation H+V instead of letting the
        // stale Orbit basis turn it into a diagonal trajectory.
        const float cp = std::max(0.05F, std::abs(std::cos(currentPitch)));
        const float c = std::cos(roll);
        const float s = std::sin(roll);
        const float screenX = -cp * yawDelta;
        const float screenY = pitchDelta;
        const float tangentRight = screenX * c + screenY * s;
        const float tangentUp = -screenX * s + screenY * c;
        yawDelta = -tangentRight / cp;
        pitchDelta = tangentUp;
    }
}
