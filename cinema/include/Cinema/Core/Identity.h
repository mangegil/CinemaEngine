#pragma once

#include <cstdint>

namespace Cinema::Core
{
    using SessionId = std::uint64_t;
    using HostId = std::uint64_t;
    using SceneEpoch = std::uint64_t;
    using WriterEpoch = std::uint64_t;
    using Sequence = std::uint64_t;

    struct Identity final
    {
        SessionId sessionId{};
        HostId hostId{};
        SceneEpoch sceneEpoch{};
        WriterEpoch writerEpoch{};
        Sequence sequence{};

        [[nodiscard]] constexpr bool IsZero() const noexcept
        {
            return sessionId == 0 && hostId == 0 && sceneEpoch == 0 && writerEpoch == 0 && sequence == 0;
        }

        friend constexpr bool operator==(const Identity&, const Identity&) noexcept = default;
    };
}
