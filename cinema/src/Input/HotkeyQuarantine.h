#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Cinema::Input
{
    // Process-local hotkey quarantine for third-party DLLs that bypass Skyrim's
    // BSInputDeviceManager and poll USER32 keyboard state directly.
    //
    // Cinema's BSInputDeviceManager sink remains the authoritative event gate.
    // This layer only closes the common polling bypass while a Cinema session
    // owns input. Patched IAT slots remain installed for the process lifetime;
    // when Cinema is idle the wrappers are transparent pass-throughs.
    class HotkeyQuarantine final
    {
    public:
        static HotkeyQuarantine& GetSingleton() noexcept;

        [[nodiscard]] bool Install() noexcept;
        void Refresh() noexcept;
        void SetActive(bool active) noexcept;
        [[nodiscard]] bool Active() const noexcept;

        // External providers may legitimately poll USER32 in addition to
        // consuming BSInputDeviceManager events. Keep the quarantine active
        // globally, but allow only the provider-declared module ranges to
        // call through while that provider owns the Cinema session.
        void SetTrustedPollingModules(const char* semicolonSeparatedModules) noexcept;
        void ClearTrustedPollingModules() noexcept;
        [[nodiscard]] bool IsCallerTrusted(const void* returnAddress) const noexcept;

        [[nodiscard]] std::uint64_t PatchedModuleCount() const noexcept;
        [[nodiscard]] std::uint64_t PatchedSlotCount() const noexcept;

    private:
        HotkeyQuarantine() = default;
        [[nodiscard]] bool PatchModule(void* moduleBase, const wchar_t* modulePath) noexcept;

        std::atomic_bool installed_{};
        std::atomic_bool active_{};
        std::atomic<std::uint64_t> patchedModules_{};
        std::atomic<std::uint64_t> patchedSlots_{};

        struct TrustedRange final
        {
            std::atomic<std::uintptr_t> begin{};
            std::atomic<std::uintptr_t> end{};
        };
        static constexpr std::size_t kMaxTrustedPollingModules = 4;
        std::array<TrustedRange, kMaxTrustedPollingModules> trustedPolling_{};
    };
}
