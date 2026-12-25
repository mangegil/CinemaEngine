#pragma once

#include "Camera/CameraContracts.h"

#include <cstdint>

namespace Cinema::Skyrim
{
    class ThirdPersonRollHook final
    {
    public:
        [[nodiscard]] static bool Install() noexcept;
        [[nodiscard]] static bool IsInstalled() noexcept;

        // BF25M: Auto Rotation is camera-local orientation, not Orbit/revolution.
        // FreeCamera composes this onto GetRotation; ThirdPerson composes it only
        // onto the final live NiCamera render orientation after native update.
        // Neither path writes camera translation.
        static void SetAutoRotationRenderEnabled(bool enabled) noexcept;
        struct AutoRotationRuntimeSnapshot final
        {
            Cinema::Camera::AutoMotionDirection horizontal{ Cinema::Camera::AutoMotionDirection::Off };
            Cinema::Camera::AutoMotionDirection vertical{ Cinema::Camera::AutoMotionDirection::Off };
            bool horizontalStopped{};
            bool verticalStopped{};
            std::uint64_t revision{};
        };

        static void TickAutoRotation(
            const Cinema::Camera::AutoMotionAxisConfig& horizontal,
            const Cinema::Camera::AutoMotionAxisConfig& vertical,
            float radiansPerSecond,
            float dtSeconds,
            bool integrate) noexcept;
        [[nodiscard]] static AutoRotationRuntimeSnapshot AutoRotationSnapshot() noexcept;
        struct AutoRotationAnglesSnapshot final
        {
            float yaw{};
            float pitch{};
            bool renderEnabled{};
        };
        [[nodiscard]] static AutoRotationAnglesSnapshot AutoRotationAngles() noexcept;

        // HF14A19R14 Player POV body presentation. Prepare captures the pre-
        // FirstPerson third-person root plus body Biped render-object visibility.
        // Enable arms the post-native FirstPerson Update hook; Clear restores only
        // Cinema-owned render state. Native camera and gameplay input remain frozen.
        [[nodiscard]] static bool PrepareFirstPersonBodyBridge() noexcept;
        static void SetFirstPersonBodyBridgeEnabled(bool enabled) noexcept;
        static void ClearFirstPersonBodyBridge() noexcept;

        // HF14A19R21: Cinema POV is physically ThirdPerson. Skyrim owns the
        // canonical body/skeleton/animation stack. Cinema derives a stable
        // Head-local optical point from NPCEyeBone (Head fallback) and composes
        // final camera orientation from Skyrim's native ThirdPerson look state;
        // the chase-camera aim rotation is explicitly rejected.
        [[nodiscard]] static bool PreparePlayerPovEyeCamera() noexcept;
        static void SetPlayerPovEyeCameraEnabled(bool enabled) noexcept;
        static void ClearPlayerPovEyeCamera() noexcept;

        // HF14A19R28: Player POV remains physically ThirdPerson. Q/E roll and
        // optional POV headtrack are final render-only additions composed after
        // R27 native yaw/pitch authority. Neither API mutates Actor facing,
        // movement vectors, skeleton state, or native ThirdPerson rotation.
        static void SetPlayerPovRenderRoll(float roll) noexcept;
        static void ClearPlayerPovRenderRoll() noexcept;
        static void SetPlayerPovHeadtrackTarget(float x, float y, float z, bool enabled) noexcept;
        static void ClearPlayerPovHeadtrackTarget() noexcept;

        // HF14A19R8 Player POV keeps Skyrim-native yaw/pitch and layers additive
        // Cinema roll. FirstPerson translation is separately aligned to the live
        // third-person eye anchor so the visible neck-down body shares one origin.
        static void SetFirstPersonPovOrientation(float yaw, float pitch, float roll, bool enabled) noexcept;
        static void ClearFirstPersonPovOrientation() noexcept;

        // Finite render-only continuity bridge for the required TFC -> native
        // ThirdPerson locomotion handoff. It retires automatically after 300 ms
        // and never becomes permanent camera-pose ownership.
        static void BeginThirdPersonHandoff() noexcept;
        static void CancelThirdPersonHandoff() noexcept;

        // HF14A19R31: diagnostic-only movement hitch probe. Opposite-key
        // reversals arm logging only; no camera, movement, Actor, or POV state
        // is mutated. The input mask mirrors Cinema-observed native cardinal
        // edges so per-frame ThirdPerson telemetry can correlate physical intent.
        static void NotifyGameplayMovementReversal() noexcept;
        static void PublishGameplayMovementDiagnosticInputMask(std::uint8_t mask) noexcept;
        static void ClearGameplayMovementDiagnostic() noexcept;

        static void ResetAutoRotation() noexcept;
    };
}
