#pragma once

#include <array>
#include <algorithm>
#include <cstdint>

namespace Cinema::Camera::RefocusVisibilityPolicy
{
    enum class VisibilityClass : std::uint8_t
    {
        Clear = 0,
        Partial,
        Occluded
    };

    struct SearchCandidate final
    {
        float yawDeltaRadians{};
        float pitchDeltaRadians{};
        std::uint8_t tier{};
    };

    // C12A-BF1 bounded recovery contracts. Smooth visibility search is allowed
    // only inside a sane radial shell. If that shell cannot produce a corridor,
    // the backend may use one of the near-anchor emergency radii as a one-shot
    // teleport fallback after repeated failed searches.
    inline constexpr float kRecoveryMinRadius = 72.0F;
    inline constexpr float kRecoveryMaxRadius = 1200.0F;
    inline constexpr std::uint32_t kSearchAttemptsBeforeEmergency = 8U;
    inline constexpr float kSearchRetrySeconds = 0.30F;
    inline constexpr float kExhaustedRetrySeconds = 2.00F;
    // C12A-BF2 policy hysteresis. A sticky visibility lock must survive transient
    // bad samples; teleport is a last-resort action with a real cooldown; manual
    // camera input temporarily owns recovery decisions until the user goes idle.
    inline constexpr float kClearLockLostDelaySeconds = 0.70F;
    inline constexpr float kClearLockHardLostDelaySeconds = 0.35F;
    inline constexpr float kFallbackTeleportCooldownSeconds = 8.00F;
    inline constexpr float kUserOverrideIdleSeconds = 0.65F;
    inline constexpr std::array<float, 4> kEmergencyRadiusUnits{ 180.0F, 140.0F, 240.0F, 100.0F };

    [[nodiscard]] constexpr VisibilityClass Classify(std::uint8_t clearRays, std::uint8_t totalRays = 5) noexcept
    {
        if (totalRays == 0) return VisibilityClass::Occluded;
        // A 5-ray aperture treats 3+ clear rays as a usable corridor, 2 as
        // partial visibility, and 0..1 as effectively hidden.
        const auto clearTimesTwo = static_cast<std::uint16_t>(clearRays) * 2U;
        const auto total = static_cast<std::uint16_t>(totalRays);
        if (clearTimesTwo > total) return VisibilityClass::Clear;
        if (clearTimesTwo == total || clearRays >= 2U) return VisibilityClass::Partial;
        return VisibilityClass::Occluded;
    }

    [[nodiscard]] constexpr float ClearRatio(std::uint8_t clearRays, std::uint8_t totalRays = 5) noexcept
    {
        return totalRays == 0 ? 0.0F : static_cast<float>(clearRays) / static_cast<float>(totalRays);
    }

    [[nodiscard]] constexpr bool RecoveryRadiusAllowed(float radius) noexcept
    {
        return radius >= kRecoveryMinRadius && radius <= kRecoveryMaxRadius;
    }

    [[nodiscard]] constexpr float LostVisibilityWeight(VisibilityClass visibility) noexcept
    {
        return visibility == VisibilityClass::Partial ? 0.50F :
            (visibility == VisibilityClass::Occluded ? 1.00F : 0.00F);
    }

    [[nodiscard]] constexpr float ClearLockLossThreshold(std::uint8_t clearRays) noexcept
    {
        return clearRays == 0U ? kClearLockHardLostDelaySeconds : kClearLockLostDelaySeconds;
    }

    [[nodiscard]] constexpr bool TeleportFallbackAllowed(float cooldownSeconds, bool userOverride) noexcept
    {
        return !userOverride && cooldownSeconds <= 0.0001F;
    }

    [[nodiscard]] constexpr bool UserOverrideIdleReady(float idleSeconds) noexcept
    {
        return idleSeconds >= kUserOverrideIdleSeconds;
    }

    [[nodiscard]] inline std::array<SearchCandidate, 16> BuildCandidates(std::int8_t preferredYawSign, std::uint8_t tier) noexcept
    {
        // Deterministic, low-cost corridor search. Tier 0 stays conservative;
        // tier 1 expands the same ordering when the first ring is boxed.
        constexpr float kDegToRad = 0.01745329251994329577F;
        const float yaw1 = (tier == 0 ? 15.0F : 45.0F) * kDegToRad;
        const float yaw2 = (tier == 0 ? 30.0F : 60.0F) * kDegToRad;
        const float yaw3 = (tier == 0 ? 45.0F : 75.0F) * kDegToRad;
        const float yaw4 = (tier == 0 ? 60.0F : 90.0F) * kDegToRad;
        const float pitch1 = (tier == 0 ? 12.0F : 24.0F) * kDegToRad;
        const float pitch2 = (tier == 0 ? 24.0F : 36.0F) * kDegToRad;

        const float preferred = preferredYawSign < 0 ? -1.0F : 1.0F;
        const float opposite = -preferred;
        return {{
            { preferred * yaw1, 0.0F, tier },
            { opposite * yaw1, 0.0F, tier },
            { preferred * yaw2, 0.0F, tier },
            { opposite * yaw2, 0.0F, tier },
            { 0.0F, pitch1, tier },
            { 0.0F, -pitch1, tier },
            { preferred * yaw2, pitch1, tier },
            { preferred * yaw2, -pitch1, tier },
            { opposite * yaw2, pitch1, tier },
            { opposite * yaw2, -pitch1, tier },
            { preferred * yaw3, 0.0F, tier },
            { opposite * yaw3, 0.0F, tier },
            { 0.0F, pitch2, tier },
            { 0.0F, -pitch2, tier },
            { preferred * yaw4, pitch1, tier },
            { opposite * yaw4, pitch1, tier }
        }};
    }

    [[nodiscard]] inline float CandidateScore(float yawDelta, float pitchDelta, std::int8_t preferredYawSign) noexcept
    {
        // Prefer the smallest shot change. Vertical displacement is slightly
        // more expensive than horizontal orbit, and changing the previously
        // selected side carries hysteresis to prevent left/right ping-pong.
        const float absYaw = yawDelta < 0.0F ? -yawDelta : yawDelta;
        const float absPitch = pitchDelta < 0.0F ? -pitchDelta : pitchDelta;
        float score = absYaw + absPitch * 1.20F;
        if (preferredYawSign != 0 && yawDelta != 0.0F) {
            const std::int8_t sign = yawDelta < 0.0F ? -1 : 1;
            if (sign != preferredYawSign) score += 0.20F;
        }
        return score;
    }
}
