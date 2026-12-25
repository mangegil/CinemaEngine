#include "Skyrim/CombatAIGate.h"
#include "Control/CombatAIGatePolicy.h"
#include "RE/Skyrim.h"
#include <Windows.h>
#include <atomic>

static_assert(CINEMA_ACTOR_BEHAVIOR_REV==0x0008);
namespace Cinema::Skyrim
{
    namespace
    {
        Control::CombatAIGatePolicy gate;
        std::atomic_bool installed{};
        constexpr std::size_t kCombatUpdateSlot=0xE4;
        bool Executable(std::uintptr_t address) noexcept
        {
            MEMORY_BASIC_INFORMATION info{};
            if(::VirtualQuery(reinterpret_cast<const void*>(address),&info,sizeof(info))!=sizeof(info))return false;
            if(info.State!=MEM_COMMIT||(info.Protect&(PAGE_GUARD|PAGE_NOACCESS))!=0)return false;
            const DWORD p=info.Protect&0xFFU;
            return p==PAGE_EXECUTE||p==PAGE_EXECUTE_READ||p==PAGE_EXECUTE_READWRITE||p==PAGE_EXECUTE_WRITECOPY;
        }
        bool LiveNPC(RE::Actor* actor) noexcept
        {
            if(!actor||actor->IsPlayerRef()||actor->IsDisabled()||actor->IsMarkedForDeletion()||!actor->IsAIEnabled())return false;
            const auto life=static_cast<unsigned>(actor->GetLifeState());
            if(life!=0U&&life!=9U)return false;
            return actor->Get3D()&&actor->GetParentCell()&&actor->GetParentCell()->IsAttached();
        }
        template<unsigned Index> struct UpdateCombatHook final
        {
            static void Thunk(RE::Actor* actor)
            {
                // No main-thread leases, UI, animation owners or controller
                // pointers are read from the combat worker.
                const bool npc=actor&&!actor->IsPlayerRef();
                const bool eligible=npc&&(!gate.Active()||LiveNPC(actor));
                gate.Dispatch(eligible,[&]{Original(actor);});
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };
    }
    bool CombatAIGate::Install() noexcept
    {
        if(IsInstalled())return true;
        if(REL::Module::get().version()!=REL::Version{1,5,97,0})return false;
        REL::Relocation<std::uintptr_t> actorTable{RE::VTABLE_Actor[0]},characterTable{RE::VTABLE_Character[0]};
        const auto* a=reinterpret_cast<const std::uintptr_t*>(actorTable.address());
        const auto* c=reinterpret_cast<const std::uintptr_t*>(characterTable.address());
        if(!Executable(a[kCombatUpdateSlot])||!Executable(c[kCombatUpdateSlot]))return false;
        UpdateCombatHook<0>::Original=actorTable.write_vfunc(kCombatUpdateSlot,UpdateCombatHook<0>::Thunk);
        UpdateCombatHook<1>::Original=characterTable.write_vfunc(kCombatUpdateSlot,UpdateCombatHook<1>::Thunk);
        installed.store(true,std::memory_order_release);
        spdlog::info("M1_COMBAT_AI gate=INSTALLED target=Actor+Character::UpdateCombat slot=0xE4 scope=LIVE_NPC originalChain=PRESERVED controllerDereference=0 animationUpdate=UNCHANGED");
        return true;
    }
    bool CombatAIGate::IsInstalled() noexcept {return installed.load(std::memory_order_acquire);}
    bool CombatAIGate::BeginSession() noexcept {if(!IsInstalled())return false;gate.Begin();return true;}
    void CombatAIGate::EndSession() noexcept {gate.End();}
    bool CombatAIGate::Active() noexcept {return gate.Active();}
    bool CombatAIGate::Quiescent() noexcept {return gate.Quiescent();}
    std::uint64_t CombatAIGate::Suppressed() noexcept {return gate.Suppressed();}
}
