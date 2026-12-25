#include "Interop/CinemaClient.h"

#include "UI/BehindTheSceneMenu.h"

#include "SKSE/SKSE.h"

#include <Windows.h>

namespace BTS::Interop
{
    CinemaClient& CinemaClient::GetSingleton() noexcept
    {
        static CinemaClient client;
        return client;
    }

    bool CinemaClient::Connect() noexcept
    {
        if (Connected()) return true;
        const auto module = ::GetModuleHandleW(L"CinemaEngine.dll");
        if (!module) {
            spdlog::warn("M1_BTS CinemaEngine.dll unavailable; public API handoff disabled");
            return false;
        }
        using RequestFn = const CinemaAPI::V1::CinemaAPIv1* (*)(std::uint32_t, const char*, std::uint32_t) noexcept;
        const auto request = reinterpret_cast<RequestFn>(::GetProcAddress(module, "RequestCinemaAPI"));
        if (!request) {
            spdlog::warn("M1_BTS RequestCinemaAPI export unavailable");
            return false;
        }
        api_ = request(CinemaAPI::V1::kAbiVersion, "BehindTheScene", 1);
        if (!api_ || api_->abiVersion != CinemaAPI::V1::kAbiVersion || api_->structSize < sizeof(CinemaAPI::V1::CinemaAPIv1) || !api_->RegisterSink) {
            api_ = nullptr;
            spdlog::warn("M1_BTS Cinema API ABI mismatch/fail-closed");
            return false;
        }
        if (api_->RegisterSink(&OnCinemaEvent, this, &sinkToken_) != CinemaAPI::V1::Result::Ok) {
            api_ = nullptr;
            sinkToken_ = {};
            spdlog::warn("M1_BTS Cinema API sink registration rejected");
            return false;
        }
        spdlog::info("M1_BTS public handoff connected abi=1 sink={}", sinkToken_.value);
        return true;
    }

    void CinemaClient::Disconnect() noexcept
    {
        if (api_ && sinkToken_.value != 0 && api_->UnregisterSink) (void)api_->UnregisterSink(sinkToken_);
        api_ = nullptr;
        sinkToken_ = {};
    }

    void CinemaClient::OnCinemaEvent(const CinemaAPI::V1::EventV1* event, void*) noexcept
    {
        if (!event || event->structSize < sizeof(CinemaAPI::V1::EventV1) || event->type != CinemaAPI::V1::EventType::EditorOpenRequested) return;
        // Public callback stays POD-only with respect to Cinema. Queue BTS's UI
        // mutation onto SKSE's main-thread task queue instead of re-entering
        // Cinema from inside the callback.
        if (auto* tasks = SKSE::GetTaskInterface()) {
            const auto session = event->sessionId;
            tasks->AddTask([session]() {
                BTS::UI::BehindTheSceneMenu::SetSourceSession(session);
                BTS::UI::BehindTheSceneMenu::Show();
            });
        }
    }
}
