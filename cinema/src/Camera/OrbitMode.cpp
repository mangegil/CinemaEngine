#include "Camera/OrbitMode.h"
#include "Camera/OrbitControlBasis.h"
#include "Camera/AutoMotionCollisionLimiterPolicy.h"
#include "Camera/AutoMotionRadialPolicy.h"
#include "Camera/AutoMotionAssistPolicy.h"
#include "Camera/PitchCorrectionState.h"
#include "Camera/CameraAuthorityPolicy.h"
#include "Camera/FocusContinuityPolicy.h"

#include <algorithm>
#include <cmath>

namespace Cinema::Camera
{
    namespace
    {
        constexpr float kPi = 3.14159265358979323846F;
        constexpr float kTwoPi = 2.0F * kPi;
        constexpr float kMinDistance = 32.0F;
        // C9C: generic inner focus/AIM collision envelope for Auto Zoom. It is
        // intentionally target-type agnostic: actor, node, group center or a
        // future arbitrary focus provider all expose one focus point to Orbit.
        // 42 units matches the participant envelope already used by radial world
        // probes, while manual Zoom keeps the older 32-unit hard floor.
        constexpr float kAimCollisionDistance = 42.0F;
        constexpr float kAimCollisionAcquireEpsilon = 0.75F;
        constexpr float kMaxDistance = 4096.0F;
        constexpr float kMinPitch = -1.35F;
        constexpr float kMaxPitch = 1.35F;
        constexpr float kMinFov = 5.0F;
        constexpr float kMaxFov = 150.0F;

        // C6 collision BOUNCE escape search. A simple reverse is given a short
        // grace period first. If contact persists, Cinema scans a continuous
        // tangent route around the obstruction instead of settling into STOP-like
        // behavior. The route grows gradually and is merged into Auto Motion once
        // the corridor clears, so there is no snap back to the blocked trajectory.
        constexpr float kBounceEscapeGraceSeconds = 0.12F;
        constexpr float kBounceEscapePhaseRadiansPerSecond = 2.40F;
        constexpr float kBounceEscapeMaxAngular = 1.0471975512F;  // 60 degrees
        constexpr float kBounceEscapeMaxPan = 160.0F;

        // Proven OCamera behavioral constants. These are intentionally camera-
        // feel values, not ownership/lifecycle policy.
        constexpr float kLegacyOrbitSmoothTime = 0.09F;
        constexpr float kLegacyZoomSmoothTime = 2.0F / 7.0F;     // Zoom.Smoothness=7
        constexpr float kLegacyRootSmoothTime = 2.0F / 10.0F;    // Focus.RootSmoothness=10
        constexpr float kLegacyNodeSmoothTime = 2.0F / 1.5F;     // Focus.NodeOffsetSmoothness=1.5
        constexpr float kLegacyHorizontalToVerticalSensitivity = 0.010F / 0.0035F;

        [[nodiscard]] float SmoothDamp(float current, float target, float& velocity, float smoothTime, float dt) noexcept
        {
            smoothTime = std::max(0.0001F, smoothTime);
            dt = std::max(0.0F, dt);
            const float omega = 2.0F / smoothTime;
            const float x = omega * dt;
            const float decay = 1.0F / (1.0F + x + 0.48F * x * x + 0.235F * x * x * x);
            const float change = current - target;
            const float temporary = (velocity + omega * change) * dt;
            velocity = (velocity - omega * temporary) * decay;
            return target + (change + temporary) * decay;
        }

        [[nodiscard]] float SmoothDampAngle(float current, float target, float& velocity, float smoothTime, float dt) noexcept
        {
            const float shortestDelta = std::remainder(target - current, kTwoPi);
            return SmoothDamp(current, current + shortestDelta, velocity, smoothTime, dt);
        }

        [[nodiscard]] Cinema::Core::Vec3 SmoothDamp(
            const Cinema::Core::Vec3& current,
            const Cinema::Core::Vec3& target,
            Cinema::Core::Vec3& velocity,
            float smoothTime,
            float dt) noexcept
        {
            return {
                SmoothDamp(current.x, target.x, velocity.x, smoothTime, dt),
                SmoothDamp(current.y, target.y, velocity.y, smoothTime, dt),
                SmoothDamp(current.z, target.z, velocity.z, smoothTime, dt)
            };
        }

        [[nodiscard]] Cinema::Core::Vec3 FocusRoot(const FocusSample& focus) noexcept
        {
            return focus.splitValid ? focus.rootCenter : focus.position;
        }

        [[nodiscard]] Cinema::Core::Vec3 FocusOffset(const FocusSample& focus) noexcept
        {
            return focus.splitValid ? focus.nodeOffset : Cinema::Core::Vec3{};
        }

        [[nodiscard]] bool ValidFocus(const FocusSample& focus) noexcept
        {
            if (!focus.valid || !Cinema::Core::IsFinite(focus.position)) return false;
            if (!focus.splitValid) return true;
            return Cinema::Core::IsFinite(focus.rootCenter) && Cinema::Core::IsFinite(focus.nodeOffset);
        }

        [[nodiscard]] float DirectionSign(AutoMotionDirection direction) noexcept
        {
            return direction == AutoMotionDirection::Negative ? -1.0F :
                (direction == AutoMotionDirection::Positive ? 1.0F : 0.0F);
        }

        [[nodiscard]] bool UsesNumericBoundary(AutoMotionBoundary boundary) noexcept
        {
            return boundary == AutoMotionBoundary::Numeric || boundary == AutoMotionBoundary::Both;
        }

        [[nodiscard]] bool UsesCollisionBoundary(AutoMotionBoundary boundary) noexcept
        {
            return boundary == AutoMotionBoundary::Collision || boundary == AutoMotionBoundary::Both;
        }
    }

    Cinema::Core::Vec3 OrbitMode::SmoothedFocus() const noexcept
    {
        return Cinema::Core::Add(smoothedRootCenter_, smoothedNodeOffset_);
    }

    AutoMotionRuntimeSnapshot OrbitMode::AutoMotionSnapshot() const noexcept
    {
        AutoMotionRuntimeSnapshot out{};
        out.orbitX = autoOrbitX_.direction;
        out.orbitY = autoOrbitY_.direction;
        out.panX = autoPanX_.direction;
        out.panY = autoPanY_.direction;
        out.roll = autoRoll_.direction;
        out.zoom = autoZoom_.direction;
        out.fov = autoFov_.direction;
        out.move = autoMove_.direction;
        out.orbitXStopped = autoOrbitX_.stopped;
        out.orbitYStopped = autoOrbitY_.stopped;
        out.panXStopped = autoPanX_.stopped;
        out.panYStopped = autoPanY_.stopped;
        out.rollStopped = autoRoll_.stopped;
        out.zoomStopped = autoZoom_.stopped;
        out.fovStopped = autoFov_.stopped;
        out.moveStopped = autoMove_.stopped;
        out.refocusActive = refocusActive_;
        out.refocusWaiting = refocusWaiting_;
        out.refocusHardTrigger = refocusHardTrigger_;
        out.refocusFrameError = refocusFrameError_;
        out.collisionHit = collisionHitLast_;
        out.revision = autoMotionRevision_;
        return out;
    }

    void OrbitMode::AdvanceAutoAxis(
        AutoMotionAxis axis,
        const AutoMotionAxisConfig& config,
        AutoAxisRuntime& runtime,
        float speed,
        float dt,
        float& value,
        bool collisionHit,
        bool autoAssistEligibleCollision) noexcept
    {
        if (config.commandRevision != runtime.commandRevisionSeen || config.direction != runtime.requestedSeen || !runtime.initialized) {
            runtime.requestedSeen = config.direction;
            runtime.commandRevisionSeen = config.commandRevision;
            runtime.direction = config.direction;
            runtime.center = value;
            runtime.elapsedSeconds = 0.0F;
            runtime.stopped = false;
            runtime.initialized = true;
            ++autoMotionRevision_;
        }

        if (config.direction == AutoMotionDirection::Off) {
            if (runtime.direction != AutoMotionDirection::Off || runtime.stopped) {
                runtime.direction = AutoMotionDirection::Off;
                runtime.stopped = false;
                ++autoMotionRevision_;
            }
            return;
        }
        if (runtime.direction == AutoMotionDirection::Off || runtime.stopped) return;
        if (!Cinema::Core::IsFinite(value) || !Cinema::Core::IsFinite(speed) || !Cinema::Core::IsFinite(config.range)) return;

        // BF11 cooperative Auto Motion: an Orbit axis that has handed the ball to
        // transient Move assist keeps its original direction but pauses progress.
        // The helper owns only temporary radial displacement; it never rewrites
        // the configured Auto Move channel, timer, limiter or command revision.
        if ((autoAssist_.requestPending || autoAssist_.active) && axis == autoAssist_.primaryAxis) {
            return;
        }

        // Collision is a positional camera boundary. Roll changes orientation only,
        // so Roll is intentionally numeric-only even if a malformed caller sends
        // COLLISION/BOTH. Orbit/Pan may opt into collision-driven BOUNCE/STOP.
        if (axis != AutoMotionAxis::Roll && collisionHit && config.limiter != AutoMotionLimiter::Off && UsesCollisionBoundary(config.boundary)) {
            // BF11 first-pass assist scope is intentionally narrow and runtime-
            // provable: radial Orbit collision with BOUNCE asks Move for help
            // before reversing Orbit. Non-Orbit and non-radial collision semantics
            // remain exactly the proven C9/C11 behavior.
            if (autoAssistEligibleCollision && autoAssistCooldownSeconds_ <= 0.0F &&
                config.limiter == AutoMotionLimiter::Bounce &&
                (axis == AutoMotionAxis::OrbitX || axis == AutoMotionAxis::OrbitY)) {
                autoAssist_.primaryAxis = axis;
                autoAssist_.primaryDirection = runtime.direction;
                autoAssist_.helperDirection = AutoMotionDirection::Off;
                autoAssist_.targetOffset = autoAssistMoveOffset_;
                autoAssist_.elapsedSeconds = 0.0F;
                autoAssist_.requestPending = true;
                autoAssist_.active = false;
                autoAssist_.targetReached = false;
                ++autoAssist_.sequence;
                ++autoMotionRevision_;
                return;
            }
            if (config.limiter == AutoMotionLimiter::Bounce) {
                runtime.direction = runtime.direction == AutoMotionDirection::Positive ? AutoMotionDirection::Negative : AutoMotionDirection::Positive;
            } else {
                runtime.direction = AutoMotionDirection::Off;
                runtime.stopped = true;
            }
            ++autoMotionRevision_;
            return;
        }

        const float step = std::max(0.0F, speed) * std::max(0.0F, dt) * DirectionSign(runtime.direction);
        if (step == 0.0F) return;

        if (config.limiter == AutoMotionLimiter::Off || !UsesNumericBoundary(config.boundary)) {
            value += step;
            return;
        }

        const float range = std::max(0.0001F, std::abs(config.range));
        const float minimum = runtime.center - range;
        const float maximum = runtime.center + range;
        const float next = value + step;
        if (next > maximum) {
            value = maximum;
            if (config.limiter == AutoMotionLimiter::Bounce) {
                runtime.direction = AutoMotionDirection::Negative;
            } else {
                runtime.direction = AutoMotionDirection::Off;
                runtime.stopped = true;
            }
            ++autoMotionRevision_;
            return;
        }
        if (next < minimum) {
            value = minimum;
            if (config.limiter == AutoMotionLimiter::Bounce) {
                runtime.direction = AutoMotionDirection::Positive;
            } else {
                runtime.direction = AutoMotionDirection::Off;
                runtime.stopped = true;
            }
            ++autoMotionRevision_;
            return;
        }
        value = next;
    }

