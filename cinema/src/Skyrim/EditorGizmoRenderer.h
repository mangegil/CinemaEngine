#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>

namespace Cinema::Skyrim
{
    enum class EditorGizmoMode : std::uint8_t
    {
        Move = 0,
        Rotate,
        Scale,
        Yaw
    };

    struct EditorGizmoTransform final
    {
        float x{};
        float y{};
        float z{};
        float scale{ 1.0F };
        // Row-major local orientation. Lighting leaves identity; Pose Studio
        // publishes the selected bone's live world orientation.
        std::array<float, 9> rotation{
            1.0F, 0.0F, 0.0F,
            0.0F, 1.0F, 0.0F,
            0.0F, 0.0F, 1.0F
        };
    };

    struct EditorPoseMarkerTransform final
    {
        EditorGizmoTransform transform{};
        std::uint16_t meshIndex{ 0xFFFFu };
        std::uint16_t catalogIndex{ 0xFFFFu };
        bool selected{};
        // R45P5ZR: immutable audit metadata, no effect on geometry or picking.
        std::uint64_t breastAuditSequence{};
        std::uint8_t breastAuditPhase{};
        bool breastAuditReference{};
        EditorGizmoTransform effectorWorld{};
        bool effectorWorldValid{};
        EditorGizmoTransform poleMiddleWorld{};
        bool poleMiddleWorldValid{};
    };

    enum class EditorPoseSemanticKind : std::uint8_t
    {
        Bend = 0,
        Swing,
        Twist,
        Orient
    };

    struct EditorPoseSemanticGuide final
    {
        EditorGizmoTransform transform{};
        std::array<float, 3> arcStart{};
        std::array<float, 3> arcEnd{};
        std::array<float, 3> current{};
        std::array<bool, 3> axisVisible{};
        // Per-axis radial expansion. 1.0 preserves the original semantic arc
        // size; ActorPoseRuntime raises only the axes whose helper envelope
        // would otherwise swallow the visible/pickable guide.
        std::array<float, 3> radiusMultiplier{ 1.0F, 1.0F, 1.0F };
        std::uint8_t highlightAxis{ 0xFFu };
        bool highlightActive{};
        std::array<EditorPoseSemanticKind, 3> kind{
            EditorPoseSemanticKind::Orient,
            EditorPoseSemanticKind::Orient,
            EditorPoseSemanticKind::Orient
        };
        bool visible{};
    };

    struct EditorPosePickResult final
    {
        std::uint16_t catalogIndex{ 0xFFFFu };
        float screenDistanceSq{};
        float depth{ 1.0F };
        bool exactSurface{};
        bool projectionReady{};
        bool valid{};
        EditorPoseMarkerTransform marker{};
    };

    struct EditorPoseSemanticPickResult final
    {
        std::uint8_t axis{ 0xFFu };
        float screenDistanceSq{};
        bool projectionReady{};
        bool valid{};
    };

    struct EditorPoseTechnicalGizmoPickResult final
    {
        std::uint8_t axis{ 0xFFu };
        float screenDistanceSq{};
        bool protectedZone{};
        bool projectionReady{};
        bool valid{};
    };

    struct EditorWorldGizmoPickResult final
    {
        std::uint8_t handle{};
        float screenDistanceSq{}, worldExtent{}, pixelWidth{}, pixelHeight{};
        float pivotX{}, pivotY{};
        std::array<float, 3> axisX{}, axisY{};
        std::array<bool, 3> axisVisible{};
        bool protectedZone{}, projectionReady{}, valid{};
        std::array<float, 16> projection{};
        std::array<float, 4> viewport{};
        std::array<float, 3> worldPivot{};
    };

    struct EditorGizmoScreenSnapshot final
    {
        std::uint32_t formId{};
        EditorGizmoMode mode{ EditorGizmoMode::Move };
        float pivotX{};
        float pivotY{};
        std::array<float, 3> axisX{};
        std::array<float, 3> axisY{};
        std::array<bool, 3> axisVisible{};
        bool valid{};
    };

    class EditorGizmoRenderer final
    {
    public:
        static EditorGizmoRenderer& GetSingleton() noexcept;
        [[nodiscard]] bool Install() noexcept;
        static constexpr std::size_t kMaxPoseMarkers = 96;
        [[nodiscard]] static int PoseHelperMeshIndex(std::string_view boneName) noexcept;
        [[nodiscard]] static float PoseHelperMeshPlaneRadius(
            std::string_view boneName, std::size_t axis) noexcept;

