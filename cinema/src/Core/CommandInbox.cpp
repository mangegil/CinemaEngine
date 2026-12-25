#include "Core/CommandInbox.h"

namespace Cinema::Core
{
    CommandSubmitResult CommandInbox::Submit(const Command& command, CommandTicket& ticket) noexcept
    {
        const auto candidate = nextTicket_.fetch_add(1, std::memory_order_relaxed);
        const CommandEnvelope envelope{ candidate, command };

        // Count before publishing the queue cell so a concurrent consumer can
        // never underflow the pending count. Roll back on QueueFull.
        pendingCount_.fetch_add(1, std::memory_order_acq_rel);
        if (!queue_.TryPush(envelope)) {
            pendingCount_.fetch_sub(1, std::memory_order_acq_rel);
            ticket = 0;
            return CommandSubmitResult::QueueFull;
        }

        ticket = candidate;
        return CommandSubmitResult::Accepted;
    }

    CommandDrainBatch CommandInbox::Drain() noexcept
    {
        CommandDrainBatch batch{};
        CommandEnvelope envelope{};
        while (batch.count < batch.commands.size() && queue_.TryPop(envelope)) {
            pendingCount_.fetch_sub(1, std::memory_order_release);
            batch.commands[batch.count++] = envelope;
        }
        return batch;
    }
    std::size_t CommandInbox::DiscardForTerminal() noexcept
    {
        std::size_t discarded = 0;
        CommandEnvelope envelope{};
        while (queue_.TryPop(envelope)) {
            pendingCount_.fetch_sub(1, std::memory_order_release);
            ++discarded;
        }
        return discarded;
    }

}
