#include "Control/ActorPlacementRuntime.h"

#include "Control/AnimationPlayerRuntime.h"
#include "Control/ActorBehaviorRuntime.h"
#include "Focus/FocusResolver.h"
#include "Input/InputRouter.h"
#include "Skyrim/GeneratedTranslateGizmo.h"
#include "Skyrim/GeneratedRotateGizmo.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

#ifndef CINEMA_ACTOR_PLACEMENT_REV
#error CINEMA_ACTOR_PLACEMENT_REV must be defined by the canonical build
#endif
static_assert(CINEMA_ACTOR_PLACEMENT_REV == 0x0007);
static_assert(static_cast<std::uint32_t>(RE::SIT_SLEEP_STATE::kIsSitting) == Cinema::Control::ActorPlacementPolicy::kSitting);
static_assert(static_cast<std::uint32_t>(RE::SIT_SLEEP_STATE::kIsSleeping) == Cinema::Control::ActorPlacementPolicy::kSleeping);

namespace Cinema::Control
{
    namespace
    {
        constexpr std::array<RE::NiPoint3, 3> kAxes{
            RE::NiPoint3{1, 0, 0}, RE::NiPoint3{0, 1, 0}, RE::NiPoint3{0, 0, 1}
        };
        bool FinitePoint(const RE::NiPoint3& p) noexcept
        {
            return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        }
        float NormalizeAngle(float value) noexcept
        {
            return std::remainder(value, 2.0F * std::numbers::pi_v<float>);
        }
        template <std::size_t N>
        float GizmoAssetRadius(const std::array<Cinema::Skyrim::GeneratedGizmo::Vertex, N>& mesh) noexcept
        {
            float radius = 1;
            for (const auto& v : mesh) radius = std::max(radius, v.x*v.x + v.y*v.y + v.z*v.z);
            return std::sqrt(radius);
        }
        bool Solve2D(float ax, float ay, float bx, float by, float dx, float dy, float& a, float& b) noexcept
        {
            const float det = ax*by - ay*bx;
            if (!std::isfinite(det) || std::abs(det) < 1.0e-8F) return false;
            a = (dx*by - dy*bx)/det; b = (ax*dy - ay*dx)/det;
            return std::isfinite(a) && std::isfinite(b);
        }
        ActorPlacementPolicy::PathStamp CapturePath(RE::Actor* actor) noexcept
        {
            ActorPlacementPolicy::PathStamp out{};
            if (auto* path = actor ? actor->extraList.GetByType<RE::ExtraRefrPath>() : nullptr) {
                out.identity = reinterpret_cast<std::uintptr_t>(path);
                out.goal = {path->goalPos.x, path->goalPos.y, path->goalPos.z};
                out.euler = {path->goalEuler.x, path->goalEuler.y, path->goalEuler.z};
                out.speed = path->speed; out.rotationSpeed = path->maxRotSpeed;
            }
            return out;
        }
        void NativeDontMove(RE::Actor* actor, bool hold) noexcept
        {
            // Verified SE 1.5.97: this setter is void and uses life state 9.
            using F = void(RE::Actor*, bool);
            static REL::Relocation<F> call{ RELOCATION_ID(36490, 37489) };
            call(actor, hold);
        }
        void NativeScale(RE::Actor* actor, float scale) noexcept
        {
            // Verified pinned SE executable, ID 19239: updates raw ref scale,
            // 3D scale (including NPC height), and recreates the char controller.
            using F = void(RE::TESObjectREFR*, float);
            static REL::Relocation<F> call{ REL::ID(19239) };
            call(actor, scale);
        }
        void StopTranslation(RE::Actor* actor) noexcept
        {
            using F = void(RE::BSScript::IVirtualMachine*, RE::VMStackID, RE::TESObjectREFR*);
            static REL::Relocation<F> call{ RELOCATION_ID(55712, 56243) };
            call(nullptr, 0, actor);
        }
        void HoldPosition(RE::Actor* actor, const RE::NiPoint3& pos, float yaw) noexcept
        {
            // The existing native pair placement uses this non-completing path
            // to hold XYZ without per-frame teleports or stopping animation.
            using F = void(RE::BSScript::IVirtualMachine*, RE::VMStackID, RE::TESObjectREFR*,
                float, float, float, float, float, float, float, float);
            static REL::Relocation<F> call{ RELOCATION_ID(55706, 56237) };
            call(nullptr, 0, actor, pos.x, pos.y, pos.z, 0, 0,
                yaw * (180.0F / std::numbers::pi_v<float>) + 1.0F, 1000000.0F, 0.0001F);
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


    }

