#include "Diagnostics/Trace.h"

#include <spdlog/spdlog.h>

namespace Cinema::Diagnostics
{
    namespace
    {
        const char* ToString(Cinema::Runtime::SessionState state) noexcept
        {
            using S = Cinema::Runtime::SessionState;
            switch (state) {
            case S::Idle: return "IDLE";
            case S::Opening: return "OPENING";
            case S::Running: return "RUNNING";
            case S::InterruptPending: return "INTERRUPT_PENDING";
            case S::Suspended: return "SUSPENDED";
            case S::Yielded: return "YIELDED";
            case S::Resuming: return "RESUMING";
            case S::Closing: return "CLOSING";
            case S::Faulted: return "FAULTED";
            default: return "UNKNOWN";
            }
        }

        const char* ToString(Cinema::Host::HostState state) noexcept
        {
            using S = Cinema::Host::HostState;
            switch (state) {
            case S::Inactive: return "INACTIVE";
            case S::StartRequested: return "START_REQUESTED";
            case S::Active: return "ACTIVE";
            case S::EndRequested: return "END_REQUESTED";
            case S::Ended: return "ENDED";
            case S::Failed: return "FAILED";
            case S::TimedOut: return "TIMED_OUT";
            case S::Cancelled: return "CANCELLED";
            default: return "UNKNOWN";
            }
        }

        const char* ToString(Cinema::Runtime::TerminalReason reason) noexcept
        {
            using R = Cinema::Runtime::TerminalReason;
            switch (reason) {
            case R::None: return "NONE";
            case R::NormalCompletion: return "NORMAL_COMPLETION";
            case R::Cancelled: return "CANCELLED";
            case R::Fault: return "FAULT";
            case R::Timeout: return "TIMEOUT";
            case R::ProviderLost: return "PROVIDER_LOST";
            case R::CriticalOverflow: return "CRITICAL_OVERFLOW";
            case R::LoadGame: return "LOAD_GAME";
            case R::NewGame: return "NEW_GAME";
            case R::Shutdown: return "SHUTDOWN";
            default: return "UNKNOWN";
            }
        }

        const char* ToString(Cinema::Events::EventDomain domain) noexcept
        {
            using D = Cinema::Events::EventDomain;
            switch (domain) {
            case D::Quest: return "Quest";
            case D::Scene: return "Scene";
            case D::Dialogue: return "Dialogue";
            case D::Package: return "Package";
            case D::Story: return "Story";
            case D::Actor: return "Actor";
            case D::Animation: return "Animation";
            case D::World: return "World";
            case D::Provider: return "Provider";
            default: return "Unknown";
            }
        }

        const char* ToString(Cinema::Events::EventVerb verb) noexcept
        {
            using V = Cinema::Events::EventVerb;
            switch (verb) {
            case V::Begin: return "Begin";
            case V::Update: return "Update";
            case V::Beat: return "Beat";
            case V::Pause: return "Pause";
            case V::Resume: return "Resume";
            case V::End: return "End";
            case V::Fault: return "Fault";
            default: return "Unknown";
            }
        }
    }

    void TracePumpInstall(std::uintptr_t callsite, std::uintptr_t vanillaTarget,
        std::uintptr_t previousTarget, bool chained) noexcept
    {
        spdlog::info(
            "REL-PUMP-01 PASS callsite=0x{:X} opcode=E8 vanillaTarget=0x{:X} previousTarget=0x{:X} chain={}",
            callsite, vanillaTarget, previousTarget, chained ? "existing-hook" : "vanilla");
    }

