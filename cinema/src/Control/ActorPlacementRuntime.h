#pragma once

#include "RE/Skyrim.h"
#include "Control/ActorPlacementPolicy.h"
#include "Control/GeneralWorldEditorRuntime.h"

namespace Cinema::Control
{
    struct ActorPlacementSnapshot final
    {
        bool editorEnabled{}, selectedLive{}, writable{}, modified{}, dragActive{}, canUndo{}, canRedo{}, resettable{};
        std::uint16_t rawScale{100};
        std::uint32_t actorFormId{};
        WorldObjectTool tool{ WorldObjectTool::Move };
        std::string actorLabel{ "Select an actor" }, status{ "ACTOR PLACEMENT READY" };
        std::uint64_t revision{};
    };

    // Owns whole-reference placement and movement holds. Bone, animation,
    // headtrack and physics writers retain their existing owners.
    class ActorPlacementRuntime final
    {
    public:
        static ActorPlacementRuntime& GetSingleton() noexcept;
        void BeginSession() noexcept;
        void Release() noexcept;
        void Tick(bool interactive) noexcept;
        void SuspendInteraction() noexcept;
        void SetEditorEnabled(bool enabled) noexcept;
        bool EditorEnabled() const noexcept { return editorEnabled_; }
        void SetTool(WorldObjectTool tool) noexcept;
        void ScaleSlider(WorldObjectPointerPhase phase, std::int32_t permille, std::uint32_t expectedFormId) noexcept;
        void ResetSelected() noexcept;
        void Undo() noexcept;
        void Redo() noexcept;
        void PointerInput(WorldObjectPointerPhase phase, float x, float y) noexcept;
        [[nodiscard]] ActorPlacementSnapshot Snapshot() const;
        [[nodiscard]] bool OwnsMovementHold(std::uint32_t actor) const noexcept;
        [[nodiscard]] bool ReleaseMovementForBehavior(RE::Actor* actor) noexcept;
        [[nodiscard]] bool BeginBehaviorMovement(RE::Actor* actor) noexcept;
        void ObserveBehaviorMovement(RE::Actor* actor) noexcept;
        void EndBehaviorMovement(RE::Actor* actor) noexcept;
        [[nodiscard]] bool FaceBehaviorDestination(RE::Actor* actor,float yaw) noexcept;

    private:
        struct ActorTransform final
        {
            RE::NiPoint3 position{};
            float yaw{}, scale{ 1.0F };
            std::uint16_t rawScale{ 100 };
        };
        struct ActorLease final
        {
            bool used{}, modified{}, holdOwned{}, retired{};
            std::uint32_t formId{};
            RE::ActorHandle handle{};
            RE::NiPointer<RE::NiAVObject> root;
            RE::TESObjectCELL* cell{};
            ActorTransform baseline{}, current{};
            ActorPlacementPolicy::PathStamp path{};
            ActorPlacementPolicy::FurnitureBinding furniture{};
            ActorPlacementPolicy::OwnedScale scaleOwner{};
        };
        enum class GizmoHandle : std::uint8_t
        {
            None, MoveX, MoveY, MoveZ, MoveXY, MoveXZ, MoveYZ,
            RotateX, RotateY, RotateZ, ScaleUniform
        };
        struct DragState final
        {
            bool active{}, changed{}, slider{};
            GizmoHandle handle{ GizmoHandle::None };
            std::uint32_t formId{};
            ActorTransform start{};
            ActorPlacementPolicy::FurnitureBinding furniture{};
            float startScreenX{}, startScreenY{}, pivotScreenX{}, pivotScreenY{};
            std::array<float, 3> axisScreenX{}, axisScreenY{};
            std::array<bool, 3> axisScreenValid{};
            float startAngle{}, startRadius{}, worldExtent{}, pixelWidth{}, pixelHeight{};
            std::array<double, 16> rotationInverseProjection{};
            std::array<float, 4> rotationViewport{};
            RE::NiPoint3 worldPivot{}, rotationAxis{}, rotationStartVector{};
            bool rotationPlaneReady{};
            GeneralWorldEditorPolicy::RotationGesture rotation{};
        };
        static RE::Actor* Resolve(std::uint32_t id) noexcept;
        static bool SceneOwned(RE::Actor* actor) noexcept;
        static bool Eligible(RE::Actor* actor) noexcept;
        static ActorTransform CaptureTransform(RE::Actor* actor) noexcept;
        static ActorPlacementPolicy::FurnitureBinding CaptureFurniture(RE::Actor* actor) noexcept;
        static bool SameTransform(const ActorTransform& a, const ActorTransform& b) noexcept;
        ActorPlacementPolicy::EditAccess InspectAccess(RE::Actor* actor) const noexcept;
        void ReportAccess(const char* boundary, bool force = false) noexcept;
        ActorLease* FindLease(std::uint32_t id) noexcept;
        const ActorLease* FindLease(std::uint32_t id) const noexcept;
        ActorLease* EnsureLease(RE::Actor* actor) noexcept;
        bool ApplyTransform(ActorLease& lease, const ActorTransform& target, bool restoring = false) noexcept;
        ActorPlacementPolicy::ScaleRestore RestoreOwnedScale(ActorLease& lease, const char* boundary) noexcept;
        void ReleaseHold(ActorLease& lease) noexcept;
        void Select(RE::Actor* actor) noexcept;
        bool BeginDrag(GizmoHandle handle, float x, float y) noexcept;
        void UpdateDrag(float x, float y) noexcept;
        void EndDrag(float x, float y) noexcept;
        void FinishDrag(bool cancel) noexcept;
        RE::NiPoint3 GizmoPivot(RE::Actor* actor) noexcept;
        void PublishGizmo() noexcept;
        void ClearGizmo() noexcept;
        void PushHistory(std::uint32_t id, const ActorTransform& before, const ActorTransform& after) noexcept;
        void Bump(std::string status = {});

        bool sessionActive_{}, editorEnabled_{}, gizmoPublished_{}, interactive_{};
        std::uint32_t selectedFormId_{};
        WorldObjectTool tool_{ WorldObjectTool::Move };
        std::array<ActorLease, 32> leases_{};
        GeneralWorldEditorPolicy::History<ActorTransform, 96> history_{};
        Cinema::Skyrim::EditorWorldGizmoPickResult pickFrame_{};
        DragState drag_{};
        bool pointerMovePending_{};
        float pendingPointerX_{}, pendingPointerY_{};
        RE::NiPointer<RE::NiAVObject> pivotRoot_;
        RE::NiPoint3 pivotLocal_{};
        std::uint64_t revision_{};
        std::uint64_t accessReportKey_{ ~std::uint64_t{} };
        std::string status_{ "ACTOR PLACEMENT READY" };
    };
}
