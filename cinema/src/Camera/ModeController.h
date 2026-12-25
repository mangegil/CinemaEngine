#pragma once

#include "Camera/DroneMode.h"
#include "Camera/OrbitMode.h"

namespace Cinema::Camera
{
    class ModeController final
    {
    public:
        [[nodiscard]] bool EnterOrbit(const Cinema::Core::CameraPose& seed, const FocusSample& focus) noexcept;
        [[nodiscard]] bool EnterDrone(const Cinema::Core::CameraPose& seed) noexcept;
        [[nodiscard]] bool EnterAutoMotion(const Cinema::Core::CameraPose& seed, const FocusSample& focus) noexcept;
        void SetDroneTracking(bool enabled) noexcept;
        [[nodiscard]] bool DroneTracking() const noexcept { return droneTracking_; }
        void SetOrbitAutoRotation(AutoMotionDirection x, AutoMotionDirection y) noexcept
        {
            orbitAutoX_ = x;
            orbitAutoY_ = y;
        }
        [[nodiscard]] Cinema::Core::CameraPose Tick(
            float dt,
            const FocusSample& focus,
            const CameraInputFrame& input,
            const CameraTuning& tuning,
            bool autoOrbit) noexcept;
        [[nodiscard]] Cinema::Core::CameraPose Tick(
            float dt,
            const FocusSample& focus,
            const CameraInputFrame& input,
            const CameraTuning& tuning,
            const AutoMotionConfig& autoMotion) noexcept;
        [[nodiscard]] Cinema::Core::CameraPose Exit() noexcept;
        [[nodiscard]] bool ReanchorDiscontinuousFocus(const FocusSample& focus) noexcept;
        void Reset() noexcept;

