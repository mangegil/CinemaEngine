#pragma once

#include "CinemaAPI/V1.h"

#include <cstdint>
#include <span>

namespace OCinema::NodeHotPathPolicy
{
    // A stable OStim NodeChanged can skip BuildSceneConfig only when the
    // provider/session flags and exact actor FormID ordering still match the
    // last submitted payload. Control/key data is session-stable and therefore
    // does not need to be re-read for ordinary pose/node churn.
    [[nodiscard]] inline bool SameActorSessionPayload(
        const CinemaAPI::V1::ExternalSceneConfigV1& submitted,
        CinemaAPI::V1::ProviderSessionId providerSessionId,
        std::uint32_t expectedFlags,
        std::span<const std::uint32_t> actorFormIds) noexcept
    {
        if (actorFormIds.empty() || actorFormIds.size() > submitted.actorFormIds.size()) return false;
        if (submitted.providerSessionId != providerSessionId ||
            submitted.flags != expectedFlags ||
            submitted.actorCount != actorFormIds.size()) {
            return false;
        }

        for (std::size_t i = 0; i < actorFormIds.size(); ++i) {
            if (submitted.actorFormIds[i] != actorFormIds[i]) return false;
        }
        return true;
    }
}
