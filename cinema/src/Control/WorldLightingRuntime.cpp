#include "Control/WorldLightingRuntime.h"

#include "Skyrim/EditorGizmoRenderer.h"
#include "Skyrim/ViewportPlacement.h"
#include "Skyrim/GeneratedTranslateGizmo.h"
#include "Skyrim/GeneratedRotateGizmo.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>
#include <cctype>
#include <string>
#include <string_view>

namespace Cinema::Control
{
    namespace
    {
        constexpr std::int32_t kPermilleMax = 1000;
        constexpr float kMinimumRadius = 64.0F;
        constexpr float kMaximumRadius = 4096.0F;
        constexpr float kCameraForwardOffset = 8.0F;
        constexpr float kAttenuationDenominatorAtRadius = 256.0F;
        constexpr float kExistingSearchRadius = 6144.0F;
        constexpr float kDuplicateVisibleSpawnOffset = 96.0F;
        constexpr float kExistingMinimumRadius = 16.0F;
        constexpr float kExistingMaximumRadius = 16384.0F;
        constexpr std::uint64_t kCandidateRefreshInterval = 15;
        constexpr std::string_view kLightPlacerPrefix = "LP_Light[";

        [[nodiscard]] bool IsLightPlacerRuntimeLight(const RE::NiLight* light) noexcept
        {
            if (!light) return false;
            const std::string_view name{ light->name.c_str() ? light->name.c_str() : "" };
            return name.starts_with(kLightPlacerPrefix);
        }

        [[nodiscard]] std::uint32_t MakeLightPlacerSelectionToken(
            std::uint32_t hostFormId, const RE::BSFixedString& runtimeName) noexcept
        {
            // Internal editor token only. It is never passed to TESForm lookup.
            // FNV-1a over host FormID + Light Placer's stable LP_Light[...] name.
            std::uint32_t hash = 2166136261u;
            for (unsigned shift = 0; shift < 32; shift += 8) {
                hash ^= (hostFormId >> shift) & 0xFFu;
                hash *= 16777619u;
            }
            const char* text = runtimeName.c_str();
            if (text) {
                while (*text) {
                    hash ^= static_cast<std::uint8_t>(*text++);
                    hash *= 16777619u;
                }
            }
            hash = 0x80000000u | (hash & 0x7FFFFFFFu);
            if (!hash) hash = 0x80000001u;
            // Never alias an actual game FormID. LP-token/LP-token collisions are
            // still astronomically unlikely because the stable runtime name includes
            // path, light EDID and placement index.
            while (RE::TESForm::LookupByID(hash)) {
                hash = 0x80000000u | ((hash * 1664525u + 1013904223u) & 0x7FFFFFFFu);
                if (!hash) hash = 0x80000001u;
            }
            return hash;
        }
        constexpr float kProjectionEpsilon = 1.0e-5F;
        constexpr float kGizmoMinAxisScreen = 0.010F;
        // R48D: Existing-Light markers are editor overlays, so camera motion is
        // not a visibility boundary. Keep their projection live every tick.
        constexpr float kProjectionUiEpsilon = 1.0e-6F;
        constexpr float kPi = 3.14159265358979323846F;
        constexpr float kTwoPi = kPi * 2.0F;
        // R48N7R15: preserve DebugMod's marker lifecycle, but resolve the stock
        // CK marker mesh from the actual TESObjectLIGH type. Every light has a
        // total fallback to marker_light.nif, so presentation can never disappear
        // merely because a specialized vanilla asset is unavailable.
        constexpr std::array<const char*, 5> kExistingMarkerModels{
            "marker_light.nif",
            "marker_lightshadow.nif",
            "marker_spotlightnoshadow.nif",
            "marker_spotlight.nif",
            "marker_halfomni.nif"
        };
        constexpr std::array<const char*, 5> kExistingMarkerShapeNames{
            "marker_light:0",
            "marker_lightshadow:0",
            "marker_spotlightnoshadow:0",
            "marker_spotlight:0",
            "marker_halfomni:0"
        };
        constexpr std::array<const char*, 5> kExistingMarkerTypeNames{
            "OMNI", "OMNI_SHADOW", "SPOT", "SPOT_SHADOW", "HEMI_SHADOW"
        };
        // R48N2R5: vanilla CK world gizmos are now presentation authority for the
        // selected light. Projected Scaleform geometry remains interaction-only.
        constexpr const char* kWorldTranslateGizmoModel = "translategizmo.nif";
        constexpr const char* kWorldRotateGizmoModel = "rotategizmo.nif";
        constexpr float kWorldGizmoTargetRadiusFactor = 0.085F;
        constexpr float kWorldGizmoTargetRadiusMin = 42.0F;
        constexpr float kWorldGizmoTargetRadiusMax = 260.0F;
        // Exact local-space extents measured from the vanilla CK gizmo geometry
        // that R48N4 submits to the GPU. Interaction projection must use the same
        // transform or the invisible hit proxy drifts away from what the user sees.
        constexpr float kWorldTranslateGizmoAxisExtent = 480.0F;
        constexpr float kWorldRotateGizmoRingExtent = 489.0F;

        constexpr std::array<RE::NiPoint3, 3> kWorldAxes{
            RE::NiPoint3{ 1.0F, 0.0F, 0.0F },
            RE::NiPoint3{ 0.0F, 1.0F, 0.0F },
            RE::NiPoint3{ 0.0F, 0.0F, 1.0F }
        };

        [[nodiscard]] float WorldGizmoSceneScale(float assetRadius, const RE::NiLight* light) noexcept
        {
            if (!light) return 1.0F;
            auto* camera = RE::Main::WorldRootCamera();
            const float distance = camera ? camera->world.translate.GetDistance(light->world.translate) : 768.0F;
            const float targetRadius = std::clamp(
                distance * kWorldGizmoTargetRadiusFactor,
                kWorldGizmoTargetRadiusMin, kWorldGizmoTargetRadiusMax);
            const float safeRadius = std::isfinite(assetRadius) ? std::max(std::abs(assetRadius), 1.0F) : 1.0F;
            return std::clamp(targetRadius / safeRadius, 0.02F, 64.0F);
        }

        template <std::size_t N>
        [[nodiscard]] float GeneratedGizmoRadius(const std::array<Cinema::Skyrim::GeneratedGizmo::Vertex, N>& vertices) noexcept
        {
            float maxRadiusSq = 1.0F;
            for (const auto& vertex : vertices) {
                const float radiusSq = vertex.x * vertex.x + vertex.y * vertex.y + vertex.z * vertex.z;
                if (std::isfinite(radiusSq)) maxRadiusSq = std::max(maxRadiusSq, radiusSq);
            }
            return std::sqrt(maxRadiusSq);
        }

        [[nodiscard]] float WorldTranslateGizmoVisibleExtent(const RE::NiLight* light) noexcept
        {
            const float assetRadius = GeneratedGizmoRadius(Cinema::Skyrim::GeneratedGizmo::Translate);
            return kWorldTranslateGizmoAxisExtent * WorldGizmoSceneScale(assetRadius, light);
        }

        [[nodiscard]] float WorldRotateGizmoVisibleExtent(const RE::NiLight* light) noexcept
        {
            const float assetRadius = GeneratedGizmoRadius(Cinema::Skyrim::GeneratedGizmo::Rotate);
            return kWorldRotateGizmoRingExtent * WorldGizmoSceneScale(assetRadius, light);
        }
        constexpr float kEditorPickAspect = 16.0F / 9.0F;
        constexpr float kMarkerBoundPickPadding = 1.75F;
        // R48N7R3: legacy projected-picker constants are retained only for ABI/source
        // continuity. Primary marker/gizmo acquisition is world-ray authority.
        constexpr float kMarkerScreenPickMin = 0.040F;
        constexpr float kMarkerScreenPickMax = 0.120F;
        constexpr float kMarkerScreenPickPadding = 1.35F;
        constexpr float kGizmoAxisPickRadius = 0.038F;
        constexpr float kGizmoRingPickRadius = 0.038F;
        constexpr float kGizmoCenterPickRadius = 0.050F;
        constexpr float kGizmoVisualMeshPickPad = 0.030F;
        // R48N7R5: DCC-style 3D acquisition volume for the visible X/Y/Z shafts.
        // Keep world-ray authority, but give the rendered shafts a practical mouse
        // tolerance and extend through the arrow tips so release -> re-click does
        // not require pixel-perfect triangle contact.
        constexpr float kGizmoAxisVolumeStartLocal = 80.0F;
        constexpr float kGizmoAxisVolumeEndLocal = 560.0F;
        constexpr float kGizmoAxisVolumeRadiusLocal = 112.0F;
        constexpr float kPostDragReacquireAxisRadius = 0.055F;

        [[nodiscard]] float PickDistanceSq(float ax, float ay, float bx, float by) noexcept
        {
            const float dx = (ax - bx) * kEditorPickAspect;
            const float dy = ay - by;
            return dx * dx + dy * dy;
        }

        [[nodiscard]] bool InvertMatrix4(const float in[4][4], float out[4][4]) noexcept
        {
            float a[4][8]{};
            for (std::size_t r = 0; r < 4; ++r) {
                for (std::size_t c = 0; c < 4; ++c) a[r][c] = in[r][c];
                a[r][4 + r] = 1.0F;
            }
            for (std::size_t c = 0; c < 4; ++c) {
                std::size_t pivot = c;
                float best = std::abs(a[c][c]);
                for (std::size_t r = c + 1; r < 4; ++r) {
                    const float v = std::abs(a[r][c]);
                    if (v > best) { best = v; pivot = r; }
                }
                if (!std::isfinite(best) || best < 1.0e-8F) return false;
                if (pivot != c) std::swap(a[pivot], a[c]);
                const float invPivot = 1.0F / a[c][c];
                for (float& v : a[c]) v *= invPivot;
                for (std::size_t r = 0; r < 4; ++r) {
                    if (r == c) continue;
                    const float f = a[r][c];
                    if (f == 0.0F) continue;
                    for (std::size_t k = 0; k < 8; ++k) a[r][k] -= f * a[c][k];
                }
            }
            for (std::size_t r = 0; r < 4; ++r)
                for (std::size_t c = 0; c < 4; ++c) out[r][c] = a[r][4 + c];
            return true;
        }

        [[nodiscard]] bool RayTriangleHitDistance(
            const RE::NiPoint3& origin, const RE::NiPoint3& direction,
            const RE::NiPoint3& a, const RE::NiPoint3& b, const RE::NiPoint3& c,
            float& outDistance) noexcept
        {
            constexpr float eps = 1.0e-6F;
            const auto e1 = b - a;
            const auto e2 = c - a;
            const auto p = direction.Cross(e2);
            const float det = e1.Dot(p);
            if (!std::isfinite(det) || std::abs(det) < eps) return false;
            const float invDet = 1.0F / det;
            const auto t = origin - a;
            const float u = t.Dot(p) * invDet;
            if (u < 0.0F || u > 1.0F) return false;
            const auto q = t.Cross(e1);
            const float v = direction.Dot(q) * invDet;
            if (v < 0.0F || u + v > 1.0F) return false;
            const float d = e2.Dot(q) * invDet;
            if (!std::isfinite(d) || d <= eps) return false;
            outDistance = d;
            return true;
        }

        [[nodiscard]] bool RayCapsuleHitDistance(
            const RE::NiPoint3& origin, const RE::NiPoint3& direction,
            const RE::NiPoint3& segmentA, const RE::NiPoint3& segmentB,
            float radius, float& outRayDistance, float& outSeparationSq) noexcept
        {
            const auto edge = segmentB - segmentA;
            const auto w = origin - segmentA;
            const float dd = direction.Dot(direction);
            const float ee = edge.Dot(edge);
            if (!std::isfinite(dd) || !std::isfinite(ee) || dd < 1.0e-8F || ee < 1.0e-8F || radius <= 0.0F) return false;
            const float de = direction.Dot(edge);
            const float dw = direction.Dot(w);
            const float ew = edge.Dot(w);
            const float denom = dd * ee - de * de;
            float t = 0.0F, u = 0.0F;
            if (std::abs(denom) > 1.0e-8F) { t = (de * ew - ee * dw) / denom; u = (dd * ew - de * dw) / denom; }
            else { u = std::clamp(ew / ee, 0.0F, 1.0F); t = std::max(0.0F, (u * de - dw) / dd); }
            if (t < 0.0F) { t = 0.0F; u = std::clamp(ew / ee, 0.0F, 1.0F); }
            else if (u < 0.0F) { u = 0.0F; t = std::max(0.0F, -dw / dd); }
            else if (u > 1.0F) { u = 1.0F; t = std::max(0.0F, (de - dw) / dd); }
            const auto delta = (origin + direction * t) - (segmentA + edge * u);
            const float separationSq = delta.SqrLength();
            if (!std::isfinite(t) || !std::isfinite(separationSq) || separationSq > radius * radius) return false;
            outRayDistance = t; outSeparationSq = separationSq; return true;
        }

        [[nodiscard]] bool RaySphereHitDistance(
            const RE::NiPoint3& origin,
            const RE::NiPoint3& direction,
            const RE::NiPoint3& center,
            float radius,
            float& outDistance) noexcept
        {
            const bool finitePoints =
                std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(origin.z) &&
                std::isfinite(direction.x) && std::isfinite(direction.y) && std::isfinite(direction.z) &&
                std::isfinite(center.x) && std::isfinite(center.y) && std::isfinite(center.z);
            if (!finitePoints || !std::isfinite(radius) || radius <= 0.0F) return false;
            const auto toCenter = center - origin;
            const float along = toCenter.Dot(direction);
            const float radiusSq = radius * radius;
            const float closestSq = std::max(0.0F, toCenter.SqrLength() - along * along);
            if (!std::isfinite(along) || !std::isfinite(closestSq) || closestSq > radiusSq) return false;
            const float halfChord = std::sqrt(std::max(0.0F, radiusSq - closestSq));
            float distance = along - halfChord;
            if (distance < 0.0F) distance = along + halfChord;
            if (!std::isfinite(distance) || distance < 0.0F) return false;
            outDistance = distance;
            return true;
        }

        [[nodiscard]] float PickSegmentDistanceSq(
            float px, float py, float ax, float ay, float bx, float by) noexcept
        {
            const float pax = (px - ax) * kEditorPickAspect;
            const float pay = py - ay;
            const float bax = (bx - ax) * kEditorPickAspect;
            const float bay = by - ay;
            const float denom = bax * bax + bay * bay;
            const float t = denom > 1.0e-10F ? std::clamp((pax * bax + pay * bay) / denom, 0.0F, 1.0F) : 0.0F;
            const float dx = pax - bax * t;
            const float dy = pay - bay * t;
            return dx * dx + dy * dy;
        }

        [[nodiscard]] float PickCross(float ax, float ay, float bx, float by, float px, float py) noexcept
        {
            return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
        }

        [[nodiscard]] bool PickPointInTriangle(
            float px, float py, float ax, float ay, float bx, float by, float cx, float cy) noexcept
        {
            const float c0 = PickCross(ax, ay, bx, by, px, py);
            const float c1 = PickCross(bx, by, cx, cy, px, py);
            const float c2 = PickCross(cx, cy, ax, ay, px, py);
            const bool neg = c0 < 0.0F || c1 < 0.0F || c2 < 0.0F;
            const bool pos = c0 > 0.0F || c1 > 0.0F || c2 > 0.0F;
            return !(neg && pos);
        }

        [[nodiscard]] std::uint32_t MarkerColorFromDiffuse(const RE::NiColor& diffuse) noexcept
        {
            const float r = std::max(0.0F, diffuse.red);
            const float g = std::max(0.0F, diffuse.green);
            const float b = std::max(0.0F, diffuse.blue);
            const float peak = std::max({ r, g, b });
            if (!std::isfinite(peak) || peak < 1.0e-4F) return 0xD6DCE6;
            const auto byte = [peak](float value) {
                const float normalized = std::clamp(value / peak, 0.0F, 1.0F);
                const float lifted = 0.24F + normalized * 0.76F;
                return static_cast<std::uint32_t>(std::clamp(std::lround(lifted * 255.0F), 0L, 255L));
            };
            return (byte(r) << 16U) | (byte(g) << 8U) | byte(b);
        }


        [[nodiscard]] RE::NiPointLight* CreatePointLight() noexcept
        {
            auto* memory = RE::malloc<RE::NiPointLight>();
            if (!memory) return nullptr;
            std::memset(memory, 0, sizeof(RE::NiPointLight));

            using ctor_t = RE::NiPointLight* (*)(RE::NiPointLight*);
            static REL::Relocation<ctor_t> ctor{ RELOCATION_ID(69583, 70967) };
            auto* light = ctor(memory);
            if (!light) RE::free(memory);
            return light;
        }

        void SetPointLightAttenuation(RE::NiPointLight* light, float radius) noexcept
        {
            if (!light) return;
            using func_t = void (*)(RE::NiPointLight*, float);
            static REL::Relocation<func_t> func{ RELOCATION_ID(17224, 17626) };
            func(light, radius);
        }

        [[nodiscard]] RE::BSLight* AddSceneLight(
            RE::ShadowSceneNode* scene,
            RE::NiLight* light,
            const RE::ShadowSceneNode::LIGHT_CREATE_PARAMS& params) noexcept
        {
            if (!scene || !light) return nullptr;
            using func_t = RE::BSLight* (*)(RE::ShadowSceneNode*, RE::NiLight*, const RE::ShadowSceneNode::LIGHT_CREATE_PARAMS&);
            static REL::Relocation<func_t> func{ RELOCATION_ID(99692, 106326) };
            return func(scene, light, params);
        }

        void RemoveSceneLight(RE::ShadowSceneNode* scene, RE::NiLight* light) noexcept
        {
            if (!scene || !light) return;
            using func_t = void (*)(RE::ShadowSceneNode*, RE::NiLight*);
            static REL::Relocation<func_t> func{ RELOCATION_ID(99697, 106331) };
            func(scene, light);
        }

        [[nodiscard]] RE::NiCamera* FindRenderCamera(RE::NiAVObject* object) noexcept
        {
            if (!object) return nullptr;
            if (auto* camera = netimmerse_cast<RE::NiCamera*>(object)) return camera;
            auto* node = object->AsNode();
            if (!node) return nullptr;
            for (auto& child : node->GetChildren()) {
                if (!child) continue;
                if (auto* camera = FindRenderCamera(child.get())) return camera;
            }
            return nullptr;
        }

        [[nodiscard]] bool FinitePoint(const RE::NiPoint3& point) noexcept
        {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        }

        [[nodiscard]] RE::NiPoint3 Normalized(const RE::NiPoint3& point, const RE::NiPoint3& fallback) noexcept
        {
            const float lengthSq = point.SqrLength();
            if (!std::isfinite(lengthSq) || lengthSq <= 0.000001F) return fallback;
            return point / std::sqrt(lengthSq);
        }

        [[nodiscard]] RE::NiPoint3 NormalizedForward(const RE::NiMatrix3& rotation) noexcept
        {
            return Normalized(rotation * RE::NiPoint3{ 0.0F, 1.0F, 0.0F }, { 0.0F, 1.0F, 0.0F });
        }

        [[nodiscard]] float NormalizeAngle(float angle) noexcept
        {
            while (angle > kPi) angle -= kTwoPi;
            while (angle < -kPi) angle += kTwoPi;
            return angle;
        }

        [[nodiscard]] bool Solve2D(
            float ax, float ay,
            float bx, float by,
            float dx, float dy,
            float& outA, float& outB) noexcept
        {
            const float determinant = ax * by - ay * bx;
            if (!std::isfinite(determinant) || std::abs(determinant) < 1.0e-6F) return false;
            outA = (dx * by - dy * bx) / determinant;
            outB = (dy * ax - dx * ay) / determinant;
            return std::isfinite(outA) && std::isfinite(outB);
        }

        [[nodiscard]] RE::BSLight* FindRendererLightLocal(RE::NiLight* light) noexcept
        {
            if (!light) return nullptr;
            auto* scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
            if (!scene) return nullptr;
            auto& runtime = scene->GetRuntimeData();
            const auto scan = [light](auto& lights) -> RE::BSLight* {
                for (auto& candidate : lights) {
                    if (candidate && candidate->light.get() == light) return candidate.get();
                }
                return nullptr;
            };
            if (auto* found = scan(runtime.activeLights)) return found;
            if (auto* found = scan(runtime.unk148)) return found;
            return nullptr;
        }


        // R48N7R18: exact DebugMod ShowLightMarker shader path.
        // Configure only the canonical named bulb shape for this vanilla marker;
        // do not recursively overwrite helper/cone geometry with marker_light material.
        bool ConfigureMarkerShape(
            RE::NiNode* model, const char* shapeName, RE::BSShaderMaterial* material) noexcept
        {
            if (!model || !shapeName || !material) return false;
            auto* shape = model->GetObjectByName(shapeName);
            auto* geometry = shape ? shape->AsGeometry() : nullptr;
            if (!geometry) return false;

            auto& data = geometry->GetGeometryRuntimeData();
            auto* shader = netimmerse_cast<RE::BSEffectShaderProperty*>(
                data.properties[RE::BSGeometry::States::kEffect].get());
            if (!shader) return false;

            shader->lastRenderPassState = std::numeric_limits<std::int32_t>::max();
            shader->SetMaterial(material, true);
            shader->SetupGeometry(geometry);
            shader->FinishSetupGeometry(geometry);
            // DebugMod's maximum readable bulb alpha. Alpha 1 is barely visible.
            shader->SetMaterialAlpha(2.25F);
            if (auto* alpha = netimmerse_cast<RE::NiAlphaProperty*>(
                    data.properties[RE::BSGeometry::States::kProperty].get())) {
                alpha->SetAlphaBlending(false);
                alpha->SetAlphaTesting(true);
                alpha->alphaThreshold = 40;
            }
            return true;
        }

        void UpdateMarkerTree(RE::NiAVObject* object) noexcept
        {
            if (!object) return;
            object->SetAppCulled(false);
            object->GetFlags().set(RE::NiAVObject::Flag::kIgnoreFade);
            object->fadeAmount = 1.0F;
            if (auto* fade = object->AsFadeNode()) fade->GetRuntimeData().currentFade = 1.0F;
            RE::NiUpdateData update{};
            update.flags.set(RE::NiUpdateData::Flag::kDirty);
            object->UpdateWorldData(&update);
            if (auto* node = object->AsNode()) {
                for (auto& child : node->GetChildren()) {
                    if (child) UpdateMarkerTree(child.get());
                }
            }
            object->UpdateWorldBound();
        }

        // R48N7R16: DebugMod does not blindly mutate the live scene tree. When
        // Skyrim requires the scene task queue, use the engine-owned attach/detach
        // path so the marker subtree participates in renderer scene submission.
        [[nodiscard]] bool AttachMarkerSceneNode(RE::NiNode* parent, RE::NiAVObject* child, bool& queued) noexcept
        {
            queued = false;
            if (!parent || !child) return false;
            if (RE::TaskQueueInterface::ShouldUseTaskQueue()) {
                if (auto* tasks = RE::TaskQueueInterface::GetSingleton()) {
                    tasks->QueueNodeAttach(child, parent);
                    queued = true;
                    return true;
                }
            }
            parent->AttachChild(child, true);
            return child->parent == parent;
        }

        void DetachMarkerSceneNode(RE::NiAVObject* child) noexcept
        {
            if (!child) return;
            if (RE::TaskQueueInterface::ShouldUseTaskQueue()) {
                if (auto* tasks = RE::TaskQueueInterface::GetSingleton()) {
                    tasks->QueueNodeDetach(child);
                    return;
                }
            }
            if (auto* parent = child->parent) parent->DetachChild(child);
        }

        void UpdateLiveTransform(RE::NiLight* light) noexcept
        {
            if (!light) return;
            RE::NiUpdateData update{};
            update.time = 0.0F;
            update.flags.set(RE::NiUpdateData::Flag::kDirty);
            light->UpdateWorldData(&update);
            if (auto* renderer = FindRendererLightLocal(light)) {
                renderer->worldTranslate = light->world.translate;
            }
        }
    }

    WorldLightingRuntime& WorldLightingRuntime::GetSingleton() noexcept
    {
        static WorldLightingRuntime singleton;
        return singleton;
    }

    void WorldLightingRuntime::BeginSession() noexcept
    {
        if (sessionActive_) return;
        sessionActive_ = true;
        addSourceIndex_ = 0;
        addScrollStart_ = 0;
        addSelectedFilteredIndex_ = -1;
        addFiltered_.clear();
        Bump(cameraLightEnabled_ ? "CAMERA LIGHT ARMED" : "LIGHTING READY");
        spdlog::info(
            "M1_WORLD_LIGHTING state=SESSION_BEGIN cameraLightRequested={} owner=CINEMA sessionOwned=1 uiLifetimeIndependent=1 existingLeaseCount=0",
            cameraLightEnabled_ ? 1 : 0);
    }

    void WorldLightingRuntime::Release() noexcept
    {
        std::uint32_t existingRestored = 0;
        for (const auto& lease : existingLeases_) {
            if (lease.used) ++existingRestored;
        }
        RestoreAllExistingLeases("SESSION_END");
        DestroyAllTypeReplacements("SESSION_END_ORPHAN");
        CancelGizmoDrag();
        DestroyWorldGizmoVisual("SESSION_END");
        DestroyExistingMarkers("SESSION_END");
        DestroyCinemaDuplicates("SESSION_END");
        worldTranslateGizmoTemplateAttempted_ = false;
        worldRotateGizmoTemplateAttempted_ = false;
        existingEditorEnabled_ = false;
        selectedExistingFormId_ = 0;
        postDragReacquireArmed_ = false;
        postDragReacquireFormId_ = 0;
        ResetExistingMarkerCameraStability();
        existingCandidates_.fill(ExistingCandidate{});
        existingCandidateCount_ = 0;
        gizmoVisible_ = false;

        const bool hadLight = cameraLight_ != nullptr;
        DestroyCameraLight("SESSION_END");
        sessionActive_ = false;
        Bump("LIGHTING IDLE");
        spdlog::info(
            "M1_WORLD_LIGHTING state=SESSION_END cameraLightReleased={} existingLightsRestored={} configPreserved=1 sharedLighMutation=0 uiLifetimeIndependent=1",
            hadLight ? 1 : 0, existingRestored);
    }

    void WorldLightingRuntime::ToggleCameraLight() noexcept
    {
        cameraLightEnabled_ = !cameraLightEnabled_;
        if (!cameraLightEnabled_) {
            DestroyCameraLight("USER_OFF");
            Bump("CAMERA LIGHT OFF");
        } else {
            Bump(sessionActive_ ? "CAMERA LIGHT ON" : "CAMERA LIGHT ARMED");
        }
        spdlog::info(
            "M1_CAMERA_LIGHT requested={} sessionActive={} live={} uiLifetimeIndependent=1",
            cameraLightEnabled_ ? 1 : 0, sessionActive_ ? 1 : 0, cameraLight_ ? 1 : 0);
    }

