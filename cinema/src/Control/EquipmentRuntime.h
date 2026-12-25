#pragma once

#include "Control/EquipmentPolicy.h"
#include "Control/SilentDialoguePolicy.h"
#include "RE/Skyrim.h"
#include <array>
#include <chrono>
#include <atomic>
#include <map>
#include <string>
#include <vector>

namespace Cinema::Control
{
    struct EquipmentSnapshot final
    {
        static constexpr std::size_t kRows = EquipmentPolicy::kRows;
        bool editorOpen{}, addOpen{}, indexing{}, pending{}, writable{};
        std::uint32_t actor{}, generation{1}, count{}, total{}, offset{}, rows{kRows}, scanned{}, quantity{1};
        std::uint32_t selected{};
        std::array<std::uint32_t, kRows> keys{};
        std::array<std::string, kRows> labels{};
        std::array<bool, kRows> worn{}, equipped{}, equippable{};
        std::string actorLabel{"None"}, source{"ALL PLUGINS"}, category{"ALL ITEMS"}, query, selectedLabel, status{"SELECT AN ACTOR"};
        std::uint64_t revision{};
    };

    // Session-owned inventory preview. Native commands run on the game thread;
    // terminal release restores original worn items and removes owned additions.
    class EquipmentRuntime final
    {
    public:
        static EquipmentRuntime& GetSingleton() noexcept;
        void Tick(bool session, bool provider, bool interactive) noexcept;
        void SetEditorOpen(bool open) noexcept;
        bool EditorOpen() const noexcept { return open_; }
        void ToggleAdd(std::uint64_t identity) noexcept;
        void Scroll(bool next, std::uint32_t count = 1) noexcept;
        void SetRows(std::uint32_t rows, std::uint64_t identity) noexcept;
        void CycleSource(bool next) noexcept;
        void CycleCategory() noexcept;
        std::uint64_t StageSearch(std::string text, std::uint64_t identity) { return searchInbox_.Stage(std::move(text), identity); }
        void Search(std::uint64_t token, std::uint64_t identity) noexcept;
        void Select(std::uint32_t item, std::uint64_t identity) noexcept;
        void ToggleItem(std::uint64_t shownItem, std::uint64_t identity) noexcept;
        void AddItem(std::uint32_t item, std::uint64_t identity) noexcept;
        void Quantity(bool more) noexcept;
        void Refresh() noexcept;
        void Release() noexcept;
        EquipmentSnapshot Snapshot() const;
    private:
        struct Item final {
            std::uint32_t id{}, slots{}; std::int32_t count{};
            bool worn{}, equippable{}, managed{}, modelRequired{}, modelKnown{}, modelPresent{};
            std::uint8_t category{};
            std::string name, plugin;
            bool operator==(const Item&) const = default;
        };
        using Clock = std::chrono::steady_clock;
        struct WornInstance final { std::uint32_t item{}, uidBase{}; std::uint16_t uid{}; std::uint8_t hand{}; };
        struct AddedInstance final { std::uint32_t item{}, key{}, uidBase{}; std::uint16_t uid{}; std::int32_t count{}; };
        struct ActorLease final {
            RE::ActorHandle handle;
            std::uint32_t actor{};
            bool touched{};
            std::map<std::uint32_t,std::int32_t> counts;
            std::vector<WornInstance> worn;
            std::vector<AddedInstance> added;
        };
        ActorLease& CaptureLease(RE::Actor* actor);
        static void RestoreLease(ActorLease& lease);
        static void RemoveOwnedAdditions(RE::Actor* actor,ActorLease& lease);
        static void RemoveNewHelpers(RE::Actor* actor,const ActorLease& lease);
        static void RefreshModel(RE::Actor* actor,const char* reason);
        std::vector<ActorLease> leases_;
        std::atomic<std::uint64_t> releaseTicket_{};
        RE::Actor* SyncActor() noexcept;
        bool RequestCurrent(std::uint64_t identity, bool mutation = false) noexcept;
        static bool Carryable(RE::TESBoundObject* object) noexcept;
        static bool Equippable(RE::TESBoundObject* object) noexcept;
        static std::uint8_t Category(RE::TESBoundObject* object) noexcept;
        static Item Describe(RE::TESBoundObject* object);
        void ReadInventory(RE::Actor* actor);
        void Scan();
        void Refilter();
        void Bump(std::string status);
        void InvalidateRows() noexcept;
        bool open_{}, add_{}, session_{}, provider_{}, interactive_{}, indexing_{}, complete_{}, limit_{};
        std::uint32_t actor_{}, generation_{1}, rows_{EquipmentPolicy::kRows}, quantity_{1}, selected_{}, pendingItem_{}, pendingResolvedItem_{};
        bool pendingWorn_{}, pendingModelRefreshed_{}, pendingModelRequired_{};
        std::int32_t pendingCount_{};
        std::size_t offset_{}, source_{}, category_{}, scanType_{}, scanIndex_{};
        std::uint32_t scanned_{};
        std::vector<Item> inventory_, catalog_;
        std::vector<std::size_t> visible_;
        std::vector<std::string> sources_{"ALL PLUGINS"};
        std::string query_, status_{"SELECT AN ACTOR"}, actorLabel_{"None"}, selectedLabel_;
        SilentDialoguePolicy::TextInbox searchInbox_;
        Clock::time_point nextInventory_{}, pendingDeadline_{}, pendingStarted_{}, pendingVerifyAfter_{};
        std::uint64_t revision_{};
    };
}
