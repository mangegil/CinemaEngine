#pragma once

#include "Camera/CameraContracts.h"
#include "Control/ControlStateMachine.h"
#include "Control/ActorControlRuntime.h"
#include "Control/ActorPoseRuntime.h"
#include "Control/FaceEditorRuntime.h"
#include "Control/AnimationPlayerRuntime.h"
#include "Control/WorldAudioRuntime.h"
#include "Control/WorldLightingRuntime.h"
#include "Control/GeneralWorldEditorRuntime.h"
#include "Control/WorldMarkerRuntime.h"
#include "Control/ActorPlacementRuntime.h"
#include "Control/DialoguePlayerRuntime.h"
#include "Control/EquipmentRuntime.h"
#include "Control/BodyMorphRuntime.h"
#include "Control/ActorBehaviorRuntime.h"
#include "Runtime/DomainInterfaces.h"

#include <array>
#include <cstdint>
#include <string>

namespace RE
{
    class Actor;
    class PlayerCharacter;
}

namespace Cinema::Runtime
{
    struct StandaloneUiState final
    {
        bool active{};
        bool pointerMode{ false };
        bool uiVisible{ true };
        bool vanillaUiVisible{ true };
        bool modsUiVisible{ true };
        bool cleanView{};
        bool externalScene{};  // HF5B UI shell: provider/OStim workspace gate only
        Cinema::Camera::CameraModeKind mode{ Cinema::Camera::CameraModeKind::Orbit };
        bool autoOrbit{}; // compatibility summary: Orbit-X automatic channel active
        bool autoMotionOpen{};
        Cinema::Camera::AutoMotionConfig autoMotion{};
        Cinema::Camera::AutoMotionRuntimeSnapshot autoMotionRuntime{};
        bool slowMotion{};
        bool worldPaused{};
        Cinema::Control::WorldAudioUiSnapshot worldAudio{};
        Cinema::Control::WorldLightingUiSnapshot worldLighting{};
        Cinema::Control::GeneralWorldUiSnapshot worldObjects{};
        Cinema::Control::WorldMarkerSnapshot worldMarkers{};
        Cinema::Control::ActorPlacementSnapshot actorPlacement{};
        Cinema::Control::DialoguePlayerSnapshot dialogue{};
        Cinema::Control::EquipmentSnapshot equipment{};
        Cinema::Control::BodyMorphSnapshot bodyMorph{};
        Cinema::Control::ActorBehaviorSnapshot actorBehavior{};
        bool droneTracking{};
        Cinema::Camera::AutoMotionDirection autoRotationX{ Cinema::Camera::AutoMotionDirection::Off };
        Cinema::Camera::AutoMotionDirection autoRotationY{ Cinema::Camera::AutoMotionDirection::Off };
        bool movementLocked{ true };
        bool combatLocked{ true };
        bool settingsOpen{};
        bool freeAvailable{};
        bool btsAvailable{};
        bool pickArmed{};
        bool nearbyOpen{};
        bool nearbyForHeadLook{};
        bool actorControlActive{};
        bool actorControlTdmIsolated{};
        Cinema::Control::ActorHeadLookMode actorHeadLook{ Cinema::Control::ActorHeadLookMode::Off };
        Cinema::Control::ActorHeadLookMotion actorHeadMotion{ Cinema::Control::ActorHeadLookMotion::HeadOnly };
        Cinema::Control::ActorHeadLookTargetNode actorHeadTargetNode{ Cinema::Control::ActorHeadLookTargetNode::Eyes };
        std::string actorControlActor{ "None" };
        std::string actorControlTarget{ "None" };
        std::string actorHeadTargetNodeLabel{ "EYES" };
        std::string actorControlStatus{ "IDLE" };
        Cinema::Control::ActorPoseSnapshot actorPose{};
        bool faceEditorOpen{};
        bool faceEditorActive{};
        Cinema::Control::ActorFaceEditorTab faceEditorTab{ Cinema::Control::ActorFaceEditorTab::Expression };
        std::uint32_t faceEditorPage{};
        std::uint32_t faceEditorPageCount{ 1 };
        std::int32_t faceEditorSelectedSlot{ -1 };
        std::int32_t faceEditorValuePercent{};
        std::uint32_t faceEditorSlotCount{};
        std::array<std::string, 32> faceEditorSlotLabels{};
        std::array<std::int32_t, 32> faceEditorSlotValuesPercent{};
        std::array<bool, 32> faceEditorSlotOwned{};
        std::string faceEditorActor{ "None" };
        std::string faceEditorChannel{ "None" };
        std::string faceEditorStatus{ "IDLE" };
        bool animationPlayerOpen{};
        bool animationPlayerActive{};
        bool animationPlayerPaused{};
        bool animationPlayerProviderLocked{};
        Cinema::Control::AnimationPlayerRunState animationPlayerRunState{ Cinema::Control::AnimationPlayerRunState::Idle };
        Cinema::Control::AnimationCatalogView animationPlayerCatalogView{ Cinema::Control::AnimationCatalogView::Packs };
        Cinema::Control::AnimationBrowserFilter animationPlayerFilter{ Cinema::Control::AnimationBrowserFilter::All };
        std::uint32_t animationPlayerPage{};
        std::uint32_t animationPlayerPageCount{ 1 };
        std::int32_t animationPlayerSelectedSlot{ -1 };
        std::uint32_t animationPlayerSlotCount{};
        std::array<std::string, 20> animationPlayerSlotLabels{};
        std::string animationPlayerActor{ "None" };
        std::string animationPlayerBrowser{ "PACKS" };
        std::string animationPlayerCurrent{ "None" };
        std::string animationPlayerStatus{ "IDLE" };
        std::uint32_t animationPlayerVisibleSoloCount{};
        std::uint32_t animationPlayerVisiblePairSceneCount{};
        bool animationPlayerSelectedPairScene{};
        bool animationPlayerPairPlaying{};
        bool animationPlayerPairAlignmentApplied{};
        std::uint32_t animationPlayerPairA1FormId{};
        std::uint32_t animationPlayerPairA2FormId{};
        std::string animationPlayerPairA1{ "Player" };
        std::string animationPlayerPairA2{ "None" };
        bool animationPlayerPairA1Ready{};
        bool animationPlayerPairA2Ready{};
        std::uint32_t nearbyCount{};
        std::array<std::string, 8> nearbyNames{};
        std::array<float, 8> nearbyDistances{};
        std::int32_t slowMotionPercent{ 50 };
        float autoOrbitSpeed{ 0.25F };
        float autoRotationSpeed{ 0.25F };
        float autoPanSpeed{ 40.0F };
        float autoRollSpeed{ 0.15F };
        float autoZoomSpeed{ 85.0F };
        float autoFovSpeed{ 12.0F };
        float autoMoveSpeed{ 85.0F };
        bool cameraCollision{ true };
        std::string muse{ "Player" };
        std::string node{ "Spine2" };
        std::string status{ "READY" };
        std::uint64_t revision{};
    };

