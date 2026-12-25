#pragma once
#include "RE/Skyrim.h"
#include "Control/ActorInteractionPolicy.h"
#include "Control/ActorMovementPolicy.h"
namespace Cinema::Skyrim::ActorInteractionBridge
{
    [[nodiscard]] Control::ActorInteractionPolicy::Kind Classify(RE::TESObjectREFR* target) noexcept;
    [[nodiscard]] const char* Reject(RE::TESObjectREFR* target) noexcept;
    void CapturePlayerFurniture(RE::Actor* actor,Control::ActorInteractionPolicy::PlayerFurnitureLease& lease) noexcept;
    void RecordPlayerFurnitureWrite(RE::Actor* actor,Control::ActorInteractionPolicy::PlayerFurnitureLease& lease,bool entering) noexcept;
    void ConfirmPlayerFurnitureEntry(RE::Actor* actor,Control::ActorInteractionPolicy::PlayerFurnitureLease& lease) noexcept;
    void RestorePlayerFurniture(RE::Actor* actor,Control::ActorInteractionPolicy::PlayerFurnitureLease& lease) noexcept;
    struct ActivationEvidence final {bool observed{},opened{},closed{};};
    [[nodiscard]] std::uint64_t BeginActivationEvidence(RE::Actor* actor,RE::TESObjectREFR* target) noexcept;
    [[nodiscard]] ActivationEvidence ReadActivationEvidence(std::uint64_t ticket) noexcept;
    void EndActivationEvidence(std::uint64_t ticket) noexcept;
    [[nodiscard]] bool Activate(RE::Actor* actor,RE::TESObjectREFR* target) noexcept;
    // Native linked XTEL door; no navigation/actor mutation.
    [[nodiscard]] bool HasLinkedTeleportDoor(RE::TESObjectREFR* target) noexcept;
    [[nodiscard]] bool PlayerFurnitureBridgeReady() noexcept;
    [[nodiscard]] bool InstallFurniturePackageGuard() noexcept;
    [[nodiscard]] bool RetirePlayerApproach(RE::Actor* player) noexcept;
    void UpdatePlayerFurniture(RE::Actor* player,float dt,bool nativePackageObserved) noexcept;
    void GetUp(RE::Actor* actor) noexcept;
    [[nodiscard]] bool UseFurniture(RE::Actor* actor,RE::TESObjectREFR* target,
        Control::ActorMovementPolicy::Gait gait) noexcept;
}
