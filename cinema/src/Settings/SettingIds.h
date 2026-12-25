#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace Cinema::Settings
{
    enum class LogicalAction : std::uint8_t
    {
        ToggleStandalone = 0,
        CycleGameplayControls,
        TogglePointerCamera,
        ToggleUiVisibility,
        VanillaUiVisibility,
        ModsUiVisibility,
        CleanView,
        ToggleAutoOrbit,
        ToggleSlowMotion,
        WorldPause,
        WorldPauseModifier,
        RollLeft,
        RollRight,
        DroneForward,
        DroneBackward,
        DroneLeft,
        DroneRight,
        DronePrecision,
        FovModifier,
        // BF15 appended only: direct Cinema first-person mode hotkey.
        ToggleFirstPerson,
        Count
    };

    struct ActionDescriptor final
    {
        LogicalAction action{};
        std::string_view id{};
        std::string_view label{};
        std::uint32_t defaultScanCode{};
    };

    inline constexpr std::array<ActionDescriptor, static_cast<std::size_t>(LogicalAction::Count)> kActions{{
        { LogicalAction::ToggleStandalone, "cinema.hotkey.standalone", "Open / Close Standalone", 43 },
        { LogicalAction::CycleGameplayControls, "cinema.hotkey.controlCycle", "Movement / Combat Cycle", 46 },
        { LogicalAction::TogglePointerCamera, "cinema.hotkey.pointerCamera", "Pointer Cursor / Camera Mode", 25 },
        { LogicalAction::ToggleUiVisibility, "cinema.hotkey.uiVisibility", "Show / Hide Cinema UI", 22 },
        { LogicalAction::VanillaUiVisibility, "cinema.hotkey.vanillaUiVisibility", "Show / Hide Vanilla UI", 67 },
        { LogicalAction::ModsUiVisibility, "cinema.hotkey.modsUiVisibility", "Show / Hide Widget Mods", 68 },
        { LogicalAction::CleanView, "cinema.hotkey.cleanView", "Clean View / Restore UI", 87 },
        { LogicalAction::ToggleAutoOrbit, "cinema.hotkey.autoOrbit", "Auto Motion / Orbit X", 24 },
        { LogicalAction::ToggleSlowMotion, "cinema.hotkey.slowMotion", "Slow Motion", 20 },
        { LogicalAction::WorldPause, "cinema.hotkey.worldPause", "World Pause / Resume", 57 },
        { LogicalAction::WorldPauseModifier, "cinema.hotkey.worldPauseModifier", "World Pause Modifier", 42 },
        { LogicalAction::RollLeft, "cinema.hotkey.rollLeft", "Roll Left", 16 },
        { LogicalAction::RollRight, "cinema.hotkey.rollRight", "Roll Right", 18 },
        { LogicalAction::DroneForward, "cinema.hotkey.droneForward", "Drone Forward", 17 },
        { LogicalAction::DroneBackward, "cinema.hotkey.droneBackward", "Drone Backward", 31 },
        { LogicalAction::DroneLeft, "cinema.hotkey.droneLeft", "Drone Left", 30 },
        { LogicalAction::DroneRight, "cinema.hotkey.droneRight", "Drone Right", 32 },
        { LogicalAction::DronePrecision, "cinema.hotkey.dronePrecision", "Drone Precision", 42 },
        { LogicalAction::FovModifier, "cinema.hotkey.fovModifier", "FoV Modifier", 42 },
        { LogicalAction::ToggleFirstPerson, "cinema.hotkey.firstPerson", "First Person View", 47 }
    }};

    // Stable command identifiers. These values are an API between the
    // Scaleform ViewModel and SettingsStore; they are NOT array positions.
    enum class CameraSettingId : std::uint32_t
    {
        OrbitSensitivity = 0x434D0001U,
        PanSensitivity = 0x434D0002U,
        ZoomSpeed = 0x434D0003U,
        DroneLookSensitivity = 0x434D0004U,
        DroneMoveSpeed = 0x434D0005U,
        DroneInvertX = 0x434D0006U,
        DroneInvertY = 0x434D0007U,
        CameraCollision = 0x434D0008U,
        DroneMoveSensitivity = 0x434D0009U,
        // HF14A15 append-only: shared Player/NPC POV direct-look sensitivity.
        PovLookSensitivity = 0x434D000AU
    };


    struct CameraSettingRange final
    {
        float minimum{};
        float maximum{};
    };

    [[nodiscard]] constexpr bool IsNumericCameraSetting(CameraSettingId setting) noexcept
    {
        switch (setting) {
        case CameraSettingId::OrbitSensitivity:
        case CameraSettingId::PovLookSensitivity:
        case CameraSettingId::PanSensitivity:
        case CameraSettingId::ZoomSpeed:
        case CameraSettingId::DroneLookSensitivity:
        case CameraSettingId::DroneMoveSensitivity:
        case CameraSettingId::DroneMoveSpeed:
            return true;
        default:
            return false;
        }
    }

    [[nodiscard]] constexpr CameraSettingRange NumericRange(CameraSettingId setting) noexcept
    {
        switch (setting) {
        case CameraSettingId::OrbitSensitivity: return { 0.0005F, 0.0200F };
        case CameraSettingId::PovLookSensitivity: return { 0.0001F, 0.0050F };
        case CameraSettingId::PanSensitivity: return { 0.05F, 2.00F };
        case CameraSettingId::ZoomSpeed: return { 2.0F, 80.0F };
        case CameraSettingId::DroneLookSensitivity: return { 0.0005F, 0.0200F };
        case CameraSettingId::DroneMoveSensitivity: return { 0.10F, 3.00F };
        case CameraSettingId::DroneMoveSpeed: return { 25.0F, 1200.0F };
        default: return {};
        }
    }

    inline constexpr std::string_view kOrbitSensitivity = "cinema.camera.orbitSensitivity";
    inline constexpr std::string_view kPovLookSensitivity = "cinema.camera.povLookSensitivity";
    inline constexpr std::string_view kPanSensitivity = "cinema.camera.panSensitivity";
    inline constexpr std::string_view kZoomSpeed = "cinema.camera.zoomSpeed";
    inline constexpr std::string_view kAutoOrbitSpeed = "cinema.camera.autoOrbitSpeed";
    inline constexpr std::string_view kAutoRotationSpeed = "cinema.camera.autoRotationSpeed";
    inline constexpr std::string_view kAutoPanSpeed = "cinema.camera.autoPanSpeed";
    inline constexpr std::string_view kAutoRollSpeed = "cinema.camera.autoRollSpeed";
    inline constexpr std::string_view kAutoZoomSpeed = "cinema.camera.autoZoomSpeed";
    inline constexpr std::string_view kAutoFovSpeed = "cinema.camera.autoFovSpeed";
    inline constexpr std::string_view kAutoMoveSpeed = "cinema.camera.autoMoveSpeed";
    inline constexpr std::string_view kDroneLookSensitivity = "cinema.camera.droneLookSensitivity";
    inline constexpr std::string_view kDroneMoveSensitivity = "cinema.camera.droneMoveSensitivity";
    inline constexpr std::string_view kDroneMoveSpeed = "cinema.camera.droneMoveSpeed";
    inline constexpr std::string_view kSlowMotionPercent = "cinema.camera.slowMotionPercent";
    inline constexpr std::string_view kDroneInvertX = "cinema.camera.droneInvertX";
    inline constexpr std::string_view kDroneInvertY = "cinema.camera.droneInvertY";
    inline constexpr std::string_view kCameraCollisionEnabled = "cinema.camera.collisionEnabled";
    inline constexpr std::string_view kCameraCollisionClearance = "cinema.camera.collisionClearance";

    [[nodiscard]] constexpr const ActionDescriptor& Describe(LogicalAction action) noexcept
    {
        return kActions[static_cast<std::size_t>(action)];
    }

    [[nodiscard]] constexpr std::string_view Describe(CameraSettingId setting) noexcept
    {
        switch (setting) {
        case CameraSettingId::OrbitSensitivity: return kOrbitSensitivity;
        case CameraSettingId::PovLookSensitivity: return kPovLookSensitivity;
        case CameraSettingId::PanSensitivity: return kPanSensitivity;
        case CameraSettingId::ZoomSpeed: return kZoomSpeed;
        case CameraSettingId::DroneLookSensitivity: return kDroneLookSensitivity;
        case CameraSettingId::DroneMoveSensitivity: return kDroneMoveSensitivity;
        case CameraSettingId::DroneMoveSpeed: return kDroneMoveSpeed;
        case CameraSettingId::DroneInvertX: return kDroneInvertX;
        case CameraSettingId::DroneInvertY: return kDroneInvertY;
        case CameraSettingId::CameraCollision: return kCameraCollisionEnabled;
        }
        return {};
    }
}
