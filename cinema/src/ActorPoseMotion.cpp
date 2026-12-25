#include "LiveMove19.h"
#include "AnnotationUiBridge.h"
#include "NativePoseDiskWork.h"
#include "AdmissionEvidence.h"
#include "ResizedSource.h"
#include "NativeClipLength.h"
#include "GroupLoadInputGate.h"
#include "ObservedReference.h"
#include "ProviderCaptureIdentity.h"
#include "ExportMotion.h"
#include "PinnedLimb.h"
#include "Control/ActorPoseRuntime.h"
#include "Control/RootKeyIsolation.h"
#include "Control/PoseScaleProjection.h"
#include "Control/PoseProjectFile.h"
#include "Control/PinAnchorPersistence.h"
#include "Control/PoseTimelineTools.h"
#include "Control/PoseRestJointPolicy.h"
#include "Control/PoseMirrorRigPolicy.h"
#include "Control/MirrorHierarchyFrame.h"
#include "Control/MirrorDirectTrackRoute.h"
#include "Control/RigidNativeAuthoring.h"
#include "RigidPairProjection.h"
#include "GroupRigidGestureAuthority.h"
#include "GroupAuthorityBoundary.h"
#include "Control/ConstraintPresentationPolicy.h"
#include "Control/MirrorPoseMath.h"
#include "Control/PoseHelperSelectionPolicy.h"
#include "Control/PoseMotionAuthoringScope.h"
#include "Control/PoseBoneScrollPolicy.h"
#include "Control/AnimationPlayerRuntime.h"
#include "Control/NativeMotionKeyMath.h"
#include "Control/NativePinBakeClock.h"
#include "Control/NativeSpecialistTracks.h"
#include "Control/PoseManualKeyPolicy.h"
#include "Control/PoseCmeAuthorityPolicy.h"
#include "Control/FsmpBreastPoseBridge.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>

namespace Cinema::Control
{
    namespace {
        // F3l R16: a game or OStim animation, not a New Pose. HKX export refuses keys on the physics bones of such a file, so a
        // command for all bones must leave these bones out.
        bool GameAnimation(bool nativeGraph,ActorPoseBaseMode base,std::uint32_t actor) noexcept
        {
            return nativeGraph||(base!=ActorPoseBaseMode::SkyrimReference&&bool(Runtime::ProviderCaptureActor(actor)));
        }
        // F3l R22: a hand or foot is moved through its limb, so its keys lie on the limb bones. In a New Pose the timeline of the
        // selected hand stayed empty after such an edit, and that key could not be picked, moved, copied or deleted there.
        std::vector<std::size_t> LimbKeyScope(const PoseMotion& motion,std::vector<std::size_t> scope,bool gameAnimation)
        {
            const auto& names=motion.TrackNames();
            if(gameAnimation||scope.empty()||scope.size()==names.size())return scope;
            const auto& rows=motion.Keys();
            std::vector<std::size_t> limb;std::size_t keys=0;
            for(std::size_t track=0;track<names.size();++track)
                if(PoseKeyGroup::ContactCompensationTrack(names,scope,track)){limb.push_back(track);keys+=rows[track]->size();}
            return keys>4096U?scope:limb;   // 4096: the most keys one selection may hold
        }
    }
    // F3l R10: see NativeClipLength.h. One row for each actor that has, or had, a game clip in the editor.
    namespace {
        struct NativeClipRow {std::atomic<std::uint32_t> actor{0U};std::atomic<float> duration{0.0F};};
        std::array<NativeClipRow,16> nativeClipRows;
        std::atomic<unsigned> nativeClipNext{0U};
    }
    void NoteNativeClip(std::uint32_t actor,float duration) noexcept
    {
        if(!actor||!std::isfinite(duration)||duration<=0.0F)return;
        for(auto& row:nativeClipRows)
            if(row.actor.load(std::memory_order_acquire)==actor){row.duration.store(duration,std::memory_order_release);return;}
        auto& row=nativeClipRows[nativeClipNext.fetch_add(1U)%nativeClipRows.size()];
        row.actor.store(0U,std::memory_order_release);
        row.duration.store(duration,std::memory_order_release);
        row.actor.store(actor,std::memory_order_release);
    }
    std::optional<float> NativeClipLengthOf(std::uint32_t actor) noexcept
    {
        if(actor)for(const auto& row:nativeClipRows)
            if(row.actor.load(std::memory_order_acquire)==actor)return row.duration.load(std::memory_order_acquire);
        return std::nullopt;
    }
    float NativeClipTime(std::uint32_t actor,float time) noexcept
    {
        // Just before the end: a scene partner on the same clock would start over at the end itself.
        const auto end=NativeClipLengthOf(actor);
        return end&&time>*end+1.0e-5F?std::max(0.0F,*end-1.0e-4F):time;
    }
    float SceneClipTime(std::uint32_t actor,float time) noexcept
    {
        const auto end=NativeClipLengthOf(actor);
        return end&&time>*end-1.0e-4F?std::max(0.0F,*end-1.0e-4F):time;
    }

    void ProviderClockSet(float) noexcept;
    std::string GroupPlayRefusal(); // F3l R18
    void ProviderClockDisarm(const char*) noexcept;
    bool ProviderRoleRestorePending(std::uint32_t actor) noexcept;
    bool ProviderCaptureLoadAbort(std::uint32_t actor) noexcept;
    void RestProviderRoleView(std::uint32_t actor) noexcept; // F3l R21
    bool ActorPoseRuntime::AdoptPoseClip(RE::Actor& actor, StaticPoseHkx::Clip clip,
        std::string_view label, float time, bool playing, std::string& reason,
        bool nativeHandoff,const PosePresetData* fixedPreset,bool appendFixedTracks)
    {
        if(this==&GetSingleton())RestProviderRoleView(actor.GetFormID()); // F3l R21
        if(!PoseMotion::PromoteStaticClip(clip)){
            reason="INVALID STATIC ANIMATION";return false;
        }
        PoseClipBinding binding;
        if (!BindPoseClip(actor, clip, binding, reason, nativeHandoff,fixedPreset)) return false;
        auto expanded=clip;
        if(fixedPreset&&appendFixedTracks){
            std::vector<std::string> names;
            for(const auto& row:fixedPreset->locals)if(IsHelperBone(row.bone))names.push_back(row.bone);
            if(!AppendEditorLocalTracks(actor,expanded,binding,names,binding.fixedLocals)){
                reason="PRESET SPECIALIST BINDING FAILED";return false;
            }
        }
        const bool moving = PoseMotion::ContainsMotion(clip);
        PoseMotion motion;
        // An authored timeline stays editable even when every bone is held
        // static. Never collapse a 241-frame HKX into a one-frame reference.
        const bool timeline=clip.FrameCount()>=2 && clip.trackCount>0;
        if (timeline && !motion.Load(expanded)) {
            reason = "INVALID ANIMATION KEYS";
            return false;
        }

        if (nativeHandoff && timeline) {
            // A full Havok affine hierarchy may contain non-uniform scale,
            // reflections and skinning transforms that cannot be represented by
            // a NiTransform. Preserve the PAUSED native graph as the source of
            // the visible pose. The recorded HKX samples remain the editable
            // source for keyframes, but must not replace the live root/COM.
            spdlog::info("CINEMA_MOTION parity=NATIVE_GRAPH_BASE actor={:08X} "
                "frames={} time={:.5f} source='{}' boundBones={}",
                actor.GetFormID(),clip.FrameCount(),time,label,
                std::count_if(binding.inverseIntermediates.begin(),
                    binding.inverseIntermediates.end(),[](const auto& b){return b.has_value();}));
        }

        if(!nativeHandoff&&timeline&&PoseScaleProjection::Needs(clip.samples)){
            // Validate the real interpolated Motion Engine, including between
            // discrete source frames, BEFORE changing any active project.
            std::vector<StaticPoseHkx::Transform> sample(expanded.trackCount);
            std::unordered_map<std::string,RE::NiTransform> locals;
            for(std::uint32_t f=0;f<motion.FrameCount();++f){
                const auto t=motion.TimeAt(f);
                const auto check=[&](float seconds){
                    motion.Sample(seconds,sample);locals.clear();
                    return ExpandPoseClipFrame(binding,motion.TrackNames(),sample,locals,&reason);
                };
                if(!check(t)||(f+1<motion.FrameCount()&&!check((t+motion.TimeAt(f+1))*0.5F))){
                    spdlog::warn("CINEMA_NATIVE_PROJECTION interpolation=REJECTED source='{}' frame={} reason='{}'",label,f,reason);
                    return false;
                }
            }
            spdlog::info("CINEMA_NATIVE_PROJECTION interpolation=PASS source='{}' frames={} midpointValidated=1",label,motion.FrameCount());
        }
        const bool priorPose = baseMode_ == ActorPoseBaseMode::SkyrimReference ||
            !poseByBone_.empty() || !attachmentConstraints_.empty();
        if (!SetBaseMode(ActorPoseBaseMode::CurrentAnimation, true)) {
            reason = "POSE ACTOR CHANGED BEFORE LOAD";
            return false;
        }
        if (priorPose && !RefreshPoseClipBinding(actor, clip, binding, reason, nativeHandoff)) return false;
        // A held static timeline may still need the live Havok affine
        // graph. A successful direct standalone bind stays standalone.
        motionNativeGraphBase_ = nativeHandoff && timeline;
        baseMode_ = motionNativeGraphBase_
            ? ActorPoseBaseMode::CurrentAnimation
            : ActorPoseBaseMode::SkyrimReference;
        savedPoseBase_ = !motionNativeGraphBase_;
        referencePoseModel_ = label;
        if (timeline) {
            motion_ = std::move(motion);
            selectedMotionKeys_.clear();
            motionBinding_ = std::move(binding);
            motionRoot_ = actor.Get3D();
            motionFrame_.resize(expanded.trackCount);
            CaptureMotionRigRest(actor);
            spdlog::info("CINEMA_MOTION jointRest=LOAD_BIND actor={:08X} restBones={} nativeGraph={} policy=IMMUTABLE_RACE_NIF",
                actor.GetFormID(),motionRigRestLocal_.size(),motionNativeGraphBase_);
            motionTime_ = nativeHandoff ? std::clamp(time,0.0F,motion_->Duration()) :
                motion_->TimeAt(motion_->NearestFrame(time));
            motionUpdated_ = std::chrono::steady_clock::now();
            motionPlaying_ = playing;
            motionPendingFrame_.reset();
            ++motionRevision_;
            if(motionNativeGraphBase_)NoteNativeClip(actorFormId_,clip.duration); // F3l R10
            RefreshMotionBase();
        } else {
            if (!ExpandPoseClipFrame(binding, clip.trackNames,
                    std::span(clip.samples).first(clip.trackCount), referencePoseLocal_, &reason))
                return false;
        }
        if (!motionNativeGraphBase_)
            ApplyReferencePoseBaseline(&actor, true);
        RebuildCatalog(&actor);
        AnimationPlayerRuntime::GetSingleton().DisarmAmbientClip();
        spdlog::info("CINEMA_MOTION load={} actor={:08X} source='{}' frames={} tracks={} duration={:.3f}",
            moving ? "MOVING" : timeline?"STATIC_TIMELINE":"STATIC", actor.GetFormID(), label,
            clip.FrameCount(), clip.trackCount, clip.duration);
        return true;
    }

    bool ActorPoseRuntime::OpenInstalledMotion(StaticPoseHkx::Clip clip,
        std::span<const std::int16_t> indices, float time, std::string_view label) noexcept
    {
        if(GroupLoadInputGate::Blocked())return false;
        if(GroupDraftActive()){Bump("GROUP / SAVE AND CLOSE BEFORE SOURCE SWITCH");return false;}
        auto* actor = ResolveMuse();
        if (!actor || !BindMuse(false) || actor->GetFormID() != actorFormId_ ||
            gizmoDragging_ || historyTransactionActive_) return false;
        try {
            constexpr std::array<const char*,4> parityBones{
                "NPC Root [Root]","NPC COM [COM ]","NPC Pelvis [Pelv]","NPC Spine [Spn0]"};
            std::array<RE::NiTransform,4> beforeWorld{};
            std::array<bool,4> observed{};
            for (std::size_t i=0;i<parityBones.size();++i)
                if (auto* node=actor->Get3D()->GetObjectByName(RE::BSFixedString(parityBones[i]))) {
                    beforeWorld[i]=node->world;
                    observed[i]=true;
                }
            std::string reason;
            if (!MapNativePoseClip(*actor, clip, indices, reason)) {
                Bump("ANIMATION LOAD FAILED / "+reason);return false;
            }
            PoseClipBinding standalone;
            auto candidate=clip;
            const bool direct=BindPoseClip(*actor,candidate,standalone,reason,false);
            if (!AdoptPoseClip(*actor, std::move(clip), label, time, false, reason,!direct)) {
                Bump("ANIMATION LOAD FAILED / " + reason);
                return false;
            }
            SetEditorOpen(true);
            if (motionNativeGraphBase_) {
                for (std::size_t i=0;i<parityBones.size();++i) {
                    if (!observed[i]) continue;
                    if (auto* bone=actor->Get3D()->GetObjectByName(RE::BSFixedString(parityBones[i]))) {
                        const auto& a=beforeWorld[i];
                        const auto& b=bone->world;
                        const double pos=std::hypot(
                            std::hypot(double(a.translate.x)-b.translate.x,
                                       double(a.translate.y)-b.translate.y),
                            double(a.translate.z)-b.translate.z);
                        double rotation=0.0;
                        for(int row=0;row<3;++row)
                            for(int col=0;col<3;++col)
                                rotation=std::max(rotation,
                                    std::abs(double(a.rotate.entry[row][col])-b.rotate.entry[row][col]));
                        spdlog::info("CINEMA_MOTION parity=GRAPH_HANDOFF bone='{}' worldPosDelta={:.8f} worldRotationMatrixDelta={:.8f} worldScaleDelta={:.8f}",
                            parityBones[i],pos,rotation,
                            std::abs(double(a.scale)-b.scale));
                    }
                }
            }
            Bump(motion_ ? "ANIMATION LOADED" : "STATIC ANIMATION LOADED");
            return editorOpen_;
        } catch (const std::exception& error) {
            spdlog::warn("CINEMA_MOTION load=FAILED error={}", error.what());
            Bump("ANIMATION LOAD FAILED");
            return false;
        }
    }

    bool ActorPoseRuntime::EditCurrentAnimation() noexcept
    {
        if(GroupLoadInputGate::Blocked())return false;
        if(!BindMuse(false))return false;
        auto* actor=ResolveMuse();
        if(!actor||!actor->Get3D()||actor->GetFormID()!=actorFormId_)return false;
        if(motion_&&motion_->HasEditableTimeline()){
            SetMotionPlayback(false);SetEditorOpen(true);
            Bump("CURRENT CINEMA ANIMATION / EDIT");return true;
        }
        if(!editorOpen_)SetEditorOpen(true);
        if(!editorOpen_||!AnimationPlayerRuntime::GetSingleton().RequestAmbientEdit(actor)){
            Bump(AnimationPlayerRuntime::GetSingleton().IsProviderParticipant(actor)?"CURRENT ANIMATION CAPTURE UNAVAILABLE / SELECT ROLE TO RETRY":"CURRENT ANIMATION CAPTURE UNAVAILABLE / REOPEN EDITOR TO RETRY");return false;
        }
        Bump(AnimationPlayerRuntime::GetSingleton().IsProviderParticipant(actor)?
            "CAPTURING PROVIDER SOURCE / PLAYBACK RETAINED":"IMPORTING CURRENT SKYRIM ANIMATION");return true;
    }

    bool ActorPoseRuntime::ImportCurrentAnimation(StaticPoseHkx::Clip clip,float time,
        std::string_view label) noexcept
    {
        if(GroupLoadInputGate::Blocked())return false;
        if(GroupDraftActive()){Bump("GROUP / SAVE AND CLOSE BEFORE SOURCE SWITCH");return false;}
        try{
            auto* actor=ResolveMuse();
            if(!actor||!BindMuse(false)||actor->GetFormID()!=actorFormId_||gizmoDragging_||historyTransactionActive_)
                return false;
            // Capture is asynchronous with respect to the UI. A late result
            // must not replace a project or an edit that began after opening.
            if(!editorOpen_||motion_||savedPoseBase_||baseMode_!=ActorPoseBaseMode::CurrentAnimation||
                !namedPose_.Empty()||!poseByBone_.empty()||!semanticControlsByBone_.empty()||
                !breastControlPose_.empty()||!attachmentConstraints_.empty()||
                !pinnedBones_.empty()||stagedPoseWrite_||pendingPoseWrite_){
                spdlog::info("CINEMA_GAMEPLAY_CURRENT import=STALE_REJECTED actor={:08X} existingSession=PRESERVED",actorFormId_);
                Bump("CURRENT ANIMATION / ACTIVE EDIT PRESERVED");return false;
            }
            RestProviderRoleView(actor->GetFormID()); // F3l R21: also for the trial binding below
            std::string reason;
            // A verified provider supplies the live affine graph. Keep all original
        // HKX samples when a standalone NiTransform would lose scale.
        bool liveBase=false;
        if(AnimationPlayerRuntime::GetSingleton().IsProviderParticipant(actor)&&PoseMotion::ContainsMotion(clip)){
            PoseClipBinding test;
            auto check=clip;
            liveBase=!BindPoseClip(*actor,check,test,reason,false);
            if(liveBase)spdlog::info("CINEMA_PROVIDER_AUTHORING binding=LIVE_GRAPH reason={}",reason);
            reason.clear();
        }
        if(!AdoptPoseClip(*actor,std::move(clip),label,time,false,reason,liveBase)){
                Bump("CURRENT ANIMATION IMPORT FAILED / "+reason);return false;
            }
            if(motion_)NoteNativeClip(actorFormId_,motion_->SourceClip().duration); // F3l R10: also for a role shown from its samples
            SetEditorOpen(true);
            Bump(AnimationPlayerRuntime::GetSingleton().IsProviderParticipant(actor)?
                "PROVIDER CAPTURE / LOCAL EDIT TIMELINE":"CURRENT ANIMATION / EDITABLE TIMELINE");
            return editorOpen_;
        }catch(const std::exception& e){
            spdlog::warn("CINEMA_MOTION currentImport=FAILED reason='{}'",e.what());
            Bump("CURRENT ANIMATION IMPORT FAILED");return false;
        }
    }

    bool ActorPoseRuntime::ImportGameplayAnimation(StaticPoseHkx::Clip clip,std::string_view label,
        std::uint32_t expectedActor,std::uint64_t expectedSession,bool preview) noexcept
    {
        if(GroupLoadInputGate::Blocked())return false;
        if(GroupDraftActive()){Bump("GROUP / SAVE AND CLOSE BEFORE SOURCE SWITCH");return false;}
        try{
            auto* actor=ResolveMuse();
            const bool closedPreview=preview&&!editorOpen_;
            if(!actor||!actor->Get3D()||actor->GetFormID()!=expectedActor||
                motionSession_!=expectedSession||gizmoDragging_||
                historyTransactionActive_||stagedPoseWrite_||pendingPoseWrite_)return false;
            if(closedPreview){
                if(!CanUnifiedPreview(expectedActor,expectedSession)||
                   AnimationPlayerRuntime::GetSingleton().IsProviderParticipant(actor)||
                   !BindMuse(false)||actorFormId_!=expectedActor)return false;
            }else if(!editorOpen_||actorFormId_!=expectedActor)return false;
            std::string reason;
            if(!AdoptPoseClip(*actor,std::move(clip),label,0.0F,false,reason,false)){
                Bump("GAMEPLAY CLIP IMPORT FAILED / "+reason);return false;
            }
            if(!closedPreview)SetEditorOpen(true);
            if(preview)SetMotionPlayback(true);
            Bump(preview?"BEHAVIOR ANIMATION / PREVIEW":"BEHAVIOR ANIMATION / EDITABLE");
            return closedPreview?!editorOpen_:editorOpen_;
        }catch(const std::exception& e){
            spdlog::warn("CINEMA_GAMEPLAY_BROWSER importException='{}'",e.what());return false;
        }
    }

    bool ActorPoseRuntime::ImportGameplayNativeAnimation(StaticPoseHkx::Clip clip,std::string_view label,
        std::uint32_t expectedActor,std::uint64_t expectedSession) noexcept
    {
        if(GroupLoadInputGate::Blocked()){Bump("GROUP / LOADING");return false;}
        if(GroupDraftActive()&&!CanGroupNativeImport(nullptr)){Bump("GROUP / TARGET NOT PRISTINE OR PAUSED");return false;}
        try{
            auto* actor=ResolveMuse();
            if(!actor||!actor->Get3D()||!editorOpen_||actor->GetFormID()!=expectedActor||
                actorFormId_!=expectedActor||motionSession_!=expectedSession||gizmoDragging_||
                historyTransactionActive_||stagedPoseWrite_||pendingPoseWrite_||
                clip.trackCount==0||clip.FrameCount()<2){
                spdlog::warn("CINEMA_NATIVE_GAMEPLAY adoptGuard=REJECTED actor={:08X} expectedActor={:08X} actualSession={} expectedSession={} editor={} drag={} history={} staged={} pending={} frames={} tracks={} moving={}",
                    actorFormId_,expectedActor,motionSession_,expectedSession,editorOpen_,gizmoDragging_,historyTransactionActive_,stagedPoseWrite_.has_value(),pendingPoseWrite_.has_value(),clip.FrameCount(),clip.trackCount,PoseMotion::ContainsMotion(clip));
                Bump("NATIVE HANDOFF / ACTOR, SESSION, EDIT OR MOTION INVALID");return false;
            }
            // Native held poses have editable timelines even without varying
            // transforms. AdoptPoseClip still validates mapping and motion data.
            // The caller has already verified the exact paused generator.
            std::string reason;
            const bool adopted=GroupDraftActive()?AdoptGroupNativeClip(*actor,std::move(clip),label,reason):
                AdoptPoseClip(*actor,std::move(clip),label,0.0F,false,reason,true);
            if(!adopted){
                spdlog::warn("CINEMA_NATIVE_GAMEPLAY adopt=REJECTED reason='{}'",reason);
                Bump(reason.starts_with("GROUP / NOT LOADED")?reason:"NATIVE GAMEPLAY HANDOFF FAILED / "+reason);return false;
            }
            SetEditorOpen(true);
            Bump("GAMEPLAY ANIMATION / NATIVE GRAPH EDIT");
            return editorOpen_&&motionNativeGraphBase_;
        }catch(const std::exception& e){
            spdlog::warn("CINEMA_NATIVE_GAMEPLAY adoptException='{}'",e.what());
            Bump(std::string("NATIVE HANDOFF EXCEPTION / ")+e.what());return false;
        }
    }

    bool ActorPoseRuntime::RestoreGameplayNativeProject(const PoseProjectFile::Project& p,const PoseName& name,bool edit,
        const StaticPoseHkx::Clip& witness,std::uint32_t actorId,std::uint64_t session,std::string& reason,bool reuseLease)
    {
        GroupLoadInputGate::LoaderScope internal;
        if(GroupDraftActive()&&(!CanGroupNativeImport(&p.source)||reuseLease)){reason="GROUP / NATIVE PROJECT GRID OR AUTHORING CONFLICT";return false;}
        namespace P=PoseProjectFile;
        // F3l R10: the same clip with another length is the same source; see ResizedSource.h.
        const bool exact=AdmissionEvidence::SourceMatches(p,witness);
        if(!exact&&(!P::Validate(p)||p.nativePath.empty()||!ResizedSource::Of(P::NativeSource(p),witness))){
            reason="NATIVE PROJECT SOURCE CHANGED";return false;
        }
        auto* actor=ResolveMuse();
        if(!actor||!actor->Get3D()||actor->GetFormID()!=actorId||motionSession_!=session){
            reason="NATIVE PROJECT ACTOR OR SESSION CHANGED";return false;
        }
        auto* root=actor->Get3D();
        if(std::abs(root->world.scale)<1e-6F){reason="NATIVE PROJECT ROOT INVALID";return false;}
        for(const auto& pin:p.pins)
            if(!root->GetObjectByName(RE::BSFixedString(pin.bone.c_str()))){
                reason="NATIVE PROJECT PIN BONE MISSING / "+pin.bone;return false;
            }
        for(std::size_t t=p.nativeCount;t<p.source.trackNames.size();++t){
            if(!root->GetObjectByName(RE::BSFixedString(p.source.trackNames[t].c_str()))){
                reason="NATIVE SPECIALIST NODE MISSING / "+p.source.trackNames[t];return false;
            }
        }
        PoseMotion restored;
        if(!restored.Load(p.source)){reason="NATIVE PROJECT SOURCE INVALID";return false;}
        restored.RestoreKeys(p.keys);
        if(reuseLease){
            // Same immutable native source: do not reset or re-dispatch the
            // live generator. Validate the complete source and current binding.
            const auto shown=motion_?NativeSpecialistTracks::GraphWitnessPrefix(motion_->SourceClip(),p.nativeCount):StaticPoseHkx::Clip{};
            if(!motion_||!motionNativeGraphBase_||motionRoot_!=root||
                (!P::SameSource(shown,witness)&&!ResizedSource::Of(shown,witness))||
                motionBinding_.parents.size()!=p.nativeCount||
                gizmoDragging_||historyTransactionActive_||stagedPoseWrite_||pendingPoseWrite_||
                motionPendingFrame_||!poseByBone_.empty()||!semanticControlsByBone_.empty()||
                !breastControlPose_.empty()||!attachmentConstraints_.empty()){
                reason="PREVIOUS NATIVE TIMELINE NOT REUSABLE";return false;
            }
            ClearHistory();ReleaseSessionPins();RestoreAllLocals(actor);
            lastNativeLocal_.clear();lastAppliedLocal_.clear();
            selectedMotionKeys_.clear();motionSelectionFollowsPlayhead_=true;
            ++motionSession_;
            {const std::scoped_lock lock(motionIntentMutex_);motionIntentCount_=0;}
            referencePoseModel_=p.nativePath;
        // A group shares one length, so the clip comes in with the length the project was saved with.
        }else if(!ImportGameplayNativeAnimation(exact?witness:P::NativeSource(p),p.nativePath,actorId,session)){
            reason=Snapshot().status;return false;
        }
        NoteNativeClip(actorId,witness.duration); // F3l R10: the clip itself, not the length the project gives it
        motion_=std::move(restored);motionFrame_.resize(p.source.trackCount);
        motionTime_=GroupDraftActive()?GroupNativeSharedTime():motion_->TimeAt(edit?p.frame:0U);motionAutoKey_=p.autoKey;
        motionUpdated_=std::chrono::steady_clock::now();motionPlaying_=false;
        namedPose_=name;libraryPoseActive_=true;
        pinnedBones_.clear();pinnedWorldTargets_.clear();pinnedPreferredLimbControls_.clear();
        auto& anchors=PinAnchorPersistence::anchors<RE::NiTransform>;anchors.Clear(this);
        const auto base=root->world;
        for(const auto& pin:p.pins){
            RE::NiTransform local{};local.translate={pin.position[0],pin.position[1],pin.position[2]};
            for(int i=0;i<3;++i)for(int j=0;j<3;++j)local.rotate.entry[i][j]=pin.rotation[i*3+j];
            local.scale=pin.scale;pinnedBones_.insert(pin.bone);
            const auto world=base*local;
            pinnedWorldTargets_.emplace(pin.bone,world);
            anchors.Remember(this,actorId,root,pin.bone,base,world,local);
            if(pin.hasPrior)pinnedPreferredLimbControls_.emplace(pin.bone,RE::NiPoint3{pin.prior[0],pin.prior[1],pin.prior[2]});
        }
        ++motionRevision_;RefreshMotionBase();RebuildCatalog(actor);
        Bump("NATIVE PROJECT LOADED / "+name.Label());
        spdlog::info("CINEMA_NATIVE_PROJECT load=PASS path='{}' frame={} tracks={} pins={} exactSource={}",p.nativePath,p.frame,p.keys.size(),p.pins.size(),exact?1:0);
        return true;
    }

