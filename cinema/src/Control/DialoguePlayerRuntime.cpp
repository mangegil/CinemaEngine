#include "Control/DialoguePlayerRuntime.h"
#include "Control/DialoguePlayerPolicy.h"
#include "Focus/FocusResolver.h"

#include <algorithm>
#include <chrono>

static_assert(CINEMA_DIALOGUE_PLAYER_REV == 0x0003);
static_assert(CINEMA_DIALOGUE_PLAYBACK_REV == 0x0007);
static_assert(CINEMA_DIALOGUE_BROWSER_REV == 0x0004);
static_assert(CINEMA_DIALOGUE_CACHE_REV == 0x0006);
static_assert(CINEMA_SILENT_DIALOGUE_REV == 0x0001);
static_assert(CINEMA_PLAYER_VOICE_COMPAT_REV == 0x0003);

namespace Cinema::Control
{
    DialoguePlayerRuntime& DialoguePlayerRuntime::GetSingleton() noexcept
    {
        static DialoguePlayerRuntime singleton;
        return singleton;
    }

    std::uint64_t DialoguePlayerRuntime::Key(const Entry& entry) noexcept
    {
        return (static_cast<std::uint64_t>(entry.line.info) << 32U) | entry.line.response;
    }

    void DialoguePlayerRuntime::Status(std::string value)
    {
        if (status_ != value) { status_ = std::move(value); ++revision_; }
    }

    void DialoguePlayerRuntime::ClearCatalog() noexcept
    {
        catalog_ = {};
        if (++generation_ == 0) ++generation_;
        ++revision_;
    }

    std::size_t DialoguePlayerRuntime::Catalog::Bytes() const noexcept
    {
        auto bytes = sizeof(Catalog) + entries.capacity() * sizeof(Entry) + visible.capacity() * sizeof(std::size_t) +
            sources.capacity() * sizeof(std::string) + seen.bucket_count() * sizeof(void*) +
            seen.size() * (sizeof(RE::FormID) + 2 * sizeof(void*)) + textBytes + sourceBytes;
        if (!sources.empty()) bytes += sources.front().capacity() + 1;
        return bytes;
    }

    DialoguePolicy::CatalogKey DialoguePlayerRuntime::CatalogIdentity(RE::Actor* actor) noexcept
    {
        if (!actor) return {};
        auto* base = actor->GetActorBase();
        auto* voice = base ? base->GetVoiceType() : nullptr;
        auto* race = actor->GetRace();
        auto* data = RE::TESDataHandler::GetSingleton();
        return { actor->GetFormID(), base ? base->GetFormID() : 0U, voice ? voice->GetFormID() : 0U,
            race ? race->GetFormID() : 0U, base ? static_cast<std::uint32_t>(base->GetSex()) : 0U,
            data ? data->GetFormArray<RE::TESTopic>().size() : 0U };
    }

    void DialoguePlayerRuntime::RememberCatalog() noexcept
    {
        if (!catalogKey_.actor || !catalog_.initialized) return;
        const auto scanned = catalog_.scanned;
        const auto lines = catalog_.entries.size();
        const auto complete = catalog_.complete;
        const auto bytes = catalog_.Bytes();
        const bool stored = catalogCache_.Remember(catalogKey_, std::move(catalog_), bytes);
        spdlog::info("M1_DIALOGUE_PLAYER cache={} actor={:08X} complete={} scanned={} lines={} bytes={} retained={} retainedBytes={}",
            stored ? "STORE" : "LIMIT", actor_, complete ? 1 : 0, scanned, lines, bytes,
            catalogCache_.Count(), catalogCache_.Bytes());
    }

    void DialoguePlayerRuntime::ApplyCatalogReset() noexcept
    {
        if (!cacheResetPending_.exchange(false, std::memory_order_acq_rel)) return;
        Stop("WORLD_CHANGED");
        catalogCache_.Clear(); ClearCatalog(); catalogKey_ = {}; playerCatalog_ = {}; textInbox_.Clear();
        voicePacks_ = {}; voicePickerOpen_ = false; voiceOffset_ = 0;
        actor_ = 0; actorLabel_ = "None"; Status("IDLE");
        spdlog::info("M1_DIALOGUE_PLAYER cache=INVALIDATE reason=WORLD_CHANGED");
    }

