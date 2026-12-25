#pragma once

#include "SKSE/SKSE.h"

#include <cstdint>

namespace Cinema::Compat
{
    class SmoothCamCompat final
    {
    public:
        static SmoothCamCompat& GetSingleton() noexcept;

        void RegisterInterfaceListener() noexcept;
        void RequestInterface() noexcept;
        [[nodiscard]] bool AcquireCameraControl() noexcept;
        void ReleaseCameraControl() noexcept;
        [[nodiscard]] bool CameraControlOwned() const noexcept { return cameraOwned_; }
        [[nodiscard]] bool SmoothCamLoaded() const noexcept;
        [[nodiscard]] bool ApiReady() const noexcept { return interface_ != nullptr; }

    private:
        enum class InterfaceVersion : std::uint8_t { V1, V2, V3 };
        enum class APIResult : std::uint8_t { OK, NotOwner, MustKeep, AlreadyGiven, AlreadyTaken, BadThread };

        class IVSmoothCam1
        {
        public:
            virtual unsigned long GetSmoothCamThreadId() const noexcept = 0;
            virtual APIResult RequestCameraControl(std::uint32_t) noexcept = 0;
            virtual APIResult RequestCrosshairControl(std::uint32_t, bool = true) noexcept = 0;
            virtual APIResult RequestStealthMeterControl(std::uint32_t, bool = true) noexcept = 0;
            virtual std::uint32_t GetCameraOwner() const noexcept = 0;
            virtual std::uint32_t GetCrosshairOwner() const noexcept = 0;
            virtual std::uint32_t GetStealthMeterOwner() const noexcept = 0;
            virtual APIResult ReleaseCameraControl(std::uint32_t) noexcept = 0;
            virtual APIResult ReleaseCrosshairControl(std::uint32_t) noexcept = 0;
            virtual APIResult ReleaseStealthMeterControl(std::uint32_t) noexcept = 0;
        };

        struct PluginCommand final
        {
            enum class Type : std::uint8_t { RequestInterface };
            std::uint32_t header{ 0x9007CA50 };
            Type type{ Type::RequestInterface };
            void* commandStructure{};
        };
        struct InterfaceRequest final { InterfaceVersion interfaceVersion{ InterfaceVersion::V1 }; };
        struct PluginResponse final
        {
            enum class Type : std::uint8_t { Error, InterfaceProvider };
            Type type{};
            void* responseData{};
        };
        struct InterfaceContainer final
        {
            void* interfaceInstance{};
            InterfaceVersion interfaceVersion{ InterfaceVersion::V1 };
        };

        static void OnMessage(SKSE::MessagingInterface::Message* message);

        IVSmoothCam1* interface_{};
        bool listenerRegistered_{};
        bool requestSent_{};
        bool cameraOwned_{};
    };
}
