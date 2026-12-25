#pragma once

#include "Skyrim/ActorSpeechBridge.h"
#include "Control/PlayerVoicePolicy.h"

namespace Cinema::Skyrim
{
    struct PlayerVoiceCatalog final
    {
        bool initialized{};
        std::string installation{"No player voice framework detected"};
        std::vector<Control::PlayerVoicePolicy::Pack> packs;
        std::uint32_t rejected{};
    };
    struct PlayerVoiceAsset final { std::string path; float seconds{}; };
    struct PlayerVoiceLease final
    {
        RE::BSSoundHandle sound;
        RE::ActorHandle actor;
        RE::FormID actorId{};
        std::string path;
        float seconds{};
        // FUZ has an exact native resource/sound/FaceGen lease; PCM/XWM
        // retain the independent raw sound and accepted silent driver.
        ActorSpeechLease nativeSpeech;
        ActorSpeechLine nativeLine;
        bool active{}, started{}, nativeFuz{}, queued{};
    };
    [[nodiscard]] PlayerVoiceCatalog ReadPlayerVoiceCatalog();
    [[nodiscard]] std::optional<PlayerVoiceAsset> ResolvePlayerVoiceAsset(const Control::PlayerVoicePolicy::Pack& pack,
        std::string_view text, RE::FormID record);
    [[nodiscard]] bool PreparePlayerVoice(RE::Actor* actor, const PlayerVoiceAsset& asset,
        std::string_view text, PlayerVoiceLease& lease) noexcept;
    [[nodiscard]] bool PlayerVoiceLeaseCurrent(const PlayerVoiceLease& lease) noexcept;
    [[nodiscard]] bool QueuePlayerVoiceIfReady(PlayerVoiceLease& lease) noexcept;
    [[nodiscard]] bool AdvancePlayerVoice(PlayerVoiceLease& lease, float elapsed) noexcept;
    void ReleasePlayerVoice(PlayerVoiceLease& lease, const char* reason) noexcept;
}
