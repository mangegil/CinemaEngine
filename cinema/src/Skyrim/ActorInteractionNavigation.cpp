#include "Skyrim/ActorInteractionNavigation.h"
#include "Skyrim/ViewportPlacement.h"
#include "Control/ActorInteractionGeometry.h"
#include "Control/GeneralWorldEditorPolicy.h"
#include "RE/B/BSFurnitureMarkerNode.h"
#include <array>
#include <bit>
#include <cstring>
#include <limits>

namespace Cinema::Skyrim::ActorInteractionNavigation
{
    namespace G=Control::ActorInteractionGeometry;
    namespace W=Control::GeneralWorldEditorPolicy;
    namespace
    {
        struct PrivateMarker final {std::uintptr_t address{};std::uint32_t id{};};
        std::array<PrivateMarker,32> privateMarkers{};
        G::Point P(RE::NiPoint3 p) noexcept {return {p.x,p.y,p.z};}
        RE::NiPoint3 N(G::Point p) noexcept {return {p.x,p.y,p.z};}
        using AvailableMarker=std::int32_t(RE::TESObjectREFR*,RE::Actor*,bool);
        using ReadMarker=const RE::BSFurnitureMarker*(RE::NiAVObject*,std::uint32_t);
        using ReferenceTransform=void(RE::TESObjectREFR*,RE::NiTransform*);
        using EntryFlags=std::uint32_t(RE::TESFurniture*,const RE::BSFurnitureMarker*,std::uint32_t);
        struct FurnitureEntry final {std::uint32_t index{},entries{};RE::NiPoint3 point{};RE::NiTransform transform{};float heading{};};
        enum class FurnitureEntryFailure : std::uint8_t
        { None, InvalidActorOrGeometry, NativeProfileMismatch, NativeMarkerUnavailable,
          NativeMarkerInvalid, NativeEntryTransformInvalid };
        constexpr const char* EntryFailureName(FurnitureEntryFailure f) noexcept
        {
            switch(f){
            case FurnitureEntryFailure::InvalidActorOrGeometry:return "INVALID_ACTOR_OR_GEOMETRY";
            case FurnitureEntryFailure::NativeProfileMismatch:return "NATIVE_ENTRY_PROFILE_MISMATCH";
            case FurnitureEntryFailure::NativeMarkerUnavailable:return "NO_AVAILABLE_NATIVE_MARKER";
            case FurnitureEntryFailure::NativeMarkerInvalid:return "NATIVE_MARKER_INVALID";
            case FurnitureEntryFailure::NativeEntryTransformInvalid:return "NATIVE_ENTRY_TRANSFORM_INVALID";
            default:return "NONE";
            }
        }
        bool ReadFurnitureEntry(RE::Actor* actor,RE::TESObjectREFR* target,FurnitureEntry& entry,
            FurnitureEntryFailure* failure=nullptr) noexcept
        {
            if(failure)*failure=FurnitureEntryFailure::None;
            const auto fail=[&](FurnitureEntryFailure value) noexcept {
                if(failure)*failure=value;
                return false;
            };
            auto* root=target?target->Get3D():nullptr;auto* base=target?target->GetBaseObject():nullptr;
            if(!actor||!root||!base||base->GetFormType()!=RE::FormType::Furniture||!std::isfinite(root->world.scale)||
               std::abs(root->world.scale)<1.0e-6F||REL::Module::get().version()!=SKSE::RUNTIME_SSE_1_5_97)
                return fail(FurnitureEntryFailure::InvalidActorOrGeometry);
            static REL::Relocation<AvailableMarker> available{REL::ID(19767)};
            static REL::Relocation<ReadMarker> markerAt{REL::ID(17023)};
            static REL::Relocation<ReferenceTransform> transform{REL::ID(19326)};
            static REL::Relocation<EntryFlags> flags{REL::ID(17033)};
            static const bool ready=[] {
                constexpr std::array<std::uint8_t,8> a{0x40,0x55,0x56,0x57,0x41,0x54,0x41,0x55};
                constexpr std::array<std::uint8_t,8> m{0x40,0x53,0x48,0x83,0xEC,0x20,0x8B,0xDA};
                constexpr std::array<std::uint8_t,8> t{0x48,0x89,0x5C,0x24,0x08,0x57,0x48,0x83};
                constexpr std::array<std::uint8_t,8> f{0x48,0x89,0x74,0x24,0x20,0x57,0x33,0xFF};
                const bool valid=std::memcmp(reinterpret_cast<const void*>(available.address()),a.data(),a.size())==0&&
                    std::memcmp(reinterpret_cast<const void*>(markerAt.address()),m.data(),m.size())==0&&
                    std::memcmp(reinterpret_cast<const void*>(transform.address()),t.data(),t.size())==0&&
                    std::memcmp(reinterpret_cast<const void*>(flags.address()),f.data(),f.size())==0;
                spdlog::info("M1_ACTOR_INTERACTION furnitureEntryProfile={} select=19767 marker=17023 transform=19326 entries=17033 readOnly=1 runtime=1.5.97",valid);return valid;
            }();
            if(!ready)return fail(FurnitureEntryFailure::NativeProfileMismatch);
            const auto index=available(target,actor,false);
            if(index<0||index>=25)
                return fail(FurnitureEntryFailure::NativeMarkerUnavailable);
            const auto* marker=markerAt(root,static_cast<std::uint32_t>(index));
            if(!marker||!G::Finite(P(marker->offset))||!std::isfinite(marker->heading))
                return fail(FurnitureEntryFailure::NativeMarkerInvalid);
            entry.index=static_cast<std::uint32_t>(index);entry.heading=marker->heading;
            entry.entries=(flags(base->As<RE::TESFurniture>(),marker,entry.index)>>16U)&0x1FU;
            transform(target,&entry.transform);
            // Match the native standing alignment in Actor 0x5D5CA0:
            // reference rotation/position, unit scale and marker XY with Z=0.
            // NIF root transforms and the raw reference origin are not this point.
            entry.transform.scale=1.0F;
            entry.point=entry.transform*RE::NiPoint3{marker->offset.x,marker->offset.y,0};
            return G::Finite(P(entry.point))?
                true:fail(FurnitureEntryFailure::NativeEntryTransformInvalid);
        }
        float BodyHeight(RE::Actor* actor) noexcept
        {const float h=actor->GetHeight();return std::isfinite(h)&&h>=16&&h<=512?h:128.0F;}
        struct Surface final {RE::NiPoint3 point{};float distance{std::numeric_limits<float>::infinity()};unsigned triangles{};bool mesh{},bound{};};
        void Consider(Surface& result,RE::NiPoint3 eye,RE::NiPoint3 candidate,bool mesh) noexcept
        {
            const auto delta=P(candidate)-P(eye);const auto distance=G::Dot(delta,delta);
            if(G::Finite(P(candidate))&&distance<result.distance){result.point=candidate;result.distance=distance;result.mesh=mesh;}
        }
        bool BoundContact(RE::TESObjectREFR* target,RE::NiPoint3 eye,Surface& out) noexcept
        {
            auto* root=target?target->Get3D():nullptr;
            auto* bound=target&&target->GetBaseObject()?target->GetBaseObject()->As<RE::TESBoundObject>():nullptr;
            if(!root||!bound)return false;
            const auto& b=bound->boundData;
            const G::Point lo{static_cast<float>(b.boundMin.x),static_cast<float>(b.boundMin.y),static_cast<float>(b.boundMin.z)};
            const G::Point hi{static_cast<float>(b.boundMax.x),static_cast<float>(b.boundMax.y),static_cast<float>(b.boundMax.z)};
            if(!G::ValidBounds(lo,hi))return false;
            const auto local=root->world.Invert()*eye;
            const auto world=root->world*N(G::BoundSurface(P(local),lo,hi));
            if(!G::Finite(P(world)))return false;
            out={};Consider(out,eye,world,false);out.bound=true;return true;
        }
        void Gather(RE::NiAVObject* object,RE::NiPoint3 eye,Surface& out,unsigned depth=0,unsigned budget=200000) noexcept
        {
            if(!object||object->GetAppCulled()||depth>64||out.triangles>=budget)return;
            if(auto* geometry=object->AsGeometry()){
                if(netimmerse_cast<RE::NiParticleSystem*>(geometry)||geometry->GetType().any(RE::BSGeometry::Type::kParticles,RE::BSGeometry::Type::kStripParticles,RE::BSGeometry::Type::kParticleShaderDynamicTriShape))return;
                const auto& data=geometry->GetGeometryRuntimeData();auto* shape=geometry->AsTriShape();auto* buffer=data.rendererData;
                const auto stride=buffer?W::SSEVertexStride(std::bit_cast<std::uint64_t>(buffer->vertexDesc)):0U;
                bool mesh=false;
                if(shape&&buffer&&buffer->rawVertexData&&buffer->rawIndexData&&!data.skinInstance&&stride){
                    const auto& count=shape->GetTrishapeRuntimeData();
                    for(unsigned i=0;i<count.triangleCount&&out.triangles<budget;++i,++out.triangles){
                        RE::NiPoint3 a{},b{},c{};const auto* index=buffer->rawIndexData+static_cast<std::size_t>(i)*3;
                        if(!W::ReadFloatPosition(buffer->rawVertexData,count.vertexCount,stride,index[0],a)||!W::ReadFloatPosition(buffer->rawVertexData,count.vertexCount,stride,index[1],b)||!W::ReadFloatPosition(buffer->rawVertexData,count.vertexCount,stride,index[2],c))continue;
                        a=geometry->world*a;b=geometry->world*b;c=geometry->world*c;
                        if(!G::Finite(P(a))||!G::Finite(P(b))||!G::Finite(P(c)))continue;
                        Consider(out,eye,N(G::Triangle(P(eye),P(a),P(b),P(c))),true);mesh=true;
                    }
                }
                if(!mesh){
                    const auto& bound=geometry->GetModelData().modelBound;
                    const auto center=geometry->world*bound.center;const auto radius=std::abs(geometry->world.scale)*bound.radius;
                    const auto direction=P(eye)-P(center);const auto length=std::sqrt(G::Dot(direction,direction));
                    if(std::isfinite(radius)&&radius>0&&radius<4096&&length>0.001F)
                        Consider(out,eye,N(P(center)+direction*(radius/length)),false);
                }
                return;
            }
            if(auto* node=object->AsNode())for(auto& child:node->GetChildren())if(child)Gather(child.get(),eye,out,depth+1,budget);
        }
        bool Ray(RE::TESObjectCELL* cell,RE::NiPoint3 from,RE::NiPoint3 to,RE::TESObjectREFR* ignored,RE::NiPoint3* ground=nullptr) noexcept
        {
            auto* bhk=cell?cell->GetbhkWorld():nullptr;auto* world=bhk?bhk->GetWorld1():nullptr;if(!world)return false;
            constexpr float scale=0.0142875F;
            for(unsigned pass=0;pass<16;++pass){
                RE::hkpWorldRayCastInput input{};input.from=RE::hkVector4(from.x*scale,from.y*scale,from.z*scale,1);input.to=RE::hkVector4(to.x*scale,to.y*scale,to.z*scale,1);
                RE::hkpWorldRayCastOutput hit{};hit.Reset();world->CastRay(input,hit);
                if(!hit.HasHit())return ground==nullptr;
                if(!std::isfinite(hit.hitFraction)||hit.hitFraction<0||hit.hitFraction>1)return false;
                auto point=from+(to-from)*hit.hitFraction;
                auto* ref=hit.rootCollidable?RE::TESHavokUtilities::FindCollidableRef(*hit.rootCollidable):nullptr;
                if(ref&&(ref==ignored||ref->As<RE::Actor>())){
                    if(!ground&&ref==ignored)return true; // line reaches the intended object
                    const auto delta=to-from;const auto length=delta.Length();if(length<8)return false;
                    from=point+delta*(8.0F/length);if((to-from).Length()<8)return false;continue;
                }
                if(!ground)return hit.hitFraction>=0.99F;
                if(hit.normal.quad.m128_f32[2]<0.55F)return false;
                *ground=point+RE::NiPoint3{0,0,4};return G::Finite(P(*ground));
            }
            return false;
        }
    }
    bool IsPrivateMarker(const RE::TESObjectREFR* ref) noexcept
    {return ref&&std::any_of(privateMarkers.begin(),privateMarkers.end(),[&](const auto& p){return p.address==reinterpret_cast<std::uintptr_t>(ref)&&p.id==ref->GetFormID();});}
    void Release(Goal& goal) noexcept
    {
        if(auto held=goal.marker.get();held){auto* ref=held.get();auto* base=ref->GetBaseObject();
            if(reinterpret_cast<std::uintptr_t>(ref)==goal.markerAddress&&base&&G::GoalIdentity(goal.markerId,ref->GetFormID(),base->GetFormID(),(ref->GetFormID()>>24U)==0xFFU)&&IsPrivateMarker(ref)){
                ref->Disable();ref->SetDelete(true);
                spdlog::info("M1_ACTOR_INTERACTION navigation=GOAL_RETIRED ref={:08X} disabled={} deleted={}",goal.markerId,ref->IsDisabled(),ref->IsDeleted()||ref->IsMarkedForDeletion());
            }
        }
        for(auto& p:privateMarkers)if(p.address==goal.markerAddress&&p.id==goal.markerId)p={};
        goal={};
    }
    bool Live(RE::TESObjectREFR* target,const Goal& goal) noexcept
    {
        if(goal.furniture&&(!target||target->Get3D()!=goal.root.get()||
            target->GetPosition().GetDistance(goal.targetPosition)>1.0F||
            target->GetAngle().GetDistance(goal.targetAngles)>0.001F||
            std::abs(goal.root->world.scale-goal.targetWorldScale)>0.001F))return false;
        auto held=goal.marker.get();auto* ref=held.get();
        return target&&target->GetFormID()==goal.targetId&&reinterpret_cast<std::uintptr_t>(target)==goal.targetAddress&&target->Get3D()==goal.root.get()&&
            ref&&reinterpret_cast<std::uintptr_t>(ref)==goal.markerAddress&&ref->GetFormID()==goal.markerId&&!ref->IsDisabled()&&!ref->IsDeleted()&&!ref->IsMarkedForDeletion();
    }
    bool InReach(RE::Actor* actor,RE::TESObjectREFR* target,const Goal& goal) noexcept
    {
        if(!actor||!target||target->Get3D()!=goal.root.get()||target->GetFormID()!=goal.targetId||goal.elevatedStage)return false;
        if(goal.furniture){
            FurnitureEntry entry{};
            if(!ReadFurnitureEntry(actor,target,entry)||entry.index!=goal.furnitureMarker||entry.point.GetDistance(goal.furnitureEntry)>1.0F||
               !G::FurnitureInReach(P(actor->GetPosition()),P(entry.point),P(goal.ground)))return false;
            return Ray(actor->GetParentCell(),actor->GetPosition()+RE::NiPoint3{0,0,BodyHeight(actor)*0.65F},entry.point+RE::NiPoint3{0,0,32},target);
        }
        const auto surface=goal.root->world*goal.localSurface;const auto feet=actor->GetPosition();const auto h=BodyHeight(actor);
        if(G::InReach(P(feet),h,P(surface))&&
           Ray(actor->GetParentCell(),feet+RE::NiPoint3{0,0,h*0.65F},surface,target))return true;
        // The approach may turn around a large activator. Re-evaluate the
        // nearest OBND face from the live Player side; never use raw origin.
        if(std::hypot(feet.x-target->GetPositionX(),feet.y-target->GetPositionY())>256.0F)return false;
        Surface live{};
        if(!BoundContact(target,feet+RE::NiPoint3{0,0,h*0.65F},live)||!G::InReach(P(feet),h,P(live.point)))return false;
        return Ray(actor->GetParentCell(),feet+RE::NiPoint3{0,0,h*0.65F},live.point,target);
    }
    bool FurnitureActivationReady(RE::Actor* actor,RE::TESObjectREFR* target) noexcept
    {
        FurnitureEntry entry{};if(!ReadFurnitureEntry(actor,target,entry))return false;
        const auto feet=actor->GetPosition();
        if(!G::FurnitureInReach(P(feet),P(entry.point),P(feet)))return false;
        return Ray(actor->GetParentCell(),feet+RE::NiPoint3{0,0,BodyHeight(actor)*0.65F},entry.point+RE::NiPoint3{0,0,32},target);
    }
    bool PrepareFurniture(RE::Actor* actor,RE::TESObjectREFR* target,Goal& goal,const char*& reason) noexcept
    {
        Release(goal);reason="NO AVAILABLE FURNITURE ENTRY";
        FurnitureEntry entry{};FurnitureEntryFailure failure{};
        if(!ReadFurnitureEntry(actor,target,entry,&failure)){
            spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} navigation=FURNITURE_ENTRY_REJECT reason={} nativeEntryRequired=1 forcedActivate=0 actorTeleport=0",
                actor?actor->GetFormID():0U,target?target->GetFormID():0U,
                EntryFailureName(failure));
            return false;
        }
        const auto feet=actor->GetPosition();auto* root=target->Get3D();
        goal.root.reset(root);goal.targetId=target->GetFormID();goal.targetAddress=reinterpret_cast<std::uintptr_t>(target);
        goal.furniture=true;goal.furnitureMarker=entry.index;goal.furnitureEntry=entry.point;
        goal.targetPosition=target->GetPosition();goal.targetAngles=target->GetAngle();goal.targetWorldScale=root->world.scale;
        // Probe only the entry directions accepted by the furniture's native
        // marker/disabled-entry rules. The 24+64 approach budget fits inside 96.
        const float s=std::sin(entry.heading),c=std::cos(entry.heading);
        const std::array<RE::NiPoint3,5> directions{{{s,c,0},{-s,-c,0},{c,-s,0},{-c,s,0},{0,0,0}}};
        float best=std::numeric_limits<float>::infinity();RE::NiPoint3 ground{};
        unsigned probeCount{},floorHits{},entryHeightValid{},entryVisible{};
        float chosenOffset{};
        for(unsigned i=0;i<directions.size();++i){
            if(entry.entries?!(entry.entries&(1U<<i)):i!=4)continue;
            // Native flags choose *directions*; extended radii do not grant
            // access to a disabled entry or another furniture marker.
            for(const float radius:G::kFurnitureProbeOffsets){
                if(i==4&&radius!=G::kFurnitureProbeOffsets[0])break;
                if(!G::FurnitureProbeOffsetAllowed(radius))continue;
                const auto offset=entry.transform.rotate*directions[i]*radius;
                const auto candidate=entry.point+offset;
                for(float lift:{48.0F,128.0F}){
                    ++probeCount;
                    const auto from=candidate+RE::NiPoint3{0,0,lift};
                    RE::NiPoint3 point{};
                    if(!Ray(actor->GetParentCell(),from,
                            from-RE::NiPoint3{0,0,512},target,&point))continue;
                    ++floorHits;
                    if(!G::FurnitureInReach(P(point),P(entry.point),P(point)))continue;
                    ++entryHeightValid;
                    if(!Ray(actor->GetParentCell(),
                            point+RE::NiPoint3{0,0,BodyHeight(actor)*0.65F},
                            entry.point+RE::NiPoint3{0,0,32},target))continue;
                    ++entryVisible;
                    const auto score=feet.GetDistance(point)+
                        (radius-G::kFurnitureApproachOffset)*0.15F;
                    if(score<best){best=score;ground=point;chosenOffset=radius;}
                }
            }
        }
        reason="NO REACHABLE GROUND AT FURNITURE ENTRY";
        if(!std::isfinite(best)){
            spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} navigation=FURNITURE_GROUND_REJECT marker={} entries={:X} entry=({:.2f},{:.2f},{:.2f}) probes={} floorHits={} heightValid={} visibilityValid={} nativeEntryRequired=1 actorTeleport=0",
                actor->GetFormID(),target->GetFormID(),entry.index,entry.entries,
                entry.point.x,entry.point.y,entry.point.z,
                probeCount,floorHits,entryHeightValid,entryVisible);
            Release(goal);return false;
        }
        goal.ground=ground;
        if(InReach(actor,target,goal))return true;
        auto* cell=AttachedCellAt(ground);auto* base=RE::TESForm::LookupByID<RE::TESObjectSTAT>(0x3B);auto* data=RE::TESDataHandler::GetSingleton();
        auto slot=std::find_if(privateMarkers.begin(),privateMarkers.end(),[](const auto& p){return p.address==0;});
        reason="FURNITURE APPROACH GOAL UNAVAILABLE";
        if(!cell||!base||!data||slot==privateMarkers.end()){Release(goal);return false;}
        auto handle=data->CreateReferenceAtLocation(base,ground,RE::NiPoint3{},cell,cell->GetRuntimeData().worldSpace,nullptr,nullptr,RE::ObjectRefHandle{},false,true);
        auto held=handle.get();auto* marker=held.get();if(!marker){Release(goal);return false;}
        goal.marker=handle;goal.markerId=marker->GetFormID();goal.markerAddress=reinterpret_cast<std::uintptr_t>(marker);*slot={goal.markerAddress,goal.markerId};
        if(marker->IsDisabled())marker->Enable(false);
        if(!Live(target,goal)||!G::GoalIdentity(goal.markerId,marker->GetFormID(),base->GetFormID(),(goal.markerId>>24U)==0xFFU)){Release(goal);return false;}
        spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} navigation=FURNITURE_ENTRY_GOAL proxy={:08X} marker={} entry=({:.2f},{:.2f},{:.2f}) ground=({:.2f},{:.2f},{:.2f}) entries={:X} startDistance={:.2f} selectedOffset={:.2f} probes={} floorHits={} heightValid={} visibilityValid={} actorPositionWrite=0",actor->GetFormID(),goal.targetId,goal.markerId,entry.index,entry.point.x,entry.point.y,entry.point.z,ground.x,ground.y,ground.z,entry.entries,feet.GetDistance(entry.point),chosenOffset,probeCount,floorHits,entryHeightValid,entryVisible);
        return true;
    }
    bool PrepareElevatedStage(RE::Actor* actor,RE::TESObjectREFR* target,Goal& goal,const char*& reason) noexcept
    {
        Release(goal);reason="TARGET ELEVATION REQUIRES NAVMESH ROUTE";
        if(!actor||!actor->IsPlayerRef()||!target||!target->Get3D()||
            !G::ElevatedStageEligible(actor->GetPositionZ(),target->GetPositionZ()))return false;
        auto* root=target->Get3D();
        goal.root.reset(root);goal.targetId=target->GetFormID();
        goal.targetAddress=reinterpret_cast<std::uintptr_t>(target);
        goal.targetPosition=target->GetPosition();goal.targetAngles=target->GetAngle();
        goal.elevatedStage=true;
        spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} navigation=ELEVATED_STAGE sourceZ={:.2f} targetZ={:.2f} verticalGap={:.2f} destination=ORIGINAL_REFERENCE activateAllowed=0 teleport=0",
            actor->GetFormID(),goal.targetId,actor->GetPositionZ(),target->GetPositionZ(),
            std::abs(actor->GetPositionZ()-target->GetPositionZ()));
        return true;
    }
    bool Prepare(RE::Actor* actor,RE::TESObjectREFR* target,Goal& goal,const char*& reason,
        const RE::NiPoint3* excludedGround) noexcept
    {
        Release(goal);reason="NO SOLID OBJECT GEOMETRY";
        auto* root=target?target->Get3D():nullptr;
        if(!actor||!root||!std::isfinite(root->world.scale)||std::abs(root->world.scale)<1.0e-6F)return false;
        const auto feet=actor->GetPosition();const float height=BodyHeight(actor);
        std::array<Surface,3> contacts{};
        constexpr std::array<float,3> samples{0.65F,0.15F,1.0F};
        unsigned triangles=0;
        for(std::size_t sample=0;sample<contacts.size();++sample){
            const auto eye=feet+RE::NiPoint3{0,0,height*samples[sample]};
            Gather(root,eye,contacts[sample],0,200000U/3U);triangles+=contacts[sample].triangles;
            if(!contacts[sample].mesh){
                Surface bound{};
                if(BoundContact(target,eye,bound))contacts[sample]=bound;
            }
            if(!std::isfinite(contacts[sample].distance)&&G::Finite(P(target->GetPosition())))
                Consider(contacts[sample],eye,target->GetPosition(),false);
        }
        goal.root.reset(root);goal.targetId=target->GetFormID();goal.targetAddress=reinterpret_cast<std::uintptr_t>(target);
        for(const auto& contact:contacts){
            if(!std::isfinite(contact.distance))continue;
            goal.localSurface=root->world.Invert()*contact.point;goal.meshSurface=contact.mesh;goal.boundSurface=contact.bound;
            if(!excludedGround&&InReach(actor,target,goal))return true;
        }
        reason="NO REACHABLE GROUND BESIDE OBJECT";
        float best=std::numeric_limits<float>::infinity();RE::NiPoint3 bestGround{};Surface surface{};
        unsigned groundMiss=0,reachMiss=0,sightMiss=0,probes=0,excluded=0,directCandidates=0;
        for(const auto& contact:contacts){
            if(!std::isfinite(contact.distance))continue;
            const auto delta=feet-contact.point;const float direction=std::atan2(delta.y,delta.x);
            for(float probeZ:G::GroundProbeHeights(feet.z,height,contact.point.z))for(unsigned i=0;i<8;++i){
                ++probes;const float angle=direction+static_cast<float>(i)*0.785398163F;
                const RE::NiPoint3 from{contact.point.x+std::cos(angle)*G::kApproachOffset,contact.point.y+std::sin(angle)*G::kApproachOffset,probeZ};
                RE::NiPoint3 ground{};
                if(!Ray(actor->GetParentCell(),from,from-RE::NiPoint3{0,0,4096},target,&ground)){++groundMiss;continue;}
                if(!G::InReach(P(ground),height,P(contact.point))){++reachMiss;continue;}
                if(!Ray(actor->GetParentCell(),ground+RE::NiPoint3{0,0,height*0.65F},contact.point,target)){++sightMiss;continue;}
                if(excludedGround&&!G::AlternativeGround(P(*excludedGround),P(ground))){++excluded;continue;}
                const bool direct=Ray(actor->GetParentCell(),feet+RE::NiPoint3{0,0,height*0.65F},
                    ground+RE::NiPoint3{0,0,height*0.65F},nullptr);
                if(direct)++directCandidates;
                const float cost=G::ApproachCost(P(feet),P(ground),direct);
                if(cost<best){best=cost;bestGround=ground;surface=contact;}
            }
        }
        auto* cell=std::isfinite(best)?AttachedCellAt(bestGround):nullptr;
        if(!cell){
            spdlog::warn("M1_ACTOR_INTERACTION actor={:08X} target={:08X} navigation=NO_GROUND probes={} groundMiss={} reachMiss={} sightMiss={} excluded={} triangles={} origin=({:.2f},{:.2f},{:.2f})",actor->GetFormID(),target->GetFormID(),probes,groundMiss,reachMiss,sightMiss,excluded,triangles,target->GetPositionX(),target->GetPositionY(),target->GetPositionZ());return false;
        }
        goal.localSurface=root->world.Invert()*surface.point;goal.meshSurface=surface.mesh;goal.boundSurface=surface.bound;
        auto* base=RE::TESForm::LookupByID<RE::TESObjectSTAT>(0x3B);auto* data=RE::TESDataHandler::GetSingleton();
        auto slot=std::find_if(privateMarkers.begin(),privateMarkers.end(),[](const auto& p){return p.address==0;});reason="INTERACTION NAVIGATION GOAL UNAVAILABLE";
        if(!base||!data||slot==privateMarkers.end())return false;
        auto handle=data->CreateReferenceAtLocation(base,bestGround,RE::NiPoint3{},cell,cell->GetRuntimeData().worldSpace,nullptr,nullptr,RE::ObjectRefHandle{},false,true);
        auto held=handle.get();auto* marker=held.get();if(!marker)return false;
        goal.marker=handle;goal.markerId=marker->GetFormID();goal.markerAddress=reinterpret_cast<std::uintptr_t>(marker);goal.ground=bestGround;*slot={goal.markerAddress,goal.markerId};
        if(marker->IsDisabled())marker->Enable(false);
        if(!Live(target,goal)||!G::GoalIdentity(goal.markerId,marker->GetFormID(),base->GetFormID(),(goal.markerId>>24U)==0xFFU)){Release(goal);return false;}
        reason="VISUAL SURFACE / GROUND GOAL";
        spdlog::info("M1_ACTOR_INTERACTION actor={:08X} target={:08X} navigation=GROUND_GOAL proxy={:08X} surface=({:.2f},{:.2f},{:.2f}) origin=({:.2f},{:.2f},{:.2f}) ground=({:.2f},{:.2f},{:.2f}) mesh={} bound={} triangles={} floorDelta={:.2f} directCandidates={} excluded={} selectionCost={:.2f} actorPositionWrite=0",actor->GetFormID(),goal.targetId,goal.markerId,surface.point.x,surface.point.y,surface.point.z,target->GetPositionX(),target->GetPositionY(),target->GetPositionZ(),bestGround.x,bestGround.y,bestGround.z,surface.mesh,surface.bound,surface.triangles,bestGround.z-feet.z,directCandidates,excluded,best);
        return true;
    }
}
