#pragma once

#include "Camera/CameraContracts.h"

namespace Cinema::Camera
{
    struct RadialNormalizationSnapshot final
    {
        float baseBefore{};
        float targetBefore{};
        float moveBefore{};
        float baseAfter{};
        float targetAfter{};
        float moveAfter{};
        float composedCurrent{};
        float composedTarget{};
        std::uint64_t count{};
    };

    struct AutoMotionAssistRequest final
    {
        AutoMotionAxis primaryAxis{ AutoMotionAxis::OrbitX };
        AutoMotionDirection primaryDirection{ AutoMotionDirection::Off };
        std::uint64_t sequence{};
        bool valid{};
    };

    struct AutoMotionAssistSnapshot final
    {
        AutoMotionAxis primaryAxis{ AutoMotionAxis::OrbitX };
        AutoMotionDirection primaryDirection{ AutoMotionDirection::Off };
        AutoMotionDirection helperDirection{ AutoMotionDirection::Off };
        float offset{};
        float targetOffset{};
        float elapsedSeconds{};
        std::uint64_t sequence{};
        bool requestPending{};
        bool active{};
        bool targetReached{};
    };

    class OrbitMode final
    {
    public:
        [[nodiscard]] bool Enter(const Cinema::Core::CameraPose& seed, const FocusSample& focus) noexcept;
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
        // Hard loading-door/teleport focus discontinuity; preserves lens,
        // orbit angles and ownership, but never interpolates between cells.
        [[nodiscard]] bool ReanchorDiscontinuousFocus(const FocusSample& focus) noexcept;
        void Reset() noexcept;

