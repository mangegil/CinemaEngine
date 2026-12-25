#include "Settings.h"

#include <Windows.h>

#include <algorithm>
#include <cwctype>
#include <iterator>
#include <string>

namespace OCinema
{
    namespace
    {
        constexpr wchar_t kIniPath[] = L"Data\\SKSE\\Plugins\\OCinema.ini";

        [[nodiscard]] std::uint32_t ReadScan(const wchar_t* key, std::uint32_t fallback) noexcept
        {
            const auto value = ::GetPrivateProfileIntW(L"Controls", key, static_cast<int>(fallback), kIniPath);
            return value > 0 && value <= 0xFF ? static_cast<std::uint32_t>(value) : fallback;
        }

        [[nodiscard]] bool ReadBool(const wchar_t* section, const wchar_t* key, bool fallback) noexcept
        {
            wchar_t buffer[32]{};
            const wchar_t* fallbackText = fallback ? L"1" : L"0";
            const auto length = ::GetPrivateProfileStringW(
                section, key, fallbackText, buffer, static_cast<DWORD>(std::size(buffer)), kIniPath);

            std::wstring token(buffer, length);
            token.erase(token.begin(), std::find_if(token.begin(), token.end(), [](wchar_t ch) {
                return std::iswspace(ch) == 0;
            }));
            token.erase(std::find_if(token.rbegin(), token.rend(), [](wchar_t ch) {
                return std::iswspace(ch) == 0;
            }).base(), token.end());
            std::transform(token.begin(), token.end(), token.begin(), [](wchar_t ch) {
                return static_cast<wchar_t>(std::towlower(ch));
            });

            if (token == L"1" || token == L"true" || token == L"yes" || token == L"on") return true;
            if (token == L"0" || token == L"false" || token == L"no" || token == L"off") return false;

            spdlog::warn("OCINEMA_SETTINGS invalid boolean token section=General key=Enabled; fallback={}", fallback);
            return fallback;
        }
    }

    Settings& Settings::GetSingleton() noexcept
    {
        static Settings settings;
        return settings;
    }

    void Settings::Load() noexcept
    {
        enabled_ = ReadBool(L"General", L"Enabled", true);
        controls_.orbitUp = ReadScan(L"OrbitUp", controls_.orbitUp);
        controls_.orbitDown = ReadScan(L"OrbitDown", controls_.orbitDown);
        controls_.orbitLeft = ReadScan(L"OrbitLeft", controls_.orbitLeft);
        controls_.orbitRight = ReadScan(L"OrbitRight", controls_.orbitRight);
        controls_.rollLeft = ReadScan(L"RollLeft", controls_.rollLeft);
        controls_.rollRight = ReadScan(L"RollRight", controls_.rollRight);
        controls_.select = ReadScan(L"Select", ReadScan(L"NavigationHelper", controls_.select));
        controls_.autoToggle = ReadScan(L"AutoToggle", controls_.autoToggle);
        controls_.panModifier = ReadScan(L"PanModifier", controls_.panModifier);
        controls_.lensModifier = ReadScan(L"LensModifier", controls_.lensModifier);

        spdlog::info(
            "OCINEMA_SETTINGS enabled={} boolParser=TOKEN_V1 orbitCamera=RMB_MMB+LEFT_HAND orbitKeys=({},{},{},{}) roll=({},{}) wasdToggle=TAB(15) select={} autoToggle={} shift={} alt={} nativeOStimControls=FILTERED_REPLAY",
            enabled_,
            controls_.orbitUp, controls_.orbitDown, controls_.orbitLeft, controls_.orbitRight,
            controls_.rollLeft, controls_.rollRight,
            controls_.select, controls_.autoToggle, controls_.panModifier, controls_.lensModifier);
    }
}
