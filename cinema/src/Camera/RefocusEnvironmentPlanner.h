#pragma once

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Cinema::Camera::RefocusEnvironmentPlanner
{
    // C12A-BF3 ports the *planning contracts* proven by OCamera P36D/P36E2:
    // deterministic environment-angle fallback, visibility-first scoring,
    // anti-jump continuity, radial environment fitting, and final-pose
    // validation. No OCamera lifecycle/controller glue is copied here.
    inline constexpr float kPi = 3.14159265358979323846F;
    inline constexpr float kTwoPi = 6.2831853071795864769F;
    inline constexpr float kDegToRad = kPi / 180.0F;
    inline constexpr float kAntiJumpRadians = 42.0F * kDegToRad;
    inline constexpr float kLastGoodMaxFocusDrift = 320.0F;
    inline constexpr std::uint8_t kEmergencyMinimumClearRays = 3U;

    // OCamera runtime evidence repeatedly selected +/-30, +/-45, +/-60,
    // +/-90 and wider offsets. Keep that ordering deterministic and expand to
    // the opposite hemisphere only after nearby environment angles.
    inline constexpr std::array<float, 14> kEnvironmentYawOffsetsRadians{
        0.0F,
        30.0F * kDegToRad, -30.0F * kDegToRad,
        45.0F * kDegToRad, -45.0F * kDegToRad,
        60.0F * kDegToRad, -60.0F * kDegToRad,
        90.0F * kDegToRad, -90.0F * kDegToRad,
        120.0F * kDegToRad, -120.0F * kDegToRad,
        150.0F * kDegToRad, -150.0F * kDegToRad, kPi
    };

    // Positive pitch places the camera above the anchor in Cinema Orbit math.
    // Upward bands are deliberately tried before the mirrored downward bands:
    // this is the hard-rescue path for the runtime failure where BF2 could be
    // trapped below a floor and keep searching relative to the bad camera pose.
    inline constexpr std::array<float, 7> kEnvironmentPitchBandsRadians{
        0.0F,
        12.0F * kDegToRad,
        24.0F * kDegToRad,
        38.0F * kDegToRad,
        -12.0F * kDegToRad,
        -24.0F * kDegToRad,
        52.0F * kDegToRad
    };

    // OCamera's useful environment shots commonly lived around 220..520 units.
    // These are planning shells only: backend collision fitting may pull a shell
    // inward before final visibility validation.
    inline constexpr std::array<float, 7> kEnvironmentRadiiUnits{
        220.0F, 180.0F, 300.0F, 140.0F, 420.0F, 100.0F, 520.0F
    };


    // Bounded stage sets keep emergency planning deterministic and main-thread
    // safe. Nearby P36D-style angles get normal indoor shells first; the
    // absolute hard-rescue stage deliberately biases closer shells so a camera
    // trapped below/outside geometry can recover without another huge radius.
    inline constexpr std::array<float, 3> kLocalRecoveryRadiiUnits{
        220.0F, 180.0F, 300.0F
    };
    inline constexpr std::array<float, 3> kHardRecoveryRadiiUnits{
        180.0F, 140.0F, 100.0F
    };
    inline constexpr std::array<float, 2> kWideRecoveryRadiiUnits{
        420.0F, 520.0F
    };
    inline constexpr std::array<float, 4> kLocalRecoveryPitchBandsRadians{
        0.0F, 12.0F * kDegToRad, 24.0F * kDegToRad, 38.0F * kDegToRad
    };
    inline constexpr std::array<float, 5> kHardRecoveryPitchBandsRadians{
        0.0F, 24.0F * kDegToRad, 38.0F * kDegToRad,
        52.0F * kDegToRad, -12.0F * kDegToRad
    };
    inline constexpr std::size_t kNearbyYawCount = 9U;
    inline constexpr std::size_t kEmergencyPlannerCandidateBudget =
        kNearbyYawCount * kLocalRecoveryPitchBandsRadians.size() * kLocalRecoveryRadiiUnits.size() +
        kNearbyYawCount * 2U * kWideRecoveryRadiiUnits.size() +
        (kEnvironmentYawOffsetsRadians.size() - kNearbyYawCount) *
            kHardRecoveryPitchBandsRadians.size() * kLocalRecoveryRadiiUnits.size() +
        8U * kHardRecoveryPitchBandsRadians.size() * kHardRecoveryRadiiUnits.size();

    [[nodiscard]] constexpr bool EmergencyVisibilityAccepted(
        bool centerClear,
        std::uint8_t clearRays,
        std::uint8_t totalRays = 5U) noexcept
    {
        return centerClear && totalRays >= 3U && clearRays >= kEmergencyMinimumClearRays;
    }

    [[nodiscard]] constexpr bool LastGoodFocusDriftAllowed(float distance) noexcept
    {
        return distance >= 0.0F && distance <= kLastGoodMaxFocusDrift;
    }

    [[nodiscard]] inline float NormalizeAngle(float angle) noexcept
    {
        return std::remainder(angle, kTwoPi);
    }

    [[nodiscard]] inline float CandidateScore(
        float yawDelta,
        float pitchDelta,
        float radius,
        float referenceRadius,
        std::uint8_t clearRays,
        float radialFitDelta,
        std::int8_t preferredYawSign,
        bool lastKnownGood) noexcept
    {
        const float absYaw = std::abs(yawDelta);
        const float absPitch = std::abs(pitchDelta);
        const float radiusDelta = std::abs(radius - referenceRadius);
        const float visibilityPenalty = static_cast<float>(5U - std::min<std::uint8_t>(clearRays, 5U)) * 0.32F;
        float score = absYaw + absPitch * 1.20F + radiusDelta * 0.0015F +
            std::max(0.0F, radialFitDelta) * 0.0030F + visibilityPenalty;

        // Preserve OCamera's anti-jump / hemisphere memory as a scoring bias,
        // not a hard rejection. A blocked room may legitimately require a large
        // side change, but it should not be the first choice.
        if (absYaw > kAntiJumpRadians) score += 0.35F + (absYaw - kAntiJumpRadians) * 0.15F;
        if (preferredYawSign != 0 && std::abs(yawDelta) > 0.001F) {
            const std::int8_t sign = yawDelta < 0.0F ? -1 : 1;
            if (sign != preferredYawSign) score += 0.18F;
        }
        if (lastKnownGood) score -= 0.45F;
        return score;
    }
}
