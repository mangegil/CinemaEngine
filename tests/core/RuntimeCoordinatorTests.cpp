#include "Runtime/RuntimeCoordinator.h"

bool RunHostCoordinatorTests();

namespace
{
    using namespace Cinema;

    bool TestSingleAuthorityAndNormalLifecycle()
    {
        Runtime::RuntimeCoordinator coordinator;
        Core::Identity opening{};
        if (coordinator.BeginSession(Runtime::SessionKind::Standalone, opening) != Runtime::RuntimeTransitionResult::Applied) return false;
        if (opening.IsZero()) return false;
        if (coordinator.Snapshot().state != Runtime::SessionState::Opening) return false;
        if (coordinator.Snapshot().writerActive) return false;

        Core::Identity ignored{};
        if (coordinator.BeginSession(Runtime::SessionKind::ExternalScene, ignored) != Runtime::RuntimeTransitionResult::Busy) return false;

        Core::Identity running{};
        if (coordinator.CommitHostActive(opening, running) != Runtime::RuntimeTransitionResult::Applied) return false;
        if (running == opening || running.writerEpoch != opening.writerEpoch) return false;
        if (coordinator.Snapshot().state != Runtime::SessionState::Running || !coordinator.Snapshot().writerActive) return false;

        Core::Identity closing{};
        if (coordinator.BeginClose(running, closing) != Runtime::RuntimeTransitionResult::Applied) return false;
        if (closing.writerEpoch == running.writerEpoch) return false;
        if (coordinator.Snapshot().state != Runtime::SessionState::Closing || coordinator.Snapshot().writerActive) return false;

        if (coordinator.CommitHostEnded(closing) != Runtime::RuntimeTransitionResult::Applied) return false;
        const auto ended = coordinator.Snapshot();
        return ended.state == Runtime::SessionState::Idle && ended.kind == Runtime::SessionKind::None && ended.identity.IsZero() && !ended.writerActive;
    }

    bool TestStaleIdentityCannotMutate()
    {
        Runtime::RuntimeCoordinator coordinator;
        Core::Identity opening{};
        if (coordinator.BeginSession(Runtime::SessionKind::Standalone, opening) != Runtime::RuntimeTransitionResult::Applied) return false;

        Core::Identity running{};
        if (coordinator.CommitHostActive(opening, running) != Runtime::RuntimeTransitionResult::Applied) return false;

        Core::Identity staleOutput{};
        if (coordinator.BeginClose(opening, staleOutput) != Runtime::RuntimeTransitionResult::StaleIdentity) return false;
        if (coordinator.Snapshot().state != Runtime::SessionState::Running) return false;

        Core::Identity closing{};
        if (coordinator.BeginClose(running, closing) != Runtime::RuntimeTransitionResult::Applied) return false;
        if (coordinator.CommitHostEnded(running) != Runtime::RuntimeTransitionResult::StaleIdentity) return false;
        if (coordinator.Snapshot().state != Runtime::SessionState::Closing) return false;

        if (coordinator.CommitHostEnded(closing) != Runtime::RuntimeTransitionResult::Applied) return false;

        Core::Identity sceneB{};
        if (coordinator.BeginSession(Runtime::SessionKind::ExternalScene, sceneB) != Runtime::RuntimeTransitionResult::Applied) return false;
        if (sceneB.sessionId == opening.sessionId || sceneB.sceneEpoch == opening.sceneEpoch) return false;

        Core::Identity impossible{};
        if (coordinator.MarkFault(closing, impossible) != Runtime::RuntimeTransitionResult::StaleIdentity) return false;
        const auto snapshot = coordinator.Snapshot();
        return snapshot.state == Runtime::SessionState::Opening && snapshot.identity == sceneB && snapshot.staleRejectCount >= 3;
    }

    bool TestFaultRevokesWriterEpoch()
    {
        Runtime::RuntimeCoordinator coordinator;
        Core::Identity opening{};
        if (coordinator.BeginSession(Runtime::SessionKind::EditorStandalone, opening) != Runtime::RuntimeTransitionResult::Applied) return false;
        Core::Identity running{};
        if (coordinator.CommitHostActive(opening, running) != Runtime::RuntimeTransitionResult::Applied) return false;

        Core::Identity faulted{};
        if (coordinator.MarkFault(running, faulted) != Runtime::RuntimeTransitionResult::Applied) return false;
        const auto snapshot = coordinator.Snapshot();
        return snapshot.state == Runtime::SessionState::Faulted && !snapshot.writerActive && faulted.writerEpoch != running.writerEpoch;
    }
}

int main()
{
    if (!TestSingleAuthorityAndNormalLifecycle()) return 1;
    if (!TestStaleIdentityCannotMutate()) return 2;
    if (!TestFaultRevokesWriterEpoch()) return 3;
    if (!RunHostCoordinatorTests()) return 4;
    return 0;
}
