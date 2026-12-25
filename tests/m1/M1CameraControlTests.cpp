#include "Camera/CameraContracts.h"
#include "Camera/AutoMotionCollisionLimiterPolicy.h"
#include "Camera/AutoMotionRadialPolicy.h"
#include "Camera/AutoMotionAssistPolicy.h"
#include "Camera/DroneMode.h"
#include "Camera/ModeController.h"
#include "Camera/OrbitMode.h"
#include "Camera/OrbitControlBasis.h"
#include "Camera/PitchCorrectionState.h"
#include "Camera/PovCloseSurfacePolicy.h"
#include "Camera/SurfaceFlowPolicy.h"
#include "Camera/SurfaceCorridorPolicy.h"
#include "Camera/CameraAuthorityPolicy.h"
#include "Camera/RefocusVisibilityPolicy.h"
#include "Camera/RefocusEnvironmentPlanner.h"
#include "Camera/RefocusClearancePolicy.h"
#include "Camera/RefocusRecoveryTransactionPolicy.h"
#include "Camera/RenderRefocusPolicy.h"
#include "Core/CommandInbox.h"
#include "Control/ControlStateMachine.h"
#include "Control/ProviderHeadtrackingPolicy.h"
#include "Control/HeadLookMotionPolicy.h"
#include "Control/AnimationPlayerPolicy.h"
#include "Control/WorldTimeLeaseManager.h"
#include "Input/InputOwnershipPolicy.h"
#include "Input/InputDispatchChainPolicy.h"
#include "Input/MovementReversalPolicy.h"
#include "Focus/FocusSanity.h"
#include "Settings/SettingIds.h"
#include "Settings/SettingsModel.h"
#include "Skyrim/CameraCollisionPolicy.h"
#include "CinemaAPI/V1.h"
#include "ThreadIdentity.h"
#include "NavigationSemantics.h"
#include "NodeHotPathPolicy.h"
#include "BeginSubmissionPolicy.h"
#include "ThreadEventQueue.h"
#include "ThreadOwnershipPolicy.h"
#include "ProviderUpdatePolicy.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace
{
    [[nodiscard]] bool Near(float a, float b, float eps = 0.002F) { return std::fabs(a - b) <= eps; }

    [[nodiscard]] float QuaternionDotAbs(const Cinema::Core::Quaternion& a, const Cinema::Core::Quaternion& b)
    {
        return std::fabs(a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z);
    }

    [[nodiscard]] Cinema::Core::CameraPose Seed(Cinema::Core::Vec3 position, float yaw = 0.0F, float pitch = 0.0F)
    {
        Cinema::Camera::EulerPose e{};
        e.position = position;
        e.yaw = yaw;
        e.pitch = pitch;
        e.roll = 0.0F;
        e.fovDegrees = 70.0F;
        e.sceneEpoch = 7;
        e.valid = true;
        return Cinema::Camera::PoseFromEuler(e);
    }

    [[nodiscard]] bool AimMatches(const Cinema::Core::CameraPose& pose, const Cinema::Core::Vec3& target)
    {
        const auto e = Cinema::Camera::EulerFromPose(pose);
        if (!e.valid) return false;
        const float cp = std::cos(e.pitch);
        Cinema::Core::Vec3 forward{ std::sin(e.yaw) * cp, std::cos(e.yaw) * cp, -std::sin(e.pitch) };
        auto delta = Cinema::Core::Subtract(target, pose.position);
        const float len = Cinema::Core::Length(delta);
        if (len <= 0.001F) return false;
        delta = Cinema::Core::Scale(delta, 1.0F / len);
        return Near(forward.x, delta.x) && Near(forward.y, delta.y) && Near(forward.z, delta.z);
    }

    int Fail(const char* message)
    {
        std::cerr << "M1 FAIL: " << message << '\n';
        return EXIT_FAILURE;
    }
}

