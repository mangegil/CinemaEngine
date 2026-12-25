#pragma once

#include "CinemaAPI/V1.h"

#include <array>
#include <cstdint>
#include <mutex>

namespace Cinema::Public
{
    class PublicApiService final
    {
    public:
        static PublicApiService& GetSingleton() noexcept;
        [[nodiscard]] const CinemaAPI::V1::CinemaAPIv1* Api() noexcept;
        [[nodiscard]] bool HasSink() const noexcept;
        void PublishEditorOpen(std::uint64_t sessionId) noexcept;
        void PublishProviderEvent(CinemaAPI::V1::EventType type, std::uint64_t sessionId, std::uint64_t arg0 = 0, std::uint64_t arg1 = 0) noexcept;

        static CinemaAPI::V1::Result Submit(const CinemaAPI::V1::CommandV1*, CinemaAPI::V1::CommandTicket*) noexcept;
        static CinemaAPI::V1::Result CopyState(CinemaAPI::V1::StateSnapshotV1*) noexcept;
        static CinemaAPI::V1::Result RegisterSink(CinemaAPI::V1::EventCallbackV1, void*, CinemaAPI::V1::SinkToken*) noexcept;
        static CinemaAPI::V1::Result UnregisterSink(CinemaAPI::V1::SinkToken) noexcept;
        static CinemaAPI::V1::Result BeginExternalScene(const CinemaAPI::V1::ExternalSceneConfigV1*, CinemaAPI::V1::CommandTicket*) noexcept;
        static CinemaAPI::V1::Result UpdateExternalScene(const CinemaAPI::V1::ExternalSceneConfigV1*, CinemaAPI::V1::CommandTicket*) noexcept;
        static CinemaAPI::V1::Result EndExternalScene(CinemaAPI::V1::ProviderSessionId, CinemaAPI::V1::CommandTicket*) noexcept;

    private:
        struct Sink final
        {
            CinemaAPI::V1::SinkToken token{};
            CinemaAPI::V1::EventCallbackV1 callback{};
            void* user{};
        };
        std::array<Sink, 8> sinks_{};
        mutable std::mutex lock_{};
        std::uint64_t nextSink_{ 1 };
        std::uint64_t eventSequence_{};
        CinemaAPI::V1::CinemaAPIv1 api_{};
    };
}
