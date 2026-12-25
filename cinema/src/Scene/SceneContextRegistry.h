#pragma once

#include "Events/EventSignal.h"
#include "Scene/ContextStack.h"
#include "Scene/SceneDescriptor.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace Cinema::Scene
{
    enum class ContextRegistryResult : std::uint8_t
    {
        Applied,
        Invalid,
        Full,
        StackRejected,
        Stale
    };

    struct ContextRegistrySnapshot final
    {
        std::size_t registered{};
        std::uint64_t observedSignals{};
        std::uint64_t explicitOpenCount{};
        std::uint64_t explicitCloseCount{};
        std::uint64_t rejectedCount{};
    };

    class SceneContextRegistry final
    {
    public:
        static constexpr std::size_t kCapacity = 32;

        // Raw normalized events are observations only. This intentionally never
        // opens CinematicCombat/Dialogue/Scripted contexts by inference.
        void Observe(const Cinema::Events::EventSignal&) noexcept { ++observedSignals_; }

        [[nodiscard]] ContextRegistryResult OpenExplicit(SceneDescriptor descriptor, ContextStack& stack,
            Cinema::Events::ContextToken& outToken) noexcept;
        [[nodiscard]] ContextRegistryResult CloseExplicit(Cinema::Events::ContextToken token,
            Cinema::Events::Generation generation, ContextStack& stack) noexcept;
        void ResetForTerminal() noexcept;
        [[nodiscard]] ContextRegistrySnapshot Snapshot() const noexcept;

    private:
        struct Record final
        {
            bool active{};
            SceneDescriptor descriptor{};
        };
        [[nodiscard]] Record* Find(Cinema::Events::ContextToken token) noexcept;

        std::array<Record, kCapacity> records_{};
        Cinema::Events::ContextToken nextToken_{ 1 };
        Cinema::Events::Generation nextGeneration_{ 1 };
        std::uint64_t observedSignals_{};
        std::uint64_t explicitOpenCount_{};
        std::uint64_t explicitCloseCount_{};
        std::uint64_t rejectedCount_{};
    };
}
