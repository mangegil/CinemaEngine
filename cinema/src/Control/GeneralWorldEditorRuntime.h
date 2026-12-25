#pragma once

#include "RE/Skyrim.h"
#include "Control/GeneralWorldEditorPolicy.h"
#include "Skyrim/EditorGizmoRenderer.h"

#include <array>
#include <cstdint>
#include <string>

namespace Cinema::Control
{
    enum class WorldObjectTool : std::uint8_t
    {
        Move = 0,
        Rotate,
        Scale
    };

    enum class WorldObjectCategory : std::uint8_t
    {
        None = 0,
        Static,
        Architecture,
        Furniture,
        AnimatedObject,
        Tree,
        Marker,
        MovableStatic,
        Activator
    };

    enum class WorldObjectPointerPhase : std::uint8_t
    {
        Press = 0,
        Move,
        Release
    };

    struct GeneralWorldUiSnapshot final
    {
        bool sessionActive{};
        bool editorEnabled{};
        bool selected{};
        bool selectedLive{};
        bool modified{};
        bool dragActive{};
        std::uint16_t rawScale{100};
        bool canUndo{};
        bool canRedo{};
        std::uint32_t selectedFormId{};
        WorldObjectTool tool{ WorldObjectTool::Move };
        WorldObjectCategory category{ WorldObjectCategory::None };
        std::string selectedLabel{ "Click a world object" };
        std::string categoryLabel{ "NONE" };
        std::string status{ "WORLD OBJECTS READY" };
        std::uint64_t revision{};
    };

    class GeneralWorldEditorRuntime final
    {
    public:
        static GeneralWorldEditorRuntime& GetSingleton() noexcept;

        void BeginSession() noexcept;
        void Release() noexcept;
        void Tick(bool interactive) noexcept;
        void SuspendInteraction() noexcept;
        void SetEditorEnabled(bool enabled) noexcept;
        bool EditorEnabled() const noexcept { return editorEnabled_; }

        void ToggleEditor() noexcept;
        void SetMarkerOnly(bool enabled) noexcept;
        void SelectReference(RE::TESObjectREFR* ref) noexcept;
        [[nodiscard]] std::uint32_t PickMarkerFormIdAtNormalized(float x,float y) noexcept;
        [[nodiscard]] std::uint32_t PickTravelFormIdAtNormalized(float x,float y,std::uint32_t kind) noexcept;
        void ForgetReference(std::uint32_t id) noexcept;
        void DeselectMarker() noexcept;
        void SetTool(WorldObjectTool tool) noexcept;
        void ScaleSlider(WorldObjectPointerPhase phase, std::int32_t permille, std::uint32_t expectedFormId) noexcept;
        void ResetSelected() noexcept;
        void Undo() noexcept;
        void Redo() noexcept;
        void PointerInput(WorldObjectPointerPhase phase, float screenX, float screenY) noexcept;

        [[nodiscard]] GeneralWorldUiSnapshot Snapshot() const;

    private:
        struct ObjectTransform final
        {
            RE::NiPoint3 position{};
            RE::NiPoint3 angle{};
            float scale{ 1.0F };
            std::uint16_t rawScale{ 100 };
        };

        struct ObjectLease final
        {
            bool used{};
            bool modified{};
            std::uint32_t formId{};
            RE::ObjectRefHandle handle{};
            std::uint32_t baseId{};
            float rootScaleFactor{ 1.0F };
            RE::NiPointer<RE::NiAVObject> root;
            RE::NiTransform baselineLocal{};
            ObjectTransform baseline{};
            ObjectTransform current{};
        };

        enum class GizmoHandle : std::uint8_t
        {
            None = 0,
            MoveX,
            MoveY,
            MoveZ,
            MoveXY,
            MoveXZ,
            MoveYZ,
            RotateX,
            RotateY,
            RotateZ,
            ScaleUniform
        };