    void OrbitMode::AdvanceAutoZoom(
        const AutoMotionAxisConfig& config,
        AutoAxisRuntime& runtime,
        float speed,
        float dt) noexcept
    {
        const bool commandChanged = config.commandRevision != runtime.commandRevisionSeen ||
            config.direction != runtime.requestedSeen || !runtime.initialized;
        if (commandChanged) {
            runtime.requestedSeen = config.direction;
            runtime.commandRevisionSeen = config.commandRevision;
            runtime.direction = config.direction;
            runtime.center = targetDistance_;
            runtime.elapsedSeconds = 0.0F;
            runtime.stopped = false;
            runtime.initialized = true;
            ++autoMotionRevision_;
        }

        if (config.direction == AutoMotionDirection::Off) {
            if (runtime.direction != AutoMotionDirection::Off || runtime.stopped) {
                runtime.direction = AutoMotionDirection::Off;
                runtime.elapsedSeconds = 0.0F;
                runtime.stopped = false;
                ++autoMotionRevision_;
            }
            return;
        }
        if (runtime.direction == AutoMotionDirection::Off || runtime.stopped) return;
        if (!Cinema::Core::IsFinite(speed) || !Cinema::Core::IsFinite(config.range)) return;

        const bool limited = config.limiter != AutoMotionLimiter::Off;
        const float frame = std::max(0.0F, dt);
        // Zoom intentionally uses a duration boundary rather than a distance
        // range. Numeric=Timer and Both=Timer+Collision for this axis only.
        if (limited && UsesNumericBoundary(config.boundary)) {
            const float timerSeconds = std::clamp(std::abs(config.range), 0.1F, 60.0F);
            runtime.elapsedSeconds += frame;
            if (runtime.elapsedSeconds >= timerSeconds) {
                runtime.elapsedSeconds = 0.0F;
                if (config.limiter == AutoMotionLimiter::Bounce) {
                    runtime.direction = runtime.direction == AutoMotionDirection::Positive ?
                        AutoMotionDirection::Negative : AutoMotionDirection::Positive;
                } else {
                    runtime.direction = AutoMotionDirection::Off;
                    runtime.stopped = true;
                }
                ++autoMotionRevision_;
                return;
            }
        }

        const float step = std::max(0.0F, speed) * frame * DirectionSign(runtime.direction);
        if (step == 0.0F) return;
        targetDistance_ = std::clamp(targetDistance_ + step, kMinDistance, kMaxDistance);
    }

    void OrbitMode::AdvanceAutoFov(
        const AutoMotionAxisConfig& config,
        AutoAxisRuntime& runtime,
        float speed,
        float dt,
        float& fov) noexcept
    {
        const bool commandChanged = config.commandRevision != runtime.commandRevisionSeen ||
            config.direction != runtime.requestedSeen || !runtime.initialized;
        if (commandChanged) {
            runtime.requestedSeen = config.direction;
            runtime.commandRevisionSeen = config.commandRevision;
            runtime.direction = config.direction;
            runtime.center = fov;
            runtime.elapsedSeconds = 0.0F;
            runtime.stopped = false;
            runtime.initialized = true;
            ++autoMotionRevision_;
        }

        if (config.direction == AutoMotionDirection::Off) {
            if (runtime.direction != AutoMotionDirection::Off || runtime.stopped) {
                runtime.direction = AutoMotionDirection::Off;
                runtime.elapsedSeconds = 0.0F;
                runtime.stopped = false;
                ++autoMotionRevision_;
            }
            return;
        }
        if (runtime.direction == AutoMotionDirection::Off || runtime.stopped) return;
        if (!Cinema::Core::IsFinite(speed) || !Cinema::Core::IsFinite(config.range) || !Cinema::Core::IsFinite(fov)) return;

        // C10: FoV has exactly one limiter source: elapsed time. Collision,
        // Surface Flow and radial Zoom ownership are intentionally irrelevant to
        // this lens-only channel. OFF disables the timer but hard FoV safety
        // clamping remains enforced by the camera contract.
        const float frame = std::max(0.0F, dt);
        if (config.limiter != AutoMotionLimiter::Off) {
            const float timerSeconds = std::clamp(std::abs(config.range), 0.1F, 60.0F);
            runtime.elapsedSeconds += frame;
            if (runtime.elapsedSeconds >= timerSeconds) {
                runtime.elapsedSeconds = 0.0F;
                if (config.limiter == AutoMotionLimiter::Bounce) {
                    runtime.direction = runtime.direction == AutoMotionDirection::Positive ?
                        AutoMotionDirection::Negative : AutoMotionDirection::Positive;
                } else {
                    runtime.direction = AutoMotionDirection::Off;
                    runtime.stopped = true;
                }
                ++autoMotionRevision_;
                return;
            }
        }

        const float step = std::max(0.0F, speed) * frame * DirectionSign(runtime.direction);
        if (step == 0.0F) return;
        fov = std::clamp(fov + step, kMinFov, kMaxFov);
    }

    void OrbitMode::AdvanceAutoMove(
        const AutoMotionAxisConfig& config,
        AutoAxisRuntime& runtime,
        float speed,
        float dt) noexcept
    {
        const bool commandChanged = config.commandRevision != runtime.commandRevisionSeen ||
            config.direction != runtime.requestedSeen || !runtime.initialized;
        if (commandChanged) {
            runtime.requestedSeen = config.direction;
            runtime.commandRevisionSeen = config.commandRevision;
            runtime.direction = config.direction;
            runtime.center = autoMoveOffset_;
            runtime.elapsedSeconds = 0.0F;
            runtime.stopped = false;
            runtime.initialized = true;
            ++autoMotionRevision_;
        }

        if (config.direction == AutoMotionDirection::Off) {
            if (runtime.direction != AutoMotionDirection::Off || runtime.stopped) {
                runtime.direction = AutoMotionDirection::Off;
                runtime.elapsedSeconds = 0.0F;
                runtime.stopped = false;
                ++autoMotionRevision_;
            }
            return;
        }
        if (runtime.direction == AutoMotionDirection::Off || runtime.stopped) return;
        if (!Cinema::Core::IsFinite(speed) || !Cinema::Core::IsFinite(config.range) || !Cinema::Core::IsFinite(autoMoveOffset_)) return;

        const float frame = std::max(0.0F, dt);
        const bool limited = config.limiter != AutoMotionLimiter::Off;
        if (limited && UsesNumericBoundary(config.boundary)) {
            const float timerSeconds = std::clamp(std::abs(config.range), 0.1F, 60.0F);
            runtime.elapsedSeconds += frame;
            if (runtime.elapsedSeconds >= timerSeconds) {
                runtime.elapsedSeconds = 0.0F;
                if (config.limiter == AutoMotionLimiter::Bounce) {
                    runtime.direction = runtime.direction == AutoMotionDirection::Positive ?
                        AutoMotionDirection::Negative : AutoMotionDirection::Positive;
                } else {
                    runtime.direction = AutoMotionDirection::Off;
                    runtime.stopped = true;
                }
                ++autoMotionRevision_;
                return;
            }
        }

        const float step = std::max(0.0F, speed) * frame * DirectionSign(runtime.direction);
        if (step == 0.0F) return;

        // C11 keeps physical translation separate from Orbit distance. Positive
        // offset is AWAY from the AIM pivot; negative is CLOSER. Hard camera
        // safety still prevents crossing the focus point even with limiter OFF.
        const float minimumOffset = kMinDistance - distance_ - autoAssistMoveOffset_;
        const float maximumOffset = kMaxDistance - distance_ - autoAssistMoveOffset_;
        autoMoveOffset_ = std::clamp(autoMoveOffset_ + step, minimumOffset, maximumOffset);

        // Collision-limited CLOSER uses the same target-type agnostic AIM
        // envelope as Auto Zoom, but the response belongs to the Move channel.
        autoMoveAimBoundaryEdge_ = false;
        if (runtime.direction == AutoMotionDirection::Negative && limited &&
            UsesCollisionBoundary(config.boundary) &&
            distance_ + autoMoveOffset_ + autoAssistMoveOffset_ <= kAimCollisionDistance + kAimCollisionAcquireEpsilon) {
            // Detection is intentionally deferred. PlayerCameraBackend must sweep
            // the full CLOSER segment first so nearer world geometry wins over the
            // AIM envelope when both boundaries are crossed in the same frame.
            autoMoveOffset_ = kAimCollisionDistance - distance_ - autoAssistMoveOffset_;
            autoMoveAimBoundaryEdge_ = true;
        }
    }

    void OrbitMode::AdvanceAutoMoveAssist(float speed, float dt) noexcept
    {
        if (!autoAssist_.active || autoAssist_.targetReached) return;
        if (autoAssist_.helperDirection == AutoMotionDirection::Off) return;
        if (!Cinema::Core::IsFinite(autoAssistMoveOffset_) || !Cinema::Core::IsFinite(autoAssist_.targetOffset)) return;

        const float frame = std::max(0.0F, dt);
        autoAssist_.elapsedSeconds += frame;
        const float passSpeed = std::abs(autoAssist_.targetOffset) /
            std::max(0.05F, AutoMotionAssistPolicy::kPreferredAssistSeconds);
        const float unitsPerSecond = std::clamp(
            std::max(std::max(0.0F, speed), passSpeed),
            AutoMotionAssistPolicy::kMinAssistSpeed,
            AutoMotionAssistPolicy::kMaxAssistSpeed);
        const float maxStep = unitsPerSecond * frame;
        const float remaining = autoAssist_.targetOffset - autoAssistMoveOffset_;
        if (std::abs(remaining) <= AutoMotionAssistPolicy::kTargetEpsilon) {
            autoAssistMoveOffset_ = autoAssist_.targetOffset;
            autoAssist_.targetReached = true;
            return;
        }

        const float step = std::clamp(remaining, -maxStep, maxStep);
        autoAssistMoveOffset_ += step;
        const float composedRadius = distance_ + autoMoveOffset_ + autoAssistMoveOffset_;
        if (autoAssist_.helperDirection == AutoMotionDirection::Negative) {
            const float startRadius = distance_ + autoMoveOffset_;
            const float floor = AutoMotionAssistPolicy::FramingFloor(startRadius);
            if (composedRadius < floor) {
                autoAssistMoveOffset_ += floor - composedRadius;
                autoAssist_.targetOffset = autoAssistMoveOffset_;
                autoAssist_.targetReached = true;
            }
        }

        if (autoAssist_.elapsedSeconds >= AutoMotionAssistPolicy::kMaxAssistSeconds) {
            autoAssist_.targetReached = true;
        } else if (std::abs(autoAssist_.targetOffset - autoAssistMoveOffset_) <= AutoMotionAssistPolicy::kTargetEpsilon) {
            autoAssistMoveOffset_ = autoAssist_.targetOffset;
            autoAssist_.targetReached = true;
        }
    }

    OrbitMode::AutoAxisRuntime* OrbitMode::AutoAxisRuntimeFor(AutoMotionAxis axis) noexcept
    {
        switch (axis) {
        case AutoMotionAxis::OrbitX: return &autoOrbitX_;
        case AutoMotionAxis::OrbitY: return &autoOrbitY_;
        case AutoMotionAxis::PanX: return &autoPanX_;
        case AutoMotionAxis::PanY: return &autoPanY_;
        case AutoMotionAxis::Roll: return &autoRoll_;
        case AutoMotionAxis::Zoom: return &autoZoom_;
        case AutoMotionAxis::Fov: return &autoFov_;
        case AutoMotionAxis::Move: return &autoMove_;
        default: return nullptr;
        }
    }

    void OrbitMode::FoldAutoMotionAssistIntoBase() noexcept
    {
        if (!Cinema::Core::IsFinite(autoAssistMoveOffset_) || std::abs(autoAssistMoveOffset_) <= 0.0001F) {
            autoAssistMoveOffset_ = 0.0F;
            return;
        }

        // Preserve the rendered radius while retiring the helper lane. Auto Move
        // remains untouched; this is equivalent to the midfielder returning the
        // ball to Orbit from a newly opened radial lane.
        distance_ = std::clamp(distance_ + autoAssistMoveOffset_, kMinDistance, kMaxDistance);
        targetDistance_ = std::clamp(targetDistance_ + autoAssistMoveOffset_, kMinDistance, kMaxDistance);
        distanceVelocity_ = 0.0F;
        autoAssistMoveOffset_ = 0.0F;
    }

    void OrbitMode::BounceAutoMotionAssistPrimary() noexcept
    {
        if (auto* runtime = AutoAxisRuntimeFor(autoAssist_.primaryAxis)) {
            if (runtime->direction != AutoMotionDirection::Off && !runtime->stopped) {
                runtime->direction = runtime->direction == AutoMotionDirection::Positive ?
                    AutoMotionDirection::Negative : AutoMotionDirection::Positive;
            }
        }
    }

    AutoMotionAssistRequest OrbitMode::AutoMotionAssistRequestState() const noexcept
    {
        AutoMotionAssistRequest out{};
        out.primaryAxis = autoAssist_.primaryAxis;
        out.primaryDirection = autoAssist_.primaryDirection;
        out.sequence = autoAssist_.sequence;
        out.valid = autoAssist_.requestPending;
        return out;
    }