int main()
{
    using namespace Cinema;

    // HF14A19R31: reversal recognition is observation-only. Movement and camera
    // translation remain Skyrim-owned; the signal arms diagnostic logging only.
    {
        using Input::MovementReversalPolicy;
        if (!MovementReversalPolicy::IsReversal(false, true)) return Fail("R31 missed genuine opposite-key release reversal");
        if (MovementReversalPolicy::IsReversal(true, true)) return Fail("R31 fought simultaneous opposite-key hold");
        if (MovementReversalPolicy::IsReversal(false, false)) return Fail("R31 armed diagnostic reversal without opposite-key release evidence");
    }

    // BF26D: ThirdPerson/AnimCam Auto Re-Focus must be driven by the actual
    // rendered AIM frame, not by Pan bookkeeping. 1.0 is the visible frame edge.
    {
        Camera::AutoRefocusConfig config{};
        config.enabled = true;
        config.delaySeconds = 0.30F;
        config.softFrameThreshold = 0.72F;
        config.hardFrameThreshold = 1.05F;
        config.releaseFrameThreshold = 0.25F;
        config.smoothTimeSeconds = 0.45F;

        Camera::RenderRefocusPolicy::Runtime state{};
        Camera::RenderRefocusPolicy::Step(state, config, 1.01F, true, false, 1.0F / 60.0F);
        if (!state.active || !state.hardTrigger || !(state.strength > 0.0F))
            return Fail("BF26D out-of-frame AIM did not trigger immediate render Re-Focus");

        for (int i = 0; i < 120; ++i) {
            Camera::RenderRefocusPolicy::Step(state, config, 1.40F, true, false, 1.0F / 60.0F);
        }
        if (!state.active || state.strength < 0.95F)
            return Fail("BF26D persistent Auto Rotation source did not retain Re-Focus authority");

        for (int i = 0; i < 120; ++i) {
            Camera::RenderRefocusPolicy::Step(state, config, 0.10F, true, false, 1.0F / 60.0F);
        }
        if (state.active || state.strength > 0.10F)
            return Fail("BF26D Re-Focus did not release after underlying AIM returned safely in frame");

        Camera::RenderRefocusPolicy::Reset(state);
        Camera::RenderRefocusPolicy::Step(state, config, 0.80F, true, false, 0.10F);
        if (!state.waiting || state.active)
            return Fail("BF26D soft frame drift skipped configured Re-Focus delay");
        Camera::RenderRefocusPolicy::Step(state, config, 0.80F, true, false, 0.10F);
        Camera::RenderRefocusPolicy::Step(state, config, 0.80F, true, false, 0.10F);
        if (!state.active || state.hardTrigger)
            return Fail("BF26D delayed soft Re-Focus did not acquire");

        Camera::RenderRefocusPolicy::Step(state, config, 1.40F, true, true, 1.0F / 60.0F);
        if (!state.userOverride || state.active)
            return Fail("BF26D manual camera input did not override Re-Focus");
        for (int i = 0; i < 20; ++i) {
            Camera::RenderRefocusPolicy::Step(state, config, 1.40F, true, false, 1.0F / 60.0F);
        }
        if (!state.userOverride || state.active)
            return Fail("BF26D Re-Focus resumed before manual idle hysteresis");
        for (int i = 0; i < 24; ++i) {
            Camera::RenderRefocusPolicy::Step(state, config, 1.40F, true, false, 1.0F / 60.0F);
        }
        if (state.userOverride || !state.active)
            return Fail("BF26D Re-Focus failed to resume after manual idle hysteresis");
    }

    // Optional provider ABI is an append-only ABI-v1 tail. The generic Cinema
    // runtime must be usable without OCinema, while an addon can feature-test
    // the extended capability/function table before publishing a scene.
    const auto emptyProviderControls = CinemaAPI::V1::EmptyExternalControlProfile();
    if (emptyProviderControls.structSize != sizeof(CinemaAPI::V1::ExternalControlProfileV1)) return Fail("external provider control ABI size");
    if (CinemaAPI::V1::kMaxExternalActors != 8) return Fail("external provider actor contract changed");

    // OStim's player scene is thread 0. Cinema provider session 0 is reserved,
    // so OCinema must translate thread 0 into a stable non-zero namespace.
    constexpr auto ostimPlayerProvider = OCinema::ThreadIdentity::ToProviderSession(0);
    constexpr auto ostimThread7Provider = OCinema::ThreadIdentity::ToProviderSession(7);
    if (ostimPlayerProvider == 0) return Fail("OStim player thread 0 collapsed to provider null ID");
    if (ostimPlayerProvider == ostimThread7Provider) return Fail("OCinema provider thread identity collision");
    if ((ostimPlayerProvider & 0xFFFFFFFFULL) != 0ULL) return Fail("OStim player thread identity was not preserved");
    if ((ostimThread7Provider & 0xFFFFFFFFULL) != 7ULL) return Fail("OStim nonzero thread identity was not preserved");

    // R010S: ThreadStarted and initial NodeChanged may be drained together.
    // A queued Begin must be coalesced for a short acknowledgement window, but
    // a stale/unacknowledged begin must become retryable again.
    using OCinema::BeginSubmissionPolicy::ShouldCoalesceQueuedBegin;
    if (!ShouldCoalesceQueuedBegin(true, 1000, 1000)) return Fail("OCinema queued begin same-tick coalesce");
    if (!ShouldCoalesceQueuedBegin(true, 1000, 1999)) return Fail("OCinema queued begin coalesce window");
    if (ShouldCoalesceQueuedBegin(true, 1000, 2001)) return Fail("OCinema stale begin retry remained coalesced");
    if (ShouldCoalesceQueuedBegin(false, 1000, 1001)) return Fail("OCinema unqueued begin was coalesced");
    if (ShouldCoalesceQueuedBegin(true, 0, 1001)) return Fail("OCinema zero timestamp was coalesced");

    // C8: OStim node churn must not become Cinema provider churn. Transition
    // nodes always hold the current camera/provider payload, and stable nodes
    // publish only when ABI-v1 material state actually changes.
    CinemaAPI::V1::ExternalSceneConfigV1 providerA{};
    providerA.structSize = sizeof(providerA);
    providerA.providerSessionId = ostimPlayerProvider;
    providerA.flags = CinemaAPI::V1::EXTERNAL_SCENE_LEFT_HAND_ORBIT | CinemaAPI::V1::EXTERNAL_SCENE_ADOPT_NATIVE_TFC;
    providerA.actorCount = 2;
    providerA.actorFormIds[0] = 0x14;
    providerA.actorFormIds[1] = 0x2BA8D;
    providerA.controls = CinemaAPI::V1::EmptyExternalControlProfile();
    providerA.controls.flags = CinemaAPI::V1::EXTERNAL_CONTROL_NATIVE_REPLAY;
    providerA.controls.select = 33;
    providerA.controls.nativeKeyCount = 2;
    providerA.controls.nativeKeys[0] = 72;
    providerA.controls.nativeKeys[1] = 76;
    providerA.controls.nativeSinkModule[0] = 'O';
    providerA.controls.nativeSinkModule[1] = '\0';

    // C8 hot path can bypass full config construction only when provider
    // identity, flags, actor count and exact actor FormID ordering are unchanged.
    const std::array<std::uint32_t, 2> sameActors{ 0x14, 0x2BA8D };
    if (!OCinema::NodeHotPathPolicy::SameActorSessionPayload(
            providerA, ostimPlayerProvider, providerA.flags, sameActors))
        return Fail("OCinema stable actor/session payload did not fast-path");
    const std::array<std::uint32_t, 2> swappedActors{ 0x2BA8D, 0x14 };
    if (OCinema::NodeHotPathPolicy::SameActorSessionPayload(
            providerA, ostimPlayerProvider, providerA.flags, swappedActors))
        return Fail("OCinema actor-order change incorrectly fast-pathed");
    const std::array<std::uint32_t, 2> partnerChanged{ 0x14, 0x123456 };
    if (OCinema::NodeHotPathPolicy::SameActorSessionPayload(
            providerA, ostimPlayerProvider, providerA.flags, partnerChanged))
        return Fail("OCinema same-count partner swap incorrectly fast-pathed");
    if (OCinema::NodeHotPathPolicy::SameActorSessionPayload(
            providerA, ostimThread7Provider, providerA.flags, sameActors))
        return Fail("OCinema provider-session change incorrectly fast-pathed");
    if (OCinema::NodeHotPathPolicy::SameActorSessionPayload(
            providerA, ostimPlayerProvider, CinemaAPI::V1::EXTERNAL_SCENE_LEFT_HAND_ORBIT, sameActors))
        return Fail("OCinema provider-flag change incorrectly fast-pathed");

    auto providerB = providerA;
    if (OCinema::ProviderUpdatePolicy::ShouldSubmitNodeUpdate(true, true, providerA, providerB))
        return Fail("OCinema transition node published provider update");
    if (OCinema::ProviderUpdatePolicy::ShouldSubmitNodeUpdate(false, true, providerA, providerB))
        return Fail("OCinema identical stable node published provider update");
    if (!OCinema::ProviderUpdatePolicy::ShouldSubmitNodeUpdate(false, false, providerA, providerB))
        return Fail("OCinema missing provider baseline did not publish");
    providerB.actorFormIds[1] = 0x123456;
    if (!OCinema::ProviderUpdatePolicy::ShouldSubmitNodeUpdate(false, true, providerB, providerA))
        return Fail("OCinema actor-set change was coalesced");
    providerB = providerA;
    providerB.controls.select = 34;
    if (!OCinema::ProviderUpdatePolicy::ShouldSubmitNodeUpdate(false, true, providerB, providerA))
        return Fail("OCinema control-profile change was coalesced");

    // R010T: callback events from multiple OStim threads must not overwrite one
    // shared START/NODE/END slot. The bounded POD queue preserves event identity
    // and reports full rather than silently replacing an older event.
    struct QueueProbe final { std::uint64_t seq; std::uint32_t thread; std::uint8_t type; };
    OCinema::BoundedPodQueue<QueueProbe, 4> eventQueue;
    if (!eventQueue.TryPush({ 1, 0, 2 })) return Fail("OCinema thread queue push 1");
    if (!eventQueue.TryPush({ 2, 1, 0 })) return Fail("OCinema thread queue push 2");
    if (!eventQueue.TryPush({ 3, 1, 1 })) return Fail("OCinema thread queue push 3");
    if (!eventQueue.TryPush({ 4, 0, 1 })) return Fail("OCinema thread queue push 4");
    if (eventQueue.TryPush({ 5, 7, 0 })) return Fail("OCinema thread queue overflow silently overwrote data");
    QueueProbe probe{};
    for (std::uint64_t expected = 1; expected <= 4; ++expected) {
        if (!eventQueue.TryPop(probe) || probe.seq != expected) return Fail("OCinema thread queue order changed");
    }
    if (eventQueue.TryPop(probe)) return Fail("OCinema thread queue empty contract");

    using OCinema::ThreadOwnershipPolicy::DecideEnd;
    using OCinema::ThreadOwnershipPolicy::EndDecision;
    if (DecideEnd(true, 0, 1) != EndDecision::IgnoreForeign) return Fail("foreign OStim ThreadEnded can terminate owner");
    if (DecideEnd(true, 0, 0) != EndDecision::EndActive) return Fail("owned OStim ThreadEnded was not terminal");
    if (DecideEnd(false, 0, 0) != EndDecision::IgnoreNoOwner) return Fail("ownerless OStim ThreadEnded became terminal");

    using OCinema::ThreadOwnershipPolicy::DecideStart;
    using OCinema::ThreadOwnershipPolicy::StartDecision;
    if (DecideStart(true, false, false, 0, 1) != StartDecision::Adopt) return Fail("NPC-only OStim thread was not adopted while idle");
    if (DecideStart(true, true, false, 0, 0) != StartDecision::Adopt) return Fail("player OStim thread was not adopted");
    if (DecideStart(true, true, true, 7, 0) != StartDecision::IgnoreForeignWhileOwned) return Fail("foreign OStim thread preempted active owner");

    using OCinema::ThreadOwnershipPolicy::DecideNode;
    using OCinema::ThreadOwnershipPolicy::NodeDecision;
    if (DecideNode(true, false, true, 1, 1) != NodeDecision::UpdateOwned) return Fail("owned NPC-only OStim node was ignored");
    if (DecideNode(true, true, true, 1, 0) != NodeDecision::IgnoreForeign) return Fail("foreign player node preempted NPC owner");
    if (!OCinema::ThreadOwnershipPolicy::ShouldAdoptNativeTfc(true)) return Fail("player OStim thread must adopt native TFC");
    if (OCinema::ThreadOwnershipPolicy::ShouldAdoptNativeTfc(false)) return Fail("NPC-only OStim thread must not wait for player native TFC");

    // BF27A-2-HF3: provider-scene graph gates are opened only for the
    // single actor whose Cinema Head Look authority is actually owned. A normal
    // in-scene Muse switch restores the observed provider state; provider
    // terminal hands restoration back to the provider unlock path.
    if (!Cinema::Control::ProviderHeadtrackingPolicy::ShouldBridgeGraph(true, true))
        return Fail("provider Head Look graph bridge did not engage for owned participant");
    if (Cinema::Control::ProviderHeadtrackingPolicy::ShouldBridgeGraph(false, true))
        return Fail("provider Head Look graph bridge escaped scene actor set");
    if (Cinema::Control::ProviderHeadtrackingPolicy::ShouldBridgeGraph(true, false))
        return Fail("provider Head Look graph bridge engaged without ownership");
    if (!Cinema::Control::ProviderHeadtrackingPolicy::ShouldRestoreObservedGraphState(true, false))
        return Fail("provider Head Look graph state not restored on Muse change");
    if (Cinema::Control::ProviderHeadtrackingPolicy::ShouldRestoreObservedGraphState(true, true))
        return Fail("provider terminal raced provider unlock with stale graph restore");

    // BF26F-HF1: BUTTON_EDGE and PHYSICAL_FALLBACK share one physical press
    // owner. The first DOWN wins; a second producer cannot replay the same
    // press, and a stale producer-side UP cannot release while physical DOWN.
    {
        std::atomic_bool press{};
        if (!Cinema::Input::TryClaimProviderPhysicalPress(press))
            return Fail("BF26F-HF1 first producer failed to claim press");
        if (Cinema::Input::TryClaimProviderPhysicalPress(press))
            return Fail("BF26F-HF1 second producer double-claimed same press");
        if (Cinema::Input::ReleaseProviderPhysicalPressIfUp(press, true))
            return Fail("BF26F-HF1 stale UP released while physical key remained down");
        if (Cinema::Input::TryClaimProviderPhysicalPress(press))
            return Fail("BF26F-HF1 press reopened before real physical UP");
        if (!Cinema::Input::ReleaseProviderPhysicalPressIfUp(press, false))
            return Fail("BF26F-HF1 real physical UP did not release press");
        if (!Cinema::Input::TryClaimProviderPhysicalPress(press))
            return Fail("BF26F-HF1 next physical press could not re-arm");
        (void)Cinema::Input::ReleaseProviderPhysicalPressIfUp(press, false);
    }

    // BF26F-HF2: synthetic navigation is a complete ButtonEvent lifecycle.
    // DOWN has a zero held duration; UP has value zero plus positive duration so
    // Skyrim/OStim observes IsUp() instead of retaining a pressed key forever.
    {
        constexpr auto syntheticDown = Cinema::Input::ProviderSyntheticButtonStateFor(true);
        constexpr auto syntheticUp = Cinema::Input::ProviderSyntheticButtonStateFor(false);
        if (!(syntheticDown.value > 0.0F) || syntheticDown.heldDuration != 0.0F)
            return Fail("BF26F-HF2 synthetic DOWN shape invalid");
        if (syntheticUp.value != 0.0F || !(syntheticUp.heldDuration > 0.0F))
            return Fail("BF26F-HF2 synthetic UP shape invalid");
    }

    // BF26F-HF2: late pre-dispatch hooks form a reentry ladder. A second late
    // wrapper must not replace the first one; nested Cinema calls walk newest ->
    // older -> install-time base. Re-hooking an older wrapper moves it to front.
    {
        Cinema::Input::IdleDispatchChain<4> chain;
        constexpr std::uintptr_t base = 0x1000;
        constexpr std::uintptr_t cinema = 0xC000;
        constexpr std::uintptr_t lateA = 0x2000;
        constexpr std::uintptr_t lateB = 0x3000;
        chain.Reset(base);
        if (chain.Observe(lateA, cinema) != Cinema::Input::IdleDispatchChainObserveResult::Added)
            return Fail("BF26F-HF2 first late wrapper not preserved");
        if (chain.Observe(lateB, cinema) != Cinema::Input::IdleDispatchChainObserveResult::Added)
            return Fail("BF26F-HF2 second late wrapper not preserved");
        if (chain.TargetAtDepth(0) != lateB || chain.TargetAtDepth(1) != lateA ||
            chain.TargetAtDepth(2) != base)
            return Fail("BF26F-HF2 late wrapper reentry order lost");
        if (chain.Observe(lateA, cinema) != Cinema::Input::IdleDispatchChainObserveResult::Reordered ||
            chain.TargetAtDepth(0) != lateA || chain.TargetAtDepth(1) != lateB ||
            chain.TargetAtDepth(2) != base)
            return Fail("BF26F-HF2 late wrapper re-hook order not updated");
        if (chain.Observe(base, cinema) != Cinema::Input::IdleDispatchChainObserveResult::Unchanged ||
            chain.LateCount() != 2)
            return Fail("BF26F-HF2 base target polluted late wrapper chain");
    }

    using Cinema::Input::AllowConsoleReplay;
    using Cinema::Input::ConsoleReplayDomain;
    if (!AllowConsoleReplay(ConsoleReplayDomain::ToggleKey, false)) return Fail("Console toggle key was not privately replayed");
    if (AllowConsoleReplay(ConsoleReplayDomain::Character, false)) return Fail("Console CharEvent escaped while Console closed");
    if (!AllowConsoleReplay(ConsoleReplayDomain::Character, true)) return Fail("Console CharEvent text lane is blocked");
    if (!AllowConsoleReplay(ConsoleReplayDomain::KeyboardButton, true)) return Fail("Console keyboard lane is blocked");
    if (!AllowConsoleReplay(ConsoleReplayDomain::PointerMouse, true)) return Fail("Console pointer lane is blocked");

    // BF26E: F / Shift+F first restore proven legacy P28 stage adjacency
    // across OStim-provided navigation choices; authored metadata remains a
    // conservative fallback for non-stage graphs.
    using NavRole = OCinema::NavigationSemantics::Role;
    using OCinema::NavigationSemantics::ParseStageIdentity;
    using OCinema::NavigationSemantics::DirectionalStageDistance;
    const auto baka1 = ParseStageIdentity("BakaOStim_Babo_FFScissorsWDildo_1");
    const auto baka2 = ParseStageIdentity("BakaOStim_Babo_FFScissorsWDildo_2");
    const auto baka4 = ParseStageIdentity("BakaOStim_Babo_FFScissorsWDildo_4");
    const auto baka5 = ParseStageIdentity("BakaOStim_Babo_FFScissorsWDildo_5");
    if (!baka1.valid || baka1.ordinal != 1 || baka1.stem != baka2.stem) return Fail("BF26E Baka underscore stage parse");
    if (DirectionalStageDistance(baka1, baka2, false) != 1) return Fail("BF26E Baka next adjacency");
    if (DirectionalStageDistance(baka5, baka4, true) != 1) return Fail("BF26E Baka previous adjacency");

    const auto falmer4 = ParseStageIdentity("BaboFalmerPrayingNunCCF01-4");
    const auto falmer3 = ParseStageIdentity("BaboFalmerPrayingNunCCF01-3");
    if (DirectionalStageDistance(falmer4, falmer3, true) != 1) return Fail("BF26E hyphen previous adjacency");

    const auto licking3 = ParseStageIdentity("MNBVKneelingLicking3");
    const auto licking2 = ParseStageIdentity("MNBVKneelingLicking2");
    const auto licking1 = ParseStageIdentity("MNBVKneelingLicking");
    if (DirectionalStageDistance(licking3, licking2, true) != 1) return Fail("BF26E bare suffix previous adjacency");
    if (DirectionalStageDistance(licking2, licking1, true) != 1) return Fail("BF26E suffixless implicit stage one");

    const auto internalDigits4 = ParseStageIdentity("BakaOStim_Babo_PervertGroping01_4");
    const auto internalDigits5 = ParseStageIdentity("BakaOStim_Babo_PervertGroping01_5");
    if (internalDigits4.stem != internalDigits5.stem || internalDigits4.ordinal != 4) return Fail("BF26E internal digits corrupted stage stem");
    if (DirectionalStageDistance(internalDigits4, ParseStageIdentity("SomeOtherScene_5"), false) != 0) return Fail("BF26E cross-family stage accepted");

    if (OCinema::NavigationSemantics::Classify("S2", "S2", "_NAV_NEXT", "") != NavRole::Next) return Fail("OCinema Next classifier");
    if (OCinema::NavigationSemantics::Classify("S3", "S3", "Next (Climax)", "symbols/climax") != NavRole::Climax) return Fail("OCinema Climax priority");
    if (OCinema::NavigationSemantics::Classify("HubReturn", "Hub", "return", "symbols/return") != NavRole::Hub) return Fail("OCinema Hub priority");
    if (OCinema::NavigationSemantics::Classify("S1", "S1", "_NAV_RETURN", "symbols/return") != NavRole::Previous) return Fail("OCinema Previous classifier");

    if (CinemaAPI::V1::kMaxExternalNativeKeys < 17) return Fail("provider native key capacity too small for OStim");
    if (CinemaAPI::V1::kMaxExternalSinkModule < 10) return Fail("provider native module field too small");

    // C must be an exact three-state cycle, defaulting to both locked.
    Control::ControlStateMachine controls;
    auto c = controls.Snapshot();
    if (!c.movementLocked || !c.combatLocked) return Fail("default control lock");
    c = controls.Advance();
    if (c.movementLocked || !c.combatLocked) return Fail("C1 movement unlock/combat lock");
    c = controls.Advance();
    if (c.movementLocked || c.combatLocked) return Fail("C2 movement+combat unlock");
    c = controls.Advance();
    if (!c.movementLocked || !c.combatLocked) return Fail("C3 returns both locked");

    // R45B3S: Player's loaded world owns collision and streaming for the
    // Cinema native TFC. Same exterior worldspace permits adjacent cells;
    // interior vs exterior, different interiors and detached cells do not.
    if(!Focus::CameraStreamingCompatible(true,true,true,false))
        return Fail("Same attached cell was refused for camera focus");
    if(!Focus::CameraStreamingCompatible(true,true,false,true))
        return Fail("Adjacent loaded exterior cells in the same worldspace were refused");
    if(Focus::CameraStreamingCompatible(true,true,false,false))
        return Fail("NPC in a different interior/worldspace polluted camera focus");
    if(Focus::CameraStreamingCompatible(true,false,true,false)||
       Focus::CameraStreamingCompatible(false,true,true,false))
        return Fail("Detached Player or Actor cell could become a camera target");

    // R010G camera corruption fence: finite-but-astronomical skeleton nodes
    // must be rejected before they can become an Orbit pivot. Normal actor
    // node offsets, including large creature framing, remain accepted.
    if (!Focus::IsSaneNodeOffset({ 0.0F, 0.0F, 90.0F }, 70.0F)) return Fail("normal human focus offset rejected");
    if (!Focus::IsSaneNodeOffset({ 700.0F, 0.0F, 0.0F }, 100.0F)) return Fail("large valid focus offset rejected");
    if (Focus::IsSaneNodeOffset({ 0.0F, 0.0F, -1.9723247e21F }, 70.0F)) return Fail("astronomical corrupt focus offset accepted");
    if (Focus::IsSaneNodeOffset({ INFINITY, 0.0F, 0.0F }, 70.0F)) return Fail("non-finite focus offset accepted");

    Camera::FocusSample focus{ { 0.0F, 0.0F, 70.0F }, 7, true };
    Camera::OrbitMode orbit;
    const auto seed = Seed({ 0.0F, -180.0F, 70.0F });
    if (!orbit.Enter(seed, focus)) return Fail("Orbit seed rejected");
    if (!AimMatches(orbit.CurrentPose(), orbit.SmoothedFocus())) return Fail("Orbit initial AIM not stable focus");

    Camera::CameraInputFrame none{};
    Camera::CameraTuning tuning{};
    if (!Near(tuning.panSensitivity, 0.18F, 0.0001F)) return Fail("legacy Pan default was not restored");
    const auto stationary = orbit.Tick(0.016F, focus, none, tuning, false);
    if (!AimMatches(stationary, orbit.SmoothedFocus())) return Fail("Orbit stationary AIM lost");

    // R010F continuity: a raw focus/node change becomes a target, not a one-frame
    // rendered pivot teleport. The camera must aim at the smoothed pivot.
    const auto stableBeforeMove = orbit.SmoothedFocus();
    focus.position = { 32.0F, 45.0F, 92.0F };
    const auto followed = orbit.Tick(0.016F, focus, none, tuning, false);
    const auto stableAfterMove = orbit.SmoothedFocus();
    if (Near(stableAfterMove.x, focus.position.x, 0.001F) &&
        Near(stableAfterMove.y, focus.position.y, 0.001F) &&
        Near(stableAfterMove.z, focus.position.z, 0.001F)) {
        return Fail("Orbit focus snapped to raw node in one frame");
    }
    if (Near(stableAfterMove.x, stableBeforeMove.x, 0.0001F) &&
        Near(stableAfterMove.y, stableBeforeMove.y, 0.0001F) &&
        Near(stableAfterMove.z, stableBeforeMove.z, 0.0001F)) {
        return Fail("Orbit focus smoothing did not move toward target");
    }
    if (!AimMatches(followed, stableAfterMove)) return Fail("Orbit smoothed-focus AIM lost");

    // R45B3M runtime replay (2026-11-10 23:27:35): Jorrvaskr Door
    // shifts Focus from Skyrim exterior world coordinates to interior world
    // coordinates within the same scene epoch. Verify the real Orbit and mode
    // controller, not only the pure discontinuity threshold policy.
    {
        Camera::FocusSample originalDoorFocus{
            {24330.02F,-3580.70F,-2890.01F}, 7, true };
        Camera::FocusSample interiorDoorFocus{
            {221.14F,1079.59F,156.13F}, 7, true };
        auto originalDoorPose=Seed(
            {24330.02F,-3724.70F,-2890.01F},-0.5635F,-0.0295F);
        Camera::OrbitMode doorOrbit;
        if(!doorOrbit.Enter(originalDoorPose,originalDoorFocus))
            return Fail("B3M Door-replay Orbit initial state rejected");
        if(!doorOrbit.ReanchorDiscontinuousFocus(interiorDoorFocus))
            return Fail("B3M Door-replay failed immediate Orbit reanchor");
        const auto exact=doorOrbit.SmoothedFocus();
        if(Core::Length(Core::Subtract(exact,interiorDoorFocus.position))>0.02F)
            return Fail("B3M Door-replay Orbit interpolated across cells");
        const auto moved=doorOrbit.CurrentPose();
        if(Core::Length(Core::Subtract(moved.position,interiorDoorFocus.position))>512.0F)
            return Fail("B3M Door-replay camera stayed outside interior cell");
        if(!AimMatches(moved,interiorDoorFocus.position))
            return Fail("B3M Door-replay camera lost target AIM");
        if(doorOrbit.ReanchorDiscontinuousFocus(interiorDoorFocus))
            return Fail("B3M Door-replay repeated same-cell reanchor");
        if(!AimMatches(doorOrbit.Tick(0.016F,interiorDoorFocus,none,tuning,false),
                       doorOrbit.SmoothedFocus()))
            return Fail("B3M Door-replay first post-warp Orbit tick drifted");

        Camera::ModeController controller;
        if(!controller.EnterOrbit(originalDoorPose,originalDoorFocus))
            return Fail("B3M Door-replay mode controller Orbit refused seed");
        if(!controller.ReanchorDiscontinuousFocus(interiorDoorFocus))
            return Fail("B3M Door-replay mode controller failed to reanchor");
        const auto controlled=controller.CurrentPose();
        if(Core::Length(Core::Subtract(controlled.position,interiorDoorFocus.position))>512.0F)
            return Fail("B3M Door-replay controller left camera in exterior cell");
        if(!AimMatches(controlled,interiorDoorFocus.position))
            return Fail("B3M Door-replay controller target AIM failed");

        Camera::ModeController droneController;
        if(!droneController.EnterDrone(originalDoorPose))
            return Fail("B3M Door-replay Drone seed rejected");
        if(droneController.ReanchorDiscontinuousFocus(interiorDoorFocus))
            return Fail("B3M Door-replay Orbit correction mutated Drone");
        const auto dronePose=droneController.CurrentPose();
        if(Core::Length(Core::Subtract(dronePose.position,originalDoorPose.position))>0.02F)
            return Fail("B3M Door-replay Drone pose was changed");
    }

    // Proven OCamera split focus: actor/root travel and animated node offset have
    // separate dampers, so a large skeleton offset cannot blink the camera.
    Camera::FocusSample splitFocus{};
    splitFocus.position = { 0.0F, 0.0F, 70.0F };
    splitFocus.rootCenter = { 0.0F, 0.0F, 0.0F };
    splitFocus.nodeOffset = { 0.0F, 0.0F, 70.0F };
    splitFocus.sceneEpoch = 7;
    splitFocus.valid = true;
    splitFocus.splitValid = true;
    Camera::OrbitMode splitOrbit;
    if (!splitOrbit.Enter(seed, splitFocus)) return Fail("split-focus Orbit seed rejected");
    splitFocus.rootCenter = { 40.0F, 0.0F, 0.0F };
    splitFocus.nodeOffset = { 0.0F, 0.0F, 130.0F };
    splitFocus.position = Cinema::Core::Add(splitFocus.rootCenter, splitFocus.nodeOffset);
    const auto splitPose = splitOrbit.Tick(0.016F, splitFocus, none, tuning, false);
    const auto splitStable = splitOrbit.SmoothedFocus();
    if (!(splitStable.x > 0.0F && splitStable.x < 40.0F)) return Fail("root focus did not smooth toward actor travel");
    if (!(splitStable.z > 70.0F && splitStable.z < 130.0F)) return Fail("node offset did not smooth toward skeleton target");
    if (!AimMatches(splitPose, splitStable)) return Fail("split-focus rendered AIM lost");

    const auto beforeAuto = orbit.CurrentPose();
    const auto autoPose = orbit.Tick(0.1F, focus, none, tuning, true);
    if (Near(autoPose.position.x, beforeAuto.position.x, 0.0001F) && Near(autoPose.position.y, beforeAuto.position.y, 0.0001F)) {
        return Fail("Auto Orbit did not move");
    }
    if (!AimMatches(autoPose, orbit.SmoothedFocus())) return Fail("Auto Orbit AIM lost");

    // RMB drag now updates a target angle and the rendered angle damps toward it,
    // matching legacy OCamera instead of snapping one raw mouse delta per frame.
    Camera::CameraInputFrame rmb{};
    rmb.orbitX = 4.0F;
    const float targetBeforeDrag = orbit.TargetYaw();
    const float yawBeforeDrag = orbit.Yaw();
    (void)orbit.Tick(0.016F, focus, rmb, tuning, true);
    const float autoOnlyDelta = tuning.autoOrbitRadiansPerSecond * 0.016F;
    const float expectedTarget = targetBeforeDrag + autoOnlyDelta -
        rmb.orbitX * tuning.orbitSensitivity * (0.010F / 0.0035F);
    if (!Near(orbit.TargetYaw(), expectedTarget)) return Fail("RMB target yaw does not preserve legacy sensitivity/auto additivity");
    if (Near(orbit.Yaw(), orbit.TargetYaw(), 0.0001F)) return Fail("RMB rendered yaw snapped to target");
    if (Near(orbit.Yaw(), yawBeforeDrag, 0.0001F)) return Fail("RMB rendered yaw did not ease toward target");

    // BF26B: Auto Rotation H+V can roll the rendered screen tangent frame
    // relative to Orbit's spherical yaw/pitch basis. A horizontal Orbit request
    // must be reconciled into that screen frame instead of staying pure yaw and
    // appearing diagonal on screen. With either local axis alone the correction
    // is exactly identity.
    {
        float identityYaw = 0.10F;
        float identityPitch = 0.0F;
        Camera::OrbitControlBasis::CompensateOrbitDelta(0.35F, 0.8F, 0.0F, identityYaw, identityPitch);
        if (!Near(identityYaw, 0.10F, 0.0001F) || !Near(identityPitch, 0.0F, 0.0001F))
            return Fail("BF26B single-axis Auto Rotation changed horizontal Orbit basis");

        constexpr float localYaw = 0.84F;
        constexpr float localPitch = -0.31F;
        constexpr float orbitPitch = 0.35F;
        float compensatedYaw = 0.10F;
        float compensatedPitch = 0.0F;
        Camera::OrbitControlBasis::CompensateOrbitDelta(
            orbitPitch, localYaw, localPitch, compensatedYaw, compensatedPitch);
        if (Near(compensatedPitch, 0.0F, 0.0001F))
            return Fail("BF26B combined Auto Rotation did not reconcile horizontal Orbit");

        const float roll = Camera::OrbitControlBasis::ScreenRoll(localYaw, localPitch);
        const float cp = std::abs(std::cos(orbitPitch));
        const float tangentRight = -cp * compensatedYaw;
        const float tangentUp = compensatedPitch;
        const float screenVertical = std::sin(roll) * tangentRight + std::cos(roll) * tangentUp;
        if (!Near(screenVertical, 0.0F, 0.0002F))
            return Fail("BF26B compensated horizontal Orbit still has screen-vertical drift");

        Camera::FocusSample basisFocus{ { 0.0F, 0.0F, 70.0F }, 7, true };
        Camera::OrbitMode basisOrbit;
        if (!basisOrbit.Enter(Seed({ 0.0F, -180.0F, 90.0F }), basisFocus))
            return Fail("BF26B basis Orbit seed rejected");
        Camera::CameraInputFrame screenHorizontal{};
        screenHorizontal.orbitX = 4.0F;
        screenHorizontal.renderLocalRotationActive = true;
        screenHorizontal.renderLocalYaw = localYaw;
        screenHorizontal.renderLocalPitch = localPitch;
        const float targetPitchBefore = basisOrbit.TargetPitch();
        (void)basisOrbit.Tick(0.016F, basisFocus, screenHorizontal, tuning, false);
        if (Near(basisOrbit.TargetPitch(), targetPitchBefore, 0.0001F))
            return Fail("BF26B OrbitMode ignored rendered Auto Rotation basis");
    }

    // HF5C-HF6: Auto Motion executes while the actual ModeController host remains ORBIT.
    // AUTO is a workspace/overlay, not a distinct camera-host transition.
    {
        Camera::ModeController overlayHost;
        Camera::FocusSample overlayFocus{ { 0.0F, 0.0F, 70.0F }, 7, true };
        if (!overlayHost.EnterOrbit(Seed({ 0.0F, -180.0F, 70.0F }), overlayFocus))
            return Fail("HF6 Orbit overlay host seed rejected");
        Camera::AutoMotionConfig overlayAuto{};
        overlayAuto.orbitX.direction = Camera::AutoMotionDirection::Positive;
        overlayAuto.orbitX.limiter = Camera::AutoMotionLimiter::Off;
        Camera::CameraTuning overlayTuning = tuning;
        overlayTuning.autoOrbitRadiansPerSecond = 1.0F;
        const auto before = overlayHost.CurrentPose();
        const auto after = overlayHost.Tick(0.2F, overlayFocus, none, overlayTuning, overlayAuto);
        if (overlayHost.Mode() != Camera::CameraModeKind::Orbit)
            return Fail("HF6 AUTO overlay mutated ORBIT host identity");
        if (!overlayHost.AutoMotionExecutionActive())
            return Fail("HF6 ORBIT host did not activate configured Auto Motion overlay");
        if (Near(after.position.x, before.position.x, 0.0001F) &&
            Near(after.position.y, before.position.y, 0.0001F))
            return Fail("HF6 ORBIT host did not execute Auto Orbit configuration");
        Camera::AutoMotionConfig overlayOff{};
        (void)overlayHost.Tick(0.016F, overlayFocus, none, overlayTuning, overlayOff);
        if (overlayHost.AutoMotionExecutionActive())
            return Fail("HF6 disabled Auto Motion overlay retained execution authority");
        if (overlayHost.Mode() != Camera::CameraModeKind::Orbit)
            return Fail("HF6 disabled overlay changed ORBIT host identity");
    }

    // R010X Auto Motion: channels are independent, same-axis direction is
    // singular, limiter behavior is per-axis, and Pan/Roll use their own speed.
    Camera::OrbitMode autoMotionOrbit;
    Camera::FocusSample autoMotionFocus{ { 0.0F, 0.0F, 70.0F }, 7, true };
    if (!autoMotionOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("Auto Motion Orbit seed rejected");
    Camera::AutoMotionConfig autoMotion{};
    autoMotion.orbitX.direction = Camera::AutoMotionDirection::Positive;
    autoMotion.orbitX.limiter = Camera::AutoMotionLimiter::Off;
    autoMotion.orbitY.direction = Camera::AutoMotionDirection::Positive;
    autoMotion.orbitY.limiter = Camera::AutoMotionLimiter::Bounce;
    autoMotion.orbitY.range = 0.05F;
    autoMotion.panY.direction = Camera::AutoMotionDirection::Positive;
    autoMotion.panY.limiter = Camera::AutoMotionLimiter::Bounce;
    autoMotion.panY.range = 2.0F;
    autoMotion.roll.direction = Camera::AutoMotionDirection::Positive;
    autoMotion.roll.limiter = Camera::AutoMotionLimiter::Stop;
    autoMotion.roll.range = 0.01F;
    Camera::CameraTuning autoTuning = tuning;
    autoTuning.autoOrbitRadiansPerSecond = 1.0F;
    autoTuning.autoPanUnitsPerSecond = 30.0F;
    autoTuning.autoRollRadiansPerSecond = 1.0F;
    (void)autoMotionOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, autoMotion);
    const auto autoSnapshot = autoMotionOrbit.AutoMotionSnapshot();
    if (autoSnapshot.orbitX != Camera::AutoMotionDirection::Positive) return Fail("Auto Orbit X OFF limiter did not remain continuous");
    if (autoSnapshot.orbitY != Camera::AutoMotionDirection::Negative) return Fail("Auto Orbit Y BOUNCE did not reverse at limit");
    if (autoSnapshot.panY != Camera::AutoMotionDirection::Negative) return Fail("Auto Pan Y BOUNCE did not reverse at limit");
    if (!autoSnapshot.rollStopped || autoSnapshot.roll != Camera::AutoMotionDirection::Off) return Fail("Auto Roll STOP did not stop at limit");
    if (!Camera::ValidatePose(autoMotionOrbit.CurrentPose())) return Fail("Combined Auto Motion invalidated Orbit pose");

    Camera::AutoMotionConfig unboundedRoll{};
    unboundedRoll.roll.direction = Camera::AutoMotionDirection::Positive;
    unboundedRoll.roll.limiter = Camera::AutoMotionLimiter::Off;
    unboundedRoll.roll.range = 0.001F; // ignored in OFF mode
    Camera::OrbitMode unboundedRollOrbit;
    if (!unboundedRollOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("unbounded Roll seed rejected");
    (void)unboundedRollOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, unboundedRoll);
    const auto unboundedSnapshot = unboundedRollOrbit.AutoMotionSnapshot();
    if (unboundedSnapshot.roll != Camera::AutoMotionDirection::Positive || unboundedSnapshot.rollStopped) return Fail("Auto Roll limiter OFF was silently bounded");

    // C12A-BF11 cooperative Auto Motion: a radial Orbit BOUNCE edge asks
    // transient Move for a bounded pass before reversing the primary axis.
    if (!Near(Camera::AutoMotionAssistPolicy::FramingFloor(200.0F), 110.0F, 0.001F) ||
        Camera::AutoMotionAssistPolicy::CloserRadiusAllowed(100.0F, 200.0F) ||
        !Camera::AutoMotionAssistPolicy::CloserRadiusAllowed(120.0F, 200.0F)) {
        return Fail("C12A-BF11 assist framing floor does not preserve OCamera 0.55 corridor rule");
    }
    const float strongAssistScore = Camera::AutoMotionAssistPolicy::Score(1.0F, 1.0F, 16.0F);
    const float weakAssistScore = Camera::AutoMotionAssistPolicy::Score(0.82F, 0.95F, 88.0F);
    if (!(strongAssistScore > weakAssistScore)) return Fail("C12A-BF11 assist scoring does not prefer clear/economical pass");

    Camera::AutoMotionConfig cooperativeOrbit{};
    cooperativeOrbit.orbitX.direction = Camera::AutoMotionDirection::Positive;
    cooperativeOrbit.orbitX.limiter = Camera::AutoMotionLimiter::Bounce;
    cooperativeOrbit.orbitX.boundary = Camera::AutoMotionBoundary::Collision;
    Camera::OrbitMode cooperativeOrbitMode;
    if (!cooperativeOrbitMode.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12A-BF11 cooperative seed rejected");
    (void)cooperativeOrbitMode.Tick(0.1F, autoMotionFocus, none, autoTuning, cooperativeOrbit);
    cooperativeOrbitMode.NotifyCollision(true, true);
    const float assistYawBefore = cooperativeOrbitMode.Yaw();
    (void)cooperativeOrbitMode.Tick(0.1F, autoMotionFocus, none, autoTuning, cooperativeOrbit);
    const auto assistRequest = cooperativeOrbitMode.AutoMotionAssistRequestState();
    if (!assistRequest.valid || assistRequest.primaryAxis != Camera::AutoMotionAxis::OrbitX)
        return Fail("C12A-BF11 radial Orbit collision did not request Move assist");
    if (cooperativeOrbitMode.AutoMotionSnapshot().orbitX != Camera::AutoMotionDirection::Positive)
        return Fail("C12A-BF11 primary Orbit bounced before assist handoff");
    if (!Near(cooperativeOrbitMode.Yaw(), assistYawBefore, 0.01F))
        return Fail("C12A-BF11 primary Orbit kept advancing while waiting for helper");
    if (!cooperativeOrbitMode.BeginAutoMoveAssist(assistRequest, Camera::AutoMotionDirection::Negative, 148.0F))
        return Fail("C12A-BF11 valid CLOSER Move assist was rejected");
    for (int i = 0; i < 8 && !cooperativeOrbitMode.AutoMotionAssistState().targetReached; ++i) {
        (void)cooperativeOrbitMode.Tick(0.1F, autoMotionFocus, none, autoTuning, cooperativeOrbit);
    }
    const auto assistReached = cooperativeOrbitMode.AutoMotionAssistState();
    if (!assistReached.active || !assistReached.targetReached || !(assistReached.offset < -20.0F))
        return Fail("C12A-BF11 Move assist did not reach radial helper target");
    cooperativeOrbitMode.CompleteAutoMotionAssist(false);
    if (cooperativeOrbitMode.AutoMotionAssistState().active ||
        std::abs(cooperativeOrbitMode.AutoAssistMoveOffset()) > 0.001F)
        return Fail("C12A-BF11 helper lane leaked after hand-back");
    if (cooperativeOrbitMode.AutoMotionSnapshot().orbitX != Camera::AutoMotionDirection::Positive)
        return Fail("C12A-BF11 hand-back lost original Orbit direction");
    if (!(cooperativeOrbitMode.Distance() < 160.0F))
        return Fail("C12A-BF11 helper displacement was not folded into Orbit base");
    cooperativeOrbitMode.NotifyCollision(false);
    const auto assistResumeBefore = Camera::EulerFromPose(cooperativeOrbitMode.CurrentPose());
    (void)cooperativeOrbitMode.Tick(0.1F, autoMotionFocus, none, autoTuning, cooperativeOrbit);
    const auto assistResumeAfter = Camera::EulerFromPose(cooperativeOrbitMode.CurrentPose());
    if (!(assistResumeBefore.valid && assistResumeAfter.valid) || Near(assistResumeBefore.yaw, assistResumeAfter.yaw, 0.0001F))
        return Fail("C12A-BF11 Orbit did not resume after Move returned the pass");

    Camera::OrbitMode assistFailOrbit;
    if (!assistFailOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12A-BF11 fallback seed rejected");
    (void)assistFailOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, cooperativeOrbit);
    assistFailOrbit.NotifyCollision(true, true);
    (void)assistFailOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, cooperativeOrbit);
    if (!assistFailOrbit.AutoMotionAssistRequestState().valid) return Fail("C12A-BF11 fallback setup lacked assist request");
    assistFailOrbit.CompleteAutoMotionAssist(true);
    if (assistFailOrbit.AutoMotionSnapshot().orbitX != Camera::AutoMotionDirection::Negative)
        return Fail("C12A-BF11 failed assist did not fall back to Orbit BOUNCE");

    Camera::OrbitMode nonRadialBounceOrbit;
    if (!nonRadialBounceOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12A-BF11 non-radial seed rejected");
    (void)nonRadialBounceOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, cooperativeOrbit);
    nonRadialBounceOrbit.NotifyCollision(true, false);
    (void)nonRadialBounceOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, cooperativeOrbit);
    if (nonRadialBounceOrbit.AutoMotionAssistRequestState().valid ||
        nonRadialBounceOrbit.AutoMotionSnapshot().orbitX != Camera::AutoMotionDirection::Negative)
        return Fail("C12A-BF11 non-radial collision no longer preserves direct BOUNCE semantics");

    // C9 Auto Zoom: this is Orbit-distance automation, not FoV or free-camera
    // translation. Timer and collision are limiter sources; Bounce/Stop/Off
    // retain the existing per-axis semantics.
    Camera::CameraTuning zoomTuning = autoTuning;
    zoomTuning.autoZoomUnitsPerSecond = 100.0F;

    Camera::OrbitMode timerZoomOrbit;
    if (!timerZoomOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C9 Auto Zoom timer seed rejected");
    Camera::AutoMotionConfig timerZoom{};
    timerZoom.zoom.direction = Camera::AutoMotionDirection::Positive;
    timerZoom.zoom.limiter = Camera::AutoMotionLimiter::Bounce;
    timerZoom.zoom.boundary = Camera::AutoMotionBoundary::Numeric; // C9: TIMER for Zoom
    timerZoom.zoom.range = 0.2F;
    const float zoomDistanceBefore = timerZoomOrbit.Distance();
    (void)timerZoomOrbit.Tick(0.1F, autoMotionFocus, none, zoomTuning, timerZoom);
    if (!(timerZoomOrbit.Distance() > zoomDistanceBefore)) return Fail("C9 Auto Zoom OUT did not increase Orbit distance");
    (void)timerZoomOrbit.Tick(0.1F, autoMotionFocus, none, zoomTuning, timerZoom);
    if (timerZoomOrbit.AutoMotionSnapshot().zoom != Camera::AutoMotionDirection::Negative) return Fail("C9 Auto Zoom TIMER BOUNCE did not reverse");

    Camera::OrbitMode stopZoomOrbit;
    if (!stopZoomOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C9 Auto Zoom STOP seed rejected");
    Camera::AutoMotionConfig stopZoom{};
    stopZoom.zoom.direction = Camera::AutoMotionDirection::Positive;
    stopZoom.zoom.limiter = Camera::AutoMotionLimiter::Stop;
    stopZoom.zoom.boundary = Camera::AutoMotionBoundary::Numeric;
    stopZoom.zoom.range = 0.1F;
    (void)stopZoomOrbit.Tick(0.1F, autoMotionFocus, none, zoomTuning, stopZoom);
    const auto stopZoomSnapshot = stopZoomOrbit.AutoMotionSnapshot();
    if (!stopZoomSnapshot.zoomStopped || stopZoomSnapshot.zoom != Camera::AutoMotionDirection::Off) return Fail("C9 Auto Zoom TIMER STOP did not stop");

    Camera::OrbitMode freeZoomOrbit;
    if (!freeZoomOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C9 Auto Zoom OFF limiter seed rejected");
    Camera::AutoMotionConfig freeZoom{};
    freeZoom.zoom.direction = Camera::AutoMotionDirection::Positive;
    freeZoom.zoom.limiter = Camera::AutoMotionLimiter::Off;
    freeZoom.zoom.boundary = Camera::AutoMotionBoundary::Numeric;
    freeZoom.zoom.range = 0.1F;
    for (int i = 0; i < 5; ++i) (void)freeZoomOrbit.Tick(0.1F, autoMotionFocus, none, zoomTuning, freeZoom);
    const auto freeZoomSnapshot = freeZoomOrbit.AutoMotionSnapshot();
    if (freeZoomSnapshot.zoom != Camera::AutoMotionDirection::Positive || freeZoomSnapshot.zoomStopped) return Fail("C9 Auto Zoom limiter OFF was silently timer-bounded");

    Camera::OrbitMode collisionZoomOrbit;
    if (!collisionZoomOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C9B Auto Zoom collision seed rejected");
    Camera::AutoMotionConfig collisionZoom{};
    collisionZoom.zoom.direction = Camera::AutoMotionDirection::Positive;
    collisionZoom.zoom.limiter = Camera::AutoMotionLimiter::Bounce;
    collisionZoom.zoom.boundary = Camera::AutoMotionBoundary::Collision;
    (void)collisionZoomOrbit.Tick(0.1F, autoMotionFocus, none, zoomTuning, collisionZoom);
    const float collisionAttemptedDistance = collisionZoomOrbit.Distance();
    const auto collisionAttemptedEuler = Camera::EulerFromPose(collisionZoomOrbit.CurrentPose());
    if (!collisionZoomOrbit.AutoZoomCollisionProbeRequired(collisionZoom.zoom)) return Fail("C9B Auto Zoom OUT did not request radial collision probe");
    const auto collisionZoomSafe = collisionZoomOrbit.ResolveAutoZoomCollision(collisionZoom.zoom, 150.0F, 70.0F);
    if (!Camera::ValidatePose(collisionZoomSafe)) return Fail("C9B Auto Zoom radial BOUNCE produced invalid pose");
    if (!Near(collisionZoomOrbit.Distance(), 150.0F, 0.001F) || !Near(collisionZoomOrbit.RequestedDistance(), 150.0F, 0.001F)) {
        return Fail("C9B Auto Zoom radial BOUNCE did not rebase requested/rendered logical distance to safe boundary");
    }
    if (!(collisionAttemptedDistance > collisionZoomOrbit.Distance())) return Fail("C9B Auto Zoom collision setup did not contract from attempted OUT distance");
    const auto collisionSafeEuler = Camera::EulerFromPose(collisionZoomSafe);
    if (!(collisionAttemptedEuler.valid && collisionSafeEuler.valid &&
        Near(collisionAttemptedEuler.yaw, collisionSafeEuler.yaw, 0.0001F) &&
        Near(collisionAttemptedEuler.pitch, collisionSafeEuler.pitch, 0.0001F))) {
        return Fail("C9B radial Auto Zoom boundary rewound Orbit orientation instead of distance-only resolve");
    }
    if (collisionZoomOrbit.AutoMotionSnapshot().zoom != Camera::AutoMotionDirection::Negative) return Fail("C9B Auto Zoom COLLISION BOUNCE did not reverse OUT to IN");
    if (collisionZoomOrbit.AutoZoomCollisionProbeRequired(collisionZoom.zoom)) return Fail("C9B Auto Zoom IN kept requesting radial collision probe after BOUNCE");

    // Generic translation/radial contact must not own Zoom anymore. C9/C9A fed
    // this edge through dominant-axis attribution and translation rollback.
    collisionZoomOrbit.NotifyCollision(true);
    (void)collisionZoomOrbit.Tick(0.1F, autoMotionFocus, none, zoomTuning, collisionZoom);
    if (collisionZoomOrbit.AutoMotionSnapshot().zoom != Camera::AutoMotionDirection::Negative) return Fail("C9B generic collision lane re-flipped Auto Zoom");

    Camera::OrbitMode stopCollisionZoomOrbit;
    if (!stopCollisionZoomOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C9B Auto Zoom collision STOP seed rejected");
    Camera::AutoMotionConfig collisionStopZoom = collisionZoom;
    collisionStopZoom.zoom.limiter = Camera::AutoMotionLimiter::Stop;
    (void)stopCollisionZoomOrbit.Tick(0.1F, autoMotionFocus, none, zoomTuning, collisionStopZoom);
    if (!stopCollisionZoomOrbit.AutoZoomCollisionProbeRequired(collisionStopZoom.zoom)) return Fail("C9B Auto Zoom STOP OUT did not request radial probe");
    (void)stopCollisionZoomOrbit.ResolveAutoZoomCollision(collisionStopZoom.zoom, 155.0F, 70.0F);
    const auto stopCollisionSnapshot = stopCollisionZoomOrbit.AutoMotionSnapshot();
    if (!stopCollisionSnapshot.zoomStopped || stopCollisionSnapshot.zoom != Camera::AutoMotionDirection::Off) return Fail("C9B Auto Zoom COLLISION STOP did not stop at safe boundary");
    if (!Near(stopCollisionZoomOrbit.Distance(), 155.0F, 0.001F) || !Near(stopCollisionZoomOrbit.RequestedDistance(), 155.0F, 0.001F)) {
        return Fail("C9B Auto Zoom COLLISION STOP did not pin logical distance to safe boundary");
    }

    // Probe policy is axis-local and independent from the global rendered-camera
    // collision setting. Backend decides only whether to apply global clamp after
    // this radial Auto Zoom boundary has been resolved.
    using Cinema::Camera::AutoMotionCollisionLimiterPolicy::RequiresZoomProbe;
    if (!RequiresZoomProbe(
            Camera::CameraModeKind::AutoMotion, collisionZoom.zoom, Camera::AutoMotionDirection::Positive, false)) {
        return Fail("C9B Auto Zoom COLLISION probe policy rejected OUT");
    }
    if (RequiresZoomProbe(
            Camera::CameraModeKind::AutoMotion, collisionZoom.zoom, Camera::AutoMotionDirection::Negative, false)) {
        return Fail("C9B Auto Zoom IN incorrectly requested radial collision probe");
    }
    Camera::AutoMotionAxisConfig timerOnlyZoom = collisionZoom.zoom;
    timerOnlyZoom.boundary = Camera::AutoMotionBoundary::Numeric;
    if (RequiresZoomProbe(
            Camera::CameraModeKind::AutoMotion, timerOnlyZoom, Camera::AutoMotionDirection::Positive, false)) {
        return Fail("C9B TIMER-only Auto Zoom incorrectly requested collision probe");
    }
    Camera::AutoMotionAxisConfig limiterOffZoom = collisionZoom.zoom;
    limiterOffZoom.limiter = Camera::AutoMotionLimiter::Off;
    if (RequiresZoomProbe(
            Camera::CameraModeKind::AutoMotion, limiterOffZoom, Camera::AutoMotionDirection::Positive, false)) {
        return Fail("C9B limiter OFF incorrectly requested collision probe");
    }
    if (RequiresZoomProbe(
            Camera::CameraModeKind::Orbit, collisionZoom.zoom, Camera::AutoMotionDirection::Positive, false)) {
        return Fail("C9B non-AutoMotion Orbit incorrectly requested Auto Zoom collision probe");
    }
    if (RequiresZoomProbe(
            Camera::CameraModeKind::AutoMotion, collisionZoom.zoom, Camera::AutoMotionDirection::Positive, true)) {
        return Fail("C9B stopped Auto Zoom incorrectly requested collision probe");
    }

    // C9C: the opposite radial boundary is the generic AIM/focus envelope. It
    // must work without actor-type knowledge: IN + COLLISION BOUNCE reaches the
    // focus envelope, rebases to 42 units, and reverses back OUT.
    Camera::OrbitMode innerAimBounceOrbit;
    if (!innerAimBounceOrbit.Enter(Seed({ 0.0F, -55.0F, 70.0F }), autoMotionFocus)) return Fail("C9C inner AIM BOUNCE seed rejected");
    Camera::AutoMotionConfig innerAimBounce{};
    innerAimBounce.zoom.direction = Camera::AutoMotionDirection::Negative;
    innerAimBounce.zoom.limiter = Camera::AutoMotionLimiter::Bounce;
    innerAimBounce.zoom.boundary = Camera::AutoMotionBoundary::Collision;
    bool innerAimEdge = false;
    for (int i = 0; i < 30 && !innerAimEdge; ++i) {
        (void)innerAimBounceOrbit.Tick(0.1F, autoMotionFocus, none, zoomTuning, innerAimBounce);
        innerAimEdge = innerAimBounceOrbit.ConsumeAutoZoomAimBoundaryEdge();
    }
    if (!innerAimEdge) return Fail("C9C Auto Zoom IN never acquired AIM envelope boundary");
    if (innerAimBounceOrbit.AutoMotionSnapshot().zoom != Camera::AutoMotionDirection::Positive) return Fail("C9C AIM-envelope BOUNCE did not reverse IN to OUT");
    if (!Near(innerAimBounceOrbit.Distance(), 42.0F, 0.01F) || !Near(innerAimBounceOrbit.RequestedDistance(), 42.0F, 0.01F)) {
        return Fail("C9C AIM-envelope BOUNCE did not rebase to generic 42-unit focus boundary");
    }

    Camera::OrbitMode innerAimStopOrbit;
    if (!innerAimStopOrbit.Enter(Seed({ 0.0F, -55.0F, 70.0F }), autoMotionFocus)) return Fail("C9C inner AIM STOP seed rejected");
    Camera::AutoMotionConfig innerAimStop = innerAimBounce;
    innerAimStop.zoom.limiter = Camera::AutoMotionLimiter::Stop;
    bool innerStopEdge = false;
    for (int i = 0; i < 30 && !innerStopEdge; ++i) {
        (void)innerAimStopOrbit.Tick(0.1F, autoMotionFocus, none, zoomTuning, innerAimStop);
        innerStopEdge = innerAimStopOrbit.ConsumeAutoZoomAimBoundaryEdge();
    }
    const auto innerStopSnapshot = innerAimStopOrbit.AutoMotionSnapshot();
    if (!innerStopEdge || !innerStopSnapshot.zoomStopped || innerStopSnapshot.zoom != Camera::AutoMotionDirection::Off) {
        return Fail("C9C AIM-envelope STOP did not stop at inner boundary");
    }

    Camera::OrbitMode timerOnlyInnerOrbit;
    if (!timerOnlyInnerOrbit.Enter(Seed({ 0.0F, -55.0F, 70.0F }), autoMotionFocus)) return Fail("C9C timer-only inner seed rejected");
    Camera::AutoMotionConfig timerOnlyInner = innerAimBounce;
    timerOnlyInner.zoom.boundary = Camera::AutoMotionBoundary::Numeric;
    timerOnlyInner.zoom.range = 60.0F;
    for (int i = 0; i < 30; ++i) (void)timerOnlyInnerOrbit.Tick(0.1F, autoMotionFocus, none, zoomTuning, timerOnlyInner);
    if (timerOnlyInnerOrbit.ConsumeAutoZoomAimBoundaryEdge()) return Fail("C9C TIMER-only Zoom incorrectly used AIM collision envelope");

    // C9C Surface Flow pure math: a glancing hit preserves its tangent component;
    // a head-on hit still yields stable tangent alternatives instead of zeroing
    // all movement. Preferred flow survives as the first continuity candidate.
    using Cinema::Camera::SurfaceFlowPolicy::BuildCandidates;
    const auto glancingFlow = BuildCandidates({ -10.0F, 8.0F, 0.0F }, { 1.0F, 0.0F, 0.0F });
    if (!glancingFlow.valid || !glancingFlow.projectedPrimary) return Fail("C9C glancing Surface Flow failed to build projected tangent");
    if (!Near(Cinema::Camera::SurfaceFlowPolicy::Dot(glancingFlow.directions[0], glancingFlow.orientedNormal), 0.0F, 0.001F)) {
        return Fail("C9C Surface Flow projected tangent still penetrates contact normal");
    }
    if (!(glancingFlow.directions[0].y > 0.5F)) return Fail("C9C Surface Flow lost intended along-wall direction");

    const auto headOnFlow = BuildCandidates({ -10.0F, 0.0F, 0.0F }, { 1.0F, 0.0F, 0.0F }, { 0.0F, 1.0F, 0.0F });
    if (!headOnFlow.valid || headOnFlow.projectedPrimary) return Fail("C9C head-on Surface Flow incorrectly reported direct projected motion");
    if (!(headOnFlow.directions[1].y > 0.5F)) return Fail("C9C Surface Flow did not preserve preferred tangent continuity");
    bool hasAwayCornerArc = false;
    for (const auto& dir : headOnFlow.directions) {
        if (Cinema::Core::Length(dir) <= 0.0001F) continue;
        const float normalDot = Cinema::Camera::SurfaceFlowPolicy::Dot(dir, headOnFlow.orientedNormal);
        if (normalDot < -0.001F) {
            return Fail("C12A-BF7 Surface Flow candidate points through solid surface");
        }
        if (normalDot > 0.10F) hasAwayCornerArc = true;
    }
    if (!hasAwayCornerArc) return Fail("C12A-BF7 Surface Flow lacks away-from-surface corner arcs");

    // BF7 local corridor scoring: a route that moves along/away from the first
    // surface and then re-opens the user's desired direction must beat a short
    // dead-end tangent. Continuity biases the same side but must not hard-lock it.
    const float deadEndScore = Cinema::Camera::SurfaceCorridorPolicy::Score(
        0.35F, 0.05F, 0.0F, 0.9F, 0.0F, 0.0F);
    const float aroundCornerScore = Cinema::Camera::SurfaceCorridorPolicy::Score(
        0.95F, 0.90F, 0.2F, 0.7F, 0.25F, 0.0F);
    if (!(aroundCornerScore > deadEndScore)) return Fail("C12A-BF7 corridor scoring does not prefer around-corner escape");
    if (!Cinema::Camera::SurfaceCorridorPolicy::FirstLegUsable(0.25F) ||
        Cinema::Camera::SurfaceCorridorPolicy::FirstLegUsable(0.10F)) {
        return Fail("C12A-BF7 corridor first-leg viability threshold invalid");
    }
    if (Cinema::Camera::SurfaceCorridorPolicy::kCandidateBudget != 16U)
        return Fail("C12A-BF7 local corridor planner candidate budget is not fixed at 16");
    const Cinema::Core::Vec3 sameSideA{ 1.0F, 0.0F, 0.0F };
    const Cinema::Core::Vec3 sameSideB{ 0.8F, 0.2F, 0.0F };
    const Cinema::Core::Vec3 oppositeSide{ -1.0F, 0.0F, 0.0F };
    if (!Cinema::Camera::SurfaceCorridorPolicy::SameCorridorHemisphere(sameSideA, sameSideB) ||
        Cinema::Camera::SurfaceCorridorPolicy::SameCorridorHemisphere(sameSideA, oppositeSide)) {
        return Fail("C12A-BF7 sticky corridor hemisphere contract invalid");
    }

    // BF8 fixes the actual runtime lane from the user's corner test: Orbit
    // stayed in RADIAL collision while BF7's planner waited behind MOTION
    // collision. A route with near-side radial sight + resumable intent must
    // outrank a path that only has a clear first translation leg.
    const float radialDeadEnd = Cinema::Camera::SurfaceCorridorPolicy::RadialScore(
        1.0F, 0.60F, 0.05F, 0.9F, 0.8F, 0.0F);
    const float radialAroundCorner = Cinema::Camera::SurfaceCorridorPolicy::RadialScore(
        0.95F, 1.0F, 0.90F, 0.2F, 0.7F, 0.0F);
    if (!(radialAroundCorner > radialDeadEnd))
        return Fail("C12A-BF8 radial corridor scoring does not prefer recovered pivot-camera sight");
    if (!Cinema::Camera::SurfaceCorridorPolicy::RadialCorridorUsable(0.99F) ||
        Cinema::Camera::SurfaceCorridorPolicy::RadialCorridorUsable(0.95F)) {
        return Fail("C12A-BF8 radial corridor safety threshold invalid");
    }
    if (Cinema::Camera::SurfaceCorridorPolicy::kRadialLookAheadDistances.size() != 3U ||
        Cinema::Camera::SurfaceCorridorPolicy::kRadialLookAheadDistances.back() != 64.0F) {
        return Fail("C12A-BF8 radial look-ahead budget is not bounded 16/32/64");
    }

    // BF9 camera authority: manual input remains supreme, but once the
    // target aim actually leaves the frame Re-Focus must preempt collision
    // navigation and Auto Motion immediately. A configured hard threshold may
    // request earlier takeover, never later than the visible frame edge.
    using Authority = Cinema::Camera::CameraAuthorityPolicy::Owner;
    if (!Near(Cinema::Camera::CameraAuthorityPolicy::ImmediateRefocusThreshold(1.05F), 1.0F, 0.0001F) ||
        !Near(Cinema::Camera::CameraAuthorityPolicy::ImmediateRefocusThreshold(0.80F), 0.80F, 0.0001F)) {
        return Fail("C12A-BF9 Re-Focus hard threshold can postpone takeover beyond frame edge");
    }
    if (Cinema::Camera::CameraAuthorityPolicy::AimOutsideFrame(0.99F) ||
        !Cinema::Camera::CameraAuthorityPolicy::AimOutsideFrame(1.00F)) {
        return Fail("C12A-BF9 visible frame-edge classification invalid");
    }
    if (Cinema::Camera::CameraAuthorityPolicy::Decide(false, true, false, 1.01F, false, true) != Authority::Refocus)
        return Fail("C12A-BF9 frame-exit did not preempt Surface Navigation");
    if (Cinema::Camera::CameraAuthorityPolicy::Decide(false, true, true, 0.80F, false, true) != Authority::Refocus)
        return Fail("C12A-BF9 active Re-Focus did not preempt Surface Navigation");
    if (Cinema::Camera::CameraAuthorityPolicy::Decide(false, true, false, 0.20F, true, true) != Authority::Refocus)
        return Fail("C12A-BF9 visibility recovery did not own camera authority");
    if (Cinema::Camera::CameraAuthorityPolicy::Decide(true, true, true, 1.20F, true, true) != Authority::User)
        return Fail("C12A-BF9 manual user input lost top camera authority");
    if (Cinema::Camera::CameraAuthorityPolicy::Decide(false, true, false, 0.20F, false, true) != Authority::SurfaceNavigation)
        return Fail("C12A-BF9 healthy framing incorrectly suppresses Surface Navigation");
    if (Cinema::Camera::CameraAuthorityPolicy::Decide(false, true, false, 0.20F, false, false) != Authority::AutoMotion)
        return Fail("C12A-BF9 Auto Motion did not remain lowest-priority owner");
    if (!Cinema::Camera::CameraAuthorityPolicy::FreezeAutoSpatial(Authority::Refocus) ||
        Cinema::Camera::CameraAuthorityPolicy::AllowSurfaceNavigation(Authority::Refocus)) {
        return Fail("C12A-BF9 Re-Focus ownership does not freeze lower spatial authority");
    }

    // Committing a routed Orbit pose rebases the logical camera rather than
    // leaving a rendered-only offset that would snap back into the obstacle.
    Camera::OrbitMode surfaceRebaseOrbit;
    if (!surfaceRebaseOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C9C Surface Flow Orbit seed rejected");
    const auto surfaceSeed = surfaceRebaseOrbit.CurrentPose();
    const Cinema::Core::Vec3 surfaceSafePosition{ surfaceSeed.position.x + 24.0F, surfaceSeed.position.y, surfaceSeed.position.z };
    const auto surfaceCommitted = surfaceRebaseOrbit.CommitSurfaceFlowPose(surfaceSafePosition, 70.0F);
    if (!Camera::ValidatePose(surfaceCommitted)) return Fail("C9C Surface Flow Orbit rebase invalidated pose");
    if (Cinema::Core::Length(Cinema::Core::Subtract(surfaceCommitted.position, surfaceSafePosition)) > 0.05F) return Fail("C9C Surface Flow Orbit did not commit routed position");
    if (!AimMatches(surfaceCommitted, autoMotionFocus.position)) return Fail("C9C Surface Flow Orbit lost AIM after deflection rebase");
    const auto surfaceNext = surfaceRebaseOrbit.Tick(0.0F, autoMotionFocus, none, autoTuning, Camera::AutoMotionConfig{});
    if (Cinema::Core::Length(Cinema::Core::Subtract(surfaceNext.position, surfaceCommitted.position)) > 0.05F) return Fail("C9C Surface Flow Orbit snapped back after logical rebase");

    // C10 Auto FoV: lens-only automation with TIMER limiter. Negative narrows
    // (decreases FoV degrees), Positive widens, and collision ownership is not
    // consulted by this channel.
    Camera::OrbitMode autoFovOrbit;
    if (!autoFovOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C10 Auto FoV seed rejected");
    Camera::CameraTuning fovTuning = autoTuning;
    fovTuning.autoFovDegreesPerSecond = 10.0F;
    Camera::AutoMotionConfig timerFov{};
    timerFov.fov.direction = Camera::AutoMotionDirection::Negative;
    timerFov.fov.limiter = Camera::AutoMotionLimiter::Bounce;
    timerFov.fov.boundary = Camera::AutoMotionBoundary::Numeric;
    timerFov.fov.range = 0.2F;
    const auto fovNarrow = autoFovOrbit.Tick(0.1F, autoMotionFocus, none, fovTuning, timerFov);
    if (!(fovNarrow.fovDegrees < 70.0F)) return Fail("C10 Auto FoV NARROW did not decrease FoV");
    const auto fovBounce = autoFovOrbit.Tick(0.1F, autoMotionFocus, none, fovTuning, timerFov);
    if (autoFovOrbit.AutoMotionSnapshot().fov != Camera::AutoMotionDirection::Positive) return Fail("C10 Auto FoV TIMER BOUNCE did not reverse NARROW to WIDE");
    const auto fovWide = autoFovOrbit.Tick(0.1F, autoMotionFocus, none, fovTuning, timerFov);
    if (!(fovWide.fovDegrees > fovBounce.fovDegrees)) return Fail("C10 Auto FoV WIDE did not increase FoV after bounce");

    Camera::OrbitMode stopFovOrbit;
    if (!stopFovOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C10 Auto FoV STOP seed rejected");
    Camera::AutoMotionConfig stopFov = timerFov;
    stopFov.fov.limiter = Camera::AutoMotionLimiter::Stop;
    stopFov.fov.range = 0.1F;
    (void)stopFovOrbit.Tick(0.1F, autoMotionFocus, none, fovTuning, stopFov);
    const auto stopFovSnapshot = stopFovOrbit.AutoMotionSnapshot();
    if (!stopFovSnapshot.fovStopped || stopFovSnapshot.fov != Camera::AutoMotionDirection::Off) return Fail("C10 Auto FoV TIMER STOP did not stop");

    Camera::OrbitMode freeFovOrbit;
    if (!freeFovOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C10 Auto FoV OFF seed rejected");
    Camera::AutoMotionConfig freeFov{};
    freeFov.fov.direction = Camera::AutoMotionDirection::Positive;
    freeFov.fov.limiter = Camera::AutoMotionLimiter::Off;
    freeFov.fov.boundary = Camera::AutoMotionBoundary::Collision; // malformed caller must not invent collision ownership
    freeFov.fov.range = 0.1F;
    const auto freeFovA = freeFovOrbit.Tick(0.1F, autoMotionFocus, none, fovTuning, freeFov);
    const auto freeFovB = freeFovOrbit.Tick(0.1F, autoMotionFocus, none, fovTuning, freeFov);
    if (!(freeFovB.fovDegrees > freeFovA.fovDegrees)) return Fail("C10 Auto FoV limiter OFF was silently timer/collision bounded");
    if (freeFovOrbit.AutoMotionSnapshot().fov != Camera::AutoMotionDirection::Positive || freeFovOrbit.AutoMotionSnapshot().fovStopped) return Fail("C10 Auto FoV OFF runtime state changed unexpectedly");

    // C11 Auto Move: physical CLOSER/AWAY translation is a separate channel
    // from Orbit Zoom. Base Orbit distance remains unchanged while the rendered
    // camera moves along the current AIM axis. Numeric means TIMER; Collision is
    // an independent world-sweep limiter and CLOSER also owns the AIM envelope.
    Camera::CameraTuning moveTuning = autoTuning;
    moveTuning.autoMoveUnitsPerSecond = 100.0F;
    Camera::OrbitMode timerMoveOrbit;
    if (!timerMoveOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C11 Auto Move timer seed rejected");
    Camera::AutoMotionConfig timerMove{};
    timerMove.move.direction = Camera::AutoMotionDirection::Positive;
    timerMove.move.limiter = Camera::AutoMotionLimiter::Bounce;
    timerMove.move.boundary = Camera::AutoMotionBoundary::Numeric;
    timerMove.move.range = 0.2F;
    const float moveBaseDistance = timerMoveOrbit.Distance();
    const auto moveAway = timerMoveOrbit.Tick(0.1F, autoMotionFocus, none, moveTuning, timerMove);
    const float moveAwayDistance = Cinema::Core::Length(Cinema::Core::Subtract(autoMotionFocus.position, moveAway.position));
    if (!(moveAwayDistance > moveBaseDistance + 5.0F)) return Fail("C11 Auto Move AWAY did not translate camera");
    if (!Near(timerMoveOrbit.Distance(), moveBaseDistance, 0.01F)) return Fail("C11 Auto Move mutated Orbit Zoom distance");

    // A collision-routed Move pose must stay owned by the Move offset. Rebase
    // direction to the safe corridor without folding physical translation into
    // the underlying Orbit/Zoom distance.
    const auto moveSafePoint = Cinema::Core::Add(moveAway.position, Cinema::Core::Vec3{ 15.0F, 0.0F, 0.0F });
    const auto moveCommitted = timerMoveOrbit.CommitAutoMoveCollisionPose(moveSafePoint, moveAway.fovDegrees);
    if (!Camera::ValidatePose(moveCommitted)) return Fail("C11 Auto Move collision commit invalidated pose");
    if (!Near(timerMoveOrbit.Distance(), moveBaseDistance, 0.01F)) return Fail("C11 Auto Move collision commit stole Orbit Zoom distance ownership");
    if (Cinema::Core::Length(Cinema::Core::Subtract(moveCommitted.position, moveSafePoint)) > 0.10F) return Fail("C11 Auto Move collision commit did not preserve safe routed position");
    (void)timerMoveOrbit.Tick(0.1F, autoMotionFocus, none, moveTuning, timerMove);
    if (timerMoveOrbit.AutoMotionSnapshot().move != Camera::AutoMotionDirection::Negative) return Fail("C11 Auto Move TIMER BOUNCE did not reverse AWAY to CLOSER");
    const auto moveCloserAfterBounce = timerMoveOrbit.Tick(0.1F, autoMotionFocus, none, moveTuning, timerMove);
    const float moveCloserDistance = Cinema::Core::Length(Cinema::Core::Subtract(autoMotionFocus.position, moveCloserAfterBounce.position));
    if (!(moveCloserDistance < moveAwayDistance)) return Fail("C11 Auto Move CLOSER did not reverse physical translation");

    Camera::OrbitMode stopMoveOrbit;
    if (!stopMoveOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C11 Auto Move STOP seed rejected");
    Camera::AutoMotionConfig stopMove = timerMove;
    stopMove.move.limiter = Camera::AutoMotionLimiter::Stop;
    stopMove.move.range = 0.1F;
    (void)stopMoveOrbit.Tick(0.1F, autoMotionFocus, none, moveTuning, stopMove);
    if (!stopMoveOrbit.AutoMotionSnapshot().moveStopped || stopMoveOrbit.AutoMotionSnapshot().move != Camera::AutoMotionDirection::Off) return Fail("C11 Auto Move TIMER STOP did not stop");

    Camera::OrbitMode aimMoveOrbit;
    if (!aimMoveOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C11 Auto Move AIM seed rejected");
    Camera::AutoMotionConfig aimMove{};
    aimMove.move.direction = Camera::AutoMotionDirection::Negative;
    aimMove.move.limiter = Camera::AutoMotionLimiter::Bounce;
    aimMove.move.boundary = Camera::AutoMotionBoundary::Collision;
    Camera::CameraTuning fastMoveTuning = moveTuning;
    fastMoveTuning.autoMoveUnitsPerSecond = 1000.0F;
    (void)aimMoveOrbit.Tick(0.1F, autoMotionFocus, none, fastMoveTuning, aimMove);
    const auto aimMovePose = aimMoveOrbit.Tick(0.1F, autoMotionFocus, none, fastMoveTuning, aimMove);
    if (!aimMoveOrbit.ConsumeAutoMoveAimBoundaryEdge()) return Fail("C11 Auto Move CLOSER did not acquire AIM envelope collision");
    if (aimMoveOrbit.AutoMotionSnapshot().move != Camera::AutoMotionDirection::Negative) return Fail("C11 Auto Move AIM edge resolved before world-sweep ordering");
    aimMoveOrbit.ResolveAutoMoveCollisionBoundary(aimMove.move); // backend does this only after a clear world sweep
    if (aimMoveOrbit.AutoMotionSnapshot().move != Camera::AutoMotionDirection::Positive) return Fail("C11 Auto Move AIM BOUNCE did not reverse to AWAY");
    const float aimMoveDistance = Cinema::Core::Length(Cinema::Core::Subtract(autoMotionFocus.position, aimMovePose.position));
    if (!Near(aimMoveDistance, 42.0F, 0.05F)) return Fail("C11 Auto Move AIM envelope safe distance changed");

    Camera::AutoMotionAxisConfig moveCollisionConfig{};
    moveCollisionConfig.direction = Camera::AutoMotionDirection::Positive;
    moveCollisionConfig.limiter = Camera::AutoMotionLimiter::Bounce;
    moveCollisionConfig.boundary = Camera::AutoMotionBoundary::Collision;
    if (!Camera::AutoMotionCollisionLimiterPolicy::RequiresMoveProbe(
            Camera::CameraModeKind::AutoMotion, moveCollisionConfig,
            Camera::AutoMotionDirection::Positive, false)) return Fail("C11 Auto Move COLLISION probe ownership missing");
    if (Camera::AutoMotionCollisionLimiterPolicy::RequiresMoveProbe(
            Camera::CameraModeKind::Orbit, moveCollisionConfig,
            Camera::AutoMotionDirection::Positive, false)) return Fail("C11 Auto Move collision leaked outside Auto Motion mode");
    moveCollisionConfig.limiter = Camera::AutoMotionLimiter::Off;
    if (Camera::AutoMotionCollisionLimiterPolicy::RequiresMoveProbe(
            Camera::CameraModeKind::AutoMotion, moveCollisionConfig,
            Camera::AutoMotionDirection::Positive, false)) return Fail("C11 Auto Move limiter OFF still requested collision probe");

    // C11-BF1 combined-axis ownership: world CastRay safe distance is measured
    // in final camera space. Zoom must subtract the persistent Move contribution
    // before rebasing its own Orbit-distance channel.
    Camera::OrbitMode combinedOuterOrbit;
    if (!combinedOuterOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C11-BF1 combined outer seed rejected");
    Camera::AutoMotionConfig combinedMoveAway{};
    combinedMoveAway.move.direction = Camera::AutoMotionDirection::Positive;
    combinedMoveAway.move.limiter = Camera::AutoMotionLimiter::Off;
    Camera::CameraTuning combinedTuning = moveTuning;
    combinedTuning.autoMoveUnitsPerSecond = 100.0F;
    combinedTuning.autoZoomUnitsPerSecond = 0.0F;
    (void)combinedOuterOrbit.Tick(0.1F, autoMotionFocus, none, combinedTuning, combinedMoveAway);
    if (!Near(combinedOuterOrbit.AutoMoveOffset(), 10.0F, 0.05F)) return Fail("C11-BF1 combined outer Move setup failed");

    Camera::AutoMotionConfig combinedZoomOut{};
    combinedZoomOut.zoom.direction = Camera::AutoMotionDirection::Positive;
    combinedZoomOut.zoom.limiter = Camera::AutoMotionLimiter::Bounce;
    combinedZoomOut.zoom.boundary = Camera::AutoMotionBoundary::Collision;
    (void)combinedOuterOrbit.Tick(0.01F, autoMotionFocus, none, combinedTuning, combinedZoomOut);
    const float composedSafe = 185.0F;
    if (!Near(combinedOuterOrbit.ZoomOwnedSafeDistance(composedSafe), 175.0F, 0.05F)) return Fail("C11-BF1 Zoom did not remove Move contribution from world-safe distance");
    const auto combinedOuterResolved = combinedOuterOrbit.ResolveAutoZoomCollision(combinedZoomOut.zoom, composedSafe, 70.0F);
    if (combinedOuterOrbit.AutoMotionSnapshot().zoom != Camera::AutoMotionDirection::Negative) return Fail("C11-BF1 combined Zoom OUT collision did not bounce IN");
    if (!Near(combinedOuterOrbit.Distance(), 175.0F, 0.05F)) return Fail("C11-BF1 combined Zoom world boundary rebased wrong owner");
    const float combinedOuterFinal = Cinema::Core::Length(Cinema::Core::Subtract(autoMotionFocus.position, combinedOuterResolved.position));
    if (!Near(combinedOuterFinal, composedSafe, 0.10F)) return Fail("C11-BF1 combined Zoom world boundary changed final safe position");

    // The inner AIM envelope is also a final-space boundary. A retained CLOSER
    // Move offset means Zoom must bounce at baseDistance = 42 - moveOffset, not
    // at a hardcoded base 42 that would drive the final camera through the AIM.
    Camera::OrbitMode combinedInnerOrbit;
    if (!combinedInnerOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C11-BF1 combined inner seed rejected");
    Camera::AutoMotionConfig combinedMoveCloser{};
    combinedMoveCloser.move.direction = Camera::AutoMotionDirection::Negative;
    combinedMoveCloser.move.limiter = Camera::AutoMotionLimiter::Off;
    Camera::CameraTuning innerTuning = moveTuning;
    innerTuning.autoMoveUnitsPerSecond = 200.0F;
    innerTuning.autoZoomUnitsPerSecond = 1000.0F;
    (void)combinedInnerOrbit.Tick(0.1F, autoMotionFocus, none, innerTuning, combinedMoveCloser);
    if (!Near(combinedInnerOrbit.AutoMoveOffset(), -20.0F, 0.05F)) return Fail("C11-BF1 combined inner Move setup failed");
    Camera::AutoMotionConfig combinedZoomIn{};
    combinedZoomIn.zoom.direction = Camera::AutoMotionDirection::Negative;
    combinedZoomIn.zoom.limiter = Camera::AutoMotionLimiter::Bounce;
    combinedZoomIn.zoom.boundary = Camera::AutoMotionBoundary::Collision;
    bool combinedInnerEdge = false;
    Cinema::Core::CameraPose combinedInnerPose{};
    for (int i = 0; i < 20 && !combinedInnerEdge; ++i) {
        combinedInnerPose = combinedInnerOrbit.Tick(0.1F, autoMotionFocus, none, innerTuning, combinedZoomIn);
        combinedInnerEdge = combinedInnerOrbit.ConsumeAutoZoomAimBoundaryEdge();
    }
    if (!combinedInnerEdge) return Fail("C11-BF1 combined Zoom IN never acquired final AIM envelope");
    if (!Near(combinedInnerOrbit.Distance(), 62.0F, 0.15F)) return Fail("C11-BF1 combined Zoom AIM boundary ignored Move ownership");
    const float combinedInnerFinal = Cinema::Core::Length(Cinema::Core::Subtract(autoMotionFocus.position, combinedInnerPose.position));
    if (!Near(combinedInnerFinal, 42.0F, 0.15F)) return Fail("C11-BF1 combined Zoom AIM final radius changed");
    if (combinedInnerOrbit.AutoMotionSnapshot().zoom != Camera::AutoMotionDirection::Positive) return Fail("C11-BF1 combined Zoom AIM did not bounce OUT");

    // Auto Motion -> Orbit is an ownership handoff. Fold the visible Move offset
    // into manual Orbit distance, zero the transient channel, and preserve pose.
    Camera::ModeController moveHandoff;
    if (!moveHandoff.EnterAutoMotion(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C11-BF1 Move handoff Auto Motion seed rejected");
    Camera::AutoMotionConfig handoffMove{};
    handoffMove.move.direction = Camera::AutoMotionDirection::Positive;
    handoffMove.move.limiter = Camera::AutoMotionLimiter::Off;
    const auto handoffBefore = moveHandoff.Tick(0.1F, autoMotionFocus, none, combinedTuning, handoffMove);
    const float handoffFinalDistance = Cinema::Core::Length(Cinema::Core::Subtract(autoMotionFocus.position, handoffBefore.position));
    if (!(moveHandoff.AutoMoveOffset() > 5.0F)) return Fail("C11-BF1 Move handoff setup has no transient offset");
    if (!moveHandoff.EnterOrbit(handoffBefore, autoMotionFocus)) return Fail("C11-BF1 Move handoff Orbit transition rejected");
    const auto handoffAfter = moveHandoff.CurrentPose();
    if (Cinema::Core::Length(Cinema::Core::Subtract(handoffAfter.position, handoffBefore.position)) > 0.10F) return Fail("C11-BF1 Move->Orbit handoff changed visible pose");
    if (!Near(moveHandoff.AutoMoveOffset(), 0.0F, 0.001F)) return Fail("C11-BF1 Move offset leaked into Orbit mode");
    if (!Near(moveHandoff.RequestedOrbitDistance(), handoffFinalDistance, 0.10F)) return Fail("C11-BF1 Move->Orbit handoff did not fold framing into Orbit distance");
    const auto handoffTick = moveHandoff.Tick(0.016F, autoMotionFocus, none, combinedTuning, Camera::AutoMotionConfig{});
    if (Cinema::Core::Length(Cinema::Core::Subtract(handoffTick.position, handoffAfter.position)) > 0.25F) return Fail("C11-BF1 first Orbit frame snapped after Move handoff");

    // C12 Auto Re-Focus: framing supervision is not a ninth motion axis. It
    // monitors the source composition (manual/Auto Pan) in normalized frame
    // space, waits for a soft violation or acquires immediately on a hard one,
    // then contributes a separate smooth correction without mutating Zoom/Move.
    Camera::CameraTuning refocusTuning = autoTuning;
    refocusTuning.keyboardPanUnitsPerSecond = 200.0F;

    Camera::OrbitMode refocusOffOrbit;
    if (!refocusOffOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12 Re-Focus OFF seed rejected");
    Camera::CameraInputFrame refocusPanRight{};
    refocusPanRight.panKeyX = 1.0F;
    Camera::AutoMotionConfig refocusOff{};
    (void)refocusOffOrbit.Tick(0.1F, autoMotionFocus, refocusPanRight, refocusTuning, refocusOff);
    (void)refocusOffOrbit.Tick(0.1F, autoMotionFocus, refocusPanRight, refocusTuning, refocusOff);
    if (std::abs(refocusOffOrbit.RefocusCorrectionHorizontal()) > 0.001F) return Fail("C12 disabled Re-Focus changed framing");
    if (refocusOffOrbit.AutoMotionSnapshot().refocusActive || refocusOffOrbit.AutoMotionSnapshot().refocusWaiting) return Fail("C12 disabled Re-Focus acquired runtime state");

    Camera::OrbitMode refocusTimerOrbit;
    if (!refocusTimerOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12 Re-Focus timer seed rejected");
    Camera::AutoMotionConfig refocusTimer{};
    refocusTimer.refocus.enabled = true;
    refocusTimer.refocus.delaySeconds = 0.20F;
    refocusTimer.refocus.softFrameThreshold = 0.20F;
    refocusTimer.refocus.hardFrameThreshold = 2.0F;
    refocusTimer.refocus.releaseFrameThreshold = 0.05F;
    refocusTimer.refocus.smoothTimeSeconds = 0.10F;
    const float refocusBaseDistance = refocusTimerOrbit.Distance();
    (void)refocusTimerOrbit.Tick(0.1F, autoMotionFocus, refocusPanRight, refocusTuning, refocusTimer);
    (void)refocusTimerOrbit.Tick(0.1F, autoMotionFocus, refocusPanRight, refocusTuning, refocusTimer);
    if (!refocusTimerOrbit.AutoMotionSnapshot().refocusWaiting) return Fail("C12 soft framing violation did not arm timer");
    Camera::CameraInputFrame refocusNoInput{};
    (void)refocusTimerOrbit.Tick(0.1F, autoMotionFocus, refocusNoInput, refocusTuning, refocusTimer);
    const auto refocusTimerSnapshot = refocusTimerOrbit.AutoMotionSnapshot();
    if (!refocusTimerSnapshot.refocusActive || refocusTimerSnapshot.refocusHardTrigger) return Fail("C12 timed Re-Focus did not acquire with TIME reason");
    if (!(refocusTimerOrbit.RefocusCorrectionHorizontal() < -0.1F)) return Fail("C12 timed Re-Focus did not produce smooth counter-pan");
    if (!Near(refocusTimerOrbit.Distance(), refocusBaseDistance, 0.01F)) return Fail("C12 Re-Focus stole Zoom distance ownership");
    if (!Near(refocusTimerOrbit.AutoMoveOffset(), 0.0F, 0.001F)) return Fail("C12 Re-Focus invented Move ownership");

    Camera::OrbitMode refocusHardOrbit;
    if (!refocusHardOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12 Re-Focus hard seed rejected");
    Camera::AutoMotionConfig refocusHard = refocusTimer;
    refocusHard.refocus.delaySeconds = 10.0F;
    refocusHard.refocus.softFrameThreshold = 0.05F;
    refocusHard.refocus.hardFrameThreshold = 0.10F;
    (void)refocusHardOrbit.Tick(0.1F, autoMotionFocus, refocusPanRight, refocusTuning, refocusHard);
    const auto refocusHardSnapshot = refocusHardOrbit.AutoMotionSnapshot();
    if (!refocusHardSnapshot.refocusActive || !refocusHardSnapshot.refocusHardTrigger) return Fail("C12 hard framing violation did not acquire immediately");

    // C12A-BF10 regression: composition Re-Focus is a temporary supervisor, not
    // a terminal state. Once the rendered correction brings the aim back inside
    // the release envelope, fold that correction into base Pan, retire Re-Focus,
    // and preserve Auto Motion runtime so the configured motion continues.
    Camera::OrbitMode refocusResumeOrbit;
    if (!refocusResumeOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12A-BF10 resume seed rejected");
    Camera::AutoMotionConfig refocusResume = refocusHard;
    refocusResume.refocus.delaySeconds = 0.0F;
    refocusResume.refocus.softFrameThreshold = 0.05F;
    refocusResume.refocus.hardFrameThreshold = 0.10F;
    refocusResume.refocus.releaseFrameThreshold = 0.05F;
    refocusResume.refocus.smoothTimeSeconds = 0.10F;
    refocusResume.orbitX.direction = Camera::AutoMotionDirection::Positive;
    refocusResume.orbitX.limiter = Camera::AutoMotionLimiter::Off;
    (void)refocusResumeOrbit.Tick(0.10F, autoMotionFocus, refocusPanRight, refocusTuning, refocusResume);
    if (!refocusResumeOrbit.AutoMotionSnapshot().refocusActive) return Fail("C12A-BF10 resume setup never acquired Re-Focus");
    if (refocusResumeOrbit.AutoMotionSnapshot().orbitX != Camera::AutoMotionDirection::Positive) return Fail("C12A-BF10 resume setup lost Auto Orbit command");
    refocusResumeOrbit.SetRefocusVisibilityAutoMotionHold(true);
    bool refocusRecovered = false;
    for (int i = 0; i < 20; ++i) {
        (void)refocusResumeOrbit.Tick(0.05F, autoMotionFocus, refocusNoInput, refocusTuning, refocusResume);
        if (!refocusResumeOrbit.AutoMotionSnapshot().refocusActive) {
            refocusRecovered = true;
            break;
        }
    }
    if (!refocusRecovered) return Fail("C12A-BF10 Re-Focus remained latched after rendered framing recovered");
    if (std::abs(refocusResumeOrbit.RefocusCorrectionHorizontal()) > 0.001F ||
        std::abs(refocusResumeOrbit.RefocusCorrectionVertical()) > 0.001F) {
        return Fail("C12A-BF10 recovered Re-Focus correction was not folded into base Pan");
    }
    if (refocusResumeOrbit.AutoMotionSnapshot().orbitX != Camera::AutoMotionDirection::Positive)
        return Fail("C12A-BF10 Re-Focus commit reset Auto Orbit runtime");
    const auto refocusRecoveredPose = refocusResumeOrbit.CurrentPose();
    refocusResumeOrbit.SetRefocusVisibilityAutoMotionHold(false);
    const auto refocusAutoAgain = refocusResumeOrbit.Tick(0.10F, autoMotionFocus, refocusNoInput, refocusTuning, refocusResume);
    if (Cinema::Core::Length(Cinema::Core::Subtract(refocusAutoAgain.position, refocusRecoveredPose.position)) < 0.10F)
        return Fail("C12A-BF10 Auto Motion did not resume after Re-Focus completion");
    if (refocusResumeOrbit.AutoMotionSnapshot().orbitX != Camera::AutoMotionDirection::Positive)
        return Fail("C12A-BF10 Auto Orbit direction changed across Re-Focus handoff");

    // Manual input remains absolute authority over Re-Focus. Cancelling a visible
    // correction is pose-preserving: fold it into base Pan, clear the supervisor,
    // then let the user continue from exactly the shot they were seeing.
    Camera::OrbitMode refocusManualOrbit;
    if (!refocusManualOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12A-BF10 manual override seed rejected");
    (void)refocusManualOrbit.Tick(0.10F, autoMotionFocus, refocusPanRight, refocusTuning, refocusResume);
    if (!refocusManualOrbit.AutoMotionSnapshot().refocusActive ||
        std::abs(refocusManualOrbit.RefocusCorrectionHorizontal()) < 0.01F) {
        return Fail("C12A-BF10 manual override setup has no active visible Re-Focus correction");
    }
    const auto manualTakeoverBefore = refocusManualOrbit.CurrentPose();
    refocusManualOrbit.SetRefocusVisibilityUserOverride(true);
    const auto manualTakeoverAfter = refocusManualOrbit.Tick(0.0F, autoMotionFocus, refocusNoInput, refocusTuning, refocusResume);
    if (Cinema::Core::Length(Cinema::Core::Subtract(manualTakeoverAfter.position, manualTakeoverBefore.position)) > 0.05F)
        return Fail("C12A-BF10 manual takeover snapped while cancelling Re-Focus");
    if (refocusManualOrbit.AutoMotionSnapshot().refocusActive || refocusManualOrbit.AutoMotionSnapshot().refocusWaiting)
        return Fail("C12A-BF10 Re-Focus kept authority during manual override");
    if (std::abs(refocusManualOrbit.RefocusCorrectionHorizontal()) > 0.001F ||
        std::abs(refocusManualOrbit.RefocusCorrectionVertical()) > 0.001F) {
        return Fail("C12A-BF10 manual override left hidden Re-Focus correction");
    }

    // Leaving Auto Motion while a correction is visible is a framing ownership
    // handoff. Fold the correction into manual Pan and retire the supervisor so
    // the first Orbit frame is byte-behavior stable rather than snapping back.
    Camera::ModeController refocusHandoff;
    if (!refocusHandoff.EnterAutoMotion(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12 Re-Focus handoff seed rejected");
    Camera::AutoMotionConfig refocusHandoffConfig = refocusTimer;
    refocusHandoffConfig.refocus.delaySeconds = 0.0F;
    refocusHandoffConfig.refocus.softFrameThreshold = 0.10F;
    refocusHandoffConfig.refocus.hardFrameThreshold = 0.20F;
    (void)refocusHandoff.Tick(0.1F, autoMotionFocus, refocusPanRight, refocusTuning, refocusHandoffConfig);
    const auto refocusHandoffBefore = refocusHandoff.Tick(0.1F, autoMotionFocus, refocusPanRight, refocusTuning, refocusHandoffConfig);
    if (!refocusHandoff.AutoMotionSnapshot().refocusActive) return Fail("C12 Re-Focus handoff setup never became active");
    if (std::abs(refocusHandoff.RefocusCorrectionHorizontal()) < 0.1F) return Fail("C12 Re-Focus handoff setup has no visible correction");
    if (!refocusHandoff.EnterOrbit(refocusHandoffBefore, autoMotionFocus)) return Fail("C12 Re-Focus handoff Orbit transition rejected");
    const auto refocusHandoffAfter = refocusHandoff.CurrentPose();
    if (Cinema::Core::Length(Cinema::Core::Subtract(refocusHandoffAfter.position, refocusHandoffBefore.position)) > 0.10F) return Fail("C12 Re-Focus->Orbit handoff changed visible pose");
    if (refocusHandoff.AutoMotionSnapshot().refocusActive || refocusHandoff.AutoMotionSnapshot().refocusWaiting) return Fail("C12 Re-Focus supervisor leaked into Orbit mode");
    if (std::abs(refocusHandoff.RefocusCorrectionHorizontal()) > 0.001F || std::abs(refocusHandoff.RefocusCorrectionVertical()) > 0.001F) return Fail("C12 Re-Focus correction leaked into Orbit mode");
    const auto refocusHandoffTick = refocusHandoff.Tick(0.016F, autoMotionFocus, refocusNoInput, refocusTuning, Camera::AutoMotionConfig{});
    if (Cinema::Core::Length(Cinema::Core::Subtract(refocusHandoffTick.position, refocusHandoffAfter.position)) > 0.25F) return Fail("C12 first Orbit frame snapped after Re-Focus handoff");

    // C12A visibility recovery policy: a five-ray aperture has explicit CLEAR /
    // PARTIAL / OCCLUDED semantics, deterministic search preserves the previous
    // side preference, and the recovery correction remains additive to Orbit.
    using VClass = Camera::RefocusVisibilityPolicy::VisibilityClass;
    if (Camera::RefocusVisibilityPolicy::Classify(5, 5) != VClass::Clear) return Fail("C12A visibility 5/5 not clear");
    if (Camera::RefocusVisibilityPolicy::Classify(3, 5) != VClass::Clear) return Fail("C12A visibility 3/5 not clear");
    if (Camera::RefocusVisibilityPolicy::Classify(2, 5) != VClass::Partial) return Fail("C12A visibility 2/5 not partial");
    if (Camera::RefocusVisibilityPolicy::Classify(1, 5) != VClass::Occluded) return Fail("C12A visibility 1/5 not occluded");
    const auto preferredLeft = Camera::RefocusVisibilityPolicy::BuildCandidates(-1, 0);
    if (!(preferredLeft[0].yawDeltaRadians < 0.0F && preferredLeft[1].yawDeltaRadians > 0.0F)) return Fail("C12A visibility side continuity order changed");
    const auto expandedSearch = Camera::RefocusVisibilityPolicy::BuildCandidates(1, 1);
    if (!(std::abs(expandedSearch[0].yawDeltaRadians) > std::abs(preferredLeft[0].yawDeltaRadians))) return Fail("C12A visibility tier expansion missing");

    Camera::OrbitMode visibilityOrbit;
    if (!visibilityOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12A visibility recovery seed rejected");
    Camera::AutoMotionConfig visibilityConfig{};
    visibilityConfig.refocus.enabled = true;
    visibilityConfig.refocus.visibilityEnabled = true;
    visibilityConfig.refocus.visibilitySmoothTimeSeconds = 0.10F;
    const float visibilityBaseDistance = visibilityOrbit.Distance();
    visibilityOrbit.SetRefocusVisibilityTargetWorld(0.45F, 0.15F);
    for (int i = 0; i < 6; ++i) (void)visibilityOrbit.Tick(0.05F, autoMotionFocus, refocusNoInput, refocusTuning, visibilityConfig);
    if (!(visibilityOrbit.RefocusVisibilityYawCorrection() > 0.10F)) return Fail("C12A visibility yaw recovery did not integrate");
    if (!(visibilityOrbit.RefocusVisibilityPitchCorrection() > 0.03F)) return Fail("C12A visibility pitch recovery did not integrate");
    if (!Near(visibilityOrbit.Distance(), visibilityBaseDistance, 0.01F)) return Fail("C12A visibility recovery stole Zoom distance ownership");
    if (!Near(visibilityOrbit.AutoMoveOffset(), 0.0F, 0.001F)) return Fail("C12A visibility recovery invented Move ownership");
    const auto sourcePos = visibilityOrbit.RefocusVisibilitySourcePosition();
    if (Cinema::Core::Length(Cinema::Core::Subtract(sourcePos, visibilityOrbit.CurrentPose().position)) < 1.0F) return Fail("C12A source visibility pose included recovery correction");

    Camera::ModeController visibilityHandoff;
    if (!visibilityHandoff.EnterAutoMotion(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12A visibility handoff seed rejected");
    visibilityHandoff.SetRefocusVisibilityTargetWorld(0.45F, 0.10F);
    auto visibilityBefore = visibilityHandoff.CurrentPose();
    for (int i = 0; i < 8; ++i) visibilityBefore = visibilityHandoff.Tick(0.05F, autoMotionFocus, refocusNoInput, refocusTuning, visibilityConfig);
    if (std::abs(visibilityHandoff.RefocusVisibilityYawCorrection()) < 0.10F) return Fail("C12A visibility handoff setup has no correction");
    if (!visibilityHandoff.EnterOrbit(visibilityBefore, autoMotionFocus)) return Fail("C12A visibility handoff Orbit transition rejected");
    const auto visibilityAfter = visibilityHandoff.CurrentPose();
    const float visibilityHandoffDelta = Cinema::Core::Length(Cinema::Core::Subtract(visibilityAfter.position, visibilityBefore.position));
    if (visibilityHandoffDelta > 0.15F) { std::cerr << "C12A handoff delta=" << visibilityHandoffDelta << " before=(" << visibilityBefore.position.x << "," << visibilityBefore.position.y << "," << visibilityBefore.position.z << ") after=(" << visibilityAfter.position.x << "," << visibilityAfter.position.y << "," << visibilityAfter.position.z << ")\n"; return Fail("C12A visibility->Orbit handoff changed visible pose"); }
    if (std::abs(visibilityHandoff.RefocusVisibilityYawCorrection()) > 0.001F || std::abs(visibilityHandoff.RefocusVisibilityPitchCorrection()) > 0.001F) return Fail("C12A visibility correction leaked into Orbit mode");

    // C12A-BF1 bounds smooth recovery, freezes spatial Auto Motion while the
    // supervisor owns SEARCH/RECOVER, and provides a one-shot emergency rebase
    // close to the anchor instead of allowing a runaway 4096-unit source state.
    if (!Camera::RefocusVisibilityPolicy::RecoveryRadiusAllowed(180.0F)) return Fail("C12A-BF1 normal recovery radius rejected");
    if (Camera::RefocusVisibilityPolicy::RecoveryRadiusAllowed(4096.0F)) return Fail("C12A-BF1 runaway recovery radius accepted");
    if (Camera::RefocusVisibilityPolicy::kSearchAttemptsBeforeEmergency < 4U) return Fail("C12A-BF1 emergency fallback triggers too eagerly");
    for (const float radius : Camera::RefocusVisibilityPolicy::kEmergencyRadiusUnits) {
        if (!(radius >= 96.0F && radius <= 260.0F)) return Fail("C12A-BF1 emergency radius escaped near-anchor envelope");
    }

    Camera::OrbitMode visibilityHoldOrbit;
    if (!visibilityHoldOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12A-BF1 hold seed rejected");
    Camera::AutoMotionConfig visibilityHoldConfig{};
    visibilityHoldConfig.orbitX.direction = Camera::AutoMotionDirection::Positive;
    visibilityHoldConfig.orbitX.limiter = Camera::AutoMotionLimiter::Off;
    visibilityHoldConfig.zoom.direction = Camera::AutoMotionDirection::Positive;
    visibilityHoldConfig.zoom.limiter = Camera::AutoMotionLimiter::Off;
    visibilityHoldConfig.move.direction = Camera::AutoMotionDirection::Positive;
    visibilityHoldConfig.move.limiter = Camera::AutoMotionLimiter::Off;
    visibilityHoldConfig.fov.direction = Camera::AutoMotionDirection::Positive;
    visibilityHoldConfig.fov.limiter = Camera::AutoMotionLimiter::Off;
    visibilityHoldOrbit.SetRefocusVisibilityAutoMotionHold(true);
    const auto heldBefore = visibilityHoldOrbit.CurrentPose();
    const float heldDistanceBefore = visibilityHoldOrbit.Distance();
    const float heldMoveBefore = visibilityHoldOrbit.AutoMoveOffset();
    const auto heldAfter = visibilityHoldOrbit.Tick(0.10F, autoMotionFocus, refocusNoInput, refocusTuning, visibilityHoldConfig);
    if (Cinema::Core::Length(Cinema::Core::Subtract(heldAfter.position, heldBefore.position)) > 0.05F) return Fail("C12A-BF1 supervisor hold allowed spatial Auto Motion drift");
    if (!Near(visibilityHoldOrbit.Distance(), heldDistanceBefore, 0.01F)) return Fail("C12A-BF1 supervisor hold allowed Zoom drift");
    if (!Near(visibilityHoldOrbit.AutoMoveOffset(), heldMoveBefore, 0.01F)) return Fail("C12A-BF1 supervisor hold allowed Move drift");
    if (!(heldAfter.fovDegrees > heldBefore.fovDegrees)) return Fail("C12A-BF1 supervisor hold incorrectly froze lens-only FoV");
    visibilityHoldOrbit.SetRefocusVisibilityAutoMotionHold(false);
    const auto resumedAfter = visibilityHoldOrbit.Tick(0.10F, autoMotionFocus, refocusNoInput, refocusTuning, visibilityHoldConfig);
    if (Cinema::Core::Length(Cinema::Core::Subtract(resumedAfter.position, heldAfter.position)) < 0.10F) return Fail("C12A-BF1 spatial Auto Motion failed to resume after hold");

    Camera::OrbitMode emergencyOrbit;
    if (!emergencyOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12A-BF1 emergency seed rejected");
    // BF3 regression: create a non-zero Pan pivot before emergency commit. The
    // hard-rescue candidate is validated against the semantic actor/node focus,
    // so retiring Pan must not move the committed camera away from that already
    // validated world-space position.
    Camera::CameraInputFrame emergencyPan{};
    emergencyPan.panKeyX = 1.0F;
    Camera::AutoMotionConfig emergencyNoAuto{};
    (void)emergencyOrbit.Tick(0.10F, autoMotionFocus, emergencyPan, refocusTuning, emergencyNoAuto);
    emergencyOrbit.SetRefocusVisibilityAutoMotionHold(true);
    const Cinema::Core::Vec3 emergencySafePosition{ 0.0F, -140.0F, 70.0F };
    const auto emergencyPose = emergencyOrbit.CommitRefocusEmergencyPose(emergencySafePosition, 70.0F);
    if (!Camera::ValidatePose(emergencyPose)) return Fail("C12A-BF1 emergency pose invalid");
    if (Cinema::Core::Length(Cinema::Core::Subtract(emergencyPose.position, emergencySafePosition)) > 0.05F)
        return Fail("C12A-BF3 semantic recovery commit moved away from the final-validated pose after Pan rebase");
    if (!Near(emergencyOrbit.Distance(), 140.0F, 0.25F)) return Fail("C12A-BF1 emergency pose did not rebase Orbit distance");
    if (!Near(emergencyOrbit.AutoMoveOffset(), 0.0F, 0.001F)) return Fail("C12A-BF1 emergency pose leaked Move offset");
    if (!emergencyOrbit.RefocusVisibilityAutoMotionHeld()) return Fail("C12A-BF1 emergency pose released supervisor hold too early");

    // C12A-BF2 policy hardens the recovery supervisor against transient lock
    // loss, repeated teleport, and user input contention. One or two 0.10 s bad
    // samples must not break CLEAR_LOCK, teleport cannot re-fire inside cooldown,
    // and manual steering freezes only the visibility correction until idle.
    if (!(Camera::RefocusVisibilityPolicy::kClearLockLostDelaySeconds >= 0.60F)) return Fail("C12A-BF2 CLEAR_LOCK hysteresis too short");
    if (!(Camera::RefocusVisibilityPolicy::kClearLockHardLostDelaySeconds >= 0.30F)) return Fail("C12A-BF2 hard lock-loss hysteresis too short");
    if (!(Camera::RefocusVisibilityPolicy::kFallbackTeleportCooldownSeconds >= 6.0F)) return Fail("C12A-BF2 teleport cooldown too short");
    if (!(Camera::RefocusVisibilityPolicy::kExhaustedRetrySeconds >= 1.5F)) return Fail("C12A-BF2 exhausted retry still hammers search");
    if (Camera::RefocusVisibilityPolicy::TeleportFallbackAllowed(4.0F, false)) return Fail("C12A-BF2 teleport ignored cooldown");
    if (Camera::RefocusVisibilityPolicy::TeleportFallbackAllowed(0.0F, true)) return Fail("C12A-BF2 teleport fought user override");
    if (!Camera::RefocusVisibilityPolicy::TeleportFallbackAllowed(0.0F, false)) return Fail("C12A-BF2 teleport never rearms");
    if (Camera::RefocusVisibilityPolicy::UserOverrideIdleReady(0.30F)) return Fail("C12A-BF2 user override releases too early");
    if (!Camera::RefocusVisibilityPolicy::UserOverrideIdleReady(0.70F)) return Fail("C12A-BF2 user override never releases after idle");
    if (!(Camera::RefocusVisibilityPolicy::LostVisibilityWeight(VClass::Partial) < Camera::RefocusVisibilityPolicy::LostVisibilityWeight(VClass::Occluded))) return Fail("C12A-BF2 partial visibility does not decay lock more gently");

    Camera::OrbitMode overrideOrbit;
    if (!overrideOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C12A-BF2 override seed rejected");
    overrideOrbit.SetRefocusVisibilityTargetWorld(0.50F, 0.12F);
    for (int i = 0; i < 6; ++i) (void)overrideOrbit.Tick(0.05F, autoMotionFocus, refocusNoInput, refocusTuning, visibilityConfig);
    const float overrideYawBefore = overrideOrbit.RefocusVisibilityYawCorrection();
    const float overridePitchBefore = overrideOrbit.RefocusVisibilityPitchCorrection();
    if (std::abs(overrideYawBefore) < 0.10F) return Fail("C12A-BF2 override setup has no recovery correction");
    overrideOrbit.SetRefocusVisibilityUserOverride(true);
    Camera::CameraInputFrame overrideInput{};
    overrideInput.orbitKeyX = 1.0F;
    (void)overrideOrbit.Tick(0.20F, autoMotionFocus, overrideInput, refocusTuning, visibilityConfig);
    if (!Near(overrideOrbit.RefocusVisibilityYawCorrection(), overrideYawBefore, 0.002F)) return Fail("C12A-BF2 user override let visibility correction counter-steer");
    if (!Near(overrideOrbit.RefocusVisibilityPitchCorrection(), overridePitchBefore, 0.002F)) return Fail("C12A-BF2 user override changed pitch correction");
    overrideOrbit.SetRefocusVisibilityUserOverride(false);
    (void)overrideOrbit.Tick(0.20F, autoMotionFocus, refocusNoInput, refocusTuning, visibilityConfig);
    if (Near(overrideOrbit.RefocusVisibilityYawCorrection(), overrideYawBefore, 0.0005F)) return Fail("C12A-BF2 visibility correction failed to resume after user override");

    // C12A-BF3 salvages OCamera P36D/P36E2 planning contracts instead of
    // inventing another relative emergency search. Emergency acceptance is
    // visibility-first, 3/5 is usable after center LOS, the angle table reaches
    // the opposite hemisphere, and absolute upward pitch bands remain available
    // even when the source camera pitch is corrupt/below the floor.
    if (!Camera::RefocusEnvironmentPlanner::EmergencyVisibilityAccepted(true, 3, 5)) return Fail("C12A-BF3 3/5 emergency visibility rejected");
    if (Camera::RefocusEnvironmentPlanner::EmergencyVisibilityAccepted(false, 5, 5)) return Fail("C12A-BF3 emergency accepted blocked center LOS");
    if (Camera::RefocusEnvironmentPlanner::EmergencyVisibilityAccepted(true, 2, 5)) return Fail("C12A-BF3 emergency accepted only 2/5 visibility");
    if (!Camera::RefocusEnvironmentPlanner::LastGoodFocusDriftAllowed(120.0F) || Camera::RefocusEnvironmentPlanner::LastGoodFocusDriftAllowed(500.0F)) return Fail("C12A-BF3 last-good focus drift contract invalid");
    bool hasWideHemisphere = false;
    for (const float yaw : Camera::RefocusEnvironmentPlanner::kEnvironmentYawOffsetsRadians) {
        if (std::abs(yaw) >= 1.55F) hasWideHemisphere = true;
    }
    if (!hasWideHemisphere) return Fail("C12A-BF3 environment planner cannot reach alternate hemisphere");
    bool hasAbsoluteUpward = false;
    for (const float pitch : Camera::RefocusEnvironmentPlanner::kEnvironmentPitchBandsRadians) {
        if (pitch > 0.60F) hasAbsoluteUpward = true;
    }
    if (!hasAbsoluteUpward) return Fail("C12A-BF3 planner lacks above-anchor hard rescue band");
    const float nearScore = Camera::RefocusEnvironmentPlanner::CandidateScore(0.20F, 0.10F, 220.0F, 220.0F, 5, 0.0F, 1, false);
    const float jumpScore = Camera::RefocusEnvironmentPlanner::CandidateScore(1.60F, 0.10F, 220.0F, 220.0F, 5, 0.0F, 1, false);
    if (!(nearScore < jumpScore)) return Fail("C12A-BF3 anti-jump scoring no longer prefers stable hemisphere");
    const float fitScore = Camera::RefocusEnvironmentPlanner::CandidateScore(0.20F, 0.10F, 180.0F, 220.0F, 5, 40.0F, 1, false);
    if (!(nearScore < fitScore)) return Fail("C12A-BF3 radial environment fit carries no scoring cost");
    const float rememberedScore = Camera::RefocusEnvironmentPlanner::CandidateScore(0.20F, 0.10F, 220.0F, 220.0F, 5, 0.0F, 1, true);
    if (!(rememberedScore < nearScore)) return Fail("C12A-BF3 last-known-good pose is not preferred when still valid");
    if (Camera::RefocusEnvironmentPlanner::kEmergencyPlannerCandidateBudget > 360U)
        return Fail("C12A-BF3 emergency planner candidate budget is not bounded for the main thread");
    if (Camera::RefocusEnvironmentPlanner::kHardRecoveryRadiiUnits.back() > 180.0F)
        return Fail("C12A-BF3 hard-rescue shells do not bias near-anchor recovery");

    // C12A-BF4/BF5/BF6: target visibility, camera-sphere/local occupancy,
    // participant framing and recovery ownership remain separate contracts.
    using CClass = Camera::RefocusClearancePolicy::ClearanceClass;
    if (Camera::RefocusClearancePolicy::Classify(5, 5) != CClass::Clear) return Fail("C12A-BF6 5/5 camera sphere not clear");
    if (Camera::RefocusClearancePolicy::Classify(4, 5) != CClass::Tight) return Fail("C12A-BF6 4/5 camera sphere not tight");
    if (Camera::RefocusClearancePolicy::Classify(2, 5) != CClass::Occupied) return Fail("C12A-BF6 2/5 camera sphere not occupied");
    if (!Camera::RefocusClearancePolicy::SmoothCandidateAccepted(4, 5) || Camera::RefocusClearancePolicy::SmoothCandidateAccepted(3, 5))
        return Fail("C12A-BF6 smooth clearance gate is not 4/5");
    if (!Camera::RefocusClearancePolicy::EmergencyCandidateAccepted(3, 5) || Camera::RefocusClearancePolicy::EmergencyCandidateAccepted(2, 5))
        return Fail("C12A-BF6 emergency clearance gate is not 3/5");
    if (!(Camera::RefocusClearancePolicy::LostClearanceWeight(CClass::Tight) <
          Camera::RefocusClearancePolicy::LostClearanceWeight(CClass::Occupied)))
        return Fail("C12A-BF6 tight clearance does not decay lock more gently than occupied");

    // BF6 regression for the BF5 runtime false positive: a 128-unit whole-actor
    // bound may admit a 141-unit camera into broad phase, but broad phase is not
    // allowed to declare intrusion. Narrow body regions remain clear at that
    // distance unless the camera actually approaches local body geometry.
    if (!Camera::RefocusClearancePolicy::ParticipantBroadPhaseCandidate(141.86F, 128.0F))
        return Fail("C12A-BF6 participant broad phase no longer catches the BF5 close-up sample");
    if (Camera::RefocusClearancePolicy::ParticipantRegionIntruded(
            141.86F, Camera::RefocusClearancePolicy::kLowerTorsoRegionRadius))
        return Fail("C12A-BF6 broad actor bound still acts as final participant intrusion authority");
    const float torsoRequired = Camera::RefocusClearancePolicy::ParticipantRegionRequiredDistance(
        Camera::RefocusClearancePolicy::kUpperTorsoRegionRadius);
    if (!Camera::RefocusClearancePolicy::ParticipantRegionIntruded(torsoRequired - 0.5F,
            Camera::RefocusClearancePolicy::kUpperTorsoRegionRadius))
        return Fail("C12A-BF6 narrow torso guard misses true camera/body overlap");
    if (Camera::RefocusClearancePolicy::ParticipantRegionIntruded(torsoRequired + 0.5F,
            Camera::RefocusClearancePolicy::kUpperTorsoRegionRadius))
        return Fail("C12A-BF6 narrow torso guard rejects a camera outside the local body volume");

    // OCamera P32A2.5 0.55 remains radial framing-floor policy only.
    const float framingFloor228 = Camera::RefocusClearancePolicy::RecoveryFramingFloor(228.3F);
    if (!Near(framingFloor228, 125.565F, 0.01F))
        return Fail("C12A-BF6 OCamera 0.55 framing floor is not radial");
    if (!Near(Camera::RefocusClearancePolicy::RecoveryFramingFloor(100.0F), 90.0F, 0.001F))
        return Fail("C12A-BF6 OCamera minimum framing floor is not 90 units");

    // BF6 transaction policy ports OCamera's one-recovery-shot ownership: one
    // target gets time to converge; it is either committed/folded or rolled back
    // before a new search may own the supervisor.
    const float transactionTimeout = Camera::RefocusRecoveryTransactionPolicy::TransactionTimeout(0.55F);
    if (!(transactionTimeout >= 0.90F && transactionTimeout <= 0.92F))
        return Fail("C12A-BF6 recovery transaction timeout is not derived from visibility smoothing");
    if (Camera::RefocusRecoveryTransactionPolicy::ClearConfirmed(0.10F) ||
        !Camera::RefocusRecoveryTransactionPolicy::ClearConfirmed(0.21F))
        return Fail("C12A-BF6 transaction clear-confirm hysteresis invalid");
    if (Camera::RefocusRecoveryTransactionPolicy::PostCommitGraceComplete(0.40F) ||
        !Camera::RefocusRecoveryTransactionPolicy::PostCommitGraceComplete(0.61F))
        return Fail("C12A-BF6 post-commit grace contract invalid");

    Camera::OrbitMode transactionOrbit;
    if (!transactionOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus))
        return Fail("C12A-BF6 transaction seed rejected");
    transactionOrbit.SetRefocusVisibilityTargetWorld(0.55F, 0.20F);
    for (int i = 0; i < 8; ++i)
        (void)transactionOrbit.Tick(0.05F, autoMotionFocus, refocusNoInput, refocusTuning, visibilityConfig);
    if (std::abs(transactionOrbit.RefocusVisibilityYawCorrection()) < 0.10F)
        return Fail("C12A-BF6 transaction setup has no visibility correction");
    const auto transactionPoseBefore = transactionOrbit.CurrentPose();
    const auto transactionPoseAfter = transactionOrbit.CommitRefocusVisibilityCorrection();
    if (std::abs(transactionOrbit.RefocusVisibilityYawCorrection()) > 0.001F ||
        std::abs(transactionOrbit.RefocusVisibilityPitchCorrection()) > 0.001F)
        return Fail("C12A-BF6 committed transaction left a hidden visibility correction");
    if (Cinema::Core::Length(Cinema::Core::Subtract(transactionPoseAfter.position, transactionPoseBefore.position)) > 0.10F)
        return Fail("C12A-BF6 transaction commit did not preserve the rendered camera position");

    // BF5 radial normalization remains a regression lock.
    if (!Camera::AutoMotionRadialPolicy::ShouldNormalize(4096.0F, 4096.0F, -3815.31F))
        return Fail("C12A-BF5 pathological 4096/-3815 radial decomposition is not detected");
    const auto radialRebase = Camera::AutoMotionRadialPolicy::Normalize(4096.0F, 4096.0F, -3815.31F);
    if (!radialRebase.changed || !Near(radialRebase.base, 280.69F, 0.02F) ||
        !Near(radialRebase.target, 280.69F, 0.02F) || !Near(radialRebase.move, 0.0F, 0.001F))
        return Fail("C12A-BF5 radial normalization does not preserve the composed 280.69-unit pose");
    if (Camera::AutoMotionRadialPolicy::ShouldNormalize(280.0F, 300.0F, -80.0F))
        return Fail("C12A-BF5 radial normalization touches healthy additive ownership");

    // C5-BF1 Pitch Correction remains opt-in and append-only. C9 intentionally
    // extends CameraTuning with Auto Zoom speed while preserving all prior
    // command numeric values. These are hard regression guards against
    // the mixed-object control corruption seen in the C5 runtime log.
    static_assert(sizeof(Camera::CameraTuning) == 92, "HF14A16 CameraTuning layout mismatch");
    static_assert(Settings::IsNumericCameraSetting(Settings::CameraSettingId::PovLookSensitivity), "HF14A16 POV sensitivity must be slider numeric");
    static_assert(Settings::IsNumericCameraSetting(Settings::CameraSettingId::OrbitSensitivity), "HF14A16 Orbit sensitivity must be slider numeric");
    static_assert(!Settings::IsNumericCameraSetting(Settings::CameraSettingId::DroneInvertX), "HF14A16 Invert X remains a toggle");
    static_assert(Settings::NumericRange(Settings::CameraSettingId::PovLookSensitivity).minimum == 0.0001F, "HF14A16 POV slider minimum mismatch");
    static_assert(Settings::NumericRange(Settings::CameraSettingId::PovLookSensitivity).maximum == 0.0050F, "HF14A16 POV slider maximum mismatch");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ToggleSlowMotion) == 37, "existing CommandKind values shifted");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::RequestEditor) == 46, "existing CommandKind tail shifted");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::TogglePitchCorrection) == 47, "Pitch Correction command must remain stable");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::SetAutoZoomSpeedMilli) == 48, "C9 Auto Zoom speed command must remain stable");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::SetAutoFovSpeedMilli) == 49, "C10 Auto FoV speed command must remain stable");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::SetAutoMoveSpeedMilli) == 50, "C11 Auto Move speed command must remain stable");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ToggleAutoRefocus) == 51, "C12 Auto Re-Focus command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorHeadLookOff) == 57, "BF27A-1 Head Look OFF command must remain stable");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorHeadLookCamera) == 58, "BF27A-1 Head Look CAMERA command must remain stable");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorHeadLookPlayer) == 59, "BF27A-1 Head Look PLAYER command must remain stable");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorHeadLookNearby) == 60, "BF27A-2 Head Look NEARBY command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorHeadMotionFull) == 61, "BF27A-3 FULL motion command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorHeadMotionHeadOnly) == 62, "BF27A-3 HEAD ONLY motion command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorHeadMotionEyeOnly) == 63, "BF27A-3 EYE ONLY motion command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorFaceEditorToggle) == 64, "BF27B3 Face Editor toggle must append to confirmed BF27A3 ABI");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorFaceTabExpression) == 65, "BF27B3 Expression tab command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorFaceTabPhoneme) == 66, "BF27B3 Phoneme tab command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorFacePagePrevious) == 67, "BF27B3 previous page command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorFacePageNext) == 68, "BF27B3 next page command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorFaceSelectSlot) == 69, "BF27B3 slot selector command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorFaceSetValuePercent) == 70, "BF27B3 value command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorFaceResetAll) == 71, "BF27B3 reset command must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::PreviewSlowMotionPercent) == 72, "BF27B3-HF1 slow drag preview must append without shifting Face Editor ABI");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPlayerToggle) == 73, "BF27C1 Animation Player toggle must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPagePrevious) == 74, "BF27C1 Animation Player previous page must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPageNext) == 75, "BF27C1 Animation Player next page must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationSelectSlot) == 76, "BF27C1 Animation Player slot selector must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPlay) == 77, "BF27C1 Animation Player PLAY must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPause) == 78, "BF27C1 Animation Player PAUSE must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationResume) == 79, "BF27C1 Animation Player RESUME must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationStop) == 80, "BF27C1 Animation Player STOP must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationBack) == 81, "BF27C1-HF4 Animation Browser BACK must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationSetFilter) == 82, "HF7B Animation Browser filter must append without shifting prior ABI");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPairA1Player) == 83, "HF7B pair A1 Player must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPairA1Nearby) == 84, "HF7B pair A1 Nearby must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPairA1Pick) == 85, "HF7B pair A1 Pick must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPairA2Player) == 86, "HF7B pair A2 Player must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPairA2Nearby) == 87, "HF7B pair A2 Nearby must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPairA2Pick) == 88, "HF7B pair A2 Pick must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorAnimationPairSwap) == 89, "HF7B pair Swap must append");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorFaceTabCustomMorph) == 90, "HF11 custom Face tab must remain stable");
    static_assert(static_cast<std::uint8_t>(Core::CommandKind::ActorHeadTargetNode) == 91, "HF13 Head Look target-node command must append without shifting prior ABI");
    static_assert(Control::DecideAnimationAuthority(true, false) == Control::AnimationAuthorityDecision::Allow, "BF27C1 standalone actor must allow Animation Player authority");
    static_assert(Control::DecideAnimationAuthority(true, true) == Control::AnimationAuthorityDecision::BlockExternalProviderParticipant, "BF27C1 provider/OStim participant must remain read-only");
    static_assert(Control::DecideAnimationAuthority(false, false) == Control::AnimationAuthorityDecision::BlockNoActor, "BF27C1 missing actor must fail closed");
    static_assert(Control::DecidePairAnimationAuthority(true, true, true, false, false, true, true) == Control::PairAnimationAuthorityDecision::Allow, "HF7B-HF2 valid pair must allow authority");
    static_assert(Control::DecidePairAnimationAuthority(true, true, false, false, false, true, true) == Control::PairAnimationAuthorityDecision::BlockSameActor, "HF7B-HF2 pair must reject same actor");
    static_assert(Control::DecidePairAnimationAuthority(true, true, true, false, true, true, true) == Control::PairAnimationAuthorityDecision::BlockExternalProviderParticipant, "HF7B-HF2 pair must reject provider participant");
    static_assert(Control::DecidePairAnimationAuthority(true, true, true, false, false, true, true) == Control::PairAnimationAuthorityDecision::Allow, "HF7B-HF2 cross-cell is a staging concern, not an authority denial");
    static_assert(Control::DecidePairAnimationAuthority(true, true, true, false, false, true, false) == Control::PairAnimationAuthorityDecision::BlockGraphUnavailable, "HF7B-HF2 pair must reject missing graph");
    constexpr auto fullHeadLook = Control::ResolveHeadLookMotionPolicy(Control::ActorHeadLookMotion::Full);
    static_assert(fullHeadLook.usesActionHeadtrack && fullHeadLook.spineContribution && fullHeadLook.headTrackingGraph && fullHeadLook.usesFaceGenEyes && fullHeadLook.eyeMorphRequired, "R28 FULL must use proven Skyrim Action headtrack + Spine2 + Head + Eyes");
    constexpr auto headOnlyLook = Control::ResolveHeadLookMotionPolicy(Control::ActorHeadLookMotion::HeadOnly);
    static_assert(headOnlyLook.usesActionHeadtrack && !headOnlyLook.spineContribution && headOnlyLook.headTrackingGraph && headOnlyLook.usesFaceGenEyes && headOnlyLook.eyeMorphRequired, "R28 HEAD ONLY must retain Action headtrack + Head + Eyes with Spine2 released");
    constexpr auto eyeOnlyLook = Control::ResolveHeadLookMotionPolicy(Control::ActorHeadLookMotion::EyeOnly);
    static_assert(!eyeOnlyLook.usesActionHeadtrack && !eyeOnlyLook.spineContribution && !eyeOnlyLook.headTrackingGraph && eyeOnlyLook.usesFaceGenEyes && eyeOnlyLook.eyeMorphRequired, "R28 EYE ONLY must remain FaceGen Eyes only");
    static_assert(static_cast<std::uint8_t>(Camera::AutoMotionAxis::Zoom) == 5, "C9 Zoom axis value shifted");
    static_assert(static_cast<std::uint8_t>(Camera::AutoMotionAxis::Fov) == 6, "C10 FoV axis must remain stable");
    static_assert(static_cast<std::uint8_t>(Camera::AutoMotionAxis::Move) == 7, "C11 Move axis must append");
    static_assert(static_cast<std::uint8_t>(Camera::AutoMotionAxis::RotationX) == 8, "BF25Q RotationX axis must append");
    static_assert(static_cast<std::uint8_t>(Camera::AutoMotionAxis::RotationY) == 9, "BF25Q RotationY axis must append");

    Camera::AutoMotionConfig poleOrbit{};
    poleOrbit.orbitY.direction = Camera::AutoMotionDirection::Positive;
    poleOrbit.orbitY.limiter = Camera::AutoMotionLimiter::Off;
    poleOrbit.orbitY.boundary = Camera::AutoMotionBoundary::Collision;

    auto measurePoleContinuity = [&](bool correction) {
        Camera::SetPitchCorrectionEnabled(correction);
        Camera::OrbitMode pole;
        if (!pole.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return -1.0F;
        Camera::CameraTuning poleTuning = autoTuning;
        poleTuning.autoOrbitRadiansPerSecond = 1.0F;
        auto previous = pole.CurrentPose();
        float minimumDot = 1.0F;
        for (int i = 0; i < 20; ++i) {
            const auto next = pole.Tick(0.1F, autoMotionFocus, none, poleTuning, poleOrbit);
            minimumDot = std::min(minimumDot, QuaternionDotAbs(previous.rotation, next.rotation));
            previous = next;
        }
        return minimumDot;
    };
    const float rawPoleDot = measurePoleContinuity(false);
    const float correctedPoleDot = measurePoleContinuity(true);
    if (!(rawPoleDot >= 0.0F && rawPoleDot < 0.5F)) return Fail("Pitch Correction OFF changed the C4 raw pole branch");
    if (correctedPoleDot < 0.98F) return Fail("Pitch Correction ON still blinked across Auto Orbit Y pole");

    // Control isolation: the feature toggle must not own or consume manual Orbit
    // input. This guards the exact C5 regression where inputFrame advanced while
    // the committed camera pose stayed frozen.
    Camera::SetPitchCorrectionEnabled(true);
    Camera::OrbitMode isolatedControlOrbit;
    if (!isolatedControlOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("Pitch Correction isolation Orbit enter failed");
    const auto isolatedBefore = isolatedControlOrbit.CurrentPose();
    Camera::CameraInputFrame isolatedInput{};
    isolatedInput.orbitX = 20.0F;
    const auto isolatedAfter = isolatedControlOrbit.Tick(0.1F, autoMotionFocus, isolatedInput, autoTuning, Camera::AutoMotionConfig{});
    if (Near(isolatedBefore.position.x, isolatedAfter.position.x, 0.01F) && Near(isolatedBefore.position.y, isolatedAfter.position.y, 0.01F))
        return Fail("Pitch Correction consumed manual Orbit control");
    Camera::SetPitchCorrectionEnabled(false);

    // R010Y-C1: a camera ray must preserve the live Havok/system-group bits
    // and replace only Skyrim's low collision-layer bits. Camera collision must
    // accept world geometry while rejecting actor/controller and trigger layers.
    constexpr std::uint32_t liveCollisionFilter = 0xA5BC001EU;  // CharController in low 7 bits.
    constexpr std::uint32_t cameraCollisionFilter = Skyrim::CameraCollisionPolicy::ComposeCameraFilter(liveCollisionFilter);
    if ((cameraCollisionFilter & ~Skyrim::CameraCollisionPolicy::kCollisionLayerMask) !=
        (liveCollisionFilter & ~Skyrim::CameraCollisionPolicy::kCollisionLayerMask)) return Fail("Camera collision filter lost Havok group bits");
    if ((cameraCollisionFilter & Skyrim::CameraCollisionPolicy::kCollisionLayerMask) !=
        Skyrim::CameraCollisionPolicy::kCameraLayer) return Fail("Camera collision filter did not select camera layer");
    if (!Skyrim::CameraCollisionPolicy::IsBlockingLayer(1U) ||
        !Skyrim::CameraCollisionPolicy::IsBlockingLayer(13U) ||
        !Skyrim::CameraCollisionPolicy::IsBlockingLayer(27U)) return Fail("Camera collision world layer allowlist regression");
    if (Skyrim::CameraCollisionPolicy::IsBlockingLayer(8U) ||
        Skyrim::CameraCollisionPolicy::IsBlockingLayer(12U) ||
        Skyrim::CameraCollisionPolicy::IsBlockingLayer(30U)) return Fail("Camera collision actor/trigger layer rejection regression");

    // C4 contact hysteresis: one raw HIT arms immediately, but three noisy
    // CLEAR frames are not enough to re-arm BOUNCE/STOP. The fourth clear frame
    // releases the latch, after which a new HIT becomes a fresh edge.
    Skyrim::CameraCollisionPolicy::ContactLatch contactLatch{};
    if (contactLatch.Update(true, 4U) != Skyrim::CameraCollisionPolicy::ContactTransition::Hit || !contactLatch.active) return Fail("C4 collision latch did not arm on first HIT");
    if (contactLatch.Update(false, 4U) != Skyrim::CameraCollisionPolicy::ContactTransition::None || !contactLatch.active) return Fail("C4 collision latch cleared after one noisy frame");
    if (contactLatch.Update(false, 4U) != Skyrim::CameraCollisionPolicy::ContactTransition::None || !contactLatch.active) return Fail("C4 collision latch cleared after two noisy frames");
    if (contactLatch.Update(true, 4U) != Skyrim::CameraCollisionPolicy::ContactTransition::None || !contactLatch.active) return Fail("C4 persistent/recontact HIT created a second edge");
    if (contactLatch.Update(false, 4U) != Skyrim::CameraCollisionPolicy::ContactTransition::None ||
        contactLatch.Update(false, 4U) != Skyrim::CameraCollisionPolicy::ContactTransition::None ||
        contactLatch.Update(false, 4U) != Skyrim::CameraCollisionPolicy::ContactTransition::None ||
        contactLatch.Update(false, 4U) != Skyrim::CameraCollisionPolicy::ContactTransition::Clear || contactLatch.active) return Fail("C4 collision latch did not require four confirmed clear frames");
    if (contactLatch.Update(true, 4U) != Skyrim::CameraCollisionPolicy::ContactTransition::Hit || !contactLatch.active) return Fail("C4 collision latch did not re-arm after confirmed CLEAR");

    // C4 radial distance response: obstruction contracts immediately, logical
    // requested distance remains independent, and release expands smoothly rather
    // than teleporting. Once fully clear, normal requested distance is not double-
    // smoothed by the collision layer.
    Skyrim::CameraCollisionPolicy::RadialDistanceState radialDistance{};
    const float radialClearStart = radialDistance.Resolve(300.0F, false, 300.0F, 0.016F);
    if (!Near(radialClearStart, 300.0F, 0.001F) || radialDistance.restricted) return Fail("C4 radial clear path added unwanted smoothing");
    const float radialClamped = radialDistance.Resolve(300.0F, true, 120.0F, 0.016F);
    if (!Near(radialClamped, 120.0F, 0.001F) || !radialDistance.restricted) return Fail("C4 radial obstruction was not clamped immediately");
    const float radialRelease1 = radialDistance.Resolve(300.0F, false, 300.0F, 0.016F);
    if (!(radialRelease1 > 120.0F && radialRelease1 < 300.0F)) return Fail("C4 radial release did not restore smoothly");
    for (int i = 0; i < 240 && radialDistance.restricted; ++i) {
        (void)radialDistance.Resolve(300.0F, false, 300.0F, 0.016F);
    }
    if (radialDistance.restricted || !Near(radialDistance.distance, 300.0F, 0.26F)) return Fail("C4 radial release never converged to requested distance");
    const float radialNormalZoom = radialDistance.Resolve(260.0F, false, 260.0F, 0.016F);
    if (!Near(radialNormalZoom, 260.0F, 0.001F)) return Fail("C4 collision response double-smoothed normal zoom after release");

    // R010Y collision limiter semantics: physical contact is edge-triggered so a
    // camera held against one wall cannot reverse every frame. Roll is numeric-only
    // because it changes orientation, not camera position.
    Camera::OrbitMode collisionPanOrbit;
    if (!collisionPanOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("collision Pan seed rejected");
    Camera::AutoMotionConfig collisionPan{};
    collisionPan.panX.direction = Camera::AutoMotionDirection::Positive;
    collisionPan.panX.limiter = Camera::AutoMotionLimiter::Bounce;
    collisionPan.panX.boundary = Camera::AutoMotionBoundary::Collision;
    (void)collisionPanOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, collisionPan);
    collisionPanOrbit.NotifyCollision(true);
    (void)collisionPanOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, collisionPan);
    if (collisionPanOrbit.AutoMotionSnapshot().panX != Camera::AutoMotionDirection::Negative) return Fail("Collision BOUNCE did not reverse Pan X on contact edge");
    collisionPanOrbit.NotifyCollision(true);
    (void)collisionPanOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, collisionPan);
    if (collisionPanOrbit.AutoMotionSnapshot().panX != Camera::AutoMotionDirection::Negative) return Fail("Persistent collision re-triggered Pan BOUNCE and caused flip-flop");
    collisionPanOrbit.NotifyCollision(false);
    (void)collisionPanOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, collisionPan);
    collisionPanOrbit.NotifyCollision(true);
    (void)collisionPanOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, collisionPan);
    if (collisionPanOrbit.AutoMotionSnapshot().panX != Camera::AutoMotionDirection::Positive) return Fail("New collision edge did not re-arm Pan BOUNCE");

    Camera::OrbitMode collisionRollOrbit;
    if (!collisionRollOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("collision Roll seed rejected");
    Camera::AutoMotionConfig malformedRollBoundary{};
    malformedRollBoundary.roll.direction = Camera::AutoMotionDirection::Positive;
    malformedRollBoundary.roll.limiter = Camera::AutoMotionLimiter::Bounce;
    malformedRollBoundary.roll.boundary = Camera::AutoMotionBoundary::Collision;
    collisionRollOrbit.NotifyCollision(true);
    (void)collisionRollOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, malformedRollBoundary);
    const auto collisionRollSnapshot = collisionRollOrbit.AutoMotionSnapshot();
    if (collisionRollSnapshot.roll != Camera::AutoMotionDirection::Positive || collisionRollSnapshot.rollStopped) return Fail("Roll incorrectly responded to camera collision boundary");

    // C4: MOTION crossing rollback and RADIAL contact are intentionally
    // separate. Translation-path collision may roll back one frame, while a
    // radial wall only changes rendered distance in the Skyrim backend and must
    // not rewind Orbit/Pan logical state every contact frame.
    Camera::OrbitMode reconcileBounceOrbit;
    if (!reconcileBounceOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C4 reconcile BOUNCE seed rejected");
    const auto reconcileBounceBefore = reconcileBounceOrbit.CurrentPose();
    Camera::AutoMotionConfig reconcileBounce{};
    reconcileBounce.panX.direction = Camera::AutoMotionDirection::Positive;
    reconcileBounce.panX.limiter = Camera::AutoMotionLimiter::Bounce;
    reconcileBounce.panX.boundary = Camera::AutoMotionBoundary::Collision;
    const auto reconcileBounceMoved = reconcileBounceOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, reconcileBounce);
    if (Cinema::Core::Length(Cinema::Core::Subtract(reconcileBounceMoved.position, reconcileBounceBefore.position)) < 0.01F) return Fail("C4 reconcile setup did not move Auto Pan");
    const auto reconcileBounceSafe = reconcileBounceOrbit.ReconcileMotionCollision(70.0F);
    if (Cinema::Core::Length(Cinema::Core::Subtract(reconcileBounceSafe.position, reconcileBounceBefore.position)) > 0.01F) return Fail("C4 motion collision did not roll Auto Pan back to pre-motion checkpoint");
    reconcileBounceOrbit.NotifyCollision(true);
    (void)reconcileBounceOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, reconcileBounce);
    if (reconcileBounceOrbit.AutoMotionSnapshot().panX != Camera::AutoMotionDirection::Negative) return Fail("C4 collision BOUNCE did not reverse Pan X after debounced contact edge");

    // Persistent contact cannot flip BOUNCE again. This models the backend latch
    // staying HIT while radial distance remains clamped against one wall.
    reconcileBounceOrbit.NotifyCollision(true);
    (void)reconcileBounceOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, reconcileBounce);
    if (reconcileBounceOrbit.AutoMotionSnapshot().panX != Camera::AutoMotionDirection::Negative) return Fail("C4 persistent contact re-flipped BOUNCE");

    // C6: BOUNCE is an active-motion invariant, not a cosmetic reverse flag. If
    // the first reflected step is still blocked, persistent contact must keep a
    // tangent escape search alive. Model a hard MOTION wall by rolling the normal
    // Auto Pan step back every frame; the separate escape route must survive that
    // rollback and move the logical camera instead of degenerating into STOP.
    Camera::OrbitMode bounceEscapeOrbit;
    if (!bounceEscapeOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C6 BOUNCE escape seed rejected");
    const auto bounceEscapeSeed = bounceEscapeOrbit.CurrentPose();
    (void)bounceEscapeOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, reconcileBounce);
    (void)bounceEscapeOrbit.ReconcileMotionCollision(70.0F);
    bounceEscapeOrbit.NotifyCollision(true);
    (void)bounceEscapeOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, reconcileBounce);
    for (int i = 0; i < 8; ++i) {
        bounceEscapeOrbit.NotifyCollision(true);
        (void)bounceEscapeOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, reconcileBounce);
        (void)bounceEscapeOrbit.ReconcileMotionCollision(70.0F);
    }
    const auto bounceEscapeSnapshot = bounceEscapeOrbit.AutoMotionSnapshot();
    if (bounceEscapeSnapshot.panXStopped || bounceEscapeSnapshot.panX == Camera::AutoMotionDirection::Off) return Fail("C6 persistent BOUNCE became STOP/OFF");
    const auto bounceEscapeRouted = bounceEscapeOrbit.CurrentPose();
    if (Cinema::Core::Length(Cinema::Core::Subtract(bounceEscapeRouted.position, bounceEscapeSeed.position)) < 0.5F) return Fail("C6 persistent BOUNCE did not search an alternate route");

    // CLEAR rebases the successful escape corridor. The visible camera must not
    // snap back toward the original blocked trajectory when the latch releases.
    const auto bounceBeforeClear = bounceEscapeOrbit.CurrentPose();
    bounceEscapeOrbit.NotifyCollision(false);
    const auto bounceAfterClear = bounceEscapeOrbit.Tick(0.0F, autoMotionFocus, none, autoTuning, reconcileBounce);
    if (Cinema::Core::Length(Cinema::Core::Subtract(bounceAfterClear.position, bounceBeforeClear.position)) > 0.05F) return Fail("C6 BOUNCE escape snapped on CLEAR rebase");

    // Collision attribution must be one dominant contributing axis, not a global
    // flip of every active Orbit/Pan channel. Here Orbit travel dominates Pan.
    Camera::OrbitMode attributedBounceOrbit;
    if (!attributedBounceOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C6 collision attribution seed rejected");
    Camera::AutoMotionConfig attributedBounce{};
    attributedBounce.orbitX.direction = Camera::AutoMotionDirection::Positive;
    attributedBounce.orbitX.limiter = Camera::AutoMotionLimiter::Bounce;
    attributedBounce.orbitX.boundary = Camera::AutoMotionBoundary::Collision;
    attributedBounce.panY.direction = Camera::AutoMotionDirection::Positive;
    attributedBounce.panY.limiter = Camera::AutoMotionLimiter::Bounce;
    attributedBounce.panY.boundary = Camera::AutoMotionBoundary::Collision;
    Camera::CameraTuning attributionTuning = autoTuning;
    attributionTuning.autoOrbitRadiansPerSecond = 1.0F;
    attributionTuning.autoPanUnitsPerSecond = 1.0F;
    (void)attributedBounceOrbit.Tick(0.1F, autoMotionFocus, none, attributionTuning, attributedBounce);
    attributedBounceOrbit.NotifyCollision(true);
    (void)attributedBounceOrbit.Tick(0.1F, autoMotionFocus, none, attributionTuning, attributedBounce);
    const auto attributedSnapshot = attributedBounceOrbit.AutoMotionSnapshot();
    if (attributedSnapshot.orbitX != Camera::AutoMotionDirection::Negative) return Fail("C6 dominant collision axis did not bounce");
    if (attributedSnapshot.panY != Camera::AutoMotionDirection::Positive) return Fail("C6 collision globally flipped an unrelated Auto Motion axis");

    // A radial contact does not call ReconcileMotionCollision. Verify the logical
    // Auto Pan offset survives the contact edge instead of snapping back to seed.
    Camera::OrbitMode radialNoRollbackOrbit;
    if (!radialNoRollbackOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C4 radial no-rollback seed rejected");
    const auto radialSeedPose = radialNoRollbackOrbit.CurrentPose();
    const auto radialMovedPose = radialNoRollbackOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, reconcileBounce);
    radialNoRollbackOrbit.NotifyCollision(true);
    const auto radialEdgePose = radialNoRollbackOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, reconcileBounce);
    if (Cinema::Core::Length(Cinema::Core::Subtract(radialEdgePose.position, radialSeedPose.position)) < 0.01F) return Fail("C4 radial contact incorrectly rewound logical Orbit/Pan state");
    if (Cinema::Core::Length(Cinema::Core::Subtract(radialEdgePose.position, radialMovedPose.position)) > 0.05F) return Fail("C4 radial contact changed logical position instead of only flipping limiter direction");
    if (radialNoRollbackOrbit.AutoMotionSnapshot().panX != Camera::AutoMotionDirection::Negative) return Fail("C4 radial contact did not trigger BOUNCE edge");

    Camera::OrbitMode reconcileStopOrbit;
    if (!reconcileStopOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C4 reconcile STOP seed rejected");
    Camera::AutoMotionConfig reconcileStop{};
    reconcileStop.orbitX.direction = Camera::AutoMotionDirection::Positive;
    reconcileStop.orbitX.limiter = Camera::AutoMotionLimiter::Stop;
    reconcileStop.orbitX.boundary = Camera::AutoMotionBoundary::Collision;
    (void)reconcileStopOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, reconcileStop);
    (void)reconcileStopOrbit.ReconcileMotionCollision(70.0F);
    reconcileStopOrbit.NotifyCollision(true);
    (void)reconcileStopOrbit.Tick(0.1F, autoMotionFocus, none, autoTuning, reconcileStop);
    const auto reconcileStopSnapshot = reconcileStopOrbit.AutoMotionSnapshot();
    if (reconcileStopSnapshot.orbitX != Camera::AutoMotionDirection::Off || !reconcileStopSnapshot.orbitXStopped) return Fail("C4 collision STOP did not stop Orbit X on contact edge");

    // Manual Pan remains creatively unrestricted. Only a real MOTION crossing
    // rolls back its blocked frame; no numeric limit is introduced.
    Camera::OrbitMode reconcileManualPanOrbit;
    if (!reconcileManualPanOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), autoMotionFocus)) return Fail("C4 manual Pan reconcile seed rejected");
    Camera::CameraInputFrame blockedManualPan{};
    blockedManualPan.panX = 12.0F;
    (void)reconcileManualPanOrbit.Tick(0.1F, autoMotionFocus, blockedManualPan, autoTuning, Camera::AutoMotionConfig{});
    if (Near(reconcileManualPanOrbit.PanHorizontal(), 0.0F)) return Fail("C4 manual Pan reconcile setup did not move");
    (void)reconcileManualPanOrbit.ReconcileMotionCollision(70.0F);
    if (!Near(reconcileManualPanOrbit.PanHorizontal(), 0.0F)) return Fail("C4 manual Pan logical state drifted through motion collision");

    // Drone keeps C3's correct translation rollback: world crossing restores the
    // pre-motion position and clears momentum while look orientation remains live.
    Camera::DroneMode reconcileDrone;
    const auto reconcileDroneSeed = Seed({ 100.0F, 100.0F, 100.0F });
    if (!reconcileDrone.Enter(reconcileDroneSeed)) return Fail("C4 Drone reconcile seed rejected");
    Camera::CameraInputFrame blockedDroneMove{};
    blockedDroneMove.forward = true;
    blockedDroneMove.lookX = 5.0F;
    const auto reconcileDroneMoved = reconcileDrone.Tick(0.1F, Camera::FocusSample{}, blockedDroneMove, autoTuning);
    if (Cinema::Core::Length(Cinema::Core::Subtract(reconcileDroneMoved.position, reconcileDroneSeed.position)) < 0.01F) return Fail("C4 Drone reconcile setup did not translate");
    const auto reconcileDroneSafe = reconcileDrone.ReconcileTranslationCollision();
    if (Cinema::Core::Length(Cinema::Core::Subtract(reconcileDroneSafe.position, reconcileDroneSeed.position)) > 0.01F) return Fail("C4 Drone logical position was not restored after collision");
    const auto reconcileDroneSafeEuler = Camera::EulerFromPose(reconcileDroneSafe);
    if (!(reconcileDroneSafeEuler.valid && reconcileDroneSafeEuler.yaw > 0.0F)) return Fail("C4 Drone collision incorrectly froze look orientation");

    // MMB Pan is composition-space and uses the legacy 0.18 default.
    Camera::CameraInputFrame pan{};
    pan.panX = 8.0F;
    const auto panned = orbit.Tick(0.016F, focus, pan, tuning, false);
    if (!Camera::ValidatePose(panned)) return Fail("MMB pan invalidated pose");
    if (!Near(orbit.PanHorizontal(), -8.0F * tuning.panSensitivity)) return Fail("MMB Pan is not legacy composition-space sensitivity");

    const auto orbitExit = orbit.Exit();
    Camera::DroneMode drone;
    if (!drone.Enter(orbitExit)) return Fail("Drone rejected committed Orbit pose");
    const auto firstDrone = drone.CurrentPose();
    if (!Near(firstDrone.position.x, orbitExit.position.x) || !Near(firstDrone.position.y, orbitExit.position.y) || !Near(firstDrone.position.z, orbitExit.position.z)) {
        return Fail("Drone first frame did not preserve seed");
    }
    if (drone.Enter(Seed({ 0.0F, 0.0F, 0.0F }))) return Fail("Drone accepted world-root sentinel seed");

    // Legacy camera-feel salvage: Drone look is conventional by default, each
    // axis can be inverted independently, and rendered look eases toward the
    // target instead of snapping one raw mouse delta per frame.
    Camera::CameraInputFrame look{};
    look.lookX = 20.0F;
    look.lookY = 10.0F;
    const auto droneSeed = Seed({ 100.0F, 100.0F, 100.0F });
    Camera::DroneMode normalDrone;
    if (!normalDrone.Enter(droneSeed)) return Fail("normal Drone seed rejected");
    const auto normalPose = normalDrone.Tick(0.016F, Camera::FocusSample{}, look, tuning);
    const auto normalEuler = Camera::EulerFromPose(normalPose);
    if (!(normalDrone.TargetYaw() > 0.0F) || !(normalDrone.TargetPitch() > 0.0F)) return Fail("Drone default look sign is inverted");
    if (!(normalEuler.yaw > 0.0F && normalEuler.yaw < normalDrone.TargetYaw())) return Fail("Drone look did not smooth toward target yaw");

    Camera::CameraTuning invertTuning = tuning;
    invertTuning.droneInvertX = true;
    invertTuning.droneInvertY = true;
    Camera::DroneMode invertedDrone;
    if (!invertedDrone.Enter(droneSeed)) return Fail("inverted Drone seed rejected");
    (void)invertedDrone.Tick(0.016F, Camera::FocusSample{}, look, invertTuning);
    if (!(invertedDrone.TargetYaw() < 0.0F) || !(invertedDrone.TargetPitch() < 0.0F)) return Fail("Drone invert toggles did not reverse look axes");

    // BF26A: Drone movement sensitivity is independent from movement speed.
    // With identical speed and input, sensitivity scales the target velocity
    // before the existing smoothing stage.
    Camera::CameraInputFrame droneForward{};
    droneForward.forward = true;
    Camera::CameraTuning lowMoveSensitivity = tuning;
    Camera::CameraTuning highMoveSensitivity = tuning;
    lowMoveSensitivity.droneMoveSensitivity = 0.5F;
    highMoveSensitivity.droneMoveSensitivity = 2.0F;
    Camera::DroneMode lowSensitivityDrone;
    Camera::DroneMode highSensitivityDrone;
    if (!lowSensitivityDrone.Enter(droneSeed) || !highSensitivityDrone.Enter(droneSeed))
        return Fail("BF26A Drone movement sensitivity seed rejected");
    const auto lowSensitivityPose = lowSensitivityDrone.Tick(0.1F, Camera::FocusSample{}, droneForward, lowMoveSensitivity);
    const auto highSensitivityPose = highSensitivityDrone.Tick(0.1F, Camera::FocusSample{}, droneForward, highMoveSensitivity);
    const float lowSensitivityDistance = Cinema::Core::Length(Cinema::Core::Subtract(lowSensitivityPose.position, droneSeed.position));
    const float highSensitivityDistance = Cinema::Core::Length(Cinema::Core::Subtract(highSensitivityPose.position, droneSeed.position));
    if (!(lowSensitivityDistance > 0.01F && highSensitivityDistance > lowSensitivityDistance * 3.5F))
        return Fail("BF26A Drone movement sensitivity did not scale movement independently");

    // R010N runtime convention: Q is visual roll-left and E is visual
    // roll-right in Drone. This sign is intentionally independent of mouse
    // inversion toggles.
    Camera::DroneMode rollLeftDrone;
    if (!rollLeftDrone.Enter(droneSeed)) return Fail("Drone Q roll seed rejected");
    Camera::CameraInputFrame rollLeftInput{};
    rollLeftInput.rollLeft = true;
    const auto rollLeftEuler = Camera::EulerFromPose(rollLeftDrone.Tick(0.1F, Camera::FocusSample{}, rollLeftInput, tuning));
    if (!(rollLeftEuler.valid && rollLeftEuler.roll < 0.0F)) return Fail("Drone Q did not roll left");

    Camera::DroneMode rollRightDrone;
    if (!rollRightDrone.Enter(droneSeed)) return Fail("Drone E roll seed rejected");
    Camera::CameraInputFrame rollRightInput{};
    rollRightInput.rollRight = true;
    const auto rollRightEuler = Camera::EulerFromPose(rollRightDrone.Tick(0.1F, Camera::FocusSample{}, rollRightInput, tuning));
    if (!(rollRightEuler.valid && rollRightEuler.roll > 0.0F)) return Fail("Drone E did not roll right");

    // BF15 Drone Track is translation-follow, not forced aim. Establishing the
    // first anchor is a rebase only; a later stationary anchor delta must move
    // the drone by the same delta without changing yaw/pitch/roll. Manual
    // maneuver rebases the anchor so release cannot produce a catch-up jump.
    Camera::DroneMode trackingDrone;
    if (!trackingDrone.Enter(droneSeed)) return Fail("BF15 Drone Track seed rejected");
    trackingDrone.SetTracking(true);
    Camera::CameraInputFrame trackIdle{};
    const Camera::FocusSample trackA{ { 10.0F, 20.0F, 30.0F }, 101, true };
    const Camera::FocusSample trackB{ { 25.0F, 12.0F, 38.0F }, 101, true };
    const auto trackBase = trackingDrone.Tick(0.016F, trackA, trackIdle, tuning);
    const auto trackBaseEuler = Camera::EulerFromPose(trackBase);
    const auto trackFollow = trackingDrone.Tick(0.016F, trackB, trackIdle, tuning);
    const auto expectedTrackDelta = Cinema::Core::Subtract(trackB.position, trackA.position);
    const auto actualTrackDelta = Cinema::Core::Subtract(trackFollow.position, trackBase.position);
    if (Cinema::Core::Length(Cinema::Core::Subtract(actualTrackDelta, expectedTrackDelta)) > 0.01F) return Fail("BF15 Drone Track did not follow anchor translation exactly");
    const auto trackFollowEuler = Camera::EulerFromPose(trackFollow);
    if (!(trackBaseEuler.valid && trackFollowEuler.valid && Near(trackBaseEuler.yaw, trackFollowEuler.yaw, 0.0001F) && Near(trackBaseEuler.pitch, trackFollowEuler.pitch, 0.0001F) && Near(trackBaseEuler.roll, trackFollowEuler.roll, 0.0001F))) return Fail("BF15 Drone Track forced camera aim/orientation");
    Camera::CameraInputFrame trackMove{};
    trackMove.forward = true;
    const Camera::FocusSample trackC{ { 40.0F, 30.0F, 44.0F }, 101, true };
    const auto duringManeuver = trackingDrone.Tick(0.016F, trackC, trackMove, tuning);
    const auto afterManeuver = trackingDrone.Tick(0.016F, trackC, trackIdle, tuning);
    if (Cinema::Core::Length(Cinema::Core::Subtract(afterManeuver.position, duringManeuver.position)) > 8.0F) return Fail("BF15 Drone Track produced catch-up jump after maneuver");

    // R010O regression: R010N fixed Drone only; Orbit must use the same
    // visual Q-left / E-right convention.
    Camera::FocusSample rollFocus{ { 0.0F, 0.0F, 70.0F }, 7, true };
    Camera::OrbitMode rollLeftOrbit;
    if (!rollLeftOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), rollFocus)) return Fail("Orbit Q roll seed rejected");
    const auto orbitRollLeftEuler = Camera::EulerFromPose(rollLeftOrbit.Tick(0.1F, rollFocus, rollLeftInput, tuning, false));
    if (!(orbitRollLeftEuler.valid && orbitRollLeftEuler.roll < 0.0F)) return Fail("Orbit Q did not roll left");

    Camera::OrbitMode rollRightOrbit;
    if (!rollRightOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), rollFocus)) return Fail("Orbit E roll seed rejected");
    const auto orbitRollRightEuler = Camera::EulerFromPose(rollRightOrbit.Tick(0.1F, rollFocus, rollRightInput, tuning, false));
    if (!(orbitRollRightEuler.valid && orbitRollRightEuler.roll > 0.0F)) return Fail("Orbit E did not roll right");

    // Wheel zoom must move toward the target over time, not hard-jump by the
    // full configured step in one frame.
    Camera::OrbitMode zoomOrbit;
    Camera::FocusSample zoomFocus{ { 0.0F, 0.0F, 70.0F }, 7, true };
    if (!zoomOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), zoomFocus)) return Fail("zoom Orbit seed rejected");
    Camera::CameraInputFrame wheel{};
    wheel.zoomSteps = 1;
    (void)zoomOrbit.Tick(0.016F, zoomFocus, wheel, tuning, false);
    const float hardStepDistance = 180.0F - tuning.zoomUnitsPerStep;
    if (!(zoomOrbit.Distance() < 180.0F && zoomOrbit.Distance() > hardStepDistance)) return Fail("Orbit wheel zoom is not smoothed");

    // OCinema provider axes: keyboard Orbit/Pan/Zoom/FoV are normalized and
    // frame-rate independent. This is the left-hand Orbit contract used while
    // an OStim provider scene is active.
    Camera::OrbitMode providerOrbit;
    if (!providerOrbit.Enter(Seed({ 0.0F, -180.0F, 70.0F }), zoomFocus)) return Fail("provider Orbit seed rejected");
    const float providerYaw0 = providerOrbit.Yaw();
    const float providerTarget0 = providerOrbit.TargetYaw();
    Camera::CameraInputFrame providerRotate{};
    providerRotate.orbitKeyX = 1.0F;
    (void)providerOrbit.Tick(0.1F, zoomFocus, providerRotate, tuning, false);
    if (!Near(providerOrbit.TargetYaw(), providerTarget0 + tuning.keyboardOrbitRadiansPerSecond * 0.1F)) {
        return Fail("provider keyboard Orbit target axis rate/sign");
    }
    if (Near(providerOrbit.Yaw(), providerOrbit.TargetYaw(), 0.0001F) || Near(providerOrbit.Yaw(), providerYaw0, 0.0001F)) {
        return Fail("provider keyboard Orbit did not damp toward target");
    }
    const auto providerBeforePan = providerOrbit.CurrentPose();
    Camera::CameraInputFrame providerPan{};
    providerPan.panKeyX = 1.0F;
    providerPan.panKeyY = 1.0F;
    const auto providerAfterPan = providerOrbit.Tick(0.1F, zoomFocus, providerPan, tuning, false);
    if (Near(providerBeforePan.position.x, providerAfterPan.position.x, 0.0001F) &&
        Near(providerBeforePan.position.y, providerAfterPan.position.y, 0.0001F) &&
        Near(providerBeforePan.position.z, providerAfterPan.position.z, 0.0001F)) {
        return Fail("provider keyboard Pan axis did not move framing");
    }
    const float providerDistance0 = providerOrbit.Distance();
    Camera::CameraInputFrame providerLens{};
    providerLens.zoomAxis = 1.0F;
    providerLens.fovAxis = 1.0F;
    const auto providerLensPose = providerOrbit.Tick(0.1F, zoomFocus, providerLens, tuning, false);
    if (!(providerOrbit.Distance() < providerDistance0)) return Fail("provider Alt+W Zoom In axis failed");
    if (!(providerLensPose.fovDegrees > providerAfterPan.fovDegrees)) return Fail("provider Alt+D FoV Up axis failed");

    // Keyboard ownership must be scoped. The open/close key is owned while idle,
    // but camera motion keys are only owned when Cinema is actively using them.
    if (!Input::OwnsKeyboardAction(Settings::LogicalAction::ToggleStandalone, false, true, Camera::CameraModeKind::Orbit)) {
        return Fail("standalone hotkey not owned while idle");
    }
    if (Input::OwnsKeyboardAction(Settings::LogicalAction::ToggleSlowMotion, false, true, Camera::CameraModeKind::Orbit)) {
        return Fail("session hotkey owned while idle");
    }
    if (!Input::OwnsKeyboardAction(Settings::LogicalAction::ToggleUiVisibility, true, false, Camera::CameraModeKind::Orbit)) {
        return Fail("Cinema UI visibility hotkey not owned during session");
    }
    if (!Input::OwnsKeyboardAction(Settings::LogicalAction::VanillaUiVisibility, true, false, Camera::CameraModeKind::Orbit) ||
        !Input::OwnsKeyboardAction(Settings::LogicalAction::ModsUiVisibility, true, false, Camera::CameraModeKind::Orbit) ||
        !Input::OwnsKeyboardAction(Settings::LogicalAction::CleanView, true, false, Camera::CameraModeKind::Orbit)) {
        return Fail("R010Q visibility-domain hotkeys not owned during session");
    }
    if (Input::OwnsKeyboardAction(Settings::LogicalAction::DroneForward, true, false, Camera::CameraModeKind::Orbit)) {
        return Fail("drone movement leaked into orbit ownership");
    }
    if (!Input::OwnsKeyboardAction(Settings::LogicalAction::DroneForward, true, false, Camera::CameraModeKind::Drone)) {
        return Fail("drone movement not owned in drone camera mode");
    }
    if (!Input::OwnsKeyboardAction(Settings::LogicalAction::FovModifier, true, true, Camera::CameraModeKind::Orbit)) {
        return Fail("Orbit hybrid lost camera modifier while pointer cursor is active");
    }
    if (!Input::AllowCameraInput(true, true, Camera::CameraModeKind::Orbit)) {
        return Fail("Orbit hybrid disabled camera input while pointer cursor is active");
    }
    if (!Input::AllowCameraInput(true, true, Camera::CameraModeKind::AutoMotion)) {
        return Fail("Auto Motion did not inherit Orbit hybrid camera input");
    }
    if (!Input::OwnsKeyboardAction(Settings::LogicalAction::FovModifier, true, true, Camera::CameraModeKind::AutoMotion)) {
        return Fail("Auto Motion lost Orbit-family keyboard camera controls");
    }
    if (Input::OwnsKeyboardAction(Settings::LogicalAction::DroneForward, true, false, Camera::CameraModeKind::AutoMotion)) {
        return Fail("Drone movement leaked into Auto Motion ownership");
    }
    if (Input::AllowCameraInput(true, true, Camera::CameraModeKind::Drone)) {
        return Fail("Drone incorrectly inherited Orbit hybrid pointer camera input");
    }
    if (!Input::AllowCameraInput(true, false, Camera::CameraModeKind::Drone)) {
        return Fail("Drone camera input disabled in Camera mode");
    }

    // BF26C: restore OCinema's original additive left-hand keyboard layer.
    // Alt owns lens, Shift owns Pan, plain WASD owns Orbit. The signs match the
    // historical profile: W/S Up/Down, A/D Left/Right, Alt+W/S Zoom In/Out,
    // Alt+A/D FoV Down/Up.
    {
        const auto orbit = Input::ComposeProviderOrbitKeyboardAxes(true, false, true, false, false, false);
        if (!(orbit.orbitY > 0.0F && orbit.orbitX > 0.0F && orbit.panX == 0.0F && orbit.zoom == 0.0F))
            return Fail("BF26C provider WASD Orbit semantic mapping");
        const auto pan = Input::ComposeProviderOrbitKeyboardAxes(true, false, false, true, true, false);
        if (!(pan.panY > 0.0F && pan.panX > 0.0F && pan.orbitX == 0.0F && pan.zoom == 0.0F))
            return Fail("BF26C provider Shift+WASD Pan semantic mapping");
        const auto lens = Input::ComposeProviderOrbitKeyboardAxes(true, false, true, false, true, true);
        if (!(lens.zoom > 0.0F && lens.fov < 0.0F && lens.panX == 0.0F && lens.orbitX == 0.0F))
            return Fail("BF26C provider Alt lens semantic mapping/precedence");
        const auto lensRight = Input::ComposeProviderOrbitKeyboardAxes(false, true, false, true, false, true);
        if (!(lensRight.zoom < 0.0F && lensRight.fov > 0.0F))
            return Fail("BF26C provider Alt+S/D lens signs");
    }

    // BF26F: OStim is a branching graph, so authored Next/Previous is retired
    // from the universal left-hand profile. TAB switches WASD semantics; F is
    // always provider Select/Yes and has no Shift+F Previous branch.
    using WasdMode = Input::ProviderWasdMode;
    using NavAction = Input::ProviderNavigationAction;
    if (Input::ResolveProviderNavigationAction(17, WasdMode::Camera, 17, 31, 30, 32, 33) != NavAction::None)
        return Fail("BF26F CAMERA mode leaked W into provider navigation");
    if (Input::ResolveProviderNavigationAction(33, WasdMode::Camera, 17, 31, 30, 32, 33) != NavAction::Select)
        return Fail("BF26F F Select unavailable in CAMERA mode");
    if (Input::ResolveProviderNavigationAction(17, WasdMode::Navigation, 17, 31, 30, 32, 33) != NavAction::Up ||
        Input::ResolveProviderNavigationAction(31, WasdMode::Navigation, 17, 31, 30, 32, 33) != NavAction::Down ||
        Input::ResolveProviderNavigationAction(30, WasdMode::Navigation, 17, 31, 30, 32, 33) != NavAction::Left ||
        Input::ResolveProviderNavigationAction(32, WasdMode::Navigation, 17, 31, 30, 32, 33) != NavAction::Right)
        return Fail("BF26F OSTIM_NAV WASD semantic mapping");
    if (Input::ResolveProviderNavigationAction(33, WasdMode::Navigation, 17, 31, 30, 32, 33) != NavAction::Select)
        return Fail("BF26F F Select unavailable in OSTIM_NAV mode");
    static_assert(CinemaAPI::V1::kExternalNavUpSlot == 0);
    static_assert(CinemaAPI::V1::kExternalNavYesSlot == 4);
    static_assert(CinemaAPI::V1::kExternalNavSemanticSlots == 5);

    // R010M world-time composition contract: Slow Motion owns BSTimer only.
    // World Pause is a separate UI pause lease and must never compose an exact
    // zero global time multiplier.
    if (!Near(Control::ComposeWorldTimeMultiplier(1.0F, false, 10, false), 1.0F, 0.0001F)) return Fail("normal world-time composition");
    if (!Near(Control::ComposeWorldTimeMultiplier(1.0F, true, 10, false), 0.1F, 0.0001F)) return Fail("slow world-time composition");
    if (!Near(Control::ComposeWorldTimeMultiplier(1.0F, true, 10, true), 0.1F, 0.0001F)) return Fail("pause must not zero global-time composition");
    if (!Near(Control::ComposeWorldTimeMultiplier(0.8F, true, 50, false), 0.4F, 0.0001F)) return Fail("non-default baseline slow composition");

    if (Input::ExclusiveSessionGate(false, false)) return Fail("exclusive input gate active while Cinema idle");
    if (!Input::ExclusiveSessionGate(true, false)) return Fail("exclusive input gate not active during Cinema session");
    if (!Input::ExclusiveSessionGate(false, true)) return Fail("opening edge does not fail closed");
    // BF14: OStim external sessions must use filtered physical isolation. This is
    // the OCamera heritage contract: dMenu/Wheeler/raw polling never sees Cinema
    // hotkeys, while provider-native controls are privately replayed to OStim.
    if (!Input::ExternalProviderUsesFilteredIsolation()) return Fail("OStim provider isolation policy disabled");
    if (Input::AllowVanillaMovement(true, true)) return Fail("movement passthrough allowed while movement locked");
    if (!Input::AllowVanillaMovement(true, false)) return Fail("movement passthrough denied after explicit C unlock");
    if (Input::AllowVanillaCombat(true, true)) return Fail("combat passthrough allowed while combat locked");
    if (!Input::AllowVanillaCombat(true, false)) return Fail("combat passthrough denied after explicit C unlock");
    if (Input::AllowDirectMovementReplay(false, false, false)) return Fail("BF25C direct locomotion active while Cinema idle");
    if (Input::AllowDirectMovementReplay(true, true, false)) return Fail("BF25C direct locomotion active while movement locked");
    if (Input::AllowDirectMovementReplay(true, false, true)) return Fail("BF25C direct locomotion leaked into external provider scene");
    if (Input::AllowDirectMovementReplay(true, false, false)) return Fail("BF25C rejected direct-handler locomotion lane re-enabled");
    if (!Input::AllowCameraInput(true, true, Camera::CameraModeKind::Orbit)) return Fail("BF17 Movement FREE foundation must preserve Orbit hybrid camera authority");

    // BF25C: exclusive replay never forwards the original raw chain. Pointer
    // mouse reaches MenuControls; locomotion/combat/FPS look may reach the normal
    // PlayerControls path only when their lease explicitly allows it.
    using Replay = Input::ExclusiveReplayDomain;
    if (Input::AllowMenuReplay(Replay::Blocked, true)) return Fail("blocked raw key replayed to MenuControls");
    if (Input::AllowMenuReplay(Replay::Movement, true)) return Fail("keyboard movement replayed to MenuControls");
    if (!Input::AllowMenuReplay(Replay::PointerMouse, true)) return Fail("pointer mouse denied to MenuControls");
    if (Input::AllowMenuReplay(Replay::PointerMouse, false)) return Fail("camera mode leaked mouse to MenuControls");
    if (Input::AllowPlayerReplay(Replay::Blocked, true, false, false, Camera::CameraModeKind::Orbit)) return Fail("blocked raw key replayed to PlayerControls");
    if (Input::AllowPlayerReplay(Replay::Movement, true, true, true, Camera::CameraModeKind::Orbit)) return Fail("locked movement replayed to PlayerControls");
    if (!Input::AllowPlayerReplay(Replay::Movement, true, false, true, Camera::CameraModeKind::Orbit)) return Fail("BF25C unlocked movement denied to Vanilla PlayerControls");
    if (Input::AllowPlayerReplay(Replay::Combat, true, false, true, Camera::CameraModeKind::Orbit)) return Fail("locked combat replayed to PlayerControls");
    if (!Input::AllowPlayerReplay(Replay::Combat, true, false, false, Camera::CameraModeKind::Orbit)) return Fail("unlocked combat denied to PlayerControls");
    if (Input::AllowPlayerReplay(Replay::FirstPersonLook, true, false, false, Camera::CameraModeKind::Orbit)) return Fail("BF15 FPS look replay leaked outside First Person");
    if (!Input::AllowPlayerReplay(Replay::FirstPersonLook, true, false, false, Camera::CameraModeKind::FirstPerson)) return Fail("BF15 FPS look replay denied in First Person");
    if (Input::AllowPlayerReplay(Replay::FirstPersonLook, false, false, false, Camera::CameraModeKind::FirstPerson)) return Fail("BF15 FPS look replay active while Cinema idle");
    if (Input::OwnsKeyboardAction(Settings::LogicalAction::WorldPause, true, true, Camera::CameraModeKind::Orbit))
        return Fail("BF16 WorldPause base key must be chord-only so unmodified Space remains provider-owned");
    if (!Input::OwnsKeyboardAction(Settings::LogicalAction::WorldPauseModifier, true, true, Camera::CameraModeKind::Orbit))
        return Fail("BF16 WorldPause modifier must remain Cinema-owned during active session");

    // R35 POV close-surface safety: keep partner-head avoidance, but never
    // retreat through the Muse eye plane. Close partner geometry reduces the
    // near plane first; unresolved radial retreat becomes bounded tangent slide.
    {
        using namespace Camera::PovCloseSurface;
        const Vec3 eye{ 0.0F, 0.0F, 0.0F };
        const Vec3 forward{ 0.0F, 1.0F, 0.0F };
        const Vec3 camera{ 0.0F, 5.0F, 0.0F };

        const auto far = ConstrainPartnerHead(camera, eye, forward, Vec3{ 0.0F, 25.0F, 0.0F });
        if (!far.valid || !Near(far.position.y, 5.0F) || !Near(far.nearDistance, 4.0F))
            return Fail("R35 far partner must preserve base POV and normal near clip");

        const auto frontal = ConstrainPartnerHead(camera, eye, forward, Vec3{ 0.0F, 9.0F, 0.0F });
        if (!frontal.valid || frontal.backwardRejected < 7.9F || frontal.tangentSlide < 7.9F)
            return Fail("R35 frontal partner must reject backward retreat and slide tangent");
        if (frontal.selfProjection < 4.999F)
            return Fail("R35 partner collision crossed Muse self-safe plane");
        if (!Near(frontal.nearDistance, 0.75F, 0.01F))
            return Fail("R35 close partner did not lower near clip");

        const auto lateral = ConstrainPartnerHead(camera, eye, forward, Vec3{ 4.0F, 5.0F, 0.0F });
        if (!lateral.valid || lateral.backwardRejected > 0.01F || lateral.finalDistance < 11.99F)
            return Fail("R35 lateral partner should retain direct radial clearance");
        if (lateral.selfProjection < 4.999F)
            return Fail("R35 lateral partner violated Muse self-safe plane");

        const auto overlap = ConstrainPartnerHead(camera, eye, forward, camera);
        if (!overlap.valid || overlap.selfProjection < 4.999F || overlap.tangentSlide < 7.9F)
            return Fail("R35 exact partner-head overlap did not resolve through self-safe tangent fallback");

        if (!Near(AdaptiveNearDistance(10.0F), 2.375F, 0.01F))
            return Fail("R35 adaptive near-clip interpolation mismatch");
    }

    // R36 live head-visual surface proxy: center distance alone is not enough.
    // The face HeadPart world bound contributes a conservative surface radius,
    // adaptive near clip is based on signed surface gap, and penetration resolves
    // without crossing the Muse optical plane.
    {
        using namespace Camera::PovCloseSurface;
        const Vec3 eye{ 0.0F, 0.0F, 0.0F };
        const Vec3 forward{ 0.0F, 1.0F, 0.0F };
        const Vec3 camera{ 0.0F, 5.0F, 0.0F };

        const auto farSurface = ConstrainPartnerSurfaceSphere(
            camera, eye, forward, Vec3{ 0.0F, 25.0F, 0.0F }, 6.0F);
        if (!farSurface.valid || !farSurface.surfaceProxy || farSurface.requestedPush > 0.001F ||
            !Near(farSurface.nearDistance, 4.0F))
            return Fail("R36 far face surface must preserve base POV and normal near clip");

        const auto frontalSurface = ConstrainPartnerSurfaceSphere(
            camera, eye, forward, Vec3{ 0.0F, 10.0F, 0.0F }, 5.0F);
        if (!frontalSurface.valid || frontalSurface.sourceSurfaceGap > 0.01F ||
            frontalSurface.backwardRejected < 0.74F || frontalSurface.tangentSlide < 2.7F)
            return Fail("R36 frontal face penetration did not convert backward retreat into surface-plane slide");
        if (frontalSurface.selfProjection < 4.999F || frontalSurface.finalSurfaceGap < 0.74F)
            return Fail("R36 face surface solver crossed Muse self-plane or left proxy penetrated");
        if (!Near(frontalSurface.nearDistance, 0.25F, 0.01F))
            return Fail("R36 penetrated face surface did not lower near clip to bounded minimum");

        const auto lateralSurface = ConstrainPartnerSurfaceSphere(
            camera, eye, forward, Vec3{ 5.0F, 5.0F, 0.0F }, 4.5F);
        if (!lateralSurface.valid || lateralSurface.backwardRejected > 0.01F ||
            lateralSurface.finalSurfaceGap < 0.74F || lateralSurface.selfProjection < 4.999F)
            return Fail("R36 lateral face surface should retain direct radial clearance");

        if (!Near(AdaptiveNearDistanceFromSurfaceGap(0.75F), 0.25F, 0.01F) ||
            !Near(AdaptiveNearDistanceFromSurfaceGap(8.0F), 4.0F, 0.01F))
            return Fail("R36 surface-gap near-clip interpolation mismatch");
    }

    // R37 collision response: camera-local avoidance offset must converge
    // without teleporting to a moving surface target, then decay smoothly when
    // the contact clears. This keeps live Muse head motion authoritative while
    // close-partner correction settles independently.
    {
        using namespace Camera::PovCloseSurface;
        const Vec3 zero{};
        const Vec3 target{ 6.0F, 0.0F, 0.0F };
        const auto attack = DampCollisionOffset(zero, target, 1.0F / 30.0F);
        if (!attack.valid || !attack.targetActive || attack.stepDistance <= 0.0F || attack.stepDistance > 2.01F)
            return Fail("R37 collision attack damping exceeded bounded per-frame response");
        if (Length(attack.offset) >= Length(target))
            return Fail("R37 collision attack snapped directly to target");

        const auto attack2 = DampCollisionOffset(attack.offset, target, 1.0F / 30.0F);
        if (!attack2.valid || Length(attack2.offset) <= Length(attack.offset) || Length(attack2.offset) > Length(target))
            return Fail("R37 collision damping did not converge monotonically");

        const auto release = DampCollisionOffset(attack2.offset, zero, 1.0F / 30.0F);
        if (!release.valid || release.targetActive || Length(release.offset) >= Length(attack2.offset))
            return Fail("R37 collision release did not decay toward anatomical eye anchor");
    }

    Settings::SettingsModel settings;
    if (Settings::Describe(Settings::LogicalAction::ToggleUiVisibility).defaultScanCode != 22) return Fail("Cinema UI visibility default hotkey is not U");
    if (Settings::Describe(Settings::LogicalAction::VanillaUiVisibility).defaultScanCode != 67) return Fail("Vanilla UI visibility default hotkey is not F9");
    if (Settings::Describe(Settings::LogicalAction::ModsUiVisibility).defaultScanCode != 68) return Fail("Mods UI visibility default hotkey is not F10");
    if (Settings::Describe(Settings::LogicalAction::CleanView).defaultScanCode != 87) return Fail("Clean View default hotkey is not F11");
    if (Settings::Describe(Settings::CameraSettingId::DroneInvertX) != Settings::kDroneInvertX ||
        Settings::Describe(Settings::CameraSettingId::DroneInvertY) != Settings::kDroneInvertY) return Fail("Drone invert stable setting id mapping");
    if (Settings::Describe(Settings::CameraSettingId::OrbitSensitivity) != Settings::kOrbitSensitivity) return Fail("stable setting id mapping");
    if (static_cast<std::uint32_t>(Settings::CameraSettingId::OrbitSensitivity) < 0x1000U) return Fail("setting command id looks index-bound");
    if (settings.Rebind(Settings::LogicalAction::TogglePointerCamera, Settings::Describe(Settings::LogicalAction::CycleGameplayControls).defaultScanCode)) {
        return Fail("non-modifier key conflict accepted");
    }
    if (!settings.Rebind(Settings::LogicalAction::FovModifier, Settings::Describe(Settings::LogicalAction::DronePrecision).defaultScanCode)) {
        return Fail("scope-shareable modifier rejected");
    }
    if (!settings.Rebind(Settings::LogicalAction::WorldPauseModifier, Settings::Describe(Settings::LogicalAction::DronePrecision).defaultScanCode)) {
        return Fail("world-pause chord modifier rejected");
    }

    std::cout << "M1 PASS: legacy camera-feel/control/settings/provider-axis contracts\n";
    return EXIT_SUCCESS;
}
