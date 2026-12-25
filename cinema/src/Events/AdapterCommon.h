#pragma once

#include "Events/EventAdapterRegistry.h"
#include "Events/EventSignal.h"
#include "Runtime/MainThreadEventPump.h"

#include "RE/Skyrim.h"

#include <atomic>
#include <cstdint>

namespace Cinema::Events::AdapterCommon
{
    inline std::atomic<std::uint64_t> gSequence{ 1 };

    [[nodiscard]] inline ActorHandle FormHandle(const RE::TESForm* form) noexcept
    {
        return form ? static_cast<ActorHandle>(form->GetFormID()) : 0;
    }

    [[nodiscard]] inline EventSignal Make(EventDomain domain, EventVerb verb, StableKey subject,
        StableKey phase, std::uint32_t flags) noexcept
    {
        EventSignal signal{};
        signal.domain = domain;
        signal.verb = verb;
        signal.subjectKey = subject;
        signal.phaseKey = phase;
        signal.flags = flags;
        signal.sourceSequence = gSequence.fetch_add(1, std::memory_order_relaxed);
        signal.monotonicStamp = signal.sourceSequence;
        return signal;
    }

    inline void AddActor(EventSignal& signal, const RE::TESForm* actor) noexcept
    {
        if (!actor || signal.actorCount >= signal.actors.size()) return;
        signal.actors[signal.actorCount++] = FormHandle(actor);
    }

    [[nodiscard]] inline bool Publish(AdapterId adapter, const EventSignal& signal) noexcept
    {
        auto& pump = Cinema::Runtime::MainThreadEventPump::GetSingleton();
        const bool accepted = pump.EventInbox().Publish(signal);
        if (accepted) pump.AdapterRegistry().NotePublished(adapter);
        else pump.AdapterRegistry().NoteDropped(adapter);
        return accepted;
    }
}
