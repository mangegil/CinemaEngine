#include "Control/WorldAudioRuntime.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <initializer_list>
#include <string_view>

namespace Cinema::Control
{
    namespace
    {
        constexpr std::uint16_t kPreviewFadeMs = 80;
        constexpr std::uint16_t kBgmCrossfadeMs = 1200;
        constexpr std::uint16_t kAmbienceFadeMs = 500;
        constexpr std::uint32_t kSoundBuildFlags = 0x1A;
        constexpr std::uint32_t kMusicBuildPriority = 0;

        std::string Lower(std::string value)
        {
            std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return value;
        }

        bool ContainsAny(const std::string& value, std::initializer_list<std::string_view> needles)
        {
            for (const auto needle : needles) {
                if (value.find(needle) != std::string::npos) return true;
            }
            return false;
        }

        void StopHandle(RE::BSSoundHandle& handle, std::uint16_t fadeMs) noexcept
        {
            if (!handle.IsValid()) return;
            if (fadeMs > 0 && handle.IsPlaying()) {
                (void)handle.FadeOutAndRelease(fadeMs);
            } else {
                (void)handle.Stop();
            }
        }

        bool PrimeSpatialHandleAtPlayer(RE::BSSoundHandle& handle, bool spatial) noexcept
        {
            if (!spatial) return true;
            auto* player = RE::PlayerCharacter::GetSingleton();
            return player && handle.SetPosition(player->GetPosition());
        }

        std::string HexLocal(RE::FormID id)
        {
            char buffer[16]{};
            std::snprintf(buffer, sizeof(buffer), "%06X", id & 0x00FFFFFFU);
            return buffer;
        }
    }

    WorldAudioRuntime& WorldAudioRuntime::GetSingleton() noexcept
    {
        static WorldAudioRuntime singleton;
        return singleton;
    }

    const char* WorldAudioRuntime::CategoryName(WorldAudioCategory category) noexcept
    {
        switch (category) {
        case WorldAudioCategory::Bgm: return "BGM";
        case WorldAudioCategory::Ambience: return "AMBIENCE";
        case WorldAudioCategory::Sfx: return "SFX";
        case WorldAudioCategory::VocalFx: return "VOCAL FX";
        default: return "AUDIO";
        }
    }

    const char* WorldAudioRuntime::KindName(EntryKind kind) noexcept
    {
        switch (kind) {
        case EntryKind::SoundDescriptor: return "SNDR";
        case EntryKind::MusicSingle: return "MUST / SINGLE";
        case EntryKind::MusicPalette: return "MUST / PALETTE";
        case EntryKind::MusicSilent: return "MUST / SILENT";
        default: return "AUDIO";
        }
    }

    std::string WorldAudioRuntime::SourcePlugin(const RE::TESForm& form)
    {
        if (auto* file = form.GetFile(0)) {
            const auto name = file->GetFilename();
            if (!name.empty()) return std::string(name);
        }
        return "Runtime";
    }

    std::string WorldAudioRuntime::MakeEntryLabel(const RE::TESForm& form, std::string_view prefix)
    {
        if (const auto* editorId = form.GetFormEditorID(); editorId && *editorId) return editorId;
        std::string out(prefix);
        out += " ";
        out += SourcePlugin(form);
        out += ":";
        if (form.GetFile(0)) out += HexLocal(form.GetLocalFormID());
        else out += HexLocal(form.GetFormID());
        return out;
    }

    std::string WorldAudioRuntime::NativeCategoryLabel(const RE::BGSSoundDescriptorForm& form)
    {
        if (!form.soundDescriptor || !form.soundDescriptor->category) return "Uncategorized";
        auto* category = form.soundDescriptor->category;
        if (const auto* editorId = category->GetFormEditorID(); editorId && *editorId) return editorId;
        if (const auto* name = category->GetName(); name && *name) return name;
        return "Uncategorized";
    }

    WorldAudioCategory WorldAudioRuntime::ClassifySound(const RE::BGSSoundDescriptorForm& form) noexcept
    {
        std::string text;
        if (const auto* editorId = form.GetFormEditorID(); editorId) text += editorId;
        text += " ";
        text += NativeCategoryLabel(form);
        text = Lower(std::move(text));

        if (ContainsAny(text, { "ambient", "audiocategoryamb", " ambr", "amb_", "amb-", "ambience" })) {
            return WorldAudioCategory::Ambience;
        }
        if (ContainsAny(text, { "audiocategoryvoc", " vocal", "shout" })) {
            return WorldAudioCategory::VocalFx;
        }
        return WorldAudioCategory::Sfx;
    }

