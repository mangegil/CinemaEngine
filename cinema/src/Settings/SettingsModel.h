#pragma once

#include "Camera/CameraContracts.h"
#include "Settings/SettingIds.h"

#include <array>
#include <cstdint>

namespace Cinema::Settings
{
    struct SettingsSnapshot final
    {
        Cinema::Camera::CameraTuning camera{};
        std::array<std::uint32_t, static_cast<std::size_t>(LogicalAction::Count)> scanCodes{};
        std::int32_t slowMotionPercent{ 50 };
    };

    class SettingsModel final
    {
    public:
        SettingsModel() noexcept;
        [[nodiscard]] const SettingsSnapshot& Snapshot() const noexcept { return settings_; }
        [[nodiscard]] std::uint32_t ScanCode(LogicalAction action) const noexcept;
        [[nodiscard]] bool Rebind(LogicalAction action, std::uint32_t scanCode) noexcept;
        [[nodiscard]] bool HasConflict(LogicalAction action, std::uint32_t scanCode) const noexcept;
        void SetSlowMotionPercent(std::int32_t percent) noexcept;
        void SetAutoOrbitSpeed(float value) noexcept;
        void SetAutoRotationSpeed(float value) noexcept;
        void SetAutoPanSpeed(float value) noexcept;
        void SetAutoRollSpeed(float value) noexcept;
        void SetAutoZoomSpeed(float value) noexcept;
        void SetAutoFovSpeed(float value) noexcept;
        void SetAutoMoveSpeed(float value) noexcept;
        void SetOrbitSensitivity(float value) noexcept;
        void SetPovLookSensitivity(float value) noexcept;
        void SetPanSensitivity(float value) noexcept;
        void SetZoomSpeed(float value) noexcept;
        void SetDroneLookSensitivity(float value) noexcept;
        void SetDroneMoveSensitivity(float value) noexcept;
        void SetDroneMoveSpeed(float value) noexcept;
        void SetDroneInvertX(bool value) noexcept;
        void SetDroneInvertY(bool value) noexcept;
        void SetCameraCollisionEnabled(bool value) noexcept;
        void SetCameraCollisionClearance(float value) noexcept;

    private:
        SettingsSnapshot settings_{};
    };
}
