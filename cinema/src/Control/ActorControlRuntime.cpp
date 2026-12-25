#include "Control/ActorControlRuntime.h"
#include "Control/ActorPoseRuntime.h"
#include "Control/AnimationPlayerRuntime.h"
#include "Control/ProviderHeadtrackingPolicy.h"

#include "Compat/TDMCompat.h"
#include "Focus/FocusResolver.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <utility>

namespace Cinema::Control
{
    namespace
    {
        constexpr auto kAction = RE::HighProcessData::HEAD_TRACK_TYPE::kAction;
        constexpr float kFollowRate = 8.0F;
        constexpr float kEyeFollowRate = 12.0F;
        // R45P4Y: third-person/free cameras normally sit above the face. FULL
        // shares that vertical solve with Spine2, but HEAD ONLY deliberately
        // suppresses Spine2, so feeding the identical raw camera Z makes the
        // head absorb the entire pitch and visibly look skyward.
        constexpr float kHeadOnlyCameraVerticalAimScale = 0.68F;
        constexpr float kPi = 3.14159265358979323846F;
        constexpr float kEyeYawLimit = 30.0F * (kPi / 180.0F);
        constexpr float kEyePitchLimit = 20.0F * (kPi / 180.0F);
        constexpr float kEyeOwnershipEpsilon = 0.0001F;
        constexpr float kEyeRestoreTolerance = 0.02F;
        constexpr const char* kGraphHeadTrackSpine = "bHeadTrackSpine";
        constexpr const char* kGraphHeadTracking = "bHeadTracking";
        constexpr const char* kGraphTdmHeadtracking = "tdmHeadtrackingBehavior";
        constexpr float kTerminalHeadtrackRestoreDelaySeconds = 0.08F;
        constexpr std::uint8_t kTerminalHeadtrackRestoreFrames = 2U;

        // Skyrim SE 1.5.97 native positional-headtrack pair:
        //   AIProcess::SetHeadtrackTarget(Actor*, NiPoint3&) = 38850
        //   AIProcess::ClearHeadTrackTarget()                = 38852
        // Cinema writes through the first overload, so release must use its
        // matching AIProcess clear. HighProcessData::ClearHeadtrackTarget(kAction)
        // clears a different object-target channel and cannot retire this state.
        void ClearPositionalHeadtrackTarget(RE::AIProcess* process) noexcept
        {
            if (!process) return;
            using func_t = void (*)(RE::AIProcess*);
            static REL::Relocation<func_t> clear{ RELOCATION_ID(38852, 39889) };
            clear(process);
        }

        constexpr std::uint8_t kBoundaryRestoreSpine = 1U << 0U;
        constexpr std::uint8_t kBoundaryRestoreNeck = 1U << 1U;
        constexpr std::uint8_t kBoundaryRestoreHead = 1U << 2U;
        constexpr std::uint8_t kBoundaryRestoreAll =
            kBoundaryRestoreSpine | kBoundaryRestoreNeck | kBoundaryRestoreHead;

        void TraceProcessTrackingPhase(RE::Actor* actor, const char* phase) noexcept
        {
            if (!actor || !phase) return;
            const auto snapshot = ActorControlRuntime::GetSingleton().Snapshot();
            if (snapshot.headLook == ActorHeadLookMode::Off ||
                snapshot.headMotion != ActorHeadLookMotion::EyeOnly ||
                snapshot.actorFormId == 0U ||
                actor->GetFormID() != snapshot.actorFormId) {
                return;
            }

            bool spine = false;
            bool tracking = false;
            bool tdm = false;
            const bool spineReadable = actor->GetGraphVariableBool(
                RE::BSFixedString(kGraphHeadTrackSpine), spine);
            const bool trackingReadable = actor->GetGraphVariableBool(
                RE::BSFixedString(kGraphHeadTracking), tracking);
            const bool tdmReadable = actor->GetGraphVariableBool(
                RE::BSFixedString(kGraphTdmHeadtracking), tdm);
            const bool solver = actor->AsActorState() ? actor->AsActorState()->actorState2.headTracking : false;

            spdlog::info(
                "M1_HEADTRACK_WRITER_TRACE phase={} actor={:08X} motion=EYE_ONLY graph={{spine:{}:{} tracking:{}:{} tdm:{}:{}}} solverHeadtracking={} mutation=0",
                phase,
                actor->GetFormID(),
                spineReadable ? 1 : 0, spine ? 1 : 0,
                trackingReadable ? 1 : 0, tracking ? 1 : 0,
                tdmReadable ? 1 : 0, tdm ? 1 : 0,
                solver ? 1 : 0);
        }

        struct CharacterHeadtrackAuthorityBoundaryHook final
        {
            static void Thunk(RE::Character* actor, float delta, RE::NiAVObject* object3D)
            {
                auto& runtime = ActorControlRuntime::GetSingleton();
                TraceProcessTrackingPhase(actor, "PROCESS_PRE");
                runtime.BeginHeadtrackAuthorityBoundary(actor);
                Original(actor, delta, object3D);
                TraceProcessTrackingPhase(actor, "PROCESS_POST_NATIVE");
                runtime.EndHeadtrackAuthorityBoundary(actor);
                ActorPoseRuntime::GetSingleton().ApplyPostAnimation(actor, false);
                TraceProcessTrackingPhase(actor, "PROCESS_POST_BOUNDARY");
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        struct PlayerHeadtrackAuthorityBoundaryHook final
        {
            static void Thunk(RE::PlayerCharacter* actor, float delta, RE::NiAVObject* object3D)
            {
                auto& runtime = ActorControlRuntime::GetSingleton();
                TraceProcessTrackingPhase(actor, "PROCESS_PRE");
                runtime.BeginHeadtrackAuthorityBoundary(actor);
                Original(actor, delta, object3D);
                TraceProcessTrackingPhase(actor, "PROCESS_POST_NATIVE");
                runtime.EndHeadtrackAuthorityBoundary(actor);
                ActorPoseRuntime::GetSingleton().ApplyPostAnimation(actor, false);
                TraceProcessTrackingPhase(actor, "PROCESS_POST_BOUNDARY");
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        // Skyrim FaceGen modifier indices. These map directly to the four TRI
        // eye-look morph channels documented by BSFaceGenKeyframeMultiple:
        // LookDown=8, LookLeft=9, LookRight=10, LookUp=11.
        constexpr std::array<std::uint32_t, 4> kEyeMorphIndices{ 8U, 9U, 10U, 11U };

        [[nodiscard]] RE::NiPoint3 HeadPosition(RE::Actor* actor) noexcept
        {
            if (!actor) return {};
            if (auto* root = actor->Get3D()) {
                if (auto* eye = root->GetObjectByName(RE::BSFixedString("NPCEyeBone"))) {
                    return eye->world.translate;
                }
                if (auto* head = root->GetObjectByName(RE::BSFixedString("NPC Head [Head]"))) {
                    return head->world.translate;
                }
            }
            auto point = actor->GetPosition();
            point.z += 96.0F;
            return point;
        }

        [[nodiscard]] RE::NiAVObject* HeadOrientationNode(RE::Actor* actor) noexcept
        {
            if (!actor) return nullptr;
            auto* root = actor->Get3D();
            if (!root) return nullptr;
            if (auto* head = root->GetObjectByName(RE::BSFixedString("NPC Head [Head]"))) return head;
            return root;
        }

        [[nodiscard]] bool Finite(const RE::NiPoint3& p) noexcept
        {
            return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        }

        [[nodiscard]] float Clamp01(float value) noexcept
        {
            return std::clamp(value, 0.0F, 1.0F);
        }

        [[nodiscard]] bool Near(float lhs, float rhs, float epsilon = kEyeRestoreTolerance) noexcept
        {
            return std::fabs(lhs - rhs) <= epsilon;
        }

        void LogHeadtrackProcessState(RE::Actor* actor, const char* phase) noexcept
        {
            if (!actor) return;
            auto* process = actor->GetActorRuntimeData().currentProcess;
            if (!process || !process->high) {
                spdlog::info(
                    "M1_ACTOR_CONTROL headProcess=UNAVAILABLE actor={:08X} phase={}",
                    actor->GetFormID(), phase ? phase : "UNKNOWN");
                return;
            }

            auto* high = process->high;
            spdlog::info(
                "M1_ACTOR_CONTROL headProcess=STATE actor={:08X} phase={} targets={{default:{} action:{} script:{} combat:{} dialogue:{} procedure:{}}} tracked={{default:{} action:{} script:{} combat:{} dialogue:{} procedure:{}}} timers={{target:{:.3f} hold:{:.3f} offset:{:.3f}}}",
                actor->GetFormID(), phase ? phase : "UNKNOWN",
                high->headTrackTarget[0] ? 1 : 0,
                high->headTrackTarget[1] ? 1 : 0,
                high->headTrackTarget[2] ? 1 : 0,
                high->headTrackTarget[3] ? 1 : 0,
                high->headTrackTarget[4] ? 1 : 0,
                high->headTrackTarget[5] ? 1 : 0,
                high->headTracked[0] ? 1 : 0,
                high->headTracked[1] ? 1 : 0,
                high->headTracked[2] ? 1 : 0,
                high->headTracked[3] ? 1 : 0,
                high->headTracked[4] ? 1 : 0,
                high->headTracked[5] ? 1 : 0,
                high->headTrackTargetTimer,
                high->headTrackHoldOffsetHoldTimer,
                high->headTrackTargetOffsetTimer);
        }
    }

    ActorControlRuntime& ActorControlRuntime::GetSingleton() noexcept
    {
        static ActorControlRuntime runtime;
        return runtime;
    }

    std::string ActorControlRuntime::ActorLabel(RE::Actor* actor)
    {
        if (!actor) return "None";
        if (const auto* name = actor->GetDisplayFullName(); name && *name) return name;
        char buffer[32]{};
        std::snprintf(buffer, sizeof(buffer), "Actor %08X", actor->GetFormID());
        return buffer;
    }

    const char* ActorControlRuntime::ModeLabel(ActorHeadLookMode mode) noexcept
    {
        switch (mode) {
        case ActorHeadLookMode::Camera: return "CAMERA";
        case ActorHeadLookMode::Player: return "PLAYER";
        case ActorHeadLookMode::NearbyActor: return "NEARBY";
        case ActorHeadLookMode::Off:
        default: return "OFF";
        }
    }

    const char* ActorControlRuntime::MotionLabel(ActorHeadLookMotion motion) noexcept
    {
        switch (motion) {
        case ActorHeadLookMotion::Full: return "FULL";
        case ActorHeadLookMotion::EyeOnly: return "EYE ONLY";
        case ActorHeadLookMotion::HeadOnly:
        default: return "HEAD ONLY";
        }
    }

    const char* ActorControlRuntime::TargetNodeLabel(ActorHeadLookTargetNode node) noexcept
    {
        switch (node) {
        case ActorHeadLookTargetNode::Eyes: return "EYES";
        case ActorHeadLookTargetNode::Head: return "HEAD";
        case ActorHeadLookTargetNode::Spine2: return "SPINE2";
        case ActorHeadLookTargetNode::Pelvis: return "PELVIS";
        case ActorHeadLookTargetNode::LeftHand: return "L HAND";
        case ActorHeadLookTargetNode::RightHand: return "R HAND";
        case ActorHeadLookTargetNode::LeftFoot: return "L FOOT";
        case ActorHeadLookTargetNode::RightFoot: return "R FOOT";
        }
        return "EYES";
    }

    const char* ActorControlRuntime::TargetLogLabel(ActorHeadLookMode mode) const noexcept
    {
        switch (mode) {
        case ActorHeadLookMode::Camera: return "CAMERA_WORLD";
        case ActorHeadLookMode::Player: return "PLAYER_HEAD";
        case ActorHeadLookMode::NearbyActor: return "NEARBY_ACTOR_HEAD";
        case ActorHeadLookMode::Off:
        default: return "NONE";
        }
    }

    void ActorControlRuntime::Touch() noexcept
    {
        ++revision_;
    }

    void ActorControlRuntime::Bump(std::string status)
    {
        if (status_ == status) return;
        status_ = std::move(status);
        Touch();
    }

    RE::Actor* ActorControlRuntime::ResolveControlledActor() const noexcept
    {
        auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
        if (auto* actor = focus.ControlledActor()) return actor;

        // OCinema starts with SceneGroup framing. Head Look is an explicit actor
        // mutation, so never pick an arbitrary NPC from a multi-actor group.
        // Player is the one safe implicit participant: when Player belongs to
        // the provider actor set, Head Look can bind Player without mutating the
        // camera Muse/group framing. This removes the hidden "pick Muse first"
        // requirement for the common Player OStim case.
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (player && focus.TargetKind() == Cinema::Focus::FocusTargetKind::SceneGroup && focus.IsSceneActor(player)) {
            return player;
        }
        return nullptr;
    }

    RE::Actor* ActorControlRuntime::ResolveNearbyTargetActor() const noexcept
    {
        if (!headTargetActorHandle_) return nullptr;
        auto targetPtr = headTargetActorHandle_.get();
        auto* target = targetPtr.get();
        if (!target || !target->Get3D() || target->GetFormID() != headTargetActorFormId_) return nullptr;
        return target;
    }

    void ActorControlRuntime::AcquireHeadlookGraphPolicy(RE::Actor* actor) noexcept
    {
        graphOverrideOwned_ = false;
        graphProviderScene_ = false;
        graphSpineOwned_ = false;
        graphTrackingOwned_ = false;
        graphTdmOwned_ = false;
        graphSpineValid_ = false;
        graphTrackingValid_ = false;
        graphTdmValid_ = false;
        graphSpineOriginal_ = false;
        graphTrackingOriginal_ = false;
        graphTdmOriginal_ = false;
        graphSpineDesired_ = false;
        graphTrackingDesired_ = false;
        graphTdmDesired_ = false;

        if (!actor) return;

        auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
        const bool isProviderActor = focus.IsSceneActor(actor);
        const auto motionPolicy = ResolveHeadLookMotionPolicy(requestedMotion_);
        const bool providerBridge = ProviderHeadtrackingPolicy::ShouldBridgeGraph(isProviderActor, ownsActionHeadtrack_);
        const bool actionGraphPolicy = ownsActionHeadtrack_ && motionPolicy.usesActionHeadtrack;
        const bool eyeOnlyGraphPolicy = ownsEyeMorph_ && requestedMotion_ == ActorHeadLookMotion::EyeOnly;
        if (!providerBridge && !actionGraphPolicy && !eyeOnlyGraphPolicy) return;

        // Cinema owns the action headtrack only after the foreign-action guard
        // passes, so it is safe to claim the two graph gates for the duration of
        // that lease even outside providers. This fixes FULL/HEAD ONLY silently
        // doing nothing on setups where another animation stack left bHeadTracking
        // disabled. Original values are restored cooperatively on release.
        graphProviderScene_ = isProviderActor;
        graphSpineValid_ = actor->GetGraphVariableBool(RE::BSFixedString(kGraphHeadTrackSpine), graphSpineOriginal_);
        graphTrackingValid_ = actor->GetGraphVariableBool(RE::BSFixedString(kGraphHeadTracking), graphTrackingOriginal_);
        graphTdmValid_ = actor->GetGraphVariableBool(RE::BSFixedString(kGraphTdmHeadtracking), graphTdmOriginal_);

        graphSpineDesired_ = motionPolicy.spineContribution;
        graphTrackingDesired_ = motionPolicy.headTrackingGraph;
        graphTdmDesired_ = motionPolicy.usesActionHeadtrack;

        // FULL opens spine + headtracking. HEAD ONLY keeps the look-at pipeline
        // alive while suppressing bHeadTrackSpine, removing torso contribution.
        // Provider participants additionally bridge tdmHeadtrackingBehavior.
        if (graphSpineValid_) {
            graphSpineOwned_ = actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTrackSpine), graphSpineDesired_);
        }
        if (graphTrackingValid_) {
            graphTrackingOwned_ = actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTracking), graphTrackingDesired_);
        }
        if (isProviderActor && graphTdmValid_) {
            graphTdmOwned_ = actor->SetGraphVariableBool(RE::BSFixedString(kGraphTdmHeadtracking), graphTdmDesired_);
        }
        graphOverrideOwned_ = graphSpineOwned_ || graphTrackingOwned_ || graphTdmOwned_;

