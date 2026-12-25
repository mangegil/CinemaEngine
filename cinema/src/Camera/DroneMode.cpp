#include "Camera/DroneMode.h"

#include <algorithm>
#include <cmath>

namespace Cinema::Camera
{
    namespace
    {
        constexpr float kLookResponseSeconds = 0.055F;
        constexpr float kMoveResponseSeconds = 0.110F;
        constexpr float kDollyResponseSeconds = 0.100F;

        [[nodiscard]] float ResponseAlpha(float dt, float seconds) noexcept
        {
            if (seconds <= 0.0001F) return 1.0F;
            return 1.0F - std::exp(-std::max(0.0F, dt) / seconds);
        }

        [[nodiscard]] Cinema::Core::Vec3 NormalizeOrZero(Cinema::Core::Vec3 v) noexcept
        {
            const float len = Cinema::Core::Length(v);
            if (!Cinema::Core::IsFinite(len) || len <= 0.0001F) return {};
            return Cinema::Core::Scale(v, 1.0F / len);
        }
    }

    bool DroneMode::Enter(const Cinema::Core::CameraPose& seed) noexcept
    {
        Reset();
        if (!ValidatePose(seed)) {
            return false;
        }
        state_ = EulerFromPose(seed);
        if (!state_.valid || Cinema::Core::Length(seed.position) < 0.001F) {
            // B3: no origin/sentinel seed as a hidden fallback.
            return false;
        }
        targetYaw_ = state_.yaw;
        targetPitch_ = state_.pitch;
        current_ = seed;
        active_ = true;
        return true;
    }

    Cinema::Core::CameraPose DroneMode::Tick(
        float dt, const FocusSample& focus, const CameraInputFrame& input, const CameraTuning& tuning) noexcept
    {
        if (!active_ || !Cinema::Core::IsFinite(dt)) {
            return current_;
        }
        const float frame = std::clamp(dt, 0.0F, 0.1F);

        // Preserve the proven OCamera convention: mouse-right looks right and
        // mouse-up looks up by default. Inversion is explicit per axis.
        const float xSign = tuning.droneInvertX ? -1.0F : 1.0F;
        const float ySign = tuning.droneInvertY ? -1.0F : 1.0F;
        targetYaw_ += input.lookX * tuning.droneLookSensitivity * xSign;
        targetPitch_ = std::clamp(
            targetPitch_ + input.lookY * tuning.droneLookSensitivity * ySign,
            -1.50F,
            1.50F);

        // Legacy OCamera separated target look from rendered look. Keep the
        // same principle here so raw mouse deltas never become frame-to-frame
        // camera snapping.
        const float lookAlpha = ResponseAlpha(frame, kLookResponseSeconds);
        state_.yaw += (targetYaw_ - state_.yaw) * lookAlpha;
        state_.pitch += (targetPitch_ - state_.pitch) * lookAlpha;

        // C3: keep a one-frame logical translation checkpoint after look has
        // been updated but before movement/dolly integration. Collision may
        // therefore block translation without freezing mouse look/roll/FOV.
        translationCheckpointPosition_ = state_.position;
        translationCheckpointValid_ = true;

        // BF15 Drone Track: track translation only. The camera keeps whatever
        // yaw/pitch/roll the user chose; when the anchor moves and the drone is
        // not translating under user control, shift the drone by exactly the
        // anchor delta. During manual maneuver we merely rebase the anchor so
        // releasing WASD/LMB/RMB never causes a catch-up jump.
        const bool maneuvering = input.forward || input.backward || input.left || input.right || input.up || input.down ||
            std::fabs(dollyRemaining_) > 0.01F || input.zoomSteps != 0;
        if (tracking_ && focus.valid && Cinema::Core::IsFinite(focus.position)) {
            if (trackAnchorValid_ && !maneuvering) {
                state_.position = Cinema::Core::Add(
                    state_.position,
                    Cinema::Core::Subtract(focus.position, lastTrackAnchor_));
                translationCheckpointPosition_ = state_.position;
            }
            lastTrackAnchor_ = focus.position;
            trackAnchorValid_ = true;
        } else if (!tracking_ || !focus.valid) {
            trackAnchorValid_ = false;
        }

        const float sy = std::sin(state_.yaw);
        const float cy = std::cos(state_.yaw);
        const float cp = std::cos(state_.pitch);
        const Cinema::Core::Vec3 planarForward{ sy, cy, 0.0F };
        const Cinema::Core::Vec3 right{ cy, -sy, 0.0F };
        const Cinema::Core::Vec3 view{ sy * cp, cy * cp, -std::sin(state_.pitch) };

        const float forward = (input.forward ? 1.0F : 0.0F) - (input.backward ? 1.0F : 0.0F);
        const float strafe = (input.right ? 1.0F : 0.0F) - (input.left ? 1.0F : 0.0F);
        const float vertical = (input.up ? 1.0F : 0.0F) - (input.down ? 1.0F : 0.0F);
        Cinema::Core::Vec3 moveWish{
            planarForward.x * forward + right.x * strafe,
            planarForward.y * forward + right.y * strafe,
            vertical
        };
        moveWish = NormalizeOrZero(moveWish);

        const float precision = input.precision ? tuning.dronePrecisionScale : 1.0F;
        const auto targetVelocity = Cinema::Core::Scale(moveWish, tuning.droneUnitsPerSecond * tuning.droneMoveSensitivity * precision);
        const float moveAlpha = ResponseAlpha(frame, kMoveResponseSeconds);
        moveVelocity_.x += (targetVelocity.x - moveVelocity_.x) * moveAlpha;
        moveVelocity_.y += (targetVelocity.y - moveVelocity_.y) * moveAlpha;
        moveVelocity_.z += (targetVelocity.z - moveVelocity_.z) * moveAlpha;
        state_.position = Cinema::Core::Add(state_.position, Cinema::Core::Scale(moveVelocity_, frame));

        // Wheel remains full-view-direction dolly, but the impulse is drained
        // over several frames instead of jumping the camera by one hard step.
        dollyRemaining_ += static_cast<float>(input.zoomSteps) * tuning.zoomUnitsPerStep * precision;
        if (std::fabs(dollyRemaining_) > 0.0001F) {
            const float dollyAlpha = ResponseAlpha(frame, kDollyResponseSeconds);
            const float applied = dollyRemaining_ * dollyAlpha;
            state_.position = Cinema::Core::Add(state_.position, Cinema::Core::Scale(view, applied));
            dollyRemaining_ -= applied;
            if (std::fabs(dollyRemaining_) < 0.01F) dollyRemaining_ = 0.0F;
        }

        // Visual convention confirmed in runtime: Q rolls the horizon left,
        // E rolls it right. Drone quaternion sign is opposite the old mapping.
        if (input.rollLeft) state_.roll -= tuning.rollRadiansPerSecond * frame;
        if (input.rollRight) state_.roll += tuning.rollRadiansPerSecond * frame;
        state_.fovDegrees = std::clamp(
            state_.fovDegrees - static_cast<float>(input.fovSteps) * tuning.fovDegreesPerStep,
            5.0F,
            150.0F);
        current_ = PoseFromEuler(state_);
        active_ = ValidatePose(current_);
        return current_;
    }

