#pragma once

#include <cstdint>

namespace Cinema::Control
{
    enum class AnimationAuthorityDecision : std::uint8_t
    {
        Allow = 0,
        BlockNoActor,
        BlockExternalProviderParticipant
    };

    [[nodiscard]] constexpr AnimationAuthorityDecision DecideAnimationAuthority(
        bool actorAvailable,
        bool externalProviderParticipant) noexcept
    {
        if (!actorAvailable) return AnimationAuthorityDecision::BlockNoActor;
        if (externalProviderParticipant) return AnimationAuthorityDecision::BlockExternalProviderParticipant;
        return AnimationAuthorityDecision::Allow;
    }

    enum class PairAnimationAuthorityDecision : std::uint8_t
    {
        Allow = 0,
        BlockActorUnavailable,
        BlockSameActor,
        BlockExternalProviderParticipant,
        BlockGraphUnavailable
    };

    [[nodiscard]] constexpr PairAnimationAuthorityDecision DecidePairAnimationAuthority(
        bool a1Available,
        bool a2Available,
        bool distinctActors,
        bool a1ExternalProviderParticipant,
        bool a2ExternalProviderParticipant,
        bool a1GraphAvailable,
        bool a2GraphAvailable) noexcept
    {
        if (!a1Available || !a2Available) return PairAnimationAuthorityDecision::BlockActorUnavailable;
        if (!distinctActors) return PairAnimationAuthorityDecision::BlockSameActor;
        if (a1ExternalProviderParticipant || a2ExternalProviderParticipant) return PairAnimationAuthorityDecision::BlockExternalProviderParticipant;
        if (!a1GraphAvailable || !a2GraphAvailable) return PairAnimationAuthorityDecision::BlockGraphUnavailable;
        return PairAnimationAuthorityDecision::Allow;
    }
}
