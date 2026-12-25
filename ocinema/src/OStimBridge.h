#pragma once

#include "CinemaAPI/V1.h"
#include "OStimAPI.h"
#include "ThreadEventQueue.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace OCinema
{
    struct NavigationOption final
    {
        std::string firstHopSceneId{};
        std::string destinationSceneId{};
        std::string description{};
        std::string icon{};
        std::string border{};
        bool transitionHint{};
    };

    struct NavigationSnapshot final
    {
        std::uint32_t threadId{};
        std::string currentSceneId{};
        bool transition{};
        bool sequence{};
        bool playerControlDisabled{};
        bool autoMode{};
        std::vector<NavigationOption> options{};
    };

    class OStimBridge final
    {
    public:
        static OStimBridge& GetSingleton() noexcept;

        [[nodiscard]] bool Connect() noexcept;
        void Disconnect() noexcept;
        void OnWorldBoundary() noexcept;
        void RefreshExistingThread() noexcept;
        void OnCinemaEvent(const CinemaAPI::V1::EventV1& event) noexcept;
        [[nodiscard]] NavigationSnapshot Navigation() const;

    private:
        enum PendingBit : std::uint32_t
        {
            PendingNone = 0,
            PendingNext = 1u << 0,
            PendingPrevious = 1u << 1,
            PendingRefresh = 1u << 2
        };

        struct RawThreadEvent final
        {
            std::uint64_t sequence{};
            OStimAPI::ThreadEvent type{};
            std::uint32_t threadId{};
            bool terminalPublishedEarly{};
        };

        struct ActorLedgerEntry final
        {
            std::uint32_t formId{};
            float excitement{};
            bool isFemale{};
            bool hasSchlong{};
            std::int32_t timesClimaxed{};
            std::string name{};
        };

        struct ThreadLedgerSnapshot final
        {
            std::uint32_t threadId{};
            std::uint32_t playerThreadId{};
            bool valid{};
            bool isPlayerThread{};
            bool containsPlayer{};
            bool transition{};
            bool sequence{};
            bool playerControlDisabled{};
            bool autoMode{};
            std::uint32_t actorCountReported{};
            bool actorsTruncated{};
            std::string sceneId{};
            std::vector<ActorLedgerEntry> actors{};
        };

        static constexpr std::size_t kThreadEventQueueCapacity = 256;

        static void OnThreadEvent(OStimAPI::ThreadEvent eventType, std::uint32_t threadID, void* userData) noexcept;
        // Pose Editor / Dope Sheet hold. Cinema publishes only the editor open/closed
        // edge (plus a slow heartbeat while open); what that means for OStim is decided
        // here: auto mode must not advance the scene while the editor owns the clip.
        void HandleEditorHold(std::uint64_t providerSession, bool open) noexcept;
        void ReleaseEditorHold(const char* reason, bool restoreAuto) noexcept;
        void PublishPending(PendingBit bit) noexcept;
        void QueueMainThreadDrain() noexcept;
        void DrainPendingMainThread() noexcept;
        void ProcessRawThreadEvent(const RawThreadEvent& event) noexcept;
        [[nodiscard]] ThreadLedgerSnapshot ResolveThreadSnapshot(std::uint32_t threadID, bool includeActors = true, bool resolveActorNames = true) noexcept;
        void LogThreadSnapshot(const RawThreadEvent& event) noexcept;
        void ProcessStart(std::uint32_t threadID) noexcept;
        void ProcessNode(std::uint32_t threadID) noexcept;
        void ProcessEnd(std::uint32_t threadID, bool terminalPublishedEarly = false) noexcept;
        void ProcessNext(std::uint32_t threadID) noexcept;
        void ProcessPrevious(std::uint32_t threadID) noexcept;
        void ProcessNavigationHelper(std::uint32_t threadID, bool previous) noexcept;
        [[nodiscard]] bool BuildSceneConfig(std::uint32_t threadID, CinemaAPI::V1::ExternalSceneConfigV1& out) noexcept;
        void RefreshNavigation(std::uint32_t threadID) noexcept;
        void UpdateNavigationMetadata(const ThreadLedgerSnapshot& snapshot) noexcept;
        void RememberSubmittedConfig(const CinemaAPI::V1::ExternalSceneConfigV1& config) noexcept;
        void ForgetSubmittedConfig() noexcept;
        [[nodiscard]] bool IsPlayerThread(std::uint32_t threadID) const noexcept;
        [[nodiscard]] static CinemaAPI::V1::ProviderSessionId ProviderSessionIdForThread(std::uint32_t threadID) noexcept;
        [[nodiscard]] static const char* Safe(const char* text) noexcept { return text ? text : ""; }

        OStimAPI::IThreadInterface* threadApi_{};
        OStimAPI::Scene::ISceneInterface* sceneApi_{};
        std::atomic_bool callbackRegistered_{};
        std::atomic_bool taskQueued_{};
        std::atomic<std::uint32_t> pendingBits_{};
        BoundedPodQueue<RawThreadEvent, kThreadEventQueueCapacity> threadEvents_{};
        std::atomic<std::uint64_t> threadEventSequence_{};
        std::atomic<std::uint64_t> threadEventDropped_{};
        std::uint64_t lastThreadEventDroppedReported_{};
        std::atomic<std::uint32_t> activeThread_{};
        std::atomic_bool activeThreadValid_{};
        std::atomic_bool cinemaBeginQueued_{};
        std::atomic<std::uint64_t> cinemaBeginQueuedAtMs_{};
        std::atomic_bool cinemaSessionActive_{};
        std::atomic_bool editorHoldActive_{};
        std::atomic_bool editorHoldAutoWanted_{};
        std::atomic<std::uint64_t> editorHoldSession_{};
        std::atomic_bool editorHoldClimaxStalled_{};
        // Excitement frozen while the Pose Editor owns the clip (formId, value).
        std::mutex editorHoldExcitementLock_;
        std::vector<std::pair<std::uint32_t, float>> editorHoldExcitement_;
        std::unordered_map<std::uint32_t, ThreadLedgerSnapshot> threadLedger_{};
        CinemaAPI::V1::ExternalSceneConfigV1 lastSubmittedConfig_{};
        bool lastSubmittedConfigValid_{};
        mutable std::mutex navLock_{};
        NavigationSnapshot navigation_{};
        bool navigationDirty_{ true };
    };
}
