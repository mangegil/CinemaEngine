#pragma once

#include "RE/Skyrim.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>

namespace Cinema::Compat
{
    class FreeFlyCamAdapter final
    {
    public:
        using LifecycleFn = void (*)(RE::FreeCameraState*);
        using RotationFn = void (*)(RE::FreeCameraState*, RE::NiQuaternion&);

        static FreeFlyCamAdapter& GetSingleton() noexcept;
        void Probe() noexcept;

        [[nodiscard]] bool Available() const noexcept { return profileMatched_ && helperGateInstalled_; }
        [[nodiscard]] LifecycleFn NativeBegin() const noexcept { return nativeBegin_; }
        [[nodiscard]] LifecycleFn NativeEnd() const noexcept { return nativeEnd_; }
        [[nodiscard]] RotationFn NativeRotation() const noexcept { return nativeRotation_; }

        // true  = Cinema owns an internal native TFC lifecycle; FreeFlyCam's
        //         helper/input path is parked.
        // false = FreeFlyCam may own External Free.
        void SetCinemaLifecycleOwnership(bool owned) noexcept;
        [[nodiscard]] bool CinemaLifecycleOwned() const noexcept { return cinemaLifecycleOwned_.load(std::memory_order_acquire); }

        // External Free keeps its lifecycle while P toggles only input/UI
        // ownership. This mirrors the proven legacy pointer contract.
        void SetExternalInputPaused(bool paused) noexcept;
        [[nodiscard]] bool ExternalInputPaused() const noexcept { return externalInputPaused_.load(std::memory_order_acquire); }

        void MarkExternalActive(bool active) noexcept;
        [[nodiscard]] bool ExternalActive() const noexcept { return externalActive_.load(std::memory_order_acquire); }
        [[nodiscard]] std::uint64_t CompatToken() const noexcept { return ExternalActive() ? 1ULL : 0ULL; }

        // Directly enter/leave through PlayerCamera. Because Cinema hooks the
        // FreeCamera vtable after FreeFlyCam, lifecycleOwned=false chains into
        // FreeFlyCam's verified wrapper rather than injecting a private hotkey.
        [[nodiscard]] bool EnterExternalFree() noexcept;
        [[nodiscard]] bool ExitExternalFree() noexcept;

        // Exact FreeFlyCam 13.2.5 XInput entry guard. The legacy runtime
        // proved that direct/synchronous TFC Begin can hit a null XInput
        // delegate at FreeFlyCam+0x2D37 when Skyrim gamepad input is disabled.
        // Scope the guard only around the external FreeFlyCam Begin call.
        [[nodiscard]] bool BeginExternalEntryXInputGuard() noexcept;
        void EndExternalEntryXInputGuard() noexcept;

    private:
        using InputOwnershipFn = void (*)(void*, bool);
        using UpdateHelperFn = void (*)();

        [[nodiscard]] bool DetectExactProfile() noexcept;
        [[nodiscard]] bool InstallHelperGate() noexcept;
        [[nodiscard]] bool ApplyPluginInputOwnership(bool enabled) noexcept;
        [[nodiscard]] static bool Executable(const void* ptr) noexcept;
        [[nodiscard]] static bool InsideModule(const void* ptr, HMODULE module) noexcept;
        [[nodiscard]] static void* AllocateNear(std::uintptr_t source, std::size_t size) noexcept;
        static void UpdateHelperGateThunk();

        HMODULE module_{};
        std::uintptr_t base_{};
        LifecycleFn nativeBegin_{};
        LifecycleFn nativeEnd_{};
        RotationFn nativeRotation_{};
        InputOwnershipFn inputOwnership_{};
        void* inputState_{};
        UpdateHelperFn originalUpdateHelper_{};
        bool probed_{};
        bool profileMatched_{};
        bool helperGateInstalled_{};
        std::atomic_bool externalActive_{};
        std::atomic_bool externalInputPaused_{};
        std::atomic_bool cinemaLifecycleOwned_{ false };
        std::mutex xInputGuardLock_{};
        void* guardedXInputGetState_{};
        bool xInputEntryGuardActive_{};
    };
}