    RE::Actor* DialoguePlayerRuntime::SyncActor() noexcept
    {
        ApplyCatalogReset();
        auto& focus = Focus::FocusResolver::GetSingleton();
        auto* actor = focus.ControlledActor();
        if (!session_ || provider_ || (actor && focus.IsSceneActor(actor))) actor = nullptr;
        const auto key = CatalogIdentity(actor);
        if (key != catalogKey_) {
            Stop("MUSE_CHANGED");
            textInbox_.Clear();
            RememberCatalog(); ClearCatalog();
            catalogKey_ = key; actor_ = key.actor;
            const auto* name = actor ? actor->GetName() : nullptr;
            actorLabel_ = name && *name ? name : "None";
            if (auto cached = catalogCache_.Take(key)) {
                catalog_ = std::move(*cached);
                catalog_.indexing = !catalog_.complete;
                catalog_.page = DialoguePolicy::ClampBrowserOffset(catalog_.page, catalog_.visible.size(), viewportRows_);
                spdlog::info("M1_DIALOGUE_PLAYER cache={} actor={:08X} scanned={} lines={} topic={} info={}",
                    catalog_.complete ? "HIT" : "RESUME", actor_, catalog_.scanned, catalog_.entries.size(),
                    catalog_.topicCursor, catalog_.infoCursor);
            } else if (actor_) {
                catalog_.initialized = catalog_.indexing = editorOpen_ && mode_ == DialogueMode::Voice;
                spdlog::info("M1_DIALOGUE_PLAYER cache=MISS actor={:08X}", actor_);
            }
            if (mode_ == DialogueMode::Voice) Status(!actor_ ? "NO MUSE" : catalog_.complete ?
                (catalog_.entries.empty() ? "NO VOICE LINES FOR THIS MUSE" : "READY") : "INDEXING");
            else if (!actor_) Status("NO MUSE");
            else if (mode_ == DialogueMode::PlayerLines && editorOpen_) PreparePlayerCatalog();
            else if (mode_ == DialogueMode::CustomText) Status("TYPE TEXT, THEN PLAY");
            spdlog::info("M1_DIALOGUE_PLAYER actor=BOUND form={:08X} generation={}", actor_, generation_);
        }
        return actor;
    }

    void DialoguePlayerRuntime::SetEditorOpen(bool open) noexcept
    {
        editorOpen_ = open; if (!open) voicePickerOpen_ = false;
        auto* actor = SyncActor();
        if (open && actor && mode_ == DialogueMode::Voice && !catalog_.complete) catalog_.initialized = catalog_.indexing = true;
        else if (open && actor && mode_ == DialogueMode::PlayerLines) PreparePlayerCatalog();
        else if (open && actor && mode_ == DialogueMode::CustomText && !silent_.active) Status("TYPE TEXT, THEN PLAY");
        ++revision_;
        // Hiding the browser preserves an owned performance. Terminal, Muse,
        // provider and explicit Stop still retire it independently of UI.
    }

    void DialoguePlayerRuntime::Refresh() noexcept
    {
        auto* actor = SyncActor();
        if (!editorOpen_ || !actor) return;
        if (mode_ == DialogueMode::CustomText) return;
        if (mode_ == DialogueMode::PlayerLines) {
            Stop("REFRESH"); playerCatalog_ = {};
            if (++generation_ == 0) ++generation_;
            ++revision_; PreparePlayerCatalog(); return;
        }
        Stop("REFRESH"); catalogCache_.ForgetActor(actor_); ClearCatalog();
        catalog_.initialized = catalog_.indexing = true; Status("INDEXING");
        spdlog::info("M1_DIALOGUE_PLAYER cache=REFRESH actor={:08X} generation={}", actor_, generation_);
    }

    void DialoguePlayerRuntime::Refilter()
    {
        CurrentCatalog().visible.clear();
        for (std::size_t i = 0; i < CurrentCatalog().entries.size(); ++i)
            if (!CurrentCatalog().source || CurrentCatalog().entries[i].source == CurrentCatalog().source) CurrentCatalog().visible.push_back(i);
        CurrentCatalog().page = 0; CurrentCatalog().selected = 0; ++revision_;
    }

    void DialoguePlayerRuntime::CycleSource(bool next) noexcept
    {
        if (!SyncActor() || CurrentCatalog().sources.size() < 2) return;
        CurrentCatalog().source = next ? (CurrentCatalog().source + 1) % CurrentCatalog().sources.size() : (CurrentCatalog().source + CurrentCatalog().sources.size() - 1) % CurrentCatalog().sources.size();
        Refilter();
    }

    void DialoguePlayerRuntime::Scroll(bool next, std::uint32_t rows) noexcept
    {
        if (!editorOpen_ || !SyncActor()) return;
        if (voicePickerOpen_ && mode_ == DialogueMode::PlayerLines) {
            const auto offset = DialoguePolicy::ScrollBrowserOffset(voiceOffset_, voicePacks_.packs.size() + 1,
                voiceViewportRows_, next, std::clamp(rows, 1U, 6U));
            if (voiceOffset_ != offset) { voiceOffset_ = offset; ++revision_; }
            return;
        }
        const auto offset = DialoguePolicy::ScrollBrowserOffset(CurrentCatalog().page, CurrentCatalog().visible.size(), viewportRows_, next,
            std::clamp(rows, 1U, static_cast<std::uint32_t>(DialoguePlayerSnapshot::kRows)));
        if (CurrentCatalog().page == offset) return;
        CurrentCatalog().page = offset;
        ++revision_;
    }

