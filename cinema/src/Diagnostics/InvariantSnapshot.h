#pragma once

#include "Host/HostCoordinator.h"
#include "Runtime/RuntimeCoordinator.h"

#include <cstdint>

namespace Cinema::Diagnostics
{
    struct DomainResourceSnapshot final
    {
        std::uint32_t playerMask{};
        std::uint32_t combatMask{};
        std::uint64_t pointerRequestToken{};
        std::uint64_t hudLeaseCount{};
        std::uint64_t worldTimeLeaseCount{};
        std::uint64_t appearanceLeaseCount{};
        std::uint64_t lightingLeaseCount{};
        std::uint64_t propLeaseCount{};
        std::uint64_t editorOverlayToken{};
        std::uint64_t compatPatchToken{};
        std::uint64_t interruptTicket{};
        std::uint64_t cameraWriterToken{};
    };

    struct InvariantSnapshot final
    {
        Cinema::Runtime::SessionState sessionState{ Cinema::Runtime::SessionState::Idle };
        Cinema::Runtime::SessionKind sessionKind{ Cinema::Runtime::SessionKind::None };
        Cinema::Host::HostState hostState{ Cinema::Host::HostState::Inactive };
        Cinema::Host::HostKind hostKind{ Cinema::Host::HostKind::Gameplay };
        Cinema::Core::Identity identity{};
        Cinema::Core::Identity hostIdentity{};

        std::uint64_t hostToken{};
        std::uint64_t cameraWriterToken{};
        std::uint32_t playerMask{};
        std::uint32_t combatMask{};
        std::uint64_t pointerRequestToken{};
        std::uint64_t hudLeaseCount{};
        std::uint64_t worldTimeLeaseCount{};
        std::uint64_t appearanceLeaseCount{};
        std::uint64_t lightingLeaseCount{};
        std::uint64_t propLeaseCount{};
        std::uint64_t editorOverlayToken{};
        std::uint64_t compatPatchToken{};
        std::uint64_t activeContextToken{};
        std::uint64_t suspendedContextCount{};
        std::uint64_t interruptTicket{};
        std::uint64_t pendingCriticalEvents{};
        std::uint64_t pendingCommands{};
        std::uint64_t retainedHostObservations{};
        std::uint32_t pendingTerminalMask{};

        [[nodiscard]] bool ZeroResourceGate() const noexcept;
    };

    [[nodiscard]] InvariantSnapshot CaptureInvariantSnapshot(
        const Cinema::Runtime::RuntimeSnapshot& runtime,
        const Cinema::Host::HostSnapshot& host,
        std::uint64_t pendingCriticalEvents,
        std::uint64_t pendingCommands,
        std::uint64_t retainedHostObservations,
        std::uint32_t pendingTerminalMask,
        std::uint64_t activeContextToken,
        std::uint64_t suspendedContextCount,
        DomainResourceSnapshot domain = {}) noexcept;
}
