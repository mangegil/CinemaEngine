#include "Skyrim/PlayerVoiceBridge.h"

#include <Windows.h>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <unordered_set>

static_assert(CINEMA_PLAYER_VOICE_COMPAT_REV == 0x0003);

namespace Cinema::Skyrim
{
    namespace
    {
        namespace Policy = Control::PlayerVoicePolicy;
        // Discovery/resolution reads only active resources. FUZ playback
        // delegates to the accepted native speech bridge so its WAV request,
        // prepared FUZ resource, audio and authored LIP share one owned lease.
        // No topic, fragment, scene or third-party gameplay dispatch occurs.
        [[nodiscard]] bool Exists(std::string_view path)
        {
            RE::BSResourceNiBinaryStream resource{std::string(path)};
            return resource.good();
        }
        [[nodiscard]] std::optional<std::string> SmallResource(const std::string& path)
        {
            RE::BSResourceNiBinaryStream resource(path);
            if (!resource.good() || !resource.stream || resource.stream->totalSize > Policy::kMaxMetadataBytes) return {};
            std::string text(resource.stream->totalSize, '\0');
            return resource.read(text.data(), static_cast<std::uint32_t>(text.size())) ? std::optional(std::move(text)) : std::nullopt;
        }
        [[nodiscard]] std::optional<PlayerVoiceAsset> Asset(std::string path)
        {
            path = Policy::NormalizeAudioPath(std::move(path)); if (path.empty()) return {};
            RE::BSResourceNiBinaryStream resource(path);
            if (!resource.good() || !resource.stream) return {};
            const auto size = resource.stream->totalSize;
            std::vector<std::uint8_t> header(std::min<std::size_t>(size, Policy::kHeaderBytes));
            if (header.empty() || !resource.read(header.data(), static_cast<std::uint32_t>(header.size()))) return {};
            if (auto seconds = Policy::Duration(header, size)) return PlayerVoiceAsset{std::move(path), *seconds};
            spdlog::warn("M1_PLAYER_VOICE asset=INVALID_HEADER path='{}' bytes={}", path, size);
            return {};
        }
        [[nodiscard]] std::vector<Policy::Record> RecordCandidates(RE::FormID id)
        {
            std::vector<Policy::Record> records;
            auto add = [&](RE::TESForm* form) {
                if (!form) return;
                for (auto index : {0, -1}) {
                    auto* file = form->GetFile(index); if (!file) continue;
                    const auto local = form->GetLocalFormID();
                    const std::string plugin(file->fileName);
                    if (std::none_of(records.begin(), records.end(), [&](const auto& r) { return r.local == local && r.plugin == plugin; }))
                        records.push_back({plugin, local});
                }
            };
            auto* form = RE::TESForm::LookupByID(id); add(form);
            if (auto* topic = form ? form->As<RE::TESTopic>() : nullptr) {
                for (std::uint32_t i = 0; topic->topicInfos && i < topic->numTopicInfos && i < 16; ++i) add(topic->topicInfos[i]);
            } else if (auto* info = form ? form->As<RE::TESTopicInfo>() : nullptr) add(info->parentTopic);
            return records;
        }
    }

