#pragma once

#include "Camera/CameraContracts.h"
#include "Camera/RenderRefocusPolicy.h"

#include <array>
#include <cstdint>

namespace RE { class NiQuaternion; class NiTransform; class ThirdPersonState; class PlayerCamera; class NiCamera; }

namespace Cinema::Skyrim
{
    class AnimCamMovementBridge final
    {
    public:
        static AnimCamMovementBridge& GetSingleton() noexcept;

        // BF25D+: valid only while ThirdPersonState is the active PlayerCamera
        // state. This bridge never mutates cameraRoot/NiCamera world pose.
        [[nodiscard]] bool SetMovementUnlocked(bool unlocked) noexcept;
        void ApplyCameraFrame(
            const Cinema::Camera::CameraInputFrame& input,
            const Cinema::Camera::CameraTuning& tuning,
            const Cinema::Camera::AutoMotionConfig& autoMotion,
            bool autoMotionMode,
            Cinema::Core::SceneEpoch sceneEpoch,
            float dtSeconds) noexcept;
        [[nodiscard]] Cinema::Camera::AutoMotionRuntimeSnapshot AutoMotionSnapshot() const noexcept { return autoSnapshot_; }
        void ResetAutoMotionRuntime() noexcept;
        [[nodiscard]] bool ApplyRenderedRoll(RE::NiQuaternion& rotation) const noexcept;
        // BF26D: final ThirdPerson render-surface Re-Focus. Called after native
        // ThirdPerson orientation and post-native Auto Rotation are composed.
        // This method may alter orientation only; translation is immutable.
        [[nodiscard]] bool ApplyRenderedRefocus(RE::NiTransform& transform, const RE::NiCamera& camera) noexcept;
        void Restore() noexcept;
        [[nodiscard]] bool Active() const noexcept { return active_; }
        [[nodiscard]] bool TranslationIntentActive() const noexcept { return translationIntentActive_; }

    private:
        struct AxisRuntime final
        {
            Cinema::Camera::AutoMotionDirection direction{ Cinema::Camera::AutoMotionDirection::Off };
            std::uint64_t commandRevision{};
            float center{};
            // BF26B logical Orbit coordinate. Orbit H/V may cross-couple into
            // native freeRotation yaw/pitch when Auto Rotation rolls the screen
            // basis, so limiter ownership cannot use the physical state directly.
            float logicalValue{};
            float elapsed{};
            bool stopped{};
            bool initialized{};
        };

        [[nodiscard]] bool CaptureAndEnable() noexcept;
        void ReconcileAutoMotionConfig(const Cinema::Camera::AutoMotionConfig& config) noexcept;
        void ApplyAutoMotion(
            const Cinema::Camera::AutoMotionConfig& config,
            const Cinema::Camera::CameraTuning& tuning,
            float dtSeconds,
            const Cinema::Camera::CameraInputFrame& input,
            RE::ThirdPersonState& state,
            RE::PlayerCamera& camera) noexcept;
        void RefreshAutoSnapshot() noexcept;
        void UpdateRefocusContext(
            const Cinema::Camera::AutoRefocusConfig& config,
            bool autoMotionMode,
            Cinema::Core::SceneEpoch sceneEpoch,
            const Cinema::Camera::CameraInputFrame& input,
            float dtSeconds) noexcept;

        bool captured_{};
        bool active_{};
        bool savedToggleAnimCam_{};
        bool savedFreeRotationEnabled_{};
        bool savedApplyOffsets_{};
        Cinema::Core::Vec3 savedExpectedOffset_{};
        Cinema::Core::Vec3 savedActualOffset_{};
        float savedTargetZoom_{};
        float savedCurrentZoom_{};
        float savedWorldFov_{};
        float manualRoll_{};
        float extendedZoomDepth_{};
        float autoMoveDepth_{};
        float autoLogSeconds_{};
        std::uint64_t autoRevision_{};
        std::array<AxisRuntime, 8> autoAxis_{};
        Cinema::Camera::AutoMotionRuntimeSnapshot autoSnapshot_{};

        Cinema::Camera::AutoRefocusConfig refocusConfig_{};
        Cinema::Camera::RenderRefocusPolicy::Runtime refocusRuntime_{};
        Cinema::Core::Vec3 refocusTargetWorld_{};
        float refocusDtSeconds_{};
        bool refocusTargetValid_{};
        bool refocusAutoMotionMode_{};
        bool refocusManualInput_{};
        bool translationIntentActive_{};
        std::uint64_t refocusRevision_{};
    };
}
