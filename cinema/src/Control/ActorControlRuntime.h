#pragma once

#include "Control/HeadLookMotionPolicy.h"

#include "RE/Skyrim.h"

#include <cstdint>
#include <string>

namespace Cinema::Control
{
    enum class ActorHeadLookMode : std::uint8_t
    {
        Off = 0,
        Camera,
        Player,
        NearbyActor
    };

    enum class ActorHeadLookTargetNode : std::uint8_t
    {
        Eyes = 0,
        Head,
        Spine2,
        Pelvis,
        LeftHand,
        RightHand,
        LeftFoot,
        RightFoot
    };

    struct ActorControlSnapshot final
    {
        ActorHeadLookMode headLook{ ActorHeadLookMode::Off };
        ActorHeadLookMotion headMotion{ ActorHeadLookMotion::HeadOnly };
        ActorHeadLookTargetNode targetNode{ ActorHeadLookTargetNode::Eyes };
        bool active{};
        bool tdmHeadtrackingIsolated{};
        std::uint32_t actorFormId{};
        std::uint32_t targetActorFormId{};
        std::string actorLabel{ "None" };
        std::string targetActorLabel{ "None" };
        std::string targetNodeLabel{ "EYES" };
        std::string status{ "IDLE" };
        std::uint64_t revision{};
    };

    // BF27A-2: global actor head-look service. The current Cinema Muse is the
    // controlled actor, while the look target is independently CAMERA, PLAYER,
    // or a selected nearby Actor. This service is camera-mode agnostic and is
    // ticked for Orbit, Drone, Auto Motion, Free, First Person and provider
    // sessions (OCinema). Body yaw, position and locomotion remain excluded.
    class ActorControlRuntime final
    {
    public:
        static ActorControlRuntime& GetSingleton() noexcept;

        [[nodiscard]] bool SetHeadLookMode(ActorHeadLookMode mode) noexcept;
        [[nodiscard]] bool SetHeadLookMotion(ActorHeadLookMotion motion) noexcept;
        [[nodiscard]] bool SetHeadLookTargetNode(ActorHeadLookTargetNode node) noexcept;
        [[nodiscard]] bool SetNearbyHeadLookTarget(std::uint32_t formId) noexcept;
        void Tick(float dt) noexcept;
        // R45P4X: service final Head Only native-graph handoff only after a
        // completed Main::Update, outside the dead Cinema session.
        void TickDeferredTerminalHeadtrack(float dt) noexcept;
        void Release(bool providerTerminalHandoff = false) noexcept;
        void ArmHeadtrackDiagnostic(const char* reason) noexcept;
        [[nodiscard]] static bool InstallHeadtrackAuthorityBoundary() noexcept;
        void BeginHeadtrackAuthorityBoundary(RE::Actor* actor) noexcept;
        void EndHeadtrackAuthorityBoundary(RE::Actor* actor) noexcept;

        [[nodiscard]] ActorControlSnapshot Snapshot() const;

    private:
        [[nodiscard]] RE::Actor* ResolveControlledActor() const noexcept;
        [[nodiscard]] RE::Actor* ResolveNearbyTargetActor() const noexcept;
        [[nodiscard]] bool BindActor(RE::Actor* actor) noexcept;
        [[nodiscard]] bool BindEyeMorphActor(RE::Actor* actor) noexcept;
        void ReleaseActiveHeadlook(bool providerTerminalHandoff = false, bool terminalRelease = false) noexcept;
        void ReleaseActorHeadtrack(bool providerTerminalHandoff = false) noexcept;
        void DropActorHeadtrackOwnership(
            bool preserveForeignTarget,
            bool providerTerminalHandoff = false,
            bool defaultHold = true) noexcept;
        void DropEyeMorphOwnership(bool providerTerminalHandoff = false) noexcept;
        void ResetPositionalHeadtrackState(RE::Actor* actor, const char* reason, bool clearSolver = true) noexcept;
        void AcquireHeadlookGraphPolicy(RE::Actor* actor) noexcept;
        void UpdateHeadlookGraphPolicyForMotion(RE::Actor* actor) noexcept;
        void MaintainHeadlookGraphPolicy(RE::Actor* actor) noexcept;
        void ReleaseHeadlookGraphPolicy(RE::Actor* actor, bool providerTerminalHandoff) noexcept;
        void CompleteDeferredTerminalHeadtrackRestore(const char* reason) noexcept;
        [[nodiscard]] bool AcquireEyeMorphChannels(RE::Actor* actor) noexcept;
        void WriteEyeMorphChannels(RE::Actor* actor, const RE::NiPoint3& target, float dt) noexcept;
        void ReleaseEyeMorphChannels(RE::Actor* actor) noexcept;
        void ClearNearbyTarget() noexcept;
        void Touch() noexcept;
        [[nodiscard]] bool ResolveTargetPosition(ActorHeadLookMode mode, RE::NiPoint3& out) const noexcept;
        [[nodiscard]] static bool ResolveActorNodePosition(RE::Actor* actor, ActorHeadLookTargetNode node, RE::NiPoint3& out) noexcept;
        [[nodiscard]] static std::string ActorLabel(RE::Actor* actor);
        [[nodiscard]] static const char* ModeLabel(ActorHeadLookMode mode) noexcept;
        [[nodiscard]] static const char* MotionLabel(ActorHeadLookMotion motion) noexcept;
        [[nodiscard]] static const char* TargetNodeLabel(ActorHeadLookTargetNode node) noexcept;
        [[nodiscard]] const char* TargetLogLabel(ActorHeadLookMode mode) const noexcept;
        void Bump(std::string status);

