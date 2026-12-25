#include "Skyrim/FreeCameraHooks.h"

#include "Compat/FreeFlyCamAdapter.h"
#include "Host/CinemaTFCHost.h"
#include "Skyrim/PlayerCameraBackend.h"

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

        void ClearSharedLook() noexcept
        {
            if (auto* controls = RE::PlayerControls::GetSingleton()) {
                controls->data.lookInputVec = {};
                controls->data.prevLookVec = {};
            }
        }

        struct BeginHook final
        {
            static void Thunk(RE::FreeCameraState* self)
            {
                auto& ffc = Cinema::Compat::FreeFlyCamAdapter::GetSingleton();
                const bool cinemaOwned = ffc.CinemaLifecycleOwned();
                if (cinemaOwned) {
                    if (ffc.NativeBegin()) ffc.NativeBegin()(self);
                    else Original(self);
                    Cinema::Host::CinemaTFCHost::GetSingleton().ObserveBegin(self);
                    return;
                }

                // External/native TFC must remain a transparent pass-through.
                // FreeFlyCam 13.2.5 has a proven gamepad-disabled null-XInput
                // entry hazard at +0x2D37; guard only this synchronous Begin.
                const bool xinputGuard = ffc.BeginExternalEntryXInputGuard();
                Original(self);
                if (xinputGuard) ffc.EndExternalEntryXInputGuard();
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        struct EndHook final
        {
            static void Thunk(RE::FreeCameraState* self)
            {
                Cinema::Skyrim::PlayerCameraBackend::GetSingleton().OnNativeEnd(self);
                auto& ffc = Cinema::Compat::FreeFlyCamAdapter::GetSingleton();
                const bool cinemaOwned = ffc.CinemaLifecycleOwned();
                if (cinemaOwned && ffc.NativeEnd()) ffc.NativeEnd()(self);
                else Original(self);
                if (cinemaOwned) Cinema::Host::CinemaTFCHost::GetSingleton().ObserveEnd(self);
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        struct UpdateHook final
        {
            static void Thunk(RE::FreeCameraState* self, RE::BSTSmartPointer<RE::TESCameraState>& nextState)
            {
                auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
                if (!backend.WriterActive()) {
                    Original(self, nextState);
                    return;
                }
                ClearSharedLook();
                backend.BeforeUpdate(self);
                Original(self, nextState);
                if (!backend.WriterActive()) return;
                ClearSharedLook();
                const auto* timer = RE::BSTimer::GetSingleton();
                const float realDt = timer ? timer->realTimeDelta : RE::Main::QFrameAnimTime();
                backend.AfterUpdate(self, realDt);
                if (backend.WriterActive()) ClearSharedLook();
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        struct RotationHook final
        {
            static void Thunk(RE::FreeCameraState* self, RE::NiQuaternion& rotation)
            {
                auto& ffc = Cinema::Compat::FreeFlyCamAdapter::GetSingleton();
                auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
                // Native yaw/pitch generation must see Cinema's committed
                // FreeCameraState::rotation. This is the missing rendered-AIM
                // path from rejected F3A-R001.
                if (backend.WriterActive() && ffc.CinemaLifecycleOwned() && ffc.NativeRotation()) ffc.NativeRotation()(self, rotation);
                else Original(self, rotation);
                (void)backend.OverrideRotation(self, rotation);
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        struct TranslationHook final
        {
            static void Thunk(RE::FreeCameraState* self, RE::NiPoint3& translation)
            {
                Original(self, translation);
                (void)Cinema::Skyrim::PlayerCameraBackend::GetSingleton().OverrideTranslation(self, translation);
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };
    }

    bool FreeCameraHooks::Install() noexcept
    {
        if (installed.load(std::memory_order_acquire)) return true;
        if (REL::Module::get().version() != REL::Version{ 1, 5, 97, 0 }) return false;
        REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_FreeCameraState[0] };
        const auto table = reinterpret_cast<const std::uintptr_t*>(vtable.address());
        constexpr std::size_t slots[]{ 1, 2, 3, 4, 5 };
        for (auto slot : slots) if (!Executable(table[slot])) return false;
        BeginHook::Original = vtable.write_vfunc(1, BeginHook::Thunk);
        EndHook::Original = vtable.write_vfunc(2, EndHook::Thunk);
        UpdateHook::Original = vtable.write_vfunc(3, UpdateHook::Thunk);
        RotationHook::Original = vtable.write_vfunc(4, RotationHook::Thunk);
        TranslationHook::Original = vtable.write_vfunc(5, TranslationHook::Thunk);
        installed.store(true, std::memory_order_release);
        spdlog::info("REL-HOST-01 PASS M1 FreeCamera vfunc guard slots=1..5 renderedAimOverride=1");
        return true;
    }

    bool FreeCameraHooks::IsInstalled() noexcept { return installed.load(std::memory_order_acquire); }
}