    ActorPlacementRuntime& ActorPlacementRuntime::GetSingleton() noexcept
    {
        static ActorPlacementRuntime instance;
        return instance;
    }
    RE::Actor* ActorPlacementRuntime::Resolve(std::uint32_t id) noexcept
    {
        return id ? RE::TESForm::LookupByID<RE::Actor>(id) : nullptr;
    }
    bool ActorPlacementRuntime::SceneOwned(RE::Actor* actor) noexcept
    {
        return actor && (Cinema::Focus::FocusResolver::GetSingleton().IsSceneActor(actor) ||
            AnimationPlayerRuntime::GetSingleton().OwnsPlacement(actor->GetFormID()));
    }
    bool ActorPlacementRuntime::Eligible(RE::Actor* actor) noexcept
    {
        return actor && !actor->IsDisabled() && !actor->IsMarkedForDeletion() && actor->Get3D() &&
            !actor->IsInRagdollState() && !actor->IsOnMount() &&
            ActorPlacementPolicy::StableSitSleep(static_cast<std::uint32_t>(actor->GetSitSleepState()));
    }
    ActorPlacementPolicy::FurnitureBinding ActorPlacementRuntime::CaptureFurniture(RE::Actor* actor) noexcept
    {
        if (!actor) return {99U, 0U};
        // Read-only native process binding. Never clear furniture, force stand,
        // send an idle event, or replace another actor's marker/AI ownership.
        return {static_cast<std::uint32_t>(actor->GetSitSleepState()), actor->GetOccupiedFurniture().native_handle()};
    }
    ActorPlacementRuntime::ActorTransform ActorPlacementRuntime::CaptureTransform(RE::Actor* actor) noexcept
    {
        ActorTransform out{};
        if (actor) {
            out.position = actor->GetPosition(); out.yaw = actor->GetAngleZ();
            out.rawScale = actor->GetReferenceRuntimeData().refScale;
            out.scale = static_cast<float>(out.rawScale) / 100.0F;
        }
        return out;
    }
    bool ActorPlacementRuntime::SameTransform(const ActorTransform& a, const ActorTransform& b) noexcept
    {
        return FinitePoint(a.position) && FinitePoint(b.position) &&
            std::isfinite(a.yaw) && std::isfinite(b.yaw) && a.position.GetDistance(b.position) <= 0.1F &&
            std::abs(NormalizeAngle(a.yaw-b.yaw)) <= 0.002F && a.rawScale == b.rawScale;
    }
    ActorPlacementRuntime::ActorLease* ActorPlacementRuntime::FindLease(std::uint32_t id) noexcept
    {
        for (auto& lease : leases_) if (lease.used && lease.formId == id) return &lease;
        return nullptr;
    }
    const ActorPlacementRuntime::ActorLease* ActorPlacementRuntime::FindLease(std::uint32_t id) const noexcept
    {
        for (const auto& lease : leases_) if (lease.used && lease.formId == id) return &lease;
        return nullptr;
    }
    ActorPlacementRuntime::ActorLease* ActorPlacementRuntime::EnsureLease(RE::Actor* actor) noexcept
    {
        if (!Eligible(actor) || SceneOwned(actor)) { Bump("ACTOR CONTROLLED BY SCENE"); return nullptr; }
        if (auto* lease = FindLease(actor->GetFormID())) return lease->retired ? nullptr : lease;
        if (!ActorPlacementPolicy::CanAcquireHold(static_cast<std::uint32_t>(actor->GetLifeState()),
                CapturePath(actor).identity != 0)) { Bump("ACTOR ALREADY HELD OR NOT READY"); return nullptr; }
        for (auto& lease : leases_) if (!lease.used) {
            lease.used = true; lease.formId = actor->GetFormID(); lease.handle = actor->GetHandle();
            lease.root.reset(actor->Get3D()); lease.cell = actor->GetParentCell();
            lease.baseline = lease.current = CaptureTransform(actor);
            lease.furniture = CaptureFurniture(actor);
            lease.scaleOwner = {lease.baseline.rawScale, lease.baseline.rawScale, false};
            spdlog::info("M1_ACTOR_PLACEMENT lease=CAPTURE actor={:08X} selectionWrite=0 rawScale={} sitSleep={} furniture={:08X} furnitureWriter=UNCHANGED",
                lease.formId, lease.baseline.rawScale, lease.furniture.sitSleep, lease.furniture.handle);
            return &lease;
        }
        Bump("ACTOR EDIT LIMIT REACHED"); return nullptr;
    }
    bool ActorPlacementRuntime::ApplyTransform(ActorLease& lease, const ActorTransform& target, bool restoring) noexcept
    {
        auto held = lease.handle.get(); auto* actor = held.get();
        if(!restoring)ActorBehaviorRuntime::GetSingleton().SuspendMovementForPlacement(actor);
        if (!actor || lease.retired || !FinitePoint(target.position) || !std::isfinite(target.yaw) ||
            target.rawScale == 0 || target.rawScale > 1000) return false;
        const auto livePath = CapturePath(actor);
        const auto life = static_cast<std::uint32_t>(actor->GetLifeState());
        const bool dataOnlyRestore = restoring && !actor->Get3D() && !actor->IsDisabled();
        const ActorPlacementPolicy::WriteAuthority fence{
            actor == Resolve(lease.formId) && !actor->IsMarkedForDeletion(),
            (dataOnlyRestore || (Eligible(actor) && actor->Get3D() == lease.root.get())) &&
                lease.furniture.Matches(CaptureFurniture(actor)), actor->GetParentCell() == lease.cell,
            SceneOwned(actor), SameTransform(CaptureTransform(actor), lease.current),
            lease.holdOwned ? (life == ActorPlacementPolicy::kDontMoveLife &&
                (!livePath.identity || lease.path.Matches(livePath))) : ActorPlacementPolicy::CanAcquireHold(life, livePath.identity != 0)
        };
        if (const auto block = fence.Block(); block != ActorPlacementPolicy::WriteBlock::None) {
            Bump(block == ActorPlacementPolicy::WriteBlock::SceneOwner ? "ACTOR CONTROLLED BY SCENE" : "ACTOR CHANGED - EDIT STOPPED");
            spdlog::warn("M1_ACTOR_PLACEMENT write=REJECT actor={:08X} reason={} history=KEPT", lease.formId, static_cast<unsigned>(block));
            return false;
        }
        if (SameTransform(lease.current, target)) return true;
        if (!lease.holdOwned) {
            NativeDontMove(actor, true);
            lease.holdOwned = static_cast<std::uint32_t>(actor->GetLifeState()) == ActorPlacementPolicy::kDontMoveLife;
            if (!lease.holdOwned) { Bump("ACTOR MOVEMENT HOLD FAILED"); return false; }
        }
        std::vector<WorldParticleFrame> particles;
        RE::NiTransform beforeRoot{};
        if (auto* root = actor->Get3D()) {
            beforeRoot = root->world;
            CaptureWorldParticleFrames(root, particles);
        }
        const bool yawChanged = std::abs(NormalizeAngle(actor->GetAngleZ() - target.yaw)) > 0.000001F;
        bool yawWindowHeld = true;
        if (yawChanged) {
            yawWindowHeld = ActorPlacementPolicy::WriteYawInsideOwnedHold(lease.holdOwned,
                [&] { return static_cast<std::uint32_t>(actor->GetLifeState()); },
                [&] {
                    const auto path = CapturePath(actor);
                    return !SceneOwned(actor) && lease.furniture.Matches(CaptureFurniture(actor)) &&
                        (!path.identity || lease.path.Matches(path));
                },
                [&](bool hold) { NativeDontMove(actor, hold); },
                [&] { actor->SetRotationZ(target.yaw); });
            if (!yawWindowHeld) {
                // Capture a partial native write for the normal cancellation
                // fence; a foreign takeover must keep its transform/state.
                lease.current = CaptureTransform(actor);
                lease.modified = !SameTransform(lease.current, lease.baseline);
                Bump("ACTOR YAW HOLD WINDOW FAILED");
                spdlog::warn("M1_ACTOR_PLACEMENT yawWindow=REJECT actor={:08X} life={} sceneOwned={} graphReset=0",
                    lease.formId, static_cast<std::uint32_t>(actor->GetLifeState()), SceneOwned(actor));
                return false;
            }
        }
        // Native scale rebuilds collision/controller using NPC height. Never
        // substitute GWE's raw field + rigid-object MoveHavok writer here.
        const bool scaleChanged = lease.current.rawScale != target.rawScale;
        if (scaleChanged) NativeScale(actor, target.scale);
        actor->SetPosition(target.position, true);
        RenderPlacementStats render{};
        if (auto* root = actor->Get3D()) {
            actor->Update3DPosition(false);
            RE::NiUpdateData update{};
            root->Update(update);
            render = FinalizeRenderPlacement(root, beforeRoot, particles);
            HoldPosition(actor, target.position, target.yaw);
            lease.path = CapturePath(actor);
        }
        // An unloaded, still-owned actor in the same cell can restore native
        // reference fields; no scene/palette dereference or new path is needed.

        lease.current = CaptureTransform(actor);
        if (scaleChanged) lease.scaleOwner.ObserveWrite(target.rawScale, lease.current.rawScale);
        lease.modified = !SameTransform(lease.current, lease.baseline);
        ++revision_;
        const auto furnitureReadback = CaptureFurniture(actor);
        const bool bindingAccepted = lease.furniture.Matches(furnitureReadback);
        const bool accepted = SameTransform(lease.current, target) && (dataOnlyRestore || lease.path.identity != 0) && bindingAccepted;
        if (!accepted || restoring || !drag_.changed) spdlog::info(
            "M1_ACTOR_PLACEMENT write={} actor={:08X} controller=NATIVE_SET_POSITION scale=NATIVE_REF_SCALE positionError={:.6f} yawError={:.6f} rawScale={} pathOwned={} renderNodes={} historyErrorAfter={:.6f} dataOnlyRestore={} yawWriter=NATIVE_OWNED_HOLD_WINDOW yawChanged={} holdReadback={} sitSleep={} furniture={:08X} furnitureBindingReadback={} skinWriter=UNCHANGED physicsWriter=UNCHANGED furnitureWriter=UNCHANGED",
            accepted ? (restoring ? "RESTORE" : "ACCEPT") : "READBACK_FAILED", lease.formId,
            lease.current.position.GetDistance(target.position), std::abs(NormalizeAngle(lease.current.yaw-target.yaw)),
            lease.current.rawScale, lease.path.identity != 0, render.nodes, render.historyAfter, dataOnlyRestore,
            yawChanged, static_cast<std::uint32_t>(actor->GetLifeState()), furnitureReadback.sitSleep,
            furnitureReadback.handle, bindingAccepted);
        if (!accepted) Bump("ACTOR DID NOT ACCEPT TRANSFORM");
        return accepted;
    }
    ActorPlacementPolicy::ScaleRestore ActorPlacementRuntime::RestoreOwnedScale(ActorLease& lease, const char* boundary) noexcept
    {
        if (!lease.scaleOwner.owned) return ActorPlacementPolicy::ScaleRestore::Unchanged;
        auto held = lease.handle.get(); auto* actor = held.get();
        const auto life = actor ? static_cast<std::uint32_t>(actor->GetLifeState()) : 99U;
        const bool available = actor && actor == Resolve(lease.formId) && !actor->IsMarkedForDeletion() &&
            !actor->IsDisabled() && !actor->IsInRagdollState() && !actor->IsOnMount() &&
            (life == ActorPlacementPolicy::kNormalLife || (life == ActorPlacementPolicy::kDontMoveLife && lease.holdOwned));
        const auto before = CaptureTransform(actor);
        const auto ownedRaw = lease.scaleOwner.expected;
        std::vector<WorldParticleFrame> particles;
        RE::NiTransform beforeRoot{};
        if (available && actor->Get3D() && before.rawScale == lease.scaleOwner.expected) {
            beforeRoot = actor->Get3D()->world; CaptureWorldParticleFrames(actor->Get3D(), particles);
        }
        const auto result = lease.scaleOwner.Restore(available, SceneOwned(actor),
            [&] { return actor->GetReferenceRuntimeData().refScale; },
            [&](std::uint16_t raw) { NativeScale(actor, static_cast<float>(raw) / 100.0F); });
        if (result == ActorPlacementPolicy::ScaleRestore::Restored) {
            if (auto* root = actor->Get3D()) {
                RE::NiUpdateData update{}; root->Update(update);
                (void)FinalizeRenderPlacement(root, beforeRoot, particles);
            }
            lease.current = CaptureTransform(actor);
            lease.modified = !SameTransform(lease.current, lease.baseline);
            ++revision_;
        }
        const auto live = CaptureTransform(actor);
        spdlog::info("M1_ACTOR_PLACEMENT scaleRecovery={} boundary={} actor={:08X} baselineRaw={} ownedRaw={} liveRaw={} retired={} positionWrite=0 yawWrite=0 furnitureWrite=0 positionError={:.6f} yawError={:.6f}",
            static_cast<unsigned>(result), boundary, lease.formId, lease.scaleOwner.baseline, ownedRaw,
            live.rawScale, lease.retired, live.position.GetDistance(before.position), std::abs(NormalizeAngle(live.yaw-before.yaw)));
        return result;
    }