        void PublishWorld(const EditorGizmoTransform& transform,
            std::uint32_t formId, EditorGizmoMode mode, bool xray = false) noexcept;
        void PublishPoseWorld(
            const std::array<EditorPoseMarkerTransform, kMaxPoseMarkers>& markers,
            std::size_t markerCount,
            const EditorGizmoTransform& gizmo,
            const EditorPoseSemanticGuide& semanticGuide,
            std::uint32_t actorFormId,
            EditorGizmoMode mode,
            bool gizmoVisible) noexcept;
        [[nodiscard]] bool GetScreenSnapshot(EditorGizmoScreenSnapshot& out) noexcept;
        [[nodiscard]] bool PickPoseMarker(float screenX, float screenY,
            std::uint32_t actorFormId, EditorPosePickResult& out) noexcept;
        [[nodiscard]] bool GetPresentedPoseMarker(std::uint16_t markerId,
            std::uint32_t actorFormId, EditorPoseMarkerTransform& out) noexcept;
        [[nodiscard]] bool PickPoseSemanticGuide(float screenX, float screenY,
            std::uint32_t actorFormId, EditorPoseSemanticPickResult& out) noexcept;
        [[nodiscard]] bool PickPoseTechnicalGizmo(float screenX, float screenY,
            std::uint32_t actorFormId, EditorPoseTechnicalGizmoPickResult& out) noexcept;
        [[nodiscard]] bool PickWorldTechnicalGizmo(float screenX, float screenY,
            std::uint32_t formId, EditorWorldGizmoPickResult& out) noexcept;
        void Clear() noexcept;
        void ClearPose() noexcept;

    private:
        struct Impl;
        EditorGizmoRenderer() = default;
        static long __stdcall PresentHook(void* swapChain, unsigned int syncInterval, unsigned int flags) noexcept;
        [[nodiscard]] bool Render(void* swapChain) noexcept;
        [[nodiscard]] bool EnsureDeviceObjects(void* swapChain) noexcept;
        void ReleaseDeviceObjects() noexcept;

        std::mutex mutex_{};
        EditorGizmoTransform transform_{};
        std::uint32_t formId_{};
        EditorGizmoMode mode_{ EditorGizmoMode::Move };
        EditorGizmoScreenSnapshot screenSnapshot_{};
        bool visible_{};

        std::array<EditorPoseMarkerTransform, kMaxPoseMarkers> poseMarkers_{};
        std::size_t poseMarkerCount_{};
        EditorGizmoTransform poseGizmoTransform_{};
        EditorPoseSemanticGuide poseSemanticGuide_{};
        std::uint32_t poseActorFormId_{};
        EditorGizmoMode poseGizmoMode_{ EditorGizmoMode::Rotate };
        bool poseVisible_{};
        bool poseGizmoVisible_{};

        // R45P3M: last-presented pose state is the picking authority. The helper
        // user sees and the helper hit-test therefore share the exact same
        // D3D model/projection/viewport frame instead of re-projecting through
        // NiCamera on the gameplay thread.
        std::array<EditorPoseMarkerTransform, kMaxPoseMarkers> presentedPoseMarkers_{};
        std::size_t presentedPoseMarkerCount_{};
        EditorGizmoTransform presentedPoseGizmoTransform_{};
        EditorGizmoMode presentedPoseGizmoMode_{ EditorGizmoMode::Rotate };
        bool presentedPoseGizmoVisible_{};
        EditorPoseSemanticGuide presentedPoseSemanticGuide_{};
        std::uint32_t presentedPoseActorFormId_{};
        std::array<float, 16> presentedPoseProjView_{};
        float presentedPoseViewportX_{};
        float presentedPoseViewportY_{};
        float presentedPoseViewportWidth_{};
        float presentedPoseViewportHeight_{};
        float presentedPoseBackBufferWidth_{};
        float presentedPoseBackBufferHeight_{};
        bool presentedPoseProjectionValid_{};

        // R45W2: independent World frame. Pose picking/publication is unchanged.
        EditorGizmoTransform presentedWorldGizmoTransform_{};
        EditorGizmoMode presentedWorldGizmoMode_{ EditorGizmoMode::Move };
        std::uint32_t presentedWorldFormId_{};
        std::array<float, 16> presentedWorldProjView_{};
        float presentedWorldViewportX_{}, presentedWorldViewportY_{};
        float presentedWorldViewportWidth_{}, presentedWorldViewportHeight_{};
        float presentedWorldBackBufferWidth_{}, presentedWorldBackBufferHeight_{};
        bool presentedWorldProjectionValid_{}, worldXray_{};

        bool installed_{};
        Impl* impl_{};
    };
}
