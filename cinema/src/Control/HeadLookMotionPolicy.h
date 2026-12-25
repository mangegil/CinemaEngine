#pragma once

#include <cstdint>

namespace Cinema::Control
{
    enum class ActorHeadLookMotion : std::uint8_t
    {
        Full = 0,
        HeadOnly,
        EyeOnly
    };

    struct HeadLookMotionPolicy final
    {
        bool usesActionHeadtrack{};
        bool usesFaceGenEyes{};
        bool eyeMorphRequired{};
        bool spineContribution{};
        bool headTrackingGraph{};
    };

    [[nodiscard]] constexpr HeadLookMotionPolicy ResolveHeadLookMotionPolicy(ActorHeadLookMotion motion) noexcept
    {
        switch (motion) {
        case ActorHeadLookMotion::Full:
            // FULL literally owns Spine2 + Head + Eyes.
            return { true, true, true, true, true };
        case ActorHeadLookMotion::EyeOnly:
            // EYE ONLY owns only the four explicit FaceGen eye-look channels.
            // Head and Spine2 are returned to live animation/provider authority.
            return { false, true, true, false, false };
        case ActorHeadLookMotion::HeadOnly:
        default:
            // HEAD ONLY owns Head + Eyes. Spine2 is returned to live animation.
            return { true, true, true, false, true };
        }
    }
}