    PlayerVoiceCatalog ReadPlayerVoiceCatalog()
    {
        PlayerVoiceCatalog out; out.initialized = true;
        std::vector<std::string> frameworks;
        auto native = [&](const char* label, std::initializer_list<const wchar_t*> modules,
            std::initializer_list<const char*> files) {
            const bool loaded = std::any_of(modules.begin(), modules.end(), [](const auto* module) {
                return GetModuleHandleW(module) != nullptr;
            });
            const bool installed = loaded || std::any_of(files.begin(), files.end(), [](const auto* file) { return Exists(file); });
            if (installed) frameworks.push_back(std::string(label) + " Installed" + (loaded ? "" : " (DLL not loaded)"));
        };
        native("Dragonborn ReVoiced", {L"DBReV.dll"}, {"SKSE\\Plugins\\DBReV.dll"});
        // The DBVO2 distribution uses DBVO.dll. Retain the existing aliases,
        // but collapse all module/file evidence into one truthful status row.
        native("DBVO2", {L"DBVO.dll", L"DBVO2.dll", L"DragonbornVoiceOver.dll"},
            {"SKSE\\Plugins\\DBVO.dll", "SKSE\\Plugins\\DBVO2.dll", "SKSE\\Plugins\\DragonbornVoiceOver.dll"});
        if (Exists("DBVO.esp") && Exists("Scripts\\DBVO_Script_MCM.pex")) frameworks.push_back("DBVO Installed");
        if (!frameworks.empty()) {
            out.installation.clear();
            for (const auto& f : frameworks) { if (!out.installation.empty()) out.installation += " | "; out.installation += f; }
        }
        struct Directory final { const char* path; Policy::Format format; };
        // std::filesystem sees MO2's active USVFS Data view and Vortex's
        // deployed Data view. Never read the manager's staging/mod directories.
        std::unordered_set<std::uint64_t> seen;
        for (const auto& directory : {Directory{"DragonbornVoiceOver/voice_packs", Policy::Format::Legacy},
            Directory{"DBReV/voice_packs", Policy::Format::ReVoiced}, Directory{"SKSE/Plugins/DBVO2/voice_packs", Policy::Format::DBVO2}}) {
            std::error_code error;
            std::vector<std::filesystem::path> files;
            const std::filesystem::path folder = std::filesystem::path("Data") / directory.path;
            auto it = std::filesystem::directory_iterator(folder, error);
            const auto end = std::filesystem::directory_iterator{};
            for (std::size_t visited = 0; !error && it != end && visited < 512; ++visited, it.increment(error)) {
                if (Policy::Lower(it->path().extension().string()) == ".json") files.push_back(it->path());
            }
            std::sort(files.begin(), files.end());
            for (const auto& file : files) {
                if (out.packs.size() >= Policy::kMaxPacks) break;
                const auto relative = file.lexically_relative("Data").string();
                const auto text = SmallResource(relative);
                const auto pack = text ? Policy::Metadata(*text, directory.format) : std::nullopt;
                if (!pack) { ++out.rejected; spdlog::warn("M1_PLAYER_VOICE pack=UNSUPPORTED_METADATA path='{}'", relative); continue; }
                if (seen.insert(pack->key).second) {
                    out.packs.push_back(*pack);
                    spdlog::info("M1_PLAYER_VOICE pack=AVAILABLE name='{}' id='{}' format={} key={:016X}", pack->name, pack->id,
                        static_cast<unsigned>(pack->format), pack->key);
                }
            }
        }
        std::sort(out.packs.begin(), out.packs.end(), [](const auto& a, const auto& b) {
            const auto lowerA = Policy::Lower(a.name), lowerB = Policy::Lower(b.name);
            return lowerA != lowerB ? lowerA < lowerB : a.key < b.key;
        });
        if (frameworks.empty() && !out.packs.empty()) out.installation = "Voice packs installed (framework not active)";
        spdlog::info("M1_PLAYER_VOICE catalog=READY installation='{}' voices={} rejected={} activeDataOnly=1", out.installation, out.packs.size(), out.rejected);
        return out;
    }

    std::optional<PlayerVoiceAsset> ResolvePlayerVoiceAsset(const Policy::Pack& pack, std::string_view text, RE::FormID record)
    {
        if (!Policy::SafeId(pack.id)) return {};
        if (pack.format == Policy::Format::ReVoiced) {
            // Native DBReV layout is published by its author's API example.
            // Probe DIAL/INFO and origin/override candidates, including ESL
            // local IDs. Retain values only; do not execute a dialogue topic.
            for (const auto& r : RecordCandidates(record)) {
                char name[40]{}; std::snprintf(name, sizeof(name), "dbrev_line_%08x.fuz", r.local);
                if (auto asset = Asset("Sound\\DBReV\\" + pack.id + "\\" + r.plugin + "\\" + name)) return asset;
            }
            return {};
        }
        // DBVO2 can consume the same legacy packs from the legacy directory.
        // A native2 pack is never assigned a guessed hash/form-ID filename:
        // only an existing exact text filename can match on this adapter.
        for (const auto& name : Policy::LegacyNames(text)) {
            for (const auto* extension : {".fuz", ".wav", ".xwm"})
                if (auto asset = Asset("Sound\\DBVO\\" + pack.id + "\\" + name + extension)) return asset;
        }
        return {};
    }