        struct DragState final
        {
            bool active{};
            bool changed{};
            bool slider{};
            GizmoHandle handle{ GizmoHandle::None };
            std::uint32_t formId{};
            ObjectTransform start{};
            float startScreenX{};
            float startScreenY{};
            float pivotScreenX{};
            float pivotScreenY{};
            std::array<float, 3> axisScreenX{};
            std::array<float, 3> axisScreenY{};
            std::array<bool, 3> axisScreenValid{};
            float startAngle{};
            float startRadius{}, worldExtent{}, pixelWidth{}, pixelHeight{};
            std::array<double, 16> rotationInverseProjection{};
            std::array<float, 4> rotationViewport{};
            RE::NiPoint3 worldPivot{}, rotationAxis{}, rotationStartVector{};
            bool rotationPlaneReady{};
            GeneralWorldEditorPolicy::RotationGesture rotation{};
        };

        struct PickProjection final
        {
            std::array<float, 16> projection{};
            std::array<float, 4> viewport{ 0, 0, 1, 1 };
            float pixelWidth{ 1 }, pixelHeight{ 1 };
        };

        struct VisualPivot final
        {
            std::uint32_t formId{};
            RE::NiPointer<RE::NiAVObject> root;
            RE::NiPoint3 localCenter{};
            bool fromGeometry{};
        };

        [[nodiscard]] static RE::TESObjectREFR* Resolve(std::uint32_t formId) noexcept;
        [[nodiscard]] static WorldObjectCategory Classify(const RE::TESObjectREFR* ref) noexcept;
        [[nodiscard]] static bool IsEligible(const RE::TESObjectREFR* ref) noexcept;
        [[nodiscard]] static const char* CategoryName(WorldObjectCategory category) noexcept;
        [[nodiscard]] static ObjectTransform CaptureTransform(RE::TESObjectREFR* ref) noexcept;
        static bool SameTransform(const ObjectTransform& a, const ObjectTransform& b) noexcept;
        bool ApplyTransform(ObjectLease& lease, const ObjectTransform& transform, bool restoring = false) noexcept;
        [[nodiscard]] ObjectLease* FindLease(std::uint32_t formId) noexcept;
        [[nodiscard]] const ObjectLease* FindLease(std::uint32_t formId) const noexcept;
        [[nodiscard]] ObjectLease* EnsureLease(RE::TESObjectREFR* ref) noexcept;
        void RestoreAll() noexcept;
        void Select(RE::TESObjectREFR* ref) noexcept;
        void ClearSelection(const char* reason) noexcept;
        [[nodiscard]] RE::TESObjectREFR* PickReference(float screenX, float screenY,bool markersOnly=false,std::uint32_t travelKind=0) noexcept;
        [[nodiscard]] bool ScreenRay(float screenX, float screenY, RE::NiPoint3& origin,
            RE::NiPoint3& direction, PickProjection& view) const noexcept;
        [[nodiscard]] GizmoHandle PickGizmo(float screenX, float screenY) noexcept;
        [[nodiscard]] bool BeginDrag(GizmoHandle handle, float screenX, float screenY) noexcept;
        void UpdateDrag(float screenX, float screenY) noexcept;
        void EndDrag(float screenX, float screenY) noexcept;
        void FinishDrag(bool cancel) noexcept;
        [[nodiscard]] RE::NiPoint3 GizmoPivot(RE::TESObjectREFR* ref) noexcept;
        void PublishGizmo() noexcept;
        void ClearGizmo() noexcept;
        void PushHistory(std::uint32_t formId, const ObjectTransform& before, const ObjectTransform& after) noexcept;
        void Bump(std::string status = {});

        static constexpr std::size_t kMaxLeases = 96;
        static constexpr std::size_t kMaxHistory = 96;

        bool sessionActive_{};
        bool editorEnabled_{};
        bool markerOnly_{};
        std::uint32_t selectedFormId_{};
        WorldObjectTool tool_{ WorldObjectTool::Move };
        WorldObjectCategory selectedCategory_{ WorldObjectCategory::None };
        std::array<ObjectLease, kMaxLeases> leases_{};
        GeneralWorldEditorPolicy::History<ObjectTransform, kMaxHistory> history_{};
        Cinema::Skyrim::EditorWorldGizmoPickResult pickFrame_{};
        bool gizmoPublished_{};
        DragState drag_{};
        VisualPivot visualPivot_{};
        std::uint64_t tickCounter_{};
        std::uint64_t revision_{};
        std::string status_{ "WORLD OBJECTS READY" };
    };
}
