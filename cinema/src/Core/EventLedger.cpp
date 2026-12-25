#include "Core/EventLedger.h"

#include <algorithm>

namespace Cinema::Core
{
    EventLedger::Tombstone* EventLedger::FindTombstone(std::uint32_t providerId, std::uint32_t externalSceneId) noexcept
    {
        for (auto& tombstone : tombstones_) {
            if (tombstone.active && tombstone.providerId == providerId && tombstone.externalSceneId == externalSceneId) {
                return &tombstone;
            }
        }
        return nullptr;
    }

    const EventLedger::Tombstone* EventLedger::FindTombstone(std::uint32_t providerId, std::uint32_t externalSceneId) const noexcept
    {
        for (const auto& tombstone : tombstones_) {
            if (tombstone.active && tombstone.providerId == providerId && tombstone.externalSceneId == externalSceneId) {
                return &tombstone;
            }
        }
        return nullptr;
    }

    EventLedger::Tombstone& EventLedger::EnsureTombstone(std::uint32_t providerId, std::uint32_t externalSceneId) noexcept
    {
        if (auto* existing = FindTombstone(providerId, externalSceneId)) {
            return *existing;
        }
        for (auto& tombstone : tombstones_) {
            if (!tombstone.active) {
                tombstone.active = true;
                tombstone.providerId = providerId;
                tombstone.externalSceneId = externalSceneId;
                return tombstone;
            }
        }

        auto& replacement = tombstones_[tombstoneReplaceIndex_++ % tombstones_.size()];
        replacement = {};
        replacement.active = true;
        replacement.providerId = providerId;
        replacement.externalSceneId = externalSceneId;
        return replacement;
    }

    LedgerEntry& EventLedger::AllocateEntry() noexcept
    {
        auto& entry = entries_[writeIndex_];
        entry = {};
        writeIndex_ = (writeIndex_ + 1) % entries_.size();
        size_ = std::min(size_ + 1, entries_.size());
        entry.ledgerSequence = ++sequence_;
        return entry;
    }

    const LedgerEntry& EventLedger::Record(const ProviderSignal& signal) noexcept
    {
        auto& entry = AllocateEntry();
        entry.source = LedgerSource::Provider;
        entry.provider = signal;
        entry.disposition = LedgerDisposition::Observed;

        auto* tombstone = FindTombstone(signal.providerId, signal.externalSceneId);
        switch (signal.kind) {
        case ProviderSignalKind::Begin:
            if (tombstone) {
                tombstone->active = false;
            }
            break;
        case ProviderSignalKind::Update:
            if (tombstone && tombstone->active) {
                entry.disposition = LedgerDisposition::Stale;
            }
            break;
        case ProviderSignalKind::End:
        case ProviderSignalKind::ProviderLost: {
            auto& terminal = EnsureTombstone(signal.providerId, signal.externalSceneId);
            terminal.terminalSourceSequence = signal.sourceSequence;
            terminal.terminalStamp = signal.monotonicStamp;
            entry.disposition = LedgerDisposition::Tombstoned;
            break;
        }
        }
        return entry;
    }

    const LedgerEntry& EventLedger::Record(const CommandEnvelope& command) noexcept
    {
        auto& entry = AllocateEntry();
        entry.source = LedgerSource::Command;
        entry.disposition = LedgerDisposition::Observed;
        entry.command = command;
        return entry;
    }


    const LedgerEntry& EventLedger::Record(const Cinema::Events::EventSignal& event) noexcept
    {
        auto& entry = AllocateEntry();
        entry.source = LedgerSource::NormalizedEvent;
        entry.disposition = LedgerDisposition::Observed;
        entry.event = event;
        return entry;
    }

    const LedgerEntry* EventLedger::FindLatestProvider(std::uint32_t providerId, std::uint32_t externalSceneId) const noexcept
    {
        for (std::size_t i = 0; i < size_; ++i) {
            const auto index = (writeIndex_ + entries_.size() - 1 - i) % entries_.size();
            const auto& entry = entries_[index];
            if (entry.source == LedgerSource::Provider && entry.provider.providerId == providerId &&
                entry.provider.externalSceneId == externalSceneId) {
                return &entry;
            }
        }
        return nullptr;
    }


    const LedgerEntry* EventLedger::FindLatestEvent(Cinema::Events::EventDomain domain, Cinema::Events::StableKey subjectKey) const noexcept
    {
        for (std::size_t i = 0; i < size_; ++i) {
            const auto index = (writeIndex_ + entries_.size() - 1 - i) % entries_.size();
            const auto& entry = entries_[index];
            if (entry.source == LedgerSource::NormalizedEvent && entry.event.domain == domain &&
                entry.event.subjectKey == subjectKey) {
                return &entry;
            }
        }
        return nullptr;
    }

    std::size_t EventLedger::CopyRecent(LedgerEntry* out, std::size_t capacity) const noexcept
    {
        if (!out || capacity == 0 || size_ == 0) {
            return 0;
        }
        const auto count = std::min(capacity, size_);
        const auto oldest = (writeIndex_ + entries_.size() - size_) % entries_.size();
        const auto skip = size_ - count;
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = entries_[(oldest + skip + i) % entries_.size()];
        }
        return count;
    }
}