    class StandaloneCameraRuntime final : public ICommandConsumer, public ITerminalDomain
    {
    public:
        static StandaloneCameraRuntime& GetSingleton() noexcept;
        void Initialize() noexcept;
        void HandleCommand(const Cinema::Core::CommandEnvelope& command, CommandContext context) noexcept override;
        void TickDomain(float dt, CommandContext context) noexcept override;
        [[nodiscard]] bool HandleHostAck(Cinema::Host::HostAckKind ack, const Cinema::Core::Identity& identity, CommandContext context) noexcept override;
        void RevokeWriterForTerminal() noexcept override;
        void ReleaseOwnedResourcesForTerminal() noexcept override;
        [[nodiscard]] Cinema::Diagnostics::DomainResourceSnapshot ResourceSnapshot() const noexcept override;
        [[nodiscard]] StandaloneUiState UiState() const;

    private:
        [[nodiscard]] bool Begin(CommandContext context) noexcept;
        [[nodiscard]] bool BeginExternalScene(const Cinema::Core::ExternalScenePayload& payload, CommandContext context) noexcept;
        void UpdateExternalScene(const Cinema::Core::ExternalScenePayload& payload) noexcept;
        void ActivateExternalAuthorityIfReady(CommandContext context) noexcept;
        void RequestExternalSceneEnd(std::uint64_t providerSessionId, CommandContext context) noexcept;
        void RequestClose(CommandContext context) noexcept;
        void SwitchInternal(Cinema::Camera::CameraModeKind mode, CommandContext context) noexcept;
        void RequestExternalFree(CommandContext context) noexcept;
        void RequestReturnFromExternal(Cinema::Camera::CameraModeKind mode, CommandContext context) noexcept;
        void RequestFirstPerson(CommandContext context) noexcept;
        void RequestReturnFromFirstPerson(Cinema::Camera::CameraModeKind mode, CommandContext context) noexcept;
        void PollFirstPersonExit(CommandContext context) noexcept;
        void CompleteReturnFromFirstPerson(CommandContext context) noexcept;
        void ReturnFromMusePov(Cinema::Camera::CameraModeKind mode, const char* reason = "USER") noexcept;
        void PopulateMuseChooser() noexcept;
        [[nodiscard]] bool RebindMusePovActor(RE::Actor* actor, CommandContext context, const char* source) noexcept;
        void TickMusePov(CommandContext context, float dt) noexcept;
        void TickPlayerPov(CommandContext context, float dt) noexcept;
        [[nodiscard]] bool ResolvePlayerPovHeadtrackNode(RE::Actor* actor, Cinema::Control::ActorHeadLookTargetNode node, RE::NiPoint3& out) const noexcept;
        void ClearPlayerPovHeadtrack(const char* reason = "USER") noexcept;
        void StepPovOrientation(RE::Actor* actor, const Cinema::Camera::CameraInputFrame& input, float dt) noexcept;
        void ApplyPovNearDistance(float nearDistance, const char* domain) noexcept;
        void RestorePovNearDistance() noexcept;
        void ApplyMusePovSelfOcclusionGuard(RE::Actor* actor) noexcept;
        void RestoreMusePovSelfOcclusionGuard() noexcept;
        void ApplyPlayerPovBodyVisibilityGuard(RE::PlayerCharacter* player) noexcept;
        void RestorePlayerPovBodyVisibilityGuard() noexcept;
        bool AcquireMusePovHeadtrack(RE::Actor* actor) noexcept;
        void UpdateMusePovHeadtrack(RE::Actor* actor) noexcept;
        void ReleaseMusePovHeadtrack() noexcept;
        void SetAutoRotationDirection(std::uint64_t encoded, CommandContext context) noexcept;
        void ApplyControlState() noexcept;
        void ReconcileMovementCameraHost(CommandContext context) noexcept;
        void PollMovementCameraHost(CommandContext context) noexcept;
        void SetPointerMode(bool pointer) noexcept;
        void SetUiVisible(bool visible) noexcept;
        void SetVanillaUiVisible(bool visible) noexcept;
        void SetModsUiVisible(bool visible) noexcept;
        void SetCleanView(bool enabled) noexcept;
        void RefreshUiVisibility() noexcept;
        void RestoreUiVisibility() noexcept;
        void ResetAutoMotion() noexcept;
        void ResetAutoRotation() noexcept;
        void SetAutoMotionDirection(Cinema::Camera::AutoMotionAxis axis, Cinema::Camera::AutoMotionDirection direction) noexcept;
        void CycleAutoMotionLimiter(Cinema::Camera::AutoMotionAxis axis) noexcept;
        void CycleAutoMotionBoundary(Cinema::Camera::AutoMotionAxis axis) noexcept;
        void AdjustAutoMotionRange(Cinema::Camera::AutoMotionAxis axis, bool increase) noexcept;
        void Bump(std::string status = {});

