#include "Control/WorldMarkerRuntime.h"
#include "Control/GeneralWorldEditorRuntime.h"
#include "Control/MarkerPlacementPolicy.h"
#include "Skyrim/ViewportPlacement.h"
#include "Skyrim/ActorInteractionNavigation.h"
#include "RE/S/Scenegraph.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace Cinema::Control
{
    namespace
    {
        constexpr float kDisplayRange=6144.0F;
        constexpr std::array<const char*,2> kModels{"MarkerX.nif","MarkerXHeading.nif"};
        void UpdateTree(RE::NiAVObject* object) noexcept
        {
            if(!object) return;
            object->SetAppCulled(false);
            object->GetFlags().set(RE::NiAVObject::Flag::kIgnoreFade);
            object->fadeAmount=1.0F;
            if(auto* fade=object->AsFadeNode()) fade->GetRuntimeData().currentFade=1.0F;
            RE::NiUpdateData update{};update.flags.set(RE::NiUpdateData::Flag::kDirty);
            object->UpdateWorldData(&update);
            if(auto* node=object->AsNode()) for(auto& child:node->GetChildren()) if(child) UpdateTree(child.get());
            object->UpdateWorldBound();object->previousWorld=object->world;
        }
        void PrepareShapes(RE::NiAVObject* object) noexcept
        {
            if(!object) return;
            if(auto* geometry=object->AsGeometry()) {
                auto* shader=netimmerse_cast<RE::BSEffectShaderProperty*>(
                    geometry->GetGeometryRuntimeData().properties[RE::BSGeometry::States::kEffect].get());
                if(shader && shader->material) {
                    shader->SetupGeometry(geometry);shader->FinishSetupGeometry(geometry);
                }
            }
            if(auto* node=object->AsNode()) for(auto& child:node->GetChildren()) if(child) PrepareShapes(child.get());
        }
        bool Attach(RE::NiNode* parent,RE::NiAVObject* child,bool& queued) noexcept
        {
            queued=false;
            if(RE::TaskQueueInterface::ShouldUseTaskQueue()) {
                if(auto* tasks=RE::TaskQueueInterface::GetSingleton()) {tasks->QueueNodeAttach(child,parent);queued=true;return true;}
            }
            parent->AttachChild(child,true);return child->parent==parent;
        }
        bool Detach(RE::NiAVObject* child) noexcept
        {
            if(RE::TaskQueueInterface::ShouldUseTaskQueue()) {
                if(auto* tasks=RE::TaskQueueInterface::GetSingleton()) {tasks->QueueNodeDetach(child);return true;}
            }
            if(auto* parent=child->parent) {parent->DetachChild(child);parent->UpdateWorldBound();}
            return false;
        }
    }

    WorldMarkerRuntime& WorldMarkerRuntime::GetSingleton() noexcept
    {static WorldMarkerRuntime singleton;return singleton;}
    void WorldMarkerRuntime::Bump(const char* status) noexcept
    {if(status) status_=status;++revision_;}
    bool WorldMarkerRuntime::IsMarker(const RE::TESObjectREFR* ref) noexcept
    {return ref && ref->GetBaseObject() && !Skyrim::ActorInteractionNavigation::IsPrivateMarker(ref) && MarkerPlacementPolicy::IsMarkerBase(ref->GetBaseObject()->GetFormID());}
    WorldMarkerRuntime::View* WorldMarkerRuntime::FindView(std::uint32_t id) noexcept
    {for(auto& view:views_) if(view.used && view.id==id) return &view;return nullptr;}
    const WorldMarkerRuntime::View* WorldMarkerRuntime::FindView(std::uint32_t id) const noexcept
    {for(const auto& view:views_) if(view.used && view.id==id) return &view;return nullptr;}
    bool WorldMarkerRuntime::Owns(const RE::TESObjectREFR* ref) const noexcept
    {
        if(!ref || !ref->GetBaseObject()) return false;
        for(const auto& item:owned_) if(item.ref.get()==ref && MarkerPlacementPolicy::CanDeleteOwned(true,
            item.id,ref->GetFormID(),item.base,ref->GetBaseObject()->GetFormID())) return true;
        return false;
    }
    std::uint32_t WorldMarkerRuntime::SceneNumber(const RE::TESObjectREFR* ref) const noexcept
    {for(const auto& item:owned_)if(item.ref.get()==ref&&Owns(ref))return item.number;return 0;}
    std::string WorldMarkerRuntime::DisplayName(const RE::TESObjectREFR* ref) const
    {
        if(!IsMarker(ref))return "MARKER UNAVAILABLE";
        const bool heading=ref->GetBaseObject()->GetFormID()==MarkerPlacementPolicy::kXMarkerHeading;
        if(const auto number=SceneNumber(ref))return "Marker "+std::to_string(number)+(heading?" (heading)":"");
        for(std::size_t i=kOwnedCapacity;i<views_.size();++i)if(views_[i].used&&views_[i].id==ref->GetFormID())
            return "Game marker "+std::to_string(i-kOwnedCapacity+1)+(heading?" (heading)":"");
        return heading?"Game marker (heading)":"Game marker";
    }
    void WorldMarkerRuntime::SetDestinationView(bool enabled,bool gameMarkers) noexcept
    {
        if(!active_)return;
        if(enabled){
            if(!destinationView_)destinationPriorVisible_=visible_;
            destinationView_=true;destinationGameMarkers_=gameMarkers;visible_=true;
        }else if(destinationView_){
            destinationView_=false;destinationGameMarkers_=false;
            if(visible_)visible_=destinationPriorVisible_;
        }else return;
        Refresh();Bump(nullptr);
    }
    void WorldMarkerRuntime::BeginSession() noexcept
    {
        Release();active_=true;visible_=editorEnabled_=false;first_=listCount_=pendingSelect_=0;ticks_=0;
        destinationView_=destinationGameMarkers_=destinationPriorVisible_=false;nextSceneNumber_=0;
        ++generation_;Bump("MARKERS READY");
        spdlog::info("M1_WORLD_MARKER session=BEGIN models=VANILLA baseX=0000003B baseHeading=00000034 visualOwner=CINEMA referenceOwner=PER_SESSION");
    }
    bool WorldMarkerRuntime::Retire(Owned& item,const char* reason) noexcept
    {
        auto* ref=item.ref.get();
        if(!ref) {item={};return true;}
        if(!Owns(ref)) {
            spdlog::error("M1_WORLD_MARKER cleanup=REJECT ref={:08X} reason=OWNERSHIP_IDENTITY",item.id);return false;
        }
        GeneralWorldEditorRuntime::GetSingleton().ForgetReference(item.id);
        if(auto* view=FindView(item.id)) HideView(*view);
        // Native deletion is only for the exact dynamic reference we created.
        // Existing game markers and their base forms never enter this path.
        ref->Disable();ref->SetDelete(true);
        const bool retired=ref->IsDisabled() && (ref->IsDeleted() || ref->IsMarkedForDeletion());
        spdlog::info("M1_WORLD_MARKER cleanup={} ref={:08X} base={:08X} reason={} disabled={} deleted={} owner=CINEMA_DYNAMIC_REFERENCE",
            retired?"RETIRED":"PENDING",item.id,item.base,reason,ref->IsDisabled()?1:0,(ref->IsDeleted()||ref->IsMarkedForDeletion())?1:0);
        if(retired) item={};return retired;
    }
    void WorldMarkerRuntime::Release() noexcept
    {
        if(!active_) return;
        SetEditorEnabled(false);std::uint32_t retired{},remaining{};
        for(auto& item:owned_) if(item.ref) {if(Retire(item,"SESSION_END")) ++retired;else ++remaining;}
        for(auto& view:views_) {HideView(view);view={};}
        // Strong holds are released after the engine has received deletion.
        // If a foreign identity failed the guard, do not mutate that reference.
        for(auto& item:owned_) item={};
        templates_.fill({});attempted_.fill(false);list_.fill(0);listCount_=first_=pendingSelect_=0;
        active_=visible_=editorEnabled_=false;destinationView_=destinationGameMarkers_=destinationPriorVisible_=false;
        ++generation_;Bump("MARKERS IDLE");
        spdlog::info("M1_WORLD_MARKER session=END retired={} remainingOwned={} gameMarkerDelete=0 baseWrite=0",retired,remaining);
    }
    RE::NiNode* WorldMarkerRuntime::Template(bool heading) noexcept
    {
        const std::size_t index=heading?1:0;
        if(templates_[index]) return templates_[index].get();
        if(attempted_[index]) return nullptr;attempted_[index]=true;
        RE::BSModelDB::DBTraits::ArgsType args{};RE::NiPointer<RE::NiNode> model{};
        const auto result=RE::BSModelDB::Demand(kModels[index],model,args);
        if(result!=RE::BSResource::ErrorCode::kNone || !model) {
            Bump("MARKER MODEL UNAVAILABLE");spdlog::error("M1_WORLD_MARKER model=UNAVAILABLE asset={}",kModels[index]);return nullptr;
        }
        templates_[index]=model;return model.get();
    }
    bool WorldMarkerRuntime::EnsureView(RE::TESObjectREFR* ref,bool owned) noexcept
    {
        if(!IsMarker(ref)) return false;
        if(FindView(ref->GetFormID())) return true;
        const auto begin=owned?0:kOwnedCapacity,end=owned?kOwnedCapacity:views_.size();
        for(auto i=begin;i<end;++i) {
            auto& view=views_[i];if(view.used) continue;
            view.used=true;view.id=ref->GetFormID();view.base=ref->GetBaseObject()->GetFormID();view.handle=ref->GetHandle();
            return true;
        }
        return false;
    }
    void WorldMarkerRuntime::HideView(View& view) noexcept
    {
        if(!view.pivot) return;
        view.pivot->SetAppCulled(true);
        if(!view.detachPending && (view.attachPending || view.pivot->parent)) {
            view.detachPending=Detach(view.pivot.get());view.attachPending=false;
        }
    }
    bool WorldMarkerRuntime::UpdateView(View& view) noexcept
    {
        auto held=view.handle.get();auto* ref=held.get();
        auto* cell=ref?ref->GetParentCell():nullptr;
        auto* loaded=cell?cell->GetRuntimeData().loadedData:nullptr;
        auto* parent=loaded?loaded->cell3D.get():nullptr;
        if(!parent) {
            // The pinned SDK's accessor spells its forward declaration
            // Scenegraph, while the defined class is SceneGraph. Validate the
            // runtime NiRTTI before using the actual class; do not patch the SDK.
            auto* opaque=RE::Main::WorldRootNode();
            auto* scene=opaque?netimmerse_cast<RE::SceneGraph*>(reinterpret_cast<RE::NiAVObject*>(opaque)):nullptr;
            auto* geometry=scene?scene->GetObjectByName("Scene Root"):nullptr;
            parent=geometry?geometry->AsNode():nullptr;
        }
        auto* camera=RE::Main::WorldRootCamera();
        const bool live=visible_ && (!destinationView_||destinationGameMarkers_||Owns(ref)) && IsMarker(ref) && ref->GetFormID()==view.id && ref->GetBaseObject()->GetFormID()==view.base &&
            !ref->IsDeleted() && !ref->IsMarkedForDeletion() && cell && cell->IsAttached() && parent && camera &&
            MarkerPlacementPolicy::Finite(ref->GetPosition()) && MarkerPlacementPolicy::Finite(ref->GetAngle()) &&
            MarkerPlacementPolicy::Finite(parent->world.translate) && std::isfinite(parent->world.scale) && std::abs(parent->world.scale)>1.0e-6F &&
            (Owns(ref) || ref->GetPosition().GetDistance(camera->world.translate)<=kDisplayRange);
        if(!live) {HideView(view);return false;}
        if(!view.pivot) {
            auto* source=Template(view.base==MarkerPlacementPolicy::kXMarkerHeading);
            RE::NiPointer<RE::NiAVObject> clone{source?source->Clone():nullptr};
            auto* model=clone?clone->AsNode():nullptr;
            if(!model) return false;
            view.pivot.reset(RE::NiNode::Create(1));if(!view.pivot) return false;
            view.visual.reset(model);view.pivot->name="CinemaWorldMarkerPivot";
            view.pivot->AttachChild(model,true);view.visual->local.translate={0,0,0};
            ref->InitNonNPCAnimation(*model);PrepareShapes(model);
        }
        if(view.detachPending) {
            if(view.pivot->parent) return false;
            view.detachPending=false;view.parent=nullptr;
        }
        if(view.pivot->parent && view.pivot->parent!=parent) {HideView(view);return false;}
        const auto position=ref->GetPosition(),angle=ref->GetAngle();
        const auto rawScale=ref->GetReferenceRuntimeData().refScale;
        if(view.initialized && (view.lastPosition.GetDistance(position)>0.001F ||
            view.lastAngle.GetDistance(angle)>0.00001F || view.lastScale!=rawScale)) Bump(nullptr);
        view.lastPosition=position;view.lastAngle=angle;view.lastScale=rawScale;
        RE::NiMatrix3 rotation{};rotation.SetEulerAnglesXYZ(angle.x,angle.y,angle.z);
        view.pivot->local.translate=parent->world.Invert()*position;
        view.pivot->local.rotate=parent->world.rotate.Transpose()*rotation;
        view.pivot->local.scale=ref->GetScale()/parent->world.scale;
        if(view.attachPending) {
            if(view.pivot->parent!=parent) return false;
            view.attachPending=false;
        }
        if(!view.pivot->parent) {
            view.parent.reset(parent);view.pivot->SetAppCulled(true);
            if(!Attach(parent,view.pivot.get(),view.attachPending)) return false;
            if(view.attachPending) return false;
        }
        UpdateTree(view.pivot.get());parent->UpdateWorldBound();
        const float error=view.pivot->world.translate.GetDistance(position);
        if(!std::isfinite(error) || error>0.02F || !std::isfinite(view.visual->worldBound.radius) || view.visual->worldBound.radius<=0) {
            view.pivot->SetAppCulled(true);return false;
        }
        if(!view.initialized) {
            view.initialized=true;spdlog::info("M1_WORLD_MARKER visual=READY ref={:08X} base={:08X} asset={} reference3DWrite=0 worldError={:.6f} boundsRadius={:.3f}",
                view.id,view.base,kModels[view.base==MarkerPlacementPolicy::kXMarkerHeading?1:0],error,view.visual->worldBound.radius);
        }
        return true;
    }
    RE::NiAVObject* WorldMarkerRuntime::VisualRoot(const RE::TESObjectREFR* ref) const noexcept
    {
        if(!visible_ || !IsMarker(ref)) return nullptr;
        const auto* view=FindView(ref->GetFormID());if(!view || !view->pivot || view->attachPending || view->detachPending || view->pivot->GetAppCulled()) return nullptr;
        auto held=view->handle.get();
        return held.get()==ref && view->pivot->parent==view->parent.get()?view->pivot.get():nullptr;
    }
    bool WorldMarkerRuntime::SyncReference(RE::TESObjectREFR* ref) noexcept
    {
        if(!IsMarker(ref)) return false;
        if(auto* view=FindView(ref->GetFormID())) {
            if(!visible_ || !ref->GetParentCell() || !ref->GetParentCell()->IsAttached()) return true;
            return UpdateView(*view);
        }
        return true; // terminal restore can be data-only after a cell unload.
    }
    void WorldMarkerRuntime::Scan() noexcept
    {
        if(!visible_ || (destinationView_&&!destinationGameMarkers_)) return;
        auto* camera=RE::Main::WorldRootCamera();if(!camera) return;
        struct Candidate {RE::NiPointer<RE::TESObjectREFR> ref;float distance{};};
        std::vector<Candidate> candidates;
        const auto visit=[&](RE::TESObjectCELL* cell) {
            if(!cell || !cell->IsAttached()) return;
            cell->ForEachReference([&](RE::TESObjectREFR* ref) {
                if(IsMarker(ref) && !ref->IsDeleted() && !ref->IsMarkedForDeletion() && !Owns(ref)) {
                    const float distance=ref->GetPosition().GetDistance(camera->world.translate);
                    if(std::isfinite(distance) && distance<=kDisplayRange) candidates.push_back({RE::NiPointer<RE::TESObjectREFR>{ref},distance});
                }
                return RE::BSContainer::ForEachResult::kContinue;
            });
        };
        if(auto* tes=RE::TES::GetSingleton()) {
            if(tes->interiorCell) visit(tes->interiorCell);
            else if(tes->gridCells) for(std::uint32_t x=0;x<tes->gridCells->length;++x)
                for(std::uint32_t y=0;y<tes->gridCells->length;++y) visit(tes->gridCells->GetCell(x,y));
            if(tes->worldSpace) visit(tes->worldSpace->GetSkyCell());
        }
        std::sort(candidates.begin(),candidates.end(),[](const auto& a,const auto& b) {
            return a.distance!=b.distance?a.distance<b.distance:a.ref->GetFormID()<b.ref->GetFormID();
        });
        for(const auto& candidate:candidates) (void)EnsureView(candidate.ref.get(),false);
    }
    void WorldMarkerRuntime::RebuildList() noexcept
    {
        std::array<std::uint32_t,kOwnedCapacity+kGameCapacity> next{};std::uint32_t count{};
        for(const auto& view:views_) if(view.used) {
            auto held=view.handle.get();if(VisualRoot(held.get())) next[count++]=view.id;
        }
        if(next!=list_ || count!=listCount_) {list_=next;listCount_=count;++generation_;Bump(nullptr);}
        first_=MarkerPlacementPolicy::ScrollFirst(first_,listCount_,
            static_cast<std::uint32_t>(WorldMarkerSnapshot::kRows),false,0);
    }
    void WorldMarkerRuntime::Tick() noexcept
    {
        if(!active_) return;++ticks_;
        if(editorEnabled_ && !GeneralWorldEditorRuntime::GetSingleton().EditorEnabled()) SetEditorEnabled(false);
        if(visible_ && ticks_%120==1) Scan();
        for(auto& view:views_) if(view.used) (void)UpdateView(view);
        RebuildList();
        if(pendingSelect_) {
            auto* ref=RE::TESForm::LookupByID<RE::TESObjectREFR>(pendingSelect_);
            if(VisualRoot(ref)) {
                if(editorEnabled_) GeneralWorldEditorRuntime::GetSingleton().SelectReference(ref);
                pendingSelect_=0;Bump("NEW MARKER READY");
            } else if(visible_ && std::chrono::steady_clock::now()>=pendingDeadline_) {
                const auto expired=pendingSelect_;pendingSelect_=0;
                for(auto& item:owned_) if(item.id==expired && item.ref) {
                    if(Retire(item,"DISPLAY_TIMEOUT")) if(auto* view=FindView(expired)) *view={};
                    break;
                }
                Bump("MARKER DISPLAY FAILED");
            }
        }
    }
    void WorldMarkerRuntime::SetEditorEnabled(bool enabled) noexcept
    {
        if(!active_)return;
        if(enabled)SetDestinationView(false);
        if(enabled==editorEnabled_)return;editorEnabled_=enabled;
        auto& objects=GeneralWorldEditorRuntime::GetSingleton();
        if(enabled) {visible_=true;objects.SetMarkerOnly(true);objects.SetEditorEnabled(true);objects.SetTool(WorldObjectTool::Move);Refresh();}
        else {
            objects.SetEditorEnabled(false);objects.SetMarkerOnly(false);
            // F3l R22: the marks belong to this panel, which has the only button to hide them. Left shown, they stayed in the
            // picture until Cinema closed. The Behavior panel shows markers by its own rule and may have opened already.
            objects.DeselectMarker();
            if(destinationView_)destinationPriorVisible_=false;else visible_=false;
            Refresh();
        }
        Bump(enabled?"CLICK A MARKER":"MARKER EDITOR CLOSED");
    }
    void WorldMarkerRuntime::ToggleVisible() noexcept
    {
        if(!active_) return;visible_=!visible_;
        if(!visible_) GeneralWorldEditorRuntime::GetSingleton().DeselectMarker();
        else attempted_.fill(false);
        Refresh();Bump(visible_?"MARKERS SHOWN":"MARKERS HIDDEN");
    }
    void WorldMarkerRuntime::Refresh() noexcept
    {
        if(!active_) return;attempted_.fill(false);Scan();
        for(auto& view:views_) if(view.used) (void)UpdateView(view);
        RebuildList();Bump(nullptr);
    }
    void WorldMarkerRuntime::Create(bool heading) noexcept
    {(void)CreateReference(heading,false);}
    RE::ObjectRefHandle WorldMarkerRuntime::CreateDestination() noexcept
    {return CreateReference(true,true);}
    RE::ObjectRefHandle WorldMarkerRuntime::CreateReference(bool heading,bool destination) noexcept
    {
        if(!active_ || (!destination&&(!editorEnabled_ || !GeneralWorldEditorRuntime::GetSingleton().EditorEnabled()))) return {};
        if(pendingSelect_) {Bump("MARKER DISPLAY PENDING");return {};}
        Owned* slot=nullptr;for(auto& item:owned_) if(!item.ref) {slot=&item;break;}
        if(!slot) {Bump("SESSION MARKER LIMIT (32)");return {};}
        const auto baseId=heading?MarkerPlacementPolicy::kXMarkerHeading:MarkerPlacementPolicy::kXMarker;
        auto* base=RE::TESForm::LookupByID<RE::TESObjectSTAT>(baseId);
        auto* data=RE::TESDataHandler::GetSingleton();
        if(!base || !data || !Template(heading)) {Bump("MARKER MODEL UNAVAILABLE");return {};}
        Skyrim::ViewportCreatePlacement pose{};const char* reason{};
        const bool positioned=destination?Skyrim::BuildViewportDestinationPlacement(pose,reason):Skyrim::BuildViewportCreatePlacement(pose,reason);
        if(!positioned) {
            Bump(reason);spdlog::warn("M1_WORLD_MARKER create=REJECT reason={} fallbackPosition=NONE",reason);return {};
        }
        RE::NiPoint3 angle{};
        if(heading) angle.z=std::atan2(pose.direction.x,pose.direction.y);
        auto handle=data->CreateReferenceAtLocation(base,pose.position,angle,pose.cell,
            pose.cell->GetRuntimeData().worldSpace,nullptr,nullptr,RE::ObjectRefHandle{},false,true);
        auto ref=handle.get();
        if(!ref) {Bump("MARKER CREATE FAILED");return {};}
        slot->ref=ref;slot->id=ref->GetFormID();slot->base=baseId;slot->number=++nextSceneNumber_;
        visible_=true;
        const bool accepted=Owns(ref.get()) && ref->GetPosition().GetDistance(pose.position)<=0.02F &&
            ref->GetParentCell() && ref->GetParentCell()->IsAttached() && EnsureView(ref.get(),true);
        if(!accepted) {(void)Retire(*slot,"CREATE_REJECT");Bump("MARKER CREATE DID NOT COMMIT");return {};}
        pendingSelect_=ref->GetFormID();
        if(!destination)GeneralWorldEditorRuntime::GetSingleton().SetTool(WorldObjectTool::Move);
        pendingDeadline_=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        Tick();Bump(pendingSelect_?"MARKER DISPLAY PENDING":"NEW MARKER READY");
        spdlog::info("M1_WORLD_MARKER create=REFERENCE_COMMITTED ref={:08X} base={:08X} position=({:.3f},{:.3f},{:.3f}) distance={:.2f} screen=({:.5f},{:.5f}) shortened={} placement=VIEW_CENTER source=ACTIVE_RENDER_CAMERA cell={:08X} forcePersist=0 autoSelect=WHEN_VISIBLE",
            ref->GetFormID(),baseId,pose.position.x,pose.position.y,pose.position.z,pose.distance,pose.screenX,pose.screenY,pose.shortened?1:0,pose.cell->GetFormID());
        if(destination)spdlog::info("M1_WORLD_MARKER destination=CREATED ref={:08X} number={} groundAligned=1 editorSelectionWrite=0",ref->GetFormID(),slot->number);
        return handle;
    }
    void WorldMarkerRuntime::DeleteSelected(std::uint32_t expectedId) noexcept
    {
        const auto selected=GeneralWorldEditorRuntime::GetSingleton().Snapshot().selectedFormId;
        if(!active_ || !editorEnabled_ || !expectedId || expectedId!=selected) return;
        for(auto& item:owned_) if(item.id==selected && item.ref) {
            if(Retire(item,"USER_DELETE")) {
                if(auto* view=FindView(selected)) {*view={};}
                if(pendingSelect_==selected) pendingSelect_=0;
                Refresh();Bump("SESSION MARKER DELETED");
            }
            return;
        }
        Bump("GAME MARKER CANNOT BE DELETED");
    }
    void WorldMarkerRuntime::Select(std::uint32_t id,std::uint64_t generation) noexcept
    {
        if(!editorEnabled_ || generation!=generation_) return;
        auto* view=FindView(id);auto ref=view?view->handle.get():RE::NiPointer<RE::TESObjectREFR>{};
        if(!VisualRoot(ref.get())) return;
        GeneralWorldEditorRuntime::GetSingleton().SelectReference(ref.get());pendingSelect_=0;Bump("MARKER SELECTED");
    }
    void WorldMarkerRuntime::Scroll(bool forward,std::uint32_t rows) noexcept
    {
        if(!active_ || !editorEnabled_) return;
        const auto next=MarkerPlacementPolicy::ScrollFirst(first_,listCount_,
            static_cast<std::uint32_t>(WorldMarkerSnapshot::kRows),forward,std::min(rows,16U));
        if(next==first_) return;
        first_=next;++generation_;Bump(nullptr);
    }
    WorldMarkerSnapshot WorldMarkerRuntime::Snapshot() const
    {
        WorldMarkerSnapshot out{};out.editorEnabled=editorEnabled_;out.visible=visible_;out.status=status_;
        out.total=listCount_;out.first=first_;out.generation=generation_;out.revision=revision_;
        for(const auto& item:owned_) if(item.ref) ++out.owned;
        out.canCreate=active_ && editorEnabled_ && !pendingSelect_ && out.owned<kOwnedCapacity;
        out.selected=GeneralWorldEditorRuntime::GetSingleton().Snapshot().selectedFormId;
        auto* selected=RE::TESForm::LookupByID<RE::TESObjectREFR>(out.selected);
        out.canDelete=Owns(selected);
        if(IsMarker(selected)) {
            const auto name=DisplayName(selected);
            const auto pos=selected->GetPosition();char text[180]{};
            std::snprintf(text,sizeof(text),"%s\nX %.1f  Y %.1f  Z %.1f  Heading %.1f",name.c_str(),
                pos.x,pos.y,pos.z,selected->GetAngle().z*180.0F/3.14159265358979323846F);
            out.selectedLabel=text;
        }
        for(std::size_t row=0;row<WorldMarkerSnapshot::kRows && first_+row<listCount_;++row) {
            const auto id=list_[first_+row];const auto* view=FindView(id);if(!view) continue;
            auto ref=view->handle.get();
            out.ids[out.count]=id;out.labels[out.count++]=DisplayName(ref.get());
        }
        return out;
    }
}
