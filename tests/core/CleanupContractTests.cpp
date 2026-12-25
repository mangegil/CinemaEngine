#include "Core/CommandInbox.h"
#include "Core/ProviderInbox.h"
#include "Events/EventSignalInbox.h"
#include "Scene/ContextStack.h"
#include "Scene/SceneContextRegistry.h"
#include "Host/HostCoordinator.h"
#include "Host/HostObservationLedger.h"
#include "Runtime/RuntimeCoordinator.h"
#include "Runtime/TerminalCoordinator.h"

#include <array>

namespace
{
    using namespace Cinema;

    struct Fixture final
    {
        Runtime::RuntimeCoordinator runtime{};
        Host::HostCoordinator host{};
        Host::HostObservationLedger hostLedger{};
        Core::ProviderInbox provider{};
        Core::CommandInbox commands{};
        Events::EventSignalInbox events{};
        Scene::SceneContextRegistry contexts{};
        Scene::ContextStack contextStack{};
        Runtime::TerminalCoordinator terminal{};

        [[nodiscard]] Runtime::TerminalContext Context() noexcept
        {
            return { runtime, host, hostLedger, provider, commands, events, contexts, contextStack };
        }

        bool MakeRunning()
        {
            Core::Identity opening{};
            if (runtime.BeginSession(Runtime::SessionKind::Standalone, opening) != Runtime::RuntimeTransitionResult::Applied) return false;
            if (host.RequestStart(Host::HostKind::CinemaTFC, opening, 100, 50) != Host::HostTransitionResult::Applied) return false;
            (void)hostLedger.Record({ Host::HostObservationKind::Begin, Host::HostKind::CinemaTFC, 1, 101,
                opening.sessionId, opening.hostId, opening.sceneEpoch });
            const auto ack = host.Advance(hostLedger, 101);
            if (ack.ack != Host::HostAckKind::Begin) return false;
            Core::Identity running{};
            if (runtime.CommitHostActive(ack.identity, running) != Runtime::RuntimeTransitionResult::Applied) return false;
            if (host.RefreshIdentity(running) != Host::HostTransitionResult::Applied) return false;
            return true;
        }

        bool SeedPendingWork()
        {
            if (!provider.Publish({ Core::ProviderSignalKind::Begin, 7, 0, 1, 200, 11 })) return false;
            if (!provider.Publish({ Core::ProviderSignalKind::Update, 7, 0, 2, 201, 11 })) return false;
            Core::CommandTicket ticket{};
            if (commands.Submit({ Core::CommandKind::DiagnosticPing, runtime.Snapshot().identity, 1, 2 }, ticket) != Core::CommandSubmitResult::Accepted) return false;
            if (ticket == 0) return false;
            (void)hostLedger.Record({ Host::HostObservationKind::End, Host::HostKind::CinemaTFC, 2, 202, 0, 0, 0 });
            Events::EventSignal event{};
            event.domain = Events::EventDomain::Dialogue;
            event.verb = Events::EventVerb::Begin;
            event.subjectKey = Events::StableHash("cleanup-test");
            event.sourceSequence = 1;
            event.monotonicStamp = 1;
            if (!events.Publish(event)) return false;
            Scene::SceneDescriptor descriptor{};
            descriptor.kind = Scene::SceneKind::ScriptedEvent;
            descriptor.triggerOrigin = Scene::TriggerOrigin::Script;
            Events::ContextToken token{};
            if (contexts.OpenExplicit(descriptor, contextStack, token) != Scene::ContextRegistryResult::Applied || token == 0) return false;
            return true;
        }
    };

    bool TestEveryTerminalReasonConverges()
    {
        constexpr std::array reasons{
            Runtime::TerminalReason::NormalCompletion,
            Runtime::TerminalReason::Cancelled,
            Runtime::TerminalReason::Fault,
            Runtime::TerminalReason::Timeout,
            Runtime::TerminalReason::ProviderLost,
            Runtime::TerminalReason::CriticalOverflow,
            Runtime::TerminalReason::LoadGame,
            Runtime::TerminalReason::NewGame,
            Runtime::TerminalReason::Shutdown
        };

        for (const auto reason : reasons) {
            Fixture f;
            if (!f.MakeRunning() || !f.SeedPendingWork()) return false;
            const auto result = f.terminal.ExecuteNow(reason, f.Context());
            if (!result.executed || result.reason != reason || !result.zeroResourceGate) return false;
            if (result.invariant.sessionState != Runtime::SessionState::Idle) return false;
            if (result.invariant.hostState != Host::HostState::Inactive) return false;
            if (!result.invariant.identity.IsZero()) return false;
            if (result.discardedProviderCritical != 1 || result.discardedProviderUpdates != 1) return false;
            if (result.discardedCommands != 1 || result.discardedEvents != 1 || result.discardedContexts != 1 || result.discardedHostObservations == 0) return false;
            if (f.provider.HasCriticalOverflow() || f.provider.PendingCriticalCount() != 0) return false;
            if (f.hostLedger.Size() != 0 || f.events.PendingCount() != 0 || f.contextStack.Snapshot().depth != 0) return false;
            if (f.runtime.Snapshot().state != Runtime::SessionState::Idle || !f.runtime.Snapshot().identity.IsZero()) return false;
            if (f.host.Snapshot().state != Host::HostState::Inactive || !f.host.Snapshot().identity.IsZero()) return false;

            const auto second = f.terminal.ExecuteNow(reason, f.Context());
            if (!second.executed || !second.idempotent || !second.zeroResourceGate) return false;
        }
        return true;
    }