    void ActorPoseRuntime::ReportNativeSwitchStatus(std::string_view message) noexcept
    {
        Bump(std::string(message));
    }

    void ActorPoseRuntime::ReportAnimationImportFailure(std::string_view reason) noexcept
    {
        // Capture deferral is not a failure: no retry suffix.
        if(reason=="PAUSED / RESUME TO CAPTURE"){
            Bump("CURRENT ANIMATION / PAUSED / RESUME TO CAPTURE");return;
        }
        if(reason=="CAPTURE RESUMED"){
            Bump(AnimationPlayerRuntime::GetSingleton().IsProviderParticipant(ResolveMuse())?
                "CAPTURING PROVIDER SOURCE / PLAYBACK RETAINED":"IMPORTING CURRENT SKYRIM ANIMATION");return;
        }
        // F3l R11: an actor of the scene without a timeline has nothing to hold the scene for.
        if(!motion_&&AnimationPlayerRuntime::GetSingleton().IsProviderParticipant(ResolveMuse()))ProviderClockDisarm("NO_TIMELINE");
        // F3j: Edit Current is gone. A capture started by Load reports against that Load;
        // otherwise name a retry that exists, and only when there is no timeline to keep.
        if(ProviderCaptureLoadAbort(actorFormId_)){
            Bump("PROVIDER / LOAD NOT DONE / "+std::string(reason)+" / LOAD AGAIN TO RETRY");return;
        }
        std::string status="CURRENT ANIMATION / "+std::string(reason);
        if(!motion_&&reason.find("TO RETRY")==std::string_view::npos)
            status+=AnimationPlayerRuntime::GetSingleton().IsProviderParticipant(ResolveMuse())?
                " / SELECT ROLE TO RETRY":" / REOPEN EDITOR TO RETRY";
        Bump(std::move(status));
    }

    bool ActorPoseRuntime::OpenAnimationFrame(std::string_view status) noexcept
    {
        if(GroupDraftActive()){Bump("GROUP / SAVE AND CLOSE BEFORE SOURCE SWITCH");return false;}
        if (!SetBaseMode(ActorPoseBaseMode::CurrentAnimation)) return false;
        SetEditorOpen(true);
        if (editorOpen_) Bump(std::string(status));
        return editorOpen_;
    }

    void ActorPoseRuntime::CaptureMotionRigRest(RE::Actor& actor)
    {
        motionRigRestLocal_.clear();
        auto* npc=actor.GetActorBase();
        auto* race=actor.GetRace();
        if(!npc || !race)return;
        const auto sex=npc->GetSex();
        if(sex!=RE::SEXES::kFemale && sex!=RE::SEXES::kMale)return;
        const char* model=race->skeletonModels[static_cast<std::size_t>(sex)].GetModel();
        if(!model || !*model)return;
        RE::BSModelDB::DBTraits::ArgsType args{};
        RE::NiPointer<RE::NiNode> skeleton{};
        if(RE::BSModelDB::Demand(model,skeleton,args)!=RE::BSResource::ErrorCode::kNone ||
           !skeleton)return;
        auto* root=skeleton->GetObjectByName(RE::BSFixedString("NPC Root [Root]"));
        GatherReferencePoseLocals(root?root:skeleton.get(),motionRigRestLocal_);
        spdlog::info("CINEMA_MOTION jointRest=CAPTURED actor={:08X} raceSkeleton='{}' bones={} authority=UNMODIFIED_RACE_BIND_POSE",
            actor.GetFormID(),model,motionRigRestLocal_.size());
    }

    std::optional<float> ActorPoseRuntime::MotionJointRestAngle(
        const std::string& boneName,float physicalSign) const noexcept
    {
        if(!motion_ || motionFrame_.empty() ||
           !std::isfinite(physicalSign) || std::abs(physicalSign)<0.5F)
            return std::nullopt;
        if(!motionNativeGraphBase_) {
            const auto& rest=!mirrorReferenceRestLocal_.empty()?
                mirrorReferenceRestLocal_:motionRigRestLocal_;
            const auto neutral=rest.find(boneName);
            const auto sample=referencePoseLocal_.find(boneName);
            if(neutral==rest.end() || sample==referencePoseLocal_.end())return std::nullopt;
            const auto relative=neutral->second.rotate.Transpose()*sample->second.rotate;
            const auto angle=PoseRestJointPolicy::CanonicalFlex(relative.entry,physicalSign);
            if(!std::isfinite(angle))return std::nullopt;
            return angle;
        }
        const auto neutral=motionRigRestLocal_.find(boneName);
        if(neutral==motionRigRestLocal_.end())return std::nullopt;
        const auto& names=motion_->TrackNames();
        const auto it=std::find(names.begin(),names.end(),boneName);
        if(it==names.end())return std::nullopt;
        const auto track=static_cast<std::size_t>(it-names.begin());
        if(track>=motionFrame_.size() || track>=motionBinding_.inverseIntermediates.size() ||
           !motionBinding_.inverseIntermediates[track])return std::nullopt;
        auto source=motionFrame_[track].rotation;
        const auto rest=NativeMotionKeyMath::QuaternionFromMatrix(neutral->second.rotate.entry);
        const auto restNorm=NativeMotionKeyMath::LengthSquared(rest);
        const auto sourceNorm=NativeMotionKeyMath::LengthSquared(source);
        if(restNorm<0.98F || restNorm>1.02F ||
           sourceNorm<0.98F || sourceNorm>1.02F)return std::nullopt;
        const std::array<float,4> inverse{
            -rest[0]/restNorm,-rest[1]/restNorm,
            -rest[2]/restNorm,rest[3]/restNorm};
        auto delta=NativeMotionKeyMath::QuaternionProduct(inverse,source);
        const float norm=std::sqrt(NativeMotionKeyMath::LengthSquared(delta));
        if(!std::isfinite(norm)||norm<1.e-6F)return std::nullopt;
        for(auto& component:delta)component/=norm;
        const auto result=NativeMotionKeyMath::NifCanonicalFlex(delta,physicalSign);
        if(!std::isfinite(result) || std::abs(result)>2.9F)return std::nullopt;
        return result;
    }

    void ActorPoseRuntime::RefreshMotionBase()
    {
        // The pinned cache uses authored source sample cadence, while the
        // transport clock remains continuous and never waits for a cache row.
        const auto sampleTime = motionPlaying_ && pinTimelineCache_ && !motionNativeGraphBase_ &&
            !pinnedWorldTargets_.empty() && !motionPendingFrame_ && !historyTransactionActive_ &&
            !gizmoDragging_ && poseByBone_.empty() && semanticControlsByBone_.empty() &&
            breastControlPose_.empty() && mirrorExactBones_.empty() &&
            mirrorWorldSourceByTarget_.empty() && attachmentConstraints_.empty()
            ? motion_->TimeAt(motion_->NearestFrame(motionTime_)) : motionTime_;
        motion_->Sample(sampleTime, motionFrame_);
        if (motionNativeGraphBase_) {
            if(AnimationPlayerRuntime::GetSingleton().IsProviderParticipant(ResolveMuse()))
                ProviderClockSet(SceneClipTime(actorFormId_,motionTime_)); // drives the OStim clip generator of this actor only
            else
                AnimationPlayerRuntime::GetSingleton().SetActorNativeEditorClock(actorFormId_,NativeClipTime(actorFormId_,motionTime_));
            return;
        }
        // F3l R21: the other actors of the scene follow the playhead as well when the one in the editor has a New Pose, or is
        // shown from its samples. A passive context is not the singleton and drives nothing.
        if(this==&GetSingleton()&&AnimationPlayerRuntime::GetSingleton().IsProviderParticipant(ResolveMuse()))
            ProviderClockSet(SceneClipTime(actorFormId_,motionTime_));
        std::unordered_map<std::string, RE::NiTransform> candidate;
        std::string failure;
        if (!ExpandPoseClipFrame(motionBinding_,motion_->TrackNames(),
                motionFrame_,candidate,&failure)) {
            motionPlaying_=false;
            Bump("FRAME PARITY REJECTED / "+failure);
            spdlog::warn("CINEMA_MOTION parity=FRAME_REJECTED time={:.5f} reason='{}'",
                motionTime_,failure);
            return;
        }
        // New Pose starts from the complete NIF reference, not just the
        // 126 Havok tracks. Preserve unbound rig helpers and intermediates
        // at their original rest between samples. Imported poses and native
        // animation keep their own existing projection authority.
        if(baseMode_==ActorPoseBaseMode::SkyrimReference &&
           !savedPoseBase_ && !mirrorReferenceRestLocal_.empty()) {
            for(const auto& [name,rest]:mirrorReferenceRestLocal_)
                candidate.try_emplace(name,rest);
        }
        for(const auto& [name,local]:motionBinding_.fixedLocals)candidate.try_emplace(name,local);
        referencePoseLocal_=std::move(candidate);
    }

    void ActorPoseRuntime::PreservePendingMotionFrame() noexcept
    {
        if(motion_ && !motionPendingFrame_ &&
           (!poseByBone_.empty() || !semanticControlsByBone_.empty() ||
            !breastControlPose_.empty()))
            motionPendingFrame_=motion_->NearestFrame(motionTime_);
    }

    void ActorPoseRuntime::SetMotionPlayback(bool playing) noexcept
    {
        if(playing&&ProviderRoleRestorePending(actorFormId_))return;
        if(playing&&GroupLoadInputGate::Blocked())return;
        if (!motion_ || motionPlaying_ == playing) return;
        if(playing&&!GroupDraftAllowsPlayback()){Bump(GroupPlayRefusal());return;}
        if (playing && (historyTransactionActive_ || gizmoDragging_)) {
            Bump("FINISH ACTIVE GIZMO BEFORE PLAY");
            return;
        }
        // Manual mode must never auto-commit pending edits. Keep the original
        // authored frame while Play previews the committed clip only.
        const bool hasOverlay = !poseByBone_.empty() ||
            !semanticControlsByBone_.empty() || !breastControlPose_.empty();
        if(playing && hasOverlay)PreservePendingMotionFrame();

        // Auto mode may retry a failed commit, but manual mode may NOT
        // silently convert a pending gesture into a keyframe.
        if (playing && PoseManualKeyPolicy::ShouldCommitOnPlay(motionAutoKey_, hasOverlay) &&
            !PoseManualKeyPolicy::RejectKeyAtFrame(motionPendingFrame_,
                motion_->NearestFrame(motionTime_))) {
            auto* actor = ResolveMuse();
            bool committed = false;
            try {
                if (actor && actor->Get3D() == motionRoot_)
                    committed = BakeMotionEdit(*actor);
            } catch (const std::exception& error) {
                spdlog::warn("CINEMA_MOTION key=PLAY_COMMIT_FAILED error={}", error.what());
            }
            if (!committed && (!poseByBone_.empty() || !semanticControlsByBone_.empty() ||
                               !breastControlPose_.empty())) {
                PreservePendingMotionFrame();
                spdlog::warn("CINEMA_MOTION preview=PENDING_AUTO_EDIT_PRESERVED frame={}",motionPendingFrame_.value_or(0));
            }
        }
        if(playing && !PoseManualKeyPolicy::AllowPlay(motionAutoKey_,
            !poseByBone_.empty() || !semanticControlsByBone_.empty() ||
            !breastControlPose_.empty(), motionPendingFrame_.has_value())) {
            spdlog::warn("CINEMA_MOTION play=BLOCKED reason=AUTO_KEY_UNCOMMITTED frame={} pendingFrame={} pins={}",
                motion_->NearestFrame(motionTime_),motionPendingFrame_.value_or(motion_->NearestFrame(motionTime_)),
                pinnedWorldTargets_.size());
            Bump("KEY NOT SAVED / RETRY SET KEY OR UNDO");
            return;
        }
        if(playing && !pinnedBones_.empty()) {
            motionPinPreviewTrace_=0;
            spdlog::info("CINEMA_MOTION pins=RETAINED reason=PLAY count={} policy=ORIGINAL_WORLD_TARGET",pinnedBones_.size());
        }
        if(GroupDraftActive()){
            const auto route=GroupAuthorityRuntime::transport;
            if(playing&&(!route||!route(this,true))){Bump("GROUP / AUTHORITY NOT READY");return;}
            if(!playing&&route)(void)route(this,false);
        }
        motionPlaying_ = playing;
        motionUpdated_ = std::chrono::steady_clock::now();
        if (!playing) {
            const bool grouped=GroupDraftActive();
            if(grouped)GroupDraftPauseAll();
            else motionTime_=motion_->TimeAt(motion_->NearestFrame(motionTime_));
            const auto beforeTransportRevision=motionRevision_;
            if(motionSelectionFollowsPlayhead_ && !selectedMotionKeys_.empty()){selectedMotionKeys_.clear();++motionRevision_;Touch();}
            if(auto* actor=ResolveMuse())RebaseOfflineTransportRevision(*actor,beforeTransportRevision);
            if(!grouped)RefreshMotionBase();
        }
        Bump(playing && motionPendingFrame_
            ? "PLAY COMMITTED / EDIT PRESERVED AT SOURCE FRAME"
            : (playing ? "ANIMATION PREVIEW PLAYING"
                       : "ANIMATION PREVIEW PAUSED"));
    }

    void ActorPoseRuntime::TickMotion(RE::Actor& actor)
    {
        if (actor.Get3D() != motionRoot_ || !motionPlaying_) return;
        using Clock = std::chrono::steady_clock;
        const auto now = Clock::now();
        const float elapsed = std::chrono::duration<float>(now - motionUpdated_).count();
        motionUpdated_ = now;
        // Cache initialization is optional. Never run speculative skeleton
        // probes here; a miss is populated by the ordinary live solver pass.
        try {
            (void)AdvancePinTimeline(actor);
        } catch(const std::exception& error){
            pinTimelineCache_.reset();
            pinTimelineBypass_=false;pinConstraintSolving_=false;
            spdlog::warn("CINEMA_MOTION pinTimeline=FAILED error='{}' fallback=LIVE_SOLVER",error.what());
        }
        // Avoid jumping over a large part of a clip after a frozen or hung frame.
        motionTime_ = std::fmod(motionTime_ + std::clamp(elapsed, 0.0F, 0.1F), motion_->Duration());
        RefreshMotionBase();
    }

    bool ActorPoseRuntime::ProjectNativeAuthorityTrack(RE::Actor& actor,std::size_t track,
        const StaticPoseHkx::Transform& sourceRow,StaticPoseHkx::Transform& output) const
    {
        if(!motion_||track>=motion_->TrackNames().size()||track>=motionBinding_.inverseIntermediates.size()||
           !motionBinding_.inverseIntermediates[track])return false;
        const auto& name=motion_->TrackNames()[track];
        const auto source=lastNativeLocal_.find(name);
        const auto applied=lastAppliedLocal_.find(name);
        const auto anatomical=anatomicalScaleLocalState_.find(name);
        if(source==lastNativeLocal_.end()||applied==lastAppliedLocal_.end())return false;
        if(std::abs(source->second.scale)<1.e-6F)return false;
        auto deltaLocal=source->second.Invert()*applied->second;
        auto* root=actor.Get3D();
        auto* bone=root?root->GetObjectByName(RE::BSFixedString(name.c_str())):nullptr;
        if(!bone)return false;
        const auto* parent=bone->parent;
        if(parent&&PoseCmeAuthorityPolicy::IsOwnCme(parent->name.c_str(),name)){
            if(std::abs(bone->local.scale)<1.e-6F)return false;
            auto local=bone->local;
            if(anatomical!=anatomicalScaleLocalState_.end())local.scale=anatomical->second.nativeScale;
            deltaLocal=local.Invert()*deltaLocal*local;
        }
        NativeMotionKeyMath::Delta delta{};
        delta.translation={deltaLocal.translate.x,deltaLocal.translate.y,deltaLocal.translate.z};
        delta.rotation=NativeMotionKeyMath::QuaternionFromMatrix(deltaLocal.rotate.entry);
        delta.uniformScale=deltaLocal.scale;
        if(anatomical!=anatomicalScaleLocalState_.end()){
            if(std::abs(anatomical->second.nativeScale)<1.e-6F)return false;
            delta.uniformScale*=anatomical->second.appliedScale/anatomical->second.nativeScale;
        }
        return NativeMotionKeyMath::Apply(sourceRow,delta,output);
    }

    // Private staged Root transaction; no ActorPoseRuntime instance layout change.
    // Only the game thread evaluates RE nodes. No worker or render thread writes.
    struct ActorPoseRuntime::ReferenceCommitJob {
        enum class Phase { Requested, Baseline, Bisect, Fresh };
        ActorPoseRuntime* owner{};
        RE::NiAVObject* rig{};
        RE::NiTransform rigWorld{};
        std::uint32_t actor{},frame{},next{},frames{};
        std::uint64_t session{},revision{};
        std::size_t rootTrack{};
        AuthoringHistoryState before,guard;
        PoseMotion original,requested,trial,winner;
        StaticPoseHkx::Transform originalRoot{},desiredRoot{};

