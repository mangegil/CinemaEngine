#pragma once

#include "Core/CommandInbox.h"
#include "Core/EventLedger.h"
#include "Core/ProviderInbox.h"
#include "Diagnostics/InvariantSnapshot.h"
#include "Events/EventAdapterRegistry.h"
#include "Events/EventSignalInbox.h"
#include "Host/HostCoordinator.h"
#include "Host/HostObservationLedger.h"
#include "Runtime/RuntimeCoordinator.h"
#include "Runtime/TerminalCoordinator.h"
#include "Runtime/DomainInterfaces.h"
#include "Scene/ContextStack.h"
#include "Scene/SceneContextRegistry.h"

#include <cstdint>

namespace Cinema::Runtime
{
    struct PumpSnapshot final
    {
        std::uint64_t tickCount{};
        std::uint32_t mainThreadId{};
        std::uint64_t wrongThreadCount{};
        std::uint64_t providerSignalsDrained{};
        std::uint64_t commandsDrained{};
        std::uint64_t eventsDrained{};
        std::uint64_t droppedEvents{};
        std::uint64_t droppedUpdates{};
        std::uint64_t ledgerSequence{};
        bool criticalOverflow{};
        bool failClosedRequested{};
        RuntimeSnapshot runtime{};
        Cinema::Host::HostSnapshot host{};
        std::size_t retainedHostObservations{};
        std::uint64_t rejectedHostHints{};
        TerminalSnapshot terminal{};
        TerminalExecution lastTerminal{};
        Cinema::Diagnostics::InvariantSnapshot invariant{};
        Cinema::Scene::ContextRegistrySnapshot contexts{};
        Cinema::Scene::ContextStackSnapshot contextStack{};
        std::array<Cinema::Events::AdapterStatus, Cinema::Events::EventAdapterRegistry::kCount> adapters{};
        bool hasLastEvent{};
        Cinema::Events::EventSignal lastEvent{};
    };

    class MainThreadEventPump final
    {
    public:
        static MainThreadEventPump& GetSingleton() noexcept;

        [[nodiscard]] bool Tick(float dt, std::uint32_t currentThreadId) noexcept;
        [[nodiscard]] bool ApplyWorldBoundary(TerminalReason reason, std::uint32_t currentThreadId) noexcept;
        void RequestTerminal(TerminalReason reason) noexcept { terminalCoordinator_.Request(reason); }
        [[nodiscard]] PumpSnapshot Snapshot() const noexcept;

        [[nodiscard]] Cinema::Core::ProviderInbox& ProviderInbox() noexcept { return providerInbox_; }
        [[nodiscard]] Cinema::Core::CommandInbox& CommandInbox() noexcept { return commandInbox_; }
        [[nodiscard]] Cinema::Core::EventLedger& Ledger() noexcept { return ledger_; }
        [[nodiscard]] Cinema::Events::EventSignalInbox& EventInbox() noexcept { return eventInbox_; }
        [[nodiscard]] Cinema::Events::EventAdapterRegistry& AdapterRegistry() noexcept { return adapterRegistry_; }
        [[nodiscard]] Cinema::Scene::SceneContextRegistry& ContextRegistry() noexcept { return contextRegistry_; }
        [[nodiscard]] Cinema::Scene::ContextStack& ContextStack() noexcept { return contextStack_; }
        [[nodiscard]] RuntimeCoordinator& Lifecycle() noexcept { return runtimeCoordinator_; }
        [[nodiscard]] Cinema::Host::HostCoordinator& Host() noexcept { return hostCoordinator_; }
        [[nodiscard]] Cinema::Host::HostObservationLedger& HostLedger() noexcept { return hostObservationLedger_; }
        [[nodiscard]] TerminalCoordinator& Terminal() noexcept { return terminalCoordinator_; }
        void BindDomain(ICommandConsumer* commands, ITerminalDomain* terminalDomain) noexcept { commandConsumer_ = commands; terminalDomain_ = terminalDomain; }

    private:
        [[nodiscard]] bool ValidateOrAdoptMainThread(std::uint32_t currentThreadId) noexcept;
        [[nodiscard]] TerminalContext MakeTerminalContext() noexcept;
        [[nodiscard]] bool ApplyPendingTerminalIfAny() noexcept;

        Cinema::Core::ProviderInbox providerInbox_{};
        Cinema::Core::CommandInbox commandInbox_{};
        Cinema::Core::EventLedger ledger_{};
        Cinema::Events::EventSignalInbox eventInbox_{};
        Cinema::Events::EventAdapterRegistry adapterRegistry_{};
        Cinema::Scene::SceneContextRegistry contextRegistry_{};
        Cinema::Scene::ContextStack contextStack_{};
        RuntimeCoordinator runtimeCoordinator_{};
        Cinema::Host::HostCoordinator hostCoordinator_{};
        Cinema::Host::HostObservationLedger hostObservationLedger_{};
        TerminalCoordinator terminalCoordinator_{};
        TerminalExecution lastTerminal_{};
        std::uint64_t tickCount_{};
        std::uint32_t mainThreadId_{};
        std::uint64_t wrongThreadCount_{};
        std::uint64_t providerSignalsDrained_{};
        std::uint64_t commandsDrained_{};
        std::uint64_t eventsDrained_{};
        bool hasLastEvent_{};
        Cinema::Events::EventSignal lastEvent_{};
        float lastDt_{};
        ICommandConsumer* commandConsumer_{};
        ITerminalDomain* terminalDomain_{};
    };
}
