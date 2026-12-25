#include "Host/HostCoordinator.h"
#include "Runtime/RuntimeCoordinator.h"

namespace
{
    using namespace Cinema;

    Core::Identity MakeIdentity(std::uint64_t session, std::uint64_t host, std::uint64_t epoch, std::uint64_t writer, std::uint64_t sequence)
    {
        return Core::Identity{ session, host, epoch, writer, sequence };
    }

    bool TestRetainedBeginBeforeRequest()
    {
        Host::HostObservationLedger ledger;
        Host::HostCoordinator host;
        const auto identity = MakeIdentity(1, 1, 1, 1, 1);

        (void)ledger.Record({ Host::HostObservationKind::Begin, Host::HostKind::CinemaTFC, 10, 98, 0, 0, 0 });
        if (host.RequestStart(Host::HostKind::CinemaTFC, identity, 100, 50) != Host::HostTransitionResult::Applied) return false;
        const auto result = host.Advance(ledger, 100);
        return result.ack == Host::HostAckKind::Begin && host.Snapshot().state == Host::HostState::Active && result.observationSequence != 0;
    }

    bool TestEndBeforeDuringAfterRequest()
    {
        for (int variant = 0; variant < 3; ++variant) {
            Host::HostObservationLedger ledger;
            Host::HostCoordinator host;
            auto identity = MakeIdentity(2 + variant, 5 + variant, 9 + variant, 1, 1);

            if (host.RequestStart(Host::HostKind::ExternalSceneTFC, identity, 100, 50) != Host::HostTransitionResult::Applied) return false;
            (void)ledger.Record({ Host::HostObservationKind::Begin, Host::HostKind::ExternalSceneTFC, 1, 101, identity.sessionId, identity.hostId, identity.sceneEpoch });
            if (host.Advance(ledger, 101).ack != Host::HostAckKind::Begin) return false;

            auto closing = identity;
            closing.writerEpoch = 2;
            closing.sequence = 2;

            if (variant == 0) {
                (void)ledger.Record({ Host::HostObservationKind::End, Host::HostKind::ExternalSceneTFC, 2, 109, identity.sessionId, identity.hostId, identity.sceneEpoch });
            }
            if (host.RequestEnd(closing, 110, 50) != Host::HostTransitionResult::Applied) return false;
            if (variant == 1) {
                (void)ledger.Record({ Host::HostObservationKind::End, Host::HostKind::ExternalSceneTFC, 2, 110, identity.sessionId, identity.hostId, identity.sceneEpoch });
            }
            if (variant == 2) {
                if (host.Advance(ledger, 111).ack != Host::HostAckKind::None) return false;
                (void)ledger.Record({ Host::HostObservationKind::End, Host::HostKind::ExternalSceneTFC, 2, 113, identity.sessionId, identity.hostId, identity.sceneEpoch });
            }

            const auto ended = host.Advance(ledger, 114);
            if (ended.ack != Host::HostAckKind::End || host.Snapshot().state != Host::HostState::Ended) return false;
            if (host.Release(closing) != Host::HostTransitionResult::Applied) return false;
            if (host.Snapshot().state != Host::HostState::Inactive) return false;
        }
        return true;
    }

    bool TestStaleHostAckCannotClaimNewScene()
    {
        Host::HostObservationLedger ledger;
        Host::HostCoordinator host;
        const auto sceneB = MakeIdentity(20, 30, 40, 50, 60);

        // Late End from scene A lands inside scene B's time window, but carries
        // scene-A hints. It must remain unclaimed.
        (void)ledger.Record({ Host::HostObservationKind::Begin, Host::HostKind::CinemaTFC, 10, 200, sceneB.sessionId, sceneB.hostId, sceneB.sceneEpoch });
        if (host.RequestStart(Host::HostKind::CinemaTFC, sceneB, 200, 50) != Host::HostTransitionResult::Applied) return false;
        if (host.Advance(ledger, 200).ack != Host::HostAckKind::Begin) return false;

        auto closingB = sceneB;
        closingB.writerEpoch = 51;
        closingB.sequence = 61;
        if (host.RequestEnd(closingB, 210, 50) != Host::HostTransitionResult::Applied) return false;

        (void)ledger.Record({ Host::HostObservationKind::End, Host::HostKind::CinemaTFC, 11, 211, 19, 29, 39 });
        if (host.Advance(ledger, 212).ack != Host::HostAckKind::None) return false;
        if (ledger.RejectedHintCount() == 0) return false;

        (void)ledger.Record({ Host::HostObservationKind::End, Host::HostKind::CinemaTFC, 12, 213, sceneB.sessionId, sceneB.hostId, sceneB.sceneEpoch });
        return host.Advance(ledger, 213).ack == Host::HostAckKind::End;
    }