    void TracePumpTick(const Cinema::Runtime::PumpSnapshot& s, float dt) noexcept
    {
        static std::uint64_t lastEventCount = 0;
        if (s.eventsDrained != lastEventCount && s.hasLastEvent) {
            lastEventCount = s.eventsDrained;
            spdlog::debug(
                "F2_EVENT_LEDGER count={} ledgerSeq={} domain={} verb={} subject=0x{:X} phase=0x{:X} actors={} flags=0x{:X} contexts={} activeContext={} rawObservationOnly=1",
                s.eventsDrained, s.ledgerSequence, ToString(s.lastEvent.domain), ToString(s.lastEvent.verb),
                s.lastEvent.subjectKey, s.lastEvent.phaseKey, s.lastEvent.actorCount, s.lastEvent.flags,
                s.contexts.registered, s.contextStack.activeToken);
        }

        if (s.tickCount <= 3 || (s.tickCount % 600) == 0) {
            spdlog::debug(
                "CINEMA phase=COMMIT subsystem=MainThreadEventPump session={} host={} epoch={} writer={} seq={} thread={} state={} hostState={} reason=F2_HEARTBEAT dt={:.6f} resources={{provider={},commands={},events={},droppedEvents={},droppedUpdates={},criticalOverflow={},wrongThread={},hostObs={},terminalPending={},contexts={},activeContext={},zeroGate={}}}",
                s.runtime.identity.sessionId, s.runtime.identity.hostId, s.runtime.identity.sceneEpoch,
                s.runtime.identity.writerEpoch, s.runtime.identity.sequence, s.mainThreadId,
                ToString(s.runtime.state), ToString(s.host.state), dt,
                s.providerSignalsDrained, s.commandsDrained, s.eventsDrained, s.droppedEvents, s.droppedUpdates,
                s.criticalOverflow ? 1 : 0, s.wrongThreadCount, s.retainedHostObservations,
                s.terminal.pendingMask, s.contexts.registered, s.contextStack.activeToken,
                s.invariant.ZeroResourceGate() ? 1 : 0);
        }
    }

    void TracePumpSnapshot(const char* reason, const Cinema::Runtime::PumpSnapshot& s) noexcept
    {
        spdlog::info(
            "F2_INVARIANT_SNAPSHOT reason={} ticks={} mainThread={} wrongThread={} sessionState={} session={} host={} epoch={} writer={} seq={} writerActive={} hostState={} events={} droppedEvents={} ledgerSeq={} contexts={} activeContext={} suspended={} observedSignals={} criticalOverflow={} failClosedRequested={} terminalPending={} terminalRequests={} cleanup={} idempotent={} lastTerminal={} zeroGate={} resources={{hostToken={},writerToken={},playerMask={},combatMask={},pointer={},hud={},time={},appearance={},light={},prop={},editor={},compat={},context={},suspended={},interrupt={},pendingCritical={},pendingCommands={}}}",
            reason ? reason : "unknown", s.tickCount, s.mainThreadId, s.wrongThreadCount,
            ToString(s.runtime.state), s.runtime.identity.sessionId, s.runtime.identity.hostId,
            s.runtime.identity.sceneEpoch, s.runtime.identity.writerEpoch, s.runtime.identity.sequence,
            s.runtime.writerActive ? 1 : 0, ToString(s.host.state), s.eventsDrained, s.droppedEvents,
            s.ledgerSequence, s.contexts.registered, s.contextStack.activeToken, s.contextStack.suspendedCount,
            s.contexts.observedSignals, s.criticalOverflow ? 1 : 0, s.failClosedRequested ? 1 : 0,
            s.terminal.pendingMask, s.terminal.requestCount, s.terminal.cleanupCount,
            s.terminal.idempotentCount, ToString(s.terminal.lastReason),
            s.invariant.ZeroResourceGate() ? 1 : 0,
            s.invariant.hostToken, s.invariant.cameraWriterToken,
            s.invariant.playerMask, s.invariant.combatMask,
            s.invariant.pointerRequestToken, s.invariant.hudLeaseCount,
            s.invariant.worldTimeLeaseCount, s.invariant.appearanceLeaseCount,
            s.invariant.lightingLeaseCount, s.invariant.propLeaseCount,
            s.invariant.editorOverlayToken, s.invariant.compatPatchToken,
            s.invariant.activeContextToken, s.invariant.suspendedContextCount,
            s.invariant.interruptTicket, s.invariant.pendingCriticalEvents, s.invariant.pendingCommands);

        if (s.lastTerminal.executed) {
            spdlog::info(
                "CINEMA phase=COMMIT subsystem=TerminalCoordinator reason={} idempotent={} zeroGate={} discarded={{critical={},updates={},commands={},events={},contexts={},hostObs={}}}",
                ToString(s.lastTerminal.reason), s.lastTerminal.idempotent ? 1 : 0,
                s.lastTerminal.zeroResourceGate ? 1 : 0,
                s.lastTerminal.discardedProviderCritical,
                s.lastTerminal.discardedProviderUpdates,
                s.lastTerminal.discardedCommands,
                s.lastTerminal.discardedEvents,
                s.lastTerminal.discardedContexts,
                s.lastTerminal.discardedHostObservations);
        }
    }

    void TracePumpThreadViolation(std::uint32_t currentThreadId, std::uint32_t expectedThreadId) noexcept
    {
        spdlog::critical("F2_MAIN_THREAD_VIOLATION current={} expected={}", currentThreadId, expectedThreadId);
    }
}