    float WorldLightingRuntime::BrightnessFromPermille(std::int32_t permille) noexcept
    {
        const float t = static_cast<float>(std::clamp(permille, 0, kPermilleMax)) / 1000.0F;
        return 4.0F * t * t;
    }

    float WorldLightingRuntime::RadiusFromPermille(std::int32_t permille) noexcept
    {
        const float t = static_cast<float>(std::clamp(permille, 0, kPermilleMax)) / 1000.0F;
        return kMinimumRadius + (kMaximumRadius - kMinimumRadius) * t * t;
    }

    float WorldLightingRuntime::RelativeScaleFromPermille(std::int32_t permille) noexcept
    {
        const float t = static_cast<float>(std::clamp(permille, 0, kPermilleMax)) / 1000.0F;
        return std::max(0.05F, 4.0F * t * t);
    }

    float WorldLightingRuntime::ExistingRadiusFromPermille(float baseRadius, std::int32_t permille) noexcept
    {
        const float safeBase = std::max(baseRadius, kExistingMinimumRadius);
        return std::clamp(safeBase * RelativeScaleFromPermille(permille), kExistingMinimumRadius, kExistingMaximumRadius);
    }

    void WorldLightingRuntime::HsvToRgb(
        std::int32_t huePermille,
        std::int32_t saturationPermille,
        std::uint8_t& red,
        std::uint8_t& green,
        std::uint8_t& blue) noexcept
    {
        const float h = static_cast<float>(std::clamp(huePermille, 0, kPermilleMax)) / 1000.0F * 6.0F;
        const float s = static_cast<float>(std::clamp(saturationPermille, 0, kPermilleMax)) / 1000.0F;
        const int sector = static_cast<int>(std::floor(h)) % 6;
        const float f = h - std::floor(h);
        const float p = 1.0F - s;
        const float q = 1.0F - f * s;
        const float t = 1.0F - (1.0F - f) * s;
        float r = 1.0F;
        float g = 1.0F;
        float b = 1.0F;
        switch (sector) {
        case 0: r = 1.0F; g = t; b = p; break;
        case 1: r = q; g = 1.0F; b = p; break;
        case 2: r = p; g = 1.0F; b = t; break;
        case 3: r = p; g = q; b = 1.0F; break;
        case 4: r = t; g = p; b = 1.0F; break;
        default: r = 1.0F; g = p; b = q; break;
        }
        red = static_cast<std::uint8_t>(std::clamp(std::lround(r * 255.0F), 0L, 255L));
        green = static_cast<std::uint8_t>(std::clamp(std::lround(g * 255.0F), 0L, 255L));
        blue = static_cast<std::uint8_t>(std::clamp(std::lround(b * 255.0F), 0L, 255L));
    }

    void WorldLightingRuntime::RgbToHsv(
        std::uint8_t red,
        std::uint8_t green,
        std::uint8_t blue,
        std::int32_t& huePermille,
        std::int32_t& saturationPermille) noexcept
    {
        const float r = static_cast<float>(red) / 255.0F;
        const float g = static_cast<float>(green) / 255.0F;
        const float b = static_cast<float>(blue) / 255.0F;
        const float maxValue = std::max({ r, g, b });
        const float minValue = std::min({ r, g, b });
        const float delta = maxValue - minValue;
        float hue = 0.0F;
        if (delta > 0.000001F) {
            if (maxValue == r) hue = std::fmod((g - b) / delta, 6.0F);
            else if (maxValue == g) hue = (b - r) / delta + 2.0F;
            else hue = (r - g) / delta + 4.0F;
            hue /= 6.0F;
            if (hue < 0.0F) hue += 1.0F;
        }
        const float saturation = maxValue <= 0.000001F ? 0.0F : delta / maxValue;
        huePermille = std::clamp(static_cast<std::int32_t>(std::lround(hue * 1000.0F)), 0, kPermilleMax);
        saturationPermille = std::clamp(static_cast<std::int32_t>(std::lround(saturation * 1000.0F)), 0, kPermilleMax);
    }

    void WorldLightingRuntime::SetCameraLightParameter(CameraLightParameter parameter, std::int32_t permille) noexcept
    {
        permille = std::clamp(permille, 0, kPermilleMax);
        switch (parameter) {
        case CameraLightParameter::Brightness:
            brightnessPermille_ = permille;
            break;
        case CameraLightParameter::Contrast:
            contrastPermille_ = permille;
            break;
        case CameraLightParameter::Radius:
            radiusPermille_ = permille;
            break;
        case CameraLightParameter::Red:
            red_ = static_cast<std::uint8_t>(std::clamp(std::lround(static_cast<float>(permille) * 255.0F / 1000.0F), 0L, 255L));
            RgbToHsv(red_, green_, blue_, huePermille_, saturationPermille_);
            break;
        case CameraLightParameter::Green:
            green_ = static_cast<std::uint8_t>(std::clamp(std::lround(static_cast<float>(permille) * 255.0F / 1000.0F), 0L, 255L));
            RgbToHsv(red_, green_, blue_, huePermille_, saturationPermille_);
            break;
        case CameraLightParameter::Blue:
            blue_ = static_cast<std::uint8_t>(std::clamp(std::lround(static_cast<float>(permille) * 255.0F / 1000.0F), 0L, 255L));
            RgbToHsv(red_, green_, blue_, huePermille_, saturationPermille_);
            break;
        }
        if (cameraLight_) ApplyCameraLightProperties();
        Bump(cameraLightEnabled_ ? "CAMERA LIGHT LIVE" : "CAMERA LIGHT CONFIG");
    }

    void WorldLightingRuntime::SetCameraLightPalette(std::int32_t huePermille, std::int32_t saturationPermille) noexcept
    {
        huePermille_ = std::clamp(huePermille, 0, kPermilleMax);
        saturationPermille_ = std::clamp(saturationPermille, 0, kPermilleMax);
        HsvToRgb(huePermille_, saturationPermille_, red_, green_, blue_);
        if (cameraLight_) ApplyCameraLightProperties();
        Bump(cameraLightEnabled_ ? "CAMERA LIGHT LIVE" : "CAMERA LIGHT COLOR");
    }

    bool WorldLightingRuntime::EnsureCameraLight() noexcept
    {
        if (cameraLight_) return true;
        auto* playerCamera = RE::PlayerCamera::GetSingleton();
        if (!playerCamera || !playerCamera->cameraRoot) return false;

        auto* scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
        if (!scene) return false;

        auto* raw = CreatePointLight();
        if (!raw) {
            Bump("CAMERA LIGHT ALLOC FAILED");
            return false;
        }
        cameraLight_.reset(raw);
        raw->name = RE::BSFixedString("Cinema Camera Light");
        raw->GetLightRuntimeData().ambient = { 0.0F, 0.0F, 0.0F };
        raw->GetLightRuntimeData().fade = 1.0F;
        raw->SetAppCulled(false);

        playerCamera->cameraRoot->AttachChild(raw, true);
        attachedRoot_ = playerCamera->cameraRoot.get();

        RE::ShadowSceneNode::LIGHT_CREATE_PARAMS params{};
        params.unk00 = 1;
        params.unk01 = 0;
        params.portalStrict = false;
        params.affectLand = true;
        params.unk04 = 1;
        params.neverFades = true;
        params.fov = 1.0F;
        params.falloff = 1.0F;
        params.nearDistance = 5.0F;
        params.depthBias = 0.0F;
        params.unk18 = 0;
        params.objectNode = nullptr;
        params.lensFlareData = nullptr;

        registeredLight_ = AddSceneLight(scene, raw, params);
        if (!registeredLight_) {
            if (raw->parent) raw->parent->DetachChild(raw);
            cameraLight_ = nullptr;
            attachedRoot_ = nullptr;
            Bump("CAMERA LIGHT REGISTER FAILED");
            return false;
        }
        registeredScene_ = scene;
        ApplyCameraLightProperties();
        (void)UpdateCameraAnchor();
        Bump("CAMERA LIGHT LIVE");
        spdlog::info(
            "M1_CAMERA_LIGHT state=CREATED owner=CINEMA type=POINT cameraAnchor=1 shadow=0 sharedLighMutation=0 radius={} brightness={} rgb={},{},{}",
            static_cast<int>(std::lround(RadiusFromPermille(radiusPermille_))),
            static_cast<int>(std::lround(BrightnessFromPermille(brightnessPermille_) * 100.0F)),
            red_, green_, blue_);
        return true;
    }

    void WorldLightingRuntime::DestroyCameraLight(const char* reason) noexcept
    {
        if (!cameraLight_) {
            registeredScene_ = nullptr;
            registeredLight_ = nullptr;
            attachedRoot_ = nullptr;
            return;
        }
        auto* raw = cameraLight_.get();
        if (registeredScene_) RemoveSceneLight(registeredScene_, raw);
        if (raw->parent) raw->parent->DetachChild(raw);
        cameraLight_ = nullptr;
        registeredScene_ = nullptr;
        registeredLight_ = nullptr;
        attachedRoot_ = nullptr;
        spdlog::info("M1_CAMERA_LIGHT state=RELEASED reason={} deterministicCleanup=1", reason ? reason : "UNKNOWN");
    }

    void WorldLightingRuntime::ApplyCameraLightProperties() noexcept
    {
        auto* light = cameraLight_.get();
        if (!light) return;

        const float brightness = BrightnessFromPermille(brightnessPermille_);
        const float radius = RadiusFromPermille(radiusPermille_);
        auto& data = light->GetLightRuntimeData();
        data.ambient = { 0.0F, 0.0F, 0.0F };
        data.diffuse = {
            static_cast<float>(red_) / 255.0F * brightness,
            static_cast<float>(green_) / 255.0F * brightness,
            static_cast<float>(blue_) / 255.0F * brightness
        };
        data.radius = { radius, radius, radius };
        data.fade = 1.0F;
        SetPointLightAttenuation(light, radius);

        const float contrast = static_cast<float>(contrastPermille_) / 1000.0F;
        const float budget = kAttenuationDenominatorAtRadius - 1.0F;
        auto& point = light->GetPointLightRuntimeData();
        point.constAttenuation = 1.0F;
        point.linearAttenuation = budget * (1.0F - contrast) / std::max(radius, 1.0F);
        point.quadraticAttenuation = budget * contrast / std::max(radius * radius, 1.0F);
    }

    bool WorldLightingRuntime::UpdateCameraAnchor() noexcept
    {
        auto* light = cameraLight_.get();
        auto* playerCamera = RE::PlayerCamera::GetSingleton();
        if (!light || !playerCamera || !playerCamera->cameraRoot) return false;

        auto* root = playerCamera->cameraRoot.get();
        if (attachedRoot_ != root) {
            if (light->parent) light->parent->DetachChild(light);
            root->AttachChild(light, true);
            attachedRoot_ = root;
        }

        auto* renderCamera = FindRenderCamera(root);
        const RE::NiTransform& cameraWorld = renderCamera ? renderCamera->world : root->world;
        const auto forward = NormalizedForward(cameraWorld.rotate);
        const RE::NiPoint3 desiredWorld{
            cameraWorld.translate.x + forward.x * kCameraForwardOffset,
            cameraWorld.translate.y + forward.y * kCameraForwardOffset,
            cameraWorld.translate.z + forward.z * kCameraForwardOffset
        };
        if (!FinitePoint(desiredWorld) || !std::isfinite(root->world.scale) || std::abs(root->world.scale) < 0.0001F) return false;

        const auto delta = desiredWorld - root->world.translate;
        const auto local = root->world.rotate.Transpose() * delta;
        light->local.translate = local / root->world.scale;
        light->world.translate = desiredWorld;
        light->previousWorld.translate = desiredWorld;
        if (registeredLight_) registeredLight_->worldTranslate = desiredWorld;
        return true;
    }

    RE::NiLight* WorldLightingRuntime::FindFirstLight(RE::NiAVObject* object) noexcept
    {
        if (!object) return nullptr;
        if (auto* light = netimmerse_cast<RE::NiLight*>(object)) return light;
        auto* node = object->AsNode();
        if (!node) return nullptr;
        for (auto& child : node->GetChildren()) {
            if (!child) continue;
            if (auto* light = FindFirstLight(child.get())) return light;
        }
        return nullptr;
    }

    RE::NiLight* WorldLightingRuntime::FindFirstPlacedLight(RE::NiAVObject* object) noexcept
    {
        if (!object) return nullptr;
        if (auto* light = netimmerse_cast<RE::NiLight*>(object)) {
            if (!IsLightPlacerRuntimeLight(light)) return light;
            return nullptr;
        }
        auto* node = object->AsNode();
        if (!node) return nullptr;
        for (auto& child : node->GetChildren()) {
            if (!child) continue;
            if (auto* light = FindFirstPlacedLight(child.get())) return light;
        }
        return nullptr;
    }

    RE::TESObjectREFR* WorldLightingRuntime::ResolveLightRef(std::uint32_t formId) noexcept
    {
        if (formId == 0) return nullptr;
        auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(formId);
        return ResolveLightBase(ref) ? ref : nullptr;
    }

    RE::TESObjectLIGH* WorldLightingRuntime::ResolveLightBase(RE::TESObjectREFR* ref) noexcept
    {
        if (!ref) return nullptr;
        auto* base = ref->GetBaseObject();
        if (!base || base->GetFormType() != RE::FormType::Light) return nullptr;
        return static_cast<RE::TESObjectLIGH*>(base);
    }

    RE::NiLight* WorldLightingRuntime::FindNamedLight(
        RE::NiAVObject* object, const RE::BSFixedString& name) noexcept
    {
        if (!object || name.empty()) return nullptr;
        if (auto* light = netimmerse_cast<RE::NiLight*>(object); light && light->name == name) return light;
        auto* node = object->AsNode();
        if (!node) return nullptr;
        for (auto& child : node->GetChildren()) {
            if (!child) continue;
            if (auto* light = FindNamedLight(child.get(), name)) return light;
        }
        return nullptr;
    }

    WorldLightingRuntime::ExistingCandidate* WorldLightingRuntime::FindExistingCandidate(
        std::uint32_t token) noexcept
    {
        if (!token) return nullptr;
        for (auto& candidate : existingCandidates_) {
            if (candidate.formId == token) return &candidate;
        }
        return nullptr;
    }

    const WorldLightingRuntime::ExistingCandidate* WorldLightingRuntime::FindExistingCandidate(
        std::uint32_t token) const noexcept
    {
        if (!token) return nullptr;
        for (const auto& candidate : existingCandidates_) {
            if (candidate.formId == token) return &candidate;
        }
        return nullptr;
    }

    WorldLightingRuntime::CinemaDuplicateLight* WorldLightingRuntime::FindCinemaDuplicate(
        std::uint32_t token) noexcept
    {
        if (!token) return nullptr;
        for (auto& duplicate : cinemaDuplicateLights_) {
            if (duplicate.used && duplicate.token == token) return &duplicate;
        }
        return nullptr;
    }

    const WorldLightingRuntime::CinemaDuplicateLight* WorldLightingRuntime::FindCinemaDuplicate(
        std::uint32_t token) const noexcept
    {
        if (!token) return nullptr;
        for (const auto& duplicate : cinemaDuplicateLights_) {
            if (duplicate.used && duplicate.token == token) return &duplicate;
        }
        return nullptr;
    }

    WorldLightingRuntime::ExistingTypeReplacement* WorldLightingRuntime::FindTypeReplacement(
        std::uint32_t token) noexcept
    {
        if (!token) return nullptr;
        for (auto& replacement : typeReplacements_) {
            if (replacement.used && replacement.token == token) return &replacement;
        }
        return nullptr;
    }

    const WorldLightingRuntime::ExistingTypeReplacement* WorldLightingRuntime::FindTypeReplacement(
        std::uint32_t token) const noexcept
    {
        if (!token) return nullptr;
        for (const auto& replacement : typeReplacements_) {
            if (replacement.used && replacement.token == token) return &replacement;
        }
        return nullptr;
    }

    bool WorldLightingRuntime::IsRotatableType(ExistingLightType type) noexcept
    {
        return type == ExistingLightType::Spot ||
            type == ExistingLightType::SpotShadow ||
            type == ExistingLightType::HemiShadow;
    }

    WorldLightingRuntime::ExistingMarkerType WorldLightingRuntime::MarkerTypeForLightType(
        ExistingLightType type) noexcept
    {
        switch (type) {
        case ExistingLightType::OmniShadow: return ExistingMarkerType::OmniShadow;
        case ExistingLightType::Spot: return ExistingMarkerType::Spot;
        case ExistingLightType::SpotShadow: return ExistingMarkerType::SpotShadow;
        case ExistingLightType::HemiShadow: return ExistingMarkerType::HemiShadow;
        case ExistingLightType::Omni:
        default: return ExistingMarkerType::Omni;
        }
    }

    ExistingLightType WorldLightingRuntime::DetectBaseLightType(const RE::TESObjectLIGH& base) noexcept
    {
        const auto& flags = base.data.flags;
        if (flags.any(RE::TES_LIGHT_FLAGS::kHemiShadow)) return ExistingLightType::HemiShadow;
        if (flags.any(RE::TES_LIGHT_FLAGS::kSpotShadow)) return ExistingLightType::SpotShadow;
        if (flags.any(RE::TES_LIGHT_FLAGS::kOmniShadow)) return ExistingLightType::OmniShadow;
        if (flags.any(RE::TES_LIGHT_FLAGS::kSpotlight)) return ExistingLightType::Spot;
        return ExistingLightType::Omni;
    }

    ExistingLightMotionMode WorldLightingRuntime::DetectBaseMotionMode(const RE::TESObjectLIGH* base) noexcept
    {
        if (!base) return ExistingLightMotionMode::Off;
        const auto& flags = base->data.flags;
        if (flags.any(RE::TES_LIGHT_FLAGS::kFlickerSlow)) return ExistingLightMotionMode::FlickerSlow;
        if (flags.any(RE::TES_LIGHT_FLAGS::kFlicker)) return ExistingLightMotionMode::Flicker;
        if (flags.any(RE::TES_LIGHT_FLAGS::kPulseSlow)) return ExistingLightMotionMode::PulseSlow;
        if (flags.any(RE::TES_LIGHT_FLAGS::kPulse)) return ExistingLightMotionMode::Pulse;
        return ExistingLightMotionMode::Off;
    }

    std::string WorldLightingRuntime::SourcePlugin(const RE::TESForm& form)
    {
        if (auto* file = form.GetFile(0)) {
            const auto name = file->GetFilename();
            if (!name.empty()) return std::string(name);
        }
        return "Runtime";
    }

    std::string WorldLightingRuntime::MakeLightCatalogLabel(const RE::TESObjectLIGH& form)
    {
        if (const auto* editorId = form.GetFormEditorID(); editorId && *editorId) return editorId;
        if (const auto* name = form.GetFullName(); name && *name) return name;
        char fallback[96]{};
        const auto plugin = SourcePlugin(form);
        const auto id = form.GetFile(0) ? form.GetLocalFormID() : form.GetFormID();
        std::snprintf(fallback, sizeof(fallback), "LIGH %s:%06X", plugin.c_str(), id & 0x00FFFFFFU);
        return fallback;
    }

    void WorldLightingRuntime::EnsureAddCatalog() noexcept
    {
        if (!addCatalogReady_) BuildAddCatalog();
        else if (addFiltered_.empty()) RebuildAddFilter();
    }

    void WorldLightingRuntime::BuildAddCatalog() noexcept
    {
        addCatalog_.clear();
        addSources_.clear();
        addSources_.push_back("ALL PLUGINS");

        auto* data = RE::TESDataHandler::GetSingleton();
        if (!data) {
            addCatalogReady_ = false;
            Bump("ADD LIGHT CATALOG FAILED");
            spdlog::error("M1_ADD_LIGHT catalog=FAILED reason=NO_DATA_HANDLER");
            return;
        }

        const auto addSource = [&](const std::string& source) {
            if (std::find(addSources_.begin() + 1, addSources_.end(), source) == addSources_.end()) {
                addSources_.push_back(source);
            }
        };

        for (auto* form : data->GetFormArray<RE::TESObjectLIGH>()) {
            if (!form) continue;
            LightCatalogEntry entry{};
            entry.formId = form->GetFormID();
            entry.localFormId = form->GetFile(0) ? form->GetLocalFormID() : form->GetFormID();
            entry.type = DetectBaseLightType(*form);
            entry.plugin = SourcePlugin(*form);
            entry.label = MakeLightCatalogLabel(*form);
            addSource(entry.plugin);
            addCatalog_.push_back(std::move(entry));
        }

        std::stable_sort(addCatalog_.begin(), addCatalog_.end(), [](const LightCatalogEntry& lhs, const LightCatalogEntry& rhs) {
            if (lhs.plugin != rhs.plugin) return lhs.plugin < rhs.plugin;
            return lhs.label < rhs.label;
        });

        addCatalogReady_ = true;
        addSourceIndex_ = 0;
        addScrollStart_ = 0;
        addSelectedFilteredIndex_ = -1;
        RebuildAddFilter();
        Bump("ADD LIGHT CATALOG READY");
        spdlog::info(
            "M1_ADD_LIGHT catalog=READY records={} plugins={} source=TESDATAHANDLER_LIGH lazyBuild=1 vanillaAndMods=1",
            addCatalog_.size(), addSources_.size() > 0 ? addSources_.size() - 1 : 0);
    }

    void WorldLightingRuntime::RebuildAddFilter() noexcept
    {
        addFiltered_.clear();
        const std::string selectedSource =
            addSourceIndex_ < addSources_.size() ? addSources_[addSourceIndex_] : "ALL PLUGINS";
        for (std::size_t i = 0; i < addCatalog_.size(); ++i) {
            if (addSourceIndex_ != 0 && addCatalog_[i].plugin != selectedSource) continue;
            addFiltered_.push_back(i);
        }
        if (addScrollStart_ >= addFiltered_.size()) addScrollStart_ = 0;
        if (addSelectedFilteredIndex_ >= static_cast<std::int32_t>(addFiltered_.size())) {
            addSelectedFilteredIndex_ = -1;
        }
        ++revision_;
    }

    const WorldLightingRuntime::LightCatalogEntry* WorldLightingRuntime::SelectedAddEntry() const noexcept
    {
        if (addSelectedFilteredIndex_ < 0 ||
            addSelectedFilteredIndex_ >= static_cast<std::int32_t>(addFiltered_.size())) return nullptr;
        const auto catalogIndex = addFiltered_[static_cast<std::size_t>(addSelectedFilteredIndex_)];
        return catalogIndex < addCatalog_.size() ? std::addressof(addCatalog_[catalogIndex]) : nullptr;
    }

    void WorldLightingRuntime::CycleAddSource(bool forward) noexcept
    {
        EnsureAddCatalog();
        if (addSources_.empty()) return;
        const auto count = static_cast<std::uint32_t>(addSources_.size());
        addSourceIndex_ = forward ?
            (addSourceIndex_ + 1U) % count :
            (addSourceIndex_ + count - 1U) % count;
        addScrollStart_ = 0;
        addSelectedFilteredIndex_ = -1;
        RebuildAddFilter();
        Bump("ADD LIGHT SOURCE");
    }

    void WorldLightingRuntime::ScrollAddCatalog(bool down, std::uint32_t rows) noexcept
    {
        EnsureAddCatalog();
        if (addFiltered_.empty()) return;
        rows = std::max<std::uint32_t>(rows, 1U);
        const auto maxStart = addFiltered_.size() > WorldLightingUiSnapshot::kAddVisibleRows ?
            addFiltered_.size() - WorldLightingUiSnapshot::kAddVisibleRows : 0U;
        if (down) {
            addScrollStart_ = static_cast<std::uint32_t>(std::min<std::size_t>(maxStart, addScrollStart_ + rows));
        } else {
            addScrollStart_ = addScrollStart_ > rows ? addScrollStart_ - rows : 0U;
        }
        ++revision_;
    }

    void WorldLightingRuntime::SelectAddVisibleSlot(std::uint32_t slot) noexcept
    {
        EnsureAddCatalog();
        if (slot >= WorldLightingUiSnapshot::kAddVisibleRows) return;
        const auto filteredIndex = static_cast<std::size_t>(addScrollStart_) + slot;
        if (filteredIndex >= addFiltered_.size()) return;
        addSelectedFilteredIndex_ = static_cast<std::int32_t>(filteredIndex);
        Bump("ADD LIGHT SELECTED");
    }