    Cinema::Core::CameraPose DroneMode::CommitSurfaceFlowPose(
        const Cinema::Core::Vec3& safePosition,
        const Cinema::Core::Vec3& contactNormal) noexcept
    {
        if (!active_ || !Cinema::Core::IsFinite(safePosition)) return current_;
        state_.position = safePosition;

        // Keep inertia that is tangent/away from the contact but remove only the
        // inward normal component. This is the camera equivalent of airflow
        // sliding along a solid surface instead of becoming zero velocity.
        const auto n = NormalizeOrZero(contactNormal);
        if (Cinema::Core::Length(n) > 0.0001F) {
            const float inward = moveVelocity_.x * n.x + moveVelocity_.y * n.y + moveVelocity_.z * n.z;
            if (inward < 0.0F) {
                moveVelocity_.x -= n.x * inward;
                moveVelocity_.y -= n.y * inward;
                moveVelocity_.z -= n.z * inward;
            }
        }

        translationCheckpointPosition_ = state_.position;
        translationCheckpointValid_ = true;
        current_ = PoseFromEuler(state_);
        if (!ValidatePose(current_)) active_ = false;
        return current_;
    }

    Cinema::Core::CameraPose DroneMode::ReconcileTranslationCollision() noexcept
    {
        if (!active_ || !translationCheckpointValid_) return current_;

        // The rendered camera cannot pass the world contact, so the logical
        // Drone position must not keep integrating on the hidden side either.
        // Restore the pre-motion position and kill translation momentum/dolly;
        // orientation/lens state from this frame intentionally remains live.
        state_.position = translationCheckpointPosition_;
        moveVelocity_ = {};
        dollyRemaining_ = 0.0F;
        current_ = PoseFromEuler(state_);
        if (!ValidatePose(current_)) active_ = false;
        return current_;
    }

    void DroneMode::SetTracking(bool enabled) noexcept
    {
        if (tracking_ == enabled) return;
        tracking_ = enabled;
        trackAnchorValid_ = false;
        lastTrackAnchor_ = {};
    }

    Cinema::Core::CameraPose DroneMode::Exit() noexcept
    {
        const auto result = current_;
        Reset();
        return result;
    }

    void DroneMode::Reset() noexcept
    {
        state_ = {};
        current_ = {};
        moveVelocity_ = {};
        targetYaw_ = 0.0F;
        targetPitch_ = 0.0F;
        dollyRemaining_ = 0.0F;
        translationCheckpointPosition_ = {};
        lastTrackAnchor_ = {};
        trackAnchorValid_ = false;
        tracking_ = false;
        translationCheckpointValid_ = false;
        active_ = false;
    }
}
