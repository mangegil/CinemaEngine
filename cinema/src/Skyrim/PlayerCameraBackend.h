#pragma once

#include "Camera/ModeController.h"
#include "Camera/CameraAuthorityPolicy.h"
#include "Cinema/Core/Identity.h"
#include "Skyrim/CameraCollisionPolicy.h"

namespace RE { class FreeCameraState; class NiPoint3; class NiQuaternion; }

namespace Cinema::Skyrim
{
    class PlayerCameraBackend final
    {
    public:
        static PlayerCameraBackend& GetSingleton() noexcept;
        void AcquireWriter(const Cinema::Core::Identity& identity) noexcept;
        void RevokeWriter() noexcept;
        void PrimeResumeSeed(const Cinema::Core::CameraPose& pose) noexcept;
        // HF14A4: cinematic Muse POV stays on Cinema TFC. It never enters
        // native Player first-person, so Player visibility/state are untouched.
        void SetMusePovPose(const Cinema::Core::CameraPose& pose) noexcept;
        void ClearMusePovPose() noexcept;
        [[nodiscard]] bool MusePovActive() const noexcept { return musePovActive_; }
        void SetRequestedMode(Cinema::Camera::CameraModeKind mode) noexcept { requestedMode_ = mode; }
        void SetAutoOrbit(bool enabled) noexcept
        {
            autoMotion_.orbitX.direction = enabled ? Cinema::Camera::AutoMotionDirection::Positive : Cinema::Camera::AutoMotionDirection::Off;
            autoMotion_.orbitX.limiter = Cinema::Camera::AutoMotionLimiter::Off;
        }
        void SetAutoMotion(const Cinema::Camera::AutoMotionConfig& config) noexcept { autoMotion_ = config; }
        void SetOrbitAutoRotation(Cinema::Camera::AutoMotionDirection x, Cinema::Camera::AutoMotionDirection y) noexcept
        {
            modes_.SetOrbitAutoRotation(x, y);
        }
        void SetDroneTracking(bool enabled) noexcept { modes_.SetDroneTracking(enabled); }
        [[nodiscard]] Cinema::Camera::AutoMotionRuntimeSnapshot AutoMotionSnapshot() const noexcept;
        void SetFrameInput(const Cinema::Camera::CameraInputFrame& input, const Cinema::Camera::CameraTuning& tuning) noexcept;
        void TickRealtime(float dt) noexcept;
        void BeforeUpdate(RE::FreeCameraState* state) noexcept;
        void AfterUpdate(RE::FreeCameraState* state, float dt) noexcept;
        [[nodiscard]] bool OverrideRotation(RE::FreeCameraState* state, RE::NiQuaternion& rotation) noexcept;
        [[nodiscard]] bool OverrideTranslation(RE::FreeCameraState* state, RE::NiPoint3& translation) noexcept;
        void OnNativeEnd(RE::FreeCameraState*) noexcept;
        [[nodiscard]] bool WriterActive() const noexcept { return writerActive_; }
        [[nodiscard]] Cinema::Camera::CameraModeKind Mode() const noexcept { return appliedMode_; }
        [[nodiscard]] Cinema::Core::CameraPose CommittedPose() const noexcept { return committed_; }
        [[nodiscard]] Cinema::Core::Identity WriterIdentity() const noexcept {return writerActive_?identity_:Cinema::Core::Identity{};}
        [[nodiscard]] std::uint64_t WriterToken() const noexcept { return writerActive_ ? identity_.writerEpoch : 0; }

    private:
        [[nodiscard]] bool IdentityCurrent() const noexcept;
        [[nodiscard]] bool BuildSeed(RE::FreeCameraState* state, const Cinema::Camera::FocusSample& focus, Cinema::Core::CameraPose& seed) noexcept;
        [[nodiscard]] bool EnsureMode(RE::FreeCameraState* state, const Cinema::Camera::FocusSample& focus) noexcept;
        struct CollisionProbeResult final
        {
            bool hit{};
            float safeDistance{};
            float hitDistance{};
            std::int32_t layer{};
            Cinema::Core::Vec3 normal{};
        };

        struct SurfaceCorridorResult final
        {
            Cinema::Core::Vec3 direction{};
            float lookAhead{};
            float firstAvailable{};
            float firstClearRatio{};
            float resumeClearRatio{};
            float radialClearRatio{};
            float score{};
            std::uint32_t candidateIndex{};
            bool found{};
        };

        struct AutoMoveAssistPlan final
        {
            Cinema::Camera::AutoMotionDirection helperDirection{ Cinema::Camera::AutoMotionDirection::Off };
            float targetRadius{};
            float probeDistance{};
            float tangentClearRatio{};
            float radialClearRatio{};
            float score{};
            bool found{};
        };

