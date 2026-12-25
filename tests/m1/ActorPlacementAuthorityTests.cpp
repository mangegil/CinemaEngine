#include "Control/ActorPlacementPolicy.h"
#include "Control/GeneralWorldEditorPolicy.h"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

using namespace Cinema::Control;
namespace
{
    struct Point final
    {
        float x{}, y{}, z{};
    };
    bool Near(const Point& a, const Point& b)
    {
        return std::abs(a.x-b.x) < 0.0001F && std::abs(a.y-b.y) < 0.0001F && std::abs(a.z-b.z) < 0.0001F;
    }
    void Check(bool ok, const char* reason)
    {
        if (!ok) { std::cerr << reason << '\n'; std::exit(1); }
    }
    struct NativeYawActor final
    {
        std::uint32_t life{9};
        float yaw{1.5979F};
        bool pathOwned{true}, sceneOwned{}, releaseFails{}, reacquireFails{}, takeoverOnWrite{};
        std::string calls;
        void SetHold(bool hold)
        {
            calls += hold ? 'H' : 'U';
            if (hold) { if (!reacquireFails) life = 9; }
            else if (life == 9 && !releaseFails) life = 0;
        }
        void SetYaw(float target)
        {
            calls += 'Y';
            // The pinned native yaw function returns before writing life 9.
            if (life == 0) yaw = target;
            if (takeoverOnWrite) { life = 2; sceneOwned = true; }
        }
        bool Write(float target, bool holdOwned = true)
        {
            return ActorPlacementPolicy::WriteYawInsideOwnedHold(holdOwned,
                [&] { return life; }, [&] { return pathOwned && !sceneOwned; },
                [&](bool hold) { SetHold(hold); }, [&] { SetYaw(target); });
        }
    };
}
int main()
{
    using namespace ActorPlacementPolicy;
    const Point origin{10, 20, 30}, pivot{20, 30, 130};
    Point position{};
    float scale{};
    std::uint16_t rawScale{};
    Check(SolveUniformScaleGesture(origin, pivot, 1, 0.1F, 0, scale, rawScale, position), "outward scale drag must produce a target");
    Check(rawScale == 125 && scale == 1.25F && Near(position, {7.5F, 17.5F, 5}), "scale must use native percent and keep the presented pivot fixed");
    Check(SolveUniformScaleGesture(origin, pivot, 1, 0, 0, scale, rawScale, position), "returning cursor after scaling must remain a valid target");
    Check(rawScale == 100 && scale == 1 && Near(position, origin), "return to gesture origin must restore initial scale and position");
    Check(SolveUniformScaleGesture(origin, pivot, 1, 0.0004F, 0, scale, rawScale, position), "native quantization back to baseline must remain valid");
    Check(rawScale == 100 && Near(position, origin), "sub-percent return must not retain the previous larger actor");
    Check(SolveUniformScaleGesture(origin, pivot, 0.02F, 0, 0, scale, rawScale, position), "legacy native scale must accept an identity gesture");
    Check(rawScale == 2 && Near(position, origin), "identity gesture must not enlarge a small baseline actor");
    Check(SolveUniformScaleGesture(origin, pivot, 1, -10, 0, scale, rawScale, position) && rawScale == 5, "authoring scale lower bound must remain five percent");
    Check(SolveUniformScaleGesture(origin, pivot, 1, 10, 0, scale, rawScale, position) && rawScale == 1000, "native scale upper bound must remain ten times");
    const auto preservedPosition = position;
    const auto preservedScale = scale;
    const auto preservedRawScale = rawScale;
    Check(!SolveUniformScaleGesture(origin, pivot, 1, std::numeric_limits<float>::quiet_NaN(), 0, scale, rawScale, position), "invalid cursor must reject the scale target");
    Check(Near(position, preservedPosition) && scale == preservedScale && rawScale == preservedRawScale, "rejected target must not mutate caller outputs");
    Check(CanAcquireHold(0, false), "normal actor must be editable");
    for (std::uint32_t life = 1; life < 16; ++life)
        Check(!CanAcquireHold(life, false), "borrowed, dead, restrained or special state must not be replaced");
    Check(!CanAcquireHold(0, true), "existing TranslateTo path must retain its owner");
    PathStamp owned{123, {26000, -18000, 80}, {0, 0, 2}, 1000000, 0.0001F};
    Check(owned.Matches(owned), "own translation path must match");
    auto foreign = owned; foreign.goal[0] += 1;
    Check(!owned.Matches(foreign), "same pointer with a foreign goal is not the same hold");
    Check(!CanReleaseHold(9, owned, foreign, false), "foreign path must not be stopped/unlocked");
    foreign = owned; foreign.identity += 1;
    Check(!owned.Matches(foreign), "replacement extra data must invalidate hold ownership");
    foreign = owned; foreign.rotationSpeed += 1;
    Check(!owned.Matches(foreign), "foreign path settings must invalidate ownership");
    foreign = owned; foreign.euler[1] = std::numeric_limits<float>::quiet_NaN();
    Check(!owned.Matches(foreign), "non-finite translation path cannot be owned");
    Check(CanReleaseHold(9, owned, owned, false), "own DontMove and native path must be released");
    Check(CanReleaseHold(9, owned, {}, false), "completed path still needs DontMove cleanup");
    Check(!CanReleaseHold(2, owned, owned, false), "cleanup must not resurrect a dead actor");
    Check(!CanReleaseHold(0, owned, owned, false), "cleanup must not overwrite a released movement state");
    Check(!CanReleaseHold(9, owned, owned, true), "scene takeover must retain its movement authority");

    NativeYawActor nativeYaw;
    const float yawBefore = nativeYaw.yaw;
    nativeYaw.SetYaw(2.0F);
    Check(nativeYaw.yaw == yawBefore && nativeYaw.life == 9, "A3 ordering must reproduce native life-9 yaw rejection");
    nativeYaw.calls.clear();
    Check(nativeYaw.Write(2.0F), "owned yaw window must restore its native hold");
    Check(nativeYaw.yaw == 2.0F && nativeYaw.life == 9 && nativeYaw.calls == "UYH", "yaw must run at normal life between synchronous release and reacquire");
    Check(nativeYaw.Write(2.25F) && nativeYaw.yaw == 2.25F && nativeYaw.life == 9, "subsequent yaw samples must retain movement hold");
    Check(nativeYaw.Write(yawBefore) && nativeYaw.yaw == yawBefore && nativeYaw.life == 9, "undo/reset/session restore must use the same native yaw window");
    nativeYaw = {};
    Check(!nativeYaw.Write(2.0F, false) && nativeYaw.calls.empty(), "unowned DontMove cannot be opened for yaw");
    nativeYaw.pathOwned = false;
    Check(!nativeYaw.Write(2.0F) && nativeYaw.calls.empty(), "foreign path cannot be opened for yaw");
    nativeYaw = {}; nativeYaw.sceneOwned = true;
    Check(!nativeYaw.Write(2.0F) && nativeYaw.calls.empty(), "provider/pair ownership cannot be opened for yaw");
    nativeYaw = {}; nativeYaw.life = 2;
    Check(!nativeYaw.Write(2.0F) && nativeYaw.life == 2 && nativeYaw.calls.empty(), "yaw window must not resurrect a dead actor");
    nativeYaw = {}; nativeYaw.releaseFails = true;
    Check(!nativeYaw.Write(2.0F) && nativeYaw.life == 9 && nativeYaw.yaw == yawBefore && nativeYaw.calls == "U", "failed native release must stop before yaw");
    nativeYaw = {}; nativeYaw.reacquireFails = true;
    Check(!nativeYaw.Write(2.0F) && nativeYaw.life == 0 && nativeYaw.calls == "UYH", "failed hold readback must reject the transaction");
    nativeYaw = {}; nativeYaw.takeoverOnWrite = true;
    Check(!nativeYaw.Write(2.0F) && nativeYaw.life == 2 && nativeYaw.calls == "UY", "native callback takeover must survive without forced re-hold");

    // A stable furniture pose uses the same native reference writer while
    // keeping its animation state and process furniture binding untouched.
    for (auto sit : {0U, kSitting, kSleeping}) {
        FurnitureBinding baseline{sit, sit ? 0x00123456U : 0U};
        auto liveBinding = baseline;
        nativeYaw = {};
        Check(StableSitSleep(sit) && baseline.Matches(liveBinding), "stable native pose must pass its binding fence");
        Check(WriteYawInsideOwnedHold(true, [&] { return nativeYaw.life; },
            [&] { return baseline.Matches(liveBinding) && !nativeYaw.sceneOwned; },
            [&](bool hold) { nativeYaw.SetHold(hold); }, [&] { nativeYaw.SetYaw(2.0F); }), "stable furniture pose must accept owned native yaw window");
        Check(baseline.Matches(liveBinding) && nativeYaw.life == 9 && nativeYaw.yaw == 2.0F, "yaw must retain sitting/sleeping state and furniture handle");
        liveBinding.handle += 1;
        nativeYaw.calls.clear();
        Check(!WriteYawInsideOwnedHold(true, [&] { return nativeYaw.life; },
            [&] { return baseline.Matches(liveBinding); },
            [&](bool hold) { nativeYaw.SetHold(hold); }, [&] { nativeYaw.SetYaw(yawBefore); }) && nativeYaw.calls.empty(), "foreign furniture binding must reject undo/reset without clearing its state");
        liveBinding = baseline; liveBinding.sitSleep = sit == kSitting ? kSleeping : kSitting;
        Check(!baseline.Matches(liveBinding), "standing/sitting/sleeping owner transition must invalidate an existing lease");
    }
    for (unsigned state = 0; state < 16; ++state)
        Check(StableSitSleep(state) == (state == 0 || state == 3 || state == 7), "native enter/leave/invalid furniture states must remain blocked");

    EditAccess access{};
    Check(access.Block() == AccessBlock::NoActor && !access.Eligible(), "empty selection must explain its gate");
    access.actorPresent = access.loaded = true; access.life = access.sitSleep = 0;
    Check(access.Block() == AccessBlock::None && access.Eligible(), "normal loaded NPC must remain writable without a selection-time lease");
    auto blockedAccess = access; blockedAccess.life = 9;
    Check(blockedAccess.Block() == AccessBlock::LifeState, "borrowed DontMove must have a distinct diagnostic");
    blockedAccess = access; blockedAccess.pathPresent = true;
    Check(blockedAccess.Block() == AccessBlock::ForeignPath, "foreign TranslateTo must have a distinct diagnostic");
    blockedAccess = access; blockedAccess.sitSleep = 3;
    Check(blockedAccess.Block() == AccessBlock::None && blockedAccess.Eligible(), "stable seated NPC must have an editable gizmo before lease capture");
    blockedAccess.sitSleep = 7;
    Check(blockedAccess.Block() == AccessBlock::None && blockedAccess.Eligible(), "stable sleeping NPC must use the same placement gate");
    blockedAccess.mounted = true; blockedAccess.sitSleep = 3;
    Check(blockedAccess.Block() == AccessBlock::Mounted, "native mount state aliases Sitting but mounted actors must retain movement ownership");
    blockedAccess = access; blockedAccess.sitSleep = 4;
    Check(blockedAccess.Block() == AccessBlock::Furniture && !blockedAccess.Eligible(), "NPC leaving furniture must keep its animation owner");
    blockedAccess = access; blockedAccess.furnitureMatches = false;
    Check(blockedAccess.Block() == AccessBlock::FurnitureChanged, "a replaced furniture binding must close writing before a transform");
    blockedAccess = access; blockedAccess.sceneOwned = true;
    Check(blockedAccess.Block() == AccessBlock::SceneOwner, "scene/pair NPC must have a distinct diagnostic");
    blockedAccess = access; blockedAccess.holdOwned = true; blockedAccess.life = 9;
    Check(blockedAccess.Block() == AccessBlock::None, "our DontMove without a path must remain writable");
    blockedAccess.pathPresent = blockedAccess.pathMatches = true;
    Check(blockedAccess.Block() == AccessBlock::None, "our stamped translation must remain writable");
    blockedAccess.pathMatches = false;
    Check(blockedAccess.Block() == AccessBlock::ForeignPath, "replacement path must close editing");
    // Standing actor authority stays unchanged; only stable furniture poses
    // are admitted. No dead/held/path/scene/ragdoll/mount gate is relaxed.
    for (unsigned flags = 0; flags < 2048; ++flags) {
        EditAccess candidate{};
        candidate.actorPresent = true;
        candidate.deleted = flags & 1; candidate.disabled = flags & 2;
        candidate.loaded = flags & 4; candidate.ragdoll = flags & 8;
        candidate.mounted = flags & 16; candidate.sceneOwned = flags & 32;
        candidate.retired = flags & 64; candidate.holdOwned = flags & 128;
        candidate.pathPresent = flags & 256; candidate.pathMatches = flags & 512;
        candidate.sitSleep = flags & 1024 ? 3 : 0;
        for (unsigned life = 0; life < 16; ++life) {
            candidate.life = life;
            const bool expectedEligible = candidate.actorPresent && !candidate.deleted && !candidate.disabled &&
                candidate.loaded && !candidate.ragdoll && !candidate.mounted &&
                (candidate.sitSleep == 0 || candidate.sitSleep == 3 || candidate.sitSleep == 7);
            const bool expectedGate = expectedEligible && !candidate.sceneOwned && !candidate.retired &&
                (candidate.holdOwned ? (life == 9 && (!candidate.pathPresent || candidate.pathMatches)) : CanAcquireHold(life, candidate.pathPresent));
            Check((candidate.Block() == AccessBlock::None) == expectedGate, "stable furniture admission must preserve actor movement/write authority");
        }
    }

    WriteAuthority ready{true, true, true, false, true, true};
    Check(ready.Block() == WriteBlock::None, "live leased actor must pass writer fence");
    auto denied = ready; denied.representationLive = false;
    Check(denied.Block() == WriteBlock::Unavailable, "unloaded/replaced skeleton cannot receive a stale write");
    denied = ready; denied.cellMatches = false;
    Check(denied.Block() == WriteBlock::Unavailable, "cell change cannot be reversed using stale placement");
    denied = ready; denied.sceneOwned = true;
    Check(denied.Block() == WriteBlock::SceneOwner, "provider/pair actor must reject placement");
    denied = ready; denied.transformMatches = false;
    Check(denied.Block() == WriteBlock::ForeignTransform, "external transform must survive undo/cleanup");
    denied = ready; denied.holdMatches = false;
    Check(denied.Block() == WriteBlock::ForeignHold, "external movement hold must survive a write");

    // Regression trace: a seated NPC is scaled, then its position lease
    // retires. Cleanup must retain its foreign placement and undo OUR size.
    struct ScaleActor { std::uint16_t raw{218}; Point position{99,23,5}; float yaw{2}; unsigned scaleWrites{}; } scaled;
    OwnedScale size{100,100,false}; size.ObserveWrite(218, scaled.raw);
    const auto foreignPosition = scaled.position;
    const auto read = [&] { return scaled.raw; };
    const auto write = [&](std::uint16_t raw) { ++scaled.scaleWrites; scaled.raw = raw; };
    Check(size.Restore(true, false, read, write) == ScaleRestore::Restored && scaled.raw == 100 &&
        Near(scaled.position, foreignPosition) && scaled.yaw == 2 && scaled.scaleWrites == 1 && !size.owned,
        "retired position/furniture transaction must still restore owned size without any placement write");
    Check(size.Restore(true, false, read, write) == ScaleRestore::Unchanged && scaled.scaleWrites == 1,
        "retire then exit cleanup must be idempotent");
    size = {95,95,false}; scaled.raw = 197; size.ObserveWrite(197, scaled.raw);
    Check(size.Restore(true, true, read, write) == ScaleRestore::Unavailable && scaled.raw == 197 && size.owned,
        "a new scene owner must retain control and keep scalar recovery pending");
    Check(size.Restore(true, false, read, write) == ScaleRestore::Restored && scaled.raw == 95,
        "legacy original size must restore exactly instead of forcing 100 percent");
    size = {100,100,false}; scaled.raw = 218; size.ObserveWrite(218, scaled.raw); scaled.raw = 150;
    const auto callsBeforeForeign = scaled.scaleWrites;
    Check(size.Restore(true, false, read, write) == ScaleRestore::ForeignScale && scaled.raw == 150 &&
        scaled.scaleWrites == callsBeforeForeign && !size.owned, "foreign size must survive retirement/exit");
    size = {100,100,false}; scaled.raw = 218; size.ObserveWrite(218, scaled.raw);
    Check(size.Restore(false, false, read, write) == ScaleRestore::Unavailable && size.owned,
        "unavailable actor must not dereference or write through a stale identity");
    Check(size.Restore(true, false, read, [&](std::uint16_t) {}) == ScaleRestore::ReadbackFailed && size.owned,
        "failed native size reset must not claim restored status");
    // Continuous slider values share the same quantized native scale domain.
    Check(GeneralWorldEditorPolicy::UniformScaleRaw(0) == 5 && GeneralWorldEditorPolicy::UniformScaleRaw(500) == 100 &&
        GeneralWorldEditorPolicy::UniformScaleRaw(1000) == 1000, "slider endpoints and exact neutral must agree");
    for (int p = 1; p <= 1000; ++p)
        Check(GeneralWorldEditorPolicy::UniformScaleRaw(p) >= GeneralWorldEditorPolicy::UniformScaleRaw(p-1),
            "slider scale must be monotonic through the neutral point");
    for (std::uint16_t raw = 5; raw <= 1000; ++raw) {
        const auto projected = GeneralWorldEditorPolicy::UniformScaleRaw(GeneralWorldEditorPolicy::UniformScalePermille(raw));
        Check(std::abs(static_cast<int>(projected)-static_cast<int>(raw)) <= 2, "thumb/native percent round trip must remain within two percent quantization units");
    }

    // A rejected Undo/Redo cannot move the cursor or discard an accepted edit.
    GeneralWorldEditorPolicy::History<int, 4> history;
    Check(history.Push(0x123, 100, 120, true), "first actor transaction");
    Check(history.Push(0x456, 200, 250, true), "second actor transaction");
    if (denied.Block() == WriteBlock::None) history.CommitUndo();
    Check(history.UndoDepth() == 2 && history.UndoEntry()->formId == 0x456, "rejected actor write must retain history");
    if (ready.Block() == WriteBlock::None) history.CommitUndo();
    Check(history.RedoEntry()->formId == 0x456, "accepted undo must remain actor-scoped");
    denied = ready; denied.sceneOwned = true;
    if (denied.Block() == WriteBlock::None) history.CommitRedo();
    Check(history.UndoDepth() == 1 && history.RedoEntry()->after == 250, "scene takeover must retain redo");

    // Runtime regression: Restore AI resumes normal motion (0.152 units in
    // the failing trace), retiring a placement lease without a foreign hold.
    // A later explicit Walk/Run must capture the current position, not restore
    // the stale baseline or stay blocked for the rest of the Cinema session.
    Check(CanRecaptureForBehavior(true,true,true,true,false,false,0,false),
        "explicit travel after native AI movement must allow a fresh baseline");
    for(unsigned flags=0;flags<128;++flags)for(unsigned life=0;life<16;++life){
        const bool command=flags&1, retired=flags&2, identity=flags&4, eligible=flags&8;
        const bool scene=flags&16, hold=flags&32, path=flags&64;
        const bool expected=command&&retired&&identity&&eligible&&!scene&&!hold&&life==0&&!path;
        Check(CanRecaptureForBehavior(command,retired,identity,eligible,scene,hold,life,path)==expected,
            "recapture must require a new command and preserve foreign scene/path/life/hold owners");
    }
    GeneralWorldEditorPolicy::History<int,8> handoffHistory;
    Check(handoffHistory.Push(0x123,10,20,true)&&handoffHistory.Push(0x456,30,40,true)&&
        handoffHistory.Push(0x123,20,50,true)&&handoffHistory.Push(0x789,60,70,true),"handoff history setup");
    handoffHistory.CommitUndo();handoffHistory.CommitUndo();
    handoffHistory.Erase(0x123);
    Check(handoffHistory.UndoDepth()==1&&handoffHistory.UndoEntry()->formId==0x456&&
        handoffHistory.RedoEntry()->formId==0x789,"AI handback must remove only the moving actor's stale undo AND redo");
    handoffHistory.CommitRedo();
    Check(handoffHistory.UndoDepth()==2&&handoffHistory.UndoEntry()->after==70,
        "another actor's redo must survive travel recapture");
    OwnedScale retainedScale{100,175,true};
    scaled.raw=175;
    Check(retainedScale.Restore(true,false,read,write)==ScaleRestore::Restored&&scaled.raw==100&&
        Near(scaled.position,foreignPosition),"a new movement baseline must retain separate scale ownership without restoring old position");
    std::cout << "Actor placement scale, native yaw, stable furniture, retired owned-scale recovery and slider domain PASS\n";
}
