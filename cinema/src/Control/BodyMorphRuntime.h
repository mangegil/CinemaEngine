#pragma once
#include "Control/BodyMorphPolicy.h"
#include "Control/SilentDialoguePolicy.h"
#include "External/BodyMorphInterface.h"
#include <array>
#include <chrono>
#include <map>
#include <string>
#include <vector>

namespace Cinema::Control
{
    struct BodyMorphSnapshot final
    {
        static constexpr std::size_t kRows=16;
        bool editorOpen{},ready{},writable{},selected{},pending{};
        std::uint32_t actor{},generation{},rows{6},offset{},total{},count{},selectedID{},slider{333};
        std::uint64_t revision{};
        std::string actorLabel,query,category,selectedLabel,status;
        float value{},initial{};
        std::array<std::uint32_t,kRows> ids{};
        std::array<std::string,kRows> labels{};
        std::array<bool,kRows> selectedRows{},changed{};
    };
    class BodyMorphRuntime final
    {
    public:
        static BodyMorphRuntime& GetSingleton() noexcept;
        void Tick(bool active,bool provider,bool interactive) noexcept;
        void SetEditorOpen(bool open) noexcept;
        bool EditorOpen() const noexcept { return open_; }
        void Scroll(bool next,std::uint32_t amount=1) noexcept;
        void SetRows(std::uint32_t rows,std::uint64_t identity) noexcept;
        void CycleCategory() noexcept;
        std::uint64_t StageSearch(std::string text,std::uint64_t identity) {return search_.Stage(std::move(text),identity);}
        void Search(std::uint64_t token,std::uint64_t identity) noexcept;
        void Select(std::uint32_t id,std::uint64_t identity) noexcept;
        void Slider(std::uint64_t value,std::uint64_t identity,bool finished) noexcept;
        void Step(bool more,std::uint32_t id,std::uint64_t identity) noexcept;
        void Reset(bool all,std::uint32_t id,std::uint64_t identity) noexcept;
        void Refresh() noexcept;
        void Release() noexcept;
        BodyMorphSnapshot Snapshot() const;
    private:
        using Clock=std::chrono::steady_clock;
        struct Entry final {std::uint32_t id{};std::string name,label,category;};
        struct Baseline final {bool had{},touched{};float key{},effective{};};
        struct Lease final {
            RE::ActorHandle handle;std::uint32_t actor{};std::map<std::string,Baseline> values;
            bool dirty{},finish{},everTouched{};unsigned retries{};Clock::time_point next{};
        };
        RE::Actor* SyncActor() noexcept;
        bool Writable(RE::Actor* actor) const noexcept;
        void BuildCatalog(RE::Actor* actor);
        Lease& Capture(RE::Actor* actor);
        Entry* Find(std::uint32_t id) noexcept;
        void Filter();
        void Change(RE::Actor* actor,Entry& entry,float value,bool finished);
        void Commit(Lease& lease,bool finished);
        bool Restore(RE::Actor* actor,const std::string& name,const Baseline& value);
        void Bump(std::string status);
        void Invalidate() noexcept;
        External::SKEE::Backend backend_;
        std::vector<Entry> catalog_;std::vector<std::size_t> visible_;
        std::vector<std::string> categories_{"ALL MORPHS"};std::vector<Lease> leases_;
        SilentDialoguePolicy::TextInbox search_;
        bool active_{},provider_{},interactive_{},open_{},writable_{};
        std::uint32_t actor_{},generation_{1},selected_{},offset_{},rows_{6},category_{};
        std::uint64_t revision_{1};std::uintptr_t root_{};
        std::string actorLabel_{"SELECT AN ACTOR"},query_,status_{"SELECT A MORPH"};
        Clock::time_point nextBind_{};
    };
}
