#pragma once

#include "Camera/CameraContracts.h"

namespace Cinema::Camera::AutoMotionCollisionLimiterPolicy
{
    [[nodiscard]] constexpr bool UsesCollisionBoundary(AutoMotionBoundary boundary) noexcept
    {
        return boundary == AutoMotionBoundary::Collision || boundary == AutoMotionBoundary::Both;
    }

    // C9B: Zoom owns a radial collision-boundary lane. The global camera
    // collision toggle controls rendered-camera safety only; it does not decide
    // whether an explicitly configured Auto Zoom COLLISION limiter is queried.
    // Only runtime OUT motion can acquire this boundary. IN is the escape path.
    [[nodiscard]] constexpr bool RequiresZoomProbe(
        CameraModeKind mode,
        const AutoMotionAxisConfig& zoom,
        AutoMotionDirection runtimeDirection,
        bool runtimeStopped) noexcept
    {
        return mode == CameraModeKind::AutoMotion &&
            zoom.limiter != AutoMotionLimiter::Off &&
            UsesCollisionBoundary(zoom.boundary) &&
            runtimeDirection == AutoMotionDirection::Positive &&
            !runtimeStopped;
    }

    // C11: physical Move owns a motion-sweep collision lane in either direction.
    // As with Zoom, this limiter is independent from the global rendered-camera
    // collision toggle. CLOSER has an additional AIM-envelope boundary in Orbit.
    [[nodiscard]] constexpr bool RequiresMoveProbe(
        CameraModeKind mode,
        const AutoMotionAxisConfig& move,
        AutoMotionDirection runtimeDirection,
        bool runtimeStopped) noexcept
    {
        return mode == CameraModeKind::AutoMotion &&
            move.limiter != AutoMotionLimiter::Off &&
            UsesCollisionBoundary(move.boundary) &&
            runtimeDirection != AutoMotionDirection::Off &&
            !runtimeStopped;
    }
}
