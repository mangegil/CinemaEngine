#include "Skyrim/ActorInteractionBridge.h"
#include "RE/P/PackageLocation.h"
#include "Host/CinemaTFCHost.h"
#include "Skyrim/FramePumpHook.h"
#include "Control/ActorBehaviorRuntime.h"
#include "Skyrim/ActorInteractionNavigation.h"
#include "RE/M/MiddleHighProcessData.h"
#include "RE/S/ScriptEventSourceHolder.h"
#include "RE/T/TESActivateEvent.h"
#include "RE/T/TESOpenCloseEvent.h"
#include "RE/E/ExtraTeleport.h"
#include <chrono>
#include <mutex>
#include <array>
#include <cstring>
#include <exception>

namespace Cinema::Skyrim::ActorInteractionBridge
{
    using Kind=Control::ActorInteractionPolicy::Kind;
    namespace {
        using PlayerUse=bool(RE::PlayerCharacter*,RE::TESObjectREFR*);
        using PlayerAIUpdate=void(RE::PlayerCharacter*,float);
        using PackageUpdate=void(RE::AIProcess*,RE::Actor*);
        std::uint64_t g_furnitureRequest{},g_furnitureUpdates{};
        std::uint64_t g_tfcPackageRetained{};
        SKSE::Trampoline g_furnitureGuardTrampoline{"Cinema Furniture TFC Package Guard"};
        using ClearRunOnce=void(RE::AIProcess*,RE::Actor*);
        REL::Relocation<ClearRunOnce>& NativeClearRunOnce() noexcept {static REL::Relocation<ClearRunOnce> call{REL::ID(38820)};return call;}
        void TfcPackageRetirement(RE::AIProcess* process,RE::Actor* actor) noexcept
        {
            auto* package=process&&process->middleHigh?process->middleHigh->runOncePackage.package:nullptr;
            // SE's FreeCamera Player update clears runOnce unconditionally.
            // This callsite alone conflicts with our native furniture journey.
            // All normal package completion/interrupt sites remain untouched.
            if(actor&&actor->IsPlayerRef()&&Host::CinemaTFCHost::GetSingleton().OwnsNativeTfc()&&
               Control::ActorBehaviorRuntime::GetSingleton().OwnsPlayerFurniturePackage(process,package)){
                const auto count=++g_tfcPackageRetained;
                if(count<=3||count%300==0)spdlog::info("M1_ACTOR_INTERACTION player=00000014 operation=TFC_PACKAGE_RETAINED callerRVA=69F609 package={:X} posture={} count={} normalRetirement=UNCHANGED",reinterpret_cast<std::uintptr_t>(package),static_cast<unsigned>(actor->GetSitSleepState()),count);
                return;
            }
            NativeClearRunOnce()(process,actor);
        }
        bool InstallTfcPackageGuard() noexcept
        {
            REL::Relocation<std::uintptr_t> playerTfc{REL::ID(39378)};
            constexpr std::array<std::uint8_t,8> prefix{0x40,0x55,0x56,0x57,0x41,0x56,0x41,0x57};
            if(std::memcmp(reinterpret_cast<const void*>(playerTfc.address()),prefix.data(),prefix.size())!=0)return false;
            const auto site=playerTfc.address()+0xE4;
            std::array<std::uint8_t,5> original{};std::memcpy(original.data(),reinterpret_cast<const void*>(site),original.size());
            std::int32_t displacement{};std::memcpy(&displacement,original.data()+1,4);
            if(original[0]!=0xE8||site+5+static_cast<std::intptr_t>(displacement)!=NativeClearRunOnce().address())return false;
            try{
                g_furnitureGuardTrampoline.create(32);
                g_furnitureGuardTrampoline.write_call<5>(site,TfcPackageRetirement);
            }catch(const std::exception&){
                REL::safe_write(site,original.data(),original.size());return false;
            }
            spdlog::info("M1_ACTOR_INTERACTION packageGuard=READY playerTfc=39378 offset=E4 clear=38820 exactLease=1 normalRetirement=UNCHANGED npcUnchanged=1");
            return true;
        }
        REL::Relocation<PackageUpdate>& NativePackageUpdate() noexcept {static REL::Relocation<PackageUpdate> call{REL::ID(38150)};return call;}
        REL::Relocation<PlayerUse>& NativePlayerUse() noexcept {static REL::Relocation<PlayerUse> call{REL::ID(39411)};return call;}
        REL::Relocation<PlayerAIUpdate>& NativePlayerAIUpdate() noexcept {static REL::Relocation<PlayerAIUpdate> call{REL::ID(39661)};return call;}
        struct CameraCall final {
            std::uint64_t token{Host::CinemaTFCHost::GetSingleton().BeginActorInteraction()};
            ~CameraCall(){Host::CinemaTFCHost::GetSingleton().EndActorInteraction(token);}
        };

