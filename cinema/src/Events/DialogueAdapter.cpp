#include "Events/DialogueAdapter.h"
#include "Events/AdapterCommon.h"

#include <spdlog/spdlog.h>
#include <string_view>

namespace Cinema::Events
{
    DialogueAdapter& DialogueAdapter::GetSingleton() noexcept { static DialogueAdapter value; return value; }

    bool DialogueAdapter::Install() noexcept
    {
        if (installed_) return true;
        auto* ui = RE::UI::GetSingleton();
        if (!ui) return false;
        ui->AddEventSink<RE::MenuOpenCloseEvent>(this);
        installed_ = true;
        Runtime::MainThreadEventPump::GetSingleton().AdapterRegistry().SetStatus(
            AdapterId::Dialogue, AdapterProofState::Partial,
            kProofSourceKnown | kProofLayoutKnown | kProofRegistered | kProofSemanticLimited);
        spdlog::info("REL-EVENT-01 PARTIAL adapter=Dialogue source=MenuOpenCloseEvent layout=0x10 DialogueMenu=enabled TopicInfo=blocked-no-layout");
        return true;
    }

    RE::BSEventNotifyControl DialogueAdapter::ProcessEvent(const RE::MenuOpenCloseEvent* e, RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
    {
        if (!e) return RE::BSEventNotifyControl::kContinue;
        const std::string_view menu = e->menuName.c_str() ? std::string_view{ e->menuName.c_str() } : std::string_view{};
        if (menu != RE::DialogueMenu::MENU_NAME) return RE::BSEventNotifyControl::kContinue;
        auto signal = AdapterCommon::Make(EventDomain::Dialogue, e->opening ? EventVerb::Begin : EventVerb::End,
            StableHash("Dialogue Menu"), 0, kLayoutProven | kInteractive | kMenuEvidence);
        (void)AdapterCommon::Publish(AdapterId::Dialogue, signal);
        return RE::BSEventNotifyControl::kContinue;
    }
}
