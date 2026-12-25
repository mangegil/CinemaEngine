#pragma once

#include "Camera/CameraContracts.h"
#include "Settings/SettingIds.h"
#include "Input/MenuPointerReplayPolicy.h"

#include <atomic>

namespace Cinema::Input
{
    enum class ExclusiveReplayDomain : unsigned char
    {
        Blocked = 0,
        PointerMouse,
        Movement,
        Combat,
        FirstPersonLook
    };

    enum class ConsoleReplayDomain : unsigned char
    {
        Blocked = 0,
        ToggleKey,
        KeyboardButton,
        Character,
        PointerMouse
    };

    // Console is an explicit modal overlay exception to Cinema's global hard-stop.
    // Only MenuControls receives this private replay lane; the original global
    // InputEvent chain remains stopped, so unrelated mods never see Console text.
    [[nodiscard]] constexpr bool AllowConsoleReplay(
        ConsoleReplayDomain domain,
        bool consoleOpen) noexcept
    {
        if (domain == ConsoleReplayDomain::ToggleKey) return true;
        if (!consoleOpen) return false;
        return domain == ConsoleReplayDomain::KeyboardButton ||
               domain == ConsoleReplayDomain::Character ||
               domain == ConsoleReplayDomain::PointerMouse;
    }

    [[nodiscard]] constexpr bool ExclusiveSessionGate(bool sessionActive, bool openingEdgeArmed = false) noexcept
    {
        return sessionActive || openingEdgeArmed;
    }

    // OStim/external-provider sessions use the same pre-dispatch physical
    // isolation boundary as Standalone. Provider-native controls are admitted
    // only through the private provider replay lane; Cinema-owned keys stay
    // Cinema-only. This prevents dMenu/Wheeler/raw-hotkey hooks from seeing the
    // physical key while keeping OStim navigation functional.
    [[nodiscard]] constexpr bool ExternalProviderUsesFilteredIsolation() noexcept
    {
        return true;
    }

    [[nodiscard]] constexpr bool AllowVanillaMovement(bool sessionActive, bool movementLocked) noexcept
    {
        return !sessionActive || !movementLocked;
    }

    [[nodiscard]] constexpr bool AllowVanillaCombat(bool sessionActive, bool combatLocked) noexcept
    {
        return !sessionActive || !combatLocked;
    }

    // BF25C: the old direct-handler/TFC bypass moved the controller but skipped
    // Vanilla locomotion graph state. Keep the helper for contract compatibility,
    // but disable that lane completely. Movement Unlock now returns to the normal
    // PlayerControls pipeline while the AnimCam movement bridge supplies the
    // native free-rotation permission state.
    [[nodiscard]] constexpr bool AllowDirectMovementReplay(
        bool,
        bool,
        bool) noexcept
    {
        return false;
    }

    [[nodiscard]] constexpr bool IsOrbitFamily(Cinema::Camera::CameraModeKind mode) noexcept
    {
        return mode == Cinema::Camera::CameraModeKind::Orbit || mode == Cinema::Camera::CameraModeKind::AutoMotion;
    }


