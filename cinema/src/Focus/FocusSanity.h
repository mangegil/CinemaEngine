#pragma once

#include "Cinema/Core/CameraPose.h"

#include <algorithm>
#include <cmath>

namespace Cinema::Focus
{
    // A camera rooted in Player's loaded Havok world cannot follow a
    // reference in a detached cell or a different interior/worldspace.
    // Exterior child cells with the SAME worldspace remain legal.
    [[nodiscard]] constexpr bool CameraStreamingCompatible(
        bool playerCellAttached,bool targetCellAttached,
        bool sameCell,bool sameExteriorWorldspace) noexcept
    {
        return playerCellAttached&&targetCellAttached&&
            (sameCell||sameExteriorWorldspace);
    }

    // Camera-only corruption fence. Cinema never mutates the actor/skeleton;
    // it only rejects impossible node samples so a broken skeleton transform
    // cannot drag the camera to astronomical coordinates.
    [[nodiscard]] inline float MaxSafeNodeOffset(float worldBoundRadius) noexcept
    {
        const float radius = std::isfinite(worldBoundRadius) ?
            std::clamp(worldBoundRadius, 20.0F, 512.0F) : 20.0F;
        return std::clamp(radius * 12.0F, 512.0F, 4096.0F);
    }

    [[nodiscard]] inline bool IsSaneNodeOffset(
        const Cinema::Core::Vec3& offset,
        float worldBoundRadius) noexcept
    {
        if (!Cinema::Core::IsFinite(offset)) return false;
        const float limit = MaxSafeNodeOffset(worldBoundRadius);
        const float distanceSquared = Cinema::Core::LengthSquared(offset);
        return std::isfinite(distanceSquared) && distanceSquared <= limit * limit;
    }
}
