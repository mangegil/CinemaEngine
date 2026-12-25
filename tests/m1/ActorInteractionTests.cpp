#include "Control/ActorInteractionPolicy.h"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>
namespace P=Cinema::Control::ActorInteractionPolicy;
static void Check(bool value,const char* message){if(!value){std::cerr<<"FAIL: "<<message<<'\n';std::exit(1);}}
int main()
{
    for(const auto kind:{P::Kind::Furniture,P::Kind::Door,P::Kind::Activator}){
        P::Task task;task.Arm(kind);
        Check(task.TakeActivation(),"one explicit interaction dispatches once");
        for(int frame=0;frame<600;++frame)Check(!task.TakeActivation(),"false/latent native result cannot repeat a door toggle or script");
        task.Cancel();Check(!task.Active()&&!task.TakeActivation(),"Stop clears queued interaction");
        task.Arm(kind);task.Cancel();Check(!task.TakeActivation(),"Stop during approach cannot activate on late arrival");
        task.Arm(kind);Check(task.TakeActivation(),"a later explicit command can use the object again");
    }
    // R45B3T read-only crossworld probe: four bounded timer samples,
    // 0 / 250 / 1000 / 3000ms; no catch-up frames invent measurements.
    Check(P::CrossWorldProbeSampleDue(0,0)&&
          !P::CrossWorldProbeSampleDue(1,249)&&
          P::CrossWorldProbeSampleDue(1,250)&&
          !P::CrossWorldProbeSampleDue(2,999)&&
          P::CrossWorldProbeSampleDue(2,1000)&&
          !P::CrossWorldProbeSampleDue(3,2999)&&
          P::CrossWorldProbeSampleDue(3,3000)&&
          !P::CrossWorldProbeSampleDue(4,9000)&&
          !P::CrossWorldProbeSampleDue(0,-1),
        "crossworld passive 0/250/1000/3000ms schedule is bounded");
    // R45B3P: Skyrim.esm 0010DEC2 -> DefaultInvisibleActivator 000F1BFC.
    // Never offer it in Behavior as a normal activator or dispatch a native
    // call to it. This does NOT filter other or third-party activators.
    Check(P::NonGameplayActivatorBase(0x000F1BFCU)&&
          !P::NonGameplayActivatorBase(0x0010812CU)&&
          !P::NonGameplayActivatorBase(0x0007022EU)&&
          !P::NonGameplayActivatorBase(0U),
        "only the audited invisible native activator base is excluded");
    Check(std::string_view(P::NoActivationEventStatus(false))==
              "ENGINE REFUSED ACTIVATION / NO NATIVE EVENT OBSERVED" &&
          std::string_view(P::NoActivationEventStatus(true))==
              "ACTIVATION SENT / NO NATIVE EVENT OBSERVED",
        "native refusal is distinct from sent-but-unconfirmed and never auto-retried");
    // R45B3Q: Skyrim.esm 0001A700 has XTEL 000166C7. Its TESActivateEvent
    // is not proof the NPC crossed to the linked cell. A terminal native
    // TFC release must not be classified as an unexpected external End.
    // R45B3R: the native XTEL handoff must not invoke former-cell AI
    // StopMoving/EndInterruptPackage/EvaluatePackage during terminal cleanup.
    Check(!P::NativeAIRestoreAllowedOnTerminal(true)&&
          P::NativeAIRestoreAllowedOnTerminal(false),
        "terminal NPC load-door handoff never writes stale AI package");
    Check(P::ObservedLoadDoorTransition(true,0xA,0xB)&&
          !P::ObservedLoadDoorTransition(true,0xA,0xA)&&
          !P::ObservedLoadDoorTransition(false,0xA,0xB)&&
          !P::ObservedLoadDoorTransition(true,0,0xB)&&
          !P::ObservedLoadDoorTransition(true,0xA,0),
        "only an observed nonzero NPC cell change confirms XTEL load door");
    Check(std::string_view(P::DoorResultLabel(true,false,false,false,true))==
            "LOAD_DOOR_ACTIVATION_ONLY_TRANSITION_UNCONFIRMED"&&
          std::string_view(P::DoorResultLabel(true,true,false,false,false))==
            "LOAD_DOOR_CELL_TRANSITION_OBSERVED"&&
          std::string_view(P::DoorResultLabel(false,false,true,false,false))==
            "DOOR_OPEN_OBSERVED",
        "do not treat TESActivateEvent as a native load-door cell crossing");
    Check(P::ExpectedForcedTfcEnd(true,true,false)&&
          !P::ExpectedForcedTfcEnd(false,true,false)&&
          !P::ExpectedForcedTfcEnd(true,false,false)&&
          !P::ExpectedForcedTfcEnd(true,true,true),
        "ForceRelease native End is expected only in terminal suppress scope");
    Check(P::MayRetryDoorPath(true,true,true,true,true,0),
        "one native door path failure schedules one path retry before activation");
    Check(!P::MayRetryDoorPath(true,true,true,true,true,1)&&
          !P::MayRetryDoorPath(true,false,true,true,true,0)&&
          !P::MayRetryDoorPath(true,true,true,false,true,0)&&
          !P::MayRetryDoorPath(true,true,true,true,false,0)&&
          !P::MayRetryDoorPath(false,true,true,true,true,0)&&
          !P::MayRetryDoorPath(true,true,false,true,true,0),
        "no retries after first attempt, cancellation, foreign owner or successful path");
    Check(P::MatchesNativeEvent(0x123,0x456,0x123,0x456),"matching actor and reference event");
    Check(!P::MatchesNativeEvent(0x123,0x456,0x999,0x456)&&
          !P::MatchesNativeEvent(0x123,0x456,0x123,0x999)&&
          !P::MatchesNativeEvent(0,0,0,0),"foreign or empty event rejected");
    Check(P::ClassifyNativeReceipt(P::Kind::Door,false,true,false)==P::ActivationReceipt::DoorOpened,
        "door open observation is stronger than native bool");
    Check(P::ClassifyNativeReceipt(P::Kind::Door,true,false,true)==P::ActivationReceipt::DoorClosed,
        "door close is distinct from open");
    Check(P::ClassifyNativeReceipt(P::Kind::Door,true,false,false)==P::ActivationReceipt::Activated,
        "load-door activation must not imply animated opening");
    Check(P::ClassifyNativeReceipt(P::Kind::Activator,true,false,false)==P::ActivationReceipt::Activated&&
          P::ClassifyNativeReceipt(P::Kind::Activator,false,true,false)==P::ActivationReceipt::None,
        "activator never borrows door event or assumes script completion");
    Check(P::ClassifyNativeReceipt(P::Kind::Door,false,false,false)==P::ActivationReceipt::None,
        "absence of native event stays unconfirmed");
    for(float distance:{0.0F,64.0F,192.0F,1200.0F})
        Check(!P::InReach(P::Kind::Furniture,distance,0),"furniture uses its native entry journey, never generic origin arrival");
    Check(P::InReach(P::Kind::Door,128,-96)&&!P::InReach(P::Kind::Door,128,-97),"nearby door on another floor is not reached");
    Check(!P::InReach(P::Kind::None,0,0)&&!P::InReach(P::Kind::Activator,-1,0),"actors/markers and invalid distances cannot activate");
    Check(!P::InReach(P::Kind::Door,std::numeric_limits<float>::infinity(),0)&&!P::InReach(P::Kind::Door,0,std::numeric_limits<float>::quiet_NaN()),"invalid positions cannot reach an object");
    for(unsigned state=0;state<9;++state){
        Check(!P::FurnitureConfirmed(false,state),"another furniture reference never confirms selected target");
        Check(P::FurnitureConfirmed(true,state)==(state==3||state==7),"pending entry and get-up states cannot claim furniture use");
    }
    for(const bool baseline:{false,true}){
        P::BooleanWrite write;write.Capture(baseline);write.Record(!baseline);
        Check(write.MayRestore(!baseline),"owned native Player state restores its baseline");
        Check(!write.MayRestore(baseline),"foreign boolean change is preserved");
        write.Clear();Check(!write.MayRestore(!baseline),"repeated cleanup is idempotent");
    }
    Check(P::FurnitureReturned(true,true,false,true,3),"completed native approach may return to baseline while seated");
    Check(!P::FurnitureReturned(false,true,false,true,3)&&!P::FurnitureReturned(true,false,false,true,3)&&!P::FurnitureReturned(true,true,true,true,3),"another process, package or interrupt cannot become an owned furniture return");
    Check(!P::FurnitureReturned(true,true,false,false,3)&&!P::FurnitureReturned(true,true,false,true,0),"wrong chair or no posture cannot grant furniture ownership");
    std::cout<<"PASS: one-shot activation, approach cancellation, reach and observed furniture confirmation\n";
}
