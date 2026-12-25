#include "Host/HostCoordinator.h"

namespace Cinema::Host
{
    bool HostCoordinator::SameSessionHostScene(const Cinema::Core::Identity& identity) const noexcept
    {
        return identity_.sessionId == identity.sessionId &&
               identity_.hostId == identity.hostId &&
               identity_.sceneEpoch == identity.sceneEpoch;
    }

    HostTransitionResult HostCoordinator::RejectStale() noexcept
    {
        ++staleRejectCount_;
        return HostTransitionResult::StaleIdentity;
    }

    HostTransitionResult HostCoordinator::RequestStart(
        HostKind kind,
        const Cinema::Core::Identity& identity,
        std::uint64_t requestStamp,
        std::uint64_t timeout,
        std::uint64_t claimWindow) noexcept
    {
        if (state_ != HostState::Inactive || identity.IsZero()) {
            return HostTransitionResult::InvalidState;
        }

        kind_ = kind;
        state_ = HostState::StartRequested;
        identity_ = identity;
        requestStamp_ = requestStamp;
        deadlineStamp_ = requestStamp + timeout;
        claimWindow_ = claimWindow;
        claimedObservationSequence_ = 0;
        ++transitionCount_;
        return HostTransitionResult::Applied;
    }

    HostTransitionResult HostCoordinator::RefreshIdentity(const Cinema::Core::Identity& identity) noexcept
    {
        if (!SameSessionHostScene(identity)) {
            return RejectStale();
        }
        if (identity.writerEpoch < identity_.writerEpoch || identity.sequence < identity_.sequence) {
            return RejectStale();
        }

        identity_ = identity;
        return HostTransitionResult::Applied;
    }

    HostTransitionResult HostCoordinator::RequestEnd(
        const Cinema::Core::Identity& identity,
        std::uint64_t requestStamp,
        std::uint64_t timeout,
        std::uint64_t claimWindow) noexcept
    {
        if (state_ != HostState::Active && state_ != HostState::StartRequested) {
            return HostTransitionResult::InvalidState;
        }
        if (!SameSessionHostScene(identity) || identity.writerEpoch < identity_.writerEpoch || identity.sequence < identity_.sequence) {
            return RejectStale();
        }

        identity_ = identity;
        state_ = HostState::EndRequested;
        requestStamp_ = requestStamp;
        deadlineStamp_ = requestStamp + timeout;
        claimWindow_ = claimWindow;
        claimedObservationSequence_ = 0;
        ++transitionCount_;
        return HostTransitionResult::Applied;
    }

    HostTransitionResult HostCoordinator::Cancel(const Cinema::Core::Identity& identity) noexcept
    {
        if (identity_ != identity) {
            return RejectStale();
        }
        if (state_ == HostState::Inactive || state_ == HostState::Ended) {
            return HostTransitionResult::InvalidState;
        }

        identity_ = identity;
        state_ = HostState::Cancelled;
        ++transitionCount_;
        return HostTransitionResult::Applied;
    }

    HostTransitionResult HostCoordinator::Release(const Cinema::Core::Identity& identity) noexcept
    {
        if (identity_ != identity) {
            return RejectStale();
        }
        if (state_ != HostState::Ended && state_ != HostState::Cancelled &&
            state_ != HostState::Failed && state_ != HostState::TimedOut) {
            return HostTransitionResult::InvalidState;
        }

        state_ = HostState::Inactive;
        kind_ = HostKind::Gameplay;
        identity_ = {};
        requestStamp_ = 0;
        deadlineStamp_ = 0;
        claimWindow_ = kDefaultClaimWindow;
        claimedObservationSequence_ = 0;
        ++transitionCount_;
        return HostTransitionResult::Applied;
    }

    void HostCoordinator::CancelForTerminal() noexcept
    {
        if (state_ == HostState::Inactive && identity_.IsZero()) {
            return;
        }
        if (state_ != HostState::Ended && state_ != HostState::Failed &&
            state_ != HostState::TimedOut && state_ != HostState::Cancelled) {
            state_ = HostState::Cancelled;
            ++transitionCount_;
        }
    }

    void HostCoordinator::ResetForTerminal() noexcept
    {
        if (state_ == HostState::Inactive && identity_.IsZero() &&
            kind_ == HostKind::Gameplay && requestStamp_ == 0 && deadlineStamp_ == 0) {
            return;
        }

        state_ = HostState::Inactive;
        kind_ = HostKind::Gameplay;
        identity_ = {};
        requestStamp_ = 0;
        deadlineStamp_ = 0;
        claimWindow_ = kDefaultClaimWindow;
        claimedObservationSequence_ = 0;
        ++transitionCount_;
    }

    HostAdvanceResult HostCoordinator::Advance(HostObservationLedger& ledger, std::uint64_t nowStamp) noexcept
    {
        HostAdvanceResult result{};
        HostObservationRecord record{};

        if (state_ == HostState::StartRequested) {
            if (ledger.Claim(HostObservationKind::Begin, kind_, identity_, requestStamp_, claimWindow_, record)) {
                state_ = HostState::Active;
                claimedObservationSequence_ = record.ledgerSequence;
                ++transitionCount_;
                result.ack = HostAckKind::Begin;
                result.identity = identity_;
                result.observationSequence = record.ledgerSequence;
                return result;
            }
            if (nowStamp >= deadlineStamp_) {
                state_ = HostState::TimedOut;
                ++transitionCount_;
                result.ack = HostAckKind::Timeout;
                result.identity = identity_;
                return result;
            }
        } else if (state_ == HostState::EndRequested) {
            if (ledger.Claim(HostObservationKind::End, kind_, identity_, requestStamp_, claimWindow_, record)) {
                state_ = HostState::Ended;
                claimedObservationSequence_ = record.ledgerSequence;
                ++transitionCount_;
                result.ack = HostAckKind::End;
                result.identity = identity_;
                result.observationSequence = record.ledgerSequence;
                return result;
            }
            if (nowStamp >= deadlineStamp_) {
                state_ = HostState::TimedOut;
                ++transitionCount_;
                result.ack = HostAckKind::Timeout;
                result.identity = identity_;
                return result;
            }
        }

        return result;
    }

    HostSnapshot HostCoordinator::Snapshot() const noexcept
    {
        return HostSnapshot{
            kind_,
            state_,
            identity_,
            requestStamp_,
            deadlineStamp_,
            transitionCount_,
            staleRejectCount_,
            claimedObservationSequence_
        };
    }
}
