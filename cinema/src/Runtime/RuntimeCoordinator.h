#pragma once

#include "Cinema/Core/Identity.h"

#include <cstdint>

namespace Cinema::Runtime
{
    enum class SessionState : std::uint8_t
    {
        Idle,
        Opening,
        Running,
        InterruptPending,
        Suspended,
        Yielded,
        Resuming,
        Closing,
        Faulted
    };

    enum class SessionKind : std::uint8_t
    {
        None,
        Standalone,
        ExternalScene,
        EditorStandalone
    };

    enum class RuntimeTransitionResult : std::uint8_t
    {
        Applied,
        Busy,
        InvalidState,
        StaleIdentity
    };

    struct RuntimeSnapshot final
    {
        SessionState state{ SessionState::Idle };
        SessionKind kind{ SessionKind::None };
        Cinema::Core::Identity identity{};
        bool writerActive{};
        std::uint64_t transitionCount{};
        std::uint64_t staleRejectCount{};
    };

    class RuntimeCoordinator final
    {
    public:
        [[nodiscard]] RuntimeTransitionResult BeginSession(SessionKind kind, Cinema::Core::Identity& outIdentity) noexcept;
        [[nodiscard]] RuntimeTransitionResult CommitHostActive(const Cinema::Core::Identity& expected, Cinema::Core::Identity& outIdentity) noexcept;
        [[nodiscard]] RuntimeTransitionResult YieldToExternal(const Cinema::Core::Identity& expected, Cinema::Core::Identity& outIdentity) noexcept;
        [[nodiscard]] RuntimeTransitionResult ResumeFromExternal(const Cinema::Core::Identity& expected, Cinema::Core::Identity& outIdentity) noexcept;
        [[nodiscard]] RuntimeTransitionResult BeginClose(const Cinema::Core::Identity& expected, Cinema::Core::Identity& outIdentity) noexcept;
        [[nodiscard]] RuntimeTransitionResult CommitHostEnded(const Cinema::Core::Identity& expected) noexcept;
        [[nodiscard]] RuntimeTransitionResult MarkFault(const Cinema::Core::Identity& expected, Cinema::Core::Identity& outIdentity) noexcept;

        // TerminalCoordinator is the only caller allowed to bypass ordinary
        // identity/state transitions. These two operations deliberately split
        // writer revocation from final IDLE reset so cleanup order is explicit.
        void RevokeWriterForTerminal() noexcept;
        void ResetForTerminal() noexcept;

        [[nodiscard]] RuntimeSnapshot Snapshot() const noexcept;
        [[nodiscard]] bool Matches(const Cinema::Core::Identity& identity) const noexcept;

    private:
        [[nodiscard]] Cinema::Core::Identity NextIdentity(bool allocateSessionHost, bool revokeWriter) noexcept;
        void CountApplied() noexcept { ++transitionCount_; }
        [[nodiscard]] RuntimeTransitionResult RejectStale() noexcept;

        SessionState state_{ SessionState::Idle };
        SessionKind kind_{ SessionKind::None };
        Cinema::Core::Identity identity_{};
        bool writerActive_{};

        Cinema::Core::SessionId nextSessionId_{ 1 };
        Cinema::Core::HostId nextHostId_{ 1 };
        Cinema::Core::SceneEpoch nextSceneEpoch_{ 1 };
        Cinema::Core::WriterEpoch nextWriterEpoch_{ 1 };
        Cinema::Core::Sequence nextSequence_{ 1 };

        std::uint64_t transitionCount_{};
        std::uint64_t staleRejectCount_{};
    };
}
