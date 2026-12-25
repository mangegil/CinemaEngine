#pragma once

#include "Cinema/Core/FixedMpmcQueue.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace Cinema::Core
{
    enum class ProviderSignalKind : std::uint8_t
    {
        Begin,
        Update,
        End,
        ProviderLost
    };

    struct ProviderSignal final
    {
        ProviderSignalKind kind{};
        std::uint32_t providerId{};
        std::uint32_t externalSceneId{};  // 0 is valid.
        std::uint64_t sourceSequence{};
        std::uint64_t monotonicStamp{};
        std::uint32_t producerThreadId{};  // diagnostics only.
    };
    static_assert(std::is_trivially_copyable_v<ProviderSignal>);

    struct ProviderDrainBatch final
    {
        static constexpr std::size_t kMaxSignals = 64 + 192;
        std::array<ProviderSignal, kMaxSignals> signals{};
        std::size_t count{};
        std::size_t criticalCount{};
        std::size_t updateCount{};  // post-coalescing count.
        std::uint64_t droppedUpdates{};
        bool criticalOverflow{};
    };

    struct ProviderTerminalDiscard final
    {
        std::size_t critical{};
        std::size_t updates{};
        bool hadCriticalOverflow{};
    };

    class ProviderInbox final
    {
    public:
        static constexpr std::size_t kCriticalCapacity = 64;
        static constexpr std::size_t kUpdateCapacity = 192;

        [[nodiscard]] bool Publish(const ProviderSignal& signal) noexcept;
        [[nodiscard]] ProviderDrainBatch Drain() noexcept;
        [[nodiscard]] ProviderTerminalDiscard DiscardForTerminal() noexcept;

        [[nodiscard]] bool HasCriticalOverflow() const noexcept
        {
            return criticalOverflow_.load(std::memory_order_acquire);
        }

        [[nodiscard]] std::uint64_t PendingCriticalCount() const noexcept
        {
            return pendingCritical_.load(std::memory_order_acquire);
        }

        [[nodiscard]] std::uint64_t DroppedUpdateCount() const noexcept
        {
            return droppedUpdates_.load(std::memory_order_relaxed);
        }

    private:
        FixedMpmcQueue<ProviderSignal, kCriticalCapacity> critical_{};
        FixedMpmcQueue<ProviderSignal, kUpdateCapacity> updates_{};
        std::atomic<bool> criticalOverflow_{ false };
        std::atomic<std::uint64_t> droppedUpdates_{ 0 };
        std::atomic<std::uint64_t> pendingCritical_{ 0 };
        std::atomic<std::uint64_t> pendingUpdates_{ 0 };
    };
}