        std::vector<StaticPoseHkx::Transform> priorRow,trialRow;
        Phase phase{Phase::Requested};
        bool fastFallback{},firstTickDeferred{};std::uint32_t fastNext{};
        // Exact Root sample witness, private to this guarded transaction.
        // It can prune a search but can never certify the published curve.
        struct MemoRow {StaticPoseHkx::Transform root;float p{},r{};};
        std::vector<std::vector<MemoRow>> memo;
        unsigned probes{},solves{},ticks{},memoHits{},finalMeasured{},multiRowTicks{},maxRowsPerTick{};
        double evaluateMs{},restoreMs{},refreshMs{};
        bool ik{},pole{},animatedObjects{};
        float low{},high{1.0F},fraction{1.0F},maxP{},maxR{},maxSliceMs{};
        std::chrono::steady_clock::time_point started;
    };
    std::unique_ptr<ActorPoseRuntime::ReferenceCommitJob>&
    ActorPoseRuntime::ReferenceCommitStorage() noexcept {
        static thread_local std::unique_ptr<ReferenceCommitJob> job;
        return job;
    }
    bool ActorPoseRuntime::HasReferenceCommit() const noexcept {
        const auto& job=ReferenceCommitStorage();return job&&job->owner==this;
    }
    void ActorPoseRuntime::CancelReferenceCommit(std::string_view reason) noexcept {
        CancelOfflineSnapshot();
        auto& job=ReferenceCommitStorage();
        if(!job||job->owner!=this)return;
        spdlog::warn("CINEMA_MOTION referenceCommit=CANCELLED actor={:08X} frame={} reason='{}' production=UNCHANGED",job->actor,job->frame,reason);
        job.reset();
    }
    bool ActorPoseRuntime::StageReferenceCommit(RE::Actor& actor,const AuthoringHistoryState& before,
        const PoseMotion& original,const PoseMotion& requested,std::size_t track,std::uint32_t frame,
        const StaticPoseHkx::Transform& oldRoot,const StaticPoseHkx::Transform& newRoot)
    {
        auto& slot=ReferenceCommitStorage();
        if(slot||GroupDraftActive()||!editorOpen_||!actor.Get3D()||actor.Get3D()!=motionRoot_||
            before.motionSource!=original.SourceIdentity()||before.motionKeys!=original.Keys()||
            !before.poseByBone.empty()||!before.semanticControlsByBone.empty()||
            !before.breastControlPose.empty()||!before.attachmentConstraints.empty()||
            !before.mirrorExactBones.empty()||before.motionPendingFrame||
            before.motionTime!=original.TimeAt(frame)||!requested.FrameCount()||
            requested.TrackNames().empty()||requested.FrameCount()>2'000'000U/requested.TrackNames().size())return false;
        auto job=std::make_unique<ReferenceCommitJob>();
        job->owner=this;job->rig=actor.Get3D();job->actor=actor.GetFormID();
        job->frame=frame;job->frames=requested.FrameCount();job->rootTrack=track;
        job->before=before;job->before.restorePinMembership=true;
        job->original=original;job->requested=requested;job->trial=requested;job->winner=requested;
        job->originalRoot=oldRoot;job->desiredRoot=newRoot;
        job->priorRow.resize(requested.TrackNames().size());job->trialRow.resize(requested.TrackNames().size());
        job->memo.resize(job->frames);
        ApplyAuthoringState(job->before);
        job->guard=CaptureAuthoringState();job->guard.restorePinMembership=true;
        if(!AuthoringStateEquivalent(job->before,job->guard)){
            Bump("PIN COMMIT REJECTED / PREVIOUS POSE RESTORED");return false;
        }
        job->session=motionSession_;job->revision=motionRevision_;
        job->rigWorld=job->rig->world;job->started=std::chrono::steady_clock::now();
        job->ik=ikModeEnabled_;job->pole=poleModeEnabled_;job->animatedObjects=animatedObjectsEnabled_;
        slot=std::move(job);
        Bump("PIN COMMIT PENDING / VALIDATING CURVE");
        spdlog::info("CINEMA_MOTION referenceCommit=STAGED actor={:08X} frame={} frames={} production=PREVIOUS_COMMITTED",actorFormId_,frame,slot->frames);
        return true;
    }
    void ActorPoseRuntime::TickReferenceCommit() noexcept
    {
        auto& slot=ReferenceCommitStorage();
        if(!slot||slot->owner!=this)return;
        try{
            auto& j=*slot;auto* actor=ResolveMuse();
            const auto rigSame=[&](){
                if(!actor||actor->Get3D()!=j.rig)return false;
                const auto& a=j.rig->world;const auto& b=j.rigWorld;
                if((a.translate-b.translate).Length()>1.e-4F||std::abs(a.scale-b.scale)>1.e-5F)return false;
                for(int x=0;x<3;++x)for(int y=0;y<3;++y)
                    if(std::abs(a.rotate.entry[x][y]-b.rotate.entry[x][y])>1.e-5F)return false;
                return true;
            };
            auto live=CaptureAuthoringState();live.restorePinMembership=true;
            if(!editorOpen_||GroupDraftActive()||!actor||actor->GetFormID()!=j.actor||actorFormId_!=j.actor||
                !motion_||motionRoot_!=j.rig||motionNativeGraphBase_||baseMode_!=ActorPoseBaseMode::SkyrimReference||
                motionSession_!=j.session||motionRevision_!=j.revision||
                motionPlaying_||historyTransactionActive_||gizmoDragging_||!motionAutoKey_||
                mirrorModeEnabled_||motionTime_!=j.guard.motionTime||motionPendingFrame_||
                j.ik!=ikModeEnabled_||j.pole!=poleModeEnabled_||j.animatedObjects!=animatedObjectsEnabled_||
                !AuthoringStateEquivalent(live,j.guard)||!rigSame()){
                CancelReferenceCommit("AUTHORING OR RIG CHANGED");Bump("PIN COMMIT CANCELLED / PREVIOUS KEYS RETAINED");return;
            }
            if(!j.firstTickDeferred){j.firstTickDeferred=true;return;}
            if(!j.fastFallback&&j.phase==ReferenceCommitJob::Phase::Requested&&j.next==0){
                if(!RootKeyIsolation::Preserve(j.original,j.requested,j.requested,j.rootTrack))j.fastFallback=true;
                else{
                    const int fast=TickFastOfflineCommit(*actor,j.requested,j.frame,j.fastNext);
                    if(fast==0)return;
                    if(fast>0){
                        const auto name=j.requested.TrackNames()[j.rootTrack];const auto frame=j.frame,frames=j.frames;
                        const auto elapsed=std::chrono::duration<float,std::milli>(std::chrono::steady_clock::now()-j.started).count();
                        auto before=std::move(j.before);slot.reset();
                        const auto revision=motionRevision_;
                        SyncPlayheadKeySelection(false);++motionRevision_;
                        RebaseOfflineTransportRevision(*actor,revision);
                        RecordHistory(std::move(before),"GIZMO");
                        Bump("AUTO KEY WRITTEN / "+name);
                        spdlog::info("CINEMA_MOTION referenceCommit=COMMITTED frames={} solves=2 wallMs={} history=ONE_STEP authority=OFFLINE_FAST",frames,elapsed);
                        spdlog::info("CINEMA_MOTION authoredKey=COMMITTED frame={} tracks=1 pins=4 authority=OFFLINE_FAST",frame);
                        spdlog::info("M1_ACTOR_POSE drag=COMMIT bone='{}' authority=OFFLINE_FAST",name);return;
                    }
                    j.fastFallback=true;
                }
            }
            using Clock=std::chrono::steady_clock;
            const auto tickStart=Clock::now();
            ++j.ticks;
            // Conservative adaptive batching: retain the proven per-row
            // RAII production restore and chronological phase ordering.
            // The soft budget predicts admission; an in-flight solve is
            // never interrupted and may exceed it.
            // F4f: 24 ms and up to six rows; one row per rendered frame made long clips wait most of a minute.
            constexpr unsigned maxBatch=6U;
            constexpr auto softBudget=std::chrono::milliseconds(24);
            unsigned evaluatedThisTick=0;
            for(unsigned batchRow=0;batchRow<maxBatch;++batchRow){
            const auto rowStart=Clock::now();
            using Phase=ReferenceCommitJob::Phase;
            // The unchanged track objects, source identity, duration and
            // guarded authoring state must all agree before memo use.
            bool allowMemo=j.phase!=Phase::Fresh&&
                j.trial.SourceIdentity()==j.original.SourceIdentity()&&
                j.trial.FrameCount()==j.original.FrameCount()&&
                j.trial.Duration()==j.original.Duration()&&
                j.trial.Keys().size()==j.original.Keys().size();
            for(std::size_t t=0;allowMemo&&t<j.trial.Keys().size();++t)
                if(t!=j.rootTrack&&j.trial.Keys()[t]!=j.original.Keys()[t])allowMemo=false;
            float p=0,r=0;
            bool reused=false;
            // Consume identical rows in chronological order without spending
            // a render frame on each hit. Bound pure-data work to 2 ms.
            // At most one actual skeleton evaluation remains allowed per tick.
            for(;;){
                reused=false;
                if(allowMemo){
                    j.trial.Sample(j.trial.TimeAt(j.next),j.trialRow);
                    const auto& t=j.trialRow[j.rootTrack];
                    for(const auto& w:j.memo[j.next]){
                        if(w.root.translation==t.translation&&w.root.rotation==t.rotation&&w.root.scale==t.scale){
                            p=w.p;r=w.r;reused=true;++j.memoHits;break;
                        }
                    }
                }
                if(!reused||!PoseRestJointPolicy::ValidPinTimelineRow(p,r)||j.next+1U==j.frames)break;
                j.maxP=std::max(j.maxP,p);j.maxR=std::max(j.maxR,r);++j.next;
                if(Clock::now()-tickStart>=std::chrono::milliseconds(2)){
                    j.maxSliceMs=std::max(j.maxSliceMs,std::chrono::duration<float,std::milli>(Clock::now()-tickStart).count());
                    return;
                }
            }
            const auto f=j.next;
            // Do not allow a memo hit to replace actual final validation.
            if(!reused){
                const auto savedTime=motionTime_;
                const auto savedBypass=pinTimelineBypass_,savedSolving=pinConstraintSolving_;
                const auto savedTrace=pinConstraintTraceBudget_,savedPreview=motionPinPreviewTrace_;
                auto savedPreviewCache=std::move(pinPreviewCache_);
                auto savedTimelineCache=std::move(pinTimelineCache_);
                pinPreviewCache_.reset();pinTimelineCache_.reset();
                std::swap(*motion_,j.trial);
                const auto restore=[&](){
                    std::swap(*motion_,j.trial);
                    motionTime_=savedTime;pinTimelineBypass_=savedBypass;pinConstraintSolving_=savedSolving;
                    pinConstraintTraceBudget_=savedTrace;motionPinPreviewTrace_=savedPreview;
                    pinPreviewCache_=std::move(savedPreviewCache);pinTimelineCache_=std::move(savedTimelineCache);
                    pinShoulderFrames_.clear();
                    const auto restoreStart=Clock::now();
                    RefreshMotionBase();ApplyPostAnimation(actor,false);
                    j.restoreMs+=std::chrono::duration<double,std::milli>(Clock::now()-restoreStart).count();
                };
                struct Restore {const decltype(restore)& fn;~Restore(){fn();}} restoreScope{restore};
                pinTimelineBypass_=true;pinConstraintTraceBudget_=0;pinShoulderFrames_.clear();
                motionTime_=motion_->TimeAt(f);
                const auto refreshStart=Clock::now();
                RefreshMotionBase();
                const auto evalStart=Clock::now();
                j.refreshMs+=std::chrono::duration<double,std::milli>(evalStart-refreshStart).count();
                const auto residual=EvaluateReferenceCommitRow(*actor,j.phase==Phase::Fresh);p=residual.first;r=residual.second;
                j.evaluateMs+=std::chrono::duration<double,std::milli>(Clock::now()-evalStart).count();
                ++j.solves;
                ++evaluatedThisTick;
                if(evaluatedThisTick==2U)++j.multiRowTicks;
                j.maxRowsPerTick=std::max(j.maxRowsPerTick,evaluatedThisTick);
                if(j.phase==Phase::Fresh)++j.finalMeasured;
                if(allowMemo&&j.memo[f].size()<16U)j.memo[f].push_back({j.trialRow[j.rootTrack],p,r});
            }
            j.maxSliceMs=std::max(j.maxSliceMs,std::chrono::duration<float,std::milli>(Clock::now()-tickStart).count());
            const bool valid=PoseRestJointPolicy::ValidPinTimelineRow(p,r);
            j.maxP=std::max(j.maxP,p);j.maxR=std::max(j.maxR,r);
            if(valid&&++j.next<j.frames){
                if(j.next%60U==0U)spdlog::info("CINEMA_MOTION referenceCommit=PROGRESS frame={} frames={} phase={} ticks={} maxSliceMs={} production=UNCHANGED",
                    j.next,j.frames,static_cast<unsigned>(j.phase),j.ticks,j.maxSliceMs);
                const auto now=Clock::now();
                const auto predicted=now-rowStart;
                if(batchRow+1U<maxBatch&&now-tickStart+predicted<softBudget)
                    continue;
                return;
            }
            const auto restart=[&](ReferenceCommitJob::Phase phase){j.phase=phase;j.next=0;j.maxP=0;j.maxR=0;};
            const auto reject=[&](std::string_view why){
                spdlog::warn("CINEMA_MOTION referenceCommit=REJECTED frame={} failed={} position={} rotationSq={} reason='{}' history=UNCHANGED",j.frame,f,p,r,why);
                spdlog::warn("M1_ACTOR_POSE drag=REJECT bone='{}' reason=PIN_TRANSACTION_ROLLBACK keysChanged=false",j.requested.TrackNames()[j.rootTrack]);
                CancelOfflineSnapshot();slot.reset();Bump("PIN COMMIT REJECTED / PREVIOUS POSE RESTORED");
            };
            // F4f: this very curve was measured just now, every frame of it and none from the memo: the same round again proves
            // nothing more. With four pins the final round also takes the snapshot for the offline solver, so there it stays.
            if(valid&&j.phase==Phase::Requested&&!j.memoHits&&j.solves==j.frames&&pinnedWorldTargets_.size()!=4U){
                j.winner=j.trial;j.finalMeasured=j.solves;j.phase=Phase::Fresh;
            }
            if(j.phase==Phase::Fresh){
                if(!valid||j.finalMeasured!=j.frames||!RootKeyIsolation::Preserve(j.original,j.requested,j.trial,j.rootTrack)){reject("FINAL CURVE OR AUTHORED KEY ISOLATION");return;}
                *motion_=j.trial;motionTime_=motion_->TimeAt(j.frame);
                pinPreviewCache_.reset();pinTimelineCache_.reset();pinShoulderFrames_.clear();
                RefreshMotionBase();ApplyPostAnimation(actor,false);
                const auto residual=MeasurePinTimelineResidual(*actor);
                if(!PoseRestJointPolicy::ValidPinTimelineRow(residual.first,residual.second)){
                    ApplyAuthoringState(j.before);reject("VISIBLE ENDPOINT REPLAY");return;
                }
                const auto name=j.requested.TrackNames()[j.rootTrack];
                const auto frame=j.frame,checked=j.frames;
                const auto fraction=j.fraction,pos=j.maxP,rot=j.maxR;
                const auto solves=j.solves,ticks=j.ticks,hits=j.memoHits,finalMeasured=j.finalMeasured,multiTicks=j.multiRowTicks,maxBatchRows=j.maxRowsPerTick;
                const auto slice=j.maxSliceMs;
                const auto elapsed=std::chrono::duration<float,std::milli>(Clock::now()-j.started).count();
                spdlog::info("CINEMA_MOTION referenceCommitProfile solves={} evaluateMs={} restoreMs={} refreshMs={} meanEvaluateMs={} meanRestoreMs={}",j.solves,j.evaluateMs,j.restoreMs,j.refreshMs,j.evaluateMs/std::max(1U,j.solves),j.restoreMs/std::max(1U,j.solves));

                auto before=std::move(j.before);
                slot.reset();
                SyncPlayheadKeySelection(false);++motionRevision_;
                spdlog::info("CINEMA_MOTION pinKeyRange=COMMIT frame={} fraction={} checked={} maxPosition={} maxRotationSq={} elapsedMs={} scope=INCREMENTAL_AUTHORED_CURVE",frame,fraction,checked,pos,rot,elapsed);
                spdlog::info("CINEMA_MOTION authoredKey=COMMITTED frame={} tracks=1 pins={} constraintPosition={} constraintRotationSq={} constraintValid=true authority=PRE_CONSTRAINT_FK",frame,pinnedWorldTargets_.size(),residual.first,residual.second);
                RecordHistory(std::move(before),"GIZMO");
                Bump("AUTO KEY WRITTEN / "+name);
                FinishOfflineSnapshot(*actor);
                spdlog::info("CINEMA_MOTION referenceCommit=COMMITTED frames={} solves={} ticks={} maxSliceMs={} wallMs={} memoHits={} finalMeasured={} multiRowTicks={} maxRowsPerTick={} history=ONE_STEP",checked,solves,ticks,slice,elapsed,hits,finalMeasured,multiTicks,maxBatchRows);
                spdlog::info("M1_ACTOR_POSE drag=COMMIT bone='{}' authority=INCREMENTAL_ATOMIC_KEY",name);
                return;
            }
            if(j.phase==Phase::Requested){
                if(valid){j.winner=j.trial;restart(Phase::Fresh);return;}
                // Never create authored support keys from solver failure.
                j.trial=j.original;restart(Phase::Baseline);return;
            }
            if(j.phase==Phase::Baseline){
                if(!valid){reject("ORIGINAL CURVE NOT CERTIFIED");return;}
            }else if(j.phase==Phase::Bisect){
                const float alpha=(j.low+j.high)*0.5F;
                if(valid){j.low=alpha;j.winner=j.trial;}else j.high=alpha;
            }
            if(j.probes>=6U){
                if(j.low<=0.0F){reject("NO FEASIBLE FRACTION");return;}
                j.fraction=j.low;j.trial=j.winner;restart(Phase::Fresh);return;
            }
            ++j.probes;
            const float alpha=(j.low+j.high)*0.5F;
            PoseMotion::Edit e{j.rootTrack,j.originalRoot};
            for(unsigned a=0;a<3U;++a)e.transform.translation[a]+=
                alpha*(j.desiredRoot.translation[a]-j.originalRoot.translation[a]);
            j.trial=j.original;
            if(!j.trial.SetKeys(j.frame,std::span<const PoseMotion::Edit>(&e,1U))){reject("FRACTIONAL KEY FAILED");return;}
            restart(Phase::Bisect);
            return;
            } // phase transitions always yield; no candidate leaks across ticks
        }catch(const std::exception& e){
            if(slot&&slot->owner==this&&motion_&&motion_->Keys()!=slot->guard.motionKeys)
                ApplyAuthoringState(slot->before);
            CancelReferenceCommit(e.what());Bump("PIN COMMIT FAILED / PREVIOUS KEYS RETAINED");
        }
    }
    bool ActorPoseRuntime::BakeMotionEdit(RE::Actor& actor)
    {
        return BakeMotionEdit(actor,nullptr);
    }
    bool ActorPoseRuntime::BakeMotionEdit(RE::Actor& actor,const AuthoringHistoryState* deferBefore)
    {
        if(!motion_ || motionPlaying_ || PoseManualKeyPolicy::RejectKeyAtFrame(
            motionPendingFrame_,motion_->NearestFrame(motionTime_)))return false;
        for(const auto& [name,v]:poseByBone_)if(ObservedReference::Candidate(name)&&
            (v.translation.SqrLength()>1e-10f||v.rotation.SqrLength()>1e-12f||std::abs(v.scale-1)>1e-6f)){
            if(motionNativeGraphBase_||!mirrorModeEnabled_||crossModeEnabled_||std::abs(v.scale-1)>1e-6f||MirrorCounterpartName(name).empty()){
                Bump("REFERENCE PHYSICS KEY AUTHORITY LOST");return false;
            }
        }
        if(motionNativeGraphBase_){
            namespace R=RigidNativeAuthoring;
            const auto meaningfulRigid=[](const ActorPoseDelta& v){return v.translation.SqrLength()>1e-10f||v.rotation.SqrLength()>1e-12f||std::abs(v.scale-1)>1e-6f;};
            if(std::any_of(poseByBone_.begin(),poseByBone_.end(),[&](const auto& e){return R::Supported(e.first)&&meaningfulRigid(e.second);})){
                const int family=R::Family(selectedBone_);const auto peer=MirrorCounterpartName(selectedBone_);auto* root=actor.Get3D();
                const auto tracks=R::Tracks(*motion_,family,motionBinding_.parents.size());
                const bool group=GroupDraftActive();
                const bool route=group?GroupRigidGestureAuthority::Authorized(actorFormId_,motionSession_,motionRevision_,static_cast<unsigned>(family),motion_->NearestFrame(motionTime_)):R::ActiveFamily(*motion_,selectedBone_)==family;
                if(!root||root!=motionRoot_||!tracks||!R::Supported(peer)||!route||!mirrorModeEnabled_||crossModeEnabled_||!motionAutoKey_||!historyTransactionActive_||!pinnedWorldTargets_.empty()||!pinnedBones_.empty()||!attachmentConstraints_.empty()||!semanticControlsByBone_.empty()||mirrorWorldSourceByTarget_.size()!=1||!mirrorPendingDeltas_.contains(peer)||!mirrorWorldSourceByTarget_.contains(peer)||mirrorWorldSourceByTarget_.at(peer)!=selectedBone_){Bump("RIGID PHYSICS / PAIRED LEASE AND AUTO KEY REQUIRED");return false;}
                for(const auto& [n,v]:poseByBone_)if(meaningfulRigid(v)&&R::Family(n)!=family){Bump("RIGID PHYSICS / MIXED EDIT REJECTED");return false;}
                namespace P=RigidPairProjection;
                const auto frame=motion_->NearestFrame(motionTime_);PoseMotion next=*motion_;
                P::Pair original{},sampled{};P::Manuals manual{};P::Projection projected{};
                std::array<PoseMotion::Edit,2> edits{};
                for(int i=0;i<2;++i){
                    const auto t=(*tracks)[i];const auto name=next.TrackNames()[t];auto it=poseByBone_.find(name);
                    if(it==poseByBone_.end()||std::abs(it->second.scale-1)>1e-6f||t>=motionBinding_.inverseIntermediates.size()||!motionBinding_.inverseIntermediates[t])return false;
                    const auto& v=it->second;manual[i]={{v.translation.x,v.translation.y,v.translation.z},{v.rotation.x,v.rotation.y,v.rotation.z}};
                }
                if(!P::Samples(next,*tracks,next.TimeAt(frame),original,sampled)||!P::Project(original,sampled,manual,projected)){
                    Bump("RIGID PHYSICS / DELTA OUT OF SCOPE");return false;
                }
                if(group&&!GroupRigidGestureAuthority::ExactKeys(projected.keys))return false;
                for(int i=0;i<2;++i){edits[i].track=(*tracks)[i];edits[i].transform=projected.keys[i];}
                const auto previous=next.Keys();const auto source=next.SourceIdentity();
                if(!next.SetKeys(frame,edits))return false;
                if(group){
                    if(next.SourceIdentity()!=source)return false;
                    for(std::size_t t=0;t<previous.size();++t)
                        if(t!=(*tracks)[0]&&t!=(*tracks)[1]&&previous[t]!=next.Keys()[t])return false;
                    P::Pair orig{},actual{};
                    if(!P::Samples(next,*tracks,next.TimeAt(frame),orig,actual)||
                       !PoseMotion::Equivalent(actual[0],projected.keys[0])||!PoseMotion::Equivalent(actual[1],projected.keys[1]))return false;
                }
                RestoreAllLocals(&actor);*motion_=std::move(next);motionTime_=motion_->TimeAt(frame);poseByBone_.clear();breastControlPose_.clear();semanticControlsByBone_.clear();mirrorExactBones_.clear();motionPendingFrame_.reset();RefreshMotionBase();ApplyPostAnimation(&actor);SyncPlayheadKeySelection();++motionRevision_;spdlog::info("CINEMA_MOTION rigidNativeKey=COMMITTED actor={:08X} frame={} tracks=2 authority=FSMP_DELTA_CANDIDATE",actorFormId_,frame);Bump("RIGID PHYSICS KEY SAVED / QA CANDIDATE");return true;
            }
            namespace S=NativeSpecialistTracks;
            const auto meaningful=[](const ActorPoseDelta& v){
                return v.translation.SqrLength()>1.e-10F||v.rotation.SqrLength()>1.e-12F||std::abs(v.scale-1.F)>1.e-6F;
            };
            std::vector<std::string> requested;
            bool mixed=false;
            for(const auto& [name,v]:poseByBone_)if(meaningful(v)){
                if(S::Supported(name))requested.push_back(name);else mixed=true;
            }
            if(!requested.empty()){
                auto* root=actor.Get3D();const auto native=motionBinding_.parents.size();
                const auto peer=MirrorCounterpartName(selectedBone_);
                const bool paired=mirrorModeEnabled_&&!crossModeEnabled_&&historyTransactionActive_&&
                    requested.size()==2U&&S::Supported(selectedBone_)&&S::Supported(peer)&&
                    std::find(requested.begin(),requested.end(),selectedBone_)!=requested.end()&&
                    std::find(requested.begin(),requested.end(),peer)!=requested.end()&&
                    mirrorWorldSourceByTarget_.size()==1U&&mirrorWorldSourceByTarget_.contains(peer)&&
                    mirrorWorldSourceByTarget_.at(peer)==selectedBone_&&mirrorPendingDeltas_.contains(peer);
                if(!root||root!=motionRoot_||mixed||(mirrorModeEnabled_&&!paired)||!semanticControlsByBone_.empty()||
                   !attachmentConstraints_.empty()||!S::ValidTail(motion_->SourceClip(),native)){
                    Bump("SPECIALIST / SINGLE AUTHORITY EDIT REQUIRED");return false;
                }
                for(const auto& name:requested){
                    auto* node=root->GetObjectByName(RE::BSFixedString(name.c_str()));
                    const auto found=std::find(motion_->TrackNames().begin(),motion_->TrackNames().end(),name);
                    if(!node||!node->parent||std::abs(poseByBone_.at(name).scale-1.F)>1.e-6F||
                       static_cast<std::size_t>(found-motion_->TrackNames().begin())<native){
                        Bump("SPECIALIST / INVALID OR NATIVE-BOUND CHANNEL");return false;
                    }
                }
                std::sort(requested.begin(),requested.end());
                PoseMotion next=*motion_;
                if(!S::Append(next,native,requested)){Bump("SPECIALIST TRACK EXPANSION FAILED");return false;}
                const auto frame=motion_->NearestFrame(motionTime_);
                std::vector<StaticPoseHkx::Transform> sample(next.TrackNames().size());
                next.Sample(next.TimeAt(frame),sample);
                std::vector<PoseMotion::Edit> edits;
                for(const auto& name:requested){
                    const auto t=static_cast<std::size_t>(std::find(next.TrackNames().begin(),next.TrackNames().end(),name)-next.TrackNames().begin());
                    const auto& v=poseByBone_.at(name);StaticPoseHkx::Transform value{};
                    if(!S::Compose(sample[t],{v.translation.x,v.translation.y,v.translation.z},
                        {v.rotation.x,v.rotation.y,v.rotation.z},value))return false;
                    edits.push_back({t,value});
                }
                if(!next.SetKeys(frame,edits)){Bump("SPECIALIST KEY TRANSACTION REJECTED");return false;}
                // Entire expansion+edit is committed in one existing history transaction.
                RestoreAllLocals(&actor);*motion_=std::move(next);motionFrame_.resize(motion_->TrackNames().size());
                motionTime_=motion_->TimeAt(frame);
                poseByBone_.clear();breastControlPose_.clear();semanticControlsByBone_.clear();mirrorExactBones_.clear();
                motionPendingFrame_.reset();FsmpBreastPoseBridge::ClearActorTargets(actorFormId_);
                RefreshMotionBase();ApplyPostAnimation(&actor);SyncPlayheadKeySelection();
                ++motionRevision_;
                spdlog::info("CINEMA_MOTION specialistKey=COMMITTED actor={:08X} frame={} nativeTracks={} allTracks={} edits={} authority=ADDITIVE_DELTA",
                    actorFormId_,frame,native,motion_->TrackNames().size(),edits.size());
                if(paired)spdlog::info("CINEMA_MOTION nativeSpecialistMirror=COMMITTED actor={:08X} frame={} tracks={} authority=PAIRED_FSMP_KEYS",actorFormId_,frame,edits.size());
                Bump("SPECIALIST KEY SAVED");return true;
            }
        }
        const bool layered=PoseManualKeyPolicy::SeparateConstraintLayer(
            motion_.has_value(),motionNativeGraphBase_,baseMode_==ActorPoseBaseMode::SkyrimReference);
        const bool captureRaw=(layered||motionNativeGraphBase_) && !pinnedWorldTargets_.empty();
        const bool physicalMirror=motionNativeGraphBase_&&mirrorModeEnabled_&&
            historyTransactionActive_&&!mirrorWorldSourceByTarget_.empty();
        // The physical row must refer to the exact same native sample as
        // the replay. Never compare a fractional preview against a new key
        // row from a different generator clock.
        if(physicalMirror&&std::abs(motionTime_-motion_->TimeAt(motion_->NearestFrame(motionTime_)))>1e-5F){
            Bump("MIRROR / SNAP TO KEYFRAME BEFORE EDIT");
            spdlog::warn("CINEMA_MOTION physicalMirror=REJECTED reason=CLOCK_NOT_KEY_GRID time={} nominal={}",motionTime_,motion_->TimeAt(motion_->NearestFrame(motionTime_)));
            return false;
        }
        if(!pinnedBones_.empty()&&!motionNativeGraphBase_&&!layered){
            const auto scope=MotionHelperScope(false);
            std::string reason;
            if(!CommitVisualPinKey(actor,scope,reason)){
                Bump("VISUAL KEY FAILED / "+reason);return false;
            }
            return true;
        }
        // Key capture reads authored FK, before persistent Pin evaluation.
        // On a rejected key the original visible constrained pose is restored.
        const auto rollback=CaptureAuthoringState();
        const auto priorMotion=*motion_;
        const auto captureWorld=[&](){
            std::unordered_map<std::string,RE::NiTransform> rows;
            if(!mirrorModeEnabled_||!actor.Get3D())return rows;
            const auto& names=motion_->TrackNames();
            for(std::size_t i=0;i<names.size();++i){
                const auto& name=names[i];
                // Bound native/ordinary skeleton only.
                if(motionNativeGraphBase_&&(i>=motionBinding_.inverseIntermediates.size()||!motionBinding_.inverseIntermediates[i]))continue;
                if(auto* n=actor.Get3D()->GetObjectByName(RE::BSFixedString(name.c_str())))
                    rows.emplace(name,n->world);
            }
            return rows;
        };
        auto visibleBefore=captureWorld();
        // Keep calibrated torso witnesses across ClearMirrorGesture and replay.
        // The pre-commit geometric gate is NOT sufficient to prove baked symmetry.
        const bool torsoMirror=physicalMirror&&!crossModeEnabled_&&
            PoseMirrorRigPolicy::ArmChainDriver(selectedBone_);
        const bool hierarchyMirror=physicalMirror&&!crossModeEnabled_&&
            std::any_of(mirrorWorldSourceByTarget_.begin(),mirrorWorldSourceByTarget_.end(),
                [](const auto& p){return MirrorHierarchyFrame::AbsoluteSkeletal(p.second);});
        const bool overlapTrial=hierarchyMirror&&actor.Get3D()&&
            ConstraintPresentationPolicy::HasOverlap(mirrorWorldSourceByTarget_,pinnedBones_,
                [&](const std::string& name){return actor.Get3D()->GetObjectByName(RE::BSFixedString(name.c_str()));});
        // F4g: the replay takes a pose whose pins hold as it is. Before the bake the solver still tidied up what was left, up to 0.05
        // units, and the knees went half a unit with it: the two pictures differed and the edit was refused. Both follow one rule now.
        if(captureRaw&&!overlapTrial&&!visibleBefore.empty()){
            const bool solving=pinConstraintSolving_,bypass=pinTimelineBypass_;
            pinConstraintSolving_=true;pinTimelineBypass_=true;
            if(motionNativeGraphBase_)RestoreAllLocals(&actor);
            ApplyPostAnimation(&actor,false);
            const auto [position,rotation]=MeasurePinTimelineResidual(actor);
            pinConstraintSolving_=solving;pinTimelineBypass_=bypass;
            if(PoseRestJointPolicy::ValidPinTimelineRow(position,rotation))visibleBefore=captureWorld();
            else {
                if(motionNativeGraphBase_)RestoreAllLocals(&actor);
                ApplyPostAnimation(&actor);
            }
        }
        const auto torsoRest=(torsoMirror||hierarchyMirror)?mirrorGestureRestActor_:
            decltype(mirrorGestureRestActor_){};
        const auto torsoPairs=(torsoMirror||hierarchyMirror)?mirrorWorldSourceByTarget_:
            decltype(mirrorWorldSourceByTarget_){};
        const auto checkTorsoGeometry=[&](std::string_view boundary){
            if(!torsoMirror)return true;
            auto* root=actor.Get3D();
            auto* chest=root?root->GetObjectByName(RE::BSFixedString(PoseMirrorRigPolicy::TorsoAnchor.data())):nullptr;
            const auto anchor=torsoRest.find(std::string(PoseMirrorRigPolicy::TorsoAnchor));
            bool valid=chest&&anchor!=torsoRest.end();
            unsigned measured=0;
            float maxPosition=0,maxRotation=0;
            if(valid){
                const auto inv=PoseMirrorRigPolicy::TorsoFrame(chest->world,anchor->second).Invert();
                auto flip=RE::NiTransform{}.rotate;flip.entry[0][0]=-1.0F;
                for(const auto& [target,source]:torsoPairs){
                    if(!PoseMirrorRigPolicy::TorsoArmBone(source))continue;
                    auto* a=root->GetObjectByName(RE::BSFixedString(source.c_str()));
                    auto* b=root->GetObjectByName(RE::BSFixedString(target.c_str()));
                    if(!a||!b||!torsoRest.contains(source)||!torsoRest.contains(target)){
                        valid=false;continue;
                    }
                    const auto sa=inv*a->world,ta=inv*b->world;
                    const auto expectedP=flip*sa.translate;
                    const auto expectedR=MirrorPoseMath::ReflectRotation(flip,sa.rotate,
                        torsoRest.at(source).rotate,torsoRest.at(target).rotate);
                    const float p=(ta.translate-expectedP).Length();
                    float r=0;
                    for(int i=0;i<3;++i)for(int j=0;j<3;++j)
                        r=std::max(r,std::fabs(expectedR.entry[i][j]-ta.rotate.entry[i][j]));
                    const float scale=std::fabs(sa.scale-ta.scale);
                    const bool ok=PoseMirrorRigPolicy::GeometryWithinGate(p,r,scale);
                    valid=valid&&ok;++measured;
                    maxPosition=std::max(maxPosition,p);maxRotation=std::max(maxRotation,r);
                    spdlog::info("CINEMA_MOTION torsoReplayPair={} boundary={} source='{}' target='{}' chestSource=({:.6f},{:.6f},{:.6f}) chestTarget=({:.6f},{:.6f},{:.6f}) positionError={:.6f} rotationError={:.6f} scaleError={:.6f}",
                        ok?"PASS":"FAIL",boundary,source,target,sa.translate.x,sa.translate.y,sa.translate.z,
                        ta.translate.x,ta.translate.y,ta.translate.z,p,r,scale);
                }
            }
            valid=valid&&measured>=8U;
            spdlog::info("CINEMA_MOTION torsoReplayGeometry={} boundary={} measured={} maxPosition={:.6f} maxRotation={:.6f}",
                valid?"PASS":"FAIL",boundary,measured,maxPosition,maxRotation);
            return valid;
        };
        const auto checkHierarchyGeometry=[&](std::string_view boundary){
            if(!hierarchyMirror)return true;
            auto* root=actor.Get3D();if(!root)return false;
            auto* mr=root->GetObjectByName(RE::BSFixedString("NPC Root [Root]"));
            if(!mr)mr=root;
            auto flip=RE::NiTransform{}.rotate;flip.entry[0][0]=-1.0F;
            const auto world=[](const RE::NiAVObject* n){return n->world;};
            bool ok=true;std::size_t measured=0;
            for(const auto& [target,source]:torsoPairs){
                if(!MirrorHierarchyFrame::AbsoluteSkeletal(source))continue;
                const auto* a=root->GetObjectByName(RE::BSFixedString(source.c_str()));
                const auto* b=root->GetObjectByName(RE::BSFixedString(target.c_str()));
                if(!a||!b||!torsoRest.contains(source)||!torsoRest.contains(target)){ok=false;continue;}
                const auto f=MirrorHierarchyFrame::Resolve(a,b,
                    static_cast<const RE::NiAVObject*>(mr),torsoRest,world);
                if(!f){ok=false;continue;}
                const auto e=MirrorHierarchyFrame::Measure(*f,a->world,b->world,
                    torsoRest.at(source),torsoRest.at(target),flip);
                ok=ok&&e.valid;++measured;
                spdlog::info("CINEMA_MOTION hierarchyGeometryPair={} boundary={} actor={:08X} source='{}' target='{}' position={} rotation={} scale={}",
                    e.valid?"PASS":"FAIL",boundary,actor.GetFormID(),source,target,e.position,e.rotation,e.scale);
            }
            ok=ok&&measured>0;
            spdlog::info("CINEMA_MOTION hierarchyGeometry={} boundary={} actor={:08X} measured={}",
                ok?"PASS":"FAIL",boundary,actor.GetFormID(),measured);
            return ok;
        };
        bool presentedAgain=false;
        const auto restorePresentation=[&](){
            if(captureRaw&&!presentedAgain)ApplyPostAnimation(&actor);
        };
        struct RestorePresentation {const decltype(restorePresentation)& fn;
            ~RestorePresentation(){fn();}} restore{restorePresentation};
        // For a feasible overlapping Mirror/Pin gesture, capture the final
        // joint constraint solution rather than discarding Pin before projection.
        // Replay below still tests both unassisted FK and the persistent Pin.
        if(!physicalMirror||(captureRaw&&!overlapTrial)) {
            struct FlagGuard final {
                bool& flag;bool previous;
                FlagGuard(bool& f,bool value):flag(f),previous(f){flag=value;}
                ~FlagGuard(){flag=previous;}
            } guard(motionPinBakeActive_,true), pinGuard(pinConstraintSolving_,
                captureRaw||pinConstraintSolving_), cacheGuard(pinTimelineBypass_,
                captureRaw||pinTimelineBypass_);
            // Suppressing Pin evaluation is insufficient if the previous
            // transient solver output still owns physical CME locals.
            if(captureRaw&&motionNativeGraphBase_)RestoreAllLocals(&actor);
            ApplyPostAnimation(&actor,!captureRaw);
        }
        std::vector<PoseMotion::Edit> edits;
        std::unordered_map<std::string,RE::NiTransform> armBefore;
        if(physicalMirror)armBefore=captureWorld();
        else if(mirrorModeEnabled_ && actor.Get3D()) {
            for(const auto& entry:catalog_) {
                const auto& n=entry.name;
                if(MirrorCounterpartName(n).empty())continue;
                if(motionNativeGraphBase_){
                    const auto& names=motion_->TrackNames();
                    const auto i=std::find(names.begin(),names.end(),n)-names.begin();
                    if(i>=motionBinding_.inverseIntermediates.size()||!motionBinding_.inverseIntermediates[i])continue;
                }
                if(!IsHelperBone(n) && !MirrorDirectTrackRoute::ReferenceCandidate(n) &&
                   n.find("UpperarmTwist")==std::string::npos &&
                   n.find("ForearmTwist")==std::string::npos)continue;
                if(auto* bone=actor.Get3D()->GetObjectByName(RE::BSFixedString(n.c_str())))
                    armBefore.emplace(n,bone->world);
            }
        }

        std::size_t skippedUnauthored = 0;
        const auto nonzeroPose=[](const ActorPoseDelta& pose) noexcept {
            return pose.translation.SqrLength()>1.0e-10F ||
                pose.rotation.SqrLength()>1.0e-12F ||
                std::abs(pose.scale-1.0F)>1.0e-6F;
        };
        const auto explicitlyAuthored=[&](const std::string& bone) {
            const auto pose=poseByBone_.find(bone);
            if(pose!=poseByBone_.end() && nonzeroPose(pose->second))return true;
            const auto breast=breastControlPose_.find(bone);
            if(breast!=breastControlPose_.end() && nonzeroPose(breast->second))return true;
            const auto semantic=semanticControlsByBone_.find(bone);
            if(semantic!=semanticControlsByBone_.end() &&
               semantic->second.SqrLength()>1.0e-12F)return true;
            const auto scale=anatomicalScaleLocalState_.find(bone);
            if(scale!=anatomicalScaleLocalState_.end() &&
               std::abs(scale->second.appliedScale-
                   scale->second.nativeScale)>1.0e-6F)return true;
            return mirrorExactBones_.contains(bone);
        };
        const bool activeSelected=!selectedBone_.empty() &&
            explicitlyAuthored(selectedBone_);
        // F3l R22: the shoulder and the twist bones follow the upper arm and the forearm by themselves. A hand that is pulled, or its
        // pole, turns those two and not itself. What follows was shown while pulling and then left out of the key, so that the arm
        // sank when the mouse was let go.
        const auto followsAuthored=[&](std::string_view name) {
            const auto side=name.substr(0,6);
            if(side!="NPC L " && side!="NPC R ")return false;
            const bool shoulder=name.find(" Clavicle [")!=std::string_view::npos ||
                name.find(" UpperarmTwist")!=std::string_view::npos;
            if(!shoulder && name.find(" ForearmTwist")==std::string_view::npos)return false;
            const std::string_view driver=shoulder?" UpperArm [":" Forearm [";
            const auto& tracks=motion_->TrackNames();
            return std::any_of(tracks.begin(),tracks.end(),[&](const std::string& bone){
                return std::string_view(bone).substr(0,6)==side && bone.find(driver)!=std::string::npos &&
                    explicitlyAuthored(bone);
            });
        };
        if (motionNativeGraphBase_) {
            // The live NIF node cannot encode native Havok anisotropic scale.
            // Bake only ACTUALLY authored transforms, expressed as right-local
            // deltas on the original hkaAnimation samples. Never round-trip all
            // 126 bones via NiTransform, which would replace source XYZ scale
            // with a uniform value even when the animator changed one finger.
            const auto& names = motion_->TrackNames();
            auto sourceRows=motionFrame_;
            motion_->SampleSource(motionTime_,sourceRows);
            for (std::size_t track = 0;track < motionFrame_.size();++track) {
                if (track>=motionBinding_.inverseIntermediates.size() || !motionBinding_.inverseIntermediates[track]) continue;
                const auto& name=names[track];
                const bool physicalTarget=physicalMirror&&mirrorWorldSourceByTarget_.contains(name);
                const bool physicalSource=physicalMirror&&
                    std::any_of(mirrorWorldSourceByTarget_.begin(),mirrorWorldSourceByTarget_.end(),
                        [&](const auto& pair){return pair.second==name;});
                const bool explicitEdit=explicitlyAuthored(name);
                const bool hasLocalWriter=lastAppliedLocal_.contains(name);
                if(PoseMirrorRigPolicy::PreserveCarriedSource(
                    physicalTarget,physicalSource,explicitEdit,hasLocalWriter)){
                    // The source endpoint was carried by its parent only.
                    // Preserve its CURRENT authored HKX row; the target still
                    // requires projection. Full-world replay verifies omission.
                    ++skippedUnauthored;
                    spdlog::info("CINEMA_MOTION physicalMirrorSource=PRESERVED bone='{}' reason=HIERARCHY_CARRIED_NO_LOCAL_WRITER",name);
                    continue;
                }
                // A joint constraint solve can author additional native locals
                // (including root compensation). Capture only actual Cinema
                // writer rows, never a carried world transform or a physics-only node.
                const bool constraintWriter=overlapTrial&&hasLocalWriter;
                const bool directAuthoring=explicitEdit||physicalTarget||physicalSource||constraintWriter;
                // Never key a derived helper unless the active editing
                // gesture actually authored its controlling bone. Neutral
                // map entries and stale applied-local caches are not edits.
                if(((!directAuthoring && !activeSelected) ||
                    !PoseMotionAuthoringScope::CanWrite(
                        name,selectedBone_,directAuthoring,ikModeEnabled_)) && !followsAuthored(name)) {
                    ++skippedUnauthored;
                    continue;
                }
                StaticPoseHkx::Transform next{};
                if(!ProjectNativeAuthorityTrack(actor,track,sourceRows[track],next)){
                    if(!directAuthoring && !lastAppliedLocal_.contains(name))continue;
                    Bump("NATIVE ABSOLUTE KEY PROJECTION FAILED / "+name);
                    spdlog::warn("CINEMA_MOTION key=REJECTED bone='{}' reason=ABSOLUTE_SOURCE_PROJECTION",name);
                    return false;
                }
                if(!PoseMotion::Equivalent(next,motionFrame_[track]))
                    edits.push_back({track,next});
            }
        } else {
            auto presented=motionFrame_;
            std::unordered_set<std::size_t> capturedEditor;
            CapturePoseClipFrame(actor,motionBinding_,motion_->TrackNames(),presented,&capturedEditor);
            for(std::size_t track=0;track<motionFrame_.size();++track) {
                const auto& name=motion_->TrackNames()[track];
                const bool direct=explicitlyAuthored(name);
                if(((!direct && !activeSelected) ||
                    !PoseMotionAuthoringScope::CanWrite(
                       name,selectedBone_,direct,ikModeEnabled_)) && !followsAuthored(name)) {
                    ++skippedUnauthored;
                    continue;
                }
                if(direct && motionBinding_.editorLocals.contains(track) &&
                   !capturedEditor.contains(track)) {
                    spdlog::warn("CINEMA_MOTION key=EDITOR_CAPTURE_FAILED actor={:08X} bone='{}' noDataLoss=1",
                        actor.GetFormID(),name);
                    Bump("EDITOR TRACK CAPTURE FAILED / EDIT PRESERVED: "+name);
                    return false;
                }
                if(!PoseMotion::Equivalent(motionFrame_[track],presented[track]))
                    edits.push_back({track,presented[track]});
            }
            // Both explicit editor-local Mirror tracks share one key
            // transaction. If only one sample changed, insert an identical
            // hold on its counterpart to preserve the paired frame boundary.
            const auto& names=motion_->TrackNames();
            for(const auto& target:mirrorExactBones_) {
                const auto t=std::find(names.begin(),names.end(),target);
                if(t==names.end())continue;
                const auto ti=static_cast<std::size_t>(t-names.begin());
                const bool direct=MirrorDirectTrackRoute::Candidate(target)||(ObservedReference::Candidate(target)&&ti<motionBinding_.parents.size());
                const bool reference=MirrorDirectTrackRoute::ReferenceCandidate(target);
                if(!direct&&!motionBinding_.editorLocals.contains(ti))continue;
                const auto source=MirrorCounterpartName(target);
                if(reference&&source.empty()){Bump("DIRECT MIRROR PAIR LOST / EDIT PRESERVED");return false;}
                const auto a=std::find(names.begin(),names.end(),source);
                if(a==names.end()){if(reference){Bump("REFERENCE MIRROR SOURCE NOT BOUND");return false;}continue;}
                const auto ai=static_cast<std::size_t>(a-names.begin());
                if(direct){
                    const auto bound=[&](std::size_t i){return i<motionBinding_.parents.size()&&
                        i<motionBinding_.inverseIntermediates.size()&&motionBinding_.inverseIntermediates[i].has_value();};
                    if((!MirrorDirectTrackRoute::Candidate(source)&&!ObservedReference::Candidate(source))||!bound(ai)||!bound(ti)){
                        Bump("DIRECT MIRROR TRACK NOT BOUND / EDIT PRESERVED");return false;}
                }else if(!motionBinding_.editorLocals.contains(ai)){if(reference){Bump("REFERENCE MIRROR EDITOR SOURCE NOT BOUND");return false;}continue;}
                const auto has=[&](std::size_t i){
                    return std::any_of(edits.begin(),edits.end(),[&](const auto& e){return e.track==i;});
                };
                if(!has(ai)&&!has(ti))continue;
                if(!direct&&(!capturedEditor.contains(ai)||!capturedEditor.contains(ti))) {
                    Bump("MIRROR EDITOR PAIR CAPTURE FAILED / EDIT PRESERVED");
                    spdlog::warn("CINEMA_MOTION key=EDITOR_PAIR_CAPTURE_FAILED source='{}' target='{}' noDataLoss=1",source,target);
                    return false;
                }
                if(!has(ai))edits.push_back({ai,presented[ai]});
                if(!has(ti))edits.push_back({ti,presented[ti]});
                spdlog::info("CINEMA_MOTION {}=STAGED source='{}' target='{}' frame={}",direct?"directTrackPair":"editorPair",source,target,motion_->NearestFrame(motionTime_));
            }
        }
        // A mixed edit must not silently drop an unbound specialist while
        // successfully baking its ordinary skeletal peers.
        const auto unboundSpecialist=[&](const auto& map,auto meaningful) {
            for(const auto& [name,pose]:map) {
                if(!meaningful(pose) || !IsHelperBone(name))continue;
                // Only names outside the native/explicit editor binding are
                // rejected here; native authoring scope is left unchanged.
                const auto& names=motion_->TrackNames();
                const auto at=std::find(names.begin(),names.end(),name);
                if(at!=names.end()) {
                    const auto track=static_cast<std::size_t>(at-names.begin());
                    if(motionBinding_.editorLocals.contains(track) ||
                       (track<motionBinding_.inverseIntermediates.size() &&
                        motionBinding_.inverseIntermediates[track]))continue;
                }
                // Ordinary unbound root/attachment handling is unchanged.
                std::string lower=name;
                std::transform(lower.begin(),lower.end(),lower.begin(),
                    [](unsigned char c){return static_cast<char>(std::tolower(c));});
                if(lower.find("breast")==std::string::npos &&
                   lower.find("butt")==std::string::npos &&
                   lower.find("pussy")==std::string::npos &&
                   lower.find("vagina")==std::string::npos &&
                   lower.find("clit")==std::string::npos &&
                   lower.find("anus")==std::string::npos &&
                   lower.find("genital")==std::string::npos)continue;
                spdlog::warn("CINEMA_MOTION key=UNBOUND_SPECIALIST bone='{}' noDataLoss=1",name);
                Bump("SPECIALIST TRACK NOT BOUND / EDIT PRESERVED: "+name);
                return true;
            }
            return false;
        };
        if(unboundSpecialist(poseByBone_,nonzeroPose) ||
           unboundSpecialist(breastControlPose_,nonzeroPose) ||
           unboundSpecialist(semanticControlsByBone_,
               [](const auto& p){return p.SqrLength()>1.0e-12F;}))return false;
        const auto frame = motion_->NearestFrame(motionTime_);
        if(physicalMirror){
            if(visibleBefore.empty()||armBefore.empty()||edits.empty()){
                Bump("MIRROR / NO PHYSICAL ROW");return false;
            }
            if(overlapTrial)spdlog::info("CINEMA_MOTION mirrorPinBake=FINAL_CONSTRAINED_ROW actor={:08X} frame={} tracks={} persistentPins={}",
                actorFormId_,frame,edits.size(),pinnedWorldTargets_.size());
            spdlog::info("CINEMA_MOTION physicalMirror=CAPTURED actor={:08X} frame={} pairs={} tracks={} witnesses={}",
                actorFormId_,frame,mirrorWorldSourceByTarget_.size(),edits.size(),armBefore.size());
        }
        // No-op clicks often create an empty default poseByBone_ entry.
        // Release that entry, otherwise Play/Scrub is permanently blocked by
        // a gesture that wrote no key. Real edits which fail projection must
        // stay visible, with an explicit diagnostic and Undo available.
        if (edits.empty()) {
            const auto meaningful = [](const ActorPoseDelta& p) noexcept {
                return p.translation.SqrLength() > 1.0e-10F ||
                    p.rotation.SqrLength() > 1.0e-12F ||
                    std::abs(p.scale - 1.0F) > 1.0e-6F;
            };
            const bool visiblePose = std::any_of(poseByBone_.begin(),poseByBone_.end(),
                [&](const auto& item){return meaningful(item.second);}) ||
                std::any_of(breastControlPose_.begin(),breastControlPose_.end(),
                [&](const auto& item){return meaningful(item.second);}) ||
                std::any_of(semanticControlsByBone_.begin(),semanticControlsByBone_.end(),
                [](const auto& item){return item.second.SqrLength()>1.0e-12F;});
            if (visiblePose) {
                spdlog::warn("CINEMA_MOTION key=UNBOUND_EDIT actor={:08X} frame={} poseBones={} semantic={} noDataLoss=1",
                    actor.GetFormID(), frame, poseByBone_.size(),semanticControlsByBone_.size());
                Bump("KEY WRITE FAILED / NO VALID BOUND TRACK");
                return false;
            }
        } else {
            PoseMotion candidate = *motion_;
            if (!candidate.SetKeys(frame, edits)) {
                spdlog::warn("CINEMA_MOTION key=NOT_APPLIED actor={:08X} frame={} edits={} reason=KEY_TRANSACTION_REJECTED",
                    actor.GetFormID(),frame,edits.size());
                Bump("KEY TRANSACTION REJECTED / EDIT PRESERVED");
                return false;
            }
            // All changed samples must remain projectable over the WHOLE
            // animation, not just at the one frame the animator touched.
            // A rejected affine corner never reaches the source/export buffer.
            const auto modified=candidate.ModifiedTracks();
            std::vector<StaticPoseHkx::Transform> source(motionFrame_.size());
            std::vector<StaticPoseHkx::Transform> presented(motionFrame_.size());
            for(std::uint32_t testFrame=0;testFrame<candidate.FrameCount();++testFrame) {
                const auto seconds=candidate.TimeAt(testFrame);
                candidate.SampleSource(seconds,source);
                candidate.Sample(seconds,presented);
                for(const auto track:modified) {
                    if (track>=source.size() ||
                        PoseMotion::Equivalent(source[track],presented[track]))
                        continue;
                    NativeMotionKeyMath::Delta projection{};
                    if (!NativeMotionKeyMath::Extract(
                            source[track],presented[track],projection)) {
                        Bump("HKX KEY CANNOT PLAY SAFELY / " + motion_->TrackNames()[track]);
                        spdlog::warn("CINEMA_MOTION key=REJECTED_NONUNIFORM_PLAYBACK actor={:08X} frame={} bone='{}' editedAt={} noDataLoss=1",
                            actor.GetFormID(),testFrame,motion_->TrackNames()[track],frame);
                        return false;
                    }
                }
            }
            const auto exportPreview=candidate.Bake();
            if (exportPreview.trackCount != candidate.TrackNames().size() ||
                exportPreview.FrameCount() != candidate.FrameCount()) {
                Bump("KEYFRAME EXPORT PROJECTION FAILED / EDIT PRESERVED");
                spdlog::warn("CINEMA_MOTION key=EXPORT_PROJECTION_FAILED actor={:08X} frame={} edits={} noDataLoss=1",
                    actor.GetFormID(),frame,edits.size());
                return false;
            }
            *motion_=std::move(candidate);
        }
        motionTime_ = motion_->TimeAt(frame);
        // Disable live reflection only AFTER key projection is complete.
        // Replay must depend exclusively on committed HKX rows.
        if(physicalMirror)ClearMirrorGesture();
        RestoreAllLocals(&actor);
        poseByBone_.clear();
        mirrorExactBones_.clear();
        breastControlPose_.clear();
        semanticControlsByBone_.clear();
        motionPendingFrame_.reset();
        constraintFrameWorldByBone_.clear();
        semanticFrameWorldByBone_.clear();
        // Same-actor synchronous replay still needs the fresh read-only ownership observation.
        // Other writer targets and pulses are cleared; ordinary lifecycle teardown still clears the lease.
        ObservedReference::ClearWriterTargetsForReplay();
        if(captureRaw){
            // Discard evaluated rows from the previous authored revision.
            pinPreviewCache_.reset();pinTimelineCache_.reset();pinShoulderFrames_.clear();
        }
        RefreshMotionBase();
        const auto checkParity=[&](const auto& expected,std::string_view boundary){
            bool valid=!physicalMirror||!expected.empty();float maxPos=0,maxRot=0,maxScale=0;std::string worst;
            auto* root=actor.Get3D();
            for(const auto& [name,before]:expected){
                auto* n=root?root->GetObjectByName(RE::BSFixedString(name.c_str())):nullptr;
                if(!n){valid=false;continue;}
                const float pos=(n->world.translate-before.translate).Length();
                float rot=0;for(int i=0;i<3;++i)for(int j=0;j<3;++j){
                    const auto e=n->world.rotate.entry[i][j]-before.rotate.entry[i][j];rot+=e*e;
                }
                const float scale=std::abs(n->world.scale-before.scale);
                if(!PoseRestJointPolicy::ValidPinTimelineRow(pos,rot)||!std::isfinite(scale)||scale>1.e-4F){
                    valid=false;
                    if(mirrorModeEnabled_)spdlog::warn("CINEMA_MOTION mirrorBakeFailedRow boundary={} bone='{}' position={} rotationSq={} scale={}",boundary,name,pos,rot,scale);
                }
                if(pos>maxPos){maxPos=pos;worst=name;}maxRot=std::max(maxRot,rot);maxScale=std::max(maxScale,scale);
            }
            if(mirrorModeEnabled_)spdlog::info("CINEMA_MOTION mirrorBakeGate={} boundary={} bones={} position={} rotationSq={} scale={} worst='{}'",
                valid?"PASS":"REJECTED",boundary,expected.size(),maxPos,maxRot,maxScale,worst);
            return valid;
        };
        if(captureRaw){
            const bool oldPin=pinConstraintSolving_,oldBypass=pinTimelineBypass_;
            pinConstraintSolving_=true;pinTimelineBypass_=true;
            ApplyPostAnimation(&actor,false);
            pinConstraintSolving_=oldPin;pinTimelineBypass_=oldBypass;
        }else ApplyPostAnimation(&actor);
        const bool rawParity=checkParity(armBefore,"FK_TO_FK");
        const bool rawTorso=checkTorsoGeometry("FK_REPLAY");
        const bool rawHierarchy=checkHierarchyGeometry("FK_REPLAY");
        if(captureRaw)ApplyPostAnimation(&actor);
        presentedAgain=true;
        const bool visibleParity=checkParity(visibleBefore,"VISIBLE_TO_VISIBLE");
        const bool visibleTorso=checkTorsoGeometry("VISIBLE_REPLAY");
        const bool visibleHierarchy=checkHierarchyGeometry("VISIBLE_REPLAY");
        // Every pinned authoring route must prove its actual visible
        // replay, not just overlapping Mirror gestures or the pre-bake pose.
        bool pinTrialValid=true;
        if(!pinnedBones_.empty()||!pinnedWorldTargets_.empty()){
            const auto [p,r]=MeasurePinTimelineResidual(actor);
            pinTrialValid=pinnedBones_.size()==pinnedWorldTargets_.size()&&
                std::all_of(pinnedBones_.begin(),pinnedBones_.end(),
                    [&](const auto& name){return pinnedWorldTargets_.contains(name);})&&
                PoseRestJointPolicy::ValidPinTimelineRow(p,r);
            spdlog::info("CINEMA_MOTION pinBakeReplay={} boundary=VISIBLE_REPLAY actor={:08X} frame={} position={} rotationSq={}",
                pinTrialValid?"ANCHORS_VALID":"REJECTED",actorFormId_,frame,p,r);
            if(overlapTrial)
                spdlog::info("CINEMA_MOTION mirrorPinTrial={} boundary=VISIBLE_REPLAY position={} rotationSq={}",
                    pinTrialValid?"ANCHORS_VALID":"REJECTED",p,r);
            if(!pinTrialValid){
                auto restore=rollback;restore.restorePinMembership=true;
                ApplyAuthoringState(restore);
                spdlog::warn("CINEMA_MOTION key=REJECTED_PIN_REPLAY actor={:08X} frame={} position={} rotationSq={} originalKeys=RESTORED",
                    actorFormId_,frame,p,r);
                Bump("PIN KEY REJECTED / PREVIOUS KEYS RESTORED");return false;
            }
        }
        if(!rawParity||!visibleParity||!rawTorso||!visibleTorso||!rawHierarchy||!visibleHierarchy||!pinTrialValid){
            ApplyAuthoringState(rollback);
            spdlog::warn("CINEMA_MOTION key=REJECTED_MIRROR_PARITY actor={:08X} frame={} originalKeys=RESTORED",actorFormId_,frame);
            Bump("MIRROR KEY REJECTED / PREVIOUS KEYS RESTORED");
            return false;
        }
        // A reference-animation key is a curve edit, not just a single pose.
        // Certify the sampled curve before publishing history or key events.
        // Do not search expensive Root alternatives on every render frame.
        if(!edits.empty()&&!motionNativeGraphBase_&&baseMode_==ActorPoseBaseMode::SkyrimReference&&
            !pinnedWorldTargets_.empty()){
            auto* rig=actor.Get3D();
            const auto savedBypass=pinTimelineBypass_,savedSolving=pinConstraintSolving_;
            const auto savedTrace=pinConstraintTraceBudget_,savedPreview=motionPinPreviewTrace_;
            const auto restoreFlags=[&](){
                pinTimelineBypass_=savedBypass;pinConstraintSolving_=savedSolving;
                pinConstraintTraceBudget_=savedTrace;motionPinPreviewTrace_=savedPreview;
            };
            struct RangeFlags {const decltype(restoreFlags)& fn;~RangeFlags(){fn();}} rangeFlags{restoreFlags};
            pinTimelineBypass_=true;pinConstraintSolving_=false;pinConstraintTraceBudget_=0;
            const auto requested=*motion_;
            const auto started=std::chrono::steady_clock::now();
            struct RangeResult {bool valid{};std::uint32_t checked{},failed{},measured{};float position{},rotation{};};
            const bool rootOnly=!physicalMirror&&!mirrorModeEnabled_&&edits.size()==1U&&
                PoseHelperSelectionPolicy::IsRootName(motion_->TrackNames()[edits.front().track]);
            const auto rootTrack=rootOnly?edits.front().track:motion_->TrackNames().size();
            const auto frameCount=requested.FrameCount();
            const auto count=requested.TrackNames().size();
            std::vector<StaticPoseHkx::Transform> priorRow(count),trialRow(count);
            priorMotion.Sample(priorMotion.TimeAt(frame),priorRow);
            const auto original=rootOnly?priorRow[rootTrack]:StaticPoseHkx::Transform{};
            const auto desired=rootOnly?edits.front().transform:StaticPoseHkx::Transform{};
            auto pureTranslation=desired;pureTranslation.translation=original.translation;
            const bool pureRoot=rootOnly&&PoseMotion::Equivalent(original,pureTranslation);
            // F4f: the deferred round measures one frame per rendered frame and shows the old pose meanwhile: 17 seconds for a New
            // Pose of 241 frames. A curve with few different frames is measured here at once. Long curves, and a request that needs
            // the search for a smaller step, are still deferred.
            constexpr std::uint32_t measuredAtOnce=200U;
            const bool deferrable=deferBefore&&pureRoot&&!GroupDraftActive()&&attachmentConstraints_.empty();
            enum class Deferred {No,Staged,Refused};
            const auto defer=[&](){
                restoreFlags();
                if(StageReferenceCommit(actor,*deferBefore,priorMotion,requested,rootTrack,frame,original,desired))
                    return Deferred::Staged;
                if(motion_->Keys()!=requested.Keys()){
                    ApplyAuthoringState(*deferBefore);
                    Bump("PIN COMMIT REJECTED / PREVIOUS POSE RESTORED");return Deferred::Refused;
                }
                pinTimelineBypass_=true;pinConstraintSolving_=false;pinConstraintTraceBudget_=0;
                return Deferred::No;
            };
            if(deferrable&&PinnedLimb::DifferentRows<StaticPoseHkx::Transform>(requested,count,measuredAtOnce)>measuredAtOnce)
                if(const auto how=defer();how!=Deferred::No)return how==Deferred::Staged;
            struct RowWitness {StaticPoseHkx::Transform root;float p{},r{};};
            // Memo is transaction-private, never a playback cache. For pure
            // Root trials all other track objects and the immutable source
            // must be identical. Final certification always measures anew.
            std::vector<std::vector<RowWitness>> memo(pureRoot?frameCount:0U);
            std::vector<std::uint32_t> failureWitness;
            unsigned actualSolves=0,memoHits=0,sameRows=0;
            const auto sameSample=[](const auto& a,const auto& b){
                return a.translation==b.translation&&a.rotation==b.rotation&&a.scale==b.scale;
            };
            const auto sameOtherTracks=[&](const PoseMotion& trial){
                if(!pureRoot||trial.SourceIdentity()!=priorMotion.SourceIdentity()||
                    trial.Keys().size()!=priorMotion.Keys().size())return false;
                for(std::size_t t=0;t<count;++t)
                    if(t!=rootTrack&&trial.Keys()[t]!=priorMotion.Keys()[t])return false;
                return true;
            };
            const auto checkRange=[&](const PoseMotion& trial,float fraction,bool fresh=false){
                RangeResult out{};
                *motion_=trial;
                pinPreviewCache_.reset();pinTimelineCache_.reset();pinShoulderFrames_.clear();
                constexpr std::size_t maxSamples=2'000'000;
                if(!rig||rig!=motionRoot_||!count||!frameCount||frameCount>maxSamples/count||
                    motion_->FrameCount()!=frameCount||!attachmentConstraints_.empty())return out;
                const bool memoAllowed=!fresh&&sameOtherTracks(trial);
                // F4e: frames that hold one pose need it measured once; the same samples give the same skeleton. A New Pose of 241
                // frames stood still for 0.6 to 3 seconds after every edit with a pinned foot.
                std::vector<StaticPoseHkx::Transform> row(count),measuredRow;float measuredP=0,measuredR=0;
                out.valid=true;
                std::vector<std::uint8_t> visited(frameCount);
                const auto measure=[&](std::uint32_t f){
                    if(f>=frameCount||visited[f])return true;
                    visited[f]=1;
                    if(actor.Get3D()!=rig){out.valid=false;out.failed=f;return false;}
                    float p=0,r=0;bool reused=false;
                    if(memoAllowed){
                        trial.Sample(trial.TimeAt(f),trialRow);
                        for(const auto& w:memo[f])if(sameSample(w.root,trialRow[rootTrack])){
                            p=w.p;r=w.r;reused=true;++memoHits;break;
                        }
                    }
                    if(!reused){
                        trial.Sample(trial.TimeAt(f),row);
                        if(PinnedLimb::SamePose(row,measuredRow)){p=measuredP;r=measuredR;reused=true;++sameRows;}
                    }
                    if(!reused){
                        motionTime_=motion_->TimeAt(f);RefreshMotionBase();
                        pinShoulderFrames_.clear();
                        pinConstraintSolving_=true;ApplyPostAnimation(&actor,false);pinConstraintSolving_=false;
                        ApplyPostAnimation(&actor,false);
                        const auto residual=MeasurePinTimelineResidual(actor);
                        p=residual.first;r=residual.second;++actualSolves;++out.measured;
                        measuredRow=row;measuredP=p;measuredR=r;
                        if(memoAllowed&&memo[f].size()<16U)
                            memo[f].push_back({trialRow[rootTrack],p,r});
                    }
                    ++out.checked;out.position=std::max(out.position,p);out.rotation=std::max(out.rotation,r);
                    if(!PoseRestJointPolicy::ValidPinTimelineRow(p,r)){
                        out.valid=false;out.failed=f;out.position=p;out.rotation=r;
                        if(std::find(failureWitness.begin(),failureWitness.end(),f)==failureWitness.end())
                            failureWitness.push_back(f);
                        return false;
                    }
                    return true;
                };
                // Probe known failing samples first. This avoids replaying
                // hundreds of good frames for every rejected search trial.
                if(!fresh){
                    const auto witnesses=failureWitness;
                    for(auto f:witnesses)if(!measure(f))break;
                }
                if(out.valid)for(std::uint32_t f=0;f<frameCount;++f)if(!measure(f))break;
                spdlog::info("CINEMA_MOTION pinKeyRange={} fraction={} checked={} frames={} failedFrame={} position={} rotationSq={} measured={} fresh={} authority=MEASURED_ALL_SAMPLES",
                    out.valid?"VALID":"REJECTED",fraction,out.checked,frameCount,out.failed,out.position,out.rotation,out.measured,fresh);
                return out;
            };
            auto result=checkRange(requested,1.0F);
            if(deferrable&&!result.valid)
                if(const auto how=defer();how!=Deferred::No)return how==Deferred::Staged;
            float fraction=1.0F;
            auto winner=requested;
            // If no protected curve supports the full request, retain the
            // prior certified fractional fallback. No unverified key enters
            // history. Existing keys and rotation/scale remain exact.
            if(!result.valid&&pureRoot){
                const auto baseline=checkRange(priorMotion,0.0F);
                if(baseline.valid){
                    float low=0.0F,high=1.0F;
                    auto winningEdit=edits.front();
                    for(unsigned probe=0;probe<6U;++probe){
                        const float alpha=(low+high)*0.5F;
                        auto e=edits.front();e.transform=original;
                        for(unsigned j=0;j<3U;++j)e.transform.translation[j]=
                            original.translation[j]+alpha*(desired.translation[j]-original.translation[j]);
                        auto trial=priorMotion;
                        if(!trial.SetKeys(frame,std::span<const PoseMotion::Edit>(&e,1U))){high=alpha;continue;}
                        const auto measured=checkRange(trial,alpha);
                        if(measured.valid){low=alpha;winner=std::move(trial);winningEdit=e;result=measured;}
                        else high=alpha;
                    }
                    if(low>0.0F){fraction=low;edits.front()=winningEdit;}
                    else result.valid=false;
                }
            }
            if(result.valid){
                // This is the authoritative gate; no memoized result is
                // sufficient for acceptance. Verify the actual winner again.
                // F4e: unless this very curve was measured just now, every frame of it and none from the memo.
                if(fraction!=1.0F||memoHits)result=checkRange(winner,fraction,true);
                if(pureRoot&&!RootKeyIsolation::Preserve(priorMotion,requested,winner,rootTrack))result.valid=false;
            }
            spdlog::info("CINEMA_MOTION pinRootCurve={} fraction={} supportKeys={} actualSolves={} memoHits={} sameRows={} finalMeasured={} endpoint={}",
                result.valid?"CERTIFIED":"REJECTED",fraction,0U,actualSolves,memoHits,sameRows,result.measured,
                fraction==1.0F?"FULL_REQUEST":"CLAMPED");
            restoreFlags();
            *motion_=winner;
            motionTime_=motion_->TimeAt(frame);
            pinPreviewCache_.reset();pinTimelineCache_.reset();pinShoulderFrames_.clear();
            RefreshMotionBase();ApplyPostAnimation(&actor);
            const auto [p,r]=MeasurePinTimelineResidual(actor);
            if(!result.valid||!PoseRestJointPolicy::ValidPinTimelineRow(p,r)){
                auto restore=rollback;restore.restorePinMembership=true;
                ApplyAuthoringState(restore);
                spdlog::warn("CINEMA_MOTION pinKeyRange=TRANSACTION_REJECTED frame={} originalKeys=RESTORED history=UNCHANGED",frame);
                Bump("PIN KEY REJECTED / PREVIOUS KEYS RESTORED");return false;
            }
            spdlog::info("CINEMA_MOTION pinKeyRange=COMMIT frame={} fraction={} checked={} maxPosition={} maxRotationSq={} elapsedMs={} scope=AUTHORED_CURVE",
                frame,fraction,result.checked,result.position,result.rotation,
                std::chrono::duration<float,std::milli>(std::chrono::steady_clock::now()-started).count());
        }
        if(captureRaw){
            const auto [p,r]=MeasurePinTimelineResidual(actor);
            spdlog::info("CINEMA_MOTION authoredKey={} frame={} tracks={} pins={} constraintPosition={} constraintRotationSq={} constraintValid={} authority=PRE_CONSTRAINT_FK",
                edits.empty()?"NOOP":"COMMITTED",frame,edits.size(),pinnedWorldTargets_.size(),p,r,
                PoseRestJointPolicy::ValidPinTimelineRow(p,r));
        }
        for(const auto& [name,before]:visibleBefore) {
            auto* bone=actor.Get3D()->GetObjectByName(RE::BSFixedString(name.c_str()));
            if(!bone) {
                spdlog::warn("CINEMA_MOTION mirrorBakeParity=UNMEASURED bone='{}'",name);
                continue;
            }
            float rot=0.0F;
            for(int i=0;i<3;++i)for(int j=0;j<3;++j)
                rot=std::max(rot,std::fabs(before.rotate.entry[i][j]-bone->world.rotate.entry[i][j]));
            spdlog::info("CINEMA_MOTION mirrorBakeParity=MEASURED bone='{}' positionDrift={:.6f} rotationMatrixDrift={:.6f} scaleDrift={:.6f}",
                name,(bone->world.translate-before.translate).Length(),rot,std::fabs(bone->world.scale-before.scale));
        }
        if (!edits.empty()) {
            SyncPlayheadKeySelection(false);
            ++motionRevision_;
            for (const auto& edit : edits)
                spdlog::info("CINEMA_MOTION key=TRACK_WRITTEN actor={:08X} frame={} track={} bone='{}' xyzScale=PRESERVED_WHERE_UNEDITED",
                    actor.GetFormID(),frame,edit.track,
                    motion_->TrackNames()[edit.track]);
        }
        spdlog::info("CINEMA_MOTION key={} actor={:08X} frame={} tracks={} unauthoredSkipped={} nativeSourceXYZ=KEPT",
            edits.empty() ? "NOOP_CLEARED" : "BAKED",
            actor.GetFormID(), frame, edits.size(),skippedUnauthored);
        return !edits.empty();
    }

