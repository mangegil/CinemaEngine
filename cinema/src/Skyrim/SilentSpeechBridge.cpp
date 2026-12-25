#include "Skyrim/SilentSpeechBridge.h"
#include <Windows.h>
#include <algorithm>
#include <cmath>

static_assert(CINEMA_SILENT_DIALOGUE_REV == 0x0001);

namespace Cinema::Skyrim
{
    namespace
    {
        // SE 1.5.97 TopicInfo prompt ABI, proved from the active executable:
        // INFO Load@391A90 stores RNAM in the native localized-string map;
        // dialogue choice construction@56DA60 calls HasPrompt(info), then
        // Prompt(info), otherwise TESTopic::TESFullName. These read-only calls
        // do not construct a DialogueItem, evaluate conditions, run fragments,
        // advance a quest, or acquire a native actor voice resource.
        using HasPrompt = bool(RE::TESTopicInfo*);
        using Prompt = const char*(RE::TESTopicInfo*);
        REL::Relocation<HasPrompt> hasPrompt{REL::Offset(0x00571E20)};
        REL::Relocation<Prompt> prompt{REL::Offset(0x00571D80)};
        using ApplyFace = void(RE::BSFaceGenNiNode*, bool);
        REL::Relocation<ApplyFace> applyFace{RELOCATION_ID(26407, 26988)};

