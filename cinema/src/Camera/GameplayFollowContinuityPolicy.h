#pragma once

#include "Cinema/Core/CameraPose.h"

#include <algorithm>
#include <cmath>

namespace Cinema::Camera
{
    struct GameplayFollowContinuityPolicy final
    {
        static constexpr float kActiveCorrectionUnitsPerSecond = 45.0F;
        static constexpr float kRecoveryCorrectionUnitsPerSecond = 120.0F;
        static constexpr float kHardResetDistance = 96.0F;
        static constexpr float kSettleDistance = 1.5F;

        struct StepResult final
        {
            Cinema::Core::Vec3 output{};
            float nativeError{};
            bool hardReset{};
            bool settled{};
        };

        [[nodiscard]] static StepResult Step(
            const Cinema::Core::Vec3& transported,
            const Cinema::Core::Vec3& nativeTarget,
            float dtSeconds,
            bool reversalWindowActive) noexcept
        {
            const auto delta = Cinema::Core::Subtract(nativeTarget, transported);
            const float distance = Cinema::Core::Length(delta);
            if (!Cinema::Core::IsFinite(transported) || !Cinema::Core::IsFinite(nativeTarget) || !std::isfinite(distance)) {
                return { nativeTarget, distance, true, true };
            }
            if (distance >= kHardResetDistance) {
                return { nativeTarget, distance, true, true };
            }
            if (distance <= kSettleDistance) {
                return { nativeTarget, distance, false, true };
            }

            const float dt = std::clamp(dtSeconds, 0.0F, 0.10F);
            const float speed = reversalWindowActive ? kActiveCorrectionUnitsPerSecond : kRecoveryCorrectionUnitsPerSecond;
            const float maxStep = std::max(0.0F, speed * dt);
            if (maxStep <= 0.0F || distance <= maxStep) {
                return { nativeTarget, distance, false, true };
            }

            const auto correction = Cinema::Core::Scale(delta, maxStep / distance);
            return { Cinema::Core::Add(transported, correction), distance, false, false };
        }
    };
}
