#pragma once

#include <array>
#include <cstdint>
#include <type_traits>

namespace Cinema::Events
{
    using ProviderId = std::uint32_t;
    using StableKey = std::uint64_t;
    using ContextToken = std::uint64_t;
    using Generation = std::uint64_t;
    using ActorHandle = std::uint64_t;
    using ControlProfileId = std::uint64_t;

    enum class EventDomain : std::uint8_t
    {
        Quest,
        Scene,
        Dialogue,
        Package,
        Story,
        Actor,
        Animation,
        World,
        Provider
    };

    enum class EventVerb : std::uint8_t
    {
        Begin,
        Update,
        Beat,
        Pause,
        Resume,
        End,
        Fault
    };

    enum EventSignalFlag : std::uint32_t
    {
        kNone = 0,
        kLayoutProven = 1u << 0,
        kInteractive = 1u << 1,
        kCombatEvidence = 1u << 2,
        kDeathEvidence = 1u << 3,
        kBleedoutEvidence = 1u << 4,
        kMenuEvidence = 1u << 5,
        kQuestEvidence = 1u << 6
    };

    struct EventSignal final
    {
        EventDomain domain{};
        EventVerb verb{};
        ProviderId provider{};
        StableKey subjectKey{};
        StableKey phaseKey{};
        std::uint64_t sourceSequence{};
        std::uint64_t monotonicStamp{};
        ContextToken parentHint{};
        std::array<ActorHandle, 8> actors{};
        std::uint8_t actorCount{};
        std::uint32_t flags{};
    };

    [[nodiscard]] constexpr StableKey StableHash(const char* text) noexcept
    {
        StableKey hash = 1469598103934665603ull;
        if (!text) return hash;
        while (*text) {
            hash ^= static_cast<std::uint8_t>(*text++);
            hash *= 1099511628211ull;
        }
        return hash;
    }

    static_assert(std::is_trivially_copyable_v<EventSignal>);
    static_assert(std::is_standard_layout_v<EventSignal>);
}
