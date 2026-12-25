#pragma once

#include "Camera/CameraContracts.h"

#include "RE/Skyrim.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace Cinema::Focus
{
    enum class FocusTargetKind : std::uint8_t
    {
        Player = 0,
        SceneGroup,
        Actor
    };

    struct NearbyActorSnapshot final
    {
        static constexpr std::size_t kMaxActors = 8;
        std::uint32_t count{};
        std::array<std::uint32_t, kMaxActors> formIds{};
        std::array<std::string, kMaxActors> labels{};
        std::array<float, kMaxActors> distances{};
    };

    struct ParticipantActorSnapshot final
    {
        // Authoritative Re-Focus participant set. Player is always resolved
        // explicitly; selected actor and provider/scene actors are appended
        // with stable de-duplication. ProcessLists is intentionally not the
        // authority for this snapshot because it may not enumerate Player.
        static constexpr std::size_t kMaxActors = 10;
        std::uint32_t count{};
        std::array<std::uint32_t, kMaxActors> formIds{};
    };

    class FocusResolver final
    {
    public:
        static FocusResolver& GetSingleton() noexcept;
        void ResetPlayerSpine2() noexcept;
        void SetSceneActors(const std::uint32_t* formIds, std::size_t count, bool resetFocus = true) noexcept;
        void ClearSceneActors() noexcept;
        void SetNode(Cinema::Camera::FocusNodeKind node) noexcept;
        void UsePlayer() noexcept;
        [[nodiscard]] NearbyActorSnapshot NearbyActors(float radius = 4096.0F) const;
        // BF27A-2 Head Look chooser: rank NPC targets around the controlled Muse
        // rather than around Player. Player remains a dedicated Head Look target.
        [[nodiscard]] NearbyActorSnapshot NearbyActorsAround(RE::Actor* origin, float radius = 4096.0F) const;
        [[nodiscard]] ParticipantActorSnapshot ParticipantActors() const noexcept;
        [[nodiscard]] bool IsSceneActor(RE::Actor* actor) const noexcept;
        // HF5C-HF2: a provider SceneGroup is a camera target, not a single Muse.
        // Face Editor may still need one explicit participant without changing
        // camera framing. Prefer Player when Player is in the provider actor set;
        // otherwise return the first valid scene actor. Callers must never treat
        // this helper as group mutation authority.
        [[nodiscard]] RE::Actor* PreferredSceneActor() const noexcept;
        [[nodiscard]] bool SelectActor(std::uint32_t formId) noexcept;
        [[nodiscard]] bool SelectNearest(float radius = 4096.0F) noexcept;
        // Non-mutating pointer hit used by independent Pair A1/A2 slots.
        // Global Muse selection remains a separate explicit operation.
        [[nodiscard]] std::uint32_t PickActorFormIdAtNormalized(float x, float y) const noexcept;
        [[nodiscard]] bool PickAtNormalized(float x, float y) noexcept;
        [[nodiscard]] bool Resolve(Cinema::Core::SceneEpoch epoch, Cinema::Camera::FocusSample& out) noexcept;
        [[nodiscard]] std::string TargetLabel() const;
        [[nodiscard]] Cinema::Camera::FocusNodeKind Node() const noexcept { return node_.load(std::memory_order_acquire); }
        [[nodiscard]] std::string NodeLabel() const;
        [[nodiscard]] FocusTargetKind TargetKind() const noexcept { return targetKind_.load(std::memory_order_acquire); }
        [[nodiscard]] bool IsPlayer() const noexcept { return TargetKind() == FocusTargetKind::Player; }
        // BF27A: single-actor authority bridge. SceneGroup intentionally resolves
        // to nullptr because actor control must never mutate an implicit group.
        [[nodiscard]] RE::Actor* ControlledActor() const noexcept;

    private:
        [[nodiscard]] RE::Actor* ResolveActor(RE::NiPointer<RE::Actor>& holder) const noexcept;
        [[nodiscard]] static bool ResolveNode(RE::Actor* actor, Cinema::Camera::FocusNodeKind node, RE::NiPoint3& out) noexcept;
        [[nodiscard]] bool ResolveSceneGroup(Cinema::Core::SceneEpoch epoch, Cinema::Camera::FocusNodeKind node, Cinema::Camera::FocusSample& out) const noexcept;

        std::atomic<FocusTargetKind> targetKind_{ FocusTargetKind::Player };
        std::atomic<RE::RefHandle> targetHandle_{ 0 };
        std::array<std::atomic<RE::RefHandle>, 8> sceneActorHandles_{};
        std::atomic<std::uint32_t> sceneActorCount_{};
        std::atomic<Cinema::Camera::FocusNodeKind> node_{ Cinema::Camera::FocusNodeKind::Spine2 };
    };
}
