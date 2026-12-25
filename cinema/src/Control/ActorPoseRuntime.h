#pragma once

#include "RE/Skyrim.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Cinema::Control
{
    enum class ActorPoseTool : std::uint8_t
    {
        Translate = 0,
        Rotate,
        Scale,
        // SOMBodyPoseStudio Q / Universal mode. This is the human-function
        // authoring surface; W/E/R-style Move/Rotate/Scale remain technical.
        Universal
    };

    enum class ActorPoseSpace : std::uint8_t
    {
        Local = 0,
        Parent,
        World
    };

    enum class ActorPoseBaseMode : std::uint8_t
    {
        CurrentAnimation = 0,
        SkyrimReference
    };

    enum class ActorPoseGizmoHandle : std::uint8_t
    {
        None = 0,
        MoveX,
        MoveY,
        MoveZ,
        RotateX,
        RotateY,
        RotateZ,
        Scale,
        // SOMBodyPoseStudio-style semantic helper manipulation. Root translates
        // the hierarchy; Hand/Foot are effectors solved through their limb chain.
        DirectMove
    };

    enum class ActorPoseGizmoPhase : std::uint8_t
    {
        Begin = 0,
        Update,
        End,
        Cancel
    };

    enum class ActorPosePointerPhase : std::uint8_t
    {
        Press = 0,
        Move,
        Release
    };

    struct ActorPoseDelta final
    {
        RE::NiPoint3 translation{};
        RE::NiPoint3 rotation{};
        float scale{ 1.0F };
    };

    struct ActorPoseProjectedBone final
    {
        bool visible{};
        bool selected{};
        std::int32_t parentSlot{ -1 };
        std::uint32_t catalogIndex{};
        float screenX{};
        float screenY{};
        float depth{};
        std::string name{};
    };

    struct ActorPoseSnapshot final
    {
        static constexpr std::size_t kVisibleRows = 10;
        static constexpr std::size_t kMaxOverlayBones = 96;
        static constexpr std::size_t kGizmoRingPoints = 28;

        bool editorOpen{};
        bool active{};
        std::uint32_t actorFormId{};
        std::string actorLabel{ "None" };
        std::string selectedBone{ "None" };
        ActorPoseTool tool{ ActorPoseTool::Universal };
        ActorPoseSpace space{ ActorPoseSpace::Local };
        ActorPoseBaseMode baseMode{ ActorPoseBaseMode::CurrentAnimation };
        bool referencePoseReady{};
        std::string referencePoseModel{};
        bool undoAvailable{};
        bool redoAvailable{};
        std::uint32_t undoDepth{};
        std::uint32_t redoDepth{};
        bool mirrorAvailable{};
        bool mirrorModeEnabled{};
        bool crossModeEnabled{};
        bool animatedObjectsEnabled{ true };
        bool pinEligible{};
        bool selectedPinned{};
        std::uint32_t pinCount{};
        bool ikEligible{};
        bool ikModeEnabled{ true };
        bool poleEligible{};
        bool poleModeEnabled{};
        std::string mirrorTarget{ "None" };

        std::uint32_t catalogOffset{};
        std::uint32_t catalogCount{};
        std::uint32_t rowCount{};
        std::int32_t selectedRow{ -1 };
        std::array<std::string, kVisibleRows> rowLabels{};

        std::uint32_t overlayCount{};
        std::array<ActorPoseProjectedBone, kMaxOverlayBones> overlayBones{};

        bool gizmoVisible{};
        float gizmoPivotX{};
        float gizmoPivotY{};
        float gizmoDepth{};
        std::array<float, 3> gizmoAxisX{};
        std::array<float, 3> gizmoAxisY{};
        std::array<bool, 3> gizmoAxisVisible{};
        std::array<std::array<float, kGizmoRingPoints>, 3> gizmoRingX{};
        std::array<std::array<float, kGizmoRingPoints>, 3> gizmoRingY{};
        std::array<std::uint32_t, 3> gizmoRingCount{};
        float gizmoScaleX{};
        float gizmoScaleY{};

        std::int32_t xPermille{ 500 };
        std::int32_t yPermille{ 500 };
        std::int32_t zPermille{ 500 };
        std::int32_t scalePermille{ 429 };
        bool constraintEligible{};
        bool constraintArmed{};
        bool selectedConstrained{};
        std::string constraintParent{ "None" };
        std::string status{ "POSE READY" };
        std::uint64_t revision{};
    };

    class ActorPoseRuntime final
    {
    public:
        static ActorPoseRuntime& GetSingleton() noexcept;

        void SetEditorOpen(bool open) noexcept;
        [[nodiscard]] bool EditorOpen() const noexcept { return editorOpen_; }

        void Scroll(bool down, std::uint32_t rows = 1U) noexcept;
        [[nodiscard]] bool SelectVisibleSlot(std::size_t slot) noexcept;
        [[nodiscard]] bool SelectCatalogIndex(std::size_t index) noexcept;

        void SetTool(ActorPoseTool tool) noexcept;
        void SetSpace(ActorPoseSpace space) noexcept;
        [[nodiscard]] bool SetBaseMode(ActorPoseBaseMode mode) noexcept;
        [[nodiscard]] bool SetChannel(std::uint32_t channel, std::int32_t permille) noexcept;
        [[nodiscard]] bool GizmoDrag(
            ActorPoseGizmoHandle handle,
            ActorPoseGizmoPhase phase,
            float screenX,
            float screenY,
            const RE::NiTransform* pickedPoleHelper = nullptr,
            const RE::NiTransform* pickedPoleEffector = nullptr) noexcept;
        void PointerInput(
            ActorPosePointerPhase phase,
            float screenX,
            float screenY) noexcept;
        [[nodiscard]] bool ToggleConstraintPick() noexcept;

        [[nodiscard]] bool ResetSelected() noexcept;
        void ResetAll() noexcept;
        void BeginAuthoringTransaction() noexcept;
        void CommitAuthoringTransaction(std::string_view label = "EDIT") noexcept;
        void CancelAuthoringTransaction() noexcept;
        [[nodiscard]] bool SavePoseSlot(std::uint32_t slot) noexcept;
        [[nodiscard]] bool LoadPoseSlot(std::uint32_t slot) noexcept;
        [[nodiscard]] bool Undo() noexcept;
        [[nodiscard]] bool Redo() noexcept;
        [[nodiscard]] bool ToggleMirrorMode() noexcept;
        [[nodiscard]] bool ToggleCrossMode() noexcept;
        [[nodiscard]] bool ToggleAnimatedObjects() noexcept;
        [[nodiscard]] bool TogglePinSelected() noexcept;
        [[nodiscard]] bool ToggleIkMode() noexcept;
        [[nodiscard]] bool TogglePoleSelected() noexcept;
        [[nodiscard]] bool AnimatedObjectsEnabled() const noexcept { return animatedObjectsEnabled_; }

        void ApplyPostAnimation(RE::Actor* actor, bool includeDrawnWeapon = true) noexcept;
        // R45P3C: presentation has its own main-frame clock. It must remain
        // live even when no manual pose delta/headtracking boundary runs.
        void TickPresentation() noexcept;
        // R45P5ZQ: late New Pose breast world finalization after the complete
        // live Main::Update/FSMP chain. Edit Current audit reads only.
        void TickPostPhysicsPresentation() noexcept;
        void Release() noexcept;

        [[nodiscard]] ActorPoseSnapshot Snapshot() noexcept;

    private:
        struct CatalogBone final
        {
            std::string name{};
            std::string parentHelper{};
        };

        struct AttachmentConstraint final
        {
            std::string sourceName{};
            std::string targetParentName{};
            std::string originalParentName{};
            RE::NiTransform originalLocal{};
            RE::NiTransform constrainedLocal{};
            std::uintptr_t sourceAddress{};
        };

        struct AuthoringHistoryState final
        {
            std::unordered_map<std::string, ActorPoseDelta> poseByBone{};
            std::unordered_map<std::string, ActorPoseDelta> breastControlPose{};
            std::unordered_map<std::string, RE::NiPoint3> semanticControlsByBone{};
            std::unordered_map<std::string, AttachmentConstraint> attachmentConstraints{};
            // Bend priors are authored by Pole; history restores their values
            // only for pins still active. Pin membership/world targets stay live.
            std::unordered_map<std::string, RE::NiPoint3> pinnedPreferredLimbControls{};
        };

        struct PresentedAttachmentPickSphere final
        {
            std::string controlName{};
            RE::NiPoint3 center{};
            float radius{};
        };

        struct AnatomicalScaleLocalState final
        {
            float nativeScale{ 1.0F };
            float appliedScale{ 1.0F };
        };

        [[nodiscard]] RE::Actor* ResolveMuse() const noexcept;
        [[nodiscard]] bool BindMuse(bool rebuildCatalog) noexcept;
        void RebuildCatalog(RE::Actor* actor) noexcept;
        void Touch() noexcept { ++revision_; }
        void Bump(std::string status);
        [[nodiscard]] ActorPoseDelta* SelectedPose() noexcept;
        [[nodiscard]] const ActorPoseDelta* SelectedPose() const noexcept;
        [[nodiscard]] std::string MirrorCounterpartName(std::string_view boneName) const;
        [[nodiscard]] bool IsPinned(std::string_view boneName) const noexcept;
        [[nodiscard]] bool IsIkEffector(std::string_view boneName) const noexcept;
        [[nodiscard]] bool PoleMiddleWorldTransform(
            RE::NiAVObject* root, const std::string& effectorName,
            RE::NiTransform& out) const noexcept;
        [[nodiscard]] RE::NiTransform PoleHelperWorldTransform(
            RE::NiAVObject* root, const std::string& effectorName) const noexcept;
        [[nodiscard]] bool EnsurePoleTarget(RE::Actor* actor, const std::string& effectorName) noexcept;
        [[nodiscard]] bool ApplyPoleTarget(RE::Actor* actor, const std::string& effectorName, const RE::NiPoint3& poleTarget, const RE::NiTransform& effectorTarget) noexcept;
        void EnforcePinnedWorldConstraints(RE::Actor* actor, bool allowRootClamp = true) noexcept;
        [[nodiscard]] bool SyncPairedBoneFromSource(
            RE::Actor* actor, const std::string& sourceName, bool crossPhase) noexcept;
        [[nodiscard]] AuthoringHistoryState CaptureAuthoringState() const;
        void ApplyAuthoringState(const AuthoringHistoryState& state) noexcept;
        [[nodiscard]] static bool AuthoringStateEquivalent(
            const AuthoringHistoryState& a,
            const AuthoringHistoryState& b) noexcept;
        void RecordHistory(AuthoringHistoryState before, std::string_view label) noexcept;
        void ClearHistory() noexcept;
        void RestoreBoneLocal(RE::Actor* actor, const std::string& boneName) noexcept;
        void RestoreAllLocals(RE::Actor* actor) noexcept;
        [[nodiscard]] bool LoadReferencePose(RE::Actor* actor) noexcept;
        void ApplyReferencePoseBaseline(RE::Actor* actor, bool captureNative) noexcept;
        void CaptureReferenceBreastBase(RE::Actor* actor) noexcept;
        void CaptureReferencePoseAppliedLocals(RE::Actor* actor) noexcept;
        void RestoreReferencePoseNativeLocals(RE::Actor* actor) noexcept;
        void ClearReferencePoseState() noexcept;
        void RestoreAnatomicalScaleLocals(RE::NiAVObject* root) noexcept;
        void ApplyAnatomicalScale(RE::NiAVObject* root, const std::string& boneName, float scale) noexcept;
        [[nodiscard]] bool ApplyConstraintTarget(RE::Actor* actor, const std::string& targetName) noexcept;
        void MaintainAttachmentConstraints(RE::Actor* actor) noexcept;
        void RefreshAttachmentConstraintLocals(RE::Actor* actor) noexcept;
        [[nodiscard]] bool RestoreAttachmentConstraint(RE::Actor* actor, const std::string& sourceName) noexcept;
        void RestoreAllAttachmentConstraints(RE::Actor* actor) noexcept;
        [[nodiscard]] float StableHingeSign(
            RE::NiAVObject* root,
            const std::string& hingeBone,
            const std::string& childBone,
            bool foreArm,
            bool refresh = false) noexcept;
        [[nodiscard]] float StableSemanticRotationDirection(
            RE::NiAVObject* root,
            const std::string& boneName,
            std::size_t axis,
            const RE::NiMatrix3& controlFrame,
            const RE::NiPoint3& semanticControls,
            const RE::NiMatrix3& startManualRotate,
            float hingeSign) noexcept;
        [[nodiscard]] RE::NiPoint3 StableSemanticControlsFromPose(
            RE::NiAVObject* root,
            const std::string& boneName,
            const ActorPoseDelta& pose) noexcept;

        static void GatherSkeletonNodes(
            RE::NiAVObject* object,
            std::string_view nearestHelper,
            std::vector<CatalogBone>& out);
        static void GatherReferencePoseLocals(
            RE::NiAVObject* object,
            std::unordered_map<std::string, RE::NiTransform>& out);
        [[nodiscard]] static bool IsPoseNodeName(std::string_view name) noexcept;
        [[nodiscard]] static bool IsHelperBone(std::string_view name) noexcept;
        [[nodiscard]] static const char* ToolLabel(ActorPoseTool tool) noexcept;
        [[nodiscard]] static const char* SpaceLabel(ActorPoseSpace space) noexcept;
        [[nodiscard]] static std::string ActorLabel(RE::Actor* actor);
        [[nodiscard]] static bool ProjectWorld(const RE::NiPoint3& point, float& x, float& y, float& depth) noexcept;
        [[nodiscard]] bool BuildGizmoProjection(ActorPoseSnapshot& out, RE::Actor* actor) noexcept;
        [[nodiscard]] RE::NiTransform PresentationWorldTransform(
            RE::NiAVObject* root,
            std::string_view boneName) const noexcept;
        [[nodiscard]] RE::NiTransform AuthoringBaseWorldTransform(
            RE::NiAVObject* root,
            std::string_view boneName) const noexcept;
        [[nodiscard]] RE::NiMatrix3 TechnicalAuthoringFrameWorld(
            RE::NiAVObject* root,
            std::string_view boneName) const noexcept;
        void CapturePresentedAttachmentPickFrame(RE::NiAVObject* root) noexcept;
        void PublishWorldPresentation(RE::Actor* actor) noexcept;
        void ApplyPostPhysicsBreastChain(RE::Actor* actor) noexcept;
        void ArmBreastModeAudit(RE::Actor* actor, const char* event) noexcept;
        void TraceBreastModeAudit(RE::Actor* actor, const char* stage) const noexcept;
        void CancelGizmoDrag(bool restore) noexcept;

        bool editorOpen_{};
        RE::ActorHandle actorHandle_{};
        std::uint32_t actorFormId_{};
        std::string actorLabel_{ "None" };
        std::vector<CatalogBone> catalog_{};
        std::uint32_t catalogOffset_{};
        std::size_t selectedCatalogIndex_{ static_cast<std::size_t>(-1) };
        std::string selectedBone_{};
        std::uint8_t semanticHoverAxis_{ 0xFFu };
        ActorPoseTool tool_{ ActorPoseTool::Universal };
        ActorPoseSpace space_{ ActorPoseSpace::Local };
        ActorPoseBaseMode baseMode_{ ActorPoseBaseMode::CurrentAnimation };
        std::unordered_map<std::string, RE::NiTransform> referencePoseLocal_{};
        std::unordered_map<std::string, RE::NiTransform> referencePoseNativeLocal_{};
        std::unordered_map<std::string, RE::NiTransform> referencePoseLastAppliedLocal_{};
        std::string referencePoseModel_{};
        bool referenceBreastFinalizeTracePending_{};
        // Independent of the general apply trace budget; token travels to Draw.
        std::uint64_t breastAuditSequence_{};
        std::uint8_t breastAuditPhase_{};
        bool breastAuditPending_{};
        std::string breastAuditBone_{};

        std::unordered_map<std::string, ActorPoseDelta> poseByBone_{};
        static constexpr std::size_t kHistoryCapacity = 64U;
        std::vector<AuthoringHistoryState> undoHistory_{};
        std::vector<AuthoringHistoryState> redoHistory_{};
        AuthoringHistoryState historyTransactionStart_{};
        bool historyTransactionActive_{};
        // R45P5Y: live bilateral gesture-delta authoring. MIRROR applies only
        // movement since gesture begin to the counterpart's own baseline; CROSS
        // additionally opposes forward/back limb phase without absolute snapping.
        bool mirrorModeEnabled_{};
        bool crossModeEnabled_{};
        // R45P5Z generic attachment policy. ON preserves child/controller/runtime
        // local animation while Cinema authors only the attachment root.
        bool animatedObjectsEnabled_{ true };
        // R45P5ZK: explicit effector authoring. IK promotes the existing
        // Hand/Foot DirectMove chain; Pole holds a world bend target during drag; its mesh always uses the authored joint-local NIF anchor.
        bool ikModeEnabled_{ true };
        bool poleModeEnabled_{};
        std::string poleEffectorBone_{};
        // R45P5ZG: Pin is a persistent true world-space constraint, not only an
        // authoring-input lock. Foot/Hand effectors solve through their upstream
        // limb chain; other skeletal bones use exact world-target compensation.
        // Pin targets remain outside Undo/Redo so history cannot silently unpin.
        std::unordered_set<std::string> pinnedBones_{};
        std::unordered_map<std::string, RE::NiTransform> pinnedWorldTargets_{};
        // R45P5ZI: limb Pin keeps the semantic posture captured at PIN ON as
        // a soft solver prior so repeated parent motion cannot drift into a
        // mathematically valid but anatomically ugly knee/elbow configuration.
        std::unordered_map<std::string, RE::NiPoint3> pinnedPreferredLimbControls_{};
        bool pinConstraintSolving_{};
        std::uint32_t pinConstraintTraceBudget_{};
        // R45P4O: evaluated Breast01/02/03 authoring state used only for
        // helper/gizmo/pick presentation. It is a virtual control chain rooted
        // at Breast00 and never samples FSMP's final jiggle transforms.
        std::unordered_map<std::string, ActorPoseDelta> breastControlPose_{};
        // SOMBodyPoseStudio semantic controls are animator-facing coordinates,
        // separate from the stored rotation-vector matrix representation.
        // Keeping them explicit makes hard anatomical stops deterministic across
        // repeated grabs and lets parent motion carry descendants naturally.
        std::unordered_map<std::string, RE::NiPoint3> semanticControlsByBone_{};
        // R45P3P: cached control frames are evaluated outputs, not authoring
        // state. Constraint frame follows final upstream motion; semantic frame
        // removes derived shoulder assist so repeated Pose-mode grabs keep the
        // same Swing/Twist meaning.
        std::unordered_map<std::string, RE::NiMatrix3> constraintFrameWorldByBone_{};
        std::unordered_map<std::string, RE::NiMatrix3> semanticFrameWorldByBone_{};
        // Stable rig-direction properties. PoseStudio calibrates both physical
        // hinge sign and the cursor->semantic rotation direction once per
        // loaded rig/channel so a later pose cannot reverse the same control.
        std::unordered_map<std::string, float> stableHingeSignByBone_{};
        std::unordered_map<std::string, float> stableSemanticDirectionSignByKey_{};
        std::unordered_map<std::string, RE::NiTransform> lastNativeLocal_{};
        std::unordered_map<std::string, RE::NiTransform> lastAppliedLocal_{};
        // R45P5M: anatomy scale is authored on the selected NPC bone itself.
        // Native NiNode hierarchy inheritance is intentional: every child adapts
        // to the parent scale exactly as the rig normally would. Cinema restores
        // only the bone scale field between evaluation passes; animation T/R stay live.
        std::unordered_map<std::string, AnatomicalScaleLocalState> anatomicalScaleLocalState_{};
        // R45P5P: while NPC Root owns a manual offset, skinned geometry bounds
        // are rebuilt from NiSkinData per-bone spheres at the final post-Main
        // pose. This flag guarantees one native-bound refresh on reset/release.
        bool rootSkinnedBoundsRefreshActive_{};
        // R45P4Y: rendered attachment nodes (drawn weapon/shield/AnimObject)
        // can still be rewritten by the behavior/equipment graph every frame.
        // Lock their own LOCAL baseline while Cinema owns a manual delta; the
        // animated parent/hand remains live. Re-capture only when Skyrim
        // replaces the actual attachment authority node (equip/draw rebuild).
        std::unordered_map<std::string, std::uintptr_t> attachmentAuthorityAddress_{};
        // R45P5E Cinema-owned scene-parent constraints for live attachment
        // controls. Native objects remain native; only parent authority and a
        // stable target-local baseline are owned until Reset/Release.
        std::unordered_map<std::string, AttachmentConstraint> attachmentConstraints_{};
        // R45P5K: immutable attachment pick authority captured only from the
        // final post-Main presentation frame. Pointer input may run while the
        // live scene graph is back in Skyrim's native/intermediate pose, so it
        // must never use that frame to pick what the player still sees rendered.
        std::vector<PresentedAttachmentPickSphere> presentedAttachmentPickSpheres_{};
        std::uint32_t presentedAttachmentActorFormId_{};
        std::uint64_t presentedAttachmentFrameGeneration_{};
        // R45P5F explicit target list. Constraint selection is a UI list,
        // never a hidden world-helper click mode.
        std::vector<std::size_t> constraintTargetIndices_{};
        std::uint32_t constraintTargetOffset_{};
        bool constraintPickArmed_{};
        std::string constraintSource_{};

        bool gizmoDragging_{};
        ActorPoseGizmoHandle gizmoDragHandle_{ ActorPoseGizmoHandle::None };
        ActorPoseDelta gizmoDragStartPose_{};
        bool gizmoDragHadPose_{};
        RE::NiMatrix3 gizmoDragStartManualRotate_{};
        RE::NiTransform gizmoDragPreManualGlobal_{};
        RE::NiPoint3 gizmoDragConstraintAxisWorld_{ 1.0F, 0.0F, 0.0F };
        RE::NiPoint3 gizmoDragPlanePoint_{};
        RE::NiPoint3 gizmoDragPlaneNormal_{ 0.0F, 0.0F, 1.0F };
        RE::NiPoint3 gizmoDragStartHit_{};
        RE::NiPoint3 gizmoDragRotationStartVector_{};
        float gizmoDragStartX_{};
        float gizmoDragStartY_{};
        float gizmoDragLastX_{};
        float gizmoDragLastY_{};
        bool gizmoDragSemantic_{};
        bool gizmoDragSemanticHadControls_{};
        std::size_t gizmoDragSemanticAxis_{};
        RE::NiPoint3 gizmoDragSemanticStartControls_{};
        RE::NiPoint3 gizmoDragSemanticControls_{};
        float gizmoDragSemanticHingeSign_{ 1.0F };
        float gizmoDragSemanticDirectionSign_{ 1.0F };

        // R45P3O: SOMBodyPoseStudio Rotate parity. Advanced ROTATE still obeys
        // semantic joint ownership/limits; UpperArm/ForeArm axial roll is one
        // shared animator coordinate and therefore needs an immutable two-bone
        // snapshot for every drag.
        bool gizmoDragSharedArmRoll_{};
        std::string gizmoDragArmUpperBone_{};
        std::string gizmoDragArmForeBone_{};
        ActorPoseDelta gizmoDragArmUpperStartPose_{};
        ActorPoseDelta gizmoDragArmForeStartPose_{};
        RE::NiPoint3 gizmoDragArmUpperStartControls_{};
        RE::NiPoint3 gizmoDragArmForeStartControls_{};
        bool gizmoDragArmUpperHadPose_{};
        bool gizmoDragArmForeHadPose_{};
        bool gizmoDragArmUpperHadSemantic_{};
        bool gizmoDragArmForeHadSemantic_{};
        float gizmoDragArmForeHingeSign_{ 1.0F };

        float gizmoDragPivotX_{};
        float gizmoDragPivotY_{};
        float gizmoDragScreenAxisX_{ 1.0F };
        float gizmoDragScreenAxisY_{};
        float gizmoDragScreenWorldScale_{ 2.0F };
        float gizmoDragScreenWidth_{ 1920.0F };
        float gizmoDragScreenHeight_{ 1080.0F };
        float gizmoDragPixelsToWorld_{ 0.25F };
        float gizmoDragStartAngle_{};
        float gizmoDragStartRadius_{ 0.05F };
        bool gizmoDragScreenLinearReady_{};
        bool gizmoDragRayPlaneReady_{};
        bool gizmoDragRotationScreenReady_{};
        std::uint32_t gizmoDragUpdateCount_{};

        // R45P3K: semantic helper Direct Move transaction. The selected Hand/Foot
        // is a target/effector; proximal and middle joints own the actual pose.
        bool directMoveActive_{};
        bool directMoveIsFoot_{};
        bool directMoveIsHand_{};
        bool directMoveIsRoot_{};
        std::string directMoveProximalBone_{};
        std::string directMoveMiddleBone_{};
        std::string directMoveTargetBone_{};
        ActorPoseDelta directMoveProximalStartPose_{};
        ActorPoseDelta directMoveMiddleStartPose_{};
        RE::NiPoint3 directMoveProximalStartControls_{};
        RE::NiPoint3 directMoveMiddleStartControls_{};
        // Immutable mouse-down transaction snapshot, matching
        // SOMBodyPoseStudio::RestorePoseEditStartForPreview().
        std::unordered_map<std::string, ActorPoseDelta> directMovePoseSnapshot_{};
        std::unordered_map<std::string, RE::NiPoint3> directMoveSemanticSnapshot_{};
        bool directMoveProximalHadPose_{};
        bool directMoveMiddleHadPose_{};
        bool directMoveProximalHadSemantic_{};
        bool directMoveMiddleHadSemantic_{};
        RE::NiPoint3 directMoveStartWorld_{};
        RE::NiPoint3 directMovePlaneRight_{ 1.0F, 0.0F, 0.0F };
        RE::NiPoint3 directMovePlaneUp_{ 0.0F, 0.0F, 1.0F };
        RE::NiPoint3 directMoveLastOffset_{};
        RE::NiPoint3 directMoveWorkingQ_{};
        RE::NiPoint3 directMovePreviousDeltaQ_{};
        RE::NiPoint3 directMoveJacobianRight_{};
        RE::NiPoint3 directMoveJacobianUp_{};
        bool directMoveJacobianValid_{};
        float directMoveMidHingeSign_{ 1.0F };

        // R45P5ZK Pole Vector drag reuses the generated world Move gizmo.
        bool gizmoDragPole_{};
        bool gizmoDragPoleMoved_{};
        RE::NiPoint3 gizmoDragPoleLastAcceptedTarget_{};
        RE::NiPoint3 gizmoDragPoleStartTarget_{};
        RE::NiTransform gizmoDragPoleEffectorTarget_{};

        std::string status_{ "POSE READY" };
        std::uint64_t revision_{};
        std::uint32_t applyTraceBudget_{};
    };
}