    void WorldAudioRuntime::BeginSession() noexcept
    {
        // Keep Cinema/OStim session start cold: the catalog is built only when
        // the user opens/uses WORLD > AUDIO for the first time. Subsequent
        // sessions reuse the immutable loaded-form index until process exit.
        // A stale lease should never survive a lifecycle re-entry.
        if (nativeMusicMuted_ || nativeMusicPauseOwned_) RestoreNativeMusic();
        sessionActive_ = true;
        manuallyPaused_ = false;
        worldPaused_ = false;
        effectivePaused_ = false;
        category_ = WorldAudioCategory::Bgm;
        sourceIndex_ = 0;
        scrollStart_ = 0;
        selectedFilteredIndex_ = -1;
        categorySources_.clear();
        categorySources_.push_back("ALL PLUGINS");
        // R43: even a warm catalog stays off the provider/scene-start hot path.
        // Filtering happens only when WORLD > AUDIO is actually opened/used.
        filtered_.clear();
        status_ = catalogReady_ ? "CATALOG READY / OPEN AUDIO TO FILTER" : "AUDIO READY / OPEN TO INDEX";
        nativeMusicMuted_ = false;
        nativeMusicPauseOwned_ = false;
        nativeMusicPausedType_ = nullptr;
        ++revision_;
        spdlog::info(
            "M1_WORLD_AUDIO state=SESSION_BEGIN catalog={} sources={} category=BGM filterBuild=ON_AUDIO_OPEN nativeMusicMuted=0 previewBus=ISOLATED sceneBus=PERSISTENT_R43",
            catalog_.size(), sources_.size());
    }

    void WorldAudioRuntime::Release() noexcept
    {
        StopPreview(0);
        StopBgm(0);
        StopAmbience(0);
        StopTransient(WorldAudioCategory::Sfx);
        StopTransient(WorldAudioCategory::VocalFx);
        RestoreNativeMusic();
        sessionActive_ = false;
        manuallyPaused_ = false;
        worldPaused_ = false;
        effectivePaused_ = false;
        selectedFilteredIndex_ = -1;
        activeBgm_ = "None";
        previewLabel_ = "None";
        status_ = "AUDIO RELEASED";
        ++revision_;
        spdlog::info("M1_WORLD_AUDIO state=SESSION_END handles=RELEASED nativeMusicRestored=1 cameraHostMutation=0");
    }

    void WorldAudioRuntime::EnsureCatalog() noexcept
    {
        if (!catalogReady_) BuildCatalog();
    }

    void WorldAudioRuntime::BuildCatalog() noexcept
    {
        catalog_.clear();
        sources_.clear();
        sources_.push_back("ALL PLUGINS");

        auto* data = RE::TESDataHandler::GetSingleton();
        if (!data) {
            status_ = "AUDIO CATALOG FAILED";
            spdlog::error("M1_WORLD_AUDIO catalog=FAILED reason=NO_DATA_HANDLER");
            return;
        }

        const auto addSource = [&](const std::string& source) {
            if (std::find(sources_.begin() + 1, sources_.end(), source) == sources_.end()) sources_.push_back(source);
        };

        std::uint32_t sndrCount = 0;
        std::uint32_t musicSingle = 0;
        std::uint32_t musicPalette = 0;
        std::uint32_t musicSilent = 0;

        for (auto* form : data->GetFormArray<RE::BGSSoundDescriptorForm>()) {
            if (!form || !form->soundDescriptor) continue;
            CatalogEntry entry{};
            entry.formId = form->GetFormID();
            entry.localFormId = form->GetFile(0) ? form->GetLocalFormID() : form->GetFormID();
            entry.kind = EntryKind::SoundDescriptor;
            entry.category = ClassifySound(*form);
            entry.plugin = SourcePlugin(*form);
            entry.label = MakeEntryLabel(*form, "SNDR");
            entry.nativeCategory = NativeCategoryLabel(*form);
            entry.playable = true;
            entry.browserVisible = true;

            if (auto* standard = skyrim_cast<RE::BGSStandardSoundDef*>(form->soundDescriptor)) {
                entry.variants = static_cast<std::uint32_t>(standard->soundFiles.size());
                entry.spatial = standard->outputModel && standard->outputModel->DoGetAttenuatesWithDistance();
                const auto loop = static_cast<RE::BGSStandardSoundDef::LengthCharacteristics::Looping>(
                    standard->lengthCharacteristics.looping.get());
                entry.looping = loop != RE::BGSStandardSoundDef::LengthCharacteristics::Looping::kNone;
                if (standard->soundFiles.empty()) {
                    entry.playable = false;
                    entry.browserVisible = false;
                    entry.unavailableReason = "NO AUDIO ASSET";
                }
            }
            addSource(entry.plugin);
            catalog_.push_back(std::move(entry));
            ++sndrCount;
        }

        for (auto* form : data->GetFormArray<RE::BGSMusicTrackFormWrapper>()) {
            if (!form || !form->track) continue;
            CatalogEntry entry{};
            entry.formId = form->GetFormID();
            entry.localFormId = form->GetFile(0) ? form->GetLocalFormID() : form->GetFormID();
            entry.category = WorldAudioCategory::Bgm;
            entry.plugin = SourcePlugin(*form);
            entry.label = MakeEntryLabel(*form, "MUST");
            entry.nativeCategory = "Music Track";
            entry.variants = 1;
            entry.spatial = false;

            switch (form->track->GetType()) {
            case RE::BSIMusicTrack::TrackType::kSingleTrack:
                entry.kind = EntryKind::MusicSingle;
                entry.playable = skyrim_cast<RE::BGSMusicSingleTrack*>(form->track) != nullptr;
                entry.browserVisible = entry.playable;
                if (!entry.playable) entry.unavailableReason = "SINGLE TRACK CAST FAILED";
                if (auto* single = skyrim_cast<RE::BGSMusicSingleTrack*>(form->track)) entry.looping = single->loopData != nullptr;
                ++musicSingle;
                break;
            case RE::BSIMusicTrack::TrackType::kPalette:
                // A MUST palette is a native composite/container, not one direct audio asset.
                // Keep it indexed for diagnostics/future advanced playback, but do not present
                // it as a dead yellow row in the normal authoring browser.
                entry.kind = EntryKind::MusicPalette;
                entry.playable = false;
                entry.browserVisible = false;
                entry.unavailableReason = "NATIVE PALETTE / COMPOSITE";
                ++musicPalette;
                break;
            case RE::BSIMusicTrack::TrackType::kSilentTrack:
            default:
                // Silent tracks are timing/control records and intentionally have no audible file.
                entry.kind = EntryKind::MusicSilent;
                entry.playable = false;
                entry.browserVisible = false;
                entry.unavailableReason = "SILENT CONTROL TRACK";
                ++musicSilent;
                break;
            }

            addSource(entry.plugin);
            catalog_.push_back(std::move(entry));
        }

        std::stable_sort(catalog_.begin(), catalog_.end(), [](const CatalogEntry& lhs, const CatalogEntry& rhs) {
            if (lhs.category != rhs.category) return lhs.category < rhs.category;
            if (lhs.plugin != rhs.plugin) return lhs.plugin < rhs.plugin;
            return lhs.label < rhs.label;
        });

        catalogReady_ = true;
        status_ = "CATALOG READY";
        RebuildCategorySources();
        RebuildFilter();
        ++revision_;
        spdlog::info(
            "M1_WORLD_AUDIO catalog=READY total={} sndr={} mustSingle={} mustPaletteHidden={} mustSilentHidden={} sources={} categoryAwareSources=1 registeredFormsOnly=1 rawAssetScan=0",
            catalog_.size(), sndrCount, musicSingle, musicPalette, musicSilent, sources_.size() > 0 ? sources_.size() - 1 : 0);
    }

