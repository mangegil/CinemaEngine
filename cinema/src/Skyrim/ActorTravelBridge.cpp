#include "Skyrim/ActorTravelBridge.h"
#include "Control/ActorBehaviorPolicy.h"
#include "RE/P/PackageLocation.h"
#include "RE/F/FunctionArguments.h"
#include "RE/S/SkyrimVM.h"
#include "RE/I/IVirtualMachine.h"
#include "RE/I/IObjectHandlePolicy.h"
#include "RE/I/IStackCallbackFunctor.h"
#include "RE/V/Variable.h"
#include "RE/O/Object.h"
#include <atomic>
#include <array>
#include <cstddef>
#include <cstring>
#include <exception>

namespace Cinema::Skyrim::ActorTravelBridge
{
    namespace {
        std::atomic<std::uint64_t> g_pathSeq{0};
        std::atomic<std::uint64_t> g_activePath{0};
        // Atomic pair (ticket << 2) | 1=success, 2=failure.
        std::atomic<std::uint64_t> g_pathOutcome{0};
        // Native SE 1.5.97 evidence: Papyrus Actor.PathToReference calls ID
        // 36869 from ID 53910 + 0x39. ID 36869 validates [0,1], constructs a
        // PathingRequest, then submits it at +0x28B to ID 36785. Its private
        // MovementParameters are at request +0xF8. Native ID 36807 builds the
        // Run parameters with linear fields +0x10/+0x1C = 2.0, retaining the
        // engine's race-aware rotation and intrusive reference ownership.
        // No actor process, race data, graph flag or shared movement form is
        // modified here. The request is still private until OriginalSubmit.
        std::atomic<std::uint64_t> g_pendingRunPath{0},g_appliedRunPath{0};
        std::atomic<std::uintptr_t> g_runActor{0},g_runTarget{0};
        std::atomic<std::uint32_t> g_runTargetId{0};
        SKSE::Trampoline g_runTrampoline{"Cinema Owned Run Path"};
        bool g_runBridgeReady{};
        struct NativeRunScope final {RE::Actor* actor{};std::uint64_t ticket{};};
        thread_local const NativeRunScope* g_nativeRunScope{};
        struct NativeRequestView final {std::byte prefix[0xF8];void* parameters;};
        struct NativeParametersView final {
            std::uintptr_t vtable;
            std::byte prefix[8];
            float linearSpeed,rotationX,rotationY,linearSpeedSecondary,rotationZ;
        };
        static_assert(offsetof(NativeRequestView,parameters)==0xF8);
        static_assert(offsetof(NativeParametersView,linearSpeed)==0x10);
        static_assert(offsetof(NativeParametersView,linearSpeedSecondary)==0x1C);
        using NativePath = std::int32_t(RE::Actor*,RE::TESObjectREFR*,float);
        using NativeSubmit = bool(RE::Actor*,NativeRequestView**);
        NativePath* g_originalPath{};
        NativeSubmit* g_originalSubmit{};