    bool TestCriticalOverflowFailClosedAndClearsSticky()
    {
        Fixture f;
        if (!f.MakeRunning()) return false;
        for (std::size_t i = 0; i < Core::ProviderInbox::kCriticalCapacity; ++i) {
            if (!f.provider.Publish({ Core::ProviderSignalKind::Begin, 9, static_cast<std::uint32_t>(i), i + 1, i + 1, 1 })) return false;
        }
        if (f.provider.Publish({ Core::ProviderSignalKind::End, 9, 999, 999, 999, 1 })) return false;
        if (!f.provider.HasCriticalOverflow()) return false;

        f.terminal.Request(Runtime::TerminalReason::CriticalOverflow);
        const auto result = f.terminal.ExecutePending(f.Context());
        return result.executed && result.reason == Runtime::TerminalReason::CriticalOverflow &&
               result.zeroResourceGate && result.discardedProviderCritical == Core::ProviderInbox::kCriticalCapacity &&
               !f.provider.HasCriticalOverflow() && f.provider.PendingCriticalCount() == 0;
    }

    bool TestTerminalPriorityIsDeterministic()
    {
        Fixture f;
        if (!f.MakeRunning()) return false;
        f.terminal.Request(Runtime::TerminalReason::Cancelled);
        f.terminal.Request(Runtime::TerminalReason::ProviderLost);
        f.terminal.Request(Runtime::TerminalReason::Shutdown);
        const auto result = f.terminal.ExecutePending(f.Context());
        return result.executed && result.reason == Runtime::TerminalReason::Shutdown && result.zeroResourceGate;
    }

    bool TestMatchingHostEndUsesTerminalContract()
    {
        Fixture f;
        if (!f.MakeRunning()) return false;

        Core::Identity closing{};
        const auto running = f.runtime.Snapshot().identity;
        if (f.runtime.BeginClose(running, closing) != Runtime::RuntimeTransitionResult::Applied) return false;
        if (f.host.RequestEnd(closing, 300, 50) != Host::HostTransitionResult::Applied) return false;
        (void)f.hostLedger.Record({ Host::HostObservationKind::End, Host::HostKind::CinemaTFC, 9, 301,
            closing.sessionId, closing.hostId, closing.sceneEpoch });
        const auto ack = f.host.Advance(f.hostLedger, 301);
        if (ack.ack != Host::HostAckKind::End || f.host.Snapshot().state != Host::HostState::Ended) return false;

        const auto result = f.terminal.ExecuteNow(Runtime::TerminalReason::NormalCompletion, f.Context());
        return result.executed && result.reason == Runtime::TerminalReason::NormalCompletion &&
               result.zeroResourceGate && f.runtime.Snapshot().state == Runtime::SessionState::Idle &&
               f.host.Snapshot().state == Host::HostState::Inactive;
    }

    bool TestCancelledHostUsesSameTerminalContract()
    {
        Fixture f;
        if (!f.MakeRunning()) return false;
        const auto current = f.runtime.Snapshot().identity;
        if (f.host.Cancel(current) != Host::HostTransitionResult::Applied) return false;
        const auto result = f.terminal.ExecuteNow(Runtime::TerminalReason::Cancelled, f.Context());
        return result.executed && result.zeroResourceGate &&
               f.runtime.Snapshot().state == Runtime::SessionState::Idle &&
               f.host.Snapshot().state == Host::HostState::Inactive;
    }

    bool TestIdleWorldBoundaryIsIdempotent()
    {
        Fixture f;
        const auto result = f.terminal.ExecuteNow(Runtime::TerminalReason::LoadGame, f.Context());
        return result.executed && result.idempotent && result.zeroResourceGate &&
               f.terminal.Snapshot().cleanupCount == 1 && f.terminal.Snapshot().idempotentCount == 1;
    }
}

int main()
{
    if (!TestEveryTerminalReasonConverges()) return 1;
    if (!TestCriticalOverflowFailClosedAndClearsSticky()) return 2;
    if (!TestTerminalPriorityIsDeterministic()) return 3;
    if (!TestMatchingHostEndUsesTerminalContract()) return 4;
    if (!TestCancelledHostUsesSameTerminalContract()) return 5;
    if (!TestIdleWorldBoundaryIsIdempotent()) return 6;
    return 0;
}