    void WorldAudioRuntime::RebuildCategorySources() noexcept
    {
        categorySources_.clear();
        categorySources_.push_back("ALL PLUGINS");
        for (const auto& entry : catalog_) {
            if (entry.category != category_ || !entry.browserVisible) continue;
            if (std::find(categorySources_.begin() + 1, categorySources_.end(), entry.plugin) == categorySources_.end()) {
                categorySources_.push_back(entry.plugin);
            }
        }
        if (categorySources_.size() > 2) {
            std::sort(categorySources_.begin() + 1, categorySources_.end());
        }
        if (sourceIndex_ >= categorySources_.size()) sourceIndex_ = 0;
    }

    void WorldAudioRuntime::RebuildFilter() noexcept
    {
        filtered_.clear();
        const std::string source = sourceIndex_ < categorySources_.size() ? categorySources_[sourceIndex_] : "ALL PLUGINS";
        for (std::size_t i = 0; i < catalog_.size(); ++i) {
            const auto& entry = catalog_[i];
            if (entry.category != category_ || !entry.browserVisible) continue;
            if (sourceIndex_ != 0 && entry.plugin != source) continue;
            filtered_.push_back(i);
        }
        if (scrollStart_ >= filtered_.size()) scrollStart_ = filtered_.empty() ? 0U : static_cast<std::uint32_t>(filtered_.size() - 1);
        if (selectedFilteredIndex_ < 0 || static_cast<std::size_t>(selectedFilteredIndex_) >= filtered_.size()) selectedFilteredIndex_ = -1;
    }

    void WorldAudioRuntime::SetCategory(WorldAudioCategory category) noexcept
    {
        if (category >= WorldAudioCategory::Count) return;
        EnsureCatalog();
        category_ = category;
        sourceIndex_ = 0;
        scrollStart_ = 0;
        selectedFilteredIndex_ = -1;
        RebuildCategorySources();
        RebuildFilter();
        Bump(std::string(CategoryName(category_)) + " BROWSER");
    }

    void WorldAudioRuntime::CycleSource(bool forward) noexcept
    {
        EnsureCatalog();
        if (categorySources_.empty()) RebuildCategorySources();
        if (categorySources_.empty()) return;
        if (forward) sourceIndex_ = (sourceIndex_ + 1U) % static_cast<std::uint32_t>(categorySources_.size());
        else sourceIndex_ = sourceIndex_ == 0 ? static_cast<std::uint32_t>(categorySources_.size() - 1) : sourceIndex_ - 1U;
        scrollStart_ = 0;
        selectedFilteredIndex_ = -1;
        RebuildFilter();
        Bump("AUDIO SOURCE");
    }

