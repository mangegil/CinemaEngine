#pragma once

#include <algorithm>

namespace Cinema::Camera::RefocusRecoveryTransactionPolicy
{
    // OCamera P32A1/P36B behavior treats one recovery intent as one owned shot:
    // manual input cancels/defer it, and stale recovery intents are not allowed
    // to stack. BF6 applies the same ownership contract to C12A visibility
    // recovery instead of launching a fresh RECOVERY_BLOCKED search every sample.
    inline constexpr float kMinimumTransactionSeconds = 0.70F;
    inline constexpr float kMaximumTransactionSeconds = 1.25F;
    inline constexpr float kClearConfirmSeconds = 0.20F;
    inline constexpr float kPostCommitGraceSeconds = 0.60F;

    [[nodiscard]] inline float TransactionTimeout(float visibilitySmoothSeconds) noexcept
    {
        // Give the selected corridor enough time to converge, but keep a failed
        // transaction bounded. The multiplier is deliberately independent of
        // sample cadence so 10 Hz and 20 Hz visibility sampling behave alike.
        return std::clamp(
            std::max(0.0F, visibilitySmoothSeconds) * 1.65F,
            kMinimumTransactionSeconds,
            kMaximumTransactionSeconds);
    }

    [[nodiscard]] constexpr bool ClearConfirmed(float clearSeconds) noexcept
    {
        return clearSeconds >= kClearConfirmSeconds;
    }

    [[nodiscard]] constexpr bool PostCommitGraceComplete(float graceSeconds) noexcept
    {
        return graceSeconds >= kPostCommitGraceSeconds;
    }
}
