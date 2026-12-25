#include "Control/GeneralWorldEditorRuntime.h"
#include "Control/WorldMarkerRuntime.h"
#include "Control/MarkerPlacementPolicy.h"

#include "Skyrim/EditorGizmoRenderer.h"
#include "Input/InputRouter.h"
#include "Skyrim/GeneratedRotateGizmo.h"
#include "Skyrim/GeneratedTranslateGizmo.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>
#include <vector>
#include "RE/N/NiParticleSystem.h"
#include "RE/N/NiPSysData.h"
#include "RE/S/State.h"

namespace Cinema::Control
{
    namespace
    {
        [[nodiscard]] RE::NiAVObject* EditableRoot(const RE::TESObjectREFR* ref) noexcept
        {
            if(!ref) return nullptr;
            // Editor-marker REFR 3D may be invisible or retain a different bound.
            // Picking and gizmo leases must use the exact clone shown by Cinema.
            if(WorldMarkerRuntime::IsMarker(ref)) return WorldMarkerRuntime::GetSingleton().VisualRoot(ref);
            return ref->Get3D();
        }

        constexpr float kHavokWorldScale = 0.0142875F;
        constexpr float kPickRange = 20000.0F;
        constexpr float kPickSkip = 8.0F;
        constexpr float kPi = 3.14159265358979323846F;
        constexpr float kTwoPi = kPi * 2.0F;
        constexpr float kGizmoTargetFactor = 0.085F;
        constexpr float kGizmoTargetMin = 42.0F;
        constexpr float kGizmoTargetMax = 260.0F;
        constexpr float kMinScale = 0.05F;
        constexpr float kMaxScale = 10.0F;

        constexpr std::array<RE::NiPoint3, 3> kAxes{
            RE::NiPoint3{ 1.0F, 0.0F, 0.0F },
            RE::NiPoint3{ 0.0F, 1.0F, 0.0F },
            RE::NiPoint3{ 0.0F, 0.0F, 1.0F }
        };

        [[nodiscard]] bool FinitePoint(const RE::NiPoint3& p) noexcept
        {
            return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        }

        [[nodiscard]] float NormalizeAngle(float angle) noexcept
        {
            if (!std::isfinite(angle)) return 0.0F;
            return std::remainder(angle, kTwoPi);
        }

        template <std::size_t N>
        [[nodiscard]] float GizmoAssetRadius(const std::array<Cinema::Skyrim::GeneratedGizmo::Vertex, N>& vertices) noexcept
        {
            float radiusSq = 1.0F;
            for (const auto& v : vertices) {
                const float r = v.x * v.x + v.y * v.y + v.z * v.z;
                if (std::isfinite(r)) radiusSq = std::max(radiusSq, r);
            }
            return std::sqrt(radiusSq);
        }

        [[nodiscard]] float GizmoSceneScale(const RE::NiPoint3& pivot, float assetRadius) noexcept
        {
            auto* camera = RE::Main::WorldRootCamera();
            const float distance = camera ? camera->world.translate.GetDistance(pivot) : 768.0F;
            const float target = std::clamp(distance * kGizmoTargetFactor, kGizmoTargetMin, kGizmoTargetMax);
            return std::clamp(target / std::max(assetRadius, 1.0F), 0.02F, 64.0F);
        }

        [[nodiscard]] bool Solve2D(
            float ax, float ay, float bx, float by,
            float dx, float dy, float& outA, float& outB) noexcept
        {
            const float det = ax * by - ay * bx;
            if (!std::isfinite(det) || std::abs(det) < 1.0e-8F) return false;
            outA = (dx * by - dy * bx) / det;
            outB = (ax * dy - ay * dx) / det;
            return std::isfinite(outA) && std::isfinite(outB);
        }

