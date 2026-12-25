#pragma once

#include <cstdint>

namespace Cinema::Control
{
    class ControlLeaseManager final
    {
    public:
        static ControlLeaseManager& GetSingleton() noexcept;
        [[nodiscard]] bool Apply(bool lockMovement, bool lockCombat) noexcept;
        void Reassert() noexcept;
        void ReleaseAll() noexcept;
        [[nodiscard]] std::uint32_t MovementMask() const noexcept { return movementOwned_; }
        [[nodiscard]] std::uint32_t CombatMask() const noexcept { return combatOwned_; }
        [[nodiscard]] bool MovementLocked() const noexcept { return movementRequested_; }
        [[nodiscard]] bool CombatLocked() const noexcept { return combatRequested_; }

    private:
        [[nodiscard]] bool AcquireMovement() noexcept;
        [[nodiscard]] bool AcquireCombat() noexcept;
        void ReleaseMovement() noexcept;
        void ReleaseCombat() noexcept;

        std::uint32_t movementOwned_{};
        std::uint32_t combatOwned_{};
        bool movementRequested_{};
        bool combatRequested_{};
    };
}
