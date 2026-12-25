#pragma once

#include "RE/Skyrim.h"
#include "Input/InputDispatchChainPolicy.h"

#include <atomic>
#include <cstdint>

namespace Cinema::Input
{
    // Owns Skyrim's physical InputEvent dispatch boundary while Cinema is active.
    //
    // dMenu/Wheeler-style plugins hook the PollInputDevices dispatch callsite
    // before BSInputDeviceManager::SendEvent. A sink-level kStop is therefore
    // too late: those hooks have already observed the physical key. This gate
    // installs at that exact pre-dispatch callsite and, while Cinema owns the
    // lease, routes the original chain directly through InputRouter without
    // invoking the pre-existing dispatch hook chain.
    //
    // Idle behavior is pass-through. Cinema keeps the callsite wrapper outermost
    // so it can own the Standalone opening edge, but forwards untouched events
    // through the pre-existing/late third-party wrapper chain while no session
    // owns input.
    class InputDispatchFirewall final
    {
    public:
        static InputDispatchFirewall& GetSingleton() noexcept;

        // Install once after DataLoaded/input devices are available. This only
        // wraps the existing call target; it does not replace the downstream
        // chain while Cinema is idle.
        [[nodiscard]] bool Install() noexcept;

        // Main-thread lease control. Active means Cinema consumes the physical
        // list and bypasses all pre-dispatch third-party wrappers. Refresh() keeps
        // Cinema outermost in both idle and active states if another plugin
        // rewrites the same callsite after installation.
        [[nodiscard]] bool SetActive(bool active) noexcept;
        void Refresh() noexcept;

        [[nodiscard]] bool Active() const noexcept
        {
            return active_.load(std::memory_order_acquire);
        }

        // True only during the filtered ORIGINAL-chain forward used by native
        // Player POV. InputRouter is promoted to the front sink, so it uses this
        // guard to avoid processing the same physical event twice and returns
        // kContinue to the rest of Skyrim's normal sink chain.
        [[nodiscard]] static bool NativePovForwarding() noexcept;

    private:
        using DispatchFn = void (*)(RE::BSTEventSource<RE::InputEvent*>*, RE::InputEvent**);

        InputDispatchFirewall() = default;

        static void DispatchThunk(RE::BSTEventSource<RE::InputEvent*>* dispatcher, RE::InputEvent** events) noexcept;

        [[nodiscard]] bool ResolveCallsite() noexcept;
        [[nodiscard]] std::uintptr_t ReadCurrentTarget() const noexcept;
        [[nodiscard]] bool WriteTarget(std::uintptr_t target) noexcept;
        [[nodiscard]] bool CreateRelay() noexcept;
        [[nodiscard]] bool AcquireBoundary() noexcept;
        void ReleaseBoundary() noexcept;
        void ForwardIdle(
            RE::BSTEventSource<RE::InputEvent*>* dispatcher,
            RE::InputEvent** events,
            const char* route) noexcept;

        std::atomic_bool installed_{};
        std::atomic_bool active_{};
        std::uintptr_t callsite_{};
        // Install-time base plus every distinct late wrapper observed above
        // Cinema. Nested Cinema reentry advances through this stack one level at
        // a time, preserving B -> C -> base instead of skipping older wrappers.
        static constexpr std::size_t kMaxLateIdleWrappers = 32;
        IdleDispatchChain<kMaxLateIdleWrappers> idleDispatchChain_{};
        std::uintptr_t cinemaCallTarget_{};
        void* relay_{};
        std::atomic<std::uint64_t> ownedDispatchCount_{};
        std::atomic<std::uint64_t> reassertCount_{};
    };
}
