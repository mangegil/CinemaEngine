#include "Settings/SettingsStore.h"
#include "Camera/PitchCorrectionState.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace Cinema::Settings
{
    namespace
    {
        constexpr const char* kPitchCorrectionKey = "cinema.camera.pitchCorrection";
        [[nodiscard]] int ReadInt(const std::string& path, const char* section, const char* key, int fallback)
        {
            return static_cast<int>(::GetPrivateProfileIntA(section, key, fallback, path.c_str()));
        }

        [[nodiscard]] float ReadFloat(const std::string& path, const char* section, const char* key, float fallback)
        {
            std::array<char, 64> buffer{};
            ::GetPrivateProfileStringA(section, key, "", buffer.data(), static_cast<DWORD>(buffer.size()), path.c_str());
            if (buffer[0] == '\0') return fallback;
            char* end{};
            const auto value = std::strtof(buffer.data(), &end);
            return end == buffer.data() ? fallback : value;
        }

        void WriteInt(const std::string& path, const char* section, const char* key, int value)
        {
            char buffer[32]{};
            std::snprintf(buffer, sizeof(buffer), "%d", value);
            ::WritePrivateProfileStringA(section, key, buffer, path.c_str());
        }

        void WriteFloat(const std::string& path, const char* section, const char* key, float value)
        {
            char buffer[48]{};
            std::snprintf(buffer, sizeof(buffer), "%.6f", static_cast<double>(value));
            ::WritePrivateProfileStringA(section, key, buffer, path.c_str());
        }
    }

    SettingsStore& SettingsStore::GetSingleton() noexcept
    {
        static SettingsStore store;
        return store;
    }

    std::string SettingsStore::IniPath()
    {
        return "Data/SKSE/Plugins/CinemaEngine.ini";
    }

    void SettingsStore::Load()
    {
        const auto path = IniPath();
        for (const auto& action : kActions) {
            const auto code = static_cast<std::uint32_t>(ReadInt(path, "Hotkeys", action.id.data(), static_cast<int>(action.defaultScanCode)));
            (void)model_.Rebind(action.action, code);
        }
        const auto current = model_.Snapshot();
        model_.SetSlowMotionPercent(ReadInt(path, "Camera", kSlowMotionPercent.data(), current.slowMotionPercent));
        model_.SetAutoOrbitSpeed(ReadFloat(path, "Camera", kAutoOrbitSpeed.data(), current.camera.autoOrbitRadiansPerSecond));
        model_.SetAutoRotationSpeed(ReadFloat(path, "Camera", kAutoRotationSpeed.data(), current.camera.autoRotationRadiansPerSecond));
        model_.SetAutoPanSpeed(ReadFloat(path, "Camera", kAutoPanSpeed.data(), current.camera.autoPanUnitsPerSecond));
        model_.SetAutoRollSpeed(ReadFloat(path, "Camera", kAutoRollSpeed.data(), current.camera.autoRollRadiansPerSecond));
        model_.SetAutoZoomSpeed(ReadFloat(path, "Camera", kAutoZoomSpeed.data(), current.camera.autoZoomUnitsPerSecond));
        model_.SetAutoFovSpeed(ReadFloat(path, "Camera", kAutoFovSpeed.data(), current.camera.autoFovDegreesPerSecond));
        model_.SetAutoMoveSpeed(ReadFloat(path, "Camera", kAutoMoveSpeed.data(), current.camera.autoMoveUnitsPerSecond));
        model_.SetOrbitSensitivity(ReadFloat(path, "Camera", kOrbitSensitivity.data(), current.camera.orbitSensitivity));
        model_.SetPovLookSensitivity(ReadFloat(path, "Camera", kPovLookSensitivity.data(), current.camera.povLookSensitivity));
        model_.SetPanSensitivity(ReadFloat(path, "Camera", kPanSensitivity.data(), current.camera.panSensitivity));
        model_.SetZoomSpeed(ReadFloat(path, "Camera", kZoomSpeed.data(), current.camera.zoomUnitsPerStep));
        model_.SetDroneLookSensitivity(ReadFloat(path, "Camera", kDroneLookSensitivity.data(), current.camera.droneLookSensitivity));
        model_.SetDroneMoveSensitivity(ReadFloat(path, "Camera", kDroneMoveSensitivity.data(), current.camera.droneMoveSensitivity));
        model_.SetDroneMoveSpeed(ReadFloat(path, "Camera", kDroneMoveSpeed.data(), current.camera.droneUnitsPerSecond));
        model_.SetDroneInvertX(ReadInt(path, "Camera", kDroneInvertX.data(), current.camera.droneInvertX ? 1 : 0) != 0);
        model_.SetDroneInvertY(ReadInt(path, "Camera", kDroneInvertY.data(), current.camera.droneInvertY ? 1 : 0) != 0);
        const bool configuredCollision = ReadInt(path, "Camera", kCameraCollisionEnabled.data(), current.camera.cameraCollisionEnabled ? 1 : 0) != 0;
        // HF14A6 one-time recovery migration. The failing runtime loads
        // collision=0 even though the canonical Cinema source default is ON.
        // Restore that baseline once through Skyrim/MO2's live VFS path, then
        // leave future user choices alone. No other setting is changed.
        constexpr const char* kHf14A6CollisionMigrated = "hf14a6CollisionMigrated";
        const bool collisionMigrationDone = ReadInt(path, "Recovery", kHf14A6CollisionMigrated, 0) != 0;
        bool effectiveCollision = configuredCollision;
        if (!collisionMigrationDone) {
            if (!configuredCollision) {
                effectiveCollision = true;
                WriteInt(path, "Camera", kCameraCollisionEnabled.data(), 1);
            }
            WriteInt(path, "Recovery", kHf14A6CollisionMigrated, 1);
            spdlog::warn(
                "M1_SETTINGS recovery=HF14A6 collisionMigration=APPLIED previous={} effective={} persisted={} path={}",
                configuredCollision ? 1 : 0, effectiveCollision ? 1 : 0, configuredCollision ? 0 : 1, path);
        }
        model_.SetCameraCollisionEnabled(effectiveCollision);
        model_.SetCameraCollisionClearance(ReadFloat(path, "Camera", kCameraCollisionClearance.data(), current.camera.cameraCollisionClearance));
        Cinema::Camera::SetPitchCorrectionEnabled(
            ReadInt(path, "Camera", kPitchCorrectionKey, Cinema::Camera::PitchCorrectionEnabled() ? 1 : 0) != 0);
        spdlog::info("M1_SETTINGS loaded stableIdRegistry=1 collision={} clearance={} pitchCorrection={} path={}",
            model_.Snapshot().camera.cameraCollisionEnabled ? 1 : 0,
            model_.Snapshot().camera.cameraCollisionClearance,
            Cinema::Camera::PitchCorrectionEnabled() ? 1 : 0,
            path);
    }

    void SettingsStore::Save() const
    {
        const auto path = IniPath();
        for (const auto& action : kActions) {
            WriteInt(path, "Hotkeys", action.id.data(), static_cast<int>(model_.ScanCode(action.action)));
        }
        const auto s = model_.Snapshot();
        WriteInt(path, "Camera", kSlowMotionPercent.data(), s.slowMotionPercent);
        WriteFloat(path, "Camera", kAutoOrbitSpeed.data(), s.camera.autoOrbitRadiansPerSecond);
        WriteFloat(path, "Camera", kAutoRotationSpeed.data(), s.camera.autoRotationRadiansPerSecond);
        WriteFloat(path, "Camera", kAutoPanSpeed.data(), s.camera.autoPanUnitsPerSecond);
        WriteFloat(path, "Camera", kAutoRollSpeed.data(), s.camera.autoRollRadiansPerSecond);
        WriteFloat(path, "Camera", kAutoZoomSpeed.data(), s.camera.autoZoomUnitsPerSecond);
        WriteFloat(path, "Camera", kAutoFovSpeed.data(), s.camera.autoFovDegreesPerSecond);
        WriteFloat(path, "Camera", kAutoMoveSpeed.data(), s.camera.autoMoveUnitsPerSecond);
        WriteFloat(path, "Camera", kOrbitSensitivity.data(), s.camera.orbitSensitivity);
        WriteFloat(path, "Camera", kPovLookSensitivity.data(), s.camera.povLookSensitivity);
        WriteFloat(path, "Camera", kPanSensitivity.data(), s.camera.panSensitivity);
        WriteFloat(path, "Camera", kZoomSpeed.data(), s.camera.zoomUnitsPerStep);
        WriteFloat(path, "Camera", kDroneLookSensitivity.data(), s.camera.droneLookSensitivity);
        WriteFloat(path, "Camera", kDroneMoveSensitivity.data(), s.camera.droneMoveSensitivity);
        WriteFloat(path, "Camera", kDroneMoveSpeed.data(), s.camera.droneUnitsPerSecond);
        WriteInt(path, "Camera", kDroneInvertX.data(), s.camera.droneInvertX ? 1 : 0);
        WriteInt(path, "Camera", kDroneInvertY.data(), s.camera.droneInvertY ? 1 : 0);
        WriteInt(path, "Camera", kCameraCollisionEnabled.data(), s.camera.cameraCollisionEnabled ? 1 : 0);
        WriteFloat(path, "Camera", kCameraCollisionClearance.data(), s.camera.cameraCollisionClearance);
        WriteInt(path, "Camera", kPitchCorrectionKey, Cinema::Camera::PitchCorrectionEnabled() ? 1 : 0);
    }

    bool SettingsStore::Rebind(LogicalAction action, std::uint32_t code) noexcept
    {
        const bool ok = model_.Rebind(action, code);
        if (ok) Save();
        return ok;
    }

    void SettingsStore::SetSlowMotionPercent(std::int32_t value) noexcept { model_.SetSlowMotionPercent(value); Save(); }
    void SettingsStore::SetAutoOrbitSpeed(float value) noexcept { model_.SetAutoOrbitSpeed(value); Save(); }
    void SettingsStore::SetAutoRotationSpeed(float value) noexcept { model_.SetAutoRotationSpeed(value); Save(); }
    void SettingsStore::SetAutoPanSpeed(float value) noexcept { model_.SetAutoPanSpeed(value); Save(); }
    void SettingsStore::SetAutoRollSpeed(float value) noexcept { model_.SetAutoRollSpeed(value); Save(); }
    void SettingsStore::SetAutoZoomSpeed(float value) noexcept { model_.SetAutoZoomSpeed(value); Save(); }
    void SettingsStore::SetAutoFovSpeed(float value) noexcept { model_.SetAutoFovSpeed(value); Save(); }
    void SettingsStore::SetAutoMoveSpeed(float value) noexcept { model_.SetAutoMoveSpeed(value); Save(); }
    void SettingsStore::SetOrbitSensitivity(float value) noexcept { model_.SetOrbitSensitivity(value); Save(); }
    void SettingsStore::SetPovLookSensitivity(float value) noexcept { model_.SetPovLookSensitivity(value); Save(); }
    void SettingsStore::SetPanSensitivity(float value) noexcept { model_.SetPanSensitivity(value); Save(); }
    void SettingsStore::SetZoomSpeed(float value) noexcept { model_.SetZoomSpeed(value); Save(); }
    void SettingsStore::SetDroneLookSensitivity(float value) noexcept { model_.SetDroneLookSensitivity(value); Save(); }
    void SettingsStore::SetDroneMoveSensitivity(float value) noexcept { model_.SetDroneMoveSensitivity(value); Save(); }
    void SettingsStore::SetDroneMoveSpeed(float value) noexcept { model_.SetDroneMoveSpeed(value); Save(); }
    void SettingsStore::SetDroneInvertX(bool value) noexcept { model_.SetDroneInvertX(value); Save(); }
    void SettingsStore::SetDroneInvertY(bool value) noexcept { model_.SetDroneInvertY(value); Save(); }
    void SettingsStore::SetCameraCollisionEnabled(bool value) noexcept { model_.SetCameraCollisionEnabled(value); Save(); }
    void SettingsStore::SetCameraCollisionClearance(float value) noexcept { model_.SetCameraCollisionClearance(value); Save(); }
    bool SettingsStore::SetNumericCameraSettingNormalized(CameraSettingId setting, float normalized, bool persist) noexcept
    {
        if (!IsNumericCameraSetting(setting) || !std::isfinite(normalized)) return false;
        normalized = std::clamp(normalized, 0.0F, 1.0F);
        const auto range = NumericRange(setting);
        const float value = range.minimum + (range.maximum - range.minimum) * normalized;

        switch (setting) {
        case CameraSettingId::OrbitSensitivity: model_.SetOrbitSensitivity(value); break;
        case CameraSettingId::PovLookSensitivity: model_.SetPovLookSensitivity(value); break;
        case CameraSettingId::PanSensitivity: model_.SetPanSensitivity(value); break;
        case CameraSettingId::ZoomSpeed: model_.SetZoomSpeed(value); break;
        case CameraSettingId::DroneLookSensitivity: model_.SetDroneLookSensitivity(value); break;
        case CameraSettingId::DroneMoveSensitivity: model_.SetDroneMoveSensitivity(value); break;
        case CameraSettingId::DroneMoveSpeed: model_.SetDroneMoveSpeed(value); break;
        default: return false;
        }

        if (persist) Save();
        return true;
    }
    bool SettingsStore::PitchCorrectionEnabled() const noexcept { return Cinema::Camera::PitchCorrectionEnabled(); }
    void SettingsStore::SetPitchCorrectionEnabled(bool value) noexcept
    {
        Cinema::Camera::SetPitchCorrectionEnabled(value);
        Save();
    }

    std::string SettingsStore::DescribeScanCode(std::uint32_t code)
    {
        if (code == 0) return "Unbound";
        char name[64]{};
        const LONG lParam = static_cast<LONG>((code & 0x7FU) << 16U) | ((code & 0x80U) ? (1L << 24) : 0L);
        if (::GetKeyNameTextA(lParam, name, static_cast<int>(sizeof(name))) > 0) return name;
        return "DIK " + std::to_string(code);
    }
}