    bool PreparePlayerVoice(RE::Actor* actor, const PlayerVoiceAsset& asset,
        std::string_view text, PlayerVoiceLease& lease) noexcept
    {
        if (!actor || !actor->Get3D() || actor->IsDead() || ActorVoiceBusyReasons(actor) != 0) return false;
        const auto path = Policy::NormalizeAudioPath(asset.path);
        if (path.empty() || asset.seconds <= 0) return false;
        lease = {}; lease.actor = actor->GetHandle(); lease.actorId = actor->GetFormID(); lease.path = path; lease.seconds = asset.seconds;
        lease.nativeFuz = Policy::Lower(path).ends_with(".fuz");
        if (lease.nativeFuz) {
            lease.nativeLine.voice = Policy::NativeVoicePath(path);
            lease.nativeLine.text = text; lease.nativeLine.lip = true;
            if (lease.nativeLine.voice.empty() || !PrepareActorSpeech(actor, lease.nativeLine, lease.nativeSpeech)) {
                ReleasePlayerVoice(lease, "PREPARE_FAILED"); return false;
            }
            lease.active = true;
            spdlog::info("M1_PLAYER_VOICE audio=PREPARE actor={:08X} seconds={:.3f} path='{}' request='{}' transport=NATIVE_FUZ ownedVoiceLane=1",
                lease.actorId, lease.seconds, lease.path, lease.nativeLine.voice);
            return true;
        }
        auto* audio = RE::BSAudioManager::GetSingleton(); if (!audio) { lease = {}; return false; }
        RE::BSResource::ID file{}; file.GenerateFromPath(path.c_str());
        // Plain WAV/XWM resources keep the independent raw-audio contract.
        audio->BuildSoundDataFromFile(lease.sound, file, 0x10U, 0x40);
        lease.active = lease.sound.IsValid();
        if (!lease.active || !lease.sound.SetPosition(actor->GetPosition()) || !lease.sound.SetVolume(1.0F) || !lease.sound.Play()) {
            ReleasePlayerVoice(lease, "START_FAILED"); return false;
        }
        lease.queued = true;
        spdlog::info("M1_PLAYER_VOICE audio=QUEUED actor={:08X} sound={} seconds={:.3f} path='{}' transport=RAW_AUDIO voiceLane=0",
            lease.actorId, lease.sound.soundID, lease.seconds, lease.path);
        return true;
    }

    bool PlayerVoiceLeaseCurrent(const PlayerVoiceLease& lease) noexcept
    {
        if (!lease.active) return false;
        if (!lease.nativeFuz) return true;
        auto actor = lease.actor.get();
        // Sound/resource/lip bits may belong to this exact lease. Greetings,
        // SayTo and missing-process bits never receive an ownership exemption.
        return actor && ActorSpeechLeaseCurrent(lease.nativeSpeech) &&
            (ActorVoiceBusyReasons(actor.get()) & 0x31U) == 0;
    }

    bool QueuePlayerVoiceIfReady(PlayerVoiceLease& lease) noexcept
    {
        if (!PlayerVoiceLeaseCurrent(lease)) return false;
        if (!lease.nativeFuz || lease.queued) return true;
        if (ActorSpeechLoading(lease.nativeSpeech)) return true;
        float nativeSeconds = 0;
        if (!StartActorSpeech(lease.nativeLine, lease.nativeSpeech, nativeSeconds)) return false;
        lease.sound = lease.nativeSpeech.sound; lease.queued = true;
        spdlog::info("M1_PLAYER_VOICE audio=QUEUED actor={:08X} sound={} seconds={:.3f} nativeSeconds={:.3f} path='{}' transport=NATIVE_FUZ ownedVoiceLane=1",
            lease.actorId, lease.sound.soundID, lease.seconds, nativeSeconds, lease.path);
        return true;
    }

    bool AdvancePlayerVoice(PlayerVoiceLease& lease, float elapsed) noexcept
    {
        if (!PlayerVoiceLeaseCurrent(lease)) return false;
        return !lease.nativeFuz || AdvanceActorSpeech(lease.nativeSpeech, elapsed);
    }

    void ReleasePlayerVoice(PlayerVoiceLease& lease, const char* reason) noexcept
    {
        if (lease.nativeFuz) {
            if (lease.active || lease.nativeSpeech.prepared || lease.nativeSpeech.started) {
                ReleaseActorSpeech(lease.nativeSpeech, reason);
                spdlog::info("M1_PLAYER_VOICE audio=RELEASE actor={:08X} sound={} reason={} transport=NATIVE_FUZ ownedVoiceLane=1",
                    lease.actorId, lease.sound.soundID, reason ? reason : "STOP");
            }
        } else if (lease.active) {
            const bool stopped = lease.sound.IsValid() && lease.sound.Stop();
            spdlog::info("M1_PLAYER_VOICE audio=RELEASE actor={:08X} sound={} reason={} stopped={} transport=RAW_AUDIO voiceLane=0",
                lease.actorId, lease.sound.soundID, reason ? reason : "STOP", stopped ? 1 : 0);
        }
        lease = {};
    }
}
