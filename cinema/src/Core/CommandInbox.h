#pragma once

#include "Cinema/Core/FixedMpmcQueue.h"
#include "Cinema/Core/Identity.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace Cinema::Core
{
    using CommandTicket = std::uint64_t;

    enum class CommandKind : std::uint8_t
    {
        DiagnosticPing = 0,
        ToggleStandalone,
        BeginStandalone,
        EndStandalone,
        BeginExternalScene,
        UpdateExternalScene,
        EndExternalScene,
        SetModeOrbit,
        SetModeDrone,
        SetModeAutoMotion,
        SetModeExternalFree,
        SetFocusSpine2,
        SetFocusHead,
        SetFocusPelvis,
        SetFocusHands,
        SetFocusFeet,
        MusePlayer,
        MuseNearby,
        SelectMuseNearby,
        ArmMusePointerPick,
        MusePointerPick,
        CycleGameplayControls,
        TogglePointerCamera,
        ToggleUiVisibility,
        ToggleVanillaUiVisibility,
        ToggleModsUiVisibility,
        ToggleCleanView,
        ToggleAutoOrbit,
        SetAutoOrbitSpeedMilli,
        OpenAutoMotion,
        SetAutoMotionDirection,
        CycleAutoMotionLimiter,
        CycleAutoMotionBoundary,
        AdjustAutoMotionRange,
        SetAutoPanSpeedMilli,
        SetAutoRollSpeedMilli,
        ToggleCameraCollision,
        ToggleSlowMotion,
        SetSlowMotionPercent,
        ToggleWorldPause,
        // Retired in BF26F; numeric positions intentionally retained (append-only enum).
        ProviderNext,
        ProviderPrevious,
        OpenSettings,
        AdjustSetting,
        BeginRebind,
        RebindCaptured,
        RequestEditor,
        // C5-BF1 appended only: never shift pre-existing command values.
        TogglePitchCorrection,
        // C9 appended only: Auto Zoom speed command.
        SetAutoZoomSpeedMilli,
        // C10 appended only: Auto FoV speed command.
        SetAutoFovSpeedMilli,
        // C11 appended only: Auto Move speed command.
        SetAutoMoveSpeedMilli,
        // C12 appended only: Auto Re-Focus supervisor toggle.
        ToggleAutoRefocus,
        // BF15 foundation additions; append-only to preserve existing values.
        SetModeFirstPerson,
        ToggleDroneTracking,
        SetAutoRotationDirection,
        // BF16 OCinema helper restoration; append-only.
        ProviderAutoToggle,
        // BF25M: independent Auto Rotation speed; append-only.
        SetAutoRotationSpeedMilli,
        // BF27A-1: narrow Actor Control head-look commands; append-only.
        ActorHeadLookOff,
        ActorHeadLookCamera,
        ActorHeadLookPlayer,
        // BF27A-2: global Head Look nearby-target chooser; append-only.
        ActorHeadLookNearby,
        // BF27A-3: motion contribution policy; append-only.
        ActorHeadMotionFull,
        ActorHeadMotionHeadOnly,
        ActorHeadMotionEyeOnly,
        // BF27B3 clean Face Editor commands; append-only from confirmed BF27A3.
        ActorFaceEditorToggle,
        ActorFaceTabExpression,
        ActorFaceTabPhoneme,
        ActorFacePagePrevious,
        ActorFacePageNext,
        ActorFaceSelectSlot,
        ActorFaceSetValuePercent,
        ActorFaceResetAll,
        // BF27B3-HF1: transient Slow Motion drag preview; persisted value remains
        // SetSlowMotionPercent so existing command semantics stay untouched.
        PreviewSlowMotionPercent,
        // BF27C1 Animation Player. Opening/browsing remains zero-authority;
        // provider/OStim participants are hard read-only at runtime.
        ActorAnimationPlayerToggle,
        ActorAnimationPagePrevious,
        ActorAnimationPageNext,
        ActorAnimationSelectSlot,
        ActorAnimationPlay,
        ActorAnimationPause,
        ActorAnimationResume,
        ActorAnimationStop,
        // BF27C1-HF4: hierarchical FNIS browser back navigation; append-only.
        ActorAnimationBack,
        // HF7B: scene-level browser filter. arg0 = 0 ALL, 1 SOLO, 2 PAIR.
        // Append only; all pre-HF7B command values remain stable.
        ActorAnimationSetFilter,
        // HF7B Animation Runtime Completion: independent pair actor slots.
        ActorAnimationPairA1Player,
        ActorAnimationPairA1Nearby,
        ActorAnimationPairA1Pick,
        ActorAnimationPairA2Player,
        ActorAnimationPairA2Nearby,
        ActorAnimationPairA2Pick,
        ActorAnimationPairSwap,
        // HF11 custom TRI Face Editor tab; append-only.
        ActorFaceTabCustomMorph,
        // HF13 Head Look target-node selector. arg0 = ActorHeadLookTargetNode.
        // Append only: all previous command values remain stable.
        ActorHeadTargetNode,
        // HF14A19R42 WORLD Audio V1. Append-only; camera/input/provider ABI
        // values above remain byte-stable.
        AudioSetCategory,
        AudioCycleSource,
        AudioScroll,
        AudioSelectSlot,
        AudioPreview,
        AudioActivate,
        AudioStopCategory,
        AudioTogglePause,
        AudioMasterVolume,
        AudioStopPreview,
        // HF14A19R43: explicit user-owned native Skyrim BGM mute lease. Append-only.
        AudioToggleNativeMusic,
        // HF14A19R47 WORLD Lighting / Camera Light functional slice. Append-only.
        LightingToggleCameraLight,
        LightingSetCameraParameter,
        LightingSetCameraPalette,
        // HF14A19R48 WORLD Lighting / Existing Light Editor. Append-only.
        LightingToggleExistingEditor,
        LightingSelectExistingLight,
        LightingToggleExistingEnabled,
        LightingSetExistingParameter,
        LightingSetExistingGizmoMode,
        LightingResetExistingLight,
        LightingGizmoDrag,
        LightingGizmoCancel,
        // R48N5 direct world-editor pointer route. arg0=ExistingLightPointerPhase, arg1=packed normalized cursor.
        LightingWorldEditorPointer,
        // R46 Cinema-session duplicate of the currently selected live Existing Light.
        // Runtime-only: no TESForm/plugin/save mutation.
        LightingDuplicateExistingLight,
        // R45L5 runtime type replacement. arg0=ExistingLightType.
        LightingSetExistingType,
        // R45L7 Add New Light catalog/browser. Append-only.
        LightingAddEnsureCatalog,
        LightingAddCycleSource,
        LightingAddScroll,
        LightingAddSelectSlot,
        LightingAddSpawn,
        // R45L10 per-light motion editor.
        LightingSetExistingMotionMode,
        // R45P1 Muse Actor Pose Editor. Append-only: BTS-ready manual T/R/S layer.
        ActorPoseEditorToggle,
        ActorPoseScroll,
        ActorPoseSelectSlot,
        ActorPoseSetTool,
        ActorPoseSetSpace,
        ActorPoseSetChannel,
        ActorPoseResetBone,
        ActorPoseResetAll,
        // R45P2 direct PoseStudio workflow. arg0=catalog index or packed gizmo handle+phase.
        ActorPoseSelectCatalogIndex,
        ActorPoseGizmoDrag,
        // R45P3D native pointer authority. arg0=ActorPosePointerPhase,
        // arg1=packed normalized native MenuCursor coordinates.
        ActorPoseWorldPointer,
        // R45P5E scene-parent constraint picker for live attachment controls.
        ActorPoseConstraintToggle,
        // R45P5O authoring baseline. arg0=ActorPoseBaseMode.
        ActorPoseSetBaseMode,
        // R45P5V transactional Pose authoring history; append-only.
        ActorPoseHistoryBegin,
        ActorPoseHistoryCommit,
        ActorPoseUndo,
        ActorPoseRedo,
        // R45P5W command value retained for ABI stability; R45P5X repurposes
        // it as the live Mirror mode toggle.
        ActorPoseMirrorSelected,
        // R45P5X anti-phase paired authoring for walk/run posing.
        ActorPoseCrossToggle,
        // R45P5Z generic live attachment/controller preservation toggle.
        ActorPoseAnimatedObjectToggle,
        // R45P5ZE selected bone/effector authoring lock; append-only.
        ActorPosePinToggle,
        // R45P5ZK explicit IK effector + Pole Vector authoring; append-only.
        ActorPoseIkToggle,
        ActorPosePoleToggle,
        // R45W1 General World Editor. Session-scoped world-reference authoring;
        // arg0=tool/pointer phase depending on command, arg1=packed normalized cursor.
        WorldObjectToggleEditor,
        WorldObjectSetTool,
        WorldObjectReset,
        WorldObjectUndo,
        WorldObjectRedo,
        WorldObjectPointer,
        // R45W2 idempotent close; queued UI routing cannot toggle an owner back on.
        WorldObjectCloseEditor,
        // R45A1 whole-actor placement. Existing command values remain unchanged.
        ActorPlacementToggleEditor,
        ActorPlacementCloseEditor,
        ActorPlacementSetTool,
        ActorPlacementReset,
        ActorPlacementUndo,
        ActorPlacementRedo,
        ActorPlacementPointer,
        ActorPlacementScaleSlider,
        WorldObjectScaleSlider,
        // R45DP1: append-only, arg1=(catalog generation << 32)|Muse form id.
        ActorDialogueToggle, ActorDialogueClose, ActorDialogueSelect,
        ActorDialoguePlay, ActorDialogueStop, ActorDialogueScroll,
        ActorDialogueCycleSource, ActorDialogueRefresh,
        ActorDialogueSetViewportRows,
        // R45SD1 append-only: arg1 is the displayed Muse/catalog identity.
        ActorDialogueSetMode, ActorDialoguePlayText,
        // R45SD2: selected voice is a value key; identity rejects stale Muse/voice clicks.
        ActorDialogueToggleVoicePicker, ActorDialogueSelectVoice,
        // R45E1: value-only item/actor identity payloads; append-only.
        ActorEquipmentToggle, ActorEquipmentClose, ActorEquipmentToggleAdd,
        ActorEquipmentScroll, ActorEquipmentRows, ActorEquipmentSource,
        ActorEquipmentCategory, ActorEquipmentSearch, ActorEquipmentSelect,
        ActorEquipmentToggleItem, ActorEquipmentAddItem, ActorEquipmentQuantity,
        ActorEquipmentRefresh,
        // R45BM1 append-only; actor/catalog identity fences every value write.
        ActorBodyMorphToggle, ActorBodyMorphClose, ActorBodyMorphRows,
        ActorBodyMorphScroll, ActorBodyMorphCategory, ActorBodyMorphSearch,
        ActorBodyMorphSelect, ActorBodyMorphSlider, ActorBodyMorphSliderEnd,
        ActorBodyMorphLess, ActorBodyMorphMore, ActorBodyMorphReset,
        ActorBodyMorphResetActor, ActorBodyMorphRefresh,
        // R45MK1 append-only: marker reference identity and list generation.
        WorldMarkerOpen, WorldMarkerShow, WorldMarkerCreate, WorldMarkerDelete,
        WorldMarkerRefresh, WorldMarkerSelect, WorldMarkerScroll,
        // R45B1 append-only: actor + generation fences every Behavior action.
        ActorBehaviorToggle, ActorBehaviorClose, ActorBehaviorIdle, ActorBehaviorStop, ActorBehaviorRestoreAI,
        // R45B2 append-only; arg0 fences the controlled actor, arg1 the target/gait.
        ActorBehaviorGait, ActorBehaviorDestinationKind, ActorBehaviorDestinationSelect,
        ActorBehaviorDestinationScroll, ActorBehaviorDestinationPick, ActorBehaviorGo,
        ActorBehaviorDestinationCreate, ActorBehaviorAllowSneaking,
        ActorBehaviorInteract // R45B3 explicit one-shot interaction; Travel never activates.
    };

    struct ExternalControlProfile final
    {
        bool enabled{};
        std::uint32_t flags{};
        std::uint32_t orbitUp{};
        std::uint32_t orbitDown{};
        std::uint32_t orbitLeft{};
        std::uint32_t orbitRight{};
        std::uint32_t rollLeft{};
        std::uint32_t rollRight{};
        std::uint32_t select{};
        std::uint32_t toggleAuto{};
        std::uint32_t panModifier{};
        std::uint32_t lensModifier{};
        std::uint32_t freeCamToggle{};
        std::uint32_t nativeKeyCount{};
        std::array<std::uint32_t, 24> nativeKeys{};
        std::array<char, 32> nativeSinkModule{};
    };
    static_assert(std::is_trivially_copyable_v<ExternalControlProfile>);

    struct ExternalScenePayload final
    {
        static constexpr std::size_t kMaxActors = 8;
        std::uint64_t providerSessionId{};
        std::uint32_t flags{};
        std::uint32_t actorCount{};
        std::array<std::uint32_t, kMaxActors> actorFormIds{};
        ExternalControlProfile controls{};
    };
    static_assert(std::is_trivially_copyable_v<ExternalScenePayload>);

    struct Command final
    {
        CommandKind kind{};
        Identity identity{};
        std::uint64_t arg0{};
        std::uint64_t arg1{};
        ExternalScenePayload external{};
    };
    static_assert(std::is_trivially_copyable_v<Command>);

    struct CommandEnvelope final
    {
        CommandTicket ticket{};
        Command command{};
    };
    static_assert(std::is_trivially_copyable_v<CommandEnvelope>);

    enum class CommandSubmitResult : std::uint8_t
    {
        Accepted,
        QueueFull
    };

    struct CommandDrainBatch final
    {
        static constexpr std::size_t kCapacity = 128;
        std::array<CommandEnvelope, kCapacity> commands{};
        std::size_t count{};
    };

    class CommandInbox final
    {
    public:
        static constexpr std::size_t kCapacity = 128;

        [[nodiscard]] CommandSubmitResult Submit(const Command& command, CommandTicket& ticket) noexcept;
        [[nodiscard]] CommandDrainBatch Drain() noexcept;
        [[nodiscard]] std::size_t DiscardForTerminal() noexcept;
        [[nodiscard]] std::uint64_t PendingCount() const noexcept
        {
            return pendingCount_.load(std::memory_order_acquire);
        }

    private:
        FixedMpmcQueue<CommandEnvelope, kCapacity> queue_{};
        std::atomic<CommandTicket> nextTicket_{ 1 };
        std::atomic<std::uint64_t> pendingCount_{ 0 };
    };
}
