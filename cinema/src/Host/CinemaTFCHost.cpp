#include "Host/CinemaTFCHost.h"

#include "Compat/FreeFlyCamAdapter.h"
#include "Runtime/MainThreadEventPump.h"
#include "Skyrim/PlayerCameraBackend.h"

#include "RE/Skyrim.h"

namespace Cinema::Host
{
    CinemaTFCHost& CinemaTFCHost::GetSingleton() noexcept
    {
        static CinemaTFCHost host;
        return host;
    }

    void CinemaTFCHost::Record(HostObservationKind kind, const Cinema::Core::Identity& hint, std::uint64_t stamp) noexcept
    {
        HostObservation obs{};
        obs.kind = kind;
        obs.hostKind = HostKind::CinemaTFC;
        obs.sourceSequence = ++sourceSequence_;
        obs.monotonicStamp = stamp;
        obs.sessionHint = hint.sessionId;
        obs.hostHint = hint.hostId;
        obs.sceneEpochHint = hint.sceneEpoch;
        (void)Cinema::Runtime::MainThreadEventPump::GetSingleton().HostLedger().Record(obs);
    }

    bool CinemaTFCHost::Start(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || identity.IsZero() || camera->IsInFreeCameraMode()) return false;
        unexpectedEnd_ = false;
        recoveryArmed_ = false;
        recoveryIdentity_ = {};
        beginIdentity_ = identity;
        beginArmed_ = true;
        Cinema::Compat::FreeFlyCamAdapter::GetSingleton().SetCinemaLifecycleOwnership(true);
        endArmed_ = false;
        camera->ToggleFreeCameraMode(false);
        if (!camera->IsInFreeCameraMode()) { beginArmed_ = false; Cinema::Compat::FreeFlyCamAdapter::GetSingleton().SetCinemaLifecycleOwnership(false); return false; }
        ownsTfc_ = true;
        spdlog::info("M1_HOST REQUEST BEGIN session={} host={} epoch={} writer={} stamp={}", identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp);
        return true;
    }

    bool CinemaTFCHost::AwaitExternalBegin(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || identity.IsZero()) return false;

        unexpectedEnd_ = false;
        recoveryArmed_ = false;
        recoveryIdentity_ = {};
        beginIdentity_ = identity;
        endArmed_ = false;
        auto& freeFly = Cinema::Compat::FreeFlyCamAdapter::GetSingleton();

        if (camera->IsInFreeCameraMode()) {
            // HF14A6: never "adopt" an already-active external TFC by merely
            // flipping lifecycle ownership. The external FreeFlyCam/TFC Begin
            // already ran while CinemaLifecycleOwned=false, so parking the
            // external helper afterwards can strand Skyrim without a native
            // mouse-delta producer (RMB is visible, but Orbit/Wheel stay dead).
            // Normalize the host into the same proven lane as AWAIT -> ACK:
            // end the external TFC through its original wrapper, then start a
            // fresh Cinema-owned native TFC so FreeCamera Begin is observed and
            // all native input/camera state is initialized under Cinema ownership.
            beginArmed_ = false;
            ownsTfc_ = false;
            freeFly.SetCinemaLifecycleOwnership(false);
            spdlog::warn(
                "M1_HOST REBIND EXISTING BEGIN phase=EXTERNAL_END session={} host={} epoch={} writer={} stamp={} reason=PROVIDER_START_RACE",
                identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp);
            camera->ToggleFreeCameraMode(false);
            if (camera->IsInFreeCameraMode()) {
                spdlog::error(
                    "M1_HOST REBIND EXISTING BEGIN result=FAIL phase=EXTERNAL_END session={} host={} epoch={} writer={}",
                    identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch);
                return false;
            }

            beginArmed_ = true;
            ownsTfc_ = false;
            freeFly.SetCinemaLifecycleOwnership(true);
            camera->ToggleFreeCameraMode(false);
            if (!camera->IsInFreeCameraMode()) {
                beginArmed_ = false;
                ownsTfc_ = false;
                freeFly.SetCinemaLifecycleOwnership(false);
                spdlog::error(
                    "M1_HOST REBIND EXISTING BEGIN result=FAIL phase=CINEMA_NATIVE_BEGIN session={} host={} epoch={} writer={}",
                    identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch);
                return false;
            }

            // FreeCameraHooks::BeginHook should consume beginArmed_ synchronously.
            // Keep a fail-safe observation only for a host that enters TFC without
            // the vfunc callback reaching Cinema; the camera is already native-TFC
            // initialized at this point, so this cannot recreate the old adopt bug.
            if (beginArmed_) {
                beginArmed_ = false;
                ownsTfc_ = true;
                Record(HostObservationKind::Begin, identity, stamp);
                spdlog::warn(
                    "M1_HOST REBIND EXISTING BEGIN ack=FALLBACK session={} host={} epoch={} writer={}",
                    identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch);
            }
            spdlog::info(
                "M1_HOST REBIND EXISTING BEGIN result=PASS session={} host={} epoch={} writer={} nativeTfcFresh=1 inputLane=AWAIT_ACK_EQUIVALENT",
                identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch);
            return true;
        }

        beginArmed_ = true;
        ownsTfc_ = false;
        freeFly.SetCinemaLifecycleOwnership(true);
        spdlog::info("M1_HOST AWAIT EXTERNAL BEGIN session={} host={} epoch={} writer={} stamp={} fallback=armed", identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp);
        return true;
    }

    bool CinemaTFCHost::ArmExternalRecovery(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || identity.IsZero()) return false;

        unexpectedEnd_ = false;
        beginArmed_ = false;
        endArmed_ = false;
        recoveryIdentity_ = identity;
        Cinema::Compat::FreeFlyCamAdapter::GetSingleton().SetCinemaLifecycleOwnership(true);

        if (camera->IsInFreeCameraMode()) {
            recoveryArmed_ = false;
            recoveryIdentity_ = {};
            ownsTfc_ = true;
            spdlog::info("M1_HOST RECOVERY ADOPT session={} host={} epoch={} writer={} stamp={}",
                identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp);
            return true;
        }

        recoveryArmed_ = true;
        ownsTfc_ = false;
        spdlog::warn("M1_HOST RECOVERY AWAIT session={} host={} epoch={} writer={} stamp={}",
            identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp);
        return true;
    }

    bool CinemaTFCHost::StartRecovery(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || identity.IsZero()) return false;
        if (camera->IsInFreeCameraMode()) return AdoptRecovery(identity, stamp);

        unexpectedEnd_ = false;
        beginArmed_ = false;
        endArmed_ = false;
        recoveryIdentity_ = identity;
        recoveryArmed_ = true;
        Cinema::Compat::FreeFlyCamAdapter::GetSingleton().SetCinemaLifecycleOwnership(true);
        camera->ToggleFreeCameraMode(false);
        if (!camera->IsInFreeCameraMode()) {
            recoveryArmed_ = false;
            recoveryIdentity_ = {};
            ownsTfc_ = false;
            return false;
        }

        // FreeCameraHooks::BeginHook normally consumes recoveryArmed_
        // synchronously. Keep a fallback for hosts that enter TFC without the
        // vfunc observation reaching us.
        if (recoveryArmed_) {
            recoveryArmed_ = false;
            ownsTfc_ = true;
        }
        spdlog::info("M1_HOST RECOVERY REQUEST session={} host={} epoch={} writer={} stamp={}",
            identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp);
        return true;
    }

    bool CinemaTFCHost::AdoptRecovery(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || identity.IsZero() || !camera->IsInFreeCameraMode()) return false;
        unexpectedEnd_ = false;
        beginArmed_ = false;
        endArmed_ = false;
        recoveryArmed_ = false;
        recoveryIdentity_ = {};
        ownsTfc_ = true;
        Cinema::Compat::FreeFlyCamAdapter::GetSingleton().SetCinemaLifecycleOwnership(true);
        spdlog::info("M1_HOST RECOVERY ADOPT session={} host={} epoch={} writer={} stamp={}",
            identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp);
        return true;
    }

    bool CinemaTFCHost::End(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || identity.IsZero() || !ownsTfc_ || !camera->IsInFreeCameraMode()) return false;
        endIdentity_ = identity;
        endArmed_ = true;
        beginArmed_ = false;
        recoveryArmed_ = false;
        recoveryIdentity_ = {};
        camera->ToggleFreeCameraMode(false);
        const bool stillFree=camera->IsInFreeCameraMode();
        // R45B3L: the native End vfunc ACK is synchronous but the physical
        // camera-state change may lag. This is NOT a request failure, and
        // immediately faulting/force-releasing strands a FreeCamera session.
        const bool nativeAck=!endArmed_&&!ownsTfc_;
        if(stillFree&&!nativeAck){
            endArmed_=false;
            spdlog::error("M1_HOST END result=REJECT nativeTfc=1 nativeAck=0");
            return false;
        }
        Cinema::Compat::FreeFlyCamAdapter::GetSingleton().SetCinemaLifecycleOwnership(false);
        spdlog::info("M1_HOST REQUEST END session={} host={} epoch={} writer={} stamp={} nativeStillFree={} ack={} deferredNativeFollowup={}",
            identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp,
            stillFree,nativeAck,stillFree);
        return true;
    }

    void CinemaTFCHost::ForceRelease() noexcept
    {
        actorInteraction_.Invalidate();actorInteractionIdentity_={};
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (ownsTfc_ && camera && camera->IsInFreeCameraMode()) {
            suppressUnexpected_ = true;
            camera->ToggleFreeCameraMode(false);
            suppressUnexpected_ = false;
        }
        ownsTfc_ = false;
        unexpectedEnd_ = false;
        Cinema::Compat::FreeFlyCamAdapter::GetSingleton().SetCinemaLifecycleOwnership(false);
        beginArmed_ = false;
        endArmed_ = false;
        recoveryArmed_ = false;
        beginIdentity_ = {};
        endIdentity_ = {};
        recoveryIdentity_ = {};
        spdlog::info("M1_HOST forceRelease unexpectedEnd=cleared");
    }

    void CinemaTFCHost::ObserveBegin(RE::FreeCameraState*) noexcept
    {
        const auto stamp = Cinema::Runtime::MainThreadEventPump::GetSingleton().Snapshot().tickCount;
        if (beginArmed_) {
            Record(HostObservationKind::Begin, beginIdentity_, stamp);
            spdlog::info("M1_HOST ACK BEGIN session={} host={} epoch={} writer={}", beginIdentity_.sessionId, beginIdentity_.hostId, beginIdentity_.sceneEpoch, beginIdentity_.writerEpoch);
            beginArmed_ = false;
            ownsTfc_ = true;
        } else if (recoveryArmed_) {
            spdlog::info("M1_HOST RECOVERY ACK session={} host={} epoch={} writer={}",
                recoveryIdentity_.sessionId, recoveryIdentity_.hostId, recoveryIdentity_.sceneEpoch, recoveryIdentity_.writerEpoch);
            recoveryArmed_ = false;
            recoveryIdentity_ = {};
            ownsTfc_ = true;
        }
    }

    void CinemaTFCHost::ObserveEnd(RE::FreeCameraState*) noexcept
    {
        const auto stamp = Cinema::Runtime::MainThreadEventPump::GetSingleton().Snapshot().tickCount;
        if (endArmed_) {
            actorInteraction_.Invalidate();actorInteractionIdentity_={};
            Record(HostObservationKind::End, endIdentity_, stamp);
            spdlog::info("M1_HOST ACK END session={} host={} epoch={} writer={}", endIdentity_.sessionId, endIdentity_.hostId, endIdentity_.sceneEpoch, endIdentity_.writerEpoch);
            endArmed_ = false;
            ownsTfc_ = false;
        } else if (ownsTfc_) {
            if(actorInteraction_.ObserveEnd(false)){
                ownsTfc_=false;
                spdlog::info("M1_HOST ACTOR_INTERACTION nativeEnd=EXPECTED scope={} recovery=AFTER_NATIVE_CALL",actorInteraction_.token);
                return;
            }
            const bool lifecycleOwned = Cinema::Compat::FreeFlyCamAdapter::GetSingleton().CinemaLifecycleOwned();
            // R45B3Q: terminal ForceRelease deliberately toggles native TFC
            // while suppressUnexpected_ is true. This is an expected native
            // End, not a Door-related unexpected host failure. Preserve the
            // existing force-release behavior, change only classification.
            if (Control::ActorInteractionPolicy::ExpectedForcedTfcEnd(
                    suppressUnexpected_,ownsTfc_,endArmed_)) {
                spdlog::info(
                    "M1_HOST FORCE_RELEASE_END stamp={} lifecycleOwned={} expected=1 nativeEnd=OBSERVED noCameraFault=1",
                    stamp,lifecycleOwned?1:0);
                ownsTfc_=false;
                return;
            }
            spdlog::warn(
                "M1_HOST UNEXPECTED END stamp={} lifecycleOwned={} suppressUnexpected={} policy=OBSERVE_ONLY",
                stamp, lifecycleOwned ? 1 : 0, suppressUnexpected_ ? 1 : 0);
            ownsTfc_ = false;
            if (!suppressUnexpected_) unexpectedEnd_ = true;
        }
    }

    std::uint64_t CinemaTFCHost::BeginActorInteraction() noexcept
    {
        auto* camera=RE::PlayerCamera::GetSingleton();
        const bool eligible=ownsTfc_&&!endArmed_&&!unexpectedEnd_&&!beginIdentity_.IsZero()&&camera&&camera->IsInFreeCameraMode()&&
            Compat::FreeFlyCamAdapter::GetSingleton().CinemaLifecycleOwned()&&Skyrim::PlayerCameraBackend::GetSingleton().WriterActive();
        const auto token=actorInteraction_.Begin(eligible);
        if(token)actorInteractionIdentity_=Skyrim::PlayerCameraBackend::GetSingleton().WriterIdentity();
        return token;
    }
    void CinemaTFCHost::EndActorInteraction(std::uint64_t token) noexcept
    {
        if(!actorInteraction_.Finish(token))return;
        const auto identity=actorInteractionIdentity_;actorInteractionIdentity_={};
        const auto live=Skyrim::PlayerCameraBackend::GetSingleton().WriterIdentity();
        const bool current=!identity.IsZero()&&identity.sessionId==live.sessionId&&identity.hostId==live.hostId&&
            identity.sceneEpoch==live.sceneEpoch&&identity.writerEpoch==live.writerEpoch&&!endArmed_&&
            Compat::FreeFlyCamAdapter::GetSingleton().CinemaLifecycleOwned()&&Skyrim::PlayerCameraBackend::GetSingleton().WriterActive();
        if(!current)return; // explicit termination or another owner wins
        auto& backend=Skyrim::PlayerCameraBackend::GetSingleton();backend.PrimeResumeSeed(backend.CommittedPose());
        const auto stamp=Runtime::MainThreadEventPump::GetSingleton().Snapshot().tickCount;
        const bool recovered=StartRecovery(identity,stamp);
        spdlog::info("M1_HOST ACTOR_INTERACTION recovery={} session={} writer={} scope={}",recovered,identity.sessionId,identity.writerEpoch,token);
        if(!recovered)unexpectedEnd_=true; // preserve the ordinary terminal fault path
    }
    bool CinemaTFCHost::ConsumeUnexpectedEnd() noexcept
    {
        const bool value = unexpectedEnd_;
        unexpectedEnd_ = false;
        return value;
    }
}