    std::size_t ActorPoseRuntime::SelectedMotionTrack() const noexcept
    {
        if (!motion_) return 0;
        const auto& names = motion_->TrackNames();
        return static_cast<std::size_t>(std::find(names.begin(), names.end(), selectedBone_) - names.begin());
    }

    void ActorPoseRuntime::StageMotionCommand(PoseMotionCommand command, std::uint64_t value,
        std::uint32_t actor, std::uint64_t session) noexcept
    {
        if(ProviderRoleRestorePending(actor))return;
        if(GroupLoadInputGate::Blocked())return;
        if(AnimationPlayerRuntime::GetSingleton().NativeSwitchPreservesTimeline())return;
        const std::scoped_lock lock(motionIntentMutex_);
        if(GroupLoadInputGate::Blocked())return;
        if (motionIntentCount_ > 0 && command == PoseMotionCommand::Seek) {
            auto& last = motionIntents_[motionIntentCount_ - 1];
            if (last.command == command && last.actor == actor && last.session == session) {
                last.value = value;
                return;
            }
        }
        if (motionIntentCount_ < motionIntents_.size())
            motionIntents_[motionIntentCount_++] = {command, value, actor, session};
    }

    void ActorPoseRuntime::DrainMotionCommands()
    {
        decltype(motionIntents_) staged;
        std::size_t count = 0;
        {
            const std::scoped_lock lock(motionIntentMutex_);
            count = motionIntentCount_;
            std::copy_n(motionIntents_.begin(), count, staged.begin());
            motionIntentCount_ = 0;
        }
        // Only the game thread owns the displayed sample. Never publish preview keys to history.
        static thread_local LiveMove19::Input shown{};
        auto request=LiveMove19::take(actorFormId_,motionSession_);
        const bool wasShown=shown.actor && shown.actor==actorFormId_ && shown.session==motionSession_;
        if(wasShown && (request.actor||count||!editorOpen_||motionPlaying_||&GetSingleton()!=this)){
            shown={};LiveMove19::preview={};
            if(motion_ && editorOpen_ && !motionPlaying_) {
                RefreshMotionBase();
                if(auto* target=ResolveMuse()) ApplyPostAnimation(target);
            }
        }
        for (std::size_t index = 0; index < count; ++index) {
            const auto& intent = staged[index];
            if (intent.actor == actorFormId_ && intent.session == motionSession_)
                HandleMotionCommand(intent.command, intent.value);
        }
        // Only the selected context consumes the annotation mailbox.
        if(&GetSingleton()!=this)return;
        namespace A=AnnotationUI;
        const auto authority=[&]{return A::Authority{reinterpret_cast<std::uintptr_t>(this),actorFormId_,motionSession_,motionRevision_};};
        const auto editable=[&]{
            return &GetSingleton()==this && editorOpen_ && motion_ && motion_->HasEditableTimeline() &&
                !motionPlaying_ && !gizmoDragging_ && !historyTransactionActive_ &&
                !HasReferenceCommit() && !NativePoseLibraryWriteBusy() && !GroupLoadInputGate::Blocked() &&
                !ProviderRoleRestorePending(actorFormId_) &&
                !AnimationPlayerRuntime::GetSingleton().NativeSwitchPreservesTimeline() &&
                !motionPendingFrame_ && poseByBone_.empty() && breastControlPose_.empty() &&
                semanticControlsByBone_.empty() && attachmentConstraints_.empty() &&
                motionBinding_.parents.size()>0 && motionBinding_.parents.size()<=motion_->TrackNames().size();
        };
        if(!editable()){A::bridge.Publish({}, {}, 0);return;}
        if(request.delta && !selectedMotionKeys_.empty() && !count){
            if(auto* target=ResolveMuse();target && target->Get3D()==motionRoot_){
                PoseMotion trial=*motion_;
                auto selection=selectedMotionKeys_;
                std::string why;
                if(PoseKeyGroup::Move(trial,selection,request.delta,&why,true)){
                    if(motionNativeGraphBase_){
                        const auto& prior=motion_->Keys();
                        const auto& src=trial.SourceClip();
                        auto keys=trial.Keys();
                        const auto n=keys.size();
                        std::size_t rebasedTracks=0,rebasedKeys=0;std::vector<std::pair<std::size_t,std::size_t>> scaleReadback;
                        if(src.trackCount==n&&prior.size()==n&&
                            src.samples.size()==static_cast<std::size_t>(trial.FrameCount())*n){
                            for(std::size_t t=0;t<n;++t){
                                if(keys[t]==prior[t]||!keys[t]||!prior[t])continue;
                                // Record provenance from the pre-transaction snapshot,
                                // never infer ownership from the already-retimed key.
                                bool inherited=true;
                                for(const auto& key:*prior[t]){
                                    if(key.frame>=trial.FrameCount()){inherited=false;break;}
                                    const auto& raw=src.samples[static_cast<std::size_t>(key.frame)*n+t];
                                    for(std::size_t a=0;a<3;++a)
                                        if(key.transform.scale[a]!=raw.scale[a]){inherited=false;break;}
                                    if(!inherited)break;
                                }
                                if(!inherited)continue;
                                if(std::any_of(keys[t]->begin(),keys[t]->end(),[&](const auto& k){
                                    return k.frame>=trial.FrameCount();}))continue;
                                auto row=std::make_shared<PoseMotion::Track>(*keys[t]);
                                std::size_t corrected=0;
                                for(auto& key:*row){
                                    const auto& raw=src.samples[static_cast<std::size_t>(key.frame)*n+t];
                                    bool differs=false;
                                    for(std::size_t a=0;a<3;++a){
                                        differs|=key.transform.scale[a]!=raw.scale[a];
                                        key.transform.scale[a]=raw.scale[a];
                                    }
                                    if(differs){++corrected;if(scaleReadback.size()<48)scaleReadback.emplace_back(t,static_cast<std::size_t>(key.frame));}
                                }
                                if(corrected){keys[t]=std::move(row);++rebasedTracks;rebasedKeys+=corrected;}
                            }
                        }
                        if(rebasedKeys){
                            trial.RestoreKeys(std::move(keys));
                        }
                    }
                    auto projected=motionFrame_;
                    trial.Sample(motionTime_,projected);
                    bool safe=true;
                    if(motionNativeGraphBase_){
                        auto raw=projected;trial.SampleSource(motionTime_,raw);
                        for(std::size_t t=0;t<projected.size();++t){
                            if(PoseMotion::Equivalent(raw[t],projected[t]))continue;
                            NativeMotionKeyMath::Delta check{};
                            if(!NativeMotionKeyMath::Extract(raw[t],projected[t],check)){safe=false;break;}
                        }
                    }
                    if(safe){
                        auto original=std::move(*motion_);
                        struct ResetTrial{PoseMotion& live;PoseMotion& original;~ResetTrial(){live=std::move(original);}} reset{*motion_,original};
                        *motion_=std::move(trial);
                        shown=request;
                        const auto& ids=motion_->EditedTracks();
                        LiveMove19::preview={this,motionSession_,motionRevision_,std::vector<std::size_t>(ids.begin(),ids.end())};
                        RefreshMotionBase();
                        ApplyPostAnimation(target);
                        PublishWorldPresentation(target);
                        spdlog::info("CINEMA_MOTION liveMove delta={} frame={}",request.delta,motion_->NearestFrame(motionTime_));
                    }
                }
            }
        }
        const auto nativeCount=static_cast<std::uint32_t>(motionBinding_.parents.size());
        try {
            // F4: the events that an export with a preset added to its file. Here they can be moved; the next export takes them along.
            if(auto wanted=ExportPresets::TakePlaced(actorFormId_,motionSession_)){
                auto* actor=ResolveMuse();
                auto events=motion_->AnnotationEvents();
                const bool own=actor&&actor->GetFormID()==actorFormId_&&actor->Get3D()==motionRoot_&&BindMuse(false)&&editable()&&
                    (!motionNativeGraphBase_||AnimationPlayerRuntime::GetSingleton().AnnotationGraphLeaseCurrent(actor,motionSession_));
                bool done=false;
                const bool renamed=own&&ExportPresets::RenameEvents(events,wanted->renamed);
                if(own&&(ExportPresets::AddEvents(events,wanted->events,motion_->Duration())||renamed)){
                    auto before=CaptureAuthoringState();
                    auto next=*motion_;
                    if(next.ReplaceAnnotations(events,motionNativeGraphBase_)&&(!motionNativeGraphBase_||PrepareNativeAnnotationCommit())){
                        motion_=std::move(next);++motionRevision_;RecordHistory(std::move(before),"PRESET EVENTS");Touch();done=true;
                    }
                }
                spdlog::info("CINEMA_EXPORT_PRESET timeline={} actor={:08X} wanted={} renamed={} events={}",
                    done?"EVENTS_ADDED":own?"NO_CHANGE":"NOT_EDITABLE",actorFormId_,wanted->events.size(),wanted->renamed.size(),
                    motion_->AnnotationEvents().size());
            }
            auto work=A::bridge.Take(authority(),motion_->SourceIdentity(),nativeCount);
            if(work){
                const auto emit=[&](std::string_view phase,std::string_view reason){
                    const auto actual=authority();const auto& i=work->intent;const auto& a=work->view->authority;
                    const auto source=motion_?motion_->SourceIdentity():nullptr;
                    AnnotationTransactionEvidence::Emit(phase,reason,a.owner,a.actor,a.session,a.revision,i.serial,
                        static_cast<unsigned>(i.op),i.frame,i.index,i.text,work->view->source.get(),source.get(),
                        actual.owner,actual.actor,actual.session,actual.revision,undoHistory_.size(),redoHistory_.size());
                };
                auto* actor=ResolveMuse();
                if(!actor||actor->GetFormID()!=actorFormId_||actor->Get3D()!=motionRoot_||
                    !BindMuse(false)||!editable()||
                    (motionNativeGraphBase_&&!AnimationPlayerRuntime::GetSingleton().AnnotationGraphLeaseCurrent(actor,motionSession_))||
                    authority()!=work->view->authority||
                    motion_->SourceIdentity()!=work->view->source||
                    motionBinding_.parents.size()!=work->view->nativeTracks){
                    emit("REJECTED","STALE_ACTOR_OR_TIMELINE");Bump("ANNOTATION / STALE ACTOR OR TIMELINE");
                }else{
                    std::vector<Annotations::Event> events;
                    if(!A::EditEvents(*work->view,work->intent,events)){emit("REJECTED","INVALID_EDIT");Bump("ANNOTATION / INVALID EDIT");}
                    else if(!Annotations::SameEvents(events,motion_->AnnotationEvents())){
                        auto before=CaptureAuthoringState();
                        auto next=*motion_;
                        if(next.ReplaceAnnotations(events,motionNativeGraphBase_)&&
                            (!motionNativeGraphBase_||PrepareNativeAnnotationCommit())&&
                            authority()==work->view->authority&&motion_->SourceIdentity()==work->view->source&&
                            (!motionNativeGraphBase_||AnimationPlayerRuntime::GetSingleton().AnnotationGraphLeaseCurrent(actor,motionSession_))){
                            motion_=std::move(next);
                            ++motionRevision_;
                            RecordHistory(std::move(before),"ANNOTATION");
                            emit("COMMITTED","OWNER_COMMIT");Bump("ANNOTATION / COMMITTED");
                        }else {emit("REJECTED","COMMIT_GUARD");Bump("ANNOTATION / REJECTED");}
                    }else emit("NO_CHANGE","IDENTICAL_EVENTS");
                }
            }
            if(editable()){
                auto* actor=ResolveMuse();
                if(actor&&actor->GetFormID()==actorFormId_&&actor->Get3D()==motionRoot_)
                    A::bridge.Publish(authority(),motion_->SourceIdentity(),static_cast<std::uint32_t>(motionBinding_.parents.size()),
                        !motionNativeGraphBase_||AnimationPlayerRuntime::GetSingleton().AnnotationGraphLeaseCurrent(actor,motionSession_));
                else A::bridge.Publish({}, {}, 0);
            }else A::bridge.Publish({}, {}, 0);
        }catch(const std::exception& e){
            A::bridge.Publish({}, {}, 0);
            spdlog::warn("CINEMA_ANNOTATION rejected error={}",e.what());
        }
    }

