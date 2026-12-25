#pragma once

#include "Control/AnimationPlayerPolicy.h"
#include "RE/Skyrim.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace Cinema::Control
{
    enum class AnimationPlayerRunState : std::uint8_t
    {
        Idle = 0,
        Playing,
        Paused
    };

    enum class AnimationCatalogView : std::uint8_t
    {
        Packs = 0,
        Animations
    };

    enum class AnimationCatalogBuildState : std::uint8_t
    {
        NotStarted = 0,
        Indexing,
        Ready,
        Failed
    };

    enum class AnimationBrowserFilter : std::uint8_t
    {
        All = 0,
        Solo,
        Pair
    };

    struct AnimationPlayerSnapshot final
    {
        bool editorOpen{};
        bool active{};
        bool paused{};
        bool providerLocked{};
        AnimationPlayerRunState runState{ AnimationPlayerRunState::Idle };
        AnimationCatalogView catalogView{ AnimationCatalogView::Packs };
        AnimationCatalogBuildState catalogBuildState{ AnimationCatalogBuildState::NotStarted };
        AnimationBrowserFilter filter{ AnimationBrowserFilter::All };
        std::uint32_t actorFormId{};
        // HF7A-HF1: page/pageCount remain internal snapshot fields and represent a
        // one-row scroll offset and number of reachable row offsets.
        std::uint32_t page{};
        std::uint32_t pageCount{ 1 };
        std::int32_t selectedSlot{ -1 };
        std::uint32_t slotCount{};
        std::array<std::string, 20> slotLabels{};
        std::string actorLabel{ "None" };
        std::string browserLabel{ "PACKS" };
        std::string currentLabel{ "None" };
        std::string status{ "IDLE" };
        std::uint32_t indexedLists{};
        std::uint32_t indexedAnimations{};
        std::uint32_t catalogPackCount{};
        std::uint32_t catalogAnimationCount{};
        std::uint32_t pairGroupCount{};
        std::uint32_t pairMemberCount{};
        std::uint32_t visibleSoloCount{};
        std::uint32_t visiblePairSceneCount{};
        bool selectedPairScene{};
        bool pairPlaying{};
        bool pairAlignmentApplied{};
        std::uint32_t pairA1FormId{};
        std::uint32_t pairA2FormId{};
        std::string pairA1Label{ "Player" };
        std::string pairA2Label{ "None" };
        bool pairA1Ready{};
        bool pairA2Ready{};
        std::uint64_t revision{};
    };

    // BF27C1-HF5A Animation Player catalog foundation.
    //
    // FNIS catalog discovery is process-lifetime and actor-independent. The
    // worker indexes once in the background and publishes one immutable catalog
    // snapshot. Opening the editor or changing Muse never scans the filesystem.
    //
    // Pair identity is classified while indexing, but HF5A intentionally keeps
    // playback/UI semantics unchanged. The pair telemetry is a runtime gate for
    // HF5B/HF5C so actor-slot UI is not built on guessed naming rules.
    class AnimationPlayerRuntime final
    {
    public:
        static AnimationPlayerRuntime& GetSingleton() noexcept;

        [[nodiscard]] bool EnsurePauseHook() noexcept;

        // Safe to call repeatedly. The first call starts one background index.
        void WarmCatalogAsync() noexcept;

        void SetEditorOpen(bool open) noexcept;
        [[nodiscard]] bool EditorOpen() const noexcept { return editorOpen_; }
        void PagePrevious(std::uint32_t rows = 1U) noexcept;
        void PageNext(std::uint32_t rows = 1U) noexcept;
        void BackToPacks() noexcept;
        void SetFilter(AnimationBrowserFilter filter) noexcept;
        [[nodiscard]] bool SetPairActorPlayer(std::uint8_t slot) noexcept;
        [[nodiscard]] bool SetPairActorFormId(std::uint8_t slot, std::uint32_t formId) noexcept;
        [[nodiscard]] bool SetPairActorMuse(std::uint8_t slot) noexcept;
        [[nodiscard]] bool SwapPairActors() noexcept;
        [[nodiscard]] bool SelectSlot(std::size_t slot) noexcept;
        [[nodiscard]] bool PlaySelected() noexcept;
        [[nodiscard]] bool Pause() noexcept;
        [[nodiscard]] bool Resume() noexcept;
        void Stop() noexcept;

        void Tick(float dt) noexcept;
        // R45P4W: terminal graph reset is deferred outside the dead session so
        // one complete vanilla Main::Update can consume the released actor/head
        // authority before IdleForceDefaultState mutates the behavior graph.
        void TickDeferredTerminalReset(float dt) noexcept;
        void Release() noexcept;

        [[nodiscard]] AnimationPlayerSnapshot Snapshot() const;
        // Read-only placement authority, including pre-dispatch pair staging.
        [[nodiscard]] bool OwnsPlacement(std::uint32_t id) const noexcept
        {
            if (!id) return false;
            if (ownsPairGraphEvents_ && (pairOwnedFormIds_[0] == id || pairOwnedFormIds_[1] == id)) return true;
            if (pairAlignmentBackup_.valid)
                for (const auto& handle : pairAlignmentBackup_.actors)
                    if (auto actor = handle.get(); actor && actor->GetFormID() == id) return true;
            return false;
        }


        // Called only by the chained hkbClipGenerator::Update vfunc hook.
        [[nodiscard]] float FilterClipTimestep(RE::hkbClipGenerator* clip, const RE::hkbContext& context, float dt) const noexcept;
        void ArmHeadtrackClipDiagnostic(RE::Actor* actor) noexcept;
        void DisarmHeadtrackClipDiagnostic() noexcept;
        void ObserveHeadtrackClip(RE::hkbClipGenerator* clip, const RE::hkbContext& context) noexcept;

    private:
        struct AnimationEntry final
        {
            std::string eventName;
            std::string fileName;
            std::string label;
            std::string pairKey;
            std::uint32_t sourceLine{};
            std::uint32_t nativeIdleFormId{};  // R45P4Y: non-zero => TESIdleForm / AIProcess::PlayIdle
            std::uint8_t pairSlot{};  // 0=solo/unresolved, 1=A1 .. 4=A4
        };

        // R45P4Y: TESDataHandler is main-thread/load-state authority. Copy only
        // immutable form metadata before the background FNIS/OStim index starts;
        // the worker never dereferences a live TESForm.
        struct NativeIdleSeed final
        {
            std::uint32_t formId{};
            std::string sourcePlugin;
            std::string editorId;
            std::string eventName;
            std::string fileName;
            std::string label;
        };

        struct SceneActorOffset final
        {
            float x{};
            float y{};
            float z{};
            float rDegrees{};
        };

        struct PairScene final
        {
            std::string key;
            std::string label;
            std::size_t a1Index{ static_cast<std::size_t>(-1) };
            std::size_t a2Index{ static_cast<std::size_t>(-1) };

            // Canonical OStim scene JSON can describe the pair without relying
            // on FNIS filename heuristics. directEventA1/A2 are already the
            // exact graph events for the authored actor animation indices.
            bool canonicalOStim{};
            std::string sceneId;
            std::string directEventA1;
            std::string directEventA2;
            SceneActorOffset offsetA1{};
            SceneActorOffset offsetA2{};
        };

        struct BrowserRow final
        {
            bool pair{};
            std::size_t itemIndex{};  // animation index when !pair, PairScene index when pair
            std::string label;
        };

        struct PairAlignmentBackup final
        {
            bool valid{};
            bool committed{};
            bool crossCellA2{};
            bool actorsLocked{};
            std::array<RE::ActorHandle, 2> actors{};
            std::array<RE::NiPoint3, 2> positions{};
            std::array<RE::NiPoint3, 2> angles{};
            std::array<RE::NiPoint3, 2> stagedPositions{};
            std::array<float, 2> stagedYaws{};
        };

        struct AnimationPack final
        {
            std::string name;
            std::filesystem::path sourcePath;
            std::vector<AnimationEntry> animations;
            std::vector<BrowserRow> allRows;
            std::vector<BrowserRow> soloRows;
            std::vector<BrowserRow> pairRows;
            std::vector<PairScene> pairScenes;
        };

        [[nodiscard]] RE::Actor* ResolveControlledActor() const noexcept;
        [[nodiscard]] RE::Actor* ResolveBoundActor() const noexcept;
        [[nodiscard]] RE::Actor* ResolvePairActor(std::uint8_t slot) const noexcept;
        [[nodiscard]] RE::Actor* ResolvePairOwnedActor(std::uint8_t slot) const noexcept;
        [[nodiscard]] RE::hkbCharacter* ResolveActorCharacter(RE::Actor* actor) const noexcept;
        [[nodiscard]] bool IsProviderParticipant(RE::Actor* actor) const noexcept;
        [[nodiscard]] AnimationAuthorityDecision AuthorityDecision(RE::Actor* actor) const noexcept;
        [[nodiscard]] bool BindActor(RE::Actor* actor) noexcept;
        void EnsurePairDefaults() noexcept;
        [[nodiscard]] bool SetPairActor(std::uint8_t slot, RE::Actor* actor, const char* source) noexcept;
        [[nodiscard]] bool PairActorsReady() const noexcept;
        [[nodiscard]] PairAnimationAuthorityDecision PairAuthorityDecision(RE::Actor* a1, RE::Actor* a2) const noexcept;
        [[nodiscard]] bool PreparePairActors(const char* reason) noexcept;
        [[nodiscard]] bool PlaySelectedPair() noexcept;
        [[nodiscard]] bool DispatchPair(std::size_t global, const char* source) noexcept;
        void QueuePendingPair(std::size_t global, float delaySeconds, const char* reason) noexcept;
        void CancelPendingPair(const char* reason) noexcept;
        void ReleaseOwnedPair(const char* reason, bool preserveReadyHold = false) noexcept;
        [[nodiscard]] std::int32_t FindStageOnePairGlobal(std::size_t global) const noexcept;
        [[nodiscard]] bool OwnedPairMatchesStageFamily(std::size_t global) const noexcept;
        [[nodiscard]] bool RestorePairReady(const char* reason) noexcept;
        [[nodiscard]] bool StagePairAlignment(std::size_t global, RE::Actor* a1, RE::Actor* a2) noexcept;
        void ReapplyStagedPairAlignment() noexcept;
        void RestorePairAlignment() noexcept;
        void RefreshCatalog(RE::Actor* actor) noexcept;
        void ClearCatalog() noexcept;
        void CaptureNativeIdleSeeds() noexcept;
        void BuildCatalogWorker() noexcept;
        [[nodiscard]] bool CatalogReady() const noexcept;
        void ReleaseOwnedAnimation(const char* reason) noexcept;
        void SetPauseTargets(RE::Actor* a1, RE::Actor* a2 = nullptr) noexcept;
        [[nodiscard]] bool PauseTargetsReady(std::size_t required) const noexcept;
        void ClearPauseTarget() noexcept;
        [[nodiscard]] const AnimationEntry* SelectedAnimation() const noexcept;
        [[nodiscard]] const AnimationEntry* AnimationAt(std::size_t global) const noexcept;
        [[nodiscard]] const PairScene* PairAt(std::size_t global) const noexcept;
        [[nodiscard]] const BrowserRow* RowAt(std::size_t global) const noexcept;
        [[nodiscard]] std::size_t RowCount(const AnimationPack& pack) const noexcept;
        [[nodiscard]] std::size_t FilteredPackCount() const noexcept;
        [[nodiscard]] std::size_t FilteredPackIndex(std::size_t visibleIndex) const noexcept;
        [[nodiscard]] bool DispatchAnimation(std::size_t global, RE::Actor* actor, const char* source) noexcept;
        void QueuePendingPlay(std::size_t global, float delaySeconds, const char* reason) noexcept;
        void CancelPendingPlay(const char* reason) noexcept;
        [[nodiscard]] std::string SelectedLabel() const;
        [[nodiscard]] static std::string ActorLabel(RE::Actor* actor);
        void Bump(std::string status);
        void Touch() noexcept;

        bool editorOpen_{};
        bool providerLocked_{};
        AnimationPlayerRunState runState_{ AnimationPlayerRunState::Idle };
        AnimationCatalogView catalogView_{ AnimationCatalogView::Packs };
        AnimationBrowserFilter filter_{ AnimationBrowserFilter::All };

        RE::ActorHandle actorHandle_{};
        std::uint32_t actorFormId_{};
        std::string actorLabel_{ "None" };

        // Pair actor slots are independent from global Muse after their initial
        // defaults are seeded. A1 defaults to Player; A2 defaults to current Muse
        // when that Muse is distinct from Player.
        std::array<RE::ActorHandle, 2> pairActorHandles_{};
        std::array<std::uint32_t, 2> pairActorFormIds_{};
        std::array<std::string, 2> pairActorLabels_{ "None", "None" };
        bool pairDefaultsSeeded_{};

        // Published once by BuildCatalogWorker and then immutable.
        std::vector<AnimationPack> packs_{};
        std::vector<NativeIdleSeed> nativeIdleSeeds_{};
        std::size_t currentPack_{ static_cast<std::size_t>(-1) };
        // HF7A-HF1: page_ is a one-row scroll offset, never a page number.
        // Preserve the pack-list scroll position while browsing one pack.
        std::uint32_t page_{};
        std::uint32_t packScrollOffset_{};
        std::int32_t selectedGlobal_{ -1 };

        std::atomic<AnimationCatalogBuildState> catalogBuildState_{ AnimationCatalogBuildState::NotStarted };
        std::atomic<std::uint32_t> indexedLists_{};
        std::atomic<std::uint32_t> indexedAnimations_{};
        std::atomic<std::uint32_t> catalogPackCount_{};
        std::atomic<std::uint32_t> catalogAnimationCount_{};
        std::atomic<std::uint32_t> pairGroupCount_{};
        std::atomic<std::uint32_t> pairMemberCount_{};
        std::jthread catalogWorker_{};

        bool ownsGraphEvent_{};
        std::uint32_t ownedNativeIdleFormId_{};  // R45P4Y, 0 for FNIS/OStim graph events
        // R45P4V: preserve the actor's weapon/readied branch before Cinema
        // jumps into an arbitrary idle graph state. Replacement previews keep
        // the original baseline; only a final authority release reconciles it.
        bool weaponBaselineCaptured_{};
        RE::WEAPON_STATE weaponBaselineState_{ RE::WEAPON_STATE::kSheathed };

        // R45P4W final solo release transaction. SESSION_RELEASE must not reset
        // the behavior graph in the same frame that ActorControl/Pose/Face hand
        // their scene-graph authority back to Skyrim/FSMP.
        bool terminalResetPending_{};
        RE::ActorHandle terminalResetHandle_{};
        std::uint32_t terminalResetFormId_{};
        float terminalResetDelaySeconds_{};
        std::uint8_t terminalResetFrames_{};
        std::uint8_t terminalResetAttempts_{};
        bool terminalWeaponReconcile_{};
        RE::WEAPON_STATE terminalWeaponBaselineState_{ RE::WEAPON_STATE::kSheathed };

        bool ownsPairGraphEvents_{};
        std::array<RE::ActorHandle, 2> pairOwnedHandles_{};
        std::array<std::uint32_t, 2> pairOwnedFormIds_{};
        std::array<std::string, 2> pairOwnedEvents_{};
        std::string pairOwnedStageFamily_{};
        std::uint32_t pairOwnedStage_{};
        PairAlignmentBackup pairAlignmentBackup_{};
        bool pairAlignmentApplied_{};

        // HF7A-HF1 one-click replacement: after releasing a Cinema-owned graph
        // event, Skyrim can reject the next event in the same graph update.
        // Queue one bounded retry transaction so the user never has to click
        // the same row twice. No foreign/provider graph is ever reset.
        std::int32_t pendingPlayGlobal_{ -1 };
        float pendingPlayDelaySeconds_{};
        std::uint8_t pendingPlayAttempts_{};
        std::int32_t pendingPairGlobal_{ -1 };
        // For inferred FNIS stage rows (S2+), enter the matching S1 graph
        // state first, then advance to the requested row without releasing
        // the selected pair or resetting the graph between stages.
        std::int32_t pendingPairFinalGlobal_{ -1 };
        float pendingPairDelaySeconds_{};
        std::uint8_t pendingPairAttempts_{};
        std::uint8_t pendingPairSettleFrames_{};
        bool pendingPairStaged_{};
        bool pendingPairAligned_{};
        std::string ownedEvent_{};
        std::string currentLabel_{ "None" };

        // One chained pause hook, up to four Cinema-owned graph characters.
        // HF7B uses two for PAIR and one for SOLO; spare lanes keep arity growth
        // append-only without another hook redesign.
        std::array<std::atomic<RE::hkbCharacter*>, 4> pauseCharacters_{};
        std::atomic_bool pauseRequested_{ false };

        // R34 read-only headtrack A/B telemetry. The controlled hkbCharacter is
        // cached on the main thread; the clip hook only compares pointers and
        // records unique animationName values. No graph/pose mutation occurs here.
        std::atomic<RE::hkbCharacter*> headDiagCharacter_{ nullptr };
        std::atomic<std::uint32_t> headDiagActorFormId_{ 0U };
        std::atomic<std::uint32_t> headDiagClipBudget_{ 0U };
        std::array<std::atomic<std::uint64_t>, 64> headDiagClipHashes_{};

        std::string status_{ "IDLE" };
        std::atomic<std::uint64_t> revision_{};
    };
}
