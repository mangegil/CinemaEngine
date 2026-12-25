#pragma once

#include "RE/Skyrim.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Cinema::Control
{
    enum class WorldAudioCategory : std::uint8_t
    {
        Bgm = 0,
        Ambience,
        Sfx,
        VocalFx,
        Count
    };

    struct WorldAudioUiSnapshot final
    {
        static constexpr std::size_t kVisibleRows = 5;

        bool sessionActive{};
        bool catalogReady{};
        bool manuallyPaused{};
        bool worldPaused{};
        bool effectivelyPaused{};
        bool nativeMusicMuted{};
        bool nativeMusicPauseOwned{};
        WorldAudioCategory category{ WorldAudioCategory::Bgm };
        std::uint32_t sourceIndex{};
        std::uint32_t sourceCount{ 1 };
        std::uint32_t totalFiltered{};
        std::uint32_t scrollStart{};
        std::int32_t selectedVisibleSlot{ -1 };
        std::uint32_t visibleCount{};
        std::int32_t masterPercent{ 85 };
        std::uint32_t ambienceActiveCount{};
        std::uint32_t sfxActiveCount{};
        std::array<std::string, kVisibleRows> rowLabels{};
        std::array<bool, kVisibleRows> rowPlayable{};
        std::string sourceLabel{ "ALL PLUGINS" };
        std::string selectedInfo{ "Select an audio entry" };
        std::string activeBgm{ "None" };
        std::string preview{ "None" };
        std::string status{ "AUDIO READY" };
        std::uint64_t revision{};
    };

    class WorldAudioRuntime final
    {
    public:
        static WorldAudioRuntime& GetSingleton() noexcept;

        void BeginSession() noexcept;
        void Release() noexcept;
        void Tick(bool worldPaused) noexcept;

        void SetCategory(WorldAudioCategory category) noexcept;
        void CycleSource(bool forward) noexcept;
        void Scroll(bool down, std::uint32_t rows = 1) noexcept;
        void SelectVisibleSlot(std::uint32_t slot) noexcept;
        void PreviewSelected() noexcept;
        void StopPreviewOnly() noexcept;
        void ActivateSelected() noexcept;
        void StopCurrentCategory() noexcept;
        void ToggleManualPause() noexcept;
        void AdjustMasterVolume(bool increase) noexcept;
        void ToggleNativeMusic() noexcept;

        [[nodiscard]] WorldAudioUiSnapshot Snapshot() const;

    private:
        enum class EntryKind : std::uint8_t
        {
            SoundDescriptor = 0,
            MusicSingle,
            MusicPalette,
            MusicSilent
        };

        struct CatalogEntry final
        {
            RE::FormID formId{};
            RE::FormID localFormId{};
            EntryKind kind{ EntryKind::SoundDescriptor };
            WorldAudioCategory category{ WorldAudioCategory::Sfx };
            std::string plugin;
            std::string label;
            std::string nativeCategory;
            std::uint32_t variants{};
            bool spatial{};
            bool looping{};
            bool playable{};
            bool browserVisible{ true };
            std::string unavailableReason;
        };

        struct SoundSlot final
        {
            RE::BSSoundHandle handle{};
            RE::FormID sourceFormId{};
            WorldAudioCategory category{ WorldAudioCategory::Sfx };
            float gain{ 1.0F };
            bool occupied{};
            bool pausedByRuntime{};
        };

        void EnsureCatalog() noexcept;
        void BuildCatalog() noexcept;
        void RebuildCategorySources() noexcept;
        void RebuildFilter() noexcept;
        void MarkUnavailable(CatalogEntry& entry, std::string reason) noexcept;
        void StopPreview(std::uint16_t fadeMs = 80) noexcept;
        void StopBgm(std::uint16_t fadeMs = 600) noexcept;
        void StopAmbience(std::uint16_t fadeMs = 400) noexcept;
        void StopTransient(WorldAudioCategory category) noexcept;
        void ApplyPauseState() noexcept;
        void ApplyVolumes() noexcept;
        void EnforceNativeMusicMute() noexcept;
        void RestoreNativeMusic() noexcept;
        void Bump(std::string status) noexcept;

        [[nodiscard]] const CatalogEntry* SelectedEntry() const noexcept;
        [[nodiscard]] CatalogEntry* SelectedEntry() noexcept;
        [[nodiscard]] bool BuildHandle(const CatalogEntry& entry, RE::BSSoundHandle& out) noexcept;
        [[nodiscard]] static WorldAudioCategory ClassifySound(const RE::BGSSoundDescriptorForm& form) noexcept;
        [[nodiscard]] static std::string MakeEntryLabel(const RE::TESForm& form, std::string_view prefix);
        [[nodiscard]] static std::string SourcePlugin(const RE::TESForm& form);
        [[nodiscard]] static std::string NativeCategoryLabel(const RE::BGSSoundDescriptorForm& form);
        [[nodiscard]] static const char* CategoryName(WorldAudioCategory category) noexcept;
        [[nodiscard]] static const char* KindName(EntryKind kind) noexcept;
        [[nodiscard]] std::string SelectedInfoText(const CatalogEntry& entry) const;

        bool sessionActive_{};
        bool catalogReady_{};
        bool manuallyPaused_{};
        bool worldPaused_{};
        bool effectivePaused_{};
        bool nativeMusicMuted_{};
        bool nativeMusicPauseOwned_{};
        RE::BSIMusicType* nativeMusicPausedType_{};
        WorldAudioCategory category_{ WorldAudioCategory::Bgm };
        std::uint32_t sourceIndex_{};
        std::uint32_t scrollStart_{};
        std::int32_t selectedFilteredIndex_{ -1 };
        std::int32_t masterPercent_{ 85 };
        std::uint64_t revision_{};
        std::string status_{ "AUDIO READY" };
        std::string activeBgm_{ "None" };
        std::string previewLabel_{ "None" };

        std::vector<CatalogEntry> catalog_{};
        std::vector<std::string> sources_{ "ALL PLUGINS" };
        std::vector<std::string> categorySources_{ "ALL PLUGINS" };
        std::vector<std::size_t> filtered_{};

        RE::BSSoundHandle previewHandle_{};
        std::array<RE::BSSoundHandle, 2> bgmDecks_{};
        std::array<bool, 2> bgmDeckOccupied_{};
        std::uint32_t activeBgmDeck_{};
        std::array<SoundSlot, 4> ambience_{};
        std::array<SoundSlot, 16> transient_{};
        std::uint32_t transientRecycle_{};
    };
}
