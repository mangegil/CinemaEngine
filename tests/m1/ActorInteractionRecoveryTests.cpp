#include "Control/ActorInteractionPolicy.h"
#include "Control/ActorInteractionGeometry.h"
#include "Control/ActorMovementPolicy.h"
#include "Skyrim/FramePumpHook.h"
#include "Camera/FocusContinuityPolicy.h"
#include "Input/MenuPointerReplayPolicy.h"
#include <cstdlib>
#include <iostream>
#include <limits>
namespace P=Cinema::Control::ActorInteractionPolicy;
namespace G=Cinema::Control::ActorInteractionGeometry;
namespace C=Cinema::Skyrim::CameraReturnPolicy;
static void Check(bool v,const char* m){if(!v){std::cerr<<"FAIL: "<<m<<'\n';std::exit(1);}}
static bool Near(float a,float b){return std::abs(a-b)<0.001F;}
int main()
{
    // R45B3M: loading-door actor warp while Orbit is still active must not
    // interpolate a view from Jorrvaskr into another cell.
    Check(Cinema::Camera::FocusContinuityPolicy::HardDiscontinuity(
              24249.08F,-3457.48F,-2879.58F,220.87F,1079.84F,156.47F)&&
          !Cinema::Camera::FocusContinuityPolicy::HardDiscontinuity(
              24249.08F,-3457.48F,-2879.58F,24250.0F,-3457.48F,-2879.58F)&&
          !Cinema::Camera::FocusContinuityPolicy::HardDiscontinuity(
              24249.08F,-3457.48F,-2879.58F,24249.08F+4096.0F,-3457.48F,-2879.58F),
        "loading-door world-space discontinuity must trigger immediate Orbit re-anchor only");
    Check(Cinema::Input::ShouldNormalizeMenuPointerClick(true,false,true,true)&&
          !Cinema::Input::ShouldNormalizeMenuPointerClick(false,false,true,true)&&
          !Cinema::Input::ShouldNormalizeMenuPointerClick(true,true,true,true)&&
          !Cinema::Input::ShouldNormalizeMenuPointerClick(true,false,true,false)&&
          !Cinema::Input::ShouldNormalizeMenuPointerClick(true,false,false,true),
        "menu-only LMB Click mapping must never leak to gameplay, Console or camera mode");
    // R45B3J: a successful native TFC End is not proof the gameplay camera
    // followed the moved Player. Corrections are post-native, mode scoped,
    // finite, bounded and never requested while still seated/foreign-owned.
    Check(!C::SevereDrift(0,0,0,100,120,20)&&
          C::SevereDrift(0,0,0,2048,0,0)&&
          C::SevereDrift(0,0,0,0,0,1000)&&
          !C::SevereDrift(0,0,0,std::numeric_limits<float>::quiet_NaN(),0,0),
        "post-TFC native camera position is sampled against current Player world location");
    Check(C::MayInspect(true,false,true,false,false)&&
          !C::MayInspect(true,true,true,false,false)&&
          !C::MayInspect(false,false,true,false,false)&&
          !C::MayInspect(true,false,true,true,false)&&
          !C::MayInspect(true,false,true,false,true),
        "recovery cannot force camera during active TFC, game session, furniture use or foreign lease");
    Check(C::IsPreferred(0,true)&&C::IsPreferred(9,false)&&
          !C::IsPreferred(9,true)&&
          C::NativeReturnState(5)&&C::NativeReturnState(6)&&
          !C::NativeReturnState(2)&&!C::NativeReturnState(3),
        "vanilla POV is restored without hijacking unrelated animated/VATS/Free camera modes");
    // R45B3L observed while seated: ACK END + nativeStillFree + pending
    // furniture get-up. Native Player AI must finish before TFC End.
    Check(!C::MayRetryNativeFree(true,true,true,true,false,false,0)&&
          !C::MayRetryNativeFree(true,true,true,false,true,false,0)&&
          !C::MayRetryNativeFree(true,true,true,false,false,true,0)&&
          !C::MayRetryNativeFree(true,true,true,false,false,false,2)&&
          C::MayRetryNativeFree(true,true,true,false,false,false,0)&&
          C::MayRetryNativeFree(true,true,true,false,false,false,1),
        "retry owns a bounded native FreeCamera exit only after standing and before foreign camera takeover");
    // R45B3K Jorrvaskr runtime: an ACK_END without a REQUEST_END left
    // no recovery ARMED, and under-floor cameras passed the old 768u guard.
    Check(C::ShouldAwaitNative(true,true)&&
          C::ShouldAwaitNative(true,false)&&C::ShouldAwaitNative(false,true)&&
          !C::ShouldAwaitNative(false,false),
        "a TFC End callback cannot cancel camera handback before native state return");
    Check(C::BelowPlayerFloor(-3000,-3100)&&
          !C::BelowPlayerFloor(-3000,-3020)&&
          !C::BelowPlayerFloor(-3000,-2900)&&
          !C::BelowPlayerFloor(-3000,std::numeric_limits<float>::quiet_NaN()),
        "below-floor third-person image must be flagged even within small absolute drift");
    // R45B3E regression: activation was dispatched from any distance and the
    // native positioning step aligned the actor straight onto the bench.
    // R45B3O: three strictly bounded radius samples along the *same*
    // native-allowed furniture entry direction. Neither missing marker nor
    // blocked LOS may be bypassed by an automatic forced activation.
    Check(G::kFurnitureProbeOffsets.size()==3&&
          G::kFurnitureProbeOffsets[0]==24.0F&&
          G::kFurnitureProbeOffsets[1]==40.0F&&
          G::kFurnitureProbeOffsets[2]==56.0F&&
          G::FurnitureProbeOffsetAllowed(24.0F)&&
          G::FurnitureProbeOffsetAllowed(40.0F)&&
          G::FurnitureProbeOffsetAllowed(56.0F)&&
          !G::FurnitureProbeOffsetAllowed(65.0F)&&
          !G::FurnitureProbeOffsetAllowed(0.0F),
        "Furniture probes are bounded by native entry radius and player arrival tolerance");
    for(const auto offset:G::kFurnitureProbeOffsets){
        Check(G::FurnitureInReach({offset,0,10},{0,0,0},{offset,0,10}),
            "All expanded probes remain inside the exact native furniture entry envelope");
    }
    Check(G::kFurnitureApproachOffset==24.0F&&G::kFurnitureEntryRadius==96.0F,
        "proven native entry approach stays unchanged until gameplay evidence");
    Check(G::ValidBounds({-40,-20,0},{40,20,150}),"ACTI OBND is usable without rendered triangles");
    Check(!G::ValidBounds({0,0,0},{0,0,0})&&!G::ValidBounds({0,0,0},{10000,0,0}),
        "empty or invalid OBND must never become a fake solid surface");
    const auto face=G::BoundSurface({-100,5,80},{-40,-20,0},{40,20,150});
    Check(Near(face.x,-40)&&Near(face.y,5)&&Near(face.z,80),"closest OBND face from actor side is used");
    const auto inside=G::BoundSurface({0,0,75},{-40,-20,0},{40,20,150});
    Check(Near(std::abs(inside.y),20),"inside OBND chooses closest face rather than a point inside furniture");
    Check(G::ApproachCost({0,0,0},{100,0,4},true)<G::ApproachCost({0,0,0},{80,0,62},true),
        "reachable Player floor beats a superficially shorter upper-platform candidate");
    Check(G::ApproachCost({0,0,0},{110,0,4},true)<G::ApproachCost({0,0,0},{40,0,4},false),
        "visible actor-side approach beats a point across solid geometry");
    Check(!G::AlternativeGround({0,0,0},{10,0,0})&&G::AlternativeGround({0,0,0},{80,0,0}),
        "native retry must choose a genuinely different grounded waypoint");
    Check(G::ElevatedStageEligible(-3000,-1786)&&G::ElevatedStageEligible(257,0)&&
          !G::ElevatedStageEligible(0,0)&&!G::ElevatedStageEligible(0,256)&&
          !G::ElevatedStageEligible(0,4096)&&
          !G::ElevatedStageEligible(0,std::numeric_limits<float>::quiet_NaN()),
        "different-floor target can request native staging without ever granting reach");
    Check(G::ShouldResolveStage(true,false)&&G::ShouldResolveStage(false,true)&&
          !G::ShouldResolveStage(false,false),
        "staging resolves only on native completion or observed arrival");
    Check(G::MayReplanActivator(true,true,true,0)&&
          !G::MayReplanActivator(true,true,true,1)&&
          !G::MayReplanActivator(false,true,true,0)&&
          !G::MayReplanActivator(true,false,true,0)&&
          !G::MayReplanActivator(true,true,false,0),
        "one alternate path only for owned Player Activator approach after a failed native path");
    const G::Point entry{800,1200,40},floor{800,1224,44};
    Check(!G::FurnitureInReach({800,0,44},entry,floor),"far Player must walk before furniture activation");
    Check(!G::FurnitureInReach({0,0,44},entry,floor),"being near the raw reference origin cannot reach an offset bench marker");
    Check(G::FurnitureInReach({800,1240,44},entry,floor),"being near the actual marker can activate even with an offset reference origin");
    Check(!G::FurnitureInReach({800,1240,100},entry,floor),"another floor cannot activate furniture through the ceiling");
    Check(!G::FurnitureInReach({800,1240,44},{800,1200,200},floor),"an entry marker above the approached ground cannot teleport the Player upward");
    Check(!G::FurnitureInReach({800,1240,44},{800,std::numeric_limits<float>::quiet_NaN(),40},floor),"invalid furniture marker cannot activate");
    for(unsigned side=0;side<16;++side)for(unsigned arrival=0;arrival<16;++arrival){
        const float a=static_cast<float>(side)*0.392699082F,b=static_cast<float>(arrival)*0.392699082F;
        const G::Point goal{entry.x+std::cos(a)*G::kFurnitureApproachOffset,entry.y+std::sin(a)*G::kFurnitureApproachOffset,44};
        const float radius=Cinema::Control::ActorMovementPolicy::ArrivalRadius(false,true);
        const G::Point feet{goal.x+std::cos(b)*radius,goal.y+std::sin(b)*radius,44};
        Check(G::FurnitureInReach(feet,entry,goal),"every supported Player arrival direction must already reach the real furniture marker");
    }
    const auto baseline=P::FurnitureOwnership(true,false,false,true,false);
    Check(baseline==P::FurnitureOwner::NativeBaseline,"empty native Player baseline is a transition, not foreign ownership");
    for(unsigned frame=0;frame<600;++frame)
        Check(P::ObservePending(baseline,false,0,false)==P::PendingAction::Wait,"19 seconds of baseline/standing cannot cancel pending entry on the next frame");
    Check(P::ObservePending(baseline,true,1,false)==P::PendingAction::Wait,"want-to-sit does not claim completed use");
    Check(P::ObservePending(baseline,true,3,false)==P::PendingAction::Confirm,"observed selected chair confirms native entry");
    Check(P::ObservePending(baseline,false,0,true)==P::PendingAction::Timeout,"a genuine deadline still bounds failed entry");
    Check(P::ObservePending(P::FurnitureOwner::Foreign,true,3,false)==P::PendingAction::Handoff,"foreign ownership wins even when seated");
    Check(P::FurnitureOwnership(true,true,true,false,true)==P::FurnitureOwner::PrivatePackage,"lazy native package data cannot invalidate the same package and slot");
    Check(P::FurnitureOwnership(false,true,true,true,false)==P::FurnitureOwner::Foreign,"replacement actor process cannot be adopted");
    Check(P::FurnitureOwnership(true,false,true,false,true)==P::FurnitureOwner::Foreign,"another interrupt package cannot be adopted");
    for(bool updated:{false,true})for(bool tfc:{false,true})for(bool owned:{false,true})
        Check(P::NeedsFurnitureDriver(updated,tfc,owned)==(!updated&&tfc&&owned),"native AI update is missing-only and furniture-owned");
    // Replay the R45B3A failure: accepted at t=0, ToPos disappeared at
    // 38 ms, baseline/standing/empty occupancy persisted. Do not cancel a
    // transient baseline frame, but do release a dead entry instead of
    // rejecting GO until the twenty-second deadline.
    const bool dead=P::NeutralPlayerEntry(true,0,false,false,false);
    Check(dead&&!P::PlayerEntryEnded(dead,0.038F)&&!P::PlayerEntryEnded(dead,0.999F),"first neutral frame cannot cancel native entry");
    Check(P::PlayerEntryEnded(dead,1.0F),"a continuously dead Player entry releases its pending command");
    for(bool toPos:{false,true})for(bool fromPos:{false,true})
        if(toPos||fromPos)Check(!P::NeutralPlayerEntry(true,0,false,toPos,fromPos),"native entry/exit flags retain ownership through a baseline frame");
    Check(!P::NeutralPlayerEntry(false,0,false,false,false),"a live private package is allowed to finish the last approach steps");
    Check(!P::NeutralPlayerEntry(true,1,false,false,false)&&!P::NeutralPlayerEntry(true,0,true,false,false),"posture and any occupied furniture prevent standing-only cleanup");
    // The engine's package dispatcher must precede the Player AI completion
    // check, and an update already observed in Main must not be supplied again.
    for(bool observed:{false,true}){
        bool packageReady=observed;unsigned packageCalls=0,aiCalls=0;
        Check(P::DriveFurnitureFrame(observed,true,[]{return true;},
            [&]{++packageCalls;packageReady=true;},
            [&]{Check(packageReady,"ToPos supervisor cannot run before package execution");++aiCalls;}),"owned furniture frame completes");
        Check(packageCalls==(observed?0U:1U)&&aiCalls==1U,"package and animation updates are each missing-only");
    }
    unsigned foreignCalls=0;
    Check(!P::DriveFurnitureFrame(false,true,[]{return false;},[&]{++foreignCalls;},[&]{++foreignCalls;})&&foreignCalls==0,"foreign furniture cannot receive a native update");
    bool owned=true;
    Check(!P::DriveFurnitureFrame(false,true,[&]{return owned;},[&]{owned=false;},[&]{++foreignCalls;})&&foreignCalls==0,"package callback ownership change prevents the Player AI writer");
    // A ceiling at z=220 is hit by the old surface+128 cast for a contact at
    // z=118. That ceiling is outside reach; a cast on the actor's floor is valid.
    bool floorFound=false;
    for(float z:G::GroundProbeHeights(0,128,118)){
        const float hitZ=z>220?220.0F:0.0F;
        floorFound|=G::InReach({48,0,hitZ+4},128,{0,0,118});
    }
    Check(!G::InReach({48,0,224},128,{0,0,118})&&floorFound,"an overhead surface cannot hide reachable ground on the actor floor");
    P::CameraScope scope;
    Check(!scope.Begin(false)&&!scope.ObserveEnd(false),"external TFC has no furniture recovery permission");
    const auto first=scope.Begin(true);Check(first!=0&&scope.ObserveEnd(false)&&scope.Finish(first),"native furniture camera End permits one recovery after the call returns");
    Check(!scope.Finish(first)&&!scope.ObserveEnd(false),"scope cannot mask or recover a later unrelated camera End");
    const auto second=scope.Begin(true);Check(!scope.Begin(true),"a nested native call cannot replace the outer scope token");
    Check(!scope.ObserveEnd(true),"explicit session termination cannot be hidden");
    scope.Invalidate();Check(!scope.Finish(second),"termination invalidates deferred camera recovery");
    const auto third=scope.Begin(true);Check(!scope.Finish(first)&&!scope.Finish(third),"stale token cannot consume a new scope and an unchanged camera needs no recovery");
    // Regression: a switch 118 units above feet is within a humanoid's body
    // reach, while an object on another floor remains out of reach.
    Check(G::InReach({0,0,0},128,{97,0,118}),"logged activator at height 118 is reachable without loosening the floor constraint");
    Check(!G::InReach({0,0,300},128,{97,0,118}),"a nearby object on a lower floor cannot activate through the ceiling");
    Check(!G::InReach({0,0,0},128,{0,0,1914}),"unreachable origin is not treated as a usable surface");
    Check(!G::InReach({0,0,0},128,{129,0,100}),"horizontal reach stays bounded");
    const float arrival=Cinema::Control::ActorMovementPolicy::ArrivalRadius(false,true);
    for(unsigned angle=0;angle<8;++angle){
        const float radians=static_cast<float>(angle)*0.785398163F;
        const float distance=G::kApproachOffset+arrival;
        Check(G::InReach({std::cos(radians)*distance,std::sin(radians)*distance,4},128,{0,0,118}),"arrival at the outer path radius must already be inside object interaction reach");
    }
    const auto hit=G::Triangle({2,2,5},{0,0,0},{10,0,0},{0,10,0});
    Check(Near(hit.x,2)&&Near(hit.y,2)&&Near(hit.z,0),"closest rendered triangle point ignores an unrelated reference origin");
    const auto edge=G::Triangle({8,8,0},{0,0,0},{10,0,0},{0,10,0});
    Check(Near(edge.x,5)&&Near(edge.y,5),"surface contact clamps to the real triangle edge, not the whole bounding box");
    const auto point=G::Triangle({8,8,8},{1,2,3},{1,2,3},{1,2,3});
    Check(G::Finite(point)&&Near(point.x,1)&&Near(point.y,2),"degenerate mesh triangle cannot create NaN navigation coordinates");
    Check(!G::InReach({0,0,0},128,{std::numeric_limits<float>::quiet_NaN(),0,0}),"invalid geometry cannot activate an object");
    Check(G::GoalIdentity(0xFF001234,0xFF001234,0x3B,true),"only the created dynamic XMarker can be retired");
    Check(!G::GoalIdentity(0xFF001234,0xFF001235,0x3B,true)&&!G::GoalIdentity(0xFF001234,0xFF001234,0x34,true)&&!G::GoalIdentity(0xFF001234,0xFF001234,0x3B,false),"another reference, base, or game marker is preserved");
    std::cout<<"PASS: native furniture pending/ownership, missing-only AI update, scoped camera recovery, surface reach and private goal identity\n";
}