        enum class NearbyChooserPurpose : std::uint8_t
        {
            None = 0,
            Muse,
            HeadLook,
            PlayerPovHeadtrack,
            PairA1,
            PairA2
        };

        enum class MovementHostTransition : std::uint8_t
        {
            None,
            AwaitTfcEnd,
            AwaitGameplayBegin,
            AwaitGameplayEnd,
            AwaitTfcBegin
        };

        enum class PlayerPovTransition : std::uint8_t
        {
            None,
            AwaitSourceEnd,
            AwaitFirstPersonBegin,
            AwaitFirstPersonEnd,
            AwaitResumeBegin
        };

        MovementHostTransition movementHostTransition_{ MovementHostTransition::None };
        bool movementGameplayHostActive_{};
        PlayerPovTransition playerPovTransition_{ PlayerPovTransition::None };
        bool playerPovSourceGameplay_{};
        bool playerPovResumeGameplay_{};
        // R21: captures whether the Head-local optical pose was prepared before
        // the conceptual POV host is armed. Canonical 3P body authority remains native.
        bool playerPovEyeCameraPrepared_{};
        // R28: Player POV additive render channels. Roll is final-camera local
        // X only; Headtrack targets a selected external Actor node and never
        // writes Player head/body rotation or movement.
        float playerPovRoll_{};
        std::uint32_t playerPovRollTraceCount_{};
        bool playerPovHeadtrackActive_{};
        std::uint32_t playerPovHeadtrackActorFormId_{};
        std::string playerPovHeadtrackActorLabel_{ "None" };
        Cinema::Control::ActorHeadLookTargetNode playerPovHeadtrackNode_{ Cinema::Control::ActorHeadLookTargetNode::Eyes };
        std::uint32_t playerPovHeadtrackTraceCount_{};
        // R20: Player POV acquires a dedicated TDM headtracking-disable lease
        // only when Cinema did not already own one for another subsystem.
        // This prevents POV exit from releasing Actor Control's pre-existing lease.
        bool playerPovTdmHeadtrackingLeaseOwned_{};

