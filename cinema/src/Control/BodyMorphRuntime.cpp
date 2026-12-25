#include "Control/BodyMorphRuntime.h"
#include "Control/BodyTriCatalog.h"
#include "Focus/FocusResolver.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <set>
#include <unordered_set>

static_assert(CINEMA_BODY_MORPH_REV==0x0001);
namespace Cinema::Control
{
    namespace
    {
        std::string Lower(std::string value)
        {for(auto& c:value)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));return value;}
        std::string Path(std::string value)
        {
            std::replace(value.begin(),value.end(),'/','\\');
            while(!value.empty() && value.front()=='\\')value.erase(value.begin());
            value=Lower(value);if(value.starts_with("meshes\\"))value.erase(0,7);
            if(value.empty() || value.size()>512 || value.find("..")!=std::string::npos || value.find(':')!=std::string::npos || !value.ends_with(".tri"))return {};
            return "meshes\\"+value;
        }
        struct ResourceReader final
        {
            RE::BSResourceNiBinaryStream file;std::uint64_t consumed{};
            explicit ResourceReader(const std::string& path):file(path){}
            bool Read(void* destination,std::size_t count)
            {
                if(count>64U*1024U*1024U-consumed || !file.good())return false;
                if(!file.read(static_cast<char*>(destination),static_cast<std::uint32_t>(count)))return false;
                consumed+=count;return true;
            }
            bool Skip(std::uint32_t count)
            {
                if(!count)return true;
                if(count>64U*1024U*1024U-consumed || !file.good())return false;
                file.seek(static_cast<std::int32_t>(count-1));char end{};
                if(!file.read(&end,1))return false;consumed+=count;return true;
            }
        };
        struct Foreign final : External::SKEE::IBodyMorphInterface::MorphKeyVisitor
        {
            float sum{};std::uint32_t count{};
            void Visit(const char* key,float value) override
            {if(key && key!=BodyMorphPolicy::kPreviewKey && std::isfinite(value)){sum+=value;++count;}}
        };
        std::string Label(std::string name)
        {
            if(name.starts_with("SOMBODY_") || name.starts_with("SOMBody_"))name.erase(0,8);
            std::replace(name.begin(),name.end(),'_',' ');return name;
        }
        std::string Category(const std::string& name)
        {
            if(name.starts_with("SOMBODY_") || name.starts_with("SOMBody_")) {
                auto end=name.find('_',8);if(end!=std::string::npos)return name.substr(8,end-8);
            }
            return "BODY";
        }
    }
    BodyMorphRuntime& BodyMorphRuntime::GetSingleton() noexcept {static BodyMorphRuntime runtime;return runtime;}
    void BodyMorphRuntime::Bump(std::string status) {if(status_!=status){status_=std::move(status);++revision_;}}
    void BodyMorphRuntime::Invalidate() noexcept {if(++generation_==0)++generation_;++revision_;}
    bool BodyMorphRuntime::Writable(RE::Actor* actor) const noexcept
    {
        return active_ && !provider_ && backend_.Ready() && actor && !actor->IsDead() &&
            !actor->IsDeleted() && actor->Is3DLoaded() && actor->Get3D(false) &&
            !Focus::FocusResolver::GetSingleton().IsSceneActor(actor);
    }
    BodyMorphRuntime::Lease& BodyMorphRuntime::Capture(RE::Actor* actor)
    {
        auto it=std::find_if(leases_.begin(),leases_.end(),[&](const Lease& value){return value.actor==actor->GetFormID();});
        if(it==leases_.end()) {
            Lease lease;lease.actor=actor->GetFormID();lease.handle=actor->GetHandle();leases_.push_back(std::move(lease));it=std::prev(leases_.end());
            spdlog::info("M1_BODY_MORPH lease=CAPTURE actor={:08X} lifetime=SESSION",it->actor);
        }
        for(const auto& entry:catalog_)if(!it->values.contains(entry.name)) {
            Baseline baseline;baseline.had=backend_.morph->HasBodyMorph(actor,entry.name.c_str(),BodyMorphPolicy::kPreviewKey.data());
            baseline.key=backend_.morph->GetMorph(actor,entry.name.c_str(),BodyMorphPolicy::kPreviewKey.data());
            baseline.effective=backend_.morph->GetBodyMorphs(actor,entry.name.c_str());it->values.emplace(entry.name,baseline);
        }
        return *it;
    }
    void BodyMorphRuntime::BuildCatalog(RE::Actor* actor)
    {
        catalog_.clear();categories_={"ALL MORPHS"};category_=0;offset_=0;
        auto* root=actor?actor->Get3D(false):nullptr;if(!root || !backend_.morph)return;
        std::vector<RE::NiAVObject*> nodes{root};std::set<std::string> paths,names;
        std::unordered_set<RE::NiAVObject*> visited;
        for(std::size_t i=0;i<nodes.size() && i<16384;++i) {
            auto* object=nodes[i];if(!object || !visited.insert(object).second)continue;
            if(object->name.c_str() && *object->name.c_str())names.insert(object->name.c_str());
            if(auto* text=netimmerse_cast<RE::NiStringExtraData*>(object->GetExtraData(RE::BSFixedString("BODYTRI")))) {
                if(text->value){auto path=Path(text->value);if(!path.empty() && paths.size()<32)paths.insert(std::move(path));}
            }
            if(auto* node=object->AsNode())for(auto& child:node->children)if(child && nodes.size()<16384)nodes.push_back(child.get());
        }
        std::map<std::uint32_t,std::string> ids;unsigned failed=0;
        for(const auto& path:paths) {
            ResourceReader reader(path);std::vector<BodyTriCatalog::Morph> morphs;
            if(!BodyTriCatalog::Read(reader,morphs)){++failed;continue;}
            for(const auto& morph:morphs) {
                // Catalog only authored position deltas on a shape currently in this actor.
                if(!names.contains(morph.shape) || morph.name=="SkinnyMorph" || morph.name.size()>255)continue;
                const auto id=BodyMorphPolicy::NameID(morph.name);
                auto found=ids.find(id);if(found!=ids.end()){if(found->second!=morph.name)spdlog::warn("M1_BODY_MORPH catalog=ID_COLLISION actor={:08X}",actor->GetFormID());continue;}
                if(catalog_.size()>=4096)break;
                ids[id]=morph.name;auto category=Category(morph.name);
                catalog_.push_back({id,morph.name,Label(morph.name),category});
                if(std::find(categories_.begin(),categories_.end(),category)==categories_.end())categories_.push_back(category);
            }
        }
        std::sort(catalog_.begin(),catalog_.end(),[](const Entry& a,const Entry& b){return a.label<b.label;});
        std::sort(categories_.begin()+1,categories_.end());
        if(!Find(selected_))selected_=0;
        Capture(actor);Filter();Invalidate();
        Bump(catalog_.empty()?"NO BODY MORPHS ON THIS ACTOR":"SELECT A MORPH");
        spdlog::info("M1_BODY_MORPH catalog=READY actor={:08X} entries={} bodyTriFiles={} failed={} shapes={} source=LIVE_BODYTRI canonicalWeightExcluded=1",actor->GetFormID(),catalog_.size(),paths.size(),failed,names.size());
    }
    RE::Actor* BodyMorphRuntime::SyncActor() noexcept
    {
        auto* actor=active_?Focus::FocusResolver::GetSingleton().ControlledActor():nullptr;
        const auto id=actor?actor->GetFormID():0;const auto root=actor?reinterpret_cast<std::uintptr_t>(actor->Get3D(false)):0;
        if(id!=actor_) {
            for(auto& lease:leases_)if(lease.actor==actor_)Commit(lease,true);
            actor_=id;root_=root;selected_=offset_=0;catalog_.clear();visible_.clear();categories_={"ALL MORPHS"};category_=0;search_.Clear();Invalidate();
            actorLabel_=actor && actor->GetDisplayFullName()?actor->GetDisplayFullName():"SELECT AN ACTOR";
            if(actor && backend_.morph)BuildCatalog(actor);
            spdlog::info("M1_BODY_MORPH actor=BOUND form={:08X} generation={}",actor_,generation_);
        } else if(root!=root_) {root_=root;if(actor && backend_.morph)BuildCatalog(actor);}
        writable_=Writable(actor);
        if(!actor)Bump("SELECT A SINGLE ACTOR");
        else if(!backend_.Ready())Bump(backend_.status);
        else if(!actor->Is3DLoaded())Bump("ACTOR MODEL UNAVAILABLE");
        else if(!writable_)Bump("ACTOR IS READ ONLY");
        return actor;
    }
    BodyMorphRuntime::Entry* BodyMorphRuntime::Find(std::uint32_t id) noexcept
    {auto it=std::find_if(catalog_.begin(),catalog_.end(),[&](const Entry& value){return value.id==id;});return it==catalog_.end()?nullptr:&*it;}
    void BodyMorphRuntime::Filter()
    {
        visible_.clear();const auto query=Lower(query_);
        for(std::size_t i=0;i<catalog_.size();++i) {
            const auto& entry=catalog_[i];
            if(category_ && entry.category!=categories_[category_])continue;
            if(!query.empty() && Lower(entry.name+" "+entry.label).find(query)==std::string::npos)continue;
            visible_.push_back(i);
        }
        offset_=std::min(offset_,static_cast<std::uint32_t>(visible_.size()>rows_?visible_.size()-rows_:0));Invalidate();
    }
    void BodyMorphRuntime::Commit(Lease& lease,bool finished)
    {
        if(!lease.dirty && !finished)return;
        auto handle=lease.handle.get();auto* actor=handle.get();
        if(!actor || actor->GetFormID()!=lease.actor || !Writable(actor))return;
        if(!lease.dirty && finished){if(lease.everTouched)backend_.Commit(actor,3);return;}
        const bool final=finished || lease.finish;
        if(backend_.Commit(actor,final?1U:0U)) {
            spdlog::info("M1_BODY_MORPH model=APPLY_REQUESTED actor={:08X} owner={} settled={} nativeSkeletonReset=0",lease.actor,backend_.som?"SOMBodyAnatomyMorphOwner":"RaceMenu",final);
            lease.dirty=false;lease.finish=false;lease.retries=0;lease.next=Clock::now()+std::chrono::milliseconds(BodyMorphPolicy::kCommitIntervalMs);++revision_;
        } else {
            lease.next=Clock::now()+std::chrono::milliseconds(BodyMorphPolicy::kCommitIntervalMs);
            if(++lease.retries>=3){lease.dirty=false;lease.finish=false;Bump("MORPH REFRESH FAILED");spdlog::warn("M1_BODY_MORPH model=NOT_APPLIED actor={:08X} retries=3",lease.actor);}
        }
    }
    void BodyMorphRuntime::Change(RE::Actor* actor,Entry& entry,float value,bool finished)
    {
        if(!Writable(actor) || !interactive_ || !std::isfinite(value))return;
        auto& lease=Capture(actor);
        value=std::clamp(value,BodyMorphPolicy::kMinimum,BodyMorphPolicy::kMaximum);
        if(BodyMorphPolicy::Near(backend_.morph->GetBodyMorphs(actor,entry.name.c_str()),value)) {
            if(finished)Commit(lease,true);return;
        }
        Foreign foreign;backend_.morph->VisitKeys(actor,entry.name.c_str(),foreign);
        const auto contribution=BodyMorphPolicy::Contribution(value,foreign.sum,foreign.count,backend_.mode);
        if(!std::isfinite(contribution) || std::fabs(contribution)>64.0F){Bump("MORPH VALUE REJECTED");return;}
        if(!lease.dirty && !backend_.Prepare(actor)){Bump("MORPH OWNER BUSY");return;}
        if(!backend_.Set(actor,entry.name.c_str(),contribution)){backend_.Commit(actor,3);Bump("MORPH VALUE REJECTED");return;}
        auto& baseline=lease.values[entry.name];baseline.touched=true;lease.everTouched=true;lease.dirty=true;lease.finish=finished;
        const auto actual=backend_.morph->GetBodyMorphs(actor,entry.name.c_str());
        const bool accepted=BodyMorphPolicy::Near(actual,value);
        Bump(accepted?fmt::format("PREVIEW {:.1f}%",actual*100.0F):"MORPH VALUE NOT ACCEPTED");++revision_;
        spdlog::debug("M1_BODY_MORPH action=VALUE actor={:08X} morph='{}' target={} effective={} accepted={} key=Cinema.SessionBodyMorph foreignKeys={}",actor_,entry.name,value,actual,accepted,foreign.count);
        if(finished || Clock::now()>=lease.next)Commit(lease,finished);
    }
    bool BodyMorphRuntime::Restore(RE::Actor* actor,const std::string& name,const Baseline& value)
    {
        const bool written=value.had?backend_.Set(actor,name.c_str(),value.key):backend_.Clear(actor,name.c_str());
        if(!written)return false;
        return value.had ? BodyMorphPolicy::Near(backend_.morph->GetMorph(actor,name.c_str(),BodyMorphPolicy::kPreviewKey.data()),value.key) :
            !backend_.morph->HasBodyMorph(actor,name.c_str(),BodyMorphPolicy::kPreviewKey.data());
    }
    void BodyMorphRuntime::Tick(bool active,bool provider,bool interactive) noexcept
    {
        if(active_ && !active)Release();
        active_=active;provider_=provider;interactive_=interactive && active && !provider;
        if(!active)return;
        const auto now=Clock::now();
        if(open_ && now>=nextBind_) {
            backend_.Acquire();SyncActor();nextBind_=now+std::chrono::milliseconds(200);
        }
        for(auto& lease:leases_)if(lease.dirty && now>=lease.next)Commit(lease,false);
    }
    void BodyMorphRuntime::SetEditorOpen(bool open) noexcept
    {
        open_=open && active_ && !provider_;nextBind_={};
        if(open_){backend_.Acquire();SyncActor();}else for(auto& lease:leases_)Commit(lease,true);
        ++revision_;spdlog::info("M1_BODY_MORPH editor={} actor={:08X}",open_?"OPEN":"CLOSED",actor_);
    }
    void BodyMorphRuntime::Scroll(bool next,std::uint32_t amount) noexcept
    {
        if(!open_ || !interactive_)return;
        if(next)offset_=std::min(offset_+std::min(amount,16U),static_cast<std::uint32_t>(visible_.size()>rows_?visible_.size()-rows_:0));
        else offset_=offset_>amount?offset_-amount:0;Filter();
    }
    void BodyMorphRuntime::SetRows(std::uint32_t rows,std::uint64_t identity) noexcept
    {if(BodyMorphPolicy::Current(identity,actor_,generation_)){rows=std::min(rows,static_cast<std::uint32_t>(BodyMorphSnapshot::kRows));if(rows!=rows_){rows_=rows;Filter();}}}
    void BodyMorphRuntime::CycleCategory() noexcept
    {if(open_ && interactive_){category_=static_cast<std::uint32_t>((category_+1)%categories_.size());offset_=0;Filter();}}
    void BodyMorphRuntime::Search(std::uint64_t token,std::uint64_t identity) noexcept
    {
        auto text=search_.Take(token,identity);
        if(!text || !open_ || !interactive_ || !BodyMorphPolicy::Current(identity,actor_,generation_))return;
        query_=std::move(*text);offset_=0;Filter();
    }
    void BodyMorphRuntime::Select(std::uint32_t id,std::uint64_t identity) noexcept
    {
        auto* actor=SyncActor();
        if(!open_ || !interactive_ || !BodyMorphPolicy::Current(identity,actor_,generation_) || !Find(id))return;
        for(auto& lease:leases_)if(lease.actor==actor_)Commit(lease,true);
        selected_=id;++revision_;Bump(Writable(actor)?"DRAG SLIDER TO PREVIEW":"ACTOR IS READ ONLY");
    }
    void BodyMorphRuntime::Slider(std::uint64_t packed,std::uint64_t identity,bool finished) noexcept
    {
        auto* actor=SyncActor();const auto id=static_cast<std::uint32_t>(packed>>32U);
        if(!open_ || !BodyMorphPolicy::Current(identity,actor_,generation_) || id!=selected_)return;
        if(auto* entry=Find(id))Change(actor,*entry,BodyMorphPolicy::FromSlider(static_cast<std::uint32_t>(packed)),finished);
    }
    void BodyMorphRuntime::Step(bool more,std::uint32_t id,std::uint64_t identity) noexcept
    {
        auto* actor=SyncActor();if(!open_ || !BodyMorphPolicy::Current(identity,actor_,generation_) || id!=selected_ || !backend_.morph)return;
        if(auto* entry=Find(id))Change(actor,*entry,backend_.morph->GetBodyMorphs(actor,entry->name.c_str())+(more?0.01F:-0.01F),true);
    }
    void BodyMorphRuntime::Reset(bool all,std::uint32_t id,std::uint64_t identity) noexcept
    {
        auto* actor=SyncActor();if(!open_ || !interactive_ || !Writable(actor) || !BodyMorphPolicy::Current(identity,actor_,generation_) || (!all && id!=selected_))return;
        auto& lease=Capture(actor);
        if(!std::any_of(lease.values.begin(),lease.values.end(),[&](const auto& item){return item.second.touched && (all || BodyMorphPolicy::NameID(item.first)==id);})){Bump("INITIAL MORPHS RESTORED");return;}
        if(!backend_.Prepare(actor)){Bump("MORPH OWNER BUSY");return;}
        unsigned restored=0,failed=0;
        for(auto& [name,value]:lease.values)if(value.touched && (all || BodyMorphPolicy::NameID(name)==id)) {
            if(Restore(actor,name,value)){value.touched=false;++restored;}else ++failed;
        }
        lease.dirty=restored!=0;Commit(lease,true);Bump(failed?"MORPH RESET INCOMPLETE":"INITIAL MORPHS RESTORED");++revision_;
    }
    void BodyMorphRuntime::Refresh() noexcept
    {if(open_){backend_.Acquire();if(auto* actor=SyncActor())BuildCatalog(actor);}}
    void BodyMorphRuntime::Release() noexcept
    {
        for(auto& lease:leases_) {
            if(!lease.everTouched)continue;
            auto handle=lease.handle.get();auto* actor=handle.get();
            if(!actor || actor->GetFormID()!=lease.actor || actor->IsDeleted()){
                if(backend_.som)backend_.som->commit(lease.actor,4);
                spdlog::warn("M1_BODY_MORPH cleanup=UNAVAILABLE actor={:08X}",lease.actor);continue;
            }
            const bool live=actor->Is3DLoaded() && !Focus::FocusResolver::GetSingleton().IsSceneActor(actor);
            const bool prepared=!live || backend_.Prepare(actor);unsigned restored=0,failed=0;
            for(const auto& [name,value]:lease.values)if(value.touched){if(Restore(actor,name,value))++restored;else ++failed;}
            const bool model=live && prepared && backend_.Commit(actor,2);
            if(!model && backend_.som)backend_.som->commit(lease.actor,4);
            spdlog::info("M1_BODY_MORPH cleanup=RESTORE_READBACK actor={:08X} restored={} remainingOwned={} modelRequested={} foreignKeysUntouched=1",lease.actor,restored,failed,model);
        }
        leases_.clear();catalog_.clear();visible_.clear();categories_={"ALL MORPHS"};search_.Clear();
        active_=open_=provider_=interactive_=writable_=false;actor_=selected_=offset_=category_=0;root_=0;query_.clear();Invalidate();
    }
    BodyMorphSnapshot BodyMorphRuntime::Snapshot() const
    {
        BodyMorphSnapshot out;out.editorOpen=open_;out.ready=backend_.Ready();out.writable=writable_;out.actor=actor_;out.generation=generation_;
        out.rows=rows_;out.offset=offset_;out.total=static_cast<std::uint32_t>(visible_.size());out.actorLabel=actorLabel_;out.query=query_;out.category=categories_[category_];out.status=status_;out.revision=revision_;
        auto* actor=RE::TESForm::LookupByID<RE::Actor>(actor_);const Lease* lease=nullptr;
        for(const auto& value:leases_)if(value.actor==actor_){lease=&value;out.pending=value.dirty;break;}
        for(std::size_t row=0;row<rows_ && row<BodyMorphSnapshot::kRows && offset_+row<visible_.size();++row) {
            const auto& entry=catalog_[visible_[offset_+row]];out.ids[row]=entry.id;out.selectedRows[row]=entry.id==selected_;
            const auto current=actor && backend_.morph?backend_.morph->GetBodyMorphs(actor,entry.name.c_str()):0.0F;
            out.labels[row]=fmt::format("{}  {:.1f}%",entry.label,current*100.0F);
            if(lease){auto found=lease->values.find(entry.name);out.changed[row]=found!=lease->values.end() && found->second.touched;}
            ++out.count;
        }
        auto found=std::find_if(catalog_.begin(),catalog_.end(),[&](const Entry& value){return value.id==selected_;});
        if(found!=catalog_.end()) {
            out.selected=true;out.selectedID=selected_;out.selectedLabel=found->label;
            out.value=actor && backend_.morph?backend_.morph->GetBodyMorphs(actor,found->name.c_str()):0.0F;out.slider=BodyMorphPolicy::ToSlider(out.value);
            if(lease){auto base=lease->values.find(found->name);if(base!=lease->values.end())out.initial=base->second.effective;}
        }
        return out;
    }
}
