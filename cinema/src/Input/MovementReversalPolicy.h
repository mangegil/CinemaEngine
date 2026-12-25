#pragma once

namespace Cinema::Input
{
    // HF14A19R31: opposite-axis key transitions are observation-only. R29's
    // move/prevMove neutralization is retired because runtime video proved the
    // visible hitch layer remains unresolved. R29 movement neutralization and R30 camera transport are both rejected as fixes.
    // This helper recognizes only a genuine recent opposite-key release and
    // never authorizes any movement-vector mutation.
    struct MovementReversalPolicy final
    {
        [[nodiscard]] static constexpr bool IsReversal(
            bool oppositeKeyStillHeld,
            bool recentOppositeRelease) noexcept
        {
            return !oppositeKeyStillHeld && recentOppositeRelease;
        }
    };
}
