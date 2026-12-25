#pragma once

#include "Core/CommandInbox.h"
#include "Control/ActorPoseRuntime.h"
#include "Control/WorldLightingRuntime.h"
#include "Control/GeneralWorldEditorRuntime.h"
#include "Control/WorldMarkerRuntime.h"
#include "Control/ActorBehaviorRuntime.h"
#include "Control/DialoguePlayerRuntime.h"
#include "Control/EquipmentRuntime.h"
#include "Control/BodyMorphRuntime.h"

#include "RE/Skyrim.h"

#include <cstdint>
#include <string_view>


namespace Cinema::Runtime
{
    struct StandaloneUiState;
}

namespace Cinema::UI
{
    class CinemaMenu final : public RE::IMenu
    {
    public:
        inline static constexpr std::string_view MENU_NAME{ "CinemaMenu" };

        CinemaMenu();
        static void Register();
        static void Show();
        static void Hide();
        static void SetPointerActive(bool active);
        static bool IsOpen();
        static RE::stl::owner<RE::IMenu*> Creator();

        void PostCreate() override;
        RE::UI_MESSAGE_RESULTS ProcessMessage(RE::UIMessage& message) override;
        void AdvanceMovie(float interval, std::uint32_t currentTime) override;

    private:
        void ApplyPointerOwnership(bool active) noexcept;
        enum class MenuCommand : std::uint16_t
        {
            ModeOrbit,
            ModeDrone,
            ModeAutoMotion,
            ModeFree,
            MusePlayer,
            MuseNearby,
            MuseNearby0,
            MuseNearby1,
            MuseNearby2,
            MuseNearby3,
            MuseNearby4,
            MuseNearby5,
            MuseNearby6,
            MuseNearby7,
            MusePick,
            NodeSpine2,
            NodeHead,
            NodePelvis,
            NodeHands,
            NodeFeet,
            ControlCycle,
            PointerCamera,
            ToggleCameraCollision,
            AutoOrbit,
            AutoMotion,
            AutoOrbitXLeft,
            AutoOrbitXOff,
            AutoOrbitXRight,
            AutoOrbitYDown,
            AutoOrbitYOff,
            AutoOrbitYUp,
            AutoPanXLeft,
            AutoPanXOff,
            AutoPanXRight,
            AutoPanYDown,
            AutoPanYOff,
            AutoPanYUp,
            AutoRollLeft,
            AutoRollOff,
            AutoRollRight,
            AutoOrbitXLimiter,
            AutoOrbitYLimiter,
            AutoPanXLimiter,
            AutoPanYLimiter,
            AutoRollLimiter,
            AutoOrbitXBoundary,
            AutoOrbitYBoundary,
            AutoPanXBoundary,
            AutoPanYBoundary,
            AutoOrbitXRangeDown,
            AutoOrbitXRangeUp,
            AutoOrbitYRangeDown,
            AutoOrbitYRangeUp,
            AutoPanXRangeDown,
            AutoPanXRangeUp,
            AutoPanYRangeDown,
            AutoPanYRangeUp,
            AutoRollRangeDown,
            AutoRollRangeUp,
            AutoOrbitSlower,
            AutoOrbitFaster,
            AutoPanSlower,
            AutoPanFaster,
            AutoRollSlower,
            AutoRollFaster,
            SlowMotion,
            Slow10,
            Slow20,
            Slow30,
            Slow40,
            Slow50,
            Slow60,
            Slow70,
            Slow80,
            Slow90,
            Slow100,
            OpenBTS,
            Settings,
            SettingOrbitDown,
            SettingOrbitUp,
            SettingPanDown,
            SettingPanUp,
            SettingZoomDown,
            SettingZoomUp,
            SettingDroneLookDown,
            SettingDroneLookUp,
            SettingDroneSpeedDown,
            SettingDroneSpeedUp,
            SettingDroneInvertX,
            SettingDroneInvertY,
            RebindStandalone,
            RebindControls,
            RebindPointer,
            RebindUiVisibility,
            RebindVanillaUiVisibility,
            RebindModsUiVisibility,
            RebindCleanView,
            RebindAutoOrbit,
            RebindSlowMotion,
            RebindWorldPause,
            RebindWorldPauseModifier,
            RebindRollLeft,
            RebindRollRight,
            RebindDroneForward,
            RebindDroneBackward,
            RebindDroneLeft,
            RebindDroneRight,
            RebindDronePrecision,
            RebindFovModifier,
            // C5-BF1 appended only: preserve all existing UI command values.
            TogglePitchCorrection,
            // C9 appended only: preserve every pre-C9 dynamic UI command value.
            AutoZoomIn, AutoZoomOff, AutoZoomOut, AutoZoomLimiter, AutoZoomBoundary,
            AutoZoomTimerDown, AutoZoomTimerUp, AutoZoomSlower, AutoZoomFaster,
            // C10 appended only: FoV TIMER automation.
            AutoFovNarrow, AutoFovOff, AutoFovWide, AutoFovLimiter,
            AutoFovTimerDown, AutoFovTimerUp, AutoFovSlower, AutoFovFaster,
            // C11 appended only: physical camera Move CLOSER/AWAY.
            AutoMoveCloser, AutoMoveOff, AutoMoveAway, AutoMoveLimiter, AutoMoveBoundary,
            AutoMoveTimerDown, AutoMoveTimerUp, AutoMoveSlower, AutoMoveFaster,
            // C12 appended only: framing supervisor toggle.
            ToggleAutoRefocus,
            // BF15 foundation/global controls; append-only.
            ModeFirstPerson,
            DroneTracking,
            WorldPause,
            AutoRotateLeft, AutoRotateOff, AutoRotateRight, AutoRotateDown, AutoRotateUp,
            RebindFirstPerson,
            // BF25M append-only: Auto Rotation owns an independent speed channel.
            AutoRotationSlower, AutoRotationFaster,
            // BF25Q append-only: Rotation joins the normal Auto Motion axis UI.
            AutoRotationXLeft, AutoRotationXOff, AutoRotationXRight,
            AutoRotationYDown, AutoRotationYOff, AutoRotationYUp,
            AutoRotationXLimiter, AutoRotationYLimiter,
            AutoRotationXBoundary, AutoRotationYBoundary,
            AutoRotationXRangeDown, AutoRotationXRangeUp,
            AutoRotationYRangeDown, AutoRotationYRangeUp,
            // BF26A append-only: Drone local tuning gains independent movement sensitivity.
            SettingDroneMoveSensitivityDown, SettingDroneMoveSensitivityUp,
            // BF27A-1 append-only: Muse becomes the controlled actor for head-look.
            ActorHeadLookOff, ActorHeadLookCamera, ActorHeadLookPlayer,
            // BF27A-2 append-only: independent nearby Actor look target.
            ActorHeadLookNearby,
            // BF27A-3 append-only: Head Look motion contribution policy.
            ActorHeadMotionFull, ActorHeadMotionHeadOnly, ActorHeadMotionEyeOnly,
            // BF27B3 clean Face Editor UI commands. These are local Scaleform
            // callbacks; Core command ABI remains compact through arg payloads.
            ActorFaceEditorToggle, ActorFaceTabExpression, ActorFaceTabPhoneme,
            ActorFacePagePrevious, ActorFacePageNext,
            ActorFaceSlot0, ActorFaceSlot1, ActorFaceSlot2, ActorFaceSlot3,
            ActorFaceSlot4, ActorFaceSlot5, ActorFaceSlot6, ActorFaceSlot7,
            ActorFaceValue0, ActorFaceValue10, ActorFaceValue20, ActorFaceValue30,
            ActorFaceValue40, ActorFaceValue50, ActorFaceValue60, ActorFaceValue70,
            ActorFaceValue80, ActorFaceValue90, ActorFaceValue100,
            ActorFaceResetAll,
            // BF27C1 Animation Player UI commands. Core ABI remains compact via
            // slot arg payloads, and provider participants are runtime read-only.
            ActorAnimationPlayerToggle, ActorAnimationPagePrevious, ActorAnimationPageNext,
            ActorAnimationSlot0, ActorAnimationSlot1, ActorAnimationSlot2, ActorAnimationSlot3,
            ActorAnimationSlot4, ActorAnimationSlot5, ActorAnimationSlot6, ActorAnimationSlot7,
            ActorAnimationPlay, ActorAnimationPause, ActorAnimationResume, ActorAnimationStop,
            ActorAnimationBack,
            // HF5B/HF5C UI shell only: local navigation commands.
            // Appended after all existing MenuCommand values; Core command ABI is untouched.
            UiWorldSection, UiActorSection, UiHeadtrackSection, UiCinemaWorkspace,
            UiAutoOrbitSection, UiAutoMoveSection, UiAutoRotationSection,
            UiAutoZoomSection, UiAutoFovSection, UiAutoRefocusSection,
            UiSettingsUiSection, UiSettingsInputSection, UiSettingsCameraSection,
            UiSettingsAnimationSection, UiSettingsCompatibilitySection, UiSettingsDebugSection,
            // HF7A local transport command. Core CommandInbox ABI is unchanged.
            ActorAnimationPauseResume,
            // HF7A-HF1 expands only the local Scaleform row surface. Existing
            // MenuCommand values remain unchanged and Core still receives the
            // same ActorAnimationSelectSlot command + slot arg.
            ActorAnimationSlot8, ActorAnimationSlot9, ActorAnimationSlot10, ActorAnimationSlot11,
            ActorAnimationSlot12, ActorAnimationSlot13, ActorAnimationSlot14, ActorAnimationSlot15,
            ActorAnimationSlot16, ActorAnimationSlot17, ActorAnimationSlot18, ActorAnimationSlot19,
            // HF7A-HF3 Face workspace completion. Local Scaleform commands only;
            // Core CommandInbox still receives ActorFaceSelectSlot + slot arg.
            ActorFaceSlot8, ActorFaceSlot9, ActorFaceSlot10, ActorFaceSlot11,
            ActorFaceSlot12, ActorFaceSlot13, ActorFaceSlot14, ActorFaceSlot15,
            ActorFaceSlot16, ActorFaceSlot17, ActorFaceSlot18, ActorFaceSlot19,
            ActorFaceSlot20, ActorFaceSlot21, ActorFaceSlot22, ActorFaceSlot23,
            ActorFaceSlot24, ActorFaceSlot25, ActorFaceSlot26, ActorFaceSlot27,
            ActorFaceSlot28, ActorFaceSlot29, ActorFaceSlot30, ActorFaceSlot31,
            // HF7B scene-level animation browser filters. Pair members are
            // collapsed into one scene row and never dispatched as solo rows.
            ActorAnimationFilterAll, ActorAnimationFilterSolo, ActorAnimationFilterPair,
            // HF7B pair runtime: independent A1/A2 selectors + swap.
            ActorAnimationPairA1Player, ActorAnimationPairA1Nearby, ActorAnimationPairA1Pick,
            ActorAnimationPairA2Player, ActorAnimationPairA2Nearby, ActorAnimationPairA2Pick,
            ActorAnimationPairSwap,
            // HF11 local Face Editor custom TRI tab; append-only.
            ActorFaceTabCustomMorph,
            // HF13 Head Look target-node shortcuts. Core receives one compact
            // ActorHeadTargetNode command with the node enum in arg0.
            ActorHeadNodeEyes, ActorHeadNodeHead, ActorHeadNodeSpine2, ActorHeadNodePelvis,
            ActorHeadNodeLeftHand, ActorHeadNodeRightHand, ActorHeadNodeLeftFoot, ActorHeadNodeRightFoot,
            // HF14A15 append-only: POV local sensitivity controls.
            SettingPovLookDown, SettingPovLookUp,
            // HF14A19R42 WORLD Audio V1. Local WORLD sub-tab commands plus
            // compact audio browser/transport controls; append-only.
            UiWorldTimeTab, UiWorldAudioTab,
            AudioCategoryBgm, AudioCategoryAmbience, AudioCategorySfx, AudioCategoryVocal,
            AudioSourcePrevious, AudioSourceNext, AudioScrollUp, AudioScrollDown,
            AudioSlot0, AudioSlot1, AudioSlot2, AudioSlot3, AudioSlot4,
            AudioPreview, AudioActivate, AudioStop, AudioPauseResume,
            AudioVolumeDown, AudioVolumeUp,
            // HF14A19R43: dedicated native Skyrim BGM mute toggle; append-only.
            AudioNativeMusicToggle,
            // HF14A19R47 WORLD Lighting / continuous Camera Light. Append-only.
            UiWorldLightingTab, LightingToggleCamera,
            // HF14A19R48 Existing Light Editor local UI controls. Append-only.
            UiLightingCameraTab, UiLightingExistingTab,
            LightingExistingToggleEnabled, LightingExistingMove, LightingExistingRotate, LightingExistingReset,
            LightingExistingDuplicate,
            // R45L5 runtime light-type replacement controls; append-only.
            LightingExistingTypeOmni, LightingExistingTypeOmniShadow,
            LightingExistingTypeSpot, LightingExistingTypeSpotShadow, LightingExistingTypeHemiShadow,
            // R45L7 Add New Light browser; append-only.
            UiLightingAddTab,
            LightingAddSourcePrevious, LightingAddSourceNext,
            LightingAddScrollUp, LightingAddScrollDown,
            LightingAddSlot0, LightingAddSlot1, LightingAddSlot2, LightingAddSlot3, LightingAddSlot4,
            LightingAddSpawn,
            // R45L10 per-light motion editor.
            UiLightingMotionTab,
            LightingMotionOff, LightingMotionFlicker, LightingMotionFlickerSlow,
            LightingMotionPulse, LightingMotionPulseSlow,
            // R45P1 Muse Actor Pose Editor local Scaleform surface; append-only.
            ActorPoseEditorToggle, ActorPoseScrollUp, ActorPoseScrollDown,
            ActorPoseSlot0, ActorPoseSlot1, ActorPoseSlot2, ActorPoseSlot3, ActorPoseSlot4,
            ActorPoseSlot5, ActorPoseSlot6, ActorPoseSlot7, ActorPoseSlot8, ActorPoseSlot9,
            ActorPoseToolMove, ActorPoseToolRotate, ActorPoseToolScale,
            ActorPoseResetBone, ActorPoseResetAll,
            // R45P3L append-only: PoseStudio Universal/Anatomical primary mode.
            ActorPoseToolUniversal,
            // R45P5E attachment -> body helper parent constraint picker.
            ActorPoseConstraint,
            // R45P5O Pose authoring baseline; append-only.
            ActorPoseBaseCurrent, ActorPoseBaseNew,
            // R45P5S technical MOVE/ROTATE coordinate frame; append-only.
            ActorPoseSpaceLocal, ActorPoseSpaceWorld,
            // R45P5V transactional authoring history.
            ActorPoseUndo, ActorPoseRedo,
            // R45P5X live bilateral authoring modes.
            ActorPoseMirror, ActorPoseCross,
            // R45P5Z generic attachment animation policy.
            ActorPoseAnimatedObject,
            // R45P5ZE selected bone/effector lock.
            ActorPosePin,
            // R45P5ZK explicit IK effector and Pole Vector controls.
            ActorPoseIk, ActorPosePole,
            // R45W1 General World Editor local WORLD surface; append-only.
            UiWorldObjectsTab,
            WorldObjectMove, WorldObjectRotate, WorldObjectScale,
            WorldObjectReset, WorldObjectUndo, WorldObjectRedo,
            ActorPlacementToggle, ActorPlacementMove, ActorPlacementRotate, ActorPlacementScale,
            ActorPlacementReset, ActorPlacementUndo, ActorPlacementRedo,
            ActorDialogueToggle, ActorDialoguePlay, ActorDialogueStop,
            ActorDialoguePrevious, ActorDialogueNext, ActorDialogueSourcePrevious,
            ActorDialogueSourceNext, ActorDialogueRefresh,
            ActorDialogueSlot0, ActorDialogueSlot1, ActorDialogueSlot2, ActorDialogueSlot3,
            ActorDialogueSlot4, ActorDialogueSlot5, ActorDialogueSlot6, ActorDialogueSlot7,
            ActorDialogueSlot8, ActorDialogueSlot9, ActorDialogueSlot10, ActorDialogueSlot11,
            ActorDialogueSlot12, ActorDialogueSlot13, ActorDialogueSlot14, ActorDialogueSlot15,
            ActorDialogueSlot16, ActorDialogueSlot17, ActorDialogueSlot18, ActorDialogueSlot19,
            ActorDialogueVoiceMode, ActorDialoguePlayerMode, ActorDialogueTextMode,
            ActorDialoguePasteText, ActorDialogueClearText,
            ActorDialogueVoicePicker,
            ActorDialogueVoiceChoice0, ActorDialogueVoiceChoice1, ActorDialogueVoiceChoice2,
            ActorDialogueVoiceChoice3, ActorDialogueVoiceChoice4, ActorDialogueVoiceChoice5,
            ActorEquipmentToggle, ActorEquipmentToggleAdd, ActorEquipmentPrevious, ActorEquipmentNext,
            ActorEquipmentSourcePrevious, ActorEquipmentSourceNext, ActorEquipmentCategory,
            ActorEquipmentSearch, ActorEquipmentClearSearch, ActorEquipmentAddSelected,
            ActorEquipmentQuantityLess, ActorEquipmentQuantityMore, ActorEquipmentRefresh,
            ActorEquipmentSlot0, ActorEquipmentSlot1, ActorEquipmentSlot2, ActorEquipmentSlot3,
            ActorEquipmentSlot4, ActorEquipmentSlot5, ActorEquipmentSlot6, ActorEquipmentSlot7,
            ActorEquipmentSlot8, ActorEquipmentSlot9, ActorEquipmentSlot10, ActorEquipmentSlot11,
            ActorEquipmentSlot12, ActorEquipmentSlot13, ActorEquipmentSlot14, ActorEquipmentSlot15,
            ActorBodyMorphToggle, ActorBodyMorphCategory, ActorBodyMorphSearch,
            ActorBodyMorphClearSearch, ActorBodyMorphPrevious, ActorBodyMorphNext,
            ActorBodyMorphLess, ActorBodyMorphMore, ActorBodyMorphReset,
            ActorBodyMorphResetActor, ActorBodyMorphRefresh,
            ActorBodyMorphSlot0, ActorBodyMorphSlot1, ActorBodyMorphSlot2, ActorBodyMorphSlot3,
            ActorBodyMorphSlot4, ActorBodyMorphSlot5, ActorBodyMorphSlot6, ActorBodyMorphSlot7,
            ActorBodyMorphSlot8, ActorBodyMorphSlot9, ActorBodyMorphSlot10, ActorBodyMorphSlot11,
            ActorBodyMorphSlot12, ActorBodyMorphSlot13, ActorBodyMorphSlot14, ActorBodyMorphSlot15,
            UiWorldMarkersTab, WorldMarkerShow, WorldMarkerRefresh, WorldMarkerCreateX,
            WorldMarkerCreateHeading, WorldMarkerDelete, WorldMarkerPrevious, WorldMarkerNext,
            WorldMarkerSlot0, WorldMarkerSlot1, WorldMarkerSlot2, WorldMarkerSlot3, WorldMarkerSlot4,
            ActorBehaviorToggle, ActorBehaviorIdle, ActorBehaviorStop, ActorBehaviorRestoreAI,
            ActorBehaviorWalk, ActorBehaviorRun, ActorBehaviorSprint, ActorBehaviorGo,
            ActorBehaviorTargetActor, ActorBehaviorTargetMarker, ActorBehaviorTargetPick,
            ActorBehaviorTarget0, ActorBehaviorTarget1, ActorBehaviorTarget2, ActorBehaviorTarget3,
            ActorBehaviorCreateDestination, ActorBehaviorTargetGame,
            ActorBehaviorTravelToggle, ActorBehaviorTargetFurniture, ActorBehaviorTargetDoor, ActorBehaviorSneakToggle,
            ActorBehaviorInteractToggle,
            // WIP Pose preset operations; append-only UI IDs.
            ActorPosePresetPrevious,ActorPosePresetNext,
            ActorPosePresetSave,ActorPosePresetLoad
        };