        [[nodiscard]] std::string Lower(std::string value)
        {
            std::transform(value.begin(), value.end(), value.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return value;
        }

        [[nodiscard]] bool HasLiveAnimation(RE::NiAVObject* root) noexcept
        {
            if (!root) return false;
            if (root->GetControllers()) return true;
            if (auto* node = root->AsNode())
                for (auto& child : node->GetChildren())
                    if (child && HasLiveAnimation(child.get())) return true;
            return false;
        }

        [[nodiscard]] std::uint32_t PendingCollisionResets(RE::NiAVObject* root) noexcept
        {
            if (!root) return 0;
            std::uint32_t count = 0;
            if (auto* collision = root->collisionObject.get())
                if (auto* bhk = collision->AsBhkNiCollisionObject();
                    bhk && bhk->flags.any(RE::bhkNiCollisionObject::Flag::kReset)) ++count;
            if (auto* node = root->AsNode())
                for (auto& child : node->GetChildren())
                    if (child) count += PendingCollisionResets(child.get());
            return count;
        }

        [[nodiscard]] float FrameError(const RE::NiTransform& a, const RE::NiTransform& b) noexcept
        {
            if (!FinitePoint(a.translate) || !FinitePoint(b.translate) || !std::isfinite(a.scale) || !std::isfinite(b.scale))
                return std::numeric_limits<float>::infinity();
            float error = std::max(a.translate.GetDistance(b.translate), std::abs(a.scale - b.scale));
            for (unsigned r = 0; r < 3; ++r)
                for (unsigned c = 0; c < 3; ++c) {
                    if (!std::isfinite(a.rotate.entry[r][c]) || !std::isfinite(b.rotate.entry[r][c]))
                        return std::numeric_limits<float>::infinity();
                    error = std::max(error, std::abs(a.rotate.entry[r][c] - b.rotate.entry[r][c]));
                }
            return std::isfinite(error) ? error : std::numeric_limits<float>::infinity();
        }

        struct VisualCenterStats final
        {
            std::uint32_t meshLeaves{}, boundLeaves{}, particlesExcluded{};
        };

        void GatherVisualBounds(RE::NiAVObject* object, const RE::NiTransform& rootInverse,
            GeneralWorldEditorPolicy::VisualBounds<RE::NiPoint3>& bounds, VisualCenterStats& stats) noexcept
        {
            if (!object || object->GetAppCulled()) return;
            if (auto* geometry = object->AsGeometry()) {
                if (netimmerse_cast<RE::NiParticleSystem*>(geometry) || geometry->GetType().any(
                        RE::BSGeometry::Type::kParticles, RE::BSGeometry::Type::kStripParticles,
                        RE::BSGeometry::Type::kParticleShaderDynamicTriShape)) {
                    ++stats.particlesExcluded;
                    return;
                }
                const auto localToRoot = rootInverse * geometry->world;
                if (!std::isfinite(localToRoot.scale) || std::abs(localToRoot.scale) < 1.0e-8F) return;
                const auto& data = geometry->GetGeometryRuntimeData();
                auto* shape = geometry->AsTriShape();
                auto* buffer = data.rendererData;
                const auto stride = buffer ? GeneralWorldEditorPolicy::SSEVertexStride(
                    std::bit_cast<std::uint64_t>(buffer->vertexDesc)) : 0U;
                bool readable = shape && buffer && buffer->rawVertexData && buffer->rawIndexData &&
                    !data.skinInstance && stride != 0U;
                GeneralWorldEditorPolicy::VisualBounds<RE::NiPoint3> leaf{};
                if (readable) {
                    const auto& counts = shape->GetTrishapeRuntimeData();
                    readable = counts.vertexCount != 0 && counts.triangleCount != 0;
                    for (std::size_t i = 0; readable && i < static_cast<std::size_t>(counts.triangleCount) * 3U; ++i) {
                        RE::NiPoint3 vertex{};
                        readable = GeneralWorldEditorPolicy::ReadFloatPosition(buffer->rawVertexData,
                            counts.vertexCount, stride, buffer->rawIndexData[i], vertex) && leaf.Add(localToRoot * vertex);
                    }
                }
                if (readable && bounds.Merge(leaf)) ++stats.meshLeaves;
                else {
                    // Retained buffers are optional; leaf model bounds remain
                    // in model coordinates. Never use aggregate worldBound here.
                    const auto& model = geometry->GetModelData().modelBound;
                    if (bounds.AddModelBound(localToRoot, model.center, model.radius)) ++stats.boundLeaves;
                }
                return;
            }
            if (auto* node = object->AsNode())
                for (auto& child : node->GetChildren())
                    if (child) GatherVisualBounds(child.get(), rootInverse, bounds, stats);
        }

        struct WorldParticleFrame final
        {
            RE::NiPointer<RE::NiParticleSystem> system;
            RE::NiPointer<RE::NiPSysData> data;
            RE::NiTransform beforeWorld{};
        };

        void CaptureWorldParticleFrames(RE::NiAVObject* object, std::vector<WorldParticleFrame>& frames)
        {
            if (!object) return;
            if (auto* system = netimmerse_cast<RE::NiParticleSystem*>(object); system && system->isWorldspace) {
                auto* data = netimmerse_cast<RE::NiPSysData*>(system->particleData.get());
                if (data && std::none_of(frames.begin(), frames.end(), [&](const auto& frame) { return frame.data.get() == data; })) {
                    WorldParticleFrame frame{};
                    frame.system.reset(system); frame.data.reset(data); frame.beforeWorld = system->world;
                    frames.push_back(std::move(frame));
                }
            }
            if (auto* node = object->AsNode())
                for (auto& child : node->GetChildren())
                    if (child) CaptureWorldParticleFrames(child.get(), frames);
        }

        struct RenderPlacementStats final
        {
            std::uint32_t nodes{}, particleSystems{}, particles{}, skippedParticleSystems{};
            float historyBefore{}, historyAfter{};
        };

        void SettleSceneRenderHistory(RE::NiAVObject* object, RenderPlacementStats& stats) noexcept
        {
            if (!object) return;
            ++stats.nodes;
            stats.historyBefore = std::max(stats.historyBefore, FrameError(object->world, object->previousWorld));
            GeneralWorldEditorPolicy::SettleRenderHistory(*object);
            stats.historyAfter = std::max(stats.historyAfter, FrameError(object->world, object->previousWorld));
            if (auto* node = object->AsNode())
                for (auto& child : node->GetChildren())
                    if (child) SettleSceneRenderHistory(child.get(), stats);
        }

        [[nodiscard]] RenderPlacementStats FinalizeRenderPlacement(RE::NiAVObject* root,
            const RE::NiTransform& beforeRoot, const std::vector<WorldParticleFrame>& particles) noexcept
        {
            RenderPlacementStats stats{};
            const bool validRoot = std::isfinite(beforeRoot.scale) && std::abs(beforeRoot.scale) >= 1.0e-8F;
            for (const auto& frame : particles) {
                auto* system = frame.system.get(); auto* data = frame.data.get();
                ++stats.particleSystems;
                if (!validRoot || system->particleData.get() != data ||
                    !std::isfinite(system->world.scale) || std::abs(system->world.scale) < 1.0e-8F) {
                    ++stats.skippedParticleSystems; continue;
                }
                // Convert old particle coordinates -> old world -> edited world
                // -> current particle coordinates. This avoids scaling twice when
                // native world-space PSys uses identity rotation/translation.
                const auto mapping = GeneralWorldEditorPolicy::ParticlePlacementMapping(
                    beforeRoot, root->world, frame.beforeWorld, system->world);
                std::uint32_t moved{};
                if (!GeneralWorldEditorPolicy::TransportParticlePool(*data, mapping, moved)) {
                    ++stats.skippedParticleSystems; continue;
                }
                stats.particles += moved;
                system->GetModelData().modelBound = data->bound;
                system->UpdateWorldBound();
            }
            // Refresh aggregate/ancestor bounds without advancing controller or
            // particle simulation time in an extra UpdateSystem/Update call.
            if (!particles.empty()) {
                const auto refresh = [](auto&& self, RE::NiAVObject* object) -> void {
                    if (auto* node = object->AsNode())
                        for (auto& child : node->GetChildren()) if (child) self(self, child.get());
                    object->UpdateWorldBound();
                };
                refresh(refresh, root);
                for (auto* parent = root->parent; parent; parent = parent->parent) parent->UpdateWorldBound();
            }
            SettleSceneRenderHistory(root, stats);
            return stats;
        }

        struct ScenePick final
        {
            float mesh{ std::numeric_limits<float>::max() };
            float bound{ std::numeric_limits<float>::max() };
            bool containsCollisionPoint{};
            std::uint32_t leaves{}, readableMeshes{}, triangleHits{}, insideBoundsRejected{}, missingCpuBuffers{};
        };

        template <class View>
        void PickLiveGeometry(RE::NiAVObject* object, const RE::NiPoint3& origin,
            const RE::NiPoint3& direction, const View& view, float screenX, float screenY,
            ScenePick& pick, const RE::NiPoint3* collisionPoint = nullptr) noexcept
        {
            if (!object || object->GetAppCulled()) return;
            if (auto* geometry = object->AsGeometry()) {
                ++pick.leaves;
                const auto& model = geometry->GetModelData().modelBound;
                const auto center = geometry->world * model.center;
                const float radius = std::abs(geometry->world.scale) * model.radius;
                if (collisionPoint && FinitePoint(center) && std::isfinite(radius) && radius > 0 &&
                    collisionPoint->GetDistance(center) <= radius + 2.0F) pick.containsCollisionPoint = true;
                float entry{}, leave{};
                if (!GeneralWorldEditorPolicy::RaySphere(origin, direction, center, radius, entry, leave) || entry > kPickRange) return;
                const auto approximate = [&] {
                    const bool centerNearCursor = entry == 0 && GeneralWorldEditorPolicy::ProjectedCenterNearCursor(
                        center, view.projection, view.viewport, view.pixelWidth, view.pixelHeight,
                        screenX, screenY, GeneralWorldEditorPolicy::kAcquirePixels);
                    if (entry == 0 && !centerNearCursor) ++pick.insideBoundsRejected;
                    float depth{};
                    if (GeneralWorldEditorPolicy::ApproximatePickDistance(origin, direction, center, entry, centerNearCursor, depth))
                        pick.bound = std::min(pick.bound, depth);
                };
                const auto& data = geometry->GetGeometryRuntimeData();
                auto* shape = geometry->AsTriShape();
                auto* buffer = data.rendererData;
                const auto stride = buffer ? GeneralWorldEditorPolicy::SSEVertexStride(
                    std::bit_cast<std::uint64_t>(buffer->vertexDesc)) : 0U;
                if (!buffer || !buffer->rawVertexData || !buffer->rawIndexData) ++pick.missingCpuBuffers;
                const bool readable = shape && buffer && buffer->rawVertexData && buffer->rawIndexData &&
                    !data.skinInstance && stride != 0U &&
                    std::isfinite(geometry->world.scale) && std::abs(geometry->world.scale) >= 1.0e-6F;
                if (!readable) {
                    // Retained CPU triangles are optional; this fallback is explicitly
                    // approximate and uses this leaf's current transform, never REFR rest.
                    approximate();
                    return;
                }
                const auto& counts = shape->GetTrishapeRuntimeData();
                if (!counts.vertexCount || !counts.triangleCount) {
                    approximate();
                    return;
                }
                ++pick.readableMeshes;
                const auto inverse = geometry->world.Invert();
                const auto localOrigin = inverse * origin;
                const auto localDirection = geometry->world.rotate.Transpose() * direction / geometry->world.scale;
                bool malformed = false;
                for (std::size_t triangle = 0; triangle < counts.triangleCount; ++triangle) {
                    RE::NiPoint3 a{}, b{}, c{};
                    const auto* index = buffer->rawIndexData + triangle * 3U;
                    if (!GeneralWorldEditorPolicy::ReadFloatPosition(buffer->rawVertexData, counts.vertexCount, stride, index[0], a) ||
                        !GeneralWorldEditorPolicy::ReadFloatPosition(buffer->rawVertexData, counts.vertexCount, stride, index[1], b) ||
                        !GeneralWorldEditorPolicy::ReadFloatPosition(buffer->rawVertexData, counts.vertexCount, stride, index[2], c)) {
                        malformed = true; continue;
                    }
                    float hit{};
                    if (GeneralWorldEditorPolicy::RayTriangle(localOrigin, localDirection, a, b, c, hit) && hit <= kPickRange) {
                        ++pick.triangleHits;
                        pick.mesh = std::min(pick.mesh, hit);
                    }
                }
                if (malformed) approximate();
                return;
            }
            if (auto* node = object->AsNode())
                for (auto& child : node->GetChildren())
                    if (child) PickLiveGeometry(child.get(), origin, direction, view, screenX, screenY, pick, collisionPoint);
        }
    }

    GeneralWorldEditorRuntime& GeneralWorldEditorRuntime::GetSingleton() noexcept
    {
        static GeneralWorldEditorRuntime singleton;
        return singleton;
    }

    void GeneralWorldEditorRuntime::BeginSession() noexcept
    {
        if (sessionActive_) return;
        sessionActive_ = true;
        editorEnabled_ = false;
        markerOnly_ = false;
        selectedFormId_ = 0;
        selectedCategory_ = WorldObjectCategory::None;
        tool_ = WorldObjectTool::Move;
        leases_.fill(ObjectLease{});
        history_.Clear();
        drag_ = {};
        tickCounter_ = 0;
        visualPivot_ = {};
        Bump("WORLD OBJECTS READY");
        spdlog::info("M1_GENERAL_WORLD state=SESSION_BEGIN restorePolicy=EXACT_SESSION_BASELINE history=TRANSACTIONAL");
    }

    void GeneralWorldEditorRuntime::Release() noexcept
    {
        if (!sessionActive_) return;
        FinishDrag(false);
        RestoreAll();
        ClearGizmo();
        editorEnabled_ = false;
        markerOnly_ = false;
        selectedFormId_ = 0;
        selectedCategory_ = WorldObjectCategory::None;
        sessionActive_ = false;
        visualPivot_ = {};
        Bump("WORLD OBJECTS IDLE");
        spdlog::info("M1_GENERAL_WORLD state=SESSION_END historyCleared=1");
    }

