#pragma once

#include "CinemaAPI/V1.h"

#include <cstddef>

namespace OCinema::ProviderUpdatePolicy
{
    [[nodiscard]] inline bool SameControlProfile(
        const CinemaAPI::V1::ExternalControlProfileV1& a,
        const CinemaAPI::V1::ExternalControlProfileV1& b) noexcept
    {
        if (a.flags != b.flags ||
            a.orbitUp != b.orbitUp || a.orbitDown != b.orbitDown ||
            a.orbitLeft != b.orbitLeft || a.orbitRight != b.orbitRight ||
            a.rollLeft != b.rollLeft || a.rollRight != b.rollRight ||
            a.select != b.select || a.toggleAuto != b.toggleAuto ||
            a.panModifier != b.panModifier || a.lensModifier != b.lensModifier ||
            a.freeCamToggle != b.freeCamToggle ||
            a.nativeKeyCount != b.nativeKeyCount) {
            return false;
        }

        for (std::size_t i = 0; i < a.nativeKeys.size(); ++i) {
            if (a.nativeKeys[i] != b.nativeKeys[i]) return false;
        }
        for (std::size_t i = 0; i < a.nativeSinkModule.size(); ++i) {
            if (a.nativeSinkModule[i] != b.nativeSinkModule[i]) return false;
        }
        return true;
    }

    [[nodiscard]] inline bool SameMaterialSceneConfig(
        const CinemaAPI::V1::ExternalSceneConfigV1& a,
        const CinemaAPI::V1::ExternalSceneConfigV1& b) noexcept
    {
        if (a.providerSessionId != b.providerSessionId ||
            a.flags != b.flags ||
            a.actorCount != b.actorCount) {
            return false;
        }

        for (std::size_t i = 0; i < a.actorFormIds.size(); ++i) {
            if (a.actorFormIds[i] != b.actorFormIds[i]) return false;
        }
        return SameControlProfile(a.controls, b.controls);
    }

    // Mirrors the proven OCamera transition contract: transition nodes preserve
    // the current camera/provider state. A stable node only reaches Cinema when
    // the material provider payload actually changed (actors/flags/controls).
    [[nodiscard]] inline bool ShouldSubmitNodeUpdate(
        bool transitionNode,
        bool lastSubmittedValid,
        const CinemaAPI::V1::ExternalSceneConfigV1& current,
        const CinemaAPI::V1::ExternalSceneConfigV1& lastSubmitted) noexcept
    {
        if (transitionNode) return false;
        if (!lastSubmittedValid) return true;
        return !SameMaterialSceneConfig(current, lastSubmitted);
    }
}