    bool TestTimeoutAndStaleIdentity()
    {
        Host::HostObservationLedger ledger;
        Host::HostCoordinator host;
        const auto current = MakeIdentity(3, 4, 5, 6, 7);
        const auto stale = MakeIdentity(3, 99, 5, 6, 7);
        const auto sameHostButStaleSequence = MakeIdentity(3, 4, 5, 6, 6);

        if (host.RequestStart(Host::HostKind::CinemaTFC, current, 1000, 5) != Host::HostTransitionResult::Applied) return false;
        if (host.Cancel(stale) != Host::HostTransitionResult::StaleIdentity) return false;
        if (host.Cancel(sameHostButStaleSequence) != Host::HostTransitionResult::StaleIdentity) return false;
        if (host.Advance(ledger, 1004).ack != Host::HostAckKind::None) return false;
        const auto timeout = host.Advance(ledger, 1005);
        return timeout.ack == Host::HostAckKind::Timeout && host.Snapshot().state == Host::HostState::TimedOut && host.Snapshot().staleRejectCount == 2;
    }


    bool TestPartialStartThenEndConvergence()
    {
        Host::HostObservationLedger ledger;
        Host::HostCoordinator host;
        const auto opening = MakeIdentity(41, 51, 61, 71, 81);
        if (host.RequestStart(Host::HostKind::CinemaTFC, opening, 300, 50) != Host::HostTransitionResult::Applied) return false;

        auto closing = opening;
        closing.writerEpoch = 72;
        closing.sequence = 82;
        if (host.RequestEnd(closing, 305, 50) != Host::HostTransitionResult::Applied) return false;
        (void)ledger.Record({ Host::HostObservationKind::End, Host::HostKind::CinemaTFC, 2, 306, closing.sessionId, closing.hostId, closing.sceneEpoch });
        if (host.Advance(ledger, 306).ack != Host::HostAckKind::End) return false;
        if (host.Release(closing) != Host::HostTransitionResult::Applied) return false;
        return host.Snapshot().state == Host::HostState::Inactive;
    }

    bool TestCancelledLateBeginCannotResurrect()
    {
        Host::HostObservationLedger ledger;
        Host::HostCoordinator host;
        const auto identity = MakeIdentity(70, 80, 90, 100, 110);
        if (host.RequestStart(Host::HostKind::CinemaTFC, identity, 400, 50) != Host::HostTransitionResult::Applied) return false;
        if (host.Cancel(identity) != Host::HostTransitionResult::Applied) return false;

        (void)ledger.Record({ Host::HostObservationKind::Begin, Host::HostKind::CinemaTFC, 5, 401, identity.sessionId, identity.hostId, identity.sceneEpoch });
        if (host.Advance(ledger, 402).ack != Host::HostAckKind::None) return false;
        if (host.Snapshot().state != Host::HostState::Cancelled) return false;
        if (host.Release(identity) != Host::HostTransitionResult::Applied) return false;
        return host.Snapshot().state == Host::HostState::Inactive;
    }

    bool TestIntegratedNormalConvergence()
    {
        Runtime::RuntimeCoordinator runtime;
        Host::HostObservationLedger ledger;
        Host::HostCoordinator host;

        Core::Identity opening{};
        if (runtime.BeginSession(Runtime::SessionKind::Standalone, opening) != Runtime::RuntimeTransitionResult::Applied) return false;
        if (host.RequestStart(Host::HostKind::CinemaTFC, opening, 500, 50) != Host::HostTransitionResult::Applied) return false;
        (void)ledger.Record({ Host::HostObservationKind::Begin, Host::HostKind::CinemaTFC, 1, 501, opening.sessionId, opening.hostId, opening.sceneEpoch });
        const auto beginAck = host.Advance(ledger, 501);
        if (beginAck.ack != Host::HostAckKind::Begin) return false;

        Core::Identity running{};
        if (runtime.CommitHostActive(beginAck.identity, running) != Runtime::RuntimeTransitionResult::Applied) return false;
        if (host.RefreshIdentity(running) != Host::HostTransitionResult::Applied) return false;

        Core::Identity closing{};
        if (runtime.BeginClose(running, closing) != Runtime::RuntimeTransitionResult::Applied) return false;
        if (host.RequestEnd(closing, 510, 50) != Host::HostTransitionResult::Applied) return false;
        (void)ledger.Record({ Host::HostObservationKind::End, Host::HostKind::CinemaTFC, 2, 511, closing.sessionId, closing.hostId, closing.sceneEpoch });
        const auto endAck = host.Advance(ledger, 511);
        if (endAck.ack != Host::HostAckKind::End) return false;
        if (runtime.CommitHostEnded(endAck.identity) != Runtime::RuntimeTransitionResult::Applied) return false;
        if (host.Release(endAck.identity) != Host::HostTransitionResult::Applied) return false;

        return runtime.Snapshot().state == Runtime::SessionState::Idle && runtime.Snapshot().identity.IsZero() &&
               host.Snapshot().state == Host::HostState::Inactive && host.Snapshot().identity.IsZero();
    }


