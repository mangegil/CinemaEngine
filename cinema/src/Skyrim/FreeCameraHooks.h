#pragma once

namespace Cinema::Skyrim
{
    class FreeCameraHooks final
    {
    public:
        [[nodiscard]] static bool Install() noexcept;
        [[nodiscard]] static bool IsInstalled() noexcept;
    };
}