    AutoMotionAssistSnapshot OrbitMode::AutoMotionAssistState() const noexcept
    {
        AutoMotionAssistSnapshot out{};
        out.primaryAxis = autoAssist_.primaryAxis;
        out.primaryDirection = autoAssist_.primaryDirection;
        out.helperDirection = autoAssist_.helperDirection;
        out.offset = autoAssistMoveOffset_;
        out.targetOffset = autoAssist_.targetOffset;
        out.elapsedSeconds = autoAssist_.elapsedSeconds;
        out.sequence = autoAssist_.sequence;
        out.requestPending = autoAssist_.requestPending;
        out.active = autoAssist_.active;
        out.targetReached = autoAssist_.targetReached;
        return out;
    }

    bool OrbitMode::BeginAutoMoveAssist(
        const AutoMotionAssistRequest& request,
        AutoMotionDirection helperDirection,
        float targetComposedRadius) noexcept
    {
        if (!active_ || !request.valid || !autoAssist_.requestPending || request.sequence != autoAssist_.sequence) return false;
        if (request.primaryAxis != AutoMotionAxis::OrbitX && request.primaryAxis != AutoMotionAxis::OrbitY) return false;
        if (helperDirection == AutoMotionDirection::Off || !Cinema::Core::IsFinite(targetComposedRadius)) return false;

        const float sourceRadius = distance_ + autoMoveOffset_;
        if (!Cinema::Core::IsFinite(sourceRadius)) return false;
        const float targetRadius = std::clamp(targetComposedRadius, kMinDistance, kMaxDistance);
        if (helperDirection == AutoMotionDirection::Negative &&
            !AutoMotionAssistPolicy::CloserRadiusAllowed(targetRadius, sourceRadius)) {
            return false;
        }

        autoAssist_.primaryAxis = request.primaryAxis;
        autoAssist_.primaryDirection = request.primaryDirection;
        autoAssist_.helperDirection = helperDirection;
        autoAssist_.targetOffset = targetRadius - sourceRadius;
        autoAssist_.elapsedSeconds = 0.0F;
        autoAssist_.requestPending = false;
        autoAssist_.active = true;
        autoAssist_.targetReached = std::abs(autoAssist_.targetOffset - autoAssistMoveOffset_) <= AutoMotionAssistPolicy::kTargetEpsilon;
        ++autoMotionRevision_;
        return true;
    }

    void OrbitMode::CompleteAutoMotionAssist(bool bouncePrimary) noexcept
    {
        if (!autoAssist_.requestPending && !autoAssist_.active) return;
        FoldAutoMotionAssistIntoBase();
        if (bouncePrimary) BounceAutoMotionAssistPrimary();
        autoAssistCooldownSeconds_ = bouncePrimary ? 0.75F : 0.20F;
        // Re-arm the collision edge against the post-assist pose. If the route is
        // still blocked, the normal fallback can react next tick instead of the
        // old contact latch silently swallowing the hand-back.
        collisionHitLast_ = false;
        collisionHitPending_ = false;
        collisionAssistEligiblePending_ = false;
        autoAssist_.requestPending = false;
        autoAssist_.active = false;
        autoAssist_.targetReached = false;
        autoAssist_.helperDirection = AutoMotionDirection::Off;
        autoAssist_.targetOffset = 0.0F;
        autoAssist_.elapsedSeconds = 0.0F;
        ++autoMotionRevision_;
    }

    void OrbitMode::CancelAutoMotionAssistPreservePose() noexcept
    {
        CompleteAutoMotionAssist(false);
    }

    void OrbitMode::AdvanceAutoRefocus(
        const AutoRefocusConfig& config,
        float dt,
        float renderedFov) noexcept
    {
        const float frame = std::clamp(dt, 0.0F, 0.1F);
        const float composedDistance = std::clamp(distance_ + autoMoveOffset_ + autoAssistMoveOffset_, kMinDistance, kMaxDistance);
        const float safeFov = std::clamp(renderedFov, 10.0F, 140.0F);
        const float halfSpan = std::max(1.0F, composedDistance * std::tan(safeFov * (kPi / 360.0F)));

        // Re-Focus watches the framing owners, not its own correction. This avoids
        // an acquire/release loop where a successful correction would immediately
        // make the supervisor think the source framing had repaired itself.
        const float sourceHorizontal = panHorizontal_ + autoPanHorizontal_ + bounceEscape_.panHorizontal;
        const float sourceVertical = panVertical_ + autoPanVertical_ + bounceEscape_.panVertical;
        refocusFrameError_ = std::max(std::abs(sourceHorizontal), std::abs(sourceVertical)) / halfSpan;
        if (!Cinema::Core::IsFinite(refocusFrameError_)) refocusFrameError_ = 0.0F;

        const float soft = std::clamp(config.softFrameThreshold, 0.05F, 4.0F);
        const float configuredHard = std::max(soft, std::clamp(config.hardFrameThreshold, 0.05F, 8.0F));
        // BF9 authority rule: Re-Focus may be configured to take over earlier,
        // but never later than the actual visible frame edge. A target that has
        // already left frame cannot wait behind Collision/Surface Nav.
        const float hard = Cinema::Camera::CameraAuthorityPolicy::ImmediateRefocusThreshold(configuredHard);
        const float release = std::min(soft, std::clamp(config.releaseFrameThreshold, 0.0F, 2.0F));
        const float delay = std::clamp(config.delaySeconds, 0.0F, 30.0F);
        const float smooth = std::clamp(config.smoothTimeSeconds, 0.05F, 5.0F);

        bool changed = false;

        // C12A-BF10: manual camera control is absolute authority over Re-Focus.
        // OCamera's manual-override behavior cancels automatic targets instead of
        // letting them counter-steer the user. Preserve the currently rendered
        // composition exactly by folding any visible Re-Focus Pan correction into
        // base Pan, then retire the automatic correction/state. The backend keeps
        // this override alive through its short user-idle hysteresis window.
        if (refocusVisibilityUserOverride_) {
            const bool hadCorrection = std::abs(refocusPanHorizontal_) > 0.0001F ||
                std::abs(refocusPanVertical_) > 0.0001F;
            if (hadCorrection) {
                panHorizontal_ += refocusPanHorizontal_;
                panVertical_ += refocusPanVertical_;
            }
            if (hadCorrection || refocusActive_ || refocusWaiting_ || refocusOutsideSeconds_ > 0.0F) {
                changed = true;
            }
            refocusPanHorizontal_ = 0.0F;
            refocusPanVertical_ = 0.0F;
            refocusPanHorizontalVelocity_ = 0.0F;
            refocusPanVerticalVelocity_ = 0.0F;
            refocusActive_ = false;
            refocusWaiting_ = false;
            refocusHardTrigger_ = false;
            refocusOutsideSeconds_ = 0.0F;

            const float userSourceHorizontal = panHorizontal_ + autoPanHorizontal_ + bounceEscape_.panHorizontal;
            const float userSourceVertical = panVertical_ + autoPanVertical_ + bounceEscape_.panVertical;
            refocusFrameError_ = std::max(std::abs(userSourceHorizontal), std::abs(userSourceVertical)) / halfSpan;
            if (!Cinema::Core::IsFinite(refocusFrameError_)) refocusFrameError_ = 0.0F;
            if (changed) ++autoMotionRevision_;
            return;
        }

        if (!config.enabled) {
            if (refocusActive_ || refocusWaiting_ || refocusOutsideSeconds_ > 0.0F) changed = true;
            refocusActive_ = false;
            refocusWaiting_ = false;
            refocusHardTrigger_ = false;
            refocusOutsideSeconds_ = 0.0F;
        } else if (refocusActive_) {
            // Keep ownership until the rendered correction itself has restored
            // composition. Source-only error cannot release Re-Focus because Auto
            // Motion is intentionally frozen while this supervisor owns framing.
        } else if (refocusFrameError_ >= hard) {
            refocusActive_ = true;
            refocusWaiting_ = false;
            refocusHardTrigger_ = true;
            refocusOutsideSeconds_ = delay;
            changed = true;
        } else if (refocusFrameError_ >= soft) {
            refocusOutsideSeconds_ += frame;
            if (!refocusWaiting_) {
                refocusWaiting_ = true;
                changed = true;
            }
            if (refocusOutsideSeconds_ + 0.0001F >= delay) {
                refocusActive_ = true;
                refocusWaiting_ = false;
                refocusHardTrigger_ = false;
                changed = true;
            }
        } else {
            if (refocusWaiting_ || refocusOutsideSeconds_ > 0.0F) changed = true;
            refocusWaiting_ = false;
            refocusHardTrigger_ = false;
            refocusOutsideSeconds_ = 0.0F;
        }

        const float targetHorizontal = refocusActive_ ? -sourceHorizontal : 0.0F;
        const float targetVertical = refocusActive_ ? -sourceVertical : 0.0F;
        refocusPanHorizontal_ = SmoothDamp(
            refocusPanHorizontal_, targetHorizontal, refocusPanHorizontalVelocity_, smooth, frame);
        refocusPanVertical_ = SmoothDamp(
            refocusPanVertical_, targetVertical, refocusPanVerticalVelocity_, smooth, frame);

        // BF9 correctly gave Re-Focus authority, but it never handed authority
        // back: frameError deliberately measures source Pan without the temporary
        // correction, so a frozen Auto Motion source could never satisfy release.
        // BF10 commits the recovered rendered composition into base Pan. This is
        // a pose-preserving rebase: before = base + auto + correction, after =
        // (base + correction) + auto. Auto axis runtime/direction/timers are left
        // untouched and resume on the next tick.
        if (config.enabled && refocusActive_) {
            const float renderedHorizontal = sourceHorizontal + refocusPanHorizontal_;
            const float renderedVertical = sourceVertical + refocusPanVertical_;
            float renderedFrameError =
                std::max(std::abs(renderedHorizontal), std::abs(renderedVertical)) / halfSpan;
            if (!Cinema::Core::IsFinite(renderedFrameError)) renderedFrameError = 0.0F;
            if (renderedFrameError <= release) {
                panHorizontal_ += refocusPanHorizontal_;
                panVertical_ += refocusPanVertical_;
                refocusPanHorizontal_ = 0.0F;
                refocusPanVertical_ = 0.0F;
                refocusPanHorizontalVelocity_ = 0.0F;
                refocusPanVerticalVelocity_ = 0.0F;
                refocusFrameError_ = renderedFrameError;
                refocusActive_ = false;
                refocusWaiting_ = false;
                refocusHardTrigger_ = false;
                refocusOutsideSeconds_ = 0.0F;
                changed = true;
            }
        }

        if (!refocusActive_ && !refocusWaiting_ &&
            std::abs(refocusPanHorizontal_) < 0.001F && std::abs(refocusPanVertical_) < 0.001F) {
            refocusPanHorizontal_ = 0.0F;
            refocusPanVertical_ = 0.0F;
            refocusPanHorizontalVelocity_ = 0.0F;
            refocusPanVerticalVelocity_ = 0.0F;
        }
        if (changed) ++autoMotionRevision_;
    }

    void OrbitMode::AdvanceRefocusVisibility(const AutoRefocusConfig& config, float dt) noexcept
    {
        const float frame = std::clamp(dt, 0.0F, 0.1F);
        const float smooth = std::clamp(config.visibilitySmoothTimeSeconds, 0.08F, 5.0F);
        const bool enabled = config.enabled && config.visibilityEnabled;

        // C12A-BF2: while the user is actively steering the camera, visibility
        // recovery must not counter-steer. Preserve the currently rendered
        // recovery correction exactly; backend policy resumes it only after an
        // idle hysteresis window.
        if (refocusVisibilityUserOverride_) {
            refocusVisibilityYawVelocity_ = 0.0F;
            refocusVisibilityPitchVelocity_ = 0.0F;
            return;
        }

        const float sourceYaw = yaw_ + autoYawOffset_ + bounceEscape_.yawOffset;
        const float sourcePitch = pitch_ + autoPitchOffset_ + bounceEscape_.pitchOffset;
        float targetYawOffset = 0.0F;
        float targetPitchOffset = 0.0F;
        if (enabled && refocusVisibilityTargetValid_) {
            targetYawOffset = std::remainder(refocusVisibilityTargetWorldYaw_ - sourceYaw, kTwoPi);
            targetPitchOffset = std::clamp(
                refocusVisibilityTargetWorldPitch_ - sourcePitch,
                -kMaxPitch,
                kMaxPitch);
        }

        refocusVisibilityYawOffset_ = std::remainder(
            SmoothDampAngle(
                refocusVisibilityYawOffset_, targetYawOffset, refocusVisibilityYawVelocity_, smooth, frame),
            kTwoPi);
        refocusVisibilityPitchOffset_ = std::clamp(
            SmoothDamp(
                refocusVisibilityPitchOffset_, targetPitchOffset, refocusVisibilityPitchVelocity_, smooth, frame),
            -kMaxPitch, kMaxPitch);

        if ((!enabled || !refocusVisibilityTargetValid_) &&
            std::abs(refocusVisibilityYawOffset_) < 0.0005F &&
            std::abs(refocusVisibilityPitchOffset_) < 0.0005F) {
            refocusVisibilityYawOffset_ = 0.0F;
            refocusVisibilityPitchOffset_ = 0.0F;
            refocusVisibilityYawVelocity_ = 0.0F;
            refocusVisibilityPitchVelocity_ = 0.0F;
        }
    }