        [[nodiscard]] bool Executable(std::uintptr_t address) noexcept
        {
            MEMORY_BASIC_INFORMATION info{};
            if (!address || !VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) || info.State != MEM_COMMIT) return false;
            const auto access = info.Protect & 0xFFU;
            return access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY;
        }
        [[nodiscard]] bool Channels(const RE::BSFaceGenKeyframeMultiple& values) noexcept
        { return values.values && values.count == 16; }
        [[nodiscard]] bool FaceAvailable(RE::BSFaceGenAnimationData* face, RE::BSFaceGenNiNode* node) noexcept
        {
            return face && node && node->GetRuntimeData().animationData.get() == face &&
                Channels(face->unk120) && Channels(face->unk140) && Channels(face->phenomeKeyFrame);
        }
        [[nodiscard]] RE::Actor* Resolve(const SilentSpeechLease& lease, RE::NiPointer<RE::Actor>& actor) noexcept
        {
            actor = lease.actor.get();
            return actor && actor->GetFormID() == lease.actorId ? actor.get() : nullptr;
        }
    }

    bool SilentSpeechBridgeReady() noexcept
    {
        return SpeechBridgeReady() && Executable(hasPrompt.address()) && Executable(prompt.address()) && Executable(applyFace.address());
    }

    PlayerDialogueText ReadPlayerDialogueText(RE::TESTopicInfo* info)
    {
        PlayerDialogueText out;
        if (!SilentSpeechBridgeReady() || !info || info->IsDeleted()) return out;
        auto* topic = info->parentTopic;
        if (!topic || topic->IsDeleted() || !topic->ownerQuest || topic->data.type != RE::DIALOGUE_TYPE::kPlayerDialogue) return out;
        out.infoOverride = hasPrompt(info);
        const auto* value = out.infoOverride ? prompt(info) : topic->GetFullName();
        if (value && *value) out.text = value;
        return out;
    }

    bool BeginSilentSpeech(RE::Actor* actor, Control::SilentDialoguePolicy::Plan plan, SilentSpeechLease& lease) noexcept
    {
        if (!SilentSpeechBridgeReady() || !actor || !actor->Get3D() || actor->IsDead() ||
            !plan.spoken || plan.seconds <= 0 || ActorVoiceBusyReasons(actor) != 0) return false;
        auto* face = actor->GetFaceGenAnimationData();
        auto* node = actor->GetFaceNodeSkinned();
        if (!FaceAvailable(face, node)) return false;
        lease = {};
        lease.actor = actor->GetHandle(); lease.actorId = actor->GetFormID();
        lease.face = RE::NiPointer<RE::BSFaceGenAnimationData>(face);
        lease.faceNode = RE::NiPointer<RE::BSFaceGenNiNode>(node);
        lease.plan = std::move(plan);
        {
            RE::BSSpinLockGuard guard(face->lock);
            if (face->unk228 != 0) { lease = {}; return false; }
            for (std::size_t i = 0; i < 16; ++i) lease.baseline[i] = lease.written[i] = face->unk140.values[i];
        }
        lease.active = true;
        spdlog::info("M1_SILENT_DIALOGUE face=BOUND actor={:08X} face={:p} node={:p} seconds={:.3f} cues={} voiceLease=0",
            lease.actorId, static_cast<void*>(face), static_cast<void*>(node), lease.plan.seconds, lease.plan.cues.size());
        return true;
    }

    bool AdvanceSilentSpeech(SilentSpeechLease& lease, float seconds) noexcept
    {
        RE::NiPointer<RE::Actor> actorPtr;
        auto* actor = Resolve(lease, actorPtr);
        if (!lease.active || !actor || !actor->Get3D() || actor->IsDead() || ActorVoiceBusyReasons(actor) != 0) return false;
        auto* face = actor->GetFaceGenAnimationData();
        auto* node = actor->GetFaceNodeSkinned();
        if (face != lease.face.get() || node != lease.faceNode.get() || !FaceAvailable(face, node)) return false;
        const auto sample = Control::SilentDialoguePolicy::Sample(lease.plan, seconds, lease.cursor);
        float peak = 0;
        {
            RE::BSSpinLockGuard guard(face->lock);
            if (face->unk228 != 0) return false;
            for (std::size_t i = 0; i < 16; ++i) {
                // Preserve the user/manual layer and any current native source.
                // Silence owns final presentation only, never phenomeKeyFrame,
                // native unk120 time/data, expressions, blink, or voice lane.
                const float base = Control::SilentDialoguePolicy::Base(face->phenomeKeyFrame.values[i], face->unk120.values[i]);
                lease.written[i] = Control::SilentDialoguePolicy::Mix(base, sample[i]);
                face->unk140.SetValue(static_cast<std::uint32_t>(i), lease.written[i]);
                peak = std::max(peak, sample[i]);
            }
            ++lease.ticks;
        }
        applyFace(node, true);
        const bool firstPhoneme = !lease.sawPhoneme && peak > .001F;
        if (firstPhoneme) lease.sawPhoneme = true;
        if (lease.lastLog < 0 || firstPhoneme || seconds - lease.lastLog >= 2.0F) {
            lease.lastLog = seconds;
            spdlog::info("M1_SILENT_DIALOGUE face=ADVANCE actor={:08X} elapsed={:.3f} peak={:.4f} ticks={} voiceLease=0",
                lease.actorId, seconds, peak, lease.ticks);
        }
        return true;
    }

    void ReleaseSilentSpeech(SilentSpeechLease& lease, const char* reason) noexcept
    {
        if (!lease.active) { lease = {}; return; }
        RE::NiPointer<RE::Actor> actorPtr;
        auto* actor = Resolve(lease, actorPtr);
        auto* face = lease.face.get();
        auto* node = lease.faceNode.get();
        const bool sameFace = actor && actor->GetFaceGenAnimationData() == face && actor->GetFaceNodeSkinned() == node;
        const bool foreignSpeech = actor && ActorVoiceBusyReasons(actor) != 0;
        std::uint32_t restored = 0;
        if (FaceAvailable(face, node)) {
            RE::BSSpinLockGuard guard(face->lock);
            for (std::size_t i = 0; i < 16; ++i) {
                // A retained old head may restore its matching final writes;
                // a native speaker/replacement head keeps its active output.
                if (Control::SilentDialoguePolicy::MayRestore(node->GetRuntimeData().animationData.get() == face,
                        face->unk228 != 0 || (sameFace && foreignSpeech), face->unk140.values[i], lease.written[i])) {
                    const float base = Control::SilentDialoguePolicy::Base(face->phenomeKeyFrame.values[i], face->unk120.values[i]);
                    face->unk140.SetValue(static_cast<std::uint32_t>(i), base);
                    ++restored;
                }
            }
        }
        if (restored && sameFace && FaceAvailable(face, node)) applyFace(node, true);
        spdlog::info("M1_SILENT_DIALOGUE face=RELEASED actor={:08X} reason={} restored={} ticks={} foreignSpeechPreserved={} voiceLease=0",
            lease.actorId, reason ? reason : "UNKNOWN", restored, lease.ticks, foreignSpeech ? 1 : 0);
        lease = {};
    }
}