    void GeneralWorldEditorRuntime::Tick(bool interactive) noexcept
    {
        if (!sessionActive_) return;
        ++tickCounter_;
        // The generic world gizmo slot is shared with Existing Lighting.
        // When OBJECTS is off, GWE owns nothing and must not erase another editor's gizmo.
        if (!editorEnabled_) return;
        auto* ui = RE::UI::GetSingleton();
        if (!interactive || (ui && ui->IsMenuOpen("Console"))) {
            SuspendInteraction();
            return;
        }
        if (selectedFormId_ == 0) {
            ClearGizmo();
            return;
        }
        auto* ref = Resolve(selectedFormId_);
        if (!IsEligible(ref)) {
            ClearSelection("SELECTED_REFERENCE_UNLOADED");
            return;
        }
        // Mutations are applied transactionally at drag/update/reset/history time.
        // Do not hammer Update3DPosition/MoveHavok every frame for an idle selection.
        PublishGizmo();
    }

    void GeneralWorldEditorRuntime::SetMarkerOnly(bool enabled) noexcept
    {
        if(markerOnly_==enabled) return;
        FinishDrag(false);markerOnly_=enabled;
        if(enabled && !WorldMarkerRuntime::IsMarker(Resolve(selectedFormId_))) ClearSelection("MARKER_FILTER");
    }
    void GeneralWorldEditorRuntime::SelectReference(RE::TESObjectREFR* ref) noexcept
    {if(sessionActive_ && editorEnabled_) Select(ref);}
    void GeneralWorldEditorRuntime::DeselectMarker() noexcept
    {if(WorldMarkerRuntime::IsMarker(Resolve(selectedFormId_))) ClearSelection("MARKERS_HIDDEN");}
    void GeneralWorldEditorRuntime::ForgetReference(std::uint32_t id) noexcept
    {
        if(drag_.active && drag_.formId==id) FinishDrag(false);
        if(selectedFormId_==id) ClearSelection("SESSION_MARKER_RETIRED");
        for(auto& lease:leases_) if(lease.used && lease.formId==id) lease={};
        history_.Erase(id);
    }

    void GeneralWorldEditorRuntime::ToggleEditor() noexcept
    {
        SetEditorEnabled(!editorEnabled_);
    }

    void GeneralWorldEditorRuntime::SetEditorEnabled(bool enabled) noexcept
    {
        if (!sessionActive_ || enabled == editorEnabled_) return;
        FinishDrag(false);
        editorEnabled_ = enabled;
        if (!enabled) {
            ClearGizmo();
            Bump("WORLD OBJECTS OFF");
        } else {
            Bump(selectedFormId_ ? "WORLD OBJECTS ON" : "CLICK A WORLD OBJECT");
            PublishGizmo();
        }
        spdlog::info("M1_GENERAL_WORLD editor={} selected={:08X}", enabled ? 1 : 0, selectedFormId_);
    }

    void GeneralWorldEditorRuntime::SuspendInteraction() noexcept
    {
        FinishDrag(false);
        ClearGizmo();
    }

    void GeneralWorldEditorRuntime::SetTool(WorldObjectTool tool) noexcept
    {
        if (!sessionActive_ || !editorEnabled_ || static_cast<std::uint8_t>(tool) > 2U) return;
        FinishDrag(false);
        tool_ = tool;
        PublishGizmo();
        switch (tool_) {
        case WorldObjectTool::Move: Bump("MOVE"); break;
        case WorldObjectTool::Rotate: Bump("ROTATE"); break;
        case WorldObjectTool::Scale: Bump("SCALE (UNIFORM)"); break;
        }
    }

    RE::TESObjectREFR* GeneralWorldEditorRuntime::Resolve(std::uint32_t formId) noexcept
    {
        return formId ? RE::TESForm::LookupByID<RE::TESObjectREFR>(formId) : nullptr;
    }

    WorldObjectCategory GeneralWorldEditorRuntime::Classify(const RE::TESObjectREFR* ref) noexcept
    {
        if (!ref) return WorldObjectCategory::None;
        auto* base = ref->GetBaseObject();
        if (!base) return WorldObjectCategory::None;

        switch (base->GetFormType()) {
        case RE::FormType::Static: {
            auto* stat = base->As<RE::TESObjectSTAT>();
            const char* model = stat ? stat->GetModel() : nullptr;
            const std::string path = Lower(model ? std::string(model) : std::string{});
            if (path.find("marker") != std::string::npos || path.find("editormarker") != std::string::npos)
                return WorldObjectCategory::Marker;
            if (path.find("architecture\\") != std::string::npos || path.find("architecture/") != std::string::npos)
                return WorldObjectCategory::Architecture;
            return WorldObjectCategory::Static;
        }
        case RE::FormType::MovableStatic:
            return WorldObjectCategory::MovableStatic;
        case RE::FormType::StaticCollection:
            return WorldObjectCategory::Static;
        case RE::FormType::Furniture:
            return WorldObjectCategory::Furniture;
        case RE::FormType::AnimatedObject:
            return WorldObjectCategory::AnimatedObject;
        case RE::FormType::Activator:
        case RE::FormType::TalkingActivator:
            // A shrine/interactive prop does not need an animation controller
            // to be a placed, editable ACTI. Animation only labels its category.
            return HasLiveAnimation(ref->Get3D()) ? WorldObjectCategory::AnimatedObject : WorldObjectCategory::Activator;
        case RE::FormType::Tree:
            return WorldObjectCategory::Tree;
        default:
            return WorldObjectCategory::None;
        }
    }

    bool GeneralWorldEditorRuntime::IsEligible(const RE::TESObjectREFR* ref) noexcept
    {
        if (!ref || !EditableRoot(ref) || (ref->IsDisabled() && !WorldMarkerRuntime::IsMarker(ref)) || ref->IsMarkedForDeletion() ||
            !ref->GetParentCell() || !ref->GetParentCell()->IsAttached()) return false;
        if (ref->As<RE::Actor>()) return false;
        return Classify(ref) != WorldObjectCategory::None;
    }

    const char* GeneralWorldEditorRuntime::CategoryName(WorldObjectCategory category) noexcept
    {
        switch (category) {
        case WorldObjectCategory::Static: return "STATIC";
        case WorldObjectCategory::Architecture: return "ARCHITECTURE";
        case WorldObjectCategory::Furniture: return "FURNITURE";
        case WorldObjectCategory::AnimatedObject: return "ANIM OBJECT";
        case WorldObjectCategory::Tree: return "TREE";
        case WorldObjectCategory::Marker: return "MARKER";
        case WorldObjectCategory::MovableStatic: return "MOVABLE STATIC";
        case WorldObjectCategory::Activator: return "ACTIVATOR";
        default: return "NONE";
        }
    }

    GeneralWorldEditorRuntime::ObjectTransform GeneralWorldEditorRuntime::CaptureTransform(RE::TESObjectREFR* ref) noexcept
    {
        ObjectTransform out{};
        if (!ref) return out;
        out.position = ref->GetPosition();
        out.angle = ref->GetAngle();
        out.scale = ref->GetScale();
        if (!std::isfinite(out.scale) || out.scale <= 0.0F) out.scale = 1.0F;
        // Preserve the authored raw field verbatim. Skyrim may use 0 as the
        // implicit 1.0 sentinel; converting that to 100 would not be an exact restore.
        out.rawScale = ref->GetReferenceRuntimeData().refScale;
        return out;
    }

    bool GeneralWorldEditorRuntime::SameTransform(const ObjectTransform& a, const ObjectTransform& b) noexcept
    {
        return FinitePoint(a.position) && FinitePoint(b.position) &&
            FinitePoint(a.angle) && FinitePoint(b.angle) &&
            a.position.GetDistance(b.position) <= 0.01F && a.rawScale == b.rawScale &&
            std::abs(a.scale - b.scale) <= 0.0001F &&
            GeneralWorldEditorPolicy::WrappedDistance(a.angle.x, b.angle.x) <= 0.0001F &&
            GeneralWorldEditorPolicy::WrappedDistance(a.angle.y, b.angle.y) <= 0.0001F &&
            GeneralWorldEditorPolicy::WrappedDistance(a.angle.z, b.angle.z) <= 0.0001F;
    }

