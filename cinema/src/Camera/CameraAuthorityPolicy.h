#pragma once

#include <algorithm>
#include <cstdint>

namespace Cinema::Camera::CameraAuthorityPolicy
{
    // C12A-BF9: camera authority is hierarchical, not peer-to-peer.
    // Manual input is the explicit user override. Re-Focus owns framing whenever
    // it is actively correcting or the target aim has already crossed the
    // visible frame edge. Surface navigation may route only while framing is
    // healthy. Auto Motion is the lowest-priority intent generator.
    enum class Owner : std::uint8_t
    {
        AutoMotion = 0,
        SurfaceNavigation,
        Refocus,
        User
    };

    inline constexpr float kVisibleFrameEdge = 1.0F;

    [[nodiscard]] constexpr float ImmediateRefocusThreshold(float configuredHardThreshold) noexcept
    {
        // A configured hard threshold may request an earlier takeover, but it may
        // never postpone takeover beyond the actual visible-frame edge.
        return std::min(std::max(configuredHardThreshold, 0.05F), kVisibleFrameEdge);
    }

    [[nodiscard]] constexpr bool AimOutsideFrame(float frameError) noexcept
    {
        return frameError >= kVisibleFrameEdge;
    }

    [[nodiscard]] constexpr bool RefocusOwnsFraming(
        bool refocusEnabled,
        bool refocusActive,
        float frameError) noexcept
    {
        return refocusEnabled && (refocusActive || AimOutsideFrame(frameError));
    }

    [[nodiscard]] constexpr Owner Decide(
        bool manualInput,
        bool refocusEnabled,
        bool refocusActive,
        float frameError,
        bool refocusVisibilityOwns,
        bool surfaceNavigationActive) noexcept
    {
        if (manualInput) return Owner::User;
        if (refocusVisibilityOwns || RefocusOwnsFraming(refocusEnabled, refocusActive, frameError)) return Owner::Refocus;
        if (surfaceNavigationActive) return Owner::SurfaceNavigation;
        return Owner::AutoMotion;
    }

    [[nodiscard]] constexpr bool FreezeAutoSpatial(Owner owner) noexcept
    {
        return owner == Owner::Refocus;
    }

    [[nodiscard]] constexpr bool AllowSurfaceNavigation(Owner owner) noexcept
    {
        return owner != Owner::Refocus;
    }
}
