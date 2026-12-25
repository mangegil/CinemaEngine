#pragma once

#include <algorithm>
#include <cstdint>

namespace Cinema::Camera::RefocusClearancePolicy
{
    // C12A-BF6 keeps OCamera's separation between target visibility, camera-
    // volume clearance, participant framing and final-pose validation. BF5
    // proved that a whole-actor worldBound is useful as a *broad phase* but is
    // too coarse to be final authority for cinematic close-ups. BF6 therefore
    // uses the broad bound only to decide whether a narrow body-volume test is
    // necessary; intrusion itself is confirmed against local head/torso/pelvis
    // volumes in PlayerCameraBackend.
    enum class ClearanceClass : std::uint8_t
    {
        Clear = 0,
        Tight,
        Occupied
    };

    inline constexpr float kCameraSphereRadius = 12.0F;
    inline constexpr float kLocalOccupancyProbeRadius = 16.0F;
    inline constexpr float kParticipantFocusScopeRadius = 640.0F;
    inline constexpr float kParticipantMinBroadRadius = 28.0F;
    inline constexpr float kParticipantMaxBroadRadius = 160.0F;
    inline constexpr float kParticipantBroadPadding = 8.0F;
    inline constexpr float kParticipantNarrowPadding = 3.0F;

    // Humanoid narrow-phase body volumes. These are intentionally far smaller
    // than a complete NiAVObject worldBound so valid shoulder/head close-ups are
    // not rejected merely because the camera sits inside the actor's broad box.
    inline constexpr float kHeadRegionRadius = 20.0F;
    inline constexpr float kUpperTorsoRegionRadius = 24.0F;
    inline constexpr float kLowerTorsoRegionRadius = 28.0F;
    inline constexpr float kLowerBodyRegionRadius = 22.0F;
    inline constexpr float kFallbackBodyRegionRadius = 38.0F;

    inline constexpr float kRecoveryFramingFloorMinimum = 90.0F;
    inline constexpr float kRecoveryFramingFloorRatio = 0.55F;
    inline constexpr std::uint8_t kSmoothMinClearRays = 4U;
    inline constexpr std::uint8_t kEmergencyMinClearRays = 3U;

    [[nodiscard]] constexpr ClearanceClass Classify(std::uint8_t clearRays, std::uint8_t totalRays = 5U) noexcept
    {
        if (totalRays == 0U) return ClearanceClass::Occupied;
        if (clearRays >= totalRays) return ClearanceClass::Clear;
        if (static_cast<std::uint16_t>(clearRays) * 2U > static_cast<std::uint16_t>(totalRays)) {
            return ClearanceClass::Tight;
        }
        return ClearanceClass::Occupied;
    }

    [[nodiscard]] constexpr float ClearRatio(std::uint8_t clearRays, std::uint8_t totalRays = 5U) noexcept
    {
        return totalRays == 0U ? 0.0F : static_cast<float>(clearRays) / static_cast<float>(totalRays);
    }

    [[nodiscard]] constexpr bool SmoothCandidateAccepted(std::uint8_t clearRays, std::uint8_t totalRays = 5U) noexcept
    {
        return totalRays >= 3U && clearRays >= kSmoothMinClearRays;
    }

    [[nodiscard]] constexpr bool EmergencyCandidateAccepted(std::uint8_t clearRays, std::uint8_t totalRays = 5U) noexcept
    {
        return totalRays >= 3U && clearRays >= kEmergencyMinClearRays;
    }

    [[nodiscard]] inline float ParticipantBroadPhaseDistance(float worldBoundRadius) noexcept
    {
        const float body = std::clamp(
            worldBoundRadius,
            kParticipantMinBroadRadius,
            kParticipantMaxBroadRadius);
        return body + kCameraSphereRadius + kParticipantBroadPadding;
    }

    [[nodiscard]] inline bool ParticipantBroadPhaseCandidate(float cameraDistance, float worldBoundRadius) noexcept
    {
        return cameraDistance >= 0.0F && cameraDistance < ParticipantBroadPhaseDistance(worldBoundRadius);
    }

    [[nodiscard]] constexpr float ParticipantRegionRequiredDistance(float regionRadius) noexcept
    {
        return regionRadius + kCameraSphereRadius + kParticipantNarrowPadding;
    }

    [[nodiscard]] constexpr bool ParticipantRegionIntruded(float cameraDistance, float regionRadius) noexcept
    {
        return cameraDistance >= 0.0F && cameraDistance < ParticipantRegionRequiredDistance(regionRadius);
    }

    // OCamera P32A2.5 framing-floor semantics: collision fitting is allowed to
    // compress a requested camera shell only while the final camera remains
    // outside a conservative fraction of the intended framing radius. 0.55 is
    // a radial framing ratio, never an actor-size multiplier.
    [[nodiscard]] inline float RecoveryFramingFloor(float requestedRadius) noexcept
    {
        return std::max(kRecoveryFramingFloorMinimum, std::max(0.0F, requestedRadius) * kRecoveryFramingFloorRatio);
    }

    [[nodiscard]] constexpr float LostClearanceWeight(ClearanceClass clearance) noexcept
    {
        return clearance == ClearanceClass::Tight ? 0.50F :
            (clearance == ClearanceClass::Occupied ? 1.00F : 0.00F);
    }
}