    bool GeneralWorldEditorRuntime::ApplyTransform(ObjectLease& lease, const ObjectTransform& transform, bool restoring) noexcept
    {
        auto held = lease.handle.get();
        auto* ref = held.get();
        if (!ref || ref != Resolve(lease.formId) || !ref->GetBaseObject() ||
            ref->GetBaseObject()->GetFormID() != lease.baseId || ref->IsMarkedForDeletion() ||
            (!restoring && !IsEligible(ref)) || !FinitePoint(transform.position) ||
            !FinitePoint(transform.angle) || !std::isfinite(transform.scale) || transform.scale <= 0.0F) {
            Bump("OBJECT UNAVAILABLE - HISTORY KEPT");
            return false;
        }
        const auto live = CaptureTransform(ref);
        if (!SameTransform(live, lease.current)) {
            Bump("OBJECT CHANGED EXTERNALLY - EDIT STOPPED");
            spdlog::warn("M1_GENERAL_WORLD write=REJECT ref={:08X} reason=FOREIGN_TRANSFORM", lease.formId);
            return false;
        }
        if (EditableRoot(ref) && EditableRoot(ref) != lease.root.get()) {
            Bump("OBJECT 3D CHANGED - EDIT STOPPED");
            spdlog::warn("M1_GENERAL_WORLD write=REJECT ref={:08X} reason=REPRESENTATION_CHANGED", lease.formId);
            return false;
        }
        if (SameTransform(live, transform) && !restoring) return true;
        std::vector<WorldParticleFrame> particleFrames;
        RE::NiTransform beforeRoot{};
        if (auto* root = ref->Get3D()) {
            beforeRoot = root->world;
            CaptureWorldParticleFrames(root, particleFrames);
        }
        ref->data.location = transform.position;
        ref->data.angle = transform.angle;
        // Preserve the implicit-zero default scale sentinel on exact baseline restore.
        ref->GetReferenceRuntimeData().refScale = transform.rawScale;
        if(WorldMarkerRuntime::IsMarker(ref)) {
            const bool synchronized=WorldMarkerRuntime::GetSingleton().SyncReference(ref);
            if(!synchronized && !restoring) {
                ref->data.location=live.position;ref->data.angle=live.angle;
                ref->GetReferenceRuntimeData().refScale=live.rawScale;
                (void)WorldMarkerRuntime::GetSingleton().SyncReference(ref);
                Bump("MARKER DISPLAY NOT READY - EDIT RETAINED");return false;
            }
            lease.current=CaptureTransform(ref);lease.modified=!SameTransform(lease.current,lease.baseline);
            ++revision_;
            if(restoring || !SameTransform(live,lease.current)) spdlog::info(
                "M1_GENERAL_WORLD marker={} ref={:08X} visualSync={} position=({:.3f},{:.3f},{:.3f}) heading={:.5f} reference3DWrite=0 baseWrite=0",
                restoring?"RESTORE":"EDIT",lease.formId,synchronized?1:0,lease.current.position.x,
                lease.current.position.y,lease.current.position.z,lease.current.angle.z);
            return true;
        }
        if (ref->Get3D() && !ref->IsDisabled()) {
            // First establish placement without collision consumption. Native
            // Update3DPosition(false) uses kDisableCollision for this first pass.
            ref->Update3DPosition(false);
            if (auto* root = ref->Get3D()) {
                root->local.scale = transform.scale * lease.rootScaleFactor;
                if (SameTransform(transform, lease.baseline)) root->local = lease.baselineLocal;
                const auto expectedWorld = root->parent ? root->parent->world * root->local : root->local;
                RE::NiUpdateData update{};
                // R45W4: match SE MoveTo's RESET -> full UPDATE order. The full
                // update also refreshes parent bounds; DownwardPass alone does not.
                GeneralWorldEditorPolicy::FlushPlacement(
                    [&] { ref->MoveHavok(true); },
                    [&] { root->Update(update); });
                const auto render = FinalizeRenderPlacement(root, beforeRoot, particleFrames);
                const float worldError = FrameError(root->world, expectedWorld);
                const auto pending = PendingCollisionResets(root);
                if (restoring || !lease.modified) spdlog::info(
                    "M1_GENERAL_WORLD sync={} ref={:08X} order=RESET_THEN_FULL_UPDATE worldError={:.6f} pendingCollisionResets={} rootIdentity=LEASED",
                    restoring ? "RESTORE" : "FIRST_EDIT", lease.formId, worldError, pending);
                if (restoring || !lease.modified || render.skippedParticleSystems) spdlog::info(
                    "M1_GENERAL_WORLD render={} ref={:08X} nodes={} historyErrorBefore={:.6f} historyErrorAfter={:.6f} worldParticleSystems={} transportedParticles={} skippedParticleSystems={} simulationTimeAdvance=0 history=SETTLED_AFTER_PLACEMENT",
                    restoring ? "RESTORE" : "FIRST_EDIT", lease.formId, render.nodes,
                    render.historyBefore, render.historyAfter, render.particleSystems, render.particles, render.skippedParticleSystems);
                if (worldError > 0.02F) {
                    lease.current = CaptureTransform(ref);
                    // A failed 3D write still owns a dirty scene, even if REFR
                    // fields already equal baseline. Keep it eligible for rollback.
                    lease.modified = true;
                    Bump("OBJECT 3D DID NOT ACCEPT TRANSFORM");
                    spdlog::warn("M1_GENERAL_WORLD sync=REJECT ref={:08X} reason=ROOT_WORLD_MISMATCH error={:.6f}", lease.formId, worldError);
                    return false;
                }
            }
        }
        if (restoring && (!ref->Get3D() || ref->IsDisabled())) spdlog::info(
            "M1_GENERAL_WORLD sync=RESTORE_DATA_ONLY ref={:08X} rootAvailable=0", lease.formId);
        if(WorldMarkerRuntime::IsMarker(ref)) (void)WorldMarkerRuntime::GetSingleton().SyncReference(ref);
        lease.current = CaptureTransform(ref);
        lease.modified = !SameTransform(lease.current, lease.baseline);
        ++revision_;
        return true;
    }

    GeneralWorldEditorRuntime::ObjectLease* GeneralWorldEditorRuntime::FindLease(std::uint32_t formId) noexcept
    {
        for (auto& lease : leases_)
            if (lease.used && lease.formId == formId) return &lease;
        return nullptr;
    }

    const GeneralWorldEditorRuntime::ObjectLease* GeneralWorldEditorRuntime::FindLease(std::uint32_t formId) const noexcept
    {
        for (const auto& lease : leases_)
            if (lease.used && lease.formId == formId) return &lease;
        return nullptr;
    }

    GeneralWorldEditorRuntime::ObjectLease* GeneralWorldEditorRuntime::EnsureLease(RE::TESObjectREFR* ref) noexcept
    {
        if (!ref) return nullptr;
        if (auto* lease = FindLease(ref->GetFormID())) return lease;
        for (auto& lease : leases_) {
            if (lease.used) continue;
            lease = {};
            lease.used = true;
            lease.formId = ref->GetFormID();
            lease.handle = ref->GetHandle();
            lease.baseId = ref->GetBaseObject()->GetFormID();
            lease.baseline = CaptureTransform(ref);
            lease.current = lease.baseline;
            if (auto* root = EditableRoot(ref)) {
                lease.root.reset(root);
                lease.baselineLocal = root->local;
                lease.rootScaleFactor = root->local.scale / lease.baseline.scale;
            }
            return &lease;
        }
        Bump("WORLD OBJECT LEASE LIMIT");
        return nullptr;
    }

    void GeneralWorldEditorRuntime::RestoreAll() noexcept
    {
        std::uint32_t restored = 0U, skipped = 0U;
        for (auto& lease : leases_) {
            if (!lease.used || !lease.modified) continue;
            if (ApplyTransform(lease, lease.baseline, true)) ++restored; else ++skipped;
        }
        leases_.fill(ObjectLease{});
        history_.Clear();
        spdlog::info("M1_GENERAL_WORLD restore={} restored={} skipped={} foreignWrites=PRESERVED verification=REFERENCE_AND_AVAILABLE_ROOT_WORLD collisionOrder=RESET_THEN_FULL_UPDATE",
            skipped ? "PARTIAL" : "COMPLETE", restored, skipped);
    }

    void GeneralWorldEditorRuntime::Select(RE::TESObjectREFR* ref) noexcept
    {
        if (!IsEligible(ref)) return;
        FinishDrag(false);
        selectedFormId_ = ref->GetFormID();
        selectedCategory_ = Classify(ref);
        visualPivot_ = {};
        const auto live = CaptureTransform(ref);
        PublishGizmo();
        Bump(std::string("SELECTED ") + CategoryName(selectedCategory_));
        spdlog::info("M1_GENERAL_WORLD select={:08X} category={} base={:08X} baseType={} livePos=({:.2f},{:.2f},{:.2f}) scale={:.3f} transformWrite=0 leaseCapture=ON_FIRST_EDIT",
            selectedFormId_, CategoryName(selectedCategory_), ref->GetBaseObject()->GetFormID(),
            RE::FormTypeToString(ref->GetBaseObject()->GetFormType()), live.position.x, live.position.y, live.position.z, live.scale);
    }

    void GeneralWorldEditorRuntime::ClearSelection(const char* reason) noexcept
    {
        FinishDrag(true);
        selectedFormId_ = 0;
        selectedCategory_ = WorldObjectCategory::None;
        ClearGizmo();
        visualPivot_ = {};
        Bump("CLICK A WORLD OBJECT");
        spdlog::info("M1_GENERAL_WORLD selection=CLEAR reason={}", reason ? reason : "UNKNOWN");
    }