    void WorldAudioRuntime::Scroll(bool down, std::uint32_t rows) noexcept
    {
        EnsureCatalog();
        if (filtered_.empty()) return;
        constexpr std::uint32_t visible = static_cast<std::uint32_t>(WorldAudioUiSnapshot::kVisibleRows);
        const auto maxStart = filtered_.size() > visible ? static_cast<std::uint32_t>(filtered_.size() - visible) : 0U;
        rows = std::clamp(rows, 1U, 12U);
        if (down) {
            scrollStart_ = std::min(maxStart, scrollStart_ + rows);
        } else {
            scrollStart_ = rows >= scrollStart_ ? 0U : scrollStart_ - rows;
        }
        ++revision_;
    }

    void WorldAudioRuntime::SelectVisibleSlot(std::uint32_t slot) noexcept
    {
        EnsureCatalog();
        if (slot >= WorldAudioUiSnapshot::kVisibleRows) return;
        const auto index = static_cast<std::size_t>(scrollStart_) + slot;
        if (index >= filtered_.size()) return;
        selectedFilteredIndex_ = static_cast<std::int32_t>(index);
        Bump("AUDIO SELECTED");
    }

    const WorldAudioRuntime::CatalogEntry* WorldAudioRuntime::SelectedEntry() const noexcept
    {
        if (selectedFilteredIndex_ < 0 || static_cast<std::size_t>(selectedFilteredIndex_) >= filtered_.size()) return nullptr;
        const auto catalogIndex = filtered_[static_cast<std::size_t>(selectedFilteredIndex_)];
        return catalogIndex < catalog_.size() ? &catalog_[catalogIndex] : nullptr;
    }

    WorldAudioRuntime::CatalogEntry* WorldAudioRuntime::SelectedEntry() noexcept
    {
        return const_cast<CatalogEntry*>(static_cast<const WorldAudioRuntime*>(this)->SelectedEntry());
    }

    bool WorldAudioRuntime::BuildHandle(const CatalogEntry& entry, RE::BSSoundHandle& out) noexcept
    {
        auto* audio = RE::BSAudioManager::GetSingleton();
        if (!audio || !entry.playable) return false;

        if (entry.kind == EntryKind::SoundDescriptor) {
            auto* form = RE::TESForm::LookupByID<RE::BGSSoundDescriptorForm>(entry.formId);
            if (!form || !form->soundDescriptor) return false;

            // Keep registered SNDR playback inside Skyrim's descriptor contract. R43B
            // attempted to bypass a rejected/conditioned descriptor by replaying one of
            // its raw ANAM files and re-applying the output model. Runtime crash evidence
            // from the audio worker rejected that path: a raw file is not a safe semantic
            // substitute for every SNDR. Fail closed here until a dedicated raw-audio
            // authoring path owns codec/output/spatial state independently.
            if (audio->BuildSoundDataFromDescriptor(out, form->soundDescriptor, kSoundBuildFlags) && out.IsValid()) {
                return true;
            }
            out = {};
            spdlog::warn(
                "M1_WORLD_AUDIO descriptorBuild=REJECTED form={:08X} label='{}' fallback=DISABLED_R43C reason=AUDIO_THREAD_SAFETY",
                entry.formId, entry.label);
            return false;
        }
        if (entry.kind == EntryKind::MusicSingle) {
            auto* wrapper = RE::TESForm::LookupByID<RE::BGSMusicTrackFormWrapper>(entry.formId);
            if (!wrapper || !wrapper->track) return false;
            auto* single = skyrim_cast<RE::BGSMusicSingleTrack*>(wrapper->track);
            if (!single) return false;
            audio->BuildSoundDataFromFile(out, single->trackID, kSoundBuildFlags, kMusicBuildPriority);
            return out.IsValid();
        }
        return false;
    }

    void WorldAudioRuntime::StopPreview(std::uint16_t fadeMs) noexcept
    {
        StopHandle(previewHandle_, fadeMs);
        previewHandle_ = {};
        previewLabel_ = "None";
    }

