#pragma once

#include "Cinema/Core/Identity.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace Cinema::Host
{
    enum class HostKind : std::uint8_t
    {
        Gameplay,
        CinemaTFC,
        ExternalSceneTFC,
        FreeFlyCam,
        // HF14A19 append-only host kind: preserve numeric values of all
        // pre-existing host kinds while adding native Player FirstPerson.
        PlayerFirstPerson
    };

    enum class HostObservationKind : std::uint8_t
    {
        Begin,
        End
    };

    struct HostObservation final
    {
        HostObservationKind kind{};
        HostKind hostKind{};
        std::uint64_t sourceSequence{};
        std::uint64_t monotonicStamp{};
        Cinema::Core::SessionId sessionHint{};
        Cinema::Core::HostId hostHint{};
        Cinema::Core::SceneEpoch sceneEpochHint{};
    };

    struct HostObservationRecord final
    {
        std::uint64_t ledgerSequence{};
        HostObservation observation{};
        bool claimed{};
        Cinema::Core::HostId claimedByHost{};
    };

    class HostObservationLedger final
    {
    public:
        static constexpr std::size_t kCapacity = 64;

        [[nodiscard]] const HostObservationRecord& Record(const HostObservation& observation) noexcept;
        [[nodiscard]] bool Claim(
            HostObservationKind kind,
            HostKind hostKind,
            const Cinema::Core::Identity& requestIdentity,
            std::uint64_t requestStamp,
            std::uint64_t claimWindow,
            HostObservationRecord& outRecord) noexcept;

        void ResetForTerminal() noexcept;

        [[nodiscard]] std::size_t Size() const noexcept { return size_; }
        [[nodiscard]] std::uint64_t LatestSequence() const noexcept { return sequence_; }
        [[nodiscard]] std::uint64_t RejectedHintCount() const noexcept { return rejectedHintCount_; }

    private:
        [[nodiscard]] static bool HintMatches(const HostObservation& observation, const Cinema::Core::Identity& identity) noexcept;
        [[nodiscard]] HostObservationRecord& Allocate() noexcept;

        std::array<HostObservationRecord, kCapacity> entries_{};
        std::size_t writeIndex_{};
        std::size_t size_{};
        std::uint64_t sequence_{};
        std::uint64_t rejectedHintCount_{};
    };
}
