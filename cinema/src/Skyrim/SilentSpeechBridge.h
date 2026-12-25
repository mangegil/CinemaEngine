#pragma once

#include "Skyrim/ActorSpeechBridge.h"
#include "Control/SilentDialoguePolicy.h"

namespace Cinema::Skyrim
{
    struct PlayerDialogueText final { std::string text; bool infoOverride{}; };
    struct SilentSpeechLease final
    {
        RE::ActorHandle actor;
        RE::FormID actorId{};
        RE::NiPointer<RE::BSFaceGenAnimationData> face;
        RE::NiPointer<RE::BSFaceGenNiNode> faceNode;
        Control::SilentDialoguePolicy::Plan plan;
        Control::SilentDialoguePolicy::Phonemes baseline{}, written{};
        std::size_t cursor{};
        std::uint32_t ticks{};
        float lastLog{ -1.0F };
        bool active{}, sawPhoneme{};
    };
    [[nodiscard]] bool SilentSpeechBridgeReady() noexcept;
    [[nodiscard]] PlayerDialogueText ReadPlayerDialogueText(RE::TESTopicInfo* info);
    [[nodiscard]] bool BeginSilentSpeech(RE::Actor* actor, Control::SilentDialoguePolicy::Plan plan, SilentSpeechLease& lease) noexcept;
    [[nodiscard]] bool AdvanceSilentSpeech(SilentSpeechLease& lease, float seconds) noexcept;
    void ReleaseSilentSpeech(SilentSpeechLease& lease, const char* reason) noexcept;
}
