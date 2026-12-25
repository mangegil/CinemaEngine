#pragma once

#include "Cinema/Core/FixedMpmcQueue.h"
#include "Events/EventSignal.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Cinema::Events
{
    struct EventSignalBatch final
    {
        std::array<EventSignal, 256> signals{};
        std::size_t count{};
        bool overflow{};
    };

    struct EventSignalDiscard final
    {
        std::uint64_t events{};
        bool hadOverflow{};
    };

    class EventSignalInbox final
    {
    public:
        static constexpr std::size_t kCapacity = 256;

        [[nodiscard]] bool Publish(const EventSignal& signal) noexcept;
        [[nodiscard]] EventSignalBatch Drain() noexcept;
        [[nodiscard]] EventSignalDiscard DiscardForTerminal() noexcept;

        [[nodiscard]] bool HasOverflow() const noexcept { return overflow_.load(std::memory_order_acquire); }
        [[nodiscard]] std::uint64_t PendingCount() const noexcept { return pending_.load(std::memory_order_relaxed); }
        [[nodiscard]] std::uint64_t DroppedCount() const noexcept { return dropped_.load(std::memory_order_relaxed); }

    private:
        Cinema::Core::FixedMpmcQueue<EventSignal, kCapacity> queue_{};
        std::atomic<std::uint64_t> pending_{ 0 };
        std::atomic<std::uint64_t> dropped_{ 0 };
        std::atomic<bool> overflow_{ false };
    };
}