    void OrbitMode::SetRefocusVisibilityTargetWorld(float yaw, float pitch) noexcept
    {
        if (!active_ || !Cinema::Core::IsFinite(yaw) || !Cinema::Core::IsFinite(pitch)) return;
        refocusVisibilityTargetWorldYaw_ = std::remainder(yaw, kTwoPi);
        refocusVisibilityTargetWorldPitch_ = std::clamp(pitch, kMinPitch, kMaxPitch);
        refocusVisibilityTargetValid_ = true;
        ++autoMotionRevision_;
    }

    void OrbitMode::ReleaseRefocusVisibilityTarget() noexcept
    {
        if (refocusVisibilityTargetValid_) {
            refocusVisibilityTargetValid_ = false;
            ++autoMotionRevision_;
        }
    }

    void OrbitMode::ClearRefocusVisibilityImmediate() noexcept
    {
        refocusVisibilityTargetValid_ = false;
        refocusVisibilityYawOffset_ = 0.0F;
        refocusVisibilityPitchOffset_ = 0.0F;
        refocusVisibilityYawVelocity_ = 0.0F;
        refocusVisibilityPitchVelocity_ = 0.0F;
        refocusVisibilityTargetWorldYaw_ = 0.0F;
        refocusVisibilityTargetWorldPitch_ = 0.0F;
    }

    Cinema::Core::CameraPose OrbitMode::CommitRefocusVisibilityCorrection() noexcept
    {
        if (!active_) return current_;

        // BF6 transactional recovery commit. Fold exactly one accepted recovery
        // shot into the Orbit base frame, then retire the temporary visibility
        // correction before Auto Motion is allowed to resume. This prevents
        // repeated RECOVERY_BLOCKED targets from accumulating hidden yaw/pitch.
        yaw_ = std::remainder(yaw_ + refocusVisibilityYawOffset_, kTwoPi);
        pitch_ = std::clamp(pitch_ + refocusVisibilityPitchOffset_, kMinPitch, kMaxPitch);
        targetYaw_ = yaw_;
        targetPitch_ = pitch_;
        yawVelocity_ = 0.0F;
        pitchVelocity_ = 0.0F;
        ClearRefocusVisibilityImmediate();
        ++autoMotionRevision_;

        const auto basePose = Solve(
            SmoothedFocus(),
            current_.sceneEpoch,
            std::clamp(current_.fovDegrees, kMinFov, kMaxFov),
            PitchCorrectionEnabled());
        current_ = ApplyAutoMoveTranslation(basePose, autoMoveOffset_ + autoAssistMoveOffset_);
        if (!ValidatePose(current_)) active_ = false;
        return current_;
    }

    Cinema::Core::CameraPose OrbitMode::CommitRefocusEmergencyPose(
        const Cinema::Core::Vec3& safePosition,
        float renderedFov) noexcept
    {
        const auto recoveryAnchor = SmoothedFocus();
        if (!active_ || !Cinema::Core::IsFinite(safePosition) ||
            !Cinema::Core::IsFinite(recoveryAnchor)) {
            return current_;
        }

        // Emergency Re-Focus retires Pan/Auto Pan below, therefore its source
        // of truth must be the semantic actor/node focus rather than the old
        // panned collision pivot. This makes preflight/final validation and the
        // committed pose describe the same world-space camera position.
        const auto look = Cinema::Core::Subtract(recoveryAnchor, safePosition);
        const float resolvedDistance = Cinema::Core::Length(look);
        if (!Cinema::Core::IsFinite(resolvedDistance) || resolvedDistance < kMinDistance ||
            resolvedDistance > kMaxDistance) {
            return current_;
        }

        const float inv = 1.0F / resolvedDistance;
        const Cinema::Core::Vec3 forward{ look.x * inv, look.y * inv, look.z * inv };
        const float finalYaw = std::atan2(forward.x, forward.y);
        const float finalPitch = -std::asin(std::clamp(forward.z, -1.0F, 1.0F));

        // C12A-BF1 emergency fallback is a one-shot ownership rebase, not a
        // rendered-only teleport. Retire spatial automation offsets so the new
        // safe pose becomes the next frame's real source state. External Auto
        // Motion commands remain configured and reinitialize from this pose once
        // the visibility supervisor releases its temporary hold.
        ClearRefocusVisibilityImmediate();
        ResetBounceEscape();
        autoYawOffset_ = 0.0F;
        autoPitchOffset_ = 0.0F;
        autoOrbitLogicalX_ = 0.0F;
        autoOrbitLogicalY_ = 0.0F;
        autoPanHorizontal_ = 0.0F;
        autoPanVertical_ = 0.0F;
        autoMoveOffset_ = 0.0F;
        autoAssistMoveOffset_ = 0.0F;
        autoAssist_ = {};
        autoAssistCooldownSeconds_ = 0.0F;
        autoOrbitX_ = {};
        autoOrbitY_ = {};
        autoPanX_ = {};
        autoPanY_ = {};
        autoZoom_ = {};
        autoMove_ = {};
        autoMoveProbeStart_ = {};
        autoMoveProbeValid_ = false;
        autoZoomAimBoundaryEdge_ = false;
        autoMoveAimBoundaryEdge_ = false;
        collisionHitPending_ = false;
        collisionAssistEligiblePending_ = false;

        panHorizontal_ = 0.0F;
        panVertical_ = 0.0F;
        refocusPanHorizontal_ = 0.0F;
        refocusPanVertical_ = 0.0F;
        refocusPanHorizontalVelocity_ = 0.0F;
        refocusPanVerticalVelocity_ = 0.0F;
        refocusOutsideSeconds_ = 0.0F;
        refocusFrameError_ = 0.0F;
        refocusActive_ = false;
        refocusWaiting_ = false;
        refocusHardTrigger_ = false;

        yaw_ = std::remainder(finalYaw, kTwoPi);
        pitch_ = std::clamp(finalPitch, kMinPitch, kMaxPitch);
        targetYaw_ = yaw_;
        targetPitch_ = pitch_;
        yawVelocity_ = 0.0F;
        pitchVelocity_ = 0.0F;
        distance_ = std::clamp(resolvedDistance, kMinDistance, kMaxDistance);
        targetDistance_ = distance_;
        distanceVelocity_ = 0.0F;

        const auto basePose = Solve(
            SmoothedFocus(), current_.sceneEpoch,
            std::clamp(renderedFov, kMinFov, kMaxFov), PitchCorrectionEnabled());
        current_ = basePose;
        if (!ValidatePose(current_)) active_ = false;
        ++autoMotionRevision_;
        return current_;
    }

    Cinema::Core::Vec3 OrbitMode::RefocusVisibilitySourcePosition() const noexcept
    {
        if (!active_ || !Cinema::Core::IsFinite(collisionAnchor_)) return current_.position;
        const float finalYaw = yaw_ + autoYawOffset_ + bounceEscape_.yawOffset;
        const float finalPitch = pitch_ + autoPitchOffset_ + bounceEscape_.pitchOffset;
        const float cp = std::cos(finalPitch);
        const Cinema::Core::Vec3 forward{
            std::sin(finalYaw) * cp,
            std::cos(finalYaw) * cp,
            -std::sin(finalPitch)
        };
        const float composedDistance = std::clamp(distance_ + autoMoveOffset_ + autoAssistMoveOffset_, kMinDistance, kMaxDistance);
        return Cinema::Core::Subtract(collisionAnchor_, Cinema::Core::Scale(forward, composedDistance));
    }

    Cinema::Core::CameraPose OrbitMode::ApplyAutoMoveTranslation(
        Cinema::Core::CameraPose pose,
        float offset) const noexcept
    {
        if (!ValidatePose(pose) || !Cinema::Core::IsFinite(collisionAnchor_) || !Cinema::Core::IsFinite(offset)) return pose;
        const auto look = Cinema::Core::Subtract(collisionAnchor_, pose.position);
        const float distance = Cinema::Core::Length(look);
        if (!Cinema::Core::IsFinite(distance) || distance <= 0.001F) return pose;
        const auto forward = Cinema::Core::Scale(look, 1.0F / distance);
        pose.position = Cinema::Core::Subtract(pose.position, Cinema::Core::Scale(forward, offset));
        return pose;
    }

    Cinema::Core::CameraPose OrbitMode::Solve(
        const Cinema::Core::Vec3& stableFocus,
        Cinema::Core::SceneEpoch sceneEpoch,
        float fov,
        bool pitchCorrectionActive) const noexcept
    {
        Cinema::Core::CameraPose out{};
        if (!Cinema::Core::IsFinite(stableFocus)) return out;

        const float finalYaw = yaw_ + autoYawOffset_ + bounceEscape_.yawOffset + refocusVisibilityYawOffset_;
        const float finalPitch = pitch_ + autoPitchOffset_ + bounceEscape_.pitchOffset + refocusVisibilityPitchOffset_;
        const float cp = std::cos(finalPitch);
        const float sp = std::sin(finalPitch);
        const float sy = std::sin(finalYaw);
        const float cy = std::cos(finalYaw);
        const Cinema::Core::Vec3 forward{ sy * cp, cy * cp, -sp };
        const Cinema::Core::Vec3 right{ cy, -sy, 0.0F };
        const Cinema::Core::Vec3 up{ sy * sp, cy * sp, cp };
        const auto persistentPan = Cinema::Core::Add(
            Cinema::Core::Scale(right, panHorizontal_ + autoPanHorizontal_ + bounceEscape_.panHorizontal + refocusPanHorizontal_),
            Cinema::Core::Scale(up, panVertical_ + autoPanVertical_ + bounceEscape_.panVertical + refocusPanVertical_));
        const auto pivot = Cinema::Core::Add(stableFocus, persistentPan);
        collisionAnchor_ = pivot;
        const auto position = Cinema::Core::Subtract(pivot, Cinema::Core::Scale(forward, distance_));

        const auto look = Cinema::Core::Subtract(pivot, position);
        const float horizontal = std::sqrt(look.x * look.x + look.y * look.y);
        const float lookYaw = std::atan2(look.x, look.y);
        const float lookPitch = -std::atan2(look.z, horizontal);

        EulerPose euler{};
        euler.position = position;
        // C5-BF1: Pitch Correction is an orientation-only Auto Orbit Y option.
        // OFF keeps the exact C4 look-at branch. ON keeps the source yaw/pitch
        // continuous through the vertical pole, so the 180-degree equivalent
        // Euler remap becomes a visible rotation instead of a one-frame blink.
        // Position, pan, zoom, collision anchor and manual control state are not
        // touched by this feature.
        euler.yaw = pitchCorrectionActive ? finalYaw : lookYaw;
        euler.pitch = pitchCorrectionActive ? finalPitch : lookPitch;
        euler.roll = roll_ + autoRollOffset_;
        euler.fovDegrees = std::clamp(fov, kMinFov, kMaxFov);
        euler.sceneEpoch = sceneEpoch;
        euler.valid = true;
        return PoseFromEuler(euler);
    }

    bool OrbitMode::Enter(const Cinema::Core::CameraPose& seed, const FocusSample& focus) noexcept
    {
        Reset();
        if (!ValidatePose(seed) || !ValidFocus(focus)) return false;

        smoothedRootCenter_ = FocusRoot(focus);
        smoothedNodeOffset_ = FocusOffset(focus);
        rootCenterVelocity_ = {};
        nodeOffsetVelocity_ = {};
        const auto stableFocus = SmoothedFocus();

        const auto delta = Cinema::Core::Subtract(stableFocus, seed.position);
        const float rawDistance = Cinema::Core::Length(delta);
        if (!Cinema::Core::IsFinite(rawDistance) || rawDistance < kMinDistance || rawDistance > kMaxDistance) return false;

        const float inv = 1.0F / rawDistance;
        const Cinema::Core::Vec3 forward{ delta.x * inv, delta.y * inv, delta.z * inv };
        yaw_ = std::atan2(forward.x, forward.y);
        pitch_ = std::clamp(-std::asin(std::clamp(forward.z, -1.0F, 1.0F)), kMinPitch, kMaxPitch);
        targetYaw_ = yaw_;
        targetPitch_ = pitch_;
        yawVelocity_ = 0.0F;
        pitchVelocity_ = 0.0F;
        distance_ = rawDistance;
        targetDistance_ = rawDistance;
        distanceVelocity_ = 0.0F;
        const auto seedEuler = EulerFromPose(seed);
        roll_ = seedEuler.valid ? seedEuler.roll : 0.0F;
        current_ = Solve(stableFocus, focus.sceneEpoch, seed.fovDegrees);
        active_ = ValidatePose(current_);
        return active_;
    }