    void ActorPoseRuntime::HandleMotionCommand(PoseMotionCommand command, std::uint64_t value) noexcept
    {
        if(ProviderRoleRestorePending(actorFormId_)){Bump("RESTORING ROLE / WAIT FOR DRAFT");return;}
        if(GroupLoadInputGate::Blocked())return;
        if(HasReferenceCommit())CancelReferenceCommit("TIMELINE COMMAND");
        if(!GroupDraftAllowsTimelineChange()&&(command==PoseMotionCommand::TimelineExtend||
            command==PoseMotionCommand::TimelineShrink||command==PoseMotionCommand::TimelineSetFrames)){
            if(!motion_||!editorOpen_)return;
            const auto frames=motion_->FrameCount();
            const auto step=std::max(1U,static_cast<std::uint32_t>(std::lround((frames-1)/motion_->Duration())));
            const auto target=command==PoseMotionCommand::TimelineSetFrames?
                static_cast<std::uint32_t>(std::min<std::uint64_t>(value,StaticPoseHkx::kMaxFrames+1ULL)):
                (command==PoseMotionCommand::TimelineExtend?frames+step:(frames>step+1?frames-step:2U));
            (void)ResizeGroupDraftTimeline(target);return;
        }
        if (!editorOpen_ || !BindMuse(false) || !motion_ || gizmoDragging_ || historyTransactionActive_) return;
        auto* actor = ResolveMuse();
        if (!actor || actor->Get3D() != motionRoot_) return;
        try {
            const auto summaryScope=LimbKeyScope(*motion_,MotionHelperScope(true),
                GameAnimation(motionNativeGraphBase_,baseMode_,actorFormId_)); // F3l R22
            const auto objectMembers=[&](std::size_t track,std::uint32_t first,std::uint32_t last){
                if(track==0xFFFFU&&summaryScope.empty())return std::vector<PoseKeyGroup::Address>{};
                return PoseKeyGroup::ObjectAddresses(*motion_,track,first,last,summaryScope);
            };
            const auto resizeObject=[&](std::size_t track,std::uint32_t first,std::uint32_t last,
                std::uint32_t a,std::uint32_t b,std::string* reason){
                if(track==0xFFFFU&&summaryScope.empty())return PoseKeyGroup::Reject(reason,"NO BOUND SELECTED HELPERS");
                return PoseKeyGroup::ResizeObject(*motion_,selectedMotionKeys_,track,first,last,a,b,reason,summaryScope);
            };
            // One marquee is delivered as Clear (unless Shift held), then a
            // bounded sequence of SelectRow calls. Each input is validated
            // against the current bound actor/session and current HKX track.
            if(command == PoseMotionCommand::ReleaseAllPins){
                std::vector<std::string> names(pinnedBones_.begin(),pinnedBones_.end());
                std::sort(names.begin(),names.end());
                std::string reason;
                if(!ReleaseAuthoringPins(*actor,names,reason)){
                    Bump("PIN RELEASE FAILED / "+reason);return;
                }
                PublishWorldPresentation(actor);++motionRevision_;Touch();
                Bump("ALL PINS RELEASED / VISUAL KEYS PRESERVED");return;
            }
            if(command == PoseMotionCommand::ToggleAutoKey) {
                if (!motionAutoKey_ && motionPendingFrame_) {
                    Bump("MANUAL EDIT PENDING / SET KEY OR UNDO BEFORE SWITCH");
                    return;
                }
                motionAutoKey_=!motionAutoKey_;
                Bump(motionAutoKey_?"AUTO KEY ON":"MANUAL KEY ON / SET KEY REQUIRED");
                ++motionRevision_;
                Touch();
                spdlog::info("CINEMA_MOTION keyMode={} actor={:08X}",motionAutoKey_?"AUTO":"MANUAL",actorFormId_);
                return;
            }
            if(command==PoseMotionCommand::KeyGroupSelectObject){
                const auto track=static_cast<std::uint16_t>(value>>48);
                const auto first=static_cast<std::uint16_t>(value>>32);
                const auto last=static_cast<std::uint16_t>(value>>16);
                const bool additive=(value&1U)!=0;
                const bool preserve=(value&2U)!=0;
                const auto members=objectMembers(track,first,last);
                if(members.empty())return;
                auto candidate=selectedMotionKeys_;PoseKeyGroup::Unique(candidate);
                const bool already=std::all_of(members.begin(),members.end(),[&](auto a){
                    return std::binary_search(candidate.begin(),candidate.end(),a);});
                if(!additive&&!(preserve&&already))candidate.clear();
                PoseKeyGroup::Select(candidate,members,PoseKeyGroup::SelectMode::Add);
                PoseKeyGroup::CloseSelection(*motion_,candidate);
                if(candidate.size()>4096U){Bump("KEY SELECTION TOO LARGE / MAX 4096");return;}
                motionSelectionFollowsPlayhead_=false;
                selectedMotionKeys_=std::move(candidate);
                ++motionRevision_;Touch();
                spdlog::info("CINEMA_MOTION objectSelect=COMMITTED track={} span={}:{} members={} selection={}",
                    track,first,last,members.size(),selectedMotionKeys_.size());
                Bump(std::format("KEYS SELECTED {}",selectedMotionKeys_.size()));return;
            }
            if(command == PoseMotionCommand::KeyGroupSelectSingle) {
                const auto requestedTrack=static_cast<std::uint32_t>(value>>32U);
                const auto frame=static_cast<std::uint32_t>(value);
                std::optional<PoseKeyGroup::Address> picked;
                if(requestedTrack==0xFFFFFFFFU) {
                    auto hits=PoseKeyGroup::PlayheadSelection(*motion_,summaryScope,frame);
                    auto candidate=selectedMotionKeys_;
                    PoseKeyGroup::Select(candidate,hits,PoseKeyGroup::SelectMode::Add);
                    PoseKeyGroup::CloseSelection(*motion_,candidate);
                    if(candidate.size()>4096U){Bump("KEY SELECTION TOO LARGE / MAX 4096");return;}
                    motionSelectionFollowsPlayhead_=false;
                selectedMotionKeys_=std::move(candidate);
                    ++motionRevision_;Touch();
                    Bump(std::format("KEYS SELECTED {}",selectedMotionKeys_.size()));return;
                } else {
                    const PoseKeyGroup::Address address{requestedTrack,frame};
                    if(PoseKeyGroup::Exists(*motion_,address))picked=address;
                }
                if(!picked)return;
                auto candidate=selectedMotionKeys_;
                PoseKeyGroup::Select(candidate,std::vector<PoseKeyGroup::Address>{*picked},
                    PoseKeyGroup::SelectMode::Add);
                PoseKeyGroup::CloseSelection(*motion_,candidate);
                if(candidate.size()>4096U){Bump("KEY SELECTION TOO LARGE / MAX 4096");return;}
                motionSelectionFollowsPlayhead_=false;
                selectedMotionKeys_=std::move(candidate);
                ++motionRevision_;
                Touch();
                spdlog::info("CINEMA_MOTION keyGroup=SINGLE_CLICK actor={:08X} track={} frame={} selected={} editSession={}",
                    actorFormId_,picked->track,picked->frame,
                    selectedMotionKeys_.size(),motionSession_);
                return;
            }
            if(command == PoseMotionCommand::KeyGroupClear) {
                motionSelectionFollowsPlayhead_=false;
                selectedMotionKeys_.clear();
                ++motionRevision_;
                Touch();
                return;
            }
            if(command == PoseMotionCommand::KeyGroupSelectRow ||
               command == PoseMotionCommand::KeyGroupSelectAll) {
                const auto first=static_cast<std::uint32_t>((value>>16)&0xFFFFU);
                const auto last=static_cast<std::uint32_t>(value&0xFFFFU);
                std::vector<PoseKeyGroup::Address> hits;
                if(command == PoseMotionCommand::KeyGroupSelectAll) {
                    for(auto track:summaryScope) {
                        const std::array<std::size_t,1> only{track};
                        const auto row=PoseKeyGroup::BoxObjects(*motion_,only,first,last);
                        if(hits.size()+row.size()>4096U) {
                            Bump("KEY SELECTION TOO LARGE / MAX 4096");
                            return;
                        }
                        hits.insert(hits.end(),row.begin(),row.end());
                    }
                } else {
                    const std::size_t track=(value>>32)&0xFFFFU;
                    const std::array<std::size_t,1> only{track};
                    hits=PoseKeyGroup::BoxObjects(*motion_,only,first,last);
                }
                auto candidate=selectedMotionKeys_;
                PoseKeyGroup::Select(candidate,hits,PoseKeyGroup::SelectMode::Add);
                PoseKeyGroup::CloseSelection(*motion_,candidate);
                if(candidate.size()>4096U){Bump("KEY SELECTION TOO LARGE / MAX 4096");return;}
                motionSelectionFollowsPlayhead_=false;
                selectedMotionKeys_=std::move(candidate);
                spdlog::info("CINEMA_MOTION keyGroup=BOX_SELECT actor={:08X} command={} first={} last={} hits={} selectedBeforeLimit={} editSession={}",actorFormId_,static_cast<unsigned>(command),first,last,hits.size(),selectedMotionKeys_.size(),motionSession_);
                ++motionRevision_;
                Touch();
                Bump(std::format("KEYS SELECTED {}",selectedMotionKeys_.size()));
                return;
            }
            if(command==PoseMotionCommand::ClearHelpers){
                selectedHelpers_.clear();selectedBone_.clear();
                selectedCatalogIndex_=static_cast<std::size_t>(-1);
                SyncPlayheadKeySelection();
                ++motionRevision_;Touch();Bump("POSE HELPERS CLEARED");return;
            }
            if(command==PoseMotionCommand::SelectHelperChildren){
                auto* root=actor->Get3D();
                if(!root||selectedBone_.empty())return;
                auto roots=selectedHelpers_;roots.insert(selectedBone_);
                if(PoseHelperSelectionPolicy::IsRootName(selectedBone_)){
                    Bump("ROOT ALREADY SELECTS ALL KEY TRACKS");return;
                }
                for(const auto& item:catalog_){
                    auto* node=root->GetObjectByName(RE::BSFixedString(item.name.c_str()));
                    for(auto* p=node;p;p=p->parent){
                        if(p->name.c_str()&&roots.contains(p->name.c_str())){
                            selectedHelpers_.insert(item.name);break;
                        }
                    }
                }
                SyncPlayheadKeySelection();
                ++motionRevision_;Touch();
                Bump(std::format("HELPERS SELECTED {}",selectedHelpers_.size()));return;
            }
            // DCC parity: transport "Remove key at time" deletes exactly the
            // keys highlighted in the Dope Sheet (an explicit selection, or the
            // playhead selection of the current helper scope). The legacy
            // active-helper removal remains only when nothing is highlighted.
            const bool removeHighlighted=command==PoseMotionCommand::RemoveKey&&!selectedMotionKeys_.empty();
            if(removeHighlighted)
                spdlog::info("CINEMA_MOTION removeKey=ROUTED_TO_SELECTION actor={:08X} selected={} followsPlayhead={} frame={}",
                    actorFormId_,selectedMotionKeys_.size(),motionSelectionFollowsPlayhead_?1:0,motion_->NearestFrame(motionTime_));
            const bool keyGroupCommand = removeHighlighted||(command>=PoseMotionCommand::KeyGroupMoveBack &&
                command<=PoseMotionCommand::KeyGroupDelete)||command==PoseMotionCommand::KeyGroupDrag||
                (command>=PoseMotionCommand::KeyGroupDuplicate&&command<=PoseMotionCommand::KeyGroupObjectDuplicate)||
                command==PoseMotionCommand::TimelineSetFrames;
            if(keyGroupCommand) {
                PoseKeyGroup::CloseSelection(*motion_,selectedMotionKeys_);
                std::string rejection;
                const auto requestedCount=selectedMotionKeys_.size();
                const auto name=[&]() -> const char* {
                    switch(command) {
                    case PoseMotionCommand::KeyGroupMoveBack:
                    case PoseMotionCommand::KeyGroupMoveForward:
                    case PoseMotionCommand::KeyGroupDrag:return "MOVE";
                    case PoseMotionCommand::KeyGroupStretch:return "STRETCH";
                    case PoseMotionCommand::KeyGroupCompress:return "COMPRESS";
                    case PoseMotionCommand::KeyGroupCopy:return "COPY";
                    case PoseMotionCommand::KeyGroupPaste:return "PASTE";
                    case PoseMotionCommand::RemoveKey:
                    case PoseMotionCommand::KeyGroupDelete:return "DELETE";
                    case PoseMotionCommand::KeyGroupDuplicate:case PoseMotionCommand::KeyGroupDuplicateDrag:return "DUPLICATE";
                    case PoseMotionCommand::KeyGroupPasteMirrored:return "PASTE MIRRORED";
                    case PoseMotionCommand::KeyGroupHoldDrag:return "HOLD RANGE";
                    case PoseMotionCommand::KeyGroupRetimeSpan:return "RETIME SELECTION";
                    case PoseMotionCommand::KeyGroupObjectMove:return "MOVE";
                    case PoseMotionCommand::KeyGroupObjectDuplicate:return "DUPLICATE";
                    case PoseMotionCommand::KeyGroupDurationMove:return "MOVE DURATION";
                    case PoseMotionCommand::KeyGroupDurationLeft:
                    case PoseMotionCommand::KeyGroupDurationRight:
                    case PoseMotionCommand::KeyGroupObjectResizeLeft:
                    case PoseMotionCommand::KeyGroupObjectResizeRight:return "RESIZE DURATION";
                    case PoseMotionCommand::KeyGroupRipple:return "RIPPLE";
                    case PoseMotionCommand::KeyGroupOverwriteRange:return "OVERWRITE RANGE";
                    case PoseMotionCommand::KeyGroupHold:return "HOLD RANGE";
                    case PoseMotionCommand::TimelineExtend:case PoseMotionCommand::TimelineShrink:case PoseMotionCommand::TimelineSetFrames:return "DURATION";
                    case PoseMotionCommand::KeyGroupLinear:case PoseMotionCommand::KeyGroupSmooth:
                    case PoseMotionCommand::KeyGroupConstant:return "INTERPOLATION";
                    default:return "KEY GROUP";
                    }
                }();
                if(command == PoseMotionCommand::KeyGroupCopy) {
                    if(motionPlaying_||motionPendingFrame_||!poseByBone_.empty()||
                       !semanticControlsByBone_.empty()||!breastControlPose_.empty()){
                        Bump("PAUSE AND SET KEY BEFORE COPY");return;
                    }
                    const auto frame=motion_->NearestFrame(motionTime_);
                    const auto helpers=MotionHelperScope(false);
                    PoseKeyGroup::Clipboard copy;
                    SyncPlayheadKeySelection(false);
                    const bool contactPointCopy=value!=2&&motionSelectionFollowsPlayhead_&&!helpers.empty()&&
                        std::all_of(helpers.begin(),helpers.end(),[&](auto t){
                            return t<motion_->TrackNames().size()&&PoseKeyGroup::IsContactBone(motion_->TrackNames()[t]);});
                    if(contactPointCopy){
                        copy=PoseKeyGroup::CopyExactPointsAtFrame(*motion_,helpers,frame);
                        if(copy.Empty())copy=PoseKeyGroup::Copy(*motion_,selectedMotionKeys_); // F3l R22: only its limb has a key here
                    }else if(value==2)
                        copy=PoseKeyGroup::CopyPose(*motion_,helpers,frame);
                    else
                        copy=PoseKeyGroup::Copy(*motion_,selectedMotionKeys_);
                    if(copy.Empty()){
                        // Do not allow a failed copy to paste an unrelated old clip.
                        motionKeyClipboard_={};motionClipboardWorld_.clear();motionClipboardWorldSession_=0;
                        Bump("NO SELECTED KEYFRAME / SELECT HELPERS AT A KEY OR BOX KEYS");return;
                    }
                    motionClipboardWorld_.clear();motionClipboardWorldSession_=0;
                    const bool pointAtCursor=(contactPointCopy||value==2||
                        std::all_of(selectedMotionKeys_.begin(),selectedMotionKeys_.end(),
                            [&](const auto& a){return a.frame==frame;}))&&
                        std::all_of(copy.keys.begin(),copy.keys.end(),[](const auto& k){return k.offset==0;});
                    const auto nativeContactClock=motionNativeGraphBase_?ReadNativePinBakeClock(actorFormId_):std::nullopt;
                    const bool nativeContactReady=!motionNativeGraphBase_||
                        (contactPointCopy && GroupDraftActive() && !motionPlaying_ && !motionPendingFrame_ &&
                         nativeContactClock && nativeContactClock->completed &&
                         std::abs(nativeContactClock->completedTime-motionTime_)<=1.e-5F &&
                         std::abs(motion_->TimeAt(frame)-motionTime_)<=1.e-5F &&
                         AnimationPlayerRuntime::GetSingleton().GroupNativeGraphValid(actorFormId_));
                    if(pointAtCursor&&nativeContactReady&&actor->Get3D()){
                        ApplyPostAnimation(actor);
                        auto* root=actor->Get3D();
                        for(const auto& key:copy.keys)
                            if(auto* node=root->GetObjectByName(RE::BSFixedString(key.bone.c_str())))
                                motionClipboardWorld_.emplace(key.bone,node->world);
                        motionClipboardWorldSession_=motionSession_;
                        spdlog::info("CINEMA_MOTION clipboardVisual=CAPTURED frame={} worldTargets={} copiedKeys={}",
                            frame,motionClipboardWorld_.size(),copy.keys.size());
                    }
                    motionKeyClipboard_=std::move(copy);
                    const auto type=motionKeyClipboard_.sampledPose?"POSE":"KEYS";
                    Bump(std::format("{} COPIED / {} KEYS",type,motionKeyClipboard_.keys.size()));
                    spdlog::info("CINEMA_MOTION clipboard={} frame={} keys={} helperTracks={} mode={} exactKeys={}",
                        type,frame,motionKeyClipboard_.keys.size(),helpers.size(),value,!motionKeyClipboard_.sampledPose);
                    for(const auto& key:motionKeyClipboard_.keys)
                        spdlog::debug("CINEMA_MOTION clipboardTrack bone='{}' offset={} interpolation={} xyz=({:.6f},{:.6f},{:.6f}) quat=({:.6f},{:.6f},{:.6f},{:.6f}) scale=({:.6f},{:.6f},{:.6f})",
                            key.bone,key.offset,static_cast<unsigned>(key.interpolation),
                            key.value.translation[0],key.value.translation[1],key.value.translation[2],
                            key.value.rotation[0],key.value.rotation[1],key.value.rotation[2],key.value.rotation[3],
                            key.value.scale[0],key.value.scale[1],key.value.scale[2]);
                    return;
                }
                if(motionPlaying_ || motionPendingFrame_ || !poseByBone_.empty() ||
                   !semanticControlsByBone_.empty() || !breastControlPose_.empty()) {
                    Bump(motionPlaying_?"PAUSE BEFORE KEY GROUP OPERATION":"FINISH CURRENT BONE EDIT BEFORE KEY GROUP OPERATION");
                    spdlog::warn("CINEMA_MOTION keyGroup=BLOCKED actor={:08X} op={} playing={} pendingFrame={} overlayBones={} reason='{}'",
                        actorFormId_,name,motionPlaying_?1:0,motionPendingFrame_?1:0,
                        poseByBone_.size()+semanticControlsByBone_.size()+breastControlPose_.size(),
                        motionPlaying_?"PLAYING":"PENDING_BONE_EDIT");
                    return;
                }
                auto before=CaptureAuthoringState();
                auto originalSelection=selectedMotionKeys_;
                bool changed=false;
                std::string deleteDetail;
                const bool visualContactPaste=command==PoseMotionCommand::KeyGroupPaste&&
                    value!=1&&PoseKeyGroup::IsContactPointClipboard(motionKeyClipboard_);
                switch(command) {
                case PoseMotionCommand::KeyGroupLinear:
                case PoseMotionCommand::KeyGroupSmooth:
                case PoseMotionCommand::KeyGroupConstant:
                    changed=PoseKeyGroup::SetInterpolation(*motion_,selectedMotionKeys_,
                        command==PoseMotionCommand::KeyGroupLinear?PoseMotion::Interpolation::Linear:
                        command==PoseMotionCommand::KeyGroupSmooth?PoseMotion::Interpolation::Smooth:
                        PoseMotion::Interpolation::Constant,&rejection);break;
                case PoseMotionCommand::KeyGroupHold:
                    changed=PoseKeyGroup::HoldSelectedObjects(*motion_,selectedMotionKeys_,
                        motion_->NearestFrame(motionTime_),&rejection);break;
                case PoseMotionCommand::KeyGroupDuplicate: {
                    const auto clipboard=PoseKeyGroup::Copy(*motion_,selectedMotionKeys_);
                    changed=PoseKeyGroup::Paste(*motion_,clipboard,motion_->NearestFrame(motionTime_),
                        selectedMotionKeys_,true,&rejection);break;
                }
                case PoseMotionCommand::KeyGroupRipple:
                case PoseMotionCommand::KeyGroupOverwriteRange:
                    changed=PoseKeyGroup::PasteRange(*motion_,motionKeyClipboard_,motion_->NearestFrame(motionTime_),
                        selectedMotionKeys_,command==PoseMotionCommand::KeyGroupRipple?
                        PoseKeyGroup::PastePolicy::Ripple:PoseKeyGroup::PastePolicy::OverwriteRange,&rejection);break;
                case PoseMotionCommand::TimelineExtend:
                case PoseMotionCommand::TimelineShrink:
                case PoseMotionCommand::TimelineSetFrames: {
                    const auto frames=motion_->FrameCount();
                    const auto step=std::max(1U,static_cast<std::uint32_t>(std::lround((frames-1)/motion_->Duration())));
                    const auto target=command==PoseMotionCommand::TimelineSetFrames?
                        static_cast<std::uint32_t>(std::min<std::uint64_t>(value,StaticPoseHkx::kMaxFrames+1ULL)):
                        (command==PoseMotionCommand::TimelineExtend?frames+step:(frames>step+1?frames-step:2U));
                    changed=motion_->ResizeTimeline(target);
                    // F3l R10: say which of the two it was.
                    const bool keysInWay=!changed&&target<frames&&std::any_of(motion_->Keys().begin(),motion_->Keys().end(),
                        [&](const auto& track){return track&&!track->empty()&&track->back().frame>=target;});
                    if(!changed)rejection=target==frames?"UNCHANGED":keysInWay?"NOT CHANGED / KEYS LIE AFTER THE NEW END":
                        "NOT CHANGED / LIMIT REACHED OR ANNOTATIONS LIE AFTER THE NEW END";
                    spdlog::info("CINEMA_MOTION timelineResize={} previousFrames={} requestedFrames={} duration={}",
                        changed?"PASS":"REJECTED",frames,target,motion_->Duration());
                    break;
                }
                case PoseMotionCommand::KeyGroupPasteMirrored: {
                    const auto& names=motion_->TrackNames();
                    auto mirrored=motionKeyClipboard_;
                    if(mirrored.Empty()){rejection="COPY FIRST";break;}
                    bool valid=!motionNativeGraphBase_;
                    if(!valid){rejection="MIRRORED PASTE REQUIRES REFERENCE-BOUND CLIP";break;}
                    std::size_t reflected=0,preserved=0,failed=0;
                    for(auto& key:mirrored.keys){
                        const auto a=std::find(names.begin(),names.end(),key.bone);
                        const auto index=static_cast<std::size_t>(a-names.begin());
                        const auto route=PoseKeyGroup::ClipboardMirrorRoute(names,index);
                        StaticPoseHkx::Transform output{};
                        bool ok=route.has_value();
                        if(ok&&route->preserve){output=key.value;++preserved;}
                        else if(ok&&PoseKeyGroup::MirrorStem(key.bone)=="npc root"){
                            output=PoseKeyGroup::MirrorRootKey(key.value);ok=StaticPoseHkx::ValidTransform(output);
                            if(ok)++reflected;
                        }else if(ok){
                            // Legacy mirrored key math has no parent-scale
                            // context. Preserve the source rather than applying
                            // incorrect local-space translation to this clip.
                            const auto& witness=motion_->SourceClip().samples;
                            ok=!PoseScaleProjection::Needs(witness)&&MirrorPoseClipKey(*actor,motionBinding_,names,index,route->track,
                                motionRigRestLocal_,key.value,output);
                            if(ok)++reflected;
                        }
                        if(!ok){
                            if(!failed)rejection="MIRROR RIG/PAIR UNSUPPORTED / "+key.bone;
                            ++failed;valid=false;
                            spdlog::warn("CINEMA_MOTION clipboardMirrorTrack=REJECTED bone='{}' offset={} target='{}'",
                                key.bone,key.offset,route?names[route->track]:"UNRESOLVED");
                            continue;
                        }
                        key.bone=names[route->track];key.value=output;
                    }
                    spdlog::info("CINEMA_MOTION clipboardMirror={} reflected={} nativeControlsPreserved={} failed={} sourceKeys={}",
                        valid?"VALIDATED":"REJECTED",reflected,preserved,failed,mirrored.keys.size());
                    if(valid)changed=PoseKeyGroup::PasteOverwriteObjects(*motion_,mirrored,motion_->NearestFrame(motionTime_),
                        selectedMotionKeys_,&rejection);
                    break;
                }
                case PoseMotionCommand::KeyGroupObjectMove:
                case PoseMotionCommand::KeyGroupObjectDuplicate: {
                    const auto track=static_cast<std::uint16_t>(value>>48);
                    const auto first=static_cast<std::uint16_t>(value>>32);
                    const auto last=static_cast<std::uint16_t>(value>>16);
                    const auto delta=static_cast<std::int16_t>(value);
                    const auto members=objectMembers(track,first,last);
                    if(members.empty()||!std::all_of(members.begin(),members.end(),[&](auto a){
                        return std::binary_search(selectedMotionKeys_.begin(),selectedMotionKeys_.end(),a);
                    })){rejection="OBJECT SELECTION CHANGED";break;}
                    if(command==PoseMotionCommand::KeyGroupObjectMove){
                        changed=PoseKeyGroup::Move(*motion_,selectedMotionKeys_,delta,&rejection,true);
                    }else{
                        const auto clip=PoseKeyGroup::Copy(*motion_,selectedMotionKeys_);
                        const auto earliest=std::min_element(selectedMotionKeys_.begin(),selectedMotionKeys_.end(),
                            [](auto a,auto b){return a.frame<b.frame;});
                        const auto dest=static_cast<std::int64_t>(earliest->frame)+delta;
                        if(dest>=0&&dest<motion_->FrameCount())changed=PoseKeyGroup::Paste(*motion_,clip,
                            static_cast<std::uint32_t>(dest),selectedMotionKeys_,true,&rejection);
                        else rejection="DUPLICATE OUTSIDE TIMELINE";
                    }
                    if(changed)spdlog::info("CINEMA_MOTION objectDrag=COMMITTED track={} span={}:{} delta={} members={}",track,first,last,delta,members.size());
                    break;
                }
                case PoseMotionCommand::KeyGroupObjectResizeLeft:
                case PoseMotionCommand::KeyGroupObjectResizeRight: {
                    const auto track=static_cast<std::uint16_t>(value>>48);
                    const auto first=static_cast<std::uint16_t>(value>>32);
                    const auto last=static_cast<std::uint16_t>(value>>16);
                    const auto target=static_cast<std::uint16_t>(value);
                    const auto a=command==PoseMotionCommand::KeyGroupObjectResizeLeft?target:first;
                    const auto b=command==PoseMotionCommand::KeyGroupObjectResizeRight?target:last;
                    changed=resizeObject(track,first,last,a,b,&rejection);
                    if(changed)spdlog::info("CINEMA_MOTION durationObject=COMMITTED track={} old={}:{} new={}:{} members={}",track,first,last,a,b,selectedMotionKeys_.size());
                    break;
                }
                case PoseMotionCommand::KeyGroupRetimeSpan: {
                    const auto first=static_cast<std::uint32_t>(value>>32);
                    const auto last=static_cast<std::uint32_t>(value);
                    changed=PoseKeyGroup::RetimeSpan(*motion_,selectedMotionKeys_,first,last,&rejection);
                    break;
                }
                case PoseMotionCommand::KeyGroupDurationMove:
                case PoseMotionCommand::KeyGroupDurationLeft:
                case PoseMotionCommand::KeyGroupDurationRight: {
                    const auto track=static_cast<std::uint16_t>(value>>48);
                    const auto first=static_cast<std::uint16_t>(value>>32);
                    const auto last=static_cast<std::uint16_t>(value>>16);
                    const auto target=static_cast<std::uint16_t>(value);
                    std::uint32_t a=first,b=last;
                    if(first>=last){rejection="INVALID DURATION ANCHOR";break;}
                    if(command==PoseMotionCommand::KeyGroupDurationMove){a=target;b=a+(last-first);}
                    else if(command==PoseMotionCommand::KeyGroupDurationLeft)a=target;
                    else b=target;
                    changed=resizeObject(track,first,last,a,b,&rejection);
                    if(changed)spdlog::info("CINEMA_MOTION durationKey=RETIMED track={} from={}:{} to={}:{}",track,first,last,a,b);
                    break;
                }
                case PoseMotionCommand::KeyGroupHoldDrag:
                case PoseMotionCommand::KeyGroupDuplicateDrag:
                case PoseMotionCommand::KeyGroupDrag: {
                    // Packed track:16 | anchor frame:16 | signed offset:32.
                    const auto track=static_cast<std::uint16_t>(value>>48U);
                    const auto frame=static_cast<std::uint16_t>(value>>32U);
                    const auto delta=static_cast<std::int32_t>(value&0xFFFFFFFFULL);
                    const bool aggregate=track==0xFFFFU;
                    const auto containsAnchor=std::any_of(selectedMotionKeys_.begin(),selectedMotionKeys_.end(),
                        [&](const auto& k){return k.frame==frame&&(aggregate||k.track==track);});
                    if(!containsAnchor){
                        selectedMotionKeys_.clear();
                        if(aggregate){
                            for(auto t:summaryScope)
                                if(PoseKeyGroup::Exists(*motion_,{t,frame}))selectedMotionKeys_.push_back({t,frame});
                        }else if(PoseKeyGroup::Exists(*motion_,{track,frame}))
                            selectedMotionKeys_.push_back({track,frame});
                    }
                    PoseKeyGroup::CloseSelection(*motion_,selectedMotionKeys_);
                    if(command==PoseMotionCommand::KeyGroupHoldDrag){
                        const auto end=static_cast<std::int64_t>(frame)+delta;
                        if(end>=0&&end<motion_->FrameCount())
                            changed=PoseKeyGroup::HoldSelectedObjects(*motion_,selectedMotionKeys_,
                                static_cast<std::uint32_t>(end),&rejection);
                        else rejection="HOLD OUTSIDE TIMELINE";
                    }else if(command==PoseMotionCommand::KeyGroupDuplicateDrag){
                        auto clip=PoseKeyGroup::Copy(*motion_,selectedMotionKeys_);
                        const auto first=std::min_element(selectedMotionKeys_.begin(),selectedMotionKeys_.end(),
                            [](auto a,auto b){return a.frame<b.frame;});
                        if(first!=selectedMotionKeys_.end()){
                            const auto end=static_cast<std::int64_t>(first->frame)+delta;
                            if(end>=0&&end<motion_->FrameCount())
                                changed=PoseKeyGroup::Paste(*motion_,clip,static_cast<std::uint32_t>(end),
                                    selectedMotionKeys_,true,&rejection);
                        }
                    }else changed=PoseKeyGroup::Move(*motion_,selectedMotionKeys_,delta,&rejection,true);
                    break;
                }
                case PoseMotionCommand::KeyGroupMoveBack:
                    changed=PoseKeyGroup::Move(*motion_,selectedMotionKeys_,-1,&rejection,true);
                    break;
                case PoseMotionCommand::KeyGroupMoveForward:
                    changed=PoseKeyGroup::Move(*motion_,selectedMotionKeys_,1,&rejection,true);
                    break;
                case PoseMotionCommand::KeyGroupStretch:
                case PoseMotionCommand::KeyGroupCompress: {
                    if(!selectedMotionKeys_.empty()) {
                        const auto pivot=std::min_element(selectedMotionKeys_.begin(),
                            selectedMotionKeys_.end(),
                            [](const auto& a,const auto& b){return a.frame<b.frame;})->frame;
                        changed=PoseKeyGroup::ScaleTime(*motion_,selectedMotionKeys_,
                            pivot,command==PoseMotionCommand::KeyGroupStretch?2.0F:0.5F,
                            &rejection,true);
                    }
                    break;
                }
                case PoseMotionCommand::KeyGroupPaste:
                    if(value==2&&!visualContactPaste){rejection="VISUAL PASTE REQUIRES CONTACT POINT / COPY HAND OR FOOT AT ONE FRAME";break;}
                    if(visualContactPaste){
                        if(motionClipboardWorldSession_!=motionSession_||
                           motionClipboardWorld_.size()!=motionKeyClipboard_.keys.size()||
                           !std::all_of(motionKeyClipboard_.keys.begin(),motionKeyClipboard_.keys.end(),
                               [&](const auto& k){return motionClipboardWorld_.contains(k.bone);})){
                            rejection="COPY EVALUATED CONTACT POSE IN THIS SESSION";break;
                        }
                        changed=motionNativeGraphBase_?
                            PoseKeyGroup::StageNativeContactScope(*motion_,motionKeyClipboard_,
                                motion_->NearestFrame(motionTime_),selectedMotionKeys_,&rejection):
                            PoseKeyGroup::PasteContactPoint(*motion_,motionKeyClipboard_,
                                motion_->NearestFrame(motionTime_),selectedMotionKeys_,&rejection);
                    }else{
                        changed=PoseKeyGroup::PasteOverwriteObjects(*motion_,motionKeyClipboard_,
                            motion_->NearestFrame(motionTime_),selectedMotionKeys_,&rejection);
                    }
                    if(changed)spdlog::info("CINEMA_MOTION clipboardPaste={} frame={} keys={} kind={} scope=CLIPBOARD_BONE_NAMES pins={}",
                        visualContactPaste?"VISUAL_POINT_STAGED":"RAW_STAGED",motion_->NearestFrame(motionTime_),
                        motionKeyClipboard_.keys.size(),motionKeyClipboard_.sampledPose?"POSE":"KEYS",pinnedBones_.size());
                    break;
                case PoseMotionCommand::RemoveKey:
                case PoseMotionCommand::KeyGroupDelete: {
                    const PoseMotion prior=*motion_;
                    std::uint32_t lo=0xFFFFFFFFU,hi=0;
                    for(const auto& a:selectedMotionKeys_){lo=std::min(lo,a.frame);hi=std::max(hi,a.frame);}
                    changed=PoseKeyGroup::Remove(*motion_,selectedMotionKeys_,&rejection);
                    if(changed){
                        selectedMotionKeys_.clear();
                        // DCC parity: the gap left by deleted keys is bridged by the
                        // neighbouring keys (the curve interpolates across it). Report how
                        // much the evaluated pose really changed, so a smooth native clip
                        // whose bridge is almost the original is not mistaken for a no-op.
                        float maxDeg=0.0F,maxMove=0.0F;
                        if(lo<=hi&&motion_->FrameCount()>1&&hi<motion_->FrameCount()){
                            const auto n=motion_->TrackNames().size();
                            std::vector<StaticPoseHkx::Transform> was(n),now(n);
                            const auto first=lo>0?lo-1:lo;
                            const auto last=std::min(hi+1,motion_->FrameCount()-1);
                            for(auto f=first;f<=last;++f){
                                const auto t=motion_->TimeAt(f);
                                prior.Sample(t,was);motion_->Sample(t,now);
                                for(std::size_t k=0;k<n;++k){
                                    float dot=0.0F,move=0.0F;
                                    for(int i=0;i<4;++i)dot+=was[k].rotation[i]*now[k].rotation[i];
                                    for(int i=0;i<3;++i){const float dt=was[k].translation[i]-now[k].translation[i];move+=dt*dt;}
                                    maxDeg=std::max(maxDeg,2.0F*std::acos(std::min(1.0F,std::abs(dot)))*57.2957795F);
                                    maxMove=std::max(maxMove,std::sqrt(move));
                                }
                            }
                        }
                        deleteDetail=std::format("DELETE: {} KEYS / F{}-{} BRIDGED / MAX {:.1f} DEG",
                            requestedCount,lo,hi,maxDeg);
                        spdlog::info("CINEMA_MOTION deleteBridge actor={:08X} keys={} frames={}-{} maxRotDeg={:.2f} maxMove={:.3f}",
                            actorFormId_,requestedCount,lo,hi,maxDeg,maxMove);
                    }
                    break;
                }
                default:
                    break;
                }
                if(!changed) {
                    selectedMotionKeys_=std::move(originalSelection);
                    if(rejection.empty())rejection="KEYS UNCHANGED";
                    Bump(std::format("{}: {}",name,rejection));
                    spdlog::warn(
                        "CINEMA_MOTION keyGroup=REJECTED actor={:08X} op={} selected={} reason='{}' keysUnchanged=1",
                        actorFormId_,name,requestedCount,rejection);
                    return;
                }
                // A visual contact paste is an isolated solve-and-bake
                // transaction, independent of persistent PIN membership.
                // Existing selected Pins follow the explicit source target;
                // temporary targets never survive the operation or history.
                if(visualContactPaste){
                    const auto frame=motion_->NearestFrame(motionTime_);
                    const auto& tracks=motion_->TrackNames();
                    std::vector<std::size_t> scope;
                    for(const auto& a:selectedMotionKeys_)if(a.frame==frame)scope.push_back(a.track);
                    std::string reason;
                    const auto persistentCount=pinnedBones_.size();
                    const auto temporaryCount=std::count_if(scope.begin(),scope.end(),
                        [&](auto t){return t<tracks.size()&&!IsPinned(tracks[t]);});
                    auto* root=actor->Get3D();
                    if(!root||root!=motionRoot_||scope.size()!=motionKeyClipboard_.keys.size())
                        reason="VISUAL PASTE RIG OR SCOPE CHANGED";
                    before.restorePinMembership=true;
                    std::unordered_map<std::string,RE::NiTransform> contactWorldTargets;
                    if(reason.empty()){
                        if(motionNativeGraphBase_)ApplyPostAnimation(actor,false);
                        for(auto t:scope){
                            if(t>=tracks.size()||!motionClipboardWorld_.contains(tracks[t])||
                               !root->GetObjectByName(RE::BSFixedString(tracks[t].c_str()))){
                                reason="VISUAL PASTE TARGET UNAVAILABLE";break;
                            }
                            const auto& n=tracks[t];
                            if(!IsPinned(n))pinnedPreferredLimbControls_.erase(n);
                            auto target=motionClipboardWorld_.at(n);
                            if(motionNativeGraphBase_){
                                // Native XYZ scale belongs to the destination
                                // Havok sample, not the source clipboard point.
                                auto* node=root->GetObjectByName(RE::BSFixedString(n.c_str()));
                                target.scale=node->world.scale;
                                if(!std::isfinite(target.scale)||std::abs(target.scale)<1.e-6F){
                                    reason="NATIVE CONTACT DESTINATION SCALE / "+n;break;
                                }
                            }
                            contactWorldTargets.emplace(n,target);
                            pinnedBones_.insert(n);
                            pinnedWorldTargets_[n]=target;
                        }
                    }
                    if(reason.empty()){
                        pinPreviewCache_.reset();pinTimelineCache_.reset();pinShoulderFrames_.clear();
                        RefreshMotionBase();
                        if(!CommitVisualPinKey(*actor,scope,reason,true)&&reason.empty())reason="VISUAL KEY REJECTED";
                    }
                    // Retain persistent memberships and their posture priors,
                    // but keep explicitly retargeted existing selected Pins.
                    if(reason.empty()){
                        pinnedBones_=before.pinMembers;
                        pinnedPreferredLimbControls_=before.pinnedPreferredLimbControls;
                        for(auto it=pinnedWorldTargets_.begin();it!=pinnedWorldTargets_.end();){
                            if(!pinnedBones_.contains(it->first))it=pinnedWorldTargets_.erase(it);else ++it;
                        }
                        pinPreviewCache_.reset();pinTimelineCache_.reset();pinShoulderFrames_.clear();
                        RefreshMotionBase();ApplyPostAnimation(actor,false);
                        float maxPosition=0,maxRotation=0;
                        if(actor->Get3D()!=root)reason="VISUAL PASTE RIG CHANGED";
                        for(const auto& key:motionKeyClipboard_.keys){
                            if(!reason.empty())break;
                            auto* node=root->GetObjectByName(RE::BSFixedString(key.bone.c_str()));
                            if(!node){reason="VISUAL PASTE NODE LOST / "+key.bone;break;}
                            const auto& target=contactWorldTargets.at(key.bone);
                            const auto p=(node->world.translate-target.translate).Length();
                            float rot=0;
                            for(int i=0;i<3;++i)for(int j=0;j<3;++j){
                                const auto d=node->world.rotate.entry[i][j]-target.rotate.entry[i][j];rot+=d*d;
                            }
                            if(!PoseRestJointPolicy::ValidPinTimelineRow(p,rot)||
                               !std::isfinite(node->world.scale)||std::abs(node->world.scale-target.scale)>0.0001F){
                                reason="VISUAL PASTE WORLD REPLAY / "+key.bone;
                                spdlog::warn("CINEMA_MOTION clipboardVisualPaste=REPLAY_REJECTED frame={} bone='{}' position={} rotationSq={}",frame,key.bone,p,rot);
                                break;
                            }
                            maxPosition=std::max(maxPosition,p);maxRotation=std::max(maxRotation,rot);
                        }
                        if(reason.empty()){
                            const auto residual=MeasurePinTimelineResidual(*actor);
                            if(!PoseRestJointPolicy::ValidPinTimelineRow(residual.first,residual.second))
                                reason="VISUAL PASTE DISTURBED PERSISTENT PINS";
                        }
                        if(reason.empty())
                            spdlog::info("CINEMA_MOTION clipboardVisualPaste=PASS frame={} pinnedTargets={} sourceWorld=true replayPins={} temporary={} persistentBefore={} persistentAfter={} worldPosition={} worldRotationSq={}",
                                frame,scope.size(),motionNativeGraphBase_?"TEMPORARY_DISABLED":"DISABLED",temporaryCount,persistentCount,pinnedBones_.size(),maxPosition,maxRotation);
                    }
                    if(!reason.empty()){
                        ApplyAuthoringState(before);
                        selectedMotionKeys_=std::move(originalSelection);
                        pinPreviewCache_.reset();pinTimelineCache_.reset();pinShoulderFrames_.clear();
                        RefreshMotionBase();ApplyPostAnimation(actor);
                        Bump("PASTE VISUAL KEY FAILED / "+reason);
                        spdlog::warn("CINEMA_MOTION clipboardPaste=ROLLED_BACK frame={} reason='{}'",frame,reason);return;
                    }
                    before.restorePinMembership=temporaryCount!=scope.size();
                }
                else if(value!=1&&!pinnedBones_.empty()&&!motionNativeGraphBase_&&
                    (command==PoseMotionCommand::KeyGroupPaste||command==PoseMotionCommand::KeyGroupPasteMirrored)){
                    const auto frame=motion_->NearestFrame(motionTime_);
                    std::vector<std::size_t> scope;
                    for(const auto& a:selectedMotionKeys_)if(a.frame==frame)scope.push_back(a.track);
                    std::sort(scope.begin(),scope.end());scope.erase(std::unique(scope.begin(),scope.end()),scope.end());
                    const auto& tracks=motion_->TrackNames();
                    std::vector<std::string> affected;
                    for(auto t:scope)if(t<tracks.size()&&IsPinned(tracks[t]))affected.push_back(tracks[t]);
                    if(!affected.empty()){
                        const auto oldTargets=pinnedWorldTargets_;
                        const bool normal=command==PoseMotionCommand::KeyGroupPaste;
                        const bool point=std::all_of(motionKeyClipboard_.keys.begin(),motionKeyClipboard_.keys.end(),
                            [](const auto& k){return k.offset==0;});
                        std::string reason;
                        if(normal&&point){
                            for(const auto& n:affected){
                                const auto it=motionClipboardWorld_.find(n);
                                if(motionClipboardWorldSession_!=motionSession_||it==motionClipboardWorld_.end()){
                                    reason="COPY PINNED POSE AT SOURCE KEY / "+n;break;
                                }
                                pinnedWorldTargets_[n]=it->second;
                            }
                            before.restorePinMembership=true;
                        }else if(!point)reason="PIN VISUAL PASTE REQUIRES A SINGLE SOURCE KEY FRAME";
                        if(reason.empty()){
                            pinPreviewCache_.reset();pinTimelineCache_.reset();pinShoulderFrames_.clear();
                            RefreshMotionBase();
                            if(CommitVisualPinKey(*actor,scope,reason)){
                                spdlog::info("CINEMA_MOTION clipboardVisualPaste=PASS frame={} pinnedTargets={} sourceWorld={} replayPins=DISABLED",
                                    frame,affected.size(),normal);
                            }else if(reason.empty())reason="VISUAL KEY REJECTED";
                        }
                        if(!reason.empty()){
                            pinnedWorldTargets_=oldTargets;
                            (void)motion_->RestoreTimeline(before.motionSource,before.motionKeys);
                            selectedMotionKeys_=std::move(originalSelection);
                            pinPreviewCache_.reset();pinTimelineCache_.reset();pinShoulderFrames_.clear();
                            RefreshMotionBase();ApplyPostAnimation(actor);
                            Bump("PASTE VISUAL KEY FAILED / "+reason);
                            spdlog::warn("CINEMA_MOTION clipboardPaste=ROLLED_BACK frame={} reason='{}'",frame,reason);return;
                        }
                    }
                }
                {
                    // Temporal operations relocate authored pose keys, not the native
                    // graph's un-authored XYZ scale envelope. Preserve that envelope
                    // at the destination of every changed key; explicit scale edits
                    // and clipboard paste retain their original authored values.
                    const auto temporalNative=[&]{
                        switch(command){
                        case PoseMotionCommand::KeyGroupMoveBack:
                        case PoseMotionCommand::KeyGroupMoveForward:
                        case PoseMotionCommand::KeyGroupDrag:
                        case PoseMotionCommand::KeyGroupObjectMove:
                        case PoseMotionCommand::KeyGroupStretch:
                        case PoseMotionCommand::KeyGroupCompress:
                        case PoseMotionCommand::KeyGroupRetimeSpan:
                        case PoseMotionCommand::KeyGroupObjectResizeLeft:
                        case PoseMotionCommand::KeyGroupObjectResizeRight:
                        case PoseMotionCommand::KeyGroupDurationMove:
                        case PoseMotionCommand::KeyGroupDurationLeft:
                        case PoseMotionCommand::KeyGroupDurationRight:
                        case PoseMotionCommand::KeyGroupDuplicate:
                        case PoseMotionCommand::KeyGroupDuplicateDrag:
                        case PoseMotionCommand::KeyGroupObjectDuplicate:
                        case PoseMotionCommand::KeyGroupHold:
                        case PoseMotionCommand::KeyGroupHoldDrag:
                        case PoseMotionCommand::KeyGroupRipple:
                        case PoseMotionCommand::KeyGroupDelete:
                        case PoseMotionCommand::RemoveKey:return true;
                        default:return false;
                        }
                    }();
                    if(temporalNative&&motionNativeGraphBase_&&before.motionSource&&
                        &motion_->SourceClip()==before.motionSource.get()){
                        const auto& src=*before.motionSource;
                        auto keys=motion_->Keys();
                        const auto n=keys.size();
                        std::size_t rebasedTracks=0,rebasedKeys=0;std::vector<std::pair<std::size_t,std::size_t>> scaleReadback;
                        if(src.trackCount==n&&before.motionKeys.size()==n&&
                            src.samples.size()==static_cast<std::size_t>(motion_->FrameCount())*n){
                            for(std::size_t t=0;t<n;++t){
                                if(keys[t]==before.motionKeys[t]||!keys[t]||!before.motionKeys[t])continue;
                                // Record provenance from the pre-transaction snapshot,
                                // never infer ownership from the already-retimed key.
                                bool inherited=true;
                                for(const auto& key:*before.motionKeys[t]){
                                    if(key.frame>=motion_->FrameCount()){inherited=false;break;}
                                    const auto& raw=src.samples[static_cast<std::size_t>(key.frame)*n+t];
                                    for(std::size_t a=0;a<3;++a)
                                        if(key.transform.scale[a]!=raw.scale[a]){inherited=false;break;}
                                    if(!inherited)break;
                                }
                                if(!inherited)continue;
                                if(std::any_of(keys[t]->begin(),keys[t]->end(),[&](const auto& k){
                                    return k.frame>=motion_->FrameCount();}))continue;
                                auto row=std::make_shared<PoseMotion::Track>(*keys[t]);
                                std::size_t corrected=0;
                                for(auto& key:*row){
                                    const auto& raw=src.samples[static_cast<std::size_t>(key.frame)*n+t];
                                    bool differs=false;
                                    for(std::size_t a=0;a<3;++a){
                                        differs|=key.transform.scale[a]!=raw.scale[a];
                                        key.transform.scale[a]=raw.scale[a];
                                    }
                                    if(differs){++corrected;if(scaleReadback.size()<48)scaleReadback.emplace_back(t,static_cast<std::size_t>(key.frame));}
                                }
                                if(corrected){keys[t]=std::move(row);++rebasedTracks;rebasedKeys+=corrected;}
                            }
                        }
                        if(rebasedKeys){
                            motion_->RestoreKeys(std::move(keys));
                            spdlog::info("CINEMA_MOTION nativeTemporalScale=REBASED actor={:08X} op={} tracks={} keys={} sourceScale=UNCHANGED",
                                actorFormId_,name,rebasedTracks,rebasedKeys);
                            {const auto after=motion_->Keys();std::string dest;
                             for(const auto& pr:scaleReadback){if(pr.first>=after.size()||!after[pr.first])continue;
                                 for(const auto& k:*after[pr.first])if(static_cast<std::size_t>(k.frame)==pr.second){
                                     dest+=fmt::format("{}:{}={:.6f},{:.6f},{:.6f};",pr.first,pr.second,k.transform.scale[0],k.transform.scale[1],k.transform.scale[2]);break;}}
                             spdlog::info("CINEMA_MOTION nativeTemporalScaleDetail actor={:08X} op={} rows={} dest={}",actorFormId_,name,scaleReadback.size(),dest);}
                        }
                    }
                    // Same playback-safety contract as BakeMotionEdit: every track this
                    // command touched must stay projectable over the WHOLE animation.
                    // Reject here with the timeline restored, so a Stretch/Delete/Move
                    // never commits a state that makes every later key write fail.
                    std::vector<std::size_t> touched;
                    for(const auto& a:originalSelection)touched.push_back(a.track);
                    for(const auto& a:selectedMotionKeys_)touched.push_back(a.track);
                    // Object drag can replace the anchor selection. Validate every
                    // actually changed row, including bridge/boundary keys.
                    const auto& afterKeys=motion_->Keys();
                    for(std::size_t t=0;t<afterKeys.size()&&t<before.motionKeys.size();++t)
                        if(afterKeys[t]!=before.motionKeys[t])touched.push_back(t);
                    std::sort(touched.begin(),touched.end());
                    touched.erase(std::unique(touched.begin(),touched.end()),touched.end());
                    const auto trackCount=motion_->TrackNames().size();
                    std::vector<StaticPoseHkx::Transform> srcPose(trackCount),shownPose(trackCount);
                    std::string unsafeBone;std::uint32_t unsafeFrame=0;
                    for(std::uint32_t testFrame=0;testFrame<motion_->FrameCount()&&unsafeBone.empty();++testFrame){
                        const auto seconds=motion_->TimeAt(testFrame);
                        motion_->SampleSource(seconds,srcPose);
                        motion_->Sample(seconds,shownPose);
                        for(const auto track:touched){
                            if(track>=trackCount||PoseMotion::Equivalent(srcPose[track],shownPose[track]))continue;
                            NativeMotionKeyMath::Delta projection{};
                            if(!NativeMotionKeyMath::Extract(srcPose[track],shownPose[track],projection)){
                                unsafeBone=motion_->TrackNames()[track];unsafeFrame=testFrame;break;
                            }
                        }
                    }
                    if(!unsafeBone.empty()){
                        (void)motion_->RestoreTimeline(before.motionSource,before.motionKeys);
                        selectedMotionKeys_=std::move(originalSelection);
                        pinPreviewCache_.reset();pinTimelineCache_.reset();pinShoulderFrames_.clear();
                        RefreshMotionBase();ApplyPostAnimation(actor);
                        Bump(std::format("{}: HKX KEY CANNOT PLAY SAFELY / {}",name,unsafeBone));
                        spdlog::warn("CINEMA_MOTION keyGroup=REJECTED_NONUNIFORM_PLAYBACK actor={:08X} op={} frame={} bone='{}' selected={} rolledBack=1 noDataLoss=1",
                            actorFormId_,name,unsafeFrame,unsafeBone,requestedCount);
                        return;
                    }
                }
                motionSelectionFollowsPlayhead_=false;
                PoseKeyGroup::CloseSelection(*motion_,selectedMotionKeys_);
                motionTime_=std::clamp(motionTime_,0.0F,motion_->Duration());
                RefreshMotionBase();
                ApplyPostAnimation(actor);
                PublishWorldPresentation(actor);
                ++motionRevision_;
                RecordHistory(std::move(before),"KEY_GROUP");
                const auto committedCount=(command==PoseMotionCommand::KeyGroupPaste||
                    command==PoseMotionCommand::KeyGroupPasteMirrored)?selectedMotionKeys_.size():requestedCount;
                const bool lengthOnly=command==PoseMotionCommand::TimelineExtend||command==PoseMotionCommand::TimelineShrink||
                    command==PoseMotionCommand::TimelineSetFrames;
                if(!deleteDetail.empty())Bump(deleteDetail);
                else if(lengthOnly)Bump(std::format("DURATION / {:.2f} S",motion_->Duration())); // F3l R10
                else Bump(std::format("{}: {} KEYS COMMITTED",visualContactPaste?"PASTE VISUAL":name,committedCount));
                spdlog::info("CINEMA_MOTION keyGroup=COMMITTED actor={:08X} command={} keys={} frame={} undo=1 requestedKeys={} selectedAfter={} editedTracks={} totalTracks={} activePins={}",
                    actorFormId_,static_cast<unsigned>(command),selectedMotionKeys_.size(),
                    motion_->NearestFrame(motionTime_),requestedCount,selectedMotionKeys_.size(),
                    motion_->EditedTracks().size(),motion_->TrackNames().size(),pinnedBones_.size());
                return;
            }
            if (command == PoseMotionCommand::TogglePlayback) {
                if(value>2U){spdlog::warn("CINEMA_MOTION transportIntent=REJECTED reason=VALUE");return;}
                const bool desired=value==0U?!motionPlaying_:value==1U;
                const bool changed=motionPlaying_!=desired;
                spdlog::info("CINEMA_MOTION transportIntent={} actor={:08X} session={} before={}",
                    desired?"PLAY":"PAUSE",actorFormId_,motionSession_,motionPlaying_);
                SetMotionPlayback(desired);
                spdlog::info("CINEMA_MOTION transportApplied={} actor={:08X} session={} changed={} playing={} frame={} timeBits={}",
                    motionPlaying_==desired?"PASS":"REJECTED",actorFormId_,motionSession_,changed,motionPlaying_,
                    motion_->NearestFrame(motionTime_),std::bit_cast<std::uint32_t>(motionTime_));
                return;
            }
            if (command == PoseMotionCommand::SelectTrack) {
                const auto& names = motion_->TrackNames();
                const auto track=static_cast<std::uint32_t>(value);
                if (track >= names.size()) return;
                const auto bone = std::find_if(catalog_.begin(), catalog_.end(),
                    [&](const auto& item) { return item.name == names[track]; });
                if (bone != catalog_.end()) {
                    (void)SelectCatalogIndex(bone - catalog_.begin(),(value>>32U)!=0);
                    ++motionRevision_;
                }
                return;
            }
            if (command == PoseMotionCommand::Seek || command == PoseMotionCommand::StepBack ||
                command == PoseMotionCommand::StepForward) {
                const bool hasOverlay = !poseByBone_.empty() ||
                    !semanticControlsByBone_.empty() || !breastControlPose_.empty();
                if(hasOverlay)PreservePendingMotionFrame();
                if (!PoseManualKeyPolicy::AllowScrub(
                        hasOverlay, motionPendingFrame_.has_value(),
                        !pinnedBones_.empty())) {
                    Bump("FINISH FRAME EDIT AND RELEASE PINS BEFORE SCRUB");
                    spdlog::warn("CINEMA_MOTION seek=BLOCKED actor={:08X} pendingOverlay={} manualPending={} pins={} requested={}",
                        actorFormId_,hasOverlay,!motionAutoKey_ && motionPendingFrame_.has_value(),pinnedBones_.size(),value);
                    return;
                }
                motionPlaying_ = false;
                auto frame = motion_->NearestFrame(motionTime_);
                if (command == PoseMotionCommand::Seek) {
                    const auto fraction = static_cast<float>(std::min<std::uint64_t>(value, 1'000'000)) / 1'000'000.0F;
                    frame = motion_->NearestFrame(fraction * motion_->Duration());
                } else if (command == PoseMotionCommand::StepBack && frame > 0) {
                    --frame;
                } else if (command == PoseMotionCommand::StepForward) {
                    ++frame;
                }
                const auto previous=motion_->NearestFrame(motionTime_);
                if(previous!=frame && !pinnedBones_.empty()) {
                    spdlog::debug("CINEMA_MOTION pins=RETAINED reason=SEEK count={} policy=ORIGINAL_WORLD_TARGET",pinnedBones_.size());
                }
                motionTime_ = motion_->TimeAt(frame);
                const auto beforeTransportRevision=motionRevision_;
                if(motionSelectionFollowsPlayhead_ && !selectedMotionKeys_.empty()){selectedMotionKeys_.clear();++motionRevision_;Touch();}
                RebaseOfflineTransportRevision(*actor,beforeTransportRevision);
                RefreshMotionBase();
                ApplyPostAnimation(actor);
                PublishWorldPresentation(actor);
                if(previous!=motion_->NearestFrame(motionTime_))
                    spdlog::info("CINEMA_MOTION seek=APPLIED actor={:08X} from={} to={} time={:.4f}",
                        actorFormId_,previous,motion_->NearestFrame(motionTime_),motionTime_);
                Touch();
                return;
            }
            if (motionPlaying_) {
                Bump("PAUSE BEFORE EDITING KEYS");
                return;
            }
            if (motionPendingFrame_) {
                if (PoseManualKeyPolicy::RejectKeyAtFrame(
                        motionPendingFrame_, motion_->NearestFrame(motionTime_))) {
                    Bump("RETURN TO PENDING EDIT FRAME BEFORE SET KEY");
                    return;
                }
                if (command == PoseMotionCommand::RemoveKey) {
                    Bump("SET KEY OR UNDO PENDING EDIT BEFORE REMOVING KEYS");
                    return;
                }
            }
            auto before = CaptureAuthoringState();
            const auto frame=motion_->NearestFrame(motionTime_);
            const bool rootSelected=selectedBone_.starts_with("NPC Root [") ||
                selectedBone_=="Root";
            auto scope=PoseHelperSelectionPolicy::KeyTracks(
                motion_->TrackNames(),selectedHelpers_,selectedBone_,rootSelected);
            // Root is a virtual all-track selection. In a native group, an
            // implicit hold must not author physics-owned tracks that require
            // a separate paired projection/replay contract. Explicit helper
            // edits still use their existing authority and export guards.
            // F3l R16: the same holds for one actor and in OStim. NPC Root is what is selected when an animation has just been
            // opened, so the first Set Key put keys on the physics bones as well, and HKX export then refused the file for good.
            std::size_t preservedPhysics=0;
            const bool groupedRoot=motionNativeGraphBase_&&GroupDraftActive();
            if(command==PoseMotionCommand::SetKey&&rootSelected&&GameAnimation(motionNativeGraphBase_,baseMode_,actorFormId_)){
                const auto& names=motion_->TrackNames();
                const auto native=motionBinding_.parents.size();
                const auto beforeCount=scope.size();
                std::erase_if(scope,[&](std::size_t track){
                    return (groupedRoot&&track>=native)||RigidNativeAuthoring::Supported(names[track]);
                });
                preservedPhysics=beforeCount-scope.size();
                spdlog::info("CINEMA_MOTION key={} actor={:08X} ordinary={} preservedPhysics={}",
                    groupedRoot?"GROUP_ROOT_SCOPE":"ROOT_SCOPE",actorFormId_,scope.size(),preservedPhysics);
            }
            if (command == PoseMotionCommand::SetKey) {
                if(!pinnedBones_.empty()&&!motionNativeGraphBase_ &&
                    !PoseManualKeyPolicy::SeparateConstraintLayer(motion_.has_value(),
                        motionNativeGraphBase_,baseMode_==ActorPoseBaseMode::SkyrimReference)){
                    std::string reason;
                    if(!CommitVisualPinKey(*actor,scope,reason)){
                        Bump("VISUAL KEY FAILED / "+reason);return;
                    }
                    SyncPlayheadKeySelection();
                    RecordHistory(std::move(before),"VISUAL PIN KEY");
                    Bump(std::format("VISUAL KEYS SET / {} TRACKS",scope.size()));return;
                }
                scope=LimbKeyScope(*motion_,std::move(scope),GameAnimation(motionNativeGraphBase_,baseMode_,actorFormId_)); // F3l R22
                ResumeMotionPinsForAuthoring(*actor);
                if (BakeMotionEdit(*actor)) {
                    // After committing the authored pose, Set Key still
                    // inserts HOLD keys for every scoped helper (Root=ALL).
                    // This does NOT reproject unrelated NiTransforms.
                    if(scope.size()>1U) {
                        std::vector<PoseMotion::Edit> hold;
                        hold.reserve(scope.size());
                        std::vector<StaticPoseHkx::Transform> sampled(
                            motion_->TrackNames().size());
                        motion_->Sample(motion_->TimeAt(frame),sampled);
                        for(const auto track:scope)
                            if(track<sampled.size())
                                hold.push_back({track,sampled[track]});
                        if(!motion_->SetKeys(frame,hold)) {
                            // Only expected when all scoped keys already
                            // existed with identical values.
                        }
                        RefreshMotionBase();
                        ApplyPostAnimation(actor);
                        ++motionRevision_;
                    }
                    SyncPlayheadKeySelection();
                    RecordHistory(std::move(before), "KEYFRAME");
                    Bump(std::format("HELPER KEYS SET / {} TRACKS",scope.size())+(preservedPhysics&&groupedRoot?" / PHYSICS SOURCE RETAINED":""));
                    spdlog::info(
                        "CINEMA_MOTION key=HELPER_SCOPE actor={:08X} frame={} requested={} rootAll={} authored=1",
                        actorFormId_,frame,scope.size(),rootSelected);
                    return;
                }
                // Pending edits that failed projection must not be
                // overwritten by a fabricated hold key.
                if (motionPendingFrame_ || !poseByBone_.empty() ||
                    !breastControlPose_.empty() ||
                    !semanticControlsByBone_.empty()) {
                    Bump("KEY NOT SAVED / PENDING EDIT PRESERVED");
                    return;
                }
            }
            if(scope.empty()){
                Bump("SELECT A BOUND BONE HELPER");
                return;
            }
            bool changed=false;
            if(command==PoseMotionCommand::SetKey){
                std::vector<PoseMotion::Edit> hold;
                hold.reserve(scope.size());
                for(const auto track:scope)
                    if(track<motionFrame_.size())
                        hold.push_back({track,motionFrame_[track]});
                changed=motion_->SetKeys(frame,hold);
                spdlog::info(
                    "CINEMA_MOTION key=HOLD_SCOPE actor={:08X} frame={} requested={} rootAll={} changed={}",
                    actorFormId_,frame,hold.size(),rootSelected,changed);
            }else{
                // Remove Key remains focused on the active helper. Group
                // deletion uses explicit Dope Sheet selection semantics.
                const auto track=SelectedMotionTrack();
                if(track>=motionFrame_.size()){
                    Bump("SELECT KEYS IN DOPE SHEET OR A BOUND BONE HELPER");
                    spdlog::warn("CINEMA_MOTION removeKey=REJECTED actor={:08X} frame={} reason='NO ACTIVE TRACK'",actorFormId_,frame);
                    return;
                }
                // F3l R22: the key of a hand or foot in a New Pose lies on its limb. After a seek nothing is selected, and the button
                // looked at the hand alone: "NO KEY AT PLAYHEAD" below a key that the timeline shows.
                const auto only=LimbKeyScope(*motion_,{track},GameAnimation(motionNativeGraphBase_,baseMode_,actorFormId_));
                const auto object=PoseKeyGroup::BoxObjects(*motion_,only,frame,frame);
                std::string removeReason;
                changed=PoseKeyGroup::Remove(*motion_,object,&removeReason);
                if(changed)PoseKeyGroup::CloseSelection(*motion_,selectedMotionKeys_);
                spdlog::info("CINEMA_MOTION removeKey={} actor={:08X} track={} frame={} keys={} reason='{}'",
                    changed?"ACTIVE_HELPER":"REJECTED",actorFormId_,track,frame,object.size(),removeReason);
                if(!changed){
                    Bump(object.empty()?std::string("NO KEY AT PLAYHEAD FOR ACTIVE BONE"):"REMOVE KEY: "+removeReason);
                    return;
                }
            }
            if (!changed) {
                Bump("KEYFRAME ALREADY PRESENT / NO CHANGE");
                return;
            }
            SyncPlayheadKeySelection();
            RefreshMotionBase();
            ApplyPostAnimation(actor);
            PublishWorldPresentation(actor);
            ++motionRevision_;
            RecordHistory(std::move(before), "KEYFRAME");
            Bump(command == PoseMotionCommand::RemoveKey ? "BONE KEY REMOVED" : preservedPhysics&&groupedRoot ? "GROUP KEYS SET / PHYSICS SOURCE RETAINED" : rootSelected ? "KEY SET ON ALL BONES" : "BONE KEY SET");
        } catch (const std::exception& error) {
            Bump("KEYFRAME OPERATION FAILED");
            spdlog::warn("CINEMA_MOTION key=FAILED error={}", error.what());
        }
    }

