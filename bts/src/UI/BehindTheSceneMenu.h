#pragma once

#include "RE/Skyrim.h"

#include <cstdint>
#include <string_view>

namespace BTS::UI
{
    class BehindTheSceneMenu final : public RE::IMenu
    {
    public:
        inline static constexpr std::string_view MENU_NAME{ "BehindTheSceneMenu" };
        BehindTheSceneMenu();
        static void Register();
        static void Show();
        static void Hide();
        static void SetSourceSession(std::uint64_t session) noexcept;
        static RE::stl::owner<RE::IMenu*> Creator();
        void PostCreate() override;

    private:
        class CloseHandler final : public RE::GFxFunctionHandler
        {
        public:
            void Call(Params&) override { BehindTheSceneMenu::Hide(); }
        };
        static inline std::uint64_t sourceSession_{};
    };
}
