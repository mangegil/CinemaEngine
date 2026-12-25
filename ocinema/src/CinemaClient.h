#pragma once

#include "CinemaAPI/V1.h"

#include <cstdint>

namespace OCinema
{
    class CinemaClient final
    {
    public:
        static CinemaClient& GetSingleton() noexcept;

        [[nodiscard]] bool Connect() noexcept;
        void Disconnect() noexcept;
        [[nodiscard]] bool Connected() const noexcept;

        [[nodiscard]] CinemaAPI::V1::Result BeginScene(const CinemaAPI::V1::ExternalSceneConfigV1& config) noexcept;
        [[nodiscard]] CinemaAPI::V1::Result UpdateScene(const CinemaAPI::V1::ExternalSceneConfigV1& config) noexcept;
        [[nodiscard]] CinemaAPI::V1::Result EndScene(CinemaAPI::V1::ProviderSessionId providerSessionId) noexcept;
        [[nodiscard]] CinemaAPI::V1::Result Submit(CinemaAPI::V1::CommandType type, std::uint64_t arg0 = 0, std::uint64_t arg1 = 0) noexcept;

    private:
        static void OnCinemaEvent(const CinemaAPI::V1::EventV1* event, void* user) noexcept;

        const CinemaAPI::V1::CinemaAPIv1* api_{};
        CinemaAPI::V1::SinkToken sinkToken_{};
    };
}