    void WorldLightingRuntime::AddSelectedCatalogLight() noexcept
    {
        EnsureAddCatalog();
        const auto* entry = SelectedAddEntry();
        if (!sessionActive_ || !entry) {
            Bump("SELECT LIGHT RECORD");
            return;
        }

        auto* base = RE::TESForm::LookupByID<RE::TESObjectLIGH>(entry->formId);
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* playerCamera = RE::PlayerCamera::GetSingleton();
        auto* scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
        if (!base || !player || !player->Get3D() || !playerCamera || !playerCamera->cameraRoot || !scene) {
            Bump("ADD LIGHT RUNTIME UNAVAILABLE");
            spdlog::warn(
                "M1_ADD_LIGHT spawn=FAILED form={:08X} reason=RUNTIME_UNAVAILABLE base={} player={} camera={} scene={}",
                entry->formId, base ? 1 : 0, player ? 1 : 0, playerCamera ? 1 : 0, scene ? 1 : 0);
            return;
        }

        Skyrim::ViewportCreatePlacement placement{};const char* placementReason{};
        if(!Skyrim::BuildViewportCreatePlacement(placement,placementReason) ||
            !std::isfinite(scene->world.scale) || std::abs(scene->world.scale)<0.0001F) {
            Bump("CREATE LIGHT POSITION UNAVAILABLE");
            spdlog::warn("M1_ADD_LIGHT spawn=REJECT reason={} fallbackPosition=NONE",placementReason);
            return;
        }
        CinemaDuplicateLight* slot = nullptr;
        for (auto& owned : cinemaDuplicateLights_) {
            if (!owned.used) {
                slot = std::addressof(owned);
                break;
            }
        }
        if (!slot) {
            Bump("ADD LIGHT LIMIT");
            spdlog::warn("M1_ADD_LIGHT spawn=FAILED form={:08X} reason=CAPACITY capacity={}",
                entry->formId, cinemaDuplicateLights_.size());
            return;
        }

        const auto token = AllocateCinemaDuplicateToken();
        if (!token) {
            Bump("ADD LIGHT TOKEN FAILED");
            return;
        }
        auto* raw = CreatePointLight();
        if (!raw) {
            Bump("ADD LIGHT ALLOC FAILED");
            return;
        }

        RE::NiPointer<RE::NiPointLight> ownedLight{ raw };
        raw->name = RE::BSFixedString("Cinema Added Light");
        auto& runtime = raw->GetLightRuntimeData();
        runtime.ambient = { 0.0F, 0.0F, 0.0F };
        runtime.diffuse = {
            static_cast<float>(base->data.color.red) / 255.0F,
            static_cast<float>(base->data.color.green) / 255.0F,
            static_cast<float>(base->data.color.blue) / 255.0F
        };
        const float radius = std::clamp(static_cast<float>(base->data.radius), kExistingMinimumRadius, kExistingMaximumRadius);
        runtime.radius = { radius, radius, radius };
        runtime.fade = std::isfinite(base->fade) && base->fade > 0.0F ? base->fade : 1.0F;
        if (entry->type != ExistingLightType::Omni) runtime.radius.z = 1.414F;
        raw->SetAppCulled(false);
        SetPointLightAttenuation(raw, radius);

        const auto spawnWorld=placement.position;
        spdlog::info("M1_ADD_LIGHT placement=VIEW_CENTER source=ACTIVE_RENDER_CAMERA distance={:.2f} screen=({:.5f},{:.5f}) shortened={} world=({:.3f},{:.3f},{:.3f})",
            placement.distance,placement.screenX,placement.screenY,placement.shortened?1:0,spawnWorld.x,spawnWorld.y,spawnWorld.z);

        scene->AttachChild(raw, true);
        const auto inverseScene = scene->world.Invert();
        raw->local.translate = inverseScene * spawnWorld;
        raw->local.rotate = scene->world.rotate.Transpose() * placement.cameraRotation;
        raw->local.scale = 1.0F / std::max(std::abs(scene->world.scale), 0.0001F);
        UpdateLiveTransform(raw);

        const bool wantsShadow =
            entry->type == ExistingLightType::OmniShadow ||
            entry->type == ExistingLightType::SpotShadow ||
            entry->type == ExistingLightType::HemiShadow;
        float sourceFovDegrees = base->data.fov;
        if (!std::isfinite(sourceFovDegrees) || sourceFovDegrees <= 1.0F || sourceFovDegrees > 179.0F) {
            sourceFovDegrees = 90.0F;
        }
        float rendererFov = 1.0F;
        switch (entry->type) {
        case ExistingLightType::OmniShadow: rendererFov = RE::NI_TWO_PI; break;
        case ExistingLightType::HemiShadow: rendererFov = RE::NI_PI; break;
        case ExistingLightType::Spot:
        case ExistingLightType::SpotShadow: rendererFov = RE::deg_to_rad(sourceFovDegrees); break;
        case ExistingLightType::Omni:
        default: rendererFov = 1.0F; break;
        }

        RE::ShadowSceneNode::LIGHT_CREATE_PARAMS params{};
        params.unk00 = 1;
        params.unk01 = wantsShadow ? 1 : 0;
        params.portalStrict = base->data.flags.any(RE::TES_LIGHT_FLAGS::kPortalStrict);
        params.affectLand = true;
        params.unk04 = 1;
        params.neverFades = true;
        params.fov = rendererFov;
        params.falloff = std::isfinite(base->data.fallofExponent) && base->data.fallofExponent > 0.0F ?
            base->data.fallofExponent : 1.0F;
        params.nearDistance = std::isfinite(base->data.nearDistance) && base->data.nearDistance >= 0.0F ?
            base->data.nearDistance : 5.0F;
        params.depthBias = 0.0F;
        params.unk18 = 0;
        params.objectNode = nullptr;
        // Keep lens-flare controller ownership out of the session-spawn path.
        // The selected LIGH still supplies color/radius/type/falloff/FOV/near.
        params.lensFlareData = nullptr;

        auto* registered = AddSceneLight(scene, raw, params);
        if (!registered) {
            if (raw->parent) raw->parent->DetachChild(raw);
            Bump("ADD LIGHT REGISTER FAILED");
            spdlog::warn("M1_ADD_LIGHT spawn=FAILED form={:08X} reason=RENDERER_REGISTER", entry->formId);
            return;
        }

        slot->used = true;
        slot->catalogSpawned = true;
        slot->token = token;
        slot->sourceHostFormId = player->GetFormID();
        slot->baseLightFormId = base->GetFormID();
        slot->type = entry->type;
        slot->rotatable = IsRotatableType(entry->type);
        slot->catalogLabel = entry->label;
        slot->catalogPlugin = entry->plugin;
        slot->light = ownedLight;
        slot->registeredScene = scene;
        slot->registeredLight = registered;
        ownedLight = nullptr;

        existingEditorEnabled_ = true;
        RefreshExistingCandidates(true);
        SelectExistingLight(token);
        if (auto* spawnedLease = EnsureLease(token)) {
            const auto nativeMotion = DetectBaseMotionMode(base);
            if (nativeMotion != ExistingLightMotionMode::Off) {
                spawnedLease->motionMode = nativeMotion;
                spawnedLease->motionOverride = true;
                const float nativeSpeed = std::abs(base->data.flickerPeriodRecip);
                spawnedLease->motionSpeedPermille = nativeSpeed > 0.0001F ?
                    std::clamp(static_cast<std::int32_t>(std::lround(nativeSpeed * 10.0F)), 25, 1000) : 500;
                spawnedLease->motionIntensityPermille = std::clamp(
                    static_cast<std::int32_t>(std::lround(std::abs(base->data.flickerIntensityAmplitude) * 1000.0F)),
                    0, 1000);
                spawnedLease->motionMovementPermille = std::clamp(
                    static_cast<std::int32_t>(std::lround(std::abs(base->data.flickerMovementAmplitude) / 128.0F * 1000.0F)),
                    0, 1000);
                spdlog::info(
                    "M1_LIGHT_MOTION sourceTemplate={:08X} token={:08X} mode={} speed={} intensity={} movement={} inheritVanillaData=1",
                    base->GetFormID(), token, static_cast<std::uint32_t>(nativeMotion),
                    spawnedLease->motionSpeedPermille, spawnedLease->motionIntensityPermille,
                    spawnedLease->motionMovementPermille);
            }
        }
        Bump("NEW LIGHT ADDED");
        spdlog::info(
            "M1_ADD_LIGHT spawn=CREATED token={:08X} template={:08X} plugin='{}' label='{}' type={} shadow={} rendererShadow={} radius={:.1f} spawn=VIEW_CENTER_VERIFIED owner=CINEMA sessionOwned=1 espWrite=0 saveWrite=0",
            token, entry->formId, entry->plugin, entry->label, static_cast<std::uint32_t>(entry->type),
            wantsShadow ? 1 : 0, skyrim_cast<RE::BSShadowLight*>(registered) ? 1 : 0, radius);
    }

    ExistingLightType WorldLightingRuntime::DetectExistingLightType(
        std::uint32_t token,
        const RE::TESObjectLIGH* base,
        const RE::NiLight* light,
        ExistingLightSource source) const noexcept
    {
        if (const auto* replacement = FindTypeReplacement(token)) return replacement->type;
        if (source == ExistingLightSource::CinemaDuplicate) {
            if (const auto* duplicate = FindCinemaDuplicate(token)) return duplicate->type;
        }

        if (source == ExistingLightSource::LightPlacer ||
            (source == ExistingLightSource::CinemaDuplicate && IsLightPlacerRuntimeLight(light))) {
            if (base) {
                const auto& flags = base->data.flags;
                if (flags.any(RE::TES_LIGHT_FLAGS::kHemiShadow)) return ExistingLightType::HemiShadow;
                if (flags.any(RE::TES_LIGHT_FLAGS::kSpotShadow)) return ExistingLightType::SpotShadow;
                if (flags.any(RE::TES_LIGHT_FLAGS::kSpotlight)) return ExistingLightType::Spot;
            }
            if (light) {
                const auto encodedFlags = std::bit_cast<std::uint32_t>(light->GetLightRuntimeData().ambient.red);
                if ((encodedFlags & (1u << 1)) != 0) return ExistingLightType::OmniShadow;
            }
            return ExistingLightType::Omni;
        }

        if (base) {
            const auto& flags = base->data.flags;
            if (flags.any(RE::TES_LIGHT_FLAGS::kHemiShadow)) return ExistingLightType::HemiShadow;
            if (flags.any(RE::TES_LIGHT_FLAGS::kSpotShadow)) return ExistingLightType::SpotShadow;
            if (flags.any(RE::TES_LIGHT_FLAGS::kOmniShadow)) return ExistingLightType::OmniShadow;
            if (flags.any(RE::TES_LIGHT_FLAGS::kSpotlight)) return ExistingLightType::Spot;
        }
        return ExistingLightType::Omni;
    }

    std::uint32_t WorldLightingRuntime::AllocateCinemaDuplicateToken() noexcept
    {
        for (std::uint32_t attempt = 0; attempt < 0x00FFFFFFU; ++attempt) {
            auto token = nextCinemaDuplicateToken_++;
            if ((nextCinemaDuplicateToken_ & 0xFF000000U) != 0xC1000000U) {
                nextCinemaDuplicateToken_ = 0xC1000001U;
            }
            token = 0xC1000000U | (token & 0x00FFFFFFU);
            if ((token & 0x00FFFFFFU) == 0U) continue;
            if (RE::TESForm::LookupByID(token)) continue;
            if (FindCinemaDuplicate(token) || FindExistingCandidate(token)) continue;
            return token;
        }
        return 0;
    }

    void WorldLightingRuntime::DestroyCinemaDuplicates(const char* reason) noexcept
    {
        std::uint32_t destroyed = 0;
        for (auto& duplicate : cinemaDuplicateLights_) {
            if (!duplicate.used) continue;
            auto* light = duplicate.light.get();
            if (light && duplicate.registeredScene) {
                RemoveSceneLight(duplicate.registeredScene, light);
            }
            if (light && light->parent) {
                light->parent->DetachChild(light);
            }
            duplicate = {};
            ++destroyed;
        }
        nextCinemaDuplicateToken_ = 0xC1000001U;
        if (destroyed > 0) {
            spdlog::info(
                "M1_EXISTING_LIGHT duplicate=DESTROY_ALL count={} reason={} sessionOwned=1 persistentWrite=0",
                destroyed, reason ? reason : "UNKNOWN");
        }
    }

    void WorldLightingRuntime::DestroyTypeReplacement(
        ExistingTypeReplacement& replacement,
        const char* reason,
        bool restoreOriginal) noexcept
    {
        if (!replacement.used) return;
        const auto token = replacement.token;
        const auto type = replacement.type;
        auto* replacementLight = replacement.light.get();
        if (replacementLight && replacement.registeredScene) {
            RemoveSceneLight(replacement.registeredScene, replacementLight);
        }
        if (replacementLight && replacementLight->parent) {
            replacementLight->parent->DetachChild(replacementLight);
        }
        if (restoreOriginal && replacement.originalLight) {
            replacement.originalLight->SetAppCulled(replacement.originalAppCulled);
        }
        replacement = {};
        spdlog::info(
            "M1_EXISTING_LIGHT typeReplacement=DESTROYED token={:08X} type={} restoreOriginal={} reason={} sharedLighMutation=0 persistentWrite=0",
            token, static_cast<std::uint32_t>(type), restoreOriginal ? 1 : 0,
            reason ? reason : "UNKNOWN");
    }

    void WorldLightingRuntime::DestroyAllTypeReplacements(const char* reason) noexcept
    {
        std::uint32_t count = 0;
        for (auto& replacement : typeReplacements_) {
            if (!replacement.used) continue;
            DestroyTypeReplacement(replacement, reason, true);
            ++count;
        }
        if (count > 0) {
            spdlog::info(
                "M1_EXISTING_LIGHT typeReplacement=DESTROY_ALL count={} reason={} sessionOwned=1 espWrite=0 saveWrite=0",
                count, reason ? reason : "UNKNOWN");
        }
    }

    RE::TESObjectREFR* WorldLightingRuntime::ResolveExistingHost(std::uint32_t token) const noexcept
    {
        if (const auto* duplicate = FindCinemaDuplicate(token)) {
            return duplicate->sourceHostFormId ?
                RE::TESForm::LookupByID<RE::TESObjectREFR>(duplicate->sourceHostFormId) : nullptr;
        }
        if (const auto* candidate = FindExistingCandidate(token)) {
            return candidate->hostFormId ?
                RE::TESForm::LookupByID<RE::TESObjectREFR>(candidate->hostFormId) : nullptr;
        }
        return ResolveLightRef(token);
    }

    RE::TESObjectLIGH* WorldLightingRuntime::ResolveExistingBase(std::uint32_t token) const noexcept
    {
        if (const auto* duplicate = FindCinemaDuplicate(token)) {
            if (duplicate->baseLightFormId) {
                return RE::TESForm::LookupByID<RE::TESObjectLIGH>(duplicate->baseLightFormId);
            }
            auto* host = duplicate->sourceHostFormId ?
                RE::TESForm::LookupByID<RE::TESObjectREFR>(duplicate->sourceHostFormId) : nullptr;
            return ResolveLightBase(host);
        }
        if (const auto* candidate = FindExistingCandidate(token)) {
            if (candidate->baseLightFormId) {
                return RE::TESForm::LookupByID<RE::TESObjectLIGH>(candidate->baseLightFormId);
            }
            auto* host = candidate->hostFormId ?
                RE::TESForm::LookupByID<RE::TESObjectREFR>(candidate->hostFormId) : nullptr;
            return ResolveLightBase(host);
        }
        auto* ref = ResolveLightRef(token);
        return ResolveLightBase(ref);
    }

    RE::NiLight* WorldLightingRuntime::ResolveExistingLight(std::uint32_t token) const noexcept
    {
        if (const auto* replacement = FindTypeReplacement(token)) return replacement->light.get();
        if (const auto* candidate = FindExistingCandidate(token)) {
            if (candidate->source == ExistingLightSource::CinemaDuplicate) {
                if (const auto* duplicate = FindCinemaDuplicate(token)) return duplicate->light.get();
                return nullptr;
            }
            auto* host = candidate->hostFormId ?
                RE::TESForm::LookupByID<RE::TESObjectREFR>(candidate->hostFormId) : nullptr;
            auto* root = host ? host->Get3D() : nullptr;
            if (!root) return nullptr;
            if (candidate->source == ExistingLightSource::LightPlacer) {
                return FindNamedLight(root, candidate->runtimeLightName);
            }
            return FindFirstPlacedLight(root);
        }
        if (const auto* duplicate = FindCinemaDuplicate(token)) return duplicate->light.get();
        auto* ref = ResolveLightRef(token);
        return ref ? FindFirstPlacedLight(ref->Get3D()) : nullptr;
    }

    RE::TESObjectREFR* WorldLightingRuntime::ResolveLeaseHost(const ExistingLightLease& lease) const noexcept
    {
        return lease.hostFormId ? RE::TESForm::LookupByID<RE::TESObjectREFR>(lease.hostFormId) : nullptr;
    }

    RE::TESObjectLIGH* WorldLightingRuntime::ResolveLeaseBase(const ExistingLightLease& lease) const noexcept
    {
        if (lease.baseLightFormId) return RE::TESForm::LookupByID<RE::TESObjectLIGH>(lease.baseLightFormId);
        return ResolveLightBase(ResolveLeaseHost(lease));
    }

    RE::NiLight* WorldLightingRuntime::ResolveLeaseLight(const ExistingLightLease& lease) const noexcept
    {
        if (const auto* replacement = FindTypeReplacement(lease.formId)) return replacement->light.get();
        if (lease.source == ExistingLightSource::CinemaDuplicate) {
            if (const auto* duplicate = FindCinemaDuplicate(lease.formId)) return duplicate->light.get();
            return nullptr;
        }
        auto* host = ResolveLeaseHost(lease);
        auto* root = host ? host->Get3D() : nullptr;
        if (!root) return nullptr;
        return lease.source == ExistingLightSource::LightPlacer ?
            FindNamedLight(root, lease.runtimeLightName) : FindFirstPlacedLight(root);
    }

    bool WorldLightingRuntime::IsRotatableLight(const RE::TESObjectLIGH* base) noexcept
    {
        if (!base) return false;
        return base->data.flags.any(RE::TES_LIGHT_FLAGS::kSpotlight) ||
            base->data.flags.any(RE::TES_LIGHT_FLAGS::kSpotShadow) ||
            base->data.flags.any(RE::TES_LIGHT_FLAGS::kHemiShadow);
    }

    RE::BSLight* WorldLightingRuntime::FindRendererLight(RE::NiLight* light) noexcept
    {
        return FindRendererLightLocal(light);
    }

    bool WorldLightingRuntime::ProjectWorld(const RE::NiPoint3& point, float& x, float& y, float& depth) noexcept
    {
        auto* camera = RE::Main::WorldRootCamera();
        if (!camera || !FinitePoint(point)) return false;
        const auto& data = camera->GetRuntimeData();
        const auto& data2 = camera->GetRuntimeData2();
        if (!RE::NiCamera::WorldPtToScreenPt3(data.worldToCam, data2.port, point, x, y, depth, kProjectionEpsilon)) return false;
        return std::isfinite(x) && std::isfinite(y) && std::isfinite(depth);
    }

    bool WorldLightingRuntime::ScreenRay(
        float screenX,
        float screenY,
        RE::NiPoint3& origin,
        RE::NiPoint3& direction) noexcept
    {
        auto* camera = RE::Main::WorldRootCamera();
        if (!camera) return false;

        screenX = std::clamp(screenX, 0.0F, 1.0F);
        screenY = std::clamp(screenY, 0.0F, 1.0F);

        // R48N7R3: unproject through the exact matrix used by EditorGizmoRenderer.
        // This is the world-ray equivalent of In-Game Patcher's camera ray:
        // interaction and presentation now share one optical authority.
        float inverse[4][4]{};
        if (!InvertMatrix4(camera->GetRuntimeData().worldToCam, inverse)) return false;

        const float clipX = screenX * 2.0F - 1.0F;
        const float clipY = 1.0F - screenY * 2.0F;
        const auto unproject = [&](float clipZ, RE::NiPoint3& world) noexcept {
            const float clip[4]{ clipX, clipY, clipZ, 1.0F };
            float out[4]{};
            for (std::size_t r = 0; r < 4; ++r) {
                for (std::size_t c = 0; c < 4; ++c) out[r] += inverse[r][c] * clip[c];
            }
            if (!std::isfinite(out[3]) || std::abs(out[3]) < 1.0e-8F) return false;
            const float invW = 1.0F / out[3];
            world = RE::NiPoint3{ out[0] * invW, out[1] * invW, out[2] * invW };
            return FinitePoint(world);
        };

        RE::NiPoint3 nearPoint{}, farPoint{};
        if (!unproject(0.0F, nearPoint) || !unproject(1.0F, farPoint)) return false;
        const auto delta = farPoint - nearPoint;
        if (!FinitePoint(delta) || delta.SqrLength() < 1.0e-8F) return false;
        origin = nearPoint;
        direction = Normalized(delta, RE::NiPoint3{ 0.0F, 1.0F, 0.0F });
        return FinitePoint(origin) && FinitePoint(direction);
    }

    bool WorldLightingRuntime::IntersectRayPlane(
        const RE::NiPoint3& rayOrigin,
        const RE::NiPoint3& rayDirection,
        const RE::NiPoint3& planePoint,
        const RE::NiPoint3& planeNormal,
        RE::NiPoint3& hit) noexcept
    {
        const float denominator = planeNormal.Dot(rayDirection);
        if (!std::isfinite(denominator) || std::abs(denominator) < 1.0e-5F) return false;
        const float distance = planeNormal.Dot(planePoint - rayOrigin) / denominator;
        if (!std::isfinite(distance) || distance <= 0.0001F) return false;
        hit = rayOrigin + rayDirection * distance;
        return FinitePoint(hit);
    }

    std::int32_t WorldLightingRuntime::DeriveContrastPermille(const RE::NiPointLight* light) noexcept
    {
        if (!light) return 500;
        const auto& data = light->GetLightRuntimeData();
        const auto& point = light->GetPointLightRuntimeData();
        const float radius = std::max(std::abs(data.radius.x), 1.0F);
        const float linear = std::max(0.0F, point.linearAttenuation * radius);
        const float quadratic = std::max(0.0F, point.quadraticAttenuation * radius * radius);
        const float sum = linear + quadratic;
        if (!std::isfinite(sum) || sum <= 0.000001F) return 500;
        return std::clamp(static_cast<std::int32_t>(std::lround(quadratic / sum * 1000.0F)), 0, 1000);
    }

    WorldLightingRuntime::ExistingLightLease* WorldLightingRuntime::FindLease(std::uint32_t formId) noexcept
    {
        for (auto& lease : existingLeases_) {
            if (lease.used && lease.formId == formId) return &lease;
        }
        return nullptr;
    }

    const WorldLightingRuntime::ExistingLightLease* WorldLightingRuntime::FindLease(std::uint32_t formId) const noexcept
    {
        for (const auto& lease : existingLeases_) {
            if (lease.used && lease.formId == formId) return &lease;
        }
        return nullptr;
    }

    WorldLightingRuntime::ExistingLightLease* WorldLightingRuntime::EnsureLease(std::uint32_t formId) noexcept
    {
        if (auto* existing = FindLease(formId)) return existing;
        const auto* candidate = FindExistingCandidate(formId);
        if (!candidate) return nullptr;
        auto* ref = ResolveExistingHost(formId);
        auto* light = ResolveExistingLight(formId);
        if (!ref || !light) return nullptr;

        for (auto& lease : existingLeases_) {
            if (lease.used) continue;
            lease = {};
            lease.used = true;
            lease.formId = formId;
            lease.source = candidate->source;
            lease.hostFormId = candidate->hostFormId;
            lease.baseLightFormId = candidate->baseLightFormId;
            lease.runtimeLightName = candidate->runtimeLightName;
            lease.enabled = !light->GetAppCulled();
            lease.brightnessPermille = 500;
            lease.radiusPermille = 500;
            if (auto* point = netimmerse_cast<RE::NiPointLight*>(light)) {
                lease.falloffPermille = DeriveContrastPermille(point);
            }
            lease.targetWorldTranslate = light->world.translate;
            lease.targetWorldRotate = light->world.rotate;
            CaptureBaseline(lease, light);
            const float peak = std::max({
                std::max(0.0F, lease.baseline.diffuse.red),
                std::max(0.0F, lease.baseline.diffuse.green),
                std::max(0.0F, lease.baseline.diffuse.blue)
            });
            if (peak > 1.0e-5F) {
                const auto toByte = [peak](float value) {
                    return static_cast<std::uint8_t>(std::clamp(
                        std::lround(std::max(0.0F, value) / peak * 255.0F), 0L, 255L));
                };
                lease.colorRed = toByte(lease.baseline.diffuse.red);
                lease.colorGreen = toByte(lease.baseline.diffuse.green);
                lease.colorBlue = toByte(lease.baseline.diffuse.blue);
                RgbToHsv(
                    lease.colorRed,
                    lease.colorGreen,
                    lease.colorBlue,
                    lease.huePermille,
                    lease.saturationPermille);
            }
            auto* base = ResolveLeaseBase(lease);
            lease.motionMode = DetectBaseMotionMode(base);
            if (base && lease.motionMode != ExistingLightMotionMode::Off) {
                const float nativeSpeed = std::abs(base->data.flickerPeriodRecip);
                lease.motionSpeedPermille = nativeSpeed > 0.0001F ?
                    std::clamp(static_cast<std::int32_t>(std::lround(nativeSpeed * 10.0F)), 25, 1000) : 500;
                lease.motionIntensityPermille = std::clamp(
                    static_cast<std::int32_t>(std::lround(std::abs(base->data.flickerIntensityAmplitude) * 1000.0F)),
                    0, 1000);
                lease.motionMovementPermille = std::clamp(
                    static_cast<std::int32_t>(std::lround(std::abs(base->data.flickerMovementAmplitude) / 128.0F * 1000.0F)),
                    0, 1000);
            }
            spdlog::info(
                "M1_EXISTING_LIGHT lease=ACQUIRED token={:08X} source={} host={:08X} base={:08X} runtimeName={} sharedLighMutation=0 liveInstanceOnly=1 uiLifetimeIndependent=1",
                lease.formId,
                lease.source == ExistingLightSource::LightPlacer ? "LIGHT_PLACER" :
                    (lease.source == ExistingLightSource::CinemaDuplicate ? "CINEMA_DUPLICATE" : "PLACED_LIGH"),
                lease.hostFormId, base ? base->GetFormID() : 0U,
                lease.runtimeLightName.empty() ? "<placed>" : lease.runtimeLightName.c_str());
            return &lease;
        }
        Bump("EXISTING LIGHT LEASE LIMIT");
        spdlog::warn("M1_EXISTING_LIGHT lease=FAILED reason=CAPACITY form={:08X} capacity={}", formId, existingLeases_.size());
        return nullptr;
    }

    void WorldLightingRuntime::CaptureBaseline(ExistingLightLease& lease, RE::NiLight* light) noexcept
    {
        if (!light) return;
        auto& baseline = lease.baseline;
        baseline = {};
        baseline.captured = true;
        baseline.representationKey = reinterpret_cast<std::uintptr_t>(light);
        baseline.appCulled = light->GetAppCulled();
        const auto& data = light->GetLightRuntimeData();
        baseline.ambient = data.ambient;
        baseline.diffuse = data.diffuse;
        baseline.radius = data.radius;
        baseline.fade = data.fade;
        baseline.local = light->local;
        if (auto* point = netimmerse_cast<RE::NiPointLight*>(light)) {
            baseline.pointLight = true;
            const auto& pointData = point->GetPointLightRuntimeData();
            baseline.constAttenuation = pointData.constAttenuation;
            baseline.linearAttenuation = pointData.linearAttenuation;
            baseline.quadraticAttenuation = pointData.quadraticAttenuation;
        }
    }

