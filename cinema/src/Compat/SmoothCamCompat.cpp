#include "Compat/SmoothCamCompat.h"

#include "SKSE/SKSE.h"

#include <Windows.h>

#include <cstring>

namespace Cinema::Compat
{
    namespace
    {
        constexpr const char* kSmoothCamPluginName = "SmoothCam";
    }

    void SmoothCamCompat::OnMessage(SKSE::MessagingInterface::Message* message)
    {
        auto& instance = GetSingleton();
        if (!message || !message->sender || std::strcmp(message->sender, kSmoothCamPluginName) != 0) return;
        if (message->type != 0 || message->dataLen != sizeof(PluginResponse) || !message->data) return;

        const auto* response = static_cast<const PluginResponse*>(message->data);
        if (response->type != PluginResponse::Type::InterfaceProvider || !response->responseData) {
            spdlog::warn("M1_SMOOTHCAM api=ERROR responseType={}", static_cast<unsigned>(response->type));
            return;
        }

        const auto* container = static_cast<const InterfaceContainer*>(response->responseData);
        instance.interface_ = static_cast<IVSmoothCam1*>(container->interfaceInstance);
        spdlog::info(
            "M1_SMOOTHCAM api=READY version={} interface={}",
            static_cast<unsigned>(container->interfaceVersion),
            instance.interface_ ? 1 : 0);
    }

    SmoothCamCompat& SmoothCamCompat::GetSingleton() noexcept
    {
        static SmoothCamCompat instance;
        return instance;
    }

    bool SmoothCamCompat::SmoothCamLoaded() const noexcept
    {
        return ::GetModuleHandleW(L"SmoothCam.dll") != nullptr;
    }

    void SmoothCamCompat::RegisterInterfaceListener() noexcept
    {
        if (listenerRegistered_) return;
        const auto* messaging = SKSE::GetMessagingInterface();
        if (!messaging) return;
        listenerRegistered_ = messaging->RegisterListener(kSmoothCamPluginName, OnMessage);
        spdlog::info("M1_SMOOTHCAM listener={} loaded={}", listenerRegistered_ ? "REGISTERED" : "FAILED", SmoothCamLoaded() ? 1 : 0);
    }

    void SmoothCamCompat::RequestInterface() noexcept
    {
        if (requestSent_ || !listenerRegistered_) return;
        const auto* messaging = SKSE::GetMessagingInterface();
        if (!messaging) return;

        InterfaceRequest request{};
        request.interfaceVersion = InterfaceVersion::V1;
        PluginCommand command{};
        command.commandStructure = &request;
        requestSent_ = messaging->Dispatch(0, &command, sizeof(command), kSmoothCamPluginName);
        spdlog::info("M1_SMOOTHCAM apiRequest={} loaded={}", requestSent_ ? "SENT" : "NO_LISTENER", SmoothCamLoaded() ? 1 : 0);
    }

    bool SmoothCamCompat::AcquireCameraControl() noexcept
    {
        if (cameraOwned_) return true;
        if (!SmoothCamLoaded()) return true;
        if (!interface_) {
            spdlog::error("M1_SMOOTHCAM cameraControl=DENIED reason=API_UNAVAILABLE");
            return false;
        }

        const auto handle = static_cast<std::uint32_t>(SKSE::GetPluginHandle());
        const auto result = interface_->RequestCameraControl(handle);
        cameraOwned_ = result == APIResult::OK || result == APIResult::AlreadyGiven;
        spdlog::info("M1_SMOOTHCAM cameraControl={} result={} owner={}", cameraOwned_ ? "ACQUIRED" : "DENIED", static_cast<unsigned>(result), interface_->GetCameraOwner());
        return cameraOwned_;
    }

    void SmoothCamCompat::ReleaseCameraControl() noexcept
    {
        if (!cameraOwned_) return;
        if (!interface_) {
            cameraOwned_ = false;
            return;
        }
        const auto result = interface_->ReleaseCameraControl(static_cast<std::uint32_t>(SKSE::GetPluginHandle()));
        spdlog::info("M1_SMOOTHCAM cameraControl=RELEASED result={}", static_cast<unsigned>(result));
        cameraOwned_ = false;
    }
}