    bool GeneralWorldEditorRuntime::ScreenRay(
        float screenX, float screenY,
        RE::NiPoint3& origin, RE::NiPoint3& direction, PickProjection& view) const noexcept
    {
        std::array<double, 16> inverse{};
        if (selectedFormId_ && pickFrame_.projectionReady &&
            GeneralWorldEditorPolicy::InvertProjection(pickFrame_.projection, inverse)) {
            view.projection = pickFrame_.projection; view.viewport = pickFrame_.viewport;
            view.pixelWidth = pickFrame_.pixelWidth; view.pixelHeight = pickFrame_.pixelHeight;
            return GeneralWorldEditorPolicy::PresentedRay(inverse, view.viewport,
                view.pixelWidth, view.pixelHeight, screenX, screenY, origin, direction);
        }
        auto* camera = RE::Main::WorldRootCamera();
        if (!camera) return false;
        for (unsigned r = 0; r < 4; ++r)
            for (unsigned c = 0; c < 4; ++c)
                view.projection[c * 4 + r] = camera->GetRuntimeData().worldToCam[r][c];
        // Before an object gizmo exists, keep the native normalized ray and use
        // the actual render dimensions for the containing-bound pixel gate.
        if (const auto* state = RE::BSGraphics::State::GetSingleton(); state && state->screenWidth > 1 && state->screenHeight > 1) {
            view.pixelWidth = static_cast<float>(state->screenWidth);
            view.pixelHeight = static_cast<float>(state->screenHeight);
            view.viewport = { 0, 0, view.pixelWidth, view.pixelHeight };
        }
        return GeneralWorldEditorPolicy::InvertProjection(view.projection, inverse) &&
            GeneralWorldEditorPolicy::PresentedRay(inverse, view.viewport, view.pixelWidth, view.pixelHeight,
                screenX, screenY, origin, direction);
    }

    std::uint32_t GeneralWorldEditorRuntime::PickMarkerFormIdAtNormalized(float x,float y) noexcept
    {
        auto* ref=PickReference(x,y,true);
        return WorldMarkerRuntime::IsMarker(ref)?ref->GetFormID():0;
    }
    std::uint32_t GeneralWorldEditorRuntime::PickTravelFormIdAtNormalized(float x,float y,std::uint32_t kind) noexcept
    {
        if(kind<2||kind>4)return 0;
        auto* ref=PickReference(x,y,false,kind);
        return ref?ref->GetFormID():0;
    }
    RE::TESObjectREFR* GeneralWorldEditorRuntime::PickReference(float screenX, float screenY,bool markersOnly,std::uint32_t travelKind) noexcept
    {
        const bool onlyMarkers=travelKind==0&&(markersOnly||markerOnly_);
        RE::NiPoint3 rayOrigin{}, rayDirection{};
        const auto eligible=[&](RE::TESObjectREFR* ref) {
            if(travelKind) {
                if(!ref||!ref->Get3D()||ref->IsDisabled()||ref->IsDeleted()||
                    ref->IsMarkedForDeletion()||!ref->GetParentCell()||!ref->GetParentCell()->IsAttached()||
                    !ref->GetBaseObject())return false;
                const auto type=ref->GetBaseObject()->GetFormType();
                return (travelKind==2&&type==RE::FormType::Furniture)||
                    (travelKind==3&&type==RE::FormType::Door)||
                    (travelKind==4&&(type==RE::FormType::Activator||type==RE::FormType::TalkingActivator));
            }
            return IsEligible(ref) && (!onlyMarkers || WorldMarkerRuntime::IsMarker(ref));
        };
        PickProjection view{};
        if (!ScreenRay(screenX, screenY, rayOrigin, rayDirection, view)) return nullptr;
        RE::TESObjectREFR* best = nullptr;
        float bestDistance = kPickRange;
        const char* authority = "NONE";
        bool bestRenderSurface = false;
        ScenePick totals{};
        std::uint32_t staleCollisions = 0, scanned = 0;

        // Physics remains useful where retained render vertices are unavailable.
        // An edited reference must agree with its current 3D, not merely its FormID.
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        auto* bhkWorld = cell ? cell->GetbhkWorld() : nullptr;
        auto* world = !onlyMarkers && bhkWorld ? bhkWorld->GetWorld1() : nullptr;
        float travelled = 0.0F;
        for (std::uint32_t pass = 0; world && pass < 16 && travelled < kPickRange - 1.0F; ++pass) {
            const auto from = rayOrigin + rayDirection * travelled;
            const auto to = rayOrigin + rayDirection * kPickRange;
            RE::hkpWorldRayCastInput input{};
            input.from = RE::hkVector4(from.x * kHavokWorldScale, from.y * kHavokWorldScale, from.z * kHavokWorldScale, 1.0F);
            input.to = RE::hkVector4(to.x * kHavokWorldScale, to.y * kHavokWorldScale, to.z * kHavokWorldScale, 1.0F);
            RE::hkpWorldRayCastOutput output{};
            output.Reset();
            world->CastRay(input, output);
            if (!output.HasHit()) break;
            const float remaining = kPickRange - travelled;
            const float hitDistance = travelled + remaining * std::clamp(output.hitFraction, 0.0F, 1.0F);
            auto* ref = output.rootCollidable ? RE::TESHavokUtilities::FindCollidableRef(*output.rootCollidable) : nullptr;
            if (eligible(ref)) {
                bool accepted = true;
                if (const auto* lease = FindLease(ref->GetFormID()); lease && lease->modified) {
                    ScenePick visual{};
                    const auto hitPoint = rayOrigin + rayDirection * hitDistance;
                    PickLiveGeometry(EditableRoot(ref), rayOrigin, rayDirection, view, screenX, screenY, visual, &hitPoint);
                    accepted = visual.containsCollisionPoint;
                    if (!accepted) ++staleCollisions;
                }
                if (accepted) {
                    best = ref; bestDistance = hitDistance; authority = "HAVOK_CURRENT_3D";
                    break;
                }
            }
            travelled = hitDistance + kPickSkip;
        }

        // Match Lighting's attached-cell discovery, evaluated only on a press.
        // No per-frame reference scan, proxy spawn or reference reconstruction.
        RE::TESObjectREFR* approximateBound = nullptr;
        const auto* collisionRef = best;
        float approximateDistance = kPickRange;
        const auto visit = [&](RE::TESObjectREFR* ref) {
            ++scanned;
            if (!eligible(ref)) return;
            auto* root = travelKind?ref->Get3D():EditableRoot(ref);
            if(!root)return;
            const auto* lease = FindLease(ref->GetFormID());
            float entry{}, leave{};
            // Edited roots may retain a fixed aggregate bound. Test their leaf
            // model bounds below using live world transforms instead.
            if ((!lease || !lease->modified) && std::isfinite(root->worldBound.radius) && root->worldBound.radius > 0 &&
                !GeneralWorldEditorPolicy::RaySphere(rayOrigin, rayDirection,
                    root->worldBound.center, root->worldBound.radius, entry, leave)) return;
            ScenePick hit{};
            PickLiveGeometry(root, rayOrigin, rayDirection, view, screenX, screenY, hit);
            totals.leaves += hit.leaves; totals.readableMeshes += hit.readableMeshes;
            totals.triangleHits += hit.triangleHits; totals.insideBoundsRejected += hit.insideBoundsRejected;
            totals.missingCpuBuffers += hit.missingCpuBuffers;
            if (hit.mesh < bestDistance) {
                best = ref; bestDistance = hit.mesh; authority = "LIVE_RENDER_MESH";
                bestRenderSurface = true;
            }
            // A precise hit on this reference wins over its approximate bounds.
            // Keep fallback candidates independent of cell iteration order.
            if (hit.mesh < kPickRange || ref == collisionRef) return;
            // No category priority: TREE/MSTT/edited references cannot steal a
            // precise render hit. Rank optional bounds by positive center depth,
            // with deterministic ties, rather than a broad sphere's entry edge.
            if (hit.bound < approximateDistance || (approximateBound && hit.bound == approximateDistance &&
                ref->GetFormID() < approximateBound->GetFormID())) {
                approximateBound = ref; approximateDistance = hit.bound;
            }
        };
        const auto visitCell = [&](RE::TESObjectCELL* attached) {
            if (!attached || !attached->IsAttached()) return;
            attached->ForEachReference([&](RE::TESObjectREFR* ref) {
                if(!WorldMarkerRuntime::IsMarker(ref)) visit(ref);
                return RE::BSContainer::ForEachResult::kContinue;
            });
        };
        if (auto* tes = RE::TES::GetSingleton(); tes && !onlyMarkers) {
            if (tes->interiorCell) visitCell(tes->interiorCell);
            else if (tes->gridCells) {
                const auto length = tes->gridCells->length;
                for (std::uint32_t x = 0; x < length; ++x)
                    for (std::uint32_t y = 0; y < length; ++y)
                        visitCell(tes->gridCells->GetCell(x, y));
            }
            if (tes->worldSpace) visitCell(tes->worldSpace->GetSkyCell());
        }
        // Session leases survive selection changes and never depend on cell-list
        // iteration order or a reference's original position for reacquisition.
        for (const auto& lease : leases_)
            if (lease.used) if (auto held = lease.handle.get(); held && !WorldMarkerRuntime::IsMarker(held.get())) visit(held.get());
        std::uint32_t markerVisualCandidates{};
        WorldMarkerRuntime::GetSingleton().ForEachVisibleReference([&](RE::TESObjectREFR* ref) {
            ++markerVisualCandidates;visit(ref);
        });
        if(onlyMarkers) spdlog::info(
            "M1_WORLD_MARKER pick=VIEWPORT visibleCandidates={} geometryLeaves={} readableMeshes={} triangleHits={} nativeReference3DPick=0 cellScan=0",
            markerVisualCandidates,totals.leaves,totals.readableMeshes,totals.triangleHits);
        if (approximateBound && GeneralWorldEditorPolicy::PreferApproximatePick(
            approximateDistance, bestDistance, bestRenderSurface)) {
            best = approximateBound; bestDistance = approximateDistance; authority = "LIVE_GEOMETRY_BOUND";
        }
        spdlog::info("M1_GENERAL_WORLD pointer=PRESS target={} ref={:08X} distance={:.2f} category={} authority={} scanned={} staleCollisionRejected={} leaves={} readableMeshes={} triangleHits={} insideBoundsRejected={} missingCpuBuffers={} boundsDepth=CENTER insideGatePixels=20 categoryBias=0 vertexLayout=SSE_FLOAT4 activatorAnimationRequired=0 scan=PRESS_ONLY",
            best ? "REFERENCE" : "MISS", best ? best->GetFormID() : 0U, bestDistance,
            best ? CategoryName(Classify(best)) : "NONE", authority, scanned, staleCollisions,
            totals.leaves, totals.readableMeshes, totals.triangleHits, totals.insideBoundsRejected, totals.missingCpuBuffers);
        return best;
    }