        class CommandHandler final : public RE::GFxFunctionHandler
        {
        public:
            explicit CommandHandler(MenuCommand command) : command_(command) {}
            void Call(Params& params) override;
        private:
            MenuCommand command_;
        };

        enum class LeftPanel : std::uint8_t { None = 0, World, Actor, Headtrack, Animation, Face, Pose, Dialogue, Equipment, BodyMorph, Behavior };
        enum class RightPanel : std::uint8_t { None = 0, Orbit, Drone, Auto, Free, Pov, Settings };
        enum class AutoPanel : std::uint8_t { None = 0, Orbit, Move, Rotation, Zoom, Fov, Refocus };
        enum class SettingsPanel : std::uint8_t { None = 0, Ui, Input, Camera, Animation, Compatibility, Debug };
        // HF5C-HF4: OCinema/provider scenes use a dedicated right-side tool
        // context so standalone left-stack presentation state can survive the
        // provider layout handoff unchanged.
        enum class ProviderPanel : std::uint8_t { None = 0, World, Actor, Headtrack, Face, Pose };
        enum class WorldPanel : std::uint8_t { Time = 0, Audio, Lighting, Objects, Markers };
        enum class LightingPanelMode : std::uint8_t { Camera = 0, Existing, Add, Motion };

        enum class SliderKind : std::uint8_t
        {
            SlowMotion = 0,
            FaceEditor,
            CameraSetting,
            CameraLight,
            CameraLightPalette,
            ExistingLight,
            ActorPose,
            ActorPlacementScale,
            WorldObjectScale,
            BodyMorph
        };

