#pragma once

#include "CinemaAPI/V1.h"

namespace BTS::Interop
{
    class CinemaClient final
    {
    public:
        static CinemaClient& GetSingleton() noexcept;
        [[nodiscard]] bool Connect() noexcept;
        void Disconnect() noexcept;
        [[nodiscard]] bool Connected() const noexcept { return api_ != nullptr && sinkToken_.value != 0; }

    private:
        static void OnCinemaEvent(const CinemaAPI::V1::EventV1* event, void* user) noexcept;
        const CinemaAPI::V1::CinemaAPIv1* api_{};
        CinemaAPI::V1::SinkToken sinkToken_{};
    };
}