        class NativeActivationObserver final :
            public RE::BSTEventSink<RE::TESActivateEvent>,
            public RE::BSTEventSink<RE::TESOpenCloseEvent>
        {
            using Clock=std::chrono::steady_clock;
            struct Slot final {
                std::uint64_t ticket{};
                std::uintptr_t actor{},target{};
                std::uint32_t actorId{},targetId{};
                Clock::time_point expiry{};
                ActivationEvidence evidence{};
            };
            std::mutex mutex_{};
            std::array<Slot,32> slots_{};
            std::uint64_t sequence_{};
            bool installed_{};
        public:
            bool Install() noexcept {
                if(installed_)return true;
                auto* holder=RE::ScriptEventSourceHolder::GetSingleton();
                if(!holder)return false;
                holder->AddEventSink<RE::TESActivateEvent>(this);
                holder->AddEventSink<RE::TESOpenCloseEvent>(this);
                installed_=true;
                spdlog::info("M1_ACTOR_INTERACTION activationObserver=READY sources=TESActivateEvent,TESOpenCloseEvent");
                return true;
            }
            std::uint64_t Begin(RE::Actor* actor,RE::TESObjectREFR* target) noexcept {
                if(!actor||!target||!Install())return 0;
                std::scoped_lock lock(mutex_);
                const auto now=Clock::now();
                for(auto& slot:slots_)if(!slot.ticket||now>=slot.expiry) {
                    const auto ticket=++sequence_;
                    if(!ticket)return 0;
                    slot={ticket,reinterpret_cast<std::uintptr_t>(actor),reinterpret_cast<std::uintptr_t>(target),
                        actor->GetFormID(),target->GetFormID(),now+std::chrono::seconds(8),{}};
                    return ticket;
                }
                spdlog::warn("M1_ACTOR_INTERACTION activationObserver=CAPACITY_EXHAUSTED");
                return 0;
            }
            ActivationEvidence Read(std::uint64_t ticket) noexcept {
                if(!ticket)return {};
                std::scoped_lock lock(mutex_);
                for(const auto& slot:slots_)if(slot.ticket==ticket)return slot.evidence;
                return {};
            }
            void End(std::uint64_t ticket) noexcept {
                if(!ticket)return;
                std::scoped_lock lock(mutex_);
                for(auto& slot:slots_)if(slot.ticket==ticket){slot={};return;}
            }
            RE::BSEventNotifyControl ProcessEvent(const RE::TESActivateEvent* e,
                RE::BSTEventSource<RE::TESActivateEvent>*) override {
                if(!e||!e->objectActivated||!e->actionRef)return RE::BSEventNotifyControl::kContinue;
                const auto* obj=e->objectActivated.get();
                const auto* action=e->actionRef.get();
                std::scoped_lock lock(mutex_);
                for(auto& slot:slots_)if(slot.ticket&&Clock::now()<slot.expiry&&
                    Control::ActorInteractionPolicy::MatchesNativeEvent(slot.actor,slot.target,
                        reinterpret_cast<std::uintptr_t>(action),reinterpret_cast<std::uintptr_t>(obj))&&
                    slot.actorId==action->GetFormID()&&slot.targetId==obj->GetFormID())
                    slot.evidence.observed=true;
                return RE::BSEventNotifyControl::kContinue;
            }
            RE::BSEventNotifyControl ProcessEvent(const RE::TESOpenCloseEvent* e,
                RE::BSTEventSource<RE::TESOpenCloseEvent>*) override {
                if(!e||!e->ref||!e->activeRef)return RE::BSEventNotifyControl::kContinue;
                const auto* obj=e->ref.get();
                const auto* action=e->activeRef.get();
                std::scoped_lock lock(mutex_);
                for(auto& slot:slots_)if(slot.ticket&&Clock::now()<slot.expiry&&
                    Control::ActorInteractionPolicy::MatchesNativeEvent(slot.actor,slot.target,
                        reinterpret_cast<std::uintptr_t>(action),reinterpret_cast<std::uintptr_t>(obj))&&
                    slot.actorId==action->GetFormID()&&slot.targetId==obj->GetFormID()){
                    if(e->opened)slot.evidence.opened=true;
                    else slot.evidence.closed=true;
                }
                return RE::BSEventNotifyControl::kContinue;
            }
        };
        NativeActivationObserver& ActivationObserver() noexcept {
            static NativeActivationObserver observer;return observer;
        }
    }
    bool InstallFurniturePackageGuard() noexcept
    {
        if(REL::Module::get().version()!=SKSE::RUNTIME_SSE_1_5_97)return false;
        static const bool installed=InstallTfcPackageGuard();return installed;
    }
    bool PlayerFurnitureBridgeReady() noexcept
    {
        if(REL::Module::get().version()!=SKSE::RUNTIME_SSE_1_5_97||!FramePumpHook::IsPlayerPackageUpdateObserverInstalled())return false;
        // Audited SE native Player UseFurniture and its AI-state update called
        // from Player::Update. Never run the full native Player Update in TFC.
        static const bool valid=[] {
            constexpr std::array<std::uint8_t,8> use{0x48,0x8B,0xC4,0x57,0x48,0x81,0xEC,0x80};
            constexpr std::array<std::uint8_t,8> update{0x48,0x8B,0xC4,0x57,0x48,0x83,0xEC,0x70};
            constexpr std::array<std::uint8_t,8> package{0x48,0x85,0xD2,0x0F,0x84,0x3A,0x0C,0x00};
            const bool okay=std::memcmp(reinterpret_cast<const void*>(NativePlayerUse().address()),use.data(),use.size())==0&&
                std::memcmp(reinterpret_cast<const void*>(NativePlayerAIUpdate().address()),update.data(),update.size())==0&&
                std::memcmp(reinterpret_cast<const void*>(NativePackageUpdate().address()),package.data(),package.size())==0;
            const bool guard=InstallFurniturePackageGuard();
            spdlog::info("M1_ACTOR_INTERACTION nativeBridge={} use=39411 update=39661 package=38150 observer=1 packageGuard={} runtime=1.5.97",okay&&guard,guard);return okay&&guard;
        }();return valid;
    }
    bool RetirePlayerApproach(RE::Actor* actor) noexcept
    {
        if(!actor||!actor->IsPlayerRef()||!PlayerFurnitureBridgeReady())return false;
        // ID36802 -> the movement planner's direct clear operation. Unlike
        // ID36801/StopMoving(float), this does not create a replacement path.
        using ClearPath=void(RE::Actor*);
        static REL::Relocation<ClearPath> clear{REL::ID(36802)};
        constexpr std::array<std::uint8_t,6> prefix{0x40,0x57,0x48,0x83,0xEC,0x30};
        if(std::memcmp(reinterpret_cast<const void*>(clear.address()),prefix.data(),prefix.size())!=0)return false;
        clear(actor);
        spdlog::info("M1_ACTOR_INTERACTION player=00000014 operation=RETIRE_OWNED_PATH native=36802 replacementRequest=0");
        return true;
    }
    void UpdatePlayerFurniture(RE::Actor* actor,float dt,bool nativePackageObserved) noexcept
    {
        if(!actor||!actor->IsPlayerRef()||!std::isfinite(dt)||dt<=0||!PlayerFurnitureBridgeReady())return;
        auto* player=RE::PlayerCharacter::GetSingleton();auto* process=actor->GetActorRuntimeData().currentProcess;
        const auto& flags=player->GetPlayerRuntimeData().playerFlags;
        const auto packageBefore=reinterpret_cast<std::uintptr_t>(actor->GetCurrentPackage());
        const auto postureBefore=static_cast<unsigned>(actor->GetSitSleepState());
        const bool toPosBefore=flags.aiControlledToPos;
        const bool packageEligible=process&&process->middleHigh&&process->middleHigh->runOncePackage.package&&
            (flags.aiControlledToPos||flags.aiControlledFromPos||postureBefore!=0U);
        bool supplied=false;CameraCall camera;
        const bool ran=Control::ActorInteractionPolicy::DriveFurnitureFrame(nativePackageObserved,packageEligible,
            [&]{return Control::ActorBehaviorRuntime::GetSingleton().PlayerFurnitureNeedsNativeUpdate();},
            [&]{NativePackageUpdate()(process,actor);supplied=true;},
            [&]{NativePlayerAIUpdate()(player,std::clamp(dt,0.0F,0.1F));});
        if(++g_furnitureUpdates<=6||g_furnitureUpdates%300==0){
            spdlog::info("M1_ACTOR_INTERACTION player=00000014 update=NATIVE_FURNITURE_AI request={} count={} dt={:.4f} packageObserved={} packageSupplied={} packageBefore={:X} packageAfter={:X} postureBefore={} posture={} toPosBefore={} toPos={} fromPos={} ran={} fullPlayerUpdate=0",g_furnitureRequest,g_furnitureUpdates,dt,nativePackageObserved,supplied,packageBefore,reinterpret_cast<std::uintptr_t>(actor->GetCurrentPackage()),postureBefore,static_cast<unsigned>(actor->GetSitSleepState()),toPosBefore,static_cast<bool>(flags.aiControlledToPos),static_cast<bool>(flags.aiControlledFromPos),ran);
        }
    }
    void GetUp(RE::Actor* actor) noexcept
    {if(actor){CameraCall camera;actor->InitiateGetUpPackage();}}
    Kind Classify(RE::TESObjectREFR* target) noexcept
    {
        const auto* base=target?target->GetBaseObject():nullptr;
        if(!base)return Kind::None;
        switch(base->GetFormType()){
        case RE::FormType::Furniture:return Kind::Furniture;
        case RE::FormType::Door:return Kind::Door;
        case RE::FormType::Activator:case RE::FormType::TalkingActivator:return Kind::Activator;
        default:return Kind::None;
        }
    }
    const char* Reject(RE::TESObjectREFR* target) noexcept
    {
        const auto kind=Classify(target);
        if(kind==Kind::None)return "CHOOSE FURNITURE, A DOOR OR AN ACTIVATOR";
        if(kind==Kind::Activator&&target->GetBaseObject()&&
           Control::ActorInteractionPolicy::NonGameplayActivatorBase(
               target->GetBaseObject()->GetFormID()))
            return "INVISIBLE ENGINE MARKER - NOT A GAMEPLAY ACTIVATOR";
        if(!target->Get3D())return "OBJECT 3D NOT LOADED";
        if(kind==Kind::Door&&target->IsLocked())return "DOOR LOCKED - UNLOCK IT FIRST";
        if(kind==Kind::Furniture&&target->IsActivationBlocked())return "FURNITURE ACTIVATION BLOCKED";
        return nullptr;
    }
    void CapturePlayerFurniture(RE::Actor* actor,Control::ActorInteractionPolicy::PlayerFurnitureLease& lease) noexcept
    {
        lease={};if(!actor||!actor->IsPlayerRef())return;
        const auto& flags=RE::PlayerCharacter::GetSingleton()->GetPlayerRuntimeData().playerFlags;
        lease.active=true;lease.toPosition.Capture(flags.aiControlledToPos);lease.fromPosition.Capture(flags.aiControlledFromPos);
        lease.aiEnabled.Capture(actor->IsAIEnabled());
    }
    void RecordPlayerFurnitureWrite(RE::Actor* actor,Control::ActorInteractionPolicy::PlayerFurnitureLease& lease,bool entering) noexcept
    {
        if(!lease.active||!actor||!actor->IsPlayerRef())return;
        const auto& flags=RE::PlayerCharacter::GetSingleton()->GetPlayerRuntimeData().playerFlags;
        // Record only the channel that this particular native function writes.
        if(entering)lease.toPosition.Record(flags.aiControlledToPos);
        else lease.fromPosition.Record(flags.aiControlledFromPos);
        lease.aiEnabled.Record(actor->IsAIEnabled());
    }
    void ConfirmPlayerFurnitureEntry(RE::Actor*,Control::ActorInteractionPolicy::PlayerFurnitureLease&) noexcept
    {
        // ID39661 owns the normal ToPos -> seated and FromPos -> standing
        // transitions. Do not clear its flags on first observed animation.
    }
    void RestorePlayerFurniture(RE::Actor* actor,Control::ActorInteractionPolicy::PlayerFurnitureLease& lease) noexcept
    {
        if(!lease.active||!actor||!actor->IsPlayerRef())return;
        auto& flags=RE::PlayerCharacter::GetSingleton()->GetPlayerRuntimeData().playerFlags;
        if(lease.toPosition.MayRestore(flags.aiControlledToPos))flags.aiControlledToPos=lease.toPosition.baseline;
        if(lease.fromPosition.MayRestore(flags.aiControlledFromPos))flags.aiControlledFromPos=lease.fromPosition.baseline;
        // Activation may also run scripts. Restore only state that actually
        // changed during our writer; native SetAvoidanceDisabled is not EnableAI.
        // SetAIDriven(false) clears only the separate Package bit.
        const bool restoreAI=lease.aiEnabled.MayRestore(actor->IsAIEnabled());
        if(restoreAI)actor->EnableAI(lease.aiEnabled.baseline);
        spdlog::info("M1_ACTOR_INTERACTION player=00000014 operation=RESTORE_FURNITURE_STATE toPos={} fromPos={} actorAI={} actorAIRestored={}",static_cast<bool>(flags.aiControlledToPos),static_cast<bool>(flags.aiControlledFromPos),actor->IsAIEnabled(),restoreAI);
        lease={};
    }
    std::uint64_t BeginActivationEvidence(RE::Actor* actor,RE::TESObjectREFR* target) noexcept
    {return ActivationObserver().Begin(actor,target);}
    ActivationEvidence ReadActivationEvidence(std::uint64_t ticket) noexcept
    {return ActivationObserver().Read(ticket);}
    void EndActivationEvidence(std::uint64_t ticket) noexcept
    {ActivationObserver().End(ticket);}
    bool HasLinkedTeleportDoor(RE::TESObjectREFR* target) noexcept
    {
        if(Classify(target)!=Kind::Door)return false;
        const auto* extra=target->extraList.GetByType<RE::ExtraTeleport>();
        return extra&&extra->teleportData&&static_cast<bool>(extra->teleportData->linkedDoor);
    }
    bool Activate(RE::Actor* actor,RE::TESObjectREFR* target) noexcept
    {
        if(!actor||!target||REL::Module::get().version()!=SKSE::RUNTIME_SSE_1_5_97)return false;
        // Normal activation retains OnActivate/default processing and native
        // load-door behavior. A false result is not permission to retry: high
        // process NPC load doors can return false while starting teleport fade.
        return target->ActivateRef(actor,0,nullptr,1,false);
    }
    bool UseFurniture(RE::Actor* actor,RE::TESObjectREFR* target,Control::ActorMovementPolicy::Gait gait) noexcept
    {
        if(!actor||!actor->GetActorRuntimeData().currentProcess||Classify(target)!=Kind::Furniture||REL::Module::get().version()!=SKSE::RUNTIME_SSE_1_5_97)return false;
        if(actor->IsPlayerRef()){
            if(!PlayerFurnitureBridgeReady())return false;
            if(!ActorInteractionNavigation::FurnitureActivationReady(actor,target)){
                spdlog::warn("M1_ACTOR_INTERACTION player=00000014 target={:08X} operation=FURNITURE_ACTIVATION_BLOCKED reason=ENTRY_OUT_OF_REACH actorPositionWrite=0",target->GetFormID());return false;
            }
            ++g_furnitureRequest;g_furnitureUpdates=g_tfcPackageRetained=0;
            CameraCall camera;
            // TESFurniture::Activate calls the positioning request (39411),
            // then completes the furniture camera/entry setup. Calling 39411
            // alone omits that second half. Keep the whole vanilla activation
            // inside the camera lease; the host recovers after it returns.
            const auto* before=actor->GetCurrentPackage();
            const auto positionBefore=actor->GetPosition();
            const bool dispatched=target->ActivateRef(actor,0,nullptr,1,false);
            const auto positionActivated=actor->GetPosition();
            const auto& f=RE::PlayerCharacter::GetSingleton()->GetPlayerRuntimeData().playerFlags;
            auto occupied=actor->GetOccupiedFurniture().get();
            const auto* after=actor->GetCurrentPackage();
            // Adopt only the native positioning package for this exact object.
            // A different package installed by an OnActivate script is foreign.
            const bool positioning=f.aiControlledToPos&&after&&after!=before&&after->packLoc&&
                after->packLoc->data.refHandle==target->GetHandle();
            const bool started=positioning||occupied.get()==target;
            if(positioning){
                auto* own=actor->GetCurrentPackage();
                own->packData.packFlags.set(RE::PACKAGE_DATA::GeneralFlag::kPreferredSpeed);
                own->packData.maxSpeed=gait==Control::ActorMovementPolicy::Gait::Walk?
                    RE::PACKAGE_DATA::PreferredSpeed::kWalk:RE::PACKAGE_DATA::PreferredSpeed::kRun;
                // Do not execute a second, synchronous package step during
                // ActivateRef. The TFC missing-only frame driver owns the first
                // package update and then PlayerAIUpdate in the next Main tick.
                // That removes Cinema's forced same-call 32-52 unit correction.
                spdlog::info("M1_ACTOR_INTERACTION player=00000014 target={:08X} operation=NATIVE_ENTRY_DEFERRED package={:X} originDistance={:.2f} posture={} updateOwner=MAIN_MISSING_ONLY immediatePackageStep=0",target->GetFormID(),reinterpret_cast<std::uintptr_t>(own),actor->GetPosition().GetDistance(target->GetPosition()),static_cast<unsigned>(actor->GetSitSleepState()));
            }
            spdlog::info("M1_ACTOR_INTERACTION player=00000014 target={:08X} operation=NATIVE_PLAYER_ACTIVATE dispatchResult={} entryStarted={} toPos={} fromPos={} packageAI={} actorAI={}",target->GetFormID(),dispatched,started,static_cast<bool>(f.aiControlledToPos),static_cast<bool>(f.aiControlledFromPos),static_cast<bool>(f.aiControlledPackage),actor->IsAIEnabled());
            const auto afterPrime=actor->GetPosition();
            spdlog::info("M1_ACTOR_INTERACTION player=00000014 target={:08X} operation=NATIVE_FURNITURE_ALIGNMENT originBefore={:.2f} activateShift={:.2f} primeShift={:.2f} totalShift={:.2f} primeDelta=({:.2f},{:.2f},{:.2f}) primeHorizontal={:.2f} explicitCinemaPositionWrite=0",target->GetFormID(),positionBefore.GetDistance(target->GetPosition()),positionBefore.GetDistance(positionActivated),positionActivated.GetDistance(afterPrime),positionBefore.GetDistance(afterPrime),afterPrime.x-positionActivated.x,afterPrime.y-positionActivated.y,afterPrime.z-positionActivated.z,std::hypot(afterPrime.x-positionActivated.x,afterPrime.y-positionActivated.y));
            const auto* current=actor->GetCurrentPackage();
            const auto liveFurniture=actor->GetOccupiedFurniture().get();
            return dispatched&&started&&(current==after||current==before||liveFurniture.get()==target);
        }
        // SE 1.5.97 TESFurniture::Activate (0x21A4B0) explicitly rejects any
        // activator other than Player. NPCs need an engine-created UseItemAt
        // package. ID 28732 -> SetPackType(8) constructs its data, location and
        // reference target; never fabricate an uninitialized generic package.
        using CreatePackage=RE::TESPackage*(std::uint32_t);
        static REL::Relocation<CreatePackage> create{REL::ID(28732)};
        auto* package=create(static_cast<std::uint32_t>(RE::PACKAGE_PROCEDURE_TYPE::kUseItemAt));
        if(!package)return false;
        if(!package->data||!package->packLoc||!package->packTarg||package->packData.packType!=RE::PACKAGE_PROCEDURE_TYPE::kUseItemAt){delete package;return false;}
        package->packLoc->locType=RE::PackageLocation::Type::kNearReference;
        package->packLoc->data.refHandle=target->GetHandle();package->packLoc->rad=192;
        // Native PackageTarget type 0 is a concrete reference handle, not its
        // base form. Use exactly the selected chair/bed/workstation.
        package->packTarg->targType=0;package->packTarg->target.handle=target->GetHandle();package->packTarg->value=1;
        auto& data=package->packData;
        data.packFlags.set(RE::PACKAGE_DATA::GeneralFlag::kPreferredSpeed,RE::PACKAGE_DATA::GeneralFlag::kMustComplete,
            RE::PACKAGE_DATA::GeneralFlag::kIgnoreCombat,RE::PACKAGE_DATA::GeneralFlag::kNoCombatAlert);
        data.maxSpeed=gait==Control::ActorMovementPolicy::Gait::Walk?RE::PACKAGE_DATA::PreferredSpeed::kWalk:RE::PACKAGE_DATA::PreferredSpeed::kRun;
        data.interruptOverrideType=RE::PACK_INTERRUPT_TARGET::kNone;data.foBehaviorFlags=RE::PACKAGE_DATA::InterruptFlag::kNone;
        auto& schedule=package->packSched.psData;
        schedule.month=schedule.date=schedule.hour=schedule.minute=-1;
        schedule.dayOfWeek=RE::PACK_SCHED_DATA::DayOfWeek::kAny;schedule.duration=0;
        const auto expected=reinterpret_cast<std::uintptr_t>(package);
        actor->PutCreatedPackage(package,true,true,false); // engine owns disposal from here
        const bool committed=reinterpret_cast<std::uintptr_t>(actor->GetCurrentPackage())==expected;
        spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} operation=FURNITURE_PACKAGE committed={} package={:X} factory=NATIVE_28732 kind=8 targetType=0",actor->GetFormID(),target->GetFormID(),committed,expected);
        return committed;
    }
}
