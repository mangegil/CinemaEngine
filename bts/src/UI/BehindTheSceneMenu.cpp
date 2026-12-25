#include "UI/BehindTheSceneMenu.h"

#include <string>

namespace BTS::UI
{
    BehindTheSceneMenu::BehindTheSceneMenu()
    {
        auto* scaleform = RE::BSScaleformManager::GetSingleton();
        if (!scaleform || !scaleform->LoadMovieEx(this, MENU_NAME, RE::GFxMovieView::ScaleModeType::kShowAll, 0.0F, [](RE::GFxMovieDef*) {})) {
            spdlog::error("M1_BTS_UI failed to load Interface/BehindTheSceneMenu.swf");
            return;
        }
        inputContext = Context::kNone;
        depthPriority = 2;
        menuFlags.set(Flag::kAlwaysOpen, Flag::kRequiresUpdate, Flag::kAllowSaving, Flag::kUsesCursor, Flag::kCustomRendering, Flag::kRendersUnderPauseMenu);
        if (uiMovie) uiMovie->SetMouseCursorCount(1);
    }

    void BehindTheSceneMenu::Register()
    {
        if (auto* ui = RE::UI::GetSingleton()) {
            ui->Register(MENU_NAME, Creator);
            spdlog::info("M1_BTS_UI registered public-handoff shell");
        }
    }

    RE::stl::owner<RE::IMenu*> BehindTheSceneMenu::Creator() { return new BehindTheSceneMenu(); }

    void BehindTheSceneMenu::Show()
    {
        if (auto* queue = RE::UIMessageQueue::GetSingleton()) queue->AddMessage(RE::BSFixedString(MENU_NAME.data()), RE::UI_MESSAGE_TYPE::kShow, nullptr);
    }

    void BehindTheSceneMenu::Hide()
    {
        if (auto* queue = RE::UIMessageQueue::GetSingleton()) queue->AddMessage(RE::BSFixedString(MENU_NAME.data()), RE::UI_MESSAGE_TYPE::kHide, nullptr);
    }

    void BehindTheSceneMenu::SetSourceSession(std::uint64_t session) noexcept { sourceSession_ = session; }

    void BehindTheSceneMenu::PostCreate()
    {
        RE::IMenu::PostCreate();
        if (!uiMovie) return;
        RE::GFxValue root;
        if (!uiMovie->GetVariable(&root, "_root") || !root.IsObject()) return;
        const auto text = [this, &root](const char* name, int depth, float y, const std::string& value, float size) {
            RE::GFxValue args[6]{ RE::GFxValue(name), RE::GFxValue(depth), RE::GFxValue(520.0), RE::GFxValue(y), RE::GFxValue(880.0), RE::GFxValue(44.0) };
            root.Invoke("createTextField", nullptr, args, 6);
            RE::GFxValue f;
            if (root.GetMember(name, &f) && f.IsObject()) {
                f.SetMember("selectable", RE::GFxValue(false)); f.SetMember("textColor", RE::GFxValue(0xE8EEF7)); f.SetText(value.c_str());
                RE::GFxValue fa[4]{ RE::GFxValue("$EverywhereBoldFont"), RE::GFxValue(size), RE::GFxValue(0xE8EEF7), RE::GFxValue(false) };
                RE::GFxValue fmt; uiMovie->CreateObject(&fmt, "TextFormat", fa, 4); if (fmt.IsObject()) f.Invoke("setTextFormat", nullptr, &fmt, 1);
            }
        };
        text("title", 10, 300, "BEHIND THE SCENE", 24.0F);
        text("handoff", 11, 352, "Cinema public API handoff connected", 14.0F);
        text("session", 12, 394, "Source Cinema Session: " + std::to_string(sourceSession_), 12.0F);
        text("scope", 13, 438, "M1 shell only - editor authoring remains owned by BTS F8.", 11.0F);

        RE::GFxValue hit;
        if (root.CreateEmptyMovieClip(&hit, "closeHit", 20) && hit.IsObject()) {
            hit.SetMember("_x", RE::GFxValue(760.0)); hit.SetMember("_y", RE::GFxValue(510.0));
            RE::GFxValue fill[2]{ RE::GFxValue(0x263240), RE::GFxValue(95.0) }; hit.Invoke("beginFill", nullptr, fill, 2);
            RE::GFxValue p[2]{ RE::GFxValue(0.0), RE::GFxValue(0.0) }; hit.Invoke("moveTo", nullptr, p, 2);
            p[0]=RE::GFxValue(400.0); hit.Invoke("lineTo", nullptr, p, 2); p[1]=RE::GFxValue(52.0); hit.Invoke("lineTo", nullptr, p, 2);
            p[0]=RE::GFxValue(0.0); hit.Invoke("lineTo", nullptr, p, 2); p[1]=RE::GFxValue(0.0); hit.Invoke("lineTo", nullptr, p, 2); hit.Invoke("endFill", nullptr, nullptr, 0);
            RE::GFxValue callback; uiMovie->CreateFunction(&callback, new CloseHandler()); hit.SetMember("onRelease", callback); hit.SetMember("useHandCursor", RE::GFxValue(true));
        }
        // Put the visible label over the actual close hit region and bind it
        // too, so TextField mouse hit-testing cannot swallow the click.
        text("closeText", 21, 518, "CLOSE BTS", 13.0F);
        RE::GFxValue closeText;
        if (root.GetMember("closeText", &closeText) && closeText.IsObject()) {
            closeText.SetMember("_x", RE::GFxValue(760.0));
            closeText.SetMember("_width", RE::GFxValue(400.0));
            RE::GFxValue callback;
            uiMovie->CreateFunction(&callback, new CloseHandler());
            closeText.SetMember("onRelease", callback);
            closeText.SetMember("useHandCursor", RE::GFxValue(true));
        }
    }
}
