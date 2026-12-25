#include "Skyrim/ActorSpeechBridge.h"
#include "Control/DialoguePlayerPolicy.h"

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

static_assert(CINEMA_DIALOGUE_PLAYER_REV == 0x0003);
static_assert(CINEMA_DIALOGUE_PLAYBACK_REV == 0x0007);

namespace Cinema::Skyrim
{
    namespace
    {
        // Pinned executable evidence: Character and PlayerCharacter share the
        // native response playback at 0x5E8700. Its 14-argument ABI is taken from
        // Actor::UpdateInDialogue at 0x5E8070, including all stack arguments.
        // No idle, listener, subtitle, or topic execution is requested here.
        using PlayVoice = float(RE::Actor*, const char*, RE::BSSoundHandle*, std::uint32_t,
            std::uint32_t, std::uint32_t, RE::TESIdleForm*, RE::TESIdleForm*, RE::TESObjectREFR*,
            bool, RE::BGSSoundOutput*, bool, bool, bool);
        REL::Relocation<PlayVoice> playVoice{ REL::Offset(0x005E8700) };
        using PrepareVoice = void(RE::Actor*, const char*, bool);
        REL::Relocation<PrepareVoice> prepareVoice{ REL::Offset(0x005E9D00) };
        using VoiceLoading = bool(RE::AIProcess*);
        REL::Relocation<VoiceLoading> voiceLoading{ REL::Offset(0x00650770) };
        using ClearVoice = void(RE::AIProcess*, RE::Actor*);
        REL::Relocation<ClearVoice> clearVoice{ REL::Offset(0x00650890) };
        using DestroyDialogueData = void(RE::DialogueItem*);
        REL::Relocation<DestroyDialogueData> destroyDialogueData{ REL::Offset(0x0056CB80) };

        // SE 1.5.97 PlayVoice only acquires Player FaceGen after its camera
        // predicate at 0x84B3F0 succeeds. FreeCamera (TFC) fails that predicate,
        // so audio starts with no FaceGen lip attachment. Copy the same engine
        // reference that PlayVoice normally copies at 0x5E8C23; never assign an
        // uncounted resource pointer or change the native camera state.
        using ReadyVoice = void*(RE::AIProcess*);
        REL::Relocation<ReadyVoice> readyVoice{ REL::Offset(0x006507B0) };
        using CopyLipReference = void(std::uint64_t*, void* const*);
        REL::Relocation<CopyLipReference> copyLipReference{ REL::Offset(0x003C5D30) };
        // Native phoneme-only sampling: source values@0x130 and clock@0x12C.
        // No Actor/Player Update, expression transition, blink or bone update.
        using DialoguePhonemes = bool(RE::BSFaceGenAnimationData*, float);
        REL::Relocation<DialoguePhonemes> dialoguePhonemes{ REL::Offset(0x003C26F0) };
        using ApplyFace = void(RE::BSFaceGenNiNode*, bool);
        REL::Relocation<ApplyFace> applyFace{ RELOCATION_ID(26407, 26988) };
        constexpr std::uint32_t kPhonemes = 16;

        [[nodiscard]] bool PhonemesAvailable(const RE::BSFaceGenKeyframeMultiple& channel) noexcept
        {
            return channel.values && channel.count == kPhonemes;
        }

        [[nodiscard]] bool LipFaceAvailable(RE::BSFaceGenAnimationData* face, RE::BSFaceGenNiNode* node) noexcept
        {
            return face && node && node->GetRuntimeData().animationData.get() == face &&
                PhonemesAvailable(face->unk120) && PhonemesAvailable(face->unk140) &&
                PhonemesAvailable(face->phenomeKeyFrame);
        }

        [[nodiscard]] float FaceValue(float value) noexcept
        {
            return std::isfinite(value) ? std::clamp(value, 0.0F, 1.0F) : 0.0F;
        }

        [[nodiscard]] bool Executable(std::uintptr_t address) noexcept
        {
            MEMORY_BASIC_INFORMATION info{};
            if (!address || !VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) || info.State != MEM_COMMIT) return false;
            const auto access = info.Protect & 0xFFU;
            return access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY;
        }

        struct ResponseScope final
        {
            RE::DialogueItem data;
            ResponseScope(RE::TESTopicInfo* info, RE::Actor* actor) :
                data(info->parentTopic->ownerQuest, info->parentTopic, info, actor) {}
            ~ResponseScope()
            {
                // CommonLib's default DialogueItem destructor frees list nodes
                // but not the native-allocated DialogueResponse/text objects.
                // Skyrim's destructor frees both and empties the list, so the
                // following C++ member destruction is harmless.
                destroyDialogueData(&data);
            }
        };

