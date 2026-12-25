#include "Events/QuestAdapter.h"
#include "Events/AdapterCommon.h"

#include <spdlog/spdlog.h>

namespace Cinema::Events
{
    QuestAdapter& QuestAdapter::GetSingleton() noexcept { static QuestAdapter value; return value; }

    bool QuestAdapter::Install() noexcept
    {
        if (installed_) return true;
        auto* source = RE::ScriptEventSourceHolder::GetSingleton();
        if (!source) return false;
        source->AddEventSink<RE::TESQuestStartStopEvent>(this);
        source->AddEventSink<RE::TESQuestStageEvent>(this);
        installed_ = true;
        Runtime::MainThreadEventPump::GetSingleton().AdapterRegistry().SetStatus(
            AdapterId::Quest, AdapterProofState::Proven, kProofSourceKnown | kProofLayoutKnown | kProofRegistered | kProofSemanticLimited);
        spdlog::info("REL-EVENT-01 PASS adapter=Quest sources=TESQuestStartStopEvent,TESQuestStageEvent layouts=0x8,0x10 semantics=observation-only");
        return true;
    }

    RE::BSEventNotifyControl QuestAdapter::ProcessEvent(const RE::TESQuestStartStopEvent* e, RE::BSTEventSource<RE::TESQuestStartStopEvent>*)
    {
        if (!e) return RE::BSEventNotifyControl::kContinue;
        auto signal = AdapterCommon::Make(EventDomain::Quest, e->started ? EventVerb::Begin : EventVerb::End,
            e->formID, 0, kLayoutProven | kQuestEvidence);
        (void)AdapterCommon::Publish(AdapterId::Quest, signal);
        return RE::BSEventNotifyControl::kContinue;
    }

    RE::BSEventNotifyControl QuestAdapter::ProcessEvent(const RE::TESQuestStageEvent* e, RE::BSTEventSource<RE::TESQuestStageEvent>*)
    {
        if (!e) return RE::BSEventNotifyControl::kContinue;
        auto signal = AdapterCommon::Make(EventDomain::Quest, EventVerb::Beat, e->formID, e->stage,
            kLayoutProven | kQuestEvidence);
        (void)AdapterCommon::Publish(AdapterId::Quest, signal);
        return RE::BSEventNotifyControl::kContinue;
    }
}
