#include "Core/EventLedger.h"
#include "Events/EventAdapterRegistry.h"
#include "Events/EventSignal.h"
#include "Events/EventSignalInbox.h"
#include "Scene/ContextStack.h"
#include "Scene/SceneContextRegistry.h"
#include "Runtime/MainThreadEventPump.h"

#include <cstdint>
#include <type_traits>

namespace
{
    using namespace Cinema;

    bool TestEventSignalPODAndInbox()
    {
        static_assert(std::is_trivially_copyable_v<Events::EventSignal>);
        static_assert(std::is_standard_layout_v<Events::EventSignal>);

        Events::EventSignalInbox inbox;
        for (std::size_t i = 0; i < Events::EventSignalInbox::kCapacity; ++i) {
            Events::EventSignal signal{};
            signal.domain = Events::EventDomain::Dialogue;
            signal.verb = Events::EventVerb::Beat;
            signal.subjectKey = i + 1;
            signal.sourceSequence = i + 1;
            signal.monotonicStamp = i + 1;
            if (!inbox.Publish(signal)) return false;
        }
        Events::EventSignal overflow{};
        overflow.domain = Events::EventDomain::Actor;
        if (inbox.Publish(overflow)) return false;
        if (!inbox.HasOverflow() || inbox.DroppedCount() != 1) return false;
        const auto batch = inbox.Drain();
        if (batch.count != Events::EventSignalInbox::kCapacity || !batch.overflow || inbox.PendingCount() != 0) return false;
        const auto discard = inbox.DiscardForTerminal();
        return discard.events == 0 && discard.hadOverflow && !inbox.HasOverflow();
    }

    bool TestNormalizedLedger()
    {
        Core::EventLedger ledger;
        Events::EventSignal signal{};
        signal.domain = Events::EventDomain::Dialogue;
        signal.verb = Events::EventVerb::Begin;
        signal.subjectKey = Events::StableHash("Dialogue Menu");
        signal.sourceSequence = 42;
        signal.monotonicStamp = 42;
        const auto& entry = ledger.Record(signal);
        if (entry.source != Core::LedgerSource::NormalizedEvent || entry.event.subjectKey != signal.subjectKey) return false;
        const auto* found = ledger.FindLatestEvent(Events::EventDomain::Dialogue, signal.subjectKey);
        return found && found->ledgerSequence == entry.ledgerSequence && found->event.verb == Events::EventVerb::Begin;
    }

    bool TestAdapterProofStates()
    {
        Events::EventAdapterRegistry registry;
        registry.SetStatus(Events::AdapterId::Quest, Events::AdapterProofState::Proven,
            Events::kProofSourceKnown | Events::kProofLayoutKnown | Events::kProofRegistered | Events::kProofSemanticLimited);
        registry.SetStatus(Events::AdapterId::Dialogue, Events::AdapterProofState::Partial,
            Events::kProofSourceKnown | Events::kProofLayoutKnown | Events::kProofRegistered);
        registry.SetStatus(Events::AdapterId::Scene, Events::AdapterProofState::Disabled, Events::kProofSourceKnown);
        registry.NotePublished(Events::AdapterId::Dialogue);
        registry.NoteDropped(Events::AdapterId::Dialogue);

        const auto quest = registry.Status(Events::AdapterId::Quest);
        const auto dialogue = registry.Status(Events::AdapterId::Dialogue);
        const auto scene = registry.Status(Events::AdapterId::Scene);
        return quest.state == Events::AdapterProofState::Proven &&
               dialogue.state == Events::AdapterProofState::Partial && dialogue.published == 1 && dialogue.dropped == 1 &&
               (dialogue.proofBits & Events::kProofRuntimeObserved) != 0 &&
               scene.state == Events::AdapterProofState::Disabled;
    }

    bool TestRawSignalsNeverOpenContext()
    {
        Scene::SceneContextRegistry registry;
        Scene::ContextStack stack;

        Events::EventSignal combat{};
        combat.domain = Events::EventDomain::Actor;
        combat.verb = Events::EventVerb::Begin;
        combat.flags = Events::kCombatEvidence;
        registry.Observe(combat);

        Events::EventSignal quest{};
        quest.domain = Events::EventDomain::Quest;
        quest.verb = Events::EventVerb::Begin;
        quest.flags = Events::kQuestEvidence;
        registry.Observe(quest);

        if (registry.Snapshot().observedSignals != 2 || registry.Snapshot().registered != 0 || stack.Snapshot().depth != 0) return false;

        Scene::SceneDescriptor parent{};
        parent.kind = Scene::SceneKind::ScriptedEvent;
        parent.triggerOrigin = Scene::TriggerOrigin::Script;
        Events::ContextToken parentToken{};
        if (registry.OpenExplicit(parent, stack, parentToken) != Scene::ContextRegistryResult::Applied || parentToken == 0) return false;
        const auto parentTop = stack.Top();
        if (!parentTop || parentTop->sessionToken != parentToken) return false;

        Scene::SceneDescriptor child{};
        child.kind = Scene::SceneKind::Dialogue;
        child.triggerOrigin = Scene::TriggerOrigin::Quest;  // SceneKind remains Dialogue: trigger origin is independent.
        child.parentToken = parentToken;
        Events::ContextToken childToken{};
        if (registry.OpenExplicit(child, stack, childToken) != Scene::ContextRegistryResult::Applied || childToken == 0) return false;
        if (stack.Snapshot().depth != 2 || stack.Snapshot().suspendedCount != 1 || stack.Snapshot().activeToken != childToken) return false;

        const auto childTop = stack.Top();
        if (!childTop) return false;
        if (registry.CloseExplicit(childToken, childTop->generation, stack) != Scene::ContextRegistryResult::Applied) return false;
        if (stack.Snapshot().depth != 1 || stack.Snapshot().suspendedCount != 0 || stack.Snapshot().activeToken != parentToken) return false;

        return true;
    }
    bool TestEventOverflowFailsClosedThroughPump()
    {
        auto& pump = Runtime::MainThreadEventPump::GetSingleton();
        for (std::size_t i = 0; i < Events::EventSignalInbox::kCapacity; ++i) {
            Events::EventSignal signal{};
            signal.domain = Events::EventDomain::Actor;
            signal.verb = Events::EventVerb::Beat;
            signal.subjectKey = i + 1;
            signal.sourceSequence = i + 1;
            signal.monotonicStamp = i + 1;
            if (!pump.EventInbox().Publish(signal)) return false;
        }
        Events::EventSignal overflow{};
        overflow.domain = Events::EventDomain::Actor;
        overflow.verb = Events::EventVerb::Fault;
        if (pump.EventInbox().Publish(overflow)) return false;
        if (!pump.Tick(0.016f, 777u)) return false;
        const auto snapshot = pump.Snapshot();
        return snapshot.lastTerminal.executed &&
               snapshot.lastTerminal.reason == Runtime::TerminalReason::CriticalOverflow &&
               snapshot.lastTerminal.zeroResourceGate &&
               !snapshot.criticalOverflow && snapshot.droppedEvents == 1 &&
               snapshot.eventsDrained == Events::EventSignalInbox::kCapacity &&
               snapshot.contexts.observedSignals == 0 && snapshot.invariant.ZeroResourceGate();
    }

}

int main()
{
    if (!TestEventSignalPODAndInbox()) return 1;
    if (!TestNormalizedLedger()) return 2;
    if (!TestAdapterProofStates()) return 3;
    if (!TestRawSignalsNeverOpenContext()) return 4;
    if (!TestEventOverflowFailsClosedThroughPump()) return 5;
    return 0;
}
