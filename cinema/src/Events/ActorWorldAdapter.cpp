#include "Events/ActorWorldAdapter.h"
#include "Events/AdapterCommon.h"

#include <spdlog/spdlog.h>

namespace Cinema::Events
{
    ActorWorldAdapter& ActorWorldAdapter::GetSingleton() noexcept { static ActorWorldAdapter value; return value; }

    bool ActorWorldAdapter::Install() noexcept
    {
        if (installed_) return true;
        auto* source = RE::ScriptEventSourceHolder::GetSingleton();
        if (!source) return false;
        source->AddEventSink<RE::TESCombatEvent>(this);
        source->AddEventSink<RE::TESHitEvent>(this);
        source->AddEventSink<RE::TESDeathEvent>(this);
        source->AddEventSink<RE::TESEnterBleedoutEvent>(this);
        installed_ = true;
        Runtime::MainThreadEventPump::GetSingleton().AdapterRegistry().SetStatus(
            AdapterId::ActorWorld, AdapterProofState::Proven,
            kProofSourceKnown | kProofLayoutKnown | kProofRegistered | kProofSemanticLimited);
        spdlog::info("REL-EVENT-01 PASS adapter=ActorWorld sources=Combat,Hit,Death,Bleedout layouts=0x18,0x20,0x18,0x8 semantics=observation-only");
        return true;
    }

    RE::BSEventNotifyControl ActorWorldAdapter::ProcessEvent(const RE::TESCombatEvent* e, RE::BSTEventSource<RE::TESCombatEvent>*)
    {
        if (!e) return RE::BSEventNotifyControl::kContinue;
        EventVerb verb = EventVerb::Update;
        if (e->newState.get() == RE::ACTOR_COMBAT_STATE::kCombat) verb = EventVerb::Begin;
        else if (e->newState.get() == RE::ACTOR_COMBAT_STATE::kNone) verb = EventVerb::End;
        auto signal = AdapterCommon::Make(EventDomain::Actor, verb,
            AdapterCommon::FormHandle(e->actor.get()), static_cast<std::uint64_t>(e->newState.underlying()),
            kLayoutProven | kCombatEvidence);
        AdapterCommon::AddActor(signal, e->actor.get());
        AdapterCommon::AddActor(signal, e->targetActor.get());
        (void)AdapterCommon::Publish(AdapterId::ActorWorld, signal);
        return RE::BSEventNotifyControl::kContinue;
    }

    RE::BSEventNotifyControl ActorWorldAdapter::ProcessEvent(const RE::TESHitEvent* e, RE::BSTEventSource<RE::TESHitEvent>*)
    {
        if (!e) return RE::BSEventNotifyControl::kContinue;
        auto signal = AdapterCommon::Make(EventDomain::Actor, EventVerb::Beat,
            AdapterCommon::FormHandle(e->target.get()), e->source, kLayoutProven);
        AdapterCommon::AddActor(signal, e->target.get());
        AdapterCommon::AddActor(signal, e->cause.get());
        (void)AdapterCommon::Publish(AdapterId::ActorWorld, signal);
        return RE::BSEventNotifyControl::kContinue;
    }

    RE::BSEventNotifyControl ActorWorldAdapter::ProcessEvent(const RE::TESDeathEvent* e, RE::BSTEventSource<RE::TESDeathEvent>*)
    {
        if (!e) return RE::BSEventNotifyControl::kContinue;
        auto signal = AdapterCommon::Make(EventDomain::Actor, e->dead ? EventVerb::Fault : EventVerb::Update,
            AdapterCommon::FormHandle(e->actorDying.get()), 0, kLayoutProven | kDeathEvidence);
        AdapterCommon::AddActor(signal, e->actorDying.get());
        AdapterCommon::AddActor(signal, e->actorKiller.get());
        (void)AdapterCommon::Publish(AdapterId::ActorWorld, signal);
        return RE::BSEventNotifyControl::kContinue;
    }

    RE::BSEventNotifyControl ActorWorldAdapter::ProcessEvent(const RE::TESEnterBleedoutEvent* e, RE::BSTEventSource<RE::TESEnterBleedoutEvent>*)
    {
        if (!e) return RE::BSEventNotifyControl::kContinue;
        auto signal = AdapterCommon::Make(EventDomain::Actor, EventVerb::Beat,
            AdapterCommon::FormHandle(e->actor.get()), StableHash("bleedout"), kLayoutProven | kBleedoutEvidence);
        AdapterCommon::AddActor(signal, e->actor.get());
        (void)AdapterCommon::Publish(AdapterId::ActorWorld, signal);
        return RE::BSEventNotifyControl::kContinue;
    }
}
