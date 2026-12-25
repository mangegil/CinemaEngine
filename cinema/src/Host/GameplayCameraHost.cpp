#include "Host/GameplayCameraHost.h"

#include "Runtime/MainThreadEventPump.h"

#include "RE/Skyrim.h"

namespace Cinema::Host
{
    GameplayCameraHost& GameplayCameraHost::GetSingleton() noexcept
    {
        static GameplayCameraHost host;
        return host;
    }

    bool GameplayCameraHost::SameSessionHostScene(const Cinema::Core::Identity& identity) const noexcept
    {
        return identity_.sessionId == identity.sessionId &&
               identity_.hostId == identity.hostId &&
               identity_.sceneEpoch == identity.sceneEpoch;
    }

    void GameplayCameraHost::Record(
        HostObservationKind kind,
        const Cinema::Core::Identity& hint,
        std::uint64_t stamp) noexcept
    {
        HostObservation observation{};
        observation.kind = kind;
        observation.hostKind = HostKind::Gameplay;
        observation.sourceSequence = ++sourceSequence_;
        observation.monotonicStamp = stamp;
        observation.sessionHint = hint.sessionId;
        observation.hostHint = hint.hostId;
        observation.sceneEpochHint = hint.sceneEpoch;
        (void)Cinema::Runtime::MainThreadEventPump::GetSingleton().HostLedger().Record(observation);
    }

    bool GameplayCameraHost::Start(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || identity.IsZero() || camera->IsInFreeCameraMode()) return false;

        // Orbit/Auto are overlays on Skyrim's gameplay camera. Entering
        // Cinema from first person is allowed, but the internal camera family
        // itself is explicitly third person. PlayerCamera::ForceThirdPerson()
        // may enter through PCTransitionState, so do not require ThirdPersonState
        // synchronously here. PollBegin() owns the physical Begin observation;
        // no ThirdPerson vtable hook is installed.
        identity_ = identity;
        ownsGameplay_ = false;
        beginArmed_ = true;

        if (camera->IsInThirdPerson()) {
            beginArmed_ = false;
            ownsGameplay_ = true;
            Record(HostObservationKind::Begin, identity, stamp);
            spdlog::info(
                "M1_HOST GAMEPLAY BEGIN session={} host={} epoch={} writer={} stamp={} nativeTfc=0 thirdPerson=1 immediate=1",
                identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp);
            return true;
        }

        if (!camera->ForceThirdPerson()) {
            beginArmed_ = false;
            identity_ = {};
            return false;
        }

        spdlog::info(
            "M1_HOST GAMEPLAY REQUEST BEGIN session={} host={} epoch={} writer={} stamp={} nativeTfc=0 transition=THIRDPERSON",
            identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp);
        return true;
    }

    bool GameplayCameraHost::End(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept
    {
        if ((!ownsGameplay_ && !beginArmed_) || identity.IsZero() || !SameSessionHostScene(identity)) return false;
        identity_ = identity;
        beginArmed_ = false;
        Record(HostObservationKind::End, identity, stamp);
        ownsGameplay_ = false;
        spdlog::info(
            "M1_HOST GAMEPLAY END session={} host={} epoch={} writer={} stamp={} nativeTfc=0",
            identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, stamp);
        identity_ = {};
        return true;
    }


    void GameplayCameraHost::ObserveBegin(RE::ThirdPersonState*) noexcept
    {
        if (!beginArmed_ || identity_.IsZero()) return;
        const auto stamp = Cinema::Runtime::MainThreadEventPump::GetSingleton().Snapshot().tickCount;
        Record(HostObservationKind::Begin, identity_, stamp);
        beginArmed_ = false;
        ownsGameplay_ = true;
        spdlog::info(
            "M1_HOST GAMEPLAY ACK BEGIN session={} host={} epoch={} writer={} stamp={} nativeTfc=0 thirdPerson=1 immediate=0",
            identity_.sessionId, identity_.hostId, identity_.sceneEpoch, identity_.writerEpoch, stamp);
    }

    void GameplayCameraHost::PollBegin() noexcept
    {
        if (!beginArmed_ || identity_.IsZero()) return;
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || !camera->IsInThirdPerson() || !camera->currentState ||
            camera->currentState->id != RE::CameraState::kThirdPerson) return;
        ObserveBegin(static_cast<RE::ThirdPersonState*>(camera->currentState.get()));
    }

    void GameplayCameraHost::ForceRelease() noexcept
    {
        const bool hadState = ownsGameplay_ || beginArmed_;
        ownsGameplay_ = false;
        beginArmed_ = false;
        identity_ = {};
        if (hadState) spdlog::info("M1_HOST GAMEPLAY forceRelease=1 nativeTfc=0");
    }
}
