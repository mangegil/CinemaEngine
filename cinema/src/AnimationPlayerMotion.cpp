#include <bit>
#include "ProviderCaptureIdentity.h"
#include "Control/NativePinBakeClock.h"
#include "OStimRoleRoutes.h"
#include "RegisteredClipIdentity.h"
#include "PlayedClip.h"
#include "Control/NativePoseInjectorRoute.h"
#include "Control/AnimationPlayerRuntime.h"
#include "Control/ActorPoseRuntime.h"
#include "Control/PoseBoneScrollPolicy.h"
#include "Control/GameplayAnimationCatalog.h"
#include "Control/PoseScaleProjection.h"
#include "Control/PoseProjectFile.h"
#include "ResizedSource.h"
#include "NativeClipLength.h"
#include "Control/SpecialistExport.h"
#include "Control/NativeSamplePolicy.h"
#include <limits>
#include "RE/H/hkbAnimationBindingSet.h"
#include "RE/H/hkbCharacterSetup.h"
#include "RE/H/hkbCharacterData.h"
#include "RE/H/hkbCharacterStringData.h"
#include <Windows.h>
#include "RE/A/AnimationFileManagerSingleton.h"
#include "RE/B/BSString.h"
#include "Control/OarAnimationsAPI.h"
#include "RE/H/hkbBehaviorGraph.h"

#include "RE/H/hkaAnimation.h"
#include "RE/H/hkaAnimationBinding.h"
#include "RE/H/hkbClipGenerator.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <array>