        [[nodiscard]] CameraModeKind Mode() const noexcept { return mode_; }
        [[nodiscard]] bool Active() const noexcept { return active_; }
        [[nodiscard]] Cinema::Core::CameraPose CurrentPose() const noexcept { return current_; }
        [[nodiscard]] AutoMotionRuntimeSnapshot AutoMotionSnapshot() const noexcept { return orbit_.AutoMotionSnapshot(); }
        [[nodiscard]] bool AutoMotionExecutionActive() const noexcept
        {
            return active_ && autoMotionOverlayActive_ &&
                (mode_ == CameraModeKind::Orbit || mode_ == CameraModeKind::AutoMotion) && orbit_.Active();
        }
        [[nodiscard]] bool BounceEscapeActive() const noexcept { return AutoMotionExecutionActive() && orbit_.BounceEscapeActive(); }
        [[nodiscard]] Cinema::Core::Vec3 CollisionAnchor() const noexcept { return orbit_.CollisionAnchor(); }
        [[nodiscard]] float RequestedOrbitDistance() const noexcept { return orbit_.RequestedDistance(); }
        [[nodiscard]] float CurrentOrbitDistance() const noexcept { return orbit_.Distance(); }
        [[nodiscard]] float AutoMoveOffset() const noexcept { return orbit_.AutoMoveOffset(); }
        [[nodiscard]] float RefocusCorrectionHorizontal() const noexcept { return orbit_.RefocusCorrectionHorizontal(); }
        [[nodiscard]] float RefocusCorrectionVertical() const noexcept { return orbit_.RefocusCorrectionVertical(); }
        [[nodiscard]] float RefocusVisibilityYawCorrection() const noexcept { return orbit_.RefocusVisibilityYawCorrection(); }
        [[nodiscard]] float RefocusVisibilityPitchCorrection() const noexcept { return orbit_.RefocusVisibilityPitchCorrection(); }
        [[nodiscard]] Cinema::Core::Vec3 RefocusVisibilitySourcePosition() const noexcept { return orbit_.RefocusVisibilitySourcePosition(); }
        void SetRefocusVisibilityTargetWorld(float yaw, float pitch) noexcept { if (AutoMotionExecutionActive()) orbit_.SetRefocusVisibilityTargetWorld(yaw, pitch); }
        void ReleaseRefocusVisibilityTarget() noexcept { if (active_ && orbit_.Active()) orbit_.ReleaseRefocusVisibilityTarget(); }
        void ClearRefocusVisibilityImmediate() noexcept { if (orbit_.Active()) orbit_.ClearRefocusVisibilityImmediate(); }
        [[nodiscard]] Cinema::Core::CameraPose CommitRefocusVisibilityCorrection() noexcept { return orbit_.Active() ? orbit_.CommitRefocusVisibilityCorrection() : Cinema::Core::CameraPose{}; }
        void SetRefocusVisibilityAutoMotionHold(bool hold) noexcept { if (orbit_.Active()) orbit_.SetRefocusVisibilityAutoMotionHold(hold); }
        [[nodiscard]] bool RefocusVisibilityAutoMotionHeld() const noexcept { return orbit_.Active() && orbit_.RefocusVisibilityAutoMotionHeld(); }
        void SetRefocusVisibilityUserOverride(bool active) noexcept { if (orbit_.Active()) orbit_.SetRefocusVisibilityUserOverride(active); }
        [[nodiscard]] bool RefocusVisibilityUserOverride() const noexcept { return orbit_.Active() && orbit_.RefocusVisibilityUserOverride(); }
        [[nodiscard]] Cinema::Core::CameraPose CommitRefocusEmergencyPose(
            const Cinema::Core::Vec3& safePosition,
            float renderedFov) noexcept;
        [[nodiscard]] Cinema::Core::Vec3 SmoothedFocus() const noexcept { return orbit_.SmoothedFocus(); }
        [[nodiscard]] float ZoomOwnedSafeDistance(float composedSafeDistance) const noexcept { return orbit_.ZoomOwnedSafeDistance(composedSafeDistance); }
        [[nodiscard]] bool AutoZoomCollisionProbeRequired(const AutoMotionAxisConfig& config) const noexcept;
        [[nodiscard]] Cinema::Core::CameraPose ResolveAutoZoomCollision(
            const AutoMotionAxisConfig& config,
            float safeDistance,
            float renderedFov) noexcept;
        [[nodiscard]] bool ConsumeAutoZoomAimBoundaryEdge() noexcept;
        [[nodiscard]] bool AutoMoveCollisionProbeRequired(const AutoMotionAxisConfig& config) const noexcept;
        [[nodiscard]] Cinema::Core::Vec3 AutoMoveProbeStart() const noexcept { return orbit_.AutoMoveProbeStart(); }
        [[nodiscard]] bool AutoMoveProbeValid() const noexcept { return orbit_.AutoMoveProbeValid(); }
        [[nodiscard]] bool ConsumeAutoMoveAimBoundaryEdge() noexcept;
        [[nodiscard]] bool ConsumeRadialNormalization(RadialNormalizationSnapshot& out) noexcept
        {
            return active_ && orbit_.Active() && orbit_.ConsumeRadialNormalization(out);
        }
        void ResolveAutoMoveCollisionBoundary(const AutoMotionAxisConfig& config) noexcept;
        [[nodiscard]] Cinema::Core::CameraPose CommitAutoMoveCollisionPose(
            const Cinema::Core::Vec3& safePosition,
            float renderedFov) noexcept;
        [[nodiscard]] Cinema::Core::CameraPose CommitSurfaceFlowPose(
            const Cinema::Core::Vec3& safePosition,
            const Cinema::Core::Vec3& contactNormal,
            float renderedFov) noexcept;
        void SetSurfaceFlowOwnership(bool active) noexcept;
        [[nodiscard]] Cinema::Core::CameraPose ReconcileMotionCollision(float renderedFov) noexcept;
        [[nodiscard]] AutoMotionAssistRequest AutoMotionAssistRequestState() const noexcept { return orbit_.AutoMotionAssistRequestState(); }
        [[nodiscard]] AutoMotionAssistSnapshot AutoMotionAssistState() const noexcept { return orbit_.AutoMotionAssistState(); }
        [[nodiscard]] bool BeginAutoMoveAssist(
            const AutoMotionAssistRequest& request,
            AutoMotionDirection helperDirection,
            float targetComposedRadius) noexcept
        {
            return AutoMotionExecutionActive() &&
                orbit_.BeginAutoMoveAssist(request, helperDirection, targetComposedRadius);
        }
        void CompleteAutoMotionAssist(bool bouncePrimary) noexcept
        {
            if (AutoMotionExecutionActive()) orbit_.CompleteAutoMotionAssist(bouncePrimary);
        }
        void CancelAutoMotionAssistPreservePose() noexcept
        {
            if (AutoMotionExecutionActive()) orbit_.CancelAutoMotionAssistPreservePose();
        }
        void NotifyCollision(bool collided, bool autoAssistEligible = false) noexcept;

    private:
        OrbitMode orbit_{};
        DroneMode drone_{};
        AutoMotionDirection orbitAutoX_{ AutoMotionDirection::Off };
        AutoMotionDirection orbitAutoY_{ AutoMotionDirection::Off };
        bool droneTracking_{};
        bool autoMotionOverlayActive_{};
        CameraModeKind mode_{ CameraModeKind::Orbit };
        Cinema::Core::CameraPose current_{};
        bool active_{};
    };
}