    void WorldLightingRuntime::ApplyLease(ExistingLightLease& lease) noexcept
    {
        if (!lease.used) return;
        auto* ref = ResolveLeaseHost(lease);
        auto* light = ResolveLeaseLight(lease);
        if (!ref || !light) return;

        const auto key = reinterpret_cast<std::uintptr_t>(light);
        const bool typeReplacementActive = FindTypeReplacement(lease.formId) != nullptr;
        if (!typeReplacementActive && (!lease.baseline.captured || lease.baseline.representationKey != key)) {
            CaptureBaseline(lease, light);
            spdlog::info(
                "M1_EXISTING_LIGHT representation=REACQUIRED token={:08X} source={} host={:08X} key=0x{:X} baselineRecaptured=1 sharedLighMutation=0",
                lease.formId, lease.source == ExistingLightSource::LightPlacer ? "LIGHT_PLACER" :
                    (lease.source == ExistingLightSource::CinemaDuplicate ? "CINEMA_DUPLICATE" : "PLACED_LIGH"),
                lease.hostFormId, key);
        }

        // Type replacement is a new engine representation of the same logical
        // editor object. Keep the lease baseline anchored to the original live
        // light so RESET/session-end can restore exact original state.
        const auto& baseline = lease.baseline;
        auto& data = light->GetLightRuntimeData();
        if (lease.enabledOverride) light->SetAppCulled(!lease.enabled);

        if (lease.colorOverride || lease.brightnessOverride || lease.motionOverride) {
            RE::NiColor target = baseline.diffuse;
            if (lease.colorOverride) {
                const float peak = std::max({
                    std::max(0.0F, baseline.diffuse.red),
                    std::max(0.0F, baseline.diffuse.green),
                    std::max(0.0F, baseline.diffuse.blue)
                });
                target = {
                    static_cast<float>(lease.colorRed) / 255.0F * peak,
                    static_cast<float>(lease.colorGreen) / 255.0F * peak,
                    static_cast<float>(lease.colorBlue) / 255.0F * peak
                };
            }
            const float factor = lease.brightnessOverride ?
                RelativeScaleFromPermille(lease.brightnessPermille) : 1.0F;
            data.diffuse = {
                target.red * factor,
                target.green * factor,
                target.blue * factor
            };
        }

        auto* point = netimmerse_cast<RE::NiPointLight*>(light);
        if (lease.radiusOverride) {
            const float baseRadius = std::max(std::abs(baseline.radius.x), kExistingMinimumRadius);
            const float targetRadius = ExistingRadiusFromPermille(baseRadius, lease.radiusPermille);
            const float factor = targetRadius / baseRadius;
            data.radius = baseline.radius * factor;
            if (point) SetPointLightAttenuation(point, targetRadius);
        }

        if (lease.falloffOverride && point) {
            const float radius = std::max(std::abs(data.radius.x), 1.0F);
            auto& pointData = point->GetPointLightRuntimeData();
            // FALLOFF is the actual curve shape: 0 = softer/linear reach,
            // 1000 = harder/quadratic concentration. Preserve endpoint budget.
            const float budget = std::max(0.000001F,
                std::max(0.0F, pointData.linearAttenuation * radius) +
                std::max(0.0F, pointData.quadraticAttenuation * radius * radius));
            const float falloff = static_cast<float>(std::clamp(lease.falloffPermille, 0, 1000)) / 1000.0F;
            pointData.linearAttenuation = budget * (1.0F - falloff) / radius;
            pointData.quadraticAttenuation = budget * falloff / (radius * radius);
        }

        if ((lease.transformOverride || lease.motionOverride) && light->parent) {
            const auto inverseParent = light->parent->world.Invert();
            light->local.translate = inverseParent * lease.targetWorldTranslate;
            light->local.rotate = light->parent->world.rotate.Transpose() * lease.targetWorldRotate;
            UpdateLiveTransform(light);
        } else if (lease.transformOverride || lease.motionOverride) {
            light->local.translate = lease.targetWorldTranslate;
            light->local.rotate = lease.targetWorldRotate;
            UpdateLiveTransform(light);
        }
    }

    void WorldLightingRuntime::ApplyMotion(ExistingLightLease& lease, double seconds) noexcept
    {
        if (!lease.used || !lease.motionOverride || lease.motionMode == ExistingLightMotionMode::Off) return;
        auto* light = ResolveLeaseLight(lease);
        if (!light) return;

        const float speed01 = static_cast<float>(std::clamp(lease.motionSpeedPermille, 0, 1000)) / 1000.0F;
        float frequency = 0.25F + speed01 * 5.75F;
        const bool slow = lease.motionMode == ExistingLightMotionMode::FlickerSlow ||
            lease.motionMode == ExistingLightMotionMode::PulseSlow;
        if (slow) frequency *= 0.35F;

        const float seed = static_cast<float>((lease.formId * 2654435761U) & 0xFFFFU) / 65535.0F * kTwoPi;
        const float phase = static_cast<float>(seconds) * frequency * kTwoPi + seed;
        float signal = std::sin(phase);
        const bool flicker = lease.motionMode == ExistingLightMotionMode::Flicker ||
            lease.motionMode == ExistingLightMotionMode::FlickerSlow;
        if (flicker) {
            signal = 0.55F * std::sin(phase) +
                0.30F * std::sin(phase * 2.17F + seed * 0.73F) +
                0.15F * std::sin(phase * 5.13F + 1.31F);
        }

        auto& data = light->GetLightRuntimeData();
        const float intensity = static_cast<float>(std::clamp(lease.motionIntensityPermille, 0, 1000)) / 1000.0F;
        const float intensityFactor = std::clamp(1.0F + signal * intensity, 0.05F, 2.0F);
        data.diffuse.red *= intensityFactor;
        data.diffuse.green *= intensityFactor;
        data.diffuse.blue *= intensityFactor;

        const float movement = static_cast<float>(std::clamp(lease.motionMovementPermille, 0, 1000)) / 1000.0F * 128.0F;
        if (movement > 0.001F) {
            RE::NiPoint3 offset{};
            if (flicker) {
                offset.x = std::sin(phase * 1.71F + seed) * movement * 0.45F;
                offset.y = std::sin(phase * 2.39F + 0.61F) * movement * 0.45F;
                offset.z = signal * movement;
            } else {
                offset.z = signal * movement;
                offset.x = std::sin(phase * 0.5F + seed) * movement * 0.20F;
            }
            const auto worldTarget = lease.targetWorldTranslate + offset;
            if (light->parent) {
                const auto inverseParent = light->parent->world.Invert();
                light->local.translate = inverseParent * worldTarget;
            } else {
                light->local.translate = worldTarget;
            }
            UpdateLiveTransform(light);
        }
    }

    void WorldLightingRuntime::RestoreLease(ExistingLightLease& lease, const char* reason) noexcept
    {
        if (!lease.used) return;
        if (auto* replacement = FindTypeReplacement(lease.formId)) {
            DestroyTypeReplacement(*replacement, reason ? reason : "LEASE_RELEASE", true);
        }
        auto* light = ResolveLeaseLight(lease);
        const auto key = reinterpret_cast<std::uintptr_t>(light);
        if (light && lease.baseline.captured && lease.baseline.representationKey == key) {
            const auto& baseline = lease.baseline;
            auto& data = light->GetLightRuntimeData();
            if (lease.enabledOverride) light->SetAppCulled(baseline.appCulled);
            if (lease.brightnessOverride || lease.colorOverride || lease.motionOverride) data.diffuse = baseline.diffuse;
            if (lease.radiusOverride) data.radius = baseline.radius;
            if ((lease.radiusOverride || lease.falloffOverride) && baseline.pointLight) {
                if (auto* point = netimmerse_cast<RE::NiPointLight*>(light)) {
                    auto& pointData = point->GetPointLightRuntimeData();
                    pointData.constAttenuation = baseline.constAttenuation;
                    pointData.linearAttenuation = baseline.linearAttenuation;
                    pointData.quadraticAttenuation = baseline.quadraticAttenuation;
                }
            }
            if (lease.transformOverride || lease.motionOverride) {
                light->local = baseline.local;
                UpdateLiveTransform(light);
            }
        }
        spdlog::info(
            "M1_EXISTING_LIGHT lease=RELEASED token={:08X} source={} host={:08X} reason={} exactRestore={} sharedLighMutation=0",
            lease.formId, lease.source == ExistingLightSource::LightPlacer ? "LIGHT_PLACER" :
                    (lease.source == ExistingLightSource::CinemaDuplicate ? "CINEMA_DUPLICATE" : "PLACED_LIGH"),
            lease.hostFormId, reason ? reason : "UNKNOWN",
            light && lease.baseline.captured && lease.baseline.representationKey == key ? 1 : 0);
        lease = {};
    }

    void WorldLightingRuntime::RestoreAllExistingLeases(const char* reason) noexcept
    {
        for (auto& lease : existingLeases_) {
            if (lease.used) RestoreLease(lease, reason);
        }
    }

    void WorldLightingRuntime::ToggleExistingEditor() noexcept
    {
        existingEditorEnabled_ = !existingEditorEnabled_;
        CancelGizmoDrag();
        if (existingEditorEnabled_) {
            ResetExistingMarkerCameraStability();
            UpdateExistingMarkerCameraStability();
            RefreshExistingCandidates(true);
            SyncWorldGizmoVisual();
            RefreshExistingProjection();
            Bump("EXISTING LIGHT EDITOR");
        } else {
            DestroyWorldGizmoVisual("EDITOR_OFF");
            DestroyExistingMarkers("EDITOR_OFF");
            existingCandidates_.fill(ExistingCandidate{});
            existingCandidateCount_ = 0;
            gizmoVisible_ = false;
            Bump("EXISTING LIGHT EDITOR OFF");
        }
        spdlog::info(
            "M1_EXISTING_LIGHT editor={} markerMode=DEBUGMOD_SCENE_CLONE markerVisual=VANILLA_MARKER_LIGHT_NIF markerScenegraph=SOURCE_ROOT_CHILD markerDepth=SCENE clickCapture=RAW_POINTER_CXX_PICKER pickerAuthority=INGAMEPATCHER_STYLE_WORLD_RAY influence=PROJECTED_2D_DISABLED gizmoPresentation=D3D11_EDITOR_PASS gizmoRenderer=DEBUGMOD_WORLD_MESH gizmoSourceGeometry=VANILLA_CK_NIF gizmoGeometrySpace=LOCAL_WORLD_SHADER gizmoCameraMatrix=NI_CAMERA_WORLDTOCAM_GPU gizmoCpuProjectVertices=0 gizmoDepth=SCENE_LESS_EQUAL gizmoMoveModel=translategizmo.nif gizmoRotateModel=rotategizmo.nif projectedGizmoVisual=DISABLED leasesPreserved=1",
            existingEditorEnabled_ ? "ON" : "OFF");
    }

    void WorldLightingRuntime::SelectExistingLight(std::uint32_t formId) noexcept
    {
        if (formId != selectedExistingFormId_) {
            postDragReacquireArmed_ = false;
            postDragReacquireFormId_ = 0;
        }
        auto* ref = ResolveExistingHost(formId);
        auto* light = ResolveExistingLight(formId);
        if (!ref || !light) {
            Bump("LIGHT SELECTION STALE");
            return;
        }
        selectedExistingFormId_ = formId;
        const auto* candidate = FindExistingCandidate(formId);
        const bool rotatable = candidate ? candidate->rotatable : IsRotatableLight(ResolveExistingBase(formId));
        if (gizmoMode_ == ExistingLightGizmoMode::Rotate && !rotatable) {
            gizmoMode_ = ExistingLightGizmoMode::Move;
        }
        CancelGizmoDrag();
        SyncWorldGizmoVisual();
        RefreshExistingProjection();
        Bump("EXISTING LIGHT SELECTED");
        const char* sourceLabel = !candidate ? "PLACED_LIGH" :
            (candidate->source == ExistingLightSource::LightPlacer ? "LIGHT_PLACER" :
                (candidate->source == ExistingLightSource::CinemaDuplicate ? "CINEMA_DUPLICATE" : "PLACED_LIGH"));
        spdlog::info(
            "M1_EXISTING_LIGHT selected={:08X} source={} host={:08X} rotatable={} live=1 baseFormMutation=0",
            formId, sourceLabel,
            candidate ? candidate->hostFormId : ref->GetFormID(),
            rotatable ? 1 : 0);
    }

    void WorldLightingRuntime::ToggleSelectedExistingLight() noexcept
    {
        if (selectedExistingFormId_ == 0) return;
        auto* lease = EnsureLease(selectedExistingFormId_);
        if (!lease) return;
        if (!lease->enabledOverride) {
            lease->enabled = !lease->baseline.appCulled;
            lease->enabledOverride = true;
        }
        lease->enabled = !lease->enabled;
        ApplyLease(*lease);
        Bump(lease->enabled ? "EXISTING LIGHT ENABLED" : "EXISTING LIGHT DISABLED");
        spdlog::info(
            "M1_EXISTING_LIGHT enabled={} ref={:08X} method=LIVE_NILIGHT_CULL refDisable=0 baseFormMutation=0",
            lease->enabled ? 1 : 0, lease->formId);
    }

    void WorldLightingRuntime::SetExistingLightParameter(ExistingLightParameter parameter, std::int32_t permille) noexcept
    {
        if (selectedExistingFormId_ == 0) return;
        auto* lease = EnsureLease(selectedExistingFormId_);
        if (!lease) return;
        permille = std::clamp(permille, 0, kPermilleMax);
        switch (parameter) {
        case ExistingLightParameter::Brightness:
            lease->brightnessPermille = permille;
            lease->brightnessOverride = true;
            break;
        case ExistingLightParameter::Falloff:
            lease->falloffPermille = permille;
            lease->falloffOverride = true;
            break;
        case ExistingLightParameter::Radius:
            lease->radiusPermille = permille;
            lease->radiusOverride = true;
            break;
        case ExistingLightParameter::Hue:
            lease->huePermille = permille;
            HsvToRgb(lease->huePermille, lease->saturationPermille,
                lease->colorRed, lease->colorGreen, lease->colorBlue);
            lease->colorOverride = true;
            break;
        case ExistingLightParameter::Saturation:
            lease->saturationPermille = permille;
            HsvToRgb(lease->huePermille, lease->saturationPermille,
                lease->colorRed, lease->colorGreen, lease->colorBlue);
            lease->colorOverride = true;
            break;
        case ExistingLightParameter::MotionSpeed:
            lease->motionSpeedPermille = permille;
            lease->motionOverride = true;
            break;
        case ExistingLightParameter::MotionIntensity:
            lease->motionIntensityPermille = permille;
            lease->motionOverride = true;
            break;
        case ExistingLightParameter::MotionMovement:
            lease->motionMovementPermille = permille;
            lease->motionOverride = true;
            break;
        case ExistingLightParameter::Red:
            lease->colorRed = static_cast<std::uint8_t>(std::clamp(std::lround(static_cast<float>(permille) * 255.0F / 1000.0F), 0L, 255L));
            RgbToHsv(lease->colorRed, lease->colorGreen, lease->colorBlue, lease->huePermille, lease->saturationPermille);
            lease->colorOverride = true;
            break;
        case ExistingLightParameter::Green:
            lease->colorGreen = static_cast<std::uint8_t>(std::clamp(std::lround(static_cast<float>(permille) * 255.0F / 1000.0F), 0L, 255L));
            RgbToHsv(lease->colorRed, lease->colorGreen, lease->colorBlue, lease->huePermille, lease->saturationPermille);
            lease->colorOverride = true;
            break;
        case ExistingLightParameter::Blue:
            lease->colorBlue = static_cast<std::uint8_t>(std::clamp(std::lround(static_cast<float>(permille) * 255.0F / 1000.0F), 0L, 255L));
            RgbToHsv(lease->colorRed, lease->colorGreen, lease->colorBlue, lease->huePermille, lease->saturationPermille);
            lease->colorOverride = true;
            break;
        }
        ApplyLease(*lease);
        RefreshExistingProjection();
        Bump("EXISTING LIGHT LIVE");
    }

    void WorldLightingRuntime::SetSelectedExistingLightMotionMode(ExistingLightMotionMode mode) noexcept
    {
        if (!sessionActive_ || selectedExistingFormId_ == 0) {
            Bump("SELECT LIGHT MOTION TARGET");
            return;
        }
        if (static_cast<std::uint32_t>(mode) > static_cast<std::uint32_t>(ExistingLightMotionMode::PulseSlow)) {
            Bump("LIGHT MOTION INVALID");
            return;
        }
        auto* lease = EnsureLease(selectedExistingFormId_);
        if (!lease) return;
        lease->motionMode = mode;
        lease->motionOverride = true;
        ApplyLease(*lease);
        if (mode == ExistingLightMotionMode::Off) {
            Bump("LIGHT MOTION OFF");
        } else {
            Bump("LIGHT MOTION LIVE");
        }
        spdlog::info(
            "M1_LIGHT_MOTION mode={} token={:08X} speed={} intensity={} movement={} authority=CINEMA_SESSION_OVERRIDE baseFormMutation=0",
            static_cast<std::uint32_t>(mode), lease->formId,
            lease->motionSpeedPermille, lease->motionIntensityPermille, lease->motionMovementPermille);
    }

    void WorldLightingRuntime::SetSelectedExistingLightType(ExistingLightType type) noexcept
    {
        if (!sessionActive_ || !existingEditorEnabled_ || selectedExistingFormId_ == 0) {
            Bump("SELECT LIGHT TYPE TARGET");
            return;
        }
        if (static_cast<std::uint32_t>(type) > static_cast<std::uint32_t>(ExistingLightType::HemiShadow)) {
            Bump("LIGHT TYPE INVALID");
            return;
        }

        const auto token = selectedExistingFormId_;
        const auto* candidate = FindExistingCandidate(token);
        auto* host = ResolveExistingHost(token);
        auto* sourceBase = ResolveExistingBase(token);
        auto* activeLight = ResolveExistingLight(token);
        if (!candidate || !host || !activeLight) {
            Bump("LIGHT TYPE SOURCE NOT LIVE");
            spdlog::warn("M1_EXISTING_LIGHT typeSwitch=FAILED token={:08X} reason=SOURCE_NOT_LIVE", token);
            return;
        }

        auto* lease = EnsureLease(token);
        if (!lease || !lease->baseline.captured) {
            Bump("LIGHT TYPE LEASE FAILED");
            spdlog::warn("M1_EXISTING_LIGHT typeSwitch=FAILED token={:08X} reason=LEASE", token);
            return;
        }

        auto* previousReplacement = FindTypeReplacement(token);
        const auto currentType = previousReplacement ?
            previousReplacement->type :
            DetectExistingLightType(token, sourceBase, activeLight, candidate->source);
        const auto originalType = previousReplacement ?
            previousReplacement->originalType :
            currentType;

        if (type == currentType) {
            Bump("LIGHT TYPE UNCHANGED");
            return;
        }

        // Selecting the original type retires the Cinema replacement and hands the
        // same logical editor object back to Skyrim's original live NiLight.
        if (previousReplacement && type == originalType) {
            DestroyTypeReplacement(*previousReplacement, "TYPE_RESTORE_ORIGINAL", true);
            ApplyLease(*lease);
            RefreshExistingCandidates(true);
            SyncExistingMarkers();
            SyncWorldGizmoVisual();
            RefreshExistingProjection();
            Bump("LIGHT TYPE ORIGINAL");
            spdlog::info(
                "M1_EXISTING_LIGHT typeSwitch=RESTORED_ORIGINAL token={:08X} type={} sharedLighMutation=0 espWrite=0 saveWrite=0",
                token, static_cast<std::uint32_t>(type));
            return;
        }

        ExistingTypeReplacement* slot = previousReplacement;
        if (!slot) {
            for (auto& replacement : typeReplacements_) {
                if (!replacement.used) {
                    slot = std::addressof(replacement);
                    break;
                }
            }
        }
        if (!slot) {
            Bump("LIGHT TYPE LIMIT");
            spdlog::warn(
                "M1_EXISTING_LIGHT typeSwitch=FAILED token={:08X} reason=CAPACITY capacity={}",
                token, typeReplacements_.size());
            return;
        }

        auto* originalLight = previousReplacement ? previousReplacement->originalLight.get() : activeLight;
        const bool originalAppCulled = previousReplacement ?
            previousReplacement->originalAppCulled : activeLight->GetAppCulled();

        const auto activeWorld = activeLight->world;
        const auto activeRuntime = activeLight->GetLightRuntimeData();
        const bool activeAppCulled = activeLight->GetAppCulled();
        bool activePoint = false;
        float activeConstAttenuation = 0.0F;
        float activeLinearAttenuation = 0.0F;
        float activeQuadraticAttenuation = 0.0F;
        if (auto* point = netimmerse_cast<RE::NiPointLight*>(activeLight)) {
            const auto& pointData = point->GetPointLightRuntimeData();
            activePoint = true;
            activeConstAttenuation = pointData.constAttenuation;
            activeLinearAttenuation = pointData.linearAttenuation;
            activeQuadraticAttenuation = pointData.quadraticAttenuation;
        }

        // R45L6: do not manufacture a temporary TESObjectLIGH and call Clone3D.
        // Clone the proven live NiPointLight and let ShadowSceneNode::AddLight
        // construct the renderer representation, matching Light Placer's model.
        RE::NiPointer<RE::NiAVObject> generatedHolder{ activeLight->Clone() };
        auto* generatedPoint = generatedHolder ?
            netimmerse_cast<RE::NiPointLight*>(generatedHolder.get()) : nullptr;
        if (!generatedPoint) {
            Bump("LIGHT TYPE POINT CLONE FAILED");
            spdlog::warn(
                "M1_EXISTING_LIGHT typeSwitch=FAILED token={:08X} reason=NI_POINT_CLONE",
                token);
            return;
        }

        RE::NiPointer<RE::NiLight> replacementLight{ generatedPoint };
        if (generatedPoint->parent) generatedPoint->parent->DetachChild(generatedPoint);

        auto* scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
        if (!scene || !std::isfinite(scene->world.scale) || std::abs(scene->world.scale) < 0.0001F) {
            Bump("LIGHT TYPE SCENE FAILED");
            return;
        }

        scene->AttachChild(generatedPoint, true);
        const auto inverseScene = scene->world.Invert();
        generatedPoint->local.translate = inverseScene * activeWorld.translate;
        generatedPoint->local.rotate = scene->world.rotate.Transpose() * activeWorld.rotate;
        generatedPoint->local.scale = activeWorld.scale / scene->world.scale;
        auto& replacementRuntime = generatedPoint->GetLightRuntimeData();
        replacementRuntime.diffuse = activeRuntime.diffuse;
        replacementRuntime.radius = activeRuntime.radius;
        replacementRuntime.fade = activeRuntime.fade;
        generatedPoint->SetAppCulled(activeAppCulled);
        UpdateLiveTransform(generatedPoint);

        if (activePoint) {
            auto& pointData = generatedPoint->GetPointLightRuntimeData();
            pointData.constAttenuation = activeConstAttenuation;
            pointData.linearAttenuation = activeLinearAttenuation;
            pointData.quadraticAttenuation = activeQuadraticAttenuation;
        } else {
            SetPointLightAttenuation(generatedPoint, std::max(std::abs(replacementRuntime.radius.x), 16.0F));
        }

        const bool wantsShadow =
            type == ExistingLightType::OmniShadow ||
            type == ExistingLightType::SpotShadow ||
            type == ExistingLightType::HemiShadow;

        float sourceFovDegrees = sourceBase ? sourceBase->data.fov : 90.0F;
        if (!std::isfinite(sourceFovDegrees) || sourceFovDegrees <= 1.0F || sourceFovDegrees > 179.0F) {
            sourceFovDegrees = 90.0F;
        }
        float rendererFov = 1.0F;
        switch (type) {
        case ExistingLightType::OmniShadow:
            rendererFov = RE::NI_TWO_PI;
            replacementRuntime.radius.z = 1.414F;
            break;
        case ExistingLightType::HemiShadow:
            rendererFov = RE::NI_PI;
            replacementRuntime.radius.z = 1.414F;
            break;
        case ExistingLightType::Spot:
        case ExistingLightType::SpotShadow:
            rendererFov = RE::deg_to_rad(sourceFovDegrees);
            replacementRuntime.radius.z = 1.414F;
            break;
        case ExistingLightType::Omni:
        default:
            rendererFov = 1.0F;
            break;
        }

        float rendererFalloff = sourceBase ? sourceBase->data.fallofExponent : 1.0F;
        if (!std::isfinite(rendererFalloff) || rendererFalloff <= 0.0F) rendererFalloff = 1.0F;
        float rendererNear = sourceBase ? sourceBase->data.nearDistance : 5.0F;
        if (!std::isfinite(rendererNear) || rendererNear < 0.0F) rendererNear = 5.0F;

        auto* sourceRenderer = FindRendererLight(activeLight);
        RE::ShadowSceneNode::LIGHT_CREATE_PARAMS params{};
        params.unk00 = 1;
        params.unk01 = wantsShadow ? 1 : 0;
        params.portalStrict = sourceRenderer ? sourceRenderer->portalStrict :
            (sourceBase && sourceBase->data.flags.any(RE::TES_LIGHT_FLAGS::kPortalStrict));
        params.affectLand = sourceRenderer ? sourceRenderer->affectLand : true;
        params.unk04 = 1;
        params.neverFades = sourceRenderer ? sourceRenderer->neverFades : true;
        params.fov = rendererFov;
        params.falloff = rendererFalloff;
        params.nearDistance = rendererNear;
        params.depthBias = 0.0F;
        params.unk18 = 0;
        params.objectNode = nullptr;
        params.lensFlareData = nullptr;

        auto* registered = AddSceneLight(scene, generatedPoint, params);
        if (!registered) {
            if (generatedPoint->parent) generatedPoint->parent->DetachChild(generatedPoint);
            Bump("LIGHT TYPE REGISTER FAILED");
            spdlog::warn(
                "M1_EXISTING_LIGHT typeSwitch=FAILED token={:08X} reason=RENDERER_REGISTER targetType={}",
                token, static_cast<std::uint32_t>(type));
            return;
        }

        const bool rendererIsShadow = skyrim_cast<RE::BSShadowLight*>(registered) != nullptr;

        if (previousReplacement) {
            DestroyTypeReplacement(*previousReplacement, "TYPE_SWITCH", false);
        } else if (originalLight) {
            originalLight->SetAppCulled(true);
        }

        slot->used = true;
        slot->token = token;
        slot->type = type;
        slot->originalType = originalType;
        slot->source = candidate->source;
        slot->hostFormId = candidate->hostFormId;
        slot->baseLightFormId = candidate->baseLightFormId;
        slot->runtimeLightName = candidate->runtimeLightName;
        slot->originalLight.reset(originalLight);
        slot->originalAppCulled = originalAppCulled;
        slot->light = replacementLight;
        slot->registeredScene = scene;
        slot->registeredLight = registered;
        generatedHolder = nullptr;
        ApplyLease(*lease);
        RefreshExistingCandidates(true);
        SyncExistingMarkers();
        if (gizmoMode_ == ExistingLightGizmoMode::Rotate && !IsRotatableType(type)) {
            gizmoMode_ = ExistingLightGizmoMode::Move;
        }
        DestroyWorldGizmoVisual("TYPE_SWITCH");
        SyncWorldGizmoVisual();
        RefreshExistingProjection();
        Bump("LIGHT TYPE CHANGED");
        spdlog::info(
            "M1_EXISTING_LIGHT typeSwitch=APPLIED token={:08X} from={} to={} lightFactory=NI_POINT_CLONE addLightParams=LIGHT_PLACER_MODEL shadowFlag={} rendererShadow={} fovRad={:.4f} originalRetired=1 originalDestroyed=0 sharedLighMutation=0 tempForm=0 sessionOwned=1 espWrite=0 saveWrite=0",
            token, static_cast<std::uint32_t>(currentType), static_cast<std::uint32_t>(type),
            wantsShadow ? 1 : 0, rendererIsShadow ? 1 : 0, rendererFov);
        if (wantsShadow && !rendererIsShadow) {
            spdlog::warn(
                "M1_EXISTING_LIGHT typeSwitch=SHADOW_VERIFY_FAILED token={:08X} targetType={} renderer=NON_SHADOW",
                token, static_cast<std::uint32_t>(type));
        }
    }

