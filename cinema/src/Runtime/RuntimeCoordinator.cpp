#include "Runtime/RuntimeCoordinator.h"

namespace Cinema::Runtime
{
    Cinema::Core::Identity RuntimeCoordinator::NextIdentity(bool allocateSessionHost, bool revokeWriter) noexcept
    {
        if (allocateSessionHost) {
            identity_.sessionId = nextSessionId_++;
            identity_.hostId = nextHostId_++;
            identity_.sceneEpoch = nextSceneEpoch_++;
            identity_.writerEpoch = nextWriterEpoch_++;
        } else if (revokeWriter) {
            identity_.writerEpoch = nextWriterEpoch_++;
        }

        identity_.sequence = nextSequence_++;
        return identity_;
    }

    RuntimeTransitionResult RuntimeCoordinator::RejectStale() noexcept
    {
        ++staleRejectCount_;
        return RuntimeTransitionResult::StaleIdentity;
    }

    bool RuntimeCoordinator::Matches(const Cinema::Core::Identity& identity) const noexcept
    {
        return identity_ == identity;
    }

    RuntimeTransitionResult RuntimeCoordinator::BeginSession(SessionKind kind, Cinema::Core::Identity& outIdentity) noexcept
    {
        if (state_ != SessionState::Idle || !identity_.IsZero()) {
            return RuntimeTransitionResult::Busy;
        }
        if (kind == SessionKind::None) {
            return RuntimeTransitionResult::InvalidState;
        }

        kind_ = kind;
        state_ = SessionState::Opening;
        writerActive_ = false;
        outIdentity = NextIdentity(true, false);
        CountApplied();
        return RuntimeTransitionResult::Applied;
    }

    RuntimeTransitionResult RuntimeCoordinator::CommitHostActive(
        const Cinema::Core::Identity& expected,
        Cinema::Core::Identity& outIdentity) noexcept
    {
        if (!Matches(expected)) {
            return RejectStale();
        }
        if (state_ != SessionState::Opening && state_ != SessionState::Resuming) {
            return RuntimeTransitionResult::InvalidState;
        }

        state_ = SessionState::Running;
        writerActive_ = true;
        outIdentity = NextIdentity(false, false);
        CountApplied();
        return RuntimeTransitionResult::Applied;
    }


    RuntimeTransitionResult RuntimeCoordinator::YieldToExternal(
        const Cinema::Core::Identity& expected, Cinema::Core::Identity& outIdentity) noexcept
    {
        if (!Matches(expected)) return RejectStale();
        if (state_ != SessionState::Running) return RuntimeTransitionResult::InvalidState;
        state_ = SessionState::Yielded;
        writerActive_ = false;
        outIdentity = NextIdentity(false, true);
        CountApplied();
        return RuntimeTransitionResult::Applied;
    }

    RuntimeTransitionResult RuntimeCoordinator::ResumeFromExternal(
        const Cinema::Core::Identity& expected, Cinema::Core::Identity& outIdentity) noexcept
    {
        if (!Matches(expected)) return RejectStale();
        if (state_ != SessionState::Yielded) return RuntimeTransitionResult::InvalidState;
        state_ = SessionState::Resuming;
        writerActive_ = false;
        outIdentity = NextIdentity(false, false);
        CountApplied();
        return RuntimeTransitionResult::Applied;
    }

    RuntimeTransitionResult RuntimeCoordinator::BeginClose(
        const Cinema::Core::Identity& expected,
        Cinema::Core::Identity& outIdentity) noexcept
    {
        if (!Matches(expected)) {
            return RejectStale();
        }
        switch (state_) {
        case SessionState::Opening:
        case SessionState::Running:
        case SessionState::InterruptPending:
        case SessionState::Suspended:
        case SessionState::Yielded:
        case SessionState::Resuming:
            break;
        default:
            return RuntimeTransitionResult::InvalidState;
        }

        state_ = SessionState::Closing;
        writerActive_ = false;
        outIdentity = NextIdentity(false, true);  // revoke all work from the old writer epoch first.
        CountApplied();
        return RuntimeTransitionResult::Applied;
    }

    RuntimeTransitionResult RuntimeCoordinator::CommitHostEnded(const Cinema::Core::Identity& expected) noexcept
    {
        if (!Matches(expected)) {
            return RejectStale();
        }
        if (state_ != SessionState::Closing) {
            return RuntimeTransitionResult::InvalidState;
        }

        state_ = SessionState::Idle;
        kind_ = SessionKind::None;
        writerActive_ = false;
        identity_ = {};
        ++nextSequence_;
        CountApplied();
        return RuntimeTransitionResult::Applied;
    }

    RuntimeTransitionResult RuntimeCoordinator::MarkFault(
        const Cinema::Core::Identity& expected,
        Cinema::Core::Identity& outIdentity) noexcept
    {
        if (!Matches(expected)) {
            return RejectStale();
        }
        if (state_ == SessionState::Idle || state_ == SessionState::Faulted) {
            return RuntimeTransitionResult::InvalidState;
        }

        state_ = SessionState::Faulted;
        writerActive_ = false;
        outIdentity = NextIdentity(false, true);
        CountApplied();
        return RuntimeTransitionResult::Applied;
    }

    void RuntimeCoordinator::RevokeWriterForTerminal() noexcept
    {
        if (state_ == SessionState::Idle && identity_.IsZero() && !writerActive_) {
            return;
        }

        writerActive_ = false;
        if (!identity_.IsZero()) {
            (void)NextIdentity(false, true);
        }
        ++transitionCount_;
    }

    void RuntimeCoordinator::ResetForTerminal() noexcept
    {
        if (state_ == SessionState::Idle && kind_ == SessionKind::None &&
            identity_.IsZero() && !writerActive_) {
            return;
        }

        state_ = SessionState::Idle;
        kind_ = SessionKind::None;
        writerActive_ = false;
        identity_ = {};
        ++nextSequence_;
        ++transitionCount_;
    }

    RuntimeSnapshot RuntimeCoordinator::Snapshot() const noexcept
    {
        return RuntimeSnapshot{
            state_,
            kind_,
            identity_,
            writerActive_,
            transitionCount_,
            staleRejectCount_
        };
    }
}
