#include "Runtime/TerminalCoordinator.h"

#include <array>

namespace Cinema::Runtime
{
    std::uint32_t TerminalCoordinator::Bit(TerminalReason reason) noexcept
    {
        if (reason == TerminalReason::None) return 0;
        return std::uint32_t{ 1 } << (static_cast<std::uint32_t>(reason) - 1U);
    }

    TerminalReason TerminalCoordinator::SelectHighestPriority(std::uint32_t mask) noexcept
    {
        constexpr std::array priority{
            TerminalReason::Shutdown, TerminalReason::NewGame, TerminalReason::LoadGame,
            TerminalReason::CriticalOverflow, TerminalReason::ProviderLost, TerminalReason::Timeout,
            TerminalReason::Fault, TerminalReason::Cancelled, TerminalReason::NormalCompletion
        };
        for (const auto reason : priority) {
            if ((mask & Bit(reason)) != 0) return reason;
        }
        return TerminalReason::None;
    }

    void TerminalCoordinator::Request(TerminalReason reason) noexcept
    {
        const auto bit = Bit(reason);
        if (bit == 0) return;
        pendingMask_.fetch_or(bit, std::memory_order_release);
        requestCount_.fetch_add(1, std::memory_order_relaxed);
    }

    bool TerminalCoordinator::HasPending() const noexcept
    {
        return pendingMask_.load(std::memory_order_acquire) != 0;
    }

    TerminalExecution TerminalCoordinator::ExecutePending(TerminalContext context) noexcept
    {
        return ExecuteMask(pendingMask_.exchange(0, std::memory_order_acq_rel), context);
    }

    TerminalExecution TerminalCoordinator::ExecuteNow(TerminalReason reason, TerminalContext context) noexcept
    {
        const auto direct = Bit(reason);
        if (direct != 0) requestCount_.fetch_add(1, std::memory_order_relaxed);
        return ExecuteMask(pendingMask_.exchange(0, std::memory_order_acq_rel) | direct, context);
    }

    TerminalExecution TerminalCoordinator::ExecuteMask(std::uint32_t mask, TerminalContext context) noexcept
    {
        TerminalExecution result{};
        result.reason = SelectHighestPriority(mask);
        const auto domainBefore = context.domain ? context.domain->ResourceSnapshot() : Cinema::Diagnostics::DomainResourceSnapshot{};
        const auto stackBefore = context.contextStack.Snapshot();
        const auto before = Cinema::Diagnostics::CaptureInvariantSnapshot(
            context.runtime.Snapshot(), context.host.Snapshot(),
            context.providerInbox.PendingCriticalCount() + context.eventInbox.PendingCount(),
            context.commandInbox.PendingCount(), context.hostLedger.Size(),
            result.reason == TerminalReason::None ? pendingMask_.load(std::memory_order_acquire) : 0,
            stackBefore.activeToken, stackBefore.suspendedCount, domainBefore);

        if (result.reason == TerminalReason::None) {
            result.invariant = before;
            result.zeroResourceGate = before.ZeroResourceGate();
            return result;
        }

        result.executed = true;

        // B3 single-owner cleanup order. Writer is revoked before any host or
        // gameplay lease release so no stale camera commit can race restoration.
        context.runtime.RevokeWriterForTerminal();
        if (context.domain) context.domain->RevokeWriterForTerminal();
        context.host.CancelForTerminal();
        if (context.domain) context.domain->ReleaseOwnedResourcesForTerminal();

        const auto providerDiscard = context.providerInbox.DiscardForTerminal();
        result.discardedProviderCritical = providerDiscard.critical;
        result.discardedProviderUpdates = providerDiscard.updates;
        result.discardedCommands = context.commandInbox.DiscardForTerminal();
        result.discardedEvents = context.eventInbox.DiscardForTerminal().events;
        result.discardedContexts = context.contextStack.Snapshot().depth;
        context.contextStack.Clear();
        context.contextRegistry.ResetForTerminal();
        result.discardedHostObservations = context.hostLedger.Size();
        context.hostLedger.ResetForTerminal();
        context.host.ResetForTerminal();
        context.runtime.ResetForTerminal();

        const auto stackAfter = context.contextStack.Snapshot();
        const auto domainAfter = context.domain ? context.domain->ResourceSnapshot() : Cinema::Diagnostics::DomainResourceSnapshot{};
        result.invariant = Cinema::Diagnostics::CaptureInvariantSnapshot(
            context.runtime.Snapshot(), context.host.Snapshot(),
            context.providerInbox.PendingCriticalCount() + context.eventInbox.PendingCount(),
            context.commandInbox.PendingCount(), context.hostLedger.Size(), pendingMask_.load(std::memory_order_acquire),
            stackAfter.activeToken, stackAfter.suspendedCount, domainAfter);
        result.zeroResourceGate = result.invariant.ZeroResourceGate();
        if (!result.zeroResourceGate) pendingMask_.fetch_or(Bit(result.reason), std::memory_order_release);

        result.idempotent = before.ZeroResourceGate() &&
            result.discardedProviderCritical == 0 && result.discardedProviderUpdates == 0 &&
            result.discardedCommands == 0 && result.discardedEvents == 0 &&
            result.discardedContexts == 0 && result.discardedHostObservations == 0;

        ++cleanupCount_;
        if (result.idempotent) ++idempotentCount_;
        lastReason_ = result.reason;
        lastZeroResourceGate_ = result.zeroResourceGate;
        return result;
    }

    TerminalSnapshot TerminalCoordinator::Snapshot() const noexcept
    {
        return { pendingMask_.load(std::memory_order_acquire), requestCount_.load(std::memory_order_relaxed),
            cleanupCount_, idempotentCount_, lastReason_, lastZeroResourceGate_ };
    }
}