        [[nodiscard]] RE::Actor* Resolve(const ActorSpeechLease& lease, RE::NiPointer<RE::Actor>& keepAlive) noexcept
        {
            keepAlive = lease.actor.get();
            auto* actor = keepAlive.get();
            return actor && actor->GetFormID() == lease.actorId ? actor : nullptr;
        }

        [[nodiscard]] bool KnownEmptyVoiceLip(const std::string& voice)
        {
            const auto stem = Control::DialoguePolicy::ResourceStem(voice);
            if (stem.empty()) return false;
            // Probe only on Play through the same VFS as native playback.
            // A sidecar preserves deferred loading; unknown headers never
            // suppress a potentially valid track or deny audio.
            RE::BSResourceNiBinaryStream sidecar(stem + ".lip");
            if (sidecar.good()) return false;
            RE::BSResourceNiBinaryStream fuz(stem + ".fuz");
            std::uint32_t header[3]{};
            return fuz.good() && fuz.read(header, 3) &&
                Control::DialoguePolicy::KnownEmptyFuzLip(header[0], header[1], header[2], false);
        }

        [[nodiscard]] bool RetireActorSpeechLip(ActorSpeechLease& lease, RE::Actor* actor, bool current) noexcept
        {
            bool retired = false;
            const bool sameFace = actor && actor->GetFaceGenAnimationData() == lease.face.get();
            if (lease.face && lease.lipResource) {
                auto* face = lease.face.get();
                RE::BSSpinLockGuard guard(face->lock);
                if (Control::DialoguePolicy::MayRetireLip(current, sameFace,
                        lease.lipResource, static_cast<std::uintptr_t>(face->unk228))) {
                    void* empty = nullptr;
                    copyLipReference(&face->unk228, &empty);
                    for (std::uint32_t i = 0; i < kPhonemes; ++i) {
                        if (PhonemesAvailable(face->unk120)) face->unk120.SetValue(i, 0.0F);
                        if (lease.wrotePhonemes && PhonemesAvailable(face->unk140) &&
                            PhonemesAvailable(face->phenomeKeyFrame) && Control::DialoguePolicy::MayRestorePhoneme(
                                face->unk140.values[i], lease.writtenPhonemes[i])) {
                            face->unk140.SetValue(i, FaceValue(face->phenomeKeyFrame.values[i]));
                        }
                    }
                    face->unk120.unk0C = 0.0F;
                    retired = true;
                }
            }
            return retired;
        }

        void UploadRetiredActorSpeechLip(const ActorSpeechLease& lease, RE::Actor* actor, bool retired) noexcept
        {
            if (retired && actor && actor->GetFaceGenAnimationData() == lease.face.get() &&
                actor->GetFaceNodeSkinned() == lease.faceNode.get() &&
                LipFaceAvailable(lease.face.get(), lease.faceNode.get())) {
                applyFace(lease.faceNode.get(), true);
            }
        }

        void SuspendActorSpeechLip(ActorSpeechLease& lease, RE::Actor* actor, const char* reason, float elapsed) noexcept
        {
            const bool retired = RetireActorSpeechLip(lease, actor, ActorSpeechLeaseCurrent(lease));
            UploadRetiredActorSpeechLip(lease, actor, retired);
            spdlog::info("M1_DIALOGUE_PLAYER lip=DETACHED actor={:08X} reason={} elapsed={:.3f} audioContinues=1 lipCleared={} ticks={}",
                lease.actorId, reason, elapsed, retired ? 1 : 0, lease.lipTicks);
            // Do not reattach a track that native has already retired, nor
            // write to a replacement head/lip. Audio keeps its exact lease.
            lease.lipRequested = false;
            lease.lipResource = 0;
            lease.wrotePhonemes = false;
        }

