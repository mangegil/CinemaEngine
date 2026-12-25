#pragma once

#include "Settings/SettingsModel.h"

#include <cstdint>
#include <string>

namespace Cinema::Settings
{
    class SettingsStore final
    {
    public:
        static SettingsStore& GetSingleton() noexcept;
        void Load();
        void Save() const;

        [[nodiscard]] SettingsSnapshot Snapshot() const noexcept { return model_.Snapshot(); }
        [[nodiscard]] std::uint32_t ScanCode(LogicalAction action) const noexcept { return model_.ScanCode(action); }
        [[nodiscard]] bool Rebind(LogicalAction action, std::uint32_t code) noexcept;
        void SetSlowMotionPercent(std::int32_t value) noexcept;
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
        bool SetNumericCameraSettingNormalized(CameraSettingId setting, float normalized, bool persist) noexcept;
        [[nodiscard]] bool PitchCorrectionEnabled() const noexcept;
        void SetPitchCorrectionEnabled(bool value) noexcept;
        [[nodiscard]] static std::string DescribeScanCode(std::uint32_t code);

    private:
        static std::string IniPath();
        SettingsModel model_{};
    };
}
