#include "Control/ActorBehaviorRuntime.h"
#include "Control/ActorInteractionGeometry.h"
#include "Control/ActorPlacementRuntime.h"
#include "Control/AnimationPlayerRuntime.h"
#include "Control/ControlLeaseManager.h"
#include "Control/WorldMarkerRuntime.h"
#include "Control/WorldTimeLeaseManager.h"
#include "Control/GeneralWorldEditorRuntime.h"
#include "Focus/FocusResolver.h"
#include "Skyrim/CombatAIGate.h"
#include "Skyrim/ActorTravelBridge.h"
#include "Skyrim/ActorInteractionBridge.h"
#include "Skyrim/CrossWorldStreamingProbe.h"
#include "RE/M/MiddleHighProcessData.h"
#include "RE/B/BSTimer.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

static_assert(CINEMA_ACTOR_BEHAVIOR_REV==0x0008);
static_assert(CINEMA_ACTOR_INTERACTION_REV==0x0007);
namespace Cinema::Control
{
    namespace Interaction=ActorInteractionPolicy;
    namespace Navigation=Skyrim::ActorInteractionNavigation;
    namespace
    {
        // R45B3T: read-only diagnostic after an NPC's native XTEL crossing.
        // A handle and destination FormID are kept across frames, never a raw
        // actor/cell pointer. Four bounded snapshots, no native game writes.
        struct CrossWorldProbeWatch final {
            bool used{};
            RE::ActorHandle handle{};
            std::uint32_t actorId{},fromCell{},destinationCell{};
            std::chrono::steady_clock::time_point started{};
            unsigned stage{};
        };
        std::array<CrossWorldProbeWatch,4> crossWorldWatches{};
        constexpr std::array<std::uint32_t,4> probeDelays{0U,250U,1000U,3000U};
        void TickCrossWorldProbes() noexcept
        {
            const auto now=std::chrono::steady_clock::now();
            for(auto& watch:crossWorldWatches){
                if(!watch.used)continue;
                if(watch.stage>=probeDelays.size()){watch={};continue;}
                const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(
                    now-watch.started).count();
                if(!Interaction::CrossWorldProbeSampleDue(watch.stage,elapsed))continue;
                auto held=watch.handle.get();
                auto* actor=held.get();
                if(actor&&actor->GetFormID()!=watch.actorId)actor=nullptr;
                const auto snap=Skyrim::CrossWorldStreamingProbe::Observe(
                    actor,watch.destinationCell);
                spdlog::info("M1_CROSSWORLD_STREAMING_PROBE actor={:08X} fromCell={:08X} destinationCell={:08X} sample={} elapsedMs={} handleResolved={} actorCell={:08X} actor3D={} actorAttached={} targetCell={:08X} targetAttached={} targetInterior={} targetLoaded={} targetCell3D={} targetPhysics={} targetRootLinkChecked={} targetLinkedToTESRoot={} activeInterior={:08X} targetIsActiveInterior={} playerCell={:08X} playerWorld={:08X} actorWorld={:08X} globalWorld={:08X} playerPhysics={} tesObjRoot={} globalCamera={} probeOnly=1 playerTeleport=0 actorTeleport=0",
                    watch.actorId,watch.fromCell,watch.destinationCell,
                    watch.stage,elapsed,actor!=nullptr,
                    snap.actorCell,snap.actor3D,snap.actorAttached,
                    snap.targetCell,snap.targetAttached,snap.targetInterior,
                    snap.targetLoadedData,snap.targetCell3D,snap.targetPhysicsReady,
                    snap.targetRootLinkChecked,snap.targetLinkedToTesObjRoot,
                    snap.activeInterior,snap.targetIsActiveInterior,
                    snap.playerCell,snap.playerWorld,snap.actorWorld,snap.activeWorld,
                    snap.playerPhysicsReady,snap.tesObjRootReady,snap.globalCameraReady);
                if(auto logger=spdlog::default_logger())logger->flush();
                ++watch.stage;
                if(watch.stage>=probeDelays.size())watch={};
            }
        }
        void StartCrossWorldProbe(RE::ActorHandle handle,std::uint32_t actorId,
            std::uint32_t fromCell,std::uint32_t destinationCell) noexcept
        {
            auto* slot=static_cast<CrossWorldProbeWatch*>(nullptr);
            for(auto& w:crossWorldWatches)
                if(w.used&&w.actorId==actorId){slot=&w;break;}
            if(!slot)for(auto& w:crossWorldWatches)
                if(!w.used){slot=&w;break;}
            if(!slot){
                spdlog::warn("M1_CROSSWORLD_STREAMING_PROBE event=CAPACITY_FULL actor={:08X} capacity=4 probeOnly=1",
                    actorId);
                return;
            }
            *slot={};
            slot->used=true;slot->handle=handle;slot->actorId=actorId;
            slot->fromCell=fromCell;slot->destinationCell=destinationCell;
            slot->started=std::chrono::steady_clock::now();
            TickCrossWorldProbes(); // sample 0 while the crossing is observable
        }
        void RetireCrossWorldProbes(const char* reason) noexcept
        {
            for(auto& w:crossWorldWatches)if(w.used){
                spdlog::info("M1_CROSSWORLD_STREAMING_PROBE actor={:08X} event=RETIRED reason={} nextSample={} totalSamples=4 probeOnly=1",
                    w.actorId,reason,w.stage);
                w={};
            }
            if(auto logger=spdlog::default_logger())logger->flush();
        }
        bool Finite(const RE::NiPoint3& p) noexcept
        {return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);}
        float Horizontal(const RE::NiPoint3& a,const RE::NiPoint3& b) noexcept
        {return std::hypot(a.x-b.x,a.y-b.y);}
        bool SameWorld(RE::Actor* a,RE::TESObjectREFR* b) noexcept
        {
            if(!a||!b||!a->GetParentCell()||!b->GetParentCell())return false;
            return a->GetParentCell()==b->GetParentCell()||
                (a->GetWorldspace()&&a->GetWorldspace()==b->GetWorldspace());
        }
        bool PlayerAI(RE::Actor* actor) noexcept
        {
            auto* p=actor&&actor->IsPlayerRef()?RE::PlayerCharacter::GetSingleton():nullptr;
            if(!p)return false;const auto& f=p->GetPlayerRuntimeData().playerFlags;
            return f.aiControlledPackage||f.aiControlledToPos||f.aiControlledFromPos;
        }
        const char* GaitLabel(ActorMovementPolicy::Gait gait) noexcept
        {return gait==ActorMovementPolicy::Gait::Walk?"WALK":gait==ActorMovementPolicy::Gait::Run?"RUN":"SPRINT";}
    }
    ActorBehaviorRuntime& ActorBehaviorRuntime::GetSingleton() noexcept
    {static ActorBehaviorRuntime instance;return instance;}
    void ActorBehaviorRuntime::Bump(std::string text)
    {if(!text.empty()){status_=std::move(text);if(auto* l=Find(actor_))l->status=status_;}++revision_;}
    void ActorBehaviorRuntime::SetStatus(Lease& l,const char* text)
    {if(l.status!=text){l.status=text;++revision_;}if(actor_==l.id)status_=text;}
    ActorBehaviorPolicy::PackageStamp ActorBehaviorRuntime::CapturePackage(RE::Actor* actor) noexcept
    {
        ActorBehaviorPolicy::PackageStamp out{};
        auto* process=actor?actor->GetActorRuntimeData().currentProcess:nullptr;
        if(!process)return out;
        const RE::ActorPackage* pkg=&process->currentPackage;
        if(process->middleHigh&&process->middleHigh->runOncePackage.package){pkg=&process->middleHigh->runOncePackage;out.runOnce=true;}
        out.process=reinterpret_cast<std::uintptr_t>(process);out.package=reinterpret_cast<std::uintptr_t>(pkg->package);
        out.data=reinterpret_cast<std::uintptr_t>(pkg->data);return out;
    }
    void ActorBehaviorRuntime::ApplyPlayerGait(Lease& l,RE::Actor* actor,ActorMovementPolicy::Gait gait) noexcept
    {
        if(!actor||!actor->IsPlayerRef())return;
        auto* state=actor->AsActorState();
        if(!l.playerForceRunOwned){
            l.playerForceRunBaseline=static_cast<bool>(state->actorState2.forceRun);
            l.playerForceRunOwned=true;
        }
        l.playerForceRunAuthored=ActorMovementPolicy::PlayerForceRun(gait);
        state->actorState2.forceRun=l.playerForceRunAuthored;
        spdlog::info("M1_ACTOR_GAIT player=00000014 operation=APPLY gait={} forceRun={} baselineForceRun={} walkSpeed={:.2f} runSpeed={:.2f} pathPercent={:.2f} writer=NATIVE_ACTOR_STATE",
            GaitLabel(gait),l.playerForceRunAuthored,l.playerForceRunBaseline,actor->GetWalkSpeed(),actor->GetRunSpeed(),
            ActorMovementPolicy::PlayerPathSpeed(gait));
    }
    void ActorBehaviorRuntime::RestorePlayerGait(Lease& l,RE::Actor* actor) noexcept
    {
        if(!l.playerForceRunOwned)return;
        if(actor&&actor->IsPlayerRef()){
            auto* state=actor->AsActorState();
            const bool present=static_cast<bool>(state->actorState2.forceRun);
            const bool ours=present==l.playerForceRunAuthored;
            if(ours)state->actorState2.forceRun=l.playerForceRunBaseline;
            spdlog::info("M1_ACTOR_GAIT player=00000014 operation=RESTORE baselineForceRun={} liveForceRun={} restored={} foreignPreserved={}",
                l.playerForceRunBaseline,present,ours,!ours);
        }
        l.playerForceRunOwned=l.playerForceRunBaseline=l.playerForceRunAuthored=false;
    }
    bool ActorBehaviorRuntime::DoNothing(RE::Actor* actor) noexcept
    {auto* pkg=actor?actor->GetCurrentPackage():nullptr;return pkg&&pkg->packData.packType==RE::PACKAGE_PROCEDURE_TYPE::kDoNothing;}
    bool ActorBehaviorRuntime::IdentityLive(const Lease& l,RE::Actor* actor) noexcept
    {return actor&&reinterpret_cast<std::uintptr_t>(actor)==l.actor&&actor->GetFormID()==l.id&&
        actor->GetBaseObject()&&actor->GetBaseObject()->GetFormID()==l.base&&!actor->IsMarkedForDeletion();}
    bool ActorBehaviorRuntime::DestinationLive(const Lease& l,RE::TESObjectREFR* target,bool active) noexcept
    {
        if(!target||reinterpret_cast<std::uintptr_t>(target)!=(active?l.activeDestinationAddress:l.destinationAddress)||target->GetFormID()!=(active?l.activeDestination:l.destination)||
            !target->GetBaseObject()||target->GetBaseObject()->GetFormID()!=(active?l.activeDestinationBase:l.destinationBase)||
            target->IsDisabled()||target->IsDeleted()||target->IsMarkedForDeletion()||
            !target->GetParentCell()||!target->GetParentCell()->IsAttached()||!Finite(target->GetPosition()))return false;
        if(auto* actor=target->As<RE::Actor>()) {
            const auto life=static_cast<unsigned>(actor->GetLifeState());
            return actor->Get3D()&&(life==0||life==9);
        }
        const auto type=target->GetBaseObject()->GetFormType();
        return WorldMarkerRuntime::IsMarker(target)||type==RE::FormType::Furniture||type==RE::FormType::Door||
            type==RE::FormType::Activator||type==RE::FormType::TalkingActivator;
    }
    bool ActorBehaviorRuntime::OwnsPackage(const Lease& l,RE::Actor* actor) noexcept
    {
        if(l.interaction.NativeFurniture())return l.owned&&IdentityLive(l,actor)&&
            FurnitureOwnership(l,actor)!=Interaction::FurnitureOwner::Foreign&&(!actor->IsPlayerRef()||l.playerFurniture.active);
        if(l.playerPapyrusPath)return l.owned&&l.moving&&IdentityLive(l,actor)&&
            actor->IsPlayerRef()&&l.playerAIOwned&&PlayerAI(actor);
        return l.owned&&IdentityLive(l,actor)&&l.package.Matches(CapturePackage(actor))&&
            (l.moving?Skyrim::ActorTravelBridge::IsTravel(actor):DoNothing(actor));
    }
    Interaction::FurnitureOwner ActorBehaviorRuntime::FurnitureOwnership(const Lease& l,RE::Actor* actor) noexcept
    {
        const auto actual=CapturePackage(actor);
        const bool sameProcess=actual.process&&actual.process==l.nativeBaseline.process;
        const bool own=actual.package&&((actual.package==l.package.package&&actual.runOnce==l.package.runOnce)||
            (l.interactionBaseline.runOnce&&actual.package==l.interactionBaseline.package&&actual.runOnce==l.interactionBaseline.runOnce));
        const bool baseline=actual.package==l.nativeBaseline.package||actual.package==l.interactionBaseline.package;
        return Interaction::FurnitureOwnership(sameProcess,own,true,baseline,actual.runOnce);
    }
    void ActorBehaviorRuntime::ReleaseApproach(Lease& l) noexcept
    {
        if(l.playerPapyrusPath)Skyrim::ActorTravelBridge::InvalidatePlayerPathReply();
        l.doorRetryAt={};
        Navigation::Release(l.navigation);
    }
    void ActorBehaviorRuntime::ReleaseActivation(Lease& l) noexcept {
        Skyrim::ActorInteractionBridge::EndActivationEvidence(l.activationTicket);
        l.activationTicket=0;
        l.nativeActivationAccepted=l.nativeLoadDoor=false;
        l.activationStartCell=0U;
    }
    bool ActorBehaviorRuntime::OwnsPlayerFurniturePackage(const RE::AIProcess* process,const RE::TESPackage* package) const noexcept
    {
        if(!active_||!process||!package)return false;
        auto* actor=RE::PlayerCharacter::GetSingleton();const auto* l=actor?Find(actor->GetFormID()):nullptr;
        if(!l||!l->used||!l->owned||!l->playerFurniture.active||!l->interaction.NativeFurniture()||
           !IdentityLive(*l,actor)||Access(actor,true))return false;
        // Ownership remains valid during pause. Tick permission and package
        // ownership are separate; Stop/Restore can replace this stamp on exit.
        return l->package.runOnce&&l->package.process==reinterpret_cast<std::uintptr_t>(process)&&
            l->package.package==reinterpret_cast<std::uintptr_t>(package)&&
            FurnitureOwnership(*l,actor)==Interaction::FurnitureOwner::PrivatePackage;
    }
    bool ActorBehaviorRuntime::PlayerNativeFurnitureExitPending() const noexcept
    {
        if(!active_||!nativeInteractionIssued_)return false;
        auto* player=RE::PlayerCharacter::GetSingleton();
        if(!player)return false;
        const auto* l=Find(player->GetFormID());
        const auto& flags=player->GetPlayerRuntimeData().playerFlags;
        return (l&&l->used&&l->owned&&l->interaction.NativeFurniture())||
            static_cast<unsigned>(player->GetSitSleepState())!=0U||
            static_cast<bool>(flags.aiControlledToPos)||
            static_cast<bool>(flags.aiControlledFromPos);
    }
    bool ActorBehaviorRuntime::PlayerFurnitureNeedsNativeUpdate() const noexcept
    {
        if(!active_)return false;
        auto* actor=RE::PlayerCharacter::GetSingleton();const auto* l=actor?Find(actor->GetFormID()):nullptr;
        if(!l||!l->used||!l->owned||!l->playerFurniture.active||!l->interaction.NativeFurniture()||!IdentityLive(*l,actor)||
           Access(actor,true)||FurnitureOwnership(*l,actor)==Interaction::FurnitureOwner::Foreign||WorldTimeLeaseManager::GetSingleton().Paused())return false;
        auto* ui=RE::UI::GetSingleton();return !ui||!ui->GameIsPaused();
    }
    const char* ActorBehaviorRuntime::Access(RE::Actor* actor,bool allowFurniture) noexcept
    {
        if(!actor)return "SELECT A SINGLE ACTOR";
        if(actor->IsDisabled()||actor->IsMarkedForDeletion()||(!actor->Get3D()&&!actor->IsPlayerRef())||!actor->GetParentCell()||!actor->GetParentCell()->IsAttached())return "ACTOR UNAVAILABLE";
        if(actor->GetActorRuntimeData().boolFlags.all(RE::Actor::BOOL_FLAGS::kScenePackage)||Focus::FocusResolver::GetSingleton().IsSceneActor(actor)||AnimationPlayerRuntime::GetSingleton().OwnsPlacement(actor->GetFormID()))return "ACTOR CONTROLLED BY SCENE";
        if(actor->IsInRagdollState()||actor->IsOnMount()||(!allowFurniture&&static_cast<unsigned>(actor->GetSitSleepState())!=0))return "ACTOR POSTURE NOT READY";
        const auto life=static_cast<unsigned>(actor->GetLifeState());
        if(life!=0&&!(life==9&&ActorPlacementRuntime::GetSingleton().OwnsMovementHold(actor->GetFormID())))return "ACTOR MOVEMENT HELD EXTERNALLY";
        if(!actor->IsPlayerRef()&&!actor->IsAIEnabled())return "ACTOR AI ALREADY DISABLED";
        return nullptr;
    }
    ActorBehaviorRuntime::Lease* ActorBehaviorRuntime::Find(std::uint32_t id) noexcept
    {for(auto& l:leases_)if(l.used&&l.id==id)return &l;return nullptr;}
    const ActorBehaviorRuntime::Lease* ActorBehaviorRuntime::Find(std::uint32_t id) const noexcept
    {for(const auto& l:leases_)if(l.used&&l.id==id)return &l;return nullptr;}
    ActorBehaviorRuntime::Lease* ActorBehaviorRuntime::Settings(RE::Actor* actor) noexcept
    {
        if(!actor||!actor->GetBaseObject())return nullptr;
        if(auto* l=Find(actor->GetFormID())){if(IdentityLive(*l,actor))return l;ReleaseApproach(*l);*l={};}
        for(auto& l:leases_)if(!l.used){
            l.used=true;l.id=actor->GetFormID();l.base=actor->GetBaseObject()->GetFormID();
            l.actor=reinterpret_cast<std::uintptr_t>(actor);l.handle=actor->GetHandle();return &l;
        }
        Bump("BEHAVIOR ACTOR LIMIT (32)");return nullptr;
    }
    bool ActorBehaviorRuntime::PlayerIdleRequested() const noexcept
    {for(const auto& l:leases_)if(l.used&&l.owned&&l.playerControl&&!l.moving)return true;return false;}
    bool ActorBehaviorRuntime::PlayerTravelNeedsNativeUpdate() const noexcept
    {
        if(!active_)return false;
        auto* player=RE::PlayerCharacter::GetSingleton();
        if(!player||!player->GetActorRuntimeData().currentProcess||
           WorldTimeLeaseManager::GetSingleton().Paused())return false;
        if(auto* ui=RE::UI::GetSingleton();ui&&ui->GameIsPaused())return false;
        const auto* l=Find(player->GetFormID());
        return l&&l->used&&l->owned&&l->moving&&(!l->restoring||l->interaction.phase==Interaction::Phase::Exiting)&&
            l->playerAIOwned&&IdentityLive(*l,player)&&PlayerAI(player);
    }
    RE::Actor* ActorBehaviorRuntime::SyncActor() noexcept
    {
        auto* actor=active_?Focus::FocusResolver::GetSingleton().ControlledActor():nullptr;
        const auto id=actor?actor->GetFormID():0;const auto address=reinterpret_cast<std::uintptr_t>(actor);
        if(id!=actor_||address!=boundActor_){
            actor_=id;boundActor_=address;++generation_;pickIdentity_=0;destinationFirst_=0;nextCatalog_={};
            actorLabel_=actor&&actor->GetDisplayFullName()?actor->GetDisplayFullName():"SELECT AN ACTOR";Bump("BEHAVIOR READY");
        }
        return actor;
    }
    bool ActorBehaviorRuntime::CurrentCommand(std::uint64_t identity,RE::Actor*& actor) noexcept
    {
        actor=SyncActor();
        const bool valid=active_&&open_&&interactive_&&ActorBehaviorPolicy::Current(identity,actor_,generation_);
        if(!valid)spdlog::info("M1_ACTOR_BEHAVIOR command=REJECT actor={:08X} reason=STALE_OR_INACTIVE identity={:X} expected={:X} active={} open={} interactive={}",actor_,identity,ActorBehaviorPolicy::Identity(actor_,generation_),active_,open_,interactive_);
        return valid;
    }
    void ActorBehaviorRuntime::BeginSession() noexcept
    {
        Release();for(auto& l:leases_)if(!l.owned){ReleaseApproach(l);l={};}
        active_=true;actor_=0;boundActor_=0;open_=interactive_=false;pickIdentity_=0;
        nativeInteractionIssued_=false;
        destinationCount_=destinationFirst_=0;++destinationGeneration_;++generation_;
        ScenePassiveRuntime::GetSingleton().BeginSession();SyncActor();Bump("BEHAVIOR READY");
    }
    void ActorBehaviorRuntime::SetEditorOpen(bool open) noexcept
    {
        open_=active_&&open;pickIdentity_=0;SyncActor();
        if(open_)RefreshDestinations();else WorldMarkerRuntime::GetSingleton().SetDestinationView(false);
        Bump(open_?"SELECT A DESTINATION, THEN WALK / RUN / SPRINT":"BEHAVIOR PANEL CLOSED");
    }
    void ActorBehaviorRuntime::RefreshDestinations() noexcept
    {
        auto* actor=SyncActor();const auto* l=Find(actor_);
        const auto kind=l?l->destinationKind:0U;
        auto& markers=WorldMarkerRuntime::GetSingleton();
        if(open_)markers.SetDestinationView(kind==1,kind==1);
        std::array<Destination,128> next{};std::uint32_t count{};
        const auto add=[&](RE::TESObjectREFR* ref){
            if(!ref||ref==actor||ref->IsDisabled()||ref->IsDeleted()||ref->IsMarkedForDeletion()||
                !ref->GetBaseObject()||!ref->GetParentCell()||!ref->GetParentCell()->IsAttached()||!SameWorld(actor,ref)||!Finite(ref->GetPosition()))return;
            if(auto* target=ref->As<RE::Actor>();target&&(!target->Get3D()||(static_cast<unsigned>(target->GetLifeState())!=0&&static_cast<unsigned>(target->GetLifeState())!=9)))return;
            // Do not advertise an engine-only invisible collision marker as a
            // usable Actor Behavior Activator. Explicit picks are also vetoed
            // by ActorInteractionBridge::Reject at command time.
            if(kind==4&&Interaction::NonGameplayActivatorBase(ref->GetBaseObject()->GetFormID()))return;
            for(std::uint32_t i=0;i<count;++i)if(next[i].id==ref->GetFormID())return;
            if(count==next.size())return;
            auto& d=next[count++];d.id=ref->GetFormID();d.base=ref->GetBaseObject()->GetFormID();
            d.address=reinterpret_cast<std::uintptr_t>(ref);d.handle=ref->GetHandle();
            d.distance=actor?actor->GetPosition().GetDistance(ref->GetPosition()):0;
            d.number=markers.SceneNumber(ref);
            d.label=WorldMarkerRuntime::IsMarker(ref)?markers.DisplayName(ref):
                (ref->GetDisplayFullName()?ref->GetDisplayFullName():"Reference");
            char distance[32]{};std::snprintf(distance,sizeof(distance)," - %.0f units",d.distance);d.label+=distance;
        };
        if(kind==0&&actor){
            add(RE::PlayerCharacter::GetSingleton());
            const auto nearby=Focus::FocusResolver::GetSingleton().NearbyActorsAround(actor);
            for(std::uint32_t i=0;i<nearby.count;++i)add(RE::TESForm::LookupByID<RE::Actor>(nearby.formIds[i]));
        } else if(kind==1) {
            markers.ForEachSceneReference(add);
            markers.ForEachReference(add);
        } else if(actor&&kind>=2&&kind<=4) {
            // Attached Skyrim references are the source of truth for travel destinations.
            // Never spawn markers or turn these objects into editing selections.
            const auto visit=[&](RE::TESObjectCELL* cell){
                if(!cell||!cell->IsAttached())return;
                cell->ForEachReference([&](RE::TESObjectREFR* ref){
                    auto* base=ref?ref->GetBaseObject():nullptr;
                    if(base&&actor->GetPosition().GetDistance(ref->GetPosition())<=12000.0F){
                        const auto type=base->GetFormType();
                        if((kind==2&&type==RE::FormType::Furniture)||
                           (kind==3&&type==RE::FormType::Door)||
                           (kind==4&&(type==RE::FormType::Activator||type==RE::FormType::TalkingActivator)))add(ref);
                    }
                    return RE::BSContainer::ForEachResult::kContinue;
                });
            };
            if(auto* tes=RE::TES::GetSingleton()){
                if(tes->interiorCell)visit(tes->interiorCell);
                else if(tes->gridCells){
                    for(std::uint32_t x=0;x<tes->gridCells->length;++x)
                        for(std::uint32_t y=0;y<tes->gridCells->length;++y)visit(tes->gridCells->GetCell(x,y));
                }
                if(tes->worldSpace)visit(tes->worldSpace->GetSkyCell());
            }
        }
        std::sort(next.begin(),next.begin()+count,[&](const auto& a,const auto& b){
            if(kind==1&&a.number&&b.number)return a.number!=b.number?a.number<b.number:a.id<b.id;
            return a.distance!=b.distance?a.distance<b.distance:a.id<b.id;
        });
        bool changed=kind!=catalogKind_||count!=destinationCount_,labels=false;
        for(std::uint32_t i=0;!changed&&i<count;++i){
            changed=next[i].id!=destinations_[i].id||next[i].address!=destinations_[i].address||next[i].base!=destinations_[i].base;
            labels|=next[i].label!=destinations_[i].label;
        }
        if(changed){++destinationGeneration_;++revision_;}
        else if(labels)++revision_;
        destinations_=std::move(next);destinationCount_=count;catalogKind_=kind;
        destinationFirst_=std::min(destinationFirst_,destinationCount_>ActorBehaviorSnapshot::kRows?destinationCount_-static_cast<std::uint32_t>(ActorBehaviorSnapshot::kRows):0U);
        nextCatalog_=std::chrono::steady_clock::now()+std::chrono::milliseconds(500);
    }
    void ActorBehaviorRuntime::Tick(bool interactive) noexcept
    {
        // Main-thread passive sampling runs before lease ownership checks:
        // Skyrim may unload the NPC immediately after an XTEL crossing.
        TickCrossWorldProbes();
        interactive_=active_&&interactive;ScenePassiveRuntime::GetSingleton().Tick();
        if(active_)SyncActor();
        if(open_&&std::chrono::steady_clock::now()>=nextCatalog_)RefreshDestinations();
        for(auto& l:leases_)if(l.used&&l.owned) {
            auto held=l.handle.get();auto* actor=held.get();
            if(!IdentityLive(l,actor)){ReleaseActivation(l);ReleaseApproach(l);l={};++revision_;continue;}
            if(l.interaction.phase==Interaction::Phase::Sent) {
                const auto receipt=Skyrim::ActorInteractionBridge::ReadActivationEvidence(l.activationTicket);
                const auto observed=Interaction::ClassifyNativeReceipt(l.interaction.kind,receipt.observed,receipt.opened,receipt.closed);
                const auto currentCell=actor->GetParentCell()?actor->GetParentCell()->GetFormID():0U;
                const bool cellChanged=Interaction::ObservedLoadDoorTransition(
                    l.nativeLoadDoor,l.activationStartCell,currentCell);
                if(cellChanged){
                    // R45B3R: after native XTEL the actor may already be
                    // unloading from a cell the Player has not entered. This
                    // handoff is distinct from an ordinary Stop/Restore AI.
                    l.loadDoorCellCrossed=true;l.loadDoorDestinationCell=currentCell;
                    StartCrossWorldProbe(l.handle,l.id,l.activationStartCell,currentCell);
                    spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=DOOR_CELL_TRANSITION_CONFIRMED startCell={:08X} actorCell={:08X} loadDoor=1 nativeAccepted={} activateEvent={} actorTeleportByCinema=0",
                        l.id,l.activeDestination,l.activationStartCell,currentCell,
                        l.nativeActivationAccepted,receipt.observed);
                    SetStatus(l,"LOAD DOOR CELL TRANSITION CONFIRMED");
                    ReleaseActivation(l);l.interaction.Cancel();++revision_;
                    continue;
                }
                switch(observed) {
                case Interaction::ActivationReceipt::DoorOpened:SetStatus(l,"DOOR OPEN EVENT OBSERVED");break;
                case Interaction::ActivationReceipt::DoorClosed:SetStatus(l,"DOOR CLOSE EVENT OBSERVED");break;
                case Interaction::ActivationReceipt::Activated:
                    SetStatus(l,l.nativeLoadDoor?
                        "LOAD DOOR ACTIVATED / CELL TRANSITION UNCONFIRMED":
                        "NATIVE ACTIVATION EVENT OBSERVED");break;
                default:break;
                }
                if(std::chrono::steady_clock::now()>=l.interactionDeadline) {
                    spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=ACTIVATION_EVIDENCE kind={} observer={} activateEvent={} doorOpenEvent={} doorCloseEvent={} loadDoor={} startCell={:08X} actorCell={:08X} completion={} retries=0",
                        l.id,l.activeDestination,static_cast<unsigned>(l.interaction.kind),l.activationTicket!=0,
                        receipt.observed,receipt.opened,receipt.closed,
                        l.nativeLoadDoor,l.activationStartCell,currentCell,
                        l.interaction.kind==Interaction::Kind::Door?
                            Interaction::DoorResultLabel(l.nativeLoadDoor,false,receipt.opened,receipt.closed,receipt.observed):
                            observed==Interaction::ActivationReceipt::Activated?"NATIVE_ACTIVATION_OBSERVED":"UNCONFIRMED");
                    if(observed==Interaction::ActivationReceipt::None)
                        SetStatus(l,Interaction::NoActivationEventStatus(l.nativeActivationAccepted));
                    ReleaseActivation(l);l.interaction.Cancel();++revision_;
                }
            }
            if(l.restoring){if(std::chrono::steady_clock::now()>=l.nextRestore)(void)Restore(l,!active_);continue;}
            if(l.moving)continue; // movement completion and package handback are handled together.
            if(l.playerControl){
                // Input locks do not stop a quest/provider AI package on Player.
                // Retire Cinema's idle claim when another owner takes movement.
                if(PlayerAI(actor)&&!l.playerAIOwned){
                    SetStatus(l,"PLAYER AI CONTROLLED EXTERNALLY");
                    ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);
                    l.owned=l.playerControl=false;l.package={};
                    spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} idle=HANDOFF playerAIWrite=0 foreignPackagePreserved=1",l.id);
                }
                continue;
            }
            if(!OwnsPackage(l,actor)){
                SetStatus(l,"BEHAVIOR OWNERSHIP CHANGED");
                ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);
                spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} ownership=RELEASED foreignPackagePreserved=1",l.id);
                ReleaseActivation(l);l.owned=false;l.package={};
            }
        }
    }
    bool ActorBehaviorRuntime::EnterIdle(Lease& l,RE::Actor* actor,const char* status) noexcept
    {
        if(!IdentityLive(l,actor))return false;
        if(l.interaction.NativeFurniture()){l.idleAfterRestore=true;return Restore(l,false);}
        ReleaseActivation(l);l.interaction.Cancel();
        // Stop/Idle has the same player-AI ownership boundary as GO.
        // Reject before StopMoving, placement handoff or any native writer.
        if(PlayerAI(actor)&&!l.playerAIOwned){
            SetStatus(l,"PLAYER AI CONTROLLED EXTERNALLY");return false;
        }
        const auto before=CapturePackage(actor);
        const bool ours=OwnsPackage(l,actor);
        if(!l.owned)l.nativeBaseline=before;
        const bool nativeReturn=l.moving&&before.process==l.nativeBaseline.process&&before.package==l.nativeBaseline.package&&!before.runOnce;
        if(l.owned&&!l.playerControl&&!ours&&!nativeReturn){SetStatus(l,"BEHAVIOR OWNERSHIP CHANGED");return false;}
        if(!l.owned&&(before.runOnce||DoNothing(actor))){SetStatus(l,"ACTOR HAS A TEMPORARY PACKAGE");return false;}
        if(!ActorPlacementRuntime::GetSingleton().ReleaseMovementForBehavior(actor)){SetStatus(l,"PLACEMENT HANDOFF FAILED");return false;}
        if(l.moving)ActorPlacementRuntime::GetSingleton().ObserveBehaviorMovement(actor);
        if(l.playerPapyrusPath)Skyrim::ActorTravelBridge::InvalidatePlayerPathReply();
        actor->StopMoving(1.0F);
        ReleaseApproach(l);

        RestorePlayerGait(l,actor);
        if(l.sprintRequested){Skyrim::ActorTravelBridge::EndSprint(actor);l.sprintRequested=false;}
        if(actor->IsPlayerRef()){
            if(l.moving&&ours&&!l.playerPapyrusPath)actor->EndInterruptPackage(false);
            if(l.moving&&ours&&l.package.Matches(CapturePackage(actor))){
                l.restoring=l.idleAfterRestore=true;l.nextRestore={};SetStatus(l,"STOP PENDING");return false;
            }
            if(l.playerAIOwned){RE::PlayerCharacter::GetSingleton()->SetAIDriven(false);l.playerAIOwned=false;}
            l.playerPapyrusPath=l.waitingForFurniture=false;
            l.playerPathTicket=0;
            l.owned=l.playerControl=true;l.moving=l.restoring=l.playerPapyrusPath=l.waitingForFurniture=false;l.package={};
            SetStatus(l,status);return true;
        }
        const auto weapon=static_cast<unsigned>(actor->AsActorState()->GetWeaponState());
        if(l.moving&&ours){
            // R45B2G: explicit STOP must retire the owned, MustComplete Travel
            // before committing an idle package. Never cancel a foreign owner.
            actor->EndInterruptPackage(false);
            if(l.package.Matches(CapturePackage(actor))){
                l.restoring=l.idleAfterRestore=false;l.nextRestore={};
                SetStatus(l,"STOP PENDING - NATIVE PACKAGE RETIRE");return false;
            }
        }
        if(!ours||l.moving)actor->InitiateDoNothingPackage();
        const auto actual=CapturePackage(actor);
        if(!DoNothing(actor)||!actual.package){SetStatus(l,"IDLE PACKAGE DID NOT COMMIT");return false;}
        l.owned=true;l.moving=l.restoring=l.playerControl=false;l.package=actual;l.watch={};
        SetStatus(l,status);
        spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} command=IDLE committed=1 package={:X} packageData={:X} runOnce={} weaponBefore={} weaponAfter={} combatRetained={}",
            l.id,actual.package,actual.data,actual.runOnce,weapon,static_cast<unsigned>(actor->AsActorState()->GetWeaponState()),actor->IsInCombat());
        return true;
    }
    void ActorBehaviorRuntime::Idle(std::uint64_t identity) noexcept
    {
        RE::Actor* actor{};if(!CurrentCommand(identity,actor))return;
        if(const auto* reason=Access(actor,true)){Bump(reason);return;}
        if(auto* l=Settings(actor)){
            if(!l->interaction.NativeFurniture()&&static_cast<unsigned>(actor->GetSitSleepState())!=0U){Bump("ACTOR POSTURE NOT READY");return;}
            if(!l->interaction.NativeFurniture())l->interaction.Cancel();
            (void)EnterIdle(*l,actor,"IDLE CONFIRMED");
        }
    }
    void ActorBehaviorRuntime::Stop(std::uint64_t identity) noexcept
    {Idle(identity);}
    void ActorBehaviorRuntime::Move(std::uint64_t identity,std::uint32_t gait) noexcept
    {
        RE::Actor* actor{};if(gait>2||!CurrentCommand(identity,actor))return;
        if(auto* l=Settings(actor)){
            l->gait=static_cast<ActorMovementPolicy::Gait>(gait);++revision_;
            spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} command=MOVE_REQUEST gait={} target={:08X} directButton=1",l->id,GaitLabel(l->gait),l->destination);
            SetStatus(*l,"MOVEMENT SELECTED - PRESS START TRAVEL");
        }
    }
    void ActorBehaviorRuntime::SetAllowSneaking(std::uint64_t identity,bool enabled) noexcept
    {
        RE::Actor* actor{};if(!CurrentCommand(identity,actor))return;
        if(auto* l=Settings(actor)){
            l->allowSneaking=enabled;
            SetStatus(*l,enabled?"SNEAKING ALLOWED - PRESS START TRAVEL":"NORMAL TRAVEL - PRESS START TRAVEL");
            spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} travel=ALLOW_SNEAKING enabled={}",l->id,enabled);
        }
    }
    bool ActorBehaviorRuntime::BindDestination(Lease& l,RE::TESObjectREFR* ref) noexcept
    {
        auto actor=l.handle.get();
        if(!ref||ref==actor.get()||!ref->GetBaseObject()||!SameWorld(actor.get(),ref)||!Finite(ref->GetPosition()))return false;
        l.destination=ref->GetFormID();l.destinationBase=ref->GetBaseObject()->GetFormID();
        l.destinationAddress=reinterpret_cast<std::uintptr_t>(ref);l.destinationHandle=ref->GetHandle();
        if(!DestinationLive(l,ref)){l.destination=0;l.destinationHandle={};return false;}
        pickIdentity_=0;SetStatus(l,"DESTINATION READY - CLICK WALK / RUN / SPRINT");++revision_;
        spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} destination=SELECTED target={:08X} kind={} movingTargetUnchanged={}",l.id,l.destination,l.destinationKind,l.moving);
        return true;
    }
    void ActorBehaviorRuntime::CreateDestination(std::uint64_t identity) noexcept
    {
        RE::Actor* actor{};if(!CurrentCommand(identity,actor))return;
        auto* l=Settings(actor);if(!l)return;
        l->destinationKind=1;destinationFirst_=0;
        auto& markers=WorldMarkerRuntime::GetSingleton();markers.SetDestinationView(true,false);
        const auto handle=markers.CreateDestination();auto ref=handle.get();
        if(!ref){Bump(markers.Snapshot().status);spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} destination=CREATE_REJECT reason={}",l->id,status_);return;}
        if(!BindDestination(*l,ref.get()))Bump("MARKER CREATED OUTSIDE ACTOR'S WORLD");
        RefreshDestinations();
    }
    void ActorBehaviorRuntime::SetDestinationKind(std::uint64_t identity,std::uint32_t kind) noexcept
    {
        RE::Actor* actor{};        if(kind>4||!CurrentCommand(identity,actor))return;
        if(auto* l=Settings(actor)){
            // Switching list categories is navigation, not a request to delete the current destination.
            if(l->destinationKind!=kind)pickIdentity_=0;
            l->destinationKind=kind;destinationFirst_=0;RefreshDestinations();
            Bump(kind==0?"DESTINATION: ACTOR / PLAYER":kind==1?"DESTINATION: MARKER":
                kind==2?"DESTINATION: FURNITURE":kind==3?"DESTINATION: DOOR":"DESTINATION: ACTIVATOR");
        }
    }
    void ActorBehaviorRuntime::SelectDestination(std::uint64_t identity,std::uint64_t token) noexcept
    {
        RE::Actor* actor{};if(!CurrentCommand(identity,actor))return;
        if(static_cast<std::uint32_t>(token>>32U)!=destinationGeneration_){Bump("DESTINATION LIST CHANGED - SELECT AGAIN");return;}
        const auto id=static_cast<std::uint32_t>(token);
        for(std::uint32_t i=0;i<destinationCount_;++i)if(destinations_[i].id==id){
            auto held=destinations_[i].handle.get();auto* l=Settings(actor);
            if(l&&held&&reinterpret_cast<std::uintptr_t>(held.get())==destinations_[i].address)(void)BindDestination(*l,held.get());
            return;
        }
        Bump("DESTINATION UNAVAILABLE");
    }
    void ActorBehaviorRuntime::ScrollDestinations(std::uint64_t identity,bool forward) noexcept
    {
        RE::Actor* actor{};if(!CurrentCommand(identity,actor))return;
        const auto max=destinationCount_>ActorBehaviorSnapshot::kRows?destinationCount_-static_cast<std::uint32_t>(ActorBehaviorSnapshot::kRows):0U;
        destinationFirst_=forward?std::min(destinationFirst_+1,max):(destinationFirst_?destinationFirst_-1:0);++revision_;
    }
    bool ActorBehaviorRuntime::ArmDestinationPick(std::uint64_t identity) noexcept
    {
        RE::Actor* actor{};if(!CurrentCommand(identity,actor))return false;
        auto* l=Settings(actor);if(!l)return false;
        WorldMarkerRuntime::GetSingleton().SetDestinationView(l->destinationKind==1,l->destinationKind==1);
        pickIdentity_=identity;Bump("CLICK A DESTINATION IN VIEWPORT");return true;
    }
    bool ActorBehaviorRuntime::PickDestination(float x,float y) noexcept
    {
        RE::Actor* actor{};if(!pickIdentity_||!CurrentCommand(pickIdentity_,actor)){pickIdentity_=0;return true;}
        auto* l=Settings(actor);if(!l)return true;
        const auto id=l->destinationKind==0?Focus::FocusResolver::GetSingleton().PickActorFormIdAtNormalized(x,y):
            l->destinationKind==1?GeneralWorldEditorRuntime::GetSingleton().PickMarkerFormIdAtNormalized(x,y):
            GeneralWorldEditorRuntime::GetSingleton().PickTravelFormIdAtNormalized(x,y,l->destinationKind);
        auto* ref=id?RE::TESForm::LookupByID<RE::TESObjectREFR>(id):nullptr;
        if(!ref||ref==actor||!ref->GetBaseObject()||!SameWorld(actor,ref)){Bump("TARGET PICK MISS: RETRY");return false;}
        if(!BindDestination(*l,ref)){Bump("DESTINATION UNAVAILABLE");return false;}
        RefreshDestinations();return true;
    }
    void ActorBehaviorRuntime::Go(std::uint64_t identity) noexcept
    {StartJourney(identity,false);}
    void ActorBehaviorRuntime::Interact(std::uint64_t identity) noexcept
    {StartJourney(identity,true);}
    void ActorBehaviorRuntime::StartJourney(std::uint64_t identity,bool interact) noexcept
    {
        RE::Actor* actor{};if(!CurrentCommand(identity,actor))return;
        auto* l=Settings(actor);if(!l)return;
        Navigation::Goal nextGoal{};
        const auto reject=[&](const char* reason){
            Navigation::Release(nextGoal);
            SetStatus(*l,reason);spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} command=GO result=REJECT gait={} target={:08X} reason={}",l->id,GaitLabel(l->gait),l->destination,reason);
        };
        if(const auto* reason=Access(actor,true)){reject(reason);return;}
        auto* ui=RE::UI::GetSingleton();
        if(WorldTimeLeaseManager::GetSingleton().Paused()||(ui&&ui->GameIsPaused())){reject("WORLD PAUSED - RESUME BEFORE MOVING");return;}
        auto target=l->destinationHandle.get();
        if(!DestinationLive(*l,target.get())||!SameWorld(actor,target.get())||l->destination==actor_){reject(l->destination?"DESTINATION UNAVAILABLE":"CHOOSE A DESTINATION FIRST");return;}
        if(l->restoring){reject("WAIT FOR RESTORE AI");return;}
        if(l->interaction.NativeFurniture()||l->interaction.phase==Interaction::Phase::Sent){reject("INTERACTION ACTIVE - STOP OR RESTORE AI FIRST");return;}
        const auto interactionKind=interact?Skyrim::ActorInteractionBridge::Classify(target.get()):Interaction::Kind::None;
        if(interact){
            if(const auto* reason=Skyrim::ActorInteractionBridge::Reject(target.get())){reject(reason);return;}
            if(static_cast<unsigned>(actor->GetSitSleepState())!=0U){reject("STAND UP BEFORE INTERACTING");return;}
        }
        const auto alreadyHorizontal=Horizontal(actor->GetPosition(),target->GetPosition());
        const auto alreadyHeight=actor->GetPosition().z-target->GetPosition().z;
        if(!interact&&ActorMovementPolicy::SkipRedundantPlayerPath(actor->IsPlayerRef(),l->moving,
                alreadyHorizontal,alreadyHeight,target->As<RE::Actor>()!=nullptr)){
            SetStatus(*l,"ALREADY AT DESTINATION - NO TRAVEL NEEDED");
            spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} command=GO result=ALREADY_AT_DESTINATION target={:08X} distance={:.2f} height={:.2f} vmCalls=0 newJourney=0",
                l->id,l->destination,alreadyHorizontal,alreadyHeight);
            return;
        }
        if(ActorMovementPolicy::SameActivePlayerPath(actor->IsPlayerRef(),l->moving,l->playerPapyrusPath,
                l->activeDestination==l->destination,l->runningGait==l->gait)&&
                ((!interact&&!l->navigation.markerId)||(interact&&interactionKind!=Interaction::Kind::Activator&&interactionKind!=Interaction::Kind::Furniture)||
                 (interact&&(interactionKind==Interaction::Kind::Activator||interactionKind==Interaction::Kind::Furniture)&&l->interaction.phase==Interaction::Phase::Approach&&Navigation::Live(target.get(),l->navigation)))){
            if(interact)l->interaction.Arm(interactionKind);else l->interaction.Cancel();
            SetStatus(*l,interact?"APPROACHING / INTERACTION ARMED":"ALREADY TRAVELING - SAME TARGET AND GAIT");
            spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} command=GO result=ALREADY_TRAVELING target={:08X} gait={} vmCalls=0",
                l->id,l->destination,GaitLabel(l->gait));
            return;
        }
        const auto before=CapturePackage(actor);const bool ours=OwnsPackage(*l,actor);
        if((before.runOnce||DoNothing(actor))&&!ours&&!l->playerControl){reject("ACTOR HAS A TEMPORARY PACKAGE");return;}
        if(actor->IsPlayerRef()&&PlayerAI(actor)&&!l->playerAIOwned){reject("PLAYER AI CONTROLLED EXTERNALLY");return;}
        if(actor->AsActorState()->IsSneaking()&&!l->allowSneaking){reject("ACTOR IS SNEAKING - ENABLE ALLOW SNEAKING");return;}
        if(l->gait==ActorMovementPolicy::Gait::Sprint&&actor->AsActorState()->IsSneaking()){reject("SPRINT REQUIRES STANDING");return;}
        // NPC UseItemAt owns its approach. Player activation assumes vanilla
        // activation reach and aligns immediately, so walk to its entry first.
        if(interact&&interactionKind==Interaction::Kind::Furniture){
            if(!actor->IsPlayerRef()){
                l->activeDestination=l->destination;l->activeDestinationBase=l->destinationBase;
                l->activeDestinationAddress=l->destinationAddress;l->activeDestinationHandle=l->destinationHandle;
                l->runningGait=l->gait;l->interaction.Arm(interactionKind);
                PerformInteraction(*l,actor,target.get());return;
            }
            if(!Skyrim::ActorInteractionBridge::PlayerFurnitureBridgeReady()){reject("PLAYER FURNITURE BRIDGE UNAVAILABLE");return;}
            const char* reason{};
            if(!Navigation::PrepareFurniture(actor,target.get(),nextGoal,reason)){reject(reason);return;}
        }
        if(interact&&interactionKind==Interaction::Kind::Activator){
            const char* reason{};
            if(!Navigation::Prepare(actor,target.get(),nextGoal,reason)){
                // An elevated activator may be on a navigable upper floor.
                // Stage with the native reference path first; do not grant
                // reach or activation on the raw origin.
                if(!actor->IsPlayerRef()||!reason||
                    std::strcmp(reason,"NO REACHABLE GROUND BESIDE OBJECT")!=0||
                    !Navigation::PrepareElevatedStage(actor,target.get(),nextGoal,reason)){
                    reject(reason);return;
                }
            }
        }
        const bool objectReached=interact&&((interactionKind==Interaction::Kind::Activator||interactionKind==Interaction::Kind::Furniture)?
            Navigation::InReach(actor,target.get(),nextGoal):Interaction::InReach(interactionKind,alreadyHorizontal,alreadyHeight));
        if(objectReached){
            l->interaction.Cancel();
            l->activeDestination=l->destination;l->activeDestinationBase=l->destinationBase;
            l->activeDestinationAddress=l->destinationAddress;l->activeDestinationHandle=l->destinationHandle;
            l->runningGait=l->gait;l->interaction.Arm(interactionKind);
            PerformInteraction(*l,actor,target.get(),&nextGoal);Navigation::Release(nextGoal);return;
        }
        if(!ActorPlacementRuntime::GetSingleton().BeginBehaviorMovement(actor)){reject("PLACEMENT HANDOFF FAILED");return;}
        // A successfully accepted new journey is a fresh ownership epoch,
        // not a continuation of a prior load-door cell crossing.
        l->loadDoorCellCrossed=false;l->loadDoorDestinationCell=0U;
        if(!l->owned||l->playerControl)l->nativeBaseline=before;
        const auto weapon=static_cast<unsigned>(actor->AsActorState()->GetWeaponState());
        const bool playerAIWasOwned=l->playerAIOwned;
        l->interaction.Cancel(); // Retarget/Travel cancels the old arrival action before any path writer.
        if(l->sprintRequested){Skyrim::ActorTravelBridge::EndSprint(actor);l->sprintRequested=false;}
        if(actor->IsPlayerRef()&&!l->playerAIOwned){RE::PlayerCharacter::GetSingleton()->SetAIDriven(true);l->playerAIOwned=true;}
        const bool previousForceRun=l->playerForceRunAuthored;
        if(actor->IsPlayerRef())ApplyPlayerGait(*l,actor,l->gait);
        // R45B2F: StopMoving is an explicit STOP/RESTORE operation, not a
        // prerequisite for starting native Travel. Do not suppress locomotion.
        // R45B2G: retire Cinema's prior package before retargeting; a fresh
        // START is one Travel, not a nested chain of native interrupt packages.
        if(l->moving&&ours){
            if(l->playerPapyrusPath){
                Skyrim::ActorTravelBridge::InvalidatePlayerPathReply();
                if(interact&&interactionKind==Interaction::Kind::Furniture){
                    if(!Skyrim::ActorInteractionBridge::RetirePlayerApproach(actor)){reject("FURNITURE PATH HANDOFF UNAVAILABLE");return;}
                }else actor->StopMoving(1.0F);
            }else actor->EndInterruptPackage(false);
            if(!l->playerPapyrusPath&&l->package.Matches(CapturePackage(actor))){
                reject("PREVIOUS TRAVEL STILL ACTIVE - RETRY START");
                return;
            }
        }
        Navigation::Release(l->navigation);l->navigation=nextGoal;nextGoal={};
        auto navTarget=l->navigation.marker.get();auto* pathTarget=l->navigation.markerId?navTarget.get():target.get();
        if(!pathTarget){reject("INTERACTION GOAL REMOVED");Navigation::Release(l->navigation);return;}
        const bool usePlayerPath=actor->IsPlayerRef();
        if(!(usePlayerPath?Skyrim::ActorTravelBridge::StartPlayerPath(actor,pathTarget,l->gait):
             Skyrim::ActorTravelBridge::Start(actor,pathTarget,l->gait,l->allowSneaking))){
            const auto actual=CapturePackage(actor);
            // No callback is queued and no guessed package pointer is written.
            if(l->playerForceRunOwned){
                if(l->moving&&playerAIWasOwned){
                    actor->AsActorState()->actorState2.forceRun=previousForceRun;
                    l->playerForceRunAuthored=previousForceRun;
                }else RestorePlayerGait(*l,actor);
            }
            if(l->playerAIOwned&&(!playerAIWasOwned||!before.Matches(actual))){RE::PlayerCharacter::GetSingleton()->SetAIDriven(false);l->playerAIOwned=false;}
            if(!before.Matches(actual)){l->owned=l->moving=l->playerControl=false;l->package={};}
            if(!l->moving)ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);
            Navigation::Release(l->navigation);reject("TRAVEL PACKAGE DID NOT COMMIT");return;
        }
        l->package=CapturePackage(actor);l->playerPapyrusPath=usePlayerPath;
        l->playerPathTicket=usePlayerPath?Skyrim::ActorTravelBridge::GetPlayerPathReply().ticket:0;
        l->waitingForFurniture=!usePlayerPath&&static_cast<unsigned>(actor->GetSitSleepState())!=0U;
        l->owned=l->moving=true;l->playerControl=l->restoring=false;
        if(interact)l->interaction.Arm(interactionKind);
        if(interact)spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=APPROACH kind={} proxy={:08X}",l->id,l->destination,static_cast<unsigned>(interactionKind),l->navigation.markerId);
        l->activeDestination=l->destination;l->activeDestinationBase=l->destinationBase;
        l->activeDestinationAddress=l->destinationAddress;l->activeDestinationHandle=l->destinationHandle;
        l->runningGait=l->gait;l->lastPosition=actor->GetPosition();l->watch={};l->sampleClock=0;l->nextMovementReport={};l->nextGaitReport={};l->activatorReplans=l->doorPathRetries=l->transientPathRetries=0;
        l->doorRetryAt=l->transientPathRetryAt={};pickIdentity_=0;
        SetStatus(*l,interact?"APPROACHING / INTERACTION ARMED":l->waitingForFurniture?"LEAVING FURNITURE / PATH REQUESTED":"PATH REQUESTED");++revision_;
        spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} command=GO gait={} target={:08X} package={:X} packageData={:X} runOnce={} transport={} navmesh=1 weaponBefore={} weaponAfter={} playerAIOwned={}",
            l->id,GaitLabel(l->runningGait),l->destination,l->package.package,l->package.data,l->package.runOnce,usePlayerPath?"PAPYRUS_PATH_TO_REFERENCE":"NATIVE_TRAVEL",weapon,
            static_cast<unsigned>(actor->AsActorState()->GetWeaponState()),l->playerAIOwned);
    }
    void ActorBehaviorRuntime::HandoffInteraction(Lease& l,RE::Actor* actor,const char* status) noexcept
    {
        // A provider/package takeover only retires our tracking. Never end its
        // package, turn off foreign Player AI or restore a stale transform.
        ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);
        RestorePlayerGait(l,actor);ReleaseApproach(l);ReleaseActivation(l);l.interaction.Cancel();l.playerFurniture={};
        l.owned=l.moving=l.restoring=l.playerControl=l.playerAIOwned=l.sprintRequested=l.idleAfterRestore=false;
        l.package={};SetStatus(l,status);
        spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=HANDOFF reason={} foreignPackagePreserved=1",l.id,l.activeDestination,status);
    }
    void ActorBehaviorRuntime::PerformInteraction(Lease& l,RE::Actor* actor,RE::TESObjectREFR* target,const Navigation::Goal* prepared) noexcept
    {
        const auto kind=l.interaction.kind;
        if(l.interaction.phase!=Interaction::Phase::Approach||!DestinationLive(l,target,true)||!SameWorld(actor,target))return;
        if(const auto* reason=Skyrim::ActorInteractionBridge::Reject(target)){
            l.interaction.Cancel();(void)EnterIdle(l,actor,reason);return;
        }
        if(kind==Interaction::Kind::Furniture){
            const auto& approach=prepared?*prepared:l.navigation;
            if(actor->IsPlayerRef()&&(!approach.furniture||!Navigation::InReach(actor,target,approach))){
                l.interaction.Cancel();(void)EnterIdle(l,actor,"FURNITURE ENTRY NOT REACHED");return;
            }
            if(actor->IsPlayerRef())spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=FURNITURE_ENTRY_REACHED marker={} distance={:.2f} position=({:.2f},{:.2f},{:.2f})",l.id,l.activeDestination,approach.furnitureMarker,actor->GetPosition().GetDistance(approach.furnitureEntry),actor->GetPositionX(),actor->GetPositionY(),actor->GetPositionZ());
            const auto before=CapturePackage(actor);const bool ours=OwnsPackage(l,actor);
            const bool nativeReturn=l.moving&&before.process==l.nativeBaseline.process&&before.package==l.nativeBaseline.package&&!before.runOnce;
            if((PlayerAI(actor)&&!l.playerAIOwned)||
               (l.owned&&!l.playerControl&&!ours&&!nativeReturn)||
               (!l.owned&&(before.runOnce||DoNothing(actor)))){
                l.interaction.Cancel();SetStatus(l,"FURNITURE HANDOFF OWNERSHIP CHANGED");return;
            }
            // Keep the original native baseline when replacing our own journey.
            // Never call EnterIdle here: native StopMoving(float) submits a new
            // request at the current position, which can outlive this call and
            // collide with the freshly created furniture positioning request.
            const auto baseline=l.owned&&!l.playerControl?l.nativeBaseline:before;
            if(l.playerPapyrusPath&&l.moving&&ours){
                Skyrim::ActorTravelBridge::InvalidatePlayerPathReply();
                if(!Skyrim::ActorInteractionBridge::RetirePlayerApproach(actor)){
                    l.interaction.Cancel();SetStatus(l,"FURNITURE PATH HANDOFF UNAVAILABLE");return;
                }
            }
            if(l.sprintRequested){Skyrim::ActorTravelBridge::EndSprint(actor);l.sprintRequested=false;}
            RestorePlayerGait(l,actor);ReleaseApproach(l);
            if(l.playerAIOwned){RE::PlayerCharacter::GetSingleton()->SetAIDriven(false);l.playerAIOwned=false;}
            l.playerPapyrusPath=l.waitingForFurniture=false;l.playerPathTicket=0;
            l.interactionBaseline=baseline;
        }else if(!EnterIdle(l,actor,"INTERACTION APPROACH STOPPED")){
            l.interaction.Cancel();return;
        }
        l.interaction.Arm(kind);
        if(!l.interaction.TakeActivation())return;
        const auto now=std::chrono::steady_clock::now();
        if(kind!=Interaction::Kind::Furniture){
            ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);
            l.interaction.phase=Interaction::Phase::Sent;l.interactionDeadline=now+std::chrono::seconds(2);
            ReleaseActivation(l);
            l.activationTicket=Skyrim::ActorInteractionBridge::BeginActivationEvidence(actor,target);
            l.loadDoorCellCrossed=false;l.loadDoorDestinationCell=0U;
            l.nativeLoadDoor=kind==Interaction::Kind::Door&&
                Skyrim::ActorInteractionBridge::HasLinkedTeleportDoor(target);
            l.activationStartCell=actor->GetParentCell()?actor->GetParentCell()->GetFormID():0U;
            nativeInteractionIssued_|=actor->IsPlayerRef();
            const bool nativeResult=Skyrim::ActorInteractionBridge::Activate(actor,target);
            l.nativeActivationAccepted=nativeResult;
            const auto receipt=Skyrim::ActorInteractionBridge::ReadActivationEvidence(l.activationTicket);
            SetStatus(l,!nativeResult?"ENGINE REFUSED ACTIVATION / VERIFYING NATIVE EVENT":
                kind==Interaction::Kind::Door?"DOOR ACTIVATION SENT / VERIFYING":"OBJECT ACTIVATION SENT / VERIFYING");
            spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=ACTIVATE_ONCE kind={} targetBase={:08X} nativeResult={} observer={} immediateActivateEvent={} immediateOpenEvent={} immediateCloseEvent={} loadDoor={} actorCellBefore={:08X} completion=NOT_ASSUMED retries=0 defaultProcessingOnly=0",l.id,l.activeDestination,static_cast<unsigned>(kind),target->GetBaseObject()?target->GetBaseObject()->GetFormID():0U,nativeResult,l.activationTicket!=0,receipt.observed,receipt.opened,receipt.closed,l.nativeLoadDoor,l.activationStartCell);
            return;
        }
        if(!ActorPlacementRuntime::GetSingleton().BeginBehaviorMovement(actor)){
            l.interaction.Cancel();SetStatus(l,"PLACEMENT HANDOFF FAILED");return;
        }
        if(actor->IsPlayerRef()&&PlayerAI(actor)&&!l.playerAIOwned){l.interaction.Cancel();SetStatus(l,"PLAYER AI CONTROLLED EXTERNALLY");return;}
        Skyrim::ActorInteractionBridge::CapturePlayerFurniture(actor,l.playerFurniture);
        nativeInteractionIssued_|=actor->IsPlayerRef();
        const bool nativeResult=Skyrim::ActorInteractionBridge::UseFurniture(actor,target,l.runningGait);
        Skyrim::ActorInteractionBridge::RecordPlayerFurnitureWrite(actor,l.playerFurniture,true);
        if(!nativeResult){
            if(!l.interactionBaseline.Matches(CapturePackage(actor))){
                HandoffInteraction(l,actor,"FURNITURE ACTIVATION HANDED TO ANOTHER OWNER");return;
            }
            Skyrim::ActorInteractionBridge::RestorePlayerFurniture(actor,l.playerFurniture);
            l.interaction.Cancel();(void)EnterIdle(l,actor,"FURNITURE REQUEST REFUSED");return;
        }
        l.package=CapturePackage(actor);l.owned=l.moving=true;l.playerControl=l.restoring=l.playerPapyrusPath=false;
        // The native package now owns the full approach, including a detour on
        // the navmesh; its timeout must include travel, not just the sit animation.
        l.nativeBaseline=l.interactionBaseline;
        l.playerPathTicket=0;l.interactionDeadline=now+std::chrono::seconds(180);l.entryNeutralSince={};l.watch={};
        SetStatus(l,"APPROACHING FURNITURE / NATIVE ENTRY");
        spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=FURNITURE_REQUESTED nativeResult={} package={:X} runOnce={} playerAIOwned={} confirmation=OCCUPIED_REFERENCE_AND_SIT_SLEEP_STATE retries=0",l.id,l.activeDestination,nativeResult,l.package.package,l.package.runOnce,l.playerAIOwned);
    }
    void ActorBehaviorRuntime::AdvanceFurniture(Lease& l,RE::Actor* actor,bool paused) noexcept
    {
        const auto now=std::chrono::steady_clock::now();
        if(const auto* reason=Access(actor,true)){HandoffInteraction(l,actor,reason);return;}
        const auto owner=FurnitureOwnership(l,actor);
        if(owner==Interaction::FurnitureOwner::Foreign){HandoffInteraction(l,actor,"INTERACTION OWNERSHIP CHANGED");return;}
        const auto actual=CapturePackage(actor);
        if(owner==Interaction::FurnitureOwner::PrivatePackage)l.package=actual; // native lazily allocated package data
        auto target=l.activeDestinationHandle.get();
        if(!DestinationLive(l,target.get(),true)||!SameWorld(actor,target.get())){
            l.idleAfterRestore=true;(void)Restore(l,false);SetStatus(l,"FURNITURE TARGET UNAVAILABLE");return;
        }
        ActorPlacementRuntime::GetSingleton().ObserveBehaviorMovement(actor);
        if(paused){l.interactionDeadline=now+std::chrono::seconds(180);l.entryNeutralSince={};SetStatus(l,"WORLD PAUSED / FURNITURE");return;}
        auto occupied=actor->GetOccupiedFurniture().get();const bool same=occupied.get()==target.get();
        const auto posture=static_cast<unsigned>(actor->GetSitSleepState());
        const auto action=Interaction::ObservePending(owner,same,posture,now>=l.interactionDeadline);
        if(actor->IsPlayerRef()&&l.interaction.phase==Interaction::Phase::Pending){
            const auto& flags=RE::PlayerCharacter::GetSingleton()->GetPlayerRuntimeData().playerFlags;
            const bool neutral=Interaction::NeutralPlayerEntry(owner==Interaction::FurnitureOwner::NativeBaseline,
                posture,static_cast<bool>(occupied),flags.aiControlledToPos,flags.aiControlledFromPos);
            if(!neutral)l.entryNeutralSince={};
            else if(l.entryNeutralSince==std::chrono::steady_clock::time_point{})l.entryNeutralSince=now;
            const float neutralSeconds=neutral?std::chrono::duration<float>(now-l.entryNeutralSince).count():0.0F;
            if(Interaction::PlayerEntryEnded(neutral,neutralSeconds)){
                spdlog::warn("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=FURNITURE_ENTRY_ENDED posture={} occupied={:08X} neutralSeconds={:.3f} retries=0",l.id,l.activeDestination,posture,occupied?occupied->GetFormID():0,neutralSeconds);
                l.idleAfterRestore=true;(void)Restore(l,false);SetStatus(l,"FURNITURE ENTRY ENDED / IDLE");return;
            }
        }
        if(action==Interaction::PendingAction::Confirm){
            if(l.interaction.phase!=Interaction::Phase::Using){
                l.interaction.phase=Interaction::Phase::Using;++revision_;
                Skyrim::ActorInteractionBridge::ConfirmPlayerFurnitureEntry(actor,l.playerFurniture);
                spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=FURNITURE_CONFIRMED posture={} occupied={:08X}",l.id,l.activeDestination,posture,occupied->GetFormID());
            }
            SetStatus(l,posture==7U?"USING BED / SLEEP CONFIRMED":"USING FURNITURE / SIT CONFIRMED");return;
        }
        if(l.interaction.phase==Interaction::Phase::Using){
            if(!same&&posture==0U){(void)Restore(l,false);SetStatus(l,"FURNITURE USE ENDED / NATIVE AI");}
            else SetStatus(l,"FURNITURE TRANSITION / STOP TO GET UP");
            return;
        }
        if(now>=l.nextMovementReport){
            spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=FURNITURE_PENDING owner={} livePackage={:X} packageData={:X} posture={} occupied={:08X} playerNativeDriver={} deadlineExpired={} originDistance={:.2f} position=({:.2f},{:.2f},{:.2f})",l.id,l.activeDestination,static_cast<unsigned>(owner),actual.package,actual.data,posture,occupied?occupied->GetFormID():0,l.playerFurniture.active,action==Interaction::PendingAction::Timeout,actor->GetPosition().GetDistance(target->GetPosition()),actor->GetPositionX(),actor->GetPositionY(),actor->GetPositionZ());
            l.nextMovementReport=now+std::chrono::seconds(1);
        }
        if(action==Interaction::PendingAction::Timeout){
            spdlog::warn("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=FURNITURE_NOT_CONFIRMED posture={} retries=0",l.id,l.activeDestination,posture);
            l.idleAfterRestore=true;(void)Restore(l,false);SetStatus(l,"FURNITURE USE NOT CONFIRMED / STOPPING");
        }
    }
    void ActorBehaviorRuntime::AdvanceMovement(float dt) noexcept
    {
        if(!active_)return;
        auto* ui=RE::UI::GetSingleton();const bool paused=WorldTimeLeaseManager::GetSingleton().Paused()||(ui&&ui->GameIsPaused());
        for(auto& l:leases_)if(l.used&&l.owned&&l.moving&&!l.restoring){
            auto held=l.handle.get();auto* actor=held.get();if(!IdentityLive(l,actor)){ReleaseApproach(l);l={};++revision_;continue;}
            if(l.interaction.NativeFurniture()){AdvanceFurniture(l,actor,paused);continue;}
            const auto actual=CapturePackage(actor);
            const bool nativeReturn=!l.playerPapyrusPath&&actual.process==l.nativeBaseline.process&&actual.package==l.nativeBaseline.package&&!actual.runOnce;
            if(!OwnsPackage(l,actor)&&!nativeReturn){
                if(l.playerPapyrusPath)Skyrim::ActorTravelBridge::InvalidatePlayerPathReply();
                ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);

                RestorePlayerGait(l,actor);
                SetStatus(l,"BEHAVIOR OWNERSHIP CHANGED");l.interaction.Cancel();l.owned=l.moving=l.playerAIOwned=l.sprintRequested=false;l.package={};
                ReleaseApproach(l);
                // A foreign package or process is a handoff, never EndInterrupt on it.
                spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} movement=HANDOFF foreignPackagePreserved=1 playerAIWrite=0",l.id);continue;
            }
            if(l.waitingForFurniture&&static_cast<unsigned>(actor->GetSitSleepState())==0U){
                l.waitingForFurniture=false;
                spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} travel=FURNITURE_EXIT_CONFIRMED target={:08X}",l.id,l.activeDestination);
            }
            if(const auto* reason=Access(actor,l.waitingForFurniture)){(void)Restore(l,false);SetStatus(l,reason);continue;}
            if(actor->extraList.GetByType<RE::ExtraRefrPath>()||ActorPlacementRuntime::GetSingleton().OwnsMovementHold(l.id)){
                (void)EnterIdle(l,actor,"PLACEMENT TOOK MOVEMENT");continue;
            }
            auto target=l.activeDestinationHandle.get();auto* ref=target.get();
            if(!DestinationLive(l,ref,true)||!SameWorld(actor,ref)){(void)EnterIdle(l,actor,"TARGET REMOVED / IDLE");continue;}
            if(l.navigation.markerId&&!Navigation::Live(ref,l.navigation)){(void)EnterIdle(l,actor,"INTERACTION OBJECT / GOAL CHANGED");continue;}
            const auto position=actor->GetPosition(),goal=l.navigation.markerId?l.navigation.ground:ref->GetPosition();
            if(!Finite(position)){(void)EnterIdle(l,actor,"ACTOR POSITION UNAVAILABLE");continue;}
            ActorPlacementRuntime::GetSingleton().ObserveBehaviorMovement(actor);
            const auto now=std::chrono::steady_clock::now();
            if(!l.watch.confirmed&&now>=l.nextMovementReport){
                const auto* package=actor->GetCurrentPackage();
                spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} movement=WAITING gait={} target={:08X} position=({:.2f},{:.2f},{:.2f}) distance={:.2f} height={:.2f} procedure={} life={} walking={} running={} sprinting={} paused={} multiplier={:.3f} elapsed={:.2f}",
                    l.id,GaitLabel(l.runningGait),l.activeDestination,position.x,position.y,position.z,
                    Horizontal(position,goal),position.z-goal.z,package?static_cast<unsigned>(package->procedureType.get()):~0U,
                    static_cast<unsigned>(actor->GetLifeState()),actor->AsActorState()->IsWalking(),actor->IsRunning(),
                    actor->AsActorState()->IsSprinting(),paused,RE::BSTimer::QGlobalTimeMultiplier(),l.watch.elapsed);
                l.nextMovementReport=now+std::chrono::seconds(1);
            }
            if(paused){SetStatus(l,"WORLD PAUSED");continue;}
            if(l.interaction.phase==Interaction::Phase::Approach&&((l.interaction.kind==Interaction::Kind::Activator||l.interaction.kind==Interaction::Kind::Furniture)?
                    Navigation::InReach(actor,ref,l.navigation):Interaction::InReach(l.interaction.kind,Horizontal(position,goal),position.z-goal.z))){
                PerformInteraction(l,actor,ref);continue;
            }
            if(l.transientPathRetryAt!=std::chrono::steady_clock::time_point{}){
                if(now<l.transientPathRetryAt){
                    SetStatus(l,"PLAYER PATH RETRY PENDING");continue;
                }
                l.transientPathRetryAt={};
                // Re-evaluate identity/ownership/target every frame above.
                // Rebuild only the native path request, never ActivateRef or
                // Player position/AI flags. Match a manual second GO's path
                // retirement but retain its one-shot interaction intent.
                auto marker=l.navigation.marker.get();
                auto* retryTarget=l.navigation.markerId?marker.get():ref;
                const bool liveGoal=!l.navigation.markerId||
                    Navigation::Live(ref,l.navigation);
                if(!retryTarget||!liveGoal||!l.playerPapyrusPath||
                   !ActorMovementPolicy::MayRetryTransientPlayerPath(
                       actor->IsPlayerRef(),l.owned&&l.moving,true,
                       DestinationLive(l,ref,true)&&SameWorld(actor,ref),
                       l.interaction.kind==Interaction::Kind::None||
                       (l.interaction.kind==Interaction::Kind::Furniture&&
                        l.interaction.phase==Interaction::Phase::Approach),0U)&&l.transientPathRetries==1U){
                    (void)EnterIdle(l,actor,"PLAYER PATH RETRY CANCELLED / IDLE");
                    continue;
                }
                if(l.sprintRequested){
                    Skyrim::ActorTravelBridge::EndSprint(actor);
                    l.sprintRequested=false;
                }
                actor->StopMoving(1.0F);
                const bool queued=Skyrim::ActorTravelBridge::StartPlayerPath(
                    actor,retryTarget,l.runningGait);
                if(!queued){
                    spdlog::warn("M1_ACTOR_BEHAVIOR actor={:08X} travel=TRANSIENT_PATH_RETRY_REJECTED target={:08X} attempt=1 activated=0 actorTeleport=0",
                        l.id,l.activeDestination);
                    (void)EnterIdle(l,actor,"PLAYER PATH RETRY REJECTED / IDLE");continue;
                }
                l.playerPathTicket=Skyrim::ActorTravelBridge::GetPlayerPathReply().ticket;
                l.watch={};l.sampleClock=0.0F;l.lastPosition=position;
                l.nextMovementReport=l.nextGaitReport={};
                SetStatus(l,"PLAYER PATH RETRIED / NAVMESH");
                spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} travel=TRANSIENT_PATH_REQUEUED target={:08X} ticket={} attempt=1 gait={} interactionKind={} nativePath=1 actorTeleport=0 activationCalls=0",
                    l.id,l.activeDestination,l.playerPathTicket,
                    GaitLabel(l.runningGait),static_cast<unsigned>(l.interaction.kind));
                continue;
            }
            if(l.doorRetryAt!=std::chrono::steady_clock::time_point{}){
                if(now<l.doorRetryAt){SetStatus(l,"DOOR NAVMESH REPLAN PENDING");continue;}
                l.doorRetryAt={};
                if(!l.playerPapyrusPath||l.interaction.phase!=Interaction::Phase::Approach||
                    l.interaction.kind!=Interaction::Kind::Door||!Skyrim::ActorTravelBridge::StartPlayerPath(actor,ref,l.runningGait)){
                    (void)EnterIdle(l,actor,"DOOR NAVMESH REPLAN REJECTED / IDLE");continue;
                }
                l.playerPathTicket=Skyrim::ActorTravelBridge::GetPlayerPathReply().ticket;
                l.watch={};l.lastPosition=position;l.sampleClock=0;
                l.nextGaitReport=l.nextMovementReport={};
                SetStatus(l,"DOOR PATH RETRIED / NAVMESH");
                spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=DOOR_PATH_REQUEUED ticket={} attempts=1 activationCalls=0 teleport=0",
                    l.id,l.activeDestination,l.playerPathTicket);
                continue;
            }
            l.sampleClock+=std::isfinite(dt)?std::clamp(dt,0.0F,0.25F)*std::clamp(RE::BSTimer::QGlobalTimeMultiplier(),0.0F,10.0F):0.0F;
            if(l.sampleClock<0.1F)continue;
            const float displacement=position.GetDistance(l.lastPosition);
            const float rate=displacement/std::max(l.sampleClock,0.01F);
            auto* state=actor->AsActorState();
            if(!paused&&l.runningGait==ActorMovementPolicy::Gait::Sprint&&!l.sprintRequested&&displacement>0.5F){
                l.sprintRequested=Skyrim::ActorTravelBridge::RequestSprint(actor);
                if(!l.sprintRequested){(void)EnterIdle(l,actor,"SPRINT UNSUPPORTED / IDLE");continue;}
            }
            const bool actorTarget=ref->As<RE::Actor>()!=nullptr;
            const bool previouslyConfirmed=l.watch.confirmed;
            const auto result=nativeReturn&&ActorMovementPolicy::Arrived(Horizontal(position,goal),position.z-goal.z,actorTarget)?
                ActorMovementPolicy::Result::Arrived:l.watch.Observe(l.sampleClock,displacement,Horizontal(position,goal),position.z-goal.z,
                    actorTarget,l.runningGait,state->IsWalking(),actor->IsRunning(),state->IsSprinting(),false,l.playerPapyrusPath);
            if(!previouslyConfirmed&&l.watch.confirmed)spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} movement=CONFIRMED gait={} target={:08X} displacement={:.2f} distance={:.2f} walking={} running={} sprinting={}",
                l.id,GaitLabel(l.runningGait),l.activeDestination,displacement,Horizontal(position,goal),state->IsWalking(),actor->IsRunning(),state->IsSprinting());
            if(l.playerPapyrusPath&&displacement>0.5F&&now>=l.nextGaitReport){
                spdlog::info("M1_ACTOR_GAIT player=00000014 movement=MEASURED gait={} target={:08X} unitsPerSec={:.2f} nativeWalkSpeed={:.2f} nativeRunSpeed={:.2f} walking={} running={} sprinting={} forceRun={} gaitVerified={} runParametersApplied={}",
                    GaitLabel(l.runningGait),l.activeDestination,rate,actor->GetWalkSpeed(),actor->GetRunSpeed(),
                    state->IsWalking(),actor->IsRunning(),state->IsSprinting(),static_cast<bool>(state->actorState2.forceRun),
                    ActorMovementPolicy::NativeGaitMatches(l.runningGait,actor->IsRunning(),state->IsSprinting()),
                    Skyrim::ActorTravelBridge::PlayerRunParametersApplied(l.playerPathTicket));
                l.nextGaitReport=now+std::chrono::seconds(1);
            }
            l.sampleClock=0;
            l.lastPosition=position;
            if(l.navigation.elevatedStage&&l.interaction.phase==Interaction::Phase::Approach){
                const auto reply=Skyrim::ActorTravelBridge::GetPlayerPathReply();
                const bool stageCompleted=reply.ticket==l.playerPathTicket&&reply.completed;
                if(ActorInteractionGeometry::ShouldResolveStage(stageCompleted,
                        result==ActorMovementPolicy::Result::Arrived)){
                    Navigation::Goal resolved{};const char* reason{};
                    const bool contact=Navigation::Prepare(actor,ref,resolved,reason);
                    spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} navigation=ELEVATED_STAGE_RESULT ticket={} nativeReached={} contact={} actorZ={:.2f} targetZ={:.2f} activationCalls=0",
                        l.id,l.activeDestination,l.playerPathTicket,stageCompleted&&reply.reached,contact,
                        position.z,ref->GetPositionZ());
                    if(contact&&Navigation::InReach(actor,ref,resolved)){
                        PerformInteraction(l,actor,ref,&resolved);
                        Navigation::Release(resolved);continue;
                    }
                    auto candidate=resolved.marker.get();
                    if(contact&&candidate&&Skyrim::ActorTravelBridge::StartPlayerPath(actor,candidate.get(),l.runningGait)){
                        const auto next=Skyrim::ActorTravelBridge::GetPlayerPathReply().ticket;
                        Navigation::Release(l.navigation);l.navigation=resolved;resolved={};
                        l.playerPathTicket=next;l.watch={};l.sampleClock=0;l.lastPosition=position;
                        l.nextMovementReport=l.nextGaitReport={};
                        SetStatus(l,"ELEVATED FLOOR REACHED / APPROACHING OBJECT");
                        spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=ELEVATED_STAGE_RESOLVED ticket={} nextTicket={} actualReach=0 activateCalls=0",
                            l.id,l.activeDestination,reply.ticket,next);
                        continue;
                    }
                    Navigation::Release(resolved);
                    (void)EnterIdle(l,actor,"ELEVATED TARGET NOT REACHABLE / IDLE");continue;
                }
                if(result==ActorMovementPolicy::Result::Blocked||result==ActorMovementPolicy::Result::Unsupported){
                    (void)EnterIdle(l,actor,"ELEVATED NAVMESH PATH BLOCKED / IDLE");continue;
                }
            }
            if(l.playerPapyrusPath&&result!=ActorMovementPolicy::Result::Arrived){
                const auto reply=Skyrim::ActorTravelBridge::GetPlayerPathReply();
                if(reply.ticket==l.playerPathTicket&&reply.completed&&!reply.reached&&
                   !ActorMovementPolicy::Arrived(Horizontal(position,goal),position.z-goal.z,actorTarget,true)){
                    if(Interaction::MayRetryDoorPath(actor->IsPlayerRef(),
                        l.interaction.phase==Interaction::Phase::Approach&&l.interaction.kind==Interaction::Kind::Door,
                        true,l.navigation.markerId==0&&!l.navigation.elevatedStage,
                        DestinationLive(l,ref,true)&&SameWorld(actor,ref),l.doorPathRetries)){
                        ++l.doorPathRetries;
                        Skyrim::ActorTravelBridge::InvalidatePlayerPathReply();
                        l.doorRetryAt=now+std::chrono::milliseconds(750);
                        l.watch={};l.sampleClock=0;l.lastPosition=position;
                        l.nextMovementReport=l.nextGaitReport={};
                        SetStatus(l,"DOOR PATH FAILED / RETRY SCHEDULED");
                        spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=DOOR_PATH_RETRY_SCHEDULED failedTicket={} backoffMs=750 attempts=1 activationCalls=0 teleport=0",
                            l.id,l.activeDestination,reply.ticket);
                        continue;
                    }
                    if(ActorInteractionGeometry::MayReplanActivator(actor->IsPlayerRef(),
                        l.interaction.phase==Interaction::Phase::Approach&&l.interaction.kind==Interaction::Kind::Activator,
                        true,l.activatorReplans)&&l.navigation.markerId&&Navigation::Live(ref,l.navigation)){
                        ++l.activatorReplans; // at most one alternate native path; never repeat ActivateRef
                        Navigation::Goal alternative{};const char* reason{};
                        const auto excluded=l.navigation.ground;
                        if(Navigation::Prepare(actor,ref,alternative,reason,&excluded)){
                            if(Navigation::InReach(actor,ref,alternative)){
                                spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=ALTERNATE_SURFACE_REACHED previousTicket={} activation=ONCE",
                                    l.id,l.activeDestination,reply.ticket);
                                PerformInteraction(l,actor,ref,&alternative);
                                Navigation::Release(alternative);continue;
                            }
                            auto candidate=alternative.marker.get();
                            if(candidate&&Skyrim::ActorTravelBridge::StartPlayerPath(actor,candidate.get(),l.runningGait)){
                                const auto nextTicket=Skyrim::ActorTravelBridge::GetPlayerPathReply().ticket;
                                const auto previousGoal=l.navigation.ground;
                                Navigation::Release(l.navigation);l.navigation=alternative;alternative={};
                                l.playerPathTicket=nextTicket;l.lastPosition=position;l.watch={};l.sampleClock=0;
                                l.nextMovementReport=l.nextGaitReport={};
                                SetStatus(l,"REPLANNING ACTIVATOR APPROACH");
                                spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=REPLAN_NATIVE_PATH previousTicket={} nextTicket={} failedGoal=({:.2f},{:.2f},{:.2f}) newGoal=({:.2f},{:.2f},{:.2f}) attempt=1 activationCalls=0",
                                    l.id,l.activeDestination,reply.ticket,nextTicket,previousGoal.x,previousGoal.y,previousGoal.z,
                                    l.navigation.ground.x,l.navigation.ground.y,l.navigation.ground.z);
                                continue;
                            }
                            Navigation::Release(alternative);
                        }
                    }
                    // R45B3N: a false latent native result after useful motion
                    // is often transient while the navmesh settles. One bounded
                    // replay from the new Player position avoids a second GO
                    // click. All Door/Activator fallback paths remain separate.
                    const bool supportedIntent=l.interaction.kind==Interaction::Kind::None||
                        (l.interaction.kind==Interaction::Kind::Furniture&&
                         l.interaction.phase==Interaction::Phase::Approach);
                    if(ActorMovementPolicy::MayRetryTransientPlayerPath(
                        actor->IsPlayerRef(),l.owned&&l.moving&&l.playerPapyrusPath,
                        true,DestinationLive(l,ref,true)&&SameWorld(actor,ref)&&
                             (!l.navigation.markerId||Navigation::Live(ref,l.navigation))&&
                             !l.navigation.elevatedStage,
                        supportedIntent,l.transientPathRetries)){
                        ++l.transientPathRetries;
                        Skyrim::ActorTravelBridge::InvalidatePlayerPathReply();
                        l.transientPathRetryAt=now+std::chrono::milliseconds(700);
                        l.watch={};l.sampleClock=0.0F;l.lastPosition=position;
                        l.nextMovementReport=l.nextGaitReport={};
                        SetStatus(l,"PLAYER PATH FAILED / AUTOMATIC RETRY SCHEDULED");
                        spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} travel=TRANSIENT_PATH_RETRY_SCHEDULED target={:08X} failedTicket={} backoffMs=700 attempt=1 originalGait={} interactionKind={} activationCalls=0 actorTeleport=0",
                            l.id,l.activeDestination,reply.ticket,GaitLabel(l.runningGait),
                            static_cast<unsigned>(l.interaction.kind));
                        continue;
                    }
                    spdlog::warn("M1_ACTOR_BEHAVIOR actor={:08X} travel=PAPYRUS_PATH_FAILURE ticket={} target={:08X} elapsed={:.2f} horizontal={:.2f} height={:.2f} moved={} replanAttempted={}",
                        l.id,reply.ticket,l.activeDestination,l.watch.elapsed,Horizontal(position,goal),position.z-goal.z,l.watch.moved,l.activatorReplans!=0);
                    (void)EnterIdle(l,actor,"PAPYRUS PATH FAILED / IDLE");continue;
                }
            }
            if(result==ActorMovementPolicy::Result::Arrived){
                if(l.interaction.phase==Interaction::Phase::Approach){(void)EnterIdle(l,actor,"OBJECT NOT IN REACH / IDLE");continue;}
                l.interaction.Cancel();
                const bool heading=ref->GetBaseObject()->GetFormID()==0x34;const auto yaw=ref->GetAngleZ();
                // EnterIdle releases Player's path ownership. Capture the
                // observed arrival evidence before that cleanup changes flags.
                const auto elapsed=l.watch.elapsed;const auto confirmed=l.watch.confirmed;
                const bool playerPath=l.playerPapyrusPath, moved=l.watch.moved;
                const auto radius=ActorMovementPolicy::ArrivalRadius(actorTarget,playerPath);
                if(!EnterIdle(l,actor,"ARRIVED / IDLE")){
                    spdlog::warn("M1_ACTOR_BEHAVIOR actor={:08X} movement=ARRIVAL_STOP_PENDING target={:08X} playerPath={} radius={:.1f} cleanup=NOT_COMMITTED",
                        l.id,l.activeDestination,playerPath,radius);
                    continue;
                }
                if(heading){
                    const bool faced=ActorPlacementRuntime::GetSingleton().FaceBehaviorDestination(actor,yaw);
                    if(!faced)SetStatus(l,"ARRIVED / HEADING NOT APPLIED");
                }
                spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} movement=ARRIVED target={:08X} heading={} elapsed={:.2f} next=IDLE nativeGaitConfirmed={} playerPath={} horizontal={:.2f} vertical={:.2f} radius={:.1f} displacementSeen={}",
                    l.id,l.activeDestination,heading,elapsed,confirmed,playerPath,Horizontal(position,goal),position.z-goal.z,
                    radius,moved);continue;
            }
            if(result==ActorMovementPolicy::Result::Unsupported||result==ActorMovementPolicy::Result::Blocked||nativeReturn){
                const auto* reason=result==ActorMovementPolicy::Result::Unsupported?"SPRINT UNSUPPORTED / IDLE":
                    nativeReturn&&!l.watch.moved?"TRAVEL PACKAGE ENDED BEFORE MOVEMENT":
                    l.playerPapyrusPath?(l.watch.moved?"PATH STALLED / IDLE":"NO PATH PROGRESS / IDLE"):"BLOCKED / IDLE";
                if(nativeReturn&&!l.watch.moved){
                    spdlog::warn("M1_ACTOR_BEHAVIOR actor={:08X} travel=EARLY_NATIVE_RETURN gait={} target={:08X} elapsed={:.2f} ownPkg={:X} livePkg={:X} baselinePkg={:X} runOnce={} playerAI={} playerControlled={} moved=0 nativeProcedure={} diagnostic=NEEDS_LIVE_RUNTIME",
                        l.id,GaitLabel(l.runningGait),l.activeDestination,l.watch.elapsed,l.package.package,actual.package,
                        l.nativeBaseline.package,actual.runOnce,PlayerAI(actor),l.playerAIOwned,
                        actor->GetCurrentPackage()?static_cast<unsigned>(actor->GetCurrentPackage()->procedureType.get()):~0U);
                }
                spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} movement=STOP reason={} target={:08X} elapsed={:.2f} stalled={:.2f} next=IDLE distance={:.2f} vertical={:.2f} playerPath={} moved={} radius={:.1f}",
                    l.id,reason,l.activeDestination,l.watch.elapsed,l.watch.stalled,Horizontal(position,goal),position.z-goal.z,
                    l.playerPapyrusPath,l.watch.moved,ActorMovementPolicy::ArrivalRadius(actorTarget,l.playerPapyrusPath));
                l.interaction.Cancel();(void)EnterIdle(l,actor,reason);continue;
            }
            SetStatus(l,result==ActorMovementPolicy::Result::Moving?(l.runningGait==ActorMovementPolicy::Gait::Walk?"WALKING":
                l.runningGait==ActorMovementPolicy::Gait::Run?"RUNNING":"SPRINTING"):
                (l.playerPapyrusPath&&l.watch.moved?"PATHING / GAIT NOT VERIFIED":"PATH REQUESTED / WAITING MOVEMENT"));
        }
    }
    void ActorBehaviorRuntime::SuspendMovementForPlacement(RE::Actor* actor) noexcept
    {if(actor)if(auto* l=Find(actor->GetFormID());l&&l->moving&&l->owned){
        if(!l->interaction.NativeFurniture())l->interaction.Cancel();
        (void)EnterIdle(*l,actor,"PLACEMENT / IDLE");
    }}
    void ActorBehaviorRuntime::QuiesceMovement() noexcept
    {
        // Retire even a queued Run whose actor identity was lost before cleanup.
        Skyrim::ActorTravelBridge::InvalidatePlayerPathReply();
        for(auto& l:leases_)if(l.used&&l.owned&&l.moving){
            auto held=l.handle.get();if(IdentityLive(l,held.get())){
                if(l.interaction.NativeFurniture()){l.idleAfterRestore=false;(void)Restore(l,true);}
                else {l.interaction.Cancel();(void)EnterIdle(l,held.get(),"SESSION END / IDLE");}
            }
        }
    }
    bool ActorBehaviorRuntime::RestoreFurniture(Lease& l,RE::Actor* actor,bool terminal) noexcept
    {
        if(const auto* reason=Access(actor,true)){HandoffInteraction(l,actor,reason);return true;}
        auto owner=FurnitureOwnership(l,actor);
        if(owner==Interaction::FurnitureOwner::Foreign){HandoffInteraction(l,actor,"INTERACTION OWNERSHIP CHANGED");return true;}
        const auto now=std::chrono::steady_clock::now();
        const auto posture=static_cast<unsigned>(actor->GetSitSleepState());
        auto occupied=actor->GetOccupiedFurniture().get();
        const bool same=occupied&&reinterpret_cast<std::uintptr_t>(occupied.get())==l.activeDestinationAddress&&occupied->GetFormID()==l.activeDestination;
        const bool pendingNative=l.interaction.phase==Interaction::Phase::Pending&&
            (!actor->IsPlayerRef()||RE::PlayerCharacter::GetSingleton()->GetPlayerRuntimeData().playerFlags.aiControlledToPos);
        if(l.interaction.phase!=Interaction::Phase::Exiting&&(posture!=0U||same||pendingNative)){
            ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);
            Skyrim::ActorInteractionBridge::GetUp(actor);
            Skyrim::ActorInteractionBridge::RecordPlayerFurnitureWrite(actor,l.playerFurniture,false);
            l.package=CapturePackage(actor);l.interaction.phase=Interaction::Phase::Exiting;
            l.interactionDeadline=now+std::chrono::seconds(15);l.restoring=true;l.nextRestore=now+std::chrono::milliseconds(100);
            SetStatus(l,"LEAVING FURNITURE / WAITING FOR STAND");
            spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=GET_UP_REQUESTED terminal={} posture={} writer=NATIVE_GET_UP",l.id,l.activeDestination,terminal,posture);
            return false;
        }
        auto* ui=RE::UI::GetSingleton();
        const bool paused=WorldTimeLeaseManager::GetSingleton().Paused()||(ui&&ui->GameIsPaused());
        bool fromPosition=false;
        if(actor->IsPlayerRef())fromPosition=RE::PlayerCharacter::GetSingleton()->GetPlayerRuntimeData().playerFlags.aiControlledFromPos;
        if(l.interaction.phase==Interaction::Phase::Exiting&&(posture!=0U||fromPosition)){
            if(paused)l.interactionDeadline=now+std::chrono::seconds(15);
            if(now<l.interactionDeadline){l.restoring=true;l.nextRestore=now+std::chrono::milliseconds(100);return false;}
            // An owned native get-up was requested once. Do not snap posture or
            // repeatedly enqueue get-up on a stuck graph. Recover owned state.
            const auto heldPackage=CapturePackage(actor);
            if(owner==Interaction::FurnitureOwner::PrivatePackage&&heldPackage.runOnce){
                actor->EndInterruptPackage(false);
                if(!actor->IsPlayerRef()&&actor->IsAIEnabled())actor->EvaluatePackage(true,false);
            }
            Skyrim::ActorInteractionBridge::RestorePlayerFurniture(actor,l.playerFurniture);
            HandoffInteraction(l,actor,"GET UP NOT CONFIRMED / NATIVE HANDOFF");return true;
        }
        const auto before=CapturePackage(actor);
        if(owner==Interaction::FurnitureOwner::PrivatePackage&&before.runOnce){
            actor->EndInterruptPackage(false);
            if(!actor->IsPlayerRef()&&actor->IsAIEnabled())actor->EvaluatePackage(true,false);
            const auto after=CapturePackage(actor);
            if(before.package==after.package&&before.runOnce==after.runOnce){
                l.package=after;l.interaction.phase=Interaction::Phase::Exiting;l.restoring=true;
                l.nextRestore=now+std::chrono::milliseconds(100);SetStatus(l,"NATIVE FURNITURE PACKAGE RETIRE PENDING");return false;
            }
        }
        const bool idle=l.idleAfterRestore&&!terminal;
        Skyrim::ActorInteractionBridge::RestorePlayerFurniture(actor,l.playerFurniture);
        ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);ReleaseApproach(l);
        l.interaction.Cancel();l.owned=l.moving=l.restoring=l.playerControl=l.playerAIOwned=l.idleAfterRestore=l.playerPapyrusPath=false;
        l.package={};l.interactionBaseline={};l.playerPathTicket=0;
        spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=FURNITURE_RELEASED terminal={} standing={} next={}",l.id,l.activeDestination,terminal,posture==0U,idle?"IDLE":"NATIVE_AI");
        if(idle)return EnterIdle(l,actor,"INTERACTION STOPPED / IDLE");
        if(!terminal)SetStatus(l,"NATIVE AI RESTORED");return true;
    }
    bool ActorBehaviorRuntime::Restore(Lease& l,bool terminal) noexcept
    {
        auto held=l.handle.get();auto* actor=held.get();
        if(!IdentityLive(l,actor)){ReleaseApproach(l);l={};return true;}
        if(l.interaction.NativeFurniture())return RestoreFurniture(l,actor,terminal);
        ReleaseActivation(l);l.interaction.Cancel();
        if(l.playerControl&&!l.moving){ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);l.owned=l.playerControl=false;if(!terminal)SetStatus(l,"PLAYER CONTROL RESTORED");return true;}
        const auto actual=CapturePackage(actor);
        const bool ours=OwnsPackage(l,actor);
        const bool nativeReturn=l.moving&&!l.playerPapyrusPath&&actual.process==l.nativeBaseline.process&&actual.package==l.nativeBaseline.package&&!actual.runOnce;
        if(!ours&&!nativeReturn){ReleaseApproach(l);ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);RestorePlayerGait(l,actor);l.owned=l.moving=l.restoring=l.playerAIOwned=l.sprintRequested=false;l.package={};return true;}
        if(!terminal&&!ActorPlacementRuntime::GetSingleton().ReleaseMovementForBehavior(actor)){SetStatus(l,"PLACEMENT HANDOFF FAILED");return false;}
        if(l.moving)ActorPlacementRuntime::GetSingleton().ObserveBehaviorMovement(actor);
        if(l.sprintRequested){Skyrim::ActorTravelBridge::EndSprint(actor);l.sprintRequested=false;}
        if(l.playerPapyrusPath)Skyrim::ActorTravelBridge::InvalidatePlayerPathReply();
        actor->StopMoving(1.0F);
        ReleaseApproach(l);

        RestorePlayerGait(l,actor);
        if(ours&&!l.playerPapyrusPath)actor->EndInterruptPackage(false);
        if(actor->IsAIEnabled()&&!l.playerPapyrusPath)actor->EvaluatePackage(true,false);
        const bool restored=!l.package.Matches(CapturePackage(actor));
        spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} command=RESTORE_AI restored={} terminal={} nativeAI={} packageWriter=NATIVE_END_INTERRUPT_AND_EVALUATE",
            l.id,restored,terminal,actor->IsAIEnabled());
        if(restored){
            ActorPlacementRuntime::GetSingleton().EndBehaviorMovement(actor);
            Skyrim::ActorInteractionBridge::RestorePlayerFurniture(actor,l.playerFurniture);
            if(l.playerAIOwned){RE::PlayerCharacter::GetSingleton()->SetAIDriven(false);l.playerAIOwned=false;}
            const bool idleRequested=l.idleAfterRestore&&!terminal;
            const bool idlePlayer=idleRequested&&actor->IsPlayerRef();
            l.owned=l.playerControl=idlePlayer;l.moving=l.restoring=l.idleAfterRestore=l.playerPapyrusPath=l.waitingForFurniture=false;l.playerPathTicket=0;l.package={};
            if(idleRequested&&!idlePlayer)return EnterIdle(l,actor,"INTERACTION STOPPED / IDLE");
            if(!terminal)SetStatus(l,idlePlayer?"PLAYER IDLE REQUESTED":"NATIVE AI RESTORED");
        }else {
            l.restoring=true;l.nextRestore=std::chrono::steady_clock::now()+std::chrono::milliseconds(200);
            if(!terminal)SetStatus(l,"RESTORE AI PENDING");
        }
        return restored;
    }
    void ActorBehaviorRuntime::RestoreAI(std::uint64_t identity) noexcept
    {
        RE::Actor* actor{};if(!CurrentCommand(identity,actor))return;
        if(auto* l=Find(actor_);l&&l->owned){l->idleAfterRestore=false;(void)Restore(*l,false);}else Bump("NATIVE AI ALREADY ACTIVE");
    }
    void ActorBehaviorRuntime::Release() noexcept
    {
        QuiesceMovement();std::uint32_t restored{},pending{};
        // A native load door may transition cells asynchronously; terminal
        // cleanup before the two-second evidence window cannot be recorded
        // as door success. Capture this before Restore clears its ticket.
        for(auto& l:leases_)if(l.used&&l.owned&&
            l.interaction.phase==Interaction::Phase::Sent&&l.nativeLoadDoor){
            auto held=l.handle.get();auto* actor=held.get();
            const auto cell=actor&&actor->GetParentCell()?actor->GetParentCell()->GetFormID():0U;
            const auto receipt=Skyrim::ActorInteractionBridge::ReadActivationEvidence(l.activationTicket);
            const bool moved=Interaction::ObservedLoadDoorTransition(
                true,l.activationStartCell,cell);
            spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=LOAD_DOOR_TERMINAL_EVIDENCE startCell={:08X} actorCell={:08X} cellChanged={} activateEvent={} completion={} actorTeleportByCinema=0",
                l.id,l.activeDestination,l.activationStartCell,cell,moved,
                receipt.observed,Interaction::DoorResultLabel(
                    true,moved,receipt.opened,receipt.closed,receipt.observed));
        }
        unsigned transferredNativeAI{};
        for(auto& l:leases_)if(l.used&&l.owned){
            if(!Interaction::NativeAIRestoreAllowedOnTerminal(l.loadDoorCellCrossed)){
                // Never call native AI methods on an actor that just crossed
                // an XTEL load door. The destination's streaming/AI owner is
                // Skyrim, regardless of Get3D()/IsAttached timing here.
                // Retire Cinema-owned references/proxies only; do not write
                // any NPC position, rotation, or AI package during unload.
                spdlog::info("M1_ACTOR_BEHAVIOR actor={:08X} cleanup=NATIVE_LOAD_DOOR_HANDOFF destinationCell={:08X} ownedBefore={} nativeAIWrite=0 actorTeleport=0",
                    l.id,l.loadDoorDestinationCell,l.owned);
                ReleaseApproach(l);ReleaseActivation(l);l.interaction.Cancel();
                l.owned=l.moving=l.restoring=l.playerControl=l.playerAIOwned=
                    l.sprintRequested=l.idleAfterRestore=l.waitingForFurniture=
                    l.playerPapyrusPath=false;
                l.package={};l.playerPathTicket=0;
                ++transferredNativeAI;
                continue;
            }
            if(Restore(l,true))++restored;else ++pending;
        }
        for(auto& l:leases_)ReleaseActivation(l);
        if(active_)spdlog::info("M1_ACTOR_BEHAVIOR session=END restored={} pending={} nativeLoadDoorHandoffs={}",restored,pending,transferredNativeAI);
        RetireCrossWorldProbes("ACTOR_BEHAVIOR_RELEASE");
        WorldMarkerRuntime::GetSingleton().SetDestinationView(false);
        active_=open_=interactive_=false;actor_=0;boundActor_=0;pickIdentity_=0;++generation_;Bump("BEHAVIOR RELEASED");
    }
    ActorBehaviorSnapshot ActorBehaviorRuntime::Snapshot() const
    {
        ActorBehaviorSnapshot out{};out.editorOpen=open_;out.actor=actor_;out.generation=generation_;
        out.identity=ActorBehaviorPolicy::Identity(actor_,generation_);out.actorLabel=actorLabel_;out.status=status_;
        out.passive=ScenePassiveRuntime::GetSingleton().Snapshot();out.revision=revision_+out.passive.revision;
        auto* actor=actor_?RE::TESForm::LookupByID<RE::Actor>(actor_):nullptr;out.writable=active_&&!Access(actor,true);
        out.nativeAI=actor&&actor->IsAIEnabled();out.mode=out.writable?ActorBehaviorMode::Native:ActorBehaviorMode::Unavailable;
        out.paused=WorldTimeLeaseManager::GetSingleton().Paused();out.pickArmed=pickIdentity_!=0;
        out.destinationKind=0;out.canCreateDestination=active_&&open_&&out.writable;
        for(const auto& l:leases_)if(l.used&&l.owned)++out.controlled;
        if(const auto* l=Find(actor_);l&&IdentityLive(*l,actor)){
            out.gait=l->gait;out.runningGait=l->runningGait;out.destination=l->destination;out.destinationKind=l->destinationKind;out.allowSneaking=l->allowSneaking;out.status=l->status;
            auto target=l->destinationHandle.get();
            if(DestinationLive(*l,target.get())){
                auto* ref=target.get();
                out.destinationLabel=WorldMarkerRuntime::IsMarker(ref)?WorldMarkerRuntime::GetSingleton().DisplayName(ref):
                    (ref->GetDisplayFullName()?ref->GetDisplayFullName():"Reference");
                out.canGo=out.writable&&!l->restoring&&!l->interaction.NativeFurniture()&&l->interaction.phase!=Interaction::Phase::Sent&&SameWorld(actor,ref)&&l->id!=l->destination;
                out.canInteract=out.canGo&&!Skyrim::ActorInteractionBridge::Reject(ref)&&static_cast<unsigned>(actor->GetSitSleepState())==0U;
            }
            out.interacting=l->interaction.Active();
            out.interactionConfirmed=l->interaction.phase==Interaction::Phase::Using;
            if(l->owned){
                const auto* controls=RE::ControlMap::GetSingleton();
                out.idleConfirmed=!l->moving&&(l->playerControl?(!PlayerAI(actor)&&ControlLeaseManager::GetSingleton().MovementLocked()&&controls&&!controls->IsMovementControlsEnabled()):OwnsPackage(*l,actor));
                out.movingConfirmed=l->moving&&OwnsPackage(*l,actor)&&l->watch.confirmed&&!out.paused&&
                    ActorMovementPolicy::GaitMatches(l->runningGait,actor->AsActorState()->IsWalking(),actor->IsRunning(),actor->AsActorState()->IsSprinting());
                out.mode=l->restoring?ActorBehaviorMode::Pending:l->interaction.NativeFurniture()?ActorBehaviorMode::Interacting:l->moving?ActorBehaviorMode::Moving:
                    out.idleConfirmed?ActorBehaviorMode::Idle:ActorBehaviorMode::Pending;
                out.canRestore=true;
            }
        }
        const auto* playerLease=Find(actor_);
        if(PlayerAI(actor)&&!(playerLease&&IdentityLive(*playerLease,actor)&&(playerLease->playerAIOwned||playerLease->playerFurniture.active))){
            out.writable=out.canGo=out.canInteract=out.canRestore=out.idleConfirmed=out.movingConfirmed=false;
            out.canCreateDestination=false;out.mode=ActorBehaviorMode::Unavailable;out.status="PLAYER AI CONTROLLED EXTERNALLY";
        }
        out.destinationGeneration=destinationGeneration_;out.first=destinationFirst_;out.total=destinationCount_;
        out.count=std::min(static_cast<std::uint32_t>(ActorBehaviorSnapshot::kRows),destinationCount_-destinationFirst_);
        for(std::uint32_t i=0;i<out.count;++i){const auto& d=destinations_[destinationFirst_+i];out.destinationIds[i]=d.id;out.destinationLabels[i]=d.label;}
        out.behaviorLabel=out.mode==ActorBehaviorMode::Interacting?(out.interactionConfirmed?"USING FURNITURE / NATIVE":"FURNITURE ENTRY REQUESTED"):out.mode==ActorBehaviorMode::Idle?"IDLE / NATIVE PACKAGE OVERRIDDEN":out.mode==ActorBehaviorMode::Moving?
            (out.movingConfirmed?out.status:"MOVEMENT REQUESTED"):out.mode==ActorBehaviorMode::Pending?"NATIVE HANDOFF PENDING":
            out.mode==ActorBehaviorMode::Unavailable?"CONTROL UNAVAILABLE":"NATIVE AI";
        if(actor&&!actor->IsPlayerRef()&&out.mode==ActorBehaviorMode::Native&&out.passive.combatPaused&&
            Skyrim::CombatAIGate::Quiescent()&&actor->IsInCombat())out.behaviorLabel="COMBAT AI PAUSED / ENTRY STANCE HELD";
        if(actor&&actor->IsPlayerRef()&&out.mode==ActorBehaviorMode::Native)out.behaviorLabel="PLAYER CAMERA CONTROL";
        return out;
    }
}
