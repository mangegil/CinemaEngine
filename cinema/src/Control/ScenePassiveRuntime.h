#pragma once
#include "RE/Skyrim.h"
#include "Control/ActorBehaviorPolicy.h"
#include <array>
#include <chrono>
#include <string>

namespace Cinema::Control
{
    struct ScenePassiveSnapshot final
    {
        bool active{},detectionOff{},complete{},combatPaused{};
        std::uint32_t actors{},held{},conflicts{},stanceConfirmed{};
        std::uint64_t revision{},suppressedCombatUpdates{};
        std::string status{"SCENE PASSIVE OFF"};
    };
    class ScenePassiveRuntime final
    {
    public:
        static ScenePassiveRuntime& GetSingleton() noexcept;
        void BeginSession() noexcept;
        void Tick() noexcept;
        void Release() noexcept;
        [[nodiscard]] ScenePassiveSnapshot Snapshot() const;
    private:
        struct Lease final
        {
            bool used{},entryCombat{},neutralized{},meleeCancelled{},castCancelled{};
            bool trace{},confirmed{},mismatch{},waitReported{},entryDefaultValid{};
            std::uint32_t id{},base{},entryWeapon{};
            std::int32_t entryDefault{-1};
            std::uintptr_t actor{};
            RE::ActorHandle handle{};
            std::uint64_t lastScan{};
            std::uint8_t stableScans{};
            std::chrono::steady_clock::time_point traceSince{};
        };
        void Visit(RE::Actor* actor) noexcept;
        void TraceStance(Lease& lease,RE::Actor* actor) noexcept;
        void ResumeCombatGate() noexcept;
        static bool IdentityLive(const Lease& lease,RE::Actor* actor) noexcept;
        std::array<Lease,1024> leases_{};
        ActorBehaviorPolicy::DetectionLease detection_{};
        std::chrono::steady_clock::time_point nextScan_{};
        bool active_{},complete_{},detectionRestorePending_{},gateOwned_{},jobWaitReported_{};
        std::uint64_t revision_{},scanSerial_{},suppressedBaseline_{};
    };
}