    void WorldAudioRuntime::PreviewSelected() noexcept
    {
        if (!sessionActive_) return;
        auto* entry = SelectedEntry();
        if (!entry) { Bump("SELECT AUDIO FIRST"); return; }
        if (!entry->playable) { Bump(entry->unavailableReason.empty() ? "ENTRY UNAVAILABLE" : entry->unavailableReason); return; }

        StopPreview(kPreviewFadeMs);
        if (!BuildHandle(*entry, previewHandle_)) {
            MarkUnavailable(*entry, "BUILD FAILED / RESOURCE MISSING");
            spdlog::warn("M1_WORLD_AUDIO preview=FAILED form={:08X} kind={} label='{}' rowState=UNAVAILABLE", entry->formId, KindName(entry->kind), entry->label);
            return;
        }
        if (!PrimeSpatialHandleAtPlayer(previewHandle_, entry->spatial)) {
            StopHandle(previewHandle_, 0);
            previewHandle_ = {};
            MarkUnavailable(*entry, "SPATIAL ANCHOR FAILED / SAFE PLAYBACK BLOCKED");
            return;
        }
        (void)previewHandle_.SetVolume(static_cast<float>(masterPercent_) / 100.0F);
        if (!previewHandle_.FadeInPlay(kPreviewFadeMs)) {
            previewHandle_ = {};
            Bump("PREVIEW PLAY FAILED");
            return;
        }
        previewLabel_ = entry->label;
        Bump("PREVIEW PLAYING");
        spdlog::info("M1_WORLD_AUDIO preview=PLAY form={:08X} kind={} label='{}' bus=PREVIEW sceneMutation=0", entry->formId, KindName(entry->kind), entry->label);
    }

    void WorldAudioRuntime::StopPreviewOnly() noexcept
    {
        StopPreview(kPreviewFadeMs);
        Bump("PREVIEW STOPPED");
    }

    void WorldAudioRuntime::StopBgm(std::uint16_t fadeMs) noexcept
    {
        for (std::size_t i = 0; i < bgmDecks_.size(); ++i) {
            if (bgmDeckOccupied_[i]) StopHandle(bgmDecks_[i], fadeMs);
            bgmDecks_[i] = {};
            bgmDeckOccupied_[i] = false;
        }
        activeBgm_ = "None";
    }

    void WorldAudioRuntime::StopAmbience(std::uint16_t fadeMs) noexcept
    {
        for (auto& slot : ambience_) {
            if (slot.occupied) StopHandle(slot.handle, fadeMs);
            slot = {};
        }
    }

    void WorldAudioRuntime::StopTransient(WorldAudioCategory category) noexcept
    {
        for (auto& slot : transient_) {
            if (!slot.occupied || slot.category != category) continue;
            StopHandle(slot.handle, 0);
            slot = {};
        }
    }