    std::uint8_t OrbitMode::SelectCollisionResponseAxis(
        const AutoMotionConfig& autoMotion,
        const CameraTuning& tuning,
        float dt) const noexcept
    {
        // A physical contact comes from the combined camera displacement, but it
        // must not reverse every active Auto Motion channel. Attribute the edge to
        // the dominant collision-bound contributor for this frame. Orbit angular
        // travel is converted to approximate world displacement using camera radius
        // so it can be compared meaningfully with Pan units.
        constexpr std::uint8_t kNone = 0xFFU;
        const float frame = std::clamp(dt, 0.0F, 0.1F);
        const float orbitScore = std::abs(tuning.autoOrbitRadiansPerSecond) * frame * std::max(distance_, kMinDistance);
        const float panScore = std::abs(tuning.autoPanUnitsPerSecond) * frame;

        std::uint8_t selected = kNone;
        float best = -1.0F;
        const auto consider = [&](std::uint8_t index, const AutoMotionAxisConfig& config, float score) noexcept {
            if (config.direction == AutoMotionDirection::Off ||
                config.limiter == AutoMotionLimiter::Off ||
                !UsesCollisionBoundary(config.boundary)) {
                return;
            }
            if (score > best) {
                best = score;
                selected = index;
            }
        };

        consider(0U, autoMotion.orbitX, orbitScore);
        consider(1U, autoMotion.orbitY, orbitScore);
        consider(2U, autoMotion.panX, panScore);
        consider(3U, autoMotion.panY, panScore);
        // Zoom is intentionally excluded. C9B resolves radial Zoom OUT at the
        // requested-distance boundary before generic contact attribution. Feeding
        // it through this translation-oriented lane caused C9/C9A to rewind the
        // whole Orbit checkpoint and made radial behavior depend on dominant-axis
        // scoring.
        return selected;
    }

    bool OrbitMode::HasCollisionBounce(const AutoMotionConfig& autoMotion) const noexcept
    {
        const auto isBounce = [](const AutoMotionAxisConfig& axis) noexcept {
            return axis.direction != AutoMotionDirection::Off &&
                axis.limiter == AutoMotionLimiter::Bounce &&
                UsesCollisionBoundary(axis.boundary);
        };
        return isBounce(autoMotion.orbitX) || isBounce(autoMotion.orbitY) ||
            isBounce(autoMotion.panX) || isBounce(autoMotion.panY);
    }

    void OrbitMode::ResetBounceEscape() noexcept
    {
        bounceEscape_ = {};
    }

    void OrbitMode::CommitBounceEscape() noexcept
    {
        if (!bounceEscape_.active) return;

        // Rebase the successful tangent route into the normal Auto Motion offsets.
        // Numeric ranges move with the new corridor rather than pulling the camera
        // back toward the obstacle after CLEAR. Roll is intentionally untouched.
        autoYawOffset_ += bounceEscape_.yawOffset;
        autoPitchOffset_ += bounceEscape_.pitchOffset;
        autoPanHorizontal_ += bounceEscape_.panHorizontal;
        autoPanVertical_ += bounceEscape_.panVertical;
        if (autoOrbitX_.initialized) autoOrbitX_.center += bounceEscape_.yawOffset;
        if (autoOrbitY_.initialized) autoOrbitY_.center += bounceEscape_.pitchOffset;
        if (autoPanX_.initialized) autoPanX_.center += bounceEscape_.panHorizontal;
        if (autoPanY_.initialized) autoPanY_.center += bounceEscape_.panVertical;
        ResetBounceEscape();
        ++autoMotionRevision_;
    }

    void OrbitMode::ApplyBounceEscape(const AutoMotionConfig& autoMotion, float dt) noexcept
    {
        if (autoAssist_.requestPending || autoAssist_.active) {
            ResetBounceEscape();
            return;
        }
        // C9C runtime Surface Flow owns physical tangent routing. Keep the old C6
        // synthetic scan as a compatibility fallback for tests/callers that do
        // not provide a world-space surface solver, but never stack both routes.
        if (surfaceFlowOwned_) {
            if (bounceEscape_.active) CommitBounceEscape();
            return;
        }
        if (!collisionHitLast_) return;
        if (!HasCollisionBounce(autoMotion)) {
            // A user can switch BOUNCE -> STOP/OFF while still touching geometry.
            // Preserve the last visible route and immediately relinquish the search.
            CommitBounceEscape();
            return;
        }

        if (!bounceEscape_.active) {
            bounceEscape_.active = true;
            bounceEscape_.contactSeconds = 0.0F;
            bounceEscape_.phase = 0.0F;
        }

        const float frame = std::clamp(dt, 0.0F, 0.1F);
        bounceEscape_.contactSeconds += frame;
        if (bounceEscape_.contactSeconds <= kBounceEscapeGraceSeconds) return;

        const float searchSeconds = bounceEscape_.contactSeconds - kBounceEscapeGraceSeconds;
        bounceEscape_.phase += kBounceEscapePhaseRadiansPerSecond * frame;

        const auto isBounce = [](const AutoMotionAxisConfig& axis) noexcept {
            return axis.direction != AutoMotionDirection::Off &&
                axis.limiter == AutoMotionLimiter::Bounce &&
                UsesCollisionBoundary(axis.boundary);
        };
        const bool orbitBounce = isBounce(autoMotion.orbitX) || isBounce(autoMotion.orbitY);
        const bool panBounce = isBounce(autoMotion.panX) || isBounce(autoMotion.panY);

        // Spiral/Lissajous tangent scan: starts at zero offset, widens smoothly,
        // and keeps changing direction while contact persists. This lets a simple
        // reverse clear a flat wall, but a corner/concavity causes Cinema to search
        // alternate left/right/up/down corridors without ever setting BOUNCE stopped.
        if (orbitBounce) {
            const float amplitude = std::min(
                kBounceEscapeMaxAngular,
                0.04F + searchSeconds * 0.34F);
            bounceEscape_.yawOffset = amplitude * std::sin(bounceEscape_.phase);
            bounceEscape_.pitchOffset = amplitude * std::sin(bounceEscape_.phase * 0.73F);
        } else {
            bounceEscape_.yawOffset = 0.0F;
            bounceEscape_.pitchOffset = 0.0F;
        }

        if (panBounce) {
            const float amplitude = std::min(
                kBounceEscapeMaxPan,
                8.0F + searchSeconds * 48.0F);
            bounceEscape_.panHorizontal = amplitude * std::sin(bounceEscape_.phase * 0.89F);
            bounceEscape_.panVertical = amplitude * std::sin(bounceEscape_.phase * 1.17F);
        } else {
            bounceEscape_.panHorizontal = 0.0F;
            bounceEscape_.panVertical = 0.0F;
        }
    }

    void OrbitMode::NotifyCollision(bool collided, bool autoAssistEligible) noexcept
    {
        // Limiter direction change is edge-triggered. BF11 tags only a radial
        // Orbit contact as eligible for cooperative Move assist. Motion crossing
        // and Pan collision keep their proven direct BOUNCE/STOP semantics.
        collisionHitPending_ = collided && !collisionHitLast_;
        collisionAssistEligiblePending_ = collisionHitPending_ && autoAssistEligible;
        if (collisionHitLast_ && !collided) {
            CommitBounceEscape();
        } else if (!collisionHitLast_ && collided) {
            ResetBounceEscape();
        }
        if (collisionHitLast_ != collided) {
            collisionHitLast_ = collided;
            ++autoMotionRevision_;
        }
    }

    bool OrbitMode::AutoZoomCollisionProbeRequired(const AutoMotionAxisConfig& config) const noexcept
    {
        return active_ && !refocusVisibilityHoldAutoMotion_ &&
            AutoMotionCollisionLimiterPolicy::RequiresZoomProbe(
                CameraModeKind::AutoMotion, config, autoZoom_.direction, autoZoom_.stopped);
    }

    float OrbitMode::ZoomOwnedSafeDistance(float composedSafeDistance) const noexcept
    {
        if (!Cinema::Core::IsFinite(composedSafeDistance) ||
            !Cinema::Core::IsFinite(autoMoveOffset_) || !Cinema::Core::IsFinite(autoAssistMoveOffset_)) {
            return kMinDistance;
        }

        // C11-BF1 ownership rule: CastRay reports a limit in final/composed
        // radial space. Zoom owns only the base Orbit distance while Move owns
        // autoMoveOffset_. Remove Move's contribution before rebasing Zoom.
        return std::clamp(composedSafeDistance - autoMoveOffset_ - autoAssistMoveOffset_, kMinDistance, kMaxDistance);
    }

    Cinema::Core::CameraPose OrbitMode::ResolveAutoZoomCollision(
        const AutoMotionAxisConfig& config,
        float safeDistance,
        float renderedFov) noexcept
    {
        if (!AutoZoomCollisionProbeRequired(config) || !Cinema::Core::IsFinite(safeDistance)) return current_;

        // This is a radial requested-distance boundary, not a translation
        // rollback. Preserve yaw/pitch/pan/focus and rebase the logical Zoom
        // request exactly to the safe-side distance returned by the CastRay
        // probe. The next frame therefore starts from the same visible boundary.
        const float attemptedDistance = distance_;
        const float boundaryDistance = ZoomOwnedSafeDistance(safeDistance);
        if (boundaryDistance >= attemptedDistance - 0.001F) return current_;

        distance_ = boundaryDistance;
        targetDistance_ = boundaryDistance;
        distanceVelocity_ = 0.0F;
        autoZoom_.elapsedSeconds = 0.0F;

        if (config.limiter == AutoMotionLimiter::Bounce) {
            autoZoom_.direction = AutoMotionDirection::Negative;
            autoZoom_.stopped = false;
        } else if (config.limiter == AutoMotionLimiter::Stop) {
            autoZoom_.direction = AutoMotionDirection::Off;
            autoZoom_.stopped = true;
        } else {
            return current_;
        }
        ++autoMotionRevision_;

        const auto basePose = Solve(
            SmoothedFocus(),
            current_.sceneEpoch,
            std::clamp(renderedFov, kMinFov, kMaxFov),
            PitchCorrectionEnabled());
        current_ = ApplyAutoMoveTranslation(basePose, autoMoveOffset_ + autoAssistMoveOffset_);
        if (!ValidatePose(current_)) active_ = false;
        return current_;
    }

    bool OrbitMode::ConsumeAutoZoomAimBoundaryEdge() noexcept
    {
        const bool edge = autoZoomAimBoundaryEdge_;
        autoZoomAimBoundaryEdge_ = false;
        return edge;
    }

    void OrbitMode::RebaseAutoMoveForOrbitHandoff() noexcept
    {
        if (!active_) return;

        // Preserve the currently rendered radial framing, but retire Move as an
        // Auto Motion-owned offset. Manual Orbit becomes the sole owner after
        // handoff, so later Zoom/collision math cannot see a stale Move term.
        if (Cinema::Core::IsFinite(autoMoveOffset_ + autoAssistMoveOffset_) &&
            std::abs(autoMoveOffset_ + autoAssistMoveOffset_) > 0.0001F) {
            const float composedDistance = std::clamp(distance_ + autoMoveOffset_ + autoAssistMoveOffset_, kMinDistance, kMaxDistance);
            distance_ = composedDistance;
            targetDistance_ = composedDistance;
            distanceVelocity_ = 0.0F;
        }

        // C12: Re-Focus is an Auto Motion supervisor correction. Fold its
        // currently visible contribution into manual Pan at the same handoff so
        // Orbit preserves the exact shot without retaining a hidden supervisor.
        panHorizontal_ += refocusPanHorizontal_;
        panVertical_ += refocusPanVertical_;
        refocusPanHorizontal_ = 0.0F;
        refocusPanVertical_ = 0.0F;
        refocusPanHorizontalVelocity_ = 0.0F;
        refocusPanVerticalVelocity_ = 0.0F;
        refocusOutsideSeconds_ = 0.0F;
        refocusFrameError_ = 0.0F;
        refocusActive_ = false;
        refocusWaiting_ = false;
        refocusHardTrigger_ = false;

        // C12A: fold the visible recovery corridor into manual Orbit ownership so
        // leaving Auto Motion preserves the exact shot and retires the supervisor.
        yaw_ = std::remainder(yaw_ + refocusVisibilityYawOffset_, kTwoPi);
        pitch_ = std::clamp(pitch_ + refocusVisibilityPitchOffset_, kMinPitch, kMaxPitch);
        targetYaw_ = yaw_;
        targetPitch_ = pitch_;
        yawVelocity_ = 0.0F;
        pitchVelocity_ = 0.0F;
        ClearRefocusVisibilityImmediate();
        refocusVisibilityHoldAutoMotion_ = false;

        autoMoveOffset_ = 0.0F;
        autoAssistMoveOffset_ = 0.0F;
        autoAssist_ = {};
        autoMove_ = {};
        autoMoveProbeStart_ = {};
        autoMoveProbeValid_ = false;
        autoMoveAimBoundaryEdge_ = false;
        ++autoMotionRevision_;

        const auto basePose = Solve(
            SmoothedFocus(),
            current_.sceneEpoch,
            std::clamp(current_.fovDegrees, kMinFov, kMaxFov),
            PitchCorrectionEnabled());
        current_ = basePose;
        if (!ValidatePose(current_)) active_ = false;
    }

