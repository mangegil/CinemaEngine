#pragma once
#include "RE/Skyrim.h"
#include "Control/ActorMovementPolicy.h"
namespace Cinema::Skyrim::ActorTravelBridge
{
    // A new native legacy Travel package for one command. The engine owns it
    // after PutCreatedPackage; no shared record or actor package pointer is edited.
    [[nodiscard]] bool Start(RE::Actor* actor,RE::TESObjectREFR* target,
                            Control::ActorMovementPolicy::Gait gait,bool allowSneaking) noexcept;
    [[nodiscard]] bool IsTravel(RE::Actor* actor) noexcept;
    // Player does not retain native Actor interrupt Travel under TFC. Dispatch
    // Skyrim's latent Actor.PathToReference through the engine Papyrus VM.
    [[nodiscard]] bool StartPlayerPath(RE::Actor* player,RE::TESObjectREFR* target,
                            Control::ActorMovementPolicy::Gait gait) noexcept;
    struct PlayerPathReply final {std::uint64_t ticket{};bool completed{},reached{};};
    // Only the latest owned Player path may report success/failure to the
    // actor behavior watcher. Old latent VM callbacks are stale diagnostics.
    [[nodiscard]] PlayerPathReply GetPlayerPathReply() noexcept;
    void InvalidatePlayerPathReply() noexcept;
    [[nodiscard]] bool PlayerRunParametersApplied(std::uint64_t ticket) noexcept;
    // Install at SKSE plugin load, before any live Papyrus path execution.
    [[nodiscard]] bool InstallPlayerRunPathBridge() noexcept;
    [[nodiscard]] bool RequestSprint(RE::Actor* actor) noexcept;
    void EndSprint(RE::Actor* actor) noexcept;
}
