#pragma once

#include <cstdint>

namespace OCinema::ThreadOwnershipPolicy
{
    enum class StartDecision : std::uint8_t
    {
        Adopt,
        UpdateOwned,
        IgnoreInvalid,
        IgnoreForeignWhileOwned
    };

    enum class NodeDecision : std::uint8_t
    {
        UpdateOwned,
        IgnoreNoOwner,
        IgnoreForeign,
        IgnoreInvalid
    };

    enum class EndDecision : std::uint8_t
    {
        EndActive,
        IgnoreNoOwner,
        IgnoreForeign
    };

    [[nodiscard]] constexpr StartDecision DecideStart(
        bool valid,
        bool isPlayerThread,
        bool activeValid,
        std::uint32_t activeThread,
        std::uint32_t threadId) noexcept
    {
        (void)isPlayerThread;
        if (!valid) return StartDecision::IgnoreInvalid;
        if (!activeValid) return StartDecision::Adopt;
        if (activeThread == threadId) return StartDecision::UpdateOwned;
        return StartDecision::IgnoreForeignWhileOwned;
    }

    [[nodiscard]] constexpr NodeDecision DecideNode(
        bool valid,
        bool isPlayerThread,
        bool activeValid,
        std::uint32_t activeThread,
        std::uint32_t threadId) noexcept
    {
        (void)isPlayerThread;
        if (!valid) return NodeDecision::IgnoreInvalid;
        if (!activeValid) return NodeDecision::IgnoreNoOwner;
        if (activeThread != threadId) return NodeDecision::IgnoreForeign;
        return NodeDecision::UpdateOwned;
    }

    [[nodiscard]] constexpr bool ShouldAdoptNativeTfc(bool isPlayerThread) noexcept
    {
        // OStim's native player-camera/TFC lifecycle exists only on its player
        // thread. NPC-only OStim threads are still valid Cinema owners, but
        // Cinema must start/own its own TFC for them.
        return isPlayerThread;
    }

    [[nodiscard]] constexpr EndDecision DecideEnd(
        bool activeValid,
        std::uint32_t activeThread,
        std::uint32_t threadId) noexcept
    {
        if (!activeValid) return EndDecision::IgnoreNoOwner;
        if (activeThread != threadId) return EndDecision::IgnoreForeign;
        return EndDecision::EndActive;
    }
}
