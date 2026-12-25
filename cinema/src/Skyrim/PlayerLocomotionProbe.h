#pragma once

namespace Cinema::Skyrim
{
    // BF25B narrow locomotion bridge.
    // BF25A proved that under CinemaTFC the approved moveInputVec reaches
    // PlayerCharacter::Move while Skyrim passes a zero requested XY vector.
    // BF25B restores only that missing locomotion request and never mutates camera state.
    class PlayerLocomotionProbe final
    {
    public:
        [[nodiscard]] static bool Install() noexcept;
        [[nodiscard]] static bool IsInstalled() noexcept;
    };
}
