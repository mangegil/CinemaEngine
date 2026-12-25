#include "Focus/FocusResolver.h"
#include "Focus/FocusSanity.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

namespace Cinema::Focus
{
    namespace
    {
        [[nodiscard]] bool ActorInPlayerCameraWorld(RE::Actor* actor) noexcept
        {
            auto* player=RE::PlayerCharacter::GetSingleton();
            auto* playerCell=player?player->GetParentCell():nullptr;
            auto* actorCell=actor?actor->GetParentCell():nullptr;
            if(!playerCell||!actorCell)return false;
            const auto* playerWorld=player->GetWorldspace();
            const auto* actorWorld=actor->GetWorldspace();
            return CameraStreamingCompatible(
                playerCell->IsAttached(),actorCell->IsAttached(),
                playerCell==actorCell,
                playerWorld&&actorWorld&&playerWorld==actorWorld);
        }

        [[nodiscard]] bool Named(RE::Actor* actor, const char* name, RE::NiPoint3& out) noexcept
        {
            if (!actor || !name) return false;
            auto* root3D = actor->Get3D();
            if (!root3D) return false;
            auto* node = root3D->GetObjectByName(RE::BSFixedString(name));
            if (!node) return false;

            const auto point = node->world.translate;
            const auto root = actor->GetPosition();
            const Cinema::Core::Vec3 rootPoint{ root.x, root.y, root.z };
            const Cinema::Core::Vec3 nodePoint{ point.x, point.y, point.z };
            if (!Cinema::Core::IsFinite(rootPoint) || !Cinema::Core::IsFinite(nodePoint)) return false;

            const auto offset = Cinema::Core::Subtract(nodePoint, rootPoint);
            if (!IsSaneNodeOffset(offset, root3D->worldBound.radius)) {
                static std::atomic<std::uint64_t> rejectedSamples{};
                const auto rejected = rejectedSamples.fetch_add(1, std::memory_order_relaxed) + 1;
                if (rejected == 1 || (rejected % 120ULL) == 0) {
                    spdlog::warn(
                        "M1_FOCUS corruptNode=REJECTED actor={:08X} node='{}' root=({:.2f},{:.2f},{:.2f}) nodePos=({:.2f},{:.2f},{:.2f}) offset=({:.2f},{:.2f},{:.2f}) maxOffset={:.2f} samples={} fallback=NEXT_SAFE_NODE_OR_ROOT",
                        actor->GetFormID(),
                        name,
                        rootPoint.x, rootPoint.y, rootPoint.z,
                        nodePoint.x, nodePoint.y, nodePoint.z,
                        offset.x, offset.y, offset.z,
                        MaxSafeNodeOffset(root3D->worldBound.radius),
                        rejected);
                }
                return false;
            }

            out = point;
            return true;
        }

        [[nodiscard]] float DistanceSquared(const RE::NiPoint3& a, const RE::NiPoint3& b) noexcept
        {
            const float x = a.x - b.x;
            const float y = a.y - b.y;
            const float z = a.z - b.z;
            return x * x + y * y + z * z;
        }

        [[nodiscard]] std::string ActorLabel(RE::Actor* actor)
        {
            if (!actor) return "Actor";
            if (const auto* name = actor->GetDisplayFullName(); name && *name) return name;
            char buffer[32]{};
            std::snprintf(buffer, sizeof(buffer), "Actor %08X", actor->GetFormID());
            return buffer;
        }
    }

    FocusResolver& FocusResolver::GetSingleton() noexcept
    {
        static FocusResolver resolver;
        return resolver;
    }

    void FocusResolver::ResetPlayerSpine2() noexcept
    {
        ClearSceneActors();
        targetKind_.store(FocusTargetKind::Player, std::memory_order_release);
        targetHandle_.store(0, std::memory_order_release);
        node_.store(Cinema::Camera::FocusNodeKind::Spine2, std::memory_order_release);
    }

    void FocusResolver::SetSceneActors(const std::uint32_t* formIds, std::size_t count, bool resetFocus) noexcept
    {
        std::array<RE::RefHandle, 8> resolved{};
        std::uint32_t written = 0;
        if (formIds && count > 0) {
            for (std::size_t i = 0; i < count && written < resolved.size(); ++i) {
                if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(formIds[i]); actor && actor->Get3D()) {
                    const auto handle = actor->GetHandle().native_handle();
                    if (handle != 0) resolved[written++] = handle;
                }
            }
        }

