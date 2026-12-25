#include "Host/PlayerFirstPersonHost.h"

#include "Runtime/MainThreadEventPump.h"

#include "RE/Skyrim.h"

namespace Cinema::Host
{
    PlayerFirstPersonHost& PlayerFirstPersonHost::GetSingleton() noexcept
    {
        static PlayerFirstPersonHost host;
        return host;
    }

    bool PlayerFirstPersonHost::SameSessionHostScene(const Cinema::Core::Identity& identity) const noexcept
    {
        return identity_.sessionId == identity.sessionId &&
               identity_.hostId == identity.hostId &&
               identity_.sceneEpoch == identity.sceneEpoch;
    }

    void PlayerFirstPersonHost::Record(HostObservationKind kind, std::uint64_t stamp) noexcept
    {
        HostObservation observation{};
        observation.kind = kind;
        // Keep HostKind ABI stable for HF14A19, but R19's physical camera state
        // is deliberately ThirdPerson. "PlayerFirstPerson" now means Cinema's
        // conceptual player-eye POV host, not Skyrim FirstPersonState.
        observation.hostKind = HostKind::PlayerFirstPerson;
        observation.sourceSequence = ++sourceSequence_;
        observation.monotonicStamp = stamp;
        observation.sessionHint = identity_.sessionId;
        observation.hostHint = identity_.hostId;
        observation.sceneEpochHint = identity_.sceneEpoch;
        (void)Cinema::Runtime::MainThreadEventPump::GetSingleton().HostLedger().Record(observation);
    }

    bool PlayerFirstPersonHost::Start(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || identity.IsZero() || camera->IsInFreeCameraMode()) return false;

        identity_ = identity;
        ownsFirstPerson_ = false;
        beginArmed_ = true;
        endArmed_ = false;
        thirdPersonStableSamples_ = 0;

        // R19: never enter native FirstPersonState. It re-homes/hides the
        // canonical third-person player root, which made visibility-forced full
        // body POV fundamentally unstable. Physical ThirdPerson keeps one native
        // skeleton/animation/biped authority for movement and combat.
        if (camera->IsInFirstPerson() && !camera->ForceThirdPerson()) {
            beginArmed_ = false;
            identity_ = {};
            return false;
        }

        if (!camera->IsInFirstPerson() && camera->currentState &&
            camera->currentState->id == RE::CameraState::kThirdPerson) {
            beginArmed_ = false;
            ownsFirstPerson_ = true;
            Record(HostObservationKind::Begin, stamp);
            spdlog::info(
                "M1_POV_PLAYER_HOST state=BEGIN_ACK immediate=1 physical=THIRDPERSON_EYE session={} host={} epoch={} writer={}",
                identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch);
        } else {
            spdlog::info(
                "M1_POV_PLAYER_HOST state=BEGIN_REQUEST transition=THIRDPERSON_EYE session={} host={} epoch={} writer={}",
                identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch);
        }
        return true;
    }

    bool PlayerFirstPersonHost::End(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept
    {
        if (identity.IsZero() || !SameSessionHostScene(identity) || (!ownsFirstPerson_ && !beginArmed_)) return false;
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera) return false;

        identity_ = identity;
        beginArmed_ = false;
        endArmed_ = false;
        thirdPersonStableSamples_ = 0;

        // Physical state is already native ThirdPerson. Ending POV only retires
        // Cinema's eye-level render overlay; no camera-state transition is needed.
        ownsFirstPerson_ = false;
        Record(HostObservationKind::End, stamp);
        spdlog::info(
            "M1_POV_PLAYER_HOST state=END_ACK immediate=1 physical=THIRDPERSON_EYE session={} host={} epoch={} writer={}",
            identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch);
        return true;
    }

    void PlayerFirstPersonHost::Poll() noexcept
    {
        if (identity_.IsZero() || !beginArmed_) return;
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || !camera->currentState) return;
        const auto stamp = Cinema::Runtime::MainThreadEventPump::GetSingleton().Snapshot().tickCount;

        if (!camera->IsInFirstPerson() && camera->currentState->id == RE::CameraState::kThirdPerson) {
            beginArmed_ = false;
            ownsFirstPerson_ = true;
            Record(HostObservationKind::Begin, stamp);
            spdlog::info(
                "M1_POV_PLAYER_HOST state=BEGIN_ACK immediate=0 physical=THIRDPERSON_EYE session={} host={} epoch={} writer={}",
                identity_.sessionId, identity_.hostId, identity_.sceneEpoch, identity_.writerEpoch);
        }
    }

    void PlayerFirstPersonHost::ForceRelease() noexcept
    {
        const bool hadState = ownsFirstPerson_ || beginArmed_ || endArmed_;
        ownsFirstPerson_ = false;
        beginArmed_ = false;
        endArmed_ = false;
        thirdPersonStableSamples_ = 0;
        identity_ = {};
        if (hadState) spdlog::info("M1_POV_PLAYER_HOST forceRelease=1 physical=THIRDPERSON_EYE");
    }
}
