#include "Runtime/MainThreadEventPump.h"

namespace Cinema::Runtime
{
    MainThreadEventPump& MainThreadEventPump::GetSingleton() noexcept
    {
        static MainThreadEventPump singleton;
        return singleton;
    }

    bool MainThreadEventPump::ValidateOrAdoptMainThread(std::uint32_t currentThreadId) noexcept
    {
        if (mainThreadId_ == 0) {
            mainThreadId_ = currentThreadId;
            return true;
        }
        if (currentThreadId != mainThreadId_) {
            ++wrongThreadCount_;
            return false;
        }
        return true;
    }

    TerminalContext MainThreadEventPump::MakeTerminalContext() noexcept
    {
        return TerminalContext{
            runtimeCoordinator_, hostCoordinator_, hostObservationLedger_, providerInbox_, commandInbox_,
            eventInbox_, contextRegistry_, contextStack_, terminalDomain_
        };
    }

    bool MainThreadEventPump::ApplyPendingTerminalIfAny() noexcept
    {
        if (!terminalCoordinator_.HasPending()) return false;
        lastTerminal_ = terminalCoordinator_.ExecutePending(MakeTerminalContext());
        return lastTerminal_.executed;
    }

    bool MainThreadEventPump::ApplyWorldBoundary(TerminalReason reason, std::uint32_t currentThreadId) noexcept
    {
        if (!ValidateOrAdoptMainThread(currentThreadId)) {
            terminalCoordinator_.Request(reason);
            return false;
        }
        lastTerminal_ = terminalCoordinator_.ExecuteNow(reason, MakeTerminalContext());
        return lastTerminal_.executed && lastTerminal_.zeroResourceGate;
    }