    void ActorPoseRuntime::SyncPlayheadKeySelection(bool follow) noexcept
    {
        if(follow)motionSelectionFollowsPlayhead_=true;
        if(!motionSelectionFollowsPlayhead_)return;
        try{
            auto scope=MotionHelperScope(false);
            if(motion_)scope=LimbKeyScope(*motion_,std::move(scope),GameAnimation(motionNativeGraphBase_,baseMode_,actorFormId_)); // F3l R22
            auto next=motion_?PoseKeyGroup::PlayheadSelection(*motion_,scope,
                motion_->NearestFrame(motionTime_)):std::vector<PoseKeyGroup::Address>{};
            if(next==selectedMotionKeys_)return;
            selectedMotionKeys_=std::move(next);
            ++motionRevision_;Touch();
            if(motion_)spdlog::debug("CINEMA_MOTION selection=PLAYHEAD frame={} keys={} helperScope={} session={}",
                motion_->NearestFrame(motionTime_),selectedMotionKeys_.size(),scope.size(),motionSession_);
        }catch(const std::exception& e){
            selectedMotionKeys_.clear();++motionRevision_;Touch();
            spdlog::warn("CINEMA_MOTION selection=FAILED reason='{}'",e.what());
        }
    }

    std::vector<std::size_t> ActorPoseRuntime::MotionHelperScope(bool allWhenEmpty) const
    {
        if(!motion_)return {};
        const auto& names=motion_->TrackNames();
        const bool root=PoseHelperSelectionPolicy::IsRootName(selectedBone_);
        const bool empty=selectedHelpers_.empty()&&selectedBone_.empty();
        const bool every=root||(allWhenEmpty&&empty);
        auto scope=PoseHelperSelectionPolicy::KeyTracks(names,selectedHelpers_,selectedBone_,every);
        // F3l R16: copying, moving or pasting the keys of all bones (Summary) leaves the physics bones out too.
        if(every&&GameAnimation(motionNativeGraphBase_,baseMode_,actorFormId_))
            std::erase_if(scope,[&](std::size_t track){return RigidNativeAuthoring::Supported(names[track]);});
        return scope;
    }

