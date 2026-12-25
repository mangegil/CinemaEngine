#include "Skyrim/ThirdPersonHooks.h"

#include "Skyrim/PlayerCameraBackend.h"
#include "Host/GameplayCameraHost.h"

#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

#include <Windows.h>

#include <atomic>

namespace Cinema::Skyrim
{
    namespace
    {
        std::atomic_bool installed{};

        [[nodiscard]] bool Executable(std::uintptr_t address) noexcept
        {
            MEMORY_BASIC_INFORMATION info{};
            if (::VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) != sizeof(info)) return false;
            if (info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
            const DWORD p = info.Protect & 0xFFU;
            return p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
        }

        struct UpdateHook final
        {
            static void Thunk(RE::ThirdPersonState* self, RE::BSTSmartPointer<RE::TESCameraState>& nextState)
            {
                auto& gameplayHost = Cinema::Host::GameplayCameraHost::GetSingleton();
                auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();

                // BF23: ThirdPersonState remains gameplay authority.  Run the
                // native update first so PlayerControls, actor locomotion, zoom,
                // collision state and every other gameplay camera consumer see a
                // normal Skyrim frame.  Cinema writes only the final rendered
                // camera transform afterwards; it never injects world-space pose
                // into ThirdPersonState::GetRotation/GetTranslation.
                gameplayHost.ObserveBegin(self);
                backend.ObserveGameplayState(self);
                Original(self, nextState);
                gameplayHost.ObserveBegin(self);
                backend.ObserveGameplayState(self);
                backend.AfterGameplayUpdate(self);
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };
    }

    bool ThirdPersonHooks::Install() noexcept
    {
        if (installed.load(std::memory_order_acquire)) return true;
        if (REL::Module::get().version() != REL::Version{ 1, 5, 97, 0 }) return false;

        REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_ThirdPersonState[0] };
        const auto table = reinterpret_cast<const std::uintptr_t*>(vtable.address());
        constexpr std::size_t slot = 3;
        if (!Executable(table[slot])) return false;

        UpdateHook::Original = vtable.write_vfunc(slot, UpdateHook::Thunk);
        installed.store(true, std::memory_order_release);
        spdlog::info("REL-HOST-02 PASS M1 ThirdPerson vfunc guard slot=3 finalCameraWriter=POST_UPDATE nativeTfc=0 statePoseInjection=0");
        return true;
    }

    bool ThirdPersonHooks::IsInstalled() noexcept
    {
        return installed.load(std::memory_order_acquire);
    }
}
