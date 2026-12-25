#include "Host/HostObservationLedger.h"

#include <algorithm>
#include <limits>

namespace Cinema::Host
{
    HostObservationRecord& HostObservationLedger::Allocate() noexcept
    {
        auto& record = entries_[writeIndex_];
        record = {};
        writeIndex_ = (writeIndex_ + 1) % entries_.size();
        size_ = std::min(size_ + 1, entries_.size());
        record.ledgerSequence = ++sequence_;
        return record;
    }

    const HostObservationRecord& HostObservationLedger::Record(const HostObservation& observation) noexcept
    {
        auto& record = Allocate();
        record.observation = observation;
        return record;
    }

    bool HostObservationLedger::HintMatches(
        const HostObservation& observation,
        const Cinema::Core::Identity& identity) noexcept
    {
        if (observation.sessionHint != 0 && observation.sessionHint != identity.sessionId) {
            return false;
        }
        if (observation.hostHint != 0 && observation.hostHint != identity.hostId) {
            return false;
        }
        if (observation.sceneEpochHint != 0 && observation.sceneEpochHint != identity.sceneEpoch) {
            return false;
        }
        return true;
    }

    void HostObservationLedger::ResetForTerminal() noexcept
    {
        entries_ = {};
        writeIndex_ = 0;
        size_ = 0;
        // sequence_ and rejectedHintCount_ remain monotonic diagnostics.
    }

    bool HostObservationLedger::Claim(
        HostObservationKind kind,
        HostKind hostKind,
        const Cinema::Core::Identity& requestIdentity,
        std::uint64_t requestStamp,
        std::uint64_t claimWindow,
        HostObservationRecord& outRecord) noexcept
    {
        HostObservationRecord* best = nullptr;
        std::uint64_t bestDistance = std::numeric_limits<std::uint64_t>::max();

        for (std::size_t i = 0; i < size_; ++i) {
            auto& record = entries_[(writeIndex_ + entries_.size() - 1 - i) % entries_.size()];
            const auto& observation = record.observation;
            if (record.claimed || observation.kind != kind || observation.hostKind != hostKind) {
                continue;
            }

            if (!HintMatches(observation, requestIdentity)) {
                // A bound observation from another session/host/scene can never
                // become valid for this monotonic identity space. Consume it as
                // rejected so it cannot spam later claim scans.
                record.claimed = true;
                record.claimedByHost = 0;
                ++rejectedHintCount_;
                continue;
            }

            const auto distance = observation.monotonicStamp >= requestStamp
                ? observation.monotonicStamp - requestStamp
                : requestStamp - observation.monotonicStamp;
            if (distance > claimWindow) {
                continue;
            }

            if (!best || distance < bestDistance ||
                (distance == bestDistance && record.ledgerSequence > best->ledgerSequence)) {
                best = &record;
                bestDistance = distance;
            }
        }

        if (!best) {
            return false;
        }

        best->claimed = true;
        best->claimedByHost = requestIdentity.hostId;
        outRecord = *best;
        return true;
    }
}