    bool OrbitMode::ConsumeRadialNormalization(RadialNormalizationSnapshot& out) noexcept
    {
        if (!radialNormalizationPending_) return false;
        out = radialNormalization_;
        radialNormalizationPending_ = false;
        return true;
    }

    void OrbitMode::NormalizeRadialDecomposition() noexcept
    {
        // The assist lane is transient and deliberately separate from user Auto
        // Move. Do not fold it into Zoom/Move decomposition while the pass is in
        // flight; hand-back performs the pose-preserving rebase explicitly.
        if (autoAssist_.requestPending || autoAssist_.active || std::abs(autoAssistMoveOffset_) > 0.0001F) return;
        const auto normalized = Cinema::Camera::AutoMotionRadialPolicy::Normalize(
            distance_, targetDistance_, autoMoveOffset_);
        if (!normalized.changed) return;

        RadialNormalizationSnapshot snapshot{};
        snapshot.baseBefore = distance_;
        snapshot.targetBefore = targetDistance_;
        snapshot.moveBefore = autoMoveOffset_;
        snapshot.composedCurrent = std::clamp(distance_ + autoMoveOffset_, kMinDistance, kMaxDistance);
        snapshot.composedTarget = std::clamp(targetDistance_ + autoMoveOffset_, kMinDistance, kMaxDistance);

        distance_ = normalized.base;
        targetDistance_ = normalized.target;
        autoMoveOffset_ = normalized.move;
        autoMove_.center = autoMoveOffset_;
        autoMoveProbeStart_ = {};
        autoMoveProbeValid_ = false;
        ++autoMotionRevision_;

        snapshot.baseAfter = distance_;
        snapshot.targetAfter = targetDistance_;
        snapshot.moveAfter = autoMoveOffset_;
        snapshot.count = radialNormalization_.count + 1ULL;
        radialNormalization_ = snapshot;
        radialNormalizationPending_ = true;
    }

    bool OrbitMode::AutoMoveCollisionProbeRequired(const AutoMotionAxisConfig& config) const noexcept
    {
        return active_ && !refocusVisibilityHoldAutoMotion_ && autoMoveProbeValid_ && autoMove_.initialized &&
            AutoMotionCollisionLimiterPolicy::RequiresMoveProbe(
                CameraModeKind::AutoMotion, config, autoMove_.direction, autoMove_.stopped);
    }

    bool OrbitMode::ConsumeAutoMoveAimBoundaryEdge() noexcept
    {
        const bool edge = autoMoveAimBoundaryEdge_;
        autoMoveAimBoundaryEdge_ = false;
        return edge;
    }

    void OrbitMode::ResolveAutoMoveCollisionBoundary(const AutoMotionAxisConfig& config) noexcept
    {
        if (!active_ || config.limiter == AutoMotionLimiter::Off || !UsesCollisionBoundary(config.boundary) ||
            autoMove_.direction == AutoMotionDirection::Off || autoMove_.stopped) return;

        autoMove_.elapsedSeconds = 0.0F;
        if (config.limiter == AutoMotionLimiter::Bounce) {
            autoMove_.direction = autoMove_.direction == AutoMotionDirection::Positive ?
                AutoMotionDirection::Negative : AutoMotionDirection::Positive;
            autoMove_.stopped = false;
        } else if (config.limiter == AutoMotionLimiter::Stop) {
            autoMove_.direction = AutoMotionDirection::Off;
            autoMove_.stopped = true;
        }
        ++autoMotionRevision_;
    }

    Cinema::Core::CameraPose OrbitMode::CommitAutoMoveCollisionPose(
        const Cinema::Core::Vec3& safePosition,
        float renderedFov) noexcept
    {
        if (!active_ || !Cinema::Core::IsFinite(safePosition) || !Cinema::Core::IsFinite(collisionAnchor_)) return current_;

        const auto look = Cinema::Core::Subtract(collisionAnchor_, safePosition);
        const float resolvedDistance = Cinema::Core::Length(look);
        if (!Cinema::Core::IsFinite(resolvedDistance) || resolvedDistance < kMinDistance) return current_;

        const float inv = 1.0F / resolvedDistance;
        const Cinema::Core::Vec3 forward{ look.x * inv, look.y * inv, look.z * inv };
        const float finalYaw = std::atan2(forward.x, forward.y);
        const float finalPitch = -std::asin(std::clamp(forward.z, -1.0F, 1.0F));

        // Collision routing belongs to the physical Move channel. Preserve the
        // underlying Orbit distance and absorb the routed radial displacement into
        // autoMoveOffset_; yaw/pitch are rebased only when Surface Flow deflects.
        yaw_ = std::remainder(
            finalYaw - autoYawOffset_ - bounceEscape_.yawOffset - refocusVisibilityYawOffset_,
            kTwoPi);
        pitch_ = finalPitch - autoPitchOffset_ - bounceEscape_.pitchOffset - refocusVisibilityPitchOffset_;
        targetYaw_ = yaw_;
        targetPitch_ = pitch_;
        yawVelocity_ = 0.0F;
        pitchVelocity_ = 0.0F;
        autoMoveOffset_ = std::clamp(
            resolvedDistance - distance_ - autoAssistMoveOffset_,
            kMinDistance - distance_ - autoAssistMoveOffset_,
            kMaxDistance - distance_ - autoAssistMoveOffset_);
        NormalizeRadialDecomposition();

        const auto basePose = Solve(
            SmoothedFocus(), current_.sceneEpoch, std::clamp(renderedFov, kMinFov, kMaxFov), PitchCorrectionEnabled());
        current_ = ApplyAutoMoveTranslation(basePose, autoMoveOffset_ + autoAssistMoveOffset_);
        if (!ValidatePose(current_)) active_ = false;
        return current_;
    }

    Cinema::Core::CameraPose OrbitMode::CommitSurfaceFlowPose(
        const Cinema::Core::Vec3& safePosition,
        float renderedFov) noexcept
    {
        if (!active_ || !Cinema::Core::IsFinite(safePosition) ||
            !Cinema::Core::IsFinite(collisionAnchor_)) {
            return current_;
        }

        // Rebase the logical Orbit state to the physically-routed camera pose.
        // Surface Flow therefore becomes the next frame's actual starting state
        // instead of a rendered-only offset that would snap back into the wall.
        const auto look = Cinema::Core::Subtract(collisionAnchor_, safePosition);
        const float resolvedDistance = Cinema::Core::Length(look);
        if (!Cinema::Core::IsFinite(resolvedDistance) || resolvedDistance < kMinDistance) return current_;

        const float inv = 1.0F / resolvedDistance;
        const Cinema::Core::Vec3 forward{ look.x * inv, look.y * inv, look.z * inv };
        const float finalYaw = std::atan2(forward.x, forward.y);
        const float finalPitch = -std::asin(std::clamp(forward.z, -1.0F, 1.0F));

        // Preserve automatic offsets/ownership: move the manual/base frame so the
        // final composed yaw/pitch equals the deflected surface corridor.
        yaw_ = std::remainder(
            finalYaw - autoYawOffset_ - bounceEscape_.yawOffset - refocusVisibilityYawOffset_,
            kTwoPi);
        pitch_ = finalPitch - autoPitchOffset_ - bounceEscape_.pitchOffset - refocusVisibilityPitchOffset_;
        targetYaw_ = yaw_;
        targetPitch_ = pitch_;
        yawVelocity_ = 0.0F;
        pitchVelocity_ = 0.0F;
        const float rebasedBaseDistance = resolvedDistance - autoMoveOffset_ - autoAssistMoveOffset_;
        distance_ = std::clamp(rebasedBaseDistance, kMinDistance, kMaxDistance);
        targetDistance_ = distance_;
        distanceVelocity_ = 0.0F;
        NormalizeRadialDecomposition();

        const auto basePose = Solve(
            SmoothedFocus(),
            current_.sceneEpoch,
            std::clamp(renderedFov, kMinFov, kMaxFov),
            PitchCorrectionEnabled());
        current_ = ApplyAutoMoveTranslation(basePose, autoMoveOffset_ + autoAssistMoveOffset_);
        if (!ValidatePose(current_)) active_ = false;
        return current_;
    }

    void OrbitMode::SaveTranslationCheckpoint(Cinema::Core::SceneEpoch sceneEpoch) noexcept
    {
        translationCheckpoint_.yaw = yaw_;
        translationCheckpoint_.pitch = pitch_;
        translationCheckpoint_.targetYaw = targetYaw_;
        translationCheckpoint_.targetPitch = targetPitch_;
        translationCheckpoint_.yawVelocity = yawVelocity_;
        translationCheckpoint_.pitchVelocity = pitchVelocity_;
        translationCheckpoint_.distance = distance_;
        translationCheckpoint_.targetDistance = targetDistance_;
        translationCheckpoint_.distanceVelocity = distanceVelocity_;
        translationCheckpoint_.panHorizontal = panHorizontal_;
        translationCheckpoint_.panVertical = panVertical_;
        translationCheckpoint_.autoYawOffset = autoYawOffset_;
        translationCheckpoint_.autoPitchOffset = autoPitchOffset_;
        translationCheckpoint_.autoOrbitLogicalX = autoOrbitLogicalX_;
        translationCheckpoint_.autoOrbitLogicalY = autoOrbitLogicalY_;
        translationCheckpoint_.autoPanHorizontal = autoPanHorizontal_;
        translationCheckpoint_.autoPanVertical = autoPanVertical_;
        translationCheckpoint_.autoMoveOffset = autoMoveOffset_;
        translationCheckpoint_.autoAssistMoveOffset = autoAssistMoveOffset_;
        translationCheckpoint_.refocusPanHorizontal = refocusPanHorizontal_;
        translationCheckpoint_.refocusPanVertical = refocusPanVertical_;
        translationCheckpoint_.refocusPanHorizontalVelocity = refocusPanHorizontalVelocity_;
        translationCheckpoint_.refocusPanVerticalVelocity = refocusPanVerticalVelocity_;
        translationCheckpoint_.refocusVisibilityYawOffset = refocusVisibilityYawOffset_;
        translationCheckpoint_.refocusVisibilityPitchOffset = refocusVisibilityPitchOffset_;
        translationCheckpoint_.refocusVisibilityYawVelocity = refocusVisibilityYawVelocity_;
        translationCheckpoint_.refocusVisibilityPitchVelocity = refocusVisibilityPitchVelocity_;
        translationCheckpoint_.refocusVisibilityTargetWorldYaw = refocusVisibilityTargetWorldYaw_;
        translationCheckpoint_.refocusVisibilityTargetWorldPitch = refocusVisibilityTargetWorldPitch_;
        translationCheckpoint_.refocusVisibilityTargetValid = refocusVisibilityTargetValid_;
        translationCheckpoint_.sceneEpoch = sceneEpoch;
        translationCheckpoint_.valid = true;
    }

