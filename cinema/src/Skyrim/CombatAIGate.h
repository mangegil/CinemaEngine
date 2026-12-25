#pragma once
#include <cstdint>
namespace Cinema::Skyrim
{
    class CombatAIGate final
    {
    public:
        static bool Install() noexcept;
        [[nodiscard]] static bool IsInstalled() noexcept;
        static bool BeginSession() noexcept;
        static void EndSession() noexcept;
        [[nodiscard]] static bool Active() noexcept;
        [[nodiscard]] static bool Quiescent() noexcept;
        [[nodiscard]] static std::uint64_t Suppressed() noexcept;
    };
}
