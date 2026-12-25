#pragma once

namespace Cinema::Skyrim
{
    class LightingPipelineProbe final
    {
    public:
        [[nodiscard]] static bool Install() noexcept;
        [[nodiscard]] static bool IsInstalled() noexcept;
    };
}
