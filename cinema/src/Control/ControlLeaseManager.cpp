#include "Control/ControlLeaseManager.h"

#include "RE/Skyrim.h"

namespace Cinema::Control
{
    namespace
    {
        enum MovementBit : std::uint32_t
        {
            Move = 1U << 0, Sprint = 1U << 1, AutoMove = 1U << 2, ToggleRun = 1U << 3,
            Jump = 1U << 4, Run = 1U << 5, Sneak = 1U << 6
        };
        enum CombatBit : std::uint32_t
        {
            ReadyWeapon = 1U << 0, AttackBlock = 1U << 1, Shout = 1U << 2
        };

        template <class T>
        [[nodiscard]] bool DisableIfOwnedCandidate(T* handler, std::uint32_t bit, std::uint32_t& mask) noexcept
        {
            if (!handler) return false;
            auto* base = static_cast<RE::PlayerInputHandler*>(handler);
            if ((mask & bit) != 0) {
                if (base->IsInputEventHandlingEnabled()) base->SetInputEventHandlingEnabled(false);
                return true;
            }
            if (!base->IsInputEventHandlingEnabled()) return true; // disabled before Cinema; never adopt it
            base->SetInputEventHandlingEnabled(false);
            mask |= bit;
            return true;
        }

        template <class T>
        void RestoreOwned(T* handler, std::uint32_t bit, std::uint32_t& mask) noexcept
        {
            if ((mask & bit) == 0) return;
            if (handler) {
                auto* base = static_cast<RE::PlayerInputHandler*>(handler);
                if (!base->IsInputEventHandlingEnabled()) base->SetInputEventHandlingEnabled(true);
                mask &= ~bit;
            }
        }
    }

    ControlLeaseManager& ControlLeaseManager::GetSingleton() noexcept
    {
        static ControlLeaseManager manager;
        return manager;
    }

    bool ControlLeaseManager::AcquireMovement() noexcept
    {
        auto* c = RE::PlayerControls::GetSingleton();
        if (!c) return false;
        bool ok = true;
        ok = DisableIfOwnedCandidate(c->movementHandler, Move, movementOwned_) && ok;
        ok = DisableIfOwnedCandidate(c->sprintHandler, Sprint, movementOwned_) && ok;
        ok = DisableIfOwnedCandidate(c->autoMoveHandler, AutoMove, movementOwned_) && ok;
        ok = DisableIfOwnedCandidate(c->toggleRunHandler, ToggleRun, movementOwned_) && ok;
        ok = DisableIfOwnedCandidate(c->jumpHandler, Jump, movementOwned_) && ok;
        ok = DisableIfOwnedCandidate(c->runHandler, Run, movementOwned_) && ok;
        ok = DisableIfOwnedCandidate(c->sneakHandler, Sneak, movementOwned_) && ok;
        return ok;
    }

    bool ControlLeaseManager::AcquireCombat() noexcept
    {
        auto* c = RE::PlayerControls::GetSingleton();
        if (!c) return false;
        bool ok = true;
        ok = DisableIfOwnedCandidate(c->readyWeaponHandler, ReadyWeapon, combatOwned_) && ok;
        ok = DisableIfOwnedCandidate(c->attackBlockHandler, AttackBlock, combatOwned_) && ok;
        ok = DisableIfOwnedCandidate(c->shoutHandler, Shout, combatOwned_) && ok;
        if ((combatOwned_ & AttackBlock) != 0 && c->attackBlockHandler) c->attackBlockHandler->SetHeldStateActive(false);
        return ok;
    }

    void ControlLeaseManager::ReleaseMovement() noexcept
    {
        auto* c = RE::PlayerControls::GetSingleton();
        if (!c) return;
        RestoreOwned(c->movementHandler, Move, movementOwned_);
        RestoreOwned(c->sprintHandler, Sprint, movementOwned_);
        RestoreOwned(c->autoMoveHandler, AutoMove, movementOwned_);
        RestoreOwned(c->toggleRunHandler, ToggleRun, movementOwned_);
        RestoreOwned(c->jumpHandler, Jump, movementOwned_);
        RestoreOwned(c->runHandler, Run, movementOwned_);
        RestoreOwned(c->sneakHandler, Sneak, movementOwned_);
    }

    void ControlLeaseManager::ReleaseCombat() noexcept
    {
        auto* c = RE::PlayerControls::GetSingleton();
        if (!c) return;
        RestoreOwned(c->readyWeaponHandler, ReadyWeapon, combatOwned_);
        RestoreOwned(c->attackBlockHandler, AttackBlock, combatOwned_);
        RestoreOwned(c->shoutHandler, Shout, combatOwned_);
    }

    bool ControlLeaseManager::Apply(bool lockMovement, bool lockCombat) noexcept
    {
        movementRequested_ = lockMovement;
        combatRequested_ = lockCombat;
        bool ok = true;
        if (lockMovement) ok = AcquireMovement() && ok; else ReleaseMovement();
        if (lockCombat) ok = AcquireCombat() && ok; else ReleaseCombat();
        return ok;
    }

    void ControlLeaseManager::Reassert() noexcept
    {
        if (movementRequested_) (void)AcquireMovement();
        if (combatRequested_) (void)AcquireCombat();
    }

    void ControlLeaseManager::ReleaseAll() noexcept
    {
        movementRequested_ = false;
        combatRequested_ = false;
        ReleaseMovement();
        ReleaseCombat();
    }
}
