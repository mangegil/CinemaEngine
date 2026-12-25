#include "GroupLoadInputGate.h"
#include <cstring>
#include <RE/B/bhkRigidBody.h>
#include <RE/H/hkpRigidBody.h>
#include <RE/H/hkpWorld.h>
#include <RE/B/bhkWorld.h>
#include <RE/B/BSAtomic.h>
#include "OStimRoleRoutes.h"
#include "RegisteredClipIdentity.h"
#include "BehaviorPatch.h"
#include "PreviewClockGate.h"
#include "GroupIdentityDiagnostic.h"
#include "PairPathQualification.h"
#include "Control/CompatibilityAdvisory.h"
#include "Control/GroupNativeLeasePolicy.h"
#include "PauseNativeClock.h"
#include "Control/NativePinBakeClock.h"
#include "Control/GroupOriginPolicy.h"
#include <RE/B/bhkCharacterController.h>
#include <RE/B/bhkCharProxyController.h>
#include <RE/B/bhkCollisionFilter.h>
#include <RE/H/hkpCharacterProxy.h>
#include <RE/H/hkpShapePhantom.h>
#include "Control/ActorPlacementPolicy.h"
#include "Control/NativePoseInjectorRoute.h"
// Recompiled against isolated multi-family paired-bake validation.
#include "Control/SpecialistExport.h"
#include "AdmissionEvidence.h"
#include "Control/AnimationPlayerRuntime.h"
#include "Control/ActorControlRuntime.h"
#include "Control/ActorPoseRuntime.h"
#include "Control/MotionReplayPolicy.h"
#include "Control/GameplayAnimationCatalog.h"

#include "Focus/FocusResolver.h"

#include <Windows.h>
#include <SKSE/SKSE.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Cinema::Control
{
    std::string PreviewClockNativeSource(RE::hkbClipGenerator*);
    // Provider (OStim) editor clock: freezes/drives ONE clip generator of the edited actor
    // while the Pose editor is open. No graph event, no reset; disarm resyncs to wall clock.
    void ProviderClockArm(const RE::hkbClipGenerator* generator,const RE::hkbCharacter* character,float time) noexcept;
    void ProviderClockSet(float time) noexcept;
    void ProviderClockSetPartners(const RE::hkbCharacter* a,const RE::hkbCharacter* b,const RE::hkbCharacter* c) noexcept;
    void ProviderClockDisarm(const char* reason) noexcept;
    bool ProviderClockActive() noexcept;
    namespace
    {
        struct ProviderClockState{
            std::atomic<const RE::hkbClipGenerator*> generator{};
            std::atomic<const RE::hkbCharacter*> character{};
            std::atomic<float> time{0.0F};
            std::atomic<float> armedLocalTime{0.0F};
            std::atomic<long long> armedMs{0};
            std::atomic<long long> setMs{0};
            std::atomic<long long> lastAppliedMs{0};
            std::atomic<bool> armed{false};
            std::atomic<bool> resync{false};
            std::atomic<std::uint32_t> applied{0};
            // Other actors of the same OStim scene: their body clip follows the same clock.
            static constexpr std::size_t kPartners=3,kPartnerClips=6;
            std::atomic<const RE::hkbCharacter*> partners[kPartners]{};
            struct PartnerClip{
                std::atomic<const RE::hkbClipGenerator*> clip{};
                std::atomic<float> base{0.0F};
                std::atomic<long long> firstMs{0};
                std::atomic<bool> pendingResync{false};
                std::atomic<long long> seenMs{0}; // F3l R11: when this clip was driven last
            };
            PartnerClip partnerClips[kPartnerClips];
            std::atomic<std::uint32_t> partnerApplied{0};
            std::atomic<bool> partnerResync{false};
            std::atomic<bool> adoptBase{false}; // F3l R21: the place of this clip in the scene is still to be read
        };
        ProviderClockState providerClock;
        long long ProviderClockNowMs() noexcept{
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        }
        // Partner actors of the scene: drive their full-body clip to the same clock.
        bool ProviderClockApplyPartner(RE::hkbClipGenerator* clip,const RE::hkbContext& context,bool armed) noexcept{
            bool isPartner=false;
            for(auto& p:providerClock.partners)
                if(p.load(std::memory_order_acquire)==context.character&&context.character){isPartner=true;break;}
            if(!isPartner)return false;
            const auto* control=clip->animationControl.get();
            const auto* binding=control&&control->binding?control->binding:clip->binding;
            const auto* animation=binding?binding->animation.get():nullptr;
            ProviderClockState::PartnerClip* entry=nullptr;
            for(auto& e:providerClock.partnerClips)
                if(e.clip.load(std::memory_order_acquire)==clip){entry=&e;break;}
            if(!armed){
                // Released: same wall-clock resume as the edited actor.
                if(!entry||!entry->pendingResync.exchange(false,std::memory_order_acq_rel))return false;
                const float duration=animation?animation->duration:0.0F;
                const float base=entry->base.load(std::memory_order_acquire);
                const float elapsed=static_cast<float>(ProviderClockNowMs()-entry->firstMs.load(std::memory_order_acquire))/1000.0F;
                if(std::isfinite(duration)&&duration>0.05F&&std::isfinite(base)&&elapsed>=0.0F&&elapsed<3600.0F){
                    const float resumed=std::fmod(base+elapsed,duration);
                    clip->localTime=resumed;clip->time=resumed;
                    spdlog::info("CINEMA_PROVIDER_CLOCK partner resync=APPLIED local={:.4f}",resumed);
                }
                entry->clip.store(nullptr,std::memory_order_release);
                bool any=false;
                for(auto& e:providerClock.partnerClips)
                    if(e.clip.load(std::memory_order_acquire)&&e.pendingResync.load(std::memory_order_acquire))any=true;
                if(!any)providerClock.partnerResync.store(false,std::memory_order_release);
                return false;
            }
            if(!entry){
                // Only the principal body clip of a partner: normal blend, full track set, still playing.
                if(clip->atEnd||!clip->animationName.c_str()||!*clip->animationName.c_str())return false;
                if(!animation||!binding||binding->blendHint.get()!=RE::hkaAnimationBinding::BlendHint::kNormal||
                   animation->numberOfTransformTracks<48)return false;
                for(auto& e:providerClock.partnerClips){
                    const RE::hkbClipGenerator* expected=nullptr;
                    if(e.clip.compare_exchange_strong(expected,clip,std::memory_order_acq_rel)){
                        e.base.store(clip->localTime,std::memory_order_release);
                        e.firstMs.store(ProviderClockNowMs(),std::memory_order_release);
                        e.pendingResync.store(true,std::memory_order_release);
                        entry=&e;
                        spdlog::info("CINEMA_PROVIDER_CLOCK partner=ADOPTED generator={} local={:.4f}",
                            static_cast<const void*>(clip),clip->localTime);
                        break;
                    }
                }
                if(!entry)return false;
            }
            float requested=providerClock.time.load(std::memory_order_acquire);
            if(!std::isfinite(requested)||requested<0.0F)return false;
            const float duration=animation?animation->duration:0.0F;
            if(std::isfinite(duration)&&duration>0.05F&&requested>=duration)requested=std::fmod(requested,duration);
            clip->localTime=requested;clip->time=requested;
            entry->seenMs.store(ProviderClockNowMs(),std::memory_order_release);
            const auto n=providerClock.partnerApplied.fetch_add(1,std::memory_order_relaxed);
            if(n<3||n%600==0)
                spdlog::info("CINEMA_PROVIDER_CLOCK partner applied sample={} clock={:.5f}",n,requested);
            return true;
        }
        // Called from the clip Update hook, before Original(). Returns true when dt must be 0.
        bool ProviderClockApplyHook(RE::hkbClipGenerator* clip,const RE::hkbContext& context) noexcept{
            if(!clip||!context.character)return false;
            const bool armed=providerClock.armed.load(std::memory_order_acquire);
            const bool resync=providerClock.resync.load(std::memory_order_acquire);
            if(!armed&&!resync&&!providerClock.partnerResync.load(std::memory_order_acquire))return false;
            if(armed&&providerClock.generator.load(std::memory_order_acquire)!=clip&&
               providerClock.character.load(std::memory_order_acquire)==context.character){
                // OStim re-created the edited actor's body clip: the armed generator no longer updates.
                // Move the clock to the replacement principal body clip (same rule as partner adoption).
                const long long nowMs=ProviderClockNowMs();
                if(nowMs-providerClock.lastAppliedMs.load(std::memory_order_acquire)>150){
                    const auto* control=clip->animationControl.get();
                    const auto* binding=control&&control->binding?control->binding:clip->binding;
                    const auto* animation=binding?binding->animation.get():nullptr;
                    if(!clip->atEnd&&clip->animationName.c_str()&&*clip->animationName.c_str()&&animation&&binding&&
                       binding->blendHint.get()==RE::hkaAnimationBinding::BlendHint::kNormal&&
                       animation->numberOfTransformTracks>=48){
                        providerClock.generator.store(clip,std::memory_order_release);
                        providerClock.lastAppliedMs.store(nowMs,std::memory_order_release);
                        providerClock.adoptBase.store(true,std::memory_order_release);
                        spdlog::info("CINEMA_PROVIDER_CLOCK player=READOPTED generator={}",static_cast<const void*>(clip));
                    }
                }
            }
            if(providerClock.generator.load(std::memory_order_acquire)!=clip||
               providerClock.character.load(std::memory_order_acquire)!=context.character)
                return ProviderClockApplyPartner(clip,context,armed);
            if(!armed){
                // Released: put the clip back where an uninterrupted playback would be.
                providerClock.resync.store(false,std::memory_order_release);
                const auto* control=clip->animationControl.get();
                const auto* binding=control&&control->binding?control->binding:clip->binding;
                const auto* animation=binding?binding->animation.get():nullptr;
                const float duration=animation?animation->duration:0.0F;
                const float base=providerClock.armedLocalTime.load(std::memory_order_acquire);
                const float elapsed=static_cast<float>(ProviderClockNowMs()-providerClock.armedMs.load(std::memory_order_acquire))/1000.0F;
                if(std::isfinite(duration)&&duration>0.05F&&std::isfinite(base)&&elapsed>=0.0F&&elapsed<3600.0F){
                    const float resumed=std::fmod(base+elapsed,duration);
                    clip->localTime=resumed;clip->time=resumed;
                    spdlog::info("CINEMA_PROVIDER_CLOCK resync=APPLIED local={:.4f} duration={:.4f}",resumed,duration);
                }
                return false;
            }
            // Safety: the editor stopped feeding the clock (closed or crashed) -> release.
            // F3l R18: while the game stood still no graph ran, and the editor had no frame to feed the clock either.
            const long long hookMs=ProviderClockNowMs();
            if(const long long idle=hookMs-providerClock.lastAppliedMs.load(std::memory_order_acquire);idle>500)
                providerClock.setMs.store(std::min(hookMs,providerClock.setMs.load(std::memory_order_acquire)+idle),std::memory_order_release);
            if(hookMs-providerClock.setMs.load(std::memory_order_acquire)>4000){
                providerClock.armed.store(false,std::memory_order_release);
                providerClock.resync.store(true,std::memory_order_release);
                spdlog::warn("CINEMA_PROVIDER_CLOCK disarm=STALE_FEED");
                return false;
            }
            const float requested=providerClock.time.load(std::memory_order_acquire);
            if(!std::isfinite(requested)||requested<0.0F)return false;
            // F3l R21: read here and not when the editor opened, like that of the partners. Otherwise the actors were up to one
            // update further apart every time the editor closed.
            if(providerClock.adoptBase.exchange(false,std::memory_order_acq_rel)){
                providerClock.armedLocalTime.store(clip->localTime,std::memory_order_release);
                providerClock.armedMs.store(hookMs,std::memory_order_release);
            }
            clip->localTime=requested;clip->time=requested;
            providerClock.lastAppliedMs.store(ProviderClockNowMs(),std::memory_order_release);
            const auto n=providerClock.applied.fetch_add(1,std::memory_order_relaxed);
            if(n<3||n%600==0)
                spdlog::info("CINEMA_PROVIDER_CLOCK applied sample={} clock={:.5f}",n,requested);
            return true;
        }
        GroupNativeLeasePolicy::Table groupNativeClocks;
        // F3l R18: the game updates no graph while it stands still: a menu or console that pauses it, loading, long file work in the
        // Library, a window waiting in the background. Lease ages stop with it. A graph that another animation really took over is
        // still noticed 750 ms after the game runs on.
        using GraphClock=std::chrono::steady_clock;
        constexpr auto kGraphStall=std::chrono::milliseconds(250);
        std::atomic<GraphClock::rep> graphTick{0}; // last main tick
        GraphClock::time_point GraphNow() noexcept{
            const auto now=GraphClock::now();
            const auto tick=graphTick.load(std::memory_order_acquire);
            if(!tick)return now;
            const GraphClock::time_point limit=GraphClock::time_point{GraphClock::duration{tick}}+kGraphStall;
            return now<limit?now:limit;
        }
        void ShiftGroupLeases(GraphClock::time_point now,GraphClock::duration by) noexcept{
            if(by<=GraphClock::duration::zero()||!groupNativeClocks.count.load(std::memory_order_acquire))return;
            std::scoped_lock lock(groupNativeClocks.mutex);
            for(auto& lease:groupNativeClocks.entries)if(lease.id.actor)lease.seen=std::min(now,lease.seen+by);
        }
        // Main tick only, before the leases are checked. True while the graphs stand still and for a moment after.
        bool GraphsStandStill() noexcept{
            static GraphClock::time_point settled{};
            static bool pausedBefore=false;
            const auto now=GraphClock::now();
            const auto tick=graphTick.exchange(now.time_since_epoch().count(),std::memory_order_acq_rel);
            const auto gap=tick?now-GraphClock::time_point{GraphClock::duration{tick}}:GraphClock::duration::zero();
            auto* ui=RE::UI::GetSingleton();
            const bool paused=ui&&ui->GameIsPaused();
            if(paused||gap>kGraphStall){
                ShiftGroupLeases(now,gap);
                settled=now+kGraphStall;
                if((!paused||!pausedBefore)&&groupNativeClocks.count.load(std::memory_order_acquire))
                    spdlog::info("CINEMA_GROUP_NATIVE lease=HELD reason={} ms={}",paused?"GAME_PAUSED":"MAIN_THREAD",
                        std::chrono::duration_cast<std::chrono::milliseconds>(gap).count());
            }
            pausedBefore=paused;
            return now<settled;
        }
        PreviewClock::Gate previewClock;
        bool previewClockFaultReported{},previewClockReadyReported{},previewClockFrozenReported{};
        std::uint64_t previewClockReportedEpoch{};
        PreviewClock::Sample ReadPreviewClockSample(RE::hkbClipGenerator* clip) noexcept {
            PreviewClock::Sample s{};
            if(!clip)return s;
            const auto* control=clip->animationControl.get();
            const auto* binding=control&&control->binding?control->binding:clip->binding;
            const auto* animation=binding?binding->animation.get():nullptr;
            s.generator=reinterpret_cast<std::uintptr_t>(clip);
            s.animation=reinterpret_cast<std::uintptr_t>(animation);
            s.controlPtr=reinterpret_cast<std::uintptr_t>(control);
            s.bindingPtr=reinterpret_cast<std::uintptr_t>(binding);
            s.missing=(!control?static_cast<unsigned>(PreviewClock::MissingControl):0U)|
                (!binding?static_cast<unsigned>(PreviewClock::MissingBindingPointer):0U)|
                (!animation?static_cast<unsigned>(PreviewClock::MissingAnimation):0U);
            s.duration=animation?animation->duration:0.0F;
            s.speed=clip->playbackSpeed;s.start=clip->startTime;s.local=clip->localTime;
            s.control=control?control->localTime:0.0F;
            s.cropStart=clip->cropStartAmountLocalTime;s.cropEnd=clip->cropEndAmountLocalTime;
            s.enforced=clip->enforcedDuration;s.mode=static_cast<unsigned>(clip->mode.get());
            s.normal=binding&&binding->blendHint.get()==RE::hkaAnimationBinding::BlendHint::kNormal;
            return s;
        }
        struct GroupOriginLease {
            RE::ActorHandle handle{};
            RE::TESObjectCELL* cell{};
            const RE::NiAVObject* root{};
            GroupOriginPolicy::Origin baseline{};
            bool held{};
            GroupOriginPolicy::Origin target{};
            RE::NiPointer<RE::bhkCharacterController> collisionController{};
            bool collisionOwned{};
            RE::hkRefPtr<RE::hkpWorldObject> collisionObject{};
            std::uint32_t filterInfo{};
            bool playerSimulationOwned{};
            bool contactCacheOwned{};
        };
        // The SE native secondary collision-filter vtable slot returns an
        // hkBool through its result pointer (verified against live executable).
        // Publish exact owned controller collidables only. No global layer
        // changes, actor lookup or group graph mutation on physics threads.
        [[nodiscard]] bool Executable(std::uintptr_t address) noexcept;
        struct GroupControllerFilter {
            struct Entry {
                std::atomic<const RE::hkpCollidable*> collidable{};
                std::atomic<std::uint32_t> info{};
            };
            static inline std::array<Entry,8> members{};
            static inline std::atomic<std::uint64_t> revision{}, rejected{};
            static inline std::atomic_bool active{};
            static std::uint8_t* Thunk(const RE::hkpCollidableCollidableFilter* self,
                std::uint8_t* result,const RE::hkpCollidable& a,const RE::hkpCollidable& b) noexcept {
                auto* out=Original(self,result,a,b);
                if(!out||!*out||!active.load(std::memory_order_acquire)||&a==&b)return out;
                const auto rev=revision.load(std::memory_order_acquire);
                if(rev&1U)return out;
                bool ma=false,mb=false;
                for(auto& row:members){
                    const auto* ptr=row.collidable.load(std::memory_order_acquire);
                    const auto info=row.info.load(std::memory_order_relaxed);
                    ma|=ptr==&a&&info==a.broadPhaseHandle.collisionFilterInfo;
                    mb|=ptr==&b&&info==b.broadPhaseHandle.collisionFilterInfo;
                }
                if(ma&&mb&&revision.load(std::memory_order_acquire)==rev&&active.load(std::memory_order_acquire)){
                    *out=0;rejected.fetch_add(1,std::memory_order_relaxed);
                }
                return out;
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
            static inline bool installed{};
            static bool Ready() noexcept {
                if(!installed)return false;
                REL::Relocation<std::uintptr_t> vt{RE::VTABLE_bhkCollisionFilter[1]};
                return reinterpret_cast<const std::uintptr_t*>(vt.address())[1]==reinterpret_cast<std::uintptr_t>(&Thunk);
            }
            static bool Ensure() noexcept {
                if(installed)return Ready();
                REL::Relocation<std::uintptr_t> vt{RE::VTABLE_bhkCollisionFilter[1]};
                const auto current=reinterpret_cast<const std::uintptr_t*>(vt.address())[1];
                if(!Executable(current)||current==reinterpret_cast<std::uintptr_t>(&Thunk))return false;
                Original=current;
                vt.write_vfunc(1,Thunk);
                installed=true;
                spdlog::info("CINEMA_GROUP_COLLISION nativeFilter=INSTALLED previous=0x{:X}",current);
                return Ready();
            }
            static void Publish(const std::array<GroupOriginLease,8>& leases) noexcept {
                active.store(false,std::memory_order_release);
                revision.fetch_add(1,std::memory_order_acq_rel);
                unsigned count=0;
                for(unsigned i=0;i<members.size();++i){
                    auto* phantom=leases[i].collisionObject.get();
                    members[i].info.store(leases[i].filterInfo,std::memory_order_relaxed);
                    members[i].collidable.store(phantom?&phantom->collidable:nullptr,std::memory_order_release);
                    count+=phantom!=nullptr;
                }
                rejected.store(0,std::memory_order_relaxed);
                revision.fetch_add(1,std::memory_order_release);
                active.store(count>=2,std::memory_order_release);
                if(count)spdlog::info("CINEMA_GROUP_COLLISION nativeFilter=PUBLISHED roles={}",count);
            }
            static void Remove(const RE::hkpCollidable* collidable) noexcept {
                if(!collidable)return;
                revision.fetch_add(1,std::memory_order_acq_rel);
                unsigned count=0;
                for(auto& row:members){
                    if(row.collidable.load(std::memory_order_relaxed)==collidable)
                        row.collidable.store(nullptr,std::memory_order_release);
                    count+=row.collidable.load(std::memory_order_relaxed)!=nullptr;
                }
                revision.fetch_add(1,std::memory_order_release);
                active.store(count>=2,std::memory_order_release);
                spdlog::info("CINEMA_GROUP_COLLISION nativeFilter=RELEASE remaining={} rejected={}",count,rejected.load());
            }
            static void Clear() noexcept {
                active.store(false,std::memory_order_release);
                revision.fetch_add(1,std::memory_order_acq_rel);
                for(auto& row:members)row.collidable.store(nullptr,std::memory_order_release);
                revision.fetch_add(1,std::memory_order_release);
            }
        };
        RE::hkpWorldObject* GroupControllerObject(RE::bhkCharacterController* controller) noexcept {
            if(!controller)return nullptr;
            if(auto* proxy=skyrim_cast<RE::bhkCharProxyController*>(controller)){
                auto* native=proxy->GetCharacterProxy();
                return native?native->shapePhantom:nullptr;
            }
            // NPC rigid controller: require exact native vtable and verified
            // accessor instruction before borrowing the embedded bhk wrapper.
            const auto* vt=*reinterpret_cast<const std::uintptr_t* const*>(controller);
            if(reinterpret_cast<std::uintptr_t>(vt)!=
                REL::Relocation<std::uintptr_t>{RE::VTABLE_bhkCharRigidBodyController[0]}.address())return nullptr;
            static constexpr unsigned char accessor[]={
                0x48,0x8b,0x8b,0x60,0x03,0x00,0x00,0x48,0x8b,0x01,0xff,0x90,0x50,0x01,0x00,0x00};
            const auto fn=vt[14];
            if(!Executable(fn)||std::memcmp(reinterpret_cast<const void*>(fn+32),accessor,sizeof(accessor)))return nullptr;
            RE::bhkRigidBody* wrapper{};
            std::memcpy(&wrapper,reinterpret_cast<const std::byte*>(controller)+0x360,sizeof(wrapper));
            if(!wrapper||*reinterpret_cast<const std::uintptr_t*>(wrapper)!=
                REL::Relocation<std::uintptr_t>{RE::VTABLE_bhkRigidBody[0]}.address())return nullptr;
            auto* object=wrapper->referencedObject.get();
            if(!object||*reinterpret_cast<const std::uintptr_t*>(object)!=
                REL::Relocation<std::uintptr_t>{RE::VTABLE_hkpRigidBody[0]}.address())return nullptr;
            auto* body=static_cast<RE::hkpRigidBody*>(object);
            std::uint32_t filter{};
            controller->GetCollisionFilterInfo(filter);
            if(filter!=body->collidable.broadPhaseHandle.collisionFilterInfo)return nullptr;
            return body;
        }
        // Native hkpWorld::updateCollisionFilterOnEntity: SE 60509 / AE 61321.
        // Re-evaluate already-created entity agents once, under the owning
        // bhkWorld write lock. Do not edit contact arrays or global layer masks.
        using RefreshEntityFilter=void(RE::hkpWorld*,RE::hkpEntity*,int,int);
        RE::hkpRigidBody* GroupRigidBody(const GroupOriginLease& row) noexcept {
            auto* object=row.collisionObject.get();
            return object&&*reinterpret_cast<const std::uintptr_t*>(object)==
                REL::Relocation<std::uintptr_t>{RE::VTABLE_hkpRigidBody[0]}.address()
                ?static_cast<RE::hkpRigidBody*>(object):nullptr;
        }
        unsigned CountOwnedContactEntries(const std::array<GroupOriginLease,8>& rows) noexcept {
            unsigned count=0;
            for(const auto& row:rows)if(auto* body=GroupRigidBody(row)){
                for(const auto& entry:body->collidable.collisionEntries){
                    if(!entry.agentEntry||!entry.partner)continue;
                    for(const auto& peer:rows)if(auto* other=GroupRigidBody(peer))
                        if(other!=body&&entry.partner==&other->collidable)++count;
                }
            }
            return count;
        }
        bool AcquireGroupContactCache(std::array<GroupOriginLease,8>& rows) noexcept {
            static REL::Relocation<RefreshEntityFilter> refresh{RELOCATION_ID(60509,61321)};
            if(!Executable(refresh.address())||!GroupControllerFilter::Ready())return false;
            RE::bhkWorld* wrapper=nullptr;RE::hkpWorld* world=nullptr;unsigned bodies=0;
            for(auto& row:rows)if(auto* object=row.collisionObject.get()){
                auto* current=row.cell?row.cell->GetbhkWorld():nullptr;
                if(!current||!object->world||current->GetWorld1()!=object->world)return false;
                if(wrapper&&(current!=wrapper||object->world!=world))return false;
                wrapper=current;world=object->world;bodies+=GroupRigidBody(row)!=nullptr;
            }
            if(!wrapper||bodies<2)return false;
            RE::BSWriteLockGuard lock(wrapper->worldLock);
            if(world->criticalOperationsLockCount!=0||!GroupControllerFilter::Ready())return false;
            for(const auto& row:rows)if(row.collisionObject&&row.collisionObject->world!=world)return false;
            const auto before=CountOwnedContactEntries(rows);
            GroupControllerFilter::Publish(rows);
            for(auto& row:rows)if(auto* body=GroupRigidBody(row)){
                row.contactCacheOwned=true;
                // Disable existing entity/entity agents only; shape collections unchanged.
                refresh(world,body,1,0);
            }
            const auto after=CountOwnedContactEntries(rows);
            spdlog::info("CINEMA_GROUP_CONTACT acquire={} rigidBodies={} cachedEntriesBefore={} cachedEntriesAfter={} rejected={}",
                after==0?"PASS":"FAIL",bodies,before,after,GroupControllerFilter::rejected.load());
            return after==0;
        }
        void RestoreGroupContactCache(RE::Actor* actor,GroupOriginLease& row,bool sameController) noexcept {
            if(!row.contactCacheOwned)return;
            row.contactCacheOwned=false;
            auto* body=GroupRigidBody(row);
            auto* wrapper=actor&&sameController&&actor->GetParentCell()==row.cell&&row.cell?
                row.cell->GetbhkWorld():nullptr;
            static REL::Relocation<RefreshEntityFilter> refresh{RELOCATION_ID(60509,61321)};
            bool restored=false;
            if(body&&wrapper&&body->world&&wrapper->GetWorld1()==body->world&&Executable(refresh.address())){
                RE::BSWriteLockGuard lock(wrapper->worldLock);
                if(body->world==wrapper->GetWorld1()&&body->world->criticalOperationsLockCount==0){
                    // Full entity check after our exact-pair exclusion is removed.
                    // The native/foreign filter decides which contacts to recreate.
                    refresh(body->world,body,0,0);
                    restored=true;
                }
            }
            spdlog::info("CINEMA_GROUP_CONTACT release={} actor={:08X} sameController={}",
                restored?"REFRESHED":"NOT_REFRESHED",actor?actor->GetFormID():0U,sameController);
        }
        GroupOriginPolicy::Roles groupOriginRoles;
        std::array<GroupOriginLease,8> groupOriginLeases{};
        bool groupOriginFailed{};
        std::chrono::steady_clock::time_point groupOriginLastRepair{};
        unsigned groupOriginRepairs{};
        GroupOriginPolicy::Origin ReadGroupOrigin(RE::Actor* actor) noexcept {
            auto p=actor->GetPosition();return {p.x,p.y,p.z,actor->GetAngleZ()};
        }
        void NativeGroupDontMove(RE::Actor* actor,bool hold) noexcept{
            // Pinned SE ActorPlacementRuntime: native setter returns void, life=9.
            using F=void(RE::Actor*,bool);
            static REL::Relocation<F> call{ RELOCATION_ID(36490,37489) };
            call(actor,hold);
        }
        bool GroupOriginActorAvailable(RE::Actor* actor,const char** failed=nullptr)noexcept{
            const auto* failure=GroupIdentityDiagnostic::Availability(
                [&]{return actor!=nullptr;},
                [&]{return actor->Get3D()!=nullptr;},
                [&]{return actor->GetParentCell()!=nullptr;},
                [&]{return !actor->IsDisabled();},
                [&]{return !actor->IsMarkedForDeletion();},
                [&]{return !actor->IsInRagdollState();},
                [&]{return !actor->IsOnMount();},
                [&]{return static_cast<unsigned>(actor->GetSitSleepState())==0;},
                [&]{return !actor->GetOccupiedFurniture().native_handle();},
                [&]{return actor->Get3D()->GetObjectByName(RE::BSFixedString("NPC Root [Root]"))!=nullptr;},
                [&]{return !actor->extraList.GetByType<RE::ExtraRefrPath>();},
                [&]{return ReadGroupOrigin(actor).Valid();});
            if(failed)*failed=failure;
            return failure==nullptr;
        }
        bool GroupOriginSameIdentity(RE::Actor* actor,const GroupOriginLease& lease)noexcept{
            return GroupOriginActorAvailable(actor)&&actor->GetParentCell()==lease.cell&&actor->Get3D()==lease.root;
        }
        bool GroupOriginHoldOwned(RE::Actor* actor,const GroupOriginLease& row)noexcept{
            // A changed/unloaded 3D prevents a position restore, but not release
            // of our still-owned native movement hold on the same actor handle.
            return row.held&&actor&&!actor->IsMarkedForDeletion()&&
                !actor->extraList.GetByType<RE::ExtraRefrPath>()&&
                static_cast<unsigned>(actor->GetLifeState())==ActorPlacementPolicy::kDontMoveLife;
        }
        // Native character collision suppression belongs to the same movement
        // lease as the common anchor. Never change world collision, camera
        // collision, reference positions or the shared-origin tolerance.
        bool GroupCollisionReady(RE::Actor* actor,const GroupOriginLease& row)noexcept{
            auto* controller=actor?actor->GetCharController():nullptr;
            if(!controller||controller!=row.collisionController.get()||
               !controller->flags.any(RE::CHARACTER_FLAGS::kNoCharacterCollisions))return false;
            if(row.collisionObject){
                if(!GroupControllerFilter::Ready()||GroupControllerObject(controller)!=row.collisionObject.get()||
                    row.collisionObject->collidable.broadPhaseHandle.collisionFilterInfo!=row.filterInfo)return false;
                if(actor->IsPlayerRef()&&!controller->flags.any(RE::CHARACTER_FLAGS::kNoSim))return false;
            }
            return true;
        }
        bool AcquireGroupCollision(RE::Actor* actor,GroupOriginLease& row,bool nativeFilter=false)noexcept{
            if(!GroupOriginSameIdentity(actor,row)||!GroupOriginHoldOwned(actor,row))return false;
            auto* controller=actor->GetCharController();
            if(!controller)return false;
            if(nativeFilter){
                auto* phantom=GroupControllerObject(controller);
                if(!phantom||!phantom->world||phantom->collidable.GetCollisionLayer()!=RE::COL_LAYER::kCharController||
                    !GroupControllerFilter::Ensure())return false;
                row.collisionObject=RE::hkRefPtr<RE::hkpWorldObject>(phantom);
                row.filterInfo=phantom->collidable.broadPhaseHandle.collisionFilterInfo;
                // Product_36 readback qualified the player-only simulation hold.
                // NPC simulation is left alone; their exact pair filter is used.
                if(actor->IsPlayerRef()){
                    row.playerSimulationOwned=!controller->flags.any(RE::CHARACTER_FLAGS::kNoSim);
                    if(row.playerSimulationOwned)controller->flags.set(RE::CHARACTER_FLAGS::kNoSim);
                }
                spdlog::info("CINEMA_GROUP_COLLISION nativeFilter=ACQUIRE actor={:08X} collidable=0x{:X} info={:08X} playerHold={}",
                    actor->GetFormID(),reinterpret_cast<std::uintptr_t>(&phantom->collidable),row.filterInfo,actor->IsPlayerRef());
            }
            row.collisionController=RE::NiPointer<RE::bhkCharacterController>(controller);
            const bool prior=controller->flags.any(RE::CHARACTER_FLAGS::kNoCharacterCollisions);
            row.collisionOwned=!prior;
            if(!prior)controller->flags.set(RE::CHARACTER_FLAGS::kNoCharacterCollisions);
            const bool ready=GroupCollisionReady(actor,row);
            spdlog::info("CINEMA_GROUP_COLLISION acquire={} actor={:08X} controller=0x{:X} prior={} owned={}",
                ready?"PASS":"FAIL",actor->GetFormID(),reinterpret_cast<std::uintptr_t>(controller),prior,row.collisionOwned);
            return ready;
        }
        void ReleaseGroupCollision(RE::Actor* actor,GroupOriginLease& row)noexcept{
            if(!row.collisionController)return;
            // Restore only the bit we introduced, on the exact controller
            // retained by this lease. Preserve pre-existing suppression.
            auto* controller=row.collisionController.get();
            const bool same=actor&&actor->GetCharController()==controller;
            if(row.collisionObject){
                GroupControllerFilter::Remove(&row.collisionObject->collidable);
            }
            if(row.playerSimulationOwned&&same&&controller->flags.any(RE::CHARACTER_FLAGS::kNoSim))
                controller->flags.reset(RE::CHARACTER_FLAGS::kNoSim);
            if(row.playerSimulationOwned)spdlog::info("CINEMA_GROUP_COLLISION playerHold=RELEASE same={} noSim={}",
                same,controller->flags.any(RE::CHARACTER_FLAGS::kNoSim));
            row.playerSimulationOwned=false;
            if(row.collisionOwned&&same&&controller->flags.any(RE::CHARACTER_FLAGS::kNoCharacterCollisions))
                controller->flags.reset(RE::CHARACTER_FLAGS::kNoCharacterCollisions);
            RestoreGroupContactCache(actor,row,same);
            row.collisionObject.reset();row.filterInfo=0;
            spdlog::info("CINEMA_GROUP_COLLISION release actor={:08X} sameController={} owned={} suppressed={}",
                actor?actor->GetFormID():0U,same,row.collisionOwned,
                controller->flags.any(RE::CHARACTER_FLAGS::kNoCharacterCollisions));
            row.collisionOwned=false;row.collisionController.reset();
        }
        bool WriteGroupOrigin(RE::Actor* actor,const GroupOriginLease& lease,const GroupOriginPolicy::Origin& target)noexcept{
            if(!target.Valid()||!GroupOriginSameIdentity(actor,lease)||
               static_cast<unsigned>(actor->GetLifeState())!=ActorPlacementPolicy::kDontMoveLife)return false;
            if(std::abs(std::remainder(actor->GetAngleZ()-target.yaw,6.2831853071795864769F))>0.00001F){
                if(!ActorPlacementPolicy::WriteYawInsideOwnedHold(lease.held,
                    [&]{return static_cast<unsigned>(actor->GetLifeState());},
                    [&]{return GroupOriginSameIdentity(actor,lease);},
                    [&](bool hold){NativeGroupDontMove(actor,hold);},
                    [&]{actor->SetRotationZ(target.yaw);}))return false;
            }
            if(!ReadGroupOrigin(actor).Same(target)){
                actor->SetPosition({target.x,target.y,target.z},true);
                actor->Update3DPosition(false);
                if(auto* root=actor->Get3D()){RE::NiUpdateData data{};root->Update(data);}
            }
            return GroupOriginSameIdentity(actor,lease)&&ReadGroupOrigin(actor).Same(target)&&
                static_cast<unsigned>(actor->GetLifeState())==ActorPlacementPolicy::kDontMoveLife;
        }
        // Stock OStim generators bind playbackSpeed to OStimSpeed (the
        // graph variable is normally zero before a provider starts a scene).
        // Cinema owns this one input only for its own native preview. Carry
        // the original value through the existing pair/group lifecycle.
        struct OStimSpeedLease {
            RE::ActorHandle handle{};
            RE::BSAnimationGraphManagerPtr graph;
            const RE::NiAVObject* root{};
            float baseline{};
            bool owned{};
        };
        std::array<OStimSpeedLease,3> pairOStimSpeed{};
        bool OStimSpeedIdentity(RE::Actor* actor,const OStimSpeedLease& row) noexcept {
            RE::BSAnimationGraphManagerPtr graph;
            return actor&&row.handle.get().get()==actor&&actor->Get3D()==row.root&&
                !Cinema::Focus::FocusResolver::GetSingleton().IsSceneActor(actor)&&
                actor->GetAnimationGraphManager(graph)&&graph&&graph.get()==row.graph.get();
        }
        void RestoreOStimSpeed(OStimSpeedLease& row) noexcept {
            if(!row.owned)return;
            auto actor=row.handle.get();
            float current{};bool restored=false;
            const RE::BSFixedString key("OStimSpeed");
            const bool same=OStimSpeedIdentity(actor.get(),row);
            if(same&&actor->GetGraphVariableFloat(key,current)&&current==1.0F){
                restored=actor->SetGraphVariableFloat(key,row.baseline)&&
                    actor->GetGraphVariableFloat(key,current)&&current==row.baseline;
            }
            spdlog::info("CINEMA_NATIVE_OSTIM_SPEED release actor={:08X} same={} restored={} baseline={:.6f} observed={:.6f}",
                actor?actor->GetFormID():0U,same,restored,row.baseline,current);
            row={};
        }
        bool AcquireOStimSpeed(RE::Actor* actor,OStimSpeedLease& previous,OStimSpeedLease& next) noexcept {
            if(!actor||!actor->Get3D()||Cinema::Focus::FocusResolver::GetSingleton().IsSceneActor(actor))return false;
            const RE::BSFixedString key("OStimSpeed");float current{};
            if(!actor->GetGraphVariableFloat(key,current)||!std::isfinite(current))return false;
            if(previous.owned)return OStimSpeedIdentity(actor,previous)&&current==1.0F;
            if(current==1.0F)return true;
            next.handle=actor->GetHandle();next.root=actor->Get3D();next.baseline=current;
            if(!actor->GetAnimationGraphManager(next.graph)||!next.graph){next={};return false;}
            next.owned=true;
            const bool ok=actor->SetGraphVariableFloat(key,1.0F)&&actor->GetGraphVariableFloat(key,current)&&current==1.0F;
            spdlog::info("CINEMA_NATIVE_OSTIM_SPEED acquire={} actor={:08X} baseline={:.6f} observed={:.6f}",
                ok?"PASS":"FAIL",actor->GetFormID(),next.baseline,current);
            if(!ok)RestoreOStimSpeed(next);
            return ok;
        }
        struct GroupNativeOwner{
            std::uint32_t actor{};
            RE::ActorHandle handle{};
            RE::BSAnimationGraphManagerPtr graphManager;
            const RE::NiAVObject* root{};
            std::string path,event;
            bool weaponCaptured{};
            RE::WEAPON_STATE weapon{RE::WEAPON_STATE::kSheathed};
            OStimSpeedLease ostimSpeed;
        };
        std::array<GroupNativeOwner,8> groupNativeOwners{};
        constexpr std::uint32_t kSlotsPerPage = 20U;
        constexpr float kReplacementDelaySeconds = 0.10F;
        constexpr std::uint8_t kReplacementMaxAttempts = 3U;
        constexpr std::uint8_t kPairGraphSettleMaxAttempts = 8U;
        constexpr float kPairStageSettleSeconds = 0.12F;
        constexpr std::uint8_t kPairStageSettleFrames = 3U;
        constexpr float kPairAlignSettleSeconds = 0.05F;
        constexpr std::uint8_t kPairAlignSettleFrames = 2U;
        constexpr std::size_t kClipUpdateVfunc = 5U;
        constexpr std::size_t kNoPack = static_cast<std::size_t>(-1);
        constexpr std::string_view kFnisPrefix = "FNIS_";
        constexpr std::string_view kFnisSuffix = "_List.txt";
        constexpr std::string_view kHumanResetEvent = "IdleForceDefaultState";
        constexpr float kRadiansToDegrees = 57.2957795130823208768F;

        [[nodiscard]] bool IsDrawnWeaponBranch(RE::WEAPON_STATE state) noexcept
        {
            return state == RE::WEAPON_STATE::kDrawn ||
                   state == RE::WEAPON_STATE::kWantToSheathe ||
                   state == RE::WEAPON_STATE::kSheathing;
        }

        void QueueWeaponGraphReconcile(
            RE::ActorHandle handle,
            std::uint32_t formId,
            RE::WEAPON_STATE baselineState,
            const char* reason) noexcept
        {
            if (!handle || !IsDrawnWeaponBranch(baselineState)) return;

            auto* tasks = SKSE::GetTaskInterface();
            if (!tasks) {
                spdlog::warn(
                    "M1_ANIMATION_PLAYER weaponReconcile=SKIPPED actor={:08X} reason={} baselineState={} cause=NO_TASK_INTERFACE",
                    formId,
                    reason ? reason : "UNKNOWN",
                    static_cast<unsigned>(baselineState));
                return;
            }

            const std::string releaseReason = reason ? reason : "UNKNOWN";
            tasks->AddTask([handle, formId, baselineState, releaseReason]() mutable {
                auto actorPtr = handle.get();
                auto* actor = actorPtr ? actorPtr.get() : nullptr;
                if (!actor || actor->GetFormID() != formId) {
                    spdlog::warn(
                        "M1_ANIMATION_PLAYER weaponReconcile=SKIPPED actor={:08X} reason={} cause=ACTOR_GONE",
                        formId,
                        releaseReason);
                    return;
                }

                const auto* beforeState = actor->AsActorState();
                const auto weaponBefore = beforeState
                    ? beforeState->GetWeaponState()
                    : RE::WEAPON_STATE::kSheathed;
                std::int32_t defaultBefore = -1;
                const bool defaultBeforeValid = actor->GetGraphVariableInt(
                    RE::BSFixedString("currentDefaultState"), defaultBefore);

                // R45P4V: IdleForceDefaultState can leave actor data in Drawn while
                // the behavior tree is stranded in its unarmed default branch.
                // Re-run Skyrim's native equipped-item refresh without changing
                // inventory, then ask the native weapon/magic-hands owner to
                // reassert the already-drawn branch. No raw ActorState write and
                // no synthetic animation event is used here.
                actor->OnItemEquipped(false);
                actor->DrawWeaponMagicHands(true);

                const auto* afterState = actor->AsActorState();
                const auto weaponAfter = afterState
                    ? afterState->GetWeaponState()
                    : RE::WEAPON_STATE::kSheathed;
                std::int32_t defaultAfter = -1;
                const bool defaultAfterValid = actor->GetGraphVariableInt(
                    RE::BSFixedString("currentDefaultState"), defaultAfter);

                spdlog::info(
                    "M1_ANIMATION_PLAYER weaponReconcile=APPLIED actor={:08X} reason={} baselineState={} weaponState={{before:{} after:{}}} currentDefaultState={{before:{}:{} after:{}:{}}} path=ON_ITEM_EQUIPPED_NO_ANIM+DRAW_WEAPON_MAGIC_HANDS inventoryMutation=0 rawStateMutation=0",
                    formId,
                    releaseReason,
                    static_cast<unsigned>(baselineState),
                    static_cast<unsigned>(weaponBefore),
                    static_cast<unsigned>(weaponAfter),
                    defaultBeforeValid ? 1 : 0,
                    defaultBefore,
                    defaultAfterValid ? 1 : 0,
                    defaultAfter);
            });

            spdlog::info(
                "M1_ANIMATION_PLAYER weaponReconcile=QUEUED actor={:08X} reason={} baselineState={} target=DRAWN deferred=SKSE_MAIN_TASK",
                formId,
                reason ? reason : "UNKNOWN",
                static_cast<unsigned>(baselineState));
        }

        // OStimNG-compatible actor blocking. Pair playback must keep both actor
        // roots under animation authority from ACTION until Cinema releases the
        // pair; pre-dispatch teleport/alignment alone is not sufficient.
        [[nodiscard]] bool SetPairDontMove(RE::Actor* actor, bool value) noexcept
        {
            if (!actor) return false;
            using func_t = bool(RE::Actor*, bool);
            static REL::Relocation<func_t> func{ RELOCATION_ID(36490, 37489) };
            return func(actor, value);
        }

        [[nodiscard]] bool SetPairRestrained(RE::Actor* actor, bool value) noexcept
        {
            if (!actor) return false;
            using func_t = bool(RE::Actor*, bool);
            static REL::Relocation<func_t> func{ RELOCATION_ID(36489, 37488) };
            return func(actor, value);
        }

        void StopPairMovement(RE::Actor* actor) noexcept
        {
            if (!actor) return;
            using func_t = void(RE::Actor*);
            static REL::Relocation<func_t> func{ RELOCATION_ID(36802, 37818) };
            func(actor);
        }

        namespace PP=PairPathQualification;
        std::array<PP::Record,8> pairPathRecords{};
        std::uint64_t pairPathGeneration{};
        PP::Sample ReadPairPath(RE::Actor* actor) noexcept {
            PP::Sample s{};
            if(!actor)return s;
            s.id={actor->GetFormID(),actor->GetHandle().native_handle(),
                reinterpret_cast<std::uintptr_t>(actor),reinterpret_cast<std::uintptr_t>(actor->Get3D()),
                reinterpret_cast<std::uintptr_t>(actor->GetParentCell()),actor->IsPlayerRef()};
            s.life=static_cast<unsigned>(actor->GetLifeState());
            s.provider=Cinema::Focus::FocusResolver::GetSingleton().IsSceneActor(actor);
            s.eligible=s.id.Valid()&&!actor->IsDisabled()&&!actor->IsMarkedForDeletion()&&
                !actor->IsInRagdollState()&&!actor->IsOnMount()&&
                static_cast<unsigned>(actor->GetSitSleepState())==0&&!actor->GetOccupiedFurniture().native_handle();
            if(auto* path=actor->extraList.GetByType<RE::ExtraRefrPath>()){
                s.path.identity=reinterpret_cast<std::uintptr_t>(path);
                s.path.goal={path->goalPos.x,path->goalPos.y,path->goalPos.z};
                s.path.euler={path->goalEuler.x,path->goalEuler.y,path->goalEuler.z};
                s.path.speed=path->speed;s.path.rotationSpeed=path->maxRotSpeed;
            }
            return s;
        }
        PP::Record* FindPairPath(std::uint32_t id) noexcept {
            if(!id)return nullptr;
            for(auto& row:pairPathRecords)if(row.state!=PP::State::Empty&&row.id.form==id)return &row;
            return nullptr;
        }
        PP::Record* EmptyPairPath() noexcept {
            for(auto& row:pairPathRecords)if(row.state==PP::State::Empty)return &row;
            return nullptr;
        }
        bool PairPathCanTouch(RE::Actor* actor,bool locked) noexcept {
            const auto s=ReadPairPath(actor);const auto* r=FindPairPath(s.id.form);
            return PP::CanTouch(r?*r:PP::Record{},s,locked);
        }
        void PairPathReport(const char* phase,const PP::Sample& s,const PP::Request& q,
            std::uint64_t generation,const char* result) noexcept {
            try{
                spdlog::info("CINEMA_PAIR_PATH phase={} generation={} result={} actor={:08X} handle={:08X} actorPtr=0x{:X} root=0x{:X} cell=0x{:X} player={} life={} provider={} eligible={} path=0x{:X} goal=({:.9f},{:.9f},{:.9f}) euler=({:.9f},{:.9f},{:.9f}) speed={:.9f} rotationSpeed={:.9f} requestGoal=({:.9f},{:.9f},{:.9f}) requestDegrees=({:.9f},{:.9f},{:.9f}) requestSpeed={:.9f} requestRotationSpeed={:.9f}",
                    phase,generation,result,s.id.form,s.id.handle,s.id.actor,s.id.root,s.id.cell,s.id.player,s.life,s.provider,s.eligible,s.path.identity,
                    s.path.goal[0],s.path.goal[1],s.path.goal[2],s.path.euler[0],s.path.euler[1],s.path.euler[2],s.path.speed,s.path.rotationSpeed,
                    q.goal[0],q.goal[1],q.goal[2],q.degrees[0],q.degrees[1],q.degrees[2],q.speed,q.rotationSpeed);
            }catch(...){}
        }
        void StopPairTranslationNative(RE::TESObjectREFR* object) noexcept
        {
            if (!object) return;
            using func_t = void(RE::BSScript::IVirtualMachine*, RE::VMStackID, RE::TESObjectREFR*);
            static REL::Relocation<func_t> func{ RELOCATION_ID(55712, 56243) };
            func(nullptr, 0, object);
        }

        [[nodiscard]] bool StopPairTranslation(RE::Actor* actor) noexcept {
            const auto before=ReadPairPath(actor);
            auto* row=FindPairPath(before.id.form);
            if(!row)return PP::CanTouch({},before,true);
            if(!PP::Owned(*row,before)){
                PairPathReport("STOP_REJECTED",before,row->request,row->generation,"FOREIGN_OR_UNPROVEN");
                return false;
            }
            const auto request=row->request;const auto generation=row->generation;
            StopPairTranslationNative(actor);
            const auto after=ReadPairPath(actor);
            const bool ok=PP::Released(*row,before,after);
            PairPathReport("STOP_POST",after,request,generation,ok?"ABSENT":"UNPROVEN");
            return ok;
        }

        void TranslatePairTo(RE::TESObjectREFR* object, const RE::NiPoint3& position, float yaw) noexcept
        {
            if (!object) return;
            using func_t = void(
                RE::BSScript::IVirtualMachine*, RE::VMStackID, RE::TESObjectREFR*,
                float, float, float, float, float, float, float, float);
            static REL::Relocation<func_t> func{ RELOCATION_ID(55706, 56237) };
            func(
                nullptr, 0, object,
                position.x, position.y, position.z,
                0.0F, 0.0F, yaw * kRadiansToDegrees + 1.0F,
                1000000.0F, 0.0001F);
        }

        void SetPairActorLocked(RE::Actor* actor, bool locked) noexcept
        {
            if (!actor) return;

            if (actor->IsPlayerRef()) {
                if (auto* player = RE::PlayerCharacter::GetSingleton()) {
                    player->SetAIDriven(locked);
                }
                if (auto* controls = RE::PlayerControls::GetSingleton(); controls && controls->activateHandler) {
                    controls->activateHandler->disabled = locked;
                }
                return;
            }

            bool changed = false;
            changed |= SetPairRestrained(actor, locked);
            changed |= SetPairDontMove(actor, locked);
            if (changed) StopPairMovement(actor);
        }

        [[nodiscard]] bool LockPairActorAtPosition(RE::Actor* actor, const RE::NiPoint3& position, float yaw, bool refreshYaw=false) noexcept
        {
            const PP::Request request{{position.x,position.y,position.z},{0.0F,0.0F,yaw*kRadiansToDegrees+1.0F},1000000.0F,0.0001F,yaw};
            if(!request.Valid()||!PairPathCanTouch(actor,true)){
                PairPathReport("ACQUIRE_REJECTED",ReadPairPath(actor),request,0,"FOREIGN_OR_UNPROVEN");return false;
            }
            const auto initial=ReadPairPath(actor);
            const auto* prior=FindPairPath(initial.id.form);
            if(refreshYaw&&(!prior||!PP::Owned(*prior,initial)))return false;
            if(!StopPairTranslation(actor))return false;
            auto* row=EmptyPairPath();
            if(!row||pairPathGeneration==UINT64_MAX||ReadPairPath(actor).id!=initial.id||!PairPathCanTouch(actor,true))return false;
            // NPC SetRotationZ rejects life=9. Reuse the existing native
            // placement writer only for a proven, released preview generation.
            // The identity predicate stays valid during its synchronous life=0 window.
            if(refreshYaw&&!initial.id.player&&
                std::abs(std::remainder(actor->GetAngleZ()-yaw,6.2831853071795864769F))>0.0001F){
                const float beforeYaw=actor->GetAngleZ();
                const bool ok=ActorPlacementPolicy::WriteYawInsideOwnedHold(
                    initial.life==ActorPlacementPolicy::kDontMoveLife,
                    [&]{return static_cast<unsigned>(actor->GetLifeState());},
                    [&]{const auto live=ReadPairPath(actor);return live.id==initial.id&&live.eligible&&
                        !live.provider&&!live.path.identity&&!FindPairPath(live.id.form);},
                    [&](bool hold){NativeGroupDontMove(actor,hold);},
                    [&]{actor->SetRotationZ(yaw);});
                const bool exact=ok&&std::abs(std::remainder(actor->GetAngleZ()-yaw,6.2831853071795864769F))<=0.0001F;
                spdlog::info("CINEMA_GROUP_PREVIEW yawRefresh={} actor={:08X} before={:.9f} after={:.9f} target={:.9f}",
                    exact?"PASS":"FAIL",initial.id.form,beforeYaw,actor->GetAngleZ(),yaw);
                if(!exact)return false;
            }else actor->SetRotationZ(yaw);
            const auto before=ReadPairPath(actor);
            if(before.id!=initial.id||!PP::CanTouch({},before,true)){
                PairPathReport("ACQUIRE_REJECTED",before,request,0,"PRE_NATIVE_NOT_EMPTY");return false;
            }
            const auto generation=++pairPathGeneration;
            // Immediate pre/post samples: no diagnostic logging or other native calls between them.
            TranslatePairTo(actor, position, yaw);
            const auto after=ReadPairPath(actor);
            const bool ok=PP::Acquire(*row,before,after,request,generation);
            PairPathReport("ACQUIRE_PRE",before,request,generation,"EMPTY");
            PairPathReport("ACQUIRE_POST",after,request,generation,ok?"OBSERVED_STAMP":"UNPROVEN");
            return ok;
        }

        template<class Handles>
        bool ReleasePairPathBatch(const Handles& handles,unsigned count) noexcept {
            std::array<RE::NiPointer<RE::Actor>,3> actors{};
            std::array<PP::Record,3> prior{};
            std::array<GroupOriginPolicy::Origin,3> priorOrigins{};
            if(!count||count>3)return false;
            for(unsigned i=0;i<count;++i){
                actors[i]=handles[i].get();
                if(!actors[i])return false;
                const auto s=ReadPairPath(actors[i].get());
                priorOrigins[i]=ReadGroupOrigin(actors[i].get());
                if(!priorOrigins[i].Valid())return false;
                if(const auto* row=FindPairPath(s.id.form))prior[i]=*row;
            }
            bool rollbackComplete=false;
            const bool ok=PP::ReleaseBatch(count,
                [&](unsigned i){return PairPathCanTouch(actors[i].get(),true);},
                [&](unsigned i){return StopPairTranslation(actors[i].get())&&ReadGroupOrigin(actors[i].get()).Same(priorOrigins[i]);},
                [&](unsigned i){
                    const auto& old=prior[i];auto* actor=actors[i].get();
                    if(old.state==PP::State::Empty)return true;
                    const auto now=ReadPairPath(actor);
                    if(now.id!=old.id||!PP::CanTouch({},now,true)||FindPairPath(now.id.form)||!ReadGroupOrigin(actor).Same(priorOrigins[i]))return false;
                    const auto& g=old.request.goal;
                    const bool restored=LockPairActorAtPosition(actor,{g[0],g[1],g[2]},old.request.yaw)&&ReadGroupOrigin(actor).Same(priorOrigins[i]);
                    PairPathReport("BATCH_ROLLBACK",ReadPairPath(actor),old.request,old.generation,restored?"REACQUIRED":"INCOMPLETE");
                    return restored;
                },rollbackComplete);
            if(!ok)try{spdlog::warn("CINEMA_PAIR_PATH phase=BATCH_RELEASE result=REJECTED rollback={} graphReset=0",rollbackComplete?"NO_MUTATION":"INCOMPLETE_OR_UNPROVEN");}catch(...){}
            return ok;
        }

        [[nodiscard]] bool Executable(std::uintptr_t address) noexcept
        {
            if (address == 0) return false;
            MEMORY_BASIC_INFORMATION mbi{};
            if (::VirtualQuery(reinterpret_cast<void*>(address), &mbi, sizeof(mbi)) == 0) return false;
            if (mbi.State != MEM_COMMIT) return false;
            const auto protect = mbi.Protect & 0xFFU;
            return protect == PAGE_EXECUTE || protect == PAGE_EXECUTE_READ ||
                protect == PAGE_EXECUTE_READWRITE || protect == PAGE_EXECUTE_WRITECOPY;
        }

        [[nodiscard]] char LowerAscii(char ch) noexcept
        {
            return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }

        [[nodiscard]] std::string LowerString(std::string_view value)
        {
            std::string out(value);
            std::transform(out.begin(), out.end(), out.begin(), [](char ch) { return LowerAscii(ch); });
            return out;
        }

        // OStim speed variants ("<Base>_S2_1", "<Base>_S3_1", ...) routinely reuse
        // the hkx that the FNIS/ATT list registers for "<Base>_S1_1". Fold only the
        // speed token ("_s<digits>_<actor>") so those aliases are one event family;
        // genuinely different events keep different keys and stay ambiguous.
        [[nodiscard]] std::string SpeedFamilyEvent(std::string_view value)
        {
            auto out = LowerString(value);
            const auto n = out.size();
            std::size_t i = n;
            while (i > 0 && std::isdigit(static_cast<unsigned char>(out[i - 1]))) --i;
            if (i == n || i == 0 || out[i - 1] != '_') return out;
            const std::size_t actorUnderscore = i - 1;
            std::size_t j = actorUnderscore;
            while (j > 0 && std::isdigit(static_cast<unsigned char>(out[j - 1]))) --j;
            if (j == actorUnderscore || j < 2 || out[j - 1] != 's' || out[j - 2] != '_') return out;
            out.replace(j, actorUnderscore - j, "#");
            return out;
        }

        [[nodiscard]] std::string WideToUtf8(std::wstring_view value)
        {
            if (value.empty()) return {};

            const auto length = static_cast<int>(value.size());
            int bytes = ::WideCharToMultiByte(
                CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length, nullptr, 0, nullptr, nullptr);
            if (bytes <= 0) {
                bytes = ::WideCharToMultiByte(
                    CP_UTF8, 0, value.data(), length, nullptr, 0, nullptr, nullptr);
            }
            if (bytes <= 0) return "<path-conversion-failed>";

            std::string out(static_cast<std::size_t>(bytes), '\0');
            const auto written = ::WideCharToMultiByte(
                CP_UTF8, 0, value.data(), length, out.data(), bytes, nullptr, nullptr);
            if (written <= 0) return "<path-conversion-failed>";
            out.resize(static_cast<std::size_t>(written));
            return out;
        }

        [[nodiscard]] std::string PathUtf8(const std::filesystem::path& path)
        {
            return WideToUtf8(path.native());
        }

        [[nodiscard]] bool IStartsWith(std::string_view value, std::string_view prefix) noexcept
        {
            if (value.size() < prefix.size()) return false;
            for (std::size_t i = 0; i < prefix.size(); ++i) {
                if (LowerAscii(value[i]) != LowerAscii(prefix[i])) return false;
            }
            return true;
        }

        [[nodiscard]] bool IEndsWith(std::string_view value, std::string_view suffix) noexcept
        {
            if (value.size() < suffix.size()) return false;
            const auto offset = value.size() - suffix.size();
            for (std::size_t i = 0; i < suffix.size(); ++i) {
                if (LowerAscii(value[offset + i]) != LowerAscii(suffix[i])) return false;
            }
            return true;
        }

        [[nodiscard]] bool ILess(const std::string& lhs, const std::string& rhs) noexcept
        {
            const auto n = std::min(lhs.size(), rhs.size());
            for (std::size_t i = 0; i < n; ++i) {
                const auto l = LowerAscii(lhs[i]);
                const auto r = LowerAscii(rhs[i]);
                if (l != r) return l < r;
            }
            if (lhs.size() != rhs.size()) return lhs.size() < rhs.size();
            return lhs < rhs;
        }

        [[nodiscard]] std::filesystem::path GameRoot()
        {
            std::wstring buffer(32768, L'\0');
            const auto length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
            if (length > 0 && length < buffer.size()) {
                buffer.resize(length);
                return std::filesystem::path(buffer).parent_path();
            }
            return std::filesystem::current_path();
        }

        [[nodiscard]] std::vector<std::string> TokenizeFnisLine(const std::string& line)
        {
            std::vector<std::string> out;
            std::string token;
            bool quoted = false;
            char quote = 0;

            auto flush = [&]() {
                if (!token.empty()) {
                    out.push_back(std::move(token));
                    token.clear();
                }
            };

            for (std::size_t i = 0; i < line.size(); ++i) {
                const char ch = line[i];
                if (quoted) {
                    if (ch == quote) {
                        quoted = false;
                    } else {
                        token.push_back(ch);
                    }
                    continue;
                }

                if (ch == '"' || ch == '\'') {
                    quoted = true;
                    quote = ch;
                    continue;
                }
                if (std::isspace(static_cast<unsigned char>(ch))) {
                    flush();
                    continue;
                }
                token.push_back(ch);
            }
            flush();
            return out;
        }

        [[nodiscard]] bool IsCommentOrHeader(std::string_view line) noexcept
        {
            std::size_t first = 0;
            while (first < line.size() && std::isspace(static_cast<unsigned char>(line[first]))) ++first;
            if (first >= line.size()) return true;
            if (line[first] == '#' || line[first] == ';' || line[first] == '\'') return true;
            return first + 1 < line.size() && line[first] == '/' && line[first + 1] == '/';
        }

        [[nodiscard]] std::string PackNameFromList(const std::filesystem::path& path)
        {
            const auto file = PathUtf8(path.filename());
            if (!IStartsWith(file, kFnisPrefix) || !IEndsWith(file, kFnisSuffix)) return {};
            return file.substr(kFnisPrefix.size(), file.size() - kFnisPrefix.size() - kFnisSuffix.size());
        }

        [[nodiscard]] bool LooksLikeFnisList(const std::filesystem::path& path)
        {
            const auto file = PathUtf8(path.filename());
            return IStartsWith(file, kFnisPrefix) && IEndsWith(file, kFnisSuffix);
        }


        [[nodiscard]] bool HasAnimationsDirectory(const std::filesystem::path& path)
        {
            for (const auto& component : path) {
                const auto text = PathUtf8(component);
                if (text.size() == 10 && IStartsWith(text, "animations")) return true;
            }
            return false;
        }

        [[nodiscard]] std::string FileStemLabel(std::string file)
        {
            std::replace(file.begin(), file.end(), '\\', '/');
            if (const auto slash = file.find_last_of('/'); slash != std::string::npos) file.erase(0, slash + 1);
            if (IEndsWith(file, ".hkx")) file.resize(file.size() - 4);
            return file;
        }


        struct JsonSpan final
        {
            std::size_t begin{};
            std::size_t end{};
            bool valid{};
        };

        [[nodiscard]] std::size_t SkipJsonSpace(std::string_view text, std::size_t pos) noexcept
        {
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
            return pos;
        }

        [[nodiscard]] JsonSpan JsonValueSpan(std::string_view text, std::size_t pos) noexcept
        {
            pos = SkipJsonSpace(text, pos);
            if (pos >= text.size()) return {};
            const auto start = pos;
            const char first = text[pos];

            if (first == '"') {
                ++pos;
                bool escape = false;
                while (pos < text.size()) {
                    const char ch = text[pos++];
                    if (escape) {
                        escape = false;
                        continue;
                    }
                    if (ch == '\\') {
                        escape = true;
                        continue;
                    }
                    if (ch == '"') return { start, pos, true };
                }
                return {};
            }

            if (first == '{' || first == '[') {
                const char open = first;
                const char close = first == '{' ? '}' : ']';
                int depth = 0;
                bool inString = false;
                bool escape = false;
                for (; pos < text.size(); ++pos) {
                    const char ch = text[pos];
                    if (inString) {
                        if (escape) escape = false;
                        else if (ch == '\\') escape = true;
                        else if (ch == '"') inString = false;
                        continue;
                    }
                    if (ch == '"') {
                        inString = true;
                        continue;
                    }
                    if (ch == open) ++depth;
                    else if (ch == close) {
                        --depth;
                        if (depth == 0) return { start, pos + 1, true };
                    }
                }
                return {};
            }

            while (pos < text.size()) {
                const char ch = text[pos];
                if (ch == ',' || ch == '}' || ch == ']' || std::isspace(static_cast<unsigned char>(ch))) break;
                ++pos;
            }
            return pos > start ? JsonSpan{ start, pos, true } : JsonSpan{};
        }

        [[nodiscard]] JsonSpan JsonObjectField(std::string_view object, std::string_view key) noexcept
        {
            if (object.empty()) return {};
            int objectDepth = 0;
            bool inString = false;
            bool escape = false;

            for (std::size_t i = 0; i < object.size(); ++i) {
                const char ch = object[i];
                if (inString) {
                    if (escape) escape = false;
                    else if (ch == '\\') escape = true;
                    else if (ch == '"') inString = false;
                    continue;
                }
                if (ch == '"') {
                    if (objectDepth == 1) {
                        const auto keyBegin = i + 1;
                        std::size_t j = keyBegin;
                        bool keyEscape = false;
                        for (; j < object.size(); ++j) {
                            const char q = object[j];
                            if (keyEscape) {
                                keyEscape = false;
                                continue;
                            }
                            if (q == '\\') {
                                keyEscape = true;
                                continue;
                            }
                            if (q == '"') break;
                        }
                        if (j < object.size() && object.substr(keyBegin, j - keyBegin) == key) {
                            auto colon = SkipJsonSpace(object, j + 1);
                            if (colon < object.size() && object[colon] == ':') {
                                return JsonValueSpan(object, colon + 1);
                            }
                        }
                    }
                    inString = true;
                    continue;
                }
                if (ch == '{') ++objectDepth;
                else if (ch == '}') --objectDepth;
            }
            return {};
        }

        [[nodiscard]] std::string JsonUnescapeString(std::string_view encoded)
        {
            if (encoded.size() < 2 || encoded.front() != '"' || encoded.back() != '"') return {};
            std::string out;
            out.reserve(encoded.size() - 2);
            bool escape = false;
            for (std::size_t i = 1; i + 1 < encoded.size(); ++i) {
                const char ch = encoded[i];
                if (!escape) {
                    if (ch == '\\') {
                        escape = true;
                    } else {
                        out.push_back(ch);
                    }
                    continue;
                }
                escape = false;
                switch (ch) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default:
                    // Scene names/event IDs are expected ASCII/UTF-8. Preserve
                    // unsupported escape payload instead of corrupting the file.
                    out.push_back(ch);
                    break;
                }
            }
            return out;
        }

        [[nodiscard]] std::string JsonStringField(std::string_view object, std::string_view key)
        {
            const auto span = JsonObjectField(object, key);
            if (!span.valid) return {};
            return JsonUnescapeString(object.substr(span.begin, span.end - span.begin));
        }

        [[nodiscard]] int JsonIntField(std::string_view object, std::string_view key, int fallback) noexcept
        {
            const auto span = JsonObjectField(object, key);
            if (!span.valid) return fallback;
            const auto value = object.substr(span.begin, span.end - span.begin);
            try {
                std::size_t consumed = 0;
                const int parsed = std::stoi(std::string(value), &consumed);
                return consumed > 0 ? parsed : fallback;
            } catch (...) {
                return fallback;
            }
        }

        [[nodiscard]] float JsonFloatField(std::string_view object, std::string_view key, float fallback = 0.0F) noexcept
        {
            const auto span = JsonObjectField(object, key);
            if (!span.valid) return fallback;
            const auto value = object.substr(span.begin, span.end - span.begin);
            try {
                std::size_t consumed = 0;
                const float parsed = std::stof(std::string(value), &consumed);
                return consumed > 0 && std::isfinite(parsed) ? parsed : fallback;
            } catch (...) {
                return fallback;
            }
        }

        [[nodiscard]] std::vector<std::string_view> JsonArrayObjects(std::string_view array)
        {
            std::vector<std::string_view> out;
            if (array.size() < 2 || array.front() != '[') return out;

            std::size_t pos = 1;
            while (pos + 1 < array.size()) {
                pos = SkipJsonSpace(array, pos);
                if (pos >= array.size() || array[pos] == ']') break;
                const auto span = JsonValueSpan(array, pos);
                if (!span.valid) break;
                if (array[span.begin] == '{') {
                    out.push_back(array.substr(span.begin, span.end - span.begin));
                }
                pos = SkipJsonSpace(array, span.end);
                if (pos < array.size() && array[pos] == ',') ++pos;
            }
            return out;
        }

        struct OStimSceneRecord final
        {
            std::string sceneId;
            std::string name;
            std::string modpack;
            std::uint8_t actorCount{};
            std::array<std::string, 4> events{};
            std::array<std::array<float, 4>, 4> offsets{}; // x,y,z,r degrees
        };

        [[nodiscard]] bool ParseOStimSceneJson(
            const std::filesystem::path& path,
            OStimSceneRecord& out)
        {
            std::ifstream input(path, std::ios::binary);
            if (!input) return false;
            std::string text(
                (std::istreambuf_iterator<char>(input)),
                std::istreambuf_iterator<char>());
            if (text.empty()) return false;

            const std::string_view scene(text);
            const auto actorsSpan = JsonObjectField(scene, "actors");
            const auto speedsSpan = JsonObjectField(scene, "speeds");
            if (!actorsSpan.valid || !speedsSpan.valid) return false;

            const auto actorsArray = scene.substr(actorsSpan.begin, actorsSpan.end - actorsSpan.begin);
            const auto speedsArray = scene.substr(speedsSpan.begin, speedsSpan.end - speedsSpan.begin);
            const auto actors = JsonArrayObjects(actorsArray);
            const auto speeds = JsonArrayObjects(speedsArray);
            if (actors.empty() || speeds.empty()) return false;

            const int defaultSpeedRaw = JsonIntField(scene, "defaultSpeed", 0);
            const auto defaultSpeed = static_cast<std::size_t>(
                std::clamp(defaultSpeedRaw, 0, static_cast<int>(speeds.size() - 1)));
            const auto animationBase = JsonStringField(speeds[defaultSpeed], "animation");
            if (animationBase.empty()) return false;

            out = {};
            out.sceneId = PathUtf8(path.stem());
            out.name = JsonStringField(scene, "name");
            if (out.name.empty()) out.name = out.sceneId;
            out.modpack = JsonStringField(scene, "modPack");
            if (out.modpack.empty()) out.modpack = JsonStringField(scene, "modpack");
            if (out.modpack.empty()) out.modpack = "Uncategorized";
            out.actorCount = static_cast<std::uint8_t>(std::min<std::size_t>(actors.size(), out.events.size()));

            for (std::size_t i = 0; i < out.actorCount; ++i) {
                const int animationIndex = JsonIntField(actors[i], "animationIndex", static_cast<int>(i));
                if (animationIndex < 0 || animationIndex > 31) return false;
                out.events[i] = animationBase + "_" + std::to_string(animationIndex);

                const auto offsetSpan = JsonObjectField(actors[i], "offset");
                if (offsetSpan.valid) {
                    const auto offset = actors[i].substr(offsetSpan.begin, offsetSpan.end - offsetSpan.begin);
                    out.offsets[i][0] = JsonFloatField(offset, "x");
                    out.offsets[i][1] = JsonFloatField(offset, "y");
                    out.offsets[i][2] = JsonFloatField(offset, "z");
                    out.offsets[i][3] = JsonFloatField(offset, "r");
                }
            }
            return out.actorCount > 0;
        }

        struct PairIdentity final
        {
            std::string key;
            std::uint8_t slot{};
        };

        struct PairStageIdentity final
        {
            std::string family;
            std::uint32_t stage{ 1U };
            bool staged{};
        };

        [[nodiscard]] PairStageIdentity DetectPairStageIdentity(std::string_view key)
        {
            PairStageIdentity out{};
            out.family.assign(key);

            std::size_t begin = 0;
            while (begin < key.size()) {
                const auto end = key.find('_', begin);
                const auto tokenEnd = end == std::string_view::npos ? key.size() : end;
                const auto token = key.substr(begin, tokenEnd - begin);

                std::size_t digitsAt = std::string_view::npos;
                if (token.size() >= 6 && token.starts_with("stage")) {
                    digitsAt = 5;
                } else if (token.size() >= 2 && token[0] == 's') {
                    digitsAt = 1;
                }

                if (digitsAt != std::string_view::npos && digitsAt < token.size()) {
                    const auto digits = token.substr(digitsAt);
                    const bool allDigits = std::all_of(
                        digits.begin(), digits.end(),
                        [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)) != 0; });
                    if (allDigits) {
                        std::uint32_t stage = 0;
                        for (char ch : digits) {
                            stage = stage * 10U + static_cast<std::uint32_t>(ch - '0');
                            if (stage > 999U) break;
                        }
                        if (stage > 0U && stage <= 999U) {
                            out.stage = stage;
                            out.staged = true;
                            const std::string replacement =
                                token.starts_with("stage") ? "stage{stage}" : "s{stage}";
                            out.family.replace(begin, token.size(), replacement);
                            return out;
                        }
                    }
                }

                if (end == std::string_view::npos) break;
                begin = end + 1U;
            }
            return out;
        }

        [[nodiscard]] std::vector<std::string> NameTokens(std::string_view value)
        {
            std::vector<std::string> tokens;
            std::string token;
            auto flush = [&]() {
                if (!token.empty()) {
                    tokens.push_back(std::move(token));
                    token.clear();
                }
            };
            for (char ch : value) {
                if (std::isalnum(static_cast<unsigned char>(ch))) {
                    token.push_back(LowerAscii(ch));
                } else {
                    flush();
                }
            }
            flush();
            return tokens;
        }

        [[nodiscard]] PairIdentity DetectPairIdentity(std::string_view value)
        {
            auto tokens = NameTokens(value);
            if (tokens.size() < 2) return {};

            std::size_t roleIndex = tokens.size();
            std::uint8_t role = 0;

            auto explicitRole = [](std::string_view token) -> std::uint8_t {
                constexpr std::array<std::string_view, 5> prefixes{
                    "a", "actor", "slot", "role", "participant"
                };
                for (const auto prefix : prefixes) {
                    if (!token.starts_with(prefix) || token.size() != prefix.size() + 1) continue;
                    const char tail = token.back();
                    if (tail >= '1' && tail <= '4') return static_cast<std::uint8_t>(tail - '0');
                }
                return 0;
            };

            for (std::size_t i = 0; i < tokens.size(); ++i) {
                if (const auto candidate = explicitRole(tokens[i]); candidate != 0) {
                    roleIndex = i;
                    role = candidate;
                    break;
                }
            }

            if (role == 0 && !tokens.empty()) {
                bool stageQualified = false;
                for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
                    const auto& token = tokens[i];
                    if (token.size() >= 2 && token[0] == 's' &&
                        std::all_of(token.begin() + 1, token.end(), [](char ch) {
                            return std::isdigit(static_cast<unsigned char>(ch)) != 0;
                        })) {
                        stageQualified = true;
                        break;
                    }
                    if (token.size() >= 6 && token.starts_with("stage") &&
                        std::all_of(token.begin() + 5, token.end(), [](char ch) {
                            return std::isdigit(static_cast<unsigned char>(ch)) != 0;
                        })) {
                        stageQualified = true;
                        break;
                    }
                }
                const auto& tail = tokens.back();
                if (stageQualified && tail.size() == 1 && tail[0] >= '1' && tail[0] <= '4') {
                    roleIndex = tokens.size() - 1;
                    role = static_cast<std::uint8_t>(tail[0] - '0');
                }
            }
            if (role == 0 || roleIndex >= tokens.size()) return {};

            tokens[roleIndex] = "{actor}";
            std::string key;
            for (std::size_t i = 0; i < tokens.size(); ++i) {
                if (i != 0) key.push_back('_');
                key += tokens[i];
            }
            return { std::move(key), role };
        }

        [[nodiscard]] PairIdentity EntryPairIdentity(
            const std::string& eventName,
            const std::string& fileName)
        {
            auto byFile = DetectPairIdentity(FileStemLabel(fileName));
            if (byFile.slot != 0) return byFile;
            return DetectPairIdentity(eventName);
        }

        [[nodiscard]] std::string PairDisplayLabel(
            std::string_view a1Event,
            std::string_view a2Event,
            std::string_view a1File,
            std::string_view a2File,
            std::string_view fallbackKey)
        {
            auto commonPrefix = [](std::string_view lhs, std::string_view rhs) {
                std::size_t n = 0;
                const auto limit = std::min(lhs.size(), rhs.size());
                while (n < limit && LowerAscii(lhs[n]) == LowerAscii(rhs[n])) ++n;
                std::string out(lhs.substr(0, n));
                while (!out.empty() && (out.back() == '_' || out.back() == '-' || out.back() == ' ')) out.pop_back();
                return out;
            };

            auto eventPrefix = commonPrefix(a1Event, a2Event);
            auto filePrefix = commonPrefix(FileStemLabel(std::string(a1File)), FileStemLabel(std::string(a2File)));
            std::string label = eventPrefix.size() >= filePrefix.size() ? std::move(eventPrefix) : std::move(filePrefix);
            if (label.size() < 4) {
                label.assign(fallbackKey);
                std::replace(label.begin(), label.end(), '_', ' ');
                const std::string actorToken = "{actor}";
                if (const auto pos = label.find(actorToken); pos != std::string::npos) {
                    label.replace(pos, actorToken.size(), "A1+A2");
                }
            }
            return label + "  {PAIR}";
        }

        struct ClipUpdateHook final
        {
            static void Thunk(RE::hkbClipGenerator* self, const RE::hkbContext& context, float timestep)
            {
                auto& runtime = AnimationPlayerRuntime::GetSingleton();
                runtime.ObserveHeadtrackClip(self, context);
                runtime.ApplyNativeEditorClock(self, context);
                float filtered = runtime.FilterClipTimestep(self, context, timestep);
                if(ProviderClockApplyHook(self,context))filtered=0.0F;
                PreviewClock::Ticket previewTicket{};
                std::string previewSource;
                std::uintptr_t previewCharacter{};
                if(previewClock.active.load(std::memory_order_acquire)){
                    const auto character=self?reinterpret_cast<std::uintptr_t>(context.character):0;
                    if(const auto generation=previewClock.Target(character,
                        groupNativeClocks.count.load(std::memory_order_acquire)!=0)){
                        try{
                            previewSource=PreviewClockNativeSource(self);previewCharacter=character;
                            previewTicket=previewClock.Begin(generation,character,previewSource,
                                ReadPreviewClockSample(self),timestep,PreviewClock::Clock::now());
                        }catch(...){previewClock.SourceException(generation,character);}
                    }
                }
                Original(self, context, previewTicket?previewTicket.delta:filtered);
                if(previewTicket){
                    bool exact=true;
                    if(previewTicket.kind==1||previewTicket.kind==4){
                        try{
                            exact=reinterpret_cast<std::uintptr_t>(context.character)==previewCharacter&&
                                PreviewClockNativeSource(self)==previewSource;
                        }catch(...){
                            previewClock.SourceException(previewTicket.generation,previewCharacter);exact=false;
                        }
                    }
                    previewClock.Complete(previewTicket,ReadPreviewClockSample(self),PreviewClock::Clock::now(),exact);
                }
                if(groupNativeClocks.count.load(std::memory_order_acquire)&&self&&context.character){
                    const auto* control=self->animationControl.get();
                    const auto* binding=control&&control->binding?control->binding:self->binding;
                    const auto* animation=binding?binding->animation.get():nullptr;
                    groupNativeClocks.Complete(reinterpret_cast<std::uintptr_t>(context.character),
                        reinterpret_cast<std::uintptr_t>(self),reinterpret_cast<std::uintptr_t>(animation),self->localTime);
                }
                runtime.ObserveMotionClip(self, context);
                runtime.ObserveAmbientClip(self, context);
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
            static inline std::atomic_bool installed{};
        };
    }

    int PreviewClockCaptureState(std::string& reason) {
        switch(previewClock.CaptureState()){
        case PreviewClock::Capture::Frozen:return 1;
        case PreviewClock::Capture::Pending:return 0;
        case PreviewClock::Capture::Fault:{
            const auto* fault=previewClock.Fault();reason=fault?fault:"PREVIEW CLOCK FAULT";return -1;
        }
        default:reason="PREVIEW CLOCK NOT ADMITTED";return -1;
        }
    }
    bool PreviewClockCaptureFrozen() noexcept {
        return previewClock.CaptureState()==PreviewClock::Capture::Frozen;
    }

    std::optional<NativePinBakeClockStamp> ReadNativePinBakeClock(std::uint32_t actor) noexcept{
        const auto l=groupNativeClocks.Read(actor);
        if(!l)return {};
        return NativePinBakeClockStamp{l->id.character,l->id.generator,l->id.animation,l->applied,l->completed,l->completedTime};
    }

    AnimationPlayerRuntime& AnimationPlayerRuntime::GetSingleton() noexcept
    {
        static AnimationPlayerRuntime singleton;
        return singleton;
    }

    bool AnimationPlayerRuntime::EnsurePauseHook() noexcept
    {
        if (REL::Module::get().version() != REL::Version{ 1, 5, 97, 0 }) return false;

        REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_hkbClipGenerator[0] };
        const auto table = reinterpret_cast<const std::uintptr_t*>(vtable.address());
        const auto current = table[kClipUpdateVfunc];
        const auto ours = reinterpret_cast<std::uintptr_t>(&ClipUpdateHook::Thunk);

        if (ClipUpdateHook::installed.load(std::memory_order_acquire)) {
            if (current != ours) {
                spdlog::warn(
                    "M1_ANIMATION_PLAYER pauseHook=DISPLACED slot=5 current=0x{:X} cinema=0x{:X} action=FAIL_CLOSED",
                    current, ours);
                return false;
            }
            return true;
        }

        if (!Executable(current)) {
            spdlog::error("M1_ANIMATION_PLAYER pauseHook=BLOCKED slot=5 reason=NON_EXECUTABLE_CURRENT target=0x{:X}", current);
            return false;
        }

        ClipUpdateHook::Original = vtable.write_vfunc(kClipUpdateVfunc, ClipUpdateHook::Thunk);
        ClipUpdateHook::installed.store(true, std::memory_order_release);
        spdlog::info(
            "M1_ANIMATION_PLAYER pauseHook=INSTALLED surface=hkbClipGenerator::Update slot=5 chainPrevious=0x{:X} policy=MULTI_TARGET_CHARACTER_TIMESTEP_ZERO capacity=4",
            current);
        return true;
    }

    RE::Actor* AnimationPlayerRuntime::ResolveControlledActor() const noexcept
    {
        return Cinema::Focus::FocusResolver::GetSingleton().ControlledActor();
    }

    RE::Actor* AnimationPlayerRuntime::ResolveBoundActor() const noexcept
    {
        if (!actorHandle_) return nullptr;
        auto actorPtr = actorHandle_.get();
        return actorPtr ? actorPtr.get() : nullptr;
    }

    RE::Actor* AnimationPlayerRuntime::ResolvePairActor(std::uint8_t slot) const noexcept
    {
        if (slot >= pairActorHandles_.size() || !pairActorHandles_[slot]) return nullptr;
        auto actorPtr = pairActorHandles_[slot].get();
        return actorPtr ? actorPtr.get() : nullptr;
    }

    RE::Actor* AnimationPlayerRuntime::ResolvePairOwnedActor(std::uint8_t slot) const noexcept
    {
        if (slot >= pairOwnedHandles_.size() || !pairOwnedHandles_[slot]) return nullptr;
        auto actorPtr = pairOwnedHandles_[slot].get();
        return actorPtr ? actorPtr.get() : nullptr;
    }

    RE::hkbCharacter* AnimationPlayerRuntime::ResolveActorCharacter(RE::Actor* actor) const noexcept
    {
        if (!actor) return nullptr;
        RE::BSAnimationGraphManagerPtr manager;
        if (!actor->GetAnimationGraphManager(manager) || !manager) return nullptr;

        // Prefer the graph owning the actor 3D used by the editor, not the active camera graph.
        if(auto* root=actor->Get3D()) {
            for(const auto& graph:manager->graphs) {
                if(graph&&graph->holder==actor&&static_cast<RE::NiAVObject*>(graph->rootNode)==root) return std::addressof(graph->characterInstance);
            }
        }
        const auto active = manager->GetRuntimeData().activeGraph;
        if (active < manager->graphs.size()) {
            const auto& graph = manager->graphs[active];
            if (graph && graph->holder == actor) return std::addressof(graph->characterInstance);
        }
        for (const auto& graph : manager->graphs) {
            if (graph && graph->holder == actor) return std::addressof(graph->characterInstance);
        }
        return nullptr;
    }

    bool AnimationPlayerRuntime::IsProviderParticipant(RE::Actor* actor) const noexcept
    {
        return actor && Cinema::Focus::FocusResolver::GetSingleton().IsSceneActor(actor);
    }

    AnimationAuthorityDecision AnimationPlayerRuntime::AuthorityDecision(RE::Actor* actor) const noexcept
    {
        return DecideAnimationAuthority(actor != nullptr && actor->Get3D() != nullptr, IsProviderParticipant(actor));
    }

    std::string AnimationPlayerRuntime::ActorLabel(RE::Actor* actor)
    {
        if (!actor) return "None";
        const char* name = actor->GetName();
        if (name && *name) return name;
        char buffer[24]{};
        std::snprintf(buffer, sizeof(buffer), "Actor %08X", actor->GetFormID());
        return buffer;
    }

    void AnimationPlayerRuntime::Touch() noexcept
    {
        ++revision_;
    }

    void AnimationPlayerRuntime::Bump(std::string status)
    {
        status_ = std::move(status);
        Touch();
    }

    void AnimationPlayerRuntime::ClearCatalog() noexcept
    {
        // HF5A: browser state is actor/session-local, catalog data is not.
        // Never throw away the process-lifetime FNIS index here.
        CancelPendingPlay("BACK_TO_PACKS");
        catalogView_ = AnimationCatalogView::Packs;
        filter_ = AnimationBrowserFilter::All;
        currentPack_ = kNoPack;
        page_ = 0;
        selectedGlobal_ = -1;
        Touch();
    }

    bool AnimationPlayerRuntime::CatalogReady() const noexcept
    {
        return catalogBuildState_.load(std::memory_order_acquire) == AnimationCatalogBuildState::Ready;
    }

    void AnimationPlayerRuntime::CaptureNativeIdleSeeds() noexcept
    {
        nativeIdleSeeds_.clear();

        auto* data = RE::TESDataHandler::GetSingleton();
        if (!data) {
            spdlog::warn(
                "M1_ANIMATION_PLAYER nativeIdle=CAPTURE_FAILED reason=DATA_HANDLER_UNAVAILABLE");
            return;
        }

        for (auto* idle : data->GetFormArray<RE::TESIdleForm>()) {
            if (!idle || idle->GetFormID() == 0U)
                continue;

            NativeIdleSeed seed{};
            seed.formId = idle->GetFormID();
            if (auto* file = idle->GetFile(0)) {
                const auto filename = file->GetFilename();
                if (!filename.empty())
                    seed.sourcePlugin = std::string(filename);
            }
            if (seed.sourcePlugin.empty())
                seed.sourcePlugin = "Runtime";

            if (const auto* editorId = idle->GetFormEditorID();
                editorId && *editorId) {
                seed.editorId = editorId;
            }
            if (const auto* eventName = idle->animEventName.c_str();
                eventName && *eventName) {
                seed.eventName = eventName;
            }
            if (const auto* fileName = idle->animFileName.c_str();
                fileName && *fileName) {
                seed.fileName = fileName;
            }

            // Parent/collection IDLE records without an authored animation
            // surface are not playable rows.
            if (seed.eventName.empty() && seed.fileName.empty())
                continue;

            if (!seed.editorId.empty()) {
                seed.label = seed.editorId;
            } else if (!seed.eventName.empty()) {
                seed.label = seed.eventName;
            } else {
                char buffer[32]{};
                std::snprintf(
                    buffer,
                    sizeof(buffer),
                    "IDLE %08X",
                    seed.formId);
                seed.label = buffer;
            }

            if (!seed.eventName.empty() &&
                seed.label != seed.eventName) {
                seed.label += "  [" + seed.eventName + "]";
            }

            nativeIdleSeeds_.push_back(std::move(seed));
        }

        std::sort(
            nativeIdleSeeds_.begin(),
            nativeIdleSeeds_.end(),
            [](const NativeIdleSeed& lhs, const NativeIdleSeed& rhs) {
                if (ILess(lhs.sourcePlugin, rhs.sourcePlugin))
                    return true;
                if (ILess(rhs.sourcePlugin, lhs.sourcePlugin))
                    return false;
                return ILess(lhs.label, rhs.label);
            });

        spdlog::info(
            "M1_ANIMATION_PLAYER nativeIdle=CAPTURED forms={} authority=TESDataHandler playback=AIProcess::PlayIdle workerDereferenceTESForm=0",
            nativeIdleSeeds_.size());
    }

    void AnimationPlayerRuntime::WarmCatalogAsync() noexcept
    {
        auto expected = AnimationCatalogBuildState::NotStarted;
        if (!catalogBuildState_.compare_exchange_strong(
                expected,
                AnimationCatalogBuildState::Indexing,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            return;
        }

        indexedLists_.store(0, std::memory_order_release);
        indexedAnimations_.store(0, std::memory_order_release);
        catalogPackCount_.store(0, std::memory_order_release);
        catalogAnimationCount_.store(0, std::memory_order_release);
        pairGroupCount_.store(0, std::memory_order_release);
        pairMemberCount_.store(0, std::memory_order_release);

        // R45P4Y: capture loaded IDLE forms while this call is still on the
        // DataLoaded/main-thread path. The background worker consumes copies.
        CaptureNativeIdleSeeds();

        catalogWorker_ = std::jthread([this]() noexcept { BuildCatalogWorker(); });
        spdlog::info(
            "M1_ANIMATION_PLAYER catalog=ASYNC_START source=TESIDLE_PLUS_FNIS_ANIMLIST_REGISTRY "
            "nativeIdleSeeds={} trigger=DATA_LOADED_OR_FIRST_USE actorIndependent=1 pathEncoding=UTF8_WIDE_SAFE",
            nativeIdleSeeds_.size());
        Touch();
    }

    void AnimationPlayerRuntime::BuildCatalogWorker() noexcept
    {
        try {
            std::vector<AnimationPack> builtPacks;
            OStimRoleRoutes::Index registeredPaths;
            std::unordered_map<std::string, unsigned> sceneRoles;
            // Same role masks keyed by speed family, used only as a fallback so a
            // route registered under one speed alias still resolves its scene role.
            std::unordered_map<std::string, unsigned> sceneRolesFamily;
            // F4c: the animations of scenes with one actor. They kept no role and were dropped below, so Edit anim refused them too.
            std::unordered_set<std::string> soloEvents;
            // Optional offline snapshot. Read only on the catalog worker; no
            // runtime file IO, hashing, or authority changes. Stale hints
            // are advisory, never a playback or edit rejection.
            auto compatibility=CompatibilityAdvisory::Snapshot::Load(
                GameRoot()/"Data"/"SKSE"/"Plugins"/"Cinema"/"AnimationCompatibility.tsv");
            std::array<std::size_t,7> compatibilityCounts{};
            const auto root = GameRoot() / "Data" / "meshes" / "actors";
            std::error_code ec;

            std::unordered_map<std::string, std::size_t> byName;
            std::size_t listFiles = 0;
            std::size_t parsedAnimations = 0;
            std::size_t skippedLines = 0;
            const std::size_t nativeIdleCount = nativeIdleSeeds_.size();

            // R45P4Y: native/plugin TESIdleForm rows live beside FNIS packs but
            // retain a distinct playback authority. This is also the native
            // path that lets Skyrim create/retire any IDLE-authored AnimObject.
            for (const auto& seed : nativeIdleSeeds_) {
                const std::string packName =
                    "IDLE: " + seed.sourcePlugin;
                auto found = byName.find(packName);
                std::size_t packIndex = 0;
                if (found == byName.end()) {
                    packIndex = builtPacks.size();
                    byName.emplace(packName, packIndex);
                    builtPacks.push_back(
                        AnimationPack{
                            packName,
                            GameRoot() / "Data",
                            {} });
                } else {
                    packIndex = found->second;
                }

                AnimationEntry entry{};
                entry.eventName = seed.eventName;
                entry.fileName = seed.fileName;
                entry.label = seed.label;
                entry.nativeIdleFormId = seed.formId;
                entry.sourceLine = 0U;
                entry.pairSlot = 0U;
                builtPacks[packIndex].animations.push_back(
                    std::move(entry));
            }

            std::filesystem::recursive_directory_iterator it(
                root,
                std::filesystem::directory_options::skip_permission_denied,
                ec);
            const std::filesystem::recursive_directory_iterator end{};

            for (; !ec && it != end; it.increment(ec)) {
                if (!it->is_regular_file(ec) || ec) {
                    ec.clear();
                    continue;
                }

                const auto& path = it->path();
                const auto listName = PathUtf8(path.filename());
                const bool attList = IStartsWith(listName, "ATT_") && IEndsWith(listName, "_animlist.txt");
                if (!HasAnimationsDirectory(path) || (!attList && !LooksLikeFnisList(path))) continue;

                const auto packName = PackNameFromList(path);
                std::size_t packIndex = 0;
                if (!attList) {
                    if (packName.empty()) continue;
    
                    ++listFiles;
                    indexedLists_.store(static_cast<std::uint32_t>(listFiles), std::memory_order_release);
    
                    auto found = byName.find(packName);
                    if (found == byName.end()) {
                        packIndex = builtPacks.size();
                        byName.emplace(packName, packIndex);
                        builtPacks.push_back(AnimationPack{ packName, path, {} });
                    } else {
                        packIndex = found->second;
                    }
                }

                std::ifstream input(path);
                if (!input) {
                    spdlog::warn(
                        "M1_ANIMATION_PLAYER fnisList=OPEN_FAILED pack='{}' path='{}'",
                        packName, PathUtf8(path));
                    continue;
                }

                std::string line;
                std::uint32_t lineNo = 0;
                while (std::getline(input, line)) {
                    ++lineNo;
                    if (IsCommentOrHeader(line)) continue;

                    const auto tokens = TokenizeFnisLine(line);
                    if (tokens.size() < 3) {
                        ++skippedLines;
                        continue;
                    }

                    std::size_t hkxIndex = tokens.size();
                    for (std::size_t i = 1; i < tokens.size(); ++i) {
                        if (IEndsWith(tokens[i], ".hkx")) {
                            hkxIndex = i;
                            break;
                        }
                    }
                    if (hkxIndex == tokens.size() || hkxIndex == 0) {
                        ++skippedLines;
                        continue;
                    }

                    const auto eventIndex = hkxIndex - 1;
                    if (eventIndex == 0 || tokens[eventIndex].empty() || tokens[eventIndex][0] == '-') {
                        ++skippedLines;
                        continue;
                    }

                    AnimationEntry entry{};
                    entry.eventName = tokens[eventIndex];
                    entry.fileName = tokens[hkxIndex];
                    // Resolve against the actual list directory and constrain to Data/meshes.
                    auto key=RegisteredClipIdentity::Registry(root.parent_path(),path,entry.fileName);
                    // Root ATT lists for OpenSex declare paths relative to the graph's OpenSex folder.
                    // Only accept a canonical existing 0SA animation. No leaf matching or role inference.
                    if(key.empty() && attList && path.parent_path()==root/"character"/"animations"){
                        const auto file=RegisteredClipIdentity::Fold(entry.fileName);
                        if(file.starts_with(R"(..\..\..\..\0sa\mod\0sex\anim\)") && file.find("..",12)==std::string::npos){
                            const auto list=path.parent_path()/"OpenSex"/path.filename();
                            const auto resolved=RegisteredClipIdentity::Registry(root.parent_path(),list,entry.fileName);
                            std::error_code fileError;
                            if(!resolved.empty() && std::filesystem::is_regular_file(
                                (list.parent_path()/RegisteredClipIdentity::Utf8(entry.fileName)).lexically_normal(),fileError))
                                key=resolved;
                        }
                    }
                    if(!key.empty()){
                        auto [it, added] = registeredPaths.try_emplace(key, OStimRoleRoutes::Route{entry.eventName});
                        if (!added && SpeedFamilyEvent(it->second.event) != SpeedFamilyEvent(entry.eventName))
                            it->second.ambiguous = true;
                    }
                    if (attList) continue;
                    entry.label = entry.eventName;
                    const auto stem = FileStemLabel(entry.fileName);
                    if (!stem.empty() && stem != entry.eventName) {
                        entry.label += "  [" + stem + "]";
                    }
                    entry.sourceLine = lineNo;

                    const auto pairIdentity = EntryPairIdentity(entry.eventName, entry.fileName);
                    entry.pairKey = pairIdentity.key;
                    entry.pairSlot = pairIdentity.slot;
                    const auto compatibilityKey=CompatibilityAdvisory::Key(
                        PathUtf8(path.lexically_relative(GameRoot()/"Data")),entry.fileName);
                    const auto route=compatibility.Find(compatibilityKey);
                    const auto routeIndex=static_cast<std::size_t>(route);
                    ++compatibilityCounts[routeIndex];
                    // Display only review hints. Existing FNIS / TESIdle /
                    // OStim / native Injector routing remains authoritative.
                    entry.label+=CompatibilityAdvisory::hints[routeIndex];

                    builtPacks[packIndex].animations.push_back(std::move(entry));
                    ++parsedAnimations;
                    if ((parsedAnimations & 0x3FU) == 0U) {
                        indexedAnimations_.store(
                            static_cast<std::uint32_t>(parsedAnimations),
                            std::memory_order_release);
                    }
                }
            }

            // F4c: the packs that the OStim and Event presets made. A patch for Pandora registers them and no FNIS list, so the list that
            // stands next to the patch is read here. Without it nothing knew the event of their animations: Edit anim opened an empty
            // timeline in a scene of the own pack. The path is where an FNIS list of the pack would be, for every rule that looks there.
            for (const auto& own : BehaviorPatch::Packs(GameRoot() / "Data")) {
                const auto place = byName.try_emplace(own.name, builtPacks.size());
                if (place.second)
                    builtPacks.push_back(AnimationPack{ own.name, root / "character" / "animations" / own.name /
                        (std::string(kFnisPrefix) + own.name + std::string(kFnisSuffix)), {} });
                std::uint32_t lineNo = 0;
                for (const auto& clip : own.clips) {
                    ++lineNo;
                    const auto key = RegisteredClipIdentity::Native(clip.file);
                    const auto cut = clip.file.find_last_of('\\');
                    if (key.empty() || clip.event.empty() || cut == std::string::npos ||
                        BehaviorPatch::Lower(clip.file.substr(0, cut)) != "animations\\" + BehaviorPatch::Lower(own.name)) {
                        ++skippedLines;
                        continue;
                    }
                    const auto registered = registeredPaths.try_emplace(key, OStimRoleRoutes::Route{ clip.event });
                    if (!registered.second && SpeedFamilyEvent(registered.first->second.event) != SpeedFamilyEvent(clip.event))
                        registered.first->second.ambiguous = true;

                    AnimationEntry entry{};
                    entry.eventName = clip.event;
                    entry.fileName = clip.file.substr(cut + 1U);
                    entry.label = entry.eventName;
                    if (const auto stem = FileStemLabel(entry.fileName); !stem.empty() && stem != entry.eventName)
                        entry.label += "  [" + stem + "]";
                    entry.sourceLine = lineNo;
                    const auto pairIdentity = EntryPairIdentity(entry.eventName, entry.fileName);
                    entry.pairKey = pairIdentity.key;
                    entry.pairSlot = pairIdentity.slot;
                    builtPacks[place.first->second].animations.push_back(std::move(entry));
                    ++parsedAnimations;
                }
                spdlog::info("M1_ANIMATION_PLAYER ownPack=READ pack='{}' animations={}", own.name, own.clips.size());
            }

            if (ec) {
                spdlog::warn(
                    "M1_ANIMATION_PLAYER catalog=ASYNC_SCAN_WARNING root='{}' ec={}",
                    PathUtf8(root), ec.value());
            }

            // OStim scenes are authoritative scene-level metadata. Do not infer
            // OStim actor count/role assignment from FNIS names when the scene
            // JSON is available.
            std::vector<OStimSceneRecord> ostimScenes;
            std::unordered_set<std::string> canonicalMultiEvents;
            std::size_t ostimSceneFiles = 0;
            std::size_t ostimSceneParsed = 0;
            std::size_t ostimSceneDuplicateIds = 0;
            std::size_t ostimPairScenes = 0;
            std::size_t ostimMulti3Plus = 0;
            const auto ostimRoot = GameRoot() / "Data" / "SKSE" / "Plugins" / "OStim" / "scenes";
            std::error_code ostimEc;
            if (std::filesystem::exists(ostimRoot, ostimEc) && !ostimEc) {
                std::vector<std::filesystem::path> scenePaths;
                std::filesystem::recursive_directory_iterator oit(
                    ostimRoot,
                    std::filesystem::directory_options::skip_permission_denied,
                    ostimEc);
                const std::filesystem::recursive_directory_iterator oend{};
                for (; !ostimEc && oit != oend; oit.increment(ostimEc)) {
                    if (!oit->is_regular_file(ostimEc) || ostimEc) {
                        ostimEc.clear();
                        continue;
                    }
                    const auto path = oit->path();
                    if (!IEndsWith(PathUtf8(path.extension()), ".json")) continue;
                    scenePaths.push_back(path);
                }
                std::sort(scenePaths.begin(), scenePaths.end(), [](const auto& lhs, const auto& rhs) {
                    return ILess(PathUtf8(lhs), PathUtf8(rhs));
                });
                ostimSceneFiles = scenePaths.size();

                // OStim scene IDs are filenames without .json and subfolders do
                // not participate in the ID. De-duplicate by that canonical ID
                // so Cinema never exposes duplicate rows for clashing files.
                std::unordered_map<std::string, OStimSceneRecord> scenesById;
                for (const auto& path : scenePaths) {
                    OStimSceneRecord scene{};
                    if (!ParseOStimSceneJson(path, scene)) continue;
                    ++ostimSceneParsed;
                    const auto idKey = LowerString(scene.sceneId);
                    if (scenesById.contains(idKey)) ++ostimSceneDuplicateIds;
                    scenesById[idKey] = std::move(scene);
                }

                ostimScenes.reserve(scenesById.size());
                for (auto& [id, scene] : scenesById) {
                    (void)id;
                    if (scene.actorCount >= 2) {
                        for (std::size_t i = 0; i < scene.actorCount; ++i) {
                            if (!scene.events[i].empty()) {
                                const auto event = LowerString(scene.events[i]);
                                canonicalMultiEvents.insert(event);
                                sceneRoles[event] |= 1U << i;
                                sceneRolesFamily[SpeedFamilyEvent(event)] |= 1U << i;
                            }
                        }
                    }
                    if (scene.actorCount == 1 && !scene.events[0].empty()) {
                        soloEvents.insert(LowerString(scene.events[0]));
                        soloEvents.insert(SpeedFamilyEvent(scene.events[0]));
                    }
                    if (scene.actorCount == 2) ++ostimPairScenes;
                    else if (scene.actorCount >= 3) ++ostimMulti3Plus;
                    ostimScenes.push_back(std::move(scene));
                }
                std::sort(ostimScenes.begin(), ostimScenes.end(), [](const auto& lhs, const auto& rhs) {
                    if (ILess(lhs.modpack, rhs.modpack)) return true;
                    if (ILess(rhs.modpack, lhs.modpack)) return false;
                    return ILess(lhs.sceneId, rhs.sceneId);
                });
            }

            for (auto& pack : builtPacks) {
                std::sort(
                    pack.animations.begin(),
                    pack.animations.end(),
                    [](const AnimationEntry& lhs, const AnimationEntry& rhs) {
                        if (lhs.label == rhs.label) return lhs.sourceLine < rhs.sourceLine;
                        return ILess(lhs.label, rhs.label);
                    });
                pack.animations.erase(
                    std::unique(
                        pack.animations.begin(),
                        pack.animations.end(),
                        [](const AnimationEntry& lhs, const AnimationEntry& rhs) {
                            if (lhs.nativeIdleFormId != 0U ||
                                rhs.nativeIdleFormId != 0U) {
                                return lhs.nativeIdleFormId != 0U &&
                                    lhs.nativeIdleFormId == rhs.nativeIdleFormId;
                            }
                            return lhs.eventName == rhs.eventName &&
                                lhs.fileName == rhs.fileName;
                        }),
                    pack.animations.end());
            }

            builtPacks.erase(
                std::remove_if(
                    builtPacks.begin(),
                    builtPacks.end(),
                    [](const AnimationPack& pack) { return pack.animations.empty(); }),
                builtPacks.end());

            std::sort(
                builtPacks.begin(),
                builtPacks.end(),
                [](const AnimationPack& lhs, const AnimationPack& rhs) {
                    return ILess(lhs.name, rhs.name);
                });

            // Scene-level role classification. A1..A4 members are removed
            // from SOLO whenever at least two authored roles share the same
            // normalized scene key. Exact A1+A2 groups remain PAIR. A3/A4
            // groups are intentionally not misrepresented as SOLO or as 2P.
            std::size_t pairGroups = 0;
            std::size_t pairMembers = 0;
            std::size_t multi3PlusGroups = 0;
            std::size_t multi3PlusMembers = 0;
            std::size_t roleMarkedUnresolvedMembers = 0;
            std::size_t canonicalSuppressedRaw = 0;
            std::size_t finalAnimations = 0;

            for (auto& pack : builtPacks) {
                std::unordered_map<std::string, std::uint8_t> masks;
                for (const auto& entry : pack.animations) {
                    if (entry.pairSlot == 0 || entry.pairKey.empty() || entry.pairSlot > 4) continue;
                    auto& mask = masks[entry.pairKey];
                    mask = static_cast<std::uint8_t>(mask | (1U << (entry.pairSlot - 1U)));
                }

                std::unordered_set<std::string> confirmedPair;
                std::unordered_set<std::string> confirmedMulti;
                for (const auto& [key, mask] : masks) {
                    const auto roleCount = std::popcount(static_cast<unsigned>(mask));
                    if (roleCount < 2) continue;
                    confirmedMulti.insert(key);
                    if (mask == 0x3U) {
                        confirmedPair.insert(key);
                        ++pairGroups;
                    } else {
                        ++multi3PlusGroups;
                    }
                }

                for (auto& entry : pack.animations) {
                    // R45P4Y native IDLE records are independent engine forms.
                    // Never let OStim/FNIS event-name suppression reclassify or
                    // hide them merely because ENAM happens to match.
                    if (entry.nativeIdleFormId != 0U)
                        continue;
                    const bool canonicalOStimMember = canonicalMultiEvents.contains(LowerString(entry.eventName));
                    if (canonicalOStimMember) {
                        ++canonicalSuppressedRaw;
                        // Canonical OStim owns this multi-actor event. Hide the
                        // raw FNIS member from BOTH SOLO and inferred PAIR so
                        // there is one authoritative scene row, not duplicates.
                        entry.pairSlot = 0xFFU;
                        entry.pairKey = "__ostim_canonical_multi__";
                        continue;
                    }

                    if (entry.pairSlot == 0 || entry.pairKey.empty()) continue;
                    if (!confirmedMulti.contains(entry.pairKey)) {
                        // An explicit A1/A2/A3/A4 role marker is multi-actor
                        // evidence even when another role was not present in the
                        // same FNIS list. Never leak such a role into SOLO.
                        ++roleMarkedUnresolvedMembers;
                        entry.pairSlot = 0xFEU;
                        continue;
                    }
                    if (confirmedPair.contains(entry.pairKey)) ++pairMembers;
                    else ++multi3PlusMembers;
                }

                struct PairBuild final
                {
                    std::size_t a1{ kNoPack };
                    std::size_t a2{ kNoPack };
                    std::size_t a3{ kNoPack };
                    bool ambiguous{};
                };
                std::unordered_map<std::string, PairBuild> pairBuild;
                pack.soloRows.clear();
                pack.pairRows.clear();
                pack.allRows.clear();
                pack.pairScenes.clear();

                for (std::size_t i = 0; i < pack.animations.size(); ++i) {
                    const auto& entry = pack.animations[i];
                    if (entry.pairSlot == 0) {
                        BrowserRow row{};
                        row.pair = false;
                        row.itemIndex = i;
                        row.label = entry.label;
                        pack.soloRows.push_back(row);
                        continue;
                    }

                    // 0xFE is an explicit role with an unresolved counterpart;
                    // 0xFF is canonical OStim multi-role suppression. A3/A4
                    // confirmed groups are likewise hidden until a multi-actor
                    // workspace is exposed; none may contaminate SOLO.
                    const auto mask=masks.find(entry.pairKey);
                    if(entry.pairSlot>3||mask==masks.end()||
                       (mask->second!=0x3U&&mask->second!=0x7U))continue;
                    auto& build=pairBuild[entry.pairKey];
                    // Preserve existing pair selection rule. Triple duplicates
                    // cannot silently choose one conflicting role.
                    auto* slot=entry.pairSlot==1?&build.a1:entry.pairSlot==2?&build.a2:&build.a3;
                    if(mask->second==0x7U&&*slot!=kNoPack)build.ambiguous=true;
                    *slot=i;
                }

                for (const auto& [key, build] : pairBuild) {
                    if (build.ambiguous||build.a1==kNoPack||build.a2==kNoPack||
                        (masks.at(key)==0x7U&&build.a3==kNoPack)) continue;
                    const auto& a1 = pack.animations[build.a1];
                    const auto& a2 = pack.animations[build.a2];
                    PairScene scene{};
                    scene.key = key;
                    scene.a1Index = build.a1;
                    scene.a2Index = build.a2;
                    scene.a3Index = build.a3;
                    scene.actorCount=build.a3==kNoPack?2:3;
                    scene.label = PairDisplayLabel(a1.eventName, a2.eventName, a1.fileName, a2.fileName, key);
                    if(scene.actorCount==3)scene.label+=" {TRIPLE}";
                    pack.pairScenes.push_back(std::move(scene));
                }

                std::sort(pack.pairScenes.begin(), pack.pairScenes.end(), [](const PairScene& lhs, const PairScene& rhs) {
                    return ILess(lhs.label, rhs.label);
                });
                for (std::size_t i = 0; i < pack.pairScenes.size(); ++i) {
                    if(pack.pairScenes[i].actorCount<2||pack.pairScenes[i].actorCount>3)continue;
                    BrowserRow row{};
                    row.pair = true;
                    row.itemIndex = i;
                    row.label = pack.pairScenes[i].label;
                    pack.pairRows.push_back(row);
                }
                pack.allRows = pack.soloRows;
                pack.allRows.insert(pack.allRows.end(), pack.pairRows.begin(), pack.pairRows.end());
                std::sort(pack.allRows.begin(), pack.allRows.end(), [](const BrowserRow& lhs, const BrowserRow& rhs) {
                    return ILess(lhs.label, rhs.label);
                });
                finalAnimations += pack.animations.size();
            }

            // Merge canonical 2-actor OStim scenes as their own scene-level
            // packs. This dramatically improves coverage for modern OStim packs
            // and uses actorCount/animationIndex from OStim's own JSON schema.
            std::unordered_map<std::string, std::size_t> ostimPackByName;
            for (const auto& scene : ostimScenes) {
                if (scene.actorCount < 2 || scene.actorCount > 3 ||
                    std::any_of(scene.events.begin(),scene.events.begin()+scene.actorCount,
                        [](const auto& event){return event.empty();})) continue;
                const std::string packName = "OStim: " + scene.modpack;
                std::size_t packIndex{};
                if (const auto found = ostimPackByName.find(packName); found != ostimPackByName.end()) {
                    packIndex = found->second;
                } else {
                    packIndex = builtPacks.size();
                    ostimPackByName.emplace(packName, packIndex);
                    AnimationPack pack{};
                    pack.name = packName;
                    pack.sourcePath = ostimRoot;
                    builtPacks.push_back(std::move(pack));
                }

                auto& pack = builtPacks[packIndex];
                PairScene pair{};
                pair.key = "ostim:" + scene.sceneId;
                pair.actorCount=static_cast<std::uint8_t>(scene.actorCount);
                pair.label = scene.name + (pair.actorCount==3?"  {TRIPLE / OStim}":"  {PAIR / OStim}");
                pair.canonicalOStim = true;
                pair.sceneId = scene.sceneId;
                pair.directEventA1 = scene.events[0];
                pair.directEventA2 = scene.events[1];
                if(pair.actorCount==3){
                    pair.directEventA3=scene.events[2];
                    pair.offsetA3=SceneActorOffset{scene.offsets[2][0],scene.offsets[2][1],
                        scene.offsets[2][2],scene.offsets[2][3]};
                }
                pair.offsetA1 = SceneActorOffset{
                    scene.offsets[0][0], scene.offsets[0][1], scene.offsets[0][2], scene.offsets[0][3]
                };
                pair.offsetA2 = SceneActorOffset{
                    scene.offsets[1][0], scene.offsets[1][1], scene.offsets[1][2], scene.offsets[1][3]
                };
                pack.pairScenes.push_back(std::move(pair));
            }

            for (auto& pack : builtPacks) {
                if (!pack.animations.empty()) continue; // FNIS pack already built above
                std::sort(pack.pairScenes.begin(), pack.pairScenes.end(), [](const PairScene& lhs, const PairScene& rhs) {
                    return ILess(lhs.label, rhs.label);
                });
                pack.pairRows.clear();
                for (std::size_t i = 0; i < pack.pairScenes.size(); ++i) {
                    if(pack.pairScenes[i].actorCount<2||pack.pairScenes[i].actorCount>3)continue;
                    pack.pairRows.push_back(BrowserRow{ true, i, pack.pairScenes[i].label });
                }
                pack.allRows = pack.pairRows;
            }

            builtPacks.erase(
                std::remove_if(
                    builtPacks.begin(),
                    builtPacks.end(),
                    [](const AnimationPack& pack) {
                        // Keep triple-only descriptors in the existing catalog.
                        // Empty playable packs stay excluded for this source stage.
                        return pack.soloRows.empty() && pack.pairRows.empty();
                    }),
                builtPacks.end());

            std::sort(
                builtPacks.begin(),
                builtPacks.end(),
                [](const AnimationPack& lhs, const AnimationPack& rhs) {
                    return ILess(lhs.name, rhs.name);
                });

            pairGroups=0;pairMembers=0;
            std::size_t visibleSoloRows=0;
            for(const auto& pack:builtPacks){
                visibleSoloRows+=pack.soloRows.size();
                for(const auto& row:pack.pairRows){++pairGroups;pairMembers+=pack.pairScenes[row.itemIndex].actorCount;}
            }

            std::size_t f0Erased=0,f0Logged=0;
            for (auto it = registeredPaths.begin(); it != registeredPaths.end();) {
                auto role = sceneRoles.find(LowerString(it->second.event));
                unsigned roles = role != sceneRoles.end() ? role->second : 0U;
                if (!roles) {
                    const auto family = sceneRolesFamily.find(SpeedFamilyEvent(it->second.event));
                    if (family != sceneRolesFamily.end()) roles = family->second;
                }
                // Every role may use the animation of a scene with one actor, as before. The role of a scene with more actors goes first.
                if (!roles && (soloEvents.contains(LowerString(it->second.event)) || soloEvents.contains(SpeedFamilyEvent(it->second.event))))
                    roles = 0xFU;
                if (!roles && !it->second.ambiguous) {
                    // F0 DIAGNOSTIC ONLY: record erase, no logic change.
                    ++f0Erased;
                    if(f0Logged<40&&(it->first.find("0sa")!=std::string::npos||it->first.find("drg_addon")!=std::string::npos||it->first.find("opensex")!=std::string::npos)){++f0Logged;spdlog::warn("CINEMA_ROUTE_ERASED_NO_ROLE key='{}' event='{}'",it->first,it->second.event);}
                    it = registeredPaths.erase(it);
                } else {
                    if (roles) it->second.roles = roles;
                    ++it;
                }
            }
            spdlog::info("CINEMA_ROUTE_ERASE_SUMMARY erasedNoRole={} kept={}",f0Erased,registeredPaths.size());
            OStimRoleRoutes::routes = std::move(registeredPaths);
            spdlog::info("CINEMA_OSTIM_IMPORT registry paths={}", OStimRoleRoutes::routes.size());
            packs_ = std::move(builtPacks);
            nativePackCount_ = packs_.size();
            indexedAnimations_.store(
                static_cast<std::uint32_t>(parsedAnimations),
                std::memory_order_release);
            catalogPackCount_.store(
                static_cast<std::uint32_t>(packs_.size()),
                std::memory_order_release);
            catalogAnimationCount_.store(
                static_cast<std::uint32_t>(finalAnimations),
                std::memory_order_release);
            pairGroupCount_.store(
                static_cast<std::uint32_t>(pairGroups),
                std::memory_order_release);
            pairMemberCount_.store(
                static_cast<std::uint32_t>(pairMembers),
                std::memory_order_release);


            const auto soloOrUnresolved = visibleSoloRows;
            spdlog::info(
                "M1_ANIMATION_PLAYER catalog=ASYNC_READY packs={} animations={} parsed={} nativeIdles={} "
                "fnisLists={} skippedLines={} pairGroups={} pairMembers={} multi3PlusGroups={} "
                "multi3PlusMembers={} roleMarkedUnresolved={} soloOrUnresolved={} ostimSceneFiles={} ostimScenesParsed={} "
                "ostimDuplicateSceneIds={} ostimPairs={} ostimMulti3Plus={} canonicalRawSuppressed={} "
                "source=TESIDLE_PLUS_FNIS_PLUS_OSTIM_SCENE_JSON fnisRoot='{}' ostimRoot='{}' "
                "nativeIdlePlayback=AIProcess::PlayIdle animObjectAuthority=SKYRIM_NATIVE_OR_GENERATED_BEHAVIOR actorIndependent=1 immutableCache=1",
                packs_.size(), finalAnimations, parsedAnimations, nativeIdleCount, listFiles, skippedLines,
                pairGroups, pairMembers, multi3PlusGroups, multi3PlusMembers, roleMarkedUnresolvedMembers, soloOrUnresolved,
                ostimSceneFiles, ostimSceneParsed, ostimSceneDuplicateIds, ostimPairScenes, ostimMulti3Plus, canonicalSuppressedRaw,
                PathUtf8(root), PathUtf8(ostimRoot));
            spdlog::info("CINEMA_COMPATIBILITY snapshot={} uniquePaths={} unknownRows={} fnisCandidateRows={} rigReviewRows={} specialistRows={} xmlReviewRows={} unresolvedRows={} metadataReviewRows={} advisoryOnly=1",
                compatibility.state,compatibility.rows.size(),compatibilityCounts[0],compatibilityCounts[1],
                compatibilityCounts[2],compatibilityCounts[3],compatibilityCounts[4],compatibilityCounts[5],compatibilityCounts[6]);
            catalogBuildState_.store(AnimationCatalogBuildState::Ready, std::memory_order_release);
            Touch();
        } catch (const std::exception& e) {
            catalogBuildState_.store(AnimationCatalogBuildState::Failed, std::memory_order_release);
            spdlog::error(
                "M1_ANIMATION_PLAYER catalog=ASYNC_FAILED exception='{}'",
                e.what());
            Touch();
        } catch (...) {
            catalogBuildState_.store(AnimationCatalogBuildState::Failed, std::memory_order_release);
            spdlog::error(
                "M1_ANIMATION_PLAYER catalog=ASYNC_FAILED exception=UNKNOWN");
            Touch();
        }
    }



    bool AnimationPlayerRuntime::SelectLibraryRow(std::size_t slot) noexcept
    {
        if (!CatalogReady() || !editorOpen_ || providerLocked_ || poseLoadBrowser_ ||
            catalogView_ != AnimationCatalogView::Animations ||
            currentPack_ >= packs_.size() || !packs_[currentPack_].posePackage ||
            slot >= kSlotsPerPage) return false;
        const auto global = static_cast<std::size_t>(page_) + slot;
        const auto* row = AnimationAt(global);
        if (!row || !row->savedPose || row->savedPose->name.Empty()) return false;
        selectedGlobal_ = static_cast<std::int32_t>(global);
        Bump("MANAGE / " + row->savedPose->name.Label());
        spdlog::info("CINEMA_POSE_LIBRARY action=SELECT_FOR_MANAGE package='{}' pose='{}' slot={} result=PASS playback=UNCHANGED",
            row->savedPose->name.package,row->savedPose->name.pose,slot);
        return true;
    }

    PoseLibraryEntry AnimationPlayerRuntime::SelectedLibraryPose() const noexcept
    {
        if (!editorOpen_ || providerLocked_ || poseLoadBrowser_ ||
            catalogView_ != AnimationCatalogView::Animations ||
            currentPack_ >= packs_.size() || !packs_[currentPack_].posePackage ||
            !ValidPoseName({packs_[currentPack_].name,"Pose"}))
            return {};
        const auto* selected = SelectedAnimation();
        return selected && selected->savedPose ? *selected->savedPose : PoseLibraryEntry{};
    }

    std::string AnimationPlayerRuntime::SelectedLibraryPackage() const
    {
        if (!editorOpen_ || providerLocked_ || poseLoadBrowser_ ||
            catalogView_ != AnimationCatalogView::Animations ||
            currentPack_ >= packs_.size() || !packs_[currentPack_].posePackage ||
            !ValidPoseName({packs_[currentPack_].name,"Pose"}))
            return {};
        return packs_[currentPack_].name;
    }

    namespace {
        std::atomic_uint64_t unifiedSavedRevision{1};
        struct UnifiedNativeTicket {
            std::uint64_t token{};
            std::uint32_t pack{},row{},actor{};
            std::string identity;
            bool edit{};
            std::array<std::uint32_t,3> cast{};
            std::uint8_t arity{};
        };
        std::uint64_t unifiedNativeSerial{};
        UnifiedNativeTicket unifiedNativeTicket;
    }
    std::uint64_t AnimationPlayerRuntime::SavedLibraryRevision() const noexcept {
        return unifiedSavedRevision.load(std::memory_order_acquire);
    }
    void AnimationPlayerRuntime::PoseLibraryChanged() noexcept
    {
        unifiedSavedRevision.fetch_add(1,std::memory_order_acq_rel);
        poseLibraryDirty_ = true;
        Touch();
    }

    void AnimationPlayerRuntime::RefreshPoseLibrary() noexcept
    {
        if (!poseLibraryDirty_ || !CatalogReady()) return;
        try {
            std::vector<AnimationPack> library;
            for (auto& entry : ReadPoseLibrary()) {
                if (library.empty() || library.back().name != entry.name.package) {
                    AnimationPack pack{};
                    pack.name = entry.name.package;
                    pack.posePackage = true;
                    library.push_back(std::move(pack));
                }
                auto& pack = library.back();
                AnimationEntry animation{};
                animation.label = entry.name.pose;
                animation.savedPose = std::move(entry);
                const BrowserRow row{false, pack.animations.size(), animation.label};
                pack.animations.push_back(std::move(animation));
                pack.allRows.push_back(row);
                pack.soloRows.push_back(row);
            }
            // Keep empty owned packages visible so Remove/Rename Package
            // remains possible after the final pose has been removed.
            for (const auto& package : ReadPosePackages()) {
                if (std::none_of(library.begin(),library.end(),
                    [&](const AnimationPack& pack){ return pack.name == package; })) {
                    AnimationPack blank{};
                    blank.name = package;
                    blank.posePackage = true;
                    library.push_back(std::move(blank));
                }
            }
            if (currentPack_ != kNoPack && currentPack_ >= nativePackCount_) {
                CancelPendingPlay("POSE_LIBRARY_REFRESH");
                currentPack_ = kNoPack;
                selectedGlobal_ = -1;
                catalogView_ = AnimationCatalogView::Packs;
                page_ = packScrollOffset_ = 0;
            }
            packs_.reserve(nativePackCount_ + library.size());
            packs_.resize(nativePackCount_);
            for (auto& pack : library) packs_.push_back(std::move(pack));
            poseLibraryDirty_ = false;
            spdlog::info("CINEMA_POSE_LIBRARY action=INDEX packages={}", library.size());
            Touch();
        } catch (const std::exception& error) {
            poseLibraryDirty_ = false;
            spdlog::warn("CINEMA_POSE_LIBRARY action=INDEX result=FAIL error={}", error.what());
        }
    }

    void AnimationPlayerRuntime::OpenPoseLoadBrowser() noexcept
    {
        SetEditorOpen(true);
        if (providerLocked_ || !ResolveBoundActor()) return;
        ClearCatalog();
        poseLoadBrowser_ = true;
        RefreshPoseLibrary();
        Bump("CHOOSE A POSE PACKAGE");
    }

    void AnimationPlayerRuntime::ClosePoseLoadBrowser() noexcept
    {
        if (!poseLoadBrowser_) return;
        SetEditorOpen(false);
        ActorPoseRuntime::GetSingleton().SetEditorOpen(true);
    }

    void AnimationPlayerRuntime::ClearPosePlayback() noexcept
    {
        if(!ActorPoseRuntime::GetSingleton().ClearLibraryPose()){
            Bump(ActorPoseRuntime::GetSingleton().Snapshot().status);return;
        }
        if (!libraryPlaying_) return;
        libraryPlaying_ = false;
        runState_ = AnimationPlayerRunState::Idle;
        currentLabel_ = "None";
        Touch();
    }

    bool AnimationPlayerRuntime::CanEditCurrentPose() const noexcept
    {
        if (!editorOpen_ || poseLoadBrowser_ || providerLocked_ ||
            (motionEditRequested_||groupPreviewEditPending_)) return false;
        auto* actor = ResolveControlledActor();
        if (AuthorityDecision(actor) != AnimationAuthorityDecision::Allow) return false;
        const auto id = actor->GetFormID();
        return (id == actorFormId_ && (libraryPlaying_ || ownsGraphEvent_ ||
                    (!ownsGraphEvent_&&!ownsPairGraphEvents_))) ||
            (ownsPairGraphEvents_&&std::find(pairOwnedFormIds_.begin(),pairOwnedFormIds_.end(),id)!=pairOwnedFormIds_.end());
    }

    bool AnimationPlayerRuntime::EditCurrentPose() noexcept
    {
        if (!CanEditCurrentPose()) {
            Bump("PLAY AN ANIMATION ON THE SELECTED ACTOR FIRST");
            return false;
        }
        auto& pose = ActorPoseRuntime::GetSingleton();
        if(ownsPairGraphEvents_){
            const bool resume=runState_==AnimationPlayerRunState::Playing;
            try{
                auto* muse=ResolveControlledActor();
                if(!muse||!pose.CanUnifiedPreview(muse->GetFormID(),pose.GameplayNativeSession())||
                   selectedGlobal_<0||!OwnedPairRoleEventsMatch(static_cast<std::size_t>(selectedGlobal_))){
                    Bump("GROUP EDIT / EXACT PREVIEW OR PRISTINE DRAFT REQUIRED");return false;
                }
                if(runState_!=AnimationPlayerRunState::Paused&&!Pause())return false;
                // The slow native TranslateTo root hold deliberately has a
                // non-zero angular goal. Over a long preview the live yaw can
                // drift away from the staged origin. Refresh the existing
                // owned hold before sampling; never relax transfer admission.
                bool settle=false;
                const auto count=pairOwnedCount_;
                bool placement=pairAlignmentBackup_.valid&&pairAlignmentBackup_.committed&&
                    pairAlignmentBackup_.actorsLocked&&pairAlignmentApplied_&&
                    pairAlignmentBackup_.count==count&&SceneActorsValid(count,true,true);
                for(std::size_t i=0;i<count&&placement;++i){
                    auto* actor=ResolvePairOwnedActor(static_cast<std::uint8_t>(i));
                    const auto sample=ReadPairPath(actor);
                    const auto* record=FindPairPath(sample.id.form);
                    const auto& p=pairAlignmentBackup_.stagedPositions[i];
                    const GroupOriginPolicy::Origin target{p.x,p.y,p.z,pairAlignmentBackup_.stagedYaws[i]};
                    placement=actor&&pairAlignmentBackup_.actors[i].get().get()==actor&&
                        record&&PP::TransferReady(*record,*record,sample)&&target.Valid();
                    if(placement)settle|=!ReadGroupOrigin(actor).Same(target);
                }
                if(placement&&settle){
                    // All roles were checked above. Refresh only a role whose
                    // origin drifted, rather than disturbing the other paths.
                    for(std::size_t i=0;i<count&&placement;++i){
                        auto* actor=ResolvePairOwnedActor(static_cast<std::uint8_t>(i));
                        const auto& p=pairAlignmentBackup_.stagedPositions[i];
                        const auto yaw=pairAlignmentBackup_.stagedYaws[i];
                        if(!ReadGroupOrigin(actor).Same({p.x,p.y,p.z,yaw}))
                            placement=LockPairActorAtPosition(actor,p,yaw,true);
                    }
                    pairAlignmentApplied_=placement;
                    for(std::size_t i=0;i<count&&placement;++i){
                        auto* actor=ResolvePairOwnedActor(static_cast<std::uint8_t>(i));
                        const auto sample=ReadPairPath(actor);
                        const auto* record=FindPairPath(sample.id.form);
                        const auto& p=pairAlignmentBackup_.stagedPositions[i];
                        placement=actor&&pairAlignmentBackup_.actors[i].get().get()==actor&&
                            record&&PP::TransferReady(*record,*record,sample)&&
                            ReadGroupOrigin(actor).Same({p.x,p.y,p.z,pairAlignmentBackup_.stagedYaws[i]});
                    }
                    spdlog::info("CINEMA_GROUP_PREVIEW placementRefresh={} roles={} graphReset=0",
                        placement?"PASS":"FAIL",count);
                }
                if(!placement){
                    if(resume&&pairAlignmentApplied_)(void)Resume();
                    Bump("GROUP EDIT / PREVIEW ROOT HOLD NOT SETTLED");return false;
                }
                std::string reason;
                if(!BeginGroupPreviewCapture(reason)){
                    if(resume)(void)Resume();
                    spdlog::warn("CINEMA_GROUP_PREVIEW admission=REJECTED reason='{}' roles={} graphReset=0",reason,pairOwnedCount_);
                    Bump("GROUP EDIT / "+reason);return false;
                }
                groupPreviewResume_=resume;groupPreviewEditPending_=true;
                Bump("GROUP EDIT / CAPTURING ALL ROLES");return true;
            }catch(...){CancelGroupPreviewCapture();if(resume&&ownsPairGraphEvents_&&runState_==AnimationPlayerRunState::Paused)(void)Resume();Bump("GROUP EDIT / CAPTURE REQUEST FAILED");return false;}
        }
        if(!libraryPlaying_&&!ownsGraphEvent_&&!ownsPairGraphEvents_){
            if(!pose.EditCurrentAnimation()){Bump(pose.Snapshot().status);return false;}
            SetEditorOpen(false);return true;
        }
        if (!libraryPlaying_) {
            // A foreign/multi-rig clip may have an excellent raw Dope Sheet
            // but no trustworthy single-actor bone map. Never pause the
            // animation only to reject Edit a few frames later.
            if (!ownsPairGraphEvents_ && !ownedClipFile_.empty() &&
                motionPreview_ && !motionPreview_->failure.empty()) {
                Bump("HKX PREVIEW ONLY / " + motionPreview_->failure);
                spdlog::warn("CINEMA_MOTION edit=REFUSED_BEFORE_PAUSE actor={:08X} file='{}' reason='{}' playback=UNCHANGED",
                    actorFormId_, ownedClipFile_, motionPreview_->failure);
                return false;
            }
            const bool wasPlaying = runState_ == AnimationPlayerRunState::Playing;
            if (runState_ != AnimationPlayerRunState::Paused && !Pause()) return false;
            if (!ownsPairGraphEvents_ && !ownedClipFile_.empty()) {
                if (auto* actor = ResolveBoundActor(); actor && BeginMotionImport(*actor)) {
                    motionResumeOnFailedEdit_ = wasPlaying;
                    return true;
                }
                if (wasPlaying) (void)Resume();
                return false;
            }
            if (!pose.SetBaseMode(ActorPoseBaseMode::CurrentAnimation)) {
                if (wasPlaying) (void)Resume();
                return false;
            }
        } else {
            pose.SetMotionPlayback(false);
        }
        pose.SetEditorOpen(true);
        if (!pose.Snapshot().editorOpen) return false;
        const bool wasLibrary = std::exchange(libraryPlaying_, false);
        if (wasLibrary) runState_ = AnimationPlayerRunState::Idle;
        SetEditorOpen(false);
        spdlog::info("CINEMA_POSE_LIBRARY action=EDIT actor={:08X} source={}",
            actorFormId_, wasLibrary ? "LIBRARY" : "INSTALLED_ANIMATION");
        return true;
    }

    bool AnimationPlayerRuntime::OpenUnifiedLibraryPose(const PoseLibraryEntry& entry,std::uint32_t actor,bool edit) noexcept
    {
        auto* bound=ResolveBoundActor();
        if(!editorOpen_||providerLocked_||poseLoadBrowser_||!actor||actor!=actorFormId_||!bound||
            AuthorityDecision(bound)!=AnimationAuthorityDecision::Allow)return false;
        return PlayLibraryPose(entry,edit);
    }

    bool AnimationPlayerRuntime::ResolvePairRoleEvents(const PairScene& scene,const AnimationPack& pack,
        std::span<std::string_view> events) const noexcept
    {
        if(scene.actorCount<2||scene.actorCount>3||events.size()!=scene.actorCount)return false;
        if(scene.canonicalOStim){
            const std::array<std::string_view,3> direct{scene.directEventA1,scene.directEventA2,scene.directEventA3};
            std::copy_n(direct.begin(),events.size(),events.begin());
        }else{
            const std::array indices{scene.a1Index,scene.a2Index,scene.a3Index};
            for(std::size_t role=0;role<events.size();++role){
                if(indices[role]>=pack.animations.size())return false;
                events[role]=pack.animations[indices[role]].eventName;
            }
        }
        return std::all_of(events.begin(),events.end(),[](auto e){return !e.empty();});
    }

    bool AnimationPlayerRuntime::OwnedPairRoleEventsMatch(std::size_t global) const noexcept
    {
        const auto* scene=PairAt(global);
        if(!scene||!ownsPairGraphEvents_||currentPack_>=packs_.size()||
           !pairAlignmentBackup_.valid||!pairAlignmentBackup_.committed||
           !pairAlignmentBackup_.actorsLocked||!pairAlignmentApplied_)return false;
        std::array<std::string_view,std::tuple_size_v<decltype(pairOwnedEvents_)>> events{};
        if(scene->actorCount!=pairOwnedCount_||!ResolvePairRoleEvents(*scene,packs_[currentPack_],std::span(events).first(scene->actorCount)))return false;
        for(std::size_t role=0;role<scene->actorCount;++role){
            auto* actor=ResolvePairOwnedActor(static_cast<std::uint8_t>(role));
            auto* assigned=ResolvePairActor(static_cast<std::uint8_t>(role));
            if(!actor||actor!=assigned||!actor->Get3D()||
               actor->GetFormID()!=pairOwnedFormIds_[role]||
               pairOwnedFormIds_[role]!=pairActorFormIds_[role]||
               pairOwnedEvents_[role]!=events[role]||
               AuthorityDecision(actor)!=AnimationAuthorityDecision::Allow)return false;
            for(std::size_t prior=0;prior<role;++prior)
                if(pairOwnedFormIds_[prior]==pairOwnedFormIds_[role])return false;
        }
        return true;
    }

    template<class Scene,class Pack>
    static bool ResolvePreviewRoleSources(const Scene* scene,const Pack& pack,
        const std::array<std::string_view,3>& events,const std::array<std::uint32_t,3>& ids,
        std::vector<GroupPreviewRoleSource>& out,std::string& reason)
    {
        const std::array indices{scene->a1Index,scene->a2Index,scene->a3Index};
        std::vector<GroupPreviewRoleSource> prepared;
        for(std::size_t role=0;role<scene->actorCount;++role){
            GroupPreviewRoleSource row;row.actor=ids[role];row.event=events[role];
            if(scene->canonicalOStim){
                for(const auto& [path,route]:OStimRoleRoutes::routes){
                    if(LowerString(route.event)!=LowerString(row.event)||
                       !(route.roles&(1U<<role)))continue;
                    if(route.ambiguous||!row.path.empty()){
                        reason="AMBIGUOUS ROLE SOURCE";return false;
                    }
                    row.path=GameplayAnimation::Fold(path);
                }
            }else{
                if(indices[role]>=pack.animations.size()){reason="ROLE CATALOG CHANGED";return false;}
                const auto& entry=pack.animations[indices[role]];
                if(!entry.sourceLine||entry.nativeIdleFormId){reason="ROLE NOT REGISTERED";return false;}
                row.path=RegisteredClipIdentity::Registry(GameRoot()/"Data"/"meshes",pack.sourcePath,entry.fileName);
            }
            if(!row.actor||row.path.empty()||!row.path.ends_with(".hkx")){
                reason="EXACT ROLE HKX UNAVAILABLE";return false;
            }
            prepared.push_back(std::move(row));
        }
        out=std::move(prepared);return true;
    }

    bool AnimationPlayerRuntime::ResolveOwnedPreviewSources(std::vector<PreviewRoleSource>& out,
        std::string& reason) const
    {
        out.clear();
        if(selectedGlobal_<0||!CatalogReady()||!OwnedPairRoleEventsMatch(static_cast<std::size_t>(selectedGlobal_))){
            reason="OWNED PREVIEW IDENTITY CHANGED";return false;
        }
        const auto* scene=PairAt(static_cast<std::size_t>(selectedGlobal_));
        if(!scene||scene->actorCount<2||scene->actorCount>3||scene->actorCount>pairOwnedEvents_.size()){
            reason="ROLE COUNT NOT OWNED";return false;
        }
        const auto& pack=packs_[currentPack_];
        std::array<std::string_view,3> events{};
        if(!ResolvePairRoleEvents(*scene,pack,std::span(events).first(scene->actorCount))){
            reason="ROLE EVENTS UNRESOLVED";return false;
        }
        return ResolvePreviewRoleSources(scene,pack,events,pairOwnedFormIds_,out,reason);
    }

    bool AnimationPlayerRuntime::UnifiedNativeSelected(std::uint32_t pack,std::uint32_t row,std::uint32_t actor) const noexcept
    {
        return actor&&actorFormId_==actor&&editorOpen_&&!providerLocked_&&!poseLoadBrowser_&&
            CatalogReady()&&currentPack_==pack&&pack<nativePackCount_&&pack<packs_.size()&&
            catalogView_==AnimationCatalogView::Animations&&filter_==AnimationBrowserFilter::All&&
            row<packs_[pack].allRows.size()&&selectedGlobal_==static_cast<std::int32_t>(row)&&
            pendingPlayGlobal_<0&&pendingPairGlobal_<0&&pendingPairFinalGlobal_<0&&
            (packs_[pack].allRows[row].pair?OwnedPairRoleEventsMatch(row):
                (ownsGraphEvent_&&packs_[pack].allRows[row].itemIndex<packs_[pack].animations.size()&&
                    ([&]{
                        const auto& e=packs_[pack].animations[packs_[pack].allRows[row].itemIndex];
                        return e.nativeIdleFormId?ownedNativeIdleFormId_==e.nativeIdleFormId:
                            ownedNativeIdleFormId_==0U&&ownedEvent_==e.eventName&&ownedClipFile_==e.fileName;
                    })()))&&CanEditCurrentPose();
    }

    std::uint64_t AnimationPlayerRuntime::StageUnifiedNativeAction(std::uint32_t pack,std::uint32_t row,std::uint32_t actor,std::string identity,bool edit)
    {
        if(!actor||actor!=actorFormId_||identity.empty())return 0;
        const auto token=++unifiedNativeSerial;
        unifiedNativeTicket={token,pack,row,actor,std::move(identity),edit,pairActorFormIds_,sceneCastCount_};
        return token;
    }
    bool AnimationPlayerRuntime::ConsumeUnifiedNativeAction(std::uint64_t token,std::uint32_t actor,bool edit) noexcept
    {
        if(!token||unifiedNativeTicket.token!=token)return false;
        auto ticket=std::exchange(unifiedNativeTicket,UnifiedNativeTicket{});
        if(ticket.actor!=actor||ticket.edit!=edit||actor!=actorFormId_||
            !CatalogReady()||ticket.pack>=nativePackCount_||ticket.pack>=packs_.size())return false;
        const auto& pack=packs_[ticket.pack];
        if(pack.posePackage||ticket.row>=pack.allRows.size())return false;
        const auto& row=pack.allRows[ticket.row];
        try{
            std::string identity=row.label;
            if(row.pair&&row.itemIndex<pack.pairScenes.size()){
                const auto& pair=pack.pairScenes[row.itemIndex];identity=pair.key+" / "+pair.sceneId+" / "+row.label;
            }else if(!row.pair&&row.itemIndex<pack.animations.size()){
                const auto& entry=pack.animations[row.itemIndex];identity=entry.eventName+" / "+entry.fileName+" / "+row.label;
            }
            if(identity!=ticket.identity||(row.pair&&(ticket.cast!=pairActorFormIds_||ticket.arity!=sceneCastCount_)))return false;
            auto* controlled=ResolveControlledActor();
            if(!controlled||controlled->GetFormID()!=actor||!editorOpen_||providerLocked_||poseLoadBrowser_||
                AuthorityDecision(controlled)!=AnimationAuthorityDecision::Allow||ActorPoseRuntime::GroupDraftActive())return false;
            if(edit){
                if(!UnifiedNativeSelected(ticket.pack,ticket.row,actor)){
                    Bump("EDIT REJECTED / EXACT PREVIEW IDENTITY CHANGED");return false;
                }
                const bool ok=EditCurrentPose();
                if(ok)ActorPoseRuntime::GetSingleton().ForgetUnifiedPreview();
                return ok;
            }
            auto& pose=ActorPoseRuntime::GetSingleton();
            if(!pose.CanUnifiedPreview(actor,pose.GameplayNativeSession())){
                // Closing an editor retains its draft. Native playback may
                // enter through the existing durable checkpoint transition,
                // never by discarding an active or different-actor draft.
                const auto retained=pose.Snapshot();
                if(retained.editorOpen||retained.actorFormId!=actor||
                    !pose.PrepareAnimationPreview()){
                    Bump("PREVIEW / FINISH CURRENT EDIT FIRST");return false;
                }
            }
            // A pending row is pack-relative. Cancel before changing its indexing authority.
            const bool packChanged=currentPack_!=ticket.pack||filter_!=AnimationBrowserFilter::All||
                catalogView_!=AnimationCatalogView::Animations;
            const bool pendingSoloSwitch=packChanged&&pendingPlayGlobal_>=0&&!row.pair;
            if(packChanged) {
                CancelPendingPlay("UNIFIED_PACK_CHANGED");
                CancelPendingPair("UNIFIED_PACK_CHANGED");
                if(!ownsPairGraphEvents_&&!row.pair&&pairAlignmentBackup_.valid)RestorePairAlignment();
            }
            filter_=AnimationBrowserFilter::All;catalogView_=AnimationCatalogView::Animations;
            currentPack_=ticket.pack;page_=ticket.row;
            for(std::size_t i=0;i<FilteredPackCount();++i)if(FilteredPackIndex(i)==ticket.pack){
                packScrollOffset_=static_cast<std::uint32_t>(i);break;
            }
            bool accepted=false;
            if(pendingSoloSwitch&&!ownsGraphEvent_&&!ownsPairGraphEvents_&&!libraryPlaying_){
                selectedGlobal_=static_cast<std::int32_t>(ticket.row);
                if(AnimationAt(ticket.row)){QueuePendingPlay(ticket.row,kReplacementDelaySeconds,"UNIFIED_PACK_RESET_SETTLE");accepted=true;}
            }else accepted=SelectSlot(0);
            spdlog::info("CINEMA_UNIFIED_AUTOPREVIEW native={} pack={} row={} actor={:08X}",
                accepted?"ACCEPTED":"REJECTED",ticket.pack,ticket.row,actor);
            return accepted;
        }catch(...){return false;}
    }

    bool AnimationPlayerRuntime::PlayLibraryPose(const PoseLibraryEntry& entry, bool edit) noexcept
    {
        auto& pose = ActorPoseRuntime::GetSingleton();
        if (!pose.OpenLibraryPose(entry, edit)) {
            Bump(pose.Snapshot().status);
            return false;
        }
        CancelPendingPlay("POSE_LIBRARY");
        CancelPendingPair("POSE_LIBRARY");
        if (ownsPairGraphEvents_) ReleaseOwnedPair("POSE_LIBRARY");
        else if (pairAlignmentBackup_.valid) RestorePairAlignment();
        if (ownsGraphEvent_) ReleaseOwnedAnimation("USER_NORMAL_IDLE");
        ClearPauseTarget();

        libraryPlaying_ = !edit;
        runState_ = edit ? AnimationPlayerRunState::Idle : AnimationPlayerRunState::Playing;
        currentLabel_ = entry.name.Label();
        if (edit) SetEditorOpen(false);
        Bump(pose.Snapshot().status);
        return true;
    }

    void AnimationPlayerRuntime::RefreshCatalog(RE::Actor* actor) noexcept
    {
        // HF5A compatibility shim: no filesystem work is allowed from open,
        // close, Muse bind, or provider transitions.
        WarmCatalogAsync();

        if (!actor || AuthorityDecision(actor) != AnimationAuthorityDecision::Allow) {
            Touch();
            return;
        }

        const auto state = catalogBuildState_.load(std::memory_order_acquire);
        if (state == AnimationCatalogBuildState::Ready) {
            Bump(
                "ANIMATION CACHE READY: " +
                std::to_string(catalogPackCount_.load(std::memory_order_acquire)) +
                " PACKS / " +
                std::to_string(catalogAnimationCount_.load(std::memory_order_acquire)) +
                " ANIMS");
        } else if (state == AnimationCatalogBuildState::Indexing) {
            Bump(
                "INDEXING FNIS: " +
                std::to_string(indexedLists_.load(std::memory_order_acquire)) +
                " LISTS / " +
                std::to_string(indexedAnimations_.load(std::memory_order_acquire)) +
                " ANIMS");
        } else if (state == AnimationCatalogBuildState::Failed) {
            Bump("FNIS INDEX FAILED");
        }
    }

    bool AnimationPlayerRuntime::BindActor(RE::Actor* actor) noexcept
    {
        if (!actor || !actor->Get3D()) {
            Bump("SELECT SINGLE MUSE ACTOR");
            return false;
        }

        if (actorFormId_ == actor->GetFormID() && actorHandle_) return true;
        CancelPendingPlay("MUSE_CHANGED");
        if (libraryPlaying_) ClearPosePlayback();
        if (ownsGraphEvent_) ReleaseOwnedAnimation("MUSE_CHANGED");

        actorHandle_ = actor->GetHandle();
        actorFormId_ = actor->GetFormID();
        actorLabel_ = ActorLabel(actor);
        providerLocked_ = IsProviderParticipant(actor);
        // A live native scene belongs to its cast, not the newly selected Muse.
        if(!ownsPairGraphEvents_)currentLabel_ = providerLocked_ ? "External Provider" : "None";

        // HF5A: Muse binding never owns catalog lifecycle. Preserve the current
        // pack/animation selection so the same preview can be tried on another
        // Muse without rebuilding or navigating from the top.
        WarmCatalogAsync();
        if (editorOpen_&&!ownsPairGraphEvents_) RefreshCatalog(actor);

        spdlog::info(
            "M1_ANIMATION_PLAYER actor=BOUND form={:08X} name='{}' providerLocked={} "
            "catalogReuse=1 selectionPreserved=1",
            actorFormId_, actorLabel_, providerLocked_ ? 1 : 0);
        Touch();
        return true;
    }

    void AnimationPlayerRuntime::EnsurePairDefaults() noexcept
    {
        if (pairDefaultsSeeded_) return;
        pairDefaultsSeeded_ = true;

        auto* player = RE::PlayerCharacter::GetSingleton();
        if (player && player->Get3D() && !IsProviderParticipant(player)) {
            pairActorHandles_[0] = player->GetHandle();
            pairActorFormIds_[0] = player->GetFormID();
            pairActorLabels_[0] = ActorLabel(player);
        }

        auto* muse = ResolveControlledActor();
        if (muse && muse->Get3D() && !IsProviderParticipant(muse) &&
            (!player || muse->GetFormID() != player->GetFormID())) {
            pairActorHandles_[1] = muse->GetHandle();
            pairActorFormIds_[1] = muse->GetFormID();
            pairActorLabels_[1] = ActorLabel(muse);
        }

        spdlog::info(
            "M1_ANIMATION_PLAYER pairDefaults A1={:08X}:'{}' A2={:08X}:'{}' independentFromMuseAfterSeed=1",
            pairActorFormIds_[0], pairActorLabels_[0], pairActorFormIds_[1], pairActorLabels_[1]);
        Touch();
    }

    AnimationPlayerRuntime::SceneCastSnapshot AnimationPlayerRuntime::SceneCast() const noexcept
    {
        return {pairActorFormIds_,sceneCastCount_};
    }

    std::array<std::uint32_t,3> AnimationPlayerRuntime::OwnedSceneActors() const noexcept
    {
        if(ownsPairGraphEvents_)return pairOwnedFormIds_;
        if(ownsGraphEvent_||libraryPlaying_)return {actorFormId_,0U,0U};
        return {};
    }

    bool AnimationPlayerRuntime::SceneActorsValid(std::size_t count,bool owned,bool graph) const noexcept
    {
        if(count<2||count>3)return false;
        std::array<std::uint32_t,3> ids{};
        for(std::size_t i=0;i<count;++i){
            auto* actor=owned?ResolvePairOwnedActor(static_cast<std::uint8_t>(i)):ResolvePairActor(static_cast<std::uint8_t>(i));
            if(!actor||IsProviderParticipant(actor))return false;
            ids[i]=actor->GetFormID();
            if(!ids[i]||ids[i]!=(owned?pairOwnedFormIds_[i]:pairActorFormIds_[i])||
                (graph&&(!actor->Get3D()||!ResolveActorCharacter(actor))))return false;
            for(std::size_t k=0;k<i;++k)if(ids[k]==ids[i])return false;
        }
        return true;
    }

    bool AnimationPlayerRuntime::SetPairActor(std::uint8_t slot, RE::Actor* actor, const char* source) noexcept
    {
        if (slot >= sceneCastCount_ || slot >= pairActorHandles_.size()) {
            Bump("PAIR ACTOR SLOT INVALID");
            return false;
        }
        if (!actor || !actor->Get3D() || !actor->GetHandle()) {
            Bump(slot == 0 ? "A1 ACTOR UNAVAILABLE" : "A2 ACTOR UNAVAILABLE");
            return false;
        }
        if (IsProviderParticipant(actor)) {
            Bump("PROVIDER PARTICIPANT / PAIR READ ONLY");
            spdlog::info(
                "M1_ANIMATION_PLAYER pairActor=DENIED slot=A{} actor={:08X} reason=EXTERNAL_PROVIDER_PARTICIPANT source={}",
                static_cast<unsigned>(slot + 1U), actor->GetFormID(), source ? source : "UNKNOWN");
            return false;
        }

        for(std::size_t other=0;other<pairActorFormIds_.size();++other)
            if(other!=slot&&pairActorFormIds_[other]==actor->GetFormID()){
                Bump("SCENE ROLES MUST BE DISTINCT ACTORS");return false;
            }

        const bool playIntent = editorOpen_ && selectedGlobal_ >= 0 &&
            PairAt(static_cast<std::size_t>(selectedGlobal_));
        CancelPendingPair("PAIR_ACTOR_CHANGED");
        if (ownsPairGraphEvents_) ReleaseOwnedPair("PAIR_ACTOR_CHANGED");
        if (pairAlignmentBackup_.valid) RestorePairAlignment();
        pairActorHandles_[slot] = actor->GetHandle();
        pairActorFormIds_[slot] = actor->GetFormID();
        pairActorLabels_[slot] = ActorLabel(actor);
        pairDefaultsSeeded_ = true;
        spdlog::info(
            "M1_ANIMATION_PLAYER pairActor=SET slot=A{} actor={:08X} name='{}' source={} independentMuse=1",
            static_cast<unsigned>(slot + 1U), actor->GetFormID(), pairActorLabels_[slot], source ? source : "UNKNOWN");
        Touch();

        if (playIntent && PairActorsReady()) {
            // Only the playback path may acquire the next cast's alignment.
            return PlaySelectedPair();
        }
        Bump("SCENE A"+std::to_string(unsigned(slot)+1)+" SELECTED / READY");
        return true;
    }

    bool AnimationPlayerRuntime::SetPairActorPlayer(std::uint8_t slot) noexcept
    {
        return SetPairActor(slot, RE::PlayerCharacter::GetSingleton(), "PLAYER");
    }

    bool AnimationPlayerRuntime::SetPairActorMuse(std::uint8_t slot) noexcept
    {
        return SetPairActor(slot, ResolveControlledActor(), "MUSE_DEFAULT");
    }

    bool AnimationPlayerRuntime::SetPairActorFormId(std::uint8_t slot, std::uint32_t formId) noexcept
    {
        auto* actor = RE::TESForm::LookupByID<RE::Actor>(formId);
        return SetPairActor(slot, actor, "EXPLICIT_ACTOR");
    }

    bool AnimationPlayerRuntime::SwapPairActors() noexcept
    {
        return SwapSceneRoles(0,1);
    }

    bool AnimationPlayerRuntime::SwapSceneRoles(unsigned a,unsigned b) noexcept
    {
        EnsurePairDefaults();
        if(a>=sceneCastCount_||b>=sceneCastCount_||a==b||
           !pairActorFormIds_[a]||!pairActorFormIds_[b])return false;
        for(auto slot:{a,b}){
            auto* actor=ResolvePairActor(static_cast<std::uint8_t>(slot));
            if(!actor||IsProviderParticipant(actor))return false;
        }
        const bool playIntent=editorOpen_&&selectedGlobal_>=0&&PairAt(static_cast<std::size_t>(selectedGlobal_));
        CancelPendingPair("PAIR_SWAP");
        if(ownsPairGraphEvents_)ReleaseOwnedPair("PAIR_SWAP",false);
        if(pairAlignmentBackup_.valid)RestorePairAlignment();
        std::swap(pairActorHandles_[a],pairActorHandles_[b]);
        std::swap(pairActorFormIds_[a],pairActorFormIds_[b]);
        std::swap(pairActorLabels_[a],pairActorLabels_[b]);
        Touch();
        spdlog::info("M1_ANIMATION_PLAYER pairActor=SWAP roleA={} roleB={} A1={:08X} A2={:08X} A3={:08X}",
            a+1,b+1,pairActorFormIds_[0],pairActorFormIds_[1],pairActorFormIds_[2]);
        if(playIntent&&PairActorsReady())return PlaySelectedPair();
        Bump("SCENE ACTORS SWAPPED / READY");return true;
    }

    bool AnimationPlayerRuntime::PairActorsReady() const noexcept
    {
        return SceneActorsValid(sceneCastCount_,false,false);
    }

    bool AnimationPlayerRuntime::PreparePairActors(const char* reason) noexcept
    {
        if(sceneCastCount_==3){
            if(selectedGlobal_<0)return false;
            return StageTripleAlignment(static_cast<std::size_t>(selectedGlobal_),true);
        }
        auto* a1 = ResolvePairActor(0);
        auto* a2 = ResolvePairActor(1);
        if (!a1 || !a2 || a1->GetFormID() == a2->GetFormID()) return false;
        if (!a1->Get3D() || !a2->Get3D()) return false;
        if (IsProviderParticipant(a1) || IsProviderParticipant(a2)) return false;

        const auto pathReady=[&](RE::Actor* actor){
            bool locked=false;
            if(pairAlignmentBackup_.valid&&pairAlignmentBackup_.actorsLocked)
                for(const auto& handle:pairAlignmentBackup_.actors)
                    if(auto a=handle.get();a&&a.get()==actor)locked=true;
            return PairPathCanTouch(actor,locked);
        };
        if(!pathReady(a1)||!pathReady(a2))return false;
        // Re-preparing the SAME selected participants is not a CUT. Stop any
        // previous root hold so it cannot fight the new ready position, but do
        // not return movement authority to either actor.
        if (pairAlignmentBackup_.valid && pairAlignmentBackup_.actorsLocked) {
            if(!ReleasePairPathBatch(pairAlignmentBackup_.actors,pairAlignmentBackup_.count))return false;
        }
        pairAlignmentBackup_ = {};
        pairAlignmentApplied_ = false;

        const auto p1 = a1->GetPosition();
        const auto p2 = a2->GetPosition();
        const auto angle1 = a1->GetAngle();
        const auto angle2 = a2->GetAngle();
        const float dx = p1.x - p2.x;
        const float dy = p1.y - p2.y;
        const float dz = p1.z - p2.z;
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(distance)) return false;

        pairAlignmentBackup_ = {};
        pairAlignmentBackup_.valid = true;
        // This is a deliberate ready hold, not a failed pre-animation stage.
        // Releasing it keeps the actor at the prepared scene position.
        pairAlignmentBackup_.committed = true;
        pairAlignmentBackup_.crossCellA2 = a1->GetParentCell() != a2->GetParentCell();
        pairAlignmentBackup_.actors[0] = a1->GetHandle();
        pairAlignmentBackup_.actors[1] = a2->GetHandle();
        pairAlignmentBackup_.positions[0] = p1;
        pairAlignmentBackup_.positions[1] = p2;
        pairAlignmentBackup_.angles[0] = angle1;
        pairAlignmentBackup_.angles[1] = angle2;
        pairAlignmentBackup_.stagedPositions[0] = p1;
        pairAlignmentBackup_.stagedPositions[1] = p1;
        pairAlignmentBackup_.stagedYaws[0] = a1->GetAngleZ();
        pairAlignmentBackup_.stagedYaws[1] = a1->GetAngleZ();

        // Pair selection means the participants are on set already. Lock first,
        // bring A2 directly onto A1 (normally the player), then hold both roots.
        SetPairActorLocked(a1, true);
        SetPairActorLocked(a2, true);
        pairAlignmentBackup_.actorsLocked = true;
        a2->MoveTo(a1);
        a2->SetRotationZ(pairAlignmentBackup_.stagedYaws[1]);
        a2->SetPosition(p1, true);
        const bool heldA1 = LockPairActorAtPosition(a1, p1, pairAlignmentBackup_.stagedYaws[0]);
        const bool heldA2 = heldA1&&LockPairActorAtPosition(a2, p1, pairAlignmentBackup_.stagedYaws[1]);
        pairAlignmentApplied_ = heldA1 && heldA2;

        spdlog::info(
            "M1_ANIMATION_PLAYER pairReady=LOCKED A1={:08X} A2={:08X} anchor=A1 "
            "distanceBefore={:.1f} position=({:.2f},{:.2f},{:.2f}) yaw={:.4f} "
            "rootHoldApplied={} reason={}",
            a1->GetFormID(), a2->GetFormID(), distance,
            p1.x, p1.y, p1.z, pairAlignmentBackup_.stagedYaws[0],
            pairAlignmentApplied_ ? 1 : 0, reason ? reason : "UNKNOWN");
        if(!pairAlignmentApplied_){RestorePairAlignment();return false;}
        return true;
    }

    bool AnimationPlayerRuntime::RestorePairReady(const char* reason) noexcept
    {
        // If a stage transition rejected while the previous pair graph is still
        // ours, keep that known-good graph running. A failed S2/S3/... must not
        // turn into either Normal Idle or an actor unlock.
        if (ownsPairGraphEvents_ && pairAlignmentBackup_.valid) {
            pairAlignmentBackup_.committed = true;
            ReapplyStagedPairAlignment();
            if(!pairAlignmentApplied_)return false;
            runState_ = AnimationPlayerRunState::Playing;
            spdlog::info(
                "M1_ANIMATION_PLAYER pairReady=RECOVERED reason={} selectedPairPreserved=1 "
                "currentGraphPreserved=1 actorsUnlocked=0",
                reason ? reason : "UNKNOWN");
            return true;
        }

        if (PreparePairActors(reason)) {
            spdlog::info(
                "M1_ANIMATION_PLAYER pairReady=RECOVERED reason={} selectedPairPreserved=1 "
                "currentGraphPreserved=0 actorsUnlocked=0",
                reason ? reason : "UNKNOWN");
            return true;
        }

        // Only authority loss (missing participant/provider ownership/etc.) may
        // actually end the ready hold here.
        RestorePairAlignment();
        spdlog::warn(
            "M1_ANIMATION_PLAYER pairReady=RELEASED reason={} cause=PAIR_AUTHORITY_UNAVAILABLE",
            reason ? reason : "UNKNOWN");
        return false;
    }

    PairAnimationAuthorityDecision AnimationPlayerRuntime::PairAuthorityDecision(RE::Actor* a1, RE::Actor* a2) const noexcept
    {
        const bool a1Available = a1 && a1->Get3D();
        const bool a2Available = a2 && a2->Get3D();
        const bool distinct = a1 && a2 && a1->GetFormID() != a2->GetFormID();
        const bool providerA1 = IsProviderParticipant(a1);
        const bool providerA2 = IsProviderParticipant(a2);
        const bool graphA1 = a1 && ResolveActorCharacter(a1) != nullptr;
        const bool graphA2 = a2 && ResolveActorCharacter(a2) != nullptr;
        return DecidePairAnimationAuthority(
            a1Available, a2Available, distinct, providerA1, providerA2, graphA1, graphA2);
    }

    void AnimationPlayerRuntime::SetEditorOpen(bool open) noexcept
    {
        if (editorOpen_ == open) return;
        editorOpen_ = open;

        if (open) {
            WarmCatalogAsync();
            RefreshPoseLibrary();
            EnsurePairDefaults();
            auto* actor = ResolveControlledActor();
            if (!BindActor(actor)) return;
            providerLocked_ = IsProviderParticipant(actor);

            const auto catalogState = catalogBuildState_.load(std::memory_order_acquire);
            if (providerLocked_) {
                currentLabel_ = "OStim / External Provider";
                Bump("PROVIDER OWNS ANIMATION / READ ONLY");
            } else if (catalogState == AnimationCatalogBuildState::Ready) {
                Bump(
                    "ANIMATION CACHE READY: " +
                    std::to_string(catalogPackCount_.load(std::memory_order_acquire)) +
                    " PACKS");
            } else if (catalogState == AnimationCatalogBuildState::Indexing) {
                Bump("INDEXING FNIS IN BACKGROUND");
            } else if (catalogState == AnimationCatalogBuildState::Failed) {
                Bump("FNIS INDEX FAILED");
            } else {
                Bump("ANIMATION CATALOG STARTING");
            }
        } else {
            const bool resumeCapture=groupPreviewEditPending_&&groupPreviewResume_;
            CancelGroupPreviewCapture();
            if(resumeCapture&&ownsPairGraphEvents_&&runState_==AnimationPlayerRunState::Paused)(void)Resume();
            CancelMotionImport();
            if (std::exchange(poseLoadBrowser_, false)) ClearCatalog();
            Bump("ANIMATION PLAYER CLOSED");
        }
    }

    void AnimationPlayerRuntime::PagePrevious(std::uint32_t rows) noexcept
    {
        if (!editorOpen_ || providerLocked_) return;
        if (!CatalogReady()) {
            Bump("ANIMATION CATALOG STILL INDEXING");
            return;
        }
        rows = std::clamp<std::uint32_t>(rows, 1U, 12U);
        if (page_ == 0U) {
            Bump(std::string(catalogView_ == AnimationCatalogView::Packs ? "PACK LIST" : "ANIMATION LIST") + " START");
            return;
        }
        page_ = page_ > rows ? page_ - rows : 0U;
        if (catalogView_ == AnimationCatalogView::Packs) packScrollOffset_ = page_;
        Bump(std::string(catalogView_ == AnimationCatalogView::Packs ? "PACK LIST" : "ANIMATION LIST") + " SCROLL UP");
    }

    void AnimationPlayerRuntime::PageNext(std::uint32_t rows) noexcept
    {
        if (!editorOpen_ || providerLocked_) return;
        if (!CatalogReady()) {
            Bump("ANIMATION CATALOG STILL INDEXING");
            return;
        }
        std::size_t count = 0;
        if (catalogView_ == AnimationCatalogView::Packs) {
            count = FilteredPackCount();
        } else if (currentPack_ < packs_.size()) {
            count = RowCount(packs_[currentPack_]);
        }
        if (count == 0) return;
        rows = std::clamp<std::uint32_t>(rows, 1U, 12U);
        // A variable-height UI may show fewer than kSlotsPerPage entries.
        // Let the offset reach the final item so no tail entries become
        // unreachable when WORLD/ACTOR/HEADTRACK are also expanded.
        const auto maxOffset = static_cast<std::uint32_t>(count - 1U);
        if (page_ >= maxOffset) {
            Bump(std::string(catalogView_ == AnimationCatalogView::Packs ? "PACK LIST" : "ANIMATION LIST") + " END");
            return;
        }
        page_ = std::min<std::uint32_t>(maxOffset, page_ + rows);
        if (catalogView_ == AnimationCatalogView::Packs) packScrollOffset_ = page_;
        Bump(std::string(catalogView_ == AnimationCatalogView::Packs ? "PACK LIST" : "ANIMATION LIST") + " SCROLL DOWN");
    }

    void AnimationPlayerRuntime::BackToPacks() noexcept
    {
        if (!editorOpen_ || providerLocked_) return;
        if (!CatalogReady()) {
            Bump("ANIMATION CATALOG STILL INDEXING");
            return;
        }
        if (catalogView_ == AnimationCatalogView::Packs) {
            Bump("ANIMATION PACKS");
            return;
        }
        const bool pairReadyPreserved = pairAlignmentBackup_.valid && pairAlignmentBackup_.actorsLocked;
        CancelPendingPair("BACK_TO_PACKS");
        CancelPendingPlay("BACK_TO_PACKS");
        spdlog::info(
            "M1_ANIMATION_PLAYER browser=BACK_TO_PACKS pairReadyPreserved={}",
            pairReadyPreserved ? 1 : 0);
        catalogView_ = AnimationCatalogView::Packs;
        currentPack_ = kNoPack;
        const auto filteredPacks = FilteredPackCount();
        const auto maxOffset = filteredPacks > 0 ? filteredPacks - 1U : 0U;
        page_ = static_cast<std::uint32_t>(std::min<std::size_t>(packScrollOffset_, maxOffset));
        packScrollOffset_ = page_;
        selectedGlobal_ = -1;
        Bump("PACK LIST");
    }

    void AnimationPlayerRuntime::SetFilter(AnimationBrowserFilter filter) noexcept
    {
        if (!editorOpen_ || providerLocked_ || poseLoadBrowser_) return;
        if (!CatalogReady()) {
            Bump("ANIMATION CATALOG STILL INDEXING");
            return;
        }
        if (filter_ == filter) {
            Bump(filter_ == AnimationBrowserFilter::All ? "FILTER ALL" :
                (filter_ == AnimationBrowserFilter::Solo ? "FILTER SOLO" : "FILTER PAIR"));
            return;
        }

        filter_ = filter;
        page_ = 0;
        packScrollOffset_ = 0;
        selectedGlobal_ = -1;
        const bool pairReadyPreserved = pairAlignmentBackup_.valid && pairAlignmentBackup_.actorsLocked;
        CancelPendingPair("FILTER_CHANGED");
        CancelPendingPlay("FILTER_CHANGED");
        if (catalogView_ == AnimationCatalogView::Animations && currentPack_ < packs_.size() && RowCount(packs_[currentPack_]) == 0) {
            catalogView_ = AnimationCatalogView::Packs;
            currentPack_ = kNoPack;
        }
        const char* label = filter_ == AnimationBrowserFilter::All ? "ALL" :
            (filter_ == AnimationBrowserFilter::Solo ? "SOLO" : "PAIR");
        spdlog::info(
            "M1_ANIMATION_PLAYER browserFilter={} sceneLevel=1 pairCollapsed=1 rawPairMembersHidden=1 pairReadyPreserved={}",
            label, pairReadyPreserved ? 1 : 0);
        Bump(std::string("FILTER ") + label);
    }

    std::size_t AnimationPlayerRuntime::RowCount(const AnimationPack& pack) const noexcept
    {
        switch (filter_) {
        case AnimationBrowserFilter::Solo: return pack.soloRows.size();
        case AnimationBrowserFilter::Pair: return pack.pairRows.size();
        case AnimationBrowserFilter::All:
        default: return pack.allRows.size();
        }
    }

    std::size_t AnimationPlayerRuntime::FilteredPackCount() const noexcept
    {
        return static_cast<std::size_t>(std::count_if(packs_.begin(), packs_.end(), [this](const AnimationPack& pack) {
            return (!poseLoadBrowser_ || pack.posePackage) && (pack.posePackage || RowCount(pack) > 0);
        }));
    }

    std::size_t AnimationPlayerRuntime::FilteredPackIndex(std::size_t visibleIndex) const noexcept
    {
        // Put the user's pose packages first, preserving the native pack order.
        for (std::size_t i = nativePackCount_; i < packs_.size(); ++i) {
            if (RowCount(packs_[i]) == 0 && !packs_[i].posePackage) continue;
            if (visibleIndex-- == 0) return i;
        }
        if (poseLoadBrowser_) return kNoPack;
        for (std::size_t i = 0; i < nativePackCount_; ++i) {
            if (RowCount(packs_[i]) == 0) continue;
            if (visibleIndex-- == 0) return i;
        }
        return kNoPack;
    }

    const AnimationPlayerRuntime::BrowserRow* AnimationPlayerRuntime::RowAt(std::size_t global) const noexcept
    {
        if (catalogView_ != AnimationCatalogView::Animations || currentPack_ >= packs_.size()) return nullptr;
        const auto& pack = packs_[currentPack_];
        const std::vector<BrowserRow>* rows = &pack.allRows;
        if (filter_ == AnimationBrowserFilter::Solo) rows = &pack.soloRows;
        else if (filter_ == AnimationBrowserFilter::Pair) rows = &pack.pairRows;
        return global < rows->size() ? std::addressof((*rows)[global]) : nullptr;
    }

    const AnimationPlayerRuntime::PairScene* AnimationPlayerRuntime::PairAt(std::size_t global) const noexcept
    {
        const auto* row = RowAt(global);
        if (!row || !row->pair || currentPack_ >= packs_.size()) return nullptr;
        const auto& scenes = packs_[currentPack_].pairScenes;
        return row->itemIndex < scenes.size() ? std::addressof(scenes[row->itemIndex]) : nullptr;
    }

    std::int32_t AnimationPlayerRuntime::FindStageOnePairGlobal(std::size_t global) const noexcept
    {
        const auto* desiredPair = PairAt(global);
        if (!desiredPair || desiredPair->canonicalOStim || currentPack_ >= packs_.size()) return -1;

        const auto desiredStage = DetectPairStageIdentity(desiredPair->key);
        if (!desiredStage.staged || desiredStage.stage <= 1U) {
            return static_cast<std::int32_t>(global);
        }

        const auto& pack = packs_[currentPack_];
        std::size_t stageOneScene = kNoPack;
        for (std::size_t sceneIndex = 0; sceneIndex < pack.pairScenes.size(); ++sceneIndex) {
            const auto& candidate = pack.pairScenes[sceneIndex];
            if (candidate.canonicalOStim||candidate.actorCount!=desiredPair->actorCount) continue;
            const auto candidateStage = DetectPairStageIdentity(candidate.key);
            if (!candidateStage.staged || candidateStage.stage != 1U) continue;
            if (candidateStage.family == desiredStage.family) {
                stageOneScene = sceneIndex;
                break;
            }
        }
        if (stageOneScene == kNoPack) return -1;

        const std::vector<BrowserRow>* rows = &pack.allRows;
        if (filter_ == AnimationBrowserFilter::Solo) rows = &pack.soloRows;
        else if (filter_ == AnimationBrowserFilter::Pair) rows = &pack.pairRows;

        for (std::size_t rowIndex = 0; rowIndex < rows->size(); ++rowIndex) {
            const auto& row = (*rows)[rowIndex];
            if (row.pair && row.itemIndex == stageOneScene) {
                return static_cast<std::int32_t>(rowIndex);
            }
        }
        return -1;
    }

    bool AnimationPlayerRuntime::OwnedPairMatchesStageFamily(std::size_t global) const noexcept
    {
        if (!ownsPairGraphEvents_ || pairOwnedStageFamily_.empty()) return false;
        const auto* pair = PairAt(global);
        if (!pair || pair->canonicalOStim||pair->actorCount!=pairOwnedCount_) return false;
        const auto desiredStage = DetectPairStageIdentity(pair->key);
        return desiredStage.staged && desiredStage.family == pairOwnedStageFamily_;
    }

    bool AnimationPlayerRuntime::SelectSlot(std::size_t slot) noexcept
    {
        if (!CatalogReady()) {
            Bump("ANIMATION CATALOG STILL INDEXING");
            return false;
        }
        if (!editorOpen_ || providerLocked_ || slot >= kSlotsPerPage) {
            Bump(providerLocked_ ? "PROVIDER OWNS ANIMATION / READ ONLY" : "ANIMATION SLOT UNAVAILABLE");
            return false;
        }

        const auto global = static_cast<std::size_t>(page_) + slot;
        if (catalogView_ == AnimationCatalogView::Packs) {
            const auto actualPack = FilteredPackIndex(global);
            if (actualPack == kNoPack || actualPack >= packs_.size()) {
                Bump("PACK SLOT UNAVAILABLE");
                return false;
            }
            const bool pairReadyPreserved = pairAlignmentBackup_.valid && pairAlignmentBackup_.actorsLocked;
            CancelPendingPair("OPEN_DIFFERENT_PACK");
            CancelPendingPlay("OPEN_DIFFERENT_PACK");
            spdlog::info(
                "M1_ANIMATION_PLAYER browser=OPEN_PACK pack='{}' pairReadyPreserved={}",
                packs_[actualPack].name, pairReadyPreserved ? 1 : 0);
            packScrollOffset_ = page_;
            currentPack_ = actualPack;
            catalogView_ = AnimationCatalogView::Animations;
            page_ = 0;
            selectedGlobal_ = -1;
            Bump("PACK OPEN: " + packs_[currentPack_].name + " / " + std::to_string(RowCount(packs_[currentPack_])) + " SCENES");
            return true;
        }

        const auto* row = RowAt(global);
        if (!row) {
            Bump("ANIMATION SLOT UNAVAILABLE");
            return false;
        }
        selectedGlobal_ = static_cast<std::int32_t>(global);
        Bump("PREVIEW " + row->label);

        if (row->pair) {
            CancelPendingPlay("PAIR_SCENE_SELECTED");
            const auto* pair = PairAt(global);
            if(pair)sceneCastCount_=pair->actorCount;
            EnsurePairDefaults();
            const bool ready = PairActorsReady();
            spdlog::info(
                "M1_ANIMATION_PLAYER rowClick=PAIR_SELECT slot={} global={} pack='{}' pairKey='{}' A1={:08X} A2={:08X} ready={} action={}",
                slot, global, currentPack_ < packs_.size() ? packs_[currentPack_].name : "",
                pair ? pair->key : "", pairActorFormIds_[0], pairActorFormIds_[1],
                ready ? 1 : 0, ready ? "AUTOPLAY_PAIR" : "WAIT_FOR_PAIR_ACTOR");
            if (!ready) {
                Bump("SCENE SELECTED / ASSIGN ALL ROLES");
                return true;
            }
            return PlaySelectedPair();
        }

        if (poseLoadBrowser_) {
            const auto* animation = SelectedAnimation();
            return animation && animation->savedPose && PlayLibraryPose(*animation->savedPose, true);
        }

        // HF7A media-player workflow: an animation row is the play action.
        // Selecting another row safely releases only Cinema-owned authority,
        // starts the new event unpaused, and falls back to Normal Idle if Skyrim
        // rejects the replacement event.
        const bool accepted = PlaySelected();
        const char* result = runState_ == AnimationPlayerRunState::Playing ? "PLAYING" :
            (pendingPlayGlobal_ >= 0 ? "QUEUED_ONE_CLICK" : "NORMAL_IDLE_OR_REJECTED");
        spdlog::info(
            "M1_ANIMATION_PLAYER rowClick=AUTOPREVIEW slot={} global={} result={} runState={} providerParticipant=0",
            slot, global, result,
            runState_ == AnimationPlayerRunState::Playing ? "PLAYING" :
                (runState_ == AnimationPlayerRunState::Paused ? "PAUSED" : "IDLE"));
        return accepted;
    }

    const AnimationPlayerRuntime::AnimationEntry* AnimationPlayerRuntime::SelectedAnimation() const noexcept
    {
        if (catalogView_ != AnimationCatalogView::Animations || selectedGlobal_ < 0) return nullptr;
        return AnimationAt(static_cast<std::size_t>(selectedGlobal_));
    }

    const AnimationPlayerRuntime::AnimationEntry* AnimationPlayerRuntime::AnimationAt(std::size_t global) const noexcept
    {
        const auto* row = RowAt(global);
        if (!row || row->pair || currentPack_ >= packs_.size()) return nullptr;
        const auto& animations = packs_[currentPack_].animations;
        return row->itemIndex < animations.size() ? std::addressof(animations[row->itemIndex]) : nullptr;
    }

    void AnimationPlayerRuntime::QueuePendingPlay(std::size_t global, float delaySeconds, const char* reason) noexcept
    {
        if (!AnimationAt(global)) {
            CancelPendingPlay("INVALID_ENTRY");
            return;
        }
        pendingPlayGlobal_ = static_cast<std::int32_t>(global);
        pendingPlayDelaySeconds_ = std::max(0.0F, delaySeconds);
        pendingPlayAttempts_ = 0;
        runState_ = AnimationPlayerRunState::Idle;
        ClearPauseTarget();
        Bump("SWITCHING ANIMATION...");
        spdlog::info(
            "M1_ANIMATION_PLAYER pendingPlay=QUEUED global={} delay={:.2f} reason={} oneClick=1",
            global, pendingPlayDelaySeconds_, reason ? reason : "UNKNOWN");
    }

    void AnimationPlayerRuntime::CancelPendingPlay(const char* reason) noexcept
    {
        if (pendingPlayGlobal_ >= 0) {
            spdlog::info(
                "M1_ANIMATION_PLAYER pendingPlay=CANCELLED global={} attempts={} reason={}",
                pendingPlayGlobal_, pendingPlayAttempts_, reason ? reason : "UNKNOWN");
        }
        pendingPlayGlobal_ = -1;
        pendingPlayDelaySeconds_ = 0.0F;
        pendingPlayAttempts_ = 0;
    }

    bool AnimationPlayerRuntime::DispatchAnimation(std::size_t global, RE::Actor* actor, const char* source) noexcept
    {
        const auto* entry = AnimationAt(global);
        if (!actor || !entry || currentPack_ >= packs_.size()) return false;

        std::optional<NativePoseInjectorRoute::Route> injector;
        if(entry->savedPose){
            try{
                auto probe=NativePoseInjectorRoute::InspectLibrary(*entry->savedPose);
                injector=std::move(probe.route);
                spdlog::info("CINEMA_NATIVE_HKX route={} stage=DISPATCH detail='{}'",
                    injector?"VERIFIED":"REJECTED",probe.detail);
            }catch(const std::exception& e){spdlog::warn("CINEMA_NATIVE_HKX route=FAILED error='{}'",e.what());return false;}
            if(!injector)return false;
        }
        const auto* preActorState = actor->AsActorState();
        const auto preWeaponState = preActorState
            ? preActorState->GetWeaponState()
            : RE::WEAPON_STATE::kSheathed;
        const bool captureWeaponBaseline = !weaponBaselineCaptured_;

        const bool nativeIdle = !injector && entry->nativeIdleFormId != 0U;
        bool accepted = false;
        const char* playbackSurface = "NotifyAnimationGraph";

        if(injector){
            playbackSurface="AnimationInjector";
            accepted=actor->NotifyAnimationGraph(RE::BSFixedString(injector->event));
            spdlog::info("CINEMA_NATIVE_HKX dispatch={} actor={:08X} event='{}' path='{}' source=INJECTOR",
                accepted?"ACCEPTED":"REJECTED",actor->GetFormID(),injector->event,injector->path);
        }else if (nativeIdle) {
            playbackSurface = "AIProcess::PlayIdle";
            auto* idle = RE::TESForm::LookupByID<RE::TESIdleForm>(
                entry->nativeIdleFormId);
            auto* process =
                actor->GetActorRuntimeData().currentProcess;
            if (idle && process) {
                // Native IDLE playback deliberately goes through Skyrim's
                // AIProcess surface rather than synthesizing ENAM. That keeps
                // conditions, behavior selection, and TESObjectANIO/AnimObject
                // lifecycle under the engine that authored them.
                accepted =
                    process->PlayIdle(actor, idle, nullptr);
            }
        } else {
            const RE::BSFixedString eventName(
                entry->eventName.c_str());
            accepted = actor->NotifyAnimationGraph(eventName);
        }

        if (!accepted) {
            spdlog::warn(
                "M1_ANIMATION_PLAYER command=PLAY result=REJECTED actor={:08X} pack='{}' event='{}' file='{}' nativeIdleForm={:08X} surface={} source={}",
                actor->GetFormID(),
                packs_[currentPack_].name,
                entry->eventName,
                entry->fileName,
                entry->nativeIdleFormId,
                playbackSurface,
                source ? source : "UNKNOWN");
            return false;
        }

        ownsGraphEvent_ = true;
        ownedNativeIdleFormId_ = entry->nativeIdleFormId;
        ownedClipFile_ = injector?injector->path:entry->fileName;
        ownedEvent_ = injector?injector->event:
            nativeIdle
                ? ("IDLEFORM:" +
                   std::to_string(entry->nativeIdleFormId))
                : entry->eventName;
        if (captureWeaponBaseline) {
            weaponBaselineCaptured_ = true;
            weaponBaselineState_ = preWeaponState;
            spdlog::info(
                "M1_ANIMATION_PLAYER weaponBaseline=CAPTURED actor={:08X} state={} drawnBranch={} source={}",
                actor->GetFormID(),
                static_cast<unsigned>(weaponBaselineState_),
                IsDrawnWeaponBranch(weaponBaselineState_) ? 1 : 0,
                source ? source : "FNIS_ANIMLIST_REGISTRY");
        }
        selectedGlobal_ = static_cast<std::int32_t>(global);
        runState_ = AnimationPlayerRunState::Playing;
        currentLabel_ = SelectedLabel();
        ClearPauseTarget();
        TrackMotionPlayback(*actor, (nativeIdle||injector) ? std::string_view{} : packs_[currentPack_].name);
        spdlog::info(
            "M1_ANIMATION_PLAYER authority=ACQUIRED actor={:08X} pack='{}' event='{}' file='{}' nativeIdleForm={:08X} surface={} source={} providerParticipant=0 animObjectAuthority={}",
            actor->GetFormID(),
            packs_[currentPack_].name,
            entry->eventName,
            entry->fileName,
            entry->nativeIdleFormId,
            playbackSurface,
            source ? source
                   : (nativeIdle
                          ? "TESIDLE_FORM_REGISTRY"
                          : "FNIS_ANIMLIST_REGISTRY"),
            nativeIdle
                ? "SKYRIM_NATIVE_IDLE"
                : "GENERATED_BEHAVIOR_EVENT");
        ActorControlRuntime::GetSingleton().ArmHeadtrackDiagnostic("ANIMATION_DISPATCH");
        Bump("ANIMATION PLAYING");
        return true;
    }

    bool AnimationPlayerRuntime::StagePairAlignment(std::size_t global, RE::Actor* a1, RE::Actor* a2) noexcept
    {
        if(const auto* scene=PairAt(global);scene&&scene->actorCount==3)
            return StageTripleAlignment(global,false);
        if (!a1 || !a2 || a1 == a2) return false;

        const auto* pair = PairAt(global);
        if (!pair) return false;
        const auto pathReady=[&](RE::Actor* actor){
            bool locked=false;
            if(pairAlignmentBackup_.valid&&pairAlignmentBackup_.actorsLocked)
                for(const auto& handle:pairAlignmentBackup_.actors)
                    if(auto a=handle.get();a&&a.get()==actor)locked=true;
            return PairPathCanTouch(actor,locked);
        };
        if(!pathReady(a1)||!pathReady(a2))return false;
        const bool liveStageAdvance = OwnedPairMatchesStageFamily(global);
        const bool sameOwnedParticipantSet = ownsPairGraphEvents_ &&
            ((pairOwnedFormIds_[0] == a1->GetFormID() && pairOwnedFormIds_[1] == a2->GetFormID()) ||
             (pairOwnedFormIds_[0] == a2->GetFormID() && pairOwnedFormIds_[1] == a1->GetFormID()));
        const bool pairAlreadyReadyHeld = pairAlignmentBackup_.valid && pairAlignmentBackup_.actorsLocked;
        const bool livePairSwitch = liveStageAdvance || sameOwnedParticipantSet || pairAlreadyReadyHeld;

        // Once a selected pair is already live, changing animation is not a new
        // actor entry. Keep the current hold alive until the new authored hold is
        // re-applied; repeatedly stopping the hold + MoveTo on every row change
        // rebuilds actor graph state and is what made repeated switching freeze.
        if (!livePairSwitch && pairAlignmentBackup_.valid && pairAlignmentBackup_.actorsLocked) {
            if(!ReleasePairPathBatch(pairAlignmentBackup_.actors,pairAlignmentBackup_.count))return false;
        }
        pairAlignmentBackup_ = {};
        pairAlignmentApplied_ = false;

        const auto p1 = a1->GetPosition();
        const auto p2 = a2->GetPosition();
        const auto angle1 = a1->GetAngle();
        const auto angle2 = a2->GetAngle();
        const float dx = p1.x - p2.x;
        const float dy = p1.y - p2.y;
        const float dz = p1.z - p2.z;
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(distance)) return false;

        pairAlignmentBackup_.valid = true;
        pairAlignmentBackup_.committed = false;
        pairAlignmentBackup_.crossCellA2 = a1->GetParentCell() != a2->GetParentCell();
        pairAlignmentBackup_.actors[0] = a1->GetHandle();
        pairAlignmentBackup_.actors[1] = a2->GetHandle();
        pairAlignmentBackup_.positions[0] = p1;
        pairAlignmentBackup_.positions[1] = p2;
        pairAlignmentBackup_.angles[0] = angle1;
        pairAlignmentBackup_.angles[1] = angle2;

        RE::NiPoint3 targetA1 = p1;
        RE::NiPoint3 targetA2 = p1;
        float targetYawA1 = a1->GetAngleZ();
        float targetYawA2 = targetYawA1;

        if (pair->canonicalOStim) {
            constexpr float kPi = 3.14159265358979323846F;
            const auto degToRad = [](float degrees) noexcept {
                return degrees * (kPi / 180.0F);
            };

            // Same center+offset transform used by OStimNG Thread::alignActor().
            // A1 defines the scene center, then BOTH roots are placed from that
            // common center. Keeping A1 as a free root is what allowed the pair
            // to separate after graph dispatch.
            const float centerYaw = targetYawA1 - degToRad(pair->offsetA1.rDegrees);
            const float sinYaw = std::sin(centerYaw);
            const float cosYaw = std::cos(centerYaw);

            const float a1WorldX = cosYaw * pair->offsetA1.x + sinYaw * pair->offsetA1.y;
            const float a1WorldY = -sinYaw * pair->offsetA1.x + cosYaw * pair->offsetA1.y;
            const RE::NiPoint3 center{
                p1.x - a1WorldX,
                p1.y - a1WorldY,
                p1.z - pair->offsetA1.z
            };

            targetA1.x = center.x + cosYaw * pair->offsetA1.x + sinYaw * pair->offsetA1.y;
            targetA1.y = center.y - sinYaw * pair->offsetA1.x + cosYaw * pair->offsetA1.y;
            targetA1.z = center.z + pair->offsetA1.z;
            targetYawA1 = centerYaw + degToRad(pair->offsetA1.rDegrees);

            targetA2.x = center.x + cosYaw * pair->offsetA2.x + sinYaw * pair->offsetA2.y;
            targetA2.y = center.y - sinYaw * pair->offsetA2.x + cosYaw * pair->offsetA2.y;
            targetA2.z = center.z + pair->offsetA2.z;
            targetYawA2 = centerYaw + degToRad(pair->offsetA2.rDegrees);
        }

        if (!std::isfinite(targetA1.x) || !std::isfinite(targetA1.y) || !std::isfinite(targetA1.z) ||
            !std::isfinite(targetA2.x) || !std::isfinite(targetA2.y) || !std::isfinite(targetA2.z) ||
            !std::isfinite(targetYawA1) || !std::isfinite(targetYawA2)) {
            pairAlignmentBackup_ = {};
            return false;
        }

        pairAlignmentBackup_.stagedPositions[0] = targetA1;
        pairAlignmentBackup_.stagedPositions[1] = targetA2;
        pairAlignmentBackup_.stagedYaws[0] = targetYawA1;
        pairAlignmentBackup_.stagedYaws[1] = targetYawA2;

        // OStimNG locks participants for the lifetime of the scene. Do that
        // BEFORE relocation so neither actor can walk/root-motion away while
        // the pair graph and 3D settle.
        SetPairActorLocked(a1, true);
        SetPairActorLocked(a2, true);
        pairAlignmentBackup_.actorsLocked = true;

        // MoveTo is only for bringing a not-yet-live participant onto the set.
        // Once these same two actors are already the active pair, a scene change
        // must stay inside that live pair instead of rebuilding actor/graph state.
        if (!livePairSwitch) {
            a2->MoveTo(a1);
        }

        spdlog::info(
            "M1_ANIMATION_PLAYER pairAlign=STAGED strategy=OSTIM_LOCK_TELEPORT_ALIGN_DISPATCH "
            "A1={:08X} A2={:08X} crossCell={} distanceBefore={:.1f} "
            "targetA1=({:.2f},{:.2f},{:.2f}) yawA1={:.4f} "
            "targetA2=({:.2f},{:.2f},{:.2f}) yawA2={:.4f} canonicalOStim={} sceneId='{}' "
            "actorsLocked=1 relocation={} teleportSettleFrames={} teleportSettleSeconds={:.2f}",
            a1->GetFormID(), a2->GetFormID(), pairAlignmentBackup_.crossCellA2 ? 1 : 0,
            distance,
            targetA1.x, targetA1.y, targetA1.z, targetYawA1,
            targetA2.x, targetA2.y, targetA2.z, targetYawA2,
            pair->canonicalOStim ? 1 : 0, pair->sceneId,
            liveStageAdvance ? "SKIP_MOVE_TO_STAGE_ADVANCE" :
                (sameOwnedParticipantSet ? "SKIP_MOVE_TO_LIVE_PAIR_SWITCH" :
                    (pairAlreadyReadyHeld ? "SKIP_MOVE_TO_PAIR_ALREADY_READY" : "MOVE_TO_SCENE_ENTRY")),
            kPairStageSettleFrames, kPairStageSettleSeconds);
        return true;
    }

    bool AnimationPlayerRuntime::StageTripleAlignment(std::size_t global,bool readyOnly) noexcept
    {
        const auto* scene=PairAt(global);
        if(!scene||scene->actorCount!=3||!SceneActorsValid(3,false,false))return false;
        std::array<RE::Actor*,3> actors{};
        for(std::size_t i=0;i<actors.size();++i)actors[i]=ResolvePairActor(static_cast<std::uint8_t>(i));
        // Exact rollback does not invent a cross-cell destination. Triple
        // requires loaded cast in the same cell before acquiring any hold.
        for(auto* a:actors)if(!a||!a->Get3D()||a->GetParentCell()!=actors[0]->GetParentCell())return false;
        for(auto* actor:actors){
            bool locked=false;
            if(pairAlignmentBackup_.valid&&pairAlignmentBackup_.actorsLocked)
                for(const auto& handle:pairAlignmentBackup_.actors)
                    if(auto a=handle.get();a&&a.get()==actor)locked=true;
            if(!PairPathCanTouch(actor,locked))return false;
        }
        PairAlignmentBackup next{};
        next.count=3;next.valid=true;next.committed=readyOnly;
        const auto anchor=actors[0]->GetPosition();
        const auto yaw=actors[0]->GetAngleZ();
        constexpr float radians=3.14159265358979323846F/180.0F;
        const std::array offsets{scene->offsetA1,scene->offsetA2,scene->offsetA3};
        const float centerYaw=yaw-(scene->canonicalOStim&&!readyOnly?offsets[0].rDegrees*radians:0.0F);
        const float sn=std::sin(centerYaw),cs=std::cos(centerYaw);
        const auto center=scene->canonicalOStim&&!readyOnly?
            RE::NiPoint3{anchor.x-cs*offsets[0].x-sn*offsets[0].y,
                anchor.y+sn*offsets[0].x-cs*offsets[0].y,anchor.z-offsets[0].z}:anchor;
        for(std::size_t i=0;i<actors.size();++i){
            auto* a=actors[i];next.actors[i]=a->GetHandle();
            next.positions[i]=a->GetPosition();next.angles[i]=a->GetAngle();
            const auto& o=offsets[i];
            next.stagedPositions[i]=scene->canonicalOStim&&!readyOnly?
                RE::NiPoint3{center.x+cs*o.x+sn*o.y,center.y-sn*o.x+cs*o.y,center.z+o.z}:anchor;
            next.stagedYaws[i]=scene->canonicalOStim&&!readyOnly?centerYaw+o.rDegrees*radians:yaw;
            const auto& t=next.stagedPositions[i];
            if(!next.actors[i]||!std::isfinite(t.x)||!std::isfinite(t.y)||!std::isfinite(t.z)||
               !std::isfinite(next.stagedYaws[i]))return false;
        }
        if(pairAlignmentBackup_.valid&&pairAlignmentBackup_.actorsLocked){
            if(!ReleasePairPathBatch(pairAlignmentBackup_.actors,pairAlignmentBackup_.count))return false;
        }
        pairAlignmentBackup_=next;pairAlignmentApplied_=false;
        for(auto* actor:actors)SetPairActorLocked(actor,true);
        pairAlignmentBackup_.actorsLocked=true;
        if(readyOnly){
            ReapplyStagedPairAlignment();
            if(!pairAlignmentApplied_){RestorePairAlignment();return false;}
        }
        spdlog::info("M1_ANIMATION_PLAYER tripleAlign=STAGED roles=3 ready={} A1={:08X} A2={:08X} A3={:08X}",
            readyOnly,actors[0]->GetFormID(),actors[1]->GetFormID(),actors[2]->GetFormID());
        return true;
    }

    void AnimationPlayerRuntime::ReapplyStagedPairAlignment() noexcept
    {
        if (!pairAlignmentBackup_.valid) return;

        for(std::uint8_t slot=0;slot<pairAlignmentBackup_.count;++slot){
            const auto actor=pairAlignmentBackup_.actors[slot].get();
            if(!PairPathCanTouch(actor.get(),true)){pairAlignmentApplied_=false;return;}
        }
        bool applied = true;
        for (std::uint8_t slot = 0; slot < pairAlignmentBackup_.count&&applied; ++slot) {
            auto actorPtr = pairAlignmentBackup_.actors[slot] ?
                pairAlignmentBackup_.actors[slot].get() : RE::NiPointer<RE::Actor>{};
            auto* actor = actorPtr ? actorPtr.get() : nullptr;
            applied &= LockPairActorAtPosition(
                actor,
                pairAlignmentBackup_.stagedPositions[slot],
                pairAlignmentBackup_.stagedYaws[slot]);
        }
        pairAlignmentApplied_ = applied;
    }

    void AnimationPlayerRuntime::RestorePairAlignment() noexcept
    {
        if (!pairAlignmentBackup_.valid) {
            pairAlignmentApplied_ = false;
            return;
        }

        const bool committed = pairAlignmentBackup_.committed;
        std::array<RE::Actor*, 3> actors{};
        std::array<RE::NiPointer<RE::Actor>, 3> actorPtrs{};
        for (std::uint8_t slot = 0; slot < pairAlignmentBackup_.count; ++slot) {
            actorPtrs[slot] = pairAlignmentBackup_.actors[slot] ?
                pairAlignmentBackup_.actors[slot].get() : RE::NiPointer<RE::Actor>{};
            actors[slot] = actorPtrs[slot] ? actorPtrs[slot].get() : nullptr;
        }

        // Stop only an admitted owned path before returning movement authority.
        std::array<bool,3> releaseSafe{};
        for(std::size_t i=0;i<pairAlignmentBackup_.count;++i){
            auto* actor=actors[i];
            if(!actor||IsProviderParticipant(actor))continue;
            if(pairAlignmentBackup_.actorsLocked){
                if(!StopPairTranslation(actor))continue;
                SetPairActorLocked(actor,false);
            }
            releaseSafe[i]=PairPathCanTouch(actor,false);
        }
        const bool releaseComplete=std::all_of(releaseSafe.begin(),releaseSafe.begin()+pairAlignmentBackup_.count,[](bool ok){return ok;});
        if(!releaseComplete)try{spdlog::warn("CINEMA_PAIR_PATH phase=TERMINAL_RELEASE result=INCOMPLETE foreignPreserved=1");}catch(...){}

        if(!committed&&releaseSafe[2]&&pairAlignmentBackup_.count==3&&actors[2]&&actors[2]->Get3D()&&!IsProviderParticipant(actors[2])){
            actors[2]->SetRotationZ(pairAlignmentBackup_.angles[2].z);
            actors[2]->SetPosition(pairAlignmentBackup_.positions[2],true);
        }
        if (!committed) {
            // Failed/cancelled staging rolls back A1 unconditionally and A2 when
            // its original cell can be restored safely with the public API.
            if (releaseSafe[0]&&actors[0] && actors[0]->Get3D()&&!IsProviderParticipant(actors[0])) {
                actors[0]->SetRotationZ(pairAlignmentBackup_.angles[0].z);
                actors[0]->SetPosition(pairAlignmentBackup_.positions[0], true);
            }
            if (releaseSafe[1]&&actors[1] && actors[1]->Get3D()&&!IsProviderParticipant(actors[1])) {
                if (!pairAlignmentBackup_.crossCellA2) {
                    actors[1]->SetRotationZ(pairAlignmentBackup_.angles[1].z);
                    actors[1]->SetPosition(pairAlignmentBackup_.positions[1], true);
                    spdlog::info(
                        "M1_ANIMATION_PLAYER pairAlign=RESTORED A1={:08X} A2={:08X} crossCell=0 "
                        "reason=PAIR_START_NOT_COMMITTED actorsUnlocked={}",
                        actors[0] ? actors[0]->GetFormID() : 0U,
                        actors[1]->GetFormID(),releaseComplete?1:0);
                } else {
                    spdlog::info(
                        "M1_ANIMATION_PLAYER pairAlign=ROLLBACK_KEEP_STAGED A2={:08X} crossCell=1 "
                        "reason=NO_SAFE_ORIGINAL_CELL_TARGET actorsUnlocked={}",
                        actors[1]->GetFormID(),releaseComplete?1:0);
                }
            }
        } else {
            spdlog::info(
                "M1_ANIMATION_PLAYER pairAlign=RELEASED A1={:08X} A2={:08X} "
                "keepScenePosition=1 actorsUnlocked={}",
                actors[0] ? actors[0]->GetFormID() : 0U,
                actors[1] ? actors[1]->GetFormID() : 0U,releaseComplete?1:0);
        }

        pairAlignmentBackup_ = {};
        pairAlignmentApplied_ = false;
    }

    bool AnimationPlayerRuntime::DispatchPair(std::size_t global, const char* source) noexcept
    {
        const auto* scene=PairAt(global);
        if(!scene||currentPack_>=packs_.size()||scene->actorCount!=sceneCastCount_||
           !SceneActorsValid(scene->actorCount,false,true)){
            Bump("PAIR PLAY DENIED / ACTOR OR GRAPH UNAVAILABLE");return false;
        }
        const auto count=scene->actorCount;
        std::array<std::string_view,3> events{};
        if(!ResolvePairRoleEvents(*scene,packs_[currentPack_],std::span(events).first(count))||
           !pairAlignmentApplied_||!pairAlignmentBackup_.valid||pairAlignmentBackup_.count!=count){
            Bump("PAIR NOT STAGED OR ROLE EVENT INVALID");return false;
        }
        std::array<RE::Actor*,3> actors{};
        std::array<std::string,3> nextEvents{};
        for(std::size_t i=0;i<count;++i){
            actors[i]=ResolvePairActor(static_cast<std::uint8_t>(i));nextEvents[i]=events[i];
        }
        ReapplyStagedPairAlignment();
        if(!pairAlignmentApplied_)return false;
        // Arm before dispatch: graph activation can be asynchronous even when
        // both events are accepted on the same main-thread tick.
        previewClock.Clear();previewClockFaultReported=false;
        previewClockReadyReported=previewClockFrozenReported=false;previewClockReportedEpoch=0;
        std::array<OStimSpeedLease,3> newSpeed{};
        const auto rollbackSpeed=[&](){for(auto& row:newSpeed)RestoreOStimSpeed(row);};
        try{
            std::array<std::uint32_t,3> ids{};
            std::array<PreviewClock::Spec,3> specs{};
            std::vector<GroupPreviewRoleSource> sources;std::string clockReason;
            for(std::size_t i=0;i<count;++i)ids[i]=actors[i]->GetFormID();
            if(!groupNativeClocks.count.load(std::memory_order_acquire)&&
                ResolvePreviewRoleSources(scene,packs_[currentPack_],events,ids,sources,clockReason)){
                for(std::size_t i=0;i<count;++i){
                    // Exact registered stock OStim paths, not provider ownership
                    // or the broad OStim catalog label, determine this input.
                    if(sources[i].path.starts_with("animations\\ostim\\")&&
                        !AcquireOStimSpeed(actors[i],pairOStimSpeed[i],newSpeed[i])){
                        rollbackSpeed();Bump("PAIR / OSTIM GRAPH SPEED UNAVAILABLE");return false;
                    }
                }
                for(std::size_t i=0;i<count;++i)
                    specs[i]={ids[i],reinterpret_cast<std::uintptr_t>(actors[i]->Get3D()),
                        reinterpret_cast<std::uintptr_t>(ResolveActorCharacter(actors[i])),std::move(sources[i].path)};
                // The same chained Update hook used by Pause/ObserveAmbientClip
                // must exist BEFORE the preview activation barrier is armed.
                if(!EnsurePauseHook())clockReason="PREVIEW CLIP UPDATE HOOK UNAVAILABLE";
                else{
                    spdlog::info("CINEMA_PREVIEW_CLOCK hook=READY beforeDispatch=1");
                    for(std::size_t i=0;i<count;++i)
                        spdlog::info("CINEMA_PREVIEW_CLOCK admission=EXPECTED role=A{} actor={:08X} root=0x{:X} character=0x{:X} path='{}'",
                            i+1,specs[i].actor,specs[i].root,specs[i].character,specs[i].path);
                    if(previewClock.Arm(std::move(specs),count,PreviewClock::Clock::now()))
                        spdlog::info("CINEMA_PREVIEW_CLOCK state=ARM roles={} beforeDispatch=1 timeWrites=0",count);
                    else clockReason="ROLE CLOCK ARM INVALID";
                }
            }else if(clockReason.empty())clockReason="EDITOR CLOCK ALREADY OWNED";
            if(!clockReason.empty())spdlog::warn("CINEMA_PREVIEW_CLOCK state=NOT_ADMITTED reason='{}' nativePreviewPreserved=1",clockReason);
        }catch(...){
            const bool acquired=std::any_of(newSpeed.begin(),newSpeed.end(),[](const auto& row){return row.owned;});
            rollbackSpeed();previewClock.Clear();
            spdlog::warn("CINEMA_PREVIEW_CLOCK state=NOT_ADMITTED reason=SOURCE_EXCEPTION");
            if(acquired)return false;
        }
        std::size_t accepted{};
        for(;accepted<count;++accepted){
            if(!actors[accepted]->NotifyAnimationGraph(RE::BSFixedString(nextEvents[accepted].c_str())))break;
        }
        if(accepted!=count){
            previewClock.Clear(); // rejected graph dispatch invalidates new witnesses
            bool restored=true;
            for(std::size_t i=0;i<accepted;++i){
                const auto id=actors[i]->GetFormID();
                if(IsProviderParticipant(actors[i])){restored=false;continue;}
                const bool prior=ownsPairGraphEvents_&&i<pairOwnedCount_&&pairOwnedFormIds_[i]==id;
                restored&=actors[i]->NotifyAnimationGraph(RE::BSFixedString(
                    prior?pairOwnedEvents_[i].c_str():kHumanResetEvent.data()));
            }
            spdlog::warn("M1_ANIMATION_PLAYER pairPlay=REJECTED side=A{} pairKey='{}' accepted={} rollback={} roles={}",
                accepted+1,scene->key,accepted,restored,count);
            rollbackSpeed();
            if(!restored&&ownsPairGraphEvents_)ReleaseOwnedPair("DISPATCH_ROLLBACK_FAILED");
            return false;
        }
        for(std::size_t i=0;i<count;++i)if(newSpeed[i].owned)pairOStimSpeed[i]=std::move(newSpeed[i]);
        pairOwnedHandles_={};pairOwnedFormIds_={};pairOwnedEvents_={};
        for(std::size_t i=0;i<count;++i){
            pairOwnedHandles_[i]=actors[i]->GetHandle();pairOwnedFormIds_[i]=actors[i]->GetFormID();
            pairOwnedEvents_[i]=std::move(nextEvents[i]);
        }
        pairOwnedCount_=count;ownsPairGraphEvents_=true;
        selectedGlobal_=static_cast<std::int32_t>(global);runState_=AnimationPlayerRunState::Playing;
        currentLabel_=packs_[currentPack_].name+": "+scene->label;
        ClearPauseTarget();pairAlignmentBackup_.committed=true;pairAlignmentApplied_=true;
        previewClock.Commit();
        const auto stage=scene->canonicalOStim?PairStageIdentity{}:DetectPairStageIdentity(scene->key);
        pairOwnedStageFamily_=stage.staged?stage.family:std::string{};pairOwnedStage_=stage.staged?stage.stage:0U;
        spdlog::info("M1_ANIMATION_PLAYER pairPlay=COMMITTED pairKey='{}' A1={:08X} eventA1='{}' A2={:08X} eventA2='{}' A3={:08X} eventA3='{}' roles={} dispatch=SAME_MAIN_THREAD_TICK source={}",
            scene->key,pairOwnedFormIds_[0],pairOwnedEvents_[0],pairOwnedFormIds_[1],pairOwnedEvents_[1],
            pairOwnedFormIds_[2],pairOwnedEvents_[2],count,source?source:"PAIR_SCENE_ROW");
        Bump(count==3?"TRIPLE PLAYING":"PAIR PLAYING");return true;
    }

    void AnimationPlayerRuntime::QueuePendingPair(std::size_t global, float delaySeconds, const char* reason) noexcept
    {
        if (!PairAt(global)) {
            CancelPendingPair("INVALID_PAIR_ENTRY");
            return;
        }
        pendingPairGlobal_ = static_cast<std::int32_t>(global);
        pendingPairDelaySeconds_ = std::max(0.0F, delaySeconds);
        pendingPairAttempts_ = 0;
        pendingPairSettleFrames_ = 0;
        pendingPairStaged_ = false;
        pendingPairAligned_ = false;
        // Keep any pair-ready hold alive during the short queue delay. If an
        // existing pair graph is still ours (stage advance), it remains PLAYING;
        // queueing a new row must not masquerade as Normal Idle.
        runState_ = ownsPairGraphEvents_ ?
            AnimationPlayerRunState::Playing : AnimationPlayerRunState::Idle;
        ClearPauseTarget();
        Bump("SWITCHING PAIR SCENE...");
        spdlog::info(
            "M1_ANIMATION_PLAYER pendingPair=QUEUED global={} delay={:.2f} reason={} "
            "oneClick=1 graphPreserved={}",
            global, pendingPairDelaySeconds_, reason ? reason : "UNKNOWN",
            ownsPairGraphEvents_ ? 1 : 0);
    }

    void AnimationPlayerRuntime::CancelPendingPair(const char* reason) noexcept
    {
        if (pendingPairGlobal_ >= 0) {
            spdlog::info(
                "M1_ANIMATION_PLAYER pendingPair=CANCELLED global={} attempts={} reason={}",
                pendingPairGlobal_, pendingPairAttempts_, reason ? reason : "UNKNOWN");
        }
        pendingPairGlobal_ = -1;
        pendingPairFinalGlobal_ = -1;
        pendingPairDelaySeconds_ = 0.0F;
        pendingPairAttempts_ = 0;
        pendingPairSettleFrames_ = 0;
        pendingPairStaged_ = false;
        pendingPairAligned_ = false;
    }

    void AnimationPlayerRuntime::ReleaseOwnedPair(const char* reason, bool preserveReadyHold) noexcept
    {
        if (!ownsPairGraphEvents_) return;
        previewClock.Clear();
        ClearPauseTarget();
        for (std::uint8_t slot = 0; slot < pairOwnedCount_; ++slot) {
            auto* actor = ResolvePairOwnedActor(slot);
            bool resetAccepted = false;
            bool preservedForeign = false;
            if (actor) {
                if (IsProviderParticipant(actor)) {
                    preservedForeign = true;
                } else {
                    const RE::BSFixedString resetEvent(kHumanResetEvent.data());
                    resetAccepted = actor->NotifyAnimationGraph(resetEvent);
                }
            }
            spdlog::info(
                "M1_ANIMATION_PLAYER pairAuthority=RELEASED slot=A{} actor={:08X} event='{}' reason={} "
                "resetAccepted={} preserveForeignGraph={} pairReadyPreserved={}",
                static_cast<unsigned>(slot + 1U), pairOwnedFormIds_[slot], pairOwnedEvents_[slot],
                reason ? reason : "UNKNOWN", resetAccepted ? 1 : 0, preservedForeign ? 1 : 0,
                preserveReadyHold ? 1 : 0);
        }

        for(auto& row:pairOStimSpeed)RestoreOStimSpeed(row);

        // Resetting/replacing a graph scene is NOT the same thing as dismissing
        // the selected actors. Keep the spatial/AI lock until an actual CUT.
        if (!preserveReadyHold && pairAlignmentBackup_.valid) {
            RestorePairAlignment();
        }

        ownsPairGraphEvents_ = false;
        pairOwnedCount_=0;
        pairOwnedHandles_ = {};
        pairOwnedFormIds_ = {};
        pairOwnedEvents_ = {};
        pairOwnedStageFamily_.clear();
        pairOwnedStage_ = 0U;
        if (!preserveReadyHold) pairAlignmentApplied_ = false;
        runState_ = AnimationPlayerRunState::Idle;
        currentLabel_ = providerLocked_ ? "OStim / External Provider" : "None";
        Bump(preserveReadyHold ? "PAIR GRAPH RESET / ACTORS STILL READY" : "NORMAL IDLE / PAIR RELEASED");
    }

    bool AnimationPlayerRuntime::PlaySelectedPair() noexcept
    {
        if(ActorPoseRuntime::GroupDraftActive()){Bump("GROUP / SAVE AND CLOSE BEFORE NATIVE PLAYBACK");return false;}
        if (!CatalogReady() || selectedGlobal_ < 0) {
            Bump("SELECT PAIR SCENE FIRST");
            return false;
        }
        const auto global = static_cast<std::size_t>(selectedGlobal_);
        const auto* desiredPair = PairAt(global);
        if (!desiredPair) {
            Bump("SELECT PAIR SCENE FIRST");
            return false;
        }
        EnsurePairDefaults();
        sceneCastCount_=desiredPair->actorCount;
        if (!PairActorsReady()) {
            Bump("SELECT ALL SCENE ACTORS");
            return false;
        }

        auto* a1 = ResolvePairActor(0);
        auto* a2 = ResolvePairActor(1);
        if (!a1 || !a2 || a1->GetFormID() == a2->GetFormID()) {
            Bump(!a1 || !a2 ? "PAIR PLAY DENIED / ACTOR UNAVAILABLE" : "PAIR PLAY DENIED / SAME ACTOR");
            return false;
        }
        if (IsProviderParticipant(a1) || IsProviderParticipant(a2)) {
            Bump("PAIR PLAY DENIED / PROVIDER PARTICIPANT");
            spdlog::info(
                "M1_ANIMATION_PLAYER pairPlay=DENIED pairKey='{}' A1={:08X} A2={:08X} "
                "reason=EXTERNAL_PROVIDER_PARTICIPANT source=PAIR_PRESTAGE",
                desiredPair->key, a1->GetFormID(), a2->GetFormID());
            return false;
        }

        ClearPosePlayback();
        if(!ActorPoseRuntime::GetSingleton().PrepareAnimationPreview()){Bump(ActorPoseRuntime::GetSingleton().Snapshot().status);return false;}
        CancelPendingPlay("PAIR_PLAY_INTENT");
        if((ownsPairGraphEvents_&&pairOwnedCount_!=sceneCastCount_)||
           (pairAlignmentBackup_.valid&&pairAlignmentBackup_.count!=sceneCastCount_)){
            CancelPendingPair("SCENE_ARITY_CHANGED");
            if(ownsPairGraphEvents_)ReleaseOwnedPair("SCENE_ARITY_CHANGED");
            if(pairAlignmentBackup_.valid)RestorePairAlignment();
        }

        // A newer row supersedes an in-flight pair request, but the participant
        // selection remains authoritative. Do not restore/unlock the pair merely
        // because the previous graph event was still settling.
        if (pendingPairGlobal_ >= 0) {
            CancelPendingPair("SUPERSEDE_PENDING_PAIR");
            if (!RestorePairReady("SUPERSEDE_PENDING_PAIR")) {
                Bump("PAIR READY HOLD LOST");
                return false;
            }
        }

        float initialDelay = 0.0F;
        const char* initialReason = "PAIR_STAGE_REQUIRED";

        if (ownsGraphEvent_) {
            ReleaseOwnedAnimation("REPLACE_SOLO_BY_PAIR");
            if (!RestorePairReady("SOLO_TO_PAIR")) {
                Bump("PAIR READY HOLD FAILED");
                return false;
            }
            initialDelay = kReplacementDelaySeconds;
            initialReason = "SOLO_RESET_THEN_STAGE";
        }

        const auto desiredStage = desiredPair->canonicalOStim ?
            PairStageIdentity{} : DetectPairStageIdentity(desiredPair->key);
        const bool sameStageFamilyActive =
            desiredStage.staged && OwnedPairMatchesStageFamily(global);

        if (ownsPairGraphEvents_) {
            if (sameStageFamilyActive) {
                // S1 is the family ENTRY state, not an ordinary stage advance.
                // The runtime log proves active-stage -> S1 is rejected by these
                // FNIS graphs. Reset only the animation graph, keep A1/A2 selected
                // and locked, then re-enter S1 after the normal graph settle.
                if (desiredStage.stage == 1U) {
                    const auto previousStage = pairOwnedStage_;
                    const auto previousFamily = pairOwnedStageFamily_;
                    ReleaseOwnedPair("PAIR_STAGE_REENTRY_S1", true);
                    pendingPairFinalGlobal_ = -1;
                    QueuePendingPair(global, kReplacementDelaySeconds, "PAIR_STAGE_REENTRY_S1_RESET");
                    spdlog::info(
                        "M1_ANIMATION_PLAYER pairStage=REENTRY_S1 pairKey='{}' fromStage={} "
                        "family='{}' graphReset=1 pairReadyPreserved=1 actorsUnlocked=0",
                        desiredPair->key, previousStage, previousFamily);
                    return true;
                }

                // S2/S3/... are transitions inside an already-live family. Keep
                // both graph and spatial authority alive; no reset and no MoveTo.
                pendingPairFinalGlobal_ = -1;
                QueuePendingPair(global, 0.0F, "PAIR_STAGE_ADVANCE_ACTIVE_FAMILY");
                spdlog::info(
                    "M1_ANIMATION_PLAYER pairStage=ADVANCE_DIRECT pairKey='{}' stage={} "
                    "family='{}' graphReset=0 actorsUnlocked=0",
                    desiredPair->key, desiredStage.stage, desiredStage.family);
                return true;
            }

            // Same selected participants, different animation: do NOT reset the
            // Havok graph first. HF5's RESET -> wait -> event loop accumulated
            // graph churn and could leave accepted events visually static. Send
            // the replacement while the live pair graph remains resident.
            initialDelay = 0.0F;
            initialReason = "PAIR_SCENE_SWITCH_LIVE";
            spdlog::info(
                "M1_ANIMATION_PLAYER pairTransition=LIVE_SWITCH fromA1='{}' fromA2='{}' "
                "toPairKey='{}' graphReset=0 pairReadyPreserved=1 actorsUnlocked=0",
                pairOwnedEvents_[0], pairOwnedEvents_[1], desiredPair->key);
        } else if (!pairAlignmentBackup_.valid || !pairAlignmentBackup_.actorsLocked) {
            if (!PreparePairActors("PAIR_PLAY_READY")) {
                Bump("PAIR READY HOLD FAILED");
                return false;
            }
        }

        // Inferred FNIS stages frequently reject S2+ when fired from Idle.
        // Enter the matching S1 for the same normalized family first, then send
        // the originally requested stage while that graph state remains active.
        const auto stageOneGlobal = FindStageOnePairGlobal(global);
        if (desiredStage.staged && desiredStage.stage > 1U &&
            stageOneGlobal >= 0 && stageOneGlobal != static_cast<std::int32_t>(global)) {
            pendingPairFinalGlobal_ = static_cast<std::int32_t>(global);
            QueuePendingPair(
                static_cast<std::size_t>(stageOneGlobal),
                initialDelay,
                "PAIR_STAGE_ENTRY_S1");
            // Keep the UI selection on what the user actually clicked.
            selectedGlobal_ = static_cast<std::int32_t>(global);
            const auto* entryPair = PairAt(static_cast<std::size_t>(stageOneGlobal));
            spdlog::info(
                "M1_ANIMATION_PLAYER pairStage=ROUTED requestedKey='{}' requestedStage={} "
                "entryKey='{}' entryStage=1 graphReset={} actorsUnlocked=0",
                desiredPair->key, desiredStage.stage,
                entryPair ? entryPair->key : "",
                initialDelay > 0.0F ? 1 : 0);
            return true;
        }

        pendingPairFinalGlobal_ = -1;
        if (desiredStage.staged && desiredStage.stage > 1U && stageOneGlobal < 0) {
            spdlog::warn(
                "M1_ANIMATION_PLAYER pairStage=ENTRY_MISSING pairKey='{}' requestedStage={} "
                "fallback=DIRECT_DISPATCH",
                desiredPair->key, desiredStage.stage);
        }
        QueuePendingPair(global, initialDelay, initialReason);
        return true;
    }

    std::string AnimationPlayerRuntime::SelectedLabel() const
    {
        const auto* selected = SelectedAnimation();
        if (!selected || currentPack_ >= packs_.size()) return "None";
        return packs_[currentPack_].name + ": " + selected->label;
    }

    void AnimationPlayerRuntime::SetPauseTargets(RE::Actor* a1, RE::Actor* a2, RE::Actor* a3) noexcept
    {
        // Resolve first. Refreshing an unchanged paused cast must not publish
        // transient null targets while a graph Update can read the slots.
        const std::array<RE::hkbCharacter*,4> next{
            a1?ResolveActorCharacter(a1):nullptr,
            a2?ResolveActorCharacter(a2):nullptr,
            a3?ResolveActorCharacter(a3):nullptr,nullptr};
        for(std::size_t i=0;i<next.size();++i){
            if(pauseCharacters_[i].load(std::memory_order_acquire)!=next[i])
                pauseCharacters_[i].store(next[i],std::memory_order_release);
        }
    }

    bool AnimationPlayerRuntime::PauseTargetsReady(std::size_t required) const noexcept
    {
        required = std::min<std::size_t>(required, pauseCharacters_.size());
        if (required == 0) return false;
        for (std::size_t i = 0; i < required; ++i) {
            if (!pauseCharacters_[i].load(std::memory_order_acquire)) return false;
        }
        return true;
    }

    void AnimationPlayerRuntime::ClearPauseTarget() noexcept
    {
        CancelGroupPreviewCapture();
        CancelMotionImport();
        pauseRequested_.store(false, std::memory_order_release);
        previewClock.Pause(false);
        for (auto& target : pauseCharacters_) target.store(nullptr, std::memory_order_release);
    }

    void AnimationPlayerRuntime::ReleaseOwnedAnimation(const char* reason) noexcept
    {
        auto* actor = ResolveBoundActor();
        nativeEditorClockArmed_.store(false,std::memory_order_release);
        nativeEditorGenerator_.store(nullptr,std::memory_order_release);
        nativeEditorCharacter_.store(nullptr,std::memory_order_release);
        motionEditorHandoff_=false;
        ClearPauseTarget();
        ClearMotionPlayback();

        const std::string_view releaseReason = reason ? reason : "UNKNOWN";
        const bool replacementRelease =
            releaseReason == "REPLACE_BY_ROW_AUTOPREVIEW";
        const bool finalWeaponReconcile =
            releaseReason == "SESSION_RELEASE" ||
            releaseReason == "USER_NORMAL_IDLE" ||
            releaseReason == "MUSE_CHANGED";
        const bool hadWeaponBaseline = weaponBaselineCaptured_;
        const auto weaponBaselineState = weaponBaselineState_;
        const auto weaponActorHandle = actor ? actor->GetHandle() : RE::ActorHandle{};
        const auto weaponActorFormId = actor ? actor->GetFormID() : 0U;

        const bool injectorOwned=ownsGraphEvent_&&NativePoseInjectorRoute::IsEvent(ownedEvent_);
        const std::string_view resetEventName=injectorOwned?std::string_view("CinemaPoseStop"):kHumanResetEvent;
        const bool deferTerminalReset =
            !injectorOwned && releaseReason == "SESSION_RELEASE" &&
            actor && ownsGraphEvent_ &&
            !IsProviderParticipant(actor);

        bool resetSent = false;
        bool preservedForeign = false;
        if (deferTerminalReset) {
            terminalResetPending_ = true;
            terminalResetHandle_ = actor->GetHandle();
            terminalResetFormId_ = actor->GetFormID();
            terminalResetDelaySeconds_ = kReplacementDelaySeconds;
            terminalResetFrames_ = 2U;
            terminalResetAttempts_ = 0U;
            terminalWeaponReconcile_ =
                hadWeaponBaseline && IsDrawnWeaponBranch(weaponBaselineState);
            terminalWeaponBaselineState_ = weaponBaselineState;

            spdlog::info(
                "M1_ANIMATION_PLAYER terminalReset=ARMED actor={:08X} event='{}' reason={} "
                "delay={:.2f} settleFrames={} weaponReconcile={}",
                terminalResetFormId_, ownedEvent_, reason ? reason : "UNKNOWN",
                terminalResetDelaySeconds_, terminalResetFrames_,
                terminalWeaponReconcile_ ? 1 : 0);
        } else if (actor && ownsGraphEvent_) {
            if (!IsProviderParticipant(actor)) {
                const RE::BSFixedString resetEvent(resetEventName.data());
                resetSent = actor->NotifyAnimationGraph(resetEvent);
            } else {
                preservedForeign = true;
            }
        }

        if (ownsGraphEvent_) {
            spdlog::info(
                "M1_ANIMATION_PLAYER authority=RELEASED actor={:08X} event='{}' reason={} "
                "resetEvent={} resetAccepted={} resetDeferred={} preserveForeignGraph={}",
                actorFormId_, ownedEvent_, reason ? reason : "UNKNOWN", resetEventName,
                resetSent ? 1 : 0, deferTerminalReset ? 1 : 0, preservedForeign ? 1 : 0);
        }

        if (!deferTerminalReset &&
            finalWeaponReconcile &&
            hadWeaponBaseline &&
            !preservedForeign &&
            weaponActorHandle &&
            IsDrawnWeaponBranch(weaponBaselineState)) {
            QueueWeaponGraphReconcile(
                weaponActorHandle,
                weaponActorFormId,
                weaponBaselineState,
                reason);
        }

        // Row-to-row preview replacement is still one continuous Cinema
        // animation-authority transaction. Keep the pre-preview weapon stance
        // until the final release so later poser rows cannot overwrite it with
        // an already-desynchronised default state.
        if (!replacementRelease) {
            weaponBaselineCaptured_ = false;
            weaponBaselineState_ = RE::WEAPON_STATE::kSheathed;
        }

        ownsGraphEvent_ = false;
        ownedNativeIdleFormId_ = 0U;
        ownedClipFile_.clear();
        ownedEvent_.clear();
        runState_ = AnimationPlayerRunState::Idle;
        currentLabel_ = providerLocked_ ? "OStim / External Provider" : "None";
        Bump(preservedForeign ? "ANIMATION AUTHORITY HANDED OFF" : "NORMAL IDLE / DEFAULT STATE");
    }

    bool AnimationPlayerRuntime::PlaySelected() noexcept
    {
        if(ActorPoseRuntime::GroupDraftActive()){Bump("GROUP / SAVE AND CLOSE BEFORE NATIVE PLAYBACK");return false;}
        if (!CatalogReady()) {
            Bump("ANIMATION CATALOG STILL INDEXING");
            return false;
        }
        auto* actor = ResolveControlledActor();
        if (!BindActor(actor)) return false;

        const auto decision = AuthorityDecision(actor);
        providerLocked_ = decision == AnimationAuthorityDecision::BlockExternalProviderParticipant;
        if (decision != AnimationAuthorityDecision::Allow) {
            CancelPendingPlay(providerLocked_ ? "PROVIDER_LOCK" : "ACTOR_UNAVAILABLE");
            if (providerLocked_) {
                Bump("PROVIDER OWNS ANIMATION / PLAY DENIED");
                spdlog::info("M1_ANIMATION_PLAYER command=PLAY decision=DENY reason=EXTERNAL_PROVIDER_PARTICIPANT actor={:08X}", actor ? actor->GetFormID() : 0U);
            } else {
                Bump("ACTOR UNAVAILABLE");
            }
            return false;
        }

        const auto* selected = SelectedAnimation();
        if (selectedGlobal_ >= 0 && PairAt(static_cast<std::size_t>(selectedGlobal_))) {
            Bump("PAIR SCENE REQUIRES A1 + A2 ACTOR SLOTS");
            return false;
        }
        if (!selected || selectedGlobal_ < 0) {
            Bump(catalogView_ == AnimationCatalogView::Packs ? "OPEN A PACK FIRST" : "SELECT ANIMATION FIRST");
            return false;
        }
        std::optional<NativePoseInjectorRoute::Route> injector;
        if(selected->savedPose){
            if(AdmissionEvidence::ReservedNegativeName(selected->savedPose->name.pose)){
                Bump("PAIRED QA / REJECT-ONLY FIXTURE");return false;
            }
            // A linked export is one animation, not a bare injector event.
            // Route through verified native project handoff so specialist
            // overlays stay on the graph's exact clock.
            PairedReplayAdmission::Binding pairedBinding{};
            const auto pair=SpecialistExport::Inspect(*selected->savedPose,&pairedBinding);
            if(pairedBinding.Valid()&&(!actor||!ActorPoseRuntime::GetSingleton().GroupDraftActive()||
                pairedBinding.actor!=actor->GetFormID()||pairedBinding.role!=GroupOriginRole(actor->GetFormID()))){
                Bump("PAIRED REPLAY / ACTOR OR ROLE MISMATCH");return false;
            }
            if(pair==SpecialistExport::PairState::Invalid){
                Bump("HKX / CPOSE PAIR INVALID / PLAY DENIED");return false;
            }
            if(pair==SpecialistExport::PairState::Complete){
                const auto entry=*selected->savedPose;
                auto& pose=ActorPoseRuntime::GetSingleton();
                if(ownsPairGraphEvents_||GroupNativeJobPending()||pendingPlayGlobal_>=0||pendingPairGlobal_>=0){
                    Bump("STOP CURRENT ANIMATION BEFORE SPECIALIST PLAYBACK");return false;
                }
                if(ownsGraphEvent_&&!pose.UsesNativeGraphBase()){
                    Bump("STOP CURRENT ANIMATION BEFORE SPECIALIST PLAYBACK");return false;
                }
                if(libraryPlaying_){ClearPosePlayback();if(libraryPlaying_)return false;}
                pose.SetEditorOpen(true);
                if(!pose.EditorOpen()||!pose.OpenLibraryPose(entry,false)){
                    Bump(pose.Snapshot().status);return false;
                }
                SetEditorOpen(false);
                Bump("SPECIALIST PLAYBACK QUEUED IN POSE EDITOR");return true;
            }
            try{
                auto probe=NativePoseInjectorRoute::InspectLibrary(*selected->savedPose);
                injector=std::move(probe.route);
                spdlog::info("CINEMA_NATIVE_HKX route={} stage=SELECTION detail='{}'",
                    injector?"VERIFIED":probe.claimed?"REJECTED":"STANDALONE",probe.detail);
                if(!injector&&probe.claimed){
                    Bump("NATIVE HKX REGISTRY NOT VERIFIED / CHECK LOG");return false;
                }
            }catch(const std::exception& e){spdlog::warn("CINEMA_NATIVE_HKX route=FAILED error='{}'",e.what());return false;}
            if(!injector)return PlayLibraryPose(*selected->savedPose,false);
        }
        const auto previousGraph=ownsGraphEvent_;
        ClearPosePlayback();
        if(libraryPlaying_){Bump("PREVIOUS POSE CHECKPOINT FAILED");return false;}
        const auto global = static_cast<std::size_t>(selectedGlobal_);

        // R45P4U: duplicate row activation is not a replacement intent.
        // A double-click / duplicate UI submit on the currently owned event
        // must never reset the graph that just accepted it.
        const bool sameOwnedEvent =
            ownsGraphEvent_ &&
            ((selected->nativeIdleFormId != 0U &&
              ownedNativeIdleFormId_ ==
                  selected->nativeIdleFormId) ||
             (selected->nativeIdleFormId == 0U &&
              ownedNativeIdleFormId_ == 0U &&
              ownedEvent_ == (injector?injector->event:selected->eventName)&&
              ownedClipFile_ == (injector?injector->path:selected->fileName))) &&
            (runState_ == AnimationPlayerRunState::Playing ||
             runState_ == AnimationPlayerRunState::Paused);
        // Runtime QA: SAME_ROW_ACTIVE can remain set after a short HKX has
        // finished and its native generator stopped updating. The old NOOP
        // prevented a replay and made Edit fail NATIVE_POSE_NOT_LIVE forever
        // until Normal Idle. Distinguish a fresh double-click from an expired
        // clip using the graph-thread observation clock, not UI runState.
        if (sameOwnedEvent && runState_ == AnimationPlayerRunState::Playing &&
            !motionEditorHandoff_) {
            std::chrono::milliseconds graphAge{};
            bool reachedEnd = false;
            {
                const std::scoped_lock lock(motionImportMutex_);
                const auto now = MotionClock::now();
                graphAge = std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - motionSeen_);
                reachedEnd = motionAtEnd_;
            }
            if (MotionReplayPolicy::ReplayExpiredRow(
                    true,true,false,reachedEnd,graphAge)) {
                spdlog::info(
                    "M1_ANIMATION_PLAYER command=PLAY result=REPLAY_EXPIRED_ROW "
                    "actor={:08X} global={} event='{}' observedAgeMs={} atEnd={} "
                    "graphReset=1 replayQueued=1",
                    actor->GetFormID(), global, selected->eventName,
                    graphAge.count(), reachedEnd);
                ReleaseOwnedAnimation("REPLAY_EXPIRED_SAME_ROW");
                QueuePendingPlay(global, kReplacementDelaySeconds,
                    "REPLAY_EXPIRED_SAME_ROW");
                return true;
            }
        }
        if (sameOwnedEvent) {
            CancelPendingPlay("SAME_ROW_ACTIVE_NOOP");
            Bump(
                runState_ == AnimationPlayerRunState::Paused
                    ? "ANIMATION ALREADY PAUSED"
                    : "ANIMATION ALREADY PLAYING");
            spdlog::info(
                "M1_ANIMATION_PLAYER command=PLAY result=NOOP reason=SAME_ROW_ACTIVE actor={:08X} global={} event='{}' runState={} graphReset=0 replayQueued=0",
                actor ? actor->GetFormID() : 0U,
                global,
                selected->eventName,
                runState_ == AnimationPlayerRunState::Paused
                    ? "PAUSED"
                    : "PLAYING");
            return true;
        }

        if (pendingPlayGlobal_ ==
            static_cast<std::int32_t>(global)) {
            Bump("ANIMATION ALREADY QUEUED");
            spdlog::info(
                "M1_ANIMATION_PLAYER command=PLAY result=NOOP reason=SAME_ROW_PENDING actor={:08X} global={} event='{}' graphReset=0 retryTimerPreserved=1",
                actor ? actor->GetFormID() : 0U,
                global,
                selected->eventName);
            return true;
        }

        if(!ActorPoseRuntime::GetSingleton().PrepareAnimationPreview()){Bump(ActorPoseRuntime::GetSingleton().Snapshot().status);return false;}
        CancelPendingPair("SOLO_PLAY_INTENT");
        if (!ownsPairGraphEvents_ && pairAlignmentBackup_.valid) RestorePairAlignment();
        if (ownsPairGraphEvents_) {
            ReleaseOwnedPair("REPLACE_PAIR_BY_SOLO");
            QueuePendingPlay(global, kReplacementDelaySeconds, "PAIR_RESET_SETTLE");
            return true;
        }

        // If a previous row already reset the graph and is waiting for Skyrim
        // to settle, a newer row simply supersedes that pending target. One user
        // click remains one play intent.
        if (pendingPlayGlobal_ >= 0) {
            QueuePendingPlay(global, kReplacementDelaySeconds, "SUPERSEDE_PENDING");
            return true;
        }

        if (ownsGraphEvent_) {
            // Do NOT send IdleForceDefaultState and the next FNIS event in the
            // same graph update. Runtime logs proved Skyrim frequently rejects
            // that first replacement and accepts the exact same event a moment
            // later. Release only Cinema-owned authority, then dispatch from Tick.
            ReleaseOwnedAnimation("REPLACE_BY_ROW_AUTOPREVIEW");
            QueuePendingPlay(global, kReplacementDelaySeconds, "GRAPH_RESET_SETTLE");
            return true;
        }

        if(previousGraph&&!ownsGraphEvent_){
            QueuePendingPlay(global,kReplacementDelaySeconds,"POSE_CHECKPOINT_GRAPH_RESET_SETTLE");
            return true;
        }
        if (DispatchAnimation(global, actor, "ROW_AUTOPREVIEW")) {
            CancelPendingPlay("PLAYED_IMMEDIATE");
            return true;
        }

        // A first play can also land during a graph transition. Retry is bounded
        // and never resets any foreign graph. Truly incompatible role/creature
        // events still fail closed after the short retry window.
        QueuePendingPlay(global, kReplacementDelaySeconds, "INITIAL_REJECT_RETRY");
        return true;
    }

    bool AnimationPlayerRuntime::Pause() noexcept
    {
        if (libraryPlaying_) {
            ActorPoseRuntime::GetSingleton().SetMotionPlayback(false);
            runState_ = AnimationPlayerRunState::Paused;
            Bump("POSE HELD");
            return true;
        }
        if (runState_ != AnimationPlayerRunState::Playing) {
            Bump("NO CINEMA ANIMATION TO PAUSE");
            return false;
        }
        if (!EnsurePauseHook()) {
            Bump("PAUSE HOOK UNAVAILABLE / FAIL CLOSED");
            return false;
        }

        if (ownsPairGraphEvents_) {
            auto* a1 = ResolvePairOwnedActor(0);
            auto* a2 = ResolvePairOwnedActor(1);
            if (!SceneActorsValid(pairOwnedCount_,true,false)) {
                ReleaseOwnedPair("PAIR_ACTOR_UNAVAILABLE");
                Bump("PAIR ACTOR UNAVAILABLE");
                return false;
            }
            if (IsProviderParticipant(a1) || IsProviderParticipant(a2)) {
                ReleaseOwnedPair("PROVIDER_PREEMPT");
                Bump("PROVIDER OWNS PAIR PARTICIPANT / PAUSE DENIED");
                return false;
            }
            SetPauseTargets(a1,a2,pairOwnedCount_==3?ResolvePairOwnedActor(2):nullptr);
            if (!PauseTargetsReady(pairOwnedCount_)) {
                ClearPauseTarget();
                Bump("PAIR ANIMATION GRAPH UNAVAILABLE");
                return false;
            }
            previewClock.Pause(true);
            pauseRequested_.store(true, std::memory_order_release);
            runState_ = AnimationPlayerRunState::Paused;
            spdlog::info(
                "M1_ANIMATION_PLAYER command=PAUSE pair=1 A1={:08X} A2={:08X} policy=MULTI_TARGET_CHARACTER_CLIP_DT_ZERO targets={} capacity=4",
                pairOwnedFormIds_[0], pairOwnedFormIds_[1],pairOwnedCount_);
            Bump("PAIR PAUSED");
            return true;
        }

        auto* actor = ResolveBoundActor();
        if (!actor || !ownsGraphEvent_) {
            Bump("NO CINEMA ANIMATION TO PAUSE");
            return false;
        }
        if (IsProviderParticipant(actor)) {
            ReleaseOwnedAnimation("PROVIDER_PREEMPT");
            providerLocked_ = true;
            Bump("PROVIDER OWNS ANIMATION / PAUSE DENIED");
            return false;
        }
        SetPauseTargets(actor);
        if (!PauseTargetsReady(1)) {
            ClearPauseTarget();
            Bump("ANIMATION GRAPH UNAVAILABLE");
            return false;
        }
        pauseRequested_.store(true, std::memory_order_release);
        runState_ = AnimationPlayerRunState::Paused;
        spdlog::info(
            "M1_ANIMATION_PLAYER command=PAUSE actor={:08X} event='{}' policy=TARGET_CHARACTER_CLIP_DT_ZERO",
            actorFormId_, ownedEvent_);
        Bump("ANIMATION PAUSED");
        return true;
    }

    bool AnimationPlayerRuntime::Resume() noexcept
    {
        if (libraryPlaying_) {
            ActorPoseRuntime::GetSingleton().SetMotionPlayback(true);
            runState_ = AnimationPlayerRunState::Playing;
            Bump("POSE PLAYING");
            return true;
        }
        if (runState_ != AnimationPlayerRunState::Paused) {
            Bump("NO CINEMA ANIMATION TO RESUME");
            return false;
        }
        if (ownsPairGraphEvents_) {
            auto* a1 = ResolvePairOwnedActor(0);
            auto* a2 = ResolvePairOwnedActor(1);
            if (!SceneActorsValid(pairOwnedCount_,true,false)) {
                ReleaseOwnedPair("PAIR_ACTOR_UNAVAILABLE");
                Bump("PAIR ACTOR UNAVAILABLE");
                return false;
            }
            if (IsProviderParticipant(a1) || IsProviderParticipant(a2)) {
                ReleaseOwnedPair("PROVIDER_PREEMPT");
                Bump("PROVIDER OWNS PAIR PARTICIPANT / RESUME DENIED");
                return false;
            }
            ClearPauseTarget();
            runState_ = AnimationPlayerRunState::Playing;
            spdlog::info(
                "M1_ANIMATION_PLAYER command=RESUME pair=1 A1={:08X} A2={:08X}",
                pairOwnedFormIds_[0], pairOwnedFormIds_[1]);
            Bump("PAIR PLAYING");
            return true;
        }

        auto* actor = ResolveBoundActor();
        if (!actor || !ownsGraphEvent_) {
            Bump("NO CINEMA ANIMATION TO RESUME");
            return false;
        }
        if (IsProviderParticipant(actor)) {
            ReleaseOwnedAnimation("PROVIDER_PREEMPT");
            providerLocked_ = true;
            Bump("PROVIDER OWNS ANIMATION / RESUME DENIED");
            return false;
        }
        ClearPauseTarget();
        runState_ = AnimationPlayerRunState::Playing;
        spdlog::info("M1_ANIMATION_PLAYER command=RESUME actor={:08X} event='{}'", actorFormId_, ownedEvent_);
        Bump("ANIMATION PLAYING");
        return true;
    }

    void AnimationPlayerRuntime::Stop() noexcept
    {
        unifiedNativeTicket={};
        // Stop invalidates an in-flight group capture before releasing its
        // exact native graph and alignment ownership.
        CancelGroupPreviewCapture();
        const bool hadPending = pendingPlayGlobal_ >= 0 || pendingPairGlobal_ >= 0;
        const bool hadPairGraph = ownsPairGraphEvents_;
        const bool hadPairHold = pairAlignmentBackup_.valid;
        const auto a1Id = pairActorFormIds_[0];
        const auto a2Id = pairActorFormIds_[1];
        const auto a3Id=pairActorFormIds_[2];
        // Clear the native play intent; the separate library selection and
        // A1/A2 assignments survive. A later explicit asset click can replay.
        if (selectedGlobal_ >= 0 && PairAt(static_cast<std::size_t>(selectedGlobal_)))
            selectedGlobal_ = -1;
        CancelPendingPlay("USER_NORMAL_IDLE");
        CancelPendingPair("USER_NORMAL_IDLE");
        if (ownsPairGraphEvents_) ReleaseOwnedPair("USER_NORMAL_IDLE", false);
        if (pairAlignmentBackup_.valid) RestorePairAlignment();
        if (ownsGraphEvent_) ReleaseOwnedAnimation("USER_NORMAL_IDLE");
        if (libraryPlaying_) {
            ClearPosePlayback();
            if (libraryPlaying_) return;
            ActorPoseRuntime::GetSingleton().ForgetUnifiedPreview();
        }
        ClearPauseTarget();
        runState_ = AnimationPlayerRunState::Idle;
        currentLabel_ = providerLocked_ ? "OStim / External Provider" : "None";
        Bump("NORMAL IDLE");
        spdlog::info("M1_ANIMATION_PLAYER command=NORMAL_IDLE A1={:08X} A2={:08X} A3={:08X} "
            "pairGraphReleased={} pairHoldReleased={} castPreserved={} pendingCancelled={} "
            "remainingCinemaPairHold={}",
            a1Id,a2Id,a3Id,hadPairGraph?1:0,hadPairHold?1:0,
            pairActorFormIds_[0]==a1Id&&pairActorFormIds_[1]==a2Id&&pairActorFormIds_[2]==a3Id?1:0,
            hadPending?1:0,pairAlignmentBackup_.valid?1:0);
    }

    void AnimationPlayerRuntime::Tick(float dt) noexcept
    {
        const bool standStill=GraphsStandStill(); // F3l R18
        ValidateGroupNativeGraphs();
        if(previewClock.active.load(std::memory_order_acquire)&&ownsPairGraphEvents_){
            for(std::size_t i=0;i<pairOwnedCount_;++i){
                auto* actor=ResolvePairOwnedActor(static_cast<std::uint8_t>(i));
                const bool own=actor&&AuthorityDecision(actor)==AnimationAuthorityDecision::Allow;
                previewClock.CheckRole(i,own?actor->GetFormID():0,
                    own?reinterpret_cast<std::uintptr_t>(actor->Get3D()):0,
                    own?reinterpret_cast<std::uintptr_t>(ResolveActorCharacter(actor)):0);
            }
            if(!standStill)previewClock.CheckAge(PreviewClock::Clock::now());
            const auto clock=previewClock.Read();
            const auto reportAdmission=[&](const char* state){
                spdlog::info("CINEMA_PREVIEW_CLOCK admission=SUMMARY state={} hookCalls={} foreignCharacters={} nullInputs={} editorBlocks={} ready={}/{}",
                    state,clock.hookCalls,clock.foreignCharacters,clock.nullInputs,clock.editorBlocks,clock.ready,clock.count);
                for(std::size_t i=0;i<clock.count;++i){
                    const auto& a=clock.admission[i];const auto& s=a.firstMatch;
                    spdlog::info("CINEMA_PREVIEW_CLOCK admission=ROLE state={} role=A{} actor={:08X} character=0x{:X} root=0x{:X} hits={} mismatches={} matched={} tickets={} completed={} sourceExceptions={} ready={} firstMismatch='{}'",
                        state,i+1,a.actor,a.character,a.root,a.targetHits,a.pathMismatch,a.matched,a.tickets,a.completed,a.sourceExceptions,a.ready,a.firstMismatch.data());
                    const auto reportSample=[&](const char* phase,const PreviewClock::Sample& sample){
                        spdlog::info("CINEMA_PREVIEW_CLOCK admission=NATIVE_SETTINGS role=A{} phase={} generator=0x{:X} animation=0x{:X} controlPtr=0x{:X} bindingPtr=0x{:X} missingMask={} duration={:.9f} speed={:.9f} start={:.9f} local={:.9f} control={:.9f} cropStart={:.9f} cropEnd={:.9f} enforced={:.9f} mode={} normal={}",
                            i+1,phase,sample.generator,sample.animation,sample.controlPtr,sample.bindingPtr,sample.missing,
                            sample.duration,sample.speed,sample.start,sample.local,sample.control,sample.cropStart,sample.cropEnd,sample.enforced,sample.mode,sample.normal);
                    };
                    if(a.matched)reportSample("FIRST_PRE",s);
                    if(a.bootstrapTickets){
                        spdlog::info("CINEMA_PREVIEW_CLOCK admission=BINDING_LIFECYCLE role=A{} bootstrapTickets={} postPending={} postInitialized={} missingControl={} missingBinding={} missingAnimation={}",
                            i+1,a.bootstrapTickets,a.bootstrapPending,a.bootstrapInitialized,a.missingControl,a.missingBinding,a.missingAnimation);
                        if(a.bootstrapPending||a.bootstrapInitialized||a.lastBootstrapPost.generator)reportSample("LAST_BOOTSTRAP_POST",a.lastBootstrapPost);
                    }
                }
            };
            if(clock.fault&&!previewClockFaultReported){
                reportAdmission("REJECTED");
                previewClockFaultReported=true;
                spdlog::warn("CINEMA_PREVIEW_CLOCK state=REJECTED reason='{}' completedEpochs={} nativePreviewPreserved=1 timeWrites=0",
                    clock.fault,clock.epochs);
                if(!groupPreviewEditPending_)Bump(std::string("PREVIEW CLOCK / ")+clock.fault);
            }
            if(clock.stable&&!previewClockReadyReported){
                reportAdmission("READY");
                previewClockReadyReported=true;
                spdlog::info("CINEMA_PREVIEW_CLOCK state=READY roles={} epoch={} A1={:.9f} A2={:.9f} A3={:.9f} timeWrites=0",
                    clock.count,clock.epochs,clock.actual[0],clock.actual[1],clock.actual[2]);
            }
            if(clock.stable&&clock.epochs!=previewClockReportedEpoch){
                previewClockReportedEpoch=clock.epochs;
                if(clock.epochs<=3||clock.epochs%300==0)
                    spdlog::info("CINEMA_PREVIEW_CLOCK epoch=COMPLETED serial={} roles={} A1={:.9f} A2={:.9f} A3={:.9f} timeWrites=0",
                        clock.epochs,clock.count,clock.actual[0],clock.actual[1],clock.actual[2]);
            }
            if(!clock.paused)previewClockFrozenReported=false;
            if(clock.paused&&clock.stable&&!previewClockFrozenReported){
                previewClockFrozenReported=true;
                spdlog::info("CINEMA_PREVIEW_CLOCK state=FROZEN roles={} epoch={} A1={:.9f} A2={:.9f} A3={:.9f} timeWrites=0",
                    clock.count,clock.epochs,clock.actual[0],clock.actual[1],clock.actual[2]);
            }
        }
        if (editorOpen_) RefreshPoseLibrary();
        PollMotionImport();
        PollAmbientEdit();
        PollGroupPreviewHandoff();
        if (motionEditorHandoff_ && !ActorPoseRuntime::GetSingleton().EditorOpen()) {
            spdlog::info("CINEMA_MOTION parity=GRAPH_HANDOFF_RELEASE actor={:08X} editorClosed=1",actorFormId_);
            if (ownsGraphEvent_) ReleaseOwnedAnimation("USER_NORMAL_IDLE");
            else motionEditorHandoff_=false;
        }
        const float step = std::max(0.0F, dt);

        // Pair authority is independent from global Muse after slot selection.
        // Validate both owned sides every frame before any retry/pause work.
        if (ownsPairGraphEvents_) {
            auto* a1 = ResolvePairOwnedActor(0);
            auto* a2 = ResolvePairOwnedActor(1);
            if (!SceneActorsValid(pairOwnedCount_,true,false)) {
                CancelPendingPair("SCENE_OWNER_LOST");
                ReleaseOwnedPair("PAIR_ACTOR_UNAVAILABLE");
            } else if (IsProviderParticipant(a1) || IsProviderParticipant(a2)) {
                CancelPendingPair("PROVIDER_PREEMPT");
                ReleaseOwnedPair("PROVIDER_PREEMPT");
                Bump("PROVIDER OWNS PAIR PARTICIPANT / READ ONLY");
            } else if (runState_ == AnimationPlayerRunState::Paused) {
                SetPauseTargets(a1,a2,pairOwnedCount_==3?ResolvePairOwnedActor(2):nullptr);
            }
        }

        if (pendingPairGlobal_ >= 0) {
            auto* a1 = ResolvePairActor(0);
            auto* a2 = ResolvePairActor(1);
            const auto* pending=PairAt(static_cast<std::size_t>(pendingPairGlobal_));
            const bool actorsValid=pending&&pending->actorCount==sceneCastCount_&&
                SceneActorsValid(sceneCastCount_,false,false);

            if (!actorsValid) {
                RestorePairAlignment();
                CancelPendingPair("PAIR_ACTOR_OR_PROVIDER_AUTHORITY_LOST");
                Bump("PAIR PLAY CANCELLED / ACTOR OR PROVIDER AUTHORITY LOST");
            } else if (!pendingPairStaged_) {
                // Phase 1: real relocation first. Do not require A2's animation
                // graph to be live before MoveTo; an actor from another cell can
                // acquire its 3D/controller/graph only after relocation.
                pendingPairDelaySeconds_ = std::max(0.0F, pendingPairDelaySeconds_ - step);
                if (pendingPairDelaySeconds_ <= 0.0F) {
                    const auto global = static_cast<std::size_t>(pendingPairGlobal_);
                    if (!StagePairAlignment(global, a1, a2)) {
                        (void)RestorePairReady("PAIR_STAGE_FAILED");
                        CancelPendingPair("PAIR_STAGE_FAILED");
                        Bump("PAIR STAGE FAILED / ACTORS STILL READY");
                    } else {
                        pendingPairStaged_ = true;
                        pendingPairAligned_ = false;
                        pendingPairSettleFrames_ = kPairStageSettleFrames;
                        pendingPairDelaySeconds_ = kPairStageSettleSeconds;
                        pendingPairAttempts_ = 0;
                        Bump("PAIR TELEPORTED / SETTLING...");
                        spdlog::info(
                            "M1_ANIMATION_PLAYER pendingPair=STAGED global={} phase=TELEPORT_SETTLE "
                            "frames={} delay={:.2f}",
                            global, pendingPairSettleFrames_, pendingPairDelaySeconds_);
                    }
                }
            } else if (!pendingPairAligned_) {
                // Phase 2: wait for MoveTo to finish rebuilding cell ownership,
                // 3D and graph state. Only then apply the authored pair offsets.
                if (pendingPairSettleFrames_ > 0) --pendingPairSettleFrames_;
                pendingPairDelaySeconds_ = std::max(0.0F, pendingPairDelaySeconds_ - step);

                if (pendingPairSettleFrames_ == 0 && pendingPairDelaySeconds_ <= 0.0F) {
                    a1 = ResolvePairActor(0);
                    a2 = ResolvePairActor(1);
                    const auto global = static_cast<std::size_t>(pendingPairGlobal_);
                    const bool postTeleportValid=SceneActorsValid(sceneCastCount_,false,false);

                    if (!postTeleportValid) {
                        RestorePairAlignment();
                        CancelPendingPair("PAIR_AUTHORITY_LOST_AFTER_TELEPORT");
                        Bump("PAIR PLAY CANCELLED AFTER TELEPORT");
                    } else if (!SceneActorsValid(sceneCastCount_,false,true)) {
                        ++pendingPairAttempts_;
                        if (pendingPairAttempts_ >= kPairGraphSettleMaxAttempts) {
                            const auto failedGlobal = pendingPairGlobal_;
                            (void)RestorePairReady("PAIR_GRAPH_SETTLE_EXHAUSTED");
                            CancelPendingPair("PAIR_GRAPH_SETTLE_EXHAUSTED");
                            Bump("PAIR GRAPH DID NOT SETTLE / ACTORS STILL READY");
                            spdlog::warn(
                                "M1_ANIMATION_PLAYER pendingPair=FAILED global={} attempts={} "
                                "phase=POST_TELEPORT_GRAPH_SETTLE",
                                failedGlobal, kPairGraphSettleMaxAttempts);
                        } else {
                            pendingPairDelaySeconds_ = kReplacementDelaySeconds;
                            pendingPairSettleFrames_ = 1;
                            spdlog::info(
                                "M1_ANIMATION_PLAYER pendingPair=WAIT_GRAPH global={} attempt={} delay={:.2f} "
                                "phase=POST_TELEPORT",
                                global, pendingPairAttempts_ + 1U, pendingPairDelaySeconds_);
                        }
                    } else {
                        ReapplyStagedPairAlignment();
                        if (!pairAlignmentApplied_) {
                            (void)RestorePairReady("PAIR_FINAL_ALIGNMENT_FAILED");
                            CancelPendingPair("PAIR_FINAL_ALIGNMENT_FAILED");
                            Bump("PAIR FINAL ALIGNMENT FAILED / ACTORS STILL READY");
                        } else {
                            pendingPairAligned_ = true;
                            pendingPairAttempts_ = 0;
                            pendingPairSettleFrames_ = kPairAlignSettleFrames;
                            pendingPairDelaySeconds_ = kPairAlignSettleSeconds;
                            Bump("PAIR ALIGNED / SETTLING...");
                            spdlog::info(
                                "M1_ANIMATION_PLAYER pendingPair=ALIGNED global={} phase=ALIGN_SETTLE "
                                "frames={} delay={:.2f}",
                                global, pendingPairSettleFrames_, pendingPairDelaySeconds_);
                        }
                    }
                }
            } else {
                // Phase 3: give the exact root transform a short settle window,
                // reassert it, then dispatch both graph events on one main-thread
                // tick. This mirrors OStim's center+offset discipline much more
                // closely than HF7B's immediate snap-and-dispatch.
                if (pendingPairSettleFrames_ > 0) --pendingPairSettleFrames_;
                pendingPairDelaySeconds_ = std::max(0.0F, pendingPairDelaySeconds_ - step);

                if (pendingPairSettleFrames_ == 0 && pendingPairDelaySeconds_ <= 0.0F) {
                    a1 = ResolvePairActor(0);
                    a2 = ResolvePairActor(1);
                    const auto global = static_cast<std::size_t>(pendingPairGlobal_);
                    const bool alignedActorsValid=SceneActorsValid(sceneCastCount_,false,false);

                    if (!alignedActorsValid) {
                        RestorePairAlignment();
                        CancelPendingPair("PAIR_AUTHORITY_LOST_AFTER_ALIGNMENT");
                        Bump("PAIR PLAY CANCELLED AFTER ALIGNMENT");
                    } else if (!SceneActorsValid(sceneCastCount_,false,true)) {
                        ++pendingPairAttempts_;
                        if (pendingPairAttempts_ >= kPairGraphSettleMaxAttempts) {
                            const auto failedGlobal = pendingPairGlobal_;
                            (void)RestorePairReady("PAIR_GRAPH_POST_ALIGN_EXHAUSTED");
                            CancelPendingPair("PAIR_GRAPH_POST_ALIGN_EXHAUSTED");
                            Bump("PAIR GRAPH LOST AFTER ALIGNMENT / ACTORS STILL READY");
                            spdlog::warn(
                                "M1_ANIMATION_PLAYER pendingPair=FAILED global={} attempts={} "
                                "phase=POST_ALIGN_GRAPH_SETTLE",
                                failedGlobal, kPairGraphSettleMaxAttempts);
                        } else {
                            pendingPairDelaySeconds_ = kReplacementDelaySeconds;
                            pendingPairSettleFrames_ = 1;
                            spdlog::info(
                                "M1_ANIMATION_PLAYER pendingPair=WAIT_GRAPH global={} attempt={} delay={:.2f} "
                                "phase=POST_ALIGN",
                                global, pendingPairAttempts_ + 1U, pendingPairDelaySeconds_);
                        }
                    } else {
                        ReapplyStagedPairAlignment();
                        if (DispatchPair(global, "DEFERRED_PAIR_AFTER_ALIGN_SETTLE")) {
                            const auto attempts = pendingPairAttempts_;
                            const auto finalGlobal = pendingPairFinalGlobal_;
                            if (finalGlobal >= 0 &&
                                finalGlobal != static_cast<std::int32_t>(global)) {
                                CancelPendingPair("PAIR_STAGE_ENTRY_COMMITTED");
                                selectedGlobal_ = finalGlobal;
                                QueuePendingPair(
                                    static_cast<std::size_t>(finalGlobal),
                                    kReplacementDelaySeconds,
                                    "PAIR_STAGE_ADVANCE_AFTER_S1");
                                selectedGlobal_ = finalGlobal;
                                spdlog::info(
                                    "M1_ANIMATION_PLAYER pairStage=ENTRY_COMMITTED entryGlobal={} "
                                    "requestedGlobal={} next=ADVANCE_WITHOUT_GRAPH_RESET actorsUnlocked=0",
                                    global, finalGlobal);
                            } else {
                                CancelPendingPair("PAIR_PLAYED_AFTER_ALIGN_SETTLE");
                            }
                            spdlog::info(
                                "M1_ANIMATION_PLAYER pendingPair=COMMITTED global={} attempts={} oneClick=1 "
                                "stage=TELEPORT_AND_ALIGNMENT_SETTLED",
                                global, attempts + 1U);
                        } else {
                            ++pendingPairAttempts_;
                            if (pendingPairAttempts_ >= kReplacementMaxAttempts) {
                                const auto failedGlobal = pendingPairGlobal_;
                                (void)RestorePairReady("PAIR_EVENT_RETRY_EXHAUSTED");
                                CancelPendingPair("PAIR_EVENT_RETRY_EXHAUSTED");
                                Bump("PAIR EVENT REJECTED / ACTORS STILL READY");
                                spdlog::warn(
                                    "M1_ANIMATION_PLAYER pendingPair=FAILED global={} attempts={} "
                                    "action=RETURN_PAIR_READY actorsUnlocked=0 stage=TELEPORT_AND_ALIGNMENT_SETTLED",
                                    failedGlobal, kReplacementMaxAttempts);
                            } else {
                                pendingPairDelaySeconds_ = kReplacementDelaySeconds;
                                pendingPairSettleFrames_ = 1;
                                Bump("PAIR ALIGNED / EVENT RETRY...");
                                spdlog::info(
                                    "M1_ANIMATION_PLAYER pendingPair=RETRY global={} attempt={} delay={:.2f} "
                                    "stage=TELEPORT_AND_ALIGNMENT_SETTLED",
                                    global, pendingPairAttempts_ + 1U, pendingPairDelaySeconds_);
                            }
                        }
                    }
                }
            }
        }

        auto* controlled = ResolveControlledActor();
        if (!controlled) {
            CancelPendingPlay("MUSE_UNAVAILABLE");
            if (libraryPlaying_) ClearPosePlayback();
            if (ownsGraphEvent_) ReleaseOwnedAnimation("MUSE_UNAVAILABLE");
            if (actorFormId_ != 0) {
                actorHandle_.reset();
                actorFormId_ = 0;
                actorLabel_ = "None";
                providerLocked_ = false;
                if (!ownsPairGraphEvents_ && pendingPairGlobal_ < 0) Bump("SELECT SINGLE MUSE ACTOR");
            }
            return;
        }

        if (controlled->GetFormID() != actorFormId_) {
            (void)BindActor(controlled);
        }

        auto* actor = ResolveBoundActor();
        if (!actor) return;

        const bool providerNow = IsProviderParticipant(actor);
        if (providerNow != providerLocked_) {
            providerLocked_ = providerNow;
            if (providerNow) {
                if (ownsGraphEvent_) ReleaseOwnedAnimation("PROVIDER_PREEMPT");
                currentLabel_ = ownsPairGraphEvents_ ? currentLabel_ : "OStim / External Provider";
                spdlog::info(
                    "M1_ANIMATION_PLAYER providerLock=ACQUIRED actor={:08X} policy=READ_ONLY "
                    "animationAuthority=PROVIDER catalogPreserved=1",
                    actor->GetFormID());
                if (!ownsPairGraphEvents_) Bump("PROVIDER OWNS ANIMATION / READ ONLY");
            } else {
                if (!ownsPairGraphEvents_) currentLabel_ = "None";
                spdlog::info(
                    "M1_ANIMATION_PLAYER providerLock=RELEASED actor={:08X} authority=AVAILABLE "
                    "catalogPreserved=1",
                    actor->GetFormID());
                if (!ownsPairGraphEvents_) Bump(CatalogReady() ? "ANIMATION CACHE READY" : "ANIMATION CATALOG INDEXING");
            }
        }

        if (providerLocked_) {
            if (libraryPlaying_) ClearPosePlayback();
            CancelPendingPlay("PROVIDER_PREEMPT");
            if (ownsGraphEvent_) ReleaseOwnedAnimation("PROVIDER_PREEMPT");
            return;
        }

        if (pendingPlayGlobal_ >= 0) {
            pendingPlayDelaySeconds_ = std::max(0.0F, pendingPlayDelaySeconds_ - step);
            if (pendingPlayDelaySeconds_ <= 0.0F) {
                const auto global = static_cast<std::size_t>(pendingPlayGlobal_);
                if (DispatchAnimation(global, actor, "DEFERRED_ONE_CLICK")) {
                    const auto attempts = pendingPlayAttempts_;
                    CancelPendingPlay("PLAYED_DEFERRED");
                    spdlog::info(
                        "M1_ANIMATION_PLAYER pendingPlay=COMMITTED global={} attempts={} oneClick=1",
                        global, attempts + 1U);
                } else {
                    ++pendingPlayAttempts_;
                    if (pendingPlayAttempts_ >= kReplacementMaxAttempts) {
                        const auto failedGlobal = pendingPlayGlobal_;
                        CancelPendingPlay("RETRY_EXHAUSTED");
                        Bump("ANIMATION EVENT REJECTED BY SKYRIM");
                        spdlog::warn(
                            "M1_ANIMATION_PLAYER pendingPlay=FAILED global={} attempts={} action=NORMAL_IDLE",
                            failedGlobal, kReplacementMaxAttempts);
                    } else {
                        pendingPlayDelaySeconds_ = kReplacementDelaySeconds;
                        Bump("SWITCHING ANIMATION... RETRY");
                        spdlog::info(
                            "M1_ANIMATION_PLAYER pendingPlay=RETRY global={} attempt={} delay={:.2f}",
                            global, pendingPlayAttempts_ + 1U, pendingPlayDelaySeconds_);
                    }
                }
            }
        }

        if (runState_ == AnimationPlayerRunState::Paused && ownsGraphEvent_) {
            SetPauseTargets(actor);
        }
    }

    void AnimationPlayerRuntime::TickDeferredTerminalReset(float dt) noexcept
    {
        if (!terminalResetPending_) return;

        const auto clearDeferred = [this]() noexcept {
            terminalResetPending_ = false;
            terminalResetHandle_.reset();
            terminalResetFormId_ = 0U;
            terminalResetDelaySeconds_ = 0.0F;
            terminalResetFrames_ = 0U;
            terminalResetAttempts_ = 0U;
            terminalWeaponReconcile_ = false;
            terminalWeaponBaselineState_ = RE::WEAPON_STATE::kSheathed;
        };

        // A new Cinema animation transaction supersedes the old terminal reset.
        // Never let a stale SESSION_RELEASE reset stomp a newly-owned graph.
        if (ownsGraphEvent_ || ownsPairGraphEvents_) {
            spdlog::info(
                "M1_ANIMATION_PLAYER terminalReset=CANCELLED actor={:08X} reason=NEW_CINEMA_GRAPH_AUTHORITY",
                terminalResetFormId_);
            clearDeferred();
            return;
        }

        if (terminalResetFrames_ > 0U) --terminalResetFrames_;
        terminalResetDelaySeconds_ =
            std::max(0.0F, terminalResetDelaySeconds_ - std::max(0.0F, dt));
        if (terminalResetFrames_ > 0U || terminalResetDelaySeconds_ > 0.0F) return;

        auto actorPtr = terminalResetHandle_.get();
        auto* actor = actorPtr ? actorPtr.get() : nullptr;
        if (!actor || actor->GetFormID() != terminalResetFormId_) {
            spdlog::warn(
                "M1_ANIMATION_PLAYER terminalReset=CANCELLED actor={:08X} reason=ACTOR_GONE",
                terminalResetFormId_);
            clearDeferred();
            return;
        }

        if (IsProviderParticipant(actor)) {
            spdlog::info(
                "M1_ANIMATION_PLAYER terminalReset=CANCELLED actor={:08X} reason=PROVIDER_AUTHORITY preserveForeignGraph=1",
                terminalResetFormId_);
            clearDeferred();
            return;
        }

        const RE::BSFixedString resetEvent(kHumanResetEvent.data());
        const bool accepted = actor->NotifyAnimationGraph(resetEvent);
        if (!accepted) {
            ++terminalResetAttempts_;
            if (terminalResetAttempts_ < kReplacementMaxAttempts) {
                terminalResetFrames_ = 1U;
                terminalResetDelaySeconds_ = kReplacementDelaySeconds;
                spdlog::info(
                    "M1_ANIMATION_PLAYER terminalReset=RETRY actor={:08X} attempt={} delay={:.2f}",
                    terminalResetFormId_, terminalResetAttempts_ + 1U,
                    terminalResetDelaySeconds_);
                return;
            }

            spdlog::warn(
                "M1_ANIMATION_PLAYER terminalReset=FAILED actor={:08X} attempts={} resetEvent={} action=PRESERVE_LIVE_GRAPH",
                terminalResetFormId_, kReplacementMaxAttempts, kHumanResetEvent);
            clearDeferred();
            return;
        }

        spdlog::info(
            "M1_ANIMATION_PLAYER terminalReset=APPLIED actor={:08X} resetEvent={} "
            "afterReleasedMainFrames=1+ attempts={} weaponReconcile={}",
            terminalResetFormId_, kHumanResetEvent, terminalResetAttempts_ + 1U,
            terminalWeaponReconcile_ ? 1 : 0);

        if (terminalWeaponReconcile_ &&
            IsDrawnWeaponBranch(terminalWeaponBaselineState_)) {
            QueueWeaponGraphReconcile(
                terminalResetHandle_,
                terminalResetFormId_,
                terminalWeaponBaselineState_,
                "DEFERRED_SESSION_RELEASE");
        }

        clearDeferred();
    }

    void AnimationPlayerRuntime::Release() noexcept
    {
        previewClock.Clear();
        ReleaseGroupNativeGraphs();
        editorOpen_ = false;
        poseLoadBrowser_ = false;
        if (libraryPlaying_) ClearPosePlayback();
        if (pendingPairStaged_ || pairAlignmentBackup_.valid) RestorePairAlignment();
        CancelPendingPlay("SESSION_RELEASE");
        CancelPendingPair("SESSION_RELEASE");
        if (ownsGraphEvent_) ReleaseOwnedAnimation("SESSION_RELEASE");
        if (ownsPairGraphEvents_) ReleaseOwnedPair("SESSION_RELEASE");
        ClearPauseTarget();
        actorHandle_.reset();
        actorFormId_ = 0;
        actorLabel_ = "None";
        providerLocked_ = false;
        currentLabel_ = "None";
        pairActorHandles_ = {};
        pairActorFormIds_ = {};
        pairActorLabels_ = { "None", "None", "None" };
        sceneCastCount_=2;pairOwnedCount_=0;
        pairDefaultsSeeded_ = false;
        pairAlignmentBackup_ = {};
        pairAlignmentApplied_ = false;
        catalogView_ = AnimationCatalogView::Packs;
        filter_ = AnimationBrowserFilter::All;
        currentPack_ = kNoPack;
        page_ = 0;
        packScrollOffset_ = 0;
        selectedGlobal_ = -1;
        runState_ = AnimationPlayerRunState::Idle;
        weaponBaselineCaptured_ = false;
        weaponBaselineState_ = RE::WEAPON_STATE::kSheathed;
        Bump("IDLE");
        spdlog::info(
            "M1_ANIMATION_PLAYER state=RELEASED zeroAuthority=1 catalogCachePreserved={} "
            "packs={} animations={} pairSlotsCleared=1 filterReset=ALL",
            CatalogReady() ? 1 : 0,
            catalogPackCount_.load(std::memory_order_acquire),
            catalogAnimationCount_.load(std::memory_order_acquire));
    }

    void AnimationPlayerRuntime::ArmHeadtrackClipDiagnostic(RE::Actor* actor) noexcept
    {
        const bool hookReady = EnsurePauseHook();
        auto* character = ResolveActorCharacter(actor);
        for (auto& slot : headDiagClipHashes_) slot.store(0U, std::memory_order_relaxed);
        headDiagActorFormId_.store(actor ? actor->GetFormID() : 0U, std::memory_order_release);
        headDiagCharacter_.store(character, std::memory_order_release);
        const auto budget = hookReady && character ? 4096U : 0U;
        headDiagClipBudget_.store(budget, std::memory_order_release);
        spdlog::info(
            "M1_HEADTRACK_CLIP diag=ARMED actor={:08X} character=0x{:X} hookReady={} budget={} surface=hkbClipGenerator::Update mutation=0",
            actor ? actor->GetFormID() : 0U,
            reinterpret_cast<std::uintptr_t>(character),
            hookReady ? 1 : 0,
            budget);
    }

    void AnimationPlayerRuntime::DisarmHeadtrackClipDiagnostic() noexcept
    {
        headDiagClipBudget_.store(0U, std::memory_order_release);
        headDiagCharacter_.store(nullptr, std::memory_order_release);
        headDiagActorFormId_.store(0U, std::memory_order_release);
    }

    void AnimationPlayerRuntime::ObserveHeadtrackClip(RE::hkbClipGenerator* clip, const RE::hkbContext& context) noexcept
    {
        if (!clip) return;
        auto* expectedCharacter = headDiagCharacter_.load(std::memory_order_acquire);
        if (!expectedCharacter || context.character != expectedCharacter) return;

        auto remaining = headDiagClipBudget_.load(std::memory_order_relaxed);
        while (remaining != 0U &&
               !headDiagClipBudget_.compare_exchange_weak(
                   remaining, remaining - 1U, std::memory_order_relaxed, std::memory_order_relaxed)) {}
        if (remaining == 0U) return;

        const char* clipName = clip->animationName.c_str();
        if (!clipName || !*clipName) clipName = "<empty>";

        std::uint64_t hash = 1469598103934665603ULL;
        for (const auto* p = reinterpret_cast<const unsigned char*>(clipName); *p; ++p) {
            hash ^= static_cast<std::uint64_t>(*p);
            hash *= 1099511628211ULL;
        }
        hash ^= static_cast<std::uint64_t>(clip->animationBindingIndex) + 0x9E3779B97F4A7C15ULL;
        hash *= 1099511628211ULL;
        if (hash == 0U) hash = 1U;

        for (auto& slot : headDiagClipHashes_) {
            auto seen = slot.load(std::memory_order_relaxed);
            if (seen == hash) return;
            if (seen == 0U && slot.compare_exchange_strong(
                    seen, hash, std::memory_order_relaxed, std::memory_order_relaxed)) {
                spdlog::info(
                    "M1_HEADTRACK_CLIP actor={:08X} clip='{}' binding={} clipMode={} flags={} localTime={:.4f} playbackSpeed={:.4f} character=0x{:X} mutation=0",
                    headDiagActorFormId_.load(std::memory_order_relaxed),
                    clipName,
                    static_cast<unsigned>(clip->animationBindingIndex),
                    static_cast<unsigned>(clip->mode.get()),
                    static_cast<unsigned>(clip->flags),
                    clip->localTime,
                    clip->playbackSpeed,
                    reinterpret_cast<std::uintptr_t>(expectedCharacter));
                return;
            }
        }
    }

    std::uint32_t AnimationPlayerRuntime::GroupActorAtRole(unsigned slot) const noexcept{
        return slot<groupOriginRoles.actors.size()?groupOriginRoles.actors[slot]:0;
    }
    bool AnimationPlayerRuntime::SwapGroupOriginRoles(unsigned a,unsigned b) noexcept{
        if(a>=groupOriginRoles.actors.size()||b>=groupOriginRoles.actors.size()||
           !groupOriginRoles.actors[a]||a==b||(!groupOriginRoles.actors[b]&&a==0)||
           !MaintainGroupOrigin())return false;
        // Role order, actor-specific native lease and captured baseline move together.
        std::swap(groupOriginRoles.actors[a],groupOriginRoles.actors[b]);
        std::swap(groupOriginLeases[a],groupOriginLeases[b]);
        spdlog::info("CINEMA_ACTOR_SLOT group=SWAP A{}={:08X} A{}={:08X}",a+1,groupOriginRoles.actors[a],b+1,groupOriginRoles.actors[b]);
        return true;
    }
    bool AnimationPlayerRuntime::ClearPairActorSlot(std::uint8_t slot) noexcept{
        if(slot>=sceneCastCount_||slot>=pairActorHandles_.size()||providerLocked_||(ResolvePairActor(slot)&&IsProviderParticipant(ResolvePairActor(slot))))return false;
        if(pendingPairStaged_||pairAlignmentBackup_.valid)RestorePairAlignment();
        CancelPendingPair("PAIR_SLOT_CLEAR");
        if(ownsPairGraphEvents_)ReleaseOwnedPair("PAIR_SLOT_CLEAR");
        pairActorHandles_[slot]={};pairActorFormIds_[slot]=0;pairActorLabels_[slot]="None";
        pairDefaultsSeeded_=true;Touch();Bump("PAIR SLOT CLEARED");
        spdlog::info("CINEMA_ACTOR_SLOT pair=CLEAR slot=A{} independentMuse=1",unsigned(slot)+1);
        return true;
    }

    unsigned AnimationPlayerRuntime::GroupOriginRole(std::uint32_t actor) const noexcept{
        return groupOriginRoles.Role(actor);
    }
    bool AnimationPlayerRuntime::StageGroupOrigin(RE::Actor* active,RE::Actor* target) noexcept{
        // Keep the exact placement authority predicates. Report the predicate
        // that prevents assignment rather than closing the picker silently.
        const auto reject=[&](const char* why){
            const auto a=active?active->GetFormID():0U,t=target?target->GetFormID():0U;
            spdlog::warn("CINEMA_GROUP_ORIGIN stage=REJECTED active={:08X} actor={:08X} reason='{}'",a,t,why);
            Bump(std::string("GROUP / ")+why);return false;
        };
        const auto life=[](RE::Actor* actor){return static_cast<unsigned>(actor->GetLifeState());};
        if(!active||!target||active==target)return reject("SELECT A DIFFERENT LOADED ACTOR");
        if(groupOriginFailed)return reject("CLOSE GROUP / LOST ORIGIN AUTHORITY");
        if(ownsPairGraphEvents_||pairAlignmentBackup_.valid)return reject("PAIR PREVIEW OWNS PLACEMENT");
        if(IsProviderParticipant(active)||IsProviderParticipant(target))return reject("PROVIDER OWNS ACTOR");
        const char* unavailable=nullptr;
        if(!GroupOriginActorAvailable(target,&unavailable))return reject(unavailable?unavailable:"TARGET UNAVAILABLE");
        if(life(target)!=ActorPlacementPolicy::kNormalLife)return reject("TARGET LIFE STATE NOT AVAILABLE");
        const bool first=!groupOriginRoles.actors[0];
        if(first){
            if(!GroupOriginActorAvailable(active,&unavailable))return reject(unavailable?unavailable:"MUSE UNAVAILABLE");
            if(active->GetParentCell()!=target->GetParentCell())return reject("ACTOR MUST BE IN SAME CELL");
            if(life(active)!=ActorPlacementPolicy::kNormalLife)return reject("MUSE LIFE STATE NOT AVAILABLE");
        }else{
            if(!groupOriginRoles.Role(active->GetFormID())||groupOriginRoles.Role(target->GetFormID()))return reject("ROLE IDENTITY CONFLICT");
            if(target->GetParentCell()!=groupOriginLeases[0].cell)return reject("ACTOR MUST BE IN SAME CELL");
            if(!MaintainGroupOrigin())return reject("GROUP ORIGIN NOT READY");
        }
        auto proposed=groupOriginRoles;
        if(first&&!proposed.Begin(active->GetFormID(),ReadGroupOrigin(active)))return reject("INVALID SHARED ORIGIN");
        const unsigned role=proposed.Add(target->GetFormID());if(!role)return reject("GROUP CAPACITY OR DUPLICATE ROLE");
        const bool nativeFilter=GroupLoadInputGate::pending.load(std::memory_order_acquire)&&
            std::count_if(proposed.actors.begin(),proposed.actors.end(),[](auto id){return id&&id!=0x14U;})>=2;
        const auto acquire=[&](RE::Actor* actor,GroupOriginLease& row)->bool{
            row={actor->GetHandle(),actor->GetParentCell(),actor->Get3D(),ReadGroupOrigin(actor),false,proposed.anchor};
            NativeGroupDontMove(actor,true);
            row.held=static_cast<unsigned>(actor->GetLifeState())==ActorPlacementPolicy::kDontMoveLife;
            return row.held&&AcquireGroupCollision(actor,row,nativeFilter);
        };
        const auto rollback=[&](GroupOriginLease& row){
            auto held=row.handle.get();auto* actor=held.get();
            if(GroupOriginHoldOwned(actor,row)&&!IsProviderParticipant(actor)){
                if(GroupOriginSameIdentity(actor,row))(void)WriteGroupOrigin(actor,row,row.baseline);
                ReleaseGroupCollision(actor,row);
                if(GroupOriginHoldOwned(actor,row)&&!IsProviderParticipant(actor))NativeGroupDontMove(actor,false);
            }else ReleaseGroupCollision(actor,row);
            row={};
        };
        GroupOriginLease primary{},secondary{};
        if(first&&!acquire(active,primary)){rollback(primary);return reject("MUSE MOVEMENT HOLD UNAVAILABLE");}
        if(!acquire(target,secondary)){
            rollback(secondary);if(first)rollback(primary);return reject("TARGET HOLD UNAVAILABLE");
        }
        if(nativeFilter){
            // Upgrade the exact disk-loader leases; the accepted preview transfer is untouched.
            if(first)groupOriginLeases[0]=std::move(primary);
            groupOriginLeases[role-1]=std::move(secondary);groupOriginRoles=proposed;
            bool ready=true;
            for(auto& row:groupOriginLeases)if(row.held&&!row.collisionObject){
                auto actor=row.handle.get();const bool owned=row.collisionOwned;
                const bool upgraded=AcquireGroupCollision(actor.get(),row,true);
                row.collisionOwned=owned;
                if(!upgraded){ready=false;break;}
            }
            if(!ready||!AcquireGroupContactCache(groupOriginLeases)||
                !WriteGroupOrigin(target,groupOriginLeases[role-1],proposed.anchor)){
                ReleaseGroupOrigin();return reject("LOADER CONTACT OR POSITION READBACK FAILED");
            }
        }else{
            if(!WriteGroupOrigin(target,secondary,proposed.anchor)){
                rollback(secondary);if(first)rollback(primary);
                return reject("TARGET HOLD OR POSITION READBACK FAILED");
            }
            if(first)groupOriginLeases[0]=primary;
            groupOriginLeases[role-1]=secondary;groupOriginRoles=proposed;
        }
        groupOriginLastRepair={};groupOriginRepairs=0;
        const auto o=ReadGroupOrigin(target);
        spdlog::info("CINEMA_GROUP_ORIGIN stage=PASS A1={:08X} actor={:08X} role=A{} count={} anchor=({:.6f},{:.6f},{:.6f},{:.6f}) actual=({:.6f},{:.6f},{:.6f},{:.6f}) life={} graphReset=0",
            proposed.actors[0],target->GetFormID(),role,proposed.Count(),proposed.anchor.x,proposed.anchor.y,proposed.anchor.z,proposed.anchor.yaw,o.x,o.y,o.z,o.yaw,static_cast<unsigned>(target->GetLifeState()));
        return true;
    }

    bool AnimationPlayerRuntime::MaintainGroupOrigin() noexcept{
        if(!groupOriginRoles.actors[0])return true;
        if(groupOriginFailed)return false;
        // All identities/owners checked before any repair. Never fight a provider,
        // a different cell, a new 3D root, a new path, or a changed life state.
        bool drift=false;
        for(unsigned i=0;i<groupOriginLeases.size();++i){
            if(!groupOriginRoles.actors[i])continue;
            auto& row=groupOriginLeases[i];auto held=row.handle.get();auto* actor=held.get();
            if(!row.held||!GroupOriginSameIdentity(actor,row)||!GroupCollisionReady(actor,row)||IsProviderParticipant(actor)||
                static_cast<unsigned>(actor->GetLifeState())!=ActorPlacementPolicy::kDontMoveLife){
                groupOriginFailed=true;GroupControllerFilter::Clear();
                spdlog::warn("CINEMA_GROUP_ORIGIN state=LOST role=A{} actor={:08X} foreignPreserved=1",i+1,groupOriginRoles.actors[i]);return false;
            }
            drift|=!ReadGroupOrigin(actor).Same(row.target);
        }
        if(!drift)return true;
        const auto now=std::chrono::steady_clock::now();
        if(groupOriginRepairs>=3||now-groupOriginLastRepair<std::chrono::milliseconds(300)){
            // Fail closed rather than fight actor collision with endless teleports.
            if(groupOriginRepairs>=3){
                groupOriginFailed=true;spdlog::warn("CINEMA_GROUP_ORIGIN state=DRIFT_LIMIT repairs={}",groupOriginRepairs);
            }
            return false;
        }
        groupOriginLastRepair=now;++groupOriginRepairs;
        for(unsigned i=0;i<groupOriginLeases.size();++i){
            if(!groupOriginRoles.actors[i])continue;
            auto& row=groupOriginLeases[i];auto held=row.handle.get();
            if(!WriteGroupOrigin(held.get(),row,row.target)){
                groupOriginFailed=true;spdlog::warn("CINEMA_GROUP_ORIGIN state=REPAIR_FAILED role=A{}",i+1);return false;
            }
        }
        spdlog::info("CINEMA_GROUP_ORIGIN state=REPAIRED count={} attempt={}",groupOriginRoles.Count(),groupOriginRepairs);
        return true;
    }

    bool AnimationPlayerRuntime::RemoveGroupOrigin(std::uint32_t actorId) noexcept{
        const unsigned role=groupOriginRoles.Role(actorId);
        if(role<2)return false;
        auto& row=groupOriginLeases[role-1];auto held=row.handle.get();auto* actor=held.get();
        const bool own=GroupOriginHoldOwned(actor,row)&&!IsProviderParticipant(actor);
        bool restored=false;
        if(own){
            if(GroupOriginSameIdentity(actor,row))restored=WriteGroupOrigin(actor,row,row.baseline);
            ReleaseGroupCollision(actor,row);
            if(GroupOriginHoldOwned(actor,row)&&!IsProviderParticipant(actor))NativeGroupDontMove(actor,false);
        }else ReleaseGroupCollision(actor,row);
        spdlog::info("CINEMA_GROUP_ORIGIN release actor={:08X} role=A{} own={} restored={} life={}",actorId,role,own,restored,actor?static_cast<unsigned>(actor->GetLifeState()):99U);
        row={};groupOriginRoles.Remove(actorId);
        if(groupOriginRoles.Count()==1){
            auto& primary=groupOriginLeases[0];auto ptr=primary.handle.get();auto* a=ptr.get();
            const bool ours=GroupOriginHoldOwned(a,primary)&&!IsProviderParticipant(a);
            bool restore=false;
            if(ours){if(GroupOriginSameIdentity(a,primary))restore=WriteGroupOrigin(a,primary,primary.baseline);
                ReleaseGroupCollision(a,primary);
                if(GroupOriginHoldOwned(a,primary)&&!IsProviderParticipant(a))NativeGroupDontMove(a,false);}
            else ReleaseGroupCollision(a,primary);
            spdlog::info("CINEMA_GROUP_ORIGIN release actor={:08X} role=A1 own={} restored={} life={}",groupOriginRoles.actors[0],ours,restore,a?static_cast<unsigned>(a->GetLifeState()):99U);
            primary={};groupOriginRoles.Clear();groupOriginFailed=false;groupOriginRepairs=0;
        }
        return true;
    }
    void AnimationPlayerRuntime::ReleaseGroupOrigin() noexcept{
        for(unsigned i=static_cast<unsigned>(groupOriginLeases.size());i>1;--i)
            if(groupOriginRoles.actors[i-1])(void)RemoveGroupOrigin(groupOriginRoles.actors[i-1]);
    }

    void ReportGroupIdentitySnapshot(const char* phase,std::size_t role,
        const GroupPreviewRoleCapture& captured,RE::Actor* actor,RE::TESObjectCELL* anchorCell,
        std::uintptr_t character,std::uintptr_t pausedCharacter,bool provider,
        bool pairValid,bool pairCommitted,bool pairLocked,bool pairApplied,bool pairHandleMatches,
        const RE::NiPoint3& staged,float stagedYaw,std::string_view ownedEvent,std::uint32_t ownedActor) noexcept
    {
        try{
            const char* availabilityFailure=nullptr;
            const bool available=GroupOriginActorAvailable(actor,&availabilityFailure);
            const auto position=actor?ReadGroupOrigin(actor):GroupOriginPolicy::Origin{};
            const auto* path=actor?actor->extraList.GetByType<RE::ExtraRefrPath>():nullptr;
            const auto bits=[](float v){return std::bit_cast<std::uint32_t>(v);};
            spdlog::info("CINEMA_GROUP_IDENTITY phase={} role=A{} expectedActor={:08X} currentActor={:08X} pairOwnedActor={:08X} actorPresent={} expectedRoot=0x{:X} currentRoot=0x{:X} expectedCharacter=0x{:X} currentCharacter=0x{:X} pausedCharacter=0x{:X} anchorCell=0x{:X} currentCell=0x{:X} expectedEvent='{}' currentOwnedEvent='{}' capturedGenerator=0x{:X} capturedAnimation=0x{:X} nativeBinding=NOT_SAMPLED provider={} available={} availabilityPredicate='{}'",
                phase,role+1,captured.source.actor,actor?actor->GetFormID():0U,ownedActor,actor!=nullptr,
                captured.root,reinterpret_cast<std::uintptr_t>(actor?actor->Get3D():nullptr),
                captured.character,character,pausedCharacter,reinterpret_cast<std::uintptr_t>(anchorCell),
                reinterpret_cast<std::uintptr_t>(actor?actor->GetParentCell():nullptr),captured.source.event,ownedEvent,
                captured.generator,captured.animation,provider,available,availabilityFailure?availabilityFailure:"NONE");
            spdlog::info("CINEMA_GROUP_IDENTITY phase={} role=A{} life={} pathPresent={} pathPtr=0x{:X} pathOwnership=UNPROVEN pairValid={} pairCommitted={} pairLocked={} pairApplied={} pairHandleMatches={} current=({:.9f},{:.9f},{:.9f},{:.9f}) currentBits=({:08X},{:08X},{:08X},{:08X}) staged=({:.9f},{:.9f},{:.9f},{:.9f}) stagedBits=({:08X},{:08X},{:08X},{:08X}) originSame={} observationOnly=1",
                phase,role+1,actor?static_cast<unsigned>(actor->GetLifeState()):99U,path!=nullptr,
                reinterpret_cast<std::uintptr_t>(path),pairValid,pairCommitted,pairLocked,pairApplied,pairHandleMatches,
                position.x,position.y,position.z,position.yaw,bits(position.x),bits(position.y),bits(position.z),bits(position.yaw),
                staged.x,staged.y,staged.z,stagedYaw,bits(staged.x),bits(staged.y),bits(staged.z),bits(stagedYaw),
                actor&&position.Same({staged.x,staged.y,staged.z,stagedYaw}));
        }catch(...){}
    }

    bool AnimationPlayerRuntime::CommitCapturedPreviewAuthority(const std::vector<CapturedPreviewRole>& roles,
        float sharedTime,std::string& reason)
    {
        const auto count=roles.size();
        if(!PreviewClockCaptureFrozen()||count<2||count>3||count!=pairOwnedCount_||selectedGlobal_<0||
           !OwnedPairRoleEventsMatch(static_cast<std::size_t>(selectedGlobal_))||
           runState_!=AnimationPlayerRunState::Paused||!pauseRequested_.load(std::memory_order_acquire)||
           !pairAlignmentBackup_.valid||!pairAlignmentBackup_.committed||!pairAlignmentBackup_.actorsLocked||
           !pairAlignmentApplied_||pairAlignmentBackup_.count!=count||
           groupOriginRoles.Count()||groupNativeClocks.count.load(std::memory_order_acquire)||
           std::any_of(groupNativeOwners.begin(),groupNativeOwners.end(),[](const auto& row){return row.actor!=0;})||
           !std::isfinite(sharedTime)||sharedTime<0){
            reason="PREVIEW OR GROUP AUTHORITY CHANGED";return false;
        }
        std::array<RE::NiPointer<RE::Actor>,3> actors{};
        std::array<GroupNativeOwner,8> owners{};
        std::array<GroupOriginLease,8> origins{};
        std::array<GroupNativeLeasePolicy::Lease,8> leases{};
        GroupOriginPolicy::Roles roster{};
        std::array<PP::Record,3> priorPaths{};
        std::array<PP::TransferPhase,3> phases{};
        // The strict predicate remains unchanged. This provisional check is
        // only for the existing preview owner, not Group Origin admission.
        const auto pinnedPreview=[&](std::size_t i,RE::Actor* actor){
            return actor&&pairOwnedHandles_[i].get().get()==actor&&
                pairAlignmentBackup_.actors[i].get().get()==actor&&
                pairOwnedFormIds_[i]==actor->GetFormID()&&
                pairOwnedEvents_[i]==roles[i].source.event&&
                reinterpret_cast<std::uintptr_t>(ResolveActorCharacter(actor))==roles[i].character&&
                !IsProviderParticipant(actor);
        };
        for(std::size_t i=0;i<count;++i){
            const auto& captured=roles[i];
            actors[i]=pairOwnedHandles_[i].get();auto* actor=actors[i].get();
            const char* placementFailure=nullptr;
            const auto* roleFailure=GroupIdentityDiagnostic::Role(
                [&]{return actor!=nullptr;},
                [&]{return actor->GetFormID()==captured.source.actor;},
                [&]{
                    // A path must be proven as the current preview generation.
                    // Only the path predicate may defer to the release phase.
                    if(GroupOriginActorAvailable(actor,&placementFailure)||
                       !placementFailure||std::string_view(placementFailure)!="EXTRA_REFR_PATH_PRESENT"||
                       !pinnedPreview(i,actor)||!ReadGroupOrigin(actor).Valid())return false;
                    const auto sample=ReadPairPath(actor);
                    const auto* row=FindPairPath(sample.id.form);
                    if(!row||!PP::TransferReady(*row,*row,sample))return false;
                    priorPaths[i]=*row;return true;
                },
                [&]{return actor->GetParentCell()==(i?actors[0]->GetParentCell():actor->GetParentCell());},
                [&]{return !IsProviderParticipant(actor);},
                [&]{return reinterpret_cast<std::uintptr_t>(actor->Get3D())==captured.root;},
                [&]{return reinterpret_cast<std::uintptr_t>(ResolveActorCharacter(actor))==captured.character;},
                [&]{return captured.source.event==pairOwnedEvents_[i];},
                [&]{return !(sharedTime>captured.clip.duration);});
            try{
                spdlog::info("CINEMA_GROUP_IDENTITY phase=PREFLIGHT role=A{} actor={:08X} valid={} predicate='{}' placementPredicate='{}' authority=PROVISIONAL_PAIR_GENERATION",
                    i+1,captured.source.actor,roleFailure==nullptr,roleFailure?roleFailure:"NONE",
                    placementFailure?placementFailure:(roleFailure?"NOT_EVALUATED_OR_PASS":"NONE"));
            }catch(...){}
            if(roleFailure){
                reason="ROLE GRAPH OR PLACEMENT IDENTITY CHANGED";return false;
            }
            const auto position=ReadGroupOrigin(actor);
            const auto& staged=pairAlignmentBackup_.stagedPositions[i];
            const bool originSame=position.Same({staged.x,staged.y,staged.z,pairAlignmentBackup_.stagedYaws[i]});
            try{
                const auto bits=[](float v){return std::bit_cast<std::uint32_t>(v);};
                spdlog::info("CINEMA_GROUP_IDENTITY phase=ORIGIN_PREFLIGHT role=A{} valid={} predicate='{}' currentBits=({:08X},{:08X},{:08X},{:08X}) stagedBits=({:08X},{:08X},{:08X},{:08X})",
                    i+1,originSame,originSame?"NONE":"PREVIEW_ROOT_HOLD_NOT_SETTLED",
                    bits(position.x),bits(position.y),bits(position.z),bits(position.yaw),
                    bits(staged.x),bits(staged.y),bits(staged.z),bits(pairAlignmentBackup_.stagedYaws[i]));
            }catch(...){}
            if(!originSame){
                reason="PREVIEW ROOT HOLD NOT SETTLED";return false;
            }
            origins[i]={actor->GetHandle(),actor->GetParentCell(),actor->Get3D(),position,false,position};
            if(i?roster.Add(actor->GetFormID())!=i+1:!roster.Begin(actor->GetFormID(),position)){
                reason="GROUP PLACEMENT ROLE ORDER INVALID";return false;
            }
            auto& owner=owners[i];owner.actor=actor->GetFormID();owner.handle=actor->GetHandle();
            owner.root=actor->Get3D();owner.path=captured.source.path;owner.event=captured.source.event;
            if(!actor->GetAnimationGraphManager(owner.graphManager)||!owner.graphManager){
                reason="ROLE GRAPH MANAGER UNAVAILABLE";return false;
            }
            owner.ostimSpeed=pairOStimSpeed[i];
            auto& lease=leases[i];lease.id={owner.actor,captured.character,captured.generator,captured.animation};
            lease.duration=captured.clip.duration;lease.time=sharedTime;
            if(!lease.id.Valid()||!std::isfinite(lease.duration)||lease.duration<=0){
                reason="ROLE GRAPH LEASE INVALID";return false;
            }
            for(std::size_t k=0;k<i;++k)if(leases[k].id.character==lease.id.character||
                leases[k].id.generator==lease.id.generator||leases[k].id.actor==lease.id.actor){
                reason="DUPLICATE ROLE GRAPH LEASE";return false;
            }
        }
        const auto validateCapture=[&](){
            const auto now=MotionClock::now();
            const auto& state=GroupPreviewCapture();
            if(!state.active||!state.delivered||state.roles.size()!=count)return false;
            for(std::size_t i=0;i<count;++i){
                const auto& row=state.roles[i];const auto& captured=roles[i];
                if(!row.ready||!row.error.empty()||now-row.seen>=std::chrono::milliseconds(750)||
                   row.source.actor!=captured.source.actor||row.source.path!=captured.source.path||
                   row.source.event!=captured.source.event||row.root!=captured.root||
                   row.character!=captured.character||row.generator!=captured.generator||
                   row.animation!=captured.animation||
                   std::bit_cast<std::uint32_t>(row.time)!=std::bit_cast<std::uint32_t>(captured.observedTime))
                    return false;
                leases[i].seen=row.seen;
            }
            return true;
        };
        {
            std::scoped_lock lock(motionImportMutex_);
            if(!validateCapture()){reason="EXACT PAUSED GENERATOR WITNESS EXPIRED";return false;}
        }
        // Pair pause stays active. Release all owned paths before the original
        // strict Group Origin predicate is allowed to admit any movement hold.
        const auto currentRecord=[&](const PP::Sample& sample){
            const auto* row=FindPairPath(sample.id.form);return row?*row:PP::Record{};
        };
        const auto originStable=[&](unsigned i,RE::Actor* actor){
            return pinnedPreview(i,actor)&&ReadGroupOrigin(actor).Same(origins[i].baseline);
        };
        const auto ready=[&](unsigned i){
            auto* actor=actors[i].get();const auto s=ReadPairPath(actor);
            return originStable(i,actor)&&PP::TransferReady(priorPaths[i],currentRecord(s),s);
        };
        const auto absent=[&](unsigned i,bool pairLocked){
            auto* actor=actors[i].get();const auto s=ReadPairPath(actor);
            return originStable(i,actor)&&GroupOriginSameIdentity(actor,origins[i])&&
                PP::TransferAbsent(currentRecord(s),priorPaths[i].id,s,pairLocked);
        };
        const auto held=[&](unsigned i){
            auto* actor=actors[i].get();const auto s=ReadPairPath(actor);
            return originStable(i,actor)&&GroupOriginSameIdentity(actor,origins[i])&&
                GroupOriginHoldOwned(actor,origins[i])&&
                PP::TransferGroupHeld(currentRecord(s),priorPaths[i].id,s);
        };
        // Existing single-NPC paired transfer remains unchanged.
        const bool nativeFilter=std::count_if(actors.begin(),actors.begin()+count,
            [](const auto& actor){return actor&&!actor->IsPlayerRef();})>=2;
        PP::TransferFailure failure{};bool restored=false;
        const bool transferred=PP::TransferBatch(static_cast<unsigned>(count),ready,
            [&](unsigned i){
                auto* actor=actors[i].get();
                // ready just checked the pinned generation; native stop itself
                // checks live ownership again and immediately reads back absence.
                if(!StopPairTranslation(actor))return false;
                if(!absent(i,true))return false;
                PairPathReport("GROUP_TRANSFER_RELEASE",ReadPairPath(actor),priorPaths[i].request,
                    priorPaths[i].generation,"ABSENT");
                return true;
            },
            [&](unsigned i){return absent(i,true);},
            [&](unsigned i){
                auto* actor=actors[i].get();auto& origin=origins[i];
                if(!absent(i,true))return false;
                phases[i]=PP::TransferPhase::UnlockAttempted;
                SetPairActorLocked(actor,false);
                if(!absent(i,false))return false;
                phases[i]=PP::TransferPhase::Normal;
                phases[i]=PP::TransferPhase::HoldAttempted;
                NativeGroupDontMove(actor,true);
                const auto s=ReadPairPath(actor);
                if(!originStable(i,actor)||!GroupOriginSameIdentity(actor,origin)||
                   !PP::TransferGroupHeld(currentRecord(s),priorPaths[i].id,s))return false;
                origin.held=true;phases[i]=PP::TransferPhase::GroupHeld;
                return AcquireGroupCollision(actor,origin,nativeFilter)&&held(i)&&WriteGroupOrigin(actor,origin,origin.target)&&held(i);
            },
            held,
            [&](){
                // Remove cached group controller agents before publishing the
                // editor leases. No physics-world lock nested under clock locks.
                if(nativeFilter){
                    for(unsigned i=0;i<count;++i)if(!held(i)||!GroupCollisionReady(actors[i].get(),origins[i]))return false;
                    if(!AcquireGroupContactCache(origins))return false;
                }
                // Reuse the existing capture mutex, native lease mutex and
                // release publication. Recheck every role before publication.
                std::scoped_lock motionLock(motionImportMutex_);
                std::scoped_lock leaseLock(groupNativeClocks.mutex);
                if(!validateCapture()||groupNativeClocks.count.load(std::memory_order_relaxed)||
                   !std::none_of(groupNativeClocks.entries.begin(),groupNativeClocks.entries.end(),
                    [](const auto& entry){return entry.id.actor!=0;})||
                   groupOriginRoles.Count()||
                   std::any_of(groupNativeOwners.begin(),groupNativeOwners.end(),[](const auto& row){return row.actor!=0;}))
                    return false;
                for(unsigned i=0;i<count;++i)if(!held(i)||!GroupCollisionReady(actors[i].get(),origins[i]))return false;
                groupNativeOwners=std::move(owners);
                groupOriginLeases=std::move(origins);groupOriginRoles=roster;
                groupOriginFailed=false;groupOriginRepairs=0;groupOriginLastRepair={};
                groupNativeClocks.entries=leases;
                groupNativeClocks.count.store(static_cast<unsigned>(count),std::memory_order_release);
                return true;
            },
            [&](unsigned i){
                auto* actor=actors[i].get();auto& origin=origins[i];
                // Never restore through an unproven native operation, changed
                // identity, provider, path, or displaced origin. Leave preview
                // paused on incomplete rollback (existing caller contract).
                if(phases[i]==PP::TransferPhase::GroupHeld){
                    if(!held(i))return false;
                    ReleaseGroupCollision(actor,origin);
                    NativeGroupDontMove(actor,false);
                    origin.held=false;
                    if(!absent(i,false))return false;
                    phases[i]=PP::TransferPhase::Normal;
                }
                if(phases[i]==PP::TransferPhase::Normal){
                    if(!absent(i,false))return false;
                    SetPairActorLocked(actor,true);
                    if(!absent(i,true))return false;
                    phases[i]=PP::TransferPhase::PairLocked;
                }
                if(phases[i]!=PP::TransferPhase::PairLocked||!absent(i,true))return false;
                const auto& prior=priorPaths[i];
                const auto& goal=prior.request.goal;
                if(!LockPairActorAtPosition(actor,{goal[0],goal[1],goal[2]},prior.request.yaw))return false;
                const auto s=ReadPairPath(actor);const auto now=currentRecord(s);
                const bool ok=originStable(i,actor)&&now.id==prior.id&&now.generation>prior.generation&&
                    PP::Owned(now,s)&&PP::MatchesRequest(s.path,prior.request);
                PairPathReport("GROUP_TRANSFER_ROLLBACK",s,prior.request,now.generation,ok?"REACQUIRED":"INCOMPLETE");
                return ok;
            },ready,failure,restored);
        if(!transferred){
            for(unsigned i=0;i<count;++i)ReleaseGroupCollision(actors[i].get(),origins[i]);
            const char* detail="ROLE PLACEMENT OWNER CHANGED";
            switch(failure){
                case PP::TransferFailure::Release:detail="PAIR PATH RELEASE NOT PROVEN";break;
                case PP::TransferFailure::StrictAdmission:detail="STRICT GROUP PLACEMENT ADMISSION FAILED";break;
                case PP::TransferFailure::Hold:detail="ROLE PLACEMENT TRANSFER FAILED";break;
                case PP::TransferFailure::Verify:detail="ROLE CHANGED BEFORE COMMIT";break;
                case PP::TransferFailure::Publish:detail="BATCH LEASE ADMISSION CHANGED";break;
                default:break;
            }
            if(!restored)pairAlignmentApplied_=false;
            reason=restored?std::string(detail):std::string("ROLLBACK_INCOMPLETE / ")+detail;
            spdlog::warn("CINEMA_GROUP_PREVIEW transfer=REJECTED roles={} rollback={} graphReset=0 clockMutation=0",
                count,restored?"RESTORED_OR_UNTOUCHED":"INCOMPLETE");
            return false;
        }
        pairOStimSpeed={}; // ownership transferred atomically with existing group registry
        previewClock.Clear(); // existing editor leases now own the exact roles
        // No ReleaseOwnedPair/RestorePairAlignment: both would destroy
        // ownership we have just transferred to the existing group registry.
        ownsPairGraphEvents_=false;pairOwnedCount_=0;
        pairOwnedHandles_={};pairOwnedFormIds_={};pairOwnedEvents_={};
        pairOwnedStageFamily_.clear();pairOwnedStage_=0;
        pairAlignmentBackup_={};pairAlignmentApplied_=false;
        CancelPendingPair("GROUP_PREVIEW_COMMITTED");CancelPendingPlay("GROUP_PREVIEW_COMMITTED");
        selectedGlobal_=-1;runState_=AnimationPlayerRunState::Idle;
        ClearPauseTarget();
        spdlog::info("CINEMA_GROUP_PREVIEW transfer=COMMITTED roles={} sharedTime={:.6f} graphReset=0 placementPreserved=1",
            count,sharedTime);
        return true;
    }

    bool AnimationPlayerRuntime::DetachVerifiedNativeGraph(std::uint32_t id) noexcept
    {
        try{
            if(GroupNativeGraphValid(id))return true;
            if(!id||id!=actorFormId_||!ownsGraphEvent_||!motionEditorHandoff_||
                !nativeEditorClockArmed_.load(std::memory_order_acquire)||
                !pauseRequested_.load(std::memory_order_acquire)||
                !motionPreview_||!motionPreviewLive_||!motionPreview_->failure.empty()||
                motionPreview_->continuation||ownedClipFile_.empty()||ownedEvent_.empty())return false;
            auto actor=actorHandle_.get();
            if(!actor||!actor->Get3D()||IsProviderParticipant(actor.get()))return false;
            auto* character=nativeEditorCharacter_.load(std::memory_order_acquire);
            auto* generator=nativeEditorGenerator_.load(std::memory_order_acquire);
            if(!character||!generator||ResolveActorCharacter(actor.get())!=character)return false;
            auto row=std::find_if(groupNativeOwners.begin(),groupNativeOwners.end(),[](auto& o){return !o.actor;});
            if(row==groupNativeOwners.end())return false;
            GroupNativeOwner next;next.actor=id;next.handle=actorHandle_;next.root=actor->Get3D();
            if(!actor->GetAnimationGraphManager(next.graphManager)||!next.graphManager)return false;
            next.path=ownedClipFile_;next.event=ownedEvent_;next.weaponCaptured=weaponBaselineCaptured_;next.weapon=weaponBaselineState_;
            const auto now=MotionClock::now();
            {
                std::scoped_lock lock(motionImportMutex_);
                if(motionGenerator_!=generator||!motionAnimation_||motionPreview_->sample!=motionSample_||
                    now-motionSeen_>std::chrono::milliseconds(500))return false;
                GroupNativeLeasePolicy::Identity identity{id,reinterpret_cast<std::uintptr_t>(character),
                    reinterpret_cast<std::uintptr_t>(generator),reinterpret_cast<std::uintptr_t>(motionAnimation_)};
                if(!groupNativeClocks.Add(identity,motionPreview_->clip.duration,
                    nativeEditorClock_.load(std::memory_order_acquire),now))return false;
            }
            *row=std::move(next);
            // Graph remains paused by the actor-qualified lease. Never send a
            // reset event during transfer to a different Muse.
            nativeEditorClockArmed_.store(false,std::memory_order_release);
            nativeEditorCharacter_.store(nullptr,std::memory_order_release);
            nativeEditorGenerator_.store(nullptr,std::memory_order_release);
            motionEditorHandoff_=false;ClearPauseTarget();ClearMotionPlayback();
            ownsGraphEvent_=false;ownedNativeIdleFormId_=0;ownedEvent_.clear();ownedClipFile_.clear();
            weaponBaselineCaptured_=false;runState_=AnimationPlayerRunState::Idle;
            spdlog::info("CINEMA_GROUP_NATIVE park=PASS actor={:08X} graph=0x{:X} source='{}' leases={} resetSent=0",
                id,reinterpret_cast<std::uintptr_t>(character),row->path,groupNativeClocks.count.load());
            return true;
        }catch(const std::exception& e){spdlog::warn("CINEMA_GROUP_NATIVE park=FAILED actor={:08X} reason='{}'",id,e.what());return false;}
    }

    bool AnimationPlayerRuntime::GroupNativeGraphValid(std::uint32_t id) const noexcept
    {
        const auto lease=groupNativeClocks.Read(id);if(!lease)return false;
        const auto row=std::find_if(groupNativeOwners.begin(),groupNativeOwners.end(),[&](auto& o){return o.actor==id;});
        if(row==groupNativeOwners.end())return false;
        auto actor=row->handle.get();
        return actor&&actor->GetFormID()==id&&actor->Get3D()==row->root&&!IsProviderParticipant(actor.get())&&
            reinterpret_cast<std::uintptr_t>(ResolveActorCharacter(actor.get()))==lease->id.character&&
            GraphNow()-lease->seen<std::chrono::milliseconds(750);
    }

    std::string AnimationPlayerRuntime::GroupNativeGraphSource(std::uint32_t id) const
    {
        if(!groupNativeClocks.Read(id))return {};
        for(const auto& o:groupNativeOwners)if(o.actor==id)return o.path;
        return {};
    }

    bool CommitGroupNativePauseClock(const std::array<std::uint32_t,8>& actors,std::size_t count,float time) noexcept {
        if(!count||count>actors.size())return false;
        std::array<GroupNativeLeasePolicy::Identity,8> expected{};
        auto& runtime=AnimationPlayerRuntime::GetSingleton();
        for(std::size_t i=0;i<count;++i){
            if(!runtime.GroupNativeGraphValid(actors[i]))return false;
            const auto lease=groupNativeClocks.Read(actors[i]);
            if(!lease||!lease->id.Valid())return false;
            expected[i]=lease->id;
        }
        if(const auto now=GraphClock::now(),held=GraphNow();now>held)ShiftGroupLeases(now,now-held); // Publish reads the wall clock
        return PauseNativeClock::Publish(groupNativeClocks,expected,count,time);
    }

    void AnimationPlayerRuntime::SetActorNativeEditorClock(std::uint32_t id,float seconds) noexcept
    {
        if(groupNativeClocks.SetTime(id,seconds))return;
        if(id==actorFormId_)SetNativeEditorClock(seconds);
    }

    bool AnimationPlayerRuntime::GroupNativeCharacterPaused(const RE::hkbContext& context) const noexcept
    {
        const auto character=reinterpret_cast<std::uintptr_t>(context.character);
        if(!character||!groupNativeClocks.count.load(std::memory_order_acquire))return false;
        const auto now=GraphNow();
        std::scoped_lock lock(groupNativeClocks.mutex);
        return std::any_of(groupNativeClocks.entries.begin(),groupNativeClocks.entries.end(),[&](const auto& lease){
            return lease.id.character==character&&now-lease.seen<std::chrono::milliseconds(750);
        });
    }

    bool AnimationPlayerRuntime::ApplyGroupNativeClock(RE::hkbClipGenerator* clip,const RE::hkbContext& context) noexcept
    {
        if(!groupNativeClocks.count.load(std::memory_order_acquire)||!clip||!context.character)return false;
        const auto* control=clip->animationControl.get();
        const auto* binding=control&&control->binding?control->binding:clip->binding;
        const auto* animation=binding?binding->animation.get():nullptr;
        auto lease=groupNativeClocks.Apply(reinterpret_cast<std::uintptr_t>(context.character),
            reinterpret_cast<std::uintptr_t>(clip),reinterpret_cast<std::uintptr_t>(animation),GraphNow(),
            [&](float time){clip->localTime=time;clip->time=time;});
        if(!lease)return false;
        if(lease->updates<=3||lease->updates%300==0)
            spdlog::info("CINEMA_GROUP_NATIVE clock=APPLIED actor={:08X} time={:.6f} updates={} generator=0x{:X}",
                lease->id.actor,lease->time,lease->updates,lease->id.generator);
        return true;
    }

    void AnimationPlayerRuntime::ValidateGroupNativeGraphs() noexcept
    {
        if(!groupNativeClocks.count.load(std::memory_order_acquire))return;
        for(auto& row:groupNativeOwners)if(row.actor&&groupNativeClocks.Read(row.actor)&&!GroupNativeGraphValid(row.actor)){
            // Provider or replacement graph wins. Do not reset or write it.
            groupNativeClocks.Remove(row.actor);
            spdlog::warn("CINEMA_GROUP_NATIVE lease=LOST actor={:08X} authoringRetained=1 foreignGraphPreserved=1",row.actor);
        }
    }

    void AnimationPlayerRuntime::ReleaseGroupNativeGraphs() noexcept
    {
        for(auto& row:groupNativeOwners){
            if(!row.actor)continue;
            const auto lease=groupNativeClocks.Read(row.actor);
            auto actor=row.handle.get();
            const bool own=lease&&actor&&actor->Get3D()==row.root&&!IsProviderParticipant(actor.get())&&
                reinterpret_cast<std::uintptr_t>(ResolveActorCharacter(actor.get()))==lease->id.character&&
                GraphNow()-lease->seen<std::chrono::milliseconds(750);
            groupNativeClocks.Remove(row.actor);
            bool accepted=false;
            if(own){
                const auto* event=NativePoseInjectorRoute::IsEvent(row.event)?"CinemaPoseStop":kHumanResetEvent.data();
                accepted=actor->NotifyAnimationGraph(RE::BSFixedString(event));
                RestoreOStimSpeed(row.ostimSpeed);
                if(row.weaponCaptured)QueueWeaponGraphReconcile(row.handle,row.actor,row.weapon,"GROUP_NATIVE_RELEASE");
            }
            spdlog::info("CINEMA_GROUP_NATIVE release actor={:08X} own={} accepted={} foreignPreserved={}",row.actor,own,accepted,!own);
            row={};
        }
    }

    void AnimationPlayerRuntime::SetNativeEditorClock(float seconds) noexcept
    {
        if (std::isfinite(seconds) && seconds>=0.0F)
            nativeEditorClock_.store(seconds,std::memory_order_release);
    }

    void AnimationPlayerRuntime::ApplyNativeEditorClock(RE::hkbClipGenerator* clip,
        const RE::hkbContext& context) noexcept
    {
        if(ApplyGroupNativeClock(clip,context))return;
        if (!nativeEditorClockArmed_.load(std::memory_order_acquire) ||
            !pauseRequested_.load(std::memory_order_acquire) ||
            !clip || !context.character ||
            nativeEditorGenerator_.load(std::memory_order_acquire)!=clip ||
            nativeEditorCharacter_.load(std::memory_order_acquire)!=context.character) return;
        const float requested=nativeEditorClock_.load(std::memory_order_acquire);
        if (!std::isfinite(requested) || requested<0.0F) return;
        // hkbClipGenerator::Update owns both times. Only touch this exact owned
        // paused generator during its Update hook; no external pointer writing.
        clip->localTime=requested;
        clip->time=requested;
        const auto updates=nativeEditorClockUpdates_.fetch_add(1,std::memory_order_relaxed);
        if (updates<3 || updates%600==0)
            spdlog::info("CINEMA_MOTION parity=NATIVE_CLOCK_APPLIED sample={} clock={:.5f} generator=0x{:X} graphCharacter=0x{:X}",
                updates,requested,reinterpret_cast<std::uintptr_t>(clip),
                reinterpret_cast<std::uintptr_t>(context.character));
    }

    void ProviderClockArm(const RE::hkbClipGenerator* generator,const RE::hkbCharacter* character,float time) noexcept
    {
        if(!generator||!character||!std::isfinite(time)||time<0.0F)return;
        const auto now=ProviderClockNowMs();
        // F3l R11: the editor went from one actor of the scene to another and the clock was not released in between. All clips
        // stand still at one frame. Each keeps its own place in the scene as it would run without the editor (base and since);
        // that place counts when the editor closes, not now.
        // The clock rests while the table changes; at the next graph update all clips are back on the frame.
        const auto* left=providerClock.generator.load(std::memory_order_acquire);
        const auto* leftCharacter=providerClock.character.load(std::memory_order_acquire);
        const bool handover=left&&providerClock.armed.exchange(false,std::memory_order_acq_rel);
        float base=generator->localTime;
        long long since=now;
        bool known=false; // F3l R21: the place of this clip in the scene, from the time that it was held before
        if(handover){
            const float leftBase=providerClock.armedLocalTime.load(std::memory_order_acquire);
            const auto leftMs=providerClock.armedMs.load(std::memory_order_acquire);
            if(left==generator){base=leftBase;since=leftMs;known=true;}
            for(auto& e:providerClock.partnerClips){
                const auto* clip=e.clip.load(std::memory_order_acquire);
                if(!clip)continue;
                if(clip==generator){
                    base=e.base.load(std::memory_order_acquire);since=e.firstMs.load(std::memory_order_acquire);known=true;
                }else if(clip!=left&&now-e.seenMs.load(std::memory_order_acquire)<=5000)continue;
                e.clip.store(nullptr,std::memory_order_release); // the clip edited from now on, or one that is gone
                e.pendingResync.store(false,std::memory_order_release);
            }
            if(left!=generator)for(auto& e:providerClock.partnerClips){
                if(e.clip.load(std::memory_order_acquire))continue;
                e.base.store(leftBase,std::memory_order_release);
                e.firstMs.store(leftMs,std::memory_order_release);
                e.seenMs.store(now,std::memory_order_release);
                e.pendingResync.store(true,std::memory_order_release);
                e.clip.store(left,std::memory_order_release); // the clip edited so far follows as a partner
                break;
            }
        }
        providerClock.resync.store(false,std::memory_order_release);
        providerClock.adoptBase.store(!known,std::memory_order_release);
        providerClock.generator.store(generator,std::memory_order_release);
        providerClock.character.store(character,std::memory_order_release);
        providerClock.time.store(time,std::memory_order_release);
        providerClock.armedLocalTime.store(base,std::memory_order_release);
        providerClock.armedMs.store(since,std::memory_order_release);
        providerClock.setMs.store(now,std::memory_order_release);
        providerClock.lastAppliedMs.store(now,std::memory_order_release);
        providerClock.applied.store(0U,std::memory_order_relaxed);
        providerClock.partnerResync.store(false,std::memory_order_release);
        for(auto& p:providerClock.partners){
            if(!handover)p.store(nullptr,std::memory_order_release);
            else if(p.load(std::memory_order_acquire)==character)p.store(leftCharacter,std::memory_order_release);
        }
        if(!handover)for(auto& e:providerClock.partnerClips){
            e.clip.store(nullptr,std::memory_order_release);
            e.pendingResync.store(false,std::memory_order_release);
        }
        providerClock.partnerApplied.store(0U,std::memory_order_relaxed);
        providerClock.armed.store(true,std::memory_order_release);
        spdlog::info("CINEMA_PROVIDER_CLOCK arm=PASS generator=0x{:X} clock={:.5f} handover={} base={:.4f} sinceMs={} graphMutation=0",
            reinterpret_cast<std::uintptr_t>(generator),time,handover?1:0,base,now-since);
    }
    // F3l R21: for an actor whose body clip is not known here, such as one with a New Pose. The clip is taken at the next graph
    // update, by the rule for a clip that the scene made anew, and its place in the scene with it.
    void ProviderClockArmActor(const RE::hkbCharacter* character,float time) noexcept
    {
        if(!character||!std::isfinite(time)||time<0.0F||providerClock.armed.load(std::memory_order_acquire))return;
        const auto now=ProviderClockNowMs();
        providerClock.resync.store(false,std::memory_order_release);
        providerClock.partnerResync.store(false,std::memory_order_release);
        for(auto& p:providerClock.partners)p.store(nullptr,std::memory_order_release);
        for(auto& e:providerClock.partnerClips){
            e.clip.store(nullptr,std::memory_order_release);
            e.pendingResync.store(false,std::memory_order_release);
        }
        providerClock.generator.store(nullptr,std::memory_order_release);
        providerClock.character.store(character,std::memory_order_release);
        providerClock.time.store(time,std::memory_order_release);
        providerClock.armedLocalTime.store(time,std::memory_order_release);
        providerClock.armedMs.store(now,std::memory_order_release);
        providerClock.adoptBase.store(false,std::memory_order_release);
        providerClock.setMs.store(now,std::memory_order_release);
        providerClock.lastAppliedMs.store(now-1000,std::memory_order_release); // nothing is driven yet, so take it at once
        providerClock.applied.store(0U,std::memory_order_relaxed);
        providerClock.partnerApplied.store(0U,std::memory_order_relaxed);
        providerClock.armed.store(true,std::memory_order_release);
        spdlog::info("CINEMA_PROVIDER_CLOCK arm=PASS generator=NEXT_UPDATE clock={:.5f} graphMutation=0",time);
    }
    void ProviderClockSetPartners(const RE::hkbCharacter* a,const RE::hkbCharacter* b,const RE::hkbCharacter* c) noexcept
    {
        const RE::hkbCharacter* list[3]={a,b,c};
        for(std::size_t i=0;i<3;++i)providerClock.partners[i].store(list[i],std::memory_order_release);
        spdlog::info("CINEMA_PROVIDER_CLOCK partners count={}",(a?1:0)+(b?1:0)+(c?1:0));
    }
    void ProviderClockSet(float time) noexcept
    {
        if(!providerClock.armed.load(std::memory_order_acquire)||!std::isfinite(time)||time<0.0F)return;
        providerClock.time.store(time,std::memory_order_release);
        providerClock.setMs.store(ProviderClockNowMs(),std::memory_order_release);
    }
    void ProviderClockTouch() noexcept
    {
        if(providerClock.armed.load(std::memory_order_acquire))
            providerClock.setMs.store(ProviderClockNowMs(),std::memory_order_release);
    }
    bool ProviderClockActive() noexcept{return providerClock.armed.load(std::memory_order_acquire);}
    void ProviderClockDisarm(const char* reason) noexcept
    {
        if(!providerClock.armed.exchange(false,std::memory_order_acq_rel))return;
        providerClock.resync.store(true,std::memory_order_release);
        providerClock.partnerResync.store(true,std::memory_order_release);
        spdlog::info("CINEMA_PROVIDER_CLOCK disarm=PASS reason={}",reason?reason:"?");
    }

    float AnimationPlayerRuntime::FilterClipTimestep(RE::hkbClipGenerator*, const RE::hkbContext& context, float dt) const noexcept
    {
        if(GroupNativeCharacterPaused(context))return 0.0F;
        if (!pauseRequested_.load(std::memory_order_acquire)) return dt;
        for (const auto& target : pauseCharacters_) {
            auto* character = target.load(std::memory_order_acquire);
            if (character && context.character == character) return 0.0F;
        }
        return dt;
    }

    namespace {
        std::unordered_map<std::string,std::string> frameworkRegisteredPaths;
        std::string FrameworkRegisteredKey(std::uint32_t pack,std::uint32_t row,std::string_view identity){
            return std::to_string(pack)+":"+std::to_string(row)+":"+std::string(identity);
        }
    }
    std::string FrameworkRegisteredPath(std::uint32_t pack,std::uint32_t row,std::string_view identity){
        const auto it=frameworkRegisteredPaths.find(FrameworkRegisteredKey(pack,row,identity));
        return it==frameworkRegisteredPaths.end()?std::string{}:it->second;
    }
    bool AnimationPlayerRuntime::ReadNativeLibrary(std::vector<NativeLibraryPackView>& out) const
    {
        if (!CatalogReady()) return false;
        std::vector<NativeLibraryPackView> rows;
        frameworkRegisteredPaths.clear();
        rows.reserve(nativePackCount_);
        for (std::size_t i=0;i<std::min(nativePackCount_,packs_.size());++i) {
            const auto& pack=packs_[i];
            if(pack.posePackage)continue;
            NativeLibraryPackView view{pack.name,{},static_cast<std::uint32_t>(i)};
            view.rows.reserve(pack.allRows.size());
            for(const auto& row:pack.allRows){
                std::string identity=row.label;
                if(row.pair&&row.itemIndex<pack.pairScenes.size()){
                    const auto& pair=pack.pairScenes[row.itemIndex];
                    identity=pair.key+" / "+pair.sceneId+" / "+row.label;
                }else if(!row.pair&&row.itemIndex<pack.animations.size()){
                    const auto& entry=pack.animations[row.itemIndex];
                    identity=entry.eventName+" / "+entry.fileName+" / "+row.label;
                    if(entry.sourceLine&&!entry.savedPose&&!entry.nativeIdleFormId&&!entry.eventName.empty()&&
                       GameplayAnimation::Fold(pack.sourcePath.filename().string()).starts_with("fnis_")){
                        auto path=GameplayAnimation::Fold(entry.fileName);
                        if(!path.starts_with("animations\\")&&path.find('\\')==std::string::npos)
                            path="animations\\"+GameplayAnimation::Fold(pack.sourcePath.parent_path().filename().string())+"\\"+path;
                        if(path.starts_with("animations\\")&&path.ends_with(".hkx"))
                            frameworkRegisteredPaths.emplace(FrameworkRegisteredKey(static_cast<std::uint32_t>(i),static_cast<std::uint32_t>(view.rows.size()),identity),std::move(path));
                    }
                }
                view.rows.push_back({row.label,row.pair,std::move(identity)});
            }
            rows.push_back(std::move(view));
        }
        out.swap(rows);
        return true;
    }

    bool AnimationPlayerRuntime::NativeLibraryRevealed(std::uint32_t pack,std::uint32_t row,std::uint32_t actor) const noexcept
    {
        return CatalogReady()&&editorOpen_&&!providerLocked_&&!poseLoadBrowser_&&actor&&actorFormId_==actor&&
            runState_==AnimationPlayerRunState::Idle&&!ownsGraphEvent_&&!ownsPairGraphEvents_&&!libraryPlaying_&&
            pendingPlayGlobal_<0&&pendingPairGlobal_<0&&pendingPairFinalGlobal_<0&&
            catalogView_==AnimationCatalogView::Animations&&filter_==AnimationBrowserFilter::All&&
            currentPack_==pack&&pack<nativePackCount_&&pack<packs_.size()&&row<packs_[pack].allRows.size()&&page_==row;
    }

    bool AnimationPlayerRuntime::RevealNativeLibrary(std::uint32_t pack,std::uint32_t row,std::uint32_t actor) noexcept
    {
        // Reveal is navigation only. An active or pending preview owns its
        // current catalog selection; never cancel or steal that ownership.
        if(!CatalogReady()||!editorOpen_||providerLocked_||poseLoadBrowser_||!actor||actorFormId_!=actor||
            runState_!=AnimationPlayerRunState::Idle||ownsGraphEvent_||ownsPairGraphEvents_||libraryPlaying_||
            pendingPlayGlobal_>=0||pendingPairGlobal_>=0||pendingPairFinalGlobal_>=0||
            pack>=nativePackCount_||pack>=packs_.size()||packs_[pack].posePackage||row>=packs_[pack].allRows.size()){
            spdlog::info("CINEMA_LIBRARY_REVEAL result=REJECTED pack={} row={} actor={:08X}",pack,row,actor);
            return false;
        }
        // Use the same native browser state and published rows as SelectSlot.
        // Do not call PlaySelected, SelectSlot, BindActor or any graph event.
        filter_=AnimationBrowserFilter::All;
        catalogView_=AnimationCatalogView::Animations;
        currentPack_=pack;page_=row;selectedGlobal_=-1;
        for(std::size_t i=0;i<FilteredPackCount();++i)if(FilteredPackIndex(i)==pack){
            packScrollOffset_=static_cast<std::uint32_t>(i);break;
        }
        Bump("Library row revealed: "+packs_[pack].allRows[row].label);
        spdlog::info("CINEMA_LIBRARY_REVEAL result=READY pack={} row={} actor={:08X} item={} paired={} playback=UNCHANGED",
            pack,row,actor,packs_[pack].allRows[row].itemIndex,packs_[pack].allRows[row].pair);
        return true;
    }

    AnimationPlayerSnapshot AnimationPlayerRuntime::Snapshot() const
    {
        AnimationPlayerSnapshot out{};
        out.editorOpen = editorOpen_;
        out.active = ownsGraphEvent_ || ownsPairGraphEvents_ || libraryPlaying_;
        out.canEditPose = CanEditCurrentPose();
        out.poseLoadBrowser = poseLoadBrowser_;
        out.paused = runState_ == AnimationPlayerRunState::Paused;
        out.pairPlaying = ownsPairGraphEvents_;
        out.pairAlignmentApplied = pairAlignmentApplied_;
        out.pairA1FormId = pairActorFormIds_[0];
        out.pairA2FormId = pairActorFormIds_[1];
        out.pairA1Label = pairActorLabels_[0];
        out.pairA2Label = pairActorLabels_[1];
        out.pairA1Ready = ResolvePairActor(0) != nullptr;
        out.pairA2Ready = ResolvePairActor(1) != nullptr;
        out.providerLocked = providerLocked_;
        out.runState = runState_;
        out.catalogView = catalogView_;
        out.catalogBuildState = catalogBuildState_.load(std::memory_order_acquire);
        out.filter = filter_;
        out.actorFormId = actorFormId_;
        out.actorLabel = actorLabel_;
        out.currentLabel = currentLabel_;
        out.status = status_;
        out.page = page_;
        out.indexedLists = indexedLists_.load(std::memory_order_acquire);
        out.indexedAnimations = indexedAnimations_.load(std::memory_order_acquire);
        out.catalogPackCount = catalogPackCount_.load(std::memory_order_acquire);
        out.catalogAnimationCount = catalogAnimationCount_.load(std::memory_order_acquire);
        out.pairGroupCount = pairGroupCount_.load(std::memory_order_acquire);
        out.pairMemberCount = pairMemberCount_.load(std::memory_order_acquire);

        if (out.catalogBuildState == AnimationCatalogBuildState::Indexing) {
            out.browserLabel = "INDEXING...";
            out.status =
                "INDEXING FNIS: " + std::to_string(out.indexedLists) +
                " LISTS / " + std::to_string(out.indexedAnimations) + " ANIMS";
            out.page = 0;
            out.pageCount = 1;
            out.slotCount = 0;
            out.selectedSlot = -1;
            out.revision = revision_.load(std::memory_order_acquire);
            return out;
        }
        if (out.catalogBuildState == AnimationCatalogBuildState::Failed) {
            out.browserLabel = "CATALOG ERROR";
            out.status = "FNIS INDEX FAILED";
            out.page = 0;
            out.pageCount = 1;
            out.slotCount = 0;
            out.selectedSlot = -1;
            out.revision = revision_.load(std::memory_order_acquire);
            return out;
        }
        if (out.catalogBuildState != AnimationCatalogBuildState::Ready) {
            out.browserLabel = "CATALOG STARTING";
            out.page = 0;
            out.pageCount = 1;
            out.slotCount = 0;
            out.selectedSlot = -1;
            out.revision = revision_.load(std::memory_order_acquire);
            return out;
        }

        if (out.status.starts_with("INDEXING") || out.status == "ANIMATION CATALOG STARTING") {
            out.status =
                "CACHE READY: " + std::to_string(out.catalogPackCount) +
                " PACKS / " + std::to_string(out.catalogAnimationCount) + " ANIMS";
        }

        std::size_t itemCount = 0;
        if (catalogView_ == AnimationCatalogView::Packs) {
            itemCount = FilteredPackCount();
            if (!itemCount && poseLoadBrowser_) out.status = "NO SAVED POSES";
            out.browserLabel = poseLoadBrowser_ ? "POSE PACKAGES" : "PACKS";
        } else if (currentPack_ < packs_.size()) {
            itemCount = RowCount(packs_[currentPack_]);
            out.browserLabel = packs_[currentPack_].name;
            out.visibleSoloCount = static_cast<std::uint32_t>(packs_[currentPack_].soloRows.size());
            out.visiblePairSceneCount = static_cast<std::uint32_t>(packs_[currentPack_].pairRows.size());
        }

        // HF7A keeps the snapshot ABI but changes page/pageCount into a
        // one-row scrolling window. This removes user-facing pagination while
        // preserving the existing command payload and hide/show state model.
        const auto maxOffset = itemCount > 0U ? itemCount - 1U : 0U;
        out.pageCount = static_cast<std::uint32_t>(maxOffset + 1U);
        out.page = std::min<std::uint32_t>(page_, static_cast<std::uint32_t>(maxOffset));

        const auto begin = static_cast<std::size_t>(out.page);
        if (begin < itemCount) {
            out.slotCount = static_cast<std::uint32_t>(
                std::min<std::size_t>(kSlotsPerPage, itemCount - begin));
            for (std::size_t i = 0; i < out.slotCount; ++i) {
                if (catalogView_ == AnimationCatalogView::Packs) {
                    const auto actualPack = FilteredPackIndex(begin + i);
                    if (actualPack >= packs_.size()) continue;
                    const auto& pack = packs_[actualPack];
                    const auto scenes = RowCount(pack);
                    out.slotLabels[i] = pack.name + "  [" + std::to_string(scenes) + "]";
                } else {
                    const auto* row = RowAt(begin + i);
                    if (row) out.slotLabels[i] = row->label;
                }
            }
        }

        if (catalogView_ == AnimationCatalogView::Animations &&
            selectedGlobal_ >= 0) {
            const auto selected = static_cast<std::size_t>(selectedGlobal_);
            if (selected >= begin && selected < begin + kSlotsPerPage) {
                out.selectedSlot =
                    static_cast<std::int32_t>(selected - begin);
            }
            out.selectedPairScene = PairAt(selected) != nullptr;
        }

        out.revision = revision_.load(std::memory_order_acquire);
        return out;
    }

}
