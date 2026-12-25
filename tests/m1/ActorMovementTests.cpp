#include "Control/ActorMovementPolicy.h"
#include "Control/ActorBehaviorPolicy.h"
#include <cstdlib>
#include <iostream>
#include <limits>
using namespace Cinema::Control;
static void need(bool value){if(!value)std::abort();}
int main()
{
    using namespace ActorMovementPolicy;
    need(Arrived(20,10,false));need(!Arrived(20,200,false));need(!Arrived(33,0,false));
    need(Arrived(90,0,true));need(!Arrived(97,0,true));
    // R45B2I: reproduce Oct 27 native player path final marker gaps.
    need(!Arrived(59.57F,-3.0F,false)); // NPC radius remains unchanged.
    need(Arrived(59.57F,-3.0F,false,true));
    need(Arrived(55.51F,-1.8F,false,true));
    need(!Arrived(64.01F,0.0F,false,true));
    need(!Arrived(302.3F,2.67F,false,true)); // genuine non-moving request.
    need(Arrived(90.0F,0.0F,true,true)); // actor target stays 96.
    need(ArrivalRadius(false)==32.0F&&ArrivalRadius(false,true)==64.0F);
    need(!SkipRedundantPlayerPath(false,false,30,0,false));
    need(!SkipRedundantPlayerPath(true,true,30,0,false));
    need(SkipRedundantPlayerPath(true,false,31.14F,14.41F,false));
    need(!SkipRedundantPlayerPath(true,false,100.0F,0,false));
    need(!Arrived(std::numeric_limits<float>::quiet_NaN(),0,false));
    need(!GaitMatches(Gait::Sprint,false,true,false));
    need(!GaitMatches(Gait::Walk,true,true,true));need(GaitMatches(Gait::Run,false,true,false));
    // TFC must never double-update a Player, run for a foreign AI owner,
    // or run when free camera does not own the session.
    // R45B2K: Walk 0.5 animated at half speed in R45B2J.
    need(PlayerPathSpeed(Gait::Walk)==1.0F);
    need(PlayerPathSpeed(Gait::Run)==1.0F);
    need(PlayerPathSpeed(Gait::Sprint)==1.0F);
    need(!UsePlayerRunPathParameters(Gait::Walk));
    need(UsePlayerRunPathParameters(Gait::Run));
    need(!UsePlayerRunPathParameters(Gait::Sprint));
    // Commands are queued: a stopped/superseded or duplicate Run must not
    // submit a new native request, and ordinary percentages remain ordinary.
    need(RunPathWireTicket(0.0F)==0&&RunPathWireTicket(1.0F)==0&&RunPathWireTicket(0.5F)==0);
    need(RunPathWireTicket(-1.0F)==0&&RunPathWireTicket(-2.0F)==0);
    need(RunPathWireTicket(std::numeric_limits<float>::quiet_NaN())==0);
    need(RunPathWireTicket(RunPathWireToken(1))==1);
    need(RunPathWireTicket(RunPathWireToken(kMaxRunPathTicket))==kMaxRunPathTicket);
    need(RunPathWireToken(0)==0&&RunPathWireToken(kMaxRunPathTicket+1)==0);
    need(AcceptRunPathToken(9,9,9,true,true));
    need(!AcceptRunPathToken(8,9,9,true,true)); // earlier queued Run
    need(!AcceptRunPathToken(9,0,9,true,true)); // STOP before VM execution
    need(!AcceptRunPathToken(9,9,0,true,true)); // duplicate token after consumption
    need(!AcceptRunPathToken(9,9,9,false,true)); // another actor
    need(!AcceptRunPathToken(9,9,9,true,false)); // another destination
    need(!AcceptRunPathToken(0,0,0,true,true)); // no owner
    need(!PlayerForceRun(Gait::Walk));
    need(PlayerForceRun(Gait::Run));
    need(PlayerForceRun(Gait::Sprint));
    need(NativeGaitMatches(Gait::Walk,false,false));
    need(!NativeGaitMatches(Gait::Run,false,false));
    need(NativeGaitMatches(Gait::Run,true,false));
    need(NativeGaitMatches(Gait::Sprint,false,true));
    // R45B3N: one automatic re-path only for the owned Player's
    // still-valid travel/furniture request, regardless of Walk/Run/Sprint.
    need(MayRetryTransientPlayerPath(true,true,true,true,true,0));
    need(!MayRetryTransientPlayerPath(true,true,true,true,true,1)); // bounded once
    need(!MayRetryTransientPlayerPath(false,true,true,true,true,0)); // NPC
    need(!MayRetryTransientPlayerPath(true,false,true,true,true,0)); // foreign
    need(!MayRetryTransientPlayerPath(true,true,false,true,true,0)); // stale/success
    need(!MayRetryTransientPlayerPath(true,true,true,false,true,0)); // lost goal
    need(!MayRetryTransientPlayerPath(true,true,true,true,false,0)); // Door/Activator
    for(auto gait:{Gait::Walk,Gait::Run,Gait::Sprint}){
        need(PlayerPathSpeed(gait)==1.0F);
        need(MayRetryTransientPlayerPath(true,true,true,true,true,0));
    }
    need(SameActivePlayerPath(true,true,true,true,true));
    need(!SameActivePlayerPath(true,true,true,true,false)); // gait change re-paths
    need(!SameActivePlayerPath(true,true,true,false,true)); // retarget re-paths
    need(!SameActivePlayerPath(true,false,true,true,true)); // stopped retry
    need(!SameActivePlayerPath(false,true,true,true,true)); // NPC never skipped
    need(NeedsTfcPlayerTravelUpdate(false,true,true));
    need(!NeedsTfcPlayerTravelUpdate(true,true,true));
    need(!NeedsTfcPlayerTravelUpdate(false,false,true));
    need(!NeedsTfcPlayerTravelUpdate(false,true,false));
    Watch w;
    for(unsigned i=0;i<1000;++i)need(w.Observe(0.1F,0,500,0,false,Gait::Run,false,false,false,true)==Result::Pending);
    need(w.elapsed==0&&w.stalled==0);
    need(w.Observe(0.1F,5,400,0,false,Gait::Run,false,true,false,false)==Result::Moving);
    need(w.confirmed&&w.moved);
    need(w.Observe(0.1F,1,20,0,false,Gait::Run,false,false,false,false)!=Result::Arrived);
    need(w.Observe(0.1F,0,20,0,false,Gait::Run,false,false,false,false)==Result::Arrived);
    Watch playerPath;
    // Player can reach a navmesh-safe marker radius while the animation state
    // never signals 'running': do not confuse it with an 8s full stop.
    need(playerPath.Observe(0.1F,20.0F,95.0F,0,false,Gait::Run,false,false,false,false,true)==Result::Pending);
    need(playerPath.Observe(0.1F,18.0F,59.57F,-3.0F,false,Gait::Run,false,false,false,false,true)!=Result::Arrived);
    need(playerPath.Observe(0.1F,0.0F,59.57F,-3.0F,false,Gait::Run,false,false,false,false,true)==Result::Arrived);
    need(playerPath.moved&&!playerPath.confirmed);
    Watch npcMarker;
    need(npcMarker.Observe(0.1F,18,59.57F,-3.0F,false,Gait::Run,false,true,false,false)==Result::Moving);
    need(npcMarker.Observe(0.1F,0,59.57F,-3.0F,false,Gait::Run,false,false,false,false)!=Result::Arrived);
    Watch sprint;Result r{};
    for(unsigned i=0;i<35;++i)r=sprint.Observe(0.1F,10,500,0,false,Gait::Sprint,false,true,false,false);
    need(r==Result::Unsupported&&!sprint.confirmed);
    Watch blocked;
    for(unsigned i=0;i<85;++i)r=blocked.Observe(0.1F,0,500,0,false,Gait::Walk,false,false,false,false);
    need(r==Result::Blocked);
    Watch playerImmobile;
    for(unsigned i=0;i<85;++i)
        r=playerImmobile.Observe(0.1F,0,302.30F,2.67F,false,Gait::Walk,false,false,false,false,true);
    need(r==Result::Blocked&&!playerImmobile.moved);
    const auto token=ActorBehaviorPolicy::Identity(0x1234,7);
    need(!ActorBehaviorPolicy::Current(token,0x1234,8));
    ActorBehaviorPolicy::PackageStamp p{1,2,3,true};
    need(!p.Matches({1,2,4,true}));need(!p.Matches({4,2,3,true}));
    std::cout<<"PASS: arrival/height, native gait, unsupported sprint, paused clocks, blocked movement, stale commands and package identity\n";
}