        struct SurfaceFlowResult final
        {
            Cinema::Core::CameraPose pose{};
            Cinema::Core::Vec3 normal{};
            Cinema::Core::Vec3 flowDirection{};
            std::uint32_t iterations{};
            std::uint32_t corridorCandidate{};
            float corridorLookAhead{};
            float corridorResumeRatio{};
            float corridorScore{};
            bool moved{};
            bool deflected{};
            bool corridorPlanned{};
            bool trapped{};
        };

        enum class RefocusVisibilityState : std::uint8_t
        {
            Visible = 0,
            OccludedPending,
            Searching,
            Recovering,
            ClearLock,
            Releasing
        };

        struct VisibilityProbeResult final
        {
            std::uint8_t clearRays{};
            std::uint8_t totalRays{};
            std::int32_t blockerLayer{};
            float nearestBlockerDistance{};
        };

        struct ParticipantClearanceResult final
        {
            bool intruded{};
            bool authoritative{};
            std::uint32_t actorFormId{};
            float cameraDistance{};
            float requiredDistance{};
        };

        enum class RefocusRecoveryKind : std::uint8_t
        {
            Smooth = 0,
            LastKnownGood,
            EnvironmentAngle,
            AlternateHemisphere,
            AbsoluteGrid
        };

        struct VisibilitySearchResult final
        {
            Cinema::Core::Vec3 position{};
            float yaw{};
            float pitch{};
            float score{};
            float radius{};
            std::uint8_t clearRays{};
            std::uint8_t clearanceRays{};
            std::uint8_t localClearRays{};
            std::uint8_t tier{};
            RefocusRecoveryKind kind{ RefocusRecoveryKind::Smooth };
            bool emergency{};
            bool radialFitted{};
            bool finalValidated{};
            bool found{};
        };

        [[nodiscard]] CollisionProbeResult ProbeCameraCollision(
            const Cinema::Core::Vec3& anchor,
            const Cinema::Core::CameraPose& candidate,
            bool participantAnchored,
            bool ignoreGlobalToggle = false,
            bool quiet = false) noexcept;
        [[nodiscard]] SurfaceCorridorResult FindSurfaceCornerCorridor(
            const Cinema::Core::Vec3& current,
            const Cinema::Core::Vec3& desired,
            const Cinema::Core::Vec3& hitNormal,
            const Cinema::Core::Vec3& preferred,
            bool ignoreGlobalToggle) noexcept;
        [[nodiscard]] SurfaceCorridorResult FindRadialSurfaceCorridor(
            const Cinema::Core::Vec3& anchor,
            const Cinema::Core::Vec3& current,
            const Cinema::Core::Vec3& tangentialIntent,
            const Cinema::Core::Vec3& hitNormal,
            const Cinema::Core::Vec3& preferred,
            bool ignoreGlobalToggle) noexcept;
        [[nodiscard]] AutoMoveAssistPlan FindOrbitMoveAssist(
            const Cinema::Core::Vec3& anchor,
            const Cinema::Core::Vec3& current,
            const Cinema::Core::Vec3& tangentialIntent,
            float startRadius,
            float wallSafeRadius) noexcept;
        [[nodiscard]] SurfaceFlowResult ResolveMotionSurfaceFlow(
            const Cinema::Core::CameraPose& logicalBefore,
            const Cinema::Core::CameraPose& attempted,
            const CollisionProbeResult& initialProbe,
            bool ignoreGlobalToggle = false,
            bool allowCorridorNavigation = true) noexcept;
        [[nodiscard]] VisibilityProbeResult ProbeFocusVisibility(
            const Cinema::Core::Vec3& cameraPosition,
            const Cinema::Core::Vec3& focusPoint,
            float apertureRadius,
            bool centerOnly = false) noexcept;
        [[nodiscard]] VisibilityProbeResult ProbeCameraSphereClearance(
            const Cinema::Core::Vec3& anchor,
            const Cinema::Core::Vec3& cameraPosition) noexcept;
        [[nodiscard]] VisibilityProbeResult ProbeLocalCameraOccupancy(
            const Cinema::Core::Vec3& cameraPosition) noexcept;
        [[nodiscard]] ParticipantClearanceResult ProbeParticipantClearance(
            const Cinema::Core::Vec3& cameraPosition,
            const Cinema::Camera::FocusSample& focus) noexcept;
        [[nodiscard]] VisibilitySearchResult FindRefocusVisibilityCorridor(
            const Cinema::Camera::FocusSample& focus,
            const Cinema::Core::CameraPose& candidate,
            std::uint8_t tier) noexcept;
        [[nodiscard]] VisibilitySearchResult FindRefocusEmergencyPose(
            const Cinema::Camera::FocusSample& focus,
            const Cinema::Core::CameraPose& candidate) noexcept;
        [[nodiscard]] bool ValidateRefocusRecoveryPose(
            const Cinema::Core::Vec3& anchor,
            const Cinema::Core::Vec3& focusPoint,
            const Cinema::Camera::FocusSample& focus,
            const Cinema::Core::CameraPose& sourcePose,
            VisibilitySearchResult& result,
            bool allowRadialFit) noexcept;
        void UpdateRefocusVisibility(
            float dt,
            const Cinema::Camera::FocusSample& focus,
            Cinema::Core::CameraPose& candidate,
            bool manualInputActive) noexcept;
        void ResetRefocusVisibility() noexcept;
        void ApplyRadialCollisionDistance(
            const Cinema::Core::Vec3& anchor,
            const CollisionProbeResult& probe,
            float dt,
            Cinema::Core::CameraPose& candidate) noexcept;
        void ResetCollisionResponse() noexcept;
        void ApplyState(RE::FreeCameraState* state) noexcept;
        void RestoreNativeInput() noexcept;
        void RestoreFov() noexcept;

