#pragma once

#include "Cinema/Core/Identity.h"
#include "Core/CommandInbox.h"
#include "Core/ProviderInbox.h"
#include "Events/EventSignal.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace Cinema::Core
{
    enum class LedgerSource : std::uint8_t
    {
        Provider,
        Command,
        NormalizedEvent
    };

    enum class LedgerDisposition : std::uint8_t
    {
        Observed,
        Tombstoned,
        Stale
    };

    struct LedgerEntry final
    {
        Sequence ledgerSequence{};
        LedgerSource source{};
        LedgerDisposition disposition{};
        ProviderSignal provider{};
        CommandEnvelope command{};
        Cinema::Events::EventSignal event{};
    };

    class EventLedger final
    {
    public:
        static constexpr std::size_t kEntryCapacity = 512;
        static constexpr std::size_t kTombstoneCapacity = 64;

        [[nodiscard]] const LedgerEntry& Record(const ProviderSignal& signal) noexcept;
        [[nodiscard]] const LedgerEntry& Record(const CommandEnvelope& command) noexcept;
        [[nodiscard]] const LedgerEntry& Record(const Cinema::Events::EventSignal& event) noexcept;

        [[nodiscard]] Sequence LatestSequence() const noexcept { return sequence_; }
        [[nodiscard]] std::size_t Size() const noexcept { return size_; }
        [[nodiscard]] const LedgerEntry* FindLatestProvider(std::uint32_t providerId, std::uint32_t externalSceneId) const noexcept;
        [[nodiscard]] const LedgerEntry* FindLatestEvent(Cinema::Events::EventDomain domain, Cinema::Events::StableKey subjectKey) const noexcept;
        [[nodiscard]] std::size_t CopyRecent(LedgerEntry* out, std::size_t capacity) const noexcept;

    private:
        struct Tombstone final
        {
            bool active{};
            std::uint32_t providerId{};
            std::uint32_t externalSceneId{};
            std::uint64_t terminalSourceSequence{};
            std::uint64_t terminalStamp{};
        };

        [[nodiscard]] Tombstone* FindTombstone(std::uint32_t providerId, std::uint32_t externalSceneId) noexcept;
        [[nodiscard]] const Tombstone* FindTombstone(std::uint32_t providerId, std::uint32_t externalSceneId) const noexcept;
        [[nodiscard]] Tombstone& EnsureTombstone(std::uint32_t providerId, std::uint32_t externalSceneId) noexcept;
        [[nodiscard]] LedgerEntry& AllocateEntry() noexcept;

        std::array<LedgerEntry, kEntryCapacity> entries_{};
        std::array<Tombstone, kTombstoneCapacity> tombstones_{};
        std::size_t writeIndex_{};
        std::size_t size_{};
        Sequence sequence_{};
        std::size_t tombstoneReplaceIndex_{};
    };
}