        [[nodiscard]] bool BindActorSpeechLip(ActorSpeechLease& lease, RE::Actor* actor, float elapsed) noexcept
        {
            if (!lease.lipRequested || lease.lipResource) return true;
            if (!ActorSpeechLeaseCurrent(lease)) return false;
            auto* face = actor->GetFaceGenAnimationData();
            auto* node = actor->GetFaceNodeSkinned();
            const bool faceAvailable = LipFaceAvailable(face, node);
            const bool ready = readyVoice(lease.process) != nullptr;
            std::uint32_t flags = 0;
            // Pinned SE Entry<BSFaceGenLipData>: state/refcounts@0x0C,
            // payload@0x28. Read flags only while our process retains the entry.
            std::memcpy(&flags, static_cast<const std::byte*>(lease.resource) + 0x0C, sizeof(flags));
            if (lease.face && (face != lease.face.get() || node != lease.faceNode.get())) {
                lease.lipRequested = false;
                spdlog::warn("M1_DIALOGUE_PLAYER lip=UNAVAILABLE actor={:08X} reason=HEAD_REPLACED audioContinues=1", lease.actorId);
                return true;
            }
            bool nativeAttached = false;
            Control::DialoguePolicy::LipBinding decision = Control::DialoguePolicy::LipBinding::Wait;
            if (face) {
                RE::BSSpinLockGuard guard(face->lock);
                decision = Control::DialoguePolicy::PlanLipBinding(lease.lipRequested, ready, faceAvailable,
                    reinterpret_cast<std::uintptr_t>(lease.resource), static_cast<std::uintptr_t>(face->unk228));
                if (decision == Control::DialoguePolicy::LipBinding::Bind) {
                    nativeAttached = face->unk228 == reinterpret_cast<std::uintptr_t>(lease.resource);
                    if (!nativeAttached) {
                        copyLipReference(&face->unk228, &lease.resource);
                        face->unk120.unk0C = 0.0F;
                    }
                    lease.face = RE::NiPointer<RE::BSFaceGenAnimationData>(face);
                    lease.faceNode = RE::NiPointer<RE::BSFaceGenNiNode>(node);
                    lease.lipResource = static_cast<std::uintptr_t>(face->unk228);
                }
            }
            if (decision == Control::DialoguePolicy::LipBinding::PreserveForeign) {
                lease.lipRequested = false;
                spdlog::warn("M1_DIALOGUE_PLAYER lip=UNAVAILABLE actor={:08X} reason=FOREIGN_LIP audioContinues=1", lease.actorId);
            } else if (lease.lipResource) {
                spdlog::info("M1_DIALOGUE_PLAYER lip=BOUND actor={:08X} resource=0x{:X} ready=1 nativeAttached={} repaired={} elapsed={:.3f} state={} face={:p}",
                    lease.actorId, lease.lipResource, nativeAttached ? 1 : 0, nativeAttached ? 0 : 1,
                    elapsed, (flags >> 28U) & 7U, static_cast<void*>(face));
            } else if (lease.lipWaitLogTime < 0.0F || elapsed - lease.lipWaitLogTime >= 1.0F) {
                lease.lipWaitLogTime = elapsed;
                spdlog::info("M1_DIALOGUE_PLAYER lip=WAIT actor={:08X} elapsed={:.3f} ready={} nativeLoading={} state={} flags=0x{:08X} face={} audioContinues=1",
                    lease.actorId, elapsed, ready ? 1 : 0, ActorSpeechLoading(lease) ? 1 : 0,
                    (flags >> 28U) & 7U, flags, faceAvailable ? 1 : 0);
            }
            return true;
        }
    }

    bool SpeechBridgeReady() noexcept
    {
        static const bool ready = Executable(playVoice.address()) && Executable(prepareVoice.address()) &&
            Executable(voiceLoading.address()) && Executable(clearVoice.address()) && Executable(destroyDialogueData.address()) &&
            Executable(readyVoice.address()) && Executable(copyLipReference.address()) &&
            Executable(dialoguePhonemes.address()) && Executable(applyFace.address());
        return ready;
    }

    std::vector<ActorSpeechLine> ReadActorSpeechLines(RE::TESTopicInfo* info, RE::Actor* actor)
    {
        std::vector<ActorSpeechLine> lines;
        if (!SpeechBridgeReady() || !info || !actor || !info->parentTopic || !info->parentTopic->ownerQuest || info->IsDeleted()) return lines;
        ResponseScope scope(info, actor);
        std::uint32_t ordinal = 0;
        for (const auto* response : scope.data.responses) {
            const auto index = ordinal++;
            if (!response || ordinal > 256U) break;
            const auto* text = response->text.c_str();
            const auto* voice = response->voice.c_str();
            if (!text || !*text || !voice || !*voice || response->voiceSound) continue;
            ActorSpeechLine line{};
            line.info = info->GetFormID(); line.response = index;
            line.text = text; line.voice = voice;
            line.emotion = static_cast<std::uint32_t>(response->animFaceArchType.get());
            line.intensity = std::min<std::uint32_t>(response->percent, 100U);
            line.lip = response->soundLip;
            lines.push_back(std::move(line));
        }
        return lines;
    }

    bool VoiceAssetExists(const std::string& voice)
    {
        const auto stem = Control::DialoguePolicy::ResourceStem(voice);
        if (stem.empty()) return false;
        // Replace the engine's WAV extension; do not append .fuz to .wav.
        for (const auto* extension : { ".fuz", ".wav", ".xwm" }) {
            RE::BSResourceNiBinaryStream stream(stem + extension);
            if (stream.good()) return true;
        }
        return false;
    }

    std::uint32_t ActorVoiceBusyReasons(RE::Actor* actor) noexcept
    {
        const auto* process = actor ? actor->GetActorRuntimeData().currentProcess : nullptr;
        const auto* high = process ? process->high : nullptr;
        if (!high) return Control::DialoguePolicy::VoiceBusyMask(false, false, false, false, false, false);
        auto* face = actor->GetFaceGenAnimationData();
        return Control::DialoguePolicy::VoiceBusyMask(true, face && face->unk228 != 0,
            high->soundHandles[0].IsPlaying(), high->unk3B8 != nullptr,
            high->greetTopic.get() != nullptr, actor->extraList.GetByType<RE::ExtraSayToTopicInfo>() != nullptr);
    }

    bool ActorVoiceBusy(RE::Actor* actor) noexcept
    {
        return ActorVoiceBusyReasons(actor) != 0;
    }

    bool PrepareActorSpeech(RE::Actor* actor, const ActorSpeechLine& line, ActorSpeechLease& lease) noexcept
    {
        if (!SpeechBridgeReady() || !actor || !actor->Get3D() || ActorVoiceBusy(actor) || line.voice.empty()) return false;
        auto* process = actor->GetActorRuntimeData().currentProcess;
        lease = {};
        lease.actor = actor->GetHandle(); lease.actorId = actor->GetFormID();
        lease.process = process; lease.high = process->high;
        lease.expectedSound = lease.high->soundHandles[0].soundID;
        // This native bool selects immediate versus queued resource loading;
        // it is not the INFO lip toggle. Both paths resolve LIP/FUZ internally.
        // Request without blocking Main; native audio keeps its original path.
        prepareVoice(actor, line.voice.c_str(), false);
        lease.resource = lease.high->unk3B8;
        lease.prepared = lease.resource != nullptr;
        return lease.prepared;
    }

    bool ActorSpeechLeaseCurrent(const ActorSpeechLease& lease) noexcept
    {
        RE::NiPointer<RE::Actor> actorPtr;
        auto* actor = Resolve(lease, actorPtr);
        auto* process = actor ? actor->GetActorRuntimeData().currentProcess : nullptr;
        const auto* high = process ? process->high : nullptr;
        return lease.prepared && Control::DialoguePolicy::OwnsVoiceLane(
            process == lease.process && high == lease.high,
            reinterpret_cast<std::uintptr_t>(lease.resource), reinterpret_cast<std::uintptr_t>(high ? high->unk3B8 : nullptr),
            lease.expectedSound, high ? high->soundHandles[0].soundID : RE::BSSoundHandle::kInvalidID);
    }

    bool ActorSpeechLoading(const ActorSpeechLease& lease) noexcept
    {
        return ActorSpeechLeaseCurrent(lease) && voiceLoading(lease.process);
    }

    bool StartActorSpeech(const ActorSpeechLine& line, ActorSpeechLease& lease, float& duration) noexcept
    {
        if (!ActorSpeechLeaseCurrent(lease)) return false;
        RE::NiPointer<RE::Actor> actorPtr;
        auto* actor = Resolve(lease, actorPtr);
        if (!actor || !actor->Get3D()) return false;
        auto* face = actor->GetFaceGenAnimationData();
        auto* node = actor->GetFaceNodeSkinned();
        const bool emptyLip = line.lip && KnownEmptyVoiceLip(line.voice);
        lease.lipRequested = line.lip && !emptyLip;
        if (line.lip && LipFaceAvailable(face, node)) {
            lease.face = RE::NiPointer<RE::BSFaceGenAnimationData>(face);
            lease.faceNode = RE::NiPointer<RE::BSFaceGenNiNode>(node);
        }
        lease.originalEmotion = actor->GetEmotionType();
        lease.originalIntensity = actor->GetEmotionValue();
        lease.writtenEmotion = line.emotion; lease.writtenIntensity = line.intensity;
        lease.touchedEmotion = true;
        duration = playVoice(actor, line.voice.c_str(), &lease.sound, line.emotion,
            line.intensity, static_cast<std::uint32_t>(line.text.size()),
            nullptr, nullptr, nullptr, false, nullptr, false, false, false);
        // Retain an attachment that native playback already made, including
        // the error path, so Release can retire only this counted reference.
        if (lease.face) {
            RE::BSSpinLockGuard guard(lease.face->lock);
            if (lease.face->unk228 == reinterpret_cast<std::uintptr_t>(lease.resource))
                lease.lipResource = static_cast<std::uintptr_t>(lease.face->unk228);
        }
        if (!lease.sound.IsValid()) return false;
        // Native playback itself publishes this handle to HighProcess::soundHandles[0].
        // Verify that publication rather than manually writing the speech lane.
        lease.expectedSound = lease.sound.soundID;
        lease.started = true;
        if (!ActorSpeechLeaseCurrent(lease)) return false;
        if (lease.lipResource) {
            spdlog::info("M1_DIALOGUE_PLAYER lip=BOUND actor={:08X} resource=0x{:X} ready={} nativeAttached=1 repaired=0 elapsed=0 face={:p}",
                lease.actorId, lease.lipResource, readyVoice(lease.process) ? 1 : 0, static_cast<void*>(lease.face.get()));
        }
        if (emptyLip) {
            spdlog::info("M1_DIALOGUE_PLAYER lip=ABSENT actor={:08X} info={:08X} response={} reason=EMPTY_FUZ_PAYLOAD audioContinues=1",
                lease.actorId, line.info, line.response);
        }
        actor->SetSpeakingDone(false);
        if (!std::isfinite(duration) || duration <= 0.0F) duration = 30.0F;
        return true;
    }

    bool AdvanceActorSpeech(ActorSpeechLease& lease, float elapsed) noexcept
    {
        RE::NiPointer<RE::Actor> actorPtr;
        auto* actor = Resolve(lease, actorPtr);
        if (!lease.started || !actor || !ActorSpeechLeaseCurrent(lease)) return false;
        if (!BindActorSpeechLip(lease, actor, elapsed)) return false;
        if (!lease.lipRequested) {
            if (lease.lipResource) SuspendActorSpeechLip(lease, actor, "LIP_NOT_REQUESTED", elapsed);
            return true;
        }
        if (!lease.lipResource) return true;  // Pending/missing lip keeps audio playing.
        auto* face = actor->GetFaceGenAnimationData();
        auto* node = actor->GetFaceNodeSkinned();
        const bool sameFace = face == lease.face.get() && node == lease.faceNode.get();
        if (!sameFace || !LipFaceAvailable(face, node)) {
            SuspendActorSpeechLip(lease, actor, sameFace ? "PHONEMES_UNAVAILABLE" : "HEAD_REPLACED", elapsed);
            return true;
        }
        float before = 0, after = 0, sourcePeak = 0, finalPeak = 0;
        float catchup = 0;
        const char* suspended = nullptr;
        {
            RE::BSSpinLockGuard guard(face->lock);
            const auto continuation = Control::DialoguePolicy::PlanLipContinuation(ActorSpeechLeaseCurrent(lease),
                sameFace, true, lease.lipResource, static_cast<std::uintptr_t>(face->unk228));
            if (continuation == Control::DialoguePolicy::LipContinuation::VoiceLost) return false;
            if (continuation == Control::DialoguePolicy::LipContinuation::AudioOnly) {
                suspended = face->unk228 == 0 ? "NATIVE_LIP_FINISHED" : "FOREIGN_LIP";
            } else {
                before = face->unk120.unk0C;
                catchup = Control::DialoguePolicy::LipCatchup(elapsed, before);
                if (catchup > 0.0F) {
                    (void)dialoguePhonemes(face, catchup);
                    face->unk120.isUpdated = false;
                    ++lease.lipCatchups;
                }
                after = face->unk120.unk0C;
                for (std::uint32_t i = 0; i < kPhonemes; ++i) {
                    const float automatic = FaceValue(face->unk120.values[i]);
                    const float manual = FaceValue(face->phenomeKeyFrame.values[i]);
                    // Match MfgFix's source/manual composition: explicit manual
                    // phonemes remain above the automatic dialogue source.
                    const float composed = manual != 0.0F ? manual : automatic;
                    face->unk140.SetValue(i, composed);
                    lease.writtenPhonemes[i] = composed;
                    sourcePeak = std::max(sourcePeak, automatic);
                    finalPeak = std::max(finalPeak, composed);
                }
                lease.wrotePhonemes = true;
                ++lease.lipTicks;
            }
        }
        if (suspended) {
            SuspendActorSpeechLip(lease, actor, suspended, elapsed);
            return true;
        }
        // Upload only the composed values to this exact skinned face. Native
        // source clocks that already advanced receive no second delta.
        applyFace(node, true);
        if (lease.lipLogTime < 0.0F || elapsed - lease.lipLogTime >= 1.0F) {
            lease.lipLogTime = elapsed;
            spdlog::info("M1_DIALOGUE_PLAYER lip=ADVANCE actor={:08X} elapsed={:.3f} before={:.3f} after={:.3f} catchup={:.3f} sourcePeak={:.4f} finalPeak={:.4f} ticks={} catchups={} driver=FILL_MISSING_NATIVE_TIME",
                lease.actorId, elapsed, before, after, catchup, sourcePeak, finalPeak, lease.lipTicks, lease.lipCatchups);
        }
        return true;
    }

    void ReleaseActorSpeech(ActorSpeechLease& lease, const char* reason) noexcept
    {
        const auto actorId = lease.actorId;
        const auto soundId = lease.sound.soundID;
        const bool current = ActorSpeechLeaseCurrent(lease);
        RE::NiPointer<RE::Actor> actorPtr;
        auto* actor = Resolve(lease, actorPtr);
        const bool lipRetired = RetireActorSpeechLip(lease, actor, current);
        auto* process = actor ? actor->GetActorRuntimeData().currentProcess : nullptr;
        auto* high = process ? process->high : nullptr;
        const bool clearSound = Control::DialoguePolicy::MayClearVoiceSound(
            process == lease.process && high == lease.high, lease.started,
            reinterpret_cast<std::uintptr_t>(lease.resource), reinterpret_cast<std::uintptr_t>(high ? high->unk3B8 : nullptr),
            lease.expectedSound, high ? high->soundHandles[0].soundID : RE::BSSoundHandle::kInvalidID);
        if (lease.started && lease.sound.IsValid()) (void)lease.sound.Stop();
        if (current && actor) {
            // ClearVoice is the narrow native resource/lip release, not
            // PauseCurrentDialogue/EndDialogue, which also execute topic and
            // listener handoffs. Only our matching process/resource/sound lane
            // is released, including a cancelled asynchronous load.
            clearVoice(lease.process, actor);
            if (lease.touchedEmotion &&
                static_cast<std::uint32_t>(actor->GetEmotionType()) == lease.writtenEmotion &&
                actor->GetEmotionValue() == lease.writtenIntensity) {
                actor->SetEmotionType(lease.originalEmotion);
                actor->SetEmotionValue(lease.originalIntensity);
            }
            if (lease.started) actor->SetSpeakingDone(true);
        }
        bool soundCleared = false;
        // ClearVoice retires the resource, not HighProcess's sound handle copy.
        // Stop() acts on lease.sound; clear the still-matching publication so
        // the next click cannot mistake our queued Stop for foreign speech.
        if (clearSound && high && process == actor->GetActorRuntimeData().currentProcess &&
            process->high == high && high->unk3B8 == nullptr && high->soundHandles[0].soundID == lease.expectedSound) {
            high->soundHandles[0] = RE::BSSoundHandle{};
            soundCleared = true;
        }
        UploadRetiredActorSpeechLip(lease, actor, lipRetired);
        const auto remainingBusy = actor ? ActorVoiceBusyReasons(actor) : 0x01U;
        if (lease.prepared || lease.started) {
            spdlog::info("M1_DIALOGUE_PLAYER voice=RELEASED actor={:08X} sound={} ownedLane={} reason={} foreignVoicePreserved={} lipCleared={} lipTicks={} lipCatchups={} soundCleared={} busyMask=0x{:02X}",
                actorId, soundId, current ? 1 : 0, reason ? reason : "UNKNOWN", current ? 0 : 1,
                lipRetired ? 1 : 0, lease.lipTicks, lease.lipCatchups, soundCleared ? 1 : 0, remainingBusy);
        }
        lease = {};
    }
}
