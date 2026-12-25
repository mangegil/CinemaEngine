#pragma once

#include <algorithm>
#include <cstdint>

namespace Cinema::Control
{
    // Pure world-time composition contract used by runtime and deterministic tests.
    // Slow Motion owns BSTimer's global multiplier. World Pause is intentionally
    // NOT represented by a zero global multiplier anymore; pause is a separate
    // UI/game-pause lease so animation graphs and AnimObject cleanup can recover
    // normally after resume.
    [[nodiscard]] constexpr float ComposeWorldTimeMultiplier(
        float baseline, bool slowMotion, std::int32_t percent, bool paused) noexcept
    {
        (void)paused;
        if (!slowMotion) return baseline;
        const float ratio = static_cast<float>(std::clamp(percent, 10, 100)) / 100.0F;
        const float floor = std::min(0.05F, baseline);
        return std::clamp(baseline * ratio, floor, baseline);
    }

    class WorldTimeLeaseManager final
    {
    public:
        static WorldTimeLeaseManager& GetSingleton() noexcept;
        void BeginSession() noexcept;
        [[nodiscard]] bool SetEnabled(bool enabled) noexcept;
        [[nodiscard]] bool SetPercent(std::int32_t percent) noexcept;
        [[nodiscard]] bool SetPaused(bool paused) noexcept;
        void Release() noexcept;
        [[nodiscard]] bool Enabled() const noexcept { return enabled_; }
        [[nodiscard]] bool Paused() const noexcept { return paused_; }
        [[nodiscard]] std::int32_t Percent() const noexcept { return percent_; }
        [[nodiscard]] bool OwnsLease() const noexcept { return baselineCaptured_ || pauseLeaseActive_; }

    private:
        [[nodiscard]] bool Apply(bool immediate = false) noexcept;
        void RestoreIfOwned(bool immediate = false) noexcept;
        [[nodiscard]] bool AcquirePauseLease() noexcept;
        void ReleasePauseLease() noexcept;
        bool sessionActive_{};
        bool enabled_{};
        bool paused_{};
        bool baselineCaptured_{};
        bool pauseLeaseActive_{};
        float baseline_{ 1.0F };
        float applied_{ 1.0F };
        std::int32_t percent_{ 50 };
    };
}