        [[nodiscard]] bool Active() const noexcept { return active_; }
        [[nodiscard]] Cinema::Core::CameraPose CurrentPose() const noexcept { return current_; }
        [[nodiscard]] float Yaw() const noexcept { return yaw_; }
        [[nodiscard]] float Pitch() const noexcept { return pitch_; }
        [[nodiscard]] float TargetYaw() const noexcept { return targetYaw_; }
        [[nodiscard]] float TargetPitch() const noexcept { return targetPitch_; }
        [[nodiscard]] float Distance() const noexcept { return distance_; }
        [[nodiscard]] float RequestedDistance() const noexcept { return targetDistance_; }
        [[nodiscard]] float AutoMoveOffset() const noexcept { return autoMoveOffset_; }
        [[nodiscard]] float AutoAssistMoveOffset() const noexcept { return autoAssistMoveOffset_; }
        [[nodiscard]] float ComposedMoveOffset() const noexcept { return autoMoveOffset_ + autoAssistMoveOffset_; }
        [[nodiscard]] float RefocusCorrectionHorizontal() const noexcept { return refocusPanHorizontal_; }
        [[nodiscard]] float RefocusCorrectionVertical() const noexcept { return refocusPanVertical_; }
        [[nodiscard]] float RefocusVisibilityYawCorrection() const noexcept { return refocusVisibilityYawOffset_; }
        [[nodiscard]] float RefocusVisibilityPitchCorrection() const noexcept { return refocusVisibilityPitchOffset_; }
        [[nodiscard]] Cinema::Core::Vec3 RefocusVisibilitySourcePosition() const noexcept;
        void SetRefocusVisibilityTargetWorld(float yaw, float pitch) noexcept;
        void ReleaseRefocusVisibilityTarget() noexcept;
        void ClearRefocusVisibilityImmediate() noexcept;
        [[nodiscard]] Cinema::Core::CameraPose CommitRefocusVisibilityCorrection() noexcept;
        void SetRefocusVisibilityAutoMotionHold(bool hold) noexcept { refocusVisibilityHoldAutoMotion_ = hold; }
        [[nodiscard]] bool RefocusVisibilityAutoMotionHeld() const noexcept { return refocusVisibilityHoldAutoMotion_; }
        void SetRefocusVisibilityUserOverride(bool active) noexcept
        {
            if (active && !refocusVisibilityUserOverride_) {
                refocusVisibilityYawVelocity_ = 0.0F;
                refocusVisibilityPitchVelocity_ = 0.0F;
            }
            refocusVisibilityUserOverride_ = active;
        }
        [[nodiscard]] bool RefocusVisibilityUserOverride() const noexcept { return refocusVisibilityUserOverride_; }
        [[nodiscard]] Cinema::Core::CameraPose CommitRefocusEmergencyPose(
            const Cinema::Core::Vec3& safePosition,
            float renderedFov) noexcept;
        [[nodiscard]] float ZoomOwnedSafeDistance(float composedSafeDistance) const noexcept;
        [[nodiscard]] float PanHorizontal() const noexcept { return panHorizontal_; }
        [[nodiscard]] float PanVertical() const noexcept { return panVertical_; }
        [[nodiscard]] Cinema::Core::Vec3 SmoothedFocus() const noexcept;
        [[nodiscard]] Cinema::Core::Vec3 CollisionAnchor() const noexcept { return collisionAnchor_; }
        [[nodiscard]] AutoMotionRuntimeSnapshot AutoMotionSnapshot() const noexcept;
        [[nodiscard]] bool BounceEscapeActive() const noexcept { return bounceEscape_.active; }
        void NotifyCollision(bool collided, bool autoAssistEligible = false) noexcept;
        [[nodiscard]] AutoMotionAssistRequest AutoMotionAssistRequestState() const noexcept;
        [[nodiscard]] AutoMotionAssistSnapshot AutoMotionAssistState() const noexcept;
        [[nodiscard]] bool BeginAutoMoveAssist(
            const AutoMotionAssistRequest& request,
            AutoMotionDirection helperDirection,
            float targetComposedRadius) noexcept;
        void CompleteAutoMotionAssist(bool bouncePrimary) noexcept;
        void CancelAutoMotionAssistPreservePose() noexcept;
        [[nodiscard]] bool AutoZoomCollisionProbeRequired(const AutoMotionAxisConfig& config) const noexcept;
        [[nodiscard]] Cinema::Core::CameraPose ResolveAutoZoomCollision(
            const AutoMotionAxisConfig& config,
            float safeDistance,
            float renderedFov) noexcept;
        [[nodiscard]] bool ConsumeAutoZoomAimBoundaryEdge() noexcept;
        [[nodiscard]] bool AutoMoveCollisionProbeRequired(const AutoMotionAxisConfig& config) const noexcept;
        [[nodiscard]] Cinema::Core::Vec3 AutoMoveProbeStart() const noexcept { return autoMoveProbeStart_; }
        [[nodiscard]] bool AutoMoveProbeValid() const noexcept { return autoMoveProbeValid_; }
        [[nodiscard]] bool ConsumeAutoMoveAimBoundaryEdge() noexcept;
        [[nodiscard]] bool ConsumeRadialNormalization(RadialNormalizationSnapshot& out) noexcept;
        void RebaseAutoMoveForOrbitHandoff() noexcept;
        void ResolveAutoMoveCollisionBoundary(const AutoMotionAxisConfig& config) noexcept;
        [[nodiscard]] Cinema::Core::CameraPose CommitAutoMoveCollisionPose(
            const Cinema::Core::Vec3& safePosition,
            float renderedFov) noexcept;
        [[nodiscard]] Cinema::Core::CameraPose CommitSurfaceFlowPose(
            const Cinema::Core::Vec3& safePosition,
            float renderedFov) noexcept;
        void SetSurfaceFlowOwnership(bool active) noexcept { surfaceFlowOwned_ = active; }
        [[nodiscard]] Cinema::Core::CameraPose ReconcileMotionCollision(float renderedFov) noexcept;

    private:
        struct AutoAxisRuntime final
        {
            AutoMotionDirection requestedSeen{ AutoMotionDirection::Off };
            AutoMotionDirection direction{ AutoMotionDirection::Off };
            std::uint32_t commandRevisionSeen{};
            float center{};
            float elapsedSeconds{};
            bool initialized{};
            bool stopped{};
        };