    void ActorPlacementRuntime::ReleaseHold(ActorLease& lease) noexcept
    {
        if (!lease.holdOwned) return;
        auto held = lease.handle.get(); auto* actor = held.get();
        if (actor && ActorPlacementPolicy::CanReleaseHold(
                static_cast<std::uint32_t>(actor->GetLifeState()), lease.path, CapturePath(actor), SceneOwned(actor))) {
            if (CapturePath(actor).identity) StopTranslation(actor);
            NativeDontMove(actor, false);
            spdlog::info("M1_ACTOR_PLACEMENT hold=RELEASE actor={:08X} lifeBefore=9 lifeAfter={} graphReset=0",
                lease.formId, static_cast<std::uint32_t>(actor->GetLifeState()));
        } else spdlog::info("M1_ACTOR_PLACEMENT hold=KEEP_FOREIGN actor={:08X}", lease.formId);
        lease.holdOwned = false; lease.path = {};
    }
    bool ActorPlacementRuntime::OwnsMovementHold(std::uint32_t id) const noexcept
    {
        const auto* lease=FindLease(id);auto* actor=Resolve(id);
        return lease&&lease->holdOwned&&actor&&ActorPlacementPolicy::CanReleaseHold(
            static_cast<std::uint32_t>(actor->GetLifeState()),lease->path,CapturePath(actor),SceneOwned(actor));
    }
    bool ActorPlacementRuntime::ReleaseMovementForBehavior(RE::Actor* actor) noexcept
    {
        if(!actor||SceneOwned(actor))return false;
        if(drag_.active&&drag_.formId==actor->GetFormID())FinishDrag(false);
        if(auto* lease=FindLease(actor->GetFormID())) {
            if(lease->retired&&lease->holdOwned)return false;
            if(lease->holdOwned) {
                if(!OwnsMovementHold(actor->GetFormID()))return false;
                ReleaseHold(*lease);
            }
        }
        // Keep the baseline transform/scale lease and history for terminal restore.
        // A foreign translation or life-state hold is never stopped by this handoff.
        return static_cast<std::uint32_t>(actor->GetLifeState())==ActorPlacementPolicy::kNormalLife&&
            !CapturePath(actor).identity;
    }
    bool ActorPlacementRuntime::BeginBehaviorMovement(RE::Actor* actor) noexcept
    {
        if(!sessionActive_||!ReleaseMovementForBehavior(actor))return false;
        if(auto* lease=FindLease(actor->GetFormID());lease&&lease->retired) {
            auto held=lease->handle.get();
            if(!ActorPlacementPolicy::CanRecaptureForBehavior(true,lease->retired,
                    held.get()==actor,Eligible(actor),SceneOwned(actor),lease->holdOwned,
                    static_cast<std::uint32_t>(actor->GetLifeState()),CapturePath(actor).identity!=0))return false;
            // Retire old undo/redo for this actor only. Do not restore the old
            // position or lose a separately owned native-scale recovery.
            const auto scale=lease->scaleOwner;
            history_.Erase(lease->formId);*lease={};
            auto* fresh=EnsureLease(actor);if(!fresh)return false;
            if(scale.owned)fresh->scaleOwner=scale;
            spdlog::info("M1_ACTOR_PLACEMENT lease=RECAPTURE actor={:08X} reason=EXPLICIT_MOVE positionWrite=0 yawWrite=0 scaleOwned={}",
                fresh->formId,fresh->scaleOwner.owned);
            return true;
        }
        return EnsureLease(actor)!=nullptr;
    }
    void ActorPlacementRuntime::ObserveBehaviorMovement(RE::Actor* actor) noexcept
    {
        auto* lease=actor?FindLease(actor->GetFormID()):nullptr;
        if(!lease||lease->retired||lease->holdOwned||SceneOwned(actor))return;
        auto held=lease->handle.get();
        if(held.get()!=actor||actor->Get3D()!=lease->root.get()||!FinitePoint(actor->GetPosition()))return;
        lease->current=CaptureTransform(actor);lease->cell=actor->GetParentCell();
        lease->modified=!SameTransform(lease->current,lease->baseline);
    }
    void ActorPlacementRuntime::EndBehaviorMovement(RE::Actor* actor) noexcept
    {
        auto* lease=actor?FindLease(actor->GetFormID()):nullptr;
        if(!lease||lease->holdOwned)return;
        auto held=lease->handle.get();if(held.get()!=actor)return;
        // Native/foreign AI now owns position and yaw. Stop watching the old
        // transform before its next update; cleanup must not snap it back.
        lease->modified=false;lease->retired=true;history_.Erase(lease->formId);
        ++revision_;
        spdlog::info("M1_ACTOR_PLACEMENT tracking=RELEASED actor={:08X} reason=BEHAVIOR_HANDOFF positionWrite=0 yawWrite=0 scaleOwned={}",
            lease->formId,lease->scaleOwner.owned);
    }
    bool ActorPlacementRuntime::FaceBehaviorDestination(RE::Actor* actor,float yaw) noexcept
    {
        if(!std::isfinite(yaw)||!actor||SceneOwned(actor)||static_cast<unsigned>(actor->GetLifeState())!=0||
            CapturePath(actor).identity||!EnsureLease(actor))return false;
        NativeDontMove(actor,true);
        const bool held=static_cast<unsigned>(actor->GetLifeState())==9;
        if(held)actor->SetRotationZ(yaw);
        if(held)NativeDontMove(actor,false);
        const bool faced=held&&std::abs(NormalizeAngle(actor->GetAngleZ()-yaw))<=0.002F;
        ObserveBehaviorMovement(actor);
        spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} arrivalHeading={} yaw={:.4f} graphReset=0",actor->GetFormID(),faced,yaw);
        return faced;
    }
    void ActorPlacementRuntime::BeginSession() noexcept
    {
        Release(); sessionActive_ = true; Bump("ACTOR PLACEMENT READY");
    }
    void ActorPlacementRuntime::Release() noexcept
    {
        FinishDrag(false); ClearGizmo();
        unsigned restored = 0, skipped = 0;
        for (auto& lease : leases_) if (lease.used) {
            if (lease.modified && !lease.retired) {
                if (ApplyTransform(lease, lease.baseline, true)) ++restored; else ++skipped;
            }
            if (RestoreOwnedScale(lease, "SESSION_RELEASE") == ActorPlacementPolicy::ScaleRestore::Restored) ++restored;
            ReleaseHold(lease); lease = {};
        }
        history_.Clear(); selectedFormId_ = 0; editorEnabled_ = interactive_ = sessionActive_ = false;
        accessReportKey_ = ~std::uint64_t{};
        drag_ = {}; pivotRoot_.reset();
        Cinema::Input::InputRouter::GetSingleton().SetActorPlacementDragActive(false);
        Cinema::Input::InputRouter::GetSingleton().SetActorPlacementInputEnabled(false);
        spdlog::info("M1_ACTOR_PLACEMENT session=RELEASE restored={} skipped={}", restored, skipped);
        Bump("ACTOR PLACEMENT RELEASED");
    }
    void ActorPlacementRuntime::Select(RE::Actor* actor) noexcept
    {
        FinishDrag(false);
        selectedFormId_ = actor ? actor->GetFormID() : 0;
        pivotRoot_.reset();
        Bump(actor ? (SceneOwned(actor) ? "ACTOR CONTROLLED BY SCENE" : "ACTOR SELECTED") : "SELECT AN ACTOR");
        ReportAccess("SELECT", true);
        PublishGizmo();
    }
    void ActorPlacementRuntime::Tick(bool interactive) noexcept
    {
        if (!sessionActive_) return;
        interactive_ = interactive;
        // Inspection only: no per-frame SetPosition, graph reset or physics suppression.
        for (auto& lease : leases_) if (lease.used && !lease.retired) {
            auto held = lease.handle.get(); auto* actor = held.get();
            if (!Eligible(actor) || actor->Get3D() != lease.root.get() || actor->GetParentCell() != lease.cell ||
                SceneOwned(actor) || !lease.furniture.Matches(CaptureFurniture(actor)) ||
                !SameTransform(CaptureTransform(actor), lease.current) ||
                (lease.holdOwned && (static_cast<std::uint32_t>(actor->GetLifeState()) != ActorPlacementPolicy::kDontMoveLife ||
                    (CapturePath(actor).identity && !lease.path.Matches(CapturePath(actor)))))) {
                if (drag_.formId == lease.formId) FinishDrag(false);
                if (actor && !actor->Get3D() && lease.modified) (void)ApplyTransform(lease, lease.baseline, true);
                const auto live = CaptureTransform(actor); const auto path = CapturePath(actor);
                spdlog::warn("M1_ACTOR_PLACEMENT retireCause actor={:08X} eligible={} rootMatches={} cellMatches={} sceneOwned={} furnitureMatches={} transformMatches={} positionError={:.6f} yawError={:.6f} rawScale={} expectedRaw={} life={} holdOwned={} pathMatches={}",
                    lease.formId, Eligible(actor), actor && actor->Get3D() == lease.root.get(), actor && actor->GetParentCell() == lease.cell,
                    SceneOwned(actor), lease.furniture.Matches(CaptureFurniture(actor)), SameTransform(live, lease.current),
                    live.position.GetDistance(lease.current.position), std::abs(NormalizeAngle(live.yaw-lease.current.yaw)),
                    live.rawScale, lease.current.rawScale, actor ? static_cast<std::uint32_t>(actor->GetLifeState()) : 99U,
                    lease.holdOwned, !path.identity || lease.path.Matches(path));
                (void)RestoreOwnedScale(lease, "LEASE_RETIRE");
                ReleaseHold(lease); lease.retired = true;
                Bump("ACTOR CHANGED - EDIT STOPPED");
                spdlog::warn("M1_ACTOR_PLACEMENT lease=RETIRED actor={:08X} foreignTransform=KEPT", lease.formId);
            }
        }
        auto* muse = Cinema::Focus::FocusResolver::GetSingleton().ControlledActor();
        if ((muse ? muse->GetFormID() : 0) != selectedFormId_) Select(muse);
        if (interactive && drag_.active && pointerMovePending_) {
            pointerMovePending_ = false;
            UpdateDrag(pendingPointerX_, pendingPointerY_);
        }
        if (!interactive) SuspendInteraction(); else if (editorEnabled_) PublishGizmo();
    }
    void ActorPlacementRuntime::SetEditorEnabled(bool enabled) noexcept
    {
        if (!sessionActive_) return;
        if (editorEnabled_ == enabled) return;
        FinishDrag(false); editorEnabled_ = enabled;
        Cinema::Input::InputRouter::GetSingleton().SetActorPlacementInputEnabled(enabled);
        if (!enabled) { ClearGizmo(); Bump("ACTOR PLACEMENT OFF"); ReportAccess("EDITOR_CLOSE", true); }
        else Select(Cinema::Focus::FocusResolver::GetSingleton().ControlledActor());
    }
    void ActorPlacementRuntime::SuspendInteraction() noexcept
    {
        FinishDrag(false); ClearGizmo();
    }
    void ActorPlacementRuntime::SetTool(WorldObjectTool tool) noexcept
    {
        if (!editorEnabled_ || static_cast<unsigned>(tool) > 2) return;
        FinishDrag(false); tool_ = tool; PublishGizmo();
        Bump(tool == WorldObjectTool::Move ? "MOVE ACTOR" : tool == WorldObjectTool::Rotate ? "ROTATE ACTOR (YAW)" : "SCALE ACTOR (UNIFORM)");
    }
    bool ActorPlacementRuntime::BeginDrag(GizmoHandle handle, float screenX, float screenY) noexcept
    {
        ActorBehaviorRuntime::GetSingleton().SuspendMovementForPlacement(Resolve(selectedFormId_));
        auto* ref = Resolve(selectedFormId_);
        if (!Eligible(ref) || !Snapshot().writable) { ReportAccess("GESTURE_REJECT", true); return false; }
        if (!pickFrame_.valid || handle == GizmoHandle::None || handle == GizmoHandle::RotateX || handle == GizmoHandle::RotateY || handle == GizmoHandle::ScaleUniform || tool_ == WorldObjectTool::Scale) return false;
        DragState begin{};
        begin.handle = handle;
        begin.formId = selectedFormId_;
        begin.start = CaptureTransform(ref);
        begin.furniture = CaptureFurniture(ref);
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
            spdlog::info("M1_ACTOR_PLACEMENT gesture=REJECT ref={:08X} handle={} reason=DEGENERATE_VIEW_AXIS", selectedFormId_, h);
            return false;
        }
        begin.active = true;
        drag_ = begin;
        Cinema::Input::InputRouter::GetSingleton().SetActorPlacementDragActive(true);
        Bump("DRAG ACTOR");
        spdlog::info("M1_ACTOR_PLACEMENT gesture=BEGIN_PIVOT ref={:08X} handle={} pivotAuthority=FROZEN_PRESENTED_VISUAL_CENTER pivot=({:.3f},{:.3f},{:.3f}) originOffset={:.3f}",
            selectedFormId_, h, begin.worldPivot.x, begin.worldPivot.y, begin.worldPivot.z,
            begin.start.position.GetDistance(begin.worldPivot));
        if (h >= 7U && h <= 9U) spdlog::info(
            "M1_ACTOR_PLACEMENT gesture=BEGIN ref={:08X} handle={} space=WORLD rotationSolver={} rotationAuthority=DELTA_MATRIX_START_REFERENCE projection=FROZEN_PRESENTED_FRAME continuousAngle=1",
            selectedFormId_, h, begin.rotationPlaneReady ? "WORLD_RING_PLANE" : "SCREEN_ANGLE_FALLBACK");
        return true;
    }

    void ActorPlacementRuntime::UpdateDrag(float screenX, float screenY) noexcept
    {
        if (!drag_.active || drag_.slider || drag_.formId != selectedFormId_) return;
        auto* ref = Resolve(drag_.formId);
        if (!Eligible(ref) || !drag_.furniture.Matches(CaptureFurniture(ref))) {
            FinishDrag(true); Bump("ACTOR FURNITURE CHANGED - EDIT STOPPED");
            ReportAccess("GESTURE_FURNITURE_CHANGED", true); return;
        }

        ActorTransform target = drag_.start;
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
            target.yaw = NormalizeAngle(drag_.start.yaw + angle);
            changed = GeneralWorldEditorPolicy::RotateOriginAroundPivot<RE::NiMatrix3>(
                    drag_.start.position, drag_.worldPivot, axis, angle, target.position);
            break;
        }
        default:
            break;
        }

        if (!changed || SameTransform(CaptureTransform(ref), target)) return;
        if (!FindLease(drag_.formId) && !SameTransform(CaptureTransform(ref), drag_.start)) {
            FinishDrag(true);
            Bump("ACTOR CHANGED DURING GESTURE - EDIT STOPPED");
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

    void ActorPlacementRuntime::EndDrag(float screenX, float screenY) noexcept
    {
        if (!drag_.active) return;
        UpdateDrag(screenX, screenY);
        FinishDrag(false);
    }

    void ActorPlacementRuntime::FinishDrag(bool cancel) noexcept
    {
        pointerMovePending_ = false;
        if (!drag_.active) return;
        const auto ended = drag_;
        drag_ = {};
        Cinema::Input::InputRouter::GetSingleton().SetActorPlacementDragActive(false);
        auto* lease = FindLease(ended.formId);
        if (lease && ended.changed) {
            if (cancel) (void)ApplyTransform(*lease, ended.start, true);
            else {
                auto* live = Resolve(ended.formId);
                if (live && SameTransform(CaptureTransform(live), lease->current))
                    PushHistory(ended.formId, ended.start, lease->current);
            }
        }
        // Move, yaw and scale can all return to the gesture origin. A no-op
        // transaction (or successful cancellation) must not leave a new hold.
        if (lease && !lease->modified) ReleaseHold(*lease);
        PublishGizmo();
        Bump(cancel ? "TRANSFORM CANCELLED" : "TRANSFORM COMMIT");
        if (lease && ended.changed) spdlog::info(
            "M1_ACTOR_PLACEMENT transform={} ref={:08X} tool={} pos=({:.2f},{:.2f},{:.2f}) yaw={:.4f} scale={:.3f} authority=PRESENTED_FRAME undo={}",
            cancel ? "CANCEL" : "COMMIT", ended.formId, static_cast<unsigned>(tool_),
            lease->current.position.x, lease->current.position.y, lease->current.position.z,
            lease->current.yaw,
            lease->current.scale, history_.UndoDepth());
        if (lease && ended.changed) if (auto* ref = Resolve(ended.formId); Eligible(ref)) {
            auto expectedCenter = ended.worldPivot;
            const auto handle = static_cast<std::uint8_t>(ended.handle);
            if (!cancel && handle >= 1U && handle <= 6U)
                expectedCenter = expectedCenter + (lease->current.position - ended.start.position);
            const auto center = GizmoPivot(ref);
            spdlog::info("M1_ACTOR_PLACEMENT pivot=READBACK ref={:08X} phase={} center=({:.3f},{:.3f},{:.3f}) expected=({:.3f},{:.3f},{:.3f}) centerError={:.6f} originCompensation=ROTATE_AND_SCALE",
                ended.formId, cancel ? "CANCEL" : "COMMIT", center.x, center.y, center.z,
                expectedCenter.x, expectedCenter.y, expectedCenter.z, center.GetDistance(expectedCenter));
        }
    }



    void ActorPlacementRuntime::PointerInput(WorldObjectPointerPhase phase, float x, float y) noexcept
    {
        if (drag_.active && drag_.slider) return; // GFx alone owns this slider gesture.

        if (!sessionActive_ || !editorEnabled_ || !interactive_ || !std::isfinite(x) || !std::isfinite(y)) return;
        x = std::clamp(x, 0.0F, 1.0F); y = std::clamp(y, 0.0F, 1.0F);
        if (phase == WorldObjectPointerPhase::Move) {
            if (drag_.active) { pendingPointerX_ = x; pendingPointerY_ = y; pointerMovePending_ = true; }
            return;
        }
        if (phase == WorldObjectPointerPhase::Release) { if (drag_.active) EndDrag(x, y); return; }
        FinishDrag(false);
        if (!Snapshot().writable) ReportAccess("POINTER_PRESS", true);
        pickFrame_ = {};
        (void)Cinema::Skyrim::EditorGizmoRenderer::GetSingleton().PickWorldTechnicalGizmo(x, y, selectedFormId_, pickFrame_);
        if (pickFrame_.valid) { (void)BeginDrag(static_cast<GizmoHandle>(pickFrame_.handle), x, y); return; }
        if (pickFrame_.protectedZone) return;
        auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
        const auto id = focus.PickActorFormIdAtNormalized(x, y);
        if (id && focus.SelectActor(id)) Select(Resolve(id));
        else Bump("NO ACTOR UNDER CURSOR");
    }
    void ActorPlacementRuntime::PushHistory(std::uint32_t id, const ActorTransform& before, const ActorTransform& after) noexcept
    {
        (void)history_.Push(id, before, after, !SameTransform(before, after));
    }
    void ActorPlacementRuntime::ScaleSlider(WorldObjectPointerPhase phase, std::int32_t permille, std::uint32_t expectedFormId) noexcept
    {
        if (!sessionActive_ || !editorEnabled_ || !interactive_ || tool_ != WorldObjectTool::Scale ||
            selectedFormId_ != expectedFormId || permille < 0 || permille > 1000) return;
        auto* ref = Resolve(expectedFormId);
        if (!Snapshot().writable) return;
        if (phase == WorldObjectPointerPhase::Press) {
            FinishDrag(false);
            drag_ = {}; drag_.active = drag_.slider = true;
            drag_.handle = GizmoHandle::ScaleUniform; drag_.formId = expectedFormId;
            drag_.start = CaptureTransform(ref); drag_.worldPivot = GizmoPivot(ref);
            drag_.furniture = CaptureFurniture(ref);
            Cinema::Input::InputRouter::GetSingleton().SetActorPlacementDragActive(true);
            spdlog::info("M1_ACTOR_PLACEMENT scaleSlider=BEGIN ref={:08X} rawScale={} transaction=ONE_GESTURE gizmo=NONE", expectedFormId, drag_.start.rawScale);
        }
        if (!drag_.active || !drag_.slider || drag_.formId != expectedFormId) return;
        if (!drag_.furniture.Matches(CaptureFurniture(ref))) { FinishDrag(true); return; }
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

    void ActorPlacementRuntime::ResetSelected() noexcept
    {
        if (!editorEnabled_) return;
        FinishDrag(false);
        auto* lease = FindLease(selectedFormId_);
        if (!lease || (!lease->modified && !lease->scaleOwner.owned)) { Bump("ACTOR AT BASELINE"); return; }
        const auto before = lease->current;
        if (!ApplyTransform(*lease, lease->baseline, true)) {
            if (RestoreOwnedScale(*lease, "RESET") == ActorPlacementPolicy::ScaleRestore::Restored) {
                PublishGizmo(); Bump("ACTOR SIZE RESET - PLACEMENT OWNER PRESERVED");
            }
            return;
        }
        PushHistory(lease->formId, before, lease->current); ReleaseHold(*lease);
        PublishGizmo(); Bump("ACTOR RESET");
    }
    void ActorPlacementRuntime::Undo() noexcept
    {
        if (!editorEnabled_) return;
        FinishDrag(false); const auto* item = history_.UndoEntry();
        if (!item) { Bump("UNDO EMPTY"); return; }
        const auto entry = *item; auto* lease = FindLease(entry.formId);
        if (!lease || !ApplyTransform(*lease, entry.before, true)) return;
        history_.CommitUndo();
        if (!lease->modified) ReleaseHold(*lease);
        (void)Cinema::Focus::FocusResolver::GetSingleton().SelectActor(entry.formId);
        Select(Resolve(entry.formId)); Bump("ACTOR UNDO");
    }
    void ActorPlacementRuntime::Redo() noexcept
    {
        if (!editorEnabled_) return;
        FinishDrag(false); const auto* item = history_.RedoEntry();
        if (!item) { Bump("REDO EMPTY"); return; }
        const auto entry = *item; auto* lease = FindLease(entry.formId);
        if (!lease || !ApplyTransform(*lease, entry.after, true)) return;
        history_.CommitRedo();
        if (!lease->modified) ReleaseHold(*lease);
        (void)Cinema::Focus::FocusResolver::GetSingleton().SelectActor(entry.formId);
        Select(Resolve(entry.formId)); Bump("ACTOR REDO");
    }
    RE::NiPoint3 ActorPlacementRuntime::GizmoPivot(RE::Actor* actor) noexcept
    {
        auto* root = actor->Get3D();
        if (pivotRoot_.get() != root) {
            pivotRoot_.reset(root); pivotLocal_ = {};
            auto* pelvis = root->GetObjectByName(RE::BSFixedString("NPC Pelvis [Pelv]"));
            if (!pelvis) pelvis = root->GetObjectByName(RE::BSFixedString("NPC Spine2 [Spn2]"));
            if (pelvis && FinitePoint(pelvis->world.translate)) pivotLocal_ = root->world.Invert() * pelvis->world.translate;
        }
        return root->world * pivotLocal_;
    }
    void ActorPlacementRuntime::PublishGizmo() noexcept
    {
        if (tool_ == WorldObjectTool::Scale) { ClearGizmo(); return; }
        auto* actor = Resolve(selectedFormId_);
        const auto state = Snapshot();
        if (sessionActive_ && editorEnabled_) ReportAccess("GIZMO_GATE");
        if (!sessionActive_ || !interactive_ || !editorEnabled_ || !state.writable || !Eligible(actor)) { ClearGizmo(); return; }
        auto pivot = GizmoPivot(actor);
        if (!FinitePoint(pivot)) { ClearGizmo(); return; }
        const float radius = tool_ == WorldObjectTool::Move ? GizmoAssetRadius(Cinema::Skyrim::GeneratedGizmo::Translate) :
            GizmoAssetRadius(Cinema::Skyrim::GeneratedGizmo::Rotate);
        auto* camera = RE::Main::WorldRootCamera();
        const float distance = camera ? camera->world.translate.GetDistance(pivot) : 768.0F;
        Cinema::Skyrim::EditorGizmoTransform transform{};
        transform.x = pivot.x; transform.y = pivot.y; transform.z = pivot.z;
        transform.scale = std::clamp(std::clamp(distance * 0.12F, 18.0F, 144.0F) / radius, 0.02F, 64.0F);
        const auto mode = tool_ == WorldObjectTool::Move ? Cinema::Skyrim::EditorGizmoMode::Move :
            Cinema::Skyrim::EditorGizmoMode::Yaw;
        Cinema::Skyrim::EditorGizmoRenderer::GetSingleton().PublishWorld(transform, selectedFormId_, mode, true);
        gizmoPublished_ = true;
    }
    void ActorPlacementRuntime::ClearGizmo() noexcept
    {
        if (gizmoPublished_) Cinema::Skyrim::EditorGizmoRenderer::GetSingleton().Clear();
        gizmoPublished_ = false;
    }
    void ActorPlacementRuntime::Bump(std::string status)
    {
        if (!status.empty()) status_ = std::move(status);
        ++revision_;
    }
    ActorPlacementPolicy::EditAccess ActorPlacementRuntime::InspectAccess(RE::Actor* actor) const noexcept
    {
        ActorPlacementPolicy::EditAccess access{};
        if (!actor) return access;
        access.actorPresent = true; access.deleted = actor->IsMarkedForDeletion();
        access.disabled = actor->IsDisabled(); access.loaded = actor->Get3D() != nullptr;
        access.ragdoll = actor->IsInRagdollState(); access.mounted = actor->IsOnMount();
        access.sitSleep = static_cast<std::uint32_t>(actor->GetSitSleepState());
        access.furnitureHandle = actor->GetOccupiedFurniture().native_handle();
        access.life = static_cast<std::uint32_t>(actor->GetLifeState());
        access.sceneOwned = SceneOwned(actor);
        const auto path = CapturePath(actor);
        access.pathPresent = path.identity != 0;
        if (const auto* lease = FindLease(actor->GetFormID())) {
            access.retired = lease->retired; access.holdOwned = lease->holdOwned;
            access.pathMatches = lease->path.Matches(path);
            access.furnitureMatches = lease->furniture.Matches({access.sitSleep, access.furnitureHandle});
        }
        return access;
    }
    void ActorPlacementRuntime::ReportAccess(const char* boundary, bool force) noexcept
    {
        auto* actor = Resolve(selectedFormId_);
        const auto access = InspectAccess(actor);
        const auto block = access.Block();
        const std::uint64_t key = (static_cast<std::uint64_t>(selectedFormId_) << 8U) |
            (static_cast<std::uint64_t>(block) << 2U) | (editorEnabled_ ? 2U : 0U) | (interactive_ ? 1U : 0U);
        if (!force && key == accessReportKey_) return;
        accessReportKey_ = key;
        spdlog::info("M1_ACTOR_PLACEMENT access={} boundary={} actor={:08X} editor={} interactive={} writable={} life={} sitSleep={} loaded={} disabled={} deleted={} ragdoll={} mounted={} sceneOwned={} leaseRetired={} holdOwned={} pathPresent={} pathMatches={} furniture={:08X} furnitureMatches={} selectionWrite=0",
            ActorPlacementPolicy::AccessReason(block), boundary, selectedFormId_, editorEnabled_, interactive_,
            block == ActorPlacementPolicy::AccessBlock::None, access.life, access.sitSleep, access.loaded,
            access.disabled, access.deleted, access.ragdoll, access.mounted, access.sceneOwned,
            access.retired, access.holdOwned, access.pathPresent, access.pathMatches, access.furnitureHandle, access.furnitureMatches);
    }
    ActorPlacementSnapshot ActorPlacementRuntime::Snapshot() const
    {
        ActorPlacementSnapshot out{};
        out.editorEnabled = editorEnabled_; out.actorFormId = selectedFormId_; out.tool = tool_;
        out.dragActive = drag_.active; out.canUndo = history_.CanUndo(); out.canRedo = history_.CanRedo();
        out.status = status_; out.revision = revision_;
        auto* actor = Resolve(selectedFormId_);
        const auto access = InspectAccess(actor);
        out.selectedLive = access.Eligible();
        if (actor) if (const auto* name = actor->GetName()) out.actorLabel = name;
        if (out.actorLabel.empty()) out.actorLabel = "Actor";
        const auto* lease = FindLease(selectedFormId_);
        out.modified = lease && ((lease->modified && !lease->retired) || lease->scaleOwner.owned);
        out.rawScale = actor ? CaptureTransform(actor).rawScale : 100;
        out.resettable = lease && ((!lease->retired && access.Block() == ActorPlacementPolicy::AccessBlock::None) || lease->scaleOwner.owned);
        const auto block = access.Block();
        out.writable = block == ActorPlacementPolicy::AccessBlock::None;
        if (editorEnabled_ && !out.writable) out.status = ActorPlacementPolicy::AccessStatus(block);
        return out;
    }
}
