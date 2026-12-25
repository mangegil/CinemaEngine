#include "Core/ProviderInbox.h"

#include <algorithm>
#include <tuple>

namespace Cinema::Core
{
    namespace
    {
        [[nodiscard]] constexpr bool SameUpdateKey(const ProviderSignal& a, const ProviderSignal& b) noexcept
        {
            return a.providerId == b.providerId && a.externalSceneId == b.externalSceneId;
        }

        [[nodiscard]] constexpr bool IsNewer(const ProviderSignal& candidate, const ProviderSignal& current) noexcept
        {
            if (candidate.sourceSequence != current.sourceSequence) {
                return candidate.sourceSequence > current.sourceSequence;
            }
            return candidate.monotonicStamp >= current.monotonicStamp;
        }
    }

    bool ProviderInbox::Publish(const ProviderSignal& signal) noexcept
    {
        if (signal.kind == ProviderSignalKind::Update) {
            // Count first so a concurrent consumer can never pop a published
            // queue cell before its pending counter becomes visible.
            pendingUpdates_.fetch_add(1, std::memory_order_acq_rel);
            if (updates_.TryPush(signal)) {
                return true;
            }
            pendingUpdates_.fetch_sub(1, std::memory_order_acq_rel);
            droppedUpdates_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        pendingCritical_.fetch_add(1, std::memory_order_acq_rel);
        if (critical_.TryPush(signal)) {
            return true;
        }
        pendingCritical_.fetch_sub(1, std::memory_order_acq_rel);

        // Sticky by contract. F1C turns this into fail-closed terminal cleanup.
        criticalOverflow_.store(true, std::memory_order_release);
        return false;
    }

    ProviderDrainBatch ProviderInbox::Drain() noexcept
    {
        ProviderDrainBatch batch{};
        ProviderSignal signal{};

        while (batch.count < batch.signals.size() && critical_.TryPop(signal)) {
            pendingCritical_.fetch_sub(1, std::memory_order_release);
            batch.signals[batch.count++] = signal;
            ++batch.criticalCount;
        }

        std::array<ProviderSignal, kUpdateCapacity> coalesced{};
        std::size_t coalescedCount = 0;
        while (updates_.TryPop(signal)) {
            pendingUpdates_.fetch_sub(1, std::memory_order_release);
            std::size_t existing = coalescedCount;
            for (std::size_t i = 0; i < coalescedCount; ++i) {
                if (SameUpdateKey(coalesced[i], signal)) {
                    existing = i;
                    break;
                }
            }

            if (existing == coalescedCount) {
                coalesced[coalescedCount++] = signal;
            } else if (IsNewer(signal, coalesced[existing])) {
                coalesced[existing] = signal;
            }
        }

        for (std::size_t i = 0; i < coalescedCount && batch.count < batch.signals.size(); ++i) {
            batch.signals[batch.count++] = coalesced[i];
            ++batch.updateCount;
        }

        // Cross-lane ordering uses the producer-provided monotonic stamp first,
        // then provider source sequence. No lifecycle decision is made here.
        std::sort(batch.signals.begin(), batch.signals.begin() + static_cast<std::ptrdiff_t>(batch.count),
            [](const ProviderSignal& a, const ProviderSignal& b) {
                return std::tie(a.monotonicStamp, a.sourceSequence, a.providerId, a.externalSceneId) <
                       std::tie(b.monotonicStamp, b.sourceSequence, b.providerId, b.externalSceneId);
            });

        batch.criticalOverflow = criticalOverflow_.load(std::memory_order_acquire);
        batch.droppedUpdates = droppedUpdates_.load(std::memory_order_relaxed);
        return batch;
    }

    ProviderTerminalDiscard ProviderInbox::DiscardForTerminal() noexcept
    {
        ProviderTerminalDiscard result{};
        result.hadCriticalOverflow = criticalOverflow_.exchange(false, std::memory_order_acq_rel);

        ProviderSignal signal{};
        while (critical_.TryPop(signal)) {
            pendingCritical_.fetch_sub(1, std::memory_order_release);
            ++result.critical;
        }
        while (updates_.TryPop(signal)) {
            pendingUpdates_.fetch_sub(1, std::memory_order_release);
            ++result.updates;
        }
        return result;
    }

}
