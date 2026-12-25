#pragma once

#include "Camera/CameraContracts.h"

#include <algorithm>
#include <cmath>

namespace Cinema::Camera
{
    // BF26D: host-agnostic framing state for render-surface Re-Focus.
    // The caller supplies frameError normalized to the visible half-frame
    // (1.0 == actual frame edge) from the *uncorrected* rendered camera.
    // This policy owns only acquire/release timing and correction strength;
    // it never decides camera transport or target identity.
    class RenderRefocusPolicy final
    {
    public:
        struct Runtime final
        {
            bool active{};
            bool waiting{};
            bool hardTrigger{};
            bool userOverride{};
            float outsideSeconds{};
            float userIdleSeconds{};
            float strength{};
            float frameError{};
        };

        static constexpr float kUserOverrideIdleSeconds = 0.60F;

        static void Reset(Runtime& runtime) noexcept
        {
            runtime = {};
        }

        static void Step(
            Runtime& runtime,
            const AutoRefocusConfig& config,
            float sourceFrameError,
            bool targetValid,
            bool manualInput,
            float dtSeconds) noexcept
        {
            const float dt = std::clamp(dtSeconds, 0.0F, 0.10F);
            runtime.frameError = std::isfinite(sourceFrameError) ? std::max(0.0F, sourceFrameError) : 0.0F;

            if (!config.enabled || !targetValid) {
                runtime.active = false;
                runtime.waiting = false;
                runtime.hardTrigger = false;
                runtime.userOverride = false;
                runtime.outsideSeconds = 0.0F;
                runtime.userIdleSeconds = 0.0F;
                ApproachStrength(runtime, 0.0F, std::min(config.smoothTimeSeconds, 0.20F), dt);
                return;
            }

            // Manual steering is absolute authority. Re-Focus resumes only after
            // a short idle window, matching the existing TFC supervisor contract.
            if (manualInput) {
                runtime.userOverride = true;
                runtime.userIdleSeconds = 0.0F;
                runtime.active = false;
                runtime.waiting = false;
                runtime.hardTrigger = false;
                runtime.outsideSeconds = 0.0F;
                ApproachStrength(runtime, 0.0F, 0.12F, dt);
                return;
            }
            if (runtime.userOverride) {
                runtime.userIdleSeconds += dt;
                if (runtime.userIdleSeconds + 0.0001F < kUserOverrideIdleSeconds) {
                    ApproachStrength(runtime, 0.0F, 0.12F, dt);
                    return;
                }
                runtime.userOverride = false;
                runtime.userIdleSeconds = 0.0F;
            }

            const float soft = std::clamp(config.softFrameThreshold, 0.05F, 4.0F);
            const float configuredHard = std::max(soft, std::clamp(config.hardFrameThreshold, 0.05F, 8.0F));
            // A target beyond the actual frame edge must never wait on the user
            // configured threshold. This is the core Auto Re-Focus invariant.
            const float hard = std::min(configuredHard, 1.0F);
            const float release = std::min(soft, std::clamp(config.releaseFrameThreshold, 0.0F, 2.0F));
            const float delay = std::clamp(config.delaySeconds, 0.0F, 30.0F);

            if (runtime.active) {
                // Measure the uncorrected source. If the underlying camera once
                // again keeps the AIM safely framed, the render correction can
                // retire. Otherwise it remains authoritative; this is required
                // for persistent post-native Auto Rotation offsets.
                if (runtime.frameError <= release) {
                    runtime.active = false;
                    runtime.hardTrigger = false;
                    runtime.outsideSeconds = 0.0F;
                }
            } else if (runtime.frameError >= hard) {
                runtime.active = true;
                runtime.waiting = false;
                runtime.hardTrigger = true;
                runtime.outsideSeconds = delay;
            } else if (runtime.frameError >= soft) {
                runtime.outsideSeconds += dt;
                runtime.waiting = true;
                runtime.hardTrigger = false;
                if (runtime.outsideSeconds + 0.0001F >= delay) {
                    runtime.active = true;
                    runtime.waiting = false;
                }
            } else {
                runtime.waiting = false;
                runtime.hardTrigger = false;
                runtime.outsideSeconds = 0.0F;
            }

            const float targetStrength = runtime.active ? 1.0F : 0.0F;
            const float smooth = runtime.hardTrigger ?
                std::min(std::clamp(config.smoothTimeSeconds, 0.05F, 5.0F), 0.18F) :
                std::clamp(config.smoothTimeSeconds, 0.05F, 5.0F);
            ApproachStrength(runtime, targetStrength, smooth, dt);
        }

    private:
        static void ApproachStrength(Runtime& runtime, float target, float smoothSeconds, float dt) noexcept
        {
            if (dt <= 0.0F) return;
            const float smooth = std::max(0.01F, smoothSeconds);
            const float alpha = 1.0F - std::exp(-dt / smooth);
            runtime.strength += (target - runtime.strength) * alpha;
            if (std::abs(runtime.strength - target) < 0.0005F) runtime.strength = target;
            runtime.strength = std::clamp(runtime.strength, 0.0F, 1.0F);
        }
    };
}
