#pragma once

#include "RE/Skyrim.h"

namespace Cinema::Events
{
    class DialogueAdapter final : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
    {
    public:
        static DialogueAdapter& GetSingleton() noexcept;
        [[nodiscard]] bool Install() noexcept;
        RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent*, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override;
    private:
        bool installed_{};
    };
}
