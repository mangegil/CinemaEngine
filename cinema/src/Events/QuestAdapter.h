#pragma once

#include "RE/Skyrim.h"

namespace Cinema::Events
{
    class QuestAdapter final :
        public RE::BSTEventSink<RE::TESQuestStartStopEvent>,
        public RE::BSTEventSink<RE::TESQuestStageEvent>
    {
    public:
        static QuestAdapter& GetSingleton() noexcept;
        [[nodiscard]] bool Install() noexcept;
        RE::BSEventNotifyControl ProcessEvent(const RE::TESQuestStartStopEvent*, RE::BSTEventSource<RE::TESQuestStartStopEvent>*) override;
        RE::BSEventNotifyControl ProcessEvent(const RE::TESQuestStageEvent*, RE::BSTEventSource<RE::TESQuestStageEvent>*) override;
    private:
        bool installed_{};
    };
}