        struct AutoMotionAssistRuntime final
        {
            AutoMotionAxis primaryAxis{ AutoMotionAxis::OrbitX };
            AutoMotionDirection primaryDirection{ AutoMotionDirection::Off };
            AutoMotionDirection helperDirection{ AutoMotionDirection::Off };
            float targetOffset{};
            float elapsedSeconds{};
            std::uint64_t sequence{};
            bool requestPending{};
            bool active{};
            bool targetReached{};
        };

        struct BounceEscapeRuntime final
        {
            float yawOffset{};
            float pitchOffset{};
            float panHorizontal{};
            float panVertical{};
            float contactSeconds{};
            float phase{};
            bool active{};
        };

        struct TranslationCheckpoint final
        {
            float yaw{};
            float pitch{};
            float targetYaw{};
            float targetPitch{};
            float yawVelocity{};
            float pitchVelocity{};
            float distance{ 180.0F };
            float targetDistance{ 180.0F };
            float distanceVelocity{};
            float panHorizontal{};
            float panVertical{};
            float autoYawOffset{};
            float autoPitchOffset{};
            float autoOrbitLogicalX{};
            float autoOrbitLogicalY{};
            float autoPanHorizontal{};
            float autoPanVertical{};
            float autoMoveOffset{};
            float autoAssistMoveOffset{};
            float refocusPanHorizontal{};
            float refocusPanVertical{};
            float refocusPanHorizontalVelocity{};
            float refocusPanVerticalVelocity{};
            float refocusVisibilityYawOffset{};
            float refocusVisibilityPitchOffset{};
            float refocusVisibilityYawVelocity{};
            float refocusVisibilityPitchVelocity{};
            float refocusVisibilityTargetWorldYaw{};
            float refocusVisibilityTargetWorldPitch{};
            bool refocusVisibilityTargetValid{};
            Cinema::Core::SceneEpoch sceneEpoch{};
            bool valid{};
        };

        [[nodiscard]] Cinema::Core::CameraPose Solve(
            const Cinema::Core::Vec3& stableFocus,
            Cinema::Core::SceneEpoch sceneEpoch,
            float fov,
            bool pitchCorrectionActive = false) const noexcept;
        void AdvanceAutoAxis(
            AutoMotionAxis axis,
            const AutoMotionAxisConfig& config,
            AutoAxisRuntime& runtime,
            float speed,
            float dt,
            float& value,
            bool collisionHit,
            bool autoAssistEligibleCollision) noexcept;
        void AdvanceAutoZoom(
            const AutoMotionAxisConfig& config,
            AutoAxisRuntime& runtime,
            float speed,
            float dt) noexcept;
        void AdvanceAutoFov(
            const AutoMotionAxisConfig& config,
            AutoAxisRuntime& runtime,
            float speed,
            float dt,
            float& fov) noexcept;
        void AdvanceAutoMove(
            const AutoMotionAxisConfig& config,
            AutoAxisRuntime& runtime,
            float speed,
            float dt) noexcept;
        void AdvanceAutoMoveAssist(float speed, float dt) noexcept;
        void FoldAutoMotionAssistIntoBase() noexcept;
        void BounceAutoMotionAssistPrimary() noexcept;
        [[nodiscard]] AutoAxisRuntime* AutoAxisRuntimeFor(AutoMotionAxis axis) noexcept;
        void AdvanceAutoRefocus(
            const AutoRefocusConfig& config,
            float dt,
            float renderedFov) noexcept;
        void AdvanceRefocusVisibility(
            const AutoRefocusConfig& config,
            float dt) noexcept;
        [[nodiscard]] Cinema::Core::CameraPose ApplyAutoMoveTranslation(
            Cinema::Core::CameraPose pose,
            float offset) const noexcept;
        void SaveTranslationCheckpoint(Cinema::Core::SceneEpoch sceneEpoch) noexcept;
        void RestoreTranslationCheckpoint() noexcept;
        [[nodiscard]] std::uint8_t SelectCollisionResponseAxis(
            const AutoMotionConfig& autoMotion,
            const CameraTuning& tuning,
            float dt) const noexcept;
        [[nodiscard]] bool HasCollisionBounce(const AutoMotionConfig& autoMotion) const noexcept;
        void ApplyBounceEscape(const AutoMotionConfig& autoMotion, float dt) noexcept;
        void CommitBounceEscape() noexcept;
        void ResetBounceEscape() noexcept;
        void NormalizeRadialDecomposition() noexcept;

