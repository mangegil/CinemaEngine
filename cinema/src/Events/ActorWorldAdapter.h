#pragma once

#include "RE/Skyrim.h"

namespace Cinema::Events
{
    class ActorWorldAdapter final :
        public RE::BSTEventSink<RE::TESCombatEvent>,
        public RE::BSTEventSink<RE::TESHitEvent>,
        public RE::BSTEventSink<RE::TESDeathEvent>,
        public RE::BSTEventSink<RE::TESEnterBleedoutEvent>
    {
    public:
        static ActorWorldAdapter& GetSingleton() noexcept;
        [[nodiscard]] bool Install() noexcept;
        RE::BSEventNotifyControl ProcessEvent(const RE::TESCombatEvent*, RE::BSTEventSource<RE::TESCombatEvent>*) override;
        RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent*, RE::BSTEventSource<RE::TESHitEvent>*) override;
        RE::BSEventNotifyControl ProcessEvent(const RE::TESDeathEvent*, RE::BSTEventSource<RE::TESDeathEvent>*) override;
        RE::BSEventNotifyControl ProcessEvent(const RE::TESEnterBleedoutEvent*, RE::BSTEventSource<RE::TESEnterBleedoutEvent>*) override;
    private:
        bool installed_{};
    };
}