        enum class SliderEvent : std::uint8_t
        {
            Press = 0,
            Move,
            Release
        };

        class TextFocusHandler final : public RE::GFxFunctionHandler
        {
        public:
            explicit TextFocusHandler(bool focus) : focus_(focus) {}
            void Call(Params& params) override;
        private:
            bool focus_{};
        };

        class SliderHandler final : public RE::GFxFunctionHandler
        {
        public:
            SliderHandler(SliderKind kind, SliderEvent event, std::uint32_t settingId = 0) :
                kind_(kind), event_(event), settingId_(settingId) {}
            void Call(Params& params) override;
        private:
            SliderKind kind_;
            SliderEvent event_;
            std::uint32_t settingId_{};
        };

        enum class GizmoEvent : std::uint8_t
        {
            Press = 0,
            Move,
            Release
        };

        class ExistingLightMarkerHandler final : public RE::GFxFunctionHandler
        {
        public:
            void Call(Params& params) override;
        };

        class ExistingLightGizmoHandler final : public RE::GFxFunctionHandler
        {
        public:
            ExistingLightGizmoHandler(Cinema::Control::ExistingLightGizmoHandle handle, GizmoEvent event) :
                handle_(handle), event_(event) {}
            void Call(Params& params) override;
        private:
            Cinema::Control::ExistingLightGizmoHandle handle_{ Cinema::Control::ExistingLightGizmoHandle::None };
            GizmoEvent event_{ GizmoEvent::Press };
        };

