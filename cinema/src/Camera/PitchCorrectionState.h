#pragma once

#include <atomic>

namespace Cinema::Camera
{
    // R010Y-C5-BF1: Pitch Correction is deliberately isolated from CameraTuning
    // and SettingsSnapshot. C5 changed those shared layouts and allowed a mixed
    // incremental build to corrupt camera/control state. This header-only state
    // keeps the feature opt-in without changing any existing camera/settings ABI.
    inline std::atomic_bool g_pitchCorrectionEnabled{ false };

    [[nodiscard]] inline bool PitchCorrectionEnabled() noexcept
    {
        return g_pitchCorrectionEnabled.load(std::memory_order_relaxed);
    }

    inline void SetPitchCorrectionEnabled(bool enabled) noexcept
    {
        g_pitchCorrectionEnabled.store(enabled, std::memory_order_relaxed);
    }
}
