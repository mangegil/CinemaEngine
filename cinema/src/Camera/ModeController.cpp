#include "Camera/ModeController.h"

namespace Cinema::Camera
{
    namespace
    {
        [[nodiscard]] constexpr bool IsOrbitFamily(CameraModeKind mode) noexcept
        {
            return mode == CameraModeKind::Orbit || mode == CameraModeKind::AutoMotion;
        }

        [[nodiscard]] bool AnyAutoMotionConfigured(const AutoMotionConfig& config) noexcept
        {
            const auto enabled = [](const AutoMotionAxisConfig& axis) noexcept {
                return axis.direction != AutoMotionDirection::Off;
            };
            return enabled(config.orbitX) || enabled(config.orbitY) || enabled(config.panX) ||
                enabled(config.panY) || enabled(config.roll) || enabled(config.zoom) ||
                enabled(config.fov) || enabled(config.move) || enabled(config.rotationX) ||
                enabled(config.rotationY) || config.refocus.enabled;
        }
    }

    bool ModeController::EnterOrbit(const Cinema::Core::CameraPose& seed, const FocusSample& focus) noexcept
    {
        if (active_ && IsOrbitFamily(mode_) && orbit_.Active()) {
            // C11-BF1: Auto Move is a transient Auto Motion translation channel.
            // Leaving Auto Motion for manual Orbit must preserve the visible pose
            // while retiring that channel, otherwise its offset leaks into later
            // Zoom collision ownership and can survive indefinitely in Orbit.
            if (mode_ == CameraModeKind::AutoMotion) {
                orbit_.RebaseAutoMoveForOrbitHandoff();
            }
            mode_ = CameraModeKind::Orbit;
            current_ = orbit_.CurrentPose();
            return true;
        }
        const auto transitionSeed = active_ ? Exit() : seed;
        if (!orbit_.Enter(transitionSeed, focus)) return false;
        mode_ = CameraModeKind::Orbit;
        current_ = orbit_.CurrentPose();
        active_ = true;
        return true;
    }

    bool ModeController::EnterDrone(const Cinema::Core::CameraPose& seed) noexcept
    {
        const auto transitionSeed = active_ ? Exit() : seed;
        if (!drone_.Enter(transitionSeed)) return false;
        drone_.SetTracking(droneTracking_);
        mode_ = CameraModeKind::Drone;
        current_ = drone_.CurrentPose();
        active_ = true;
        return true;
    }

    bool ModeController::EnterAutoMotion(const Cinema::Core::CameraPose& seed, const FocusSample& focus) noexcept
    {
        // Compatibility alias only. Keep it fully functional for older callers/tests,
        // but HF6 UI/runtime no longer need this mode to execute automation.
        if (active_ && IsOrbitFamily(mode_) && orbit_.Active()) {
            mode_ = CameraModeKind::AutoMotion;
            autoMotionOverlayActive_ = true;
            current_ = orbit_.CurrentPose();
            return true;
        }
        const auto transitionSeed = active_ ? Exit() : seed;
        if (!orbit_.Enter(transitionSeed, focus)) return false;
        mode_ = CameraModeKind::AutoMotion;
        autoMotionOverlayActive_ = true;
        current_ = orbit_.CurrentPose();
        active_ = true;
        return true;
    }

    Cinema::Core::CameraPose ModeController::Tick(
        float dt,
        const FocusSample& focus,
        const CameraInputFrame& input,
        const CameraTuning& tuning,
        bool autoOrbit) noexcept
    {
        // Compatibility lane for old deterministic tests/callers. HF6 runtime
        // uses the full-config overload and executes automation inside ORBIT.
        AutoMotionConfig legacy{};
        legacy.orbitX.direction = autoOrbit ? AutoMotionDirection::Positive : AutoMotionDirection::Off;
        legacy.orbitX.limiter = AutoMotionLimiter::Off;
        if (!active_) return current_;
        autoMotionOverlayActive_ = IsOrbitFamily(mode_) && autoOrbit;
        if (IsOrbitFamily(mode_)) current_ = orbit_.Tick(dt, focus, input, tuning, autoOrbit ? legacy : AutoMotionConfig{});
        else if (mode_ == CameraModeKind::Drone) current_ = drone_.Tick(dt, focus, input, tuning);
        return current_;
    }

    Cinema::Core::CameraPose ModeController::Tick(
        float dt,
        const FocusSample& focus,
        const CameraInputFrame& input,
        const CameraTuning& tuning,
        const AutoMotionConfig& autoMotion) noexcept
    {
        if (!active_) return current_;
        autoMotionOverlayActive_ = IsOrbitFamily(mode_) && AnyAutoMotionConfigured(autoMotion);
        if (mode_ == CameraModeKind::Orbit || mode_ == CameraModeKind::AutoMotion) {
            // HF5C-HF6: full Auto Motion executes inside the Orbit host. The
            // legacy AutoMotion enum remains accepted only as a compatibility
            // alias, but is no longer required to run automation.
            if (autoMotionOverlayActive_) {
                current_ = orbit_.Tick(dt, focus, input, tuning, autoMotion);
            } else {
                AutoMotionConfig rotation{};
                rotation.orbitX.direction = orbitAutoX_;
                rotation.orbitX.limiter = AutoMotionLimiter::Off;
                rotation.orbitY.direction = orbitAutoY_;
                rotation.orbitY.limiter = AutoMotionLimiter::Off;
                current_ = orbit_.Tick(dt, focus, input, tuning, rotation);
            }
        } else if (mode_ == CameraModeKind::Drone) {
            autoMotionOverlayActive_ = false;
            current_ = drone_.Tick(dt, focus, input, tuning);
        }
        return current_;
    }

