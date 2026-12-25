#pragma once

#include <cstdint>

namespace OCinema
{
    struct ControlSettings final
    {
        std::uint32_t orbitUp{ 0x11 };
        std::uint32_t orbitDown{ 0x1F };
        std::uint32_t orbitLeft{ 0x1E };
        std::uint32_t orbitRight{ 0x20 };
        std::uint32_t rollLeft{ 0x10 };
        std::uint32_t rollRight{ 0x12 };
        std::uint32_t select{ 0x21 };
        std::uint32_t autoToggle{ 0x39 };
        std::uint32_t panModifier{ 0x2A };
        std::uint32_t lensModifier{ 0x38 };
    };

    class Settings final
    {
    public:
        static Settings& GetSingleton() noexcept;
        void Load() noexcept;
        [[nodiscard]] bool Enabled() const noexcept { return enabled_; }
        [[nodiscard]] const ControlSettings& Controls() const noexcept { return controls_; }

    private:
        bool enabled_{ true };
        ControlSettings controls_{};
    };
}