    GeneralWorldEditorRuntime::GizmoHandle GeneralWorldEditorRuntime::PickGizmo(float screenX, float screenY) noexcept
    {
        pickFrame_ = {};
        (void)Cinema::Skyrim::EditorGizmoRenderer::GetSingleton().PickWorldTechnicalGizmo(
            screenX, screenY, selectedFormId_, pickFrame_);
        return pickFrame_.valid ? static_cast<GizmoHandle>(pickFrame_.handle) : GizmoHandle::None;
    }

    bool GeneralWorldEditorRuntime::BeginDrag(GizmoHandle handle, float screenX, float screenY) noexcept
    {
        auto* ref = Resolve(selectedFormId_);
        if (!IsEligible(ref) || !pickFrame_.valid || handle == GizmoHandle::None || handle == GizmoHandle::ScaleUniform || tool_ == WorldObjectTool::Scale) return false;
        if(WorldMarkerRuntime::IsMarker(ref) && tool_==WorldObjectTool::Rotate && handle!=GizmoHandle::RotateZ) return false;
        DragState begin{};
        begin.handle = handle;
        begin.formId = selectedFormId_;
        begin.start = CaptureTransform(ref);
        begin.worldPivot = { pickFrame_.worldPivot[0], pickFrame_.worldPivot[1], pickFrame_.worldPivot[2] };
        if (!FinitePoint(begin.worldPivot)) return false;
        begin.startScreenX = screenX; begin.startScreenY = screenY;
        begin.pivotScreenX = pickFrame_.pivotX; begin.pivotScreenY = pickFrame_.pivotY;
        begin.worldExtent = pickFrame_.worldExtent;
        begin.pixelWidth = pickFrame_.pixelWidth; begin.pixelHeight = pickFrame_.pixelHeight;
        for (std::size_t i = 0; i < kAxes.size(); ++i) {
            begin.axisScreenX[i] = (pickFrame_.axisX[i] - pickFrame_.pivotX) * begin.pixelWidth;
            begin.axisScreenY[i] = (pickFrame_.axisY[i] - pickFrame_.pivotY) * begin.pixelHeight;
            begin.axisScreenValid[i] = pickFrame_.axisVisible[i] && GeneralWorldEditorPolicy::UsableAxis(
                pickFrame_.axisX[i] - pickFrame_.pivotX, pickFrame_.axisY[i] - pickFrame_.pivotY,
                begin.pixelWidth, begin.pixelHeight);
        }
        const auto h = static_cast<std::uint8_t>(handle);
        bool ready = true;
        if (h >= 1U && h <= 3U) ready = begin.axisScreenValid[h - 1U];
        else if (h >= 4U && h <= 6U) {
            const std::size_t a = h == 6U ? 1U : 0U, b = h == 4U ? 1U : 2U;
            ready = begin.axisScreenValid[a] && begin.axisScreenValid[b] && GeneralWorldEditorPolicy::UsablePlane(
                begin.axisScreenX[a], begin.axisScreenY[a], begin.axisScreenX[b], begin.axisScreenY[b]);
        }
        const float dx = (screenX - begin.pivotScreenX) * begin.pixelWidth;
        const float dy = (screenY - begin.pivotScreenY) * begin.pixelHeight;
        begin.startAngle = std::atan2(dy, dx);
        begin.startRadius = std::hypot(dx, dy);
        if (h >= 7U && h <= 9U) {
            // R45W3: solve the picked world ring like working Lighting, using
            // the exact presented projection and pivot frozen for this gesture.
            begin.rotationAxis = kAxes[h - 7U];
            begin.rotationViewport = pickFrame_.viewport;
            RE::NiPoint3 origin{}, direction{};
            begin.rotationPlaneReady = GeneralWorldEditorPolicy::InvertProjection(
                pickFrame_.projection, begin.rotationInverseProjection) &&
                GeneralWorldEditorPolicy::PresentedRay(begin.rotationInverseProjection,
                    begin.rotationViewport, begin.pixelWidth, begin.pixelHeight,
                    screenX, screenY, origin, direction) &&
                GeneralWorldEditorPolicy::RingVector(origin, direction,
                    begin.worldPivot, begin.rotationAxis, begin.rotationStartVector);
            ready = begin.rotationPlaneReady || begin.startRadius >= 8.0F;
        }
        if (!ready || !std::isfinite(begin.worldExtent) || begin.worldExtent <= 0) {
            Bump("GIZMO AXIS FACING CAMERA - USE ANOTHER AXIS");
            spdlog::info("M1_GENERAL_WORLD gesture=REJECT ref={:08X} handle={} reason=DEGENERATE_VIEW_AXIS", selectedFormId_, h);
            return false;
        }
        begin.active = true;
        drag_ = begin;
        Cinema::Input::InputRouter::GetSingleton().SetWorldObjectDragActive(true);
        Bump("DRAG WORLD OBJECT");
        spdlog::info("M1_GENERAL_WORLD gesture=BEGIN_PIVOT ref={:08X} handle={} pivotAuthority=FROZEN_PRESENTED_VISUAL_CENTER pivot=({:.3f},{:.3f},{:.3f}) originOffset={:.3f}",
            selectedFormId_, h, begin.worldPivot.x, begin.worldPivot.y, begin.worldPivot.z,
            begin.start.position.GetDistance(begin.worldPivot));
        if (h >= 7U && h <= 9U) spdlog::info(
            "M1_GENERAL_WORLD gesture=BEGIN ref={:08X} handle={} space=WORLD rotationSolver={} rotationAuthority=DELTA_MATRIX_START_REFERENCE projection=FROZEN_PRESENTED_FRAME continuousAngle=1",
            selectedFormId_, h, begin.rotationPlaneReady ? "WORLD_RING_PLANE" : "SCREEN_ANGLE_FALLBACK");
        return true;
    }

