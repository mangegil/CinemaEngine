#include "Settings/SettingsModel.h"

#include <algorithm>
#include <cmath>

namespace Cinema::Settings
{
    SettingsModel::SettingsModel() noexcept
    {
        for (const auto& descriptor : kActions) {
            settings_.scanCodes[static_cast<std::size_t>(descriptor.action)] = descriptor.defaultScanCode;
        }
    }

    std::uint32_t SettingsModel::ScanCode(LogicalAction action) const noexcept
    {
        return settings_.scanCodes[static_cast<std::size_t>(action)];
    }

    bool SettingsModel::HasConflict(LogicalAction action, std::uint32_t scanCode) const noexcept
    {
        if (scanCode == 0) {
            return false;
        }
        if (action == LogicalAction::DronePrecision || action == LogicalAction::FovModifier ||
            action == LogicalAction::WorldPauseModifier) {
            return false; // held/chord modifiers are intentionally scope-shareable
        }
        for (const auto& descriptor : kActions) {
            if (descriptor.action == LogicalAction::DronePrecision || descriptor.action == LogicalAction::FovModifier ||
                descriptor.action == LogicalAction::WorldPauseModifier) continue;
            if (descriptor.action != action && ScanCode(descriptor.action) == scanCode) return true;
        }
        return false;
    }

    bool SettingsModel::Rebind(LogicalAction action, std::uint32_t scanCode) noexcept
    {
        if (scanCode == 0 || scanCode > 0xFF || HasConflict(action, scanCode)) {
            return false;
        }
        settings_.scanCodes[static_cast<std::size_t>(action)] = scanCode;
        return true;
    }

    void SettingsModel::SetSlowMotionPercent(std::int32_t percent) noexcept
    {
        settings_.slowMotionPercent = std::clamp(percent, 10, 100);
    }

    void SettingsModel::SetAutoOrbitSpeed(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.autoOrbitRadiansPerSecond = std::clamp(value, 0.02F, 1.5F);
    }

    void SettingsModel::SetAutoRotationSpeed(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.autoRotationRadiansPerSecond = std::clamp(value, 0.02F, 1.5F);
    }

    void SettingsModel::SetAutoPanSpeed(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.autoPanUnitsPerSecond = std::clamp(value, 1.0F, 1000.0F);
    }

    void SettingsModel::SetAutoRollSpeed(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.autoRollRadiansPerSecond = std::clamp(value, 0.01F, 2.5F);
    }

    void SettingsModel::SetAutoZoomSpeed(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.autoZoomUnitsPerSecond = std::clamp(value, 5.0F, 1200.0F);
    }

    void SettingsModel::SetAutoFovSpeed(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.autoFovDegreesPerSecond = std::clamp(value, 0.5F, 90.0F);
    }

    void SettingsModel::SetAutoMoveSpeed(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.autoMoveUnitsPerSecond = std::clamp(value, 5.0F, 1200.0F);
    }

    void SettingsModel::SetOrbitSensitivity(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.orbitSensitivity = std::clamp(value, 0.0005F, 0.02F);
    }

    void SettingsModel::SetPovLookSensitivity(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.povLookSensitivity = std::clamp(value, 0.0001F, 0.0050F);
    }

    void SettingsModel::SetPanSensitivity(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.panSensitivity = std::clamp(value, 0.05F, 2.0F);
    }

    void SettingsModel::SetZoomSpeed(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.zoomUnitsPerStep = std::clamp(value, 2.0F, 80.0F);
    }

    void SettingsModel::SetDroneLookSensitivity(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.droneLookSensitivity = std::clamp(value, 0.0005F, 0.02F);
    }

    void SettingsModel::SetDroneMoveSensitivity(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.droneMoveSensitivity = std::clamp(value, 0.10F, 3.00F);
    }

    void SettingsModel::SetDroneMoveSpeed(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.droneUnitsPerSecond = std::clamp(value, 25.0F, 1200.0F);
    }

    void SettingsModel::SetDroneInvertX(bool value) noexcept
    {
        settings_.camera.droneInvertX = value;
    }

    void SettingsModel::SetDroneInvertY(bool value) noexcept
    {
        settings_.camera.droneInvertY = value;
    }

    void SettingsModel::SetCameraCollisionEnabled(bool value) noexcept
    {
        settings_.camera.cameraCollisionEnabled = value;
    }

    void SettingsModel::SetCameraCollisionClearance(float value) noexcept
    {
        if (std::isfinite(value)) settings_.camera.cameraCollisionClearance = std::clamp(value, 0.0F, 128.0F);
    }
}