        float yaw_{};
        float pitch_{};
        float targetYaw_{};
        float targetPitch_{};
        float yawVelocity_{};
        float pitchVelocity_{};
        float distance_{ 180.0F };
        float targetDistance_{ 180.0F };
        float distanceVelocity_{};
        Cinema::Core::Vec3 smoothedRootCenter_{};
        Cinema::Core::Vec3 rootCenterVelocity_{};
        Cinema::Core::Vec3 smoothedNodeOffset_{};
        Cinema::Core::Vec3 nodeOffsetVelocity_{};
        float panHorizontal_{};
        float panVertical_{};
        float roll_{};
        mutable Cinema::Core::Vec3 collisionAnchor_{};

        // Auto Motion is additive. Manual Orbit/Pan/Roll owns the base values
        // above; automatic motion owns these offsets so user input can reframe
        // the shot without fighting or snapping the automation trajectory.
        float autoYawOffset_{};
        float autoPitchOffset_{};
        // BF26B: Orbit X/Y limiter/runtime coordinates remain independent from
        // the actual spherical yaw/pitch offsets. The latter may cross-couple
        // when Auto Rotation has rolled the rendered screen basis.
        float autoOrbitLogicalX_{};
        float autoOrbitLogicalY_{};
        float autoPanHorizontal_{};
        float autoPanVertical_{};
        float autoRollOffset_{};
        AutoAxisRuntime autoOrbitX_{};
        AutoAxisRuntime autoOrbitY_{};
        AutoAxisRuntime autoPanX_{};
        AutoAxisRuntime autoPanY_{};
        AutoAxisRuntime autoRoll_{};
        AutoAxisRuntime autoZoom_{};
        AutoAxisRuntime autoFov_{};
        AutoAxisRuntime autoMove_{};
        float autoMoveOffset_{};
        float autoAssistMoveOffset_{};
        AutoMotionAssistRuntime autoAssist_{};
        float autoAssistCooldownSeconds_{};
        Cinema::Core::Vec3 autoMoveProbeStart_{};
        bool autoMoveProbeValid_{};
        std::uint64_t autoMotionRevision_{};
        RadialNormalizationSnapshot radialNormalization_{};
        bool radialNormalizationPending_{};
        bool collisionHitPending_{};
        bool collisionAssistEligiblePending_{};
        bool collisionHitLast_{};
        bool autoZoomAimBoundaryEdge_{};
        bool autoMoveAimBoundaryEdge_{};
        float refocusPanHorizontal_{};
        float refocusPanVertical_{};
        float refocusPanHorizontalVelocity_{};
        float refocusPanVerticalVelocity_{};
        float refocusOutsideSeconds_{};
        float refocusFrameError_{};
        bool refocusActive_{};
        bool refocusWaiting_{};
        bool refocusHardTrigger_{};
        // C12A visibility recovery owns additive world-space Orbit corrections.
        // It never rewrites manual/Auto Orbit source state and is folded only on
        // Auto Motion -> Orbit handoff.
        float refocusVisibilityYawOffset_{};
        float refocusVisibilityPitchOffset_{};
        float refocusVisibilityYawVelocity_{};
        float refocusVisibilityPitchVelocity_{};
        float refocusVisibilityTargetWorldYaw_{};
        float refocusVisibilityTargetWorldPitch_{};
        bool refocusVisibilityTargetValid_{};
        bool refocusVisibilityHoldAutoMotion_{};
        bool refocusVisibilityUserOverride_{};
        bool surfaceFlowOwned_{};
        BounceEscapeRuntime bounceEscape_{};
        TranslationCheckpoint translationCheckpoint_{};

        Cinema::Core::CameraPose current_{};
        bool active_{};
    };
}