namespace Cinema::Runtime { std::array<std::uint32_t,3> ProviderPresentationRoster() noexcept; }
namespace Cinema::Control { std::string GroupRoleLoadRefusal(); std::string GroupLengthText(std::uint32_t,double); } // F3l R19
namespace Cinema::Control
{
    void MarkUnifiedAmbientOrigin(const ActorPoseRuntime&,std::uint32_t,std::uint64_t) noexcept;
    void ProviderClockArm(const RE::hkbClipGenerator*,const RE::hkbCharacter*,float) noexcept;
    void ProviderClockSetPartners(const RE::hkbCharacter*,const RE::hkbCharacter*,const RE::hkbCharacter*) noexcept;
    void ProviderClockDisarm(const char*) noexcept;
    void ProviderClockArmActor(const RE::hkbCharacter*,float) noexcept; // F3l R21
    bool ProviderClockActive() noexcept;
    void ProviderRoleAutoCaptureStep(std::uint32_t) noexcept;
    int PreviewClockCaptureState(std::string&);
    bool PreviewClockCaptureFrozen() noexcept;
    namespace {
        struct ProviderAmbientRequest {
            Runtime::ProviderCaptureIdentity identity;
            std::uint32_t actor{};
            std::uint64_t editorSession{};
            RE::NiAVObject* root{};
            RE::hkbCharacter* character{};
        };
        ProviderAmbientRequest providerAmbient;
        // Hook lane: only witness the sampled binding; no provider mutation.
        std::atomic<bool> providerAmbientSampling{};
        std::atomic<const RE::hkaAnimation*> providerAmbientAnimation{};
        // Edit Current capture: deferral while the world is paused, plus
        // per-request counters. Observation only; no capture gate reads them.
        struct AmbientDiag {
            std::atomic<bool> pending{},paused{},deferred{};
            std::atomic<std::uint32_t> callbacks{},pausedCallbacks{},rejectClip{},
                rejectBinding{},rejectTracks{},samples{},sampleFailures{},deferrals{};
            void Begin() noexcept {
                paused=false;deferred=false;callbacks=0;pausedCallbacks=0;rejectClip=0;
                rejectBinding=0;rejectTracks=0;samples=0;sampleFailures=0;deferrals=0;pending=true;
            }
            void Finish(const char* outcome) noexcept {
                if(!pending.exchange(false))return;
                spdlog::info("CINEMA_MOTION ambientDiag outcome={} callbacks={} pausedCallbacks={} rejectClip={} rejectBinding={} rejectTracks={} samples={} sampleFailures={} deferrals={}",
                    outcome,callbacks.load(),pausedCallbacks.load(),rejectClip.load(),rejectBinding.load(),
                    rejectTracks.load(),samples.load(),sampleFailures.load(),deferrals.load());
            }
        } ambientDiag;
        constexpr std::string_view kCaptureWaiting{"PAUSED / RESUME TO CAPTURE"};
        constexpr std::string_view kCaptureResumed{"CAPTURE RESUMED"};
        struct ProviderDraftWitness {
            ProviderAmbientRequest request;
            std::string path;
            const RE::hkbClipGenerator* generator{};
            const RE::hkaAnimation* animation{};
            std::int64_t seen{};
        };
        std::mutex providerDraftMutex;
        ProviderDraftWitness providerDraft;
        std::atomic<RE::hkbCharacter*> providerDraftCharacter{};

    }
    namespace
    {
        struct ExactInterleavedWitness {
            std::uint64_t serial{},sample{};
            StaticPoseHkx::Clip clip;
        };
        // Guarded by the existing motionImportMutex_; no Havok pointer is retained.
        std::optional<ExactInterleavedWitness> exactInterleaved;
        // SE 1.5.97 CommonLib layout: hkaAnimation::annotationTracks at
        // 0x28, track=24 bytes, event=16 bytes. Copy while the existing
        // binding is owned; retain neither the array nor any text pointer.
        bool CopyNativeAnnotations(const RE::hkaAnimation& animation,std::uint32_t tracks,
            float duration,std::vector<Annotations::Event>& output,std::vector<std::string>* names=nullptr){
            static_assert(sizeof(RE::hkaAnimation)==0x38);
            static_assert(sizeof(RE::hkaAnnotationTrack)==24);
            static_assert(sizeof(RE::hkaAnnotationTrack::Annotation)==16);
            struct Array {std::uintptr_t data;std::int32_t count;std::uint32_t capacity;};
            struct Track {std::uintptr_t name;Array events;};
            struct NativeEvent {float time;std::uint32_t pad;std::uintptr_t text;};
            static_assert(sizeof(Array)==16&&sizeof(Track)==24&&sizeof(NativeEvent)==16);
            const auto read=[](std::uintptr_t at,void* p,std::size_t n){
                SIZE_T got{};return at&&n&&ReadProcessMemory(GetCurrentProcess(),
                    reinterpret_cast<const void*>(at),p,n,&got)&&got==n;
            };
            const auto arrayValid=[](const Array& a,std::uint32_t cap){
                return a.count>=0&&static_cast<std::uint32_t>(a.count)<=cap&&
                    static_cast<std::uint32_t>(a.count)<=(a.capacity&0x3fffffffU)&&
                    (!a.count||(a.data&&a.data%8==0));
            };
            Array a{};
            if(!read(reinterpret_cast<std::uintptr_t>(&animation.annotationTracks),&a,sizeof(a))||
                !arrayValid(a,StaticPoseHkx::kMaxTracks))return false;
            std::vector<Track> raw(static_cast<std::size_t>(a.count));
            if(!raw.empty()&&!read(a.data,raw.data(),raw.size()*sizeof(Track)))return false;
            // In oversized anonymous bindings the authored annotation-track
            // names are the only track identities. Capture while Havok owns
            // the animation, never retain a pointer past the callback.
            if(names){
                names->clear();
                if(raw.size()==tracks){
                    std::vector<std::string> copied;copied.reserve(raw.size());
                    for(const auto& t:raw){
                        const auto at=t.name&~std::uintptr_t{1};
                        std::string name;bool terminated=false;
                        if(at)for(std::size_t off=0;off<=1024;){
                            std::array<char,64> chunk{};
                            auto step=std::min(chunk.size(),1025-off);
                            if(!read(at+off,chunk.data(),step)){
                                step=1;if(!read(at+off,chunk.data(),1))break;
                            }
                            for(std::size_t i=0;i<step;++i){
                                if(!chunk[i]){terminated=true;break;}
                                name.push_back(chunk[i]);
                            }
                            if(terminated)break;off+=step;
                        }
                        if(!terminated||name.empty()||name.size()>1024){copied.clear();break;}
                        copied.push_back(std::move(name));
                    }
                    if(copied.size()==tracks)*names=std::move(copied);
                }
            }
            std::vector<Annotations::Event> result;
            std::size_t textBytes=0;
            for(std::uint32_t t=0;t<raw.size();++t){
                const auto& ar=raw[t].events;
                if(!arrayValid(ar,65536)||static_cast<std::size_t>(ar.count)>65536-result.size()||
                    (ar.count&&t>=tracks))return false;
                std::vector<NativeEvent> entries(static_cast<std::size_t>(ar.count));
                if(!entries.empty()&&!read(ar.data,entries.data(),entries.size()*sizeof(NativeEvent)))return false;
                for(const auto& e:entries){
                    if(!std::isfinite(e.time)||e.time<0||e.time>duration)return false;
                    std::string text;
                    // hkStringPtr::data masks the managed low bit. Bounded
                    // self-process copies avoid dereferencing malformed strings.
                    const auto at=e.text&~std::uintptr_t{1};
                    if(at){
                        bool terminated=false;
                        for(std::size_t off=0;off<=1024;){
                            std::array<char,64> chunk{};
                            const auto n=std::min(chunk.size(),1025-off);
                            auto step=n;
                            if(!read(at+off,chunk.data(),n)){
                                step=1;if(!read(at+off,chunk.data(),1))return false;
                            }
                            for(std::size_t i=0;i<step;++i){
                                if(!chunk[i]){terminated=true;break;}text.push_back(chunk[i]);
                            }
                            if(terminated)break;off+=step;
                        }
                        if(!terminated||text.size()>1024)return false;
                    }
                    textBytes+=text.size();if(textBytes>16u*1024u*1024u)return false;
                    result.push_back({t,e.time,std::move(text)});
                }
            }
            if(!Annotations::ValidEvents(result,tracks,duration))return false;
            output=std::move(result);return true;
        }
        bool CopyInterleavedWitness(const RE::hkaAnimationBinding& binding,StaticPoseHkx::Clip& out){
            const auto* a=binding.animation.get();
            if(!a||a->type.get()!=RE::hkaAnimation::AnimationType::kInterleavedAnimation||
                a->numberOfFloatTracks!=0||a->numberOfTransformTracks<=0||
                a->numberOfTransformTracks>static_cast<int>(StaticPoseHkx::kMaxTracks))return false;
            // SE 1.5.97: hkaAnimation is 0x38 bytes; the HK2010 interleaved
            // subclass contains transforms and floats arrays at 0x38/0x48.
            // Match the exact relocated vtable before reading subclass fields.
            static_assert(sizeof(RE::hkaAnimation)==0x38);
            static_assert(sizeof(RE::hkQsTransform)==48);
            const REL::Relocation<std::uintptr_t> expected{RE::VTABLE_hkaInterleavedUncompressedAnimation[0]};
            std::uintptr_t vtable{};SIZE_T n{};
            if(!ReadProcessMemory(GetCurrentProcess(),a,&vtable,sizeof(vtable),&n)||
                n!=sizeof(vtable)||vtable!=expected.address())return false;
            struct ArrayHeader {std::uintptr_t data;std::int32_t count;std::uint32_t capacity;};
            static_assert(sizeof(ArrayHeader)==16);
            ArrayHeader arrays[2]{};
            if(!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const std::uint8_t*>(a)+0x38,
                arrays,sizeof(arrays),&n)||n!=sizeof(arrays))return false;
            const auto frames=a->GetNumOriginalFrames(),tracks=a->numberOfTransformTracks;
            if(frames<2||frames>static_cast<int>(StaticPoseHkx::kMaxFrames)||
                static_cast<std::size_t>(frames)*tracks>StaticPoseHkx::kMaxSamples||
                arrays[0].count!=frames*tracks||arrays[1].count!=0||!arrays[0].data||
                arrays[0].data%16||((arrays[0].capacity&0x3fffffffU)<static_cast<unsigned>(arrays[0].count)))return false;
            const auto& map=binding.transformTrackToBoneIndices;
            if(map.size()!=tracks)return false;
            for(int t=0;t<tracks;++t)if(map[t]!=t)return false;
            // Use raw bytes and memcpy into scalar arrays, no quaternion normalization.
            std::vector<std::array<float,12>> raw(static_cast<std::size_t>(arrays[0].count));
            if(!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(arrays[0].data),
                raw.data(),raw.size()*48,&n)||n!=raw.size()*48)return false;
            StaticPoseHkx::Clip c;c.trackCount=tracks;c.duration=a->duration;
            if(const auto* name=binding.originalSkeletonName.c_str())c.skeleton=name;
            c.samples.reserve(raw.size());
            for(const auto& row:raw){
                StaticPoseHkx::Transform t{};
                std::copy_n(row.begin(),3,t.translation.begin());
                std::copy_n(row.begin()+4,4,t.rotation.begin());
                std::copy_n(row.begin()+8,3,t.scale.begin());
                if(!StaticPoseHkx::ValidTransform(t))return false;
                c.samples.push_back(t);
            }
            if(!CopyNativeAnnotations(*a,c.trackCount,c.duration,c.annotations))return false;
            out=std::move(c);return true;
        }


        bool SampleClip(const RE::hkaAnimationBinding& binding, StaticPoseHkx::Clip& clip,
            std::vector<std::int16_t>& indices, std::string& failure,
            std::int32_t previewFrameCap=0,std::string_view sourceLabel={})
        {
            const auto* animation = binding.animation.get();
            if (!animation || binding.blendHint.get() != RE::hkaAnimationBinding::BlendHint::kNormal) {
                failure = "ADDITIVE OR MISSING HKX";
                return false;
            }
            // All recognized Havok animation storage types expose the same
            // virtual SampleTracks interface. The previous two-type whitelist
            // silently rejected real in-game compressed clips, hiding Dope Sheet.
            using Type = RE::hkaAnimation::AnimationType;
            const auto storage = animation->type.get();
            switch (storage) {
            case Type::kInterleavedAnimation:
            case Type::kDeltaCompressedAnimation:
            case Type::kWaveletCompressedAnimation:
            case Type::kMirroredAnimation:
            case Type::kSplineCompressedAnimation:
            case Type::kQuantizedCompressedAnimation:
                break;
            default:
                failure = "UNSUPPORTED HKX STORAGE (type=" +
                    std::to_string(static_cast<std::uint32_t>(storage)) + ")";
                return false;
            }

            const auto tracks = animation->numberOfTransformTracks;
            const auto floats = animation->numberOfFloatTracks;
            const auto duration = animation->duration;
            if (tracks <= 0 || tracks > static_cast<std::int32_t>(StaticPoseHkx::kMaxTracks) ||
                floats < 0 || floats > 4096 || !std::isfinite(duration) ||
                duration <= 0.0F || duration > StaticPoseHkx::kMaxDuration) {
                failure = "INVALID HKX TRACKS OR DURATION";
                return false;
            }
            const auto sourceFrames = animation->GetNumOriginalFrames();
            if (sourceFrames <= 0) {
                failure = "INVALID HKX FRAME COUNT";
                return false;
            }
            // Ambient read-only preview is capped to 481 sampled frames to
            // avoid an expensive multi-second decode inside Skyrim's graph
            // Update callback. Cinema-owned editing retains full resolution.
            const auto frames = previewFrameCap>0
                ? std::max(2,std::min(sourceFrames,previewFrameCap))
                : std::max(2,sourceFrames);
            if (frames > static_cast<std::int32_t>(StaticPoseHkx::kMaxFrames) ||
                static_cast<std::size_t>(frames) * tracks > StaticPoseHkx::kMaxSamples) {
                failure = "ANIMATION TOO LARGE TO EDIT";
                return false;
            }
            if (const auto* name = binding.originalSkeletonName.c_str()) clip.skeleton = name;
            const auto& mapping = binding.transformTrackToBoneIndices;
            if (!mapping.empty()) {
                if (mapping.size() != static_cast<std::size_t>(tracks)) {
                    failure = "INVALID NATIVE TRACK BINDING";
                    return false;
                }
                indices.assign(mapping.begin(), mapping.end());
            }
            clip.trackCount = static_cast<std::uint32_t>(tracks);
            clip.duration = duration;
            if(!CopyNativeAnnotations(*animation,clip.trackCount,clip.duration,clip.annotations,indices.empty()?&clip.trackNames:nullptr)){
                failure="HKX ANNOTATION DATA INVALID / IMPORT BLOCKED";return false;
            }
            clip.samples.resize(static_cast<std::size_t>(frames) * tracks);
            std::vector<RE::hkQsTransform> transforms(tracks);
            std::vector<float> floatTracks(floats);
            using namespace NativeSamplePolicy;
            std::size_t normalized=0,unmapped=0,recovered=0,invalid=0;
            double maxNormError=0;
            const auto poison=[](RE::hkQsTransform& t){
                const auto n=_mm_set1_ps(std::numeric_limits<float>::quiet_NaN());
                t.translation.quad=n;t.rotation.vec.quad=n;t.scale.quad=n;
            };
            const auto unpack=[](const RE::hkQsTransform& native){
                StaticPoseHkx::Transform out;float components[4];
                _mm_storeu_ps(components,native.translation.quad);
                std::copy_n(components,3,out.translation.begin());
                _mm_storeu_ps(out.rotation.data(),native.rotation.vec.quad);
                _mm_storeu_ps(components,native.scale.quad);
                std::copy_n(components,3,out.scale.begin());
                return out;
            };
            for (int frame = 0; frame < frames; ++frame) {
                const float time = std::min(
                    duration * (static_cast<float>(frame) / (frames - 1)),
                    std::nextafter(duration, 0.0F));
                for(auto& native:transforms)poison(native);
                animation->SampleTracks(time, transforms.data(), floatTracks.data(), nullptr);
                for (int track = 0; track < tracks; ++track) {
                    auto& result=clip.samples[static_cast<std::size_t>(frame)*tracks+track];
                    const int bone=indices.empty()?track:indices[track];
                    if(bone==-1){++unmapped;result={};continue;}
                    const auto raw=unpack(transforms[track]);result=raw;
                    const auto norm=NormSquared(raw);
                    if(std::isfinite(norm))maxNormError=std::max(maxNormError,std::abs(norm-1.0));
                    auto outcome=Sanitize(result,false);
                    if(!Accepted(outcome)||!StaticPoseHkx::ValidTransform(result)){
                        // Resample the exact same track at the same time, not
                        // an adjacent frame or a fabricated identity pose.
                        RE::hkQsTransform single;poison(single);
                        const auto id=static_cast<std::uint16_t>(track);
                        animation->SampleIndividualTransformTracks(time,&id,1,&single);
                        result=unpack(single);
                        outcome=Sanitize(result,false);
                        if(Accepted(outcome)&&StaticPoseHkx::ValidTransform(result)){
                            if(recovered<4)spdlog::info("CINEMA_HKX_SAMPLE retry=PASS source='{}' frame={} track={} bone={} originalNorm2={}",sourceLabel,frame,track,bone,norm);
                            ++recovered;
                        }else{
                            ++invalid;
                            if(invalid<=8)spdlog::warn("CINEMA_HKX_SAMPLE invalid source='{}' storage={} frame={} track={} bone={} reason={} rawT=({},{},{}) rawQ=({},{},{},{}) rawS=({},{},{}) norm2={} retryNorm2={}",
                                sourceLabel,static_cast<unsigned>(storage),frame,track,bone,Name(outcome),
                                raw.translation[0],raw.translation[1],raw.translation[2],raw.rotation[0],raw.rotation[1],raw.rotation[2],raw.rotation[3],
                                raw.scale[0],raw.scale[1],raw.scale[2],norm,NormSquared(result));
                            if(failure.empty())failure=std::format("HKX {} / frame {} track {} bone {}",Name(outcome),frame,track,bone);
                            // Abort at a bounded number of invalid samples:
                            // no damaged mapped transform may reach the rig.
                            if(invalid>=8)break;
                            continue;
                        }
                    }
                    if(outcome==Outcome::Normalized)++normalized;
                }
                if(invalid>=8)break;
            }
            spdlog::info("CINEMA_HKX_SAMPLE result={} source='{}' storage={} frames={} tracks={} map={} normalized={} unmappedSamples={} recovered={} invalid={} maxNormError={}",
                invalid?"REJECTED":"PASS",sourceLabel,static_cast<unsigned>(storage),frames,tracks,indices.size(),normalized,unmapped,recovered,invalid,maxNormError);
            return invalid==0;
        }
    }



    // OAR's published Animations V1 ABI. Request it optionally; no import
    // dependency, no writes to its conditions or replacer configuration.
    namespace OarInterop {
        using AnimationsV1=OAR_API::Animations::IAnimationsInterface1;
        std::atomic<AnimationsV1*> api{};
        void Connect(){
            if(api.load(std::memory_order_acquire))return;
            auto module=::GetModuleHandleW(L"OpenAnimationReplacer.dll");
            if(!module)return;
            using Request=OAR_API::Animations::_RequestPluginAPI_Animations;
            const auto request=reinterpret_cast<Request>(::GetProcAddress(module,"RequestPluginAPI_Animations"));
            if(!request)return;
            auto* p=request(OAR_API::Animations::InterfaceVersion::V1,"CinemaEngine",REL::Version{1,0,0,0});
            api.store(p,std::memory_order_release);
            spdlog::info("CINEMA_OAR api={} interface=ANIMATIONS_V1",p?"CONNECTED":"REJECTED");
        }
        std::string Source(RE::hkbClipGenerator* clip,bool log){
            if(auto* p=api.load(std::memory_order_acquire)){
                auto info=p->GetCurrentReplacementAnimationInfo(clip);
                if(info.animationPath.c_str()&&*info.animationPath.c_str()){
                    std::string path=info.animationPath.c_str();
                    if(info.variantFilename.c_str()&&*info.variantFilename.c_str())path+=" / "+std::string(info.variantFilename.c_str());
                    if(log)spdlog::info("CINEMA_OAR source='{}' project='{}' mod='{}' submod='{}'",
                        path,info.projectName.c_str()?info.projectName.c_str():"",info.modName.c_str()?info.modName.c_str():"",info.subModName.c_str()?info.subModName.c_str():"");
                    return path;
                }
            }
            return clip->animationName.c_str()?clip->animationName.c_str():"";
        }
        std::string Source(RE::hkbClipGenerator* clip){return Source(clip,true);}
    }

    std::string PreviewClockNativeSource(RE::hkbClipGenerator* clip){
        return RegisteredClipIdentity::Native(OarInterop::Source(clip,false));
    }

    namespace {
        struct BrowserNativeJob {
            std::uint32_t actor{},index{};
            std::uint64_t session{};
            std::string path;
            bool preview{},paused{};
            std::chrono::steady_clock::time_point deadline;
            std::string event,pack,filename;
            std::chrono::steady_clock::time_point ready;
            unsigned attempts{};
            bool dispatched{},preserve{},rollback{},injector{};
            std::array<int,8> alt{};int altCount{};
        };
        std::optional<BrowserNativeJob> browserNative;
        struct NativeRestore {PoseProjectFile::Project project;PoseName name;bool edit{};PairedReplayAdmission::Lease paired{};};
        struct NativeRollback {NativeRestore restore;std::string event,pack,filename;std::uint32_t index;bool injector;};
        std::optional<NativeRestore> nativeRestore;
        std::optional<NativeRollback> nativeRollback;
        bool nativeSwitchCommit{};
        // If even rollback cannot obtain its graph, retain the checkpoint and
        // the old timeline read-only rather than apply deltas to an unrelated clip.
        std::optional<std::uint64_t> nativeFrozenSession;
        std::atomic<int> browserNativeIndex{-1};
        // Catalog slots that fold to the exact same native path (duplicate registrations
        // of one clip). Only these indices may be observed; unrelated names stay filtered.
        std::array<std::atomic<int>,8> browserNativeAlt{};
        std::atomic<int> browserNativeAltCount{0};
        std::array<int,8> pendingNativeAlt{};int pendingNativeAltCount{};
        std::atomic_bool browserNativeCancel{};
        std::uint32_t browserNativeOwner{};
        std::string RegisteredPath(std::string_view folder,std::string_view file){
            auto f=GameplayAnimation::Fold(file);
            if(f.starts_with("animations\\"))return f;
            if(f.find('\\')!=std::string::npos)return {};
            return "animations\\"+GameplayAnimation::Fold(folder)+"\\"+f;
        }
    }

    bool AnimationPlayerRuntime::BeginGameplayNative(RE::Actor* actor,std::uint32_t index,
        std::string_view path,bool preview,std::string& reason) noexcept
    {
        try {
            auto& pose=ActorPoseRuntime::GetSingleton();
            const bool ownInjectorEditor=ownsGraphEvent_&&motionEditorHandoff_&&NativePoseInjectorRoute::IsEvent(ownedEvent_);
            if(pose.GroupDraftActive()&&!pose.CanGroupNativeImport(nullptr)){
                reason=GroupRoleLoadRefusal();return false;
            }
            if(browserNative||(ownsGraphEvent_&&!browserNativeOwner&&!ownInjectorEditor)||ownsPairGraphEvents_||libraryPlaying_||
                pendingPlayGlobal_>=0||pendingPairGlobal_>=0||AuthorityDecision(actor)!=AnimationAuthorityDecision::Allow||
                !actor||!pose.EditorOpen()||!CatalogReady()||!EnsurePauseHook()){
                reason="NATIVE GRAPH BUSY OR REGISTRY NOT READY";return false;
            }
            const auto selected=GameplayAnimation::Fold(path);
            if(GameplayAnimation::IsPaired(path)||GameplayAnimation::IsReplacer(path)){
                reason="NATIVE EVENT NOT VERIFIED FOR THIS CLIP";return false;
            }
            const AnimationEntry* match=nullptr;
            std::string packName;
            const auto injector=NativePoseInjectorRoute::Path(path);
            if(GameplayAnimation::Fold(path).starts_with("animations\\cinemaposeexports\\")&&!injector){
                reason="NATIVE INJECTOR REGISTRY NOT VERIFIED";
                spdlog::warn("CINEMA_NATIVE_HKX route=REJECTED stage=PROJECT path='{}'",path);
                return false;
            }
            const auto route = OStimRoleRoutes::routes.find(RegisteredClipIdentity::Native(path));
            const bool sceneRoute = !injector && route != OStimRoleRoutes::routes.end();
            if (sceneRoute) {
                const auto role = GroupOriginRole(actor->GetFormID());
                if (route->second.ambiguous) { reason = "AMBIGUOUS REGISTERED EVENT"; return false; }
                if (role && (role > 4 || !(route->second.roles & (1U << (role - 1))))) {
                    reason = "OSTIM CLIP BELONGS TO ANOTHER ACTOR ROLE"; return false;
                }
                packName = "OStim";
                spdlog::info("CINEMA_OSTIM_IMPORT actor={:08X} role={} event='{}' path='{}'",
                    actor->GetFormID(), role, route->second.event, path);
            }
            if(!injector && !sceneRoute){
            for(const auto& pack:packs_){
                if(pack.posePackage||!GameplayAnimation::Fold(pack.sourcePath.filename().string()).starts_with("fnis_"))continue;
                const auto folder=pack.sourcePath.parent_path().filename().string();
                for(const auto& e:pack.animations){
                    if(e.savedPose||e.nativeIdleFormId||e.eventName.empty()||!e.sourceLine||
                        RegisteredPath(folder,e.fileName)!=selected)continue;
                    if(match&&match->eventName!=e.eventName){reason="AMBIGUOUS REGISTERED EVENT";return false;}
                    match=&e;packName=folder;
                }
            }
            if(!match){reason="NO EXACT REGISTERED FNIS EVENT / NATIVE PREVIEW UNAVAILABLE";return false;}
            }
            const auto event=injector?injector->event:(sceneRoute?route->second.event:match->eventName);
            const auto filename=injector?injector->event+".hkx":(sceneRoute?std::string(path):match->fileName);
            if(injector)packName="CinemaPoseExports";
            if(!BindActor(actor)){reason="ACTOR BIND FAILED";return false;}
            const bool preserve=ownsGraphEvent_&&!GameplayNativeSource().empty()&&pose.UsesNativeGraphBase();
            const bool frozen=nativeFrozenSession&&*nativeFrozenSession==pose.GameplayNativeSession()&&nativeRollback.has_value();
            if(preserve){
                NativeRollback rollback{};
                rollback.event=ownedEvent_;rollback.filename=ownedClipFile_;
                rollback.injector=NativePoseInjectorRoute::IsEvent(ownedEvent_);
                rollback.index=static_cast<std::uint32_t>(browserNativeIndex.load(std::memory_order_acquire));
                // Exact full path is sufficient for MotionPlaybackSource.
                rollback.pack=rollback.injector?"CinemaPoseExports":std::string{};
                rollback.restore.edit=true;
                if(!pose.StageNativeGraphSwitch(*actor,rollback.restore.name,rollback.restore.project,reason))return false;
                nativeRollback=std::move(rollback);
                ReleaseGameplayNativeSession();
            }else if(!frozen){
                nativeRollback.reset();nativeFrozenSession.reset();
                if(!pose.PrepareAnimationPreview()){
                    reason="PROJECT CHECKPOINT OR ACTOR BIND FAILED";return false;
                }
            }
            DisarmAmbientClip();
            const auto state=pose.Snapshot();
            if(!state.editorOpen||state.actorFormId!=actor->GetFormID()){
                reason="POSE EDITOR CHANGED";return false;
            }
            if(ownsGraphEvent_||browserNativeOwner){
                reason="PREVIOUS GRAPH LEASE NOT RELEASED";return false;
            }
            const auto now=std::chrono::steady_clock::now();
            BrowserNativeJob job{};
            job.actor=actor->GetFormID();job.index=index;job.session=pose.GameplayNativeSession();
            job.alt=pendingNativeAlt;job.altCount=std::clamp(pendingNativeAltCount,0,8);
            job.path=std::string(path);job.preview=preview;job.event=event;job.pack=packName;job.filename=filename;
            job.preserve=preserve||frozen;job.injector=injector.has_value();
            job.ready=now+std::chrono::milliseconds(job.preserve?300:0);job.deadline=now+std::chrono::seconds(12);
            browserNative=std::move(job);nativeFrozenSession.reset();
            browserNativeCancel.store(false,std::memory_order_release);
            browserNativeIndex.store(-1,std::memory_order_release);
            pose.ReportNativeSwitchStatus("NATIVE PROJECT / WAITING FOR VERIFIED GRAPH");
            spdlog::info("CINEMA_NATIVE_SWITCH dispatch=QUEUED actor={:08X} path='{}' preserveTimeline={} session={}",
                actor->GetFormID(),path,browserNative->preserve,browserNative->session);
            return true;
        }catch(const std::exception& e){reason=e.what();return false;}
    }

    bool AnimationPlayerRuntime::GroupNativeJobPending() const noexcept{return browserNative.has_value();}
    bool AnimationPlayerRuntime::ParkGroupNativeGraph(std::uint32_t id) noexcept{
        if(GroupNativeGraphValid(id))return true;
        if(browserNative||!DetachVerifiedNativeGraph(id))return false;
        if(browserNativeOwner==id)browserNativeOwner=0;
        browserNativeIndex.store(-1,std::memory_order_release);return true;
    }
    std::string AnimationPlayerRuntime::GameplayNativeSource() const {
        auto parked=GroupNativeGraphSource(ActorPoseRuntime::GetSingleton().BoundActorFormId());
        if(!parked.empty())return GameplayAnimation::Fold(parked);
        if(!ownsGraphEvent_||!nativeEditorClockArmed_.load(std::memory_order_acquire))return {};
        if(browserNativeOwner&&actorFormId_==browserNativeOwner)return GameplayAnimation::Fold(ownedClipFile_);
        if(motionEditorHandoff_&&NativePoseInjectorRoute::IsEvent(ownedEvent_))return GameplayAnimation::Fold(ownedClipFile_);
        return {};
    }
    void AnimationPlayerRuntime::ReleaseGameplayNativeSession() noexcept{
        if(!browserNativeOwner){
            if(ownsGraphEvent_&&motionEditorHandoff_&&NativePoseInjectorRoute::IsEvent(ownedEvent_))
                ReleaseOwnedAnimation("USER_NORMAL_IDLE");
            return;
        }
        const auto owner=std::exchange(browserNativeOwner,0U);
        browserNativeIndex.store(-1,std::memory_order_release);
        if(ownsGraphEvent_&&actorFormId_==owner)ReleaseOwnedAnimation("USER_NORMAL_IDLE");
        spdlog::info("CINEMA_NATIVE_GAMEPLAY lifecycle=RELEASED actor={:08X} checkpoint=COMMITTED",owner);
    }
    bool AnimationPlayerRuntime::BeginGameplayNativeProject(RE::Actor* actor,const PoseProjectFile::Project& project,
        const PoseName& name,bool edit,std::string& reason){
        if(!actor||!PoseProjectFile::Validate(project)||project.nativePath.empty()){reason="INVALID NATIVE PROJECT";return false;}
        auto& pose=ActorPoseRuntime::GetSingleton();
        PairedReplayAdmission::Lease paired{};
        if(const auto* binding=PairedReplayAdmission::current){
            PairedReplayAdmission::Digest digest{};
            if(!pose.GroupDraftActive()||!actor->Get3D()||binding->actor!=actor->GetFormID()||
                binding->role!=GroupOriginRole(actor->GetFormID())||
                !PairedReplayAdmission::Hash(PoseProjectFile::Encode(project),digest)||digest!=binding->companion){
                reason="PAIRED REPLAY IDENTITY CHANGED";return false;
            }
            paired={*binding,reinterpret_cast<std::uintptr_t>(actor->Get3D()),pose.GameplayNativeSession()};
            if(!paired.Valid()){reason="PAIRED REPLAY LEASE INVALID";return false;}
        }
        const auto stagePaired=[&](NativeRestore& staged){
            if(paired.Valid()&&browserNative){staged.paired=paired;staged.paired.session=browserNative->session;}
        };
        if(pose.GroupDraftActive()&&!pose.CanGroupNativeImport(&project.source)){
            reason=pose.CanGroupNativeImport(nullptr)?GroupLengthText(static_cast<std::uint32_t>(project.source.FrameCount()),project.source.duration):
                GroupRoleLoadRefusal();return false; // F3l R19
        }
        if(!browserNative&&AuthorityDecision(actor)==AnimationAuthorityDecision::Allow&&
            actor->GetFormID()==actorFormId_&&pose.EditorOpen()&&pose.UsesNativeGraphBase()&&
            GameplayNativeSource()==project.nativePath&&motionPreview_&&motionPreview_->failure.empty()&&
            GameplayAnimation::Fold(motionPreview_->source)==project.nativePath&&motionPreviewLive_&&
            runState_==AnimationPlayerRunState::Paused&&pauseRequested_.load(std::memory_order_acquire)){
            bool live=false;
            {
                const std::scoped_lock lock(motionImportMutex_);
                live=motionGenerator_&&motionPreview_->sample==motionSample_&&
                    nativeEditorGenerator_.load(std::memory_order_acquire)==motionGenerator_&&
                    std::chrono::steady_clock::now()-motionSeen_<std::chrono::milliseconds(500);
            }
            if(live){
                const auto wanted=PoseProjectFile::NativeSource(project);
                if(!PoseProjectFile::SameSource(wanted,motionPreview_->clip)&&!ResizedSource::Of(wanted,motionPreview_->clip)){
                    reason="NATIVE PROJECT SOURCE CHANGED";return false;
                }
                PoseName recovery;PoseProjectFile::Project checkpoint;
                if(!pose.StageNativeGraphSwitch(*actor,recovery,checkpoint,reason))return false;
                if(paired.Valid()&&!paired.Current(actor->GetFormID(),GroupOriginRole(actor->GetFormID()),
                    reinterpret_cast<std::uintptr_t>(actor->Get3D()),pose.GameplayNativeSession())){
                    reason="PAIRED REPLAY LEASE REVOKED";return false;
                }
                if(!pose.RestoreGameplayNativeProject(project,name,edit,motionPreview_->clip,
                    actor->GetFormID(),pose.GameplayNativeSession(),reason,true))return false;
                SetNativeEditorClock(NativeClipTime(actor->GetFormID(),pose.Snapshot().motion.time));
                if(!edit)pose.SetMotionPlayback(true);
                spdlog::info("CINEMA_NATIVE_SWITCH reuse=PASS actor={:08X} source='{}' graphReset=0 eventDispatch=0",
                    actor->GetFormID(),project.nativePath);
                return true;
            }
        }
        if(NativePoseInjectorRoute::Path(project.nativePath)){
            NativeRestore staged{project,name,edit};
            if(!BeginGameplayNative(actor,0xFFFFFFFFU,project.nativePath,!edit,reason))return false;
            stagePaired(staged);nativeRestore=std::move(staged);return true;
        }
        auto* c=ResolveActorCharacter(actor);
        auto* data=c&&c->setup?c->setup->data.get():nullptr;
        auto* names=data&&data->stringData?&data->stringData->animationNames:nullptr;
        if(!names||names->size()<=0||names->size()>65535||!names->data()){reason="NATIVE GRAPH CATALOG UNAVAILABLE";return false;}
        int index=-1;int slots=0;std::array<int,8> dup{};
        for(int i=0;i<names->size();++i){
            const auto* path=(*names)[i].c_str();
            if(!path||GameplayAnimation::Fold(path)!=project.nativePath)continue;
            if(slots<8)dup[static_cast<std::size_t>(slots)]=i;
            ++slots;if(index<0)index=i;
        }
        if(index<0){reason="NATIVE SOURCE NOT INSTALLED";return false;}
        // Duplicate registrations of the same exact path are one clip. Bound the set; an
        // unbounded or oversized set stays ambiguous and is rejected as before.
        if(slots>8){reason="AMBIGUOUS NATIVE SOURCE";return false;}
        if(slots>1)spdlog::info("CINEMA_NATIVE_SWITCH catalog=DUPLICATE_SLOTS count={} first={} path='{}' gate=EXACT_PATH_SLOT_SET",slots,index,project.nativePath);
        NativeRestore staged{project,name,edit};
        pendingNativeAlt=dup;pendingNativeAltCount=slots>1?slots:0;
        const bool began=BeginGameplayNative(actor,static_cast<std::uint32_t>(index),project.nativePath,!edit,reason);
        pendingNativeAltCount=0;
        if(!began)return false;
        stagePaired(staged);nativeRestore=std::move(staged);return true;
    }
    bool AnimationPlayerRuntime::AnnotationGraphLeaseCurrent(RE::Actor* actor,std::uint64_t session)
    {
        auto& pose=ActorPoseRuntime::GetSingleton();
        if(!actor||!actor->Get3D()||!session||pose.GameplayNativeSession()!=session||
            pose.BoundActorFormId()!=actor->GetFormID()||!pose.UsesNativeGraphBase()||
            GroupNativeJobPending()||NativeSwitchPreservesTimeline())return false;
        const auto id=actor->GetFormID();
        if(pose.GroupDraftActive()){
            const auto clock=ReadNativePinBakeClock(id);
            return GroupNativeGraphValid(id)&&clock&&clock->character&&clock->generator&&clock->animation&&
                clock->completed&&!GroupNativeGraphSource(id).empty();
        }
        const auto path=GameplayNativeSource();
        if(path.empty()||AuthorityDecision(actor)!=AnimationAuthorityDecision::Allow||
            actorFormId_!=id||!motionPreview_||!motionPreview_->failure.empty()||!motionPreviewLive_||
            GameplayAnimation::Fold(motionPreview_->source)!=path||
            runState_!=AnimationPlayerRunState::Paused||!pauseRequested_.load(std::memory_order_acquire))return false;
        const std::scoped_lock lock(motionImportMutex_);
        return motionGenerator_&&motionPreview_->sample==motionSample_&&
            nativeEditorGenerator_.load(std::memory_order_acquire)==motionGenerator_&&
            std::chrono::steady_clock::now()-motionSeen_<std::chrono::milliseconds(500);
    }

    bool AnimationPlayerRuntime::NativeSwitchPreservesTimeline() const noexcept
    {
        if(nativeSwitchCommit)return false;
        if(browserNative&&browserNative->preserve)return true;
        return nativeFrozenSession&&
            *nativeFrozenSession==ActorPoseRuntime::GetSingleton().GameplayNativeSession();
    }
    bool AnimationPlayerRuntime::NativeSwitchCommitAllowed() const noexcept
    {
        return nativeSwitchCommit;
    }
    void AnimationPlayerRuntime::CancelGameplayNativePending() noexcept{
        browserNativeCancel.store(true,std::memory_order_release);
    }

    std::optional<std::string> AnimationPlayerRuntime::PollGameplayNative() noexcept
    {
        auto& pose=ActorPoseRuntime::GetSingleton();
        if(browserNativeOwner){
            if(!ownsGraphEvent_||!pose.EditorOpen()||!pose.UsesNativeGraphBase()){
                if(ownsGraphEvent_&&actorFormId_==browserNativeOwner)ReleaseOwnedAnimation("USER_NORMAL_IDLE");
                browserNativeOwner=0;browserNativeIndex.store(-1,std::memory_order_release);
            }
        }
        if(!browserNative)return std::nullopt;
        const auto fail=[&](std::string message)->std::optional<std::string>{
            if(!browserNative)return message;
            const auto failed=*browserNative;
            spdlog::warn("CINEMA_NATIVE_GAMEPLAY handoff=REJECTED path='{}' reason='{}'",failed.path,message);
            browserNative.reset();nativeRestore.reset();browserNativeIndex.store(-1,std::memory_order_release);
            auto* actor=ResolveBoundActor();
            const bool sameActor=actor&&actor->GetFormID()==failed.actor&&pose.EditorOpen()&&
                pose.GameplayNativeSession()==failed.session&&AuthorityDecision(actor)==AnimationAuthorityDecision::Allow;
            if(ownsGraphEvent_)ReleaseOwnedAnimation("USER_NORMAL_IDLE");
            if(failed.preserve&&sameActor&&nativeRollback&&!failed.rollback){
                const auto& prior=*nativeRollback;
                const auto now=std::chrono::steady_clock::now();
                BrowserNativeJob restore{};
                restore.actor=failed.actor;restore.index=prior.index;restore.session=failed.session;
                restore.path=prior.restore.project.nativePath;restore.event=prior.event;restore.pack=prior.pack;
                restore.filename=prior.filename;restore.preserve=true;restore.rollback=true;restore.injector=prior.injector;
                restore.ready=now+std::chrono::milliseconds(300);restore.deadline=now+std::chrono::seconds(12);
                nativeRestore=prior.restore;browserNative=std::move(restore);
                browserNativeCancel.store(false,std::memory_order_release);
                pose.ReportNativeSwitchStatus("LOAD FAILED / RESTORING PREVIOUS NATIVE PROJECT");
                spdlog::warn("CINEMA_NATIVE_SWITCH rollback=QUEUED path='{}' reason='{}'",browserNative->path,message);
                return std::nullopt;
            }
            if(failed.preserve&&sameActor&&nativeRollback){
                nativeFrozenSession=failed.session;
                pose.ReportNativeSwitchStatus("NATIVE GRAPH REJECTED / CHECKPOINT SAFE / RETRY LOAD");
                spdlog::warn("CINEMA_NATIVE_SWITCH rollback=FAILED checkpoint='{}' reason='{}'",
                    nativeRollback->restore.name.Label(),message);
            }else{
                nativeRollback.reset();nativeFrozenSession.reset();
                pose.ReportNativeSwitchStatus(message.starts_with("GROUP / NOT LOADED")?message:"NATIVE PROJECT LOAD FAILED / "+message);
            }
            return message;
        };
        try{
            const auto j=*browserNative;
            const auto state=pose.Snapshot();
            auto* actor=ResolveBoundActor();
            if(browserNativeCancel.exchange(false)||!state.editorOpen||state.actorFormId!=j.actor||
                pose.GameplayNativeSession()!=j.session||AuthorityDecision(actor)!=AnimationAuthorityDecision::Allow||
                !actor||actor->GetFormID()!=j.actor)
                return fail("NATIVE REQUEST CANCELLED / ACTOR OR PROJECT CHANGED");
            if(nativeRestore&&nativeRestore->paired.Valid()){
                const auto& ticket=nativeRestore->paired;
                if(!pose.GroupDraftActive()||!ticket.Current(j.actor,GroupOriginRole(j.actor),
                    reinterpret_cast<std::uintptr_t>(actor->Get3D()),pose.GameplayNativeSession())||
                    nativeRestore->project.nativePath!=j.path)return fail("PAIRED REPLAY LEASE REVOKED");
            }
            const auto now=std::chrono::steady_clock::now();
            if(now>j.deadline)return fail("EXACT NATIVE GENERATOR NOT READY / TIMEOUT");
            if(!j.dispatched){
                if(now<j.ready)return std::nullopt;
                if(ownsGraphEvent_||ownsPairGraphEvents_||libraryPlaying_||
                    pendingPlayGlobal_>=0||pendingPairGlobal_>=0)
                    return fail("OTHER ANIMATION AUTHORITY ACTIVE");
                auto& job=*browserNative;
                const auto* as=actor->AsActorState();
                const auto oldWeapon=as?as->GetWeaponState():RE::WEAPON_STATE::kSheathed;
                ++job.attempts;
                if(!actor->NotifyAnimationGraph(RE::BSFixedString(job.event))){
                    spdlog::warn("CINEMA_NATIVE_SWITCH dispatch=RETRY actor={:08X} event='{}' attempt={}",
                        j.actor,j.event,job.attempts);
                    if(job.attempts>=8)return fail("REGISTERED NATIVE EVENT REJECTED / RETRY EXHAUSTED");
                    job.ready=now+std::chrono::milliseconds(300);return std::nullopt;
                }
                ownsGraphEvent_=true;ownedNativeIdleFormId_=0;ownedEvent_=job.event;ownedClipFile_=job.path;
                weaponBaselineCaptured_=true;weaponBaselineState_=oldWeapon;
                runState_=AnimationPlayerRunState::Playing;currentLabel_=job.filename;
                ClearPauseTarget();TrackMotionPlayback(*actor,job.pack);
                browserNativeAltCount.store(0,std::memory_order_release);
                for(int k=0;k<job.altCount;++k)browserNativeAlt[static_cast<std::size_t>(k)].store(job.alt[static_cast<std::size_t>(k)],std::memory_order_relaxed);
                browserNativeIndex.store(job.injector?-1:static_cast<int>(job.index),std::memory_order_release);
                browserNativeAltCount.store(job.injector?0:job.altCount,std::memory_order_release);
                job.dispatched=true;job.deadline=now+std::chrono::seconds(8);
                spdlog::info("CINEMA_NATIVE_GAMEPLAY dispatch=PASS actor={:08X} index={} event='{}' path='{}' session={} attempts={}",
                    j.actor,j.index,j.event,j.path,j.session,job.attempts);
                return std::nullopt;
            }
            if(!ownsGraphEvent_||ownedEvent_!=j.event)return fail("NATIVE GRAPH LEASE LOST");
            if(!motionPreview_||!motionPreview_->failure.empty()||motionPreview_->continuation||
                GameplayAnimation::Fold(motionPreview_->source)!=GameplayAnimation::Fold(j.path))return std::nullopt;
            const RE::hkbClipGenerator* generator{};
            RE::hkbCharacter* character{};
            {
                const std::scoped_lock lock(motionImportMutex_);
                if(motionPreview_->sample!=motionSample_||std::chrono::steady_clock::now()-motionSeen_>std::chrono::milliseconds(300))return std::nullopt;
                generator=motionGenerator_;character=motionCharacter_.load(std::memory_order_acquire);
            }
            if(!generator||!character||!motionPreviewLive_)return std::nullopt;
            if(!j.paused){
                if(!Pause())return fail("NATIVE GRAPH PAUSE FAILED");
                browserNative->paused=true;return std::nullopt;
            }
            if(runState_!=AnimationPlayerRunState::Paused||!pauseRequested_.load(std::memory_order_acquire))
                return fail("NATIVE GRAPH PAUSE LOST");
            float clock=0.0F;
            bool adopted=false;std::string reason;
            {
                struct CommitScope{
                    explicit CommitScope(bool preserve){nativeSwitchCommit=preserve;}
                    ~CommitScope(){nativeSwitchCommit=false;}
                } commit(j.preserve);
                if(nativeRestore){
                    adopted=pose.RestoreGameplayNativeProject(nativeRestore->project,nativeRestore->name,nativeRestore->edit,
                        motionPreview_->clip,j.actor,j.session,reason,j.rollback);
                    if(adopted)clock=NativeClipTime(j.actor,pose.Snapshot().motion.time);
                }else{
                    adopted=pose.ImportGameplayNativeAnimation(motionPreview_->clip,j.path,j.actor,j.session);
                    if(!adopted)reason=pose.Snapshot().status;
                }
            }
            if(!adopted)return fail(reason);
            nativeEditorClock_.store(clock,std::memory_order_release);
            nativeEditorCharacter_.store(character,std::memory_order_release);
            nativeEditorGenerator_.store(generator,std::memory_order_release);
            nativeEditorClockUpdates_.store(0U,std::memory_order_relaxed);
            nativeEditorClockArmed_.store(true,std::memory_order_release);
            motionEditorHandoff_=true;browserNativeOwner=j.actor;
            browserNative.reset();nativeRestore.reset();nativeRollback.reset();nativeFrozenSession.reset();
            if(pose.GroupDraftActive()){
                SetNativeEditorClock(NativeClipTime(j.actor,pose.Snapshot().motion.time));
                if(!ParkGroupNativeGraph(j.actor)){
                    pose.ReportNativeSwitchStatus("GROUP / NATIVE LEASE TRANSFER PENDING");
                    spdlog::warn("CINEMA_GROUP_NATIVE park=DEFERRED actor={:08X}",j.actor);
                }
            }
            if(j.preview)pose.SetMotionPlayback(true);
            spdlog::info("CINEMA_NATIVE_GAMEPLAY handoff=PASS actor={:08X} path='{}' index={} nativeClock=ARMED mode={}",j.actor,j.path,j.index,j.preview?"PREVIEW":"EDIT");
            if(j.rollback){
                pose.ReportNativeSwitchStatus("LOAD FAILED / PREVIOUS NATIVE PROJECT RESTORED");
                spdlog::info("CINEMA_NATIVE_SWITCH rollback=PASS actor={:08X} path='{}'",j.actor,j.path);
                return "PREVIOUS NATIVE PROJECT RESTORED";
            }
            if(j.preserve)spdlog::info("CINEMA_NATIVE_SWITCH commit=PASS actor={:08X} path='{}'",j.actor,j.path);
            return j.preview?"PREVIEW READY":"EDIT READY";
        }catch(const std::exception& e){return fail(e.what());}
    }

    namespace GameplayAnimation
    {
        bool IsRegisteredOStimClip(std::string_view path) noexcept {
            try{
                const auto it=OStimRoleRoutes::routes.find(RegisteredClipIdentity::Native(path));
                return it!=OStimRoleRoutes::routes.end()&&!it->second.ambiguous;
            }catch(...){return false;}
        }
        namespace {
            struct Job {std::uint32_t actor{},index{};std::uint64_t session{};std::string path;bool preview{};bool unified{};std::uint64_t revision{};bool closedPreview{};};
            struct Result {Job job;StaticPoseHkx::Clip clip;std::vector<std::int16_t> indices;std::string failure;};
            std::mutex mutex;
            Snapshot model;
            RE::hkbCharacter* character{};
            RE::BSTSmartPointer<RE::BShkbAnimationGraph> graphLease;
            // Native AnimationFileManager uses the generator loader state
            // and binding index. Full-size aligned storage, no graph events.
            struct alignas(16) LoadToken{
                std::byte prefix[0x30]{};
                std::uint64_t state{};
                std::byte middle[0x38]{};
                std::uint16_t index{};
                std::byte tail[0x9e]{};
                RE::hkbClipGenerator* Wire(){return reinterpret_cast<RE::hkbClipGenerator*>(this);}
            };
            static_assert(sizeof(LoadToken)==0x110&&offsetof(LoadToken,state)==0x30&&offsetof(LoadToken,index)==0x70);
            LoadToken loadToken{};
            bool queueIssued{};
            void ReleaseLoad(){
                if(queueIssued&&loadToken.state&&graphLease){
                    struct LoadContext{RE::hkbCharacter* character{};RE::hkbBehaviorGraph* behavior{};std::byte reserved[0x40]{};}; static_assert(sizeof(LoadContext)==0x50); LoadContext storage{}; auto& context=*reinterpret_cast<RE::hkbContext*>(&storage);
                    context.character=&graphLease->characterInstance;
                    context.behavior=context.character->behaviorGraph.get();
                    if(auto* manager=RE::AnimationFileManagerSingleton::GetSingleton()){
                        manager->Unload(context,loadToken.Wire(),nullptr);
                        spdlog::info("CINEMA_GAMEPLAY_BROWSER nativeLoad=RELEASED index={}",loadToken.index);
                    }
                }
                queueIssued=false;loadToken={};
            }
            std::optional<Job> job;
            std::optional<Result> result;
            bool scan{},nativePending{};
            std::optional<Job> unifiedNativePreview;
            std::chrono::steady_clock::time_point deadline;
            std::atomic<RE::hkbCharacter*> requestedCharacter{};
            void Finish(std::string status){
                ReleaseLoad();model.pending=false;model.status=std::move(status);++model.revision;
                requestedCharacter.store(nullptr,std::memory_order_release);
                scan=false;nativePending=false;job.reset();unifiedNativePreview.reset();
            }
            RE::hkbCharacter* FindCharacter(RE::Actor* actor){
                RE::BSAnimationGraphManagerPtr manager;
                if(!actor||!actor->GetAnimationGraphManager(manager)||!manager)return nullptr;
                // Prefer the graph owning the actor 3D used by the editor, not the active camera graph.
                if(auto* root=actor->Get3D()) {
                    for(const auto& graph:manager->graphs) {
                        if(graph&&graph->holder==actor&&static_cast<RE::NiAVObject*>(graph->rootNode)==root) return &graph->characterInstance;
                    }
                }
                auto i=manager->GetRuntimeData().activeGraph;
                if(i<manager->graphs.size()){
                    const auto& graph=manager->graphs[i];
                    if(graph&&graph->holder==actor)return &graph->characterInstance;
                }
                for(const auto& graph:manager->graphs)if(graph&&graph->holder==actor)return &graph->characterInstance;
                return nullptr;
            }
            RE::BSTSmartPointer<RE::BShkbAnimationGraph> HoldGraph(RE::Actor* actor){
                RE::BSAnimationGraphManagerPtr manager;
                if(!actor||!actor->GetAnimationGraphManager(manager)||!manager)return {};
                // Prefer the graph owning the actor 3D used by the editor, not the active camera graph.
                if(auto* root=actor->Get3D()) {
                    for(const auto& graph:manager->graphs) {
                        if(graph&&graph->holder==actor&&static_cast<RE::NiAVObject*>(graph->rootNode)==root) return graph;
                    }
                }
                const auto i=manager->GetRuntimeData().activeGraph;
                if(i<manager->graphs.size()){
                    const auto& g=manager->graphs[i];if(g&&g->holder==actor)return g;
                }
                for(const auto& g:manager->graphs)if(g&&g->holder==actor)return g;
                return {};
            }
            template<class T> bool ReadSafe(const void* p,T& out){
                SIZE_T n{};return p&&::ReadProcessMemory(::GetCurrentProcess(),p,&out,sizeof(T),&n)&&n==sizeof(T);
            }
            bool HasVtable(const void* p,std::uintptr_t expected){
                std::uintptr_t table{};return ReadSafe(p,table)&&table==expected;
            }
            const RE::hkaAnimationBinding* BindingAt(const RE::hkbAnimationBindingSet& set,std::uint32_t index){
                if(index>=static_cast<std::uint32_t>(set.bindings.size())||!set.bindings.data())return nullptr;
                const auto* wrapper=set.bindings[index];
                static const auto wrapperTable=REL::Relocation<std::uintptr_t>{RE::VTABLE_hkbAnimationBindingWithTriggers[0]}.address();
                static const auto bindingTable=REL::Relocation<std::uintptr_t>{RE::VTABLE_hkaAnimationBinding[0]}.address();
                if(!HasVtable(wrapper,wrapperTable))return nullptr;
                // This field is enabled only after the live generator witness
                // proves it equals its actual hkaAnimationBinding pointer.
                const RE::hkaAnimationBinding* binding{};
                if(!ReadSafe(reinterpret_cast<const std::byte*>(wrapper)+0x10,binding)||!HasVtable(binding,bindingTable))return nullptr;
                return binding;
            }
            bool Eligible(const RE::hkaAnimationBinding* b){
                const auto* a=b?b->animation.get():nullptr;
                return a&&b->blendHint.get()==RE::hkaAnimationBinding::BlendHint::kNormal&&
                    a->numberOfTransformTracks>=48&&a->numberOfTransformTracks<=static_cast<int>(StaticPoseHkx::kMaxTracks)&&
                    std::isfinite(a->duration)&&a->duration>0&&a->duration<=StaticPoseHkx::kMaxDuration;
            }
            auto* Names(RE::hkbCharacter& c){
                auto* data=c.setup?c.setup->data.get():nullptr;
                return data&&data->stringData?&data->stringData->animationNames:nullptr;
            }
            const RE::hkbAnimationBindingSet* Calibrate(RE::hkbCharacter& c,RE::hkbClipGenerator& clip){
                const auto* names=Names(c);const auto idx=clip.animationBindingIndex;
                if(!names||names->size()<=0||names->size()>65535||idx>=names->size()||!names->data())return nullptr;
                const auto* name=(*names)[idx].c_str();
                if(!name||!*name)return nullptr;
                // OAR changes animationBindingIndex without changing the
                // original generator name. Live binding identity is the witness.
                static const auto setTable=REL::Relocation<std::uintptr_t>{RE::VTABLE_hkbAnimationBindingSet[0]}.address();
                const auto* control=clip.animationControl.get();
                const auto* live=control&&control->binding?control->binding:clip.binding;
                if(!live)return nullptr;
                using GetSet=RE::hkbAnimationBindingSet*(*)(RE::hkbCharacter*);
                static REL::Relocation<GetSet> getSet{REL::VariantID(57886,58459,0xA368F0)};
                const void* candidates[]{getSet(&c),c.animationBindingSet.get(),c.setup?c.setup->animationBindingSet.get():nullptr};
                for(const auto* raw:candidates){
                    if(!HasVtable(raw,setTable))continue;
                    const auto* set=static_cast<const RE::hkbAnimationBindingSet*>(raw);
                    if(set->bindings.size()<=0||set->bindings.size()>65535)continue;
                    const auto* bound=BindingAt(*set,idx);
                    if(bound==live||(bound&&bound->animation.get()&&bound->animation.get()==live->animation.get()))
                        return set;
                }
                return nullptr;
            }
        }
        void RequestCatalog(RE::Actor* actor) noexcept{
            try{
                OarInterop::Connect();
                auto held=HoldGraph(actor);
                // Catalog observation must be armed before any pose editor or
                // native playback activation. Reuse the existing chained clip hook.
                const bool observerReady=held&&AnimationPlayerRuntime::GetSingleton().EnsurePauseHook();
                auto* c=observerReady?&held->characterInstance:nullptr;
                std::scoped_lock lock(mutex);
                ReleaseLoad();graphLease=std::move(held);nativePending=false;
                model.entries.clear();model.actor=actor?actor->GetFormID():0;model.calibrated=false;
                character=c;job.reset();result.reset();scan=c!=nullptr;model.pending=scan;
                model.status=scan?"Reading native behavior animation catalog...":(graphLease?"Native graph observer unavailable":"Actor graph unavailable");
                ++model.revision;deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
                requestedCharacter.store(c,std::memory_order_release);
            }catch(...){Cancel(false);}
        }
        static bool RequestClipImpl(std::uint32_t actor,std::uint64_t session,std::uint32_t index,std::string path,bool preview,bool unified) noexcept{
            try{
                auto& pose=ActorPoseRuntime::GetSingleton();
                const auto snapshot=pose.Snapshot();
                const bool closedPreview=unified&&preview&&!snapshot.editorOpen;
                if(unified&&(!pose.CanUnifiedPreview(actor,session)||
                    (closedPreview&&AnimationPlayerRuntime::GetSingleton().Snapshot().actorFormId!=actor)))return false;
                std::scoped_lock lock(mutex);
                if(model.pending||model.actor!=actor||!character||!model.calibrated)return false;
                const auto row=std::find_if(model.entries.begin(),model.entries.end(),[&](const Entry& e){return e.index==index&&e.path==path&&!IsPaired(e.path)&&(e.loaded||e.loadable);});
                if(row==model.entries.end())return false;
                if(unified&&std::count_if(model.entries.begin(),model.entries.end(),[&](const Entry& e){return e.index==index&&e.path==path;})!=1)return false;
                job=Job{actor,index,session,std::move(path),preview,unified,snapshot.motion.revision,closedPreview};result.reset();
                model.pending=true;model.status="Sampling selected native clip...";++model.revision;
                deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
                requestedCharacter.store(character,std::memory_order_release);return true;
            }catch(...){return false;}
        }
        bool RequestClip(std::uint32_t actor,std::uint64_t session,std::uint32_t index,std::string path,bool preview) noexcept{
            return RequestClipImpl(actor,session,index,std::move(path),preview,false);
        }
        bool RequestUnifiedPreview(std::uint32_t actor,std::uint64_t session,std::uint32_t index,std::string path) noexcept{
            return RequestClipImpl(actor,session,index,std::move(path),true,true);
        }
        bool ReadChanged(std::uint64_t revision,Snapshot& out){
            std::scoped_lock lock(mutex);if(revision==model.revision)return false;out=model;return true;
        }
        void Cancel(bool clear) noexcept{
            AnimationPlayerRuntime::GetSingleton().CancelGameplayNativePending();
            std::scoped_lock lock(mutex);result.reset();Finish("Cancelled");character=nullptr;
            graphLease.reset();if(clear){model.entries.clear();model.calibrated=false;model.actor=0;}
        }
        void Observe(RE::hkbClipGenerator* clip,const RE::hkbContext& context) noexcept{
            if(!clip||!context.character||context.character!=requestedCharacter.load(std::memory_order_acquire))return;
            try{
                std::scoped_lock lock(mutex);
                if(context.character!=character||(!scan&&!job))return;
                const auto* names=Names(*character);if(!names||names->size()<=0||names->size()>65535||!names->data())return;
                const auto* set=Calibrate(*character,*clip);
                if(scan){
                    if(!set&&!model.entries.empty())return;
                    std::vector<Entry> rows;
                    for(int i=0;i<names->size();++i){
                        const auto* name=(*names)[i].c_str();
                        if(!name||!*name)continue;
                        std::string path(name);if(path.size()>512||!Fold(path).ends_with(".hkx"))continue;
                        const auto* binding=set?BindingAt(*set,i):nullptr;
                        const bool paired=IsPaired(path);
                        const bool loaded=!paired&&Eligible(binding);
                        const bool loadable=!paired&&set&&i<set->bindings.size()&&(!binding||!binding->animation.get());
                        rows.push_back({static_cast<std::uint32_t>(i),std::move(path),0,loaded,loadable});
                        rows.back().category=Category(rows.back().path);
                    }
                    // If no live witness exists, retain a truthful name catalog
                    // and wait for a matching generator rather than guessing ABI.
                    model.entries=std::move(rows);model.calibrated=set!=nullptr;
                    if(!set){++model.revision;return;}
                    std::stable_sort(model.entries.begin(),model.entries.end(),[](const Entry& a,const Entry& b){
                        if(a.category!=b.category)return a.category<b.category;
                        // F3l R2: by name only. A preview loads its clip, and "ready first" moved the row just clicked.
                        return Fold(a.path)<Fold(b.path);
                    });
                    const auto loaded=std::count_if(model.entries.begin(),model.entries.end(),[](const Entry& e){return e.loaded;});
                    const auto loadable=std::count_if(model.entries.begin(),model.entries.end(),[](const Entry& e){return e.loadable;});
                    const auto replacements=std::count_if(model.entries.begin(),model.entries.end(),[](const Entry& e){return IsReplacer(e.path);});
                    const auto paired=std::count_if(model.entries.begin(),model.entries.end(),[](const Entry& e){return IsPaired(e.path);});
                    spdlog::info("CINEMA_GAMEPLAY_BROWSER pairedSeparated={} singleActorOnly=1",paired);
                    spdlog::info("CINEMA_GAMEPLAY_BROWSER catalog=PASS actor={:08X} names={} loaded={} loadable={} replacers={} witness='{}' index={}",
                        model.actor,model.entries.size(),loaded,loadable,replacements,clip->animationName.c_str(),clip->animationBindingIndex);
                    Finish(std::format("{} clips / {} ready / {} on demand / {} replacers",model.entries.size(),loaded,loadable,replacements));return;
                }
                if(!set)return;
                Result captured;captured.job=*job;
                const auto i=job->index;
                if(i>=static_cast<std::uint32_t>(names->size())||!(*names)[i].c_str()||
                    Fold((*names)[i].c_str())!=Fold(job->path))captured.failure="Binding name changed / refresh catalog";
                else{
                    auto* manager=RE::AnimationFileManagerSingleton::GetSingleton();
                    const auto* binding=BindingAt(*set,i);
                    if(!binding||!binding->animation.get()){
                        if(i>=static_cast<std::uint32_t>(set->bindings.size())||!manager)captured.failure="Native binding slot unavailable";
                        else{
                            if(!queueIssued){
                                loadToken.index=static_cast<std::uint16_t>(i);
                                queueIssued=true;
                                const auto rc=manager->Queue(context,loadToken.Wire(),nullptr);
                                spdlog::info("CINEMA_GAMEPLAY_BROWSER nativeLoad=QUEUED index={} state={} rc={} path='{}'",i,loadToken.state,rc,job->path);
                            }
                            if(loadToken.state==8)manager->Load(context,loadToken.Wire(),nullptr);
                            binding=BindingAt(*set,i);
                            if(!binding||!binding->animation.get())return;
                        }
                    }
                    if(captured.failure.empty()){
                        if(!Eligible(binding))captured.failure="Unsupported partial or additive animation";
                        else if(!SampleClip(*binding,captured.clip,captured.indices,captured.failure,0,job->path)&&captured.failure.empty())captured.failure="Native sampling failed";
                    }
                }
                ReleaseLoad();
                result=std::move(captured);job.reset();requestedCharacter.store(nullptr,std::memory_order_release);
            }catch(const std::exception& e){std::scoped_lock lock(mutex);Finish(std::string("Native catalog failed: ")+e.what());}
            catch(...){std::scoped_lock lock(mutex);Finish("Native catalog failed");}
        }
        void Poll() noexcept{
            std::optional<Result> ready;
            try{
                auto& runtime=AnimationPlayerRuntime::GetSingleton();
                auto& pose=ActorPoseRuntime::GetSingleton();
                std::optional<Job> nativeIntent;
                {std::scoped_lock lock(mutex);nativeIntent=unifiedNativePreview;}
                if(nativeIntent){
                    const auto now=pose.Snapshot();
                    if(!now.editorOpen||now.actorFormId!=nativeIntent->actor||now.motion.session!=nativeIntent->session||
                        now.motion.revision!=nativeIntent->revision||!pose.CanUnifiedPreview(nativeIntent->actor,nativeIntent->session))
                        runtime.CancelGameplayNativePending();
                }
                if(auto outcome=runtime.PollGameplayNative()){
                    std::scoped_lock lock(mutex);
                    if(nativePending){
                        const bool success=*outcome=="PREVIEW READY"||*outcome=="EDIT READY";
                        if(success&&*outcome=="PREVIEW READY"&&unifiedNativePreview)pose.MarkUnifiedPreview(unifiedNativePreview->actor);
                        else if(success&&*outcome=="EDIT READY")pose.ForgetUnifiedPreview();
                        Finish(*outcome);
                        spdlog::info("CINEMA_GAMEPLAY_BROWSER nativeHandoff={} detail='{}'",success?"PASS":"REJECTED",*outcome);
                    }
                }
                {std::scoped_lock lock(mutex);if(!model.pending||nativePending)return;}
                const auto state=ActorPoseRuntime::GetSingleton().Snapshot();
                {
                    std::scoped_lock lock(mutex);
                    if(!model.pending)return;
                    const auto selected=state.editorOpen?state.actorFormId:runtime.Snapshot().actorFormId;
                    if(selected!=model.actor||(!scan&&job&&!job->closedPreview&&!state.editorOpen)||
                        (!scan&&result&&!result->job.closedPreview&&!state.editorOpen)){
                        result.reset();Finish("Actor or editor changed");character=nullptr;return;
                    }
                    if(result)ready=std::exchange(result,std::nullopt);
                    else if(std::chrono::steady_clock::now()>=deadline){
                        const auto status=scan?"Graph binding witness unavailable / refresh":"Native clip sampling timed out";
                        Finish(status);return;
                    }
                }
                if(!ready)return;
                auto& r=*ready;auto* actor=RE::TESForm::LookupByID<RE::Actor>(r.job.actor);
                bool ok=false;
                if(r.job.unified&&((state.editorOpen==r.job.closedPreview)||state.motion.revision!=r.job.revision||
                    !pose.CanUnifiedPreview(r.job.actor,r.job.session)))
                    r.failure="PREVIEW CANCELLED / AUTHORING OWNER CHANGED";
                if(r.failure.empty()&&actor&&actor->Get3D()&&state.motion.session==r.job.session&&
                    FindCharacter(actor)==character&&
                    MapNativePoseClip(*actor,r.clip,r.indices,r.failure)){
                    if(PoseScaleProjection::Needs(r.clip.samples)){
                        // Keep ordinary uniform playback unchanged. If the
                        // standalone projection cannot represent this source,
                        // route to an exact, registered native graph witness.
                        PoseClipBinding preflight;auto copy=r.clip;
                        std::string reason;
                        if(!BindPoseClip(*actor,copy,preflight,reason,false)){
                            if(r.job.closedPreview){
                                std::scoped_lock lock(mutex);Finish("This clip needs the editor / press Load");
                                return;
                            }
                            PoseClipBinding graphPreflight;
                            auto nativeCopy=r.clip;
                            if(!BindPoseClip(*actor,nativeCopy,graphPreflight,r.failure,true)){
                                r.failure="NATIVE SKELETON BIND FAILED / "+r.failure;
                            }else{
                                bool ready=true;
                                if(r.job.unified&&pose.OwnsUnifiedPreview(r.job.actor,r.job.session)){
                                    ready=pose.StopUnifiedPreview(r.job.actor,r.job.session)&&FindCharacter(actor)==character;
                                    if(!ready)r.failure="PREVIOUS PREVIEW COULD NOT BE RELEASED";
                                }
                                if(ready&&runtime.BeginGameplayNative(actor,r.job.index,r.job.path,r.job.preview,r.failure)){
                                    const auto staged=pose.Snapshot();
                                    std::scoped_lock lock(mutex);
                                    nativePending=true;
                                    if(r.job.unified){r.job.session=staged.motion.session;r.job.revision=staged.motion.revision;unifiedNativePreview=r.job;}
                                    model.status="Waiting for exact native graph...";++model.revision;
                                    deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                                    return;
                                }
                            }
                        }else ok=ActorPoseRuntime::GetSingleton().ImportGameplayAnimation(std::move(r.clip),r.job.path,r.job.actor,r.job.session,r.job.preview);
                    }else ok=ActorPoseRuntime::GetSingleton().ImportGameplayAnimation(std::move(r.clip),r.job.path,r.job.actor,r.job.session,r.job.preview);
                    if(!ok&&r.failure.empty())r.failure="Import rejected / active project preserved";
                }
                if(ok&&r.job.unified)pose.MarkUnifiedPreview(r.job.actor);
                else if(ok&&!r.job.preview)pose.ForgetUnifiedPreview();
                if(!ok&&r.failure.empty())r.failure="Actor or project changed";
                std::scoped_lock lock(mutex);
                Finish(ok?(r.job.preview?"PREVIEW READY":"EDIT READY"):r.failure);
                spdlog::info("CINEMA_GAMEPLAY_BROWSER import={} source='{}' mode={} detail='{}'",ok?"PASS":"REJECTED",r.job.path,r.job.preview?"PREVIEW":"EDIT",model.status);
            }catch(...){std::scoped_lock lock(mutex);Finish("Native clip import exception");}
        }
    }

    void AnimationPlayerRuntime::ArmAmbientClip(RE::Actor* actor) noexcept
    {
        OarInterop::Connect();
        auto* character = ResolveActorCharacter(actor);
        if(character && character==ambientCharacter_.load(std::memory_order_acquire) &&
           ambientActorFormId_==(actor?actor->GetFormID():0U))
            return;
        // Ensure the already existing chained read-only clip hook is present;
        // never start/stop Skyrim animation or seize the graph.
        const bool ready=character && EnsurePauseHook();
        ambientCharacter_.store(nullptr,std::memory_order_release);
        ambientNeedCapture_.store(false,std::memory_order_release);
        {
            const std::scoped_lock lock(ambientMutex_);
            ++ambientEpoch_;
            ambientResult_.reset();
            ambientMotion_.reset();
            ambientFullCapture_.store(false);ambientFullReady_=false;ambientEditRequested_=false;
            ambientSource_.clear();
            ambientError_=ready?"":"SKYRIM GRAPH / CLIP HOOK UNAVAILABLE";
            ambientActorFormId_=actor?actor->GetFormID():0U;
            ++ambientRevision_;
        }
        ambientGenerator_.store(nullptr,std::memory_order_release);
        ambientObservedTime_.store(0.0F,std::memory_order_release);
        ambientSeenMilliseconds_.store(0,std::memory_order_release);
        ambientArmMilliseconds_.store(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                MotionClock::now().time_since_epoch()).count(),
            std::memory_order_release);
        ambientNeedCapture_.store(ready,std::memory_order_release);
        ambientCharacter_.store(ready?character:nullptr,std::memory_order_release);
        spdlog::info(
            "CINEMA_MOTION ambient=ARM actor={:08X} character=0x{:X} hookReady={} authority=READ_ONLY_NO_GRAPH_MUTATION",
            ambientActorFormId_,reinterpret_cast<std::uintptr_t>(character),ready);
    }

    void AnimationPlayerRuntime::DisarmAmbientClip() noexcept
    {
        providerAmbientSampling.store(false,std::memory_order_release);
        providerAmbientAnimation.store(nullptr,std::memory_order_release);
        providerAmbient={};
        ambientCharacter_.store(nullptr,std::memory_order_release);
        ambientNeedCapture_.store(false,std::memory_order_release);
        ambientGenerator_.store(nullptr,std::memory_order_release);
        {
            const std::scoped_lock lock(ambientMutex_);
            ++ambientEpoch_;
            ambientResult_.reset();
            ambientMotion_.reset();
            ambientFullCapture_.store(false);ambientFullReady_=false;ambientEditRequested_=false;
            ambientSource_.clear();
            ambientError_.clear();
            ambientActorFormId_=0;
            ++ambientRevision_;
        }
    }

    AnimationPlayerRuntime::GroupPreviewCaptureState& AnimationPlayerRuntime::GroupPreviewCapture() noexcept
    {
        static GroupPreviewCaptureState state;return state;
    }

    void AnimationPlayerRuntime::CancelGroupPreviewCapture() noexcept
    {
        const std::scoped_lock lock(motionImportMutex_);
        auto& state=GroupPreviewCapture();
        ++state.serial;state.active=false;state.delivered=false;state.roles.clear();
        groupPreviewEditPending_=false;groupPreviewResume_=false;
    }

    bool AnimationPlayerRuntime::BeginGroupPreviewCapture(std::string& reason)
    {
        std::vector<PreviewRoleSource> sources;
        if(runState_!=AnimationPlayerRunState::Paused||!pauseRequested_.load(std::memory_order_acquire)||
           !ResolveOwnedPreviewSources(sources,reason)){
            if(reason.empty())reason="PAUSE EXACT OWNED CAST FIRST";return false;
        }
        if(PreviewClockCaptureState(reason)<0)return false;
        std::vector<GroupPreviewCaptureState::Role> prepared;
        for(std::size_t i=0;i<sources.size();++i){
            auto* actor=ResolvePairOwnedActor(static_cast<std::uint8_t>(i));
            auto* character=ResolveActorCharacter(actor);
            if(!actor||actor->GetFormID()!=sources[i].actor||!actor->Get3D()||!character||
               pauseCharacters_[i].load(std::memory_order_acquire)!=character||
               AuthorityDecision(actor)!=AnimationAuthorityDecision::Allow){
                reason="ROLE GRAPH OR PAUSE IDENTITY CHANGED";return false;
            }
            GroupPreviewCaptureState::Role row;row.source=std::move(sources[i]);
            row.root=reinterpret_cast<std::uintptr_t>(actor->Get3D());
            row.character=reinterpret_cast<std::uintptr_t>(character);
            for(const auto& prior:prepared)if(prior.character==row.character||prior.source.actor==row.source.actor){
                reason="DUPLICATE ACTOR GRAPH";return false;
            }
            prepared.push_back(std::move(row));
        }
        const std::scoped_lock lock(motionImportMutex_);
        auto& state=GroupPreviewCapture();
        if(state.active){reason="GROUP CAPTURE ALREADY PENDING";return false;}
        ++state.serial;state.roles=std::move(prepared);state.active=true;state.delivered=false;
        state.deadline=MotionClock::now()+std::chrono::seconds(12);
        spdlog::info("CINEMA_GROUP_PREVIEW capture=ARM roles={} graphMutation=0",state.roles.size());
        return true;
    }

    void AnimationPlayerRuntime::ObserveGroupPreviewCapture(RE::hkbClipGenerator* clip,const RE::hkbContext& context) noexcept
    {
        if(!clip||!context.character||!pauseRequested_.load(std::memory_order_acquire)||
            !PreviewClockCaptureFrozen())return;
        try {
            const auto identity=reinterpret_cast<std::uintptr_t>(context.character);
            const auto source=RegisteredClipIdentity::Native(OarInterop::Source(clip));
            if(source.empty())return;
            const auto* control=clip->animationControl.get();
            const auto* binding=control&&control->binding?control->binding:clip->binding;
            const auto* animation=binding?binding->animation.get():nullptr;
            if(!animation)return;
            std::uint64_t serial{};std::size_t slot{};std::string label;
            const auto generator=reinterpret_cast<std::uintptr_t>(clip);
            const auto nativeAnimation=reinterpret_cast<std::uintptr_t>(animation);
            {
                const std::scoped_lock lock(motionImportMutex_);
                auto& state=GroupPreviewCapture();
                if(!state.active)return;
                const auto it=std::find_if(state.roles.begin(),state.roles.end(),[&](const auto& row){
                    return row.character==identity&&row.source.path==source;
                });
                if(it==state.roles.end())return;
                if(it->ready){
                    if(it->generator!=generator||it->animation!=nativeAnimation){
                        it->error="ROLE GENERATOR CHANGED AFTER CAPTURE";return;
                    }
                    it->time=clip->localTime;it->seen=MotionClock::now();return;
                }
                if(it->sampling||!it->error.empty())return;
                serial=state.serial;slot=static_cast<std::size_t>(it-state.roles.begin());
                label=it->source.path;it->sampling=true;
            }
            StaticPoseHkx::Clip sampled;std::vector<std::int16_t> indices;std::string error;
            try{
                if(!SampleClip(*binding,sampled,indices,error,0,label)&&error.empty())error="ROLE SAMPLE FAILED";
            }catch(...){error="ROLE SAMPLE EXCEPTION";}
            const auto time=clip->localTime;
            const std::scoped_lock lock(motionImportMutex_);
            auto& state=GroupPreviewCapture();
            if(!state.active||state.serial!=serial||slot>=state.roles.size())return;
            auto& row=state.roles[slot];row.sampling=false;
            if(!error.empty()){row.error=std::move(error);return;}
            row.clip=std::move(sampled);row.indices=std::move(indices);
            row.generator=generator;row.animation=nativeAnimation;row.time=time;
            row.seen=MotionClock::now();row.ready=true;
            spdlog::info("CINEMA_GROUP_PREVIEW capture=ROLE_SAMPLED role=A{} actor={:08X} frames={} duration={:.9f} durationBits={:08X} generatorTime={:.9f} controlTime={:.9f}",
                slot+1,row.source.actor,row.clip.FrameCount(),row.clip.duration,
                std::bit_cast<std::uint32_t>(row.clip.duration),row.time,control?control->localTime:-1.0F);
        }catch(...){
            // No graph writes from capture, including error paths.
        }
    }

    AnimationPlayerRuntime::GroupCaptureResult AnimationPlayerRuntime::PollGroupPreviewCapture(
        std::vector<CapturedPreviewRole>& out,std::string& reason)
    {
        out.clear();
        const auto fail=[&](std::string message){
            reason=std::move(message);CancelGroupPreviewCapture();
            spdlog::warn("CINEMA_GROUP_PREVIEW capture=REJECTED reason='{}' ownership=UNCHANGED",reason);
            return GroupCaptureResult::Rejected;
        };
        if(PreviewClockCaptureState(reason)<0)return fail(reason);
        std::vector<PreviewRoleSource> expected;
        if(runState_!=AnimationPlayerRunState::Paused||!pauseRequested_.load(std::memory_order_acquire)||
           !ResolveOwnedPreviewSources(expected,reason))
            return fail(reason.empty()?"PREVIEW OWNERSHIP CHANGED":reason);
        std::vector<GroupPreviewCaptureState::Role> ready;
        {
            const std::scoped_lock lock(motionImportMutex_);
            auto& state=GroupPreviewCapture();
            if(!state.active||state.delivered){reason="NO UNDRAINED GROUP CAPTURE";return GroupCaptureResult::Rejected;}
            if(state.roles.size()!=expected.size())reason="CAST COUNT CHANGED";
            if(reason.empty())for(std::size_t i=0;i<expected.size();++i){
                const auto& row=state.roles[i];const auto& wanted=expected[i];
                if(row.source.actor!=wanted.actor||row.source.event!=wanted.event||row.source.path!=wanted.path){
                    reason="CAST OR SOURCE CHANGED";break;
                }
                if(!row.error.empty()){reason=row.error;break;}
            }
            if(reason.empty()&&MotionClock::now()>=state.deadline)reason="GROUP CAPTURE TIMEOUT";
            if(reason.empty()&&(!PreviewClockCaptureFrozen()||
                std::any_of(state.roles.begin(),state.roles.end(),[](const auto& row){return !row.ready;})))
                return GroupCaptureResult::Pending;
            if(reason.empty()){
                const auto now=MotionClock::now();
                if(std::any_of(state.roles.begin(),state.roles.end(),[&](const auto& row){
                    return now-row.seen>=std::chrono::milliseconds(750);
                }))return GroupCaptureResult::Pending;
                // Keep identities/time witnesses live until the main-thread
                // editor transaction has committed or rolled back. Only the
                // immutable sample payload is consumed.
                ready.reserve(state.roles.size());
                for(auto& source:state.roles){
                    GroupPreviewCaptureState::Role row;
                    row.source=source.source;row.root=source.root;row.character=source.character;
                    row.generator=source.generator;row.animation=source.animation;
                    row.seen=source.seen;row.time=source.time;row.ready=true;
                    row.clip=std::move(source.clip);row.indices=std::move(source.indices);
                    ready.push_back(std::move(row));
                }
                state.delivered=true;
            }
        }
        if(!reason.empty())return fail(reason);
        std::vector<CapturedPreviewRole> validated;
        std::size_t frames{};float duration{};std::uint32_t sharedFrame{};
        bool gridMismatch=false,playheadMismatch=false;
        for(std::size_t i=0;i<ready.size();++i){
            auto& row=ready[i];auto* actor=ResolvePairOwnedActor(static_cast<std::uint8_t>(i));
            if(!actor||actor->GetFormID()!=row.source.actor||
               reinterpret_cast<std::uintptr_t>(actor->Get3D())!=row.root||
               reinterpret_cast<std::uintptr_t>(ResolveActorCharacter(actor))!=row.character||
               reinterpret_cast<std::uintptr_t>(pauseCharacters_[i].load(std::memory_order_acquire))!=row.character||
               AuthorityDecision(actor)!=AnimationAuthorityDecision::Allow)
                return fail("ROLE RIG OR CHARACTER CHANGED");
            if(!MapNativePoseClip(*actor,row.clip,row.indices,reason))
                return fail(reason.empty()?"ROLE NATIVE MAPPING FAILED":reason);
            PoseMotion motion;
            if(!motion.Load(row.clip)||!std::isfinite(row.time)||row.time<0||row.time>row.clip.duration)
                return fail("ROLE MOTION OR CLOCK INVALID");
            const auto frame=motion.NearestFrame(row.time);
            if(i==0){frames=row.clip.FrameCount();duration=row.clip.duration;sharedFrame=frame;}
            else{
                gridMismatch|=row.clip.FrameCount()!=frames||row.clip.duration!=duration;
                playheadMismatch|=frame!=sharedFrame;
            }
            spdlog::info("CINEMA_GROUP_PREVIEW capture=ROLE_CLOCK role=A{} actor={:08X} frames={} duration={:.9f} durationBits={:08X} observedTime={:.9f} observedBits={:08X} nearestFrame={} anchorFrame={}",
                i+1,row.source.actor,row.clip.FrameCount(),row.clip.duration,
                std::bit_cast<std::uint32_t>(row.clip.duration),row.time,std::bit_cast<std::uint32_t>(row.time),frame,sharedFrame);
            validated.push_back({std::move(row.source),std::move(row.clip),std::move(row.indices),row.time,
                row.root,row.character,row.generator,row.animation,row.seen});
        }
        // Source grid and observed frame equality are still exact admission
        // requirements. Never fabricate a shared witness or seek on rejection.
        if(gridMismatch)return fail("GROUP SOURCE GRID MISMATCH");
        if(playheadMismatch)return fail("GROUP PLAYHEAD MISMATCH");
        out=std::move(validated);
        spdlog::info("CINEMA_GROUP_PREVIEW capture=VALIDATED roles={} frames={} duration={:.6f} frame={} ownership=UNCHANGED",
            out.size(),frames,duration,sharedFrame);
        return GroupCaptureResult::Ready;
    }

    void AnimationPlayerRuntime::PollGroupPreviewHandoff() noexcept
    {
        if(!groupPreviewEditPending_)return;
        const bool resume=groupPreviewResume_;
        std::string reason;
        try{
            std::vector<CapturedPreviewRole> roles;
            const auto result=PollGroupPreviewCapture(roles,reason);
            if(result==GroupCaptureResult::Pending)return;
            if(result==GroupCaptureResult::Ready&&
               ActorPoseRuntime::GetSingleton().OpenCapturedGroupPreview(roles,reason)){
                CancelGroupPreviewCapture();
                SetEditorOpen(false);
                Bump("GROUP EDIT READY");
                return;
            }
        }catch(const std::exception& e){reason=e.what();}
        catch(...){reason="GROUP HANDOFF EXCEPTION";}
        CancelGroupPreviewCapture();
        const bool rollbackIncomplete=reason.starts_with("ROLLBACK_INCOMPLETE");
        if(resume&&!rollbackIncomplete&&ownsPairGraphEvents_&&
            runState_==AnimationPlayerRunState::Paused)(void)Resume();
        spdlog::warn("CINEMA_GROUP_PREVIEW handoff=REJECTED reason='{}' previewRollback={} graphReset=0",
            reason,rollbackIncomplete?"INCOMPLETE":"PRESERVED");
        Bump("GROUP EDIT / "+reason);
    }

    static std::atomic<std::int64_t> providerGraphTick{0};
    ProviderDraftSource QueryProviderDraft(std::uint32_t actor,std::uint64_t session,const void* root) noexcept{
        try{
            const std::scoped_lock lock(providerDraftMutex);
            const auto& request=providerDraft.request;
            if(actor!=request.actor||session!=request.editorSession||root!=request.root||
               providerDraft.path.empty())return {};
            const bool current=Runtime::ProviderCaptureActor(actor)==request.identity;
            const auto now=std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        return {providerDraft.path,request.identity,current,
                current&&providerDraft.seen>0&&providerGraphTick.load(std::memory_order_acquire)-providerDraft.seen<=250};
        }catch(...){return {};}
    }
    void AdvanceProviderDraft(std::uint32_t actor,std::uint64_t before,std::uint64_t after,const void* root) noexcept{
        const std::scoped_lock lock(providerDraftMutex);
        auto& request=providerDraft.request;
        if(actor==request.actor&&before==request.editorSession&&root==request.root&&
            Runtime::ProviderCaptureActor(actor)==request.identity)request.editorSession=after;
    }
    void ForgetProviderDraft(std::uint32_t actor,std::uint64_t session) noexcept{
        const std::scoped_lock lock(providerDraftMutex);
        if(actor==providerDraft.request.actor&&session==providerDraft.request.editorSession){
            providerDraftCharacter.store(nullptr,std::memory_order_release);providerDraft={};
            ProviderClockDisarm("DRAFT_FORGOTTEN");
        }
    }
    // F3l R11: the editor goes to another actor of the same scene. The clock is not released: that moved the clips of all actors
    // to where the scene would be without the editor, and the next actor opened on that frame instead of the one just left.
    void LeaveProviderDraft(std::uint32_t actor,std::uint64_t session) noexcept{
        const std::scoped_lock lock(providerDraftMutex);
        if(actor==providerDraft.request.actor&&session==providerDraft.request.editorSession){
            providerDraftCharacter.store(nullptr,std::memory_order_release);providerDraft={};
        }
    }
    // F3l R21: the clips of the scene actors that are not in the editor. Their edits stay visible, each over its own clip only, so
    // the graph update reports whether that clip is what the actor plays. Same reading as the draft of the editor below.
    namespace {
        struct ProviderRoleClip {
            std::string path;
            const RE::hkbClipGenerator* clip{};
            const RE::hkaAnimation* animation{};
            std::int64_t checked{},seen{};
        };
        std::mutex providerRoleClipMutex;
        std::array<ProviderRoleClip,3> providerRoleClips;
        std::array<std::atomic<const RE::hkbCharacter*>,3> providerRoleCharacters{};
        void ObserveProviderRoleClip(RE::hkbClipGenerator* clip,const RE::hkbContext& context,std::int64_t now) noexcept{
            for(std::size_t i=0;i<providerRoleCharacters.size();++i){
                if(providerRoleCharacters[i].load(std::memory_order_acquire)!=context.character)continue;
                try{
                    const auto* control=clip->animationControl.get();
                    const auto* binding=control&&control->binding?control->binding:clip->binding;
                    const auto* animation=binding?binding->animation.get():nullptr;
                    // The body clip, by the rule of the capture.
                    if(!animation||binding->blendHint.get()!=RE::hkaAnimationBinding::BlendHint::kNormal||
                       animation->numberOfTransformTracks<48)return;
                    const std::scoped_lock lock(providerRoleClipMutex);
                    auto& row=providerRoleClips[i];
                    if(row.path.empty())return;
                    if(clip!=row.clip||animation!=row.animation||now-row.checked>200){
                        if(RegisteredClipIdentity::Native(OarInterop::Source(clip))!=row.path){
                            if(clip==row.clip){row.clip=nullptr;row.animation=nullptr;}
                            return;
                        }
                        row.clip=clip;row.animation=animation;row.checked=now;
                    }
                    row.seen=now;
                }catch(...){}
                return;
            }
        }
        bool WatchesProviderRoleClip() noexcept{
            return std::any_of(providerRoleCharacters.begin(),providerRoleCharacters.end(),
                [](const auto& row){return row.load(std::memory_order_acquire)!=nullptr;});
        }
    }
    void WatchProviderRoleClip(unsigned role,const RE::hkbCharacter* character,std::string path) noexcept{
        if(!role||role>providerRoleClips.size())return;
        try{
            const std::scoped_lock lock(providerRoleClipMutex);
            const bool on=character&&!path.empty();
            auto& row=providerRoleClips[role-1];row={};
            if(on){row.path=std::move(path);row.seen=providerGraphTick.load(std::memory_order_acquire);}
            providerRoleCharacters[role-1].store(on?character:nullptr,std::memory_order_release);
        }catch(...){}
    }
    bool ProviderRoleClipObserved(unsigned role) noexcept{
        if(!role||role>providerRoleClips.size())return false;
        try{
            const std::scoped_lock lock(providerRoleClipMutex);
            const auto& row=providerRoleClips[role-1];
            return !row.path.empty()&&row.seen>0&&providerGraphTick.load(std::memory_order_acquire)-row.seen<=250;
        }catch(...){return false;}
    }
    // F3l R21: the World Markers and Face panels close the editor over a draft that comes back. Until then the clip it was made on
    // is watched like that of any other actor of the scene, because the scene may start it anew or go on to another one.
    void WatchProviderDraftClip(std::uint32_t actor,std::uint64_t session,const void* root) noexcept{
        try{
            const auto source=QueryProviderDraft(actor,session,root);
            if(!source.current||source.path.empty())return;
            const RE::hkbCharacter* character{};
            {const std::scoped_lock lock(providerDraftMutex);character=providerDraft.request.character;}
            WatchProviderRoleClip(source.identity.role,character,source.path);
        }catch(...){}
    }
    // The editor is back over its draft: the clips of the scene return to its playhead and stay there, as after a capture.
    // False when the scene plays another clip by now.
    bool ResumeProviderClock(std::uint32_t id,std::uint64_t session,const void* root,float time,bool newPose,
        const RE::hkbCharacter* character,const std::array<const RE::hkbCharacter*,3>& partners) noexcept{
        try{
            if(!character||ProviderClockActive())return true;
            const auto source=QueryProviderDraft(id,session,root);
            if(source.path.empty()){
                if(!newPose)return true; // a capture on its way sets the clock itself
                ProviderClockArmActor(character,time);
            }else{
                const RE::hkbClipGenerator* generator{};
                if(source.observed){
                    const std::scoped_lock lock(providerDraftMutex);
                    if(providerDraft.request.character==character)generator=providerDraft.generator;
                }
                if(generator)ProviderClockArm(generator,character,time);
                else if(source.current&&ProviderRoleClipObserved(source.identity.role))ProviderClockArmActor(character,time);
                else{
                    spdlog::info("CINEMA_PROVIDER_CLOCK resume=OTHER_CLIP actor={:08X} source='{}' current={}",id,source.path,source.current);
                    return false;
                }
            }
            ProviderClockSetPartners(partners[0],partners[1],partners[2]);
            spdlog::info("CINEMA_PROVIDER_CLOCK resume=PASS actor={:08X} clock={:.5f} newPose={}",id,time,source.path.empty());
        }catch(...){}
        return true;
    }
    namespace {
        void ObserveProviderDraft(RE::hkbClipGenerator* clip,const RE::hkbContext& context) noexcept{
            const auto* watched=providerDraftCharacter.load(std::memory_order_acquire);
            const bool roles=WatchesProviderRoleClip(); // F3l R21
            if(!clip||!context.character||(!watched&&!roles))return;
            const auto graphNow=std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            providerGraphTick.store(graphNow,std::memory_order_release);
            if(roles)ObserveProviderRoleClip(clip,context,graphNow);
            if(context.character!=watched)return;
            try{
                const std::scoped_lock lock(providerDraftMutex);
                if(context.character!=providerDraft.request.character||clip!=providerDraft.generator)return;
                const auto* control=clip->animationControl.get();
                const auto* binding=control&&control->binding?control->binding:clip->binding;
                const auto* animation=binding?binding->animation.get():nullptr;
                if(!animation||animation!=providerDraft.animation||
                   RegisteredClipIdentity::Native(OarInterop::Source(clip))!=providerDraft.path){
                    providerDraft.seen=0;ProviderClockDisarm("GENERATOR_REUSED");return;
                }
                providerDraft.seen=std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
            }catch(...){}
        }
    }

    void AnimationPlayerRuntime::ObserveAmbientClip(
        RE::hkbClipGenerator* clip,const RE::hkbContext& context) noexcept
    {
        GameplayAnimation::Observe(clip,context);
        ObserveGroupPreviewCapture(clip,context);
        ObserveProviderDraft(clip,context);
        if(!clip || !context.character ||
           context.character!=ambientCharacter_.load(std::memory_order_acquire))
            return;
        if(ambientDiag.pending.load(std::memory_order_relaxed)){
            ++ambientDiag.callbacks;
            if(ambientDiag.paused.load(std::memory_order_relaxed))++ambientDiag.pausedCallbacks;
        }
        const auto now=MotionClock::now();
        const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count();
        if(clip==ambientGenerator_.load(std::memory_order_acquire)) {
            if(providerAmbientSampling.load(std::memory_order_acquire)){
                const auto* control=clip->animationControl.get();
                const auto* binding=control&&control->binding?control->binding:clip->binding;
                const auto* animation=binding?binding->animation.get():nullptr;
                if(!animation||animation!=providerAmbientAnimation.load(std::memory_order_acquire)){
                    // Do not extend freshness for a generator reused on another node.
                    ambientSeenMilliseconds_.store(0,std::memory_order_release);
                    return;
                }
            }
            ambientObservedTime_.store(clip->localTime,std::memory_order_relaxed);
            ambientSeenMilliseconds_.store(ms,std::memory_order_release);
            return;
        }
        if(!ambientNeedCapture_.load(std::memory_order_acquire))return;
        if(clip->atEnd || !clip->animationName.c_str() ||
           !*clip->animationName.c_str()){++ambientDiag.rejectClip;return;}
        const auto* control=clip->animationControl.get();
        const auto* binding=control&&control->binding?control->binding:clip->binding;
        const auto* animation=binding?binding->animation.get():nullptr;
        // Prefer the principal 126-track body clip. If the actor only
        // exposes a smaller non-additive animation, allow its real tracks
        // after a brief full-body preference window instead of claiming
        // the Skyrim animation has no keys.
        if(!animation ||
           binding->blendHint.get()!=RE::hkaAnimationBinding::BlendHint::kNormal ||
           animation->numberOfTransformTracks<=0){++ambientDiag.rejectBinding;return;}
        if(animation->numberOfTransformTracks<48 &&
           (ambientFullCapture_.load(std::memory_order_acquire)||
            ms-ambientArmMilliseconds_.load(std::memory_order_acquire)<850))
            {++ambientDiag.rejectTracks;return;} // Never adopt an arbitrary upper-body/additive fragment.
        if(ambientSampling_.exchange(true,std::memory_order_acq_rel))return;
        AmbientResult sample;
        sample.name=clip->animationName.c_str();
        try {
            sample.name=OarInterop::Source(clip);
            // F4: the graph names the animation of a woman after the one of a man. The file that plays is the one her character lists.
            if(!providerAmbientSampling.load(std::memory_order_acquire)&&sample.name==clip->animationName.c_str()){
                const auto* data=context.character->setup?context.character->setup->data.get():nullptr;
                const auto* names=data&&data->stringData?&data->stringData->animationNames:nullptr;
                const int at=clip->animationBindingIndex;
                if(names&&names->data()&&at>=0&&at<names->size()&&(*names)[at].c_str()&&*(*names)[at].c_str())sample.name=(*names)[at].c_str();
            }
            PlayedClip::Note(sample.name,RegisteredClipIdentity::Native(clip->animationName.c_str())); // F4
            {
                const std::scoped_lock lock(ambientMutex_);
                sample.epoch=ambientEpoch_;
                sample.full=ambientFullCapture_.load(std::memory_order_acquire);
            }
            // Preview remains capped. Edit Current requests every original
            // transform sample, never the decimated preview.
            (void)SampleClip(*binding,sample.clip,sample.indices,sample.failure,sample.full?0:481,sample.name);
        } catch(const std::exception& e) {
            sample.failure="SKYRIM CLIP SAMPLE EXCEPTION";
            spdlog::warn("CINEMA_MOTION ambient=SAMPLE_EXCEPTION reason='{}'",e.what());
        }
        ++ambientDiag.samples;
        if(!sample.failure.empty())++ambientDiag.sampleFailures;
        if(context.character==ambientCharacter_.load(std::memory_order_acquire)) {
            const std::scoped_lock lock(ambientMutex_);
            if(sample.epoch==ambientEpoch_ &&
               ambientNeedCapture_.load(std::memory_order_acquire)) {
                const bool success=sample.failure.empty() &&
                    sample.clip.FrameCount()>1 && sample.clip.trackCount>0;
                ambientResult_=std::move(sample);
                if(providerAmbientSampling.load(std::memory_order_acquire))
                    providerAmbientAnimation.store(success?animation:nullptr,std::memory_order_release);
                ambientGenerator_.store(success?clip:nullptr,std::memory_order_release);
                ambientObservedTime_.store(clip->localTime,std::memory_order_release);
                ambientSeenMilliseconds_.store(ms,std::memory_order_release);
                ambientNeedCapture_.store(false,std::memory_order_release);
            }
        }
        ambientSampling_.store(false,std::memory_order_release);
    }

    bool AnimationPlayerRuntime::RequestAmbientEdit(RE::Actor* actor) noexcept
    {
        if(!actor||!actor->Get3D())return false;
        const bool provider=IsProviderParticipant(actor);
        const auto identity=Runtime::ProviderCaptureActor(actor->GetFormID());
        if(provider){
            if(!identity||!CatalogReady())return false;
        }else if(AuthorityDecision(actor)!=AnimationAuthorityDecision::Allow||identity)return false;
        ArmAmbientClip(actor);
        if(!ambientCharacter_.load(std::memory_order_acquire))return false;
        {
            const std::scoped_lock lock(ambientMutex_);
            // Repeated clicks during the same request must not invalidate the
            // in-flight native sample or continuously postpone its deadline.
            if(ambientEditRequested_)return !provider||
                (providerAmbient.identity==identity&&providerAmbient.actor==actor->GetFormID()&&
                 providerAmbient.root==actor->Get3D());
            providerAmbient=provider?ProviderAmbientRequest{identity,actor->GetFormID(),
                ActorPoseRuntime::GetSingleton().GameplayNativeSession(),actor->Get3D(),
                ambientCharacter_.load(std::memory_order_acquire)}:ProviderAmbientRequest{};
            providerAmbientAnimation.store(nullptr,std::memory_order_release);
            providerAmbientSampling.store(provider,std::memory_order_release);
            ++ambientEpoch_;ambientResult_.reset();ambientFullReady_=false;
            ambientFullCapture_.store(true,std::memory_order_release);
            ambientEditRequested_=true;ambientEditDeadline_=MotionClock::now()+std::chrono::seconds(8);
            ambientError_.clear();
            ambientGenerator_.store(nullptr,std::memory_order_release);
            ambientDiag.Begin();
            ambientNeedCapture_.store(true,std::memory_order_release);
        }
        spdlog::info("CINEMA_MOTION ambientEdit=REQUEST actor={:08X} resolution=FULL_NATIVE",actor->GetFormID());
        return true;
    }

    void AnimationPlayerRuntime::PollAmbientEdit() noexcept
    {
        if(!ambientEditRequested_)return;
        auto& pose=ActorPoseRuntime::GetSingleton();
        auto* actor=RE::TESForm::LookupByID<RE::Actor>(ambientActorFormId_);
        const bool provider=bool(providerAmbient.identity);
        const auto requestActor=ambientActorFormId_;
        // Only retire this request's pending status. Never overwrite a newer
        // editor/actor status or a specific rejection from ImportCurrentAnimation.
        const auto reportPending=[&](std::string_view reason){
            if(!pose.EditorOpen())return;
            const auto current=pose.Snapshot();
            if(current.actorFormId!=requestActor)return;
            if(current.status=="CAPTURING PROVIDER SOURCE / PLAYBACK RETAINED"||
                current.status=="IMPORTING CURRENT SKYRIM ANIMATION"||
                current.status=="CURRENT ANIMATION / PAUSED / RESUME TO CAPTURE")
                pose.ReportAnimationImportFailure(reason);
        };
        const bool providerCurrent=provider&&actor&&IsProviderParticipant(actor)&&
            Runtime::ProviderCaptureActor(actor->GetFormID())==providerAmbient.identity&&
            actor->GetFormID()==providerAmbient.actor&&actor->Get3D()==providerAmbient.root&&
            ResolveActorCharacter(actor)==providerAmbient.character&&
            pose.GameplayNativeSession()==providerAmbient.editorSession;
        if(!pose.EditorOpen()||!actor||(provider?!providerCurrent:
            AuthorityDecision(actor)!=AnimationAuthorityDecision::Allow)){
            reportPending(provider?"PROVIDER SESSION OR ACTOR IDENTITY CHANGED":
                "ACTOR OR ANIMATION AUTHORITY CHANGED");
            ambientDiag.Finish(pose.EditorOpen()?"IDENTITY_CHANGED":"EDITOR_CLOSED");
            DisarmAmbientClip();return;
        }
        const auto state=pose.Snapshot();
        if(state.actorFormId!=ambientActorFormId_||state.motion.moving||
            state.baseMode!=ActorPoseBaseMode::CurrentAnimation||state.savedPoseBase||
            !state.namedPose.Empty()||state.undoAvailable||state.redoAvailable||state.pinCount){
            spdlog::info("CINEMA_GAMEPLAY_CURRENT capture=CANCELLED actor={:08X} existingSession=PRESERVED",ambientActorFormId_);
            reportPending("CAPTURE CANCELLED / ACTIVE EDIT PRESERVED");
            ambientDiag.Finish("CANCELLED");
            DisarmAmbientClip();return;
        }
        auto* ui=RE::UI::GetSingleton();
        const bool worldPaused=ui&&ui->GameIsPaused();
        ambientDiag.paused.store(worldPaused);
        const auto view=AmbientMotionPreview();
        if(ambientFullReady_&&ambientMotion_){
            // Copy before adoption: the session switch disarms the observer.
            auto clip=ambientMotion_->SourceClip();const auto source=ambientSource_;
            if(provider){
                const auto path=RegisteredClipIdentity::Native(source);
                auto route=OStimRoleRoutes::routes.find(path);
                // F4: Open Animation Replacer plays another file in the place of this animation. The scene asked for the name that the
                // clip still has, and that name has to pass the same rules.
                const auto asked=route==OStimRoleRoutes::routes.end()?PlayedClip::Asked(path):std::string{};
                if(!asked.empty())route=OStimRoleRoutes::routes.find(asked);
                const auto now=std::chrono::duration_cast<std::chrono::milliseconds>(
                    MotionClock::now().time_since_epoch()).count();
                const auto seen=ambientSeenMilliseconds_.load(std::memory_order_acquire);
                const auto role=providerAmbient.identity.role;
                // Same acceptance rule as before, evaluated in the same order, but the
                // first failing condition is named so a rejection is diagnosable.
                const char* rejectReason=nullptr;
                if(path.empty())rejectReason="PATH_EMPTY";
                else if(route==OStimRoleRoutes::routes.end())rejectReason="ROUTE_MISSING";
                else if(route->second.ambiguous)rejectReason="ROUTE_AMBIGUOUS";
                else if(!role||role>4)rejectReason="ROLE_INVALID";
                else if(!(route->second.roles&(1U<<(role-1))))rejectReason="ROLE_MASK_MISMATCH";
                else if(!ambientGenerator_.load(std::memory_order_acquire))rejectReason="GENERATOR_LOST";
                else if(!providerAmbientAnimation.load(std::memory_order_acquire))rejectReason="ANIMATION_LOST";
                else if(!seen)rejectReason="NEVER_SEEN";
                else if(now-seen>250){
                    rejectReason="STALE_OVER_250MS";
                    // F3l R2: sampling a long clip, or one slow frame, can take that long by itself. Judge the capture
                    // on the next observation of the clip, for at most 2 s, before it is refused by the same rule.
                    static std::uint64_t staleEpoch=~0ULL;static std::int64_t staleSince=0;
                    if(staleEpoch!=static_cast<std::uint64_t>(ambientEpoch_)){
                        staleEpoch=static_cast<std::uint64_t>(ambientEpoch_);staleSince=now;
                        spdlog::info("CINEMA_PROVIDER_AUTHORING capture=WAIT actor={:08X} role={} reason=STALE_OVER_250MS seenAgeMs={}",
                            actor->GetFormID(),role,static_cast<long long>(now-seen));
                    }
                    if(now-staleSince<2000)return;
                }
                if(rejectReason){
                    const bool routeFound=route!=OStimRoleRoutes::routes.end();
                    // F0 DIAGNOSTIC ONLY: no gate/guard change.
                    if(!routeFound){
                        std::string leaf=path;
                        const auto cut=leaf.find_last_of('\\');
                        if(cut!=std::string::npos)leaf=leaf.substr(cut+1);
                        unsigned leafMatches=0;std::string firstMatch;
                        if(!leaf.empty())for(const auto& entry:OStimRoleRoutes::routes){
                            const auto& k=entry.first;
                            if(k.size()>=leaf.size()&&k.compare(k.size()-leaf.size(),leaf.size(),leaf)==0){
                                if(!leafMatches)firstMatch=k+"|event="+entry.second.event+"|roles="+std::to_string(static_cast<unsigned>(entry.second.roles));
                                ++leafMatches;
                            }
                        }
                        spdlog::warn("CINEMA_PROVIDER_ROUTE_DIAG key='{}' keyEmpty={} routes={} leaf='{}' leafMatches={} first='{}'",
                            path,path.empty()?1:0,OStimRoleRoutes::routes.size(),leaf,leafMatches,firstMatch);
                    }
                    pose.ReportAnimationImportFailure("PROVIDER SOURCE OR ROLE NOT VERIFIED");
                    spdlog::warn("CINEMA_PROVIDER_AUTHORING capture=REJECTED actor={:08X} role={} source='{}' reason={} event='{}' roles=0x{:X} ambiguous={} seenAgeMs={} asked='{}'",
                        actor->GetFormID(),role,source,rejectReason,
                        routeFound?route->second.event:std::string{},
                        routeFound?static_cast<unsigned>(route->second.roles):0U,
                        routeFound&&route->second.ambiguous?1:0,
                        seen?static_cast<long long>(now-seen):-1LL,asked);
                    ambientDiag.Finish(rejectReason);
                    DisarmAmbientClip();return;
                }
                spdlog::info("CINEMA_PROVIDER_AUTHORING capture=VERIFIED providerSession={} generation={} actor={:08X} role={} source='{}' asked='{}' graphMutation=0",
                    providerAmbient.identity.session,providerAmbient.identity.generation,actor->GetFormID(),role,path,asked);
            }
            ambientEditRequested_=false;ambientFullCapture_.store(false);ambientFullReady_=false;
            const auto frames=clip.FrameCount();
            const auto tracks=clip.trackCount;
            const auto duration=clip.duration;
            // AdoptPoseClip disarms the ambient observer. Retain the verified
            // identity before adoption, and publish only after editor commit.
            const auto captured=providerAmbient;
            ambientDiag.Finish("SAMPLE_ACCEPTED");
            const auto* sampledAnimation=providerAmbientAnimation.load(std::memory_order_acquire);
            auto* sampledGenerator=ambientGenerator_.load(std::memory_order_acquire);
            const auto sampledSeen=ambientSeenMilliseconds_.load(std::memory_order_acquire);
            const bool ok=pose.ImportCurrentAnimation(std::move(clip),view.time,source);
            if(ok&&!provider&&AuthorityDecision(actor)==AnimationAuthorityDecision::Allow)
                MarkUnifiedAmbientOrigin(pose,actor->GetFormID(),pose.GameplayNativeSession());
            if(!ok)reportPending("CAPTURE ADOPTION REJECTED / ACTIVE EDIT PRESERVED");
            if(provider&&ok){
                const std::scoped_lock lock(providerDraftMutex);
                providerDraftCharacter.store(nullptr,std::memory_order_release);
                providerDraft={captured,RegisteredClipIdentity::Native(source),sampledGenerator,sampledAnimation,sampledSeen};
                providerDraft.request.editorSession=pose.GameplayNativeSession();
                providerDraftCharacter.store(captured.character,std::memory_order_release);
                ProviderClockArm(sampledGenerator,captured.character,view.time);
                {
                    // Other scene actors follow the same playhead (their body clip is adopted in the hook).
                    const RE::hkbCharacter* partners[3]{};
                    unsigned count=0;
                    for(const auto id:Runtime::ProviderPresentationRoster()){
                        if(!id||id==actor->GetFormID())continue;
                        auto* other=RE::TESForm::LookupByID<RE::Actor>(id);
                        auto* otherCharacter=other&&other->Get3D()?ResolveActorCharacter(other):nullptr;
                        if(otherCharacter&&otherCharacter!=captured.character&&count<3)partners[count++]=otherCharacter;
                    }
                    ProviderClockSetPartners(partners[0],partners[1],partners[2]);
                }
            }
            if(provider){
                spdlog::info("CINEMA_PROVIDER_AUTHORING import={} actor={:08X} source='{}' transport=PROVIDER graphMutation=0",
                    ok?"PASS":"FAILED",actor->GetFormID(),source);
                if(!ok)DisarmAmbientClip();
                else{
                    RestoreProviderRoleProject(actor->GetFormID());
                    ProviderRoleAutoCaptureStep(actor->GetFormID());
                }
            }
            if(ok)spdlog::info("CINEMA_GAMEPLAY_CURRENT import=PASS actor={:08X} source='{}' frames={} tracks={} duration={:.6f} playhead={:.6f}",
                actor->GetFormID(),source,frames,tracks,duration,view.time);
            spdlog::info("CINEMA_MOTION ambientEdit={} actor={:08X} source='{}' frames={} nativeSamples=FULL",
                ok?"PASS":"FAILED",actor->GetFormID(),source,view.frames);
            return;
        }
        // No verified sample yet. A paused graph may not tick the clip hook, so
        // hold the request without spending the deadline and without unpausing.
        const auto statusIs=[&](std::string_view text){
            const auto current=pose.Snapshot();
            return current.actorFormId==requestActor&&current.status==text;
        };
        if(worldPaused&&ambientError_.empty()){
            ambientEditDeadline_=MotionClock::now()+std::chrono::seconds(8);
            if(!ambientDiag.deferred.exchange(true)){
                ++ambientDiag.deferrals;
                spdlog::info("CINEMA_MOTION ambientEdit=DEFERRED reason=WORLD_PAUSED actor={:08X}",requestActor);
            }
            if(statusIs("CAPTURING PROVIDER SOURCE / PLAYBACK RETAINED")||
                statusIs("IMPORTING CURRENT SKYRIM ANIMATION"))
                pose.ReportAnimationImportFailure(kCaptureWaiting);
            return;
        }
        if(ambientDiag.deferred.exchange(false)){
            ambientEditDeadline_=MotionClock::now()+std::chrono::seconds(8);
            spdlog::info("CINEMA_MOTION ambientEdit=CAPTURE_RESUMED actor={:08X}",requestActor);
            if(statusIs("CURRENT ANIMATION / PAUSED / RESUME TO CAPTURE"))
                pose.ReportAnimationImportFailure(kCaptureResumed);
        }
        if(!ambientError_.empty()||MotionClock::now()>=ambientEditDeadline_){
            ambientDiag.Finish(ambientError_.empty()?"TIMEOUT":"ERROR");
            const auto reason=ambientError_.empty()?"CURRENT HKX CAPTURE TIMED OUT":ambientError_;
            ambientEditRequested_=false;ambientFullCapture_.store(false);ambientFullReady_=false;
            ambientGenerator_.store(nullptr,std::memory_order_release);
            ambientNeedCapture_.store(true,std::memory_order_release);
            pose.ReportAnimationImportFailure(reason);
            if(provider)DisarmAmbientClip();
            spdlog::warn("CINEMA_MOTION ambientEdit=FAILED reason='{}' previousSession=UNCHANGED",reason);
        }
    }

    PoseMotionSnapshot AnimationPlayerRuntime::AmbientMotionPreview() noexcept
    {
        PoseMotionSnapshot out;
        std::optional<AmbientResult> received;
        {
            const std::scoped_lock lock(ambientMutex_);
            received=std::exchange(ambientResult_,std::nullopt);
        }
        if(received && received->epoch==ambientEpoch_) {
            std::string failure=std::move(received->failure);
            auto clip=std::move(received->clip);
            ambientFullReady_=false;
            bool mapped=false;
            if(failure.empty()) {
                // Rig mapping runs ONLY on the UI thread, never in Havok's
                // Update callback. If impossible, retain authentic raw HKX
                // transform-track samples with explicit numbered names.
                auto* actor=RE::TESForm::LookupByID<RE::Actor>(ambientActorFormId_);
                if(actor && actor->Get3D()) {
                    std::string mapReason;
                    mapped=MapNativePoseClip(*actor,clip,received->indices,mapReason);
                    if(!mapped) {
                        if(received->full)failure=mapReason;
                        spdlog::warn(
                            "CINEMA_MOTION ambient=RAW_TRACKS actor={:08X} clip='{}' reason='{}'",
                            ambientActorFormId_,received->name,mapReason);
                    }
                }
                if(clip.trackNames.size()!=clip.trackCount) {
                    clip.trackNames.clear();
                    clip.trackNames.reserve(clip.trackCount);
                    for(std::uint32_t i=0;i<clip.trackCount;++i)
                        clip.trackNames.push_back("HKX Track "+std::to_string(i));
                }
                PoseMotion imported;
                if(failure.empty()&&imported.Load(clip)){
                    ambientMotion_=std::move(imported);
                    ambientFullReady_=received->full&&mapped;
                    ambientSource_=std::move(received->name);
                    ambientError_.clear();
                    ++ambientRevision_;
                    spdlog::info(
                        "CINEMA_MOTION ambient=CAPTURED actor={:08X} source='{}' tracks={} frames={} keys={} authority=READ_ONLY",
                        ambientActorFormId_,ambientSource_,ambientMotion_->TrackNames().size(),
                        ambientMotion_->FrameCount(),ambientMotion_->AllKeyFrames().size());
                } else if(failure.empty())failure="INVALID SKYRIM CLIP KEYFRAMES";
            }
            if(!failure.empty()){
                ambientError_=std::move(failure);
                spdlog::warn("CINEMA_MOTION ambient=NO_KEYS actor={:08X} reason='{}'",
                    ambientActorFormId_,ambientError_);
            }
        }
        if(!ambientMotion_)return out;
        const auto now=MotionClock::now();
        const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count();
        const auto last=ambientSeenMilliseconds_.load(std::memory_order_acquire);
        if(last>0 && ms-last>850 &&
           !ambientNeedCapture_.load(std::memory_order_acquire)&&!ambientEditRequested_){
            // On a Skyrim idle/locomotion transition, recapture the next
            // matching full-body clip. Keep the old UI stable in the interim.
            ambientGenerator_.store(nullptr,std::memory_order_release);
            ambientNeedCapture_.store(true,std::memory_order_release);
        }
        out.duration=ambientMotion_->Duration();
        out.frames=ambientMotion_->FrameCount();
        out.time=std::clamp(ambientObservedTime_.load(std::memory_order_acquire),
            0.0F,out.duration);
        out.frame=ambientMotion_->NearestFrame(out.time);
        out.revision=ambientRevision_;
        out.session=ambientRevision_;
        out.moving=ambientMotion_->HasEditableTimeline();
        out.playing=last>0 && ms-last<850;
        return out;
    }

    PoseMotionRows AnimationPlayerRuntime::AmbientMotionRows(
        std::string_view selected,bool expanded,
        std::uint32_t offset,std::uint32_t limit) const
    {
        PoseMotionRows out;
        if(!ambientMotion_)return out;
        const auto& names=ambientMotion_->TrackNames();
        const auto& keys=ambientMotion_->Keys();
        out.rows.push_back({names.size(),"All Keys",ambientMotion_->AllKeyFrames()});
        if(names.empty()||!limit)return out;
        const auto it=std::find(names.begin(),names.end(),selected);
        const std::size_t pinned=it==names.end()?0:static_cast<std::size_t>(it-names.begin());
        const auto slice=PoseBoneScrollPolicy::Build(
            names.size(),pinned,expanded,offset,limit);
        const auto append=[&](std::size_t idx){
            PoseMotionRow row{idx,names[idx],{}};
            for(const auto& key:*keys[idx])row.frames.push_back(key.frame);
            out.rows.push_back(std::move(row));
        };
        append(slice.pinned);
        for(const auto idx:slice.visible)append(idx);
        out.trackCount=slice.trackCount;
        out.offset=slice.offset;
        return out;
    }

    void AnimationPlayerRuntime::TrackMotionPlayback(RE::Actor& actor, std::string_view pack) noexcept
    {
        ClearMotionPlayback();
        if (ownedClipFile_.empty()) return;
        auto* character = ResolveActorCharacter(&actor);
        if (!character) return;
        const std::scoped_lock lock(motionImportMutex_);
        motionSource_ = MotionPlaybackSource(ownedClipFile_, pack);
        motionSampleAfter_ = MotionClock::now() + std::chrono::milliseconds(150);
        motionCharacter_.store(character, std::memory_order_release);
    }

    void AnimationPlayerRuntime::ClearMotionPlayback() noexcept
    {
        motionCharacter_.store(nullptr, std::memory_order_release);
        {
            const std::scoped_lock lock(motionImportMutex_);
            ++motionSerial_;
            motionSampling_ = false;
            motionGenerator_ = nullptr;
            motionAnimation_ = nullptr;
            motionSeen_ = {};
            motionAtEnd_ = false;
            motionResult_.reset();
            exactInterleaved.reset();
        }
        motionPreview_.reset();
        motionEditRequested_ = false;
        motionResumeOnFailedEdit_ = false;
        motionPreviewTime_ = 0.0F;
        motionPreviewLive_ = false;
        ++motionPreviewRevision_;
    }

    bool AnimationPlayerRuntime::BeginMotionImport(RE::Actor& actor) noexcept
    {
        auto* character = ResolveActorCharacter(&actor);
        if (!character || character != motionCharacter_.load(std::memory_order_acquire) ||
            !pauseRequested_.load(std::memory_order_acquire)) {
            Bump("ANIMATION GRAPH UNAVAILABLE");
            return false;
        }
        motionEditRequested_ = true;
        motionEditDeadline_ = MotionClock::now() + std::chrono::seconds(3);
        Bump("READING ANIMATION KEYFRAMES");
        return true;
    }

    void AnimationPlayerRuntime::CancelMotionImport() noexcept
    {
        motionEditRequested_ = false;
        motionResumeOnFailedEdit_ = false;
    }

    void AnimationPlayerRuntime::ObserveMotionClip(RE::hkbClipGenerator* clip, const RE::hkbContext& context) noexcept
    {
        if (!clip || !context.character ||
            context.character != motionCharacter_.load(std::memory_order_acquire)) return;
        const auto expected=browserNativeIndex.load(std::memory_order_acquire);
        if(expected>=0&&clip->animationBindingIndex!=static_cast<unsigned>(expected)){
            bool duplicateSlot=false;
            const auto altCount=std::min(browserNativeAltCount.load(std::memory_order_acquire),8);
            for(int k=0;k<altCount&&!duplicateSlot;++k)
                duplicateSlot=clip->animationBindingIndex==static_cast<unsigned>(browserNativeAlt[static_cast<std::size_t>(k)].load(std::memory_order_relaxed));
            if(!duplicateSlot)return;
        }
        const auto* name = clip->animationName.c_str();
        if (!name || !*name) return;
        const auto* control = clip->animationControl.get();
        const auto* binding = control && control->binding ? control->binding : clip->binding;
        const auto* animation = binding ? binding->animation.get() : nullptr;
        const auto now = MotionClock::now();
        std::uint64_t serial = 0;
        MotionImportResult result;
        std::optional<ExactInterleavedWitness> rawWitness;
        try {
            {
                const std::scoped_lock lock(motionImportMutex_);
                if (context.character != motionCharacter_.load(std::memory_order_relaxed)) return;
                // These addresses are identities during this one owned graph
                // playback. The original binding is dereferenced only here.
                if (clip == motionGenerator_ && animation == motionAnimation_) {
                    motionObservedTime_ = clip->localTime;
                    motionAtEnd_ = clip->atEnd;
                    motionSeen_ = now;
                    if(nativeEditorClockArmed_.load(std::memory_order_acquire)){
                        const auto updates=nativeEditorClockUpdates_.load(std::memory_order_relaxed);
                        if(updates<4||updates%600==0)
                            spdlog::info("CINEMA_NATIVE_GAMEPLAY clockWitness requested={:.6f} generator={:.6f} control={:.6f} index={}",
                                nativeEditorClock_.load(std::memory_order_acquire),clip->localTime,control?control->localTime:-1.0F,clip->animationBindingIndex);
                    }
                    return;
                }
                const auto match = motionSource_.Observe(name);
                if (match == MotionPlaybackSource::Match::Unrelated ||
                    !animation || motionSampling_ || now < motionSampleAfter_) return;

                // Graphs can still update an outgoing clip while its successor
                // blends in. Retain the previous clip while it is active. A
                // finished intro can yield to a confirmed continuation.
                if (motionGenerator_ &&
                    (clip->atEnd || (!motionAtEnd_ && now - motionSeen_ < std::chrono::milliseconds(120)))) return;

                result.continuation = match == MotionPlaybackSource::Match::Continuation;
                result.source = name;
                result.sample = ++motionSample_;
                serial = motionSerial_;
                motionSampling_ = true;
                motionGenerator_ = clip;
                motionAnimation_ = animation;
                motionObservedTime_ = clip->localTime;
                motionAtEnd_ = clip->atEnd;
                motionSeen_ = now;
            }
            // Havok owns the binding during this callback. Only decompressed
            // samples and copied metadata cross to the main thread.
            (void)SampleClip(*binding, result.clip, result.binding, result.failure);
            if(result.failure.empty()&&NativePoseInjectorRoute::Fold(result.source).starts_with("animations\\cinemaposeexports\\cinemapose_")){
                StaticPoseHkx::Clip raw;
                if(CopyInterleavedWitness(*binding,raw)){
                    rawWitness=ExactInterleavedWitness{serial,result.sample,std::move(raw)};
                }
            }
        } catch (const std::exception& error) {
            spdlog::warn("CINEMA_MOTION nativeSample=FAILED error={}", error.what());
            result.failure = "NATIVE ANIMATION SAMPLE FAILED";
        }
        if (!serial) return;
        const std::scoped_lock lock(motionImportMutex_);
        if (serial != motionSerial_) return;
        motionSampling_ = false;
        exactInterleaved=std::move(rawWitness);
        motionResult_ = std::move(result);
    }

    void AnimationPlayerRuntime::PollMotionImport() noexcept
    {
        if (!motionCharacter_.load(std::memory_order_acquire)) return;
        auto* actor = ResolveControlledActor();
        if (!ownsGraphEvent_ || AuthorityDecision(actor) != AnimationAuthorityDecision::Allow ||
            actor->GetFormID() != actorFormId_) {
            ClearMotionPlayback();
            return;
        }

        std::optional<MotionImportResult> result;
        std::optional<ExactInterleavedWitness> rawWitness;
        std::uint64_t activeSample{};
        float activeTime{};
        MotionClock::time_point seen;
        {
            const std::scoped_lock lock(motionImportMutex_);
            result = std::exchange(motionResult_, std::nullopt);
            if(result&&exactInterleaved&&exactInterleaved->serial==motionSerial_&&
                exactInterleaved->sample==result->sample&&result->sample==motionSample_){
                rawWitness=std::move(exactInterleaved);
            }
            if(result)exactInterleaved.reset();
            activeSample = motionSample_;
            activeTime = motionObservedTime_;
            seen = motionSeen_;
        }
        try {
            if (result) {
                if (result->failure.empty()) {
                    PoseMotion pose;
                    if (MapNativePoseClip(*actor, result->clip, result->binding, result->failure)) {
                        // Preserve the old sampled witness for every existing project.
                        // Only a linked specialist export can use an exact raw witness,
                        // and only if live binding + disk HKX + CPOSE agree byte-exact.
                        if(nativeRestore&&nativeRestore->project.source.trackCount>nativeRestore->project.nativeCount&&
                           NativePoseInjectorRoute::Fold(result->source)==nativeRestore->project.nativePath){
                            namespace P=PoseProjectFile;
                            const auto wanted=P::NativeSource(nativeRestore->project);
                            if(!P::SameSource(wanted,result->clip)){
                                std::size_t differing=0;
                                if(wanted.samples.size()==result->clip.samples.size())
                                    for(std::size_t k=0;k<wanted.samples.size();++k){
                                        const auto& x=wanted.samples[k];const auto& y=result->clip.samples[k];
                                        if(x.translation!=y.translation||x.rotation!=y.rotation||x.scale!=y.scale)++differing;
                                    }
                                bool exact=false;
                                const auto route=NativePoseInjectorRoute::Path(nativeRestore->project.nativePath);
                                if(rawWitness&&route){
                                    bool diskExact=false;
                                    for(const auto& root:NativePoseInjectorRoute::Roots()){
                                        auto bytes=NativePoseInjectorRoute::Bytes(root/"meshes/actors/character/animations/CinemaPoseExports"/(route->event+".hkx"),StaticPoseHkx::kMaxClipBytes);
                                        if(bytes&&NativeClipIdentity::Restore(*bytes,route->event)&&SpecialistExport::Matches(nativeRestore->project,*bytes)&&NativePoseInjectorRoute::Registered(route->event,&*bytes)){
                                            diskExact=true;break;
                                        }
                                    }
                                    std::string why;
                                    if(diskExact&&MapNativePoseClip(*actor,rawWitness->clip,result->binding,why)&&
                                       P::SameSource(wanted,rawWitness->clip)){
                                        result->clip=std::move(rawWitness->clip);exact=true;
                                    }
                                }
                                spdlog::info("CINEMA_SPECIALIST_SOURCE witness={} actor={:08X} sampledDifferences={} rawAvailable={} exactDiskAndGraph={} source='{}'",
                                    exact?"EXACT_INTERLEAVED":"REJECTED",actorFormId_,differing,rawWitness.has_value(),exact,result->source);
                            }
                        }
                        if (!pose.Load(result->clip)) result->failure = "INVALID ANIMATION KEYS";
                        else result->keys = pose.AllKeyFrames();
                    } else if (result->clip.FrameCount() >= 2 && result->clip.trackCount > 0) {
                        // Preserve a truthful Dope Sheet even if a foreign
                        // skeleton binding cannot be safely edited. This is a
                        // raw sample timeline, not a fabricated actor bone map.
                        // A held GSPoser pose still has its key at frame zero.
                        auto raw = result->clip;
                        raw.trackNames.clear();
                        raw.trackNames.reserve(raw.trackCount);
                        for (std::uint32_t index = 0; index < raw.trackCount; ++index)
                            raw.trackNames.push_back("HKX Track " + std::to_string(index));
                        PoseMotion rawMotion;
                        if (rawMotion.Load(raw)) {
                            result->keys = rawMotion.AllKeyFrames();
                            spdlog::warn("CINEMA_MOTION preview=RAW_ONLY actor={:08X} source='{}' tracks={} frames={} keys={} editBlocked='{}'",
                                actorFormId_, result->source, raw.trackCount,
                                raw.FrameCount(),result->keys.size(),result->failure);
                        }
                    }
                }
                motionPreview_ = std::move(result);
                ++motionPreviewRevision_;
                spdlog::info("CINEMA_MOTION preview actor={:08X} requested='{}' actual='{}' continuation={} frames={} moving={} detail='{}'",
                    actorFormId_, ownedClipFile_, motionPreview_->source, motionPreview_->continuation,
                    motionPreview_->clip.FrameCount(), !motionPreview_->keys.empty(), motionPreview_->failure);
            }
            const bool current = motionPreview_ && motionPreview_->sample == activeSample;
            if (current && std::isfinite(activeTime)) {
                motionPreviewTime_ = std::clamp(activeTime, 0.0F, motionPreview_->clip.duration);
            }
            const auto now = MotionClock::now();
            const bool fresh = current && now - seen < std::chrono::milliseconds(300);
            motionPreviewLive_ = fresh ||
                (current && motionPreviewLive_ && runState_ == AnimationPlayerRunState::Paused);
            // Decompressed and rig-mapped samples belong to Cinema after the
            // graph callback returns. Do not require the live Havok generator
            // for Edit: the selected animation may already have ended, or a
            // continuation may have stopped while the user moved the cursor.
            // TrackMotionPlayback/ClearMotionPlayback invalidate this snapshot
            // when another clip or actor session takes ownership.
            const bool captured = motionPreview_ && motionPreview_->failure.empty() &&
                motionPreview_->clip.trackCount > 0 && motionPreview_->clip.FrameCount() >= 2 &&
                !motionPreview_->clip.samples.empty();
            const bool knownIncompatible = motionPreview_ && !motionPreview_->failure.empty();
            if (!motionEditRequested_ || !editorOpen_ ||
                (!captured && !knownIncompatible && now < motionEditDeadline_)) return;

            motionEditRequested_ = false;
            auto& pose = ActorPoseRuntime::GetSingleton();
            if (!captured) {
                const std::string reason = motionPreview_ && !motionPreview_->failure.empty() ?
                    motionPreview_->failure : "LOADED HKX NOT FOUND IN ACTOR GRAPH";
                spdlog::warn("CINEMA_MOTION nativeImport=FAILED actor={:08X} file='{}' reason='{}'",
                    actorFormId_, ownedClipFile_, reason);
                if (motionPreview_ && !motionPreview_->keys.empty()) {
                    if (std::exchange(motionResumeOnFailedEdit_, false))
                        (void)Resume();
                    // A visible HKX timeline must NEVER disappear merely because
                    // we cannot safely map foreign tracks into this actor's
                    // skeleton. Stay in Animation Player and report preview-only.
                    // Frame Edit is not an animation editor and would silently
                    // replace a real Dope Sheet with an unrelated static pose.
                    Bump("HKX PREVIEW ONLY / EDIT NEEDS MATCHING BONE MAP / " + reason);
                    return;
                }
                if (pose.OpenAnimationFrame("FRAME EDIT ONLY / " + reason)) SetEditorOpen(false);
                else Bump(reason);
                return;
            }

            const auto filename = std::filesystem::path(motionPreview_->source).filename().string();
            const RE::hkbClipGenerator* ownedGenerator=nullptr;
            {
                const std::scoped_lock lock(motionImportMutex_);
                if (current) ownedGenerator=motionGenerator_;
            }
            auto* character=motionCharacter_.load(std::memory_order_acquire);
            if(!fresh||!current||!ownedGenerator||!character){
                if(pose.ImportCurrentAnimation(motionPreview_->clip,motionPreviewTime_,filename)){
                    motionResumeOnFailedEdit_=false;
                    ReleaseOwnedAnimation("USER_NORMAL_IDLE");SetEditorOpen(false);return;
                }
            }
            if (!fresh || !current || !ownedGenerator || !character ||
                !ownsGraphEvent_ || runState_!=AnimationPlayerRunState::Paused) {
                // An expired sample is still valid HKX authoring data but
                // cannot supply a native root/simulation pose. Never substitute
                // a false NIF reconstruction for a truly graph-evaluated pose.
                if (std::exchange(motionResumeOnFailedEdit_, false))
                    (void)Resume();
                Bump("NATIVE POSE NOT LIVE / REPLAY ANIMATION BEFORE EDIT");
                spdlog::warn("CINEMA_MOTION parity=EDIT_REFUSED actor={:08X} file='{}' live={} current={} generator={} pause={}",
                    actorFormId_,filename,motionPreviewLive_,current,ownedGenerator!=nullptr,
                    runState_==AnimationPlayerRunState::Paused);
                return;
            }
            spdlog::info("CINEMA_MOTION nativeImport=CAPTURED_SAMPLE actor={:08X} source='{}' frames={} live={} sampleCurrent={}",
                actorFormId_, motionPreview_->source, motionPreview_->clip.FrameCount(), motionPreviewLive_, current);
            if (!pose.OpenInstalledMotion(motionPreview_->clip, {}, motionPreviewTime_, filename)) {
                if (std::exchange(motionResumeOnFailedEdit_, false))
                    (void)Resume();
                Bump(pose.Snapshot().status);
                return;
            }
            motionResumeOnFailedEdit_ = false;
            if(!pose.UsesNativeGraphBase()){
                ReleaseOwnedAnimation("USER_NORMAL_IDLE");
                SetEditorOpen(false);return;
            }
            nativeEditorClock_.store(motionPreviewTime_,std::memory_order_release);
            nativeEditorCharacter_.store(character,std::memory_order_release);
            nativeEditorGenerator_.store(ownedGenerator,std::memory_order_release);
            nativeEditorClockUpdates_.store(0U,std::memory_order_relaxed);
            nativeEditorClockArmed_.store(true,std::memory_order_release);
            // Native Havok stays paused and owns its real root/COM/skin state.
            // All timeline clock writes are applied only inside its Update hook.
            motionEditorHandoff_=true;
            // Direct library playback also owns an exact registered FNIS route.
            // Promote only the witnessed non-continuation graph to the existing
            // native project lease. Never infer a path from a bare filename.
            if(!motionPreview_->continuation && !ownedNativeIdleFormId_ &&
                !NativePoseInjectorRoute::IsEvent(ownedEvent_)){
                const auto actual=GameplayAnimation::Fold(motionPreview_->source);
                const AnimationEntry* exact=nullptr;
                bool ambiguous=false;
                for(const auto& pack:packs_){
                    if(pack.posePackage||!GameplayAnimation::Fold(pack.sourcePath.filename().string()).starts_with("fnis_"))continue;
                    const auto folder=pack.sourcePath.parent_path().filename().string();
                    for(const auto& e:pack.animations){
                        if(e.savedPose||e.nativeIdleFormId||e.eventName.empty()||!e.sourceLine||
                           RegisteredPath(folder,e.fileName)!=actual)continue;
                        if(exact&&exact->eventName!=e.eventName)ambiguous=true;
                        exact=&e;
                    }
                }
                if(exact&&!ambiguous&&exact->eventName==ownedEvent_&&
                    GameplayAnimation::Fold(exact->fileName)==GameplayAnimation::Fold(ownedClipFile_)){
                    ownedClipFile_=actual;
                    browserNativeOwner=actorFormId_;
                    browserNativeIndex.store(-1,std::memory_order_release);
                    spdlog::info("CINEMA_NATIVE_GAMEPLAY directLease=PASS actor={:08X} source='{}' event='{}'",actorFormId_,actual,ownedEvent_);
                }
            }
            spdlog::info("CINEMA_MOTION parity=GRAPH_HELD actor={:08X} source='{}' clock={:.5f} paused=1",
                actorFormId_,filename,motionPreviewTime_);
            SetEditorOpen(false);
        } catch (const std::exception& error) {
            const bool editing = motionEditRequested_;
            motionEditRequested_ = false;
            if (editing) Bump("ANIMATION LOAD FAILED");
            spdlog::warn("CINEMA_MOTION nativePreview=FAILED error={}", error.what());
        }
    }

    PoseMotionSnapshot AnimationPlayerRuntime::MotionPreview() const noexcept
    {
        PoseMotionSnapshot view;
        // A selected HKX belongs to the current Animation Player session, not
        // only to the short-lived active hkbClipGenerator. Preserve the loaded
        // timeline after a pose/clip reaches its last frame. ClearMotionPlayback
        // invalidates it on replacement, actor change, or session release.
        if (!ownsGraphEvent_ || !motionPreview_ || motionPreview_->keys.empty()) return view;
        view.duration = motionPreview_->clip.duration;
        view.frames = static_cast<std::uint32_t>(motionPreview_->clip.FrameCount());
        view.time = motionPreviewTime_;
        view.frame = static_cast<std::uint32_t>(std::lround(view.time / view.duration * (view.frames - 1)));
        view.revision = motionPreviewRevision_;
        view.session = motionPreviewRevision_;
        view.moving = true;
        view.playing = runState_ == AnimationPlayerRunState::Playing && motionPreviewLive_;
        return view;
    }

    std::span<const std::uint32_t> AnimationPlayerRuntime::MotionPreviewKeys() const noexcept
    {
        if (!motionPreview_) return {};
        return motionPreview_->keys;
    }
}