        Cinema::Core::Identity identity_{};
        Cinema::Camera::ModeController modes_{};
        Cinema::Core::CameraPose committed_{};
        Cinema::Core::CameraPose resumeSeed_{};
        Cinema::Core::CameraPose musePovPose_{};
        bool musePovActive_{};
        Cinema::Camera::CameraInputFrame input_{};
        Cinema::Camera::CameraTuning tuning_{};
        Cinema::Camera::CameraModeKind requestedMode_{ Cinema::Camera::CameraModeKind::Orbit };
        Cinema::Camera::CameraModeKind appliedMode_{ Cinema::Camera::CameraModeKind::Orbit };
        RE::FreeCameraState* attached_{};
        bool writerActive_{};
        Cinema::Camera::AutoMotionConfig autoMotion_{};
        bool inputCaptured_{};
        bool originalInputEnabled_{};
        bool fovCaptured_{};
        float originalWorldFov_{ 70.0F };
        std::uint64_t frameCounter_{};
        std::uint64_t inputFrameCounter_{};
        CameraCollisionPolicy::ContactLatch collisionContact_{};
        CameraCollisionPolicy::ContactLatch autoMotionLimiterContact_{};
        CameraCollisionPolicy::ContactLatch autoMoveLimiterContact_{};
        std::uint64_t collisionHitCount_{};
        CameraCollisionPolicy::RadialDistanceState radialDistance_{};
        Cinema::Core::Vec3 surfaceFlowDirection_{};
        Cinema::Core::Vec3 surfaceFlowNormal_{};
        Cinema::Core::Vec3 surfaceCorridorDirection_{};
        float surfaceCorridorScore_{};
        bool surfaceFlowActive_{};
        bool surfaceCorridorActive_{};
        std::uint64_t surfaceCorridorPlanCount_{};
        std::uint64_t surfaceCorridorSwitchCount_{};
        Cinema::Camera::CameraAuthorityPolicy::Owner cameraAuthorityOwner_{ Cinema::Camera::CameraAuthorityPolicy::Owner::AutoMotion };
        std::uint64_t cameraAuthorityPreemptCount_{};
        bool bounceEscapeLogged_{};

        // C12A smart visibility recovery state. This is a supervisor lane and is
        // deliberately independent from the global rendered collision toggle.
        RefocusVisibilityState refocusVisibilityState_{ RefocusVisibilityState::Visible };
        float refocusVisibilitySampleAccumulator_{};
        float refocusVisibilityOccludedSeconds_{};
        float refocusVisibilityClearSeconds_{};
        float refocusVisibilitySourceClearSeconds_{};
        float refocusVisibilitySearchCooldown_{};
        float refocusVisibilityFallbackCooldown_{};
        float refocusVisibilityLockLostSeconds_{};
        float refocusVisibilityUserIdleSeconds_{};
        bool refocusVisibilityUserOverride_{};
        float refocusVisibilityRecoveryTransactionSeconds_{};
        float refocusVisibilityPostCommitGraceSeconds_{};
        std::uint64_t refocusVisibilityRecoveryTransactionId_{};
        std::uint64_t refocusVisibilityRecoveryCommitCount_{};
        std::uint64_t refocusVisibilityRecoveryRollbackCount_{};
        float refocusVisibilityClearRatio_{ 1.0F };
        std::int8_t refocusVisibilityPreferredYawSign_{};
        std::uint8_t refocusVisibilitySearchTier_{};
        std::uint32_t refocusVisibilityNoCorridorStreak_{};
        float refocusVisibilitySearchRadius_{};
        std::uint64_t refocusVisibilitySearchCount_{};
        std::uint64_t refocusVisibilityFallbackCount_{};
        std::uint64_t refocusVisibilityExhaustedCount_{};
        Cinema::Core::Vec3 refocusVisibilityLastGoodPosition_{};
        Cinema::Core::Vec3 refocusVisibilityLastGoodFocus_{};
        float refocusVisibilityLastGoodYaw_{};
        float refocusVisibilityLastGoodPitch_{};
        bool refocusVisibilityLastGoodValid_{};
        std::uint64_t refocusVisibilityLastGoodCaptureCount_{};
    };
}