    void WorldAudioRuntime::ActivateSelected() noexcept
    {
        if (!sessionActive_) return;
        auto* entry = SelectedEntry();
        if (!entry) { Bump("SELECT AUDIO FIRST"); return; }
        if (!entry->playable) { Bump(entry->unavailableReason.empty() ? "ENTRY UNAVAILABLE" : entry->unavailableReason); return; }

        const float master = static_cast<float>(masterPercent_) / 100.0F;
        if (entry->category == WorldAudioCategory::Bgm) {
            if (entry->kind != EntryKind::MusicSingle) { Bump("BGM TYPE DEFERRED"); return; }
            const std::uint32_t nextDeck = bgmDeckOccupied_[activeBgmDeck_] ? (activeBgmDeck_ ^ 1U) : activeBgmDeck_;
            if (bgmDeckOccupied_[nextDeck]) {
                StopHandle(bgmDecks_[nextDeck], 0);
                bgmDecks_[nextDeck] = {};
                bgmDeckOccupied_[nextDeck] = false;
            }
            RE::BSSoundHandle incoming{};
            if (!BuildHandle(*entry, incoming)) { MarkUnavailable(*entry, "BGM BUILD FAILED / RESOURCE MISSING"); return; }
            (void)incoming.SetVolume(master);
            if (bgmDeckOccupied_[activeBgmDeck_]) StopHandle(bgmDecks_[activeBgmDeck_], kBgmCrossfadeMs);
            if (!incoming.FadeInPlay(kBgmCrossfadeMs)) { Bump("BGM PLAY FAILED"); return; }
            bgmDecks_[nextDeck] = incoming;
            bgmDeckOccupied_[nextDeck] = true;
            if (nextDeck != activeBgmDeck_) {
                bgmDecks_[activeBgmDeck_] = {};
                bgmDeckOccupied_[activeBgmDeck_] = false;
            }
            activeBgmDeck_ = nextDeck;
            activeBgm_ = entry->label;
            if (effectivePaused_) (void)bgmDecks_[activeBgmDeck_].Pause();
            Bump("BGM ACTIVE");
            spdlog::info("M1_WORLD_AUDIO bgm=PLAY form={:08X} label='{}' deck={} crossfadeMs={} nativeMusicAutoTakeover=0 nativeMusicMuted={}", entry->formId, entry->label, activeBgmDeck_, kBgmCrossfadeMs, nativeMusicMuted_ ? 1 : 0);
            return;
        }

        if (entry->category == WorldAudioCategory::Ambience) {
            for (const auto& slot : ambience_) {
                if (slot.occupied && slot.sourceFormId == entry->formId) { Bump("AMBIENCE ALREADY ACTIVE"); return; }
            }
            auto it = std::find_if(ambience_.begin(), ambience_.end(), [](const SoundSlot& slot) { return !slot.occupied; });
            if (it == ambience_.end()) { Bump("AMBIENCE FULL / 4 SLOTS"); return; }
            RE::BSSoundHandle handle{};
            if (!BuildHandle(*entry, handle)) { MarkUnavailable(*entry, "AMBIENCE BUILD FAILED / RESOURCE MISSING"); return; }
            if (!PrimeSpatialHandleAtPlayer(handle, entry->spatial)) {
                StopHandle(handle, 0);
                MarkUnavailable(*entry, "AMBIENCE SPATIAL ANCHOR FAILED / SAFE PLAYBACK BLOCKED");
                return;
            }
            (void)handle.SetVolume(master);
            if (!handle.FadeInPlay(kAmbienceFadeMs)) { Bump("AMBIENCE PLAY FAILED"); return; }
            it->handle = handle;
            it->sourceFormId = entry->formId;
            it->category = WorldAudioCategory::Ambience;
            it->gain = 1.0F;
            it->occupied = true;
            if (effectivePaused_ && it->handle.Pause()) it->pausedByRuntime = true;
            Bump("AMBIENCE ADDED");
            spdlog::info("M1_WORLD_AUDIO ambience=ADD form={:08X} label='{}' slots={}/4 nativeLoop={} spatial={}", entry->formId, entry->label,
                static_cast<unsigned>(std::count_if(ambience_.begin(), ambience_.end(), [](const SoundSlot& slot) { return slot.occupied; })), entry->looping ? 1 : 0, entry->spatial ? 1 : 0);
            return;
        }

        // SFX and Vocal FX are transient trigger events. Multiple one-shots may overlap.
        auto it = std::find_if(transient_.begin(), transient_.end(), [](const SoundSlot& slot) {
            return !slot.occupied || !slot.handle.IsValid() || slot.handle.state.get() == RE::BSSoundHandle::AssumedState::kStopped;
        });
        if (it == transient_.end()) {
            it = transient_.begin() + static_cast<std::ptrdiff_t>(transientRecycle_++ % transient_.size());
            StopHandle(it->handle, 0);
            *it = {};
        }
        RE::BSSoundHandle handle{};
        if (!BuildHandle(*entry, handle)) { MarkUnavailable(*entry, "SFX BUILD FAILED / RESOURCE MISSING"); return; }
        if (!PrimeSpatialHandleAtPlayer(handle, entry->spatial)) {
            StopHandle(handle, 0);
            MarkUnavailable(*entry, "SFX SPATIAL ANCHOR FAILED / SAFE PLAYBACK BLOCKED");
            return;
        }
        (void)handle.SetVolume(master);
        if (!handle.Play()) { Bump("SFX PLAY FAILED"); return; }
        it->handle = handle;
        it->sourceFormId = entry->formId;
        it->category = entry->category;
        it->gain = 1.0F;
        it->occupied = true;
        if (effectivePaused_ && it->handle.Pause()) it->pausedByRuntime = true;
        Bump(entry->category == WorldAudioCategory::VocalFx ? "VOCAL FX TRIGGERED" : "SFX TRIGGERED");
        spdlog::info("M1_WORLD_AUDIO transient=TRIGGER form={:08X} category={} label='{}' overlap=ALLOW nativeLoop={}", entry->formId, CategoryName(entry->category), entry->label, entry->looping ? 1 : 0);
    }

    void WorldAudioRuntime::StopCurrentCategory() noexcept
    {
        if (!sessionActive_) return;
        switch (category_) {
        case WorldAudioCategory::Bgm: StopBgm(600); break;
        case WorldAudioCategory::Ambience: StopAmbience(400); break;
        case WorldAudioCategory::Sfx: StopTransient(WorldAudioCategory::Sfx); break;
        case WorldAudioCategory::VocalFx: StopTransient(WorldAudioCategory::VocalFx); break;
        default: break;
        }
        Bump(std::string(CategoryName(category_)) + " STOPPED");
    }

    void WorldAudioRuntime::ToggleManualPause() noexcept
    {
        if (!sessionActive_) return;
        manuallyPaused_ = !manuallyPaused_;
        ApplyPauseState();
        Bump(manuallyPaused_ ? "AUDIO PAUSED" : "AUDIO RESUMED");
    }

    void WorldAudioRuntime::AdjustMasterVolume(bool increase) noexcept
    {
        masterPercent_ = std::clamp(masterPercent_ + (increase ? 5 : -5), 0, 100);
        ApplyVolumes();
        Bump("AUDIO MASTER VOLUME");
    }

    void WorldAudioRuntime::EnforceNativeMusicMute() noexcept
    {
        if (!nativeMusicMuted_) return;
        auto* manager = RE::BSMusicManager::GetSingleton();
        auto* current = manager ? manager->current : nullptr;
        if (!current) return;

        const auto status = current->typeStatus.get();
        if (status == RE::BSIMusicType::MUSIC_STATUS::kPlaying) {
            current->DoPause();
            nativeMusicPausedType_ = current;
            // We own the pause request because the track was observed PLAYING
            // immediately before DoPause; status propagation may be deferred.
            nativeMusicPauseOwned_ = true;
            spdlog::info(
                "M1_WORLD_AUDIO nativeMusic={} owner=CINEMA_BUTTON current={} previousStatus=PLAYING globalCategoryMutation=0 queueMutation=0",
                current->typeStatus.get() == RE::BSIMusicType::MUSIC_STATUS::kPaused ? "PAUSED" : "PAUSE_REQUESTED",
                static_cast<const void*>(current));
        } else if (current != nativeMusicPausedType_) {
            // Never claim or later resume a track that was already paused by Skyrim/another owner.
            nativeMusicPausedType_ = current;
            nativeMusicPauseOwned_ = false;
        }
    }