    void OrbitMode::RestoreTranslationCheckpoint() noexcept
    {
        if (!translationCheckpoint_.valid) return;
        yaw_ = translationCheckpoint_.yaw;
        pitch_ = translationCheckpoint_.pitch;
        targetYaw_ = translationCheckpoint_.targetYaw;
        targetPitch_ = translationCheckpoint_.targetPitch;
        yawVelocity_ = translationCheckpoint_.yawVelocity;
        pitchVelocity_ = translationCheckpoint_.pitchVelocity;
        distance_ = translationCheckpoint_.distance;
        targetDistance_ = translationCheckpoint_.targetDistance;
        distanceVelocity_ = translationCheckpoint_.distanceVelocity;
        panHorizontal_ = translationCheckpoint_.panHorizontal;
        panVertical_ = translationCheckpoint_.panVertical;
        autoYawOffset_ = translationCheckpoint_.autoYawOffset;
        autoPitchOffset_ = translationCheckpoint_.autoPitchOffset;
        autoOrbitLogicalX_ = translationCheckpoint_.autoOrbitLogicalX;
        autoOrbitLogicalY_ = translationCheckpoint_.autoOrbitLogicalY;
        autoPanHorizontal_ = translationCheckpoint_.autoPanHorizontal;
        autoPanVertical_ = translationCheckpoint_.autoPanVertical;
        autoMoveOffset_ = translationCheckpoint_.autoMoveOffset;
        autoAssistMoveOffset_ = translationCheckpoint_.autoAssistMoveOffset;
        refocusPanHorizontal_ = translationCheckpoint_.refocusPanHorizontal;
        refocusPanVertical_ = translationCheckpoint_.refocusPanVertical;
        refocusPanHorizontalVelocity_ = translationCheckpoint_.refocusPanHorizontalVelocity;
        refocusPanVerticalVelocity_ = translationCheckpoint_.refocusPanVerticalVelocity;
        refocusVisibilityYawOffset_ = translationCheckpoint_.refocusVisibilityYawOffset;
        refocusVisibilityPitchOffset_ = translationCheckpoint_.refocusVisibilityPitchOffset;
        refocusVisibilityYawVelocity_ = translationCheckpoint_.refocusVisibilityYawVelocity;
        refocusVisibilityPitchVelocity_ = translationCheckpoint_.refocusVisibilityPitchVelocity;
        refocusVisibilityTargetWorldYaw_ = translationCheckpoint_.refocusVisibilityTargetWorldYaw;
        refocusVisibilityTargetWorldPitch_ = translationCheckpoint_.refocusVisibilityTargetWorldPitch;
        refocusVisibilityTargetValid_ = translationCheckpoint_.refocusVisibilityTargetValid;
    }

    Cinema::Core::CameraPose OrbitMode::ReconcileMotionCollision(float renderedFov) noexcept
    {
        if (!active_ || !translationCheckpoint_.valid) return current_;

        // C4: rollback is reserved for an actual translation-path crossing.
        // Radial pivot->camera obstruction is solved by the backend's separate
        // collision-distance channel and must never rewind yaw/pitch/pan every
        // frame. This checkpoint only prevents a blocked manual/Auto Pan/Orbit
        // translation step from integrating onto the far side of world geometry.
        RestoreTranslationCheckpoint();
        const auto basePose = Solve(
            SmoothedFocus(),
            translationCheckpoint_.sceneEpoch,
            std::clamp(renderedFov, kMinFov, kMaxFov),
            PitchCorrectionEnabled());
        current_ = ApplyAutoMoveTranslation(basePose, autoMoveOffset_ + autoAssistMoveOffset_);
        if (!ValidatePose(current_)) active_ = false;
        return current_;
    }

    Cinema::Core::CameraPose OrbitMode::Tick(
        float dt,
        const FocusSample& focus,
        const CameraInputFrame& input,
        const CameraTuning& tuning,
        bool autoOrbit) noexcept
    {
        // Compatibility lane for the confirmed R010W Auto Orbit contract. Old
        // callers accumulate Auto Orbit directly into targetYaw_; the new Auto
        // Motion runtime uses independent additive offsets through the overload
        // below so Pan/Roll/vertical Orbit can coexist without overwriting it.
        if (autoOrbit && active_ && Cinema::Core::IsFinite(dt)) {
            targetYaw_ += tuning.autoOrbitRadiansPerSecond * std::clamp(dt, 0.0F, 0.1F);
        }
        AutoMotionConfig disabled{};
        disabled.orbitX.direction = AutoMotionDirection::Off;
        disabled.orbitY.direction = AutoMotionDirection::Off;
        disabled.panX.direction = AutoMotionDirection::Off;
        disabled.panY.direction = AutoMotionDirection::Off;
        disabled.roll.direction = AutoMotionDirection::Off;
        disabled.zoom.direction = AutoMotionDirection::Off;
        disabled.fov.direction = AutoMotionDirection::Off;
        disabled.move.direction = AutoMotionDirection::Off;
        return Tick(dt, focus, input, tuning, disabled);
    }

    bool OrbitMode::ReanchorDiscontinuousFocus(const FocusSample& focus) noexcept
    {
        if(!active_||!ValidFocus(focus)||
           !FocusContinuityPolicy::HardDiscontinuity(
               smoothedRootCenter_.x,smoothedRootCenter_.y,smoothedRootCenter_.z,
               FocusRoot(focus).x,FocusRoot(focus).y,FocusRoot(focus).z))return false;
        // Keep yaw/pitch/roll and intended camera distance. All translation
        // histories and geometry probes belong to the previous cell.
        smoothedRootCenter_=FocusRoot(focus);
        smoothedNodeOffset_=FocusOffset(focus);
        rootCenterVelocity_={};nodeOffsetVelocity_={};
        panHorizontal_=panVertical_=0.0F;
        autoPanHorizontal_=autoPanVertical_=0.0F;
        autoMoveOffset_=autoAssistMoveOffset_=0.0F;
        autoAssist_={};autoAssistCooldownSeconds_=0.0F;
        collisionHitPending_=collisionAssistEligiblePending_=collisionHitLast_=false;
        autoMoveProbeValid_=false;autoMoveProbeStart_={};
        autoZoomAimBoundaryEdge_=autoMoveAimBoundaryEdge_=false;
        refocusPanHorizontal_=refocusPanVertical_=0.0F;
        refocusPanHorizontalVelocity_=refocusPanVerticalVelocity_=0.0F;
        refocusOutsideSeconds_=refocusFrameError_=0.0F;
        refocusActive_=refocusWaiting_=refocusHardTrigger_=false;
        refocusVisibilityYawOffset_=refocusVisibilityPitchOffset_=0.0F;
        refocusVisibilityYawVelocity_=refocusVisibilityPitchVelocity_=0.0F;
        refocusVisibilityTargetValid_=false;
        refocusVisibilityHoldAutoMotion_=false;
        refocusVisibilityUserOverride_=false;
        surfaceFlowOwned_=false;
        bounceEscape_={};
        radialNormalization_={};radialNormalizationPending_=false;
        translationCheckpoint_={};
        yawVelocity_=pitchVelocity_=distanceVelocity_=0.0F;
        targetYaw_=yaw_;targetPitch_=pitch_;targetDistance_=distance_;
        ++autoMotionRevision_;
        current_=Solve(SmoothedFocus(),focus.sceneEpoch,
            std::clamp(current_.fovDegrees,kMinFov,kMaxFov),
            PitchCorrectionEnabled());
        if(!ValidatePose(current_)){active_=false;return false;}
        return true;
    }

