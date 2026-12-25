#pragma once

#include "Core/CommandInbox.h"
#include "Core/ProviderInbox.h"
#include "Diagnostics/InvariantSnapshot.h"
#include "Events/EventSignalInbox.h"
#include "Scene/ContextStack.h"
#include "Scene/SceneContextRegistry.h"
#include "Host/HostCoordinator.h"
#include "Host/HostObservationLedger.h"
#include "Runtime/RuntimeCoordinator.h"
#include "Runtime/DomainInterfaces.h"

#include <atomic>
#include <cstdint>

namespace Cinema::Runtime
{
    enum class TerminalReason : std::uint8_t
    {
        None = 0,
        NormalCompletion,
        Cancelled,
        Fault,
        Timeout,
        ProviderLost,
        CriticalOverflow,
        LoadGame,
        NewGame,
        Shutdown
    };

    struct TerminalContext final
    {
        RuntimeCoordinator& runtime;
        Cinema::Host::HostCoordinator& host;
        Cinema::Host::HostObservationLedger& hostLedger;
        Cinema::Core::ProviderInbox& providerInbox;
        Cinema::Core::CommandInbox& commandInbox;
        Cinema::Events::EventSignalInbox& eventInbox;
        Cinema::Scene::SceneContextRegistry& contextRegistry;
        Cinema::Scene::ContextStack& contextStack;
        ITerminalDomain* domain{};
    };

    struct TerminalExecution final
    {
        bool executed{};
        bool idempotent{};
        bool zeroResourceGate{};
        TerminalReason reason{ TerminalReason::None };
        std::uint64_t discardedProviderCritical{};
        std::uint64_t discardedProviderUpdates{};
        std::uint64_t discardedCommands{};
        std::uint64_t discardedEvents{};
        std::uint64_t discardedContexts{};
        std::uint64_t discardedHostObservations{};
        Cinema::Diagnostics::InvariantSnapshot invariant{};
    };

    struct TerminalSnapshot final
    {
        std::uint32_t pendingMask{};
        std::uint64_t requestCount{};
        std::uint64_t cleanupCount{};
        std::uint64_t idempotentCount{};
        TerminalReason lastReason{ TerminalReason::None };
        bool lastZeroResourceGate{ true };
    };

    class TerminalCoordinator final
    {
    public:
        void Request(TerminalReason reason) noexcept;
        [[nodiscard]] bool HasPending() const noexcept;
        [[nodiscard]] TerminalExecution ExecutePending(TerminalContext context) noexcept;
        [[nodiscard]] TerminalExecution ExecuteNow(TerminalReason reason, TerminalContext context) noexcept;
        [[nodiscard]] TerminalSnapshot Snapshot() const noexcept;

    private:
        [[nodiscard]] static std::uint32_t Bit(TerminalReason reason) noexcept;
        [[nodiscard]] static TerminalReason SelectHighestPriority(std::uint32_t mask) noexcept;
        [[nodiscard]] TerminalExecution ExecuteMask(std::uint32_t mask, TerminalContext context) noexcept;

        std::atomic<std::uint32_t> pendingMask_{ 0 };
        std::atomic<std::uint64_t> requestCount_{ 0 };
        std::uint64_t cleanupCount_{};
        std::uint64_t idempotentCount_{};
        TerminalReason lastReason_{ TerminalReason::None };
        bool lastZeroResourceGate_{ true };
    };
}
