#pragma once

#include "Skyrim/ActorSpeechBridge.h"
#include "Skyrim/SilentSpeechBridge.h"
#include "Skyrim/PlayerVoiceBridge.h"
#include "Control/DialoguePlayerPolicy.h"
#include <atomic>
#include <array>
#include <chrono>
#include <string>
#include <unordered_set>
#include <vector>

namespace Cinema::Control
{
    using DialogueMode = SilentDialoguePolicy::Mode;

    struct DialoguePlayerSnapshot final
    {
        static constexpr std::size_t kRows = 20;
        bool editorOpen{}, indexing{}, loading{}, playing{}, canPlay{};
        static constexpr std::size_t kVoiceRows = 6;
        bool voicePickerOpen{};
        std::uint32_t voiceOffset{}, voiceCount{}, voiceTotal{};
        std::uint64_t voiceKey{};
        std::array<std::uint64_t, kVoiceRows> voiceKeys{};
        std::array<std::string, kVoiceRows> voiceLabels{};
        std::string voiceInstallation, voiceName{"Silent (no audio)"};
        DialogueMode mode{DialogueMode::Voice};
        std::string manualText;
        std::uint32_t actor{}, generation{}, scanned{}, total{}, page{};
        std::uint64_t selectedKey{}, revision{};
        std::int32_t selectedSlot{ -1 };
        std::uint32_t count{}, viewportRows{ kRows };
        std::array<std::uint64_t, kRows> keys{};
        std::array<std::string, kRows> labels{};
        std::string actorLabel{ "None" }, source{ "ALL PLUGINS" }, text{ "Select a line" }, status{ "IDLE" };
    };

    class DialoguePlayerRuntime final
    {
    public:
        static DialoguePlayerRuntime& GetSingleton() noexcept;
        void Tick(bool session, bool provider, bool worldPaused) noexcept;
        void SetEditorOpen(bool open) noexcept;
        [[nodiscard]] bool EditorOpen() const noexcept { return editorOpen_; }
        void Refresh() noexcept;
        void SetMode(std::uint64_t mode, std::uint64_t identity) noexcept;
        void ToggleVoicePicker(std::uint64_t identity) noexcept;
        void SelectVoice(std::uint64_t key, std::uint64_t identity) noexcept;
        // UI stages a bounded value only; the command consumer owns playback.
        [[nodiscard]] std::uint64_t StageText(std::string text, std::uint64_t identity) { return textInbox_.Stage(std::move(text), identity); }
        [[nodiscard]] bool PlayText(std::uint64_t token, std::uint64_t identity) noexcept;
        void CycleSource(bool next) noexcept;
        void Scroll(bool next, std::uint32_t rows = 1) noexcept;
        void SetViewportRows(std::uint32_t rows, std::uint64_t identity) noexcept;
        [[nodiscard]] bool Select(std::uint64_t key, std::uint64_t identity) noexcept;
        [[nodiscard]] bool Play(std::uint64_t key, std::uint64_t identity) noexcept;
        void Stop(const char* reason = "STOP") noexcept;
        void Release() noexcept;
        // SKSE notifications only set a flag; catalog/voice mutation stays on
        // the existing main-thread SyncActor/terminal path, including idle.
        void InvalidateCatalogCache() noexcept { cacheResetPending_.store(true, std::memory_order_release); }
        [[nodiscard]] DialoguePlayerSnapshot Snapshot() const;
        [[nodiscard]] std::uint32_t OwnedLeaseCount() const noexcept { return (voice_.prepared || voice_.started ? 1U : 0U) + (silent_.active ? 1U : 0U) + (playerVoice_.active ? 1U : 0U); }
    private:
        struct Entry final { Skyrim::ActorSpeechLine line; std::size_t source{}; };
        struct Catalog final
        {
            bool initialized{}, indexing{}, complete{};
            std::uint32_t scanned{};
            std::size_t topicCursor{}, infoCursor{}, source{}, page{}, textBytes{}, sourceBytes{};
            std::uint64_t selected{};
            std::vector<Entry> entries;
            std::vector<std::size_t> visible;
            std::vector<std::string> sources{ "ALL PLUGINS" };
            std::unordered_set<RE::FormID> seen;
            [[nodiscard]] std::size_t Bytes() const noexcept;
        };
        using Clock = std::chrono::steady_clock;
        [[nodiscard]] RE::Actor* SyncActor() noexcept;
        void ClearCatalog() noexcept;
        void RememberCatalog() noexcept;
        void ApplyCatalogReset() noexcept;
        [[nodiscard]] static DialoguePolicy::CatalogKey CatalogIdentity(RE::Actor* actor) noexcept;
        void Scan(RE::Actor* actor);
        void ScanPlayer();
        [[nodiscard]] Catalog& CurrentCatalog() noexcept { return mode_ == DialogueMode::PlayerLines ? playerCatalog_ : catalog_; }
        [[nodiscard]] const Catalog& CurrentCatalog() const noexcept { return mode_ == DialogueMode::PlayerLines ? playerCatalog_ : catalog_; }
        [[nodiscard]] bool PlaySilent(std::string text, const char* source) noexcept;
        void PreparePlayerCatalog() noexcept;
        void EnsureVoicePacks();
        [[nodiscard]] bool PlayPlayerLine(const Entry& entry) noexcept;
        [[nodiscard]] const PlayerVoicePolicy::Pack* SelectedVoice() const noexcept;
        void Refilter();
        [[nodiscard]] bool RequestCurrent(std::uint64_t identity) noexcept;
        [[nodiscard]] static std::uint64_t Key(const Entry& entry) noexcept;
        void Status(std::string value);
        bool editorOpen_{}, session_{}, provider_{}, worldPaused_{};
        std::uint32_t actor_{}, generation_{ 1 };
        Catalog catalog_;
        Catalog playerCatalog_;
        DialogueMode mode_{DialogueMode::Voice};
        SilentDialoguePolicy::TextInbox textInbox_;
        std::string manualText_;
        Skyrim::SilentSpeechLease silent_;
        Clock::time_point silentStartedAt_{};
        Skyrim::PlayerVoiceCatalog voicePacks_;
        Skyrim::PlayerVoiceLease playerVoice_;
        SilentDialoguePolicy::Plan pendingVoicePlan_;
        Clock::time_point playerVoiceDeadline_{}, playerVoiceStartedAt_{};
        std::uint64_t selectedVoiceKey_{};
        std::size_t voiceOffset_{};
        std::uint32_t voiceViewportRows_{DialoguePlayerSnapshot::kVoiceRows};
        bool voiceChoiceInitialized_{}, voicePickerOpen_{}, silentAudioMissing_{};
        DialoguePolicy::CatalogKey catalogKey_;
        DialoguePolicy::CatalogCache<Catalog> catalogCache_;
        std::atomic_bool cacheResetPending_{};
        std::uint32_t viewportRows_{ DialoguePlayerSnapshot::kRows };
        std::uint64_t revision_{};
        std::string actorLabel_{ "None" }, status_{ "IDLE" };
        Skyrim::ActorSpeechLease voice_;
        Skyrim::ActorSpeechLine playingLine_;
        Clock::time_point deadline_{}, startedAt_{};
    };
}
