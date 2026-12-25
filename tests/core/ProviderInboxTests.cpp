#include "Core/CommandInbox.h"
#include "Core/ProviderInbox.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <thread>

bool RunEventLedgerTests();

namespace
{
    bool TestCriticalCapacityAndStickyOverflow()
    {
        Cinema::Core::ProviderInbox inbox;
        for (std::uint64_t i = 0; i < Cinema::Core::ProviderInbox::kCriticalCapacity; ++i) {
            Cinema::Core::ProviderSignal s{ Cinema::Core::ProviderSignalKind::Begin, 1u, static_cast<std::uint32_t>(i), i + 1, i + 1, 10u };
            if (!inbox.Publish(s)) return false;
        }
        Cinema::Core::ProviderSignal overflow{ Cinema::Core::ProviderSignalKind::End, 1u, 999u, 1000u, 1000u, 10u };
        if (inbox.Publish(overflow)) return false;
        if (!inbox.HasCriticalOverflow()) return false;
        if (inbox.PendingCriticalCount() != Cinema::Core::ProviderInbox::kCriticalCapacity) return false;
        const auto batch = inbox.Drain();
        return batch.criticalCount == 64 && batch.criticalOverflow && inbox.PendingCriticalCount() == 0;
    }

    bool TestUpdateCoalescingNewestWins()
    {
        Cinema::Core::ProviderInbox inbox;
        using K = Cinema::Core::ProviderSignalKind;
        if (!inbox.Publish({ K::Update, 7u, 0u, 10u, 10u, 1u })) return false;
        if (!inbox.Publish({ K::Update, 7u, 0u, 12u, 12u, 1u })) return false;
        if (!inbox.Publish({ K::Update, 7u, 0u, 11u, 11u, 1u })) return false;
        if (!inbox.Publish({ K::Update, 7u, 1u, 20u, 20u, 1u })) return false;
        const auto batch = inbox.Drain();
        if (batch.updateCount != 2 || batch.count != 2) return false;
        bool saw0 = false, saw1 = false;
        for (std::size_t i = 0; i < batch.count; ++i) {
            if (batch.signals[i].externalSceneId == 0u) {
                saw0 = batch.signals[i].sourceSequence == 12u;
            } else if (batch.signals[i].externalSceneId == 1u) {
                saw1 = batch.signals[i].sourceSequence == 20u;
            }
        }
        return saw0 && saw1;
    }

    bool TestMultiProducerCriticalOrderingCompleteness()
    {
        Cinema::Core::ProviderInbox inbox;
        std::atomic<bool> failed{ false };
        std::array<std::jthread, 4> workers;
        for (std::uint32_t t = 0; t < workers.size(); ++t) {
            workers[t] = std::jthread([&, t] {
                for (std::uint32_t i = 0; i < 16; ++i) {
                    const auto seq = static_cast<std::uint64_t>(t * 16 + i + 1);
                    Cinema::Core::ProviderSignal s{ Cinema::Core::ProviderSignalKind::Begin, t + 1, i, seq, seq, t + 100 };
                    if (!inbox.Publish(s)) failed.store(true, std::memory_order_relaxed);
                }
            });
        }
        for (auto& worker : workers) worker.join();
        if (failed.load(std::memory_order_relaxed)) return false;
        const auto batch = inbox.Drain();
        if (batch.count != 64 || batch.criticalCount != 64) return false;
        std::array<bool, 65> seen{};
        for (std::size_t i = 0; i < batch.count; ++i) {
            const auto seq = batch.signals[i].sourceSequence;
            if (seq == 0 || seq > 64 || seen[seq]) return false;
            seen[seq] = true;
        }
        return true;
    }

    bool TestCommandBoundedAcceptance()
    {
        Cinema::Core::CommandInbox inbox;
        for (std::size_t i = 0; i < Cinema::Core::CommandInbox::kCapacity; ++i) {
            Cinema::Core::CommandTicket ticket{};
            Cinema::Core::Command c{ Cinema::Core::CommandKind::DiagnosticPing, {}, i, 0 };
            if (inbox.Submit(c, ticket) != Cinema::Core::CommandSubmitResult::Accepted || ticket == 0) return false;
        }
        if (inbox.PendingCount() != Cinema::Core::CommandInbox::kCapacity) return false;
        Cinema::Core::CommandTicket rejectedTicket{ 123 };
        if (inbox.Submit({}, rejectedTicket) != Cinema::Core::CommandSubmitResult::QueueFull) return false;
        if (rejectedTicket != 0) return false;
        const auto batch = inbox.Drain();
        return batch.count == Cinema::Core::CommandInbox::kCapacity && inbox.PendingCount() == 0;
    }
}

int main()
{
    if (!TestCriticalCapacityAndStickyOverflow()) return 1;
    if (!TestUpdateCoalescingNewestWins()) return 2;
    if (!TestMultiProducerCriticalOrderingCompleteness()) return 3;
    if (!TestCommandBoundedAcceptance()) return 4;
    if (!RunEventLedgerTests()) return 5;
    return 0;
}
