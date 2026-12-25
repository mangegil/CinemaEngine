#include "Control/ControlStateMachine.h"

namespace Cinema::Control
{
    void ControlStateMachine::Reset() noexcept
    {
        state_ = GameplayControlState::MovementAndCombatLocked;
    }

    GameplayControlSnapshot ControlStateMachine::Advance() noexcept
    {
        switch (state_) {
        case GameplayControlState::MovementAndCombatLocked:
            state_ = GameplayControlState::MovementUnlockedCombatLocked;
            break;
        case GameplayControlState::MovementUnlockedCombatLocked:
            state_ = GameplayControlState::MovementAndCombatUnlocked;
            break;
        case GameplayControlState::MovementAndCombatUnlocked:
            state_ = GameplayControlState::MovementAndCombatLocked;
            break;
        }
        return Snapshot();
    }

    GameplayControlSnapshot ControlStateMachine::Snapshot() const noexcept
    {
        switch (state_) {
        case GameplayControlState::MovementAndCombatLocked:
            return { state_, true, true };
        case GameplayControlState::MovementUnlockedCombatLocked:
            return { state_, false, true };
        case GameplayControlState::MovementAndCombatUnlocked:
            return { state_, false, false };
        }
        return {};
    }
}
