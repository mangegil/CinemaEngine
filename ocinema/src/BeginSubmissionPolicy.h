#pragma once

#include <cstdint>

namespace OCinema::BeginSubmissionPolicy
{
    // ThreadStarted and the initial NodeChanged are commonly drained in the
    // same main-thread batch. BeginExternalScene is asynchronous: Result::Ok
    // means the command was queued, not that ProviderSessionStarted has already
    // reached OCinema. Re-submitting Begin in that gap creates a duplicate
    // provider-open command. Coalesce that short acknowledgement window into
    // UpdateExternalScene, but keep a bounded retry path if the queued begin is
    // never acknowledged by Cinema.
    inline constexpr std::uint64_t kBeginCoalesceWindowMs = 1000ULL;

    [[nodiscard]] constexpr bool ShouldCoalesceQueuedBegin(
        bool beginQueued,
        std::uint64_t queuedAtMs,
        std::uint64_t nowMs) noexcept
    {
        if (!beginQueued || queuedAtMs == 0 || nowMs < queuedAtMs) return false;
        return (nowMs - queuedAtMs) <= kBeginCoalesceWindowMs;
    }
}
