#pragma once

#include "Cinema/Core/Identity.h"
#include "Host/HostObservationLedger.h"

#include <cstdint>

namespace Cinema::Host
{
    enum class HostState : std::uint8_t
    {
        Inactive,
        StartRequested,
        Active,
        EndRequested,
        Ended,
        Failed,
        TimedOut,
        Cancelled
    };

    enum class HostTransitionResult : std::uint8_t
    {
        Applied,
        InvalidState,
        StaleIdentity
    };

    enum class HostAckKind : std::uint8_t
    {
        None,
        Begin,
        End,
        Timeout
    };

    struct HostAdvanceResult final
    {
        HostAckKind ack{ HostAckKind::None };
        Cinema::Core::Identity identity{};
        std::uint64_t observationSequence{};
    };

    struct HostSnapshot final
    {
        HostKind kind{ HostKind::Gameplay };
        HostState state{ HostState::Inactive };
        Cinema::Core::Identity identity{};
        std::uint64_t requestStamp{};
        std::uint64_t deadlineStamp{};
        std::uint64_t transitionCount{};
        std::uint64_t staleRejectCount{};
        std::uint64_t claimedObservationSequence{};
    };

    class HostCoordinator final
    {
    public:
        static constexpr std::uint64_t kDefaultClaimWindow = 8;
        static constexpr std::uint64_t kDefaultTimeout = 120;

        [[nodiscard]] HostTransitionResult RequestStart(
            HostKind kind,
            const Cinema::Core::Identity& identity,
            std::uint64_t requestStamp,
            std::uint64_t timeout = kDefaultTimeout,
            std::uint64_t claimWindow = kDefaultClaimWindow) noexcept;

        [[nodiscard]] HostTransitionResult RefreshIdentity(const Cinema::Core::Identity& identity) noexcept;

        [[nodiscard]] HostTransitionResult RequestEnd(
            const Cinema::Core::Identity& identity,
            std::uint64_t requestStamp,
            std::uint64_t timeout = kDefaultTimeout,
            std::uint64_t claimWindow = kDefaultClaimWindow) noexcept;

        [[nodiscard]] HostTransitionResult Cancel(const Cinema::Core::Identity& identity) noexcept;
        [[nodiscard]] HostTransitionResult Release(const Cinema::Core::Identity& identity) noexcept;

        // Terminal-only bypass used for load/new-game/provider-loss/fault cleanup.
        // Ordinary host transitions must continue to use identity-checked methods.
        void CancelForTerminal() noexcept;
        void ResetForTerminal() noexcept;
        [[nodiscard]] HostAdvanceResult Advance(HostObservationLedger& ledger, std::uint64_t nowStamp) noexcept;

        [[nodiscard]] HostSnapshot Snapshot() const noexcept;

    private:
        [[nodiscard]] bool SameSessionHostScene(const Cinema::Core::Identity& identity) const noexcept;
        [[nodiscard]] HostTransitionResult RejectStale() noexcept;

        HostKind kind_{ HostKind::Gameplay };
        HostState state_{ HostState::Inactive };
        Cinema::Core::Identity identity_{};
        std::uint64_t requestStamp_{};
        std::uint64_t deadlineStamp_{};
        std::uint64_t claimWindow_{ kDefaultClaimWindow };
        std::uint64_t transitionCount_{};
        std::uint64_t staleRejectCount_{};
        std::uint64_t claimedObservationSequence_{};
    };
}