    void DialoguePlayerRuntime::SetViewportRows(std::uint32_t rows, std::uint64_t identity) noexcept
    {
        if (!editorOpen_ || !RequestCurrent(identity)) return;
        if (voicePickerOpen_) {
            rows = std::min(rows, static_cast<std::uint32_t>(DialoguePlayerSnapshot::kVoiceRows));
            if (voiceViewportRows_ != rows) {
                voiceViewportRows_ = rows;
                voiceOffset_ = DialoguePolicy::ClampBrowserOffset(voiceOffset_, voicePacks_.packs.size() + 1, rows); ++revision_;
            }
            return;
        }
        rows = std::min(rows, static_cast<std::uint32_t>(DialoguePlayerSnapshot::kRows));
        if (viewportRows_ == rows) return;
        viewportRows_ = rows;
        CurrentCatalog().page = DialoguePolicy::ClampBrowserOffset(CurrentCatalog().page, CurrentCatalog().visible.size(), viewportRows_);
        ++revision_;
        spdlog::info("M1_DIALOGUE_PLAYER browser=VIEWPORT rows={} offset={} total={}", viewportRows_, CurrentCatalog().page, CurrentCatalog().visible.size());
    }

    bool DialoguePlayerRuntime::RequestCurrent(std::uint64_t identity) noexcept
    {
        return SyncActor() && session_ && !provider_ && DialoguePolicy::CurrentRequest(
            actor_, generation_, static_cast<std::uint32_t>(identity), static_cast<std::uint32_t>(identity >> 32U));
    }

    bool DialoguePlayerRuntime::Select(std::uint64_t key, std::uint64_t identity) noexcept
    {
        if (!editorOpen_ || !RequestCurrent(identity)) return false;
        const auto found = std::find_if(CurrentCatalog().visible.begin(), CurrentCatalog().visible.end(), [&](auto i) { return Key(CurrentCatalog().entries[i]) == key; });
        if (found == CurrentCatalog().visible.end()) return false;
        CurrentCatalog().selected = key; ++revision_; return true;
    }

    bool DialoguePlayerRuntime::Play(std::uint64_t key, std::uint64_t identity) noexcept
    {
        // One queued row click selects and plays the captured key. Reject stale
        // Muse/catalog/filter requests before replacing an owned performance.
        if (!key || !Select(key, identity)) return false;
        if (mode_ == DialogueMode::CustomText) return false;
        if (mode_ == DialogueMode::PlayerLines) {
            const auto& current = CurrentCatalog();
            const auto found = std::find_if(current.entries.begin(), current.entries.end(), [&](const auto& e) { return Key(e) == key; });
            return found != current.entries.end() && PlayPlayerLine(*found);
        }
        auto* actor = Focus::FocusResolver::GetSingleton().ControlledActor();
        if (worldPaused_) { Status("UNPAUSE WORLD TO PLAY"); return false; }
        Stop("REPLACE");
        const auto busyMask = Skyrim::ActorVoiceBusyReasons(actor);
        const auto denial = DialoguePolicy::MayPlay({ actor_, session_, provider_, actor && actor->Get3D(),
            actor && actor->IsDead(), busyMask != 0 });
        if (denial != DialoguePolicy::Denial::None) {
            Status(denial == DialoguePolicy::Denial::ForeignSpeech ? "MUSE IS ALREADY SPEAKING" : "MUSE NOT AVAILABLE");
            spdlog::info("M1_DIALOGUE_PLAYER play=DENIED actor={:08X} reason={} busyMask=0x{:02X}", actor_, static_cast<unsigned>(denial), busyMask);
            return false;
        }
        const auto found = std::find_if(catalog_.entries.begin(), catalog_.entries.end(), [&](const auto& e) { return Key(e) == key; });
        if (found == catalog_.entries.end()) return false;
        playingLine_ = found->line;
        if (!Skyrim::PrepareActorSpeech(actor, playingLine_, voice_)) {
            Stop("PREPARE_FAILED"); Status("VOICE LOAD FAILED"); return false;
        }
        deadline_ = Clock::now() + std::chrono::seconds(5);
        Status("LOADING VOICE");
        spdlog::info("M1_DIALOGUE_PLAYER voice=PREPARE actor={:08X} info={:08X} response={} lip={} path='{}'",
            actor_, playingLine_.info, playingLine_.response, playingLine_.lip ? 1 : 0, playingLine_.voice);
        return true;
    }

    void DialoguePlayerRuntime::PreparePlayerCatalog() noexcept
    {
        EnsureVoicePacks();
        const bool reused = playerCatalog_.initialized;
        playerCatalog_.initialized = true;
        playerCatalog_.indexing = !playerCatalog_.complete;
        Status(playerCatalog_.complete ? (playerCatalog_.entries.empty() ? "NO PLAYER DIALOGUE" : "READY") : "INDEXING PLAYER DIALOGUE");
        spdlog::info("M1_SILENT_DIALOGUE catalog={} scanned={} lines={} topic={} info={}",
            reused ? (playerCatalog_.complete ? "HIT" : "RESUME") : "MISS", playerCatalog_.scanned,
            playerCatalog_.entries.size(), playerCatalog_.topicCursor, playerCatalog_.infoCursor);
    }