        Cinema::Control::ControlStateMachine controlState_{};
        Cinema::Camera::CameraModeKind requestedMode_{ Cinema::Camera::CameraModeKind::Orbit };
        Cinema::Camera::CameraModeKind lastInternalMode_{ Cinema::Camera::CameraModeKind::Orbit };
        bool active_{};
        bool deferredNativeClose_{};
        std::uint64_t deferredNativeCloseAt_{};
        bool pointerMode_{ false };
        bool uiVisible_{ true };
        bool vanillaUiVisible_{ true };
        bool modsUiVisible_{ true };
        bool cleanView_{};
        Cinema::Camera::AutoMotionConfig autoMotion_{};
        bool autoMotionOpen_{};
        bool slowMotion_{};
        bool droneTracking_{};
        // Compatibility mirrors for the pre-BF25Q compact Auto Rotation command.
        Cinema::Camera::AutoMotionDirection autoRotationX_{ Cinema::Camera::AutoMotionDirection::Off };
        Cinema::Camera::AutoMotionDirection autoRotationY_{ Cinema::Camera::AutoMotionDirection::Off };
        // BF25Q remembers ANGLE and TIMER values independently when the user
        // switches a Rotation axis boundary mode.
        float autoRotationXAngleRange_{ 1.57079632679F };
        float autoRotationYAngleRange_{ 0.78539816339F };
        float autoRotationXTimerSeconds_{ 3.0F };
        float autoRotationYTimerSeconds_{ 3.0F };
        // HF14A19 Player POV stays inside the active Cinema runtime session.
        // These flags describe camera-host handoff only; no ControlStateMachine
        // override is allowed.
        bool firstPersonEnterPending_{};
        bool firstPersonActive_{};
        // HF14A4: non-Player Muse POV is Cinema-owned and remains on TFC.
        // It must never invoke native Player first-person or hide Player 3D.
        bool musePovActive_{};
        std::uint32_t musePovActorFormId_{};
        std::string musePovActorLabel_{ "None" };
        // R33 NPC POV owns a camera-only actor-relative orientation. Mouse input
        // is direct with no RMB drag and no POV zoom. Yaw/pitch/roll never write
        // the NPC root/body/head; legacy headtrack/body-takeover state below is
        // retained only for cleanup/source continuity and is not acquired by R33.
        float musePovLookYaw_{};
        float musePovLookPitch_{};
        float musePovLookRoll_{};
        float musePovFovDegrees_{ 80.0F };
        std::uint32_t musePovInputTraceCount_{};
        // R37 keeps close-surface avoidance as a camera-local offset relative
        // to the live Muse eye anchor. The offset is damped independently from
        // actor motion so OStim animation does not produce per-frame camera
        // snapping while collision remains responsive.
        float musePovCollisionOffsetX_{};
        float musePovCollisionOffsetY_{};
        float musePovCollisionOffsetZ_{};
        bool musePovCollisionLatched_{};
        std::uint32_t musePovCollisionTraceCount_{};
        bool musePovHeadtrackOwned_{};
        std::uint32_t povHeadtrackActorFormId_{};
        bool musePovHeadtrackSpineValid_{};
        bool musePovHeadtrackTrackingValid_{};
        bool musePovHeadtrackSpineOriginal_{};
        bool musePovHeadtrackTrackingOriginal_{};
        bool musePovActorControlSuspended_{};
        Cinema::Control::ActorControlSnapshot musePovActorControlSnapshot_{};
        // HF14A10: temporary in-memory fNearDistance override while POV is
        // active. Restore is cooperative: if another runtime changes the value
        // after Cinema applies it, Cinema will not overwrite that foreign value.
        bool povNearDistanceActive_{};
        bool povNearDistanceOriginalValid_{};
        float povNearDistanceOriginal_{};
        float povNearDistanceApplied_{};
        // HF14A15 POV self-occlusion is render-object based, not a hardcoded
        // HeadPart-type list. The aggregate FaceGen node covers every vanilla
        // and custom race HeadPart; head-slot biped clones cover helmet/hood/
        // circlet/mask/hair accessories. Pointer identities are compared only
        // against freshly collected live objects before restore/reassert.
        static constexpr std::size_t kMusePovCullObjectCapacity = 128;
        bool musePovSelfCullActive_{};
        std::uint32_t musePovSelfCullActorFormId_{};
        std::array<std::uintptr_t, kMusePovCullObjectCapacity> musePovSelfCullObjectIds_{};
        std::array<bool, kMusePovCullObjectCapacity> musePovSelfCullWasCulled_{};
        std::uint32_t musePovSelfCullObjectCount_{};
        // HF14A19R7: native FirstPerson remains the camera/input authority, but
        // Cinema keeps the Player third-person root visible so neck-down body
        // geometry remains present. Head/HeadPart/head-slot equipment is culled
        // separately by the render-object guard above. The root state captured
        // on entry is restored cooperatively on every POV exit/terminal path.
        bool playerPovBodyVisibilityOwned_{};
        std::uintptr_t playerPovBodyRootId_{};
        bool playerPovBodyRootWasCulled_{};
        // HF14A: exiting native first-person is two-phase. ForceThirdPerson()
        // only requests the transition; Cinema TFC must wait for an explicit
        // ThirdPersonState ACK or Skyrim can keep the player 3D hidden.
        bool firstPersonExitPending_{};
        Cinema::Camera::CameraModeKind firstPersonExitTarget_{ Cinema::Camera::CameraModeKind::Orbit };
        std::uint64_t firstPersonExitDeadlineMs_{};
        // HF14A2: camera-state ACK is not enough; native third person must remain
        // stable for several frames so Skyrim can restore the third-person 3D.
        bool firstPersonExitThirdPersonObserved_{};
        std::uint32_t firstPersonExitThirdPersonStableSamples_{};
        std::uint64_t firstPersonExitThirdPersonObservedMs_{};
        bool firstPersonUsed_{};
        bool entryWasFirstPerson_{};
        bool settingsOpen_{};
        bool pickArmed_{};
        // -1 = global Muse pick, 0 = Pair A1, 1 = Pair A2. The InputRouter
        // still emits one pointer-pick command; runtime ownership decides which
        // actor slot receives the non-mutating hit.
        std::int8_t pairPickSlot_{ -1 };
        bool nearbyOpen_{};
        NearbyChooserPurpose nearbyChooserPurpose_{ NearbyChooserPurpose::None };
        std::uint32_t nearbyCount_{};
        std::array<std::uint32_t, 8> nearbyFormIds_{};
        std::array<std::string, 8> nearbyNames_{};
        std::array<float, 8> nearbyDistances_{};
        bool externalEnterPending_{};
        bool externalExitPending_{};
        bool externalClosePending_{};
        bool externalScene_{};
        bool providerEndPending_{};
        bool providerHostRecovering_{};
        bool providerAuthorityReady_{};
        std::uint64_t providerSessionId_{};
        std::uint32_t externalSceneFlags_{};
        std::uint32_t externalActorCount_{};
        std::array<std::uint32_t, Cinema::Core::ExternalScenePayload::kMaxActors> externalActorFormIds_{};
        std::uint64_t externalHostFallbackDeadlineMs_{};
        std::uint64_t providerHostRecoveryDeadlineMs_{};
        std::uint32_t providerHostRecoveryCount_{};
        std::uint32_t providerTfcContextDepthObserved_{};
        Cinema::Core::ExternalControlProfile externalControls_{};
        std::uint64_t externalTransitionStart_{};
        std::uint64_t revision_{};
        std::string status_{ "READY" };
    };
}
