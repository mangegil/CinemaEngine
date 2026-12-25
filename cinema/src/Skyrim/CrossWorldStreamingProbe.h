#pragma once
// R45B3T: Opt-in experiment's read-only snapshot, no native streaming writes.
// The real-time probe is called from the Skyrim main-thread Actor Behavior tick.
#include "RE/Skyrim.h"
#include "RE/M/Main.h"
#include "RE/T/TES.h"
#include "RE/T/TESObjectCELL.h"
#include <cstdint>
namespace Cinema::Skyrim::CrossWorldStreamingProbe
{
    struct Snapshot final
    {
        std::uint32_t playerCell{}, actorCell{}, targetCell{};
        std::uint32_t playerWorld{}, actorWorld{}, activeInterior{}, activeWorld{};
        bool playerAttached{}, actorAttached{}, actor3D{};
        bool targetAttached{}, targetInterior{}, targetLoadedData{}, targetCell3D{};
        bool targetRootLinkChecked{}, targetLinkedToTesObjRoot{};
        bool targetPhysicsReady{}, playerPhysicsReady{}, globalCameraReady{}, tesObjRootReady{};
        bool actorInTargetCell{}, targetIsActiveInterior{};
    };
    [[nodiscard]] inline Snapshot Observe(RE::Actor* actor,std::uint32_t targetId) noexcept
    {
        Snapshot out{};
        auto* player=RE::PlayerCharacter::GetSingleton();
        auto* tes=RE::TES::GetSingleton();
        if(!player||!tes)return out;
        auto* pc=player->GetParentCell();
        auto* ac=actor?actor->GetParentCell():nullptr;
        auto* dc=targetId?RE::TESForm::LookupByID<RE::TESObjectCELL>(targetId):nullptr;
        auto* pw=player->GetWorldspace();
        auto* aw=actor?actor->GetWorldspace():nullptr;
        out.playerCell=pc?pc->GetFormID():0U;
        out.actorCell=ac?ac->GetFormID():0U;
        out.targetCell=dc?dc->GetFormID():targetId;
        out.playerWorld=pw?pw->GetFormID():0U;
        out.actorWorld=aw?aw->GetFormID():0U;
        out.activeInterior=tes->interiorCell?tes->interiorCell->GetFormID():0U;
        out.activeWorld=tes->worldSpace?tes->worldSpace->GetFormID():0U;
        out.playerAttached=pc&&pc->IsAttached();
        out.actorAttached=ac&&ac->IsAttached();
        out.actor3D=actor&&actor->Get3D();
        out.actorInTargetCell=ac&&dc&&ac==dc;
        out.targetIsActiveInterior=dc&&dc==tes->interiorCell;
        out.tesObjRootReady=tes->objRoot!=nullptr;
        out.globalCameraReady=RE::Main::WorldRootCamera()!=nullptr;
        out.playerPhysicsReady=out.playerAttached&&pc->GetbhkWorld()!=nullptr;
        if(dc){
            out.targetInterior=dc->IsInteriorCell();
            out.targetAttached=dc->IsAttached();
            if(out.targetAttached){
                const auto* data=dc->GetRuntimeData().loadedData;
                out.targetLoadedData=data!=nullptr;
                if(data){
                    auto* node=data->cell3D.get();
                    out.targetCell3D=node!=nullptr;
                    out.targetRootLinkChecked=node!=nullptr&&tes->objRoot!=nullptr;
                    // Observe only: bounded parent chain; no graph modification.
                    auto* current=static_cast<RE::NiAVObject*>(node);
                    for(unsigned depth=0;current&&depth<32;++depth){
                        if(current==tes->objRoot){out.targetLinkedToTesObjRoot=true;break;}
                        auto* next=current->parent;
                        if(next==current)break;
                        current=next;
                    }
                }
                out.targetPhysicsReady=dc->GetbhkWorld()!=nullptr;
            }
        }
        return out;
    }
}
// No relocation, no cell attach/detach, no Player move, no camera writer.
