#pragma once

namespace Cinema::Skyrim
{
    class ThirdPersonHooks final
    {
    public:
        [[nodiscard]] static bool Install() noexcept;
        [[nodiscard]] static bool IsInstalled() noexcept;
    };
}
