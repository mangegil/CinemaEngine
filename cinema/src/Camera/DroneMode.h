#pragma once

#include "Camera/CameraContracts.h"

namespace Cinema::Camera
{
    class DroneMode final
    {
    public:
        [[nodiscard]] bool Enter(const Cinema::Core::CameraPose& seed) noexcept;
        [[nodiscard]] Cinema::Core::CameraPose Tick(
            float dt, const FocusSample& focus, const CameraInputFrame& input, const CameraTuning& tuning) noexcept;
        void SetTracking(bool enabled) noexcept;
        [[nodiscard]] bool Tracking() const noexcept { return tracking_; }
        [[nodiscard]] Cinema::Core::CameraPose Exit() noexcept;
        [[nodiscard]] Cinema::Core::CameraPose CommitSurfaceFlowPose(
            const Cinema::Core::Vec3& safePosition,
            const Cinema::Core::Vec3& contactNormal) noexcept;
        [[nodiscard]] Cinema::Core::CameraPose ReconcileTranslationCollision() noexcept;
        void Reset() noexcept;
        [[nodiscard]] bool Active() const noexcept { return active_; }
        [[nodiscard]] Cinema::Core::CameraPose CurrentPose() const noexcept { return current_; }
        [[nodiscard]] float TargetYaw() const noexcept { return targetYaw_; }
        [[nodiscard]] float TargetPitch() const noexcept { return targetPitch_; }

    private:
        EulerPose state_{};
        Cinema::Core::CameraPose current_{};
        Cinema::Core::Vec3 moveVelocity_{};
        float targetYaw_{};
        float targetPitch_{};
        float dollyRemaining_{};
        Cinema::Core::Vec3 translationCheckpointPosition_{};
        Cinema::Core::Vec3 lastTrackAnchor_{};
        bool trackAnchorValid_{};
        bool tracking_{};
        bool translationCheckpointValid_{};
        bool active_{};
    };
}