        class ActorPoseBoneMarkerHandler final : public RE::GFxFunctionHandler
        {
        public:
            void Call(Params& params) override;
        };

        class ActorPoseGizmoHandler final : public RE::GFxFunctionHandler
        {
        public:
            ActorPoseGizmoHandler(Cinema::Control::ActorPoseGizmoHandle handle, GizmoEvent event) :
                handle_(handle), event_(event) {}
            void Call(Params& params) override;
        private:
            Cinema::Control::ActorPoseGizmoHandle handle_{ Cinema::Control::ActorPoseGizmoHandle::None };
            GizmoEvent event_{ GizmoEvent::Press };
        };

        static RE::GPtr<CinemaMenu> AcquireMenu();
        static void Submit(Cinema::Core::CommandKind kind, std::uint64_t arg0 = 0, std::uint64_t arg1 = 0) noexcept;

        void SetSilentTextFocus(bool focus) noexcept;
        [[nodiscard]] std::string ReadSilentText() const;
        [[nodiscard]] std::string ReadBodyMorphSearch() const;
        [[nodiscard]] std::string ReadEquipmentSearch() const;
        void PasteSilentText();
        void BeginClose();
        void RestoreVisuals();
        void BuildView();
        void BindCallbacks();
        void ApplyState();
        void CreateText(
            RE::GFxValue& root, const char* name, std::int32_t depth,
            float x, float y, float width, float height,
            std::string_view text, float size, std::uint32_t color, bool bold = false);
        void CreateButton(
            RE::GFxValue& root, const char* baseName, std::int32_t depth,
            float x, float y, float width, float height,
            std::string_view label, MenuCommand command);
        void BindButton(RE::GFxValue& root, const char* hitName, MenuCommand command);
        void BindSlider(RE::GFxValue& root, const char* hitName, SliderKind kind, std::uint32_t settingId = 0);
        void BindExistingLightMarker(RE::GFxValue& root, const char* hitName);
        void BindExistingLightGizmo(RE::GFxValue& root, const char* hitName, Cinema::Control::ExistingLightGizmoHandle handle);
        void HandleExistingLightGizmo(Cinema::Control::ExistingLightGizmoHandle handle, GizmoEvent event) noexcept;
        void DrawExistingLightOverlay(RE::GFxValue& root, const Cinema::Control::WorldLightingUiSnapshot& lighting, bool visible);
        void BindActorPoseBoneMarker(RE::GFxValue& root, const char* hitName);
        void BindActorPoseGizmo(RE::GFxValue& root, const char* hitName, Cinema::Control::ActorPoseGizmoHandle handle);
        void HandleActorPoseGizmo(Cinema::Control::ActorPoseGizmoHandle handle, GizmoEvent event) noexcept;
        void DrawActorPoseOverlay(RE::GFxValue& root, const Cinema::Control::ActorPoseSnapshot& pose, bool visible);
        void HandleSlider(
            SliderKind kind,
            SliderEvent event,
            RE::GFxFunctionHandler::Params& params,
            std::uint32_t settingId = 0) noexcept;
        [[nodiscard]] std::int32_t SliderPercentFromMouse(SliderKind kind, RE::GFxFunctionHandler::Params& params) const noexcept;
        void SetText(RE::GFxValue& root, const char* name, std::string_view text);
        void SetVisible(RE::GFxValue& root, const char* name, bool visible);
        void SetColor(RE::GFxValue& root, const char* name, std::uint32_t color);
        void PaintButton(RE::GFxValue& root, const char* baseName, bool active, bool warning = false);
        void MoveObject(RE::GFxValue& root, const char* name, float x, float y);
        void MoveButton(RE::GFxValue& root, const char* baseName, float x, float y);
        void ApplyShellLayout(RE::GFxValue& root, const Cinema::Runtime::StandaloneUiState& state);