        spdlog::info(
            "M1_ACTOR_CONTROL {}={} actor={:08X} motion={} observed={{spine:{} tracking:{} tdm:{}}} desired={{spine:{} tracking:{} tdm:{}}} owned={{spine:{} tracking:{} tdm:{}}}",
            isProviderActor ? "providerHeadtrackGraph" : "headMotionGraph",
            graphOverrideOwned_ ? "OVERRIDE" : "UNAVAILABLE", actor->GetFormID(), MotionLabel(requestedMotion_),
            graphSpineOriginal_ ? 1 : 0, graphTrackingOriginal_ ? 1 : 0, graphTdmOriginal_ ? 1 : 0,
            graphSpineDesired_ ? 1 : 0, graphTrackingDesired_ ? 1 : 0, graphTdmDesired_ ? 1 : 0,
            graphSpineOwned_ ? 1 : 0, graphTrackingOwned_ ? 1 : 0, graphTdmOwned_ ? 1 : 0);
    }

    void ActorControlRuntime::UpdateHeadlookGraphPolicyForMotion(RE::Actor* actor) noexcept
    {
        if (!actor || (!ownsActionHeadtrack_ && !ownsEyeMorph_)) return;
        if (!graphOverrideOwned_) {
            AcquireHeadlookGraphPolicy(actor);
            return;
        }

        const auto policy = ResolveHeadLookMotionPolicy(requestedMotion_);
        graphSpineDesired_ = policy.spineContribution;
        graphTrackingDesired_ = policy.headTrackingGraph;
        graphTdmDesired_ = policy.usesActionHeadtrack;

        bool wroteSpine = false;
        bool wroteTracking = false;
        bool wroteTdm = false;
        if (graphSpineOwned_ && graphSpineValid_) {
            wroteSpine = actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTrackSpine), graphSpineDesired_);
        }
        if (graphTrackingOwned_ && graphTrackingValid_) {
            wroteTracking = actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTracking), graphTrackingDesired_);
        }
        if (graphTdmOwned_ && graphTdmValid_) {
            wroteTdm = actor->SetGraphVariableBool(RE::BSFixedString(kGraphTdmHeadtracking), graphTdmDesired_);
        }

        spdlog::info(
            "M1_ACTOR_CONTROL headMotionGraph=HANDOFF actor={:08X} motion={} preserveActionTarget=1 desired={{spine:{} tracking:{} tdm:{}}} writes={{spine:{} tracking:{} tdm:{}}}",
            actor->GetFormID(), MotionLabel(requestedMotion_),
            graphSpineDesired_ ? 1 : 0, graphTrackingDesired_ ? 1 : 0, graphTdmDesired_ ? 1 : 0,
            wroteSpine ? 1 : 0, wroteTracking ? 1 : 0, wroteTdm ? 1 : 0);
    }

    void ActorControlRuntime::MaintainHeadlookGraphPolicy(RE::Actor* actor) noexcept
    {
        if (!graphOverrideOwned_ || !actor || (!ownsActionHeadtrack_ && !ownsEyeMorph_)) return;

        const bool isProviderActor = Cinema::Focus::FocusResolver::GetSingleton().IsSceneActor(actor);
        if (isProviderActor != graphProviderScene_) {
            ReleaseHeadlookGraphPolicy(actor, false);
            AcquireHeadlookGraphPolicy(actor);
            return;
        }

        unsigned reassertMask = 0;
        bool value = false;
        if (graphSpineOwned_ && actor->GetGraphVariableBool(RE::BSFixedString(kGraphHeadTrackSpine), value) && value != graphSpineDesired_) {
            if (actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTrackSpine), graphSpineDesired_)) reassertMask |= 0x1U;
        }
        if (graphTrackingOwned_ && actor->GetGraphVariableBool(RE::BSFixedString(kGraphHeadTracking), value) && value != graphTrackingDesired_) {
            if (actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTracking), graphTrackingDesired_)) reassertMask |= 0x2U;
        }
        if (graphTdmOwned_ && actor->GetGraphVariableBool(RE::BSFixedString(kGraphTdmHeadtracking), value) && value != graphTdmDesired_) {
            if (actor->SetGraphVariableBool(RE::BSFixedString(kGraphTdmHeadtracking), graphTdmDesired_)) reassertMask |= 0x4U;
        }
        if (reassertMask != 0) {
            spdlog::info(
                "M1_ACTOR_CONTROL {}=REASSERT actor={:08X} motion={} mask=0x{:X}",
                graphProviderScene_ ? "providerHeadtrackGraph" : "headMotionGraph",
                actor->GetFormID(), MotionLabel(requestedMotion_), reassertMask);
        }
    }

    void ActorControlRuntime::ReleaseHeadlookGraphPolicy(RE::Actor* actor, bool providerTerminalHandoff) noexcept
    {
        if (!graphOverrideOwned_) return;

        const bool terminalProviderHandoff = graphProviderScene_ && providerTerminalHandoff;
        const bool shouldRestore = ProviderHeadtrackingPolicy::ShouldRestoreObservedGraphState(
            graphOverrideOwned_, terminalProviderHandoff);

        if (actor && shouldRestore) {
            bool restoredSpine = false;
            bool restoredTracking = false;
            bool restoredTdm = false;
            if (graphSpineOwned_ && graphSpineValid_) {
                restoredSpine = actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTrackSpine), graphSpineOriginal_);
            }
            if (graphTrackingOwned_ && graphTrackingValid_) {
                restoredTracking = actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTracking), graphTrackingOriginal_);
            }
            if (graphTdmOwned_ && graphTdmValid_) {
                restoredTdm = actor->SetGraphVariableBool(RE::BSFixedString(kGraphTdmHeadtracking), graphTdmOriginal_);
            }
            spdlog::info(
                "M1_ACTOR_CONTROL {}=RESTORE actor={:08X} motion={} values={{spine:{} tracking:{} tdm:{}}} result={{spine:{} tracking:{} tdm:{}}}",
                graphProviderScene_ ? "providerHeadtrackGraph" : "headMotionGraph",
                actor->GetFormID(), MotionLabel(requestedMotion_),
                graphSpineOriginal_ ? 1 : 0, graphTrackingOriginal_ ? 1 : 0, graphTdmOriginal_ ? 1 : 0,
                restoredSpine ? 1 : 0, restoredTracking ? 1 : 0, restoredTdm ? 1 : 0);
        } else if (actor && terminalProviderHandoff) {
            spdlog::info(
                "M1_ACTOR_CONTROL providerHeadtrackGraph=HANDOFF actor={:08X} motion={} restore=SKIP reason=PROVIDER_TERMINAL",
                actor->GetFormID(), MotionLabel(requestedMotion_));
        }

        graphOverrideOwned_ = false;
        graphProviderScene_ = false;
        graphSpineOwned_ = false;
        graphTrackingOwned_ = false;
        graphTdmOwned_ = false;
        graphSpineValid_ = false;
        graphTrackingValid_ = false;
        graphTdmValid_ = false;
        graphSpineOriginal_ = false;
        graphTrackingOriginal_ = false;
        graphTdmOriginal_ = false;
        graphSpineDesired_ = false;
        graphTrackingDesired_ = false;
        graphTdmDesired_ = false;
    }

    void ActorControlRuntime::CompleteDeferredTerminalHeadtrackRestore(const char* reason) noexcept
    {
        if (!terminalHeadtrackRestorePending_) return;

        const auto actorFormId = terminalHeadtrackActorFormId_;
        bool actorValid = false;
        RE::Actor* actor = nullptr;
        if (terminalHeadtrackActorHandle_) {
            auto actorPtr = terminalHeadtrackActorHandle_.get();
            actor = actorPtr.get();
            actorValid = actor && actor->GetFormID() == actorFormId;
        }

        const bool hadGraphLease = graphOverrideOwned_;
        if (hadGraphLease) {
            // A missing actor cannot safely receive graph writes. Still retire
            // Cinema's bookkeeping so a stale lease can never bleed into the
            // next controlled actor.
            ReleaseHeadlookGraphPolicy(actorValid ? actor : nullptr, false);
        }

        bool tdmReleased = false;
        if (tdmHeadtrackingIsolated_) {
            Cinema::Compat::TDMCompat::GetSingleton().ReleaseHeadtrackingDisable();
            tdmHeadtrackingIsolated_ = false;
            tdmReleased = true;
        }

        spdlog::info(
            "M1_ACTOR_CONTROL terminalHeadtrackRestore=APPLIED actor={:08X} reason={} actorValid={} graphLease={} tdmReleased={} afterReleasedMainFrames=2+",
            actorFormId,
            reason ? reason : "UNKNOWN",
            actorValid ? 1 : 0,
            hadGraphLease ? 1 : 0,
            tdmReleased ? 1 : 0);

        terminalHeadtrackRestorePending_ = false;
        terminalHeadtrackActorHandle_.reset();
        terminalHeadtrackActorFormId_ = 0U;
        terminalHeadtrackRestoreDelaySeconds_ = 0.0F;
        terminalHeadtrackRestoreFrames_ = 0U;
        Touch();
    }

    void ActorControlRuntime::TickDeferredTerminalHeadtrack(float dt) noexcept
    {
        if (!terminalHeadtrackRestorePending_) return;

        // A new Cinema head-look request must never inherit the previous
        // session's graph lease. Finish the old handoff before the new bind.
        if (requestedMode_ != ActorHeadLookMode::Off || ownsActionHeadtrack_ || ownsEyeMorph_) {
            CompleteDeferredTerminalHeadtrackRestore("NEW_CINEMA_HEADTRACK_AUTHORITY");
            return;
        }

        if (terminalHeadtrackRestoreFrames_ > 0U) {
            --terminalHeadtrackRestoreFrames_;
        }
        terminalHeadtrackRestoreDelaySeconds_ -= std::clamp(dt, 0.0F, 0.1F);
        if (terminalHeadtrackRestoreFrames_ > 0U || terminalHeadtrackRestoreDelaySeconds_ > 0.0F) {
            return;
        }

        CompleteDeferredTerminalHeadtrackRestore("SETTLED_AFTER_MAIN_UPDATE");
    }

    bool ActorControlRuntime::AcquireEyeMorphChannels(RE::Actor* actor) noexcept
    {
        eyeMorphOriginalValid_ = false;
        eyeMorphSmoothedValid_ = false;
        std::fill(std::begin(eyeMorphOriginal_), std::end(eyeMorphOriginal_), 0.0F);
        std::fill(std::begin(eyeMorphWritten_), std::end(eyeMorphWritten_), 0.0F);
        std::fill(std::begin(eyeMorphSmoothed_), std::end(eyeMorphSmoothed_), 0.0F);

        if (!actor) return false;
        auto* face = actor->GetFaceGenAnimationData();
        if (!face || !face->modifierKeyFrame.values || face->modifierKeyFrame.count <= kEyeMorphIndices.back()) {
            spdlog::warn(
                "M1_ACTOR_CONTROL eyeMorph=DENIED actor={:08X} reason=FACEGEN_CHANNELS_UNAVAILABLE",
                actor->GetFormID());
            return false;
        }

        for (std::size_t i = 0; i < kEyeMorphIndices.size(); ++i) {
            eyeMorphOriginal_[i] = face->modifierKeyFrame.values[kEyeMorphIndices[i]];
            eyeMorphWritten_[i] = eyeMorphOriginal_[i];
        }
        eyeMorphOriginalValid_ = true;
        spdlog::info(
            "M1_ACTOR_CONTROL eyeMorph=ACQUIRED actor={:08X} channels=LookDown,LookLeft,LookRight,LookUp original=({:.3f},{:.3f},{:.3f},{:.3f})",
            actor->GetFormID(), eyeMorphOriginal_[0], eyeMorphOriginal_[1], eyeMorphOriginal_[2], eyeMorphOriginal_[3]);
        return true;
    }

    void ActorControlRuntime::WriteEyeMorphChannels(RE::Actor* actor, const RE::NiPoint3& target, float dt) noexcept
    {
        if (!ownsEyeMorph_ || !eyeMorphOriginalValid_ || !actor) return;
        auto* face = actor->GetFaceGenAnimationData();
        if (!face || !face->modifierKeyFrame.values || face->modifierKeyFrame.count <= kEyeMorphIndices.back()) return;

        auto* orientation = HeadOrientationNode(actor);
        if (!orientation) return;
        const auto origin = HeadPosition(actor);
        RE::NiPoint3 direction{ target.x - origin.x, target.y - origin.y, target.z - origin.z };
        const float lengthSq = direction.x * direction.x + direction.y * direction.y + direction.z * direction.z;
        if (!std::isfinite(lengthSq) || lengthSq < 0.0001F) return;
        const float invLength = 1.0F / std::sqrt(lengthSq);
        direction.x *= invLength;
        direction.y *= invLength;
        direction.z *= invLength;

        const auto local = orientation->world.rotate.Transpose() * direction;
        const float planar = std::sqrt(std::max(0.000001F, local.x * local.x + local.y * local.y));
        const float yaw = std::atan2(local.x, local.y);
        const float pitch = std::atan2(local.z, planar);

        float desired[4]{};
        if (pitch < 0.0F) desired[0] = Clamp01(-pitch / kEyePitchLimit); // LookDown
        if (yaw < 0.0F) desired[1] = Clamp01(-yaw / kEyeYawLimit);       // LookLeft
        if (yaw > 0.0F) desired[2] = Clamp01(yaw / kEyeYawLimit);        // LookRight
        if (pitch > 0.0F) desired[3] = Clamp01(pitch / kEyePitchLimit);  // LookUp

        // A tiny non-visible ownership marker keeps the four-eye group explicit
        // at dead center instead of allowing vanilla random-eye motion to leak in.
        if ((desired[0] + desired[1] + desired[2] + desired[3]) < kEyeOwnershipEpsilon) {
            desired[3] = kEyeOwnershipEpsilon;
        }

        const float safeDt = std::clamp(dt, 0.0F, 0.1F);
        const float alpha = 1.0F - std::exp(-kEyeFollowRate * safeDt);
        if (!eyeMorphSmoothedValid_) {
            std::copy(std::begin(desired), std::end(desired), std::begin(eyeMorphSmoothed_));
            eyeMorphSmoothedValid_ = true;
        } else {
            for (std::size_t i = 0; i < 4; ++i) {
                eyeMorphSmoothed_[i] += (desired[i] - eyeMorphSmoothed_[i]) * alpha;
            }
        }

        for (std::size_t i = 0; i < kEyeMorphIndices.size(); ++i) {
            const float value = Clamp01(eyeMorphSmoothed_[i]);
            face->modifierKeyFrame.SetValue(kEyeMorphIndices[i], value);
            eyeMorphWritten_[i] = value;
        }
    }

    void ActorControlRuntime::ReleaseEyeMorphChannels(RE::Actor* actor) noexcept
    {
        if (!eyeMorphOriginalValid_ || !actor) {
            eyeMorphOriginalValid_ = false;
            eyeMorphSmoothedValid_ = false;
            return;
        }

        auto* face = actor->GetFaceGenAnimationData();
        unsigned restoredMask = 0;
        unsigned preservedMask = 0;
        if (face && face->modifierKeyFrame.values && face->modifierKeyFrame.count > kEyeMorphIndices.back()) {
            for (std::size_t i = 0; i < kEyeMorphIndices.size(); ++i) {
                const auto index = kEyeMorphIndices[i];
                const float current = face->modifierKeyFrame.values[index];
                if (Near(current, eyeMorphWritten_[i])) {
                    face->modifierKeyFrame.SetValue(index, eyeMorphOriginal_[i]);
                    restoredMask |= (1U << static_cast<unsigned>(i));
                } else {
                    // Cooperative cleanup: if another FaceGen writer changed a
                    // channel while Cinema owned Eye Only, preserve that value.
                    preservedMask |= (1U << static_cast<unsigned>(i));
                }
            }
        }

        spdlog::info(
            "M1_ACTOR_CONTROL eyeMorph=RELEASED actor={:08X} restoredMask=0x{:X} preserveForeignMask=0x{:X}",
            actor->GetFormID(), restoredMask, preservedMask);
        eyeMorphOriginalValid_ = false;
        eyeMorphSmoothedValid_ = false;
        std::fill(std::begin(eyeMorphOriginal_), std::end(eyeMorphOriginal_), 0.0F);
        std::fill(std::begin(eyeMorphWritten_), std::end(eyeMorphWritten_), 0.0F);
        std::fill(std::begin(eyeMorphSmoothed_), std::end(eyeMorphSmoothed_), 0.0F);
    }

    bool ActorControlRuntime::BindActor(RE::Actor* actor) noexcept
    {
        if (!actor || !actor->Get3D()) {
            Bump("ACTOR UNAVAILABLE");
            return false;
        }

        if (terminalHeadtrackRestorePending_) {
            CompleteDeferredTerminalHeadtrackRestore("REACQUIRE_ACTION_HEADTRACK");
        }

        auto* process = actor->GetActorRuntimeData().currentProcess;
        if (!process || !process->high) {
            Bump("ACTOR PROCESS UNAVAILABLE");
            return false;
        }

        const bool isPlayer = actor == RE::PlayerCharacter::GetSingleton();
        if (isPlayer) {
            auto& tdm = Cinema::Compat::TDMCompat::GetSingleton();
            if (!tdm.AcquireHeadtrackingDisable()) {
                // TDM is compatibility isolation, not a hard Head Look
                // dependency. Continue unisolated and expose the condition in
                // diagnostics instead of making Head Look silently unusable.
                spdlog::warn(
                    "M1_ACTOR_CONTROL headLook=TDM_ISOLATION_UNAVAILABLE actor={:08X} continuing=1",
                    actor->GetFormID());
                tdmHeadtrackingIsolated_ = false;
            } else {
                tdmHeadtrackingIsolated_ = tdm.HeadtrackingDisableOwned();
            }
        } else if (tdmHeadtrackingIsolated_) {
            Cinema::Compat::TDMCompat::GetSingleton().ReleaseHeadtrackingDisable();
            tdmHeadtrackingIsolated_ = false;
        }

        // Never destroy an action headtrack that already belongs to Skyrim,
        // dialogue, animation, or another mod. Cinema fails closed.
        const auto actionIndex = static_cast<std::size_t>(kAction);
        const bool foreignTracked = process->high->headTracked[actionIndex];
        const auto foreignTarget = process->high->headTrackTarget[actionIndex];
        if (foreignTracked || foreignTarget) {
            spdlog::warn(
                "M1_ACTOR_CONTROL headLook=DENIED actor={:08X} reason=ACTION_HEADTRACK_BUSY headTracked={} objectTargetHandle=0x{:08X} providerActor={} tdmIsolated={} retry=250ms",
                actor->GetFormID(), foreignTracked ? 1 : 0, static_cast<std::uint32_t>(foreignTarget.native_handle()),
                Cinema::Focus::FocusResolver::GetSingleton().IsSceneActor(actor) ? 1 : 0,
                tdmHeadtrackingIsolated_ ? 1 : 0);
            // If we only acquired TDM isolation for this failed bind, give it
            // back immediately. Retrying must never strand a compatibility lease.
            if (isPlayer && tdmHeadtrackingIsolated_ && !ownsEyeMorph_) {
                Cinema::Compat::TDMCompat::GetSingleton().ReleaseHeadtrackingDisable();
                tdmHeadtrackingIsolated_ = false;
            }
            Bump("HEAD LOOK BUSY / FOREIGN ACTION");
            return false;
        }

        controlledActorHandle_ = actor->GetHandle();
        controlledActorFormId_ = actor->GetFormID();
        actorLabel_ = ActorLabel(actor);
        ownsActionHeadtrack_ = true;
        smoothedTargetValid_ = false;
        postReleaseBoundaryFrames_ = 0U;
        postReleaseBoundaryActorHandle_.reset();
        if (!graphOverrideOwned_) AcquireHeadlookGraphPolicy(actor);
        else UpdateHeadlookGraphPolicyForMotion(actor);
        Touch();

        const bool providerPlayerFallback =
            actor == RE::PlayerCharacter::GetSingleton() &&
            Cinema::Focus::FocusResolver::GetSingleton().TargetKind() == Cinema::Focus::FocusTargetKind::SceneGroup;
        spdlog::info(
            "M1_ACTOR_CONTROL actor=BOUND form={:08X} name='{}' headLook={} motion={} authority=SKYRIM_HEADTRACK tdmHeadtrackingIsolation={} controlledSource={}",
            controlledActorFormId_, actorLabel_, static_cast<unsigned>(requestedMode_), MotionLabel(requestedMotion_),
            tdmHeadtrackingIsolated_ ? 1 : 0, providerPlayerFallback ? "PROVIDER_PLAYER_FALLBACK" : "MUSE");
        return true;
    }

    bool ActorControlRuntime::BindEyeMorphActor(RE::Actor* actor) noexcept
    {
        if (!actor || !actor->Get3D()) {
            Bump("ACTOR UNAVAILABLE");
            return false;
        }

        if (terminalHeadtrackRestorePending_) {
            CompleteDeferredTerminalHeadtrackRestore("REACQUIRE_EYE_HEADTRACK");
        }

        const bool isPlayer = actor == RE::PlayerCharacter::GetSingleton();
        const bool tdmWasOwned = tdmHeadtrackingIsolated_;
        if (isPlayer) {
            auto& tdm = Cinema::Compat::TDMCompat::GetSingleton();
            if (!tdm.AcquireHeadtrackingDisable()) {
                spdlog::warn(
                    "M1_ACTOR_CONTROL eyeMorph=TDM_ISOLATION_UNAVAILABLE actor={:08X} continuing=1",
                    actor->GetFormID());
                tdmHeadtrackingIsolated_ = false;
            } else {
                tdmHeadtrackingIsolated_ = tdm.HeadtrackingDisableOwned();
            }
        } else if (tdmHeadtrackingIsolated_) {
            Cinema::Compat::TDMCompat::GetSingleton().ReleaseHeadtrackingDisable();
            tdmHeadtrackingIsolated_ = false;
        }

        if (!AcquireEyeMorphChannels(actor)) {
            if (isPlayer && !tdmWasOwned && tdmHeadtrackingIsolated_ && !ownsActionHeadtrack_) {
                Cinema::Compat::TDMCompat::GetSingleton().ReleaseHeadtrackingDisable();
                tdmHeadtrackingIsolated_ = false;
            }
            Bump("EYE MORPH UNAVAILABLE");
            return false;
        }

        controlledActorHandle_ = actor->GetHandle();
        controlledActorFormId_ = actor->GetFormID();
        actorLabel_ = ActorLabel(actor);
        ownsEyeMorph_ = true;
        smoothedTargetValid_ = false;
        postReleaseBoundaryFrames_ = 0U;
        postReleaseBoundaryActorHandle_.reset();
        if (requestedMotion_ == ActorHeadLookMotion::EyeOnly) {
            if (!graphOverrideOwned_) AcquireHeadlookGraphPolicy(actor);
            else UpdateHeadlookGraphPolicyForMotion(actor);
        }
        Touch();

        spdlog::info(
            "M1_ACTOR_CONTROL actor=BOUND form={:08X} name='{}' headLook={} motion={} authority=FACEGEN_EYES tdmHeadtrackingIsolation={}",
            controlledActorFormId_, actorLabel_, static_cast<unsigned>(requestedMode_), MotionLabel(requestedMotion_),
            tdmHeadtrackingIsolated_ ? 1 : 0);
        return true;
    }

    bool ActorControlRuntime::InstallHeadtrackAuthorityBoundary() noexcept
    {
        static bool installed = false;
        if (installed) return true;
        if (REL::Module::get().version() != REL::Version{ 1, 5, 97, 0 }) {
            spdlog::critical("M1_HEADTRACK_BOUNDARY install=FAIL reason=RUNTIME_MISMATCH");
            return false;
        }

        REL::Relocation<std::uintptr_t> characterVtbl{ RE::VTABLE_Character[0] };
        REL::Relocation<std::uintptr_t> playerVtbl{ RE::VTABLE_PlayerCharacter[0] };
        CharacterHeadtrackAuthorityBoundaryHook::Original =
            characterVtbl.write_vfunc(0x122, CharacterHeadtrackAuthorityBoundaryHook::Thunk);
        PlayerHeadtrackAuthorityBoundaryHook::Original =
            playerVtbl.write_vfunc(0x122, PlayerHeadtrackAuthorityBoundaryHook::Thunk);
        installed = true;
        spdlog::info(
            "M1_HEADTRACK_BOUNDARY install=PASS characterPrev=0x{:X} playerPrev=0x{:X} slot=0x122 contract=CAPTURE_NATIVE_SELECTIVE_RESTORE",
            CharacterHeadtrackAuthorityBoundaryHook::Original.address(),
            PlayerHeadtrackAuthorityBoundaryHook::Original.address());
        return true;
    }

    void ActorControlRuntime::BeginHeadtrackAuthorityBoundary(RE::Actor* actor) noexcept
    {
        boundaryRestoreActive_ = false;
        boundaryPostRelease_ = false;
        boundaryRestoreMask_ = 0U;
        boundarySpine2_ = {};
        boundaryNeck_ = {};
        boundaryHead_ = {};
        if (!actor || !actor->Get3D()) return;
        std::uint8_t restoreMask = 0U;
        bool postRelease = false;
        if (requestedMode_ != ActorHeadLookMode::Off &&
            actor->GetFormID() == controlledActorFormId_) {
            if (requestedMotion_ == ActorHeadLookMotion::HeadOnly && ownsActionHeadtrack_) {
                restoreMask = kBoundaryRestoreSpine;
            }
        } else if (postReleaseBoundaryFrames_ > 0U && postReleaseBoundaryActorHandle_) {
            auto releaseActorPtr = postReleaseBoundaryActorHandle_.get();
            if (releaseActorPtr && releaseActorPtr.get() == actor) {
                restoreMask = kBoundaryRestoreAll;
                postRelease = true;
            }
        }
        if (restoreMask == 0U) return;

        auto* root3D = actor->Get3D();
        auto capture = [&](const char* name, BoundaryPoseSnapshot& snapshot) noexcept {
            if (auto* node = root3D->GetObjectByName(RE::BSFixedString(name))) {
                snapshot.node = RE::NiPointer<RE::NiAVObject>(node);
                snapshot.local = node->local;
                snapshot.valid = true;
            }
        };
        if ((restoreMask & kBoundaryRestoreSpine) != 0U) capture("NPC Spine2 [Spn2]", boundarySpine2_);
        if ((restoreMask & kBoundaryRestoreNeck) != 0U) capture("NPC Neck [Neck]", boundaryNeck_);
        if ((restoreMask & kBoundaryRestoreHead) != 0U) capture("NPC Head [Head]", boundaryHead_);

        boundaryGraphSpineReadable_ = actor->GetGraphVariableBool(
            RE::BSFixedString(kGraphHeadTrackSpine), boundaryGraphSpineValue_);
        boundaryGraphTrackingReadable_ = actor->GetGraphVariableBool(
            RE::BSFixedString(kGraphHeadTracking), boundaryGraphTrackingValue_);
        boundaryGraphTdmReadable_ = actor->GetGraphVariableBool(
            RE::BSFixedString(kGraphTdmHeadtracking), boundaryGraphTdmValue_);

        // Capture happened before any Cinema mutation. From this point until
        // EndHeadtrackAuthorityBoundary, native ProcessTracking sees only the
        // components Cinema still owns. Released components remain represented
        // by the animation pose captured above.
        if ((restoreMask & kBoundaryRestoreSpine) != 0U && boundaryGraphSpineReadable_) {
            actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTrackSpine), false);
        }
        if ((restoreMask & kBoundaryRestoreHead) != 0U) {
            if (boundaryGraphTrackingReadable_) {
                actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTracking), false);
            }
            if (tdmHeadtrackingIsolated_ && boundaryGraphTdmReadable_) {
                actor->SetGraphVariableBool(RE::BSFixedString(kGraphTdmHeadtracking), false);
            }
            if (auto* state = actor->AsActorState()) {
                state->actorState2.headTracking = false;
            }
        }

        boundaryActorFormId_ = actor->GetFormID();
        boundaryRestoreMask_ = restoreMask;
        boundaryPostRelease_ = postRelease;
        boundaryRestoreActive_ = boundarySpine2_.valid || boundaryNeck_.valid || boundaryHead_.valid;
    }

    void ActorControlRuntime::EndHeadtrackAuthorityBoundary(RE::Actor* actor) noexcept
    {
        if (!boundaryRestoreActive_ || !actor || actor->GetFormID() != boundaryActorFormId_) return;

        RE::NiPoint3 headBefore{};
        RE::NiPoint3 headAfterNative{};
        RE::NiPoint3 spineBefore{};
        RE::NiPoint3 spineAfterNative{};
        bool headBeforeValid = false;
        bool headAfterValid = false;
        bool spineBeforeValid = false;
        bool spineAfterValid = false;
        if (boundaryHead_.valid && boundaryHead_.node) {
            headBeforeValid = boundaryHead_.local.rotate.ToEulerAnglesXYZ(headBefore);
            headAfterValid = boundaryHead_.node->local.rotate.ToEulerAnglesXYZ(headAfterNative);
        }
        if (boundarySpine2_.valid && boundarySpine2_.node) {
            spineBeforeValid = boundarySpine2_.local.rotate.ToEulerAnglesXYZ(spineBefore);
            spineAfterValid = boundarySpine2_.node->local.rotate.ToEulerAnglesXYZ(spineAfterNative);
        }

        // Parent-to-child local restore preserves the live animation pose that
        // existed at this exact ProcessTracking boundary. No neutral/default
        // pose is synthesized.
        if ((boundaryRestoreMask_ & kBoundaryRestoreSpine) != 0U &&
            boundarySpine2_.valid && boundarySpine2_.node) {
            boundarySpine2_.node->local = boundarySpine2_.local;
        }
        if ((boundaryRestoreMask_ & kBoundaryRestoreNeck) != 0U &&
            boundaryNeck_.valid && boundaryNeck_.node) {
            boundaryNeck_.node->local = boundaryNeck_.local;
        }
        if ((boundaryRestoreMask_ & kBoundaryRestoreHead) != 0U &&
            boundaryHead_.valid && boundaryHead_.node) {
            boundaryHead_.node->local = boundaryHead_.local;
        }

        RE::NiAVObject* highestRestored = nullptr;
        if ((boundaryRestoreMask_ & kBoundaryRestoreSpine) != 0U &&
            boundarySpine2_.valid && boundarySpine2_.node) highestRestored = boundarySpine2_.node.get();
        else if ((boundaryRestoreMask_ & kBoundaryRestoreNeck) != 0U &&
            boundaryNeck_.valid && boundaryNeck_.node) highestRestored = boundaryNeck_.node.get();
        else if ((boundaryRestoreMask_ & kBoundaryRestoreHead) != 0U &&
            boundaryHead_.valid && boundaryHead_.node) highestRestored = boundaryHead_.node.get();
        if (highestRestored) {
            RE::NiUpdateData updateData{};
            updateData.time = 0.0F;
            updateData.flags = RE::NiUpdateData::Flag::kDirty;
            highestRestored->UpdateWorldData(&updateData);
        }

        // Restore the exact graph values observed before ProcessTracking.
        // Eye Only release no longer depends on this boundary. R44 clears the
        // same AIProcess positional channel that Cinema writes (38850 -> 38852).
        if (boundaryGraphSpineReadable_) {
            actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTrackSpine), boundaryGraphSpineValue_);
        }
        if (boundaryGraphTrackingReadable_) {
            actor->SetGraphVariableBool(RE::BSFixedString(kGraphHeadTracking), boundaryGraphTrackingValue_);
        }
        if (tdmHeadtrackingIsolated_ && boundaryGraphTdmReadable_) {
            actor->SetGraphVariableBool(RE::BSFixedString(kGraphTdmHeadtracking), boundaryGraphTdmValue_);
        }
        if ((boundaryRestoreMask_ & kBoundaryRestoreHead) != 0U) {
            if (auto* state = actor->AsActorState()) state->actorState2.headTracking = false;
        }

        if (boundaryTelemetryFrames_ > 0U || boundaryPostRelease_) {
            if (boundaryTelemetryFrames_ > 0U) --boundaryTelemetryFrames_;
            spdlog::info(
                "M1_HEADTRACK_BOUNDARY restore=APPLIED actor={:08X} motion={} mask=0x{:X} postRelease={} headEuler={{pre:{}:{:.4f},{:.4f},{:.4f} native:{}:{:.4f},{:.4f},{:.4f}}} spineEuler={{pre:{}:{:.4f},{:.4f},{:.4f} native:{}:{:.4f},{:.4f},{:.4f}}} graphObserved={{spine:{}:{} tracking:{}:{} tdm:{}:{}}}",
                actor->GetFormID(), MotionLabel(requestedMotion_), boundaryRestoreMask_, boundaryPostRelease_ ? 1 : 0,
                headBeforeValid ? 1 : 0, headBefore.x, headBefore.y, headBefore.z,
                headAfterValid ? 1 : 0, headAfterNative.x, headAfterNative.y, headAfterNative.z,
                spineBeforeValid ? 1 : 0, spineBefore.x, spineBefore.y, spineBefore.z,
                spineAfterValid ? 1 : 0, spineAfterNative.x, spineAfterNative.y, spineAfterNative.z,
                boundaryGraphSpineReadable_ ? 1 : 0, boundaryGraphSpineValue_ ? 1 : 0,
                boundaryGraphTrackingReadable_ ? 1 : 0, boundaryGraphTrackingValue_ ? 1 : 0,
                boundaryGraphTdmReadable_ ? 1 : 0, boundaryGraphTdmValue_ ? 1 : 0);
        }

        if (boundaryPostRelease_ && postReleaseBoundaryFrames_ > 0U) {
            --postReleaseBoundaryFrames_;
            if (postReleaseBoundaryFrames_ == 0U) postReleaseBoundaryActorHandle_.reset();
        }
        boundaryRestoreActive_ = false;
        boundaryPostRelease_ = false;
        boundaryRestoreMask_ = 0U;
    }

    void ActorControlRuntime::ResetPositionalHeadtrackState(
        RE::Actor* actor,
        const char* reason,
        bool clearSolver) noexcept
    {
        if (!actor) return;
        auto* process = actor->GetActorRuntimeData().currentProcess;
        if (!process || !process->high) return;
        auto* high = process->high;
        const auto before = high->headTrackTargetOffset;
        const float beforeHold = high->headTrackHoldOffsetHoldTimer;
        const float beforeOffsetTimer = high->headTrackTargetOffsetTimer;
        bool solverBefore = false;
        if (auto* actorState = actor->AsActorState()) {
            solverBefore = actorState->actorState2.headTracking;
            if (clearSolver) actorState->actorState2.headTracking = false;
        }
        high->headTrackTargetOffset = {};
        high->headTrackHoldOffsetHoldTimer = 0.0F;
        high->headTrackTargetOffsetTimer = 0.0F;
        const bool solverAfter = actor->AsActorState() ? actor->AsActorState()->actorState2.headTracking : false;
        spdlog::info(
            "M1_ACTOR_CONTROL positionalHeadtrack=RESET actor={:08X} reason={} clearSolver={} beforeOffset=({:.2f},{:.2f},{:.2f}) beforeTimers={{hold:{:.3f} offset:{:.3f}}} afterTimers={{hold:{:.3f} offset:{:.3f}}} solverHeadtracking={{before:{} after:{}}}",
            actor->GetFormID(), reason ? reason : "UNKNOWN", clearSolver ? 1 : 0,
            before.x, before.y, before.z, beforeHold, beforeOffsetTimer,
            high->headTrackHoldOffsetHoldTimer, high->headTrackTargetOffsetTimer,
            solverBefore ? 1 : 0, solverAfter ? 1 : 0);
    }

    void ActorControlRuntime::DropActorHeadtrackOwnership(
        bool preserveForeignTarget,
        bool providerTerminalHandoff,
        bool defaultHold) noexcept
    {
        if (ownsActionHeadtrack_ && controlledActorHandle_) {
            auto actorPtr = controlledActorHandle_.get();
            if (auto* actor = actorPtr.get()) {
                const bool retainEyeOnlyGraphSuppression =
                    !providerTerminalHandoff &&
                    ownsEyeMorph_ &&
                    requestedMotion_ == ActorHeadLookMotion::EyeOnly;
                const bool deferTerminalGraphRestore =
                    terminalHeadtrackRestorePending_ &&
                    terminalHeadtrackActorFormId_ == actor->GetFormID();

                bool positionalCleared = false;
                bool actionCleared = false;
                const char* graphLeaseLabel =
                    retainEyeOnlyGraphSuppression ? "EYE_ONLY_SUPPRESS" :
                    (deferTerminalGraphRestore ? "DEFERRED_TERMINAL" : "RESTORE");
                if (!preserveForeignTarget) {
                    if (auto* process = actor->GetActorRuntimeData().currentProcess; process) {
                        LogHeadtrackProcessState(actor, "POSITIONAL_CLEAR_BEFORE");

                        // Cinema writes the live look point through
                        // AIProcess::SetHeadtrackTarget(Actor*, NiPoint3&) [38850].
                        // Retire that exact native channel with its paired clearer
                        // [38852]. Clearing only HighProcessData::kAction does not
                        // touch the positional target and is why prior Eye Only
                        // builds left the last head pose resident.
                        ClearPositionalHeadtrackTarget(process);
                        positionalCleared = true;

                        if (process->high) {
                            const auto actionIndex = static_cast<std::size_t>(kAction);
                            if (process->high->headTrackTarget[actionIndex]) {
                                // Cinema owns the positional look-point channel, not
                                // HighProcessData::kAction object targets. A real
                                // object target is foreign and must be preserved.
                                preserveForeignTarget = true;
                            }
                        }

                        ResetPositionalHeadtrackState(
                            actor,
                            retainEyeOnlyGraphSuppression ?
                                "EYE_ONLY_POSITIONAL_CLEAR_38852" :
                                "ACTION_AUTHORITY_RELEASE_38852",
                            true);
                        LogHeadtrackProcessState(actor, "POSITIONAL_CLEAR_AFTER");

                        spdlog::info(
                            "M1_ACTOR_CONTROL positionalHeadtrack=CLEARED actor={:08X} writerReloc=38850 clearReloc=38852 positionalClear={} actionClear={} preserveForeign={} motion={} graphLease={}",
                            actor->GetFormID(),
                            positionalCleared ? 1 : 0,
                            actionCleared ? 1 : 0,
                            preserveForeignTarget ? 1 : 0,
                            MotionLabel(requestedMotion_),
                            graphLeaseLabel);
                    }
                }

                // R45P4X ordering invariant: retire Cinema's positional solver
                // before native graph ownership is returned. Terminal Head Only
                // keeps the graph suppressed until a later completed Main::Update.
                if (retainEyeOnlyGraphSuppression) {
                    UpdateHeadlookGraphPolicyForMotion(actor);
                } else if (!deferTerminalGraphRestore) {
                    ReleaseHeadlookGraphPolicy(actor, providerTerminalHandoff);
                }

                spdlog::info(
                    "M1_ACTOR_CONTROL actor=RELEASED form={:08X} authority=SKYRIM_HEADTRACK positionalClear={} actionClear={} preserveForeign={} defaultHold={} graphLease={}",
                    actor->GetFormID(),
                    positionalCleared ? 1 : 0,
                    actionCleared ? 1 : 0,
                    preserveForeignTarget ? 1 : 0,
                    defaultHold ? 1 : 0,
                    graphLeaseLabel);
            }
        }

        ownsActionHeadtrack_ = false;
        if (!ownsEyeMorph_) {
            controlledActorHandle_.reset();
            controlledActorFormId_ = 0;
            actorLabel_ = "None";
            smoothedTargetValid_ = false;
            retryAccumulator_ = 0.0F;
        }
        Touch();
    }

    void ActorControlRuntime::DropEyeMorphOwnership(bool) noexcept
    {
        if (ownsEyeMorph_ && controlledActorHandle_) {
            auto actorPtr = controlledActorHandle_.get();
            if (auto* actor = actorPtr.get()) {
                if (!ownsActionHeadtrack_ && graphOverrideOwned_ &&
                    !terminalHeadtrackRestorePending_) {
                    ReleaseHeadlookGraphPolicy(actor, false);
                }
                ReleaseEyeMorphChannels(actor);
                spdlog::info(
                    "M1_ACTOR_CONTROL actor=RELEASED form={:08X} authority=FACEGEN_EYES",
                    actor->GetFormID());
            }
        }

        ownsEyeMorph_ = false;
        if (!ownsActionHeadtrack_) {
            controlledActorHandle_.reset();
            controlledActorFormId_ = 0;
            actorLabel_ = "None";
            smoothedTargetValid_ = false;
            retryAccumulator_ = 0.0F;
        }
        Touch();
    }

    void ActorControlRuntime::ReleaseActorHeadtrack(bool providerTerminalHandoff) noexcept
    {
        DropActorHeadtrackOwnership(false, providerTerminalHandoff);

        if (tdmHeadtrackingIsolated_) {
            Cinema::Compat::TDMCompat::GetSingleton().ReleaseHeadtrackingDisable();
            tdmHeadtrackingIsolated_ = false;
            Touch();
        }
    }

    void ActorControlRuntime::ReleaseActiveHeadlook(
        bool providerTerminalHandoff,
        bool terminalRelease) noexcept
    {
        const bool deferTerminalHeadtrackRestore =
            terminalRelease &&
            !providerTerminalHandoff &&
            requestedMotion_ == ActorHeadLookMotion::HeadOnly &&
            ownsActionHeadtrack_ &&
            graphOverrideOwned_ &&
            controlledActorHandle_;

        if (controlledActorHandle_) {
            postReleaseBoundaryActorHandle_ = controlledActorHandle_;
            postReleaseBoundaryFrames_ = kTerminalHeadtrackRestoreFrames;
            boundaryTelemetryFrames_ = std::max<std::uint16_t>(boundaryTelemetryFrames_, 4U);
        }

        if (deferTerminalHeadtrackRestore) {
            terminalHeadtrackRestorePending_ = true;
            terminalHeadtrackActorHandle_ = controlledActorHandle_;
            terminalHeadtrackActorFormId_ = controlledActorFormId_;
            terminalHeadtrackRestoreFrames_ = kTerminalHeadtrackRestoreFrames;
            terminalHeadtrackRestoreDelaySeconds_ = kTerminalHeadtrackRestoreDelaySeconds;
            spdlog::info(
                "M1_ACTOR_CONTROL terminalHeadtrackRestore=ARMED actor={:08X} motion={} settleFrames={} delay={:.2f} graphLease=HELD tdmLease={}",
                terminalHeadtrackActorFormId_,
                MotionLabel(requestedMotion_),
                terminalHeadtrackRestoreFrames_,
                terminalHeadtrackRestoreDelaySeconds_,
                tdmHeadtrackingIsolated_ ? 1 : 0);
        }

        // HEAD ONLY can own both Skyrim action headtracking and FaceGen eyes.
        // Phase A retires Cinema's positional + FaceGen writers now. Phase B
        // returns the native graph/TDM lease from TickDeferredTerminalHeadtrack.
        if (ownsActionHeadtrack_) DropActorHeadtrackOwnership(false, providerTerminalHandoff);
        if (ownsEyeMorph_) DropEyeMorphOwnership(providerTerminalHandoff);
        if (!ownsActionHeadtrack_ && !ownsEyeMorph_) {
            controlledActorHandle_.reset();
            controlledActorFormId_ = 0;
            actorLabel_ = "None";
            smoothedTargetValid_ = false;
            retryAccumulator_ = 0.0F;
        }

        if (tdmHeadtrackingIsolated_ && !terminalHeadtrackRestorePending_) {
            Cinema::Compat::TDMCompat::GetSingleton().ReleaseHeadtrackingDisable();
            tdmHeadtrackingIsolated_ = false;
            Touch();
        }
    }

    void ActorControlRuntime::ClearNearbyTarget() noexcept
    {
        if (!headTargetActorHandle_ && headTargetActorFormId_ == 0 && headTargetActorLabel_ == "None") return;
        headTargetActorHandle_.reset();
        headTargetActorFormId_ = 0;
        headTargetActorLabel_ = "None";
        Touch();
    }

    bool ActorControlRuntime::ResolveActorNodePosition(RE::Actor* actor, ActorHeadLookTargetNode node, RE::NiPoint3& out) noexcept
    {
        if (!actor) return false;
        auto* root = actor->Get3D();
        if (!root) return false;

        auto named = [&](const char* name) -> bool {
            if (!name) return false;
            if (auto* object = root->GetObjectByName(RE::BSFixedString(name))) {
                out = object->world.translate;
                return Finite(out);
            }
            return false;
        };

        switch (node) {
        case ActorHeadLookTargetNode::Eyes:
            if (named("NPCEyeBone") || named("NPC Head [Head]")) return true;
            break;
        case ActorHeadLookTargetNode::Head:
            if (named("NPC Head [Head]") || named("NPC Neck [Neck]")) return true;
            break;
        case ActorHeadLookTargetNode::Spine2:
            if (named("NPC Spine2 [Spn2]") || named("NPC Spine1 [Spn1]")) return true;
            break;
        case ActorHeadLookTargetNode::Pelvis:
            if (named("NPC Pelvis [Pelv]") || named("NPC Spine1 [Spn1]")) return true;
            break;
        case ActorHeadLookTargetNode::LeftHand:
            if (named("NPC L Hand [LHnd]")) return true;
            break;
        case ActorHeadLookTargetNode::RightHand:
            if (named("NPC R Hand [RHnd]")) return true;
            break;
        case ActorHeadLookTargetNode::LeftFoot:
            if (named("NPC L Foot [Lft ]") || named("NPC L Toe0 [LToe]")) return true;
            break;
        case ActorHeadLookTargetNode::RightFoot:
            if (named("NPC R Foot [Rft ]") || named("NPC R Toe0 [RToe]")) return true;
            break;
        }

        // Target-node selection is explicit. Do not silently jump to another
        // unrelated body region; fall back only to the historical eye/head
        // anchor so Head Look remains usable on non-standard skeletons.
        out = HeadPosition(actor);
        return Finite(out);
    }

    bool ActorControlRuntime::ResolveTargetPosition(ActorHeadLookMode mode, RE::NiPoint3& out) const noexcept
    {
        if (mode == ActorHeadLookMode::Camera) {
            if (auto* camera = RE::Main::WorldRootCamera()) {
                out = camera->world.translate;
                return Finite(out);
            }
            return false;
        }

        if (mode == ActorHeadLookMode::Player) {
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player || player->GetFormID() == controlledActorFormId_) return false;
            return ResolveActorNodePosition(player, requestedTargetNode_, out);
        }

        if (mode == ActorHeadLookMode::NearbyActor) {
            auto* target = ResolveNearbyTargetActor();
            if (!target || target->GetFormID() == controlledActorFormId_) return false;
            return ResolveActorNodePosition(target, requestedTargetNode_, out);
        }

        return false;
    }

    void ActorControlRuntime::ArmHeadtrackDiagnostic(const char* reason) noexcept
    {
        headTransitionTelemetryFrames_ = 360U;
        auto& animationRuntime = AnimationPlayerRuntime::GetSingleton();
        animationRuntime.ArmHeadtrackClipDiagnostic(ResolveControlledActor());
        const auto anim = animationRuntime.Snapshot();
        spdlog::info(
            "M1_ACTOR_CONTROL headDiag=ARMED actor={:08X} motion={} reason={} animation={{active:{} state:{} current:'{}' status:'{}'}} frames={}",
            controlledActorFormId_, MotionLabel(requestedMotion_), reason ? reason : "UNKNOWN",
            anim.active ? 1 : 0, static_cast<unsigned>(anim.runState),
            anim.currentLabel, anim.status, headTransitionTelemetryFrames_);
    }

    bool ActorControlRuntime::SetHeadLookMotion(ActorHeadLookMotion motion) noexcept
    {
        if (requestedMotion_ == motion) {
            Bump(std::string("HEAD MOTION ") + MotionLabel(motion));
            return true;
        }

        const auto activeMode = requestedMode_;
        const auto previousMotion = requestedMotion_;
        if (activeMode == ActorHeadLookMode::Off) {
            requestedMotion_ = motion;
            Touch();
            Bump(std::string("HEAD MOTION ") + MotionLabel(motion));
            spdlog::info("M1_ACTOR_CONTROL headMotion={} headLook=OFF", MotionLabel(motion));
            return true;
        }

        auto* actor = ResolveControlledActor();
        if (!actor || !actor->Get3D()) {
            Bump("ACTOR UNAVAILABLE");
            return false;
        }

        const auto nextPolicy = ResolveHeadLookMotionPolicy(motion);
        ArmHeadtrackDiagnostic("MOTION_SWITCH");
        const auto animationDiag = AnimationPlayerRuntime::GetSingleton().Snapshot();
        spdlog::info(
            "M1_ACTOR_CONTROL headTransition=BEGIN actor={:08X} from={} to={} telemetryFrames={} animation={{active:{} state:{} current:'{}' status:'{}'}}",
            actor->GetFormID(), MotionLabel(previousMotion), MotionLabel(motion), headTransitionTelemetryFrames_,
            animationDiag.active ? 1 : 0, static_cast<unsigned>(animationDiag.runState),
            animationDiag.currentLabel, animationDiag.status);
        LogHeadtrackProcessState(actor, "MOTION_SWITCH_BEFORE");
        const bool hadAction = ownsActionHeadtrack_;
        const bool hadEyes = ownsEyeMorph_;
        bool acquiredAction = false;
        bool acquiredEyes = false;

        // Publish the requested motion before acquiring a newly-required
        // authority so BindActor/BindEyeMorphActor configure the new policy.
        requestedMotion_ = motion;

        // Acquire new authorities first. This guarantees that switching modes
        // never creates a frame where Cinema owns neither head nor eye motion.
        if (nextPolicy.usesActionHeadtrack && !ownsActionHeadtrack_) {
            if (!BindActor(actor)) {
                requestedMotion_ = previousMotion;
                Bump("HEAD MOTION HANDOFF FAILED / ACTION");
                return false;
            }
            acquiredAction = true;
        }
        if (nextPolicy.usesFaceGenEyes && !ownsEyeMorph_) {
            if (BindEyeMorphActor(actor)) {
                acquiredEyes = true;
            } else if (nextPolicy.eyeMorphRequired) {
                if (acquiredAction && !hadAction) {
                    DropActorHeadtrackOwnership(false, false, false);
                }
                requestedMotion_ = previousMotion;
                Bump("HEAD MOTION HANDOFF FAILED / EYES");
                return false;
            } else {
                spdlog::warn(
                    "M1_ACTOR_CONTROL headMotion={} eyeAssist=UNAVAILABLE fallback=NATIVE_HEADTRACK_EYES",
                    MotionLabel(motion));
            }
        }

        // R41: HEAD ONLY keeps Action headtracking while the boundary
        // restores animation-owned Spine2. HEAD/FULL -> EYE ONLY stops Cinema
        // target writes first, then keeps the native Head solver alive briefly
        // with Spine2 excluded so Skyrim can return Head/Neck naturally before
        // steady Eye Only disables the solver and retains FaceGen eyes only.
        boundaryTelemetryFrames_ = 16U;
        if (nextPolicy.usesActionHeadtrack && ownsActionHeadtrack_) {
            UpdateHeadlookGraphPolicyForMotion(actor);
            LogHeadtrackProcessState(actor, "ACTION_MODE_POST_GRAPH");
        } else if (!nextPolicy.usesActionHeadtrack && ownsActionHeadtrack_) {
            DropActorHeadtrackOwnership(false, false, false);
        }

        if (!nextPolicy.usesFaceGenEyes && ownsEyeMorph_) {
            DropEyeMorphOwnership(false);
        }

        smoothedTargetValid_ = false;
        retryAccumulator_ = 0.0F;
        Touch();
        Bump(std::string("HEAD MOTION ") + MotionLabel(motion));
        spdlog::info(
            "M1_ACTOR_CONTROL headMotion=HANDOFF from={} to={} headLook={} previous={{action:{} eyes:{}}} acquired={{action:{} eyes:{}}} final={{action:{} eyes:{}}} stalePoseHold=DENY",
            MotionLabel(previousMotion), MotionLabel(motion), ModeLabel(activeMode),
            hadAction ? 1 : 0, hadEyes ? 1 : 0,
            acquiredAction ? 1 : 0, acquiredEyes ? 1 : 0,
            ownsActionHeadtrack_ ? 1 : 0, ownsEyeMorph_ ? 1 : 0);
        return true;
    }

    bool ActorControlRuntime::SetHeadLookTargetNode(ActorHeadLookTargetNode node) noexcept
    {
        if (requestedTargetNode_ == node) {
            Bump(std::string("HEAD TARGET NODE ") + TargetNodeLabel(node));
            return true;
        }

        requestedTargetNode_ = node;
        smoothedTargetValid_ = false;
        Touch();
        Bump(std::string("HEAD TARGET NODE ") + TargetNodeLabel(node));
        const auto* player = RE::PlayerCharacter::GetSingleton();
        const std::uint32_t targetForm = requestedMode_ == ActorHeadLookMode::NearbyActor ? headTargetActorFormId_ :
            (requestedMode_ == ActorHeadLookMode::Player && player ? player->GetFormID() : 0U);
        spdlog::info(
            "M1_ACTOR_CONTROL headTargetNode={} headLook={} targetActor={:08X}",
            TargetNodeLabel(node), ModeLabel(requestedMode_), targetForm);
        return true;
    }

    bool ActorControlRuntime::SetHeadLookMode(ActorHeadLookMode mode) noexcept
    {
        if (mode == ActorHeadLookMode::Off) {
            requestedMode_ = mode;
            ReleaseActiveHeadlook();
            Bump("HEAD LOOK OFF");
            spdlog::info("M1_ACTOR_CONTROL headLook=OFF motion={}", MotionLabel(requestedMotion_));
            return true;
        }

        auto* actor = ResolveControlledActor();
        if (!actor) {
            // Keep the requested target mode armed. If the user selects a Muse
            // after opening Head Look, Tick() will bind automatically instead of
            // silently reverting the UI back to OFF.
            requestedMode_ = mode;
            ReleaseActiveHeadlook();
            Bump("SELECT SINGLE ACTOR / MUSE");
            auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
            const bool providerGroup = focus.TargetKind() == Cinema::Focus::FocusTargetKind::SceneGroup;
            const bool playerParticipant = RE::PlayerCharacter::GetSingleton() && focus.IsSceneActor(RE::PlayerCharacter::GetSingleton());
            spdlog::warn(
                "M1_ACTOR_CONTROL headLook=DENIED reason=MUSE_NOT_SINGLE_ACTOR providerSceneGroup={} playerParticipant={} hint={}",
                providerGroup ? 1 : 0, playerParticipant ? 1 : 0,
                providerGroup ? "SELECT_PARTICIPANT_MUSE" : "SELECT_MUSE");
            return false;
        }

        if (mode == ActorHeadLookMode::Player && actor == RE::PlayerCharacter::GetSingleton()) {
            Bump("PLAYER CANNOT LOOK AT SELF");
            spdlog::warn("M1_ACTOR_CONTROL headLook=DENIED actor=PLAYER reason=SELF_TARGET");
            return false;
        }

        if (mode == ActorHeadLookMode::NearbyActor) {
            auto* target = ResolveNearbyTargetActor();
            if (!target) {
                Bump("SELECT NEARBY HEAD TARGET");
                spdlog::warn("M1_ACTOR_CONTROL headLook=DENIED reason=NEARBY_TARGET_UNAVAILABLE");
                return false;
            }
            if (target->GetFormID() == actor->GetFormID()) {
                Bump("ACTOR CANNOT LOOK AT SELF");
                spdlog::warn(
                    "M1_ACTOR_CONTROL headLook=DENIED actor={:08X} reason=SELF_TARGET_NEARBY",
                    actor->GetFormID());
                return false;
            }
        }

        if (controlledActorFormId_ != 0 && controlledActorFormId_ != actor->GetFormID()) {
            ReleaseActiveHeadlook();
        }

        requestedMode_ = mode;
        const auto motionPolicy = ResolveHeadLookMotionPolicy(requestedMotion_);

        if (motionPolicy.usesActionHeadtrack && !ownsActionHeadtrack_) {
            if (!BindActor(actor)) {
                retryAccumulator_ = 0.0F;
                return false;
            }
        }

        if (motionPolicy.usesFaceGenEyes && !ownsEyeMorph_) {
            const bool eyeBound = BindEyeMorphActor(actor);
            if (!eyeBound && motionPolicy.eyeMorphRequired) {
                ReleaseActiveHeadlook();
                retryAccumulator_ = 0.0F;
                return false;
            }
            if (!eyeBound) {
                spdlog::warn(
                    "M1_ACTOR_CONTROL eyeAssist=UNAVAILABLE actor={:08X} motion={} fallback=NATIVE_HEADTRACK_EYES",
                    actor->GetFormID(), MotionLabel(requestedMotion_));
            }
        }

        smoothedTargetValid_ = false;
        Bump(std::string("HEAD LOOK ") + ModeLabel(mode));
        ArmHeadtrackDiagnostic("HEADLOOK_ACTIVATE");
        boundaryTelemetryFrames_ = 16U;
        spdlog::info(
            "M1_ACTOR_CONTROL headLook={} actor={:08X} target={} targetNode={} motion={} targetActor={:08X} targetName='{}' eyeAssist={}",
            ModeLabel(mode), actor->GetFormID(), TargetLogLabel(mode), TargetNodeLabel(requestedTargetNode_), MotionLabel(requestedMotion_),
            mode == ActorHeadLookMode::NearbyActor ? headTargetActorFormId_ : 0U,
            mode == ActorHeadLookMode::NearbyActor ? headTargetActorLabel_ : "None",
            ownsEyeMorph_ ? 1 : 0);
        return true;
    }

    bool ActorControlRuntime::SetNearbyHeadLookTarget(std::uint32_t formId) noexcept
    {
        auto* target = RE::TESForm::LookupByID<RE::Actor>(formId);
        if (!target || !target->Get3D()) {
            Bump("HEAD TARGET UNAVAILABLE");
            spdlog::warn(
                "M1_ACTOR_CONTROL headLook=DENIED targetActor={:08X} reason=NEARBY_TARGET_UNAVAILABLE",
                formId);
            return false;
        }

        auto* controlled = ResolveControlledActor();
        if (!controlled) {
            Bump("SELECT SINGLE ACTOR / MUSE");
            auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
            spdlog::warn(
                "M1_ACTOR_CONTROL headLook=DENIED reason=MUSE_NOT_SINGLE_ACTOR providerSceneGroup={} hint=SELECT_PARTICIPANT_MUSE",
                focus.TargetKind() == Cinema::Focus::FocusTargetKind::SceneGroup ? 1 : 0);
            return false;
        }
        if (controlled->GetFormID() == target->GetFormID()) {
            Bump("ACTOR CANNOT LOOK AT SELF");
            spdlog::warn(
                "M1_ACTOR_CONTROL headLook=DENIED actor={:08X} targetActor={:08X} reason=SELF_TARGET_NEARBY",
                controlled->GetFormID(), target->GetFormID());
            return false;
        }

        const auto handle = target->GetHandle();
        if (!handle) {
            Bump("HEAD TARGET UNAVAILABLE");
            return false;
        }

        headTargetActorHandle_ = handle;
        headTargetActorFormId_ = target->GetFormID();
        headTargetActorLabel_ = ActorLabel(target);
        smoothedTargetValid_ = false;
        Touch();

        spdlog::info(
            "M1_ACTOR_CONTROL headTarget=SELECTED form={:08X} name='{}' controlled={:08X}",
            headTargetActorFormId_, headTargetActorLabel_, controlled->GetFormID());
        return SetHeadLookMode(ActorHeadLookMode::NearbyActor);
    }

    void ActorControlRuntime::Tick(float dt) noexcept
    {
        if (requestedMode_ == ActorHeadLookMode::Off) return;

        auto* actor = ResolveControlledActor();
        if (!actor) {
            if (ownsActionHeadtrack_ || ownsEyeMorph_ || controlledActorFormId_ != 0 || tdmHeadtrackingIsolated_) {
                ReleaseActiveHeadlook();
            }
            Bump("SELECT SINGLE ACTOR");
            return;
        }

        if (requestedMode_ == ActorHeadLookMode::Player && actor == RE::PlayerCharacter::GetSingleton()) {
            ReleaseActiveHeadlook();
            Bump("PLAYER CANNOT LOOK AT SELF");
            return;
        }

        if (requestedMode_ == ActorHeadLookMode::NearbyActor) {
            auto* targetActor = ResolveNearbyTargetActor();
            if (!targetActor) {
                if (ownsActionHeadtrack_ || ownsEyeMorph_ || tdmHeadtrackingIsolated_) ReleaseActiveHeadlook();
                Bump("HEAD TARGET UNAVAILABLE");
                return;
            }
            if (targetActor->GetFormID() == actor->GetFormID()) {
                if (ownsActionHeadtrack_ || ownsEyeMorph_ || tdmHeadtrackingIsolated_) ReleaseActiveHeadlook();
                Bump("ACTOR CANNOT LOOK AT SELF");
                return;
            }
        }

        if ((ownsActionHeadtrack_ || ownsEyeMorph_) && actor->GetFormID() != controlledActorFormId_) {
            ReleaseActiveHeadlook();
        }

        const auto motionPolicy = ResolveHeadLookMotionPolicy(requestedMotion_);

        const bool requiredActionMissing = motionPolicy.usesActionHeadtrack && !ownsActionHeadtrack_;
        const bool requiredEyeMissing = motionPolicy.usesFaceGenEyes && motionPolicy.eyeMorphRequired && !ownsEyeMorph_;
        const bool optionalEyeMissing = motionPolicy.usesFaceGenEyes && !motionPolicy.eyeMorphRequired && !ownsEyeMorph_;

        if (requiredActionMissing || requiredEyeMissing) {
            retryAccumulator_ += std::clamp(dt, 0.0F, 0.1F);
            if (retryAccumulator_ < 0.25F) return;
            retryAccumulator_ = 0.0F;

            if (requiredActionMissing && !BindActor(actor)) return;
            if (requiredEyeMissing && !BindEyeMorphActor(actor)) {
                if (motionPolicy.usesActionHeadtrack && ownsActionHeadtrack_) ReleaseActiveHeadlook();
                return;
            }

            Bump(std::string("HEAD LOOK ") + ModeLabel(requestedMode_));
            spdlog::info(
                "M1_ACTOR_CONTROL headLook=ACTIVE actor={:08X} target={} targetNode={} motion={} targetActor={:08X} retryRecovered=1 action={} eyes={}",
                actor->GetFormID(), TargetLogLabel(requestedMode_), TargetNodeLabel(requestedTargetNode_), MotionLabel(requestedMotion_),
                requestedMode_ == ActorHeadLookMode::NearbyActor ? headTargetActorFormId_ : 0U,
                ownsActionHeadtrack_ ? 1 : 0, ownsEyeMorph_ ? 1 : 0);
        } else if (optionalEyeMissing) {
            // HEAD ONLY keeps working even when a non-standard race temporarily
            // lacks FaceGen data. Retry the eye assist at a low rate without
            // interrupting head motion or flooding the log.
            retryAccumulator_ += std::clamp(dt, 0.0F, 0.1F);
            if (retryAccumulator_ >= 1.0F) {
                retryAccumulator_ = 0.0F;
                if (BindEyeMorphActor(actor)) {
                    spdlog::info(
                        "M1_ACTOR_CONTROL eyeAssist=RECOVERED actor={:08X} motion={} targetNode={}",
                        actor->GetFormID(), MotionLabel(requestedMotion_), TargetNodeLabel(requestedTargetNode_));
                }
            }
        } else {
            retryAccumulator_ = 0.0F;
        }

        RE::NiPoint3 target{};
        if (!ResolveTargetPosition(requestedMode_, target)) return;

        // R45P4Y HEAD ONLY camera aim correction. Preserve exact horizontal
        // camera tracking while softening only the vertical delta around the
        // actor's eye/head origin. Player/Nearby body-node targets remain exact,
        // and FULL keeps its authored Spine2+Head distribution.
        if (requestedMotion_ == ActorHeadLookMotion::HeadOnly &&
            requestedMode_ == ActorHeadLookMode::Camera) {
            const auto headOrigin = HeadPosition(actor);
            target.z =
                headOrigin.z +
                (target.z - headOrigin.z) *
                    kHeadOnlyCameraVerticalAimScale;
        }

        const float safeDt = std::clamp(dt, 0.0F, 0.1F);
        const float alpha = 1.0F - std::exp(-kFollowRate * safeDt);
        if (!smoothedTargetValid_) {
            smoothedTarget_ = target;
            smoothedTargetValid_ = true;
        } else {
            smoothedTarget_.x += (target.x - smoothedTarget_.x) * alpha;
            smoothedTarget_.y += (target.y - smoothedTarget_.y) * alpha;
            smoothedTarget_.z += (target.z - smoothedTarget_.z) * alpha;
        }

        if (headTransitionTelemetryFrames_ > 0U) {
            auto* process = actor->GetActorRuntimeData().currentProcess;
            if (process && process->high) {
                auto* high = process->high;
                const auto headPos = HeadPosition(actor);
                bool graphSpine = false;
                bool graphTracking = false;
                bool graphIsNpc = false;
                bool graphTdm = false;
                const bool spineReadable = actor->GetGraphVariableBool(RE::BSFixedString(kGraphHeadTrackSpine), graphSpine);
                const bool trackingReadable = actor->GetGraphVariableBool(RE::BSFixedString(kGraphHeadTracking), graphTracking);
                const bool isNpcReadable = actor->GetGraphVariableBool(RE::BSFixedString("IsNPC"), graphIsNpc);
                const bool tdmReadable = actor->GetGraphVariableBool(RE::BSFixedString(kGraphTdmHeadtracking), graphTdm);
                RE::NiPoint3 headLocalEuler{};
                RE::NiPoint3 headWorldEuler{};
                bool headLocalEulerValid = false;
                bool headWorldEulerValid = false;
                if (auto* headNode = HeadOrientationNode(actor)) {
                    headLocalEulerValid = headNode->local.rotate.ToEulerAnglesXYZ(headLocalEuler);
                    headWorldEulerValid = headNode->world.rotate.ToEulerAnglesXYZ(headWorldEuler);
                }
                const auto* actorState = actor->AsActorState();
                const bool solverHeadtracking = actorState ? actorState->actorState2.headTracking : false;
                const auto attackState = actorState ? static_cast<unsigned>(actorState->GetAttackState()) : 0U;
                const auto sitState = actorState ? static_cast<unsigned>(actorState->GetSitSleepState()) : 0U;
                const bool hasSceneExtra = !actor->GetActorRuntimeData().boolBits.none(RE::Actor::BOOL_BITS::kHasSceneExtra);
                spdlog::info(
                    "M1_ACTOR_CONTROL headTransition=FRAME actor={:08X} motion={} remain={} rawTarget=({:.2f},{:.2f},{:.2f}) smoothTarget=({:.2f},{:.2f},{:.2f}) headPos=({:.2f},{:.2f},{:.2f}) headEuler={{local:{}:{:.4f},{:.4f},{:.4f} world:{}:{:.4f},{:.4f},{:.4f}}} processOffset=({:.2f},{:.2f},{:.2f}) action={{target:{} tracked:{}}} solver={{headTracking:{} attack:{} sit:{} sceneExtra:{}}} graph={{spine:{}:{} tracking:{}:{} isNPC:{}:{} tdm:{}:{}}} eyesWritten=({:.3f},{:.3f},{:.3f},{:.3f}) timers={{target:{:.3f} hold:{:.3f} offset:{:.3f}}}",
                    actor->GetFormID(), MotionLabel(requestedMotion_), headTransitionTelemetryFrames_,
                    target.x, target.y, target.z,
                    smoothedTarget_.x, smoothedTarget_.y, smoothedTarget_.z,
                    headPos.x, headPos.y, headPos.z,
                    headLocalEulerValid ? 1 : 0, headLocalEuler.x, headLocalEuler.y, headLocalEuler.z,
                    headWorldEulerValid ? 1 : 0, headWorldEuler.x, headWorldEuler.y, headWorldEuler.z,
                    high->headTrackTargetOffset.x, high->headTrackTargetOffset.y, high->headTrackTargetOffset.z,
                    high->headTrackTarget[static_cast<std::size_t>(kAction)] ? 1 : 0,
                    high->headTracked[static_cast<std::size_t>(kAction)] ? 1 : 0,
                    solverHeadtracking ? 1 : 0, attackState, sitState, hasSceneExtra ? 1 : 0,
                    spineReadable ? 1 : 0, graphSpine ? 1 : 0,
                    trackingReadable ? 1 : 0, graphTracking ? 1 : 0,
                    isNpcReadable ? 1 : 0, graphIsNpc ? 1 : 0,
                    tdmReadable ? 1 : 0, graphTdm ? 1 : 0,
                    eyeMorphWritten_[0], eyeMorphWritten_[1], eyeMorphWritten_[2], eyeMorphWritten_[3],
                    high->headTrackTargetTimer,
                    high->headTrackHoldOffsetHoldTimer,
                    high->headTrackTargetOffsetTimer);
            } else {
                spdlog::info(
                    "M1_ACTOR_CONTROL headTransition=FRAME actor={:08X} motion={} remain={} process=UNAVAILABLE rawTarget=({:.2f},{:.2f},{:.2f}) smoothTarget=({:.2f},{:.2f},{:.2f})",
                    actor->GetFormID(), MotionLabel(requestedMotion_), headTransitionTelemetryFrames_,
                    target.x, target.y, target.z,
                    smoothedTarget_.x, smoothedTarget_.y, smoothedTarget_.z);
            }
            --headTransitionTelemetryFrames_;
        }

        if (motionPolicy.usesFaceGenEyes && ownsEyeMorph_) {
            WriteEyeMorphChannels(actor, smoothedTarget_, safeDt);
        }

        MaintainHeadlookGraphPolicy(actor);
        if (!motionPolicy.usesActionHeadtrack) return;

        if (auto* process = actor->GetActorRuntimeData().currentProcess; process && process->high) {
            const auto actionIndex = static_cast<std::size_t>(kAction);
            if (process->high->headTrackTarget[actionIndex]) {
                spdlog::warn(
                    "M1_ACTOR_CONTROL headLook=PREEMPTED actor={:08X} reason=ACTION_OBJECT_TARGET",
                    actor->GetFormID());
                DropActorHeadtrackOwnership(true);
                if (tdmHeadtrackingIsolated_) {
                    Cinema::Compat::TDMCompat::GetSingleton().ReleaseHeadtrackingDisable();
                    tdmHeadtrackingIsolated_ = false;
                    Touch();
                }
                Bump("HEAD LOOK PREEMPTED");
                return;
            }
            if (auto* actorState = actor->AsActorState()) {
                actorState->actorState2.headTracking = true;
            }
            process->SetHeadtrackTarget(actor, smoothedTarget_);
            if (headTransitionTelemetryFrames_ > 0U) {
                auto* high = process->high;
                const auto* actorState = actor->AsActorState();
                const bool solverHeadtracking = actorState ? actorState->actorState2.headTracking : false;
                bool graphSpine = false;
                bool graphTracking = false;
                bool graphIsNpc = false;
                bool graphTdm = false;
                const bool spineReadable = actor->GetGraphVariableBool(RE::BSFixedString(kGraphHeadTrackSpine), graphSpine);
                const bool trackingReadable = actor->GetGraphVariableBool(RE::BSFixedString(kGraphHeadTracking), graphTracking);
                const bool isNpcReadable = actor->GetGraphVariableBool(RE::BSFixedString("IsNPC"), graphIsNpc);
                const bool tdmReadable = actor->GetGraphVariableBool(RE::BSFixedString(kGraphTdmHeadtracking), graphTdm);
                spdlog::info(
                    "M1_ACTOR_CONTROL headWrite=POST actor={:08X} motion={} remain={} action={{target:{} tracked:{}}} solver={{headTracking:{}}} graph={{spine:{}:{} tracking:{}:{} isNPC:{}:{} tdm:{}:{}}} processOffset=({:.2f},{:.2f},{:.2f}) timers={{target:{:.3f} hold:{:.3f} offset:{:.3f}}}",
                    actor->GetFormID(), MotionLabel(requestedMotion_), headTransitionTelemetryFrames_,
                    high->headTrackTarget[actionIndex] ? 1 : 0,
                    high->headTracked[actionIndex] ? 1 : 0,
                    solverHeadtracking ? 1 : 0,
                    spineReadable ? 1 : 0, graphSpine ? 1 : 0,
                    trackingReadable ? 1 : 0, graphTracking ? 1 : 0,
                    isNpcReadable ? 1 : 0, graphIsNpc ? 1 : 0,
                    tdmReadable ? 1 : 0, graphTdm ? 1 : 0,
                    high->headTrackTargetOffset.x, high->headTrackTargetOffset.y, high->headTrackTargetOffset.z,
                    high->headTrackTargetTimer, high->headTrackHoldOffsetHoldTimer, high->headTrackTargetOffsetTimer);
            }
        }
    }

    void ActorControlRuntime::Release(bool providerTerminalHandoff) noexcept
    {
        AnimationPlayerRuntime::GetSingleton().DisarmHeadtrackClipDiagnostic();
        requestedMode_ = ActorHeadLookMode::Off;
        ReleaseActiveHeadlook(providerTerminalHandoff, true);
        ClearNearbyTarget();
        Bump("IDLE");
        spdlog::info(
            "M1_ACTOR_CONTROL state=RELEASED zeroAuthority=1 motion={}",
            MotionLabel(requestedMotion_));
    }

    ActorControlSnapshot ActorControlRuntime::Snapshot() const
    {
        ActorControlSnapshot out{};
        out.headLook = requestedMode_;
        out.headMotion = requestedMotion_;
        out.targetNode = requestedTargetNode_;
        out.active = requestedMode_ != ActorHeadLookMode::Off && (ownsActionHeadtrack_ || ownsEyeMorph_);
        out.tdmHeadtrackingIsolated = tdmHeadtrackingIsolated_;
        out.actorFormId = controlledActorFormId_;
        out.targetActorFormId = headTargetActorFormId_;
        out.actorLabel = actorLabel_;
        out.targetActorLabel = headTargetActorLabel_;
        out.targetNodeLabel = TargetNodeLabel(requestedTargetNode_);
        out.status = status_;
        out.revision = revision_;
        return out;
    }
}
