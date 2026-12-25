#pragma once

#include "Core/CommandInbox.h"
#include "Diagnostics/InvariantSnapshot.h"
#include "Host/HostCoordinator.h"

namespace Cinema::Runtime
{
    class RuntimeCoordinator;
    class TerminalCoordinator;
}
namespace Cinema::Host
{
    class HostObservationLedger;
}

namespace Cinema::Runtime
{
    struct CommandContext final
    {
        RuntimeCoordinator& runtime;
        Cinema::Host::HostCoordinator& host;
        Cinema::Host::HostObservationLedger& hostLedger;
        TerminalCoordinator& terminal;
        std::uint64_t tickCount{};
    };

    class ICommandConsumer
    {
    public:
        virtual ~ICommandConsumer() = default;
        virtual void HandleCommand(const Cinema::Core::CommandEnvelope& command, CommandContext context) noexcept = 0;
        virtual void TickDomain(float dt, CommandContext context) noexcept = 0;
        [[nodiscard]] virtual bool HandleHostAck(Cinema::Host::HostAckKind ack, const Cinema::Core::Identity& identity, CommandContext context) noexcept = 0;
    };

    class ITerminalDomain
    {
    public:
        virtual ~ITerminalDomain() = default;
        virtual void RevokeWriterForTerminal() noexcept = 0;
        virtual void ReleaseOwnedResourcesForTerminal() noexcept = 0;
        [[nodiscard]] virtual Cinema::Diagnostics::DomainResourceSnapshot ResourceSnapshot() const noexcept = 0;
    };
}