    PoseMotionRows ActorPoseRuntime::MotionRows(bool children, std::uint32_t offset, std::uint32_t limit) const
    {
        return MotionRowsFiltered(children?1U:0U,offset,limit);
    }
    PoseMotionRows ActorPoseRuntime::MotionRowsFiltered(std::uint8_t filter,std::uint32_t offset,std::uint32_t limit) const
    {
        PoseMotionRows result;
        if (!motion_) return result;
        const auto& keys = motion_->Keys();
        const auto& names = motion_->TrackNames();
        const auto scope=LimbKeyScope(*motion_,MotionHelperScope(true),
            GameAnimation(motionNativeGraphBase_,baseMode_,actorFormId_)); // F3l R22
        const bool every=scope.size()==names.size()||PoseHelperSelectionPolicy::IsRootName(selectedBone_)||
            (selectedHelpers_.empty()&&selectedBone_.empty());
        result.rows.push_back({names.size(),every?"All Keys":"Selected Keys",{}});
        auto& summary=result.rows.back();
        if(!scope.empty())summary.objects=PoseKeyGroup::Objects(*motion_,0xFFFFU,scope);
        for(auto t:scope)for(const auto& k:*keys[t])summary.frames.push_back(k.frame);
        std::sort(summary.frames.begin(),summary.frames.end());
        summary.frames.erase(std::unique(summary.frames.begin(),summary.frames.end()),summary.frames.end());
        for(const auto& object:summary.objects)if(object.first<object.last)
            summary.holds.emplace_back(object.first,object.last);

        // Keep secondary rows in skeleton order when Shift changes the selection.
        // OFF shows all selected bound channels, not only the primary.
        // The summary row keeps its established group/key semantics.
        const auto visible=filter==2U?PoseTimelineTools::Animated(*motion_):MotionHelperScope(false);
        const auto slice=filter==1U
            ? PoseBoneScrollPolicy::Build(names.size(),SelectedMotionTrack(),true,offset,limit)
            : PoseBoneScrollPolicy::BuildSelected(names.size(),SelectedMotionTrack(),visible,offset,limit);
        if(slice.trackCount&&slice.pinned<names.size()) {
            const auto appendRow=[&](std::size_t track) {
                PoseMotionRow row{track,names[track],{}};
                const auto& trackKeys=*keys[track];
                for(const auto& key:trackKeys)row.frames.push_back(key.frame);
                row.objects=PoseKeyGroup::Objects(*motion_,track);
                for(const auto& object:row.objects)if(object.first<object.last)
                    row.holds.emplace_back(object.first,object.last);
                result.rows.push_back(std::move(row));
            };
            appendRow(slice.pinned);
            for(const auto track:slice.visible)appendRow(track);
        }
        result.trackCount=slice.trackCount;
        result.offset=slice.offset;
        return result;
    }
}