    void WorldLightingRuntime::SetExistingGizmoMode(ExistingLightGizmoMode mode) noexcept
    {
        if (selectedExistingFormId_ == 0) return;
        if (mode == ExistingLightGizmoMode::Rotate) {
            const auto* candidate = FindExistingCandidate(selectedExistingFormId_);
            const bool rotatable = candidate ? candidate->rotatable :
                IsRotatableLight(ResolveExistingBase(selectedExistingFormId_));
            if (!rotatable) {
                Bump("ROTATE N/A: OMNI/POINT");
                return;
            }
        }
        gizmoMode_ = mode;
        CancelGizmoDrag();
        DestroyWorldGizmoVisual("MODE_SWITCH");
        SyncWorldGizmoVisual();
        RefreshExistingProjection();
        Bump(mode == ExistingLightGizmoMode::Move ? "GIZMO MOVE / WORLD" : "GIZMO ROTATE / WORLD");
    }

    void WorldLightingRuntime::ResetSelectedExistingLight() noexcept
    {
        if (selectedExistingFormId_ == 0) return;
        if (auto* lease = FindLease(selectedExistingFormId_)) {
            RestoreLease(*lease, "USER_RESET");
            RefreshExistingCandidates(true);
            SyncExistingMarkers();
            SyncWorldGizmoVisual();
            RefreshExistingProjection();
            Bump("EXISTING LIGHT RESET");
        }
    }

    void WorldLightingRuntime::DuplicateSelectedExistingLight() noexcept
    {
        if (!sessionActive_ || !existingEditorEnabled_ || selectedExistingFormId_ == 0) {
            Bump("SELECT LIGHT TO DUPLICATE");
            return;
        }

        const auto sourceToken = selectedExistingFormId_;
        const auto* sourceCandidate = FindExistingCandidate(sourceToken);
        auto* sourceHost = ResolveExistingHost(sourceToken);
        auto* sourceBase = ResolveExistingBase(sourceToken);
        auto* sourceLight = ResolveExistingLight(sourceToken);
        if (!sourceCandidate || !sourceHost || !sourceLight) {
            Bump("DUPLICATE SOURCE NOT LIVE");
            spdlog::warn(
                "M1_EXISTING_LIGHT duplicate=FAILED source={:08X} reason=SOURCE_NOT_LIVE",
                sourceToken);
            return;
        }

        // If the source is already edited, duplicate exactly what the user sees now.
        if (auto* sourceLease = FindLease(sourceToken)) ApplyLease(*sourceLease);
        const auto sourceType = DetectExistingLightType(
            sourceToken, sourceBase, sourceLight, sourceCandidate->source);

        CinemaDuplicateLight* slot = nullptr;
        for (auto& duplicate : cinemaDuplicateLights_) {
            if (!duplicate.used) {
                slot = std::addressof(duplicate);
                break;
            }
        }
        if (!slot) {
            Bump("DUPLICATE LIGHT LIMIT");
            spdlog::warn(
                "M1_EXISTING_LIGHT duplicate=FAILED source={:08X} reason=CAPACITY capacity={}",
                sourceToken, cinemaDuplicateLights_.size());
            return;
        }

        const auto token = AllocateCinemaDuplicateToken();
        if (!token) {
            Bump("DUPLICATE TOKEN FAILED");
            spdlog::warn(
                "M1_EXISTING_LIGHT duplicate=FAILED source={:08X} reason=TOKEN_EXHAUSTED",
                sourceToken);
            return;
        }

        RE::NiPointer<RE::NiAVObject> cloneObject{ sourceLight->Clone() };
        auto* cloneLight = cloneObject ? netimmerse_cast<RE::NiLight*>(cloneObject.get()) : nullptr;
        auto* scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
        if (!cloneLight || !scene || !std::isfinite(scene->world.scale) || std::abs(scene->world.scale) < 0.0001F) {
            Bump("DUPLICATE CLONE FAILED");
            spdlog::warn(
                "M1_EXISTING_LIGHT duplicate=FAILED source={:08X} reason=CLONE_OR_SCENE clone={} scene={} sceneScale={:.6f}",
                sourceToken, cloneLight ? 1 : 0, scene ? 1 : 0, scene ? scene->world.scale : 0.0F);
            return;
        }

        // Keep Cinema-owned clones outside the source reference hierarchy. This
        // prevents an LP_Light clone from being rediscovered as a second native
        // Light Placer candidate and prevents FindFirstPlacedLight from ever
        // confusing the duplicate with the original placed LIGH instance.
        //
        // A duplicate must also be visually obvious as a second editor object.
        // Spawning at the exact source pivot makes both vanilla light markers
        // overlap 1:1, which looks like "nothing duplicated". Preserve every
        // live light property/rotation/scale, but offset the new light 96 units
        // toward camera-right so its marker is immediately distinct.
        const auto sourceWorld = sourceLight->world;
        auto duplicateWorldPosition = sourceWorld.translate;
        RE::NiPoint3 cameraRight{ 1.0F, 0.0F, 0.0F };
        if (auto* camera = RE::Main::WorldRootCamera()) {
            cameraRight = Normalized(
                camera->world.rotate * RE::NiPoint3{ 1.0F, 0.0F, 0.0F },
                cameraRight);
        }
        duplicateWorldPosition += cameraRight * kDuplicateVisibleSpawnOffset;

        scene->AttachChild(cloneLight, true);
        const auto inverseScene = scene->world.Invert();
        cloneLight->local.translate = inverseScene * duplicateWorldPosition;
        cloneLight->local.rotate = scene->world.rotate.Transpose() * sourceWorld.rotate;
        cloneLight->local.scale = sourceWorld.scale / scene->world.scale;
        UpdateLiveTransform(cloneLight);

        auto* sourceRenderer = FindRendererLight(sourceLight);
        const bool sourceWantsShadow =
            sourceType == ExistingLightType::OmniShadow ||
            sourceType == ExistingLightType::SpotShadow ||
            sourceType == ExistingLightType::HemiShadow;
        float sourceFovDegrees = sourceBase ? sourceBase->data.fov : 90.0F;
        if (!std::isfinite(sourceFovDegrees) || sourceFovDegrees <= 1.0F || sourceFovDegrees > 179.0F) {
            sourceFovDegrees = 90.0F;
        }
        float rendererFov = 1.0F;
        switch (sourceType) {
        case ExistingLightType::OmniShadow:
            rendererFov = RE::NI_TWO_PI;
            break;
        case ExistingLightType::HemiShadow:
            rendererFov = RE::NI_PI;
            break;
        case ExistingLightType::Spot:
        case ExistingLightType::SpotShadow:
            rendererFov = RE::deg_to_rad(sourceFovDegrees);
            break;
        case ExistingLightType::Omni:
        default:
            rendererFov = 1.0F;
            break;
        }
        RE::ShadowSceneNode::LIGHT_CREATE_PARAMS params{};
        params.unk00 = 1;
        params.unk01 = sourceWantsShadow ? 1 : 0;
        params.portalStrict = sourceRenderer ? sourceRenderer->portalStrict :
            (sourceBase && sourceBase->data.flags.any(RE::TES_LIGHT_FLAGS::kPortalStrict));
        params.affectLand = sourceRenderer ? sourceRenderer->affectLand : true;
        params.unk04 = 1;
        params.neverFades = sourceRenderer ? sourceRenderer->neverFades : true;
        params.fov = rendererFov;
        params.falloff = sourceBase && std::isfinite(sourceBase->data.fallofExponent) &&
            sourceBase->data.fallofExponent > 0.0F ? sourceBase->data.fallofExponent : 1.0F;
        params.nearDistance = sourceBase && std::isfinite(sourceBase->data.nearDistance) &&
            sourceBase->data.nearDistance >= 0.0F ? sourceBase->data.nearDistance : 5.0F;
        params.depthBias = 0.0F;
        params.unk18 = 0;
        params.objectNode = nullptr;
        params.lensFlareData = nullptr;

        auto* registered = AddSceneLight(scene, cloneLight, params);
        if (!registered) {
            if (cloneLight->parent) cloneLight->parent->DetachChild(cloneLight);
            Bump("DUPLICATE REGISTER FAILED");
            spdlog::warn(
                "M1_EXISTING_LIGHT duplicate=FAILED source={:08X} reason=RENDERER_REGISTER",
                sourceToken);
            return;
        }

        *slot = {};
        slot->used = true;
        slot->token = token;
        slot->sourceHostFormId = sourceCandidate->hostFormId;
        slot->baseLightFormId = sourceCandidate->baseLightFormId;
        slot->type = sourceType;
        slot->rotatable = IsRotatableType(sourceType);
        slot->light.reset(cloneLight);
        slot->registeredScene = scene;
        slot->registeredLight = registered;
        cloneObject = nullptr;

        RefreshExistingCandidates(true);
        SelectExistingLight(token);
        if (const auto* sourceLease = FindLease(sourceToken);
            sourceLease && sourceLease->motionOverride) {
            if (auto* cloneLease = EnsureLease(token)) {
                cloneLease->motionOverride = true;
                cloneLease->motionMode = sourceLease->motionMode;
                cloneLease->motionSpeedPermille = sourceLease->motionSpeedPermille;
                cloneLease->motionIntensityPermille = sourceLease->motionIntensityPermille;
                cloneLease->motionMovementPermille = sourceLease->motionMovementPermille;
                spdlog::info(
                    "M1_LIGHT_MOTION duplicateInherit=1 source={:08X} token={:08X} mode={} speed={} intensity={} movement={}",
                    sourceToken, token, static_cast<std::uint32_t>(cloneLease->motionMode),
                    cloneLease->motionSpeedPermille, cloneLease->motionIntensityPermille,
                    cloneLease->motionMovementPermille);
            }
        }
        Bump("LIGHT DUPLICATED");
        spdlog::info(
            "M1_EXISTING_LIGHT duplicate=CREATED token={:08X} source={:08X} host={:08X} base={:08X} typeClone=NI_DYNAMIC liveStateCopied=1 spawnOffset={:.1f} offsetAuthority=CAMERA_RIGHT autoSelected=1 owner=CINEMA sessionOwned=1 persistentWrite=0 espWrite=0 saveWrite=0",
            token, sourceToken, slot->sourceHostFormId, slot->baseLightFormId, kDuplicateVisibleSpawnOffset);
    }

    void WorldLightingRuntime::ResetExistingMarkerCameraStability() noexcept
    {
        existingProjectionStable_ = true;
    }

    void WorldLightingRuntime::UpdateExistingMarkerCameraStability() noexcept
    {
        // R48D: viewport navigation must not hide Existing-Light editor affordances.
        // Projection itself is refreshed every Tick(), so this legacy state is
        // retained only as an always-open compatibility gate for the UI snapshot.
        if (!existingProjectionStable_) {
            existingProjectionStable_ = true;
            ++revision_;
        }
    }

    void WorldLightingRuntime::RefreshExistingCandidates(bool force) noexcept
    {
        if (!existingEditorEnabled_ || !sessionActive_) {
            existingCandidates_.fill(ExistingCandidate{});
            existingCandidateCount_ = 0;
            return;
        }
        if (!force && tickCounter_ - candidateRefreshTick_ < kCandidateRefreshInterval) return;
        candidateRefreshTick_ = tickCounter_;

        auto* tes = RE::TES::GetSingleton();
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!tes || !player) {
            return;  // preserve stable slots through transient world/camera service gaps
        }

        // R48N7R19: DebugMod-compatible attached-cell discovery plus native
        // Light Placer runtime lights. Do not use TES::ForEachReferenceInRange:
        // CommonLib filters references by full XYZ distance, while editor/debug
        // marker discovery is cell-based with an XY range.
        std::array<ExistingCandidate, 256> found{};
        std::size_t foundCount = 0;
        std::uint32_t scannedRefs = 0;
        std::uint32_t placedCount = 0;
        std::uint32_t lightPlacerCount = 0;
        std::uint32_t lightPlacerMissingBase = 0;
        std::uint32_t cinemaDuplicateCount = 0;
        const auto origin = player->GetPosition();
        const float rangeSq = kExistingSearchRadius * kExistingSearchRadius;

        const auto pushCandidate = [&](ExistingLightSource source, std::uint32_t token,
                                       RE::TESObjectREFR* host, RE::TESObjectLIGH* base,
                                       RE::NiLight* light, const RE::BSFixedString& runtimeName) {
            if (!host || !light || !token || foundCount >= found.size()) return;
            auto& candidate = found[foundCount++];
            candidate.formId = token;
            candidate.source = source;
            candidate.hostFormId = host->GetFormID();
            candidate.baseLightFormId = base ? base->GetFormID() : 0U;
            candidate.runtimeLightName = runtimeName;
            auto* effectiveLight = light;
            if (const auto* replacement = FindTypeReplacement(token)) {
                effectiveLight = replacement->light.get();
                candidate.rotatable = IsRotatableType(replacement->type);
            } else if (source == ExistingLightSource::LightPlacer) {
                const auto encodedFlags = std::bit_cast<std::uint32_t>(light->GetLightRuntimeData().ambient.red);
                const bool castsShadows = (encodedFlags & (1u << 1)) != 0;
                candidate.rotatable = castsShadows && IsRotatableLight(base);
            } else if (source == ExistingLightSource::CinemaDuplicate) {
                if (const auto* duplicate = FindCinemaDuplicate(token)) candidate.rotatable = duplicate->rotatable;
                else candidate.rotatable = IsRotatableLight(base);
            } else {
                candidate.rotatable = IsRotatableLight(base);
            }
            candidate.projectable = false;
            if (effectiveLight) {
                candidate.markerColor = MarkerColorFromDiffuse(effectiveLight->GetLightRuntimeData().diffuse);
                candidate.distanceSq = effectiveLight->world.translate.GetSquaredDistance(origin);
            } else {
                candidate.markerColor = 0xD6DCE6;
                candidate.distanceSq = light->world.translate.GetSquaredDistance(origin);
            }
        };

        const auto visitReference = [&](RE::TESObjectREFR* ref) {
            if (!ref || foundCount >= found.size()) return;
            ++scannedRefs;
            const float dx = origin.x - ref->GetPositionX();
            const float dy = origin.y - ref->GetPositionY();
            if (dx * dx + dy * dy > rangeSq) return;

            auto* root = ref->Get3D();
            if (!root) return;

            if (auto* base = ResolveLightBase(ref)) {
                if (auto* placed = FindFirstPlacedLight(root)) {
                    pushCandidate(ExistingLightSource::PlacedLigh, ref->GetFormID(),
                        ref, base, placed, RE::BSFixedString{});
                    ++placedCount;
                }
            }

            const auto collectLightPlacer = [&](auto&& self, RE::NiAVObject* object) -> void {
                if (!object || foundCount >= found.size()) return;
                if (auto* point = netimmerse_cast<RE::NiPointLight*>(object);
                    point && IsLightPlacerRuntimeLight(point)) {
                    const auto baseFormId = std::bit_cast<std::uint32_t>(
                        point->GetLightRuntimeData().ambient.blue);
                    auto* base = RE::TESForm::LookupByID<RE::TESObjectLIGH>(baseFormId);
                    if (!base) ++lightPlacerMissingBase;
                    const auto token = MakeLightPlacerSelectionToken(ref->GetFormID(), point->name);
                    pushCandidate(ExistingLightSource::LightPlacer, token,
                        ref, base, point, point->name);
                    ++lightPlacerCount;
                }
                auto* node = object->AsNode();
                if (!node) return;
                for (auto& child : node->GetChildren()) {
                    if (child) self(self, child.get());
                }
            };
            collectLightPlacer(collectLightPlacer, root);
        };

        const auto visitCell = [&](RE::TESObjectCELL* cell) {
            if (!cell) return;
            cell->ForEachReference([&](RE::TESObjectREFR* ref) {
                visitReference(ref);
                return RE::BSContainer::ForEachResult::kContinue;
            });
        };

        if (tes->interiorCell) {
            visitCell(tes->interiorCell);
        } else if (const auto gridLength = tes->gridCells ? tes->gridCells->length : 0; gridLength > 0) {
            const float yPlus = origin.y + kExistingSearchRadius;
            const float yMinus = origin.y - kExistingSearchRadius;
            const float xPlus = origin.x + kExistingSearchRadius;
            const float xMinus = origin.x - kExistingSearchRadius;
            for (std::uint32_t x = 0; x < gridLength; ++x) {
                for (std::uint32_t y = 0; y < gridLength; ++y) {
                    auto* cell = tes->gridCells->GetCell(x, y);
                    if (!cell || !cell->IsAttached()) continue;
                    const auto* cellCoords = cell->GetCoordinates();
                    if (!cellCoords) continue;
                    const RE::NiPoint2 worldPos{ cellCoords->worldX, cellCoords->worldY };
                    if (worldPos.x < xPlus && (worldPos.x + 4096.0F) > xMinus &&
                        worldPos.y < yPlus && (worldPos.y + 4096.0F) > yMinus) {
                        visitCell(cell);
                    }
                }
            }
        }
        if (auto* worldSpace = tes->worldSpace) {
            if (auto* skyCell = worldSpace->GetSkyCell()) visitCell(skyCell);
        }

        // Cinema duplicates are session-owned live NiLight clones. They are not TES
        // references and must therefore be injected explicitly into the same editor
        // candidate stream used by placed LIGH / Light Placer lights.
        for (const auto& duplicate : cinemaDuplicateLights_) {
            if (!duplicate.used || !duplicate.light) continue;
            auto* host = duplicate.sourceHostFormId ?
                RE::TESForm::LookupByID<RE::TESObjectREFR>(duplicate.sourceHostFormId) : nullptr;
            auto* base = duplicate.baseLightFormId ?
                RE::TESForm::LookupByID<RE::TESObjectLIGH>(duplicate.baseLightFormId) : nullptr;
            if (!host) continue;
            pushCandidate(ExistingLightSource::CinemaDuplicate, duplicate.token,
                host, base, duplicate.light.get(), RE::BSFixedString{});
            ++cinemaDuplicateCount;
        }

        if (force || (tickCounter_ % 120U) == 1U) {
            spdlog::info(
                "M1_EXISTING_LIGHT discovery=ATTACHED_CELLS_XY_R19 scannedRefs={} placed={} lightPlacer={} lightPlacerMissingBase={} cinemaDuplicate={} found={} capacity={} radius={:.0f}",
                scannedRefs, placedCount, lightPlacerCount, lightPlacerMissingBase, cinemaDuplicateCount,
                foundCount, found.size(), kExistingSearchRadius);
        }

        std::sort(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(foundCount), [](const ExistingCandidate& lhs, const ExistingCandidate& rhs) {
            const bool lhsDuplicate = lhs.source == ExistingLightSource::CinemaDuplicate;
            const bool rhsDuplicate = rhs.source == ExistingLightSource::CinemaDuplicate;
            if (lhsDuplicate != rhsDuplicate) return lhsDuplicate;
            if (lhsDuplicate && rhsDuplicate) return lhs.formId < rhs.formId;
            return lhs.distanceSq < rhs.distanceSq;
        });

        std::array<ExistingCandidate, WorldLightingUiSnapshot::kMaxExistingMarkers> next{};
        std::array<bool, 256> consumed{};
        bool topologyChanged = false;

        const auto copyPresentation = [&](ExistingCandidate& dst, const ExistingCandidate& src) {
            dst.screenX = src.screenX;
            dst.screenY = src.screenY;
            dst.screenPickRadius = src.screenPickRadius;
            dst.projectable = src.projectable;
        };
        const auto previousCandidate = [&](const ExistingCandidate& candidate) -> const ExistingCandidate* {
            for (const auto& previous : existingCandidates_) {
                if (previous.formId == candidate.formId && previous.source == candidate.source &&
                    previous.hostFormId == candidate.hostFormId &&
                    previous.runtimeLightName == candidate.runtimeLightName) {
                    return std::addressof(previous);
                }
            }
            return nullptr;
        };

        // R45L2: Cinema-owned duplicates are explicit editor objects, not ambient
        // discovery results. Reserve editor slots for every live duplicate first so
        // a full 24-marker native scene can never hide a freshly duplicated light.
        std::size_t nextReservedSlot = 0;
        for (std::size_t j = 0; j < foundCount && nextReservedSlot < next.size(); ++j) {
            if (found[j].source != ExistingLightSource::CinemaDuplicate) continue;
            next[nextReservedSlot] = found[j];
            if (const auto* previous = previousCandidate(found[j])) {
                copyPresentation(next[nextReservedSlot], *previous);
            }
            consumed[j] = true;
            ++nextReservedSlot;
        }

        // Preserve stable slots for native placed/Light-Placer candidates only when
        // that slot was not reserved by a Cinema duplicate.
        for (std::size_t slot = 0; slot < existingCandidates_.size(); ++slot) {
            if (next[slot].formId != 0) continue;
            const auto& previous = existingCandidates_[slot];
            if (previous.formId == 0 || previous.source == ExistingLightSource::CinemaDuplicate) continue;
            bool matched = false;
            for (std::size_t j = 0; j < foundCount; ++j) {
                if (consumed[j] || found[j].formId != previous.formId ||
                    found[j].source != previous.source || found[j].hostFormId != previous.hostFormId ||
                    found[j].runtimeLightName != previous.runtimeLightName) continue;
                next[slot] = found[j];
                copyPresentation(next[slot], previous);
                consumed[j] = true;
                matched = true;
                break;
            }
            if (!matched && previous.formId == selectedExistingFormId_) {
                next[slot] = previous;
                next[slot].projectable = false;
            }
        }

        for (std::size_t j = 0; j < foundCount; ++j) {
            if (consumed[j]) continue;
            for (auto& slot : next) {
                if (slot.formId != 0) continue;
                slot = found[j];
                consumed[j] = true;
                break;
            }
        }