    void DialoguePlayerRuntime::SetMode(std::uint64_t value, std::uint64_t identity) noexcept
    {
        if (!editorOpen_ || !SilentDialoguePolicy::ValidMode(value) || !RequestCurrent(identity)) return;
        const auto mode = static_cast<DialogueMode>(value);
        if (mode_ == mode) return;
        Stop("MODE_CHANGED"); textInbox_.Clear();
        mode_ = mode; voicePickerOpen_ = false;
        if (++generation_ == 0) ++generation_;
        ++revision_;
        if (mode == DialogueMode::PlayerLines) PreparePlayerCatalog();
        else if (mode == DialogueMode::CustomText) Status("TYPE TEXT, THEN PLAY");
        else {
            if (!catalog_.complete) catalog_.initialized = catalog_.indexing = true;
            Status(catalog_.complete ? "READY" : "INDEXING");
        }
        spdlog::info("M1_SILENT_DIALOGUE mode={} actor={:08X} generation={}", value, actor_, generation_);
    }

    bool DialoguePlayerRuntime::PlayText(std::uint64_t token, std::uint64_t identity) noexcept
    {
        if (!editorOpen_ || mode_ != DialogueMode::CustomText || !RequestCurrent(identity)) return false;
        auto text = textInbox_.Take(token, identity);
        if (!text) { Status("TEXT REQUEST EXPIRED"); return false; }
        if (!PlaySilent(*text, "CUSTOM_TEXT")) return false;
        manualText_ = std::move(*text); ++revision_; return true;
    }

    bool DialoguePlayerRuntime::PlaySilent(std::string text, const char* source) noexcept
    {
        auto normalized = SilentDialoguePolicy::Normalize(text);
        if (!normalized || normalized->empty()) { Status("ENTER VALID TEXT (MAX 1024 CHARACTERS)"); return false; }
        auto plan = SilentDialoguePolicy::Build(*normalized);
        if (!plan.spoken) { Status("TEXT NEEDS WORDS OR NUMBERS"); return false; }
        auto* actor = SyncActor();
        if (!actor || worldPaused_) { Status(worldPaused_ ? "UNPAUSE WORLD TO PLAY" : "NO MUSE"); return false; }
        Stop("REPLACE");
        const auto busyMask = Skyrim::ActorVoiceBusyReasons(actor);
        const auto denial = DialoguePolicy::MayPlay({actor_, session_, provider_, actor->Get3D() != nullptr, actor->IsDead(), busyMask != 0});
        if (denial != DialoguePolicy::Denial::None) {
            Status(denial == DialoguePolicy::Denial::ForeignSpeech ? "MUSE IS ALREADY SPEAKING" : "MUSE NOT AVAILABLE");
            spdlog::info("M1_SILENT_DIALOGUE play=DENIED actor={:08X} reason={} busyMask=0x{:02X}", actor_, static_cast<unsigned>(denial), busyMask);
            return false;
        }
        if (!Skyrim::BeginSilentSpeech(actor, std::move(plan), silent_)) { Status("MUSE FACE NOT AVAILABLE"); return false; }
        silentStartedAt_ = Clock::now();
        silentAudioMissing_ = false;
        Status("SILENT PLAYING");
        spdlog::info("M1_SILENT_DIALOGUE play=START actor={:08X} source={} seconds={:.3f} bytes={} voiceLease=0",
            actor_, source, silent_.plan.seconds, normalized->size());
        return true;
    }

    const PlayerVoicePolicy::Pack* DialoguePlayerRuntime::SelectedVoice() const noexcept
    {
        const auto found = std::find_if(voicePacks_.packs.begin(), voicePacks_.packs.end(), [&](const auto& pack) { return pack.key == selectedVoiceKey_; });
        return found == voicePacks_.packs.end() ? nullptr : &*found;
    }

    void DialoguePlayerRuntime::EnsureVoicePacks()
    {
        if (voicePacks_.initialized) return;
        voicePacks_ = Skyrim::ReadPlayerVoiceCatalog();
        if (!voiceChoiceInitialized_ || (selectedVoiceKey_ && !SelectedVoice())) {
            selectedVoiceKey_ = voicePacks_.packs.empty() ? 0 : voicePacks_.packs.front().key;
            voiceChoiceInitialized_ = true;
        }
        ++revision_;
    }

    void DialoguePlayerRuntime::ToggleVoicePicker(std::uint64_t identity) noexcept
    {
        if (!editorOpen_ || mode_ != DialogueMode::PlayerLines || !RequestCurrent(identity)) return;
        EnsureVoicePacks(); voicePickerOpen_ = !voicePickerOpen_; voiceOffset_ = 0; ++revision_;
    }