        const auto oldCount = std::min<std::uint32_t>(
            sceneActorCount_.load(std::memory_order_acquire),
            static_cast<std::uint32_t>(sceneActorHandles_.size()));
        bool sameActors = oldCount == written;
        if (sameActors) {
            for (std::uint32_t i = 0; i < written; ++i) {
                if (sceneActorHandles_[i].load(std::memory_order_acquire) != resolved[i]) {
                    sameActors = false;
                    break;
                }
            }
        }

        if (!sameActors) {
            for (std::size_t i = 0; i < sceneActorHandles_.size(); ++i) {
                sceneActorHandles_[i].store(i < written ? resolved[i] : 0, std::memory_order_release);
            }
            sceneActorCount_.store(written, std::memory_order_release);
        }

        if (resetFocus) {
            targetHandle_.store(0, std::memory_order_release);
            targetKind_.store(written > 0 ? FocusTargetKind::SceneGroup : FocusTargetKind::Player, std::memory_order_release);
            node_.store(Cinema::Camera::FocusNodeKind::Spine2, std::memory_order_release);
        }

        if (!sameActors || resetFocus) {
            spdlog::info(
                "M1_FOCUS externalScene actors={} node={} mode={} actorSetChanged={} resetFocus={}",
                written,
                NodeLabel(),
                TargetKind() == FocusTargetKind::SceneGroup ? "GROUP_CENTER" : (TargetKind() == FocusTargetKind::Player ? "PLAYER" : "ACTOR"),
                sameActors ? 0 : 1,
                resetFocus ? 1 : 0);
        }
    }

    void FocusResolver::ClearSceneActors() noexcept
    {
        sceneActorCount_.store(0, std::memory_order_release);
        for (auto& handle : sceneActorHandles_) handle.store(0, std::memory_order_release);
        if (TargetKind() == FocusTargetKind::SceneGroup) {
            targetKind_.store(FocusTargetKind::Player, std::memory_order_release);
            targetHandle_.store(0, std::memory_order_release);
        }
    }

    void FocusResolver::SetNode(Cinema::Camera::FocusNodeKind node) noexcept
    {
        node_.store(node, std::memory_order_release);
    }

    void FocusResolver::UsePlayer() noexcept
    {
        targetHandle_.store(0, std::memory_order_release);
        targetKind_.store(FocusTargetKind::Player, std::memory_order_release);
        spdlog::info("M1_FOCUS muse=PLAYER node={}", NodeLabel());
    }

    RE::Actor* FocusResolver::ControlledActor() const noexcept
    {
        RE::NiPointer<RE::Actor> holder;
        return ResolveActor(holder);
    }

    RE::Actor* FocusResolver::ResolveActor(RE::NiPointer<RE::Actor>& holder) const noexcept
    {
        const auto kind = TargetKind();
        if (kind == FocusTargetKind::Player) return RE::PlayerCharacter::GetSingleton();
        if (kind != FocusTargetKind::Actor) return nullptr;
        const auto handle = targetHandle_.load(std::memory_order_acquire);
        if (handle == 0 || !RE::LookupReferenceByHandle(handle, holder) || !holder) return nullptr;
        return holder.get();
    }


    bool FocusResolver::IsSceneActor(RE::Actor* actor) const noexcept
    {
        if (!actor) return false;
        const auto actorHandle = actor->GetHandle().native_handle();
        if (actorHandle == 0) return false;

        const auto count = std::min<std::uint32_t>(
            sceneActorCount_.load(std::memory_order_acquire),
            static_cast<std::uint32_t>(sceneActorHandles_.size()));
        for (std::uint32_t i = 0; i < count; ++i) {
            if (sceneActorHandles_[i].load(std::memory_order_acquire) == actorHandle) return true;
        }
        return false;
    }

    RE::Actor* FocusResolver::PreferredSceneActor() const noexcept
    {
        // Provider scenes intentionally use SceneGroup for camera framing.
        // Single-actor tools must not collapse that camera target just to obtain
        // an actor. Player is the least surprising default when participating;
        // NPC-only scenes fall back to the provider's first valid actor.
        if (auto* player = RE::PlayerCharacter::GetSingleton(); player && player->Get3D() && IsSceneActor(player)) {
            return player;
        }

        const auto count = std::min<std::uint32_t>(
            sceneActorCount_.load(std::memory_order_acquire),
            static_cast<std::uint32_t>(sceneActorHandles_.size()));
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto handle = sceneActorHandles_[i].load(std::memory_order_acquire);
            if (handle == 0) continue;
            RE::NiPointer<RE::Actor> holder{};
            if (RE::LookupReferenceByHandle(handle, holder) && holder && holder->Get3D()) {
                return holder.get();
            }
        }
        return nullptr;
    }

    ParticipantActorSnapshot FocusResolver::ParticipantActors() const noexcept
    {
        ParticipantActorSnapshot out{};
        auto append = [&](RE::Actor* actor) noexcept {
            if (!actor || out.count >= out.formIds.size()) return;
            const auto formId = actor->GetFormID();
            if (formId == 0) return;
            for (std::uint32_t i = 0; i < out.count; ++i) {
                if (out.formIds[i] == formId) return;
            }
            out.formIds[out.count++] = formId;
        };

        // Player is an explicit participant source. CommonLib ProcessLists is
        // useful for nearby environmental actors, but it is not an authoritative
        // enumeration of the player character.
        append(RE::PlayerCharacter::GetSingleton());

        if (TargetKind() == FocusTargetKind::Actor) {
            RE::NiPointer<RE::Actor> holder{};
            append(ResolveActor(holder));
        }

        const auto count = std::min<std::uint32_t>(
            sceneActorCount_.load(std::memory_order_acquire),
            static_cast<std::uint32_t>(sceneActorHandles_.size()));
        for (std::uint32_t i = 0; i < count && out.count < out.formIds.size(); ++i) {
            const auto handle = sceneActorHandles_[i].load(std::memory_order_acquire);
            if (handle == 0) continue;
            RE::NiPointer<RE::Actor> holder{};
            if (RE::LookupReferenceByHandle(handle, holder) && holder) append(holder.get());
        }
        return out;
    }

    NearbyActorSnapshot FocusResolver::NearbyActors(float radius) const
    {
        return NearbyActorsAround(RE::PlayerCharacter::GetSingleton(), radius);
    }

    NearbyActorSnapshot FocusResolver::NearbyActorsAround(RE::Actor* originActor, float radius) const
    {
        NearbyActorSnapshot out{};
        auto* processes = RE::ProcessLists::GetSingleton();
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!processes || !originActor || !originActor->Get3D() || !std::isfinite(radius) || radius <= 0.0F) return out;

        struct Candidate final
        {
            std::uint32_t formId{};
            float distance{};
            std::string label{};
        };

        std::vector<Candidate> candidates;
        const auto origin = originActor->GetPosition();
        const float limit = radius * radius;
        processes->ForAllActors([&](RE::Actor* actor) {
            // The controlled Muse is never a valid target. Player has its own
            // dedicated PLAYER button, so Nearby remains an Actor-to-Actor list.
            if (!actor || actor == originActor || actor == player || !actor->Get3D() ||
                !ActorInPlayerCameraWorld(actor)) return RE::BSContainer::ForEachResult::kContinue;
            const auto d2 = DistanceSquared(actor->GetPosition(), origin);
            if (!std::isfinite(d2) || d2 > limit) return RE::BSContainer::ForEachResult::kContinue;
            const auto handle = actor->GetHandle().native_handle();
            if (handle == 0) return RE::BSContainer::ForEachResult::kContinue;
            candidates.push_back(Candidate{ actor->GetFormID(), std::sqrt(std::max(0.0F, d2)), ActorLabel(actor) });
            return RE::BSContainer::ForEachResult::kContinue;
        });

        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
            if (std::fabs(a.distance - b.distance) > 0.01F) return a.distance < b.distance;
            return a.formId < b.formId;
        });

        out.count = static_cast<std::uint32_t>(std::min<std::size_t>(candidates.size(), NearbyActorSnapshot::kMaxActors));
        for (std::uint32_t i = 0; i < out.count; ++i) {
            out.formIds[i] = candidates[i].formId;
            out.labels[i] = candidates[i].label;
            out.distances[i] = candidates[i].distance;
        }
        spdlog::info(
            "M1_FOCUS nearbySnapshot count={} radius={:.1f} origin={:08X}",
            out.count, radius, originActor->GetFormID());
        return out;
    }

    bool FocusResolver::SelectActor(std::uint32_t formId) noexcept
    {
        auto* actor = RE::TESForm::LookupByID<RE::Actor>(formId);
        if (!actor || !actor->Get3D() || !ActorInPlayerCameraWorld(actor)) return false;
        const auto handle = actor->GetHandle().native_handle();
        if (handle == 0) return false;
        targetHandle_.store(handle, std::memory_order_release);
        targetKind_.store(FocusTargetKind::Actor, std::memory_order_release);
        spdlog::info("M1_FOCUS muse=ACTOR form={:08X} name='{}' node={}", formId, ActorLabel(actor), NodeLabel());
        return true;
    }

    bool FocusResolver::SelectNearest(float radius) noexcept
    {
        const auto snapshot = NearbyActors(radius);
        return snapshot.count > 0 && SelectActor(snapshot.formIds[0]);
    }

    std::uint32_t FocusResolver::PickActorFormIdAtNormalized(float x, float y) const noexcept
    {
        auto* camera = RE::Main::WorldRootCamera();
        auto* processes = RE::ProcessLists::GetSingleton();
        if (!camera || !processes) return 0;

        x = std::clamp(x, 0.0F, 1.0F);
        y = std::clamp(y, 0.0F, 1.0F);
        const auto& cameraData = camera->GetRuntimeData();
        const auto& cameraData2 = camera->GetRuntimeData2();

        // OCamera-style hot path: project the Actor world bound only. Do not
        // traverse Head/Spine/Pelvis/Hand/Foot nodes for every loaded actor.
        constexpr std::uint32_t kPickMaxActors = 512;
        constexpr auto kPickBudget = std::chrono::microseconds(4000);
        constexpr float kMinWorldRadius = 20.0F;
        constexpr float kMaxWorldRadius = 4096.0F;

        const auto started = std::chrono::steady_clock::now();
        spdlog::info("M1_FOCUS PICK_BEGIN x={:.4f} y={:.4f}", x, y);

        RE::RefHandle bestHandle{};
        std::uint32_t bestFormId{};
        float bestScore = std::numeric_limits<float>::max();
        bool bestUsedHalo = false;
        std::uint32_t actorsSeen = 0;
        std::uint32_t projectedActors = 0;
        bool actorCapReached = false;
        bool budgetExceeded = false;

        processes->ForAllActors([&](RE::Actor* actor) {
            if (++actorsSeen > kPickMaxActors) {
                actorCapReached = true;
                return RE::BSContainer::ForEachResult::kStop;
            }
            if ((actorsSeen & 0x0FU) == 0U && std::chrono::steady_clock::now() - started >= kPickBudget) {
                budgetExceeded = true;
                return RE::BSContainer::ForEachResult::kStop;
            }
            if (!actor) return RE::BSContainer::ForEachResult::kContinue;
            auto* root = actor->Get3D();
            if (!root) return RE::BSContainer::ForEachResult::kContinue;
            const auto handle = actor->GetHandle().native_handle();
            if (handle == 0) return RE::BSContainer::ForEachResult::kContinue;

            const auto center = root->worldBound.center;
            const Cinema::Core::Vec3 centerCheck{ center.x, center.y, center.z };
            if (!Cinema::Core::IsFinite(centerCheck) || !std::isfinite(root->worldBound.radius)) {
                return RE::BSContainer::ForEachResult::kContinue;
            }
            const float radius = std::clamp(root->worldBound.radius, kMinWorldRadius, kMaxWorldRadius);

            float minX = std::numeric_limits<float>::max();
            float minY = std::numeric_limits<float>::max();
            float maxX = -std::numeric_limits<float>::max();
            float maxY = -std::numeric_limits<float>::max();
            float centerX{};
            float centerY{};
            float centerDepth{};
            bool centerProjected = false;
            std::uint32_t projected = 0;

            auto expand = [&](const RE::NiPoint3& point, bool isCenter = false) {
                float sx{};
                float sy{};
                float depth{};
                if (!RE::NiCamera::WorldPtToScreenPt3(
                        cameraData.worldToCam, cameraData2.port, point, sx, sy, depth, 1.0e-5F)) {
                    return;
                }
                if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(depth)) return;
                minX = std::min(minX, sx);
                minY = std::min(minY, sy);
                maxX = std::max(maxX, sx);
                maxY = std::max(maxY, sy);
                if (isCenter) {
                    centerX = sx;
                    centerY = sy;
                    centerDepth = depth;
                    centerProjected = true;
                }
                ++projected;
            };

            expand(center, true);
            const std::array<RE::NiPoint3, 6> samples{
                RE::NiPoint3{ center.x + radius, center.y, center.z },
                RE::NiPoint3{ center.x - radius, center.y, center.z },
                RE::NiPoint3{ center.x, center.y + radius, center.z },
                RE::NiPoint3{ center.x, center.y - radius, center.z },
                RE::NiPoint3{ center.x, center.y, center.z + radius },
                RE::NiPoint3{ center.x, center.y, center.z - radius }
            };
            for (const auto& sample : samples) expand(sample);

            if (!centerProjected || projected < 2) return RE::BSContainer::ForEachResult::kContinue;
            ++projectedActors;

            const float width = std::max(0.001F, maxX - minX);
            const float height = std::max(0.001F, maxY - minY);
            const float padX = std::clamp(width * 0.15F, 0.012F, 0.045F);
            const float padY = std::clamp(height * 0.15F, 0.016F, 0.050F);
            const float paddedMinX = minX - padX;
            const float paddedMaxX = maxX + padX;
            const float paddedMinY = minY - padY;
            const float paddedMaxY = maxY + padY;

            const float outsideX = x < paddedMinX ? paddedMinX - x : (x > paddedMaxX ? x - paddedMaxX : 0.0F);
            const float outsideY = y < paddedMinY ? paddedMinY - y : (y > paddedMaxY ? y - paddedMaxY : 0.0F);
            const float outsideDist2 = outsideX * outsideX + outsideY * outsideY;
            const bool inside = outsideDist2 <= 1.0e-10F;

            // A far Actor may occupy only a few pixels. Expand only the already
            // projected bound with a bounded halo; never inspect its skeleton.
            const float halo = std::clamp(std::max(width, height) * 0.25F, 0.020F, 0.035F);
            if (!inside && outsideDist2 > halo * halo) {
                return RE::BSContainer::ForEachResult::kContinue;
            }

            const float dx = x - centerX;
            const float dy = y - centerY;
            const float centerDist2 = dx * dx + dy * dy;
            const float depthBias = std::max(0.0F, centerDepth) * 0.0001F;
            const float score = (inside ? 0.0F : outsideDist2 * 4.0F) + centerDist2 + depthBias;
            if (score < bestScore) {
                bestScore = score;
                bestHandle = handle;
                bestFormId = actor->GetFormID();
                bestUsedHalo = !inside;
            }
            return RE::BSContainer::ForEachResult::kContinue;
        });

        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started).count();
        spdlog::info(
            "M1_FOCUS PICK_BROAD actorsSeen={} projectedActors={} actorCap={} budgetExceeded={} elapsedUs={}",
            actorsSeen,
            projectedActors,
            actorCapReached ? 1 : 0,
            budgetExceeded ? 1 : 0,
            elapsed);

        if (bestHandle == 0) {
            spdlog::info(
                "M1_FOCUS PICK_END result=MISS x={:.4f} y={:.4f} elapsedUs={} failSoft={}",
                x,
                y,
                elapsed,
                (actorCapReached || budgetExceeded) ? 1 : 0);
            return 0;
        }

        spdlog::info(
            "M1_FOCUS PICK_END result=HIT actor={:08X} x={:.4f} y={:.4f} score={:.6f} method={} node={} elapsedUs={} mutateMuse=0",
            bestFormId,
            x,
            y,
            bestScore,
            bestUsedHalo ? "BOUND_HALO" : "BOUND",
            NodeLabel(),
            elapsed);
        return bestFormId;
    }

    bool FocusResolver::PickAtNormalized(float x, float y) noexcept
    {
        const auto formId = PickActorFormIdAtNormalized(x, y);
        return formId != 0 && SelectActor(formId);
    }

    bool FocusResolver::ResolveNode(RE::Actor* actor, Cinema::Camera::FocusNodeKind node, RE::NiPoint3& out) noexcept
    {
        if (!actor || !actor->Get3D()) return false;
        auto tryNames = [&](std::initializer_list<const char*> names) {
            for (const auto* name : names) if (Named(actor, name, out)) return true;
            return false;
        };
        switch (node) {
        case Cinema::Camera::FocusNodeKind::Head:
            if (tryNames({ "NPC Head [Head]", "NPC Neck [Neck]", "NPC Spine2 [Spn2]", "NPC Pelvis [Pelv]" })) return true;
            break;
        case Cinema::Camera::FocusNodeKind::Spine2:
            if (tryNames({ "NPC Spine2 [Spn2]", "NPC Spine1 [Spn1]", "NPC Pelvis [Pelv]" })) return true;
            break;
        case Cinema::Camera::FocusNodeKind::Pelvis:
            if (tryNames({ "NPC Pelvis [Pelv]", "NPC Spine1 [Spn1]", "NPC Spine2 [Spn2]" })) return true;
            break;
        case Cinema::Camera::FocusNodeKind::Hands: {
            RE::NiPoint3 left{}, right{};
            const bool l = Named(actor, "NPC L Hand [LHnd]", left);
            const bool r = Named(actor, "NPC R Hand [RHnd]", right);
            if (l && r) { out = { (left.x + right.x) * 0.5F, (left.y + right.y) * 0.5F, (left.z + right.z) * 0.5F }; return true; }
            if (l) { out = left; return true; }
            if (r) { out = right; return true; }
            if (tryNames({ "NPC Spine2 [Spn2]", "NPC Pelvis [Pelv]" })) return true;
            break;
        }
        case Cinema::Camera::FocusNodeKind::Feet: {
            RE::NiPoint3 left{}, right{};
            const bool l = Named(actor, "NPC L Foot [Lft ]", left) || Named(actor, "NPC L Toe0 [LToe]", left);
            const bool r = Named(actor, "NPC R Foot [Rft ]", right) || Named(actor, "NPC R Toe0 [RToe]", right);
            if (l && r) { out = { (left.x + right.x) * 0.5F, (left.y + right.y) * 0.5F, (left.z + right.z) * 0.5F }; return true; }
            if (l) { out = left; return true; }
            if (r) { out = right; return true; }
            if (tryNames({ "NPC Pelvis [Pelv]", "NPC Spine2 [Spn2]" })) return true;
            break;
        }
        }
        const auto pos = actor->GetPosition();
        out = { pos.x, pos.y, pos.z + 80.0F };
        const Cinema::Core::Vec3 fallback{ out.x, out.y, out.z };
        return Cinema::Core::IsFinite(fallback);
    }

    bool FocusResolver::ResolveSceneGroup(Cinema::Core::SceneEpoch epoch, Cinema::Camera::FocusNodeKind node, Cinema::Camera::FocusSample& out) const noexcept
    {
        const auto sceneCount = std::min<std::uint32_t>(
            sceneActorCount_.load(std::memory_order_acquire),
            static_cast<std::uint32_t>(sceneActorHandles_.size()));
        if (sceneCount == 0) return false;

        Cinema::Core::Vec3 rootSum{};
        Cinema::Core::Vec3 nodeSum{};
        std::uint32_t valid = 0;
        for (std::uint32_t i = 0; i < sceneCount; ++i) {
            const auto handle = sceneActorHandles_[i].load(std::memory_order_acquire);
            RE::NiPointer<RE::Actor> actor;
            if (handle == 0 || !RE::LookupReferenceByHandle(handle, actor) ||
                !actor || !ActorInPlayerCameraWorld(actor.get())) continue;
            RE::NiPoint3 point{};
            if (!ResolveNode(actor.get(), node, point)) continue;
            const auto root = actor->GetPosition();
            rootSum.x += root.x; rootSum.y += root.y; rootSum.z += root.z;
            nodeSum.x += point.x; nodeSum.y += point.y; nodeSum.z += point.z;
            ++valid;
        }
        if (valid == 0) return false;
        const float inv = 1.0F / static_cast<float>(valid);
        out.rootCenter = { rootSum.x * inv, rootSum.y * inv, rootSum.z * inv };
        const Cinema::Core::Vec3 nodeCenter{ nodeSum.x * inv, nodeSum.y * inv, nodeSum.z * inv };
        out.nodeOffset = Cinema::Core::Subtract(nodeCenter, out.rootCenter);
        out.position = Cinema::Core::Add(out.rootCenter, out.nodeOffset);
        out.sceneEpoch = epoch;
        out.valid = true;
        out.splitValid = true;
        return true;
    }

    bool FocusResolver::Resolve(Cinema::Core::SceneEpoch epoch, Cinema::Camera::FocusSample& out) noexcept
    {
        out = {};
        const auto node = node_.load(std::memory_order_acquire);
        const auto kind = TargetKind();
        if (kind == FocusTargetKind::SceneGroup && ResolveSceneGroup(epoch, node, out)) return true;

        RE::NiPointer<RE::Actor> holder;
        auto* actor = ResolveActor(holder);
        if (kind == FocusTargetKind::Actor && !ActorInPlayerCameraWorld(actor)) {
            auto* player=RE::PlayerCharacter::GetSingleton();
            const auto* actorCell=actor?actor->GetParentCell():nullptr;
            const auto* playerCell=player?player->GetParentCell():nullptr;
            spdlog::warn("M1_FOCUS_STREAMING_HANDOFF actor={:08X} actorCell={:08X} playerCell={:08X} playerWorld={:08X} actorWorld={:08X} action=FOCUS_PLAYER_ONLY npcNativeAI=UNCHANGED actorTeleport=0 playerTeleport=0 cameraWorld=PLAYER",
                actor?actor->GetFormID():0U,actorCell?actorCell->GetFormID():0U,
                playerCell?playerCell->GetFormID():0U,
                player&&player->GetWorldspace()?player->GetWorldspace()->GetFormID():0U,
                actor&&actor->GetWorldspace()?actor->GetWorldspace()->GetFormID():0U);
            // An explicit handoff rather than repeated invalid samples. Actor
            // Behavior retains its separate native AI/worldspace authority.
            UsePlayer();
            actor=player;
        } else if (kind == FocusTargetKind::SceneGroup) {
            // Group participants outside Player's streaming world were skipped.
            // No valid participants means focus Player, not a stale NPC root.
            actor=RE::PlayerCharacter::GetSingleton();
        }
        RE::NiPoint3 point{};
        if (!ResolveNode(actor, node, point)) return false;
        const auto root = actor->GetPosition();
        out.rootCenter = { root.x, root.y, root.z };
        const Cinema::Core::Vec3 nodePoint{ point.x, point.y, point.z };
        out.nodeOffset = Cinema::Core::Subtract(nodePoint, out.rootCenter);
        out.position = Cinema::Core::Add(out.rootCenter, out.nodeOffset);
        out.sceneEpoch = epoch;
        out.valid = true;
        out.splitValid = true;
        return true;
    }

    std::string FocusResolver::TargetLabel() const
    {
        const auto kind = TargetKind();
        if (kind == FocusTargetKind::SceneGroup) {
            const auto sceneCount = sceneActorCount_.load(std::memory_order_acquire);
            return sceneCount == 1 ? "Scene Actor" : (sceneCount > 1 ? "All Scene Actors" : "Player");
        }
        RE::NiPointer<RE::Actor> holder;
        auto* actor = ResolveActor(holder);
        if (!actor) return "Unavailable";
        if (actor == RE::PlayerCharacter::GetSingleton()) return "Player";
        return ActorLabel(actor);
    }

    std::string FocusResolver::NodeLabel() const
    {
        switch (Node()) {
        case Cinema::Camera::FocusNodeKind::Spine2: return "Spine2";
        case Cinema::Camera::FocusNodeKind::Head: return "Head";
        case Cinema::Camera::FocusNodeKind::Pelvis: return "Pelvis";
        case Cinema::Camera::FocusNodeKind::Hands: return "Hands";
        case Cinema::Camera::FocusNodeKind::Feet: return "Feet";
        }
        return "Spine2";
    }
}