    // BF26F-HF1: provider navigation uses one shared physical-press owner
    // across the normal ButtonEvent path and the GetAsyncKeyState fallback.
    // DOWN may only claim an unowned press. A producer-side UP observation is
    // not enough to release ownership: release is legal only after the actual
    // physical keyboard state is UP. This prevents one producer from reopening
    // the latch while the other still observes the same physical press.
    [[nodiscard]] inline bool TryClaimProviderPhysicalPress(std::atomic_bool& latch) noexcept
    {
        bool expected = false;
        return latch.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel, std::memory_order_acquire);
    }

    [[nodiscard]] inline bool ReleaseProviderPhysicalPressIfUp(
        std::atomic_bool& latch,
        bool physicalDown) noexcept
    {
        if (physicalDown) return false;
        return latch.exchange(false, std::memory_order_acq_rel);
    }

    struct ProviderSyntheticButtonState final
    {
        float value{};
        float heldDuration{};
    };

    // Skyrim's ButtonEvent::IsUp() requires value == 0 with a positive held
    // duration. Pair every synthetic DOWN with this explicit UP shape rather
    // than relying on the physical source latch alone.
    [[nodiscard]] constexpr ProviderSyntheticButtonState ProviderSyntheticButtonStateFor(bool pressed) noexcept
    {
        return pressed ? ProviderSyntheticButtonState{ 1.0F, 0.0F } :
            ProviderSyntheticButtonState{ 0.0F, 0.001F };
    }

    enum class ProviderWasdMode : unsigned char
    {
        Camera = 0,
        Navigation = 1
    };

    enum class ProviderNavigationAction : unsigned char
    {
        None = 0,
        Up,
        Down,
        Left,
        Right,
        Select
    };

    [[nodiscard]] constexpr ProviderNavigationAction ResolveProviderNavigationAction(
        std::uint32_t scanCode,
        ProviderWasdMode mode,
        std::uint32_t up,
        std::uint32_t down,
        std::uint32_t left,
        std::uint32_t right,
        std::uint32_t select) noexcept
    {
        // F/Select remains available in either WASD mode. Only WASD itself is
        // switched by TAB. Shift has no special F semantic anymore.
        if (select != 0 && scanCode == select) return ProviderNavigationAction::Select;
        if (mode != ProviderWasdMode::Navigation) return ProviderNavigationAction::None;
        if (up != 0 && scanCode == up) return ProviderNavigationAction::Up;
        if (down != 0 && scanCode == down) return ProviderNavigationAction::Down;
        if (left != 0 && scanCode == left) return ProviderNavigationAction::Left;
        if (right != 0 && scanCode == right) return ProviderNavigationAction::Right;
        return ProviderNavigationAction::None;
    }

    struct ProviderOrbitKeyboardAxes final
    {
        float orbitX{};
        float orbitY{};
        float panX{};
        float panY{};
        float zoom{};
        float fov{};
    };

    // BF26C restores OCinema's original left-hand Orbit layer without
    // displacing the newer mouse-first controls. Modifier precedence is
    // deliberate: Alt owns lens, Shift owns Pan, otherwise WASD owns Orbit.
    [[nodiscard]] constexpr ProviderOrbitKeyboardAxes ComposeProviderOrbitKeyboardAxes(
        bool up, bool down, bool left, bool right, bool panModifier, bool lensModifier) noexcept
    {
        ProviderOrbitKeyboardAxes out{};
        const float vertical = (up ? 1.0F : 0.0F) - (down ? 1.0F : 0.0F);
        const float horizontalLeft = (left ? 1.0F : 0.0F) - (right ? 1.0F : 0.0F);
        const float horizontalRight = -horizontalLeft;

        if (lensModifier) {
            out.zoom = vertical;
            out.fov = horizontalRight;
        } else if (panModifier) {
            out.panX = horizontalRight;
            out.panY = vertical;
        } else {
            out.orbitX = horizontalLeft;
            out.orbitY = vertical;
        }
        return out;
    }

    // R010K Orbit input contract: Orbit is a hybrid pointer+camera mode.
    // A visible cursor must not disable RMB/MMB drag, wheel lens control, or
    // roll while Orbit owns the camera. Drone keeps the older exclusive
    // Pointer/Camera behavior; ExternalFree remains provider-owned.
    [[nodiscard]] constexpr bool AllowCameraInput(
        bool sessionActive,
        bool pointerMode,
        Cinema::Camera::CameraModeKind mode) noexcept
    {
        if (!sessionActive || mode == Cinema::Camera::CameraModeKind::ExternalFree ||
            mode == Cinema::Camera::CameraModeKind::FirstPerson) return false;
        return IsOrbitFamily(mode) || !pointerMode;
    }

    // R009 replay policy: whitelisted Vanilla handlers never receive Cinema's
    // original raw event chain. Only a filtered subset is replayed.
    [[nodiscard]] constexpr bool AllowMenuReplay(ExclusiveReplayDomain domain, bool pointerMode) noexcept
    {
        return pointerMode && domain == ExclusiveReplayDomain::PointerMouse;
    }

    [[nodiscard]] constexpr bool AllowPlayerReplay(
        ExclusiveReplayDomain domain,
        bool sessionActive,
        bool movementLocked,
        bool combatLocked,
        Cinema::Camera::CameraModeKind mode) noexcept
    {
        switch (domain) {
        case ExclusiveReplayDomain::Movement:
            // BF25C AnimCam path: preserve Vanilla PlayerControls locomotion so
            // walk/run/sprint state, behavior graph, root motion and controller
            // all advance together. Camera mouse remains a separate Cinema lane.
            return AllowVanillaMovement(sessionActive, movementLocked);
        case ExclusiveReplayDomain::Combat:
            return AllowVanillaCombat(sessionActive, combatLocked);
        case ExclusiveReplayDomain::FirstPersonLook:
            return sessionActive && mode == Cinema::Camera::CameraModeKind::FirstPerson;
        default:
            return false;
        }
    }

    [[nodiscard]] constexpr bool OwnsKeyboardAction(
        Cinema::Settings::LogicalAction action,
        bool sessionActive,
        bool pointerMode,
        Cinema::Camera::CameraModeKind mode) noexcept
    {
        using A = Cinema::Settings::LogicalAction;
        switch (action) {
        case A::ToggleStandalone:
            return true;
        case A::CycleGameplayControls:
        case A::TogglePointerCamera:
        case A::ToggleUiVisibility:
        case A::VanillaUiVisibility:
        case A::ModsUiVisibility:
        case A::CleanView:
        case A::ToggleAutoOrbit:
        case A::ToggleSlowMotion:
        case A::WorldPauseModifier:
        case A::ToggleFirstPerson:
            return sessionActive;
        case A::WorldPause:
            // Base key is chord-owned only (Shift+Space by default). Do not
            // claim unmodified Space here; external providers may own it.
            return false;
        case A::RollLeft:
        case A::RollRight:
            // R12 P3: reserve Q/E to Cinema while Player native POV is active so
            // Vanilla Favorites/Activate cannot leak. P5 roll consumption is
            // deliberately deferred until the native control matrix is accepted.
            return (sessionActive && !pointerMode && mode == Cinema::Camera::CameraModeKind::FirstPerson) ||
                   AllowCameraInput(sessionActive, pointerMode, mode);
        case A::FovModifier:
            return AllowCameraInput(sessionActive, pointerMode, mode);
        case A::DroneForward:
        case A::DroneBackward:
        case A::DroneLeft:
        case A::DroneRight:
        case A::DronePrecision:
            return sessionActive && !pointerMode && mode == Cinema::Camera::CameraModeKind::Drone;
        case A::Count:
            return false;
        }
        return false;
    }
}
