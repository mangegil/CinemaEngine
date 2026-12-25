#include "Control/ScenePassiveRuntime.h"
#include "Control/AnimationPlayerRuntime.h"
#include "Focus/FocusResolver.h"
#include "Skyrim/CombatAIGate.h"
#include "RE/M/MagicCaster.h"

namespace Cinema::Control
{
    namespace
    {
        std::uint32_t WeaponState(RE::Actor* actor) noexcept
        {return static_cast<std::uint32_t>(actor->AsActorState()->GetWeaponState());}
        bool SceneOwnsAction(RE::Actor* actor) noexcept
        {
            return actor->GetActorRuntimeData().boolFlags.all(RE::Actor::BOOL_FLAGS::kScenePackage)||
                actor->IsInKillMove()||actor->IsInRagdollState()||actor->IsOnMount()||
                Focus::FocusResolver::GetSingleton().IsSceneActor(actor)||
                AnimationPlayerRuntime::GetSingleton().OwnsPlacement(actor->GetFormID());
        }
        bool PendingCast(RE::Actor* actor) noexcept
        {
            for(const auto source:{RE::MagicSystem::CastingSource::kLeftHand,RE::MagicSystem::CastingSource::kRightHand,RE::MagicSystem::CastingSource::kOther}) {
                const auto* caster=actor->GetMagicCaster(source);
                if(caster&&caster->currentSpell&&caster->state!=RE::MagicCaster::State::kNone&&
                    caster->state!=RE::MagicCaster::State::kUnk08&&caster->state!=RE::MagicCaster::State::kUnk09)return true;
            }
            return false;
        }
    }
    ScenePassiveRuntime& ScenePassiveRuntime::GetSingleton() noexcept
    {static ScenePassiveRuntime instance;return instance;}
    bool ScenePassiveRuntime::IdentityLive(const Lease& lease,RE::Actor* actor) noexcept
    {return actor&&reinterpret_cast<std::uintptr_t>(actor)==lease.actor&&actor->GetFormID()==lease.id&&
        actor->GetBaseObject()&&actor->GetBaseObject()->GetFormID()==lease.base&&!actor->IsMarkedForDeletion();}
    void ScenePassiveRuntime::BeginSession() noexcept
    {
        Release();
        if(!Skyrim::CombatAIGate::BeginSession()) {
            spdlog::error("M1_SCENE_PASSIVE session=BLOCKED reason=COMBAT_AI_GATE_UNAVAILABLE");return;
        }
        gateOwned_=active_=true;complete_=false;jobWaitReported_=false;nextScan_={};scanSerial_=0;
        suppressedBaseline_=Skyrim::CombatAIGate::Suppressed();
        spdlog::info("M1_SCENE_PASSIVE session=BEGIN combatAI=PAUSED weaponPolicy=PRESERVE_ENTRY aggressionWrite=0 actorAI=UNCHANGED packageWrite=0");
        ++revision_;Tick();
    }
    void ScenePassiveRuntime::Visit(RE::Actor* actor) noexcept
    {
        if(!actor||!actor->GetBaseObject()||actor->IsDisabled()||actor->IsMarkedForDeletion()||(!actor->Get3D()&&!actor->IsPlayerRef())||
            !actor->GetParentCell()||!actor->GetParentCell()->IsAttached())return;
        const auto life=static_cast<std::uint32_t>(actor->GetLifeState());
        if(life!=0U&&life!=9U)return;
        Lease* lease=nullptr;
        for(auto& item:leases_)if(item.used&&item.id==actor->GetFormID()) {
            if(!IdentityLive(item,actor)){item={};++revision_;}
            lease=&item;break;
        }
        if(!lease)for(auto& item:leases_)if(!item.used){lease=&item;break;}
        if(!lease){complete_=false;return;}
        if(!lease->used) {
            lease->used=true;lease->id=actor->GetFormID();lease->base=actor->GetBaseObject()->GetFormID();
            lease->actor=reinterpret_cast<std::uintptr_t>(actor);lease->handle=actor->GetHandle();
            lease->entryWeapon=WeaponState(actor);
            lease->entryDefaultValid=actor->GetGraphVariableInt(RE::BSFixedString("currentDefaultState"),lease->entryDefault);
            lease->entryCombat=!actor->IsPlayerRef()&&actor->IsInCombat();
            lease->trace=lease->entryCombat;lease->traceSince=std::chrono::steady_clock::now();
        }
        if(lease->lastScan==scanSerial_)return;
        lease->lastScan=scanSerial_;
        if(!actor->IsPlayerRef()&&actor->IsInCombat()&&!lease->neutralized&&!SceneOwnsAction(actor)) {
            const auto before=WeaponState(actor);const bool wasAttack=actor->IsAttacking(),wasCast=PendingCast(actor);
            actor->StopMoving(1.0F);
            if(wasAttack){lease->meleeCancelled=true;(void)actor->NotifyAnimationGraph(RE::BSFixedString("attackStop"));}
            if(wasCast){lease->castCancelled=true;actor->InterruptCast(true);}
            lease->neutralized=true;lease->trace=true;lease->traceSince=std::chrono::steady_clock::now();
            spdlog::info("M1_SCENE_PASSIVE actor={:08X} action=HOLD_COMBAT_AI weaponEntry={} weaponBefore={} weaponAfter={} combatRetained={} cancelMelee={} cancelCast={} nativeAI={} aggressionWrite=0 forcedSheathe=0 forcedDraw=0",lease->id,lease->entryWeapon,before,WeaponState(actor),actor->IsInCombat(),wasAttack,wasCast,actor->IsAIEnabled());
        }
        TraceStance(*lease,actor);
        if(lease->trace||lease->mismatch)complete_=false;
    }
    void ScenePassiveRuntime::TraceStance(Lease& lease,RE::Actor* actor) noexcept
    {
        if(!lease.trace||actor->IsPlayerRef())return;
        if(SceneOwnsAction(actor)) {
            spdlog::info("M1_SCENE_PASSIVE actor={:08X} stanceReadback=DELEGATED owner=SCENE_OR_ANIMATION graphMutation=0",lease.id);
            lease.trace=false;return;
        }
        const auto weapon=WeaponState(actor);const bool attack=actor->IsAttacking(),casting=PendingCast(actor);
        // Pre-entry action notifications can arrive on the next animation update.
        // Cancel each action kind once during the entry settle window.
        if(attack&&!lease.meleeCancelled){lease.meleeCancelled=true;(void)actor->NotifyAnimationGraph(RE::BSFixedString("attackStop"));lease.stableScans=0;return;}
        if(casting&&!lease.castCancelled){lease.castCancelled=true;actor->InterruptCast(true);lease.stableScans=0;return;}
        std::int32_t graph=-1;
        const bool valid=actor->GetGraphVariableInt(RE::BSFixedString("currentDefaultState"),graph);
        const bool weaponMatches=ActorBehaviorPolicy::StanceMatches(lease.entryWeapon,weapon);
        const bool graphMatches=!lease.entryDefaultValid||!valid||!ActorBehaviorPolicy::StableWeapon(lease.entryWeapon)||graph==lease.entryDefault;
        if(weaponMatches&&graphMatches&&!attack&&!casting)++lease.stableScans;else lease.stableScans=0;
        const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-lease.traceSince).count();
        if(lease.stableScans>=2U) {
            lease.confirmed=true;lease.mismatch=false;lease.trace=false;
            spdlog::info("M1_SCENE_PASSIVE actor={:08X} stance=PRESERVED entryWeapon={} weapon={} graphDefault={}:{} combatRetained={} elapsedMs={} forcedSheathe=0 forcedDraw=0",lease.id,lease.entryWeapon,weapon,valid?1:0,graph,actor->IsInCombat(),elapsed);
        } else if(elapsed>=5000&&!lease.waitReported) {
            lease.waitReported=true;lease.mismatch=!weaponMatches||!graphMatches;
            spdlog::warn("M1_SCENE_PASSIVE actor={:08X} stance={} entryWeapon={} weapon={} graphEntry={}:{} graphNow={}:{} attacking={} casting={} elapsedMs={} stateRestore=NOT_FORCED",lease.id,lease.mismatch?"CHANGED_DURING_ENTRY":"WAITING_NATIVE_ACTION",lease.entryWeapon,weapon,lease.entryDefaultValid?1:0,lease.entryDefault,valid?1:0,graph,attack,casting,elapsed);
        }
    }
    void ScenePassiveRuntime::ResumeCombatGate() noexcept
    {
        if(!gateOwned_)return;
        const auto count=Skyrim::CombatAIGate::Suppressed()-suppressedBaseline_;
        Skyrim::CombatAIGate::EndSession();gateOwned_=false;
        spdlog::info("M1_COMBAT_AI gate=RELEASED suppressedUpdates={} originalChain=RESUMED actorAI=UNCHANGED aggressionWrite=0 weaponWrite=0",count);
    }
    void ScenePassiveRuntime::Tick() noexcept
    {
        auto* lists=RE::ProcessLists::GetSingleton();if(!lists)return;
        if(detectionRestorePending_) {
            const auto result=detection_.Restore(true,[&]{return lists->runDetection;},[&](bool v){lists->runDetection=v;});
            if(result==ActorBehaviorPolicy::RestoreResult::Failed)return;
            detectionRestorePending_=false;detection_={};++revision_;
        }
        if(!active_){if(!detectionRestorePending_)ResumeCombatGate();return;}
        const auto now=std::chrono::steady_clock::now();if(now<nextScan_)return;
        nextScan_=now+std::chrono::milliseconds(250);++scanSerial_;
        complete_=Skyrim::CombatAIGate::Active()&&Skyrim::CombatAIGate::IsInstalled()&&Skyrim::CombatAIGate::Quiescent();
        if(!complete_) {
            if(!jobWaitReported_){jobWaitReported_=true;spdlog::info("M1_SCENE_PASSIVE entry=WAIT_NATIVE_COMBAT_JOBS detectionWrite=DEFERRED stanceWrite=0");}
            ++revision_;return;
        }
        if(!detection_.captured) {
            const bool before=lists->runDetection;
            (void)detection_.Acquire([&]{return lists->runDetection;},[&](bool v){lists->runDetection=v;});
            spdlog::info("M1_SCENE_PASSIVE detection=HELD before={} after={} combatJobs=QUIESCENT",before,lists->runDetection);
        }
        complete_=!lists->runDetection;
        Visit(RE::PlayerCharacter::GetSingleton());
        for(const auto& handle:lists->highActorHandles)if(auto held=handle.get())Visit(held.get());
        for(const auto& handle:lists->middleHighActorHandles)if(auto held=handle.get())Visit(held.get());
        ++revision_;
    }
    void ScenePassiveRuntime::Release() noexcept
    {
        std::uint32_t captured{},confirmed{},mismatches{};
        for(auto& lease:leases_)if(lease.used){++captured;if(lease.confirmed)++confirmed;if(lease.mismatch)++mismatches;lease={};}
        auto* lists=RE::ProcessLists::GetSingleton();
        const auto result=detection_.Restore(lists!=nullptr,[&]{return lists->runDetection;},[&](bool v){lists->runDetection=v;});
        detectionRestorePending_=result==ActorBehaviorPolicy::RestoreResult::Unavailable||result==ActorBehaviorPolicy::RestoreResult::Failed;
        if(!detectionRestorePending_)detection_={};
        if(active_)spdlog::info("M1_SCENE_PASSIVE session=END actors={} stanceConfirmed={} stanceMismatches={} detectionRestore={} detectionNow={} aggressionWrite=0 weaponWrite=0",captured,confirmed,mismatches,static_cast<unsigned>(result),lists?lists->runDetection:false);
        active_=complete_=false;
        // Resume combat after restoring the original detection setting.
        if(!detectionRestorePending_)ResumeCombatGate();
        ++revision_;
    }
    ScenePassiveSnapshot ScenePassiveRuntime::Snapshot() const
    {
        ScenePassiveSnapshot out{};out.active=active_;out.complete=complete_;out.revision=revision_;
        out.combatPaused=Skyrim::CombatAIGate::Active();
        if(auto* lists=RE::ProcessLists::GetSingleton())out.detectionOff=!lists->runDetection;
        out.suppressedCombatUpdates=gateOwned_?Skyrim::CombatAIGate::Suppressed()-suppressedBaseline_:0;
        for(const auto& lease:leases_)if(lease.used){++out.actors;if(lease.entryCombat)++out.held;if(lease.confirmed)++out.stanceConfirmed;if(lease.mismatch)++out.conflicts;}
        out.status=!active_?(gateOwned_?"COMBAT AI RESTORE PENDING":"SCENE PASSIVE OFF"):
            (out.detectionOff&&out.complete&&out.combatPaused?"PASSIVE / STANCE PRESERVED":"SCENE PASSIVE PARTIAL");return out;
    }
}
