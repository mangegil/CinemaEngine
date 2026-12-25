#include "Diagnostics/InvariantSnapshot.h"

namespace Cinema::Diagnostics
{
    bool InvariantSnapshot::ZeroResourceGate() const noexcept
    {
        return sessionState == Cinema::Runtime::SessionState::Idle &&
               sessionKind == Cinema::Runtime::SessionKind::None &&
               hostState == Cinema::Host::HostState::Inactive &&
               hostKind == Cinema::Host::HostKind::Gameplay &&
               identity.IsZero() && hostIdentity.IsZero() &&
               hostToken == 0 && cameraWriterToken == 0 &&
               playerMask == 0 && combatMask == 0 && pointerRequestToken == 0 &&
               hudLeaseCount == 0 && worldTimeLeaseCount == 0 && appearanceLeaseCount == 0 &&
               lightingLeaseCount == 0 && propLeaseCount == 0 && editorOverlayToken == 0 &&
               compatPatchToken == 0 && activeContextToken == 0 && suspendedContextCount == 0 &&
               interruptTicket == 0 && pendingCriticalEvents == 0 && pendingCommands == 0 &&
               retainedHostObservations == 0 && pendingTerminalMask == 0;
    }

    InvariantSnapshot CaptureInvariantSnapshot(
        const Cinema::Runtime::RuntimeSnapshot& runtime,
        const Cinema::Host::HostSnapshot& host,
        std::uint64_t pendingCriticalEvents,
        std::uint64_t pendingCommands,
        std::uint64_t retainedHostObservations,
        std::uint32_t pendingTerminalMask,
        std::uint64_t activeContextToken,
        std::uint64_t suspendedContextCount,
        DomainResourceSnapshot domain) noexcept
    {
        InvariantSnapshot snapshot{};
        snapshot.sessionState = runtime.state;
        snapshot.sessionKind = runtime.kind;
        snapshot.hostState = host.state;
        snapshot.hostKind = host.kind;
        snapshot.identity = runtime.identity;
        snapshot.hostIdentity = host.identity;
        snapshot.hostToken = host.state == Cinema::Host::HostState::Inactive ? 0 : host.identity.hostId;
        snapshot.cameraWriterToken = domain.cameraWriterToken != 0 ? domain.cameraWriterToken :
            (runtime.writerActive ? runtime.identity.writerEpoch : 0);
        snapshot.playerMask = domain.playerMask;
        snapshot.combatMask = domain.combatMask;
        snapshot.pointerRequestToken = domain.pointerRequestToken;
        snapshot.hudLeaseCount = domain.hudLeaseCount;
        snapshot.worldTimeLeaseCount = domain.worldTimeLeaseCount;
        snapshot.appearanceLeaseCount = domain.appearanceLeaseCount;
        snapshot.lightingLeaseCount = domain.lightingLeaseCount;
        snapshot.propLeaseCount = domain.propLeaseCount;
        snapshot.editorOverlayToken = domain.editorOverlayToken;
        snapshot.compatPatchToken = domain.compatPatchToken;
        snapshot.interruptTicket = domain.interruptTicket;
        snapshot.activeContextToken = activeContextToken;
        snapshot.suspendedContextCount = suspendedContextCount;
        snapshot.pendingCriticalEvents = pendingCriticalEvents;
        snapshot.pendingCommands = pendingCommands;
        snapshot.retainedHostObservations = retainedHostObservations;
        snapshot.pendingTerminalMask = pendingTerminalMask;
        return snapshot;
    }
}