    void GeneralWorldEditorRuntime::UpdateDrag(float screenX, float screenY) noexcept
    {
        if (!drag_.active || drag_.slider || drag_.formId != selectedFormId_) return;
        auto* ref = Resolve(drag_.formId);
        if (!IsEligible(ref)) { FinishDrag(true); return; }

        ObjectTransform target = drag_.start;
        const float dx = (screenX - drag_.startScreenX) * drag_.pixelWidth;
        const float dy = (screenY - drag_.startScreenY) * drag_.pixelHeight;

        const auto axisAmount = [&](std::size_t axis, float& amount) {
            if (axis >= 3 || !drag_.axisScreenValid[axis]) return false;
            const float ax = drag_.axisScreenX[axis];
            const float ay = drag_.axisScreenY[axis];
            const float denom = ax * ax + ay * ay;
            if (denom < 1.0e-8F) return false;
            amount = ((dx * ax + dy * ay) / denom) * drag_.worldExtent;
            return std::isfinite(amount);
        };

        bool changed = false;
        switch (drag_.handle) {
        case GizmoHandle::MoveX:
        case GizmoHandle::MoveY:
        case GizmoHandle::MoveZ: {
            const std::size_t axis = static_cast<std::size_t>(drag_.handle) - static_cast<std::size_t>(GizmoHandle::MoveX);
            float amount{};
            if (axisAmount(axis, amount)) {
                target.position = target.position + kAxes[axis] * amount;
                changed = true;
            }
            break;
        }
        case GizmoHandle::MoveXY:
        case GizmoHandle::MoveXZ:
        case GizmoHandle::MoveYZ: {
            std::size_t a = 0, b = 1;
            if (drag_.handle == GizmoHandle::MoveXZ) { a = 0; b = 2; }
            else if (drag_.handle == GizmoHandle::MoveYZ) { a = 1; b = 2; }
            if (drag_.axisScreenValid[a] && drag_.axisScreenValid[b]) {
                float ca{}, cb{};
                if (Solve2D(
                        drag_.axisScreenX[a], drag_.axisScreenY[a],
                        drag_.axisScreenX[b], drag_.axisScreenY[b],
                        dx, dy, ca, cb)) {
                    target.position = target.position + kAxes[a] * (ca * drag_.worldExtent) + kAxes[b] * (cb * drag_.worldExtent);
                    changed = true;
                }
            }
            break;
        }
        case GizmoHandle::RotateX:
        case GizmoHandle::RotateY:
        case GizmoHandle::RotateZ: {
            float wrapped{};
            if (drag_.rotationPlaneReady) {
                RE::NiPoint3 origin{}, direction{}, radial{};
                if (!GeneralWorldEditorPolicy::PresentedRay(drag_.rotationInverseProjection,
                        drag_.rotationViewport, drag_.pixelWidth, drag_.pixelHeight,
                        screenX, screenY, origin, direction) ||
                    !GeneralWorldEditorPolicy::RingVector(origin, direction,
                        drag_.worldPivot, drag_.rotationAxis, radial) ||
                    !GeneralWorldEditorPolicy::RingAngle(drag_.rotationAxis,
                        drag_.rotationStartVector, radial, wrapped)) break;
            } else {
                const float rx = (screenX - drag_.pivotScreenX) * drag_.pixelWidth;
                const float ry = (screenY - drag_.pivotScreenY) * drag_.pixelHeight;
                if (rx * rx + ry * ry < 64.0F) break;
                wrapped = NormalizeAngle(std::atan2(ry, rx) - drag_.startAngle);
            }
            // Solver choice stays fixed during the gesture; failed intersections
            // skip that update rather than jumping to a different angle origin.
            float angle{};
            if (!drag_.rotation.Observe(wrapped, angle)) break;
            const auto axis = static_cast<unsigned>(drag_.handle) - static_cast<unsigned>(GizmoHandle::RotateX);
            if(WorldMarkerRuntime::IsMarker(ref)) {
                changed=MarkerPlacementPolicy::RotateHeading(drag_.start.angle,axis,angle,target.angle);
                target.position=drag_.start.position;
            } else {
                changed = GeneralWorldEditorPolicy::RotateWorldEuler<RE::NiMatrix3>(
                    drag_.start.angle, axis, angle, target.angle) &&
                    GeneralWorldEditorPolicy::RotateOriginAroundPivot<RE::NiMatrix3>(
                        drag_.start.position, drag_.worldPivot, axis, angle, target.position);
            }
            break;
        }
        default:
            break;
        }

        if (!changed || SameTransform(CaptureTransform(ref), target)) return;
        if (!FindLease(drag_.formId) && !SameTransform(CaptureTransform(ref), drag_.start)) {
            FinishDrag(true);
            Bump("OBJECT CHANGED DURING GESTURE - EDIT STOPPED");
            return;
        }
        auto* lease = EnsureLease(ref);
        if (!lease || !ApplyTransform(*lease, target)) {
            // A writer can fail after mutating REFR/3D. Roll back that first
            // failed motion too, rather than relying on a previous good motion.
            if (lease) drag_.changed = lease->modified || !SameTransform(drag_.start, lease->current);
            FinishDrag(true); return;
        }
        drag_.changed = !SameTransform(drag_.start, lease->current);
        PublishGizmo();
        ++revision_;
    }

    void GeneralWorldEditorRuntime::EndDrag(float screenX, float screenY) noexcept
    {
        if (!drag_.active) return;
        UpdateDrag(screenX, screenY);
        FinishDrag(false);
    }

    void GeneralWorldEditorRuntime::FinishDrag(bool cancel) noexcept
    {
        if (!drag_.active) return;
        const auto ended = drag_;
        drag_ = {};
        Cinema::Input::InputRouter::GetSingleton().SetWorldObjectDragActive(false);
        auto* lease = FindLease(ended.formId);
        if (lease && ended.changed) {
            if (cancel) (void)ApplyTransform(*lease, ended.start, true);
            else {
                auto* live = Resolve(ended.formId);
                if (live && SameTransform(CaptureTransform(live), lease->current))
                    PushHistory(ended.formId, ended.start, lease->current);
            }
        }
        PublishGizmo();
        Bump(cancel ? "TRANSFORM CANCELLED" : "TRANSFORM COMMIT");
        if (lease && ended.changed) spdlog::info(
            "M1_GENERAL_WORLD transform={} ref={:08X} tool={} pos=({:.2f},{:.2f},{:.2f}) angle=({:.4f},{:.4f},{:.4f}) scale={:.3f} authority=PRESENTED_FRAME undo={}",
            cancel ? "CANCEL" : "COMMIT", ended.formId, static_cast<unsigned>(tool_),
            lease->current.position.x, lease->current.position.y, lease->current.position.z,
            lease->current.angle.x, lease->current.angle.y, lease->current.angle.z,
            lease->current.scale, history_.UndoDepth());
        if (lease && ended.changed) if (auto* ref = Resolve(ended.formId); IsEligible(ref)) {
            auto expectedCenter = ended.worldPivot;
            const auto handle = static_cast<std::uint8_t>(ended.handle);
            if (!cancel && handle >= 1U && handle <= 6U)
                expectedCenter = expectedCenter + (lease->current.position - ended.start.position);
            const auto center = GizmoPivot(ref);
            spdlog::info("M1_GENERAL_WORLD pivot=READBACK ref={:08X} phase={} center=({:.3f},{:.3f},{:.3f}) expected=({:.3f},{:.3f},{:.3f}) centerError={:.6f} originCompensation=ROTATE_AND_SCALE",
                ended.formId, cancel ? "CANCEL" : "COMMIT", center.x, center.y, center.z,
                expectedCenter.x, expectedCenter.y, expectedCenter.z, center.GetDistance(expectedCenter));
        }
    }

    void GeneralWorldEditorRuntime::PointerInput(WorldObjectPointerPhase phase, float screenX, float screenY) noexcept
    {
        if (drag_.active && drag_.slider) return; // GFx alone owns this slider gesture.

        if (!sessionActive_ || !editorEnabled_ || !std::isfinite(screenX) || !std::isfinite(screenY)) return;
        screenX = std::clamp(screenX, 0.0F, 1.0F);
        screenY = std::clamp(screenY, 0.0F, 1.0F);

        if (phase == WorldObjectPointerPhase::Move) {
            if (drag_.active) UpdateDrag(screenX, screenY);
            return;
        }
        if (phase == WorldObjectPointerPhase::Release) {
            if (drag_.active) EndDrag(screenX, screenY);
            return;
        }

        if (selectedFormId_ != 0) {
            const auto handle = PickGizmo(screenX, screenY);
            if (handle != GizmoHandle::None) {
                if (BeginDrag(handle, screenX, screenY)) spdlog::info(
                    "M1_GENERAL_WORLD pointer=PRESS target=GIZMO ref={:08X} handle={} authority=PRESENTED_FRAME acquirePixels=20 cameraInput=HOLD",
                    selectedFormId_, static_cast<unsigned>(handle));
                return;
            }
            if (!pickFrame_.projectionReady || pickFrame_.protectedZone) {
                Bump(pickFrame_.projectionReady ? "CLICK GIZMO HANDLE" : "WAIT FOR GIZMO FRAME");
                spdlog::info("M1_GENERAL_WORLD pointer=PROTECTED ref={:08X} projectionReady={} objectReselect=BLOCKED", selectedFormId_, pickFrame_.projectionReady);
                return;
            }
        }

        if (auto* ref = PickReference(screenX, screenY)) {
            Select(ref);
        } else {
            Bump("NO EDITABLE WORLD OBJECT");
        }
    }

    void GeneralWorldEditorRuntime::PushHistory(std::uint32_t formId,
        const ObjectTransform& before, const ObjectTransform& after) noexcept
    {
        (void)history_.Push(formId, before, after, !SameTransform(before, after));
    }

