#pragma once

#include <cstdint>

namespace Cinema::Control
{
    enum class GameplayControlState : std::uint8_t
    {
        MovementAndCombatLocked = 0,
        MovementUnlockedCombatLocked,
        MovementAndCombatUnlocked
    };

    struct GameplayControlSnapshot final
    {
        GameplayControlState state{ GameplayControlState::MovementAndCombatLocked };
        bool movementLocked{ true };
        bool combatLocked{ true };
    };

    class ControlStateMachine final
    {
    public:
        void Reset() noexcept;
        [[nodiscard]] GameplayControlSnapshot Advance() noexcept;
        [[nodiscard]] GameplayControlSnapshot Snapshot() const noexcept;

    private:
        GameplayControlState state_{ GameplayControlState::MovementAndCombatLocked };
    };
}
