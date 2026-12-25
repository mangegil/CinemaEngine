#include "Control/WorldTimeLeaseManager.h"

#include "RE/Skyrim.h"

#include <algorithm>
#include <cmath>

namespace Cinema::Control
{
    namespace
    {
        [[nodiscard]] bool SameMultiplier(float a, float b) noexcept
        {
            return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= 0.0005F;
        }
    }

    WorldTimeLeaseManager& WorldTimeLeaseManager::GetSingleton() noexcept
    {
        static WorldTimeLeaseManager manager;
        return manager;
    }

    void WorldTimeLeaseManager::BeginSession() noexcept
    {
        Release();
        sessionActive_ = true;
    }

    bool WorldTimeLeaseManager::Apply(bool immediate) noexcept
    {
        if (!sessionActive_) return false;
        auto* timer = RE::BSTimer::GetSingleton();
        if (!timer) return false;
        if (!baselineCaptured_) {
            // Slow Motion owns only BSTimer's global multiplier. Capture the target
            // so an in-flight eased current value cannot become Cinema's baseline.
            const float target = RE::BSTimer::QGlobalTimeMultiplierTarget();
            const float current = RE::BSTimer::QGlobalTimeMultiplier();
            const float candidate = std::isfinite(target) && target > 0.001F ? target : current;
            baseline_ = std::isfinite(candidate) && candidate > 0.001F ? candidate : 1.0F;
            baselineCaptured_ = true;
            spdlog::info(
                "M1_TIME slowLease=ACQUIRED baseline={:.3f} current={:.3f} target={:.3f}",
                baseline_, current, target);
        }

        // Pause is a separate UI/game-pause lease. Never feed an exact zero into
        // SetGlobalTimeMultiplier: R010L runtime proved that this can leave actor
        // animation/AnimObject state unable to recover even though OStim's worker
        // thread continues and later reports ThreadEnded.
        applied_ = ComposeWorldTimeMultiplier(baseline_, enabled_, percent_, false);
        timer->SetGlobalTimeMultiplier(applied_, immediate);
        return true;
    }

    void WorldTimeLeaseManager::RestoreIfOwned(bool immediate) noexcept
    {
        if (!baselineCaptured_) return;
        const float current = RE::BSTimer::QGlobalTimeMultiplier();
        const float target = RE::BSTimer::QGlobalTimeMultiplierTarget();
        if (SameMultiplier(target, applied_)) {
            if (auto* timer = RE::BSTimer::GetSingleton()) timer->SetGlobalTimeMultiplier(baseline_, immediate);
            spdlog::info(
                "M1_TIME slowLease=RELEASE restoredBaseline={:.3f} current={:.3f} targetWas={:.3f}",
                baseline_, current, target);
        } else {
            spdlog::warn(
                "M1_TIME slowLease=RELEASE ownershipLost=1 current={:.3f} target={:.3f} cinemaTarget={:.3f} baseline={:.3f}; external target preserved",
                current, target, applied_, baseline_);
        }
        baselineCaptured_ = false;
        baseline_ = 1.0F;
        applied_ = 1.0F;
    }

    bool WorldTimeLeaseManager::AcquirePauseLease() noexcept
    {
        if (pauseLeaseActive_) return true;
        auto* ui = RE::UI::GetSingleton();
        if (!ui) return false;

        // This is the same pause counter consumed by UI::GameIsPaused(). Keep the
        // mutation balanced and session-owned: one increment on acquire, exactly
        // one decrement on release. CinemaMenu advances under pause separately.
        ++ui->numPausesGame;
        pauseLeaseActive_ = true;
        spdlog::info("M1_TIME pauseLease=ACQUIRED uiPauseCount={} cameraClock=QPC_MAIN", ui->numPausesGame);
        return true;
    }

    void WorldTimeLeaseManager::ReleasePauseLease() noexcept
    {
        if (!pauseLeaseActive_) return;
        if (auto* ui = RE::UI::GetSingleton()) {
            if (ui->numPausesGame > 0) {
                --ui->numPausesGame;
                spdlog::info("M1_TIME pauseLease=RELEASED uiPauseCount={}", ui->numPausesGame);
            } else {
                spdlog::warn("M1_TIME pauseLease=RELEASE ownershipLost=1 uiPauseCount=0; underflow prevented");
            }
        }
        pauseLeaseActive_ = false;
    }

    bool WorldTimeLeaseManager::SetEnabled(bool enabled) noexcept
    {
        if (!sessionActive_) return false;
        if (enabled == enabled_) return true;
        enabled_ = enabled;
        if (enabled_) return Apply(paused_);
        RestoreIfOwned(paused_);
        return true;
    }

    bool WorldTimeLeaseManager::SetPercent(std::int32_t percent) noexcept
    {
        percent_ = std::clamp(percent, 10, 100);
        return !enabled_ || Apply(paused_);
    }

    bool WorldTimeLeaseManager::SetPaused(bool paused) noexcept
    {
        if (!sessionActive_) return false;
        if (paused == paused_) return true;

        if (paused) {
            if (!AcquirePauseLease()) return false;
            paused_ = true;
            spdlog::info(
                "M1_TIME worldPause=PAUSED strategy=UI_PAUSE_LEASE globalTimeZero=NEVER slowMotion={} percent={} cameraClock=QPC_MAIN",
                enabled_ ? 1 : 0, percent_);
            return true;
        }

        ReleasePauseLease();
        paused_ = false;
        spdlog::info(
            "M1_TIME worldPause=RESUMED strategy=UI_PAUSE_LEASE slowMotion={} percent={} globalTimeZero=NEVER",
            enabled_ ? 1 : 0, percent_);
        return true;
    }

    void WorldTimeLeaseManager::Release() noexcept
    {
        // Release pause first so terminal cleanup cannot leave Skyrim's UI pause
        // count owned by Cinema after OStim/Cinema ends.
        ReleasePauseLease();
        RestoreIfOwned(true);
        sessionActive_ = false;
        enabled_ = false;
        paused_ = false;
        baselineCaptured_ = false;
        pauseLeaseActive_ = false;
        baseline_ = 1.0F;
        applied_ = 1.0F;
    }
}
