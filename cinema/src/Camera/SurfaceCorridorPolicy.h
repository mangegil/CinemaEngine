#pragma once

#include "Cinema/Core/CameraPose.h"

#include <array>
#include <algorithm>
#include <cmath>

namespace Cinema::Camera::SurfaceCorridorPolicy
{
    // C12A-BF7: OCamera planner principles adapted to collision motion rather
    // than shot selection. Surface Flow remains the first response; this policy
    // adds bounded look-ahead so a concave corner becomes a navigable local
    // corridor instead of a STOP/HOLD condition.
    inline constexpr std::array<float, 2> kLookAheadDistances{ 32.0F, 64.0F };
    // 8 heading families x 2 distances = 16 two-leg candidates maximum. The
    // planner only runs on a detected corner/near-trap, so this stays bounded on
    // Skyrim's main camera thread instead of turning every wall contact into a
    // broad environment search.
    inline constexpr std::array<std::size_t, 8> kCandidateIndices{ 0U, 1U, 2U, 3U, 8U, 9U, 4U, 5U };
    inline constexpr std::size_t kCandidateBudget = kCandidateIndices.size() * kLookAheadDistances.size();
    inline constexpr float kMinFirstLegRatio = 0.20F;
    inline constexpr float kFirstLegWeight = 1.15F;
    inline constexpr float kResumeIntentWeight = 1.65F;
    inline constexpr float kIntentAlignmentWeight = 0.20F;
    inline constexpr float kContinuityWeight = 0.45F;
    inline constexpr float kAwaySurfaceWeight = 0.12F;
    inline constexpr float kVerticalPenalty = 0.06F;
    inline constexpr float kReverseContinuityPenalty = 0.55F;

    // BF8: radial obstruction is a different collision lane from motion-path
    // contact. When Orbit keeps moving tangentially but pivot->camera LOS is
    // blocked, route the *intent* along the near-side surface instead of only
    // shrinking distance toward the actor. These look-ahead distances are
    // bounded and the actual frame move is still capped by the requested
    // tangential displacement, so planning never becomes a teleport.
    inline constexpr std::array<float, 3> kRadialLookAheadDistances{ 16.0F, 32.0F, 64.0F };
    inline constexpr float kRadialUsableRatio = 0.985F;
    inline constexpr float kRadialFirstWeight = 1.10F;
    inline constexpr float kRadialSightWeight = 2.20F;
    inline constexpr float kRadialResumeWeight = 1.30F;
    inline constexpr float kRadialIntentWeight = 0.30F;
    inline constexpr float kRadialContinuityWeight = 0.55F;
    inline constexpr float kRadialVerticalPenalty = 0.08F;

    [[nodiscard]] inline float Dot(const Cinema::Core::Vec3& a, const Cinema::Core::Vec3& b) noexcept
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    [[nodiscard]] inline float Score(
        float firstLegRatio,
        float resumeIntentRatio,
        float intentAlignment,
        float continuityAlignment,
        float awaySurfaceAlignment,
        float verticalAmount) noexcept
    {
        const float first = std::clamp(firstLegRatio, 0.0F, 1.0F);
        const float resume = std::clamp(resumeIntentRatio, 0.0F, 1.0F);
        const float intent = std::clamp(intentAlignment, -1.0F, 1.0F);
        const float continuity = std::clamp(continuityAlignment, -1.0F, 1.0F);
        const float away = std::clamp(awaySurfaceAlignment, 0.0F, 1.0F);
        const float vertical = std::clamp(std::abs(verticalAmount), 0.0F, 1.0F);

        float score = first * kFirstLegWeight + resume * kResumeIntentWeight +
            std::max(0.0F, intent) * kIntentAlignmentWeight +
            std::max(0.0F, continuity) * kContinuityWeight +
            away * kAwaySurfaceWeight - vertical * kVerticalPenalty;
        if (continuity < -0.10F) score -= kReverseContinuityPenalty;
        return score;
    }

    [[nodiscard]] inline float RadialScore(
        float firstLegRatio,
        float radialClearRatio,
        float resumeRatio,
        float intentAlignment,
        float continuityAlignment,
        float verticalAmount) noexcept
    {
        const float first = std::clamp(firstLegRatio, 0.0F, 1.0F);
        const float radial = std::clamp(radialClearRatio, 0.0F, 1.0F);
        const float resume = std::clamp(resumeRatio, 0.0F, 1.0F);
        const float intent = std::clamp(intentAlignment, -1.0F, 1.0F);
        const float continuity = std::clamp(continuityAlignment, -1.0F, 1.0F);
        float score = first * kRadialFirstWeight + radial * kRadialSightWeight +
            resume * kRadialResumeWeight + std::max(0.0F, intent) * kRadialIntentWeight +
            std::max(0.0F, continuity) * kRadialContinuityWeight -
            std::abs(verticalAmount) * kRadialVerticalPenalty;
        if (continuity < -0.10F) score -= kReverseContinuityPenalty;
        return score;
    }

    [[nodiscard]] constexpr bool RadialCorridorUsable(float radialClearRatio) noexcept
    {
        return radialClearRatio >= kRadialUsableRatio;
    }

    [[nodiscard]] constexpr bool FirstLegUsable(float clearRatio) noexcept
    {
        return clearRatio >= kMinFirstLegRatio;
    }

    [[nodiscard]] inline bool SameCorridorHemisphere(
        const Cinema::Core::Vec3& previous,
        const Cinema::Core::Vec3& candidate) noexcept
    {
        return Dot(previous, candidate) >= -0.10F;
    }
}
