#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace OCinema
{
    template <class T, std::size_t Capacity>
    class BoundedPodQueue final
    {
        static_assert(Capacity >= 2);
        static_assert(std::is_trivially_copyable_v<T>);

    public:
        BoundedPodQueue() noexcept
        {
            for (std::size_t i = 0; i < Capacity; ++i) {
                cells_[i].sequence.store(i, std::memory_order_relaxed);
            }
        }

        [[nodiscard]] bool TryPush(const T& value) noexcept
        {
            std::size_t position = enqueue_.load(std::memory_order_relaxed);
            for (;;) {
                auto& cell = cells_[position % Capacity];
                const auto sequence = cell.sequence.load(std::memory_order_acquire);
                const auto difference = static_cast<std::intptr_t>(sequence) - static_cast<std::intptr_t>(position);
                if (difference == 0) {
                    if (enqueue_.compare_exchange_weak(position, position + 1, std::memory_order_relaxed)) {
                        cell.value = value;
                        cell.sequence.store(position + 1, std::memory_order_release);
                        return true;
                    }
                } else if (difference < 0) {
                    return false;
                } else {
                    position = enqueue_.load(std::memory_order_relaxed);
                }
            }
        }

        [[nodiscard]] bool TryPop(T& out) noexcept
        {
            std::size_t position = dequeue_.load(std::memory_order_relaxed);
            for (;;) {
                auto& cell = cells_[position % Capacity];
                const auto sequence = cell.sequence.load(std::memory_order_acquire);
                const auto difference = static_cast<std::intptr_t>(sequence) - static_cast<std::intptr_t>(position + 1);
                if (difference == 0) {
                    if (dequeue_.compare_exchange_weak(position, position + 1, std::memory_order_relaxed)) {
                        out = cell.value;
                        cell.sequence.store(position + Capacity, std::memory_order_release);
                        return true;
                    }
                } else if (difference < 0) {
                    return false;
                } else {
                    position = dequeue_.load(std::memory_order_relaxed);
                }
            }
        }

        [[nodiscard]] bool Empty() const noexcept
        {
            return dequeue_.load(std::memory_order_acquire) == enqueue_.load(std::memory_order_acquire);
        }

    private:
        struct Cell final
        {
            std::atomic<std::size_t> sequence{};
            T value{};
        };

        std::array<Cell, Capacity> cells_{};
        alignas(64) std::atomic<std::size_t> enqueue_{};
        alignas(64) std::atomic<std::size_t> dequeue_{};
    };
}
