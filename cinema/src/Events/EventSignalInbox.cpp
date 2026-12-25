#include "Events/EventSignalInbox.h"

namespace Cinema::Events
{
    bool EventSignalInbox::Publish(const EventSignal& signal) noexcept
    {
        if (!queue_.TryPush(signal)) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            overflow_.store(true, std::memory_order_release);
            return false;
        }
        pending_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    EventSignalBatch EventSignalInbox::Drain() noexcept
    {
        EventSignalBatch batch{};
        EventSignal signal{};
        while (batch.count < batch.signals.size() && queue_.TryPop(signal)) {
            batch.signals[batch.count++] = signal;
            pending_.fetch_sub(1, std::memory_order_relaxed);
        }
        batch.overflow = overflow_.load(std::memory_order_acquire);
        return batch;
    }

    EventSignalDiscard EventSignalInbox::DiscardForTerminal() noexcept
    {
        EventSignalDiscard result{};
        EventSignal signal{};
        while (queue_.TryPop(signal)) {
            ++result.events;
            pending_.fetch_sub(1, std::memory_order_relaxed);
        }
        result.hadOverflow = overflow_.exchange(false, std::memory_order_acq_rel);
        return result;
    }
}
