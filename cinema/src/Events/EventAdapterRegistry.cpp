#include "Events/EventAdapterRegistry.h"

namespace Cinema::Events
{
    EventAdapterRegistry::EventAdapterRegistry() noexcept
    {
        for (std::size_t i = 0; i < cells_.size(); ++i) cells_[i].id = static_cast<AdapterId>(i);
    }

    void EventAdapterRegistry::SetStatus(AdapterId id, AdapterProofState state, std::uint32_t proofBits) noexcept
    {
        auto& cell = cells_[static_cast<std::size_t>(id)];
        cell.proofBits.store(proofBits, std::memory_order_release);
        cell.state.store(static_cast<std::uint8_t>(state), std::memory_order_release);
    }

    void EventAdapterRegistry::NotePublished(AdapterId id) noexcept
    {
        auto& cell = cells_[static_cast<std::size_t>(id)];
        cell.published.fetch_add(1, std::memory_order_relaxed);
        cell.proofBits.fetch_or(kProofRuntimeObserved, std::memory_order_release);
    }

    void EventAdapterRegistry::NoteDropped(AdapterId id) noexcept
    {
        cells_[static_cast<std::size_t>(id)].dropped.fetch_add(1, std::memory_order_relaxed);
    }

    AdapterStatus EventAdapterRegistry::Status(AdapterId id) const noexcept
    {
        const auto& cell = cells_[static_cast<std::size_t>(id)];
        return AdapterStatus{
            cell.id,
            static_cast<AdapterProofState>(cell.state.load(std::memory_order_acquire)),
            cell.proofBits.load(std::memory_order_acquire),
            cell.published.load(std::memory_order_relaxed),
            cell.dropped.load(std::memory_order_relaxed)
        };
    }

    std::array<AdapterStatus, EventAdapterRegistry::kCount> EventAdapterRegistry::Snapshot() const noexcept
    {
        std::array<AdapterStatus, kCount> out{};
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = Status(static_cast<AdapterId>(i));
        return out;
    }
}