        ActorHeadLookMode requestedMode_{ ActorHeadLookMode::Off };
        ActorHeadLookMotion requestedMotion_{ ActorHeadLookMotion::HeadOnly };
        ActorHeadLookTargetNode requestedTargetNode_{ ActorHeadLookTargetNode::Eyes };
        RE::ActorHandle controlledActorHandle_{};
        RE::ActorHandle headTargetActorHandle_{};
        std::uint32_t controlledActorFormId_{};
        std::uint32_t headTargetActorFormId_{};
        bool ownsActionHeadtrack_{};
        bool ownsEyeMorph_{};
        bool tdmHeadtrackingIsolated_{};
        bool graphOverrideOwned_{};
        bool graphProviderScene_{};
        bool graphSpineOwned_{};
        bool graphTrackingOwned_{};
        bool graphTdmOwned_{};
        bool graphSpineValid_{};
        bool graphTrackingValid_{};
        bool graphTdmValid_{};
        bool graphSpineOriginal_{};
        bool graphTrackingOriginal_{};
        bool graphTdmOriginal_{};
        bool graphSpineDesired_{};
        bool graphTrackingDesired_{};
        bool graphTdmDesired_{};
        bool eyeMorphOriginalValid_{};
        float eyeMorphOriginal_[4]{};
        float eyeMorphWritten_[4]{};
        float eyeMorphSmoothed_[4]{};
        bool eyeMorphSmoothedValid_{};
        RE::NiPoint3 smoothedTarget_{};
        bool smoothedTargetValid_{};
        std::uint16_t headTransitionTelemetryFrames_{};
        struct BoundaryPoseSnapshot final
        {
            RE::NiPointer<RE::NiAVObject> node{};
            RE::NiTransform local{};
            bool valid{};
        };
        BoundaryPoseSnapshot boundarySpine2_{};
        BoundaryPoseSnapshot boundaryNeck_{};
        BoundaryPoseSnapshot boundaryHead_{};
        RE::ActorHandle postReleaseBoundaryActorHandle_{};
        // R45P4X terminal Head Only quiesce -> native handoff transaction.
        RE::ActorHandle terminalHeadtrackActorHandle_{};
        std::uint32_t terminalHeadtrackActorFormId_{};
        float terminalHeadtrackRestoreDelaySeconds_{};
        std::uint8_t terminalHeadtrackRestoreFrames_{};
        bool terminalHeadtrackRestorePending_{};
        std::uint32_t boundaryActorFormId_{};
        std::uint16_t boundaryTelemetryFrames_{};
        std::uint8_t boundaryRestoreMask_{};
        std::uint8_t postReleaseBoundaryFrames_{};
        bool boundaryRestoreActive_{};
        bool boundaryPostRelease_{};
        bool boundaryGraphSpineReadable_{};
        bool boundaryGraphSpineValue_{};
        bool boundaryGraphTrackingReadable_{};
        bool boundaryGraphTrackingValue_{};
        bool boundaryGraphTdmReadable_{};
        bool boundaryGraphTdmValue_{};
        std::string actorLabel_{ "None" };
        std::string headTargetActorLabel_{ "None" };
        std::string status_{ "IDLE" };
        float retryAccumulator_{};
        std::uint64_t revision_{};
    };
}