    void WorldAudioRuntime::RestoreNativeMusic() noexcept
    {
        bool resumed = false;
        auto* manager = RE::BSMusicManager::GetSingleton();
        if (nativeMusicPauseOwned_ && nativeMusicPausedType_ && manager && manager->current == nativeMusicPausedType_ &&
            nativeMusicPausedType_->typeStatus.get() == RE::BSIMusicType::MUSIC_STATUS::kPaused) {
            nativeMusicPausedType_->DoPlay();
            resumed = nativeMusicPausedType_->typeStatus.get() == RE::BSIMusicType::MUSIC_STATUS::kPlaying;
        }
        if (nativeMusicMuted_ || nativeMusicPauseOwned_) {
            spdlog::info(
                "M1_WORLD_AUDIO nativeMusic=RESTORE owner=CINEMA_BUTTON resumed={} sameCurrent={} globalCategoryMutation=0 queueMutation=0",
                resumed ? 1 : 0,
                (manager && manager->current == nativeMusicPausedType_) ? 1 : 0);
        }
        nativeMusicMuted_ = false;
        nativeMusicPauseOwned_ = false;
        nativeMusicPausedType_ = nullptr;
    }

    void WorldAudioRuntime::ToggleNativeMusic() noexcept
    {
        if (!sessionActive_) return;
        if (nativeMusicMuted_) {
            RestoreNativeMusic();
            Bump("SKYRIM BGM ON");
        } else {
            nativeMusicMuted_ = true;
            nativeMusicPauseOwned_ = false;
            nativeMusicPausedType_ = nullptr;
            EnforceNativeMusicMute();
            Bump("SKYRIM BGM OFF");
        }
    }

    void WorldAudioRuntime::ApplyVolumes() noexcept
    {
        const float master = static_cast<float>(masterPercent_) / 100.0F;
        if (previewHandle_.IsValid()) (void)previewHandle_.SetVolume(master);
        for (std::size_t i = 0; i < bgmDecks_.size(); ++i) if (bgmDeckOccupied_[i] && bgmDecks_[i].IsValid()) (void)bgmDecks_[i].SetVolume(master);
        for (auto& slot : ambience_) if (slot.occupied && slot.handle.IsValid()) (void)slot.handle.SetVolume(master * slot.gain);
        for (auto& slot : transient_) if (slot.occupied && slot.handle.IsValid()) (void)slot.handle.SetVolume(master * slot.gain);
    }

    void WorldAudioRuntime::ApplyPauseState() noexcept
    {
        const bool wantPause = manuallyPaused_ || worldPaused_;
        if (wantPause == effectivePaused_) return;
        effectivePaused_ = wantPause;

        const auto apply = [wantPause](RE::BSSoundHandle& handle, bool occupied, bool& pausedByRuntime) {
            if (!occupied || !handle.IsValid()) return;
            if (wantPause) {
                if (handle.IsPlaying() && handle.Pause()) pausedByRuntime = true;
            } else if (pausedByRuntime) {
                (void)handle.Play();
                pausedByRuntime = false;
            }
        };

        // BGM handles do not need per-slot bookkeeping because Cinema owns them.
        for (std::size_t i = 0; i < bgmDecks_.size(); ++i) {
            if (!bgmDeckOccupied_[i] || !bgmDecks_[i].IsValid()) continue;
            if (wantPause) {
                if (bgmDecks_[i].IsPlaying()) (void)bgmDecks_[i].Pause();
            } else if (bgmDecks_[i].state.get() == RE::BSSoundHandle::AssumedState::kPaused) {
                (void)bgmDecks_[i].Play();
            }
        }
        for (auto& slot : ambience_) apply(slot.handle, slot.occupied, slot.pausedByRuntime);
        for (auto& slot : transient_) apply(slot.handle, slot.occupied, slot.pausedByRuntime);
        // Preview is intentionally not paused: audition is separate from scene time.
        ++revision_;
        spdlog::info("M1_WORLD_AUDIO scenePause={} reason={} previewBus=CONTINUES", effectivePaused_ ? 1 : 0,
            manuallyPaused_ ? "MANUAL" : (worldPaused_ ? "WORLD_PAUSE" : "RESUME"));
    }