    Cinema::Core::CameraPose OrbitMode::Tick(
        float dt,
        const FocusSample& focus,
        const CameraInputFrame& input,
        const CameraTuning& tuning,
        const AutoMotionConfig& autoMotion) noexcept
    {
        if (!active_ || !ValidFocus(focus) || !Cinema::Core::IsFinite(dt)) return current_;

        const float frame = std::clamp(dt, 0.0F, 0.1F);
        autoAssistCooldownSeconds_ = std::max(0.0F, autoAssistCooldownSeconds_ - frame);

        // R45P5R Pose Editor focus-anchor hold. P5Q froze camera input and
        // automation, but still sampled the live post-animation skeleton before
        // entering the hold. ActorPose can rewrite the hierarchy more than once
        // per frame; once NPC Root has an authored offset, even an unrelated bone
        // edit can expose alternating AIM-node world transforms to FocusResolver.
        // Freeze BOTH focus smoothing channels for the entire world gesture. The
        // editing viewpoint is therefore camera-stable regardless of which bone is
        // manipulated. On release, normal focus tracking resumes from zero velocity.
        if (input.editorInteractionHold) {
            rootCenterVelocity_ = {};
            nodeOffsetVelocity_ = {};
            const auto stableFocus = SmoothedFocus();

            // Keep collision rollback bookkeeping coherent without accepting the
            // current frame's live skeleton sample into the held focus anchor.
            SaveTranslationCheckpoint(focus.sceneEpoch);

            targetYaw_ = yaw_;
            targetPitch_ = pitch_;
            yawVelocity_ = 0.0F;
            pitchVelocity_ = 0.0F;
            targetDistance_ = distance_;
            distanceVelocity_ = 0.0F;
            collisionHitPending_ = false;
            collisionAssistEligiblePending_ = false;
            autoMoveProbeValid_ = false;
            autoZoomAimBoundaryEdge_ = false;
            autoMoveAimBoundaryEdge_ = false;

            const float heldFov = std::clamp(current_.fovDegrees, kMinFov, kMaxFov);
            const auto basePose = Solve(
                stableFocus, focus.sceneEpoch, heldFov, PitchCorrectionEnabled());
            current_ = ApplyAutoMoveTranslation(
                basePose, autoMoveOffset_ + autoAssistMoveOffset_);
            if (!ValidatePose(current_)) active_ = false;
            return current_;
        }

        // OCamera's normal focus contract outside editor manipulation: actor/root
        // travel is responsive while animated skeleton offset is deliberately
        // lazier. A scene/node update changes the target, never the rendered pivot
        // in one frame.
        smoothedRootCenter_ = SmoothDamp(
            smoothedRootCenter_, FocusRoot(focus), rootCenterVelocity_, kLegacyRootSmoothTime, frame);
        smoothedNodeOffset_ = SmoothDamp(
            smoothedNodeOffset_, FocusOffset(focus), nodeOffsetVelocity_, kLegacyNodeSmoothTime, frame);
        const auto stableFocus = SmoothedFocus();

        // C3 collision reconciliation checkpoint. Save only position-producing
        // camera state after focus smoothing but before this frame integrates any
        // manual/automatic Orbit, Pan, or Zoom motion. A world collision can then
        // roll back one logical frame without rewinding actor focus smoothing.
        SaveTranslationCheckpoint(focus.sceneEpoch);

        // Auto Motion channels are independent and additive. Opposing directions
        // cannot coexist on one axis because each axis stores exactly one direction.
        // A collision edge reverses/stops the configured axis. Persistent BOUNCE
        // contact is then resolved by a separate continuous tangent escape search.
        // C12A-BF1: visibility SEARCH/RECOVER temporarily owns spatial camera
        // authority. Freeze automatic Orbit/Pan/Roll/Zoom/Move integration while
        // the supervisor finds a clear corridor. Manual user input stays live as
        // an escape path, and FoV remains lens-only so it can continue safely.
        const float spatialAutoFrame = refocusVisibilityHoldAutoMotion_ ? 0.0F : frame;
        const bool collisionHit = !refocusVisibilityHoldAutoMotion_ && collisionHitPending_;
        const bool assistEligibleCollision = collisionHit && collisionAssistEligiblePending_;
        collisionHitPending_ = false;
        collisionAssistEligiblePending_ = false;
        const std::uint8_t collisionAxis = collisionHit ?
            SelectCollisionResponseAxis(autoMotion, tuning, spatialAutoFrame) : 0xFFU;
        // BF26B: Rotation H/V are rendered after the native Orbit pose. If both
        // are non-zero the visible screen frame is rolled relative to Orbit's
        // spherical yaw/pitch tangent frame. Keep limiter coordinates logical,
        // then convert this frame's Orbit H/V deltas into that rendered basis.
        const float autoLogicalXBefore = autoOrbitLogicalX_;
        const float autoLogicalYBefore = autoOrbitLogicalY_;
        AdvanceAutoAxis(AutoMotionAxis::OrbitX, autoMotion.orbitX, autoOrbitX_, tuning.autoOrbitRadiansPerSecond, spatialAutoFrame, autoOrbitLogicalX_, collisionHit && collisionAxis == 0U, assistEligibleCollision);
        AdvanceAutoAxis(AutoMotionAxis::OrbitY, autoMotion.orbitY, autoOrbitY_, tuning.autoOrbitRadiansPerSecond, spatialAutoFrame, autoOrbitLogicalY_, collisionHit && collisionAxis == 1U, assistEligibleCollision);
        float autoYawDelta = autoOrbitLogicalX_ - autoLogicalXBefore;
        float autoPitchDelta = autoOrbitLogicalY_ - autoLogicalYBefore;
        if (input.renderLocalRotationActive && (autoYawDelta != 0.0F || autoPitchDelta != 0.0F)) {
            OrbitControlBasis::CompensateOrbitDelta(
                pitch_ + autoPitchOffset_ + bounceEscape_.pitchOffset,
                input.renderLocalYaw, input.renderLocalPitch, autoYawDelta, autoPitchDelta);
        }
        autoYawOffset_ = std::remainder(autoYawOffset_ + autoYawDelta, kTwoPi);
        autoPitchOffset_ += autoPitchDelta;
        AdvanceAutoAxis(AutoMotionAxis::PanX, autoMotion.panX, autoPanX_, tuning.autoPanUnitsPerSecond, spatialAutoFrame, autoPanHorizontal_, collisionHit && collisionAxis == 2U, false);
        AdvanceAutoAxis(AutoMotionAxis::PanY, autoMotion.panY, autoPanY_, tuning.autoPanUnitsPerSecond, spatialAutoFrame, autoPanVertical_, collisionHit && collisionAxis == 3U, false);
        AdvanceAutoAxis(AutoMotionAxis::Roll, autoMotion.roll, autoRoll_, tuning.autoRollRadiansPerSecond, spatialAutoFrame, autoRollOffset_, false, false);
        AdvanceAutoZoom(autoMotion.zoom, autoZoom_, tuning.autoZoomUnitsPerSecond, spatialAutoFrame);
        float autoFov = current_.fovDegrees;
        AdvanceAutoFov(autoMotion.fov, autoFov_, tuning.autoFovDegreesPerSecond, frame, autoFov);
        const float autoMoveOffsetBeforeFrame = autoMoveOffset_;
        autoMoveAimBoundaryEdge_ = false;
        AdvanceAutoMove(autoMotion.move, autoMove_, tuning.autoMoveUnitsPerSecond, spatialAutoFrame);
        AdvanceAutoMoveAssist(tuning.autoMoveUnitsPerSecond, spatialAutoFrame);
        ApplyBounceEscape(autoMotion, spatialAutoFrame);

        // For unbounded cyclic channels, keep the stored angle numerically small
        // without changing the visible motion or imposing a creative limiter.
        if (autoMotion.orbitX.limiter == AutoMotionLimiter::Off && std::abs(autoOrbitLogicalX_) > 100.0F * kTwoPi) {
            autoOrbitLogicalX_ = std::remainder(autoOrbitLogicalX_, kTwoPi);
            autoOrbitX_.center = std::remainder(autoOrbitX_.center, kTwoPi);
        }
        if (autoMotion.roll.limiter == AutoMotionLimiter::Off && std::abs(autoRollOffset_) > 100.0F * kTwoPi) {
            autoRollOffset_ = std::remainder(autoRollOffset_, kTwoPi);
            autoRoll_.center = std::remainder(autoRoll_.center, kTwoPi);
        }

        // Existing setting is the vertical sensitivity (legacy default 0.0035).
        // Derive the proven OCamera horizontal 0.010 ratio without changing the
        // serialized setting/ABI.
        const float verticalSensitivity = tuning.orbitSensitivity;
        const float horizontalSensitivity = tuning.orbitSensitivity * kLegacyHorizontalToVerticalSensitivity;
        float manualYawDelta =
            -input.orbitX * horizontalSensitivity +
            input.orbitKeyX * tuning.keyboardOrbitRadiansPerSecond * frame;
        float manualPitchDelta =
            -input.orbitY * verticalSensitivity +
            input.orbitKeyY * tuning.keyboardOrbitRadiansPerSecond * frame;
        if (input.renderLocalRotationActive && (manualYawDelta != 0.0F || manualPitchDelta != 0.0F)) {
            OrbitControlBasis::CompensateOrbitDelta(
                targetPitch_ + autoPitchOffset_ + bounceEscape_.pitchOffset,
                input.renderLocalYaw, input.renderLocalPitch, manualYawDelta, manualPitchDelta);
        }
        targetYaw_ += manualYawDelta;
        targetPitch_ = std::clamp(targetPitch_ + manualPitchDelta, kMinPitch, kMaxPitch);

        yaw_ = SmoothDampAngle(yaw_, targetYaw_, yawVelocity_, kLegacyOrbitSmoothTime, frame);
        pitch_ = std::clamp(
            SmoothDamp(pitch_, targetPitch_, pitchVelocity_, kLegacyOrbitSmoothTime, frame),
            kMinPitch,
            kMaxPitch);

        targetDistance_ = std::clamp(
            targetDistance_ - static_cast<float>(input.zoomSteps) * tuning.zoomUnitsPerStep -
                input.zoomAxis * tuning.keyboardZoomUnitsPerSecond * frame,
            kMinDistance,
            kMaxDistance);
        distance_ = std::clamp(
            SmoothDamp(distance_, targetDistance_, distanceVelocity_, kLegacyZoomSmoothTime, frame),
            kMinDistance,
            kMaxDistance);
        autoMoveOffset_ = std::clamp(
            autoMoveOffset_,
            kMinDistance - distance_ - autoAssistMoveOffset_,
            kMaxDistance - distance_ - autoAssistMoveOffset_);

        // C9C: Collision-limited Auto Zoom has two radial boundaries. OUT is
        // resolved against world geometry by PlayerCameraBackend; IN terminates
        // at a generic AIM envelope around the current focus point. Because the
        // envelope belongs to the focus contract rather than actor type, it also
        // works for node/group/future arbitrary AIM providers.
        autoZoomAimBoundaryEdge_ = false;
        const float composedZoomTarget = targetDistance_ + autoMoveOffset_ + autoAssistMoveOffset_;
        const float composedZoomDistance = distance_ + autoMoveOffset_ + autoAssistMoveOffset_;
        if (autoZoom_.direction == AutoMotionDirection::Negative && !autoZoom_.stopped &&
            autoMotion.zoom.limiter != AutoMotionLimiter::Off &&
            UsesCollisionBoundary(autoMotion.zoom.boundary) &&
            composedZoomTarget <= kAimCollisionDistance + 0.001F &&
            composedZoomDistance <= kAimCollisionDistance + kAimCollisionAcquireEpsilon) {
            // The AIM envelope is a physical/final camera boundary. Convert the
            // 42-unit composed radius back into the Zoom-owned base distance so
            // Move remains an independent additive channel.
            const float aimOwnedDistance = kAimCollisionDistance - autoMoveOffset_ - autoAssistMoveOffset_;
            if (aimOwnedDistance >= kMinDistance && aimOwnedDistance <= kMaxDistance) {
                distance_ = aimOwnedDistance;
                targetDistance_ = aimOwnedDistance;
                distanceVelocity_ = 0.0F;
                autoZoom_.elapsedSeconds = 0.0F;
                if (autoMotion.zoom.limiter == AutoMotionLimiter::Bounce) {
                    autoZoom_.direction = AutoMotionDirection::Positive;
                    autoZoom_.stopped = false;
                } else {
                    autoZoom_.direction = AutoMotionDirection::Off;
                    autoZoom_.stopped = true;
                }
                autoZoomAimBoundaryEdge_ = true;
                ++autoMotionRevision_;
            }
        }

        // BF5: normalize only pathological Zoom/Move cancellation. This folds
        // opposing internal radial ownership into the same composed current and
        // target radii without moving the rendered camera.
        NormalizeRadialDecomposition();

        // Composition-space Pan, salvaged from OCamera. R010Y deliberately removes
        // the old creative frame clamp: manual Orbit Pan is unrestricted. Auto Pan
        // owns its own optional numeric/collision boundary in Auto Motion mode.
        panHorizontal_ -= input.panX * tuning.panSensitivity;
        panVertical_ += input.panY * tuning.panSensitivity;
        panHorizontal_ += input.panKeyX * tuning.keyboardPanUnitsPerSecond * frame;
        panVertical_ += input.panKeyY * tuning.keyboardPanUnitsPerSecond * frame;

        // Shared visual contract with Drone and the proven OCamera behavior:
        // Q rolls the horizon left, E rolls it right.
        if (input.rollLeft) roll_ -= tuning.rollRadiansPerSecond * frame;
        if (input.rollRight) roll_ += tuning.rollRadiansPerSecond * frame;

        const float fov = std::clamp(
            autoFov - static_cast<float>(input.fovSteps) * tuning.fovDegreesPerStep +
                input.fovAxis * tuning.keyboardFovDegreesPerSecond * frame,
            kMinFov,
            kMaxFov);

        // C12: Re-Focus supervises the final framing composition after manual and
        // automatic Pan have integrated for this frame. It owns only a corrective
        // offset; the source Pan channels remain untouched and independently testable.
        AdvanceAutoRefocus(autoMotion.refocus, frame, fov);
        AdvanceRefocusVisibility(autoMotion.refocus, frame);

        const bool pitchCorrectionActive = PitchCorrectionEnabled() &&
            autoMotion.orbitY.direction != AutoMotionDirection::Off;
        const auto basePose = Solve(stableFocus, focus.sceneEpoch, fov, pitchCorrectionActive);
        autoMoveProbeStart_ = ApplyAutoMoveTranslation(
            basePose, autoMoveOffsetBeforeFrame + autoAssistMoveOffset_).position;
        autoMoveProbeValid_ = ValidatePose(basePose) && Cinema::Core::IsFinite(autoMoveProbeStart_);
        current_ = ApplyAutoMoveTranslation(basePose, autoMoveOffset_ + autoAssistMoveOffset_);
        if (!ValidatePose(current_)) active_ = false;
        return current_;
    }

    Cinema::Core::CameraPose OrbitMode::Exit() noexcept
    {
        const auto result = current_;
        Reset();
        return result;
    }

    void OrbitMode::Reset() noexcept
    {
        yaw_ = 0.0F;
        pitch_ = 0.0F;
        targetYaw_ = 0.0F;
        targetPitch_ = 0.0F;
        yawVelocity_ = 0.0F;
        pitchVelocity_ = 0.0F;
        distance_ = 180.0F;
        targetDistance_ = 180.0F;
        distanceVelocity_ = 0.0F;
        smoothedRootCenter_ = {};
        rootCenterVelocity_ = {};
        smoothedNodeOffset_ = {};
        nodeOffsetVelocity_ = {};
        panHorizontal_ = 0.0F;
        panVertical_ = 0.0F;
        roll_ = 0.0F;
        collisionAnchor_ = {};
        autoYawOffset_ = 0.0F;
        autoPitchOffset_ = 0.0F;
        autoPanHorizontal_ = 0.0F;
        autoPanVertical_ = 0.0F;
        autoRollOffset_ = 0.0F;
        autoOrbitX_ = {};
        autoOrbitY_ = {};
        autoPanX_ = {};
        autoPanY_ = {};
        autoRoll_ = {};
        autoZoom_ = {};
        autoFov_ = {};
        autoMove_ = {};
        autoMoveOffset_ = 0.0F;
        autoAssistMoveOffset_ = 0.0F;
        autoAssist_ = {};
        autoAssistCooldownSeconds_ = 0.0F;
        autoMoveProbeStart_ = {};
        autoMoveProbeValid_ = false;
        radialNormalization_ = {};
        radialNormalizationPending_ = false;
        collisionHitPending_ = false;
        collisionAssistEligiblePending_ = false;
        collisionHitLast_ = false;
        autoZoomAimBoundaryEdge_ = false;
        autoMoveAimBoundaryEdge_ = false;
        refocusPanHorizontal_ = 0.0F;
        refocusPanVertical_ = 0.0F;
        refocusPanHorizontalVelocity_ = 0.0F;
        refocusPanVerticalVelocity_ = 0.0F;
        refocusOutsideSeconds_ = 0.0F;
        refocusFrameError_ = 0.0F;
        refocusActive_ = false;
        refocusWaiting_ = false;
        refocusHardTrigger_ = false;
        refocusVisibilityYawOffset_ = 0.0F;
        refocusVisibilityPitchOffset_ = 0.0F;
        refocusVisibilityYawVelocity_ = 0.0F;
        refocusVisibilityPitchVelocity_ = 0.0F;
        refocusVisibilityTargetWorldYaw_ = 0.0F;
        refocusVisibilityTargetWorldPitch_ = 0.0F;
        refocusVisibilityTargetValid_ = false;
        refocusVisibilityHoldAutoMotion_ = false;
        refocusVisibilityUserOverride_ = false;
        surfaceFlowOwned_ = false;
        bounceEscape_ = {};
        translationCheckpoint_ = {};
        ++autoMotionRevision_;
        current_ = {};
        active_ = false;
    }
}