    void DialoguePlayerRuntime::SelectVoice(std::uint64_t key, std::uint64_t identity) noexcept
    {
        if (!editorOpen_ || mode_ != DialogueMode::PlayerLines || !RequestCurrent(identity)) return;
        EnsureVoicePacks();
        if (key && std::none_of(voicePacks_.packs.begin(), voicePacks_.packs.end(), [&](const auto& pack) { return pack.key == key; })) return;
        if (key != selectedVoiceKey_) {
            Stop("VOICE_CHANGED"); selectedVoiceKey_ = key; voiceChoiceInitialized_ = true;
            if (++generation_ == 0) ++generation_;
        }
        voicePickerOpen_ = false; ++revision_; Status("READY");
        spdlog::info("M1_PLAYER_VOICE choice=SELECTED key={:016X} generation={} thirdPartySettingsUnchanged=1", key, generation_);
    }

    bool DialoguePlayerRuntime::PlayPlayerLine(const Entry& entry) noexcept
    {
        EnsureVoicePacks(); voicePickerOpen_ = false;
        const auto* pack = SelectedVoice();
        if (!pack) return PlaySilent(entry.line.text, "PLAYER_LINE");
        const auto asset = Skyrim::ResolvePlayerVoiceAsset(*pack, entry.line.text, entry.line.info);
        if (!asset) {
            const bool played = PlaySilent(entry.line.text, "PLAYER_LINE_AUDIO_MISSING");
            if (played) { silentAudioMissing_ = true; ++revision_; }
            spdlog::info("M1_PLAYER_VOICE audio=MISSING actor={:08X} record={:08X} pack='{}' format={} silentFallback={} text='{}'",
                actor_, entry.line.info, pack->id, static_cast<unsigned>(pack->format), played ? 1 : 0, entry.line.text);
            return played;
        }
        auto normalized = SilentDialoguePolicy::Normalize(entry.line.text);
        auto plan = normalized ? SilentDialoguePolicy::Build(*normalized) : SilentDialoguePolicy::Plan{};
        if (!plan.spoken) { Status("TEXT NEEDS WORDS OR NUMBERS"); return false; }
        auto* actor = SyncActor();
        if (!actor || worldPaused_) { Status(worldPaused_ ? "UNPAUSE WORLD TO PLAY" : "NO MUSE"); return false; }
        Stop("REPLACE");
        const auto busyMask = Skyrim::ActorVoiceBusyReasons(actor);
        const auto denial = DialoguePolicy::MayPlay({actor_, session_, provider_, actor->Get3D() != nullptr, actor->IsDead(), busyMask != 0});
        if (denial != DialoguePolicy::Denial::None) {
            Status(denial == DialoguePolicy::Denial::ForeignSpeech ? "MUSE IS ALREADY SPEAKING" : "MUSE NOT AVAILABLE");
            spdlog::info("M1_PLAYER_VOICE audio=DENIED actor={:08X} busyMask=0x{:02X}", actor_, busyMask); return false;
        }
        // FUZ owns its authored LIP through the accepted native bridge.
        // Plain WAV/XWM retain the exact-face silent preflight and timing.
        if (PlayerVoicePolicy::NativeVoicePath(asset->path).empty()) {
            if (!Skyrim::BeginSilentSpeech(actor, plan, silent_)) { Status("MUSE FACE NOT AVAILABLE"); return false; }
            Skyrim::ReleaseSilentSpeech(silent_, "AUDIO_PREFLIGHT");
        }
        if (!Skyrim::PreparePlayerVoice(actor, *asset, entry.line.text, playerVoice_)) { Stop("START_FAILED"); Status("AUDIO PLAYBACK FAILED"); return false; }
        pendingVoicePlan_ = std::move(plan); silentAudioMissing_ = false;
        playerVoiceDeadline_ = Clock::now() + std::chrono::seconds(5);
        Status("LOADING PLAYER VOICE"); ++revision_; return true;
    }