        bool initialized_{};
        bool closing_{};
        bool applying_{};
        bool slowDragging_{};
        bool faceDragging_{};
        bool placementScaleDragging_{};
        SliderKind placementScaleKind_{SliderKind::ActorPlacementScale};
        std::uint32_t placementScaleFormId_{};
        std::int32_t placementScalePermille_{500};
        std::int32_t placementScaleLastSubmit_{-1};
        std::uint8_t posePresetSlot_{1U};
        bool actorPoseDragging_{};
        std::uint32_t actorPoseDragId_{};
        std::int32_t actorPoseDragPermille_{ 500 };
        std::int32_t actorPoseLastSubmitPermille_{ -1 };
        bool cameraSettingDragging_{};
        std::uint32_t cameraSettingDragId_{};
        bool cameraLightDragging_{};
        std::uint32_t cameraLightDragId_{};
        bool cameraLightPaletteDragging_{};
        bool existingLightDragging_{};
        std::uint32_t existingLightDragId_{};
        std::int32_t existingLightDragPermille_{};
        std::int32_t existingLightLastSubmitPermille_{ -1 };
        bool existingGizmoDragging_{};
        Cinema::Control::ExistingLightGizmoHandle existingGizmoHandle_{ Cinema::Control::ExistingLightGizmoHandle::None };
        std::uint64_t existingGizmoLastPackedMouse_{};
        bool actorPoseGizmoDragging_{};
        Cinema::Control::ActorPoseGizmoHandle actorPoseGizmoHandle_{ Cinema::Control::ActorPoseGizmoHandle::None };
        std::uint64_t actorPoseGizmoLastPackedMouse_{};
        std::int32_t slowDragPercent_{ 50 };
        std::int32_t faceDragPercent_{};
        std::int32_t cameraSettingDragPermille_{};
        std::int32_t cameraLightDragPermille_{};
        std::int32_t cameraLightLastSubmitPermille_{ -1 };
        std::int32_t slowLastPreviewPercent_{ -1 };
        std::int32_t faceLastSubmitPercent_{ -1 };
        std::int32_t cameraSettingLastPreviewPermille_{ -1 };
        // HF5C: the left rail is an independent collapsible tool stack. WORLD /
        // ACTOR / HEADTRACK can coexist; the
        // Animation / Face workspace remains mutually exclusive via leftPanel_.
        bool worldExpanded_{};
        WorldPanel worldPanel_{ WorldPanel::Time };
        LightingPanelMode lightingPanelMode_{ LightingPanelMode::Camera };
        bool actorExpanded_{};
        bool headtrackExpanded_{};
        LeftPanel leftPanel_{ LeftPanel::None };
        Cinema::Control::DialoguePlayerSnapshot displayedDialogue_{};
        Cinema::Control::BodyMorphSnapshot displayedBodyMorph_{};
        Cinema::Control::WorldMarkerSnapshot displayedWorldMarkers_{};
        Cinema::Control::ActorBehaviorSnapshot displayedActorBehavior_{};
        bool providerBehaviorOpen_{},behaviorTravelOpen_{},behaviorInteractionMode_{};
        bool behaviorWheelRegionActive_{};
        float behaviorWheelX_{},behaviorWheelY_{},behaviorWheelW_{},behaviorWheelH_{};
        bool worldMarkerWheelRegionActive_{},worldMarkerWheelHover_{};
        float worldMarkerWheelRegionX_{},worldMarkerWheelRegionY_{},worldMarkerWheelRegionW_{},worldMarkerWheelRegionH_{};
        bool bodyMorphDragging_{};
        std::uint32_t bodyMorphDragID_{}, bodyMorphDragValue_{};
        std::uint64_t bodyMorphDragIdentity_{};
        std::int32_t bodyMorphLastSubmit_{-1};
        bool bodyMorphWheelRegionActive_{}, bodyMorphWheelHover_{};
        float bodyMorphWheelRegionX_{}, bodyMorphWheelRegionY_{}, bodyMorphWheelRegionW_{}, bodyMorphWheelRegionH_{};
        Cinema::Control::EquipmentSnapshot displayedEquipment_{};
        bool silentTextFocused_{}, textEntryLease_{}, silentInputInitialized_{};
        RightPanel rightPanel_{ RightPanel::None };
        AutoPanel autoPanel_{ AutoPanel::None };
        SettingsPanel settingsPanel_{ SettingsPanel::None };
        ProviderPanel providerPanel_{ ProviderPanel::None };
        bool providerLayoutActive_{};
        bool providerLayoutInitialized_{};
        // HF7A-HF2: Animation wheel capture follows pointer hover over the
        // live Animation tool panel, not merely "panel open" state.
        bool animationWheelRegionActive_{};
        bool animationWheelHover_{};
        float animationWheelRegionX_{};
        float animationWheelRegionY_{};
        float animationWheelRegionW_{};
        float animationWheelRegionH_{};
        bool faceWheelRegionActive_{};
        bool faceWheelHover_{};
        float faceWheelRegionX_{};
        float faceWheelRegionY_{};
        float faceWheelRegionW_{};
        float faceWheelRegionH_{};
        bool audioWheelRegionActive_{};
        bool audioWheelHover_{};
        float audioWheelRegionX_{};
        float audioWheelRegionY_{};
        float audioWheelRegionW_{};
        float audioWheelRegionH_{};
        bool equipmentWheelRegionActive_{}, equipmentWheelHover_{};
        float equipmentWheelRegionX_{}, equipmentWheelRegionY_{}, equipmentWheelRegionW_{}, equipmentWheelRegionH_{};
        bool dialogueWheelRegionActive_{};
        bool dialogueWheelHover_{};
        float dialogueWheelRegionX_{}, dialogueWheelRegionY_{}, dialogueWheelRegionW_{}, dialogueWheelRegionH_{};
        bool uiDirty_{ true };
        // HF5C-HF3: presentation expansion survives UI visibility toggles.
        // Only a new Cinema lifecycle session receives the compact defaults.
        std::uint64_t presentationSessionId_{};
        std::uint64_t appliedRevision_{};
    };
}
