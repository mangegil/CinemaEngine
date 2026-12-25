#pragma once

#include "RE/Skyrim.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Cinema::Skyrim
{
    struct ActorSpeechLine final
    {
        RE::FormID info{};
        std::uint32_t response{};
        std::string text;
        std::string voice;
        std::uint32_t emotion{};
        std::uint32_t intensity{};
        bool lip{};
    };

    struct ActorSpeechLease final
    {
        RE::ActorHandle actor;
        RE::FormID actorId{};
        RE::AIProcess* process{};
        RE::HighProcessData* high{};
        void* resource{};
        std::uint32_t expectedSound{ RE::BSSoundHandle::kInvalidID };
        RE::BSSoundHandle sound;
        RE::EmotionType originalEmotion{};
        std::uint32_t originalIntensity{}, writtenEmotion{}, writtenIntensity{};
        bool touchedEmotion{};
        bool prepared{};
        bool started{};
        bool lipRequested{};
        // Retain the exact FaceGen generation until cleanup, including unload.
        RE::NiPointer<RE::BSFaceGenAnimationData> face;
        RE::NiPointer<RE::BSFaceGenNiNode> faceNode;
        std::uintptr_t lipResource{};
        std::array<float, 16> writtenPhonemes{};
        bool wrotePhonemes{};
        float lipLogTime{ -1.0F };
        float lipWaitLogTime{ -1.0F };
        std::uint32_t lipTicks{}, lipCatchups{};
    };

    // Locked to the project's Skyrim 1.5.97 gate. Reading INFO responses does
    // not dispatch Say, topic fragments, conditions, scenes, or quest stages.
    [[nodiscard]] bool SpeechBridgeReady() noexcept;
    [[nodiscard]] std::vector<ActorSpeechLine> ReadActorSpeechLines(RE::TESTopicInfo* info, RE::Actor* actor);
    [[nodiscard]] bool VoiceAssetExists(const std::string& stem);
    // Bits: 1=no process, 2=lip, 4=sound, 8=resource, 16=greeting, 32=SayTo.
    [[nodiscard]] std::uint32_t ActorVoiceBusyReasons(RE::Actor* actor) noexcept;
    [[nodiscard]] bool ActorVoiceBusy(RE::Actor* actor) noexcept;
    [[nodiscard]] bool PrepareActorSpeech(RE::Actor* actor, const ActorSpeechLine& line, ActorSpeechLease& lease) noexcept;
    [[nodiscard]] bool ActorSpeechLoading(const ActorSpeechLease& lease) noexcept;
    [[nodiscard]] bool ActorSpeechLeaseCurrent(const ActorSpeechLease& lease) noexcept;
    [[nodiscard]] bool StartActorSpeech(const ActorSpeechLine& line, ActorSpeechLease& lease, float& duration) noexcept;
    [[nodiscard]] bool AdvanceActorSpeech(ActorSpeechLease& lease, float elapsed) noexcept;
    void ReleaseActorSpeech(ActorSpeechLease& lease, const char* reason) noexcept;
}