    void DialoguePlayerRuntime::ScanPlayer()
    {
        auto* data = RE::TESDataHandler::GetSingleton();
        auto& catalog = playerCatalog_;
        if (!data || !Skyrim::SilentSpeechBridgeReady()) { catalog.indexing = false; Status("SILENT ENGINE UNAVAILABLE"); return; }
        const auto& topics = data->GetFormArray<RE::TESTopic>();
        const auto began = Clock::now();
        std::uint32_t work = 0;
        while (catalog.topicCursor < topics.size() && SilentDialoguePolicy::ScanBudgetAvailable(work,
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - began).count()))) {
            auto* topic = topics[catalog.topicCursor];
            if (!topic || topic->IsDeleted() || !topic->ownerQuest || topic->data.type != RE::DIALOGUE_TYPE::kPlayerDialogue ||
                !topic->topicInfos || catalog.infoCursor >= topic->numTopicInfos) {
                ++catalog.topicCursor; catalog.infoCursor = 0; ++work; continue;
            }
            auto* info = topic->topicInfos[catalog.infoCursor++];
            ++catalog.scanned; ++work;
            if (!info) continue;
            auto prompt = Skyrim::ReadPlayerDialogueText(info);
            if (prompt.text.empty()) continue;
            const auto id = prompt.infoOverride ? info->GetFormID() : topic->GetFormID();
            if (!catalog.seen.insert(id).second) continue;
            const auto* file = prompt.infoOverride ? info->GetFile(-1) : topic->GetFile(-1);
            const auto name = file ? std::string(file->fileName) : std::string("Unknown");
            auto source = std::find(catalog.sources.begin(), catalog.sources.end(), name);
            if (source == catalog.sources.end()) {
                catalog.sources.push_back(name); source = catalog.sources.end() - 1;
                catalog.sourceBytes += source->capacity() + 1;
            }
            const auto sourceId = static_cast<std::size_t>(source - catalog.sources.begin());
            Skyrim::ActorSpeechLine line{};
            line.info = id; line.response = prompt.infoOverride ? UINT32_MAX - 1 : UINT32_MAX;
            line.text = std::move(prompt.text);
            catalog.textBytes += line.text.capacity() + 1;
            catalog.entries.push_back({std::move(line), sourceId});
            if (!catalog.source || catalog.source == sourceId) catalog.visible.push_back(catalog.entries.size() - 1);
        }
        ++revision_;
        if (catalog.topicCursor >= topics.size()) {
            catalog.indexing = false; catalog.complete = true;
            if (mode_ == DialogueMode::PlayerLines && !silent_.active && !voice_.prepared && !playerVoice_.active) Status(catalog.entries.empty() ? "NO PLAYER DIALOGUE" : "READY");
            spdlog::info("M1_SILENT_DIALOGUE catalog=READY scanned={} lines={} sources={} dataOnly=1",
                catalog.scanned, catalog.entries.size(), catalog.sources.size() - 1);
        }
    }

    void DialoguePlayerRuntime::Scan(RE::Actor* actor)
    {
        auto* data = RE::TESDataHandler::GetSingleton();
        if (!data || !Skyrim::SpeechBridgeReady()) { catalog_.indexing = false; Status("VOICE ENGINE UNAVAILABLE"); return; }
        const auto& topics = data->GetFormArray<RE::TESTopic>();
        const auto began = Clock::now();
        std::uint32_t work = 0;
        // Empty topics count toward the same frame budget as INFO records.
        while (catalog_.topicCursor < topics.size() && DialoguePolicy::ScanBudgetAvailable(work,
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - began).count()))) {
            auto* topic = topics[catalog_.topicCursor];
            if (!topic || topic->IsDeleted() || !topic->ownerQuest || !topic->topicInfos || catalog_.infoCursor >= topic->numTopicInfos) {
                ++catalog_.topicCursor; catalog_.infoCursor = 0; ++work; continue;
            }
            auto* info = topic->topicInfos[catalog_.infoCursor++];
            ++catalog_.scanned; ++work;
            if (!info || !catalog_.seen.insert(info->GetFormID()).second) continue;
            for (auto& line : Skyrim::ReadActorSpeechLines(info, actor)) {
                if (!Skyrim::VoiceAssetExists(line.voice)) continue;
                const auto* file = info->GetFile(0);
                const auto name = file ? std::string(file->fileName) : std::string("Unknown");
                auto source = std::find(catalog_.sources.begin(), catalog_.sources.end(), name);
                if (source == catalog_.sources.end()) {
                    catalog_.sources.push_back(name); source = catalog_.sources.end() - 1;
                    catalog_.sourceBytes += source->capacity() + 1;
                }
                const auto sourceId = static_cast<std::size_t>(source - catalog_.sources.begin());
                catalog_.textBytes += line.text.capacity() + line.voice.capacity() + 2;
                catalog_.entries.push_back({ std::move(line), sourceId });
                if (!catalog_.source || catalog_.source == sourceId) catalog_.visible.push_back(catalog_.entries.size() - 1);
            }
        }
        ++revision_;
        if (catalog_.topicCursor >= topics.size()) {
            catalog_.indexing = false; catalog_.complete = true;
            if (!voice_.prepared) Status(catalog_.entries.empty() ? "NO VOICE LINES FOR THIS MUSE" : "READY");
            spdlog::info("M1_DIALOGUE_PLAYER catalog=READY actor={:08X} generation={} scanned={} lines={} sources={}",
                actor_, generation_, catalog_.scanned, catalog_.entries.size(), catalog_.sources.size() - 1);
        }
    }

    void DialoguePlayerRuntime::Tick(bool session, bool provider, bool worldPaused) noexcept
    {
        session_ = session; provider_ = provider; worldPaused_ = worldPaused;
        auto* actor = SyncActor();
        if (voice_.prepared || voice_.started) {
            const auto now = Clock::now();
            if (!actor || !actor->Get3D() || actor->IsDead() || worldPaused_ || !Skyrim::ActorSpeechLeaseCurrent(voice_)) {
                Stop(worldPaused_ ? "WORLD_PAUSED" : "AUTHORITY_CHANGED");
            } else if (now >= deadline_) {
                Stop(voice_.started ? "FINISHED" : "LOAD_TIMEOUT");
            } else if (!voice_.started) {
                // Audio is independent of the asynchronous lip payload. The
                // bridge attaches lip on a later tick if native data is ready.
                float duration = 0;
                if (Skyrim::StartActorSpeech(playingLine_, voice_, duration)) {
                    startedAt_ = now;
                    deadline_ = now + std::chrono::milliseconds(static_cast<std::int64_t>(std::clamp(duration, 0.1F, 600.0F) * 1000.0F)) + std::chrono::seconds(2);
                    Status("PLAYING");
                    spdlog::info("M1_DIALOGUE_PLAYER voice=PLAYING actor={:08X} info={:08X} response={} sound={} seconds={}",
                        actor_, playingLine_.info, playingLine_.response, voice_.sound.soundID, duration);
                } else { Stop("START_FAILED"); Status("PLAYBACK FAILED"); }
            } else if (voice_.started && now - startedAt_ > std::chrono::milliseconds(500) && !voice_.sound.IsPlaying()) {
                Stop("FINISHED");
            }
            if (voice_.started && !Skyrim::AdvanceActorSpeech(voice_,
                    std::chrono::duration<float>(now - startedAt_).count())) {
                Stop("VOICE_AUTHORITY_CHANGED"); Status("MUSE VOICE CHANGED");
            }
        }
        // Once requested, finish within the same frame budget while the
        // browser is hidden. Cinema exit parks this exact cursor in the cache.
        if (playerVoice_.active) {
            const auto now = Clock::now();
            auto retained = playerVoice_.actor.get();
            if (!actor || retained.get() != actor || actor->GetFormID() != playerVoice_.actorId || !actor->Get3D() || actor->IsDead() || worldPaused_ ||
                !Skyrim::PlayerVoiceLeaseCurrent(playerVoice_) || (!playerVoice_.nativeFuz && Skyrim::ActorVoiceBusyReasons(actor) != 0)) {
                Stop(worldPaused_ ? "WORLD_PAUSED" : "AUTHORITY_CHANGED");
            } else if (!Skyrim::QueuePlayerVoiceIfReady(playerVoice_)) {
                Stop("START_FAILED"); Status("AUDIO PLAYBACK FAILED");
            } else if (!playerVoice_.started) {
                // Prepare/queue is not audible success. Confirm the actual
                // handle; native FUZ already owns authored LIP, raw audio binds
                // the accepted silent driver only at this playback boundary.
                if (playerVoice_.queued && playerVoice_.sound.IsPlaying()) {
                    if (!playerVoice_.nativeFuz && !Skyrim::BeginSilentSpeech(actor, std::move(pendingVoicePlan_), silent_)) {
                        Stop("FACE_CHANGED"); Status("MUSE FACE NOT AVAILABLE");
                    } else {
                        playerVoice_.started = true; playerVoiceStartedAt_ = now;
                        Status("VOICE PLAYING");
                        spdlog::info("M1_PLAYER_VOICE audio=PLAYING actor={:08X} sound={} seconds={:.3f} nativeFuz={} lipRequested={} nativeAttached={}",
                            actor_, playerVoice_.sound.soundID, playerVoice_.seconds, playerVoice_.nativeFuz ? 1 : 0,
                            playerVoice_.nativeSpeech.lipRequested ? 1 : 0, playerVoice_.nativeSpeech.lipResource ? 1 : 0);
                    }
                } else if (now >= playerVoiceDeadline_) {
                    Stop("LOAD_TIMEOUT"); Status("AUDIO PLAYBACK FAILED (LOAD TIMEOUT)");
                }
            } else {
                const auto elapsed = std::chrono::duration<float>(now - playerVoiceStartedAt_).count();
                if (elapsed >= playerVoice_.seconds + .15F) Stop("FINISHED");
                else {
                    if (playerVoice_.nativeFuz) {
                        if (!Skyrim::AdvancePlayerVoice(playerVoice_, elapsed)) Stop("VOICE_AUTHORITY_CHANGED");
                    } else {
                        (void)playerVoice_.sound.SetPosition(actor->GetPosition());
                        const auto lipTime = PlayerVoicePolicy::LipTime(elapsed, playerVoice_.seconds, silent_.plan.seconds);
                        if (!Skyrim::AdvanceSilentSpeech(silent_, lipTime)) Stop("FACE_OR_NATIVE_SPEECH_CHANGED");
                    }
                }
            }
        }
        if (silent_.active && !playerVoice_.active) {
            const auto elapsed = std::chrono::duration<float>(Clock::now() - silentStartedAt_).count();
            if (!actor || !actor->Get3D() || actor->IsDead() || worldPaused_) Stop(worldPaused_ ? "WORLD_PAUSED" : "AUTHORITY_CHANGED");
            else if (elapsed >= silent_.plan.seconds) Stop("FINISHED");
            else if (!Skyrim::AdvanceSilentSpeech(silent_, elapsed)) Stop("FACE_OR_NATIVE_SPEECH_CHANGED");
        }
        if (actor && actor->Get3D() && !actor->IsDead()) {
            // One indexer runs per tick; Player Lines uses a separate small
            // time budget and its global value cache survives Muse/reopen.
            if (playerCatalog_.indexing) ScanPlayer();
            else if (catalog_.indexing) Scan(actor);
        }
    }

    void DialoguePlayerRuntime::Stop(const char* reason) noexcept
    {
        const bool hadVoice = voice_.prepared || voice_.started;
        const bool hadSilent = silent_.active;
        const bool hadPlayerVoice = playerVoice_.active;
        Skyrim::ReleasePlayerVoice(playerVoice_, reason); pendingVoicePlan_ = {}; silentAudioMissing_ = false;
        Skyrim::ReleaseSilentSpeech(silent_, reason);
        Skyrim::ReleaseActorSpeech(voice_, reason);
        playingLine_ = {};
        if (hadVoice || hadSilent || hadPlayerVoice) Status(reason && std::string_view(reason) == "FINISHED" ? "FINISHED" : "STOPPED");
    }

    void DialoguePlayerRuntime::Release() noexcept
    {
        Stop("TERMINAL");
        ApplyCatalogReset(); RememberCatalog();
        editorOpen_ = session_ = provider_ = worldPaused_ = false;
        playerCatalog_.indexing = false; textInbox_.Clear(); voicePickerOpen_ = false;
        actor_ = 0; catalogKey_ = {}; actorLabel_ = "None"; ClearCatalog(); Status("IDLE");
    }

    DialoguePlayerSnapshot DialoguePlayerRuntime::Snapshot() const
    {
        DialoguePlayerSnapshot out{}; out.mode = mode_; out.manualText = manualText_;
        out.editorOpen = editorOpen_; out.indexing = CurrentCatalog().indexing; out.actor = actor_; out.generation = generation_;
        out.scanned = CurrentCatalog().scanned; out.total = static_cast<std::uint32_t>(CurrentCatalog().visible.size()); out.page = static_cast<std::uint32_t>(CurrentCatalog().page);
        out.loading = (voice_.prepared && !voice_.started) || (playerVoice_.active && !playerVoice_.started); out.playing = voice_.started || silent_.active || playerVoice_.started; out.selectedKey = CurrentCatalog().selected;
        out.actorLabel = actorLabel_; out.source = CurrentCatalog().sources[CurrentCatalog().source]; out.status = playerVoice_.active ? (playerVoice_.started ? "VOICE PLAYING" : "LOADING PLAYER VOICE") :
            silent_.active ? (silentAudioMissing_ ? "AUDIO NOT AVAILABLE | SILENT PLAYING" : "SILENT PLAYING") : status_; out.revision = revision_;
        out.voiceInstallation = voicePacks_.installation; out.voicePickerOpen = voicePickerOpen_;
        out.voiceKey = selectedVoiceKey_; out.voiceName = SelectedVoice() ? SelectedVoice()->name : "Silent (no audio)";
        out.voiceTotal = static_cast<std::uint32_t>(voicePacks_.packs.size() + 1);
        out.voiceOffset = static_cast<std::uint32_t>(voiceOffset_);
        for (std::size_t row = 0; row < voiceViewportRows_ && voiceOffset_ + row < out.voiceTotal; ++row) {
            const auto index = voiceOffset_ + row;
            out.voiceKeys[row] = index ? voicePacks_.packs[index - 1].key : 0;
            out.voiceLabels[row] = index ? voicePacks_.packs[index - 1].name : "Silent (no audio)";
            ++out.voiceCount;
        }
        out.canPlay = (mode_ == DialogueMode::CustomText || CurrentCatalog().selected) && actor_ && session_ && !provider_ && !worldPaused_;
        out.viewportRows = mode_ == DialogueMode::CustomText ? 0 : voicePickerOpen_ ? voiceViewportRows_ : viewportRows_;
        for (std::size_t row = 0; row < out.viewportRows && CurrentCatalog().page + row < CurrentCatalog().visible.size(); ++row) {
            const auto& entry = CurrentCatalog().entries[CurrentCatalog().visible[CurrentCatalog().page + row]];
            out.keys[row] = Key(entry); out.labels[row] = entry.line.text; ++out.count;
            if (out.keys[row] == CurrentCatalog().selected) out.selectedSlot = static_cast<std::int32_t>(row);
        }
        const auto found = std::find_if(CurrentCatalog().entries.begin(), CurrentCatalog().entries.end(), [&](const auto& e) { return Key(e) == CurrentCatalog().selected; });
        if (found != CurrentCatalog().entries.end()) out.text = found->line.text;
        if (mode_ == DialogueMode::CustomText) out.text = manualText_;
        return out;
    }
}
