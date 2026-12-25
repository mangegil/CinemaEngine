#pragma once
#include "RE/Skyrim.h"
#include <array>
#include <cstdint>
#include <chrono>
#include <string>

namespace Cinema::Control
{
    struct WorldMarkerSnapshot final
    {
        static constexpr std::size_t kRows=5;
        bool editorEnabled{},visible{},canCreate{},canDelete{};
        std::uint32_t count{},total{},first{},owned{},selected{};
        std::array<std::uint32_t,kRows> ids{};
        std::array<std::string,kRows> labels{};
        std::string selectedLabel{"CLICK A MARKER"},status{"MARKERS READY"};
        std::uint64_t generation{},revision{};
    };

    class WorldMarkerRuntime final
    {
    public:
        static WorldMarkerRuntime& GetSingleton() noexcept;
        void BeginSession() noexcept;
        void Release() noexcept;
        void Tick() noexcept;
        void SetEditorEnabled(bool enabled) noexcept;
        void ToggleVisible() noexcept;
        void Refresh() noexcept;
        void Create(bool heading) noexcept;
        [[nodiscard]] RE::ObjectRefHandle CreateDestination() noexcept;
        void SetDestinationView(bool enabled,bool gameMarkers=false) noexcept;
        [[nodiscard]] bool IsSceneMarker(const RE::TESObjectREFR* ref) const noexcept {return Owns(ref);}
        [[nodiscard]] std::string DisplayName(const RE::TESObjectREFR* ref) const;
        [[nodiscard]] std::uint32_t SceneNumber(const RE::TESObjectREFR* ref) const noexcept;
        template<class Visitor> void ForEachSceneReference(Visitor&& visitor) const
        {for(const auto& item:owned_)if(item.ref&&Owns(item.ref.get()))visitor(item.ref.get());}
        void DeleteSelected(std::uint32_t expectedId) noexcept;
        void Select(std::uint32_t id,std::uint64_t generation) noexcept;
        void Scroll(bool forward, std::uint32_t rows=1) noexcept;
        [[nodiscard]] WorldMarkerSnapshot Snapshot() const;
        [[nodiscard]] static bool IsMarker(const RE::TESObjectREFR* ref) noexcept;
        [[nodiscard]] RE::NiAVObject* VisualRoot(const RE::TESObjectREFR* ref) const noexcept;
        [[nodiscard]] bool SyncReference(RE::TESObjectREFR* ref) noexcept;
        template<class Visitor>
        void ForEachReference(Visitor&& visitor) const
        {
            for(const auto& view:views_) if(view.used) {
                auto held=view.handle.get();
                if(IsMarker(held.get()))visitor(held.get());
            }
        }
        template<class Visitor>
        void ForEachVisibleReference(Visitor&& visitor) const
        {
            // The visible clone registry includes dynamic refs absent from cell lists.
            // Keep the native handle alive throughout each press-only geometry test.
            for(const auto& view:views_) if(view.used) {
                auto held=view.handle.get();
                if(VisualRoot(held.get())) visitor(held.get());
            }
        }
    private:
        struct View final
        {
            bool used{},attachPending{},detachPending{},initialized{};
            std::uint32_t id{},base{};
            RE::ObjectRefHandle handle{};
            RE::NiPointer<RE::NiNode> pivot,visual,parent;
            RE::NiPoint3 lastPosition{},lastAngle{};
            std::uint16_t lastScale{};
        };
        struct Owned final
        {
            RE::NiPointer<RE::TESObjectREFR> ref;
            std::uint32_t id{},base{},number{};
        };
        [[nodiscard]] RE::ObjectRefHandle CreateReference(bool heading,bool destination) noexcept;
        [[nodiscard]] View* FindView(std::uint32_t id) noexcept;
        [[nodiscard]] const View* FindView(std::uint32_t id) const noexcept;
        [[nodiscard]] bool Owns(const RE::TESObjectREFR* ref) const noexcept;
        [[nodiscard]] bool Retire(Owned& owned,const char* reason) noexcept;
        [[nodiscard]] bool EnsureView(RE::TESObjectREFR* ref,bool owned) noexcept;
        [[nodiscard]] RE::NiNode* Template(bool heading) noexcept;
        [[nodiscard]] bool UpdateView(View& view) noexcept;
        void HideView(View& view) noexcept;
        void Scan() noexcept;
        void RebuildList() noexcept;
        void Bump(const char* status) noexcept;
        static constexpr std::size_t kOwnedCapacity=32,kGameCapacity=96;
        bool active_{},editorEnabled_{},visible_{};
        bool destinationView_{},destinationGameMarkers_{},destinationPriorVisible_{};
        std::uint32_t nextSceneNumber_{};
        std::array<View,kOwnedCapacity+kGameCapacity> views_{};
        std::array<Owned,kOwnedCapacity> owned_{};
        std::array<RE::NiPointer<RE::NiNode>,2> templates_{};
        std::array<bool,2> attempted_{};
        std::array<std::uint32_t,kOwnedCapacity+kGameCapacity> list_{};
        std::uint32_t listCount_{},first_{},pendingSelect_{};
        std::uint64_t generation_{1},revision_{},ticks_{};
        std::chrono::steady_clock::time_point pendingDeadline_{};
        std::string status_{"MARKERS READY"};
    };
}
