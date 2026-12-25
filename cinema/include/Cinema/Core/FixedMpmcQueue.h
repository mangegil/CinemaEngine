#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace Cinema::Core
{
    // Dmitry Vyukov-style bounded MPMC queue. Fixed storage, no heap allocation,
    // suitable for short producer callbacks that only copy POD values.
    template <class T, std::size_t Capacity>
    class FixedMpmcQueue final
    {
        static_assert(Capacity >= 2);
        static_assert(std::is_trivially_copyable_v<T>);

        struct Cell final
        {
            std::atomic<std::size_t> sequence{};
            T value{};
        };

    public:
        FixedMpmcQueue() noexcept
        {
            for (std::size_t i = 0; i < Capacity; ++i) {
                cells_[i].sequence.store(i, std::memory_order_relaxed);
            }
        }

        FixedMpmcQueue(const FixedMpmcQueue&) = delete;
        FixedMpmcQueue& operator=(const FixedMpmcQueue&) = delete;

        [[nodiscard]] bool TryPush(const T& value) noexcept
        {
            Cell* cell = nullptr;
            auto pos = enqueuePos_.load(std::memory_order_relaxed);

            for (;;) {
                cell = &cells_[pos % Capacity];
                const auto seq = cell->sequence.load(std::memory_order_acquire);
                const auto diff = static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos);
                if (diff == 0) {
                    if (enqueuePos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                        break;
                    }
                } else if (diff < 0) {
                    return false;
                } else {
                    pos = enqueuePos_.load(std::memory_order_relaxed);
                }
            }

            cell->value = value;
            cell->sequence.store(pos + 1, std::memory_order_release);
            return true;
        }

        [[nodiscard]] bool TryPop(T& out) noexcept
        {
            Cell* cell = nullptr;
            auto pos = dequeuePos_.load(std::memory_order_relaxed);

            for (;;) {
                cell = &cells_[pos % Capacity];
                const auto seq = cell->sequence.load(std::memory_order_acquire);
                const auto diff = static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos + 1);
                if (diff == 0) {
                    if (dequeuePos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                        break;
                    }
                } else if (diff < 0) {
                    return false;
                } else {
                    pos = dequeuePos_.load(std::memory_order_relaxed);
                }
            }

            out = cell->value;
            cell->sequence.store(pos + Capacity, std::memory_order_release);
            return true;
        }

    private:
        std::array<Cell, Capacity> cells_{};
        alignas(64) std::atomic<std::size_t> enqueuePos_{ 0 };
        alignas(64) std::atomic<std::size_t> dequeuePos_{ 0 };
    };
}