    bool MainThreadEventPump::Tick(float dt, std::uint32_t currentThreadId) noexcept
    {
        if (!ValidateOrAdoptMainThread(currentThreadId)) return false;
        ++tickCount_;
        lastDt_ = dt;

        if (ApplyPendingTerminalIfAny()) return true;

        auto providerBatch = providerInbox_.Drain();
        providerSignalsDrained_ += providerBatch.count;
        bool providerLost = false;
        for (std::size_t i = 0; i < providerBatch.count; ++i) {
            if (providerBatch.signals[i].kind == Cinema::Core::ProviderSignalKind::ProviderLost) {
                providerLost = true;
                (void)ledger_.Record(providerBatch.signals[i]);
            }
        }
        if (providerBatch.criticalOverflow) terminalCoordinator_.Request(TerminalReason::CriticalOverflow);
        if (providerLost) terminalCoordinator_.Request(TerminalReason::ProviderLost);
        if (terminalCoordinator_.HasPending()) {
            lastTerminal_ = terminalCoordinator_.ExecutePending(MakeTerminalContext());
            return true;
        }

        auto eventBatch = eventInbox_.Drain();
        eventsDrained_ += eventBatch.count;
        if (eventBatch.overflow) {
            terminalCoordinator_.Request(TerminalReason::CriticalOverflow);
            lastTerminal_ = terminalCoordinator_.ExecutePending(MakeTerminalContext());
            return true;
        }

        auto commandBatch = commandInbox_.Drain();
        commandsDrained_ += commandBatch.count;

        for (std::size_t i = 0; i < providerBatch.count; ++i) {
            if (providerBatch.signals[i].kind != Cinema::Core::ProviderSignalKind::ProviderLost) {
                (void)ledger_.Record(providerBatch.signals[i]);
            }
        }
        for (std::size_t i = 0; i < eventBatch.count; ++i) {
            (void)ledger_.Record(eventBatch.signals[i]);
            contextRegistry_.Observe(eventBatch.signals[i]);
            lastEvent_ = eventBatch.signals[i];
            hasLastEvent_ = true;
        }

        CommandContext commandContext{ runtimeCoordinator_, hostCoordinator_, hostObservationLedger_, terminalCoordinator_, tickCount_ };
        for (std::size_t i = 0; i < commandBatch.count; ++i) {
            (void)ledger_.Record(commandBatch.commands[i]);
            // HF14A19R43A: CinemaCore intentionally has no spdlog/CommonLib dependency.
            // Provider-start diagnostics live at the first line of the plugin-side
            // BeginExternalScene consumer, which is the first potentially blocking
            // stage after this queue dispatch. Keep this core pump dependency-free.
            if (commandConsumer_) commandConsumer_->HandleCommand(commandBatch.commands[i], commandContext);
        }

        if (terminalCoordinator_.HasPending()) {
            lastTerminal_ = terminalCoordinator_.ExecutePending(MakeTerminalContext());
            return true;
        }

        const auto hostAdvance = hostCoordinator_.Advance(hostObservationLedger_, tickCount_);
        if (hostAdvance.ack == Cinema::Host::HostAckKind::Begin) {
            const auto runtimeBeforeBegin = runtimeCoordinator_.Snapshot();
            if (runtimeBeforeBegin.state == SessionState::Opening || runtimeBeforeBegin.state == SessionState::Resuming) {
                Cinema::Core::Identity committed{};
                if (runtimeCoordinator_.CommitHostActive(hostAdvance.identity, committed) == RuntimeTransitionResult::Applied) {
                    (void)hostCoordinator_.RefreshIdentity(committed);
                    if (commandConsumer_) {
                        (void)commandConsumer_->HandleHostAck(hostAdvance.ack, committed, commandContext);
                    }
                }
            } else if (runtimeBeforeBegin.state == SessionState::Running) {
                // HF14A19R5: physical camera-host switches inside an already-running
                // Cinema session are NOT RuntimeCoordinator session begins/resumes.
                // R4 incorrectly called CommitHostActive here; that API rejects
                // RUNNING by contract, so the PlayerFirstPerson Begin ACK vanished
                // and native look was never armed. Deliver the host ACK directly
                // without mutating session identity/state.
                if (commandConsumer_) {
                    (void)commandConsumer_->HandleHostAck(hostAdvance.ack, hostAdvance.identity, commandContext);
                }
            }
        } else if (hostAdvance.ack == Cinema::Host::HostAckKind::End) {
            const bool handoffHandled = commandConsumer_ && commandConsumer_->HandleHostAck(hostAdvance.ack, hostAdvance.identity, commandContext);
            if (!handoffHandled) terminalCoordinator_.Request(TerminalReason::NormalCompletion);
        } else if (hostAdvance.ack == Cinema::Host::HostAckKind::Timeout) {
            Cinema::Core::Identity faulted{};
            if (runtimeCoordinator_.MarkFault(hostAdvance.identity, faulted) == RuntimeTransitionResult::Applied) {
                (void)hostCoordinator_.RefreshIdentity(faulted);
            }
            terminalCoordinator_.Request(TerminalReason::Timeout);
        }

        if (terminalCoordinator_.HasPending()) {
            lastTerminal_ = terminalCoordinator_.ExecutePending(MakeTerminalContext());
            return true;
        }

        if (commandConsumer_) commandConsumer_->TickDomain(dt, commandContext);
        if (terminalCoordinator_.HasPending()) lastTerminal_ = terminalCoordinator_.ExecutePending(MakeTerminalContext());
        return true;
    }

    PumpSnapshot MainThreadEventPump::Snapshot() const noexcept
    {
        const auto criticalOverflow = providerInbox_.HasCriticalOverflow() || eventInbox_.HasOverflow();
        const auto runtime = runtimeCoordinator_.Snapshot();
        const auto host = hostCoordinator_.Snapshot();
        const auto terminal = terminalCoordinator_.Snapshot();
        const auto stack = contextStack_.Snapshot();
        const auto contexts = contextRegistry_.Snapshot();
        const auto domain = terminalDomain_ ? terminalDomain_->ResourceSnapshot() : Cinema::Diagnostics::DomainResourceSnapshot{};
        const auto invariant = Cinema::Diagnostics::CaptureInvariantSnapshot(
            runtime, host, providerInbox_.PendingCriticalCount() + eventInbox_.PendingCount(), commandInbox_.PendingCount(),
            hostObservationLedger_.Size(), terminal.pendingMask, stack.activeToken, stack.suspendedCount, domain);

        return PumpSnapshot{
            tickCount_, mainThreadId_, wrongThreadCount_, providerSignalsDrained_, commandsDrained_, eventsDrained_,
            eventInbox_.DroppedCount(), providerInbox_.DroppedUpdateCount(), ledger_.LatestSequence(), criticalOverflow,
            criticalOverflow || terminal.pendingMask != 0, runtime, host, hostObservationLedger_.Size(),
            hostObservationLedger_.RejectedHintCount(), terminal, lastTerminal_, invariant, contexts, stack,
            adapterRegistry_.Snapshot(), hasLastEvent_, lastEvent_
        };
    }
}
