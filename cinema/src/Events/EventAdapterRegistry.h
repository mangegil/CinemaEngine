#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Cinema::Events
{
    enum class AdapterId : std::uint8_t
    {
        Quest,
        Scene,
        Dialogue,
        Package,
        Story,
        ActorWorld,
        Animation,
        Provider,
        Count
    };

    enum class AdapterProofState : std::uint8_t
    {
        Disabled,
        Partial,
        Proven
    };

    enum AdapterProofBit : std::uint32_t
    {
        kProofNone = 0,
        kProofSourceKnown = 1u << 0,
        kProofLayoutKnown = 1u << 1,
        kProofRegistered = 1u << 2,
        kProofRuntimeObserved = 1u << 3,
        kProofSemanticLimited = 1u << 4
    };

    struct AdapterStatus final
    {
        AdapterId id{};
        AdapterProofState state{ AdapterProofState::Disabled };
        std::uint32_t proofBits{};
        std::uint64_t published{};
        std::uint64_t dropped{};
    };

    class EventAdapterRegistry final
    {
    public:
        static constexpr std::size_t kCount = static_cast<std::size_t>(AdapterId::Count);

        EventAdapterRegistry() noexcept;
        void SetStatus(AdapterId id, AdapterProofState state, std::uint32_t proofBits) noexcept;
        void NotePublished(AdapterId id) noexcept;
        void NoteDropped(AdapterId id) noexcept;
        [[nodiscard]] AdapterStatus Status(AdapterId id) const noexcept;
        [[nodiscard]] std::array<AdapterStatus, kCount> Snapshot() const noexcept;

    private:
        struct Cell final
        {
            AdapterId id{};
            std::atomic<std::uint8_t> state{ static_cast<std::uint8_t>(AdapterProofState::Disabled) };
            std::atomic<std::uint32_t> proofBits{ 0 };
            std::atomic<std::uint64_t> published{ 0 };
            std::atomic<std::uint64_t> dropped{ 0 };
        };
        std::array<Cell, kCount> cells_{};
    };
}
