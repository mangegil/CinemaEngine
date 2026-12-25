#pragma once
#include "RE/Skyrim.h"
#include "Control/ActorBehaviorPolicy.h"
#include "Control/ScenePassiveRuntime.h"
#include "Control/ActorMovementPolicy.h"
#include "Control/ActorInteractionPolicy.h"
#include "Skyrim/ActorInteractionNavigation.h"
#include <array>
#include <chrono>
#include <string>

namespace Cinema::Control
{
    enum class ActorBehaviorMode : std::uint8_t { Native,Idle,Pending,Unavailable,Moving,Interacting };
    struct ActorBehaviorSnapshot final
    {
        bool editorOpen{},writable{},canRestore{},nativeAI{},idleConfirmed{};
        static constexpr std::size_t kRows=4;
        bool canInteract{},interacting{},interactionConfirmed{};
        bool canGo{},canCreateDestination{},movingConfirmed{},paused{},pickArmed{},allowSneaking{};
        ActorMovementPolicy::Gait gait{ActorMovementPolicy::Gait::Walk},runningGait{ActorMovementPolicy::Gait::Walk};
        std::uint32_t destination{},destinationKind{},destinationGeneration{},first{},total{},count{};
        std::array<std::uint32_t,kRows> destinationIds{};
        std::array<std::string,kRows> destinationLabels{};
        std::string destinationLabel{"SELECT DESTINATION"};
        std::uint32_t actor{},generation{},controlled{};
        std::uint64_t identity{},revision{};
        ActorBehaviorMode mode{ActorBehaviorMode::Native};
        ScenePassiveSnapshot passive{};
        std::string actorLabel{"SELECT AN ACTOR"},behaviorLabel{"NATIVE AI"},status{"BEHAVIOR READY"};
    };
    class ActorBehaviorRuntime final
    {
    public:
        static ActorBehaviorRuntime& GetSingleton() noexcept;
        void BeginSession() noexcept;
        void Tick(bool interactive) noexcept;
        void SetEditorOpen(bool open) noexcept;
        void Idle(std::uint64_t identity) noexcept;
        void Stop(std::uint64_t identity) noexcept;
        void RestoreAI(std::uint64_t identity) noexcept;
        void Move(std::uint64_t identity,std::uint32_t gait) noexcept; // Configure movement; START TRAVEL is separate.
        void SetAllowSneaking(std::uint64_t identity,bool enabled) noexcept;
        void CreateDestination(std::uint64_t identity) noexcept;
        void SetDestinationKind(std::uint64_t identity,std::uint32_t kind) noexcept;
        void SelectDestination(std::uint64_t identity,std::uint64_t destinationToken) noexcept;
        void ScrollDestinations(std::uint64_t identity,bool forward) noexcept;
        bool ArmDestinationPick(std::uint64_t identity) noexcept;
        void CancelDestinationPick() noexcept {if(pickIdentity_){pickIdentity_=0;++revision_;}}
        bool PickDestination(float x,float y) noexcept;
        void Go(std::uint64_t identity) noexcept;
        void Interact(std::uint64_t identity) noexcept;
        void AdvanceMovement(float dt) noexcept;
        void QuiesceMovement() noexcept;
        [[nodiscard]] bool NativeInteractionIssuedThisSession() const noexcept {return nativeInteractionIssued_;}
        // Pending get-up must finish under the still-live TFC Player AI driver.
        [[nodiscard]] bool PlayerNativeFurnitureExitPending() const noexcept;
        void SuspendMovementForPlacement(RE::Actor* actor) noexcept;
        [[nodiscard]] bool PlayerIdleRequested() const noexcept;
        [[nodiscard]] bool PlayerTravelNeedsNativeUpdate() const noexcept;
        [[nodiscard]] bool PlayerFurnitureNeedsNativeUpdate() const noexcept;
        [[nodiscard]] bool OwnsPlayerFurniturePackage(const RE::AIProcess* process,const RE::TESPackage* package) const noexcept;
        void Release() noexcept;
        [[nodiscard]] ActorBehaviorSnapshot Snapshot() const;
    private:
        struct Lease final
        {
            bool used{},owned{},restoring{},playerControl{},moving{},playerAIOwned{},sprintRequested{},idleAfterRestore{},allowSneaking{},playerPapyrusPath{},waitingForFurniture{};
            bool playerForceRunOwned{},playerForceRunBaseline{},playerForceRunAuthored{};
            bool nativeActivationAccepted{},nativeLoadDoor{},loadDoorCellCrossed{};
            std::uint32_t activationStartCell{},loadDoorDestinationCell{};
            unsigned activatorReplans{},doorPathRetries{},transientPathRetries{};
            std::uint32_t id{},base{};
            std::uintptr_t actor{};
            RE::ActorHandle handle{};
            ActorBehaviorPolicy::PackageStamp package{};
            ActorBehaviorPolicy::PackageStamp nativeBaseline{},interactionBaseline{};
            ActorMovementPolicy::Gait gait{ActorMovementPolicy::Gait::Walk},runningGait{ActorMovementPolicy::Gait::Walk};
            std::uint32_t destination{},destinationBase{},destinationKind{0};
            std::uintptr_t destinationAddress{};
            RE::ObjectRefHandle destinationHandle{};
            std::uint32_t activeDestination{},activeDestinationBase{};
            std::uintptr_t activeDestinationAddress{};
            RE::ObjectRefHandle activeDestinationHandle{};
            RE::NiPoint3 lastPosition{};
            std::uint64_t playerPathTicket{},activationTicket{};
            ActorMovementPolicy::Watch watch{};
            ActorInteractionPolicy::Task interaction{};
            Skyrim::ActorInteractionNavigation::Goal navigation{};
            ActorInteractionPolicy::PlayerFurnitureLease playerFurniture{};
            std::chrono::steady_clock::time_point interactionDeadline{},entryNeutralSince{},doorRetryAt{},transientPathRetryAt{};
            float sampleClock{};
            std::string status{"BEHAVIOR READY"};
            std::chrono::steady_clock::time_point nextRestore{},nextMovementReport{},nextGaitReport{};
        };
        static ActorBehaviorPolicy::PackageStamp CapturePackage(RE::Actor* actor) noexcept;
        static bool DoNothing(RE::Actor* actor) noexcept;
        static bool IdentityLive(const Lease& lease,RE::Actor* actor) noexcept;
        static const char* Access(RE::Actor* actor,bool allowFurniture=false) noexcept;
        static bool DestinationLive(const Lease& lease,RE::TESObjectREFR* target,bool active=false) noexcept;
        static bool OwnsPackage(const Lease& lease,RE::Actor* actor) noexcept;
        static ActorInteractionPolicy::FurnitureOwner FurnitureOwnership(const Lease& lease,RE::Actor* actor) noexcept;
        static void ReleaseApproach(Lease& lease) noexcept;
        static void ReleaseActivation(Lease& lease) noexcept;
        bool RestoreFurniture(Lease& lease,RE::Actor* actor,bool terminal) noexcept;
        Lease* Settings(RE::Actor* actor) noexcept;
        bool CurrentCommand(std::uint64_t identity,RE::Actor*& actor) noexcept;
        bool EnterIdle(Lease& lease,RE::Actor* actor,const char* status) noexcept;
        void StartJourney(std::uint64_t identity,bool interact) noexcept;
        void PerformInteraction(Lease& lease,RE::Actor* actor,RE::TESObjectREFR* target,const Skyrim::ActorInteractionNavigation::Goal* prepared=nullptr) noexcept;
        void AdvanceFurniture(Lease& lease,RE::Actor* actor,bool paused) noexcept;
        void HandoffInteraction(Lease& lease,RE::Actor* actor,const char* status) noexcept;
        static void ApplyPlayerGait(Lease& lease,RE::Actor* actor,ActorMovementPolicy::Gait gait) noexcept;
        static void RestorePlayerGait(Lease& lease,RE::Actor* actor) noexcept;
        void SetStatus(Lease& lease,const char* status);
        void RefreshDestinations() noexcept;
        bool BindDestination(Lease& lease,RE::TESObjectREFR* ref) noexcept;
        Lease* Find(std::uint32_t actor) noexcept;
        const Lease* Find(std::uint32_t actor) const noexcept;
        RE::Actor* SyncActor() noexcept;
        bool Restore(Lease& lease,bool terminal) noexcept;
        void Bump(std::string status);
        std::array<Lease,32> leases_{};
        struct Destination final {std::uint32_t id{},base{};std::uintptr_t address{};RE::ObjectRefHandle handle{};std::string label;float distance{};std::uint32_t number{};};
        std::array<Destination,128> destinations_{};
        std::uint32_t destinationCount_{},destinationFirst_{},destinationGeneration_{1},catalogKind_{};
        std::uint64_t pickIdentity_{};
        std::chrono::steady_clock::time_point nextCatalog_{};
        std::uintptr_t boundActor_{};
        bool active_{},open_{},interactive_{},nativeInteractionIssued_{};
        std::uint32_t actor_{},generation_{1};
        std::uint64_t revision_{};
        std::string actorLabel_{"SELECT AN ACTOR"},status_{"BEHAVIOR READY"};
    };
}
