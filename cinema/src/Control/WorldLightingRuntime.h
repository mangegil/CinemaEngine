#pragma once

#include "RE/Skyrim.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Cinema::Control
{
    enum class CameraLightParameter : std::uint8_t
    {
        Brightness = 0,
        Contrast,
        Radius,
        Red,
        Green,
        Blue
    };

    enum class ExistingLightParameter : std::uint8_t
    {
        Brightness = 0,
        Falloff,
        Radius,
        Hue,
        Saturation,
        MotionSpeed,
        MotionIntensity,
        MotionMovement,
        Red,
        Green,
        Blue
    };

    enum class ExistingLightType : std::uint8_t
    {
        Omni = 0,
        OmniShadow,
        Spot,
        SpotShadow,
        HemiShadow
    };

    enum class ExistingLightMotionMode : std::uint8_t
    {
        Off = 0,
        Flicker,
        FlickerSlow,
        Pulse,
        PulseSlow
    };

    enum class ExistingLightGizmoMode : std::uint8_t
    {
        Move = 0,
        Rotate
    };

    enum class ExistingLightGizmoHandle : std::uint8_t
    {
        None = 0,
        MoveX,
        MoveY,
        MoveZ,
        MoveXY,
        MoveXZ,
        MoveYZ,
        MoveScreen,
        RotateX,
        RotateY,
        RotateZ
    };

    enum class ExistingLightGizmoPhase : std::uint8_t
    {
        Begin = 0,
        Update,
        End
    };

    enum class ExistingLightPointerPhase : std::uint8_t
    {
        Press = 0,
        Move,
        Release
    };

    struct ExistingLightMarkerUi final
    {
        bool visible{};
        bool selected{};
        bool rotatable{};
        std::uint32_t formId{};
        std::uint32_t color{ 0xD6DCE6 };  // normalized live NiLight diffuse hue
        float screenX{};  // normalized 0..1, visible cloned marker bound-center projection
        float screenY{};
    };

    struct WorldLightingUiSnapshot final
    {
        static constexpr std::size_t kMaxExistingMarkers = 24;
        static constexpr std::size_t kRingPointCount = 25;  // 24 segments + closure

        bool sessionActive{};
        bool cameraLightEnabled{};
        bool cameraLightLive{};
        std::int32_t brightnessPermille{ 500 };
        std::int32_t brightnessPercent{ 100 };
        std::int32_t contrastPermille{ 500 };
        std::int32_t radiusPermille{ 430 };
        std::int32_t radiusUnits{ 800 };
        std::uint8_t red{ 255 };
        std::uint8_t green{ 255 };
        std::uint8_t blue{ 255 };
        std::int32_t huePermille{};
        std::int32_t saturationPermille{};

        // HF14A19R48 Existing Light Editor. These values describe only the
        // selected live placed-light instance; TESObjectLIGH base forms remain
        // immutable. Scalar controls are relative to the live baseline captured
        // by the session lease (500 permille == original/1.0x).
        bool existingEditorEnabled{};
        bool existingSelected{};
        bool existingLive{};
        bool existingEnabled{};
        bool existingRotatable{};
        bool existingModified{};
        std::uint32_t existingSelectedFormId{};
        std::int32_t existingBrightnessPermille{ 500 };
        std::int32_t existingBrightnessPercent{ 100 };
        std::int32_t existingFalloffPermille{ 500 };
        std::int32_t existingRadiusPermille{ 500 };
        std::int32_t existingRadiusUnits{};
        std::int32_t existingHuePermille{};
        std::int32_t existingSaturationPermille{};
        std::uint32_t existingColorRgb{ 0xFFFFFF };
        ExistingLightType existingType{ ExistingLightType::Omni };
        ExistingLightMotionMode existingMotionMode{ ExistingLightMotionMode::Off };
        std::int32_t existingMotionSpeedPermille{ 500 };
        std::int32_t existingMotionIntensityPermille{ 250 };
        std::int32_t existingMotionMovementPermille{ 250 };
        ExistingLightGizmoMode gizmoMode{ ExistingLightGizmoMode::Move };
        std::string existingSelectedLabel{ "NO LIGHT SELECTED" };

        // R48H keeps these legacy fields ABI-local for UI snapshot continuity,
        // but projected radius geometry is disabled because Scaleform has no scene
        // depth/occlusion. The authoritative radius remains existingRadiusUnits.
        bool existingInfluenceVisible{};
        std::uint32_t existingInfluenceColor{ 0xD6DCE6 };
        std::int32_t existingInfluenceRadiusUnits{};
        std::array<std::array<float, kRingPointCount>, 3> existingInfluenceRingX{};
        std::array<std::array<float, kRingPointCount>, 3> existingInfluenceRingY{};
        std::array<bool, 3> existingInfluenceRingVisible{};

        std::uint32_t existingMarkerCount{};
        std::array<ExistingLightMarkerUi, kMaxExistingMarkers> existingMarkers{};

        bool gizmoVisible{};
        float gizmoPivotX{};
        float gizmoPivotY{};
        std::array<float, 3> gizmoAxisX{};
        std::array<float, 3> gizmoAxisY{};
        std::array<bool, 3> gizmoAxisVisible{};
        std::array<std::array<float, kRingPointCount>, 3> gizmoRingX{};
        std::array<std::array<float, kRingPointCount>, 3> gizmoRingY{};
        std::array<bool, 3> gizmoRingVisible{};

        // R45L7 Add New Light browser. Catalog is built lazily from loaded
        // TESObjectLIGH records and grouped by source plugin.
        static constexpr std::size_t kAddVisibleRows = 5;
        bool addCatalogReady{};
        std::uint32_t addSourceIndex{};
        std::uint32_t addSourceCount{ 1 };
        std::uint32_t addTotalFiltered{};
        std::uint32_t addScrollStart{};
        std::int32_t addSelectedVisibleSlot{ -1 };
        std::uint32_t addVisibleCount{};
        std::array<std::string, kAddVisibleRows> addRowLabels{};
        std::string addSourceLabel{ "ALL PLUGINS" };
        std::string addSelectedInfo{ "Select a light record" };

        std::string status{ "LIGHTING READY" };
        std::uint64_t revision{};
    };

    // WORLD Lighting runtime.
    //
    // Camera Light and Cinema duplicate lights are Cinema-owned and session-scoped.
    // Existing Light Editor leases live NiLight instances from placed LIGH refs,
    // Light Placer, or Cinema-owned duplicates. Shared TESObjectLIGH base data is
    // never mutated. Every touched existing live field is snapshot before first
    // write and exact-restored at Cinema session end or RESET LIGHT. UI hide is not
    // a lighting lifecycle boundary; Cinema-owned duplicates are destroyed only at
    // the Cinema session boundary.
    class WorldLightingRuntime final
    {
    public:
        static WorldLightingRuntime& GetSingleton() noexcept;

        void BeginSession() noexcept;
        void Release() noexcept;
        void Tick() noexcept;

        void ToggleCameraLight() noexcept;
        void SetCameraLightParameter(CameraLightParameter parameter, std::int32_t permille) noexcept;
        void SetCameraLightPalette(std::int32_t huePermille, std::int32_t saturationPermille) noexcept;

        void ToggleExistingEditor() noexcept;
        void SelectExistingLight(std::uint32_t formId) noexcept;
        void ToggleSelectedExistingLight() noexcept;
        void SetExistingLightParameter(ExistingLightParameter parameter, std::int32_t permille) noexcept;
        void SetSelectedExistingLightType(ExistingLightType type) noexcept;
        void SetSelectedExistingLightMotionMode(ExistingLightMotionMode mode) noexcept;
        void SetExistingGizmoMode(ExistingLightGizmoMode mode) noexcept;
        void ResetSelectedExistingLight() noexcept;
        void DuplicateSelectedExistingLight() noexcept;

        void EnsureAddCatalog() noexcept;
        void CycleAddSource(bool forward) noexcept;
        void ScrollAddCatalog(bool down, std::uint32_t rows = 1) noexcept;
        void SelectAddVisibleSlot(std::uint32_t slot) noexcept;
        void AddSelectedCatalogLight() noexcept;

        void GizmoDrag(ExistingLightGizmoHandle handle, ExistingLightGizmoPhase phase, float screenX, float screenY) noexcept;
        void CancelGizmoDrag() noexcept;
        void PointerInput(ExistingLightPointerPhase phase, float screenX, float screenY) noexcept;

        [[nodiscard]] WorldLightingUiSnapshot Snapshot() const;

    private:
        struct LiveExistingBaseline final
        {
            bool captured{};
            std::uintptr_t representationKey{};
            bool appCulled{};
            RE::NiColor ambient{};
            RE::NiColor diffuse{};
            RE::NiPoint3 radius{};
            float fade{};
            bool pointLight{};
            float constAttenuation{};
            float linearAttenuation{};
            float quadraticAttenuation{};
            RE::NiTransform local{};
        };

        enum class ExistingLightSource : std::uint8_t
        {
            PlacedLigh = 0,
            LightPlacer,
            CinemaDuplicate
        };

        struct ExistingLightLease final
        {
            bool used{};
            std::uint32_t formId{};  // internal selection token; vanilla keeps the real FormID
            ExistingLightSource source{ ExistingLightSource::PlacedLigh };
            std::uint32_t hostFormId{};
            std::uint32_t baseLightFormId{};
            RE::BSFixedString runtimeLightName{};
            bool enabledOverride{};
            bool brightnessOverride{};
            bool falloffOverride{};
            bool colorOverride{};
            bool radiusOverride{};
            bool transformOverride{};
            bool motionOverride{};
            bool enabled{ true };
            std::int32_t brightnessPermille{ 500 };
            std::int32_t falloffPermille{ 500 };
            std::int32_t radiusPermille{ 500 };
            std::int32_t huePermille{};
            std::int32_t saturationPermille{};
            std::uint8_t colorRed{ 255 };
            std::uint8_t colorGreen{ 255 };
            std::uint8_t colorBlue{ 255 };
            ExistingLightMotionMode motionMode{ ExistingLightMotionMode::Off };
            std::int32_t motionSpeedPermille{ 500 };
            std::int32_t motionIntensityPermille{ 250 };
            std::int32_t motionMovementPermille{ 250 };
            RE::NiPoint3 targetWorldTranslate{};
            RE::NiMatrix3 targetWorldRotate{};
            LiveExistingBaseline baseline{};
        };

        struct ExistingCandidate final
        {
            std::uint32_t formId{};  // internal selection token
            ExistingLightSource source{ ExistingLightSource::PlacedLigh };
            std::uint32_t hostFormId{};
            std::uint32_t baseLightFormId{};
            RE::BSFixedString runtimeLightName{};
            bool rotatable{};
            bool projectable{};
            std::uint32_t markerColor{ 0xD6DCE6 };
            float screenX{};
            float screenY{};
            float screenPickRadius{ 0.026F };
            float distanceSq{};
        };

        struct CinemaDuplicateLight final
        {
            bool used{};
            bool catalogSpawned{};
            std::uint32_t token{};
            std::uint32_t sourceHostFormId{};
            std::uint32_t baseLightFormId{};
            ExistingLightType type{ ExistingLightType::Omni };
            bool rotatable{};
            std::string catalogLabel{};
            std::string catalogPlugin{};
            RE::NiPointer<RE::NiLight> light{};
            RE::ShadowSceneNode* registeredScene{};
            RE::BSLight* registeredLight{};
        };

        struct LightCatalogEntry final
        {
            RE::FormID formId{};
            RE::FormID localFormId{};
            ExistingLightType type{ ExistingLightType::Omni };
            std::string plugin{};
            std::string label{};
        };

        struct ExistingTypeReplacement final
        {
            bool used{};
            std::uint32_t token{};
            ExistingLightType type{ ExistingLightType::Omni };
            ExistingLightType originalType{ ExistingLightType::Omni };
            ExistingLightSource source{ ExistingLightSource::PlacedLigh };
            std::uint32_t hostFormId{};
            std::uint32_t baseLightFormId{};
            RE::BSFixedString runtimeLightName{};
            RE::NiPointer<RE::NiLight> originalLight{};
            bool originalAppCulled{};
            RE::NiPointer<RE::NiLight> light{};
            RE::ShadowSceneNode* registeredScene{};
            RE::BSLight* registeredLight{};
        };

        enum class ExistingMarkerType : std::uint8_t
        {
            Omni = 0,
            OmniShadow,
            Spot,
            SpotShadow,
            HemiShadow,
            Count
        };

        struct ExistingMarkerInstance final
        {
            std::uint32_t formId{};
            std::uintptr_t lightGeneration{};
            ExistingMarkerType markerType{ ExistingMarkerType::Count };
            bool sceneAttachPending{};
            bool sceneAttachQueued{};
            RE::NiPointer<RE::NiNode> sourceRoot{};
            RE::NiPointer<RE::NiNode> pivot{};
            RE::NiPointer<RE::NiNode> visual{};
            float assetRadius{ 1.0F };
        };

        struct GizmoDragState final
        {
            bool active{};
            bool planeReady{};
            bool screenLinearReady{};
            bool rotationScreenReady{};
            std::uint32_t updateCount{};
            ExistingLightGizmoHandle handle{ ExistingLightGizmoHandle::None };
            RE::NiPoint3 startWorldTranslate{};
            RE::NiMatrix3 startWorldRotate{};
            RE::NiPoint3 dragPlanePoint{};
            RE::NiPoint3 dragPlaneNormal{};
            RE::NiPoint3 dragStartHit{};
            RE::NiPoint3 constraintAxis{};
            RE::NiPoint3 planeAxisA{};
            RE::NiPoint3 planeAxisB{};
            RE::NiPoint3 rotationStartVector{};
            float startScreenX{};
            float startScreenY{};
            float screenAxisAX{};
            float screenAxisAY{};
            float screenAxisBX{};
            float screenAxisBY{};
            float screenWorldScale{};
            float rotationPivotX{};
            float rotationPivotY{};
            float rotationStartAngle{};
        };

        [[nodiscard]] bool EnsureCameraLight() noexcept;
        void DestroyCameraLight(const char* reason) noexcept;
        void ApplyCameraLightProperties() noexcept;
        [[nodiscard]] bool UpdateCameraAnchor() noexcept;

        [[nodiscard]] static RE::NiLight* FindFirstLight(RE::NiAVObject* object) noexcept;
        [[nodiscard]] static RE::NiLight* FindFirstPlacedLight(RE::NiAVObject* object) noexcept;
        [[nodiscard]] static RE::NiLight* FindNamedLight(RE::NiAVObject* object, const RE::BSFixedString& name) noexcept;
        [[nodiscard]] static RE::TESObjectREFR* ResolveLightRef(std::uint32_t formId) noexcept;
        [[nodiscard]] static RE::TESObjectLIGH* ResolveLightBase(RE::TESObjectREFR* ref) noexcept;
        [[nodiscard]] ExistingCandidate* FindExistingCandidate(std::uint32_t token) noexcept;
        [[nodiscard]] const ExistingCandidate* FindExistingCandidate(std::uint32_t token) const noexcept;
        [[nodiscard]] CinemaDuplicateLight* FindCinemaDuplicate(std::uint32_t token) noexcept;
        [[nodiscard]] const CinemaDuplicateLight* FindCinemaDuplicate(std::uint32_t token) const noexcept;
        [[nodiscard]] ExistingTypeReplacement* FindTypeReplacement(std::uint32_t token) noexcept;
        [[nodiscard]] const ExistingTypeReplacement* FindTypeReplacement(std::uint32_t token) const noexcept;
        [[nodiscard]] std::uint32_t AllocateCinemaDuplicateToken() noexcept;
        void DestroyCinemaDuplicates(const char* reason) noexcept;
        void DestroyTypeReplacement(ExistingTypeReplacement& replacement, const char* reason, bool restoreOriginal) noexcept;
        void DestroyAllTypeReplacements(const char* reason) noexcept;
        [[nodiscard]] ExistingLightType DetectExistingLightType(std::uint32_t token, const RE::TESObjectLIGH* base, const RE::NiLight* light, ExistingLightSource source) const noexcept;
        [[nodiscard]] static ExistingLightType DetectBaseLightType(const RE::TESObjectLIGH& base) noexcept;
        [[nodiscard]] static ExistingLightMotionMode DetectBaseMotionMode(const RE::TESObjectLIGH* base) noexcept;
        [[nodiscard]] static bool IsRotatableType(ExistingLightType type) noexcept;
        [[nodiscard]] static ExistingMarkerType MarkerTypeForLightType(ExistingLightType type) noexcept;
        void BuildAddCatalog() noexcept;
        void RebuildAddFilter() noexcept;
        [[nodiscard]] const LightCatalogEntry* SelectedAddEntry() const noexcept;
        [[nodiscard]] static std::string SourcePlugin(const RE::TESForm& form);
        [[nodiscard]] static std::string MakeLightCatalogLabel(const RE::TESObjectLIGH& form);
        [[nodiscard]] RE::TESObjectREFR* ResolveExistingHost(std::uint32_t token) const noexcept;
        [[nodiscard]] RE::TESObjectLIGH* ResolveExistingBase(std::uint32_t token) const noexcept;
        [[nodiscard]] RE::NiLight* ResolveExistingLight(std::uint32_t token) const noexcept;
        [[nodiscard]] RE::TESObjectREFR* ResolveLeaseHost(const ExistingLightLease& lease) const noexcept;
        [[nodiscard]] RE::TESObjectLIGH* ResolveLeaseBase(const ExistingLightLease& lease) const noexcept;
        [[nodiscard]] RE::NiLight* ResolveLeaseLight(const ExistingLightLease& lease) const noexcept;
        [[nodiscard]] static bool IsRotatableLight(const RE::TESObjectLIGH* base) noexcept;
        [[nodiscard]] static RE::BSLight* FindRendererLight(RE::NiLight* light) noexcept;
        [[nodiscard]] static bool ProjectWorld(const RE::NiPoint3& point, float& x, float& y, float& depth) noexcept;
        [[nodiscard]] bool ScreenRay(float screenX, float screenY, RE::NiPoint3& origin, RE::NiPoint3& direction) noexcept;
        [[nodiscard]] static bool IntersectRayPlane(const RE::NiPoint3& rayOrigin, const RE::NiPoint3& rayDirection,
            const RE::NiPoint3& planePoint, const RE::NiPoint3& planeNormal, RE::NiPoint3& hit) noexcept;
        [[nodiscard]] static std::int32_t DeriveContrastPermille(const RE::NiPointLight* light) noexcept;
        [[nodiscard]] static float RelativeScaleFromPermille(std::int32_t permille) noexcept;
        [[nodiscard]] static float ExistingRadiusFromPermille(float baseRadius, std::int32_t permille) noexcept;

        ExistingLightLease* FindLease(std::uint32_t formId) noexcept;
        const ExistingLightLease* FindLease(std::uint32_t formId) const noexcept;
        ExistingLightLease* EnsureLease(std::uint32_t formId) noexcept;
        void CaptureBaseline(ExistingLightLease& lease, RE::NiLight* light) noexcept;
        void ApplyLease(ExistingLightLease& lease) noexcept;
        void ApplyMotion(ExistingLightLease& lease, double seconds) noexcept;
        void RestoreLease(ExistingLightLease& lease, const char* reason) noexcept;
        void RestoreAllExistingLeases(const char* reason) noexcept;
        void RefreshExistingCandidates(bool force) noexcept;
        [[nodiscard]] bool EnsureWorldGizmoTemplate(ExistingLightGizmoMode mode) noexcept;
        void DestroyWorldGizmoVisual(const char* reason) noexcept;
        void SyncWorldGizmoVisual() noexcept;
        void RefreshExistingProjection() noexcept;
        [[nodiscard]] static ExistingMarkerType ResolveExistingMarkerType(
            const RE::TESObjectLIGH* base, const RE::NiLight* light, ExistingLightSource source) noexcept;
        [[nodiscard]] RE::NiNode* EnsureExistingMarkerTemplate(ExistingMarkerType type, const char*& resolvedAsset, bool& fallback) noexcept;
        void SyncExistingMarkers() noexcept;
        void DestroyExistingMarker(ExistingMarkerInstance& marker, const char* reason) noexcept;
        void DestroyExistingMarkers(const char* reason) noexcept;
        void UpdateExistingMarkerCameraStability() noexcept;
        void ResetExistingMarkerCameraStability() noexcept;
        void RefreshSelectedPresentation() noexcept;
        [[nodiscard]] bool UpdateGizmoDrag(float screenX, float screenY) noexcept;
        void Bump(std::string status = {});

        [[nodiscard]] static float BrightnessFromPermille(std::int32_t permille) noexcept;
        [[nodiscard]] static float RadiusFromPermille(std::int32_t permille) noexcept;
        static void HsvToRgb(std::int32_t huePermille, std::int32_t saturationPermille,
            std::uint8_t& red, std::uint8_t& green, std::uint8_t& blue) noexcept;
        static void RgbToHsv(std::uint8_t red, std::uint8_t green, std::uint8_t blue,
            std::int32_t& huePermille, std::int32_t& saturationPermille) noexcept;

        bool sessionActive_{};
        bool cameraLightEnabled_{};
        std::int32_t brightnessPermille_{ 500 };
        std::int32_t contrastPermille_{ 500 };
        std::int32_t radiusPermille_{ 430 };
        std::uint8_t red_{ 255 };
        std::uint8_t green_{ 255 };
        std::uint8_t blue_{ 255 };
        std::int32_t huePermille_{};
        std::int32_t saturationPermille_{};

        bool existingEditorEnabled_{};
        std::uint32_t selectedExistingFormId_{};
        ExistingLightGizmoMode gizmoMode_{ ExistingLightGizmoMode::Move };
        std::array<ExistingLightLease, 32> existingLeases_{};
        std::array<ExistingCandidate, WorldLightingUiSnapshot::kMaxExistingMarkers> existingCandidates_{};
        std::array<CinemaDuplicateLight, 16> cinemaDuplicateLights_{};
        std::array<ExistingTypeReplacement, 32> typeReplacements_{};
        std::uint32_t nextCinemaDuplicateToken_{ 0xC1000001U };

        bool addCatalogReady_{};
        std::uint32_t addSourceIndex_{};
        std::uint32_t addScrollStart_{};
        std::int32_t addSelectedFilteredIndex_{ -1 };
        std::vector<LightCatalogEntry> addCatalog_{};
        std::vector<std::string> addSources_{ "ALL PLUGINS" };
        std::vector<std::size_t> addFiltered_{};
        // R48N3 CK-style editor presentation. Vanilla gizmo NIF geometry is extracted
        // byte-for-byte at development time and submitted to a dedicated D3D11 editor
        // pass; no gizmo NiNode is attached to Skyrim's gameplay scene graph.
        bool worldTranslateGizmoTemplateAttempted_{};
        bool worldRotateGizmoTemplateAttempted_{};
        std::uint32_t worldGizmoVisualFormId_{};
        ExistingLightGizmoMode worldGizmoVisualMode_{ ExistingLightGizmoMode::Move };
        std::uint32_t existingCandidateCount_{};
        std::uint64_t candidateRefreshTick_{};
        GizmoDragState gizmoDrag_{};
        // R48N7R10: narrow post-drag reacquire fallback. Normal R5 world-ray
        // selection remains untouched; this state is armed only by a completed
        // X/Y/Z drag and consumed only if the following world-ray gizmo pick misses.
        bool postDragReacquireArmed_{};
        std::uint32_t postDragReacquireFormId_{};

        // R48N7: DebugMod-style vanilla marker clones with a dedicated live-light pivot.
        std::array<ExistingMarkerInstance, WorldLightingUiSnapshot::kMaxExistingMarkers> existingMarkerNodes_{};
        static constexpr std::size_t kExistingMarkerTemplateCount = static_cast<std::size_t>(ExistingMarkerType::Count);
        std::array<RE::NiPointer<RE::NiNode>, kExistingMarkerTemplateCount> existingMarkerTemplates_{};
        std::array<bool, kExistingMarkerTemplateCount> existingMarkerTemplateAttempted_{};
        std::unique_ptr<RE::BSShaderMaterial> existingMarkerMaterial_{};
        std::uint32_t markerReadyCount_{};
        bool existingProjectionStable_{ true };

        bool gizmoVisible_{};
        float gizmoPivotX_{};
        float gizmoPivotY_{};
        std::array<float, 3> gizmoAxisX_{};
        std::array<float, 3> gizmoAxisY_{};
        std::array<bool, 3> gizmoAxisVisible_{};
        std::array<std::array<float, WorldLightingUiSnapshot::kRingPointCount>, 3> gizmoRingX_{};
        std::array<std::array<float, WorldLightingUiSnapshot::kRingPointCount>, 3> gizmoRingY_{};
        std::array<bool, 3> gizmoRingVisible_{};

        bool existingInfluenceVisible_{};
        std::uint32_t existingInfluenceColor_{ 0xD6DCE6 };
        std::int32_t existingInfluenceRadiusUnits_{};
        std::array<std::array<float, WorldLightingUiSnapshot::kRingPointCount>, 3> existingInfluenceRingX_{};
        std::array<std::array<float, WorldLightingUiSnapshot::kRingPointCount>, 3> existingInfluenceRingY_{};
        std::array<bool, 3> existingInfluenceRingVisible_{};

        std::uint64_t revision_{};
        std::string status_{ "LIGHTING READY" };

        RE::NiPointer<RE::NiPointLight> cameraLight_{};
        RE::NiNode* attachedRoot_{};
        RE::ShadowSceneNode* registeredScene_{};
        RE::BSLight* registeredLight_{};
        std::uint64_t tickCounter_{};
    };
}