    void GeneralWorldEditorRuntime::ScaleSlider(WorldObjectPointerPhase phase, std::int32_t permille, std::uint32_t expectedFormId) noexcept
    {
        if (!sessionActive_ || !editorEnabled_ ||  tool_ != WorldObjectTool::Scale ||
            selectedFormId_ != expectedFormId || permille < 0 || permille > 1000) return;
        auto* ui = RE::UI::GetSingleton();
        if (ui && ui->IsMenuOpen("Console")) return;
        auto* ref = Resolve(expectedFormId);
        if (!IsEligible(ref)) return;
        if (phase == WorldObjectPointerPhase::Press) {
            FinishDrag(false);
            drag_ = {}; drag_.active = drag_.slider = true;
            drag_.handle = GizmoHandle::ScaleUniform; drag_.formId = expectedFormId;
            drag_.start = CaptureTransform(ref); drag_.worldPivot = GizmoPivot(ref);
            
            Cinema::Input::InputRouter::GetSingleton().SetWorldObjectDragActive(true);
            spdlog::info("M1_GENERAL_WORLD scaleSlider=BEGIN ref={:08X} rawScale={} transaction=ONE_GESTURE gizmo=NONE", expectedFormId, drag_.start.rawScale);
        }
        if (!drag_.active || !drag_.slider || drag_.formId != expectedFormId) return;
        
        auto target = drag_.start;
        target.rawScale = GeneralWorldEditorPolicy::UniformScaleRaw(permille);
        target.scale = static_cast<float>(target.rawScale) / 100.0F;
        if (!GeneralWorldEditorPolicy::ScaleOriginAroundPivot(drag_.start.position,
                drag_.worldPivot, drag_.start.scale, target.scale, target.position)) { FinishDrag(true); return; }
        if (!SameTransform(CaptureTransform(ref), target)) {
            if (!FindLease(expectedFormId) && !SameTransform(CaptureTransform(ref), drag_.start)) { FinishDrag(true); return; }
            auto* lease = EnsureLease(ref);
            if (!lease || !ApplyTransform(*lease, target)) {
                if (lease) drag_.changed = lease->modified || !SameTransform(drag_.start, lease->current);
                FinishDrag(true); return;
            }
        }
        if (const auto* lease = FindLease(expectedFormId)) drag_.changed = !SameTransform(drag_.start, lease->current);
        ++revision_;
        if (phase == WorldObjectPointerPhase::Release) FinishDrag(false);
    }

    void GeneralWorldEditorRuntime::ResetSelected() noexcept
    {
        if (!editorEnabled_) return;
        FinishDrag(false);
        auto* lease = FindLease(selectedFormId_);
        if (!lease) { Bump("OBJECT HAS NO EDIT"); return; }
        const auto before = lease->current;
        if (!ApplyTransform(*lease, lease->baseline)) return;
        PushHistory(selectedFormId_, before, lease->current);
        PublishGizmo();
        Bump("RESET TO SESSION BASELINE");
    }

    void GeneralWorldEditorRuntime::Undo() noexcept
    {
        if (!editorEnabled_) return;
        FinishDrag(false);
        const auto* item = history_.UndoEntry();
        if (!item) { Bump("UNDO EMPTY"); return; }
        const auto entry = *item;
        auto* lease = FindLease(entry.formId);
        if (!lease || !ApplyTransform(*lease, entry.before)) return;
        history_.CommitUndo();
        selectedFormId_ = entry.formId;
        selectedCategory_ = Classify(Resolve(entry.formId));
        PublishGizmo();
        Bump("UNDO");
        spdlog::info("M1_GENERAL_WORLD history=UNDO ref={:08X} undo={}", entry.formId, history_.UndoDepth());
    }

    void GeneralWorldEditorRuntime::Redo() noexcept
    {
        if (!editorEnabled_) return;
        FinishDrag(false);
        const auto* item = history_.RedoEntry();
        if (!item) { Bump("REDO EMPTY"); return; }
        const auto entry = *item;
        auto* lease = FindLease(entry.formId);
        if (!lease || !ApplyTransform(*lease, entry.after)) return;
        history_.CommitRedo();
        selectedFormId_ = entry.formId;
        selectedCategory_ = Classify(Resolve(entry.formId));
        PublishGizmo();
        Bump("REDO");
        spdlog::info("M1_GENERAL_WORLD history=REDO ref={:08X} undo={}", entry.formId, history_.UndoDepth());
    }

    RE::NiPoint3 GeneralWorldEditorRuntime::GizmoPivot(RE::TESObjectREFR* ref) noexcept
    {
        if(WorldMarkerRuntime::IsMarker(ref)) return ref->GetPosition();
        auto* root = EditableRoot(ref);
        if (visualPivot_.formId != ref->GetFormID() || visualPivot_.root.get() != root) {
            visualPivot_ = {};
            visualPivot_.formId = ref->GetFormID();
            visualPivot_.root.reset(root);
            VisualCenterStats stats{};
            GeneralWorldEditorPolicy::VisualBounds<RE::NiPoint3> bounds{};
            if (root && std::isfinite(root->world.scale) && std::abs(root->world.scale) >= 1.0e-8F) {
                GatherVisualBounds(root, root->world.Invert(), bounds, stats);
                visualPivot_.fromGeometry = bounds.Center(visualPivot_.localCenter);
            }
            const auto candidate = visualPivot_.fromGeometry ? root->world * visualPivot_.localCenter : ref->GetPosition();
            if (!FinitePoint(candidate)) visualPivot_.fromGeometry = false;
            const auto center = visualPivot_.fromGeometry ? candidate : ref->GetPosition();
            const auto origin = ref->GetPosition();
            spdlog::info("M1_GENERAL_WORLD pivot=CAPTURE ref={:08X} authority={} localCenter=({:.3f},{:.3f},{:.3f}) worldCenter=({:.3f},{:.3f},{:.3f}) origin=({:.3f},{:.3f},{:.3f}) originOffset={:.3f} meshLeaves={} boundLeaves={} particlesExcluded={} cache=ROOT_LOCAL rebuild=SELECTION_OR_ROOT_CHANGE transformWrite=0",
                ref->GetFormID(), visualPivot_.fromGeometry ? (stats.boundLeaves ? "VISUAL_GEOMETRY_BOUNDS" : "VISUAL_MESH_BOUNDS") : "REFERENCE_ORIGIN",
                visualPivot_.localCenter.x, visualPivot_.localCenter.y, visualPivot_.localCenter.z,
                center.x, center.y, center.z, origin.x, origin.y, origin.z, origin.GetDistance(center),
                stats.meshLeaves, stats.boundLeaves, stats.particlesExcluded);
        }
        // Root-local caching follows every accepted placement without rescanning
        // vertices each tick or letting emitted world-space particles move it.
        const auto center = visualPivot_.fromGeometry ? root->world * visualPivot_.localCenter : ref->GetPosition();
        return FinitePoint(center) ? center : ref->GetPosition();
    }

    void GeneralWorldEditorRuntime::PublishGizmo() noexcept
    {
        if (tool_ == WorldObjectTool::Scale) { ClearGizmo(); return; }
        if (!sessionActive_ || !editorEnabled_ || selectedFormId_ == 0) {
            ClearGizmo();
            return;
        }
        auto* ref = Resolve(selectedFormId_);
        if (!IsEligible(ref)) {
            ClearGizmo();
            return;
        }

        const auto pivot = GizmoPivot(ref);
        float assetRadius = 1.0F;
        Cinema::Skyrim::EditorGizmoMode mode = Cinema::Skyrim::EditorGizmoMode::Move;
        if (tool_ == WorldObjectTool::Move) {
            assetRadius = GizmoAssetRadius(Cinema::Skyrim::GeneratedGizmo::Translate);
            mode = Cinema::Skyrim::EditorGizmoMode::Move;
        } else if (tool_ == WorldObjectTool::Rotate) {
            assetRadius = GizmoAssetRadius(Cinema::Skyrim::GeneratedGizmo::Rotate);
            mode = WorldMarkerRuntime::IsMarker(ref) ? Cinema::Skyrim::EditorGizmoMode::Yaw : Cinema::Skyrim::EditorGizmoMode::Rotate;
        } else {
            ClearGizmo(); return;
        }

        Cinema::Skyrim::EditorGizmoTransform transform{};
        transform.x = pivot.x;
        transform.y = pivot.y;
        transform.z = pivot.z;
        transform.scale = GizmoSceneScale(pivot, assetRadius);
        Cinema::Skyrim::EditorGizmoRenderer::GetSingleton().PublishWorld(
            transform, selectedFormId_, mode, true);
        gizmoPublished_ = true;
    }

    void GeneralWorldEditorRuntime::ClearGizmo() noexcept
    {
        if (gizmoPublished_) Cinema::Skyrim::EditorGizmoRenderer::GetSingleton().Clear();
        gizmoPublished_ = false;
    }

    void GeneralWorldEditorRuntime::Bump(std::string status)
    {
        if (!status.empty()) status_ = std::move(status);
        ++revision_;
    }

    GeneralWorldUiSnapshot GeneralWorldEditorRuntime::Snapshot() const
    {
        GeneralWorldUiSnapshot out{};
        out.sessionActive = sessionActive_;
        out.editorEnabled = editorEnabled_;
        out.selectedFormId = selectedFormId_;
        out.tool = tool_;
        out.category = selectedCategory_;
        out.categoryLabel = CategoryName(selectedCategory_);
        out.dragActive = drag_.active;
        out.canUndo = history_.CanUndo();
        out.canRedo = history_.CanRedo();
        out.status = status_;
        out.revision = revision_;

        if (selectedFormId_ != 0) {
            if (auto* ref = Resolve(selectedFormId_)) {
                out.selected = true;
                out.rawScale = CaptureTransform(ref).rawScale;
                if (out.rawScale == 0) out.rawScale = 100;
                out.selectedLive = EditableRoot(ref) != nullptr;
                if (const auto* lease = FindLease(selectedFormId_)) out.modified = lease->modified;
                char label[160]{};
                std::snprintf(label, sizeof(label), "%s [%08X]", CategoryName(selectedCategory_), selectedFormId_);
                out.selectedLabel = label;
            }
        }
        return out;
    }
}