    void WorldAudioRuntime::Tick(bool worldPaused) noexcept
    {
        if (!sessionActive_) return;
        if (worldPaused_ != worldPaused) {
            worldPaused_ = worldPaused;
            ApplyPauseState();
        }
        // Native music is a separate explicit lease. Reassert only if Skyrim
        // attempts to start a current MusicType while the user keeps it muted.
        EnforceNativeMusicMute();

        bool changed = false;
        if (!effectivePaused_) {
            for (std::size_t i = 0; i < bgmDecks_.size(); ++i) {
                if (!bgmDeckOccupied_[i]) continue;
                if (!bgmDecks_[i].IsValid() || bgmDecks_[i].state.get() == RE::BSSoundHandle::AssumedState::kStopped) {
                    bgmDecks_[i] = {};
                    bgmDeckOccupied_[i] = false;
                    if (i == activeBgmDeck_) activeBgm_ = "None";
                    changed = true;
                }
            }
        }
        for (auto& slot : transient_) {
            if (!slot.occupied || slot.pausedByRuntime) continue;
            if (!slot.handle.IsValid() || slot.handle.state.get() == RE::BSSoundHandle::AssumedState::kStopped) {
                slot = {};
                changed = true;
            }
        }
        for (auto& slot : ambience_) {
            if (!slot.occupied || slot.pausedByRuntime) continue;
            if (!slot.handle.IsValid() || slot.handle.state.get() == RE::BSSoundHandle::AssumedState::kStopped) {
                slot = {};
                changed = true;
            }
        }
        if (changed) ++revision_;
    }

    void WorldAudioRuntime::MarkUnavailable(CatalogEntry& entry, std::string reason) noexcept
    {
        entry.playable = false;
        entry.unavailableReason = std::move(reason);
        status_ = entry.unavailableReason;
        ++revision_;
    }

    std::string WorldAudioRuntime::SelectedInfoText(const CatalogEntry& entry) const
    {
        std::string info = entry.plugin + " | " + KindName(entry.kind);
        if (entry.kind == EntryKind::SoundDescriptor) {
            info += " | " + entry.nativeCategory;
            info += entry.spatial ? " | SPATIAL" : " | 2D";
            info += entry.looping ? " | LOOP" : " | ONE SHOT";
            if (entry.variants > 1) info += " | " + std::to_string(entry.variants) + " VAR";
            if (!entry.playable && !entry.unavailableReason.empty()) info += " | UNAVAILABLE: " + entry.unavailableReason;
        } else if (!entry.playable) {
            info += entry.unavailableReason.empty() ? " | NOT DIRECTLY PLAYABLE" : " | " + entry.unavailableReason;
        } else {
            info += entry.looping ? " | LOOP DATA" : " | TRACK";
        }
        return info;
    }

    WorldAudioUiSnapshot WorldAudioRuntime::Snapshot() const
    {
        WorldAudioUiSnapshot out{};
        out.sessionActive = sessionActive_;
        out.catalogReady = catalogReady_;
        out.manuallyPaused = manuallyPaused_;
        out.worldPaused = worldPaused_;
        out.effectivelyPaused = effectivePaused_;
        out.nativeMusicMuted = nativeMusicMuted_;
        out.nativeMusicPauseOwned = nativeMusicPauseOwned_;
        out.category = category_;
        out.sourceIndex = sourceIndex_;
        out.sourceCount = static_cast<std::uint32_t>(categorySources_.size());
        out.totalFiltered = static_cast<std::uint32_t>(filtered_.size());
        out.scrollStart = scrollStart_;
        out.masterPercent = masterPercent_;
        out.sourceLabel = sourceIndex_ < categorySources_.size() ? categorySources_[sourceIndex_] : "ALL PLUGINS";
        out.activeBgm = activeBgm_;
        out.preview = previewLabel_;
        out.status = status_;
        out.revision = revision_;
        out.ambienceActiveCount = static_cast<std::uint32_t>(std::count_if(ambience_.begin(), ambience_.end(), [](const SoundSlot& slot) { return slot.occupied; }));
        out.sfxActiveCount = static_cast<std::uint32_t>(std::count_if(transient_.begin(), transient_.end(), [](const SoundSlot& slot) { return slot.occupied; }));

        for (std::size_t row = 0; row < out.kVisibleRows; ++row) {
            const auto filteredIndex = static_cast<std::size_t>(scrollStart_) + row;
            if (filteredIndex >= filtered_.size()) break;
            const auto& entry = catalog_[filtered_[filteredIndex]];
            out.rowLabels[row] = entry.label;
            if (!entry.playable) out.rowLabels[row] += " [UNAVAILABLE]";
            out.rowPlayable[row] = entry.playable;
            ++out.visibleCount;
            if (selectedFilteredIndex_ == static_cast<std::int32_t>(filteredIndex)) out.selectedVisibleSlot = static_cast<std::int32_t>(row);
        }
        if (const auto* selected = SelectedEntry()) out.selectedInfo = SelectedInfoText(*selected);
        return out;
    }

    void WorldAudioRuntime::Bump(std::string status) noexcept
    {
        status_ = std::move(status);
        ++revision_;
    }
}