    bool ModeController::ReanchorDiscontinuousFocus(const FocusSample& focus) noexcept
    {
        if(!active_||!IsOrbitFamily(mode_)||!orbit_.Active()||
           !orbit_.ReanchorDiscontinuousFocus(focus))return false;
        current_=orbit_.CurrentPose();
        return true;
    }

    void ModeController::SetDroneTracking(bool enabled) noexcept
    {
        droneTracking_ = enabled;
        if (drone_.Active()) drone_.SetTracking(enabled);
    }

    bool ModeController::AutoZoomCollisionProbeRequired(const AutoMotionAxisConfig& config) const noexcept
    {
        return AutoMotionExecutionActive() && orbit_.AutoZoomCollisionProbeRequired(config);
    }

    Cinema::Core::CameraPose ModeController::ResolveAutoZoomCollision(
        const AutoMotionAxisConfig& config,
        float safeDistance,
        float renderedFov) noexcept
    {
        if (!AutoMotionExecutionActive()) return current_;
        current_ = orbit_.ResolveAutoZoomCollision(config, safeDistance, renderedFov);
        return current_;
    }

    bool ModeController::ConsumeAutoZoomAimBoundaryEdge() noexcept
    {
        return AutoMotionExecutionActive() && orbit_.ConsumeAutoZoomAimBoundaryEdge();
    }

    bool ModeController::AutoMoveCollisionProbeRequired(const AutoMotionAxisConfig& config) const noexcept
    {
        return AutoMotionExecutionActive() && orbit_.AutoMoveCollisionProbeRequired(config);
    }

    bool ModeController::ConsumeAutoMoveAimBoundaryEdge() noexcept
    {
        return AutoMotionExecutionActive() && orbit_.ConsumeAutoMoveAimBoundaryEdge();
    }

    void ModeController::ResolveAutoMoveCollisionBoundary(const AutoMotionAxisConfig& config) noexcept
    {
        if (AutoMotionExecutionActive()) {
            orbit_.ResolveAutoMoveCollisionBoundary(config);
            current_ = orbit_.CurrentPose();
        }
    }

    Cinema::Core::CameraPose ModeController::CommitAutoMoveCollisionPose(
        const Cinema::Core::Vec3& safePosition,
        float renderedFov) noexcept
    {
        if (AutoMotionExecutionActive()) {
            current_ = orbit_.CommitAutoMoveCollisionPose(safePosition, renderedFov);
        }
        return current_;
    }

    Cinema::Core::CameraPose ModeController::CommitRefocusEmergencyPose(
        const Cinema::Core::Vec3& safePosition,
        float renderedFov) noexcept
    {
        if (AutoMotionExecutionActive()) {
            current_ = orbit_.CommitRefocusEmergencyPose(safePosition, renderedFov);
        }
        return current_;
    }

    Cinema::Core::CameraPose ModeController::CommitSurfaceFlowPose(
        const Cinema::Core::Vec3& safePosition,
        const Cinema::Core::Vec3& contactNormal,
        float renderedFov) noexcept
    {
        if (!active_) return current_;
        if (IsOrbitFamily(mode_) && orbit_.Active()) {
            current_ = orbit_.CommitSurfaceFlowPose(safePosition, renderedFov);
        } else if (mode_ == CameraModeKind::Drone && drone_.Active()) {
            current_ = drone_.CommitSurfaceFlowPose(safePosition, contactNormal);
        }
        return current_;
    }

    void ModeController::SetSurfaceFlowOwnership(bool active) noexcept
    {
        if (IsOrbitFamily(mode_) && orbit_.Active()) orbit_.SetSurfaceFlowOwnership(active);
    }

    Cinema::Core::CameraPose ModeController::ReconcileMotionCollision(float renderedFov) noexcept
    {
        if (!active_) return current_;
        if (IsOrbitFamily(mode_) && orbit_.Active()) {
            current_ = orbit_.ReconcileMotionCollision(renderedFov);
        } else if (mode_ == CameraModeKind::Drone && drone_.Active()) {
            current_ = drone_.ReconcileTranslationCollision();
        }
        return current_;
    }

    void ModeController::NotifyCollision(bool collided, bool autoAssistEligible) noexcept
    {
        if (AutoMotionExecutionActive()) orbit_.NotifyCollision(collided, autoAssistEligible);
    }

    Cinema::Core::CameraPose ModeController::Exit() noexcept
    {
        if (!active_) return current_;
        current_ = IsOrbitFamily(mode_) ? orbit_.Exit() : drone_.Exit();
        active_ = false;
        autoMotionOverlayActive_ = false;
        return current_;
    }

    void ModeController::Reset() noexcept
    {
        orbit_.Reset();
        drone_.Reset();
        orbitAutoX_ = AutoMotionDirection::Off;
        orbitAutoY_ = AutoMotionDirection::Off;
        droneTracking_ = false;
        autoMotionOverlayActive_ = false;
        mode_ = CameraModeKind::Orbit;
        current_ = {};
        active_ = false;
    }
}