        bool SubmitOwnedRunPath(RE::Actor* actor,NativeRequestView** request) noexcept
        {
            const auto* scope=g_nativeRunScope;
            if(!scope)return g_originalSubmit(actor,request);
            if(scope->actor!=actor||g_activePath.load(std::memory_order_acquire)!=scope->ticket)
                return false; // STOP/retarget won the race; never submit a stale Run.
            auto* path=request?*request:nullptr;
            auto* parameters=path?static_cast<NativeParametersView*>(path->parameters):nullptr;
            static REL::Relocation<std::uintptr_t> nativeParameters{RE::VTABLE_MovementParameters[0]};
            if(!parameters||parameters->vtable!=nativeParameters.address()){
                spdlog::error("M1_ACTOR_RUN_PATH ticket={} operation=REJECT reason=NATIVE_PARAMETER_LAYOUT",scope->ticket);
                return false;
            }
            const float before=parameters->linearSpeed;
            using BuildNativeRunParameters = void(RE::Actor*,void**);
            static REL::Relocation<BuildNativeRunParameters> buildRun{REL::ID(36807)};
            buildRun(actor,&path->parameters); // native smart-pointer assignment
            parameters=static_cast<NativeParametersView*>(path->parameters);
            if(!parameters||parameters->vtable!=nativeParameters.address()||
                parameters->linearSpeed!=2.0F||parameters->linearSpeedSecondary!=2.0F){
                spdlog::error("M1_ACTOR_RUN_PATH ticket={} operation=REJECT reason=NATIVE_RUN_FACTORY",scope->ticket);
                return false;
            }
            if(g_activePath.load(std::memory_order_acquire)!=scope->ticket)return false;
            const float linear=parameters->linearSpeed,secondary=parameters->linearSpeedSecondary;
            const bool submitted=g_originalSubmit(actor,request);
            if(submitted)g_appliedRunPath.store(scope->ticket,std::memory_order_release);
            spdlog::info("M1_ACTOR_RUN_PATH player=00000014 ticket={} operation=SUBMIT nativeRunFactory=36807 before={:.2f} linear={:.2f} secondary={:.2f} submitted={} writer=PRIVATE_PATH_REQUEST sharedFormWrite=0",
                scope->ticket,before,linear,secondary,submitted);
            return submitted;
        }
        std::int32_t BuildOwnedRunPath(RE::Actor* actor,RE::TESObjectREFR* target,float wireSpeed) noexcept
        {
            const auto ticket=Control::ActorMovementPolicy::RunPathWireTicket(wireSpeed);
            if(!ticket)return g_originalPath(actor,target,wireSpeed);
            auto pending=g_pendingRunPath.load(std::memory_order_acquire);
            const bool sameActor=actor&&actor->IsPlayerRef()&&
                reinterpret_cast<std::uintptr_t>(actor)==g_runActor.load(std::memory_order_relaxed);
            const bool sameTarget=target&&
                reinterpret_cast<std::uintptr_t>(target)==g_runTarget.load(std::memory_order_relaxed)&&
                target->GetFormID()==g_runTargetId.load(std::memory_order_relaxed);
            if(!Control::ActorMovementPolicy::AcceptRunPathToken(ticket,
                    g_activePath.load(std::memory_order_acquire),pending,sameActor,sameTarget)||
                !g_pendingRunPath.compare_exchange_strong(pending,0,std::memory_order_acq_rel)){
                spdlog::info("M1_ACTOR_RUN_PATH ticket={} operation=DISCARD reason=STALE_OR_FOREIGN",ticket);
                return -1; // tagged calls are invalid vanilla percentages anyway
            }
            const NativeRunScope scope{actor,ticket};
            const auto* previous=g_nativeRunScope;
            g_nativeRunScope=&scope;
            const auto result=g_originalPath(actor,target,1.0F);
            g_nativeRunScope=previous;
            return result;
        }
        bool EnsureOwnedRunPathBridge() noexcept
        {
            if(g_runBridgeReady)return true;
            if(REL::Module::get().version()!=SKSE::RUNTIME_SSE_1_5_97)return false;
            const auto wrapper=REL::ID(53910).address();
            const auto path=REL::ID(36869).address();
            const auto submit=REL::ID(36785).address();
            const auto factory=REL::ID(36807).address();
            const auto matchesCall=[](std::uintptr_t site,std::uintptr_t target){
                if(*reinterpret_cast<const std::uint8_t*>(site)!=0xE8)return false;
                std::int32_t relative{};std::memcpy(&relative,reinterpret_cast<const void*>(site+1),sizeof(relative));
                return site+5+relative==target;
            };
            constexpr std::array<std::uint8_t,9> factoryPrefix{0x40,0x56,0x57,0x41,0x56,0x48,0x83,0xEC,0x30};
            if(!matchesCall(wrapper+0x39,path)||!matchesCall(path+0x28B,submit)||
                std::memcmp(reinterpret_cast<const void*>(factory),factoryPrefix.data(),factoryPrefix.size())!=0){
                spdlog::error("M1_ACTOR_RUN_PATH install=REJECT reason=NATIVE_PROFILE_MISMATCH fallback=NONE");
                return false;
            }
            std::array<std::uint8_t,5> wrapperBytes{},submitBytes{};
            std::memcpy(wrapperBytes.data(),reinterpret_cast<const void*>(wrapper+0x39),wrapperBytes.size());
            std::memcpy(submitBytes.data(),reinterpret_cast<const void*>(path+0x28B),submitBytes.size());
            try {
                g_runTrampoline.create(64);
                g_originalSubmit=reinterpret_cast<NativeSubmit*>(
                    g_runTrampoline.write_call<5>(path+0x28B,SubmitOwnedRunPath));
                g_originalPath=reinterpret_cast<NativePath*>(
                    g_runTrampoline.write_call<5>(wrapper+0x39,BuildOwnedRunPath));
                g_runBridgeReady=true;
            }catch(const std::exception& e){
                REL::safe_write(wrapper+0x39,wrapperBytes.data(),wrapperBytes.size());
                REL::safe_write(path+0x28B,submitBytes.data(),submitBytes.size());
                spdlog::error("M1_ACTOR_RUN_PATH install=REJECT reason=TRAMPOLINE error={}",e.what());
                return false;
            }
            spdlog::info("M1_ACTOR_RUN_PATH install=READY profile=SE_1_5_97 taggedTicket=1 privateRequest=1 nativeRunFactory=36807 npcMutation=0 walkSprintMutation=0");
            return true;
        }
        class PlayerPathCompletion final : public RE::BSScript::IStackCallbackFunctor
        {
        public:
            PlayerPathCompletion(std::uint64_t ticket,std::uint32_t actor,std::uint32_t target,float speed) noexcept :
                ticket_(ticket),actor_(actor),target_(target),speed_(speed){}
            void operator()(RE::BSScript::Variable result) override
            {
                const bool typed=result.IsBool();
                const bool reached=typed&&result.GetBool();
                const bool current=g_activePath.load(std::memory_order_acquire)==ticket_;
                if(current)g_pathOutcome.store((ticket_<<2)|(reached?1ULL:2ULL),std::memory_order_release);
                spdlog::info("M1_ACTOR_TRAVEL actor={:08X} target={:08X} callback=PATH_TO_REFERENCE_RETURN ticket={} nativeBoolValid={} nativeReached={} active={} speed={} outcome={}",
                    actor_,target_,ticket_,typed,reached,current,speed_,
                    current?(typed?(reached?"REACHED":"FAILED_OR_INTERRUPTED"):"BAD_RETURN_TYPE"):"SUPERSEDED");
            }
            void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>& object) override
            {object_=object;}
        private:
            std::uint64_t ticket_{};
            std::uint32_t actor_{},target_{};
            float speed_{};
            RE::BSTSmartPointer<RE::BSScript::Object> object_{};
        };
    }
    bool InstallPlayerRunPathBridge() noexcept
    {return EnsureOwnedRunPathBridge();}
    PlayerPathReply GetPlayerPathReply() noexcept
    {
        const auto ticket=g_activePath.load(std::memory_order_acquire);
        const auto outcome=g_pathOutcome.load(std::memory_order_acquire);
        const bool matched=ticket!=0&&(outcome>>2)==ticket;
        return {ticket,matched,matched&&(outcome&3ULL)==1ULL};
    }
    void InvalidatePlayerPathReply() noexcept
    {
        g_activePath.store(0,std::memory_order_release);
        g_pathOutcome.store(0,std::memory_order_release);
        g_pendingRunPath.store(0,std::memory_order_release);
        g_appliedRunPath.store(0,std::memory_order_release);
    }
    bool PlayerRunParametersApplied(std::uint64_t ticket) noexcept
    {return ticket!=0&&g_activePath.load(std::memory_order_acquire)==ticket&&
        g_appliedRunPath.load(std::memory_order_acquire)==ticket;}
    bool IsTravel(RE::Actor* actor) noexcept
    {const auto* p=actor?actor->GetCurrentPackage():nullptr;return p&&p->packData.packType==RE::PACKAGE_PROCEDURE_TYPE::kTravel;}
    bool StartPlayerPath(RE::Actor* actor,RE::TESObjectREFR* target,Control::ActorMovementPolicy::Gait gait) noexcept
    {
        if(!actor||!actor->IsPlayerRef()||!target||REL::Module::get().version()!=SKSE::RUNTIME_SSE_1_5_97)return false;
        const bool nativeRun=Control::ActorMovementPolicy::UsePlayerRunPathParameters(gait);
        if(nativeRun&&!g_runBridgeReady)return false;
        // Native Actor::PutCreatedPackage drops Player's interrupt in ~0.11s
        // under TFC. PathToReference is Skyrim's own navmesh pathing API for
        // AI-driven Player, dispatched as its native latent Papyrus method.
        auto* skyrimVM=RE::SkyrimVM::GetSingleton();
        auto* vm=skyrimVM?skyrimVM->impl.get():nullptr;
        auto* handles=vm?vm->GetObjectHandlePolicy():nullptr;
        if(!handles){
            spdlog::error("M1_ACTOR_TRAVEL actor=00000014 result=REJECT transport=PAPYRUS_PATH_TO_REFERENCE reason=VM_UNAVAILABLE");
            return false;
        }
        const auto handle=handles->GetHandleForObject(RE::FormType::ActorCharacter,actor);
        if(handle==handles->EmptyHandle()||!handles->IsHandleObjectAvailable(handle)){
            spdlog::error("M1_ACTOR_TRAVEL actor=00000014 result=REJECT transport=PAPYRUS_PATH_TO_REFERENCE reason=ACTOR_VM_HANDLE");
            return false;
        }
        const auto ticket=g_pathSeq.fetch_add(1,std::memory_order_relaxed)+1ULL;
        if(nativeRun&&ticket>Control::ActorMovementPolicy::kMaxRunPathTicket)return false;
        g_pendingRunPath.store(0,std::memory_order_release);
        g_appliedRunPath.store(0,std::memory_order_release);
        g_pathOutcome.store(0,std::memory_order_release);
        g_runActor.store(reinterpret_cast<std::uintptr_t>(actor),std::memory_order_relaxed);
        g_runTarget.store(reinterpret_cast<std::uintptr_t>(target),std::memory_order_relaxed);
        g_runTargetId.store(target->GetFormID(),std::memory_order_relaxed);
        g_activePath.store(ticket,std::memory_order_release);
        if(nativeRun)g_pendingRunPath.store(ticket,std::memory_order_release);
        const float walkRun=Control::ActorMovementPolicy::PlayerPathSpeed(gait);
        const float wireSpeed=nativeRun?Control::ActorMovementPolicy::RunPathWireToken(ticket):walkRun;
        RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> result(
            new PlayerPathCompletion(ticket,actor->GetFormID(),target->GetFormID(),walkRun));
        const bool queued=vm->DispatchMethodCall(handle,RE::BSFixedString("Actor"),RE::BSFixedString("PathToReference"),
            RE::MakeFunctionArguments(static_cast<RE::TESObjectREFR*>(target),static_cast<float>(wireSpeed)),result);
        if(!queued)InvalidatePlayerPathReply();
        spdlog::info("M1_ACTOR_TRAVEL actor=00000014 target={:08X} result={} transport=PAPYRUS_PATH_TO_REFERENCE speed={} vmHandle={:X} ticket={} callback=ATTACHED navmesh=1 playerAI=1 taggedRun={} nativeRunLinear={:.1f}",
            target->GetFormID(),queued?"QUEUED":"REJECT",walkRun,handle,ticket,nativeRun,nativeRun?2.0F:1.0F);
        return queued;
    }
    bool Start(RE::Actor* actor,RE::TESObjectREFR* target,Control::ActorMovementPolicy::Gait gait,bool allowSneaking) noexcept
    {
        if(!actor||!target||REL::Module::get().version()!=SKSE::RUNTIME_SSE_1_5_97)return false;
        // The pinned SDK calls PKDT's package kind PACKAGE_PROCEDURE_TYPE too.
        // Kind 6 is Travel, but cached procedure 6 is FollowWithEscort (Travel=0).
        // SE ID 28732 calls SetPackType and the native location constructor.
        // Leave procedureType to Skyrim; a generic form plus field assignments
        // bypasses that setup and can commit a package which never travels.
        using CreatePackage = RE::TESPackage*(std::uint32_t);
        static REL::Relocation<CreatePackage> createPackage{REL::ID(28732)};
        auto* package=createPackage(static_cast<std::uint32_t>(RE::PACKAGE_PROCEDURE_TYPE::kTravel));
        if(!package){spdlog::error("M1_ACTOR_TRAVEL actor={:08X} result=REJECT reason=PACKAGE_FACTORY",actor->GetFormID());return false;}
        if(!package->packLoc||package->packData.packType!=RE::PACKAGE_PROCEDURE_TYPE::kTravel) {
            spdlog::error("M1_ACTOR_TRAVEL actor={:08X} result=REJECT reason=NATIVE_PACKAGE_INITIALIZATION",actor->GetFormID());
            delete package;return false;
        }
        auto* location=package->packLoc;
        location->locType=RE::PackageLocation::Type::kNearReference;
        location->rad=target->As<RE::Actor>()?96U:24U;
        location->data.refHandle=target->GetHandle();
        auto& data=package->packData;
        data.interruptOverrideType=RE::PACK_INTERRUPT_TARGET::kNone;
        // A one-shot cinematic path should run to its goal rather than losing
        // priority on the next normal package evaluation. 'ContinueIfPCNear'
        // is unrelated to explicitly owned Travel (and applies oddly to Player).
        data.packFlags.set(RE::PACKAGE_DATA::GeneralFlag::kPreferredSpeed,
                           RE::PACKAGE_DATA::GeneralFlag::kMustComplete,
                           RE::PACKAGE_DATA::GeneralFlag::kIgnoreCombat,
                           RE::PACKAGE_DATA::GeneralFlag::kNoCombatAlert);
        // A drawn actor retains that stance during the explicitly requested
        // travel. No draw/sheathe event or combat-stop operation is issued.
        if(Control::ActorBehaviorPolicy::IntendedWeapon(static_cast<std::uint32_t>(actor->AsActorState()->GetWeaponState()))==3U)data.packFlags.set(RE::PACKAGE_DATA::GeneralFlag::kWeaponDrawn);
        // AllowSneaking is permissive: an already-crouched actor may keep crouching;
        // it does not force an upright actor into a sneak.
        if(allowSneaking&&gait!=Control::ActorMovementPolicy::Gait::Sprint&&actor->AsActorState()->IsSneaking())
            data.packFlags.set(RE::PACKAGE_DATA::GeneralFlag::kAlwaysSneak);
        data.maxSpeed=gait==Control::ActorMovementPolicy::Gait::Walk?
            RE::PACKAGE_DATA::PreferredSpeed::kWalk:RE::PACKAGE_DATA::PreferredSpeed::kRun;
        data.foBehaviorFlags=RE::PACKAGE_DATA::InterruptFlag::kNone;
        auto& schedule=package->packSched.psData;
        schedule.month=schedule.date=schedule.hour=schedule.minute=-1;
        schedule.dayOfWeek=RE::PACK_SCHED_DATA::DayOfWeek::kAny;schedule.duration=0;
        const auto expected=reinterpret_cast<std::uintptr_t>(package);
        const auto locationType=static_cast<unsigned>(location->locType.get());
        const auto preferredSpeed=static_cast<unsigned>(data.maxSpeed.get());
        // 0xDF in the pinned Actor/Character table: engine-created interrupt.
        // From this boundary the engine owns disposal, including a rejection.
        // Package's fourth native argument explicitly permits leaving
        // furniture. Let Skyrim perform its own get-up transition; no snap.
        const bool exitFurniture=static_cast<unsigned>(actor->GetSitSleepState())!=0U;
        actor->PutCreatedPackage(package,true,true,exitFurniture);
        auto* running=actor->GetCurrentPackage();
        const bool committed=reinterpret_cast<std::uintptr_t>(running)==expected&&IsTravel(actor);
        spdlog::info("M1_ACTOR_TRAVEL actor={:08X} target={:08X} result={} expectedPackage={:X} runningPackage={:X} runningType={} locationType={} preferredSpeed={} procedure={} factory=NATIVE_28732 mustComplete=1 allowFromFurniture={} allowSneaking={} sneakAtStart={} goal=({:.2f},{:.2f},{:.2f})",
            actor->GetFormID(),target->GetFormID(),committed?"COMMITTED":"NOT_COMMITTED",expected,reinterpret_cast<std::uintptr_t>(running),
            running?static_cast<unsigned>(running->packData.packType.get()):255U,locationType,preferredSpeed,
            running?static_cast<unsigned>(running->procedureType.get()):~0U,
            exitFurniture,allowSneaking,actor->AsActorState()->IsSneaking(),target->GetPosition().x,target->GetPosition().y,target->GetPosition().z);
        return committed;
    }
    bool RequestSprint(RE::Actor* actor) noexcept
    {return actor&&actor->NotifyAnimationGraph(RE::BSFixedString("SprintStart"));}
    void EndSprint(RE::Actor* actor) noexcept
    {if(actor)(void)actor->NotifyAnimationGraph(RE::BSFixedString("SprintStop"));}
}
