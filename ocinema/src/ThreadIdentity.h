#pragma once

#include <cstdint>

namespace OCinema::ThreadIdentity
{
    using OStimThreadId = std::uint32_t;
    using ProviderSessionId = std::uint64_t;

    // OStim uses thread 0 for the player scene. Cinema reserves provider session
    // 0 as the null/sentinel identity. Keep the OStim identity intact in the
    // low 32 bits and place it in an OCinema-owned non-zero namespace.
    inline constexpr ProviderSessionId kProviderNamespace = 0x4F43494E00000000ULL; // "OCIN"

    [[nodiscard]] constexpr ProviderSessionId ToProviderSession(OStimThreadId threadID) noexcept
    {
        return kProviderNamespace | static_cast<ProviderSessionId>(threadID);
    }
}
