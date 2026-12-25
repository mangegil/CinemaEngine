#pragma once
#include "RE/Skyrim.h"
namespace Cinema::Skyrim::ActorInteractionNavigation
{
    struct Goal final
    {
        RE::ObjectRefHandle marker{};
        RE::NiPointer<RE::NiAVObject> root{};
        RE::NiPoint3 localSurface{},ground{};
        std::uint32_t markerId{},targetId{};
        std::uintptr_t markerAddress{},targetAddress{};
        bool meshSurface{},boundSurface{},elevatedStage{};
        bool furniture{};
        std::uint32_t furnitureMarker{~0U};
        RE::NiPoint3 furnitureEntry{},targetPosition{},targetAngles{};
        float targetWorldScale{};
    };
    [[nodiscard]] bool Prepare(RE::Actor* actor,RE::TESObjectREFR* target,Goal& goal,const char*& reason,
        const RE::NiPoint3* excludedGround=nullptr) noexcept;
    // Direct native navmesh travel to an elevated target is *staging only*.
    // Actual activation still requires a fresh surface/LOS/ground check.
    [[nodiscard]] bool PrepareElevatedStage(RE::Actor* actor,RE::TESObjectREFR* target,
        Goal& goal,const char*& reason) noexcept;
    [[nodiscard]] bool PrepareFurniture(RE::Actor* actor,RE::TESObjectREFR* target,Goal& goal,const char*& reason) noexcept;
    [[nodiscard]] bool FurnitureActivationReady(RE::Actor* actor,RE::TESObjectREFR* target) noexcept;
    [[nodiscard]] bool InReach(RE::Actor* actor,RE::TESObjectREFR* target,const Goal& goal) noexcept;
    [[nodiscard]] bool Live(RE::TESObjectREFR* target,const Goal& goal) noexcept;
    [[nodiscard]] bool IsPrivateMarker(const RE::TESObjectREFR* ref) noexcept;
    void Release(Goal& goal) noexcept;
}