    bool TestProviderBoundDelayedBeginUsesExpandedClaimWindow()
    {
        Host::HostObservationLedger ledger;
        Host::HostCoordinator host;
        const auto identity = MakeIdentity(90, 91, 92, 93, 94);

        // Reproduces the high-FPS provider case: the native TFC Begin is
        // observed well after the generic 8-tick claim window, but still
        // belongs to the exact session/host/scene. Provider integrations may
        // explicitly widen both claim and timeout without weakening standalone.
        if (host.RequestStart(Host::HostKind::CinemaTFC, identity, 1000, 4096, 4096) != Host::HostTransitionResult::Applied) return false;
        (void)ledger.Record({ Host::HostObservationKind::Begin, Host::HostKind::CinemaTFC, 1, 1025, identity.sessionId, identity.hostId, identity.sceneEpoch });
        const auto delayed = host.Advance(ledger, 1025);
        if (delayed.ack != Host::HostAckKind::Begin || host.Snapshot().state != Host::HostState::Active) return false;

        // The default contract remains strict. The same 25-tick delay must not
        // be claimable unless the caller explicitly opts into the provider
        // window.
        Host::HostObservationLedger strictLedger;
        Host::HostCoordinator strictHost;
        const auto strictIdentity = MakeIdentity(95, 96, 97, 98, 99);
        if (strictHost.RequestStart(Host::HostKind::CinemaTFC, strictIdentity, 2000, 100) != Host::HostTransitionResult::Applied) return false;
        (void)strictLedger.Record({ Host::HostObservationKind::Begin, Host::HostKind::CinemaTFC, 2, 2025, strictIdentity.sessionId, strictIdentity.hostId, strictIdentity.sceneEpoch });
        return strictHost.Advance(strictLedger, 2025).ack == Host::HostAckKind::None &&
               strictHost.Snapshot().state == Host::HostState::StartRequested;
    }


    bool TestPlayerFirstPersonHostKindRoundTrip()
    {
        Host::HostObservationLedger ledger;
        Host::HostCoordinator host;
        const auto identity = MakeIdentity(120, 121, 122, 123, 124);

        if (host.RequestStart(Host::HostKind::PlayerFirstPerson, identity, 3000, 50) != Host::HostTransitionResult::Applied) return false;
        (void)ledger.Record({ Host::HostObservationKind::Begin, Host::HostKind::PlayerFirstPerson, 1, 3001,
            identity.sessionId, identity.hostId, identity.sceneEpoch });
        if (host.Advance(ledger, 3001).ack != Host::HostAckKind::Begin) return false;
        if (host.Snapshot().kind != Host::HostKind::PlayerFirstPerson || host.Snapshot().state != Host::HostState::Active) return false;

        if (host.RequestEnd(identity, 3010, 50) != Host::HostTransitionResult::Applied) return false;
        (void)ledger.Record({ Host::HostObservationKind::End, Host::HostKind::PlayerFirstPerson, 2, 3011,
            identity.sessionId, identity.hostId, identity.sceneEpoch });
        if (host.Advance(ledger, 3011).ack != Host::HostAckKind::End) return false;
        if (host.Release(identity) != Host::HostTransitionResult::Applied) return false;
        return host.Snapshot().state == Host::HostState::Inactive;
    }

    bool TestClaimWindowRejectsAncientObservation()
    {
        Host::HostObservationLedger ledger;
        Host::HostCoordinator host;
        const auto identity = MakeIdentity(7, 8, 9, 10, 11);

        (void)ledger.Record({ Host::HostObservationKind::Begin, Host::HostKind::CinemaTFC, 1, 10, 0, 0, 0 });
        if (host.RequestStart(Host::HostKind::CinemaTFC, identity, 100, 20) != Host::HostTransitionResult::Applied) return false;
        if (host.Advance(ledger, 101).ack != Host::HostAckKind::None) return false;
        return host.Snapshot().state == Host::HostState::StartRequested;
    }
}

bool RunHostCoordinatorTests()
{
    if (!TestRetainedBeginBeforeRequest()) return false;
    if (!TestEndBeforeDuringAfterRequest()) return false;
    if (!TestStaleHostAckCannotClaimNewScene()) return false;
    if (!TestTimeoutAndStaleIdentity()) return false;
    if (!TestPartialStartThenEndConvergence()) return false;
    if (!TestCancelledLateBeginCannotResurrect()) return false;
    if (!TestIntegratedNormalConvergence()) return false;
    if (!TestProviderBoundDelayedBeginUsesExpandedClaimWindow()) return false;
    if (!TestPlayerFirstPersonHostKindRoundTrip()) return false;
    if (!TestClaimWindowRejectsAncientObservation()) return false;
    return true;
}
