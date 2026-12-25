#include "Control/EquipmentRuntime.h"
#include "Focus/FocusResolver.h"
#include <algorithm>
#include <limits>
#include <thread>
#include <SKSE/SKSE.h>

#ifdef GetObject
#undef GetObject  // Win32 GDI macro conflicts with CommonLib's typed accessor.
#endif

static_assert(CINEMA_EQUIPMENT_REV == 0x0003);

namespace Cinema::Control
{
    namespace {
        constexpr RE::FormType kTypes[] = {RE::FormType::Armor, RE::FormType::Weapon, RE::FormType::Ammo,
            RE::FormType::AlchemyItem, RE::FormType::Ingredient, RE::FormType::Book, RE::FormType::Scroll,
            RE::FormType::Misc, RE::FormType::KeyMaster, RE::FormType::SoulGem, RE::FormType::Light,
            RE::FormType::Apparatus, RE::FormType::Note};
        constexpr const char* kCategories[] = {"ALL ITEMS", "ARMOR / CLOTHING", "WEAPONS", "AMMO",
            "POTIONS / FOOD", "INGREDIENTS", "BOOKS / SCROLLS", "MISC / KEYS / SOUL GEMS", "LIGHTS"};
        const RE::BGSEquipSlot* HandSlot(bool left) {
            auto* defaults = RE::BGSDefaultObjectManager::GetSingleton();
            return defaults ? defaults->GetObject<RE::BGSEquipSlot>(left ? RE::DEFAULT_OBJECT::kLeftHandEquip : RE::DEFAULT_OBJECT::kRightHandEquip) : nullptr;
        }
        std::string_view Plugin(RE::TESBoundObject* object) noexcept {
            auto* file=object ? object->GetFile(0) : nullptr;
            return file ? file->GetFilename() : std::string_view{};
        }
        bool Managed(RE::TESBoundObject* object) noexcept {
            if (!object || !object->As<RE::TESObjectARMO>()) return false;
            if (Plugin(object)=="SOMBodyEngine.esm") return true; // Authored core physics carriers, not clothing.
            if (Plugin(object)!="CyberCritters.esp") return false; // Dynamic forms may have no origin file.
            const auto local=object->GetLocalFormID();
            return local==0xE11 || local==0xE12;
        }
        std::uint32_t ItemKey(RE::TESBoundObject* object) noexcept {
            if (!object) return 0;
            if (Plugin(object)=="CyberCritters.esp")
                if (const auto base=EquipmentPolicy::CyberShoeBase(object->GetLocalFormID()))
                    if (auto* form=RE::TESDataHandler::GetSingleton()->LookupForm<RE::TESObjectARMO>(base,"CyberCritters.esp")) return form->GetFormID();
            return object->GetFormID();
        }
        RE::TESBoundObject* Partner(RE::TESBoundObject* object) noexcept {
            if (Plugin(object)!="CyberCritters.esp") return nullptr;
            const auto local=EquipmentPolicy::CyberShoePartner(object->GetLocalFormID());
            return local ? RE::TESDataHandler::GetSingleton()->LookupForm<RE::TESObjectARMO>(local,"CyberCritters.esp") : nullptr;
        }
        bool Worn(RE::Actor* actor,RE::TESBoundObject* object,RE::InventoryEntryData* entry) noexcept {
            return entry && (entry->IsWorn() || actor->GetEquippedObject(false)==object || actor->GetEquippedObject(true)==object);
        }
        RE::ExtraDataList* FreshExtra(RE::InventoryEntryData* entry,std::uint32_t uidBase=0,std::uint16_t uid=0,std::uint8_t hand=0) noexcept {
            if (!entry || !entry->extraLists) return nullptr;
            RE::ExtraDataList* fallback=nullptr;
            for (auto* x:*entry->extraLists) if (x) {
                if (auto* tag=x->GetByType<RE::ExtraUniqueID>();tag && tag->baseID==uidBase && tag->uniqueID==uid) return x;
                if (!fallback || x->HasType(hand==2?RE::ExtraDataType::kWornLeft:RE::ExtraDataType::kWorn)) fallback=x;
            }
            return uidBase ? nullptr : fallback;
        }
        void NativeUnequip(RE::Actor* actor,RE::TESBoundObject* object) {
            auto* manager=RE::ActorEquipManager::GetSingleton(); if(!manager || Managed(object)) return;
            auto inv=actor->GetInventory();auto it=inv.find(object);
            if(it==inv.end() || !it->second.second || !Worn(actor,object,it->second.second.get())) return;
            const auto amount=object->As<RE::TESAmmo>()?static_cast<std::uint32_t>(it->second.first):1U;
            if(object->As<RE::TESObjectWEAP>() || object->As<RE::TESObjectLIGH>()) {
                for(bool left:{false,true})if(actor->GetEquippedObject(left)==object) {
                    auto current=actor->GetInventory();auto found=current.find(object);
                    auto* extra=found==current.end()?nullptr:FreshExtra(found->second.second.get(),0,0,left?2:1);
                    (void)manager->UnequipObject(actor,object,extra,amount,HandSlot(left),false,false,false,false);
                }
            } else (void)manager->UnequipObject(actor,object,FreshExtra(it->second.second.get()),amount,nullptr,false,false,false,false);
        }
        struct ModelState final { bool required{}, known{}, present{}; };
        bool AttachedTo(RE::NiAVObject* node, RE::NiAVObject* root) noexcept {
            // Read native ownership only. Never attach, clone or move a node.
            for (unsigned depth=0; node && depth<128; ++depth, node=node->parent)
                if (node==root) return true;
            return false;
        }
        bool ModelRequired(RE::Actor* actor, RE::TESBoundObject* object) noexcept {
            // Quiver visibility depends on weapon state, not just equipped ammo.
            if (object->As<RE::TESAmmo>()) return false;
            if (auto* armor=object->As<RE::TESObjectARMO>()) {
                const auto* base=actor->GetActorBase();
                const auto sex=base ? std::min(static_cast<unsigned>(base->GetSex()),1U) : 0U;
                // Some utility armor is intentionally model-less. Template
                // lookup is bounded and does not edit shared armor records.
                for (unsigned depth=0; armor && depth<8; ++depth, armor=armor->templateArmor) {
                    for (auto* addon:armor->armorAddons) if (addon) {
                        const auto* path=addon->bipedModels[sex].GetModel();
                        if (path && *path) return true;
                    }
                    if (!armor->armorAddons.empty()) break;
                }
                return false;
            }
            if (auto* weapon=object->As<RE::TESObjectWEAP>()) {
                const auto* path=weapon->GetModel(); return path && *path;
            }
            if (auto* light=object->As<RE::TESObjectLIGH>()) {
                const auto* path=light->GetModel(); return path && *path;
            }
            return false;
        }
        ModelState ReadModel(RE::Actor* actor, RE::TESBoundObject* object) noexcept {
            ModelState state; state.required=ModelRequired(actor,object);
            auto* root=actor->Get3D(false);
            const auto& biped=actor->GetBiped(false);
            state.known=root && biped && biped->root && AttachedTo(biped->root,root);
            if (state.known) for (const auto& part:biped->objects)
                if (part.item==object && part.partClone && AttachedTo(part.partClone.get(),root)) {
                    state.present=true; break;
                }
            return state;
        }
    }
    EquipmentRuntime& EquipmentRuntime::GetSingleton() noexcept { static EquipmentRuntime r; return r; }
    void EquipmentRuntime::Bump(std::string s) { if (status_ != s) { status_ = std::move(s); ++revision_; } }
    void EquipmentRuntime::InvalidateRows() noexcept { if (++generation_ == 0) ++generation_; ++revision_; }
    EquipmentRuntime::ActorLease& EquipmentRuntime::CaptureLease(RE::Actor* actor) {
        for(auto& lease:leases_)if(lease.actor==actor->GetFormID())return lease;
        ActorLease lease;lease.actor=actor->GetFormID();lease.handle=actor->GetHandle();
        auto inv=actor->GetInventory();
        for(auto& [object,data]:inv)if(object && data.first>0 && data.second) {
            lease.counts[ItemKey(object)]+=data.first;
            if(!Equippable(object) || Managed(object) || !Worn(actor,object,data.second.get()))continue;
            auto* weapon=object->As<RE::TESObjectWEAP>();
            const bool bothHands=weapon && (weapon->IsTwoHandedSword() || weapon->IsTwoHandedAxe() || weapon->IsBow() || weapon->IsCrossbow());
            const bool handheld=!bothHands && (weapon || object->As<RE::TESObjectLIGH>());
            for(std::uint8_t hand:handheld?std::initializer_list<std::uint8_t>{1,2}:std::initializer_list<std::uint8_t>{0}) {
                if(hand && actor->GetEquippedObject(hand==2)!=object)continue;
                WornInstance worn;worn.item=object->GetFormID();worn.hand=hand;
                if(auto* extra=FreshExtra(data.second.get(),0,0,hand))
                    if(auto* tag=extra->GetByType<RE::ExtraUniqueID>()){worn.uidBase=tag->baseID;worn.uid=tag->uniqueID;}
                lease.worn.push_back(worn);
            }
        }
        spdlog::info("M1_EQUIPMENT lease=CAPTURE actor={:08X} inventoryKinds={} wornInstances={} lifetime=SESSION",lease.actor,lease.counts.size(),lease.worn.size());
        leases_.push_back(std::move(lease));return leases_.back();
    }
    void EquipmentRuntime::RefreshModel(RE::Actor* actor,const char* reason) {
        if(!actor || actor->IsDead() || !actor->Is3DLoaded() || Focus::FocusResolver::GetSingleton().IsSceneActor(actor))return;
        auto* process=actor->GetActorRuntimeData().currentProcess;if(!process || !process->middleHigh || !process->high)return;
        process->Set3DUpdateFlag(RE::RESET_3D_FLAGS::kModel);
        actor->Update3DModel();
        spdlog::info("M1_EQUIPMENT model=COMMIT actor={:08X} reason={} native=1 skeletonReset=0",actor->GetFormID(),reason);
    }
    void EquipmentRuntime::RemoveOwnedAdditions(RE::Actor* actor,ActorLease& lease) {
        for(auto& added:lease.added)if(added.count>0) {
            auto inv=actor->GetInventory();std::int32_t familyCount=0;
            for(auto& [object,data]:inv)if(object && data.first>0 && ItemKey(object)==added.key)familyCount+=data.first;
            for(auto& [object,data]:inv)if(object && data.first>0 && data.second && ItemKey(object)==added.key) {
                auto* tagged=FreshExtra(data.second.get(),added.uidBase,added.uid);
                if(!tagged)continue;
                const auto taggedBefore=tagged->GetCount();
                const auto remove=std::min(added.count,taggedBefore);
                if(remove>0) {
                    actor->RemoveItem(object,remove,RE::ITEM_REMOVE_REASON::kRemove,tagged,nullptr);
                    auto after=actor->GetInventory();auto same=after.find(object);
                    auto* stillTagged=same!=after.end() && same->second.second ? FreshExtra(same->second.second.get(),added.uidBase,added.uid) : nullptr;
                    auto removed=std::clamp(taggedBefore-(stillTagged?stillTagged->GetCount():0),0,remove);
                    std::int32_t familyAfter=0;
                    for(auto& [other,value]:after)if(other && value.first>0 && ItemKey(other)==added.key)familyAfter+=value.first;
                    if(Partner(object))removed=std::clamp(familyCount-familyAfter,0,remove);
                    added.count-=removed;familyCount=familyAfter;
                }
            }
            // Only the exact declared Cyber Critters pair may destroy a tag by
            // script remove/add conversion. Count fallback is never generic.
            auto* original=RE::TESForm::LookupByID<RE::TESBoundObject>(added.item);
            if(added.count>0 && original && Partner(original)) {
                const auto baseline=lease.counts.contains(added.key)?lease.counts.at(added.key):0;
                auto remaining=EquipmentPolicy::OwnedExcess(familyCount,baseline,added.count);
                auto current=actor->GetInventoryCounts();
                for(auto& [object,count]:current)if(object && count>0 && ItemKey(object)==added.key && remaining>0) {
                    const auto remove=std::min(remaining,count);
                    actor->RemoveItem(object,remove,RE::ITEM_REMOVE_REASON::kRemove,nullptr,nullptr);
                    std::int32_t after=0;
                    for(auto& [other,value]:actor->GetInventoryCounts())if(other && value>0 && ItemKey(other)==added.key)after+=value;
                    const auto removed=std::clamp(familyCount-after,0,remove);
                    remaining-=removed;added.count-=removed;familyCount=after;
                }
            }
            spdlog::info("M1_EQUIPMENT cleanup=ADD_RETIRE actor={:08X} item={:08X} key={:08X} remainingOwned={}",lease.actor,added.item,added.key,added.count);
        }
    }
    void EquipmentRuntime::RemoveNewHelpers(RE::Actor* actor,const ActorLease& lease) {
        auto inv=actor->GetInventory();
        for(auto& [object,data]:inv)if(object && data.first>0 && data.second && Managed(object) && Plugin(object)=="CyberCritters.esp" && !Worn(actor,object,data.second.get())) {
            const auto key=ItemKey(object);const auto before=lease.counts.contains(key)?lease.counts.at(key):0;
            const auto remove=EquipmentPolicy::OwnedExcess(data.first,before,data.first);
            if(remove>0)actor->RemoveItem(object,remove,RE::ITEM_REMOVE_REASON::kRemove,nullptr,nullptr);
        }
    }
    void EquipmentRuntime::RestoreLease(ActorLease& lease) {
        if(!lease.touched)return;
        auto ref=lease.handle.get();auto* actor=ref.get();
        if(!actor || actor->GetFormID()!=lease.actor || actor->IsDeleted() || Focus::FocusResolver::GetSingleton().IsSceneActor(actor)) {
            spdlog::warn("M1_EQUIPMENT cleanup=RESTORE_SKIPPED actor={:08X} reason=ACTOR_OWNER_UNAVAILABLE",lease.actor);return;
        }
        auto inv=actor->GetInventory();
        for(auto& [object,data]:inv)if(object && data.first>0 && data.second && Equippable(object) && !Managed(object) && Worn(actor,object,data.second.get())) {
            // Retire the current non-system instances as one terminal batch.
            // A same-base enchanted copy must not block the original unique
            // instance from being restored with force=false.
            NativeUnequip(actor,object);
        }
        RemoveOwnedAdditions(actor,lease);
        auto worn=lease.worn;
        std::stable_sort(worn.begin(),worn.end(),[](const WornInstance& a,const WornInstance& b){
            auto* aa=RE::TESForm::LookupByID<RE::TESObjectARMO>(a.item);auto* bb=RE::TESForm::LookupByID<RE::TESObjectARMO>(b.item);
            return bool(aa && aa->HasPartOf(RE::BGSBipedObjectForm::BipedObjectSlot::kBody))>bool(bb && bb->HasPartOf(RE::BGSBipedObjectForm::BipedObjectSlot::kBody));
        });
        auto* manager=RE::ActorEquipManager::GetSingleton();
        if(manager && !actor->IsDead())for(const auto& original:worn) {
            auto* object=RE::TESForm::LookupByID<RE::TESBoundObject>(original.item);if(!object)continue;
            auto current=actor->GetInventory();auto it=current.find(object);
            if(it==current.end() || it->second.first<=0) {
                object=Partner(object);it=object?current.find(object):current.end();
            }
            if(it==current.end() || it->second.first<=0 || !it->second.second) {
                spdlog::warn("M1_EQUIPMENT cleanup=BASELINE_ITEM_MISSING actor={:08X} item={:08X}",lease.actor,original.item);continue;
            }
            auto* extra=FreshExtra(it->second.second.get(),original.uidBase,original.uid,original.hand);
            const auto amount=object->As<RE::TESAmmo>()?static_cast<std::uint32_t>(it->second.first):1U;
            manager->EquipObject(actor,object,extra,amount,original.hand?HandSlot(original.hand==2):nullptr,false,false,false,false);
        }
        RemoveNewHelpers(actor,lease);RefreshModel(actor,"SESSION_RESTORE");
        spdlog::info("M1_EQUIPMENT cleanup=RESTORE_REQUESTED actor={:08X} wornInstances={} addedKinds={} native=1 force=0",lease.actor,lease.worn.size(),lease.added.size());
    }
    bool EquipmentRuntime::Carryable(RE::TESBoundObject* o) noexcept {
        if (!o || o->IsDeleted() || !o->IsInventoryObject() || Managed(o)) return false;
        if (std::find(std::begin(kTypes), std::end(kTypes), o->GetFormType()) == std::end(kTypes)) return false;
        auto* light = o->As<RE::TESObjectLIGH>(); return !light || light->CanBeCarried();
    }
    bool EquipmentRuntime::Equippable(RE::TESBoundObject* o) noexcept {
        return o && !Managed(o) && (o->As<RE::TESObjectARMO>() || o->As<RE::TESObjectWEAP>() || o->As<RE::TESAmmo>() ||
            (o->As<RE::TESObjectLIGH>() && o->As<RE::TESObjectLIGH>()->CanBeCarried()));
    }
    std::uint8_t EquipmentRuntime::Category(RE::TESBoundObject* o) noexcept {
        switch (o->GetFormType()) {
        case RE::FormType::Armor: return 1; case RE::FormType::Weapon: return 2; case RE::FormType::Ammo: return 3;
        case RE::FormType::AlchemyItem: return 4; case RE::FormType::Ingredient: return 5;
        case RE::FormType::Book: case RE::FormType::Scroll: case RE::FormType::Note: return 6;
        case RE::FormType::Light: return 8; default: return 7;
        }
    }
    EquipmentRuntime::Item EquipmentRuntime::Describe(RE::TESBoundObject* o) {
        Item i; i.id = o->GetFormID(); i.equippable = Equippable(o); i.managed=Managed(o); i.category = Category(o);
        const auto* name = o->GetName(); i.name = name && *name ? name : fmt::format("Item {:08X}", i.id);
        if (i.name.size() > 192) i.name.resize(192);
        if (auto* file = o->GetFile(0)) i.plugin = std::string(file->GetFilename());
        if (i.plugin.empty()) i.plugin = "RUNTIME ITEMS";
        if (auto* armor = o->As<RE::TESObjectARMO>()) i.slots = static_cast<std::uint32_t>(armor->GetSlotMask());
        return i;
    }
    RE::Actor* EquipmentRuntime::SyncActor() noexcept {
        auto& focus = Focus::FocusResolver::GetSingleton();
        auto* actor = session_ ? focus.ControlledActor() : nullptr;
        const auto id = actor ? actor->GetFormID() : 0;
        if (id != actor_) {
            if(pendingItem_ && pendingCount_==0)
                for(auto& lease:leases_)if(lease.actor==actor_) {auto previous=lease.handle.get();RefreshModel(previous.get(),"ACTOR_SWITCH_PENDING");break;}
            actor_ = id; inventory_.clear(); pendingItem_ = 0; offset_ = 0; selected_ = 0; selectedLabel_.clear();
            searchInbox_.Clear(); nextInventory_ = {}; InvalidateRows();
            const auto* name = actor ? actor->GetName() : nullptr; actorLabel_ = name && *name ? name : "None";
            Bump(actor ? "INVENTORY READY" : "SELECT AN ACTOR");
            spdlog::info("M1_EQUIPMENT actor=BOUND form={:08X} generation={}", actor_, generation_);
        }
        if(actor)CaptureLease(actor);
        return actor;
    }
    bool EquipmentRuntime::RequestCurrent(std::uint64_t identity, bool mutation) noexcept {
        auto* actor = SyncActor();
        if (!open_ || !EquipmentPolicy::Current(identity, actor_, generation_)) { Bump("ACTOR OR LIST CHANGED - CLICK AGAIN"); return false; }
        auto& focus = Focus::FocusResolver::GetSingleton();
        if (mutation && (!interactive_ || provider_ || !actor || focus.IsSceneActor(actor) || actor->IsDead() || !actor->Is3DLoaded())) {
            Bump(provider_ ? "SCENE OWNS EQUIPMENT" : "ACTOR NOT READY"); return false;
        }
        if (mutation && pendingItem_) { Bump("WAITING FOR INVENTORY UPDATE"); return false; }
        return actor != nullptr;
    }
    void EquipmentRuntime::ReadInventory(RE::Actor* actor) {
        std::vector<Item> items;
        if (actor) {
            auto inv = actor->GetInventory([](RE::TESBoundObject& o) { return o.IsInventoryObject(); });
            items.reserve(inv.size());
            for (auto& [object, data] : inv) {
                if (!object || data.first <= 0 || !data.second) continue;
                auto i = Describe(object); i.count = data.first; i.worn = data.second->IsWorn();
                if (i.equippable && (actor->GetEquippedObject(false) == object || actor->GetEquippedObject(true) == object)) i.worn = true;
                if (i.equippable) {
                    const auto model=ReadModel(actor,object);
                    i.modelRequired=model.required; i.modelKnown=model.known; i.modelPresent=model.present;
                }
                const auto* display = data.second->GetDisplayName(); if (display && *display) i.name = std::string(display).substr(0,192);
                items.push_back(std::move(i));
            }
            std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
                const auto an = EquipmentPolicy::Lower(a.name), bn = EquipmentPolicy::Lower(b.name);
                return an == bn ? a.id < b.id : an < bn;
            });
        }
        if (items != inventory_) {
            inventory_ = std::move(items); InvalidateRows();
            if (!add_) offset_ = EquipmentPolicy::Offset(offset_, inventory_.size(), rows_);
        }
        if (pendingItem_) {
            auto found = std::find_if(inventory_.begin(), inventory_.end(), [&](const Item& i) { return i.id == pendingItem_; });
            auto* requested=RE::TESForm::LookupByID<RE::TESBoundObject>(pendingItem_);
            if(pendingCount_==0 && requested)if(auto* replacement=Partner(requested)) {
                auto swapped=std::find_if(inventory_.begin(),inventory_.end(),[&](const Item& i){return i.id==replacement->GetFormID();});
                if(swapped!=inventory_.end() && (found==inventory_.end() || (pendingWorn_ && !found->worn && swapped->worn))) {
                    found=swapped;
                    if(pendingResolvedItem_!=found->id) {
                        pendingResolvedItem_=found->id;
                        spdlog::info("M1_EQUIPMENT action=SCRIPT_REBASE actor={:08X} requested={:08X} effective={:08X} owner=CyberCritters pair=EXACT",actor_,pendingItem_,found->id);
                    }
                }
            }
            bool modelPresent=found!=inventory_.end() && found->modelPresent;
            const bool modelKnown=found!=inventory_.end() && found->modelKnown;
            // A script may canonicalize the inventory form before retiring its
            // old rendered clone. Unequip checks both sides of the exact pair.
            if(pendingCount_==0 && !pendingWorn_ && requested) modelPresent=modelPresent || ReadModel(actor,requested).present;
            const auto now=Clock::now();
            const bool done = found != inventory_.end() && (pendingCount_ > 0 ? found->count >= pendingCount_ :
                EquipmentPolicy::Committed(pendingWorn_,found->worn,pendingModelRequired_,modelKnown,modelPresent,now>=pendingVerifyAfter_));
            if (done) {
                spdlog::info("M1_EQUIPMENT action=VERIFIED actor={:08X} item={:08X} worn={} count={} modelGate={} modelKnown={} modelPresent={} modelRefresh={} elapsedMs={}",
                    actor_,pendingItem_,found->worn,found->count,pendingCount_>0?"ADD_COUNT":pendingModelRequired_?"NATIVE_3D":"NOT_REQUIRED",
                    modelKnown,modelPresent,pendingModelRefreshed_,std::chrono::duration_cast<std::chrono::milliseconds>(now-pendingStarted_).count());
                pendingItem_ = 0; Bump(pendingCount_ > 0 ? "ITEM ADDED TO INVENTORY" : pendingWorn_ ? "EQUIPPED" : "UNEQUIPPED"); ++revision_;
            } else if (now >= pendingDeadline_) {
                const bool dataReady=found!=inventory_.end() && found->worn==pendingWorn_;
                spdlog::warn("M1_EQUIPMENT action=NOT_APPLIED actor={:08X} item={:08X} requestedWorn={} dataReady={} modelRequired={} modelKnown={} modelPresent={} modelRefresh={}",
                    actor_,pendingItem_,pendingWorn_,dataReady,pendingModelRequired_,found!=inventory_.end()&&found->modelKnown,
                    found!=inventory_.end()&&found->modelPresent,pendingModelRefreshed_);
                pendingItem_ = 0; Bump(pendingCount_==0 && dataReady ? "EQUIPMENT MODEL DID NOT UPDATE" : "SKYRIM DID NOT APPLY THE CHANGE"); ++revision_;
            } else if (pendingCount_==0 && !pendingModelRefreshed_ && now-pendingStarted_>=std::chrono::milliseconds(250) &&
                found!=inventory_.end() && found->worn==pendingWorn_ && pendingModelRequired_ &&
                (!modelKnown || modelPresent!=pendingWorn_) && !provider_ &&
                actor && !actor->IsDead() && actor->Is3DLoaded() && !Focus::FocusResolver::GetSingleton().IsSceneActor(actor) &&
                actor->GetActorRuntimeData().currentProcess) {
                // The E1 immediate path can acknowledge flags while Cinema's
                // actor presentation has not committed the native model queue.
                // One engine-owned refresh completes that explicit request;
                // no full actor update or persistent equipment enforcement.
                pendingModelRefreshed_=true;
                pendingVerifyAfter_=now+std::chrono::milliseconds(150);
                spdlog::info("M1_EQUIPMENT action=MODEL_REFRESH actor={:08X} item={:08X} requestedWorn={} modelKnown={} modelPresent={} refreshCount=1 native=1",
                    actor_,pendingItem_,pendingWorn_,modelKnown,modelPresent);
                // Update3DModel consumes dirty flags. Request the equipment
                // model explicitly through the SDK, without resetting skeleton,
                // head, face, skin or scale and without raw process-field writes.
                actor->GetActorRuntimeData().currentProcess->Set3DUpdateFlag(RE::RESET_3D_FLAGS::kModel);
                actor->Update3DModel(); // Native AIProcess update + SKSE NiNodeUpdateEvent.
                Bump("UPDATING EQUIPMENT MODEL");
            }
        }
    }
    void EquipmentRuntime::Refilter() {
        visible_.clear();
        for (std::size_t n=0; n<catalog_.size(); ++n) {
            const auto& i = catalog_[n];
            if ((source_ == 0 || i.plugin == sources_[source_]) && (!category_ || i.category == category_) &&
                EquipmentPolicy::Matches(i.name, i.plugin, query_)) visible_.push_back(n);
        }
        offset_ = EquipmentPolicy::Offset(offset_, visible_.size(), rows_);
        if (selected_ && std::none_of(visible_.begin(),visible_.end(),[&](auto n){return catalog_[n].id==selected_;})) { selected_ = 0; selectedLabel_.clear(); }
        ++revision_;
    }
    void EquipmentRuntime::Scan() {
        auto* data = RE::TESDataHandler::GetSingleton(); if (!data) return;
        const auto end = Clock::now() + std::chrono::microseconds(1000);
        unsigned budget = 256; bool changed = false;
        while (scanType_ < std::size(kTypes) && budget-- && Clock::now() < end) {
            auto& forms = data->GetFormArray(kTypes[scanType_]);
            if (scanIndex_ >= forms.size()) { ++scanType_; scanIndex_ = 0; continue; }
            auto* form = forms[static_cast<std::uint32_t>(scanIndex_++)]; ++scanned_;
            auto* object = form ? form->As<RE::TESBoundObject>() : nullptr;
            if (!Carryable(object)) continue;
            if (catalog_.size() >= EquipmentPolicy::kMaxEntries) { limit_ = true; scanType_ = std::size(kTypes); break; }
            auto item = Describe(object);
            if (std::find(sources_.begin(),sources_.end(),item.plugin) == sources_.end()) sources_.push_back(item.plugin);
            const auto index = catalog_.size();
            const bool show = (source_ == 0 || item.plugin == sources_[source_]) &&
                (!category_ || item.category == category_) && EquipmentPolicy::Matches(item.name,item.plugin,query_);
            catalog_.push_back(std::move(item));
            if(show)visible_.push_back(index);
            changed = true;
        }
        if (scanType_ >= std::size(kTypes)) {
            indexing_ = false; complete_ = true;
            // Keep incremental row order. Sorting a huge plugin catalog on one
            // game frame would defeat the scan's bounded work contract.
            if (source_ == 0) std::sort(sources_.begin()+1,sources_.end());
            spdlog::info("M1_EQUIPMENT catalog=READY entries={} plugins={} scanned={} limited={}",catalog_.size(),sources_.size()-1,scanned_,limit_);
            Bump(limit_ ? "CATALOG LIMIT REACHED" : "SELECT AN ITEM, THEN ADD"); changed = true;
        }
        if (changed) ++revision_;
    }
    void EquipmentRuntime::Tick(bool session, bool provider, bool interactive) noexcept {
        if(!session && session_) { Release(); return; }
        if(session && !session_)++releaseTicket_; // Fence late terminal callbacks before a new capture.
        session_ = session; provider_ = provider; interactive_ = interactive;
        if (!session_) { if (open_) SetEditorOpen(false); return; }
        auto* actor = SyncActor(); if (!open_ && !pendingItem_) return;
        if (actor && Clock::now() >= nextInventory_) {
            ReadInventory(actor); nextInventory_ = Clock::now() + std::chrono::milliseconds(pendingItem_ ? 80 : 400);
        }
        if (add_ && indexing_ && interactive_) Scan();
    }
    void EquipmentRuntime::SetEditorOpen(bool open) noexcept {
        if (open_ == open) return; open_ = open; add_ = false; selected_ = 0; selectedLabel_.clear(); offset_ = 0;
        searchInbox_.Clear(); InvalidateRows(); nextInventory_ = {};
        if (open) { if (auto* actor=SyncActor()) ReadInventory(actor); if(!pendingItem_) Bump("INVENTORY READY"); }
        spdlog::info("M1_EQUIPMENT editor={} actor={:08X}",open?"OPEN":"CLOSED",actor_);
    }
    void EquipmentRuntime::ToggleAdd(std::uint64_t identity) noexcept {
        if (!RequestCurrent(identity)) return;
        add_ = !add_; offset_ = 0; selected_ = 0; selectedLabel_.clear(); searchInbox_.Clear(); InvalidateRows();
        if (add_) { if (!complete_) indexing_ = true; Refilter(); Bump(indexing_?"INDEXING PLUGIN ITEMS":"SELECT AN ITEM, THEN ADD"); }
        else Bump("INVENTORY READY");
    }
    void EquipmentRuntime::Scroll(bool next, std::uint32_t n) noexcept {
        if (!open_) return; const auto size=add_?visible_.size():inventory_.size(); n=std::clamp(n,1U,EquipmentPolicy::kRows);
        offset_=EquipmentPolicy::Offset(next?offset_+n:offset_>n?offset_-n:0,size,rows_); ++revision_;
    }
    void EquipmentRuntime::SetRows(std::uint32_t rows,std::uint64_t identity) noexcept {
        if (!RequestCurrent(identity)) return; rows=std::min(rows,EquipmentPolicy::kRows); if(rows==rows_)return;
        rows_=rows;offset_=EquipmentPolicy::Offset(offset_,add_?visible_.size():inventory_.size(),rows_);++revision_;
    }
    void EquipmentRuntime::CycleSource(bool next) noexcept {
        if (!open_ || !add_ || sources_.size()<2) return;
        source_=next?(source_+1)%sources_.size():(source_?source_-1:sources_.size()-1);offset_=0;InvalidateRows();Refilter();
    }
    void EquipmentRuntime::CycleCategory() noexcept {
        if (!open_ || !add_)return;category_=(category_+1)%std::size(kCategories);offset_=0;InvalidateRows();Refilter();
    }
    void EquipmentRuntime::Search(std::uint64_t token,std::uint64_t identity) noexcept {
        auto text=searchInbox_.Take(token,identity);
        if(!text || !add_ || !RequestCurrent(identity))return;
        query_=text->substr(0,96);offset_=0;InvalidateRows();Refilter();
    }
    void EquipmentRuntime::Select(std::uint32_t item,std::uint64_t identity) noexcept {
        if(!add_ || !RequestCurrent(identity))return;
        if(std::none_of(visible_.begin(),visible_.end(),[&](auto n){return catalog_[n].id==item;}))return;
        selected_=item;
        for(const auto& i:catalog_)if(i.id==item){selectedLabel_=i.name+"\n"+i.plugin+fmt::format(" | {:08X}",i.id);break;}
        Bump("SELECTED - ADD TO INVENTORY");++revision_;
    }
    void EquipmentRuntime::ToggleItem(std::uint64_t shownItem,std::uint64_t identity) noexcept {
        if(add_ || !RequestCurrent(identity,true))return;
        const auto id=static_cast<std::uint32_t>(shownItem);const bool wornShown=(shownItem>>32U)==1;
        auto* actor=SyncActor();auto* object=RE::TESForm::LookupByID<RE::TESBoundObject>(id);
        auto inv=actor->GetInventory();auto it=inv.find(object);
        if(it==inv.end() || !it->second.second || it->second.first<=0){Bump("ITEM NO LONGER IN INVENTORY");return;}
        auto* entry=it->second.second.get();
        const bool worn=entry->IsWorn() || actor->GetEquippedObject(false)==object || actor->GetEquippedObject(true)==object;
        if(!EquipmentPolicy::MayToggle(pendingItem_!=0,true,Equippable(object),worn,wornShown)) {
            Bump(Managed(object)?"THIS ITEM IS MANAGED BY ITS MOD":Equippable(object)?"EQUIPMENT CHANGED - CLICK AGAIN":"THIS ITEM IS NOT EQUIPMENT");nextInventory_={};return;
        }
        auto* manager=RE::ActorEquipManager::GetSingleton();if(!manager)return;
        CaptureLease(actor).touched=true;
        const auto model=ReadModel(actor,object);
        const bool repair=EquipmentPolicy::RepairModel(worn,model.required,model.known,model.present);
        const auto amount=object->As<RE::TESAmmo>()?static_cast<std::uint32_t>(it->second.first):1U;
        // Resolve the actual inventory instance at execution, not a cached
        // ExtraDataList. Enchantments/custom names and left-hand flags survive.
        RE::ExtraDataList* extra=nullptr;
        if(entry->extraLists)for(auto* x:*entry->extraLists)if(x && (!worn || x->HasType(RE::ExtraDataType::kWorn) || x->HasType(RE::ExtraDataType::kWornLeft))) {extra=x;break;}
        if(!repair && worn && (object->As<RE::TESObjectWEAP>() || object->As<RE::TESObjectLIGH>())) {
            // One inventory row aggregates copies. Retire only this object's
            // equipped instances, resolving extras again after each native call.
            for(bool left:{false,true})if(actor->GetEquippedObject(left)==object) {
                const auto* slot=HandSlot(left);if(!slot){Bump("HAND SLOT UNAVAILABLE");return;}
                auto current=actor->GetInventory();auto found=current.find(object);
                RE::ExtraDataList* wornExtra=nullptr;
                if(found!=current.end() && found->second.second && found->second.second->extraLists)
                    for(auto* x:*found->second.second->extraLists)if(x&&x->HasType(left?RE::ExtraDataType::kWornLeft:RE::ExtraDataType::kWorn)){wornExtra=x;break;}
                (void)manager->UnequipObject(actor,object,wornExtra,amount,slot,true,false,false,false);
            }
        } else if(!repair && worn) {
            const bool left=extra && extra->HasType(RE::ExtraDataType::kWornLeft);
            const auto* slot=(object->As<RE::TESObjectWEAP>() || object->As<RE::TESObjectLIGH>())?HandSlot(left):nullptr;
            (void)manager->UnequipObject(actor,object,extra,amount,slot,true,false,false,false);
        } else if(!repair) manager->EquipObject(actor,object,extra,amount,nullptr,true,false,false,false);
        pendingItem_=id;pendingResolvedItem_=0;pendingWorn_=repair || !worn;pendingCount_=0;pendingModelRequired_=model.required;pendingModelRefreshed_=false;
        pendingStarted_=Clock::now();pendingVerifyAfter_=pendingStarted_+std::chrono::milliseconds(150);pendingDeadline_=pendingStarted_+std::chrono::seconds(5);nextInventory_={};
        Bump(repair?"UPDATING EQUIPMENT MODEL":worn?"UNEQUIP REQUESTED":"EQUIP REQUESTED");++revision_;
        spdlog::info("M1_EQUIPMENT action={} actor={:08X} item={:08X} slots=0x{:08X} native=1 force=0 queueEquip=1 modelRequired={} modelKnown={} modelPresent={}",
            repair?"REPAIR_MODEL":worn?"UNEQUIP":"EQUIP",actor_,id,Describe(object).slots,model.required,model.known,model.present);
    }
    void EquipmentRuntime::AddItem(std::uint32_t item,std::uint64_t identity) noexcept {
        if(!add_ || item!=selected_ || !RequestCurrent(identity,true))return;
        if(std::none_of(visible_.begin(),visible_.end(),[&](auto n){return catalog_[n].id==item;}))return;
        auto* object=RE::TESForm::LookupByID<RE::TESBoundObject>(item);if(!Carryable(object)){Bump("ITEM IS NOT CARRYABLE");return;}
        auto* actor=SyncActor();const auto inv=actor->GetInventoryCounts();const auto it=inv.find(object);
        const auto before=it==inv.end()?0:std::max(0,it->second);
        if(before>std::numeric_limits<std::int32_t>::max()-static_cast<std::int32_t>(quantity_)){Bump("ITEM COUNT LIMIT");return;}
        auto* changes=actor->GetInventoryChanges();if(!changes){Bump("INVENTORY NOT READY");return;}
        auto& lease=CaptureLease(actor);lease.touched=true;
        const auto uid=changes->GetNextUniqueID();
        // CommonLib 3.7.0 declares an ExtraDataList ctor with no definition.
        // SE's list is two null pointers and an unlocked zero-state lock; use
        // the game heap, then let native Add/SetCount initialize the owned list.
        static_assert(sizeof(RE::ExtraDataList)==0x18); // SE-only canonical ABI.
        auto* extra=RE::calloc<RE::ExtraDataList>(1);
        if(!extra){Bump("INVENTORY ALLOCATION FAILED");return;}
        extra->SetCount(static_cast<std::uint16_t>(quantity_));
        extra->Add(new RE::ExtraUniqueID(actor_,uid));
        lease.added.push_back({item,ItemKey(object),actor_,uid,static_cast<std::int32_t>(quantity_)});
        actor->AddObjectToContainer(object,extra,static_cast<std::int32_t>(quantity_),nullptr);
        pendingItem_=item;pendingCount_=before+static_cast<std::int32_t>(quantity_);pendingModelRequired_=pendingModelRefreshed_=false;
        pendingStarted_=Clock::now();pendingDeadline_=pendingStarted_+std::chrono::seconds(3);nextInventory_={};
        Bump("ADDING ITEM TO INVENTORY");++revision_;
        spdlog::info("M1_EQUIPMENT action=ADD actor={:08X} item={:08X} quantity={} countBefore={} equip=0",actor_,item,quantity_,before);
    }
    void EquipmentRuntime::Quantity(bool more) noexcept {if(!add_)return;quantity_=std::clamp(more?quantity_+1:quantity_>1?quantity_-1:1,1U,EquipmentPolicy::kMaxQuantity);++revision_;}
    void EquipmentRuntime::Refresh() noexcept {nextInventory_={};if(auto* a=SyncActor())ReadInventory(a);}
    void EquipmentRuntime::Release() noexcept {
        const auto ticket=++releaseTicket_;
        auto retired=std::move(leases_);leases_.clear();
        for(auto& lease:retired)RestoreLease(lease);
        if(std::any_of(retired.begin(),retired.end(),[](const ActorLease& lease){return lease.touched;})) {
            // Mod owners may finish their equip callbacks after terminal data
            // restoration. One fenced, bounded settle pass removes only owned
            // leftovers and commits the final native model; it never re-equips.
            std::thread([ticket,retired=std::move(retired)]() mutable {
                std::this_thread::sleep_for(std::chrono::milliseconds(650));
                if(auto* tasks=SKSE::GetTaskInterface())tasks->AddTask([ticket,retired=std::move(retired)]() mutable {
                    auto& self=GetSingleton();if(self.releaseTicket_.load()!=ticket)return;
                    for(auto& lease:retired)if(lease.touched) {
                        auto ref=lease.handle.get();auto* actor=ref.get();
                        if(!actor || actor->GetFormID()!=lease.actor || actor->IsDeleted() || Focus::FocusResolver::GetSingleton().IsSceneActor(actor))continue;
                        RemoveOwnedAdditions(actor,lease);RemoveNewHelpers(actor,lease);RefreshModel(actor,"SESSION_RESTORE_SETTLED");
                        auto inv=actor->GetInventory();unsigned missing=0,missingModel=0;
                        for(const auto& worn:lease.worn) {
                            auto* object=RE::TESForm::LookupByID<RE::TESBoundObject>(worn.item);
                            auto it=inv.find(object);
                            bool present=it!=inv.end() && (worn.hand ? actor->GetEquippedObject(worn.hand==2)==object : Worn(actor,object,it->second.second.get()));
                            if(!present && object)if(auto* other=Partner(object)) {auto alt=inv.find(other);present=alt!=inv.end() && Worn(actor,other,alt->second.second.get());}
                            if(!present)++missing;
                            if(present && object) {
                                auto model=ReadModel(actor,object);
                                if(!model.present)if(auto* other=Partner(object))model=ReadModel(actor,other);
                                if(!EquipmentPolicy::ModelReady(model.required,model.known,model.present))++missingModel;
                            }
                        }
                        const auto owned=std::count_if(lease.added.begin(),lease.added.end(),[](const AddedInstance& added){return added.count>0;});
                        spdlog::info("M1_EQUIPMENT cleanup=RESTORE_READBACK actor={:08X} missingWorn={} missingModel={} remainingAddedKinds={} terminalTicket={} enforcement=0",lease.actor,missing,missingModel,owned,ticket);
                    }
                });
            }).detach();
        }
        open_=add_=indexing_=complete_=limit_=session_=provider_=interactive_=false;actor_=pendingItem_=selected_=0;
        inventory_.clear();catalog_.clear();visible_.clear();sources_={"ALL PLUGINS"};scanType_=scanIndex_=offset_=source_=category_=0;scanned_=0;quantity_=1;query_.clear();selectedLabel_.clear();searchInbox_.Clear();InvalidateRows();
        // Per-actor snapshots survive editor close/actor switching until terminal.
    }
    EquipmentSnapshot EquipmentRuntime::Snapshot() const {
        EquipmentSnapshot s;s.editorOpen=open_;s.addOpen=add_;s.indexing=indexing_;s.pending=pendingItem_!=0;s.actor=actor_;s.generation=generation_;s.actorLabel=actorLabel_;
        s.rows=rows_;s.offset=static_cast<std::uint32_t>(offset_);s.total=static_cast<std::uint32_t>(add_?visible_.size():inventory_.size());
        s.scanned=scanned_;s.quantity=quantity_;s.selected=selected_;s.source=sources_[source_];s.category=kCategories[category_];s.query=query_;s.status=status_;s.revision=revision_;
        auto* a=Focus::FocusResolver::GetSingleton().ControlledActor();s.writable=interactive_&&!provider_&&a&&a->GetFormID()==actor_&&!a->IsDead()&&a->Is3DLoaded()&&!Focus::FocusResolver::GetSingleton().IsSceneActor(a);
        for(std::size_t n=offset_;n<s.total && s.count<rows_;++n) {
            const auto& i=add_?catalog_[visible_[n]]:inventory_[n];const auto row=s.count++;
            s.keys[row]=i.id;s.worn[row]=!add_&&i.worn;
            s.equipped[row]=s.worn[row]&&EquipmentPolicy::ModelReady(i.modelRequired,i.modelKnown,i.modelPresent)&&
                !((pendingItem_==i.id||pendingResolvedItem_==i.id)&&pendingCount_==0&&pendingWorn_);
            s.equippable[row]=i.equippable;
            const auto detail=i.slots?EquipmentPolicy::ArmorSlots(i.slots):kCategories[i.category];
            s.labels[row]=i.name+(add_?"":"  x"+std::to_string(i.count))+(s.equipped[row]?"  [EQUIPPED]":s.worn[row]?"  [MODEL NOT READY]":"")+"\n"+detail+(i.managed?" | MOD MANAGED":"");
        }
        s.selectedLabel=selectedLabel_;
        return s;
    }
}