        std::uint32_t slotSpan = 0;
        std::uint32_t activeCount = 0;
        for (std::size_t i = 0; i < next.size(); ++i) {
            if (next[i].formId != 0) {
                ++activeCount;
                slotSpan = static_cast<std::uint32_t>(i + 1);
            }
            const auto& previous = existingCandidates_[i];
            if (previous.formId != next[i].formId || previous.source != next[i].source ||
                previous.hostFormId != next[i].hostFormId || previous.runtimeLightName != next[i].runtimeLightName ||
                previous.rotatable != next[i].rotatable || previous.markerColor != next[i].markerColor) {
                topologyChanged = true;
            }
        }
        existingCandidates_ = next;
        existingCandidateCount_ = slotSpan;
        if (topologyChanged) {
            ++revision_;
            spdlog::info(
                "M1_EXISTING_LIGHT markers=REFRESH policy=SOURCE_AWARE_DUPLICATE_PRIORITY_R45L2 presentation=DEBUGMOD_SCENE_CLONE visual=VANILLA_MARKER_LIGHT_NIF authority=LIVE_NILIGHT_WORLD_PIVOT active={} slotSpan={} selected={:08X} duplicateSlotsReserved={} projectionAffectsIdentity=0",
                activeCount, slotSpan, selectedExistingFormId_, nextReservedSlot);
        }
    }

    bool WorldLightingRuntime::EnsureWorldGizmoTemplate(ExistingLightGizmoMode mode) noexcept
    {
        auto& announced = mode == ExistingLightGizmoMode::Move
            ? worldTranslateGizmoTemplateAttempted_
            : worldRotateGizmoTemplateAttempted_;
        if (!announced) {
            announced = true;
            const char* asset = mode == ExistingLightGizmoMode::Move
                ? kWorldTranslateGizmoModel : kWorldRotateGizmoModel;
            const std::size_t vertices = mode == ExistingLightGizmoMode::Move
                ? Cinema::Skyrim::GeneratedGizmo::Translate.size()
                : Cinema::Skyrim::GeneratedGizmo::Rotate.size();
            spdlog::info(
                "M1_EXISTING_LIGHT worldGizmo=GEOMETRY_READY mode={} asset={} vertices={} sourceGeometry=EXACT_VANILLA_CK_NIF_EXTRACT presentationAuthority=D3D11_EDITOR_PASS gameplaySceneAttach=0 interactionAuthority=INGAMEPATCHER_STYLE_WORLD_RAY",
                mode == ExistingLightGizmoMode::Move ? "MOVE" : "ROTATE", asset, vertices);
        }
        return true;
    }

    void WorldLightingRuntime::DestroyWorldGizmoVisual(const char* reason) noexcept
    {
        Cinema::Skyrim::EditorGizmoRenderer::GetSingleton().Clear();
        if (worldGizmoVisualFormId_ != 0) {
            spdlog::info(
                "M1_EXISTING_LIGHT worldGizmo=CLEAR ref={:08X} mode={} reason={} presentationAuthority=D3D11_EDITOR_PASS gameplaySceneAttach=0",
                worldGizmoVisualFormId_,
                worldGizmoVisualMode_ == ExistingLightGizmoMode::Move ? "MOVE" : "ROTATE",
                reason ? reason : "UNKNOWN");
        }
        worldGizmoVisualFormId_ = 0;
    }

    void WorldLightingRuntime::SyncWorldGizmoVisual() noexcept
    {
        if (!sessionActive_ || !existingEditorEnabled_ || selectedExistingFormId_ == 0) {
            DestroyWorldGizmoVisual("INACTIVE");
            return;
        }

        auto* ref = ResolveExistingHost(selectedExistingFormId_);
        auto* light = ResolveExistingLight(selectedExistingFormId_);
        if (!ref || !light) {
            DestroyWorldGizmoVisual("LIGHT_NOT_LIVE");
            return;
        }
        const auto* candidate = FindExistingCandidate(selectedExistingFormId_);
        const bool rotatable = candidate ? candidate->rotatable :
            IsRotatableLight(ResolveExistingBase(selectedExistingFormId_));
        if (gizmoMode_ == ExistingLightGizmoMode::Rotate && !rotatable) {
            DestroyWorldGizmoVisual("ROTATE_NOT_SUPPORTED");
            return;
        }
        if (!EnsureWorldGizmoTemplate(gizmoMode_)) {
            DestroyWorldGizmoVisual("NO_GEOMETRY");
            return;
        }

        const bool move = gizmoMode_ == ExistingLightGizmoMode::Move;
        const float assetRadius = move
            ? GeneratedGizmoRadius(Cinema::Skyrim::GeneratedGizmo::Translate)
            : GeneratedGizmoRadius(Cinema::Skyrim::GeneratedGizmo::Rotate);
        const float scale = WorldGizmoSceneScale(assetRadius, light);

        Cinema::Skyrim::EditorGizmoTransform transform{};
        transform.x = light->world.translate.x;
        transform.y = light->world.translate.y;
        transform.z = light->world.translate.z;
        transform.scale = scale;
        Cinema::Skyrim::EditorGizmoRenderer::GetSingleton().PublishWorld(
            transform,
            selectedExistingFormId_,
            move ? Cinema::Skyrim::EditorGizmoMode::Move
                 : Cinema::Skyrim::EditorGizmoMode::Rotate);

        worldGizmoVisualFormId_ = selectedExistingFormId_;
        worldGizmoVisualMode_ = gizmoMode_;

        if ((tickCounter_ % 120U) == 1U) {
            const char* asset = move ? kWorldTranslateGizmoModel : kWorldRotateGizmoModel;
            const std::size_t vertexCount = move
                ? Cinema::Skyrim::GeneratedGizmo::Translate.size()
                : Cinema::Skyrim::GeneratedGizmo::Rotate.size();
            spdlog::info(
                "M1_EXISTING_LIGHT worldGizmo=SYNC ref={:08X} mode={} asset={} scale={:.4f} vertices={} pivot=LIVE_NILIGHT presentationAuthority=D3D11_EDITOR_PASS sourceGeometry=EXACT_VANILLA_CK_NIF_EXTRACT geometryDelivery=WORLD_SPACE_VBO cameraTransform=GPU_WORLDTOCAM modelTransform=GPU_MODEL_CB cpuProjectVertices=0 gameplaySceneAttach=0 projectedScaleformVisual=0 interactionProxy=INGAMEPATCHER_STYLE_WORLD_RAY",
                selectedExistingFormId_, move ? "MOVE" : "ROTATE", asset, scale, vertexCount);
        }
    }


    WorldLightingRuntime::ExistingMarkerType WorldLightingRuntime::ResolveExistingMarkerType(
        const RE::TESObjectLIGH* base, const RE::NiLight* light, ExistingLightSource source) noexcept
    {
        if (source == ExistingLightSource::LightPlacer ||
            (source == ExistingLightSource::CinemaDuplicate && IsLightPlacerRuntimeLight(light))) {
            if (!light) return ExistingMarkerType::Omni;
            const auto encodedFlags = std::bit_cast<std::uint32_t>(light->GetLightRuntimeData().ambient.red);
            const bool castsShadows = (encodedFlags & (1u << 1)) != 0;
            if (!castsShadows) return ExistingMarkerType::Omni;
            if (base) {
                const auto& flags = base->data.flags;
                if (flags.any(RE::TES_LIGHT_FLAGS::kHemiShadow)) return ExistingMarkerType::HemiShadow;
                if (flags.any(RE::TES_LIGHT_FLAGS::kSpotShadow)) return ExistingMarkerType::SpotShadow;
            }
            return ExistingMarkerType::OmniShadow;
        }

        if (!base) return ExistingMarkerType::Omni;
        const auto& flags = base->data.flags;
        if (flags.any(RE::TES_LIGHT_FLAGS::kHemiShadow)) return ExistingMarkerType::HemiShadow;
        if (flags.any(RE::TES_LIGHT_FLAGS::kSpotShadow)) return ExistingMarkerType::SpotShadow;
        if (flags.any(RE::TES_LIGHT_FLAGS::kOmniShadow)) return ExistingMarkerType::OmniShadow;
        if (flags.any(RE::TES_LIGHT_FLAGS::kSpotlight)) return ExistingMarkerType::Spot;
        return ExistingMarkerType::Omni;
    }

    RE::NiNode* WorldLightingRuntime::EnsureExistingMarkerTemplate(
        ExistingMarkerType type, const char*& resolvedAsset, bool& fallback) noexcept
    {
        const auto genericIndex = static_cast<std::size_t>(ExistingMarkerType::Omni);
        const auto requestedIndex = std::min(static_cast<std::size_t>(type), kExistingMarkerTemplateCount - 1);
        fallback = false;
        resolvedAsset = kExistingMarkerModels[requestedIndex];
        const auto loadTemplate = [&](std::size_t index) -> RE::NiNode* {
            if (existingMarkerTemplates_[index]) return existingMarkerTemplates_[index].get();
            if (existingMarkerTemplateAttempted_[index]) return nullptr;
            existingMarkerTemplateAttempted_[index] = true;
            RE::BSModelDB::DBTraits::ArgsType args{};
            RE::NiPointer<RE::NiNode> loaded{};
            const auto result = RE::BSModelDB::Demand(kExistingMarkerModels[index], loaded, args);
            if (result != RE::BSResource::ErrorCode::kNone || !loaded) {
                spdlog::warn("M1_EXISTING_LIGHT marker3D=ASSET_SPECIAL_FAIL type={} asset={} fallback=marker_light.nif",
                    kExistingMarkerTypeNames[index], kExistingMarkerModels[index]);
                return nullptr;
            }
            existingMarkerTemplates_[index] = loaded;
            return loaded.get();
        };

        auto* generic = loadTemplate(genericIndex);
        if (!generic) return nullptr;
        if (!existingMarkerMaterial_) {
            auto* shape = generic->GetObjectByName("marker_light:0");
            auto* geometry = shape ? shape->AsGeometry() : nullptr;
            auto* shader = geometry ? netimmerse_cast<RE::BSEffectShaderProperty*>(
                geometry->GetGeometryRuntimeData().properties[RE::BSGeometry::States::kEffect].get()) : nullptr;
            if (!shader || !shader->material) {
                spdlog::error("M1_EXISTING_LIGHT marker3D=ASSET_FAIL asset=marker_light.nif modelLoaded=1 effectMaterial=0");
                return nullptr;
            }
            existingMarkerMaterial_.reset(shader->material->Create());
            if (!existingMarkerMaterial_) return nullptr;
            existingMarkerMaterial_->CopyMembers(shader->material);
            spdlog::info("M1_EXISTING_LIGHT marker3D=ASSET_READY asset=marker_light.nif reference=DEBUGMOD_SHOW_LIGHT_MARKER alpha=2.25 resolver=VANILLA_LIGHT_TYPE_R15");
        }

        if (requestedIndex == genericIndex) return generic;
        if (auto* requested = loadTemplate(requestedIndex)) return requested;
        fallback = true;
        resolvedAsset = kExistingMarkerModels[genericIndex];
        return generic;
    }

    void WorldLightingRuntime::DestroyExistingMarker(ExistingMarkerInstance& marker, const char* reason) noexcept
    {
        if (marker.pivot) {
            auto* parent = marker.pivot->parent;
            const bool queuedDetach = RE::TaskQueueInterface::ShouldUseTaskQueue();
            DetachMarkerSceneNode(marker.pivot.get());
            if (parent && !queuedDetach) parent->UpdateWorldBound();
        }
        if (marker.formId) {
            spdlog::info("M1_EXISTING_LIGHT marker3D=DETACHED ref={:08X} reason={} sceneAttachQueued={} attachPending={} ownedNodesOnly=1",
                marker.formId, reason ? reason : "UNKNOWN", marker.sceneAttachQueued ? 1 : 0,
                marker.sceneAttachPending ? 1 : 0);
        }
        marker = {};
    }

    void WorldLightingRuntime::DestroyExistingMarkers(const char* reason) noexcept
    {
        for (auto& marker : existingMarkerNodes_) DestroyExistingMarker(marker, reason);
        markerReadyCount_ = 0;
        // Allow failed specialized vanilla asset loads to retry next time the editor opens.
        existingMarkerTemplateAttempted_.fill(false);
    }

    void WorldLightingRuntime::SyncExistingMarkers() noexcept
    {
        if (!existingEditorEnabled_ || !sessionActive_) {
            DestroyExistingMarkers("INACTIVE");
            return;
        }
        std::uint32_t ready = 0;
        float maxPivotError = 0.0F;
        for (std::size_t i = 0; i < existingMarkerNodes_.size(); ++i) {
            auto& marker = existingMarkerNodes_[i];
            const auto* candidate = i < existingCandidateCount_ ? &existingCandidates_[i] : nullptr;
            const auto formId = candidate ? candidate->formId : 0;
            auto* ref = formId ? ResolveExistingHost(formId) : nullptr;
            auto* base = formId ? ResolveExistingBase(formId) : nullptr;
            auto* light = formId ? ResolveExistingLight(formId) : nullptr;
            auto* object = ref ? ref->Get3D() : nullptr;
            auto* root = object ? object->AsNode() : nullptr;
            const auto source = candidate ? candidate->source : ExistingLightSource::PlacedLigh;
            const auto* typeReplacement = formId ? FindTypeReplacement(formId) : nullptr;
            const auto* cinemaDuplicate =
                formId && source == ExistingLightSource::CinemaDuplicate ? FindCinemaDuplicate(formId) : nullptr;
            // Cinema-owned runtime lights live under ShadowSceneNode for renderer
            // ownership, but editor markers must remain under normal world geometry.
            // This applies to duplicates and to any type-converted Light Placer.
            const bool useLiveLightParent =
                !typeReplacement && source == ExistingLightSource::LightPlacer;
            auto* parent = (typeReplacement || source == ExistingLightSource::CinemaDuplicate) ?
                root :
                (useLiveLightParent && light && light->parent ? light->parent->AsNode() : root);
            const auto markerType = typeReplacement ?
                MarkerTypeForLightType(typeReplacement->type) :
                (cinemaDuplicate ? MarkerTypeForLightType(cinemaDuplicate->type) :
                    ResolveExistingMarkerType(base, light, source));
            const auto generation = reinterpret_cast<std::uintptr_t>(light);
            const bool sourceAcceptsMissingBase =
                source == ExistingLightSource::LightPlacer || source == ExistingLightSource::CinemaDuplicate;
            const bool valid = (base || sourceAcceptsMissingBase) && light && parent && ref && ref->GetParentCell() &&
                ref->GetParentCell()->IsAttached() && FinitePoint(light->world.translate) &&
                std::isfinite(parent->world.scale) && std::abs(parent->world.scale) > 0.0001F;
            const bool pendingSceneAttach = marker.pivot && marker.sceneAttachPending && marker.pivot->parent == nullptr;
            if (!valid || marker.formId != formId || marker.sourceRoot.get() != parent ||
                marker.lightGeneration != generation || marker.markerType != markerType ||
                (marker.pivot && !pendingSceneAttach && marker.pivot->parent != parent)) {
                DestroyExistingMarker(marker, valid ? "REBOUND" : "NOT_LIVE");
            }
            if (!valid) continue;

            // R48N7R14: marker presentation and its live world bound must follow
            // the committed editor transform even while another marker is selected.
            // Reassert this light's transform lease before deriving marker local
            // transform/bounds so the visible clone and its pick sphere cannot split.
            if (auto* lease = FindLease(formId); lease && lease->transformOverride) {
                ApplyLease(*lease);
            }

            if (!marker.pivot) {
                const char* resolvedAsset = "marker_light.nif";
                bool fallback = false;
                auto* markerTemplate = EnsureExistingMarkerTemplate(markerType, resolvedAsset, fallback);
                if (!markerTemplate || !existingMarkerMaterial_) continue;
                RE::NiPointer<RE::NiAVObject> clone{ markerTemplate->Clone() };
                auto* model = clone ? clone->AsNode() : nullptr;
                if (!model) continue;
                marker.pivot.reset(RE::NiNode::Create(1));
                if (!marker.pivot) continue;
                marker.formId = formId;
                marker.lightGeneration = generation;
                marker.markerType = markerType;
                marker.sourceRoot.reset(parent);
                marker.visual.reset(model);
                marker.pivot->name = "CinemaLightMarkerPivot";
                marker.visual->name = "CinemaLightMarkerVis";
                marker.pivot->AttachChild(model, true);
                bool queuedSceneAttach = false;
                if (!AttachMarkerSceneNode(parent, marker.pivot.get(), queuedSceneAttach)) {
                    DestroyExistingMarker(marker, "SCENE_ATTACH_FAIL");
                    continue;
                }
                marker.sceneAttachQueued = queuedSceneAttach;
                marker.sceneAttachPending = queuedSceneAttach;
                // Required by DebugMod: initialize the cloned model's render/controller state once.
                ref->InitNonNPCAnimation(*model);
                const auto markerTypeIndex = static_cast<std::size_t>(markerType);
                const bool markerShapeConfigured = ConfigureMarkerShape(
                    model, kExistingMarkerShapeNames[markerTypeIndex], existingMarkerMaterial_.get());
                // DebugMod updates host bounds immediately after attachment; keep the
                // Cinema pivot ownership, but preserve that exact visibility trigger.
                parent->UpdateWorldBound();
                UpdateMarkerTree(marker.pivot.get());
                const float sourceScale = std::max(std::abs(marker.pivot->world.scale), 0.0001F);
                marker.assetRadius = model->worldBound.radius / sourceScale;
                if (!markerShapeConfigured || !std::isfinite(marker.assetRadius) || marker.assetRadius < 0.01F) {
                    spdlog::error("M1_EXISTING_LIGHT marker3D=INIT_FAIL ref={:08X} shape={} configured={} radius={:.4f}",
                        formId, kExistingMarkerShapeNames[markerTypeIndex], markerShapeConfigured ? 1 : 0, marker.assetRadius);
                    DestroyExistingMarker(marker, "INIT_FAIL");
                    continue;
                }
                spdlog::info("M1_EXISTING_LIGHT marker3D=ATTACHED token={:08X} source={} host={:08X} generation=0x{:X} type={} asset={} shape={} fallback={} shapeConfigured=1 sceneAttach={} attachPending={} initAnimation=ONCE material=DEBUGMOD_EXACT_R18 bounds=LIVE clone=OWNED noTemporaryREFR=1",
                    formId, source == ExistingLightSource::LightPlacer ? "LIGHT_PLACER" :
                        (source == ExistingLightSource::CinemaDuplicate ? "CINEMA_DUPLICATE" : "PLACED_LIGH"),
                    candidate ? candidate->hostFormId : 0U, generation,
                    kExistingMarkerTypeNames[markerTypeIndex], resolvedAsset, kExistingMarkerShapeNames[markerTypeIndex],
                    fallback ? 1 : 0, marker.sceneAttachQueued ? "TASK_QUEUE" : "DIRECT", marker.sceneAttachPending ? 1 : 0);
                // R48N7R17 diagnostic-only: prove whether modded host light scene state
                // suppresses an otherwise valid Cinema-owned vanilla marker clone.
                const auto* refFile = ref->GetFile();
                const auto* baseFile = base ? base->GetFile() : nullptr;
                auto* hostParent = parent->parent;
                spdlog::info("M1_LIGHT_HOST_DIAG token={:08X} source={} host={:08X} refFile={} base={:08X} baseFile={} runtimeName={} rootType={} rootName={} rootCull={} rootFade={:.3f} rootScale={:.4f} rootParentCull={} lightCull={} lightFade={:.3f} pivotCull={} visualCull={} visualFade={:.3f} world=({:.2f},{:.2f},{:.2f})",
                    formId, source == ExistingLightSource::LightPlacer ? "LIGHT_PLACER" :
                        (source == ExistingLightSource::CinemaDuplicate ? "CINEMA_DUPLICATE" : "PLACED_LIGH"),
                    candidate ? candidate->hostFormId : ref->GetFormID(),
                    refFile ? refFile->fileName : "<dynamic>", base ? base->GetFormID() : 0U,
                    baseFile ? baseFile->fileName : "<dynamic>",
                    candidate && !candidate->runtimeLightName.empty() ? candidate->runtimeLightName.c_str() : "<placed>",
                    parent->AsFadeNode() ? "BSFadeNode" : "NiNode",
                    parent->name.c_str(), parent->GetAppCulled() ? 1 : 0, parent->fadeAmount, parent->world.scale,
                    hostParent ? (hostParent->GetAppCulled() ? 1 : 0) : -1, light->GetAppCulled() ? 1 : 0, light->fadeAmount,
                    marker.pivot->GetAppCulled() ? 1 : 0, marker.visual->GetAppCulled() ? 1 : 0, marker.visual->fadeAmount,
                    light->world.translate.x, light->world.translate.y, light->world.translate.z);
            }
            auto* camera = RE::Main::WorldRootCamera();
            const float distance = camera ? camera->world.translate.GetDistance(light->world.translate) : 768.0F;
            const float radius = std::clamp(distance * 0.030F, 18.0F, 84.0F);
            const float selectedScale = formId == selectedExistingFormId_ ? 1.20F : 1.0F;
            marker.pivot->local.translate = parent->world.Invert() * light->world.translate;
            marker.pivot->local.rotate = parent->world.rotate.Transpose() * light->world.rotate;
            marker.pivot->local.scale = (radius * selectedScale / marker.assetRadius) / std::abs(parent->world.scale);

            if (marker.sceneAttachPending) {
                if (marker.pivot->parent == parent) {
                    marker.sceneAttachPending = false;
                    spdlog::info("M1_EXISTING_LIGHT marker3D=SCENE_ATTACH_COMMITTED ref={:08X} route=TASK_QUEUE parent={:p}",
                        formId, static_cast<void*>(parent));
                } else if (marker.pivot->parent == nullptr) {
                    continue;
                } else {
                    DestroyExistingMarker(marker, "SCENE_ATTACH_WRONG_PARENT");
                    continue;
                }
            }
            if (marker.pivot->parent != parent) {
                DestroyExistingMarker(marker, "SCENE_ATTACH_LOST");
                continue;
            }

            UpdateMarkerTree(marker.pivot.get());
            parent->UpdateWorldBound();
            maxPivotError = std::max(maxPivotError, marker.pivot->world.translate.GetDistance(light->world.translate));
            ++ready;
        }
        if (ready != markerReadyCount_ || (tickCounter_ % 120U) == 1U) {
            spdlog::info("M1_EXISTING_LIGHT marker3D=SYNC ready={} slots={} pivotAuthority=LIVE_NILIGHT_WORLD_PIVOT maxPivotError={:.6f} regenerate3D=0",
                ready, existingCandidateCount_, maxPivotError);
        }
        markerReadyCount_ = ready;
    }

    void WorldLightingRuntime::RefreshExistingProjection() noexcept
    {
        if (!existingEditorEnabled_ || !sessionActive_) {
            gizmoVisible_ = false;
            return;
        }

        SyncExistingMarkers();
        bool projectionChanged = false;
        for (std::size_t i = 0; i < existingCandidateCount_; ++i) {
            auto& candidate = existingCandidates_[i];
            if (candidate.formId == 0) continue;
            auto* light = ResolveExistingLight(candidate.formId);
            if (!light) {
                if (candidate.projectable) projectionChanged = true;
                candidate.projectable = false;
                continue;
            }

            // R48N7R2: interaction is projected from the ACTUAL visible marker bound.
            // The light pivot is not necessarily the visual center of marker_light.nif,
            // so using the pivot produced an invisible hit target offset from what the
            // user was actually clicking.
            const auto& marker = existingMarkerNodes_[i];
            if (!marker.visual || !marker.pivot || marker.formId != candidate.formId) {
                if (candidate.projectable) projectionChanged = true;
                candidate.projectable = false;
                continue;
            }
            const auto& bound = marker.visual->worldBound;
            float markerX{}, markerY{}, markerDepth{};
            const bool markerProjected = ProjectWorld(bound.center, markerX, markerY, markerDepth);
            if (!markerProjected || !std::isfinite(bound.radius) || bound.radius <= 0.0F) {
                if (candidate.projectable) projectionChanged = true;
                candidate.projectable = false;
                continue;
            }

            float markerPickRadius = kMarkerScreenPickMin;
            if (auto* camera = RE::Main::WorldRootCamera()) {
                const std::array<RE::NiPoint3, 3> cameraAxes{
                    Normalized(camera->world.rotate * RE::NiPoint3{ 1.0F, 0.0F, 0.0F }, { 1.0F, 0.0F, 0.0F }),
                    Normalized(camera->world.rotate * RE::NiPoint3{ 0.0F, 1.0F, 0.0F }, { 0.0F, 1.0F, 0.0F }),
                    Normalized(camera->world.rotate * RE::NiPoint3{ 0.0F, 0.0F, 1.0F }, { 0.0F, 0.0F, 1.0F })
                };
                for (const auto& axis : cameraAxes) {
                    for (const float sign : { -1.0F, 1.0F }) {
                        float sx{}, sy{}, sd{};
                        if (!ProjectWorld(bound.center + axis * (bound.radius * sign), sx, sy, sd)) continue;
                        markerPickRadius = std::max(markerPickRadius,
                            std::sqrt(PickDistanceSq(markerX, markerY, sx, sy)));
                    }
                }
            }
            markerPickRadius = std::clamp(
                markerPickRadius * kMarkerScreenPickPadding,
                kMarkerScreenPickMin, kMarkerScreenPickMax);
            const bool onScreen = markerX >= -markerPickRadius && markerX <= 1.0F + markerPickRadius &&
                markerY >= -markerPickRadius && markerY <= 1.0F + markerPickRadius;
            if (!onScreen) {
                if (candidate.projectable) projectionChanged = true;
                candidate.projectable = false;
                continue;
            }

            const auto markerColor = MarkerColorFromDiffuse(light->GetLightRuntimeData().diffuse);
            if (!candidate.projectable || std::abs(candidate.screenX - markerX) > kProjectionUiEpsilon ||
                std::abs(candidate.screenY - markerY) > kProjectionUiEpsilon ||
                std::abs(candidate.screenPickRadius - markerPickRadius) > kProjectionUiEpsilon ||
                candidate.markerColor != markerColor) projectionChanged = true;
            candidate.projectable = true;
            candidate.markerColor = markerColor;
            candidate.screenX = markerX;
            candidate.screenY = markerY;
            candidate.screenPickRadius = markerPickRadius;
        }

        gizmoVisible_ = false;
        // R48H: R48G's projected 2D "world radius" was visually false because
        // Scaleform has no scene depth/occlusion. Keep only the live radius value
        // for panel/label telemetry; no projected radius geometry is presented.
        existingInfluenceVisible_ = false;
        existingInfluenceRingVisible_.fill(false);
        existingInfluenceRadiusUnits_ = 0;
        gizmoAxisVisible_.fill(false);
        gizmoRingVisible_.fill(false);
        auto* light = ResolveExistingLight(selectedExistingFormId_);
        if (!light) {
            if (projectionChanged) ++revision_;
            return;
        }

        float pivotX{}, pivotY{}, pivotDepth{};
        if (!ProjectWorld(light->world.translate, pivotX, pivotY, pivotDepth)) {
            if (projectionChanged) ++revision_;
            return;
        }
        gizmoVisible_ = true;
        if (std::abs(gizmoPivotX_ - pivotX) > kProjectionUiEpsilon || std::abs(gizmoPivotY_ - pivotY) > kProjectionUiEpsilon) projectionChanged = true;
        gizmoPivotX_ = pivotX;
        gizmoPivotY_ = pivotY;

        const auto& selectedData = light->GetLightRuntimeData();
        const float liveRadius = std::clamp(
            std::max({ std::abs(selectedData.radius.x), std::abs(selectedData.radius.y), std::abs(selectedData.radius.z) }),
            kExistingMinimumRadius, kExistingMaximumRadius);
        existingInfluenceColor_ = MarkerColorFromDiffuse(selectedData.diffuse);
        existingInfluenceRadiusUnits_ = static_cast<std::int32_t>(std::lround(liveRadius));

        // R48N4R1: project interaction handles from the exact same world-space
        // scale used by the DebugMod-style presentation renderer. The old 0.12*distance
        // proxy was ~40% larger than the visible vanilla gizmo and made clicking feel
        // disconnected from the mesh on screen.
        const float moveVisualExtent = WorldTranslateGizmoVisibleExtent(light);
        const float rotateVisualExtent = WorldRotateGizmoVisibleExtent(light);

        for (std::size_t axis = 0; axis < kWorldAxes.size(); ++axis) {
            float sx{}, sy{}, depth{};
            if (!ProjectWorld(light->world.translate + kWorldAxes[axis] * moveVisualExtent, sx, sy, depth)) continue;
            const float dx = sx - pivotX;
            const float dy = sy - pivotY;
            const bool visible = dx * dx + dy * dy >= kGizmoMinAxisScreen * kGizmoMinAxisScreen;
            gizmoAxisVisible_[axis] = visible;
            gizmoAxisX_[axis] = sx;
            gizmoAxisY_[axis] = sy;
        }

        const auto* selectedCandidate = FindExistingCandidate(selectedExistingFormId_);
        const bool selectedRotatable = selectedCandidate ? selectedCandidate->rotatable :
            IsRotatableLight(ResolveExistingBase(selectedExistingFormId_));
        if (gizmoMode_ == ExistingLightGizmoMode::Rotate && selectedRotatable) {
            constexpr std::size_t segmentCount = WorldLightingUiSnapshot::kRingPointCount - 1;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const std::size_t b0 = axis == 0 ? 1 : (axis == 1 ? 2 : 0);
                const std::size_t b1 = axis == 0 ? 2 : (axis == 1 ? 0 : 1);
                bool valid = true;
                float minX = 10.0F, maxX = -10.0F, minY = 10.0F, maxY = -10.0F;
                for (std::size_t i = 0; i <= segmentCount; ++i) {
                    const float theta = static_cast<float>(i) / static_cast<float>(segmentCount) * kTwoPi;
                    const auto point = light->world.translate +
                        kWorldAxes[b0] * (std::cos(theta) * rotateVisualExtent) +
                        kWorldAxes[b1] * (std::sin(theta) * rotateVisualExtent);
                    float sx{}, sy{}, depth{};
                    if (!ProjectWorld(point, sx, sy, depth)) {
                        valid = false;
                        break;
                    }
                    gizmoRingX_[axis][i] = sx;
                    gizmoRingY_[axis][i] = sy;
                    minX = std::min(minX, sx); maxX = std::max(maxX, sx);
                    minY = std::min(minY, sy); maxY = std::max(maxY, sy);
                }
                gizmoRingVisible_[axis] = valid && (maxX - minX > 0.012F || maxY - minY > 0.012F);
            }
        }
        if (projectionChanged) ++revision_;
    }

    void WorldLightingRuntime::RefreshSelectedPresentation() noexcept
    {
        // Presentation is derived directly in Snapshot(). This hook intentionally
        // remains small so live game objects are never cached across UI frames.
    }

    void WorldLightingRuntime::PointerInput(
        ExistingLightPointerPhase phase, float screenX, float screenY) noexcept
    {
        screenX = std::clamp(screenX, 0.0F, 1.0F);
        screenY = std::clamp(screenY, 0.0F, 1.0F);
        if (!sessionActive_ || !existingEditorEnabled_) return;

        if (phase == ExistingLightPointerPhase::Move) {
            if (gizmoDrag_.active) GizmoDrag(gizmoDrag_.handle, ExistingLightGizmoPhase::Update, screenX, screenY);
            return;
        }
        if (phase == ExistingLightPointerPhase::Release) {
            if (gizmoDrag_.active) GizmoDrag(gizmoDrag_.handle, ExistingLightGizmoPhase::End, screenX, screenY);
            return;
        }

        // Preserve R48N7R13: a committed editor transform is the authority between drags.
        // R48N7R14: every committed editor transform remains authoritative across
        // marker switching. Skyrim can transiently refresh any previously edited
        // NiLight before this pointer press, so reassert every active transform
        // lease before marker bounds / world-ray picking are refreshed.
        std::uint32_t prePickCommittedLeaseCount = 0;
        for (auto& lease : existingLeases_) {
            if (!lease.used || !lease.transformOverride) continue;
            ApplyLease(lease);
            ++prePickCommittedLeaseCount;
        }
        if (prePickCommittedLeaseCount != 0) {
            SyncWorldGizmoVisual();
            spdlog::info(
                "M1_WORLD_EDITOR prePickCommittedLeases={} authority=ALL_ACTIVE_TRANSFORM_LEASES selected={:08X}",
                prePickCommittedLeaseCount, selectedExistingFormId_);
        }

        RefreshExistingProjection();

        const auto tryPostDragReacquire = [&]() noexcept -> bool {
            if (!postDragReacquireArmed_ || postDragReacquireFormId_ != selectedExistingFormId_ ||
                !gizmoVisible_ || gizmoMode_ != ExistingLightGizmoMode::Move) return false;

            Cinema::Skyrim::EditorGizmoScreenSnapshot gpu{};
            const bool snapshotReady = Cinema::Skyrim::EditorGizmoRenderer::GetSingleton().GetScreenSnapshot(gpu);
            if (!snapshotReady || !gpu.valid || gpu.formId != selectedExistingFormId_ ||
                gpu.mode != Cinema::Skyrim::EditorGizmoMode::Move) {
                spdlog::info(
                    "M1_WORLD_EDITOR postDragReacquire=MISS reason=GPU_SCREEN_SNAPSHOT_UNAVAILABLE ref={:08X} snapshotReady={} snapshotValid={} snapshotRef={:08X} authority=GPU_RENDER_SCREEN_SNAPSHOT",
                    selectedExistingFormId_, snapshotReady ? 1 : 0, gpu.valid ? 1 : 0, gpu.formId);
                return false;
            }

            ExistingLightGizmoHandle fallback = ExistingLightGizmoHandle::None;
            float bestDistanceSq = std::numeric_limits<float>::max();
            for (std::size_t axis = 0; axis < 3; ++axis) {
                if (!gpu.axisVisible[axis]) continue;
                const float startX = gpu.pivotX + (gpu.axisX[axis] - gpu.pivotX) * 0.12F;
                const float startY = gpu.pivotY + (gpu.axisY[axis] - gpu.pivotY) * 0.12F;
                const float d = PickSegmentDistanceSq(screenX, screenY, startX, startY, gpu.axisX[axis], gpu.axisY[axis]);
                if (d < bestDistanceSq) {
                    bestDistanceSq = d;
                    fallback = static_cast<ExistingLightGizmoHandle>(1U + axis);
                }
            }

            const float thresholdSq = kPostDragReacquireAxisRadius * kPostDragReacquireAxisRadius;
            if (fallback == ExistingLightGizmoHandle::None || bestDistanceSq > thresholdSq) {
                spdlog::info(
                    "M1_WORLD_EDITOR postDragReacquire=MISS ref={:08X} nearestHandle={} distanceSq={:.6f} thresholdSq={:.6f} gpuPivot=({:.5f},{:.5f}) authority=GPU_RENDER_SCREEN_SNAPSHOT",
                    selectedExistingFormId_, static_cast<unsigned>(fallback), bestDistanceSq, thresholdSq,
                    gpu.pivotX, gpu.pivotY);
                return false;
            }

            spdlog::info(
                "M1_WORLD_EDITOR pointer=PRESS target=GIZMO ref={:08X} handle={} authority=POST_DRAG_GPU_RENDER_SCREEN_SNAPSHOT distanceSq={:.6f} normalWorldRayMiss=1",
                selectedExistingFormId_, static_cast<unsigned>(fallback), bestDistanceSq);
            postDragReacquireArmed_ = false;
            GizmoDrag(fallback, ExistingLightGizmoPhase::Begin, screenX, screenY);
            return true;
        };

        RE::NiPoint3 rayOrigin{}, rayDirection{};
        if (!ScreenRay(screenX, screenY, rayOrigin, rayDirection)) {
            if (tryPostDragReacquire()) return;
            spdlog::warn("M1_WORLD_EDITOR pointer=PRESS target=MISS reason=GPU_MATRIX_UNPROJECT_FAILED authority=WORLD_RAY postDragArmed={}",
                postDragReacquireArmed_ ? 1 : 0);
            return;
        }

        // R48N7R3: In-Game-Patcher-style world-ray authority.  The cursor is
        // unprojected through the exact matrix used by the D3D11 gizmo renderer,
        // then tested against the exact generated vanilla gizmo triangles in
        // world space.  No 2D projection proxy participates in handle acquisition.
        ExistingLightGizmoHandle picked = ExistingLightGizmoHandle::None;
        float pickedDistance = std::numeric_limits<float>::max();
        const char* pickedShape = "NONE";

        const auto classifyTranslateTriangle = [](float r, float g, float b) noexcept {
            if (r > 0.80F && g < 0.20F && b < 0.20F) return ExistingLightGizmoHandle::MoveX;
            if (g > 0.80F && r < 0.20F && b < 0.20F) return ExistingLightGizmoHandle::MoveY;
            if (b > 0.80F && r < 0.20F && g < 0.20F) return ExistingLightGizmoHandle::MoveZ;
            if (r > 0.80F && g > 0.80F && b < 0.20F) return ExistingLightGizmoHandle::MoveXY;
            if (r > 0.80F && g > 0.35F && g < 0.75F && b < 0.20F) return ExistingLightGizmoHandle::MoveXZ;
            if (r > 0.80F && g < 0.20F && b > 0.70F) return ExistingLightGizmoHandle::MoveYZ;
            return ExistingLightGizmoHandle::None;
        };
        const auto classifyRotateTriangle = [](float r, float g, float b) noexcept {
            if (r > 0.80F && g < 0.20F && b < 0.20F) return ExistingLightGizmoHandle::RotateX;
            if (g > 0.80F && r < 0.20F && b < 0.20F) return ExistingLightGizmoHandle::RotateY;
            if (b > 0.80F && r < 0.20F && g < 0.20F) return ExistingLightGizmoHandle::RotateZ;
            return ExistingLightGizmoHandle::None;
        };

        const auto pickWorldGizmoMesh = [&](const auto& vertices, float sceneScale, bool rotate) noexcept {
            auto* selectedLight = ResolveExistingLight(selectedExistingFormId_);
            if (!selectedLight) return;
            for (std::size_t i = 0; i + 2 < vertices.size(); i += 3) {
                const auto& va = vertices[i];
                const auto& vb = vertices[i + 1];
                const auto& vc = vertices[i + 2];
                const float alpha = (va.a + vb.a + vc.a) / 3.0F;
                if (alpha < 0.50F) continue;
                const float r = (va.r + vb.r + vc.r) / 3.0F;
                const float g = (va.g + vb.g + vc.g) / 3.0F;
                const float b = (va.b + vb.b + vc.b) / 3.0F;
                const auto handle = rotate ? classifyRotateTriangle(r, g, b) : classifyTranslateTriangle(r, g, b);
                if (handle == ExistingLightGizmoHandle::None) continue;

                const auto toWorld = [&](const auto& v) noexcept {
                    return RE::NiPoint3{
                        selectedLight->world.translate.x + v.x * sceneScale,
                        selectedLight->world.translate.y + v.y * sceneScale,
                        selectedLight->world.translate.z + v.z * sceneScale };
                };
                const auto a = toWorld(va);
                const auto bb = toWorld(vb);
                const auto c = toWorld(vc);
                float distance{};
                if (!RayTriangleHitDistance(rayOrigin, rayDirection, a, bb, c, distance)) continue;
                if (distance < pickedDistance) {
                    pickedDistance = distance;
                    picked = handle;
                    pickedShape = "EXACT_RENDER_GEOMETRY";
                }
            }
        };

        const auto pickMoveAxisVolumes = [&](RE::NiLight* selectedLight, float sceneScale) noexcept {
            if (!selectedLight) return;
            float bestSeparationSq = std::numeric_limits<float>::max();
            const auto pivot = selectedLight->world.translate;
            for (std::size_t axisIndex = 0; axisIndex < kWorldAxes.size(); ++axisIndex) {
                const auto axis = kWorldAxes[axisIndex];
                const auto segmentA = pivot + axis * (kGizmoAxisVolumeStartLocal * sceneScale);
                const auto segmentB = pivot + axis * (kGizmoAxisVolumeEndLocal * sceneScale);
                float rayDistance{}, separationSq{};
                if (!RayCapsuleHitDistance(rayOrigin, rayDirection, segmentA, segmentB,
                        kGizmoAxisVolumeRadiusLocal * sceneScale, rayDistance, separationSq)) continue;
                if (separationSq < bestSeparationSq) {
                    bestSeparationSq = separationSq;
                    pickedDistance = rayDistance;
                    picked = static_cast<ExistingLightGizmoHandle>(
                        static_cast<std::uint8_t>(ExistingLightGizmoHandle::MoveX) + static_cast<std::uint8_t>(axisIndex));
                    pickedShape = "AXIS_CAPSULE_3D";
                }
            }
        };

        if (selectedExistingFormId_ != 0 && gizmoVisible_) {
            auto* selectedLight = ResolveExistingLight(selectedExistingFormId_);
            if (selectedLight) {
                if (gizmoMode_ == ExistingLightGizmoMode::Move) {
                    const float sceneScale = WorldGizmoSceneScale(
                        GeneratedGizmoRadius(Cinema::Skyrim::GeneratedGizmo::Translate), selectedLight);
                    pickMoveAxisVolumes(selectedLight, sceneScale);
                    if (picked == ExistingLightGizmoHandle::None)
                        pickWorldGizmoMesh(Cinema::Skyrim::GeneratedGizmo::Translate, sceneScale, false);
                } else {
                    const auto* selectedCandidate = FindExistingCandidate(selectedExistingFormId_);
                    const bool rotatable = selectedCandidate ? selectedCandidate->rotatable :
                        IsRotatableLight(ResolveExistingBase(selectedExistingFormId_));
                    if (rotatable) {
                        const float sceneScale = WorldGizmoSceneScale(
                            GeneratedGizmoRadius(Cinema::Skyrim::GeneratedGizmo::Rotate), selectedLight);
                        pickWorldGizmoMesh(Cinema::Skyrim::GeneratedGizmo::Rotate, sceneScale, true);

                        // R45L9: the visible rotation rings are thin triangles and
                        // exact ray hits are unnecessarily pixel-sensitive. If the
                        // world-ray mesh pick misses, use the already projected
                        // visible ring as a screen-space tube with generous radius.
                        if (picked == ExistingLightGizmoHandle::None) {
                            float bestRingDistanceSq = std::numeric_limits<float>::max();
                            ExistingLightGizmoHandle bestRing = ExistingLightGizmoHandle::None;
                            constexpr std::size_t segmentCount = WorldLightingUiSnapshot::kRingPointCount - 1;
                            for (std::size_t axis = 0; axis < 3; ++axis) {
                                if (!gizmoRingVisible_[axis]) continue;
                                for (std::size_t i = 0; i < segmentCount; ++i) {
                                    const float d = PickSegmentDistanceSq(
                                        screenX, screenY,
                                        gizmoRingX_[axis][i], gizmoRingY_[axis][i],
                                        gizmoRingX_[axis][i + 1], gizmoRingY_[axis][i + 1]);
                                    if (d < bestRingDistanceSq) {
                                        bestRingDistanceSq = d;
                                        bestRing = static_cast<ExistingLightGizmoHandle>(
                                            static_cast<std::uint8_t>(ExistingLightGizmoHandle::RotateX) +
                                            static_cast<std::uint8_t>(axis));
                                    }
                                }
                            }
                            const float thresholdSq = kGizmoRingPickRadius * kGizmoRingPickRadius;
                            if (bestRing != ExistingLightGizmoHandle::None && bestRingDistanceSq <= thresholdSq) {
                                picked = bestRing;
                                pickedDistance = selectedLight->world.translate.GetDistance(rayOrigin);
                                pickedShape = "ROTATE_RING_SCREEN_TUBE";
                            }
                        }
                    }
                }
            }
        }

        if (picked != ExistingLightGizmoHandle::None) {
            spdlog::info(
                "M1_WORLD_EDITOR pointer=PRESS target=GIZMO ref={:08X} handle={} authority=INGAMEPATCHER_STYLE_WORLD_RAY pickShape={} rayDistance={:.3f}",
                selectedExistingFormId_, static_cast<unsigned>(picked), pickedShape, pickedDistance);
            GizmoDrag(picked, ExistingLightGizmoPhase::Begin, screenX, screenY);
            return;
        }

        if (tryPostDragReacquire()) return;

        // Markers do not own Havok bodies, unlike ordinary references selected by
        // In-Game Patcher, so their actual live rendered world bound is the 3D
        // collision authority for the same ray.
        std::uint32_t markerFormId = 0;
        float markerDistance = std::numeric_limits<float>::max();
        for (std::size_t i = 0; i < existingCandidateCount_; ++i) {
            const auto& candidate = existingCandidates_[i];
            const auto& marker = existingMarkerNodes_[i];
            if (!candidate.projectable || !marker.visual || !marker.pivot ||
                marker.formId != candidate.formId || !marker.sourceRoot ||
                marker.sourceRoot->GetAppCulled()) continue;
            const auto& bound = marker.visual->worldBound;
            float distance{};
            if (!RaySphereHitDistance(rayOrigin, rayDirection, bound.center,
                    bound.radius * kMarkerBoundPickPadding, distance)) continue;
            if (distance < markerDistance) {
                markerDistance = distance;
                markerFormId = candidate.formId;
            }
        }
        if (markerFormId) {
            spdlog::info(
                "M1_WORLD_EDITOR pointer=PRESS target=MARKER ref={:08X} authority=INGAMEPATCHER_STYLE_WORLD_RAY pickMode=LIVE_MARKER_WORLD_BOUND rayDistance={:.3f}",
                markerFormId, markerDistance);
            SelectExistingLight(markerFormId);
            return;
        }

        spdlog::info(
            "M1_WORLD_EDITOR pointer=PRESS target=MISS authority=INGAMEPATCHER_STYLE_WORLD_RAY selected={:08X} gizmoVisible={} dragActive={} origin=({:.2f},{:.2f},{:.2f}) dir=({:.5f},{:.5f},{:.5f})",
            selectedExistingFormId_, gizmoVisible_ ? 1 : 0, gizmoDrag_.active ? 1 : 0,
            rayOrigin.x, rayOrigin.y, rayOrigin.z,
            rayDirection.x, rayDirection.y, rayDirection.z);
    }

    void WorldLightingRuntime::GizmoDrag(
        ExistingLightGizmoHandle handle,
        ExistingLightGizmoPhase phase,
        float screenX,
        float screenY) noexcept
    {
        screenX = std::clamp(screenX, 0.0F, 1.0F);
        screenY = std::clamp(screenY, 0.0F, 1.0F);
        if (!existingEditorEnabled_ || selectedExistingFormId_ == 0) return;

        if (phase == ExistingLightGizmoPhase::Begin) {
            postDragReacquireArmed_ = false;
            postDragReacquireFormId_ = 0;
            auto* light = ResolveExistingLight(selectedExistingFormId_);
            if (!light || !gizmoVisible_) return;

            const bool rotateHandle = handle == ExistingLightGizmoHandle::RotateX ||
                handle == ExistingLightGizmoHandle::RotateY || handle == ExistingLightGizmoHandle::RotateZ;
            if (rotateHandle) {
                const auto* selectedCandidate = FindExistingCandidate(selectedExistingFormId_);
                const bool rotatable = selectedCandidate ? selectedCandidate->rotatable :
                    IsRotatableLight(ResolveExistingBase(selectedExistingFormId_));
                if (!rotatable) return;
            }

            auto* lease = EnsureLease(selectedExistingFormId_);
            if (!lease) return;

            // R48N7R13: once a transform has been committed by the editor, the
            // lease owns the authoritative start transform for every later drag.
            // Reassert it before deriving the drag basis so transient engine
            // refreshes of NiLight::world cannot roll X/Y/Z back to baseline.
            if (lease->transformOverride || lease->motionOverride) {
                ApplyLease(*lease);
                light = ResolveExistingLight(selectedExistingFormId_);
                if (!light) return;
            }
            const auto authoritativeTranslate = (lease->transformOverride || lease->motionOverride)
                ? lease->targetWorldTranslate
                : light->world.translate;
            const auto authoritativeRotate = lease->transformOverride
                ? lease->targetWorldRotate
                : light->world.rotate;

            RE::NiPoint3 rayOrigin{}, rayDirection{};
            if (!ScreenRay(screenX, screenY, rayOrigin, rayDirection)) {
                Bump("GIZMO RAY UNAVAILABLE");
                spdlog::warn(
                    "M1_EXISTING_LIGHT gizmo=REJECT ref={:08X} handle={} reason=SCREEN_RAY_UNAVAILABLE",
                    selectedExistingFormId_, static_cast<unsigned>(handle));
                return;
            }

            gizmoDrag_ = {};
            gizmoDrag_.handle = handle;
            gizmoDrag_.startWorldTranslate = authoritativeTranslate;
            gizmoDrag_.startWorldRotate = authoritativeRotate;
            gizmoDrag_.dragPlanePoint = authoritativeTranslate;
            gizmoDrag_.startScreenX = screenX;
            gizmoDrag_.startScreenY = screenY;

            const auto viewDirection = Normalized(authoritativeTranslate - rayOrigin, rayDirection);
            const auto setupAxisPlane = [&](std::size_t axis) -> bool {
                const auto worldAxis = kWorldAxes[axis];
                const float facing = std::abs(viewDirection.Dot(worldAxis));
                // An axis nearly parallel to the view ray has no stable 2D drag
                // solution. Reject it instead of allowing a tiny cursor motion to
                // explode into a huge world-space delta.
                if (!std::isfinite(facing) || facing > 0.965F) return false;
                const auto normalCandidate = viewDirection - worldAxis * viewDirection.Dot(worldAxis);
                if (normalCandidate.SqrLength() < 1.0e-5F) return false;
                gizmoDrag_.constraintAxis = worldAxis;
                gizmoDrag_.dragPlaneNormal = Normalized(normalCandidate, { 0.0F, 0.0F, 1.0F });
                return true;
            };
            const auto setupWorldPlane = [&](std::size_t a, std::size_t b) -> bool {
                gizmoDrag_.planeAxisA = kWorldAxes[a];
                gizmoDrag_.planeAxisB = kWorldAxes[b];
                const auto normal = gizmoDrag_.planeAxisA.Cross(gizmoDrag_.planeAxisB);
                if (normal.SqrLength() < 1.0e-5F) return false;
                gizmoDrag_.dragPlaneNormal = Normalized(normal, { 0.0F, 0.0F, 1.0F });
                return true;
            };

            bool planeReady = false;
            switch (handle) {
            case ExistingLightGizmoHandle::MoveX: planeReady = setupAxisPlane(0); break;
            case ExistingLightGizmoHandle::MoveY: planeReady = setupAxisPlane(1); break;
            case ExistingLightGizmoHandle::MoveZ: planeReady = setupAxisPlane(2); break;
            case ExistingLightGizmoHandle::MoveXY: planeReady = setupWorldPlane(0, 1); break;
            case ExistingLightGizmoHandle::MoveXZ: planeReady = setupWorldPlane(0, 2); break;
            case ExistingLightGizmoHandle::MoveYZ: planeReady = setupWorldPlane(1, 2); break;
            case ExistingLightGizmoHandle::MoveScreen: {
                // R48N3R1: center-handle fallback must not depend solely on a
                // ray/plane intersection. Build an explicit camera-facing 2D
                // basis in the drag plane so screen motion remains solvable even
                // when the initial ray is numerically parallel/behind the plane.
                gizmoDrag_.dragPlaneNormal = viewDirection;
                RE::NiPoint3 helper = std::abs(viewDirection.z) < 0.90F
                    ? RE::NiPoint3{ 0.0F, 0.0F, 1.0F }
                    : RE::NiPoint3{ 0.0F, 1.0F, 0.0F };
                auto right = helper.Cross(viewDirection);
                if (right.SqrLength() < 1.0e-5F) {
                    helper = { 1.0F, 0.0F, 0.0F };
                    right = helper.Cross(viewDirection);
                }
                gizmoDrag_.planeAxisA = Normalized(right, { 1.0F, 0.0F, 0.0F });
                gizmoDrag_.planeAxisB = Normalized(
                    viewDirection.Cross(gizmoDrag_.planeAxisA),
                    { 0.0F, 0.0F, 1.0F });
                planeReady = FinitePoint(gizmoDrag_.planeAxisA) && FinitePoint(gizmoDrag_.planeAxisB);
                break;
            }
            case ExistingLightGizmoHandle::RotateX:
                gizmoDrag_.constraintAxis = kWorldAxes[0];
                gizmoDrag_.dragPlaneNormal = kWorldAxes[0];
                planeReady = true;
                break;
            case ExistingLightGizmoHandle::RotateY:
                gizmoDrag_.constraintAxis = kWorldAxes[1];
                gizmoDrag_.dragPlaneNormal = kWorldAxes[1];
                planeReady = true;
                break;
            case ExistingLightGizmoHandle::RotateZ:
                gizmoDrag_.constraintAxis = kWorldAxes[2];
                gizmoDrag_.dragPlaneNormal = kWorldAxes[2];
                planeReady = true;
                break;
            default:
                break;
            }

            // R48D continuous transform solver. Axis and plane drags are mapped
            // linearly from cursor delta through the exact projected gizmo axes.
            // This avoids the large perspective gain changes of an absolute
            // ray/plane solve that felt like grid snapping at shallow angles.
            // Match drag gain to the same visible TranslateGizmo extent used by
            // the GPU presentation and projected hit surface.
            gizmoDrag_.screenWorldScale = WorldTranslateGizmoVisibleExtent(light);
            float pivotX{}, pivotY{}, pivotDepth{};
            const bool pivotProjected = ProjectWorld(authoritativeTranslate, pivotX, pivotY, pivotDepth);
            // R45P5U: NiCamera projection Y is bottom-up; cursor Y is top-down.
            // Convert only drag-solver coordinates so marker/UI projection stays unchanged.
            if (pivotProjected)
                pivotY = 1.0F - pivotY;
            if (rotateHandle && pivotProjected) {
                const float dx = (screenX - pivotX) * kEditorPickAspect;
                const float dy = screenY - pivotY;
                const float lenSq = dx * dx + dy * dy;
                if (std::isfinite(lenSq) && lenSq >= 0.000064F) {
                    gizmoDrag_.rotationScreenReady = true;
                    gizmoDrag_.rotationPivotX = pivotX;
                    gizmoDrag_.rotationPivotY = pivotY;
                    gizmoDrag_.rotationStartAngle = std::atan2(dy, dx);
                }
            }
            const auto projectScreenVector = [&](const RE::NiPoint3& worldVector, float& outX, float& outY) -> bool {
                if (!pivotProjected || !FinitePoint(worldVector)) return false;
                float sx{}, sy{}, depth{};
                if (!ProjectWorld(authoritativeTranslate + worldVector * gizmoDrag_.screenWorldScale, sx, sy, depth)) return false;
                sy = 1.0F - sy;
                outX = sx - pivotX;
                outY = sy - pivotY;
                return std::isfinite(outX) && std::isfinite(outY) &&
                    (outX * outX + outY * outY) >= kGizmoMinAxisScreen * kGizmoMinAxisScreen;
            };
            const auto projectScreenAxis = [&](std::size_t axis, float& outX, float& outY) -> bool {
                return projectScreenVector(kWorldAxes[axis], outX, outY);
            };
            switch (handle) {
            case ExistingLightGizmoHandle::MoveX:
                gizmoDrag_.screenLinearReady = projectScreenAxis(0, gizmoDrag_.screenAxisAX, gizmoDrag_.screenAxisAY);
                break;
            case ExistingLightGizmoHandle::MoveY:
                gizmoDrag_.screenLinearReady = projectScreenAxis(1, gizmoDrag_.screenAxisAX, gizmoDrag_.screenAxisAY);
                break;
            case ExistingLightGizmoHandle::MoveZ:
                gizmoDrag_.screenLinearReady = projectScreenAxis(2, gizmoDrag_.screenAxisAX, gizmoDrag_.screenAxisAY);
                break;
            case ExistingLightGizmoHandle::MoveXY:
            case ExistingLightGizmoHandle::MoveXZ:
            case ExistingLightGizmoHandle::MoveYZ: {
                const std::size_t a = handle == ExistingLightGizmoHandle::MoveXY ? 0 : (handle == ExistingLightGizmoHandle::MoveXZ ? 0 : 1);
                const std::size_t b = handle == ExistingLightGizmoHandle::MoveXY ? 1 : (handle == ExistingLightGizmoHandle::MoveXZ ? 2 : 2);
                const bool aReady = projectScreenAxis(a, gizmoDrag_.screenAxisAX, gizmoDrag_.screenAxisAY);
                const bool bReady = projectScreenAxis(b, gizmoDrag_.screenAxisBX, gizmoDrag_.screenAxisBY);
                float testA{}, testB{};
                gizmoDrag_.screenLinearReady = aReady && bReady && Solve2D(
                    gizmoDrag_.screenAxisAX, gizmoDrag_.screenAxisAY,
                    gizmoDrag_.screenAxisBX, gizmoDrag_.screenAxisBY,
                    0.001F, 0.001F, testA, testB);
                break;
            }
            case ExistingLightGizmoHandle::MoveScreen: {
                const bool aReady = projectScreenVector(
                    gizmoDrag_.planeAxisA, gizmoDrag_.screenAxisAX, gizmoDrag_.screenAxisAY);
                const bool bReady = projectScreenVector(
                    gizmoDrag_.planeAxisB, gizmoDrag_.screenAxisBX, gizmoDrag_.screenAxisBY);
                float testA{}, testB{};
                gizmoDrag_.screenLinearReady = aReady && bReady && Solve2D(
                    gizmoDrag_.screenAxisAX, gizmoDrag_.screenAxisAY,
                    gizmoDrag_.screenAxisBX, gizmoDrag_.screenAxisBY,
                    0.001F, 0.001F, testA, testB);
                break;
            }
            default:
                break;
            }

            const bool rayPlaneReady = planeReady && IntersectRayPlane(
                rayOrigin, rayDirection,
                gizmoDrag_.dragPlanePoint, gizmoDrag_.dragPlaneNormal,
                gizmoDrag_.dragStartHit);
            const bool solverReady = rotateHandle ?
                (gizmoDrag_.rotationScreenReady || rayPlaneReady) :
                (gizmoDrag_.screenLinearReady || rayPlaneReady);
            if (!solverReady) {
                gizmoDrag_ = {};
                Bump("GIZMO AXIS DEGENERATE");
                spdlog::info(
                    "M1_EXISTING_LIGHT gizmo=REJECT ref={:08X} handle={} reason=DEGENERATE_VIEW_AXIS",
                    selectedExistingFormId_, static_cast<unsigned>(handle));
                return;
            }

            if (rotateHandle && rayPlaneReady) {
                const auto radial = gizmoDrag_.dragStartHit - gizmoDrag_.dragPlanePoint;
                if (radial.SqrLength() >= 1.0e-4F) {
                    gizmoDrag_.rotationStartVector = Normalized(radial, { 1.0F, 0.0F, 0.0F });
                }
            }

            gizmoDrag_.active = true;
            gizmoDrag_.planeReady = true;
            lease->targetWorldTranslate = gizmoDrag_.startWorldTranslate;
            lease->targetWorldRotate = gizmoDrag_.startWorldRotate;
            Bump("GIZMO DRAG");
            spdlog::info(
                "M1_EXISTING_LIGHT gizmo=BEGIN ref={:08X} handle={} mode={} space=WORLD solver={} procedural=1 screenLinear={} screenAngle={} rayPlane={} screenPlaneFallback={} transformAuthority={} start=({:.2f},{:.2f},{:.2f})",
                selectedExistingFormId_, static_cast<unsigned>(handle),
                rotateHandle ? "ROTATE" : "MOVE",
                rotateHandle ? "RAY_PLANE+SCREEN_ANGLE_FALLBACK" : "SCREEN_PROJECTED_LINEAR+RAY_PLANE_FALLBACK",
                gizmoDrag_.screenLinearReady ? 1 : 0,
                gizmoDrag_.rotationScreenReady ? 1 : 0,
                rayPlaneReady ? 1 : 0,
                handle == ExistingLightGizmoHandle::MoveScreen && gizmoDrag_.screenLinearReady ? 1 : 0,
                lease->transformOverride ? "COMMITTED_LEASE" : "LIVE_NILIGHT",
                gizmoDrag_.startWorldTranslate.x, gizmoDrag_.startWorldTranslate.y, gizmoDrag_.startWorldTranslate.z);
            return;
        }

        if (!gizmoDrag_.active || gizmoDrag_.handle != handle) return;
        (void)UpdateGizmoDrag(screenX, screenY);
        if (phase == ExistingLightGizmoPhase::End) {
            spdlog::info(
                "M1_EXISTING_LIGHT gizmo=END ref={:08X} handle={} solver=RAY_PLANE_OR_SCREEN_ANGLE+LINEAR exactRestoreLease=1",
                selectedExistingFormId_, static_cast<unsigned>(handle));
            gizmoDrag_ = {};
            // R48N7R5: publish the committed live transform immediately after
            // release. The next press must reacquire against exactly the gizmo
            // the user sees, without waiting for a later editor tick.
            SyncWorldGizmoVisual();
            RefreshExistingProjection();
            postDragReacquireArmed_ = false;
            postDragReacquireFormId_ = 0;
            const auto h = static_cast<std::uint8_t>(handle);
            if (gizmoMode_ == ExistingLightGizmoMode::Move && h >= 1U && h <= 3U && gizmoVisible_) {
                postDragReacquireFormId_ = selectedExistingFormId_;
                postDragReacquireArmed_ = true;
                spdlog::info(
                    "M1_EXISTING_LIGHT postDragReacquire=ARMED ref={:08X} handle={} authority=GPU_RENDER_SCREEN_SNAPSHOT_PENDING normalSelection=R5_UNCHANGED",
                    selectedExistingFormId_, static_cast<unsigned>(handle));
            }
            Bump("GIZMO COMMIT");
        }
    }

    bool WorldLightingRuntime::UpdateGizmoDrag(float screenX, float screenY) noexcept
    {
        if (!gizmoDrag_.active || !gizmoDrag_.planeReady || selectedExistingFormId_ == 0) return false;
        auto* lease = EnsureLease(selectedExistingFormId_);
        if (!lease) return false;
        const auto updateIndex = ++gizmoDrag_.updateCount;

        RE::NiPoint3 hit{};
        bool hitReady = false;
        const auto ensureHit = [&]() -> bool {
            if (hitReady) return true;
            RE::NiPoint3 rayOrigin{}, rayDirection{};
            if (!ScreenRay(screenX, screenY, rayOrigin, rayDirection) ||
                !IntersectRayPlane(
                    rayOrigin, rayDirection,
                    gizmoDrag_.dragPlanePoint, gizmoDrag_.dragPlaneNormal,
                    hit)) {
                return false;
            }
            hitReady = true;
            return true;
        };

        const float screenDx = screenX - gizmoDrag_.startScreenX;
        const float screenDy = screenY - gizmoDrag_.startScreenY;
        RE::NiPoint3 translated = gizmoDrag_.startWorldTranslate;
        bool changed = false;

        switch (gizmoDrag_.handle) {
        case ExistingLightGizmoHandle::MoveX:
        case ExistingLightGizmoHandle::MoveY:
        case ExistingLightGizmoHandle::MoveZ: {
            float amount{};
            if (gizmoDrag_.screenLinearReady) {
                const float denom = gizmoDrag_.screenAxisAX * gizmoDrag_.screenAxisAX +
                    gizmoDrag_.screenAxisAY * gizmoDrag_.screenAxisAY;
                if (denom > 1.0e-8F) {
                    const float coefficient =
                        (screenDx * gizmoDrag_.screenAxisAX + screenDy * gizmoDrag_.screenAxisAY) / denom;
                    amount = coefficient * gizmoDrag_.screenWorldScale;
                } else {
                    break;
                }
            } else {
                if (!ensureHit()) break;
                const auto rawDelta = hit - gizmoDrag_.dragStartHit;
                amount = rawDelta.Dot(gizmoDrag_.constraintAxis);
            }
            if (!std::isfinite(amount)) break;
            translated = translated + gizmoDrag_.constraintAxis * amount;
            changed = true;
            break;
        }
        case ExistingLightGizmoHandle::MoveXY:
        case ExistingLightGizmoHandle::MoveXZ:
        case ExistingLightGizmoHandle::MoveYZ: {
            float amountA{}, amountB{};
            if (gizmoDrag_.screenLinearReady) {
                float coefficientA{}, coefficientB{};
                if (!Solve2D(
                        gizmoDrag_.screenAxisAX, gizmoDrag_.screenAxisAY,
                        gizmoDrag_.screenAxisBX, gizmoDrag_.screenAxisBY,
                        screenDx, screenDy, coefficientA, coefficientB)) {
                    break;
                }
                amountA = coefficientA * gizmoDrag_.screenWorldScale;
                amountB = coefficientB * gizmoDrag_.screenWorldScale;
            } else {
                if (!ensureHit()) break;
                const auto rawDelta = hit - gizmoDrag_.dragStartHit;
                amountA = rawDelta.Dot(gizmoDrag_.planeAxisA);
                amountB = rawDelta.Dot(gizmoDrag_.planeAxisB);
            }
            if (!std::isfinite(amountA) || !std::isfinite(amountB)) break;
            translated = translated + gizmoDrag_.planeAxisA * amountA + gizmoDrag_.planeAxisB * amountB;
            changed = true;
            break;
        }
        case ExistingLightGizmoHandle::MoveScreen:
            if (gizmoDrag_.screenLinearReady) {
                float coefficientA{}, coefficientB{};
                if (Solve2D(
                        gizmoDrag_.screenAxisAX, gizmoDrag_.screenAxisAY,
                        gizmoDrag_.screenAxisBX, gizmoDrag_.screenAxisBY,
                        screenDx, screenDy, coefficientA, coefficientB)) {
                    const float amountA = coefficientA * gizmoDrag_.screenWorldScale;
                    const float amountB = coefficientB * gizmoDrag_.screenWorldScale;
                    if (std::isfinite(amountA) && std::isfinite(amountB)) {
                        translated = translated +
                            gizmoDrag_.planeAxisA * amountA + gizmoDrag_.planeAxisB * amountB;
                        changed = true;
                    }
                }
            } else if (ensureHit()) {
                const auto rawDelta = hit - gizmoDrag_.dragStartHit;
                if (FinitePoint(rawDelta)) {
                    translated = translated + rawDelta;
                    changed = true;
                }
            }
            break;
        case ExistingLightGizmoHandle::RotateX:
        case ExistingLightGizmoHandle::RotateY:
        case ExistingLightGizmoHandle::RotateZ: {
            float angle{};
            // R45L11: rotate in the selected world-axis plane whenever that
            // geometric solve is available. The old screen-angle-first path
            // treated oblique X/Y rings like flat circles, making rotation feel
            // nonlinear and difficult to control. Screen angle remains a safe
            // fallback for near-edge-on planes where ray/plane is degenerate.
            const bool planeRotationReady = gizmoDrag_.rotationStartVector.SqrLength() >= 1.0e-4F;
            if (planeRotationReady && ensureHit()) {
                const auto radial = hit - gizmoDrag_.dragPlanePoint;
                if (radial.SqrLength() < 1.0e-5F) break;
                const auto currentVector = Normalized(radial, gizmoDrag_.rotationStartVector);
                const float sinAngle = gizmoDrag_.constraintAxis.Dot(gizmoDrag_.rotationStartVector.Cross(currentVector));
                const float cosAngle = gizmoDrag_.rotationStartVector.Dot(currentVector);
                if (!std::isfinite(sinAngle) || !std::isfinite(cosAngle)) break;
                angle = NormalizeAngle(std::atan2(sinAngle, cosAngle));
            } else if (gizmoDrag_.rotationScreenReady) {
                const float dx = (screenX - gizmoDrag_.rotationPivotX) * kEditorPickAspect;
                const float dy = screenY - gizmoDrag_.rotationPivotY;
                if (dx * dx + dy * dy < 0.000025F) break;
                angle = NormalizeAngle(std::atan2(dy, dx) - gizmoDrag_.rotationStartAngle);
            } else {
                break;
            }
            if (!std::isfinite(angle)) break;
            RE::NiMatrix3 delta;
            if (gizmoDrag_.handle == ExistingLightGizmoHandle::RotateX) delta.SetEulerAnglesXYZ(angle, 0.0F, 0.0F);
            else if (gizmoDrag_.handle == ExistingLightGizmoHandle::RotateY) delta.SetEulerAnglesXYZ(0.0F, angle, 0.0F);
            else delta.SetEulerAnglesXYZ(0.0F, 0.0F, angle);
            lease->targetWorldRotate = delta * gizmoDrag_.startWorldRotate;
            lease->targetWorldTranslate = gizmoDrag_.startWorldTranslate;
            lease->transformOverride = true;
            changed = true;
            break;
        }
        default:
            break;
        }

        if (changed && gizmoDrag_.handle < ExistingLightGizmoHandle::RotateX) {
            lease->targetWorldTranslate = translated;
            lease->targetWorldRotate = gizmoDrag_.startWorldRotate;
            lease->transformOverride = true;
        }
        if (changed) {
            ApplyLease(*lease);
            // One post-lease live transform drives both the gizmo and the owned marker pivot.
            // RefreshExistingProjection synchronizes the marker nodes in this same update.
            SyncWorldGizmoVisual();
            RefreshExistingProjection();
            Bump(gizmoDrag_.handle >= ExistingLightGizmoHandle::RotateX ? "LIGHT ROTATE" : "LIGHT MOVE");

            if (updateIndex == 1U || (updateIndex % 15U) == 0U) {
                auto* liveLight = ResolveExistingLight(selectedExistingFormId_);
                float markerWorldError = -1.0F;
                float markerScreenError = -1.0F;
                if (liveLight) {
                    for (const auto& marker : existingMarkerNodes_) {
                        if (marker.formId != selectedExistingFormId_ || !marker.pivot) continue;
                        markerWorldError = marker.pivot->world.translate.GetDistance(liveLight->world.translate);
                        float lightX{}, lightY{}, lightDepth{}, markerX{}, markerY{}, markerDepth{};
                        if (ProjectWorld(liveLight->world.translate, lightX, lightY, lightDepth) &&
                            ProjectWorld(marker.pivot->world.translate, markerX, markerY, markerDepth)) {
                            markerScreenError = std::sqrt(PickDistanceSq(lightX, lightY, markerX, markerY));
                        }
                        break;
                    }
                }
                const auto livePos = liveLight ? liveLight->world.translate : lease->targetWorldTranslate;
                spdlog::info(
                    "M1_EXISTING_LIGHT gizmo=UPDATE ref={:08X} handle={} update={} changed=1 cursor=({:.5f},{:.5f}) target=({:.2f},{:.2f},{:.2f}) live=({:.2f},{:.2f},{:.2f}) markerWorldError={:.6f} markerScreenError={:.6f} markerAuthority=DEBUGMOD_SCENE_CLONE",
                    selectedExistingFormId_, static_cast<unsigned>(gizmoDrag_.handle), updateIndex,
                    screenX, screenY,
                    lease->targetWorldTranslate.x, lease->targetWorldTranslate.y, lease->targetWorldTranslate.z,
                    livePos.x, livePos.y, livePos.z, markerWorldError, markerScreenError);
            }
        } else if (updateIndex == 1U || (updateIndex % 15U) == 0U) {
            spdlog::info(
                "M1_EXISTING_LIGHT gizmo=UPDATE ref={:08X} handle={} update={} changed=0 cursor=({:.5f},{:.5f}) screenDelta=({:.5f},{:.5f})",
                selectedExistingFormId_, static_cast<unsigned>(gizmoDrag_.handle), updateIndex,
                screenX, screenY, screenDx, screenDy);
        }
        return changed;
    }

    void WorldLightingRuntime::CancelGizmoDrag() noexcept
    {
        if (!gizmoDrag_.active) return;
        gizmoDrag_ = {};
        ++revision_;
    }

    void WorldLightingRuntime::Tick() noexcept
    {
        if (!sessionActive_) return;
        ++tickCounter_;

        if (!cameraLightEnabled_) {
            if (cameraLight_) DestroyCameraLight("DISABLED");
        } else if (EnsureCameraLight() && !UpdateCameraAnchor()) {
            if ((tickCounter_ % 120U) == 0U) {
                spdlog::warn("M1_CAMERA_LIGHT anchor=WAITING live=1 sessionActive=1");
            }
        }

        const double motionSeconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        for (auto& lease : existingLeases_) {
            if (!lease.used) continue;
            ApplyLease(lease);
            ApplyMotion(lease, motionSeconds);
        }
        if (existingEditorEnabled_) {
            UpdateExistingMarkerCameraStability();
            RefreshExistingCandidates(false);
            SyncWorldGizmoVisual();
            RefreshExistingProjection();
        }
    }

    void WorldLightingRuntime::Bump(std::string status)
    {
        if (!status.empty()) status_ = std::move(status);
        ++revision_;
    }

    WorldLightingUiSnapshot WorldLightingRuntime::Snapshot() const
    {
        WorldLightingUiSnapshot out{};
        out.sessionActive = sessionActive_;
        out.cameraLightEnabled = cameraLightEnabled_;
        out.cameraLightLive = cameraLight_ != nullptr;
        out.brightnessPermille = brightnessPermille_;
        out.brightnessPercent = static_cast<std::int32_t>(std::lround(BrightnessFromPermille(brightnessPermille_) * 100.0F));
        out.contrastPermille = contrastPermille_;
        out.radiusPermille = radiusPermille_;
        out.radiusUnits = static_cast<std::int32_t>(std::lround(RadiusFromPermille(radiusPermille_)));
        out.red = red_;
        out.green = green_;
        out.blue = blue_;
        out.huePermille = huePermille_;
        out.saturationPermille = saturationPermille_;

        out.existingEditorEnabled = existingEditorEnabled_;
        out.existingSelectedFormId = selectedExistingFormId_;
        out.gizmoMode = gizmoMode_;
        out.existingMarkerCount = existingCandidateCount_;
        for (std::size_t i = 0; i < out.existingMarkers.size(); ++i) {
            if (i >= existingCandidateCount_) break;
            const auto& candidate = existingCandidates_[i];
            auto& marker = out.existingMarkers[i];
            marker.visible = candidate.formId != 0 && candidate.projectable && candidate.screenX >= 0.0F && candidate.screenX <= 1.0F && candidate.screenY >= 0.0F && candidate.screenY <= 1.0F;
            marker.formId = candidate.formId;
            marker.color = candidate.markerColor;
            marker.screenX = candidate.screenX;
            marker.screenY = candidate.screenY;
            marker.rotatable = candidate.rotatable;
            marker.selected = candidate.formId == selectedExistingFormId_;
        }

        if (selectedExistingFormId_ != 0) {
            out.existingSelected = true;
            auto* ref = ResolveExistingHost(selectedExistingFormId_);
            auto* base = ResolveExistingBase(selectedExistingFormId_);
            auto* light = ResolveExistingLight(selectedExistingFormId_);
            if (ref) {
                out.existingLive = light != nullptr;
                const auto* candidate = FindExistingCandidate(selectedExistingFormId_);
                out.existingRotatable = candidate ? candidate->rotatable : IsRotatableLight(base);
                out.existingType = DetectExistingLightType(
                    selectedExistingFormId_, base, light,
                    candidate ? candidate->source : ExistingLightSource::PlacedLigh);
                char label[160]{};
                const char* name = base ? base->GetFullName() : nullptr;
                if (candidate && candidate->source == ExistingLightSource::CinemaDuplicate) {
                    if (const auto* owned = FindCinemaDuplicate(selectedExistingFormId_);
                        owned && owned->catalogSpawned) {
                        if (!owned->catalogLabel.empty()) {
                            std::snprintf(label, sizeof(label), "NEW: %s", owned->catalogLabel.c_str());
                        } else if (name && *name) {
                            std::snprintf(label, sizeof(label), "NEW: %s", name);
                        } else {
                            std::snprintf(label, sizeof(label), "NEW CINEMA LIGHT");
                        }
                    } else if (name && *name) {
                        std::snprintf(label, sizeof(label), "DUPLICATE: %s", name);
                    } else {
                        std::snprintf(label, sizeof(label), "CINEMA DUPLICATE LIGHT");
                    }
                } else if (candidate && candidate->source == ExistingLightSource::LightPlacer) {
                    if (name && *name) std::snprintf(label, sizeof(label), "LP: %s", name);
                    else std::snprintf(label, sizeof(label), "LIGHT PLACER");
                } else if (name && *name) {
                    std::snprintf(label, sizeof(label), "%s [%08X]", name, selectedExistingFormId_);
                } else {
                    std::snprintf(label, sizeof(label), "LIGHT [%08X]", selectedExistingFormId_);
                }
                out.existingSelectedLabel = label;

                if (const auto* lease = FindLease(selectedExistingFormId_)) {
                    out.existingModified =
                        lease->enabledOverride || lease->brightnessOverride || lease->falloffOverride ||
                        lease->colorOverride || lease->radiusOverride || lease->transformOverride ||
                        lease->motionOverride || FindTypeReplacement(selectedExistingFormId_) != nullptr;
                    out.existingEnabled = lease->enabledOverride ? lease->enabled : (light ? !light->GetAppCulled() : true);
                    out.existingBrightnessPermille = lease->brightnessPermille;
                    out.existingBrightnessPercent = static_cast<std::int32_t>(std::lround(RelativeScaleFromPermille(lease->brightnessPermille) * 100.0F));
                    out.existingFalloffPermille = lease->falloffPermille;
                    out.existingRadiusPermille = lease->radiusPermille;
                    out.existingHuePermille = lease->huePermille;
                    out.existingSaturationPermille = lease->saturationPermille;
                    out.existingMotionMode = lease->motionMode;
                    out.existingMotionSpeedPermille = lease->motionSpeedPermille;
                    out.existingMotionIntensityPermille = lease->motionIntensityPermille;
                    out.existingMotionMovementPermille = lease->motionMovementPermille;
                    out.existingColorRgb = (static_cast<std::uint32_t>(lease->colorRed) << 16U) |
                        (static_cast<std::uint32_t>(lease->colorGreen) << 8U) |
                        static_cast<std::uint32_t>(lease->colorBlue);
                    const float baseRadius = lease->baseline.captured ? std::max(std::abs(lease->baseline.radius.x), kExistingMinimumRadius) : kExistingMinimumRadius;
                    out.existingRadiusUnits = static_cast<std::int32_t>(std::lround(ExistingRadiusFromPermille(baseRadius, lease->radiusPermille)));
                } else if (light) {
                    out.existingEnabled = !light->GetAppCulled();
                    out.existingBrightnessPermille = 500;
                    out.existingBrightnessPercent = 100;
                    out.existingRadiusPermille = 500;
                    out.existingRadiusUnits = static_cast<std::int32_t>(std::lround(std::abs(light->GetLightRuntimeData().radius.x)));
                    if (auto* point = netimmerse_cast<RE::NiPointLight*>(light)) out.existingFalloffPermille = DeriveContrastPermille(point);
                    out.existingMotionMode = DetectBaseMotionMode(base);
                    if (base && out.existingMotionMode != ExistingLightMotionMode::Off) {
                        const float nativeSpeed = std::abs(base->data.flickerPeriodRecip);
                        out.existingMotionSpeedPermille = nativeSpeed > 0.0001F ?
                            std::clamp(static_cast<std::int32_t>(std::lround(nativeSpeed * 10.0F)), 25, 1000) : 500;
                        out.existingMotionIntensityPermille = std::clamp(
                            static_cast<std::int32_t>(std::lround(std::abs(base->data.flickerIntensityAmplitude) * 1000.0F)), 0, 1000);
                        out.existingMotionMovementPermille = std::clamp(
                            static_cast<std::int32_t>(std::lround(std::abs(base->data.flickerMovementAmplitude) / 128.0F * 1000.0F)), 0, 1000);
                    }
                    const auto& d = light->GetLightRuntimeData().diffuse;
                    const float peak = std::max({ std::max(0.0F, d.red), std::max(0.0F, d.green), std::max(0.0F, d.blue) });
                    if (peak > 1.0e-5F) {
                        const auto toByte = [peak](float value) {
                            return static_cast<std::uint8_t>(std::clamp(
                                std::lround(std::max(0.0F, value) / peak * 255.0F), 0L, 255L));
                        };
                        const auto cr = toByte(d.red), cg = toByte(d.green), cb = toByte(d.blue);
                        RgbToHsv(cr, cg, cb, out.existingHuePermille, out.existingSaturationPermille);
                        out.existingColorRgb = (static_cast<std::uint32_t>(cr) << 16U) |
                            (static_cast<std::uint32_t>(cg) << 8U) | static_cast<std::uint32_t>(cb);
                    }
                }
            }
        }

        out.existingInfluenceVisible = existingEditorEnabled_ && out.existingLive && existingInfluenceVisible_;
        out.existingInfluenceColor = existingInfluenceColor_;
        out.existingInfluenceRadiusUnits = existingInfluenceRadiusUnits_;
        out.existingInfluenceRingX = existingInfluenceRingX_;
        out.existingInfluenceRingY = existingInfluenceRingY_;
        out.existingInfluenceRingVisible = existingInfluenceRingVisible_;

        out.gizmoVisible = existingEditorEnabled_ && out.existingLive && gizmoVisible_;
        out.gizmoPivotX = gizmoPivotX_;
        out.gizmoPivotY = gizmoPivotY_;
        out.gizmoAxisX = gizmoAxisX_;
        out.gizmoAxisY = gizmoAxisY_;
        out.gizmoAxisVisible = gizmoAxisVisible_;
        out.gizmoRingX = gizmoRingX_;
        out.gizmoRingY = gizmoRingY_;
        out.gizmoRingVisible = gizmoRingVisible_;

        out.addCatalogReady = addCatalogReady_;
        out.addSourceIndex = addSourceIndex_;
        out.addSourceCount = static_cast<std::uint32_t>(addSources_.size());
        out.addTotalFiltered = static_cast<std::uint32_t>(addFiltered_.size());
        out.addScrollStart = addScrollStart_;
        out.addSelectedVisibleSlot = -1;
        out.addSourceLabel = addSourceIndex_ < addSources_.size() ? addSources_[addSourceIndex_] : "ALL PLUGINS";
        const auto visibleCount = std::min<std::size_t>(
            WorldLightingUiSnapshot::kAddVisibleRows,
            addScrollStart_ < addFiltered_.size() ? addFiltered_.size() - addScrollStart_ : 0U);
        out.addVisibleCount = static_cast<std::uint32_t>(visibleCount);
        for (std::size_t slot = 0; slot < visibleCount; ++slot) {
            const auto filteredIndex = static_cast<std::size_t>(addScrollStart_) + slot;
            const auto catalogIndex = addFiltered_[filteredIndex];
            if (catalogIndex >= addCatalog_.size()) continue;
            const auto& entry = addCatalog_[catalogIndex];
            out.addRowLabels[slot] = entry.label;
            if (static_cast<std::int32_t>(filteredIndex) == addSelectedFilteredIndex_) {
                out.addSelectedVisibleSlot = static_cast<std::int32_t>(slot);
            }
        }
        if (const auto* entry = SelectedAddEntry()) {
            const char* typeName = "OMNI";
            switch (entry->type) {
            case ExistingLightType::OmniShadow: typeName = "OMNI SHADOW"; break;
            case ExistingLightType::Spot: typeName = "SPOT"; break;
            case ExistingLightType::SpotShadow: typeName = "SPOT SHADOW"; break;
            case ExistingLightType::HemiShadow: typeName = "HEMI SHADOW"; break;
            case ExistingLightType::Omni:
            default: break;
            }
            char info[256]{};
            std::snprintf(info, sizeof(info), "%s | %s | %s",
                entry->label.c_str(), entry->plugin.c_str(), typeName);
            out.addSelectedInfo = info;
        }

        out.status = status_;
        out.revision = revision_;
        return out;
    }
}
