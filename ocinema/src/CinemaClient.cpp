#include "CinemaClient.h"

#include "OStimBridge.h"

#include <Windows.h>

namespace OCinema
{
    namespace
    {
        constexpr std::uint64_t kRequiredCaps =
            CinemaAPI::V1::CAP_RUNTIME_SESSION |
            CinemaAPI::V1::CAP_ORBIT |
            CinemaAPI::V1::CAP_DRONE |
            CinemaAPI::V1::CAP_EXTERNAL_PROVIDER |
            CinemaAPI::V1::CAP_PROVIDER_CONTROLS |
            CinemaAPI::V1::CAP_WORLD_PAUSE |
            CinemaAPI::V1::CAP_PROVIDER_NATIVE_REPLAY;
    }

    CinemaClient& CinemaClient::GetSingleton() noexcept
    {
        static CinemaClient client;
        return client;
    }

    bool CinemaClient::Connected() const noexcept
    {
        return api_ && sinkToken_.value != 0;
    }

    bool CinemaClient::Connect() noexcept
    {
        if (Connected()) return true;

        const auto module = ::GetModuleHandleW(L"CinemaEngine.dll");
        if (!module) {
            spdlog::warn("OCINEMA CinemaEngine.dll unavailable; addon stays inactive");
            return false;
        }

        const auto request = reinterpret_cast<CinemaAPI::V1::RequestCinemaAPIFn>(
            ::GetProcAddress(module, CinemaAPI::V1::kRequestSymbol));
        if (!request) {
            spdlog::warn("OCINEMA RequestCinemaAPI export unavailable");
            return false;
        }

        api_ = request(CinemaAPI::V1::kAbiVersion, "OCinema", 1);
        if (!api_ || api_->abiVersion != CinemaAPI::V1::kAbiVersion ||
            api_->structSize < sizeof(CinemaAPI::V1::CinemaAPIv1) ||
            (api_->capabilities & kRequiredCaps) != kRequiredCaps ||
            !api_->Submit || !api_->RegisterSink || !api_->UnregisterSink ||
            !api_->BeginExternalScene || !api_->UpdateExternalScene || !api_->EndExternalScene) {
            spdlog::warn(
                "OCINEMA Cinema API rejected/incomplete structSize={} caps=0x{:X}",
                api_ ? api_->structSize : 0U,
                api_ ? api_->capabilities : 0ULL);
            api_ = nullptr;
            return false;
        }

        if (api_->RegisterSink(&OnCinemaEvent, this, &sinkToken_) != CinemaAPI::V1::Result::Ok) {
            spdlog::warn("OCINEMA Cinema event sink registration rejected");
            api_ = nullptr;
            sinkToken_ = {};
            return false;
        }

        spdlog::info(
            "OCINEMA Cinema API connected abi={} sink={} externalProvider=1 providerControls=1 nativeReplay=1 worldPause=1",
            api_->abiVersion,
            sinkToken_.value);
        return true;
    }

    void CinemaClient::Disconnect() noexcept
    {
        if (api_ && sinkToken_.value != 0 && api_->UnregisterSink) {
            (void)api_->UnregisterSink(sinkToken_);
        }
        sinkToken_ = {};
        api_ = nullptr;
    }

    CinemaAPI::V1::Result CinemaClient::BeginScene(const CinemaAPI::V1::ExternalSceneConfigV1& config) noexcept
    {
        if (!Connected()) return CinemaAPI::V1::Result::Unavailable;
        CinemaAPI::V1::CommandTicket ticket{};
        const auto result = api_->BeginExternalScene(&config, &ticket);
        spdlog::info("OCINEMA Cinema BeginExternalScene providerSession={} result={} ticket={}",
            config.providerSessionId, static_cast<unsigned>(result), ticket.value);
        return result;
    }

    CinemaAPI::V1::Result CinemaClient::UpdateScene(const CinemaAPI::V1::ExternalSceneConfigV1& config) noexcept
    {
        if (!Connected()) return CinemaAPI::V1::Result::Unavailable;
        CinemaAPI::V1::CommandTicket ticket{};
        const auto result = api_->UpdateExternalScene(&config, &ticket);
        spdlog::debug("OCINEMA Cinema UpdateExternalScene providerSession={} result={} ticket={}",
            config.providerSessionId, static_cast<unsigned>(result), ticket.value);
        return result;
    }

    CinemaAPI::V1::Result CinemaClient::EndScene(CinemaAPI::V1::ProviderSessionId providerSessionId) noexcept
    {
        if (!Connected()) return CinemaAPI::V1::Result::Unavailable;
        CinemaAPI::V1::CommandTicket ticket{};
        const auto result = api_->EndExternalScene(providerSessionId, &ticket);
        spdlog::info("OCINEMA Cinema EndExternalScene providerSession={} result={} ticket={}",
            providerSessionId, static_cast<unsigned>(result), ticket.value);
        return result;
    }

    CinemaAPI::V1::Result CinemaClient::Submit(CinemaAPI::V1::CommandType type, std::uint64_t arg0, std::uint64_t arg1) noexcept
    {
        if (!Connected()) return CinemaAPI::V1::Result::Unavailable;
        CinemaAPI::V1::CommandV1 command{};
        command.structSize = sizeof(command);
        command.type = type;
        command.arg0 = arg0;
        command.arg1 = arg1;
        CinemaAPI::V1::CommandTicket ticket{};
        return api_->Submit(&command, &ticket);
    }

    void CinemaClient::OnCinemaEvent(const CinemaAPI::V1::EventV1* event, void*) noexcept
    {
        if (!event || event->structSize < sizeof(CinemaAPI::V1::EventV1)) return;
        OStimBridge::GetSingleton().OnCinemaEvent(*event);
    }
}
