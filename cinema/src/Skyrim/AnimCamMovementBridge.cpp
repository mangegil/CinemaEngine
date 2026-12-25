#include "Skyrim/AnimCamMovementBridge.h"

#include "Camera/OrbitControlBasis.h"
#include "Focus/FocusResolver.h"

#include "RE/Skyrim.h"

#include <algorithm>
#include <cmath>

namespace Cinema::Skyrim
{
    namespace
    {
        constexpr float kMinPitch = -1.35F;
        constexpr float kMaxPitch = 1.35F;
        constexpr float kMinFov = 5.0F;
        constexpr float kMaxFov = 150.0F;
        constexpr float kZoomStep = 0.05F;
        constexpr float kMinZoom = 0.0F;
        constexpr float kMaxZoom = 1.0F;
        constexpr float kExtendedZoomStep = 24.0F;
        constexpr float kZoomUnitsPerNativeScalar = kExtendedZoomStep / kZoomStep; // 480 units/scalar
        constexpr float kMaxExtendedZoomDepth = 1800.0F;
        constexpr float kMaxAutoMoveDepth = 1800.0F;
        constexpr float kHorizontalSensitivityRatio = 0.010F / 0.0035F;
        constexpr float kTwoPi = 6.28318530717958647692F;
        constexpr float kEpsilon = 0.0001F;
        constexpr float kPi = 3.14159265358979323846F;

        using Axis = Cinema::Camera::AutoMotionAxis;
        using Direction = Cinema::Camera::AutoMotionDirection;
        using Limiter = Cinema::Camera::AutoMotionLimiter;
        using Boundary = Cinema::Camera::AutoMotionBoundary;
        using AxisConfig = Cinema::Camera::AutoMotionAxisConfig;

        [[nodiscard]] float NormalizeYaw(float angle) noexcept
        {
            return std::remainder(angle, kTwoPi);
        }

        [[nodiscard]] float DirectionSign(Direction direction) noexcept
        {
            if (direction == Direction::Positive) return 1.0F;
            if (direction == Direction::Negative) return -1.0F;
            return 0.0F;
        }

        [[nodiscard]] bool HasNumericBoundary(Boundary boundary) noexcept
        {
            return boundary == Boundary::Numeric || boundary == Boundary::Both;
        }

        [[nodiscard]] bool HasCollisionBoundary(Boundary boundary) noexcept
        {
            return boundary == Boundary::Collision || boundary == Boundary::Both;
        }

        [[nodiscard]] std::size_t AxisIndex(Axis axis) noexcept
        {
            switch (axis) {
            case Axis::OrbitX: return 0;
            case Axis::OrbitY: return 1;
            case Axis::PanX: return 2;
            case Axis::PanY: return 3;
            case Axis::Roll: return 4;
            case Axis::Zoom: return 5;
            case Axis::Fov: return 6;
            case Axis::Move: return 7;
            }
            return 0;
        }

        [[nodiscard]] const AxisConfig& AxisConfigFor(const Cinema::Camera::AutoMotionConfig& config, Axis axis) noexcept
        {
            switch (axis) {
            case Axis::OrbitX: return config.orbitX;
            case Axis::OrbitY: return config.orbitY;
            case Axis::PanX: return config.panX;
            case Axis::PanY: return config.panY;
            case Axis::Roll: return config.roll;
            case Axis::Zoom: return config.zoom;
            case Axis::Fov: return config.fov;
            case Axis::Move: return config.move;
            }
            return config.orbitX;
        }

        [[nodiscard]] const char* AxisName(Axis axis) noexcept
        {
            switch (axis) {
            case Axis::OrbitX: return "ORBIT_X";
            case Axis::OrbitY: return "ORBIT_Y";
            case Axis::PanX: return "PAN_X";
            case Axis::PanY: return "PAN_Y";
            case Axis::Roll: return "ROLL";
            case Axis::Zoom: return "ZOOM";
            case Axis::Fov: return "FOV";
            case Axis::Move: return "MOVE";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* DirectionName(Direction direction) noexcept
        {
            if (direction == Direction::Negative) return "NEGATIVE";
            if (direction == Direction::Positive) return "POSITIVE";
            return "OFF";
        }

        [[nodiscard]] RE::NiQuaternion ApplyLocalRoll(const RE::NiQuaternion& rotation, float roll) noexcept
        {
            const float half = roll * 0.5F;
            const RE::NiQuaternion localRoll{ std::cos(half), 0.0F, std::sin(half), 0.0F };
            const auto& a = rotation;
            const auto& b = localRoll;
            return {
                a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
                a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w
            };
        }

        [[nodiscard]] RE::ThirdPersonState* ActiveThirdPersonState() noexcept
        {
            auto* camera = RE::PlayerCamera::GetSingleton();
            if (!camera || !camera->IsInThirdPerson() || !camera->currentState) return nullptr;
            if (camera->currentState->id != RE::CameraState::kThirdPerson) return nullptr;
            return static_cast<RE::ThirdPersonState*>(camera->currentState.get());
        }

        [[nodiscard]] bool ManualCameraInput(const Cinema::Camera::CameraInputFrame& input) noexcept
        {
            return std::abs(input.orbitX) > kEpsilon || std::abs(input.orbitY) > kEpsilon ||
                std::abs(input.panX) > kEpsilon || std::abs(input.panY) > kEpsilon ||
                std::abs(input.lookX) > kEpsilon || std::abs(input.lookY) > kEpsilon ||
                std::abs(input.orbitKeyX) > kEpsilon || std::abs(input.orbitKeyY) > kEpsilon ||
                std::abs(input.panKeyX) > kEpsilon || std::abs(input.panKeyY) > kEpsilon ||
                std::abs(input.zoomAxis) > kEpsilon || std::abs(input.fovAxis) > kEpsilon ||
                input.zoomSteps != 0 || input.fovSteps != 0 || input.rollLeft || input.rollRight;
        }

        [[nodiscard]] float RefocusFrameError(
            const RE::NiPoint3& localTarget,
            const RE::NiCamera& camera,
            float fallbackFovDegrees) noexcept
        {
            // BF26D is intentionally based on the final rendered camera-local
            // target. ThirdPerson runtime evidence established local +X as the
            // optical axis, local +Y as screen-up, and local +Z as screen-right.
            if (!std::isfinite(localTarget.x) || !std::isfinite(localTarget.y) || !std::isfinite(localTarget.z)) return 8.0F;
            if (localTarget.x <= 0.001F) return 8.0F; // target behind the rendered camera

            const auto& frustum = camera.GetRuntimeData2().viewFrustum;
            if (!frustum.bOrtho) {
                const float rawLeft = std::abs(frustum.fLeft);
                const float rawRight = std::abs(frustum.fRight);
                const float rawTop = std::abs(frustum.fTop);
                const float rawBottom = std::abs(frustum.fBottom);
                const float nearPlane = std::abs(frustum.fNear);

                if (std::isfinite(rawLeft) && std::isfinite(rawRight) &&
                    std::isfinite(rawTop) && std::isfinite(rawBottom) &&
                    rawLeft > 0.0001F && rawRight > 0.0001F &&
                    rawTop > 0.0001F && rawBottom > 0.0001F) {
                    // Gamebryo-derived runtimes are seen with both normalized
                    // slope-style frusta and near-plane-scaled extents. Pick the
                    // convention that best agrees with the live camera FOV, then
                    // normalize target x/y/z in slope space. This keeps 1.0 tied
                    // to the actual rendered edge instead of accidentally
                    // multiplying a normalized frustum by fNear.
                    float extentScale = 1.0F;
                    if (std::isfinite(nearPlane) && nearPlane > 0.0001F) {
                        const float expectedSlope = std::tan(
                            std::clamp(fallbackFovDegrees, 10.0F, 140.0F) * (kPi / 360.0F));
                        const float representative = std::max(rawLeft, rawRight);
                        const float scaledRepresentative = representative / nearPlane;
                        if (expectedSlope > 0.0001F && representative > 0.0001F && scaledRepresentative > 0.0001F) {
                            const float rawScore = std::abs(std::log(representative / expectedSlope));
                            const float scaledScore = std::abs(std::log(scaledRepresentative / expectedSlope));
                            if (scaledScore + 0.05F < rawScore) extentScale = 1.0F / nearPlane;
                        }
                    }

                    const float horizontalSlope = localTarget.z >= 0.0F ?
                        rawRight * extentScale : rawLeft * extentScale;
                    const float verticalSlope = localTarget.y >= 0.0F ?
                        rawTop * extentScale : rawBottom * extentScale;
                    if (horizontalSlope > 0.0001F && verticalSlope > 0.0001F) {
                        const float horizontal = std::abs(localTarget.z / localTarget.x) / horizontalSlope;
                        const float vertical = std::abs(localTarget.y / localTarget.x) / verticalSlope;
                        const float error = std::max(horizontal, vertical);
                        if (std::isfinite(error)) return error;
                    }
                }
            }

            // Fail-soft fallback for unusual frustum metadata. The exact edge
            // contract still remains conservative: >=1 is treated as outside.
            const float safeHalfFov = std::clamp(fallbackFovDegrees, 10.0F, 140.0F) * (kPi / 360.0F);
            const float horizontalAngle = std::atan2(std::abs(localTarget.z), std::max(0.001F, localTarget.x));
            const float verticalAngle = std::atan2(
                std::abs(localTarget.y),
                std::max(0.001F, std::sqrt(localTarget.x * localTarget.x + localTarget.z * localTarget.z)));
            return std::max(horizontalAngle, verticalAngle) / std::max(0.05F, safeHalfFov);
        }

        [[nodiscard]] RE::NiMatrix3 AxisAngleMatrix(const Cinema::Core::Vec3& axis, float angle) noexcept
        {
            RE::NiMatrix3 out{};
            const float c = std::cos(angle);
            const float s = std::sin(angle);
            const float t = 1.0F - c;
            const float x = axis.x;
            const float y = axis.y;
            const float z = axis.z;

            out.entry[0][0] = c + x * x * t;
            out.entry[0][1] = x * y * t - z * s;
            out.entry[0][2] = x * z * t + y * s;
            out.entry[1][0] = y * x * t + z * s;
            out.entry[1][1] = c + y * y * t;
            out.entry[1][2] = y * z * t - x * s;
            out.entry[2][0] = z * x * t - y * s;
            out.entry[2][1] = z * y * t + x * s;
            out.entry[2][2] = c + z * z * t;
            return out;
        }

        [[nodiscard]] bool BuildRefocusCorrection(
            const RE::NiPoint3& localTarget,
            float strength,
            RE::NiMatrix3& out) noexcept
        {
            const float length = std::sqrt(
                localTarget.x * localTarget.x + localTarget.y * localTarget.y + localTarget.z * localTarget.z);
            if (!std::isfinite(length) || length <= 0.001F || strength <= 0.0001F) return false;

            const Cinema::Core::Vec3 direction{
                localTarget.x / length,
                localTarget.y / length,
                localTarget.z / length
            };
            const float dot = std::clamp(direction.x, -1.0F, 1.0F);
            float angle = std::acos(dot);
            if (!std::isfinite(angle) || angle <= 0.00001F) return false;

            // cross(+X, target) = (0, -target.z, target.y)
            Cinema::Core::Vec3 axis{ 0.0F, -direction.z, direction.y };
            float axisLength = Cinema::Core::Length(axis);
            if (axisLength <= 0.0001F) {
                // Exactly behind is the only ambiguous case. Prefer screen-up
                // as the deterministic recovery axis rather than choosing a
                // frame-dependent random flip.
                if (dot > 0.0F) return false;
                axis = { 0.0F, 1.0F, 0.0F };
                axisLength = 1.0F;
            }
            axis = Cinema::Core::Scale(axis, 1.0F / axisLength);
            angle *= std::clamp(strength, 0.0F, 1.0F);
            out = AxisAngleMatrix(axis, angle);
            return true;
        }

        [[nodiscard]] const char* RefocusStateName(
            const Cinema::Camera::RenderRefocusPolicy::Runtime& state,
            bool enabled,
            bool targetValid) noexcept
        {
            if (!enabled) return "OFF";
            if (!targetValid) return "TARGET_LOST";
            if (state.userOverride) return "USER_OVERRIDE";
            if (state.active) return state.hardTrigger ? "RECOVER_HARD" : "RECOVER";
            if (state.waiting) return "WAITING";
            return "IDLE";
        }
    }

    AnimCamMovementBridge& AnimCamMovementBridge::GetSingleton() noexcept
    {
        static AnimCamMovementBridge bridge;
        return bridge;
    }

    bool AnimCamMovementBridge::CaptureAndEnable() noexcept
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        auto* state = ActiveThirdPersonState();
        if (!camera || !state) {
            spdlog::error("M1_ANIMCAM_NATIVE enable=FAIL reason=THIRDPERSON_NOT_ACTIVE");
            return false;
        }

        if (!captured_) {
            savedToggleAnimCam_ = state->toggleAnimCam;
            savedFreeRotationEnabled_ = state->freeRotationEnabled;
            savedApplyOffsets_ = state->applyOffsets;
            savedExpectedOffset_ = { state->posOffsetExpected.x, state->posOffsetExpected.y, state->posOffsetExpected.z };
            savedActualOffset_ = { state->posOffsetActual.x, state->posOffsetActual.y, state->posOffsetActual.z };
            savedTargetZoom_ = state->targetZoomOffset;
            savedCurrentZoom_ = state->currentZoomOffset;
            savedWorldFov_ = camera->worldFOV;
            manualRoll_ = 0.0F;
            extendedZoomDepth_ = 0.0F;
            autoMoveDepth_ = 0.0F;
            ResetAutoMotionRuntime();
            captured_ = true;
        }

        state->toggleAnimCam = true;
        state->freeRotationEnabled = true;
        state->applyOffsets = true;
        state->UpdateRotation();
        active_ = true;

        spdlog::info(
            "M1_ANIMCAM_NATIVE state=ACTIVE currentThirdPerson=1 toggleAnimCam={} freeRotationEnabled={} freeRot=({:.4f},{:.4f}) zoom={:.4f}",
            state->toggleAnimCam ? 1 : 0,
            state->freeRotationEnabled ? 1 : 0,
            state->freeRotation.x, state->freeRotation.y,
            state->targetZoomOffset);
        return true;
    }

    bool AnimCamMovementBridge::SetMovementUnlocked(bool unlocked) noexcept
    {
        if (unlocked) {
            if (!active_) return CaptureAndEnable();
            auto* state = ActiveThirdPersonState();
            if (!state) return false;
            state->freeRotationEnabled = true;
            state->applyOffsets = true;
            return true;
        }
        Restore();
        return true;
    }

    void AnimCamMovementBridge::ResetAutoMotionRuntime() noexcept
    {
        autoAxis_ = {};
        autoSnapshot_ = {};
        autoLogSeconds_ = 0.0F;
        ++autoRevision_;
        Cinema::Camera::RenderRefocusPolicy::Reset(refocusRuntime_);
        refocusTargetWorld_ = {};
        refocusDtSeconds_ = 0.0F;
        refocusTargetValid_ = false;
        refocusAutoMotionMode_ = false;
        refocusManualInput_ = false;
        ++refocusRevision_;
        RefreshAutoSnapshot();
    }

    void AnimCamMovementBridge::RefreshAutoSnapshot() noexcept
    {
        autoSnapshot_.orbitX = autoAxis_[0].direction;
        autoSnapshot_.orbitY = autoAxis_[1].direction;
        autoSnapshot_.panX = autoAxis_[2].direction;
        autoSnapshot_.panY = autoAxis_[3].direction;
        autoSnapshot_.roll = autoAxis_[4].direction;
        autoSnapshot_.zoom = autoAxis_[5].direction;
        autoSnapshot_.fov = autoAxis_[6].direction;
        autoSnapshot_.move = autoAxis_[7].direction;
        autoSnapshot_.orbitXStopped = autoAxis_[0].stopped;
        autoSnapshot_.orbitYStopped = autoAxis_[1].stopped;
        autoSnapshot_.panXStopped = autoAxis_[2].stopped;
        autoSnapshot_.panYStopped = autoAxis_[3].stopped;
        autoSnapshot_.rollStopped = autoAxis_[4].stopped;
        autoSnapshot_.zoomStopped = autoAxis_[5].stopped;
        autoSnapshot_.fovStopped = autoAxis_[6].stopped;
        autoSnapshot_.moveStopped = autoAxis_[7].stopped;
        autoSnapshot_.refocusActive = refocusRuntime_.active;
        autoSnapshot_.refocusWaiting = refocusRuntime_.waiting;
        autoSnapshot_.refocusHardTrigger = refocusRuntime_.hardTrigger;
        autoSnapshot_.refocusFrameError = refocusRuntime_.frameError;
        autoSnapshot_.revision = autoRevision_ + refocusRevision_;
    }

    void AnimCamMovementBridge::UpdateRefocusContext(
        const Cinema::Camera::AutoRefocusConfig& config,
        bool autoMotionMode,
        Cinema::Core::SceneEpoch sceneEpoch,
        const Cinema::Camera::CameraInputFrame& input,
        float dtSeconds) noexcept
    {
        refocusConfig_ = config;
        refocusAutoMotionMode_ = autoMotionMode;
        refocusManualInput_ = ManualCameraInput(input);
        refocusDtSeconds_ = std::clamp(dtSeconds, 0.0F, 0.10F);

        Cinema::Camera::FocusSample focus{};
        refocusTargetValid_ = autoMotionMode &&
            Cinema::Focus::FocusResolver::GetSingleton().Resolve(sceneEpoch, focus) &&
            focus.valid && Cinema::Core::IsFinite(focus.position);
        refocusTargetWorld_ = refocusTargetValid_ ? focus.position : Cinema::Core::Vec3{};
    }

    void AnimCamMovementBridge::ReconcileAutoMotionConfig(const Cinema::Camera::AutoMotionConfig& config) noexcept
    {
        auto* state = ActiveThirdPersonState();
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!state || !camera) return;

        for (Axis axis : { Axis::OrbitX, Axis::OrbitY, Axis::PanX, Axis::PanY, Axis::Roll, Axis::Zoom, Axis::Fov, Axis::Move }) {
            const auto& source = AxisConfigFor(config, axis);
            auto& runtime = autoAxis_[AxisIndex(axis)];
            if (!runtime.initialized || runtime.commandRevision != source.commandRevision) {
                runtime.initialized = true;
                runtime.commandRevision = source.commandRevision;
                runtime.direction = source.direction;
                runtime.elapsed = 0.0F;
                runtime.stopped = false;
                switch (axis) {
                case Axis::OrbitX:
                case Axis::OrbitY:
                    runtime.logicalValue = 0.0F;
                    runtime.center = 0.0F;
                    break;
                case Axis::PanX: runtime.center = state->posOffsetExpected.x; break;
                case Axis::PanY: runtime.center = state->posOffsetExpected.z; break;
                case Axis::Roll: runtime.center = manualRoll_; break;
                case Axis::Zoom: runtime.center = extendedZoomDepth_; break;
                case Axis::Fov: runtime.center = camera->worldFOV; break;
                case Axis::Move: runtime.center = autoMoveDepth_; break;
                }
                ++autoRevision_;
                spdlog::info(
                    "M1_ANIMCAM_AUTOMOTION state=ARM axis={} direction={} limiter={} boundary={} range={:.3f} commandRevision={}",
                    AxisName(axis), DirectionName(runtime.direction), static_cast<int>(source.limiter),
                    static_cast<int>(source.boundary), source.range, source.commandRevision);
            } else if (source.direction == Direction::Off && runtime.direction != Direction::Off) {
                runtime.direction = Direction::Off;
                runtime.stopped = false;
                runtime.elapsed = 0.0F;
                ++autoRevision_;
            }
        }
        RefreshAutoSnapshot();
    }

    void AnimCamMovementBridge::ApplyAutoMotion(
        const Cinema::Camera::AutoMotionConfig& config,
        const Cinema::Camera::CameraTuning& tuning,
        float dtSeconds,
        const Cinema::Camera::CameraInputFrame& input,
        RE::ThirdPersonState& state,
        RE::PlayerCamera& camera) noexcept
    {
        const float dt = std::clamp(dtSeconds, 0.0F, 0.10F);
        if (dt <= 0.0F) return;

        ReconcileAutoMotionConfig(config);

        auto applySpatialLimit = [&](Axis axis, const AxisConfig& source, float& value, float speed, bool angular) {
            auto& runtime = autoAxis_[AxisIndex(axis)];
            if (runtime.direction == Direction::Off) return;
            const float sign = DirectionSign(runtime.direction);
            value += sign * speed * dt;
            if (angular) value = NormalizeYaw(value);

            if (source.limiter == Limiter::Off || !HasNumericBoundary(source.boundary) || source.range <= kEpsilon) return;
            float delta = angular ? NormalizeYaw(value - runtime.center) : value - runtime.center;
            if (std::abs(delta) < source.range) return;

            const float edge = runtime.center + (delta >= 0.0F ? source.range : -source.range);
            value = angular ? NormalizeYaw(edge) : edge;
            if (source.limiter == Limiter::Bounce) {
                runtime.direction = runtime.direction == Direction::Positive ? Direction::Negative : Direction::Positive;
                runtime.elapsed = 0.0F;
                ++autoRevision_;
                spdlog::info("M1_ANIMCAM_AUTOMOTION state=EDGE axis={} source=NUMERIC action=BOUNCE direction={}",
                    AxisName(axis), DirectionName(runtime.direction));
            } else if (source.limiter == Limiter::Stop) {
                runtime.direction = Direction::Off;
                runtime.stopped = true;
                ++autoRevision_;
                spdlog::info("M1_ANIMCAM_AUTOMOTION state=EDGE axis={} source=NUMERIC action=STOP", AxisName(axis));
            }
        };

        // BF26B screen-basis reconciliation for Auto Orbit. Limiter progress is
        // tracked in logical H/V coordinates; only this frame's delta is mapped
        // into native ThirdPerson yaw/pitch, so H remains visually horizontal
        // after Rotation H+V has rolled the final render frame.
        auto stepLogicalOrbit = [&](Axis axis, const AxisConfig& source) noexcept {
            auto& runtime = autoAxis_[AxisIndex(axis)];
            if (runtime.direction == Direction::Off) return 0.0F;
            const float before = runtime.logicalValue;
            runtime.logicalValue += DirectionSign(runtime.direction) * tuning.autoOrbitRadiansPerSecond * dt;
            if (source.limiter != Limiter::Off && HasNumericBoundary(source.boundary) && source.range > kEpsilon) {
                const float delta = runtime.logicalValue - runtime.center;
                if (std::abs(delta) >= source.range) {
                    runtime.logicalValue = runtime.center + (delta >= 0.0F ? source.range : -source.range);
                    if (source.limiter == Limiter::Bounce) {
                        runtime.direction = runtime.direction == Direction::Positive ? Direction::Negative : Direction::Positive;
                        runtime.elapsed = 0.0F;
                        ++autoRevision_;
                        spdlog::info("M1_ANIMCAM_AUTOMOTION state=EDGE axis={} source=NUMERIC action=BOUNCE direction={}",
                            AxisName(axis), DirectionName(runtime.direction));
                    } else if (source.limiter == Limiter::Stop) {
                        runtime.direction = Direction::Off;
                        runtime.stopped = true;
                        ++autoRevision_;
                        spdlog::info("M1_ANIMCAM_AUTOMOTION state=EDGE axis={} source=NUMERIC action=STOP", AxisName(axis));
                    }
                }
            }
            return runtime.logicalValue - before;
        };

        float autoYawDelta = stepLogicalOrbit(Axis::OrbitX, config.orbitX);
        float autoPitchDelta = stepLogicalOrbit(Axis::OrbitY, config.orbitY);
        if (input.renderLocalRotationActive && (autoYawDelta != 0.0F || autoPitchDelta != 0.0F)) {
            Cinema::Camera::OrbitControlBasis::CompensateOrbitDelta(
                state.freeRotation.y, input.renderLocalYaw, input.renderLocalPitch, autoYawDelta, autoPitchDelta);
        }
        state.freeRotation.x = NormalizeYaw(state.freeRotation.x + autoYawDelta);
        state.freeRotation.y = std::clamp(state.freeRotation.y + autoPitchDelta, kMinPitch, kMaxPitch);
        applySpatialLimit(Axis::PanX, config.panX, state.posOffsetExpected.x, tuning.autoPanUnitsPerSecond, false);
        applySpatialLimit(Axis::PanY, config.panY, state.posOffsetExpected.z, tuning.autoPanUnitsPerSecond, false);
        applySpatialLimit(Axis::Roll, config.roll, manualRoll_, tuning.autoRollRadiansPerSecond, true);

        auto applyTimerBoundary = [&](Axis axis, const AxisConfig& source) {
            auto& runtime = autoAxis_[AxisIndex(axis)];
            if (runtime.direction == Direction::Off) return;
            if (source.limiter == Limiter::Off || !HasNumericBoundary(source.boundary) || source.range <= kEpsilon) return;
            runtime.elapsed += dt;
            if (runtime.elapsed + kEpsilon < source.range) return;
            runtime.elapsed = 0.0F;
            if (source.limiter == Limiter::Bounce) {
                runtime.direction = runtime.direction == Direction::Positive ? Direction::Negative : Direction::Positive;
                ++autoRevision_;
                spdlog::info("M1_ANIMCAM_AUTOMOTION state=EDGE axis={} source=TIMER action=BOUNCE direction={}",
                    AxisName(axis), DirectionName(runtime.direction));
            } else if (source.limiter == Limiter::Stop) {
                runtime.direction = Direction::Off;
                runtime.stopped = true;
                ++autoRevision_;
                spdlog::info("M1_ANIMCAM_AUTOMOTION state=EDGE axis={} source=TIMER action=STOP", AxisName(axis));
            }
        };

        // Auto Zoom keeps BF25H's proven native-zoom + local-depth ownership.
        // Positive=OUT, Negative=IN. Speed is expressed in world units/s; the
        // native 0..1 segment uses the same 24u/0.05 relationship as manual wheel.
        {
            auto& runtime = autoAxis_[AxisIndex(Axis::Zoom)];
            const float amount = DirectionSign(runtime.direction) * tuning.autoZoomUnitsPerSecond * dt;
            if (amount > 0.0F) {
                float remaining = amount;
                if (state.targetZoomOffset < kMaxZoom - kEpsilon) {
                    const float capacityUnits = (kMaxZoom - state.targetZoomOffset) * kZoomUnitsPerNativeScalar;
                    const float nativeUnits = std::min(remaining, capacityUnits);
                    state.targetZoomOffset = std::min(kMaxZoom, state.targetZoomOffset + nativeUnits / kZoomUnitsPerNativeScalar);
                    remaining -= nativeUnits;
                }
                if (remaining > 0.0F) extendedZoomDepth_ = std::min(kMaxExtendedZoomDepth, extendedZoomDepth_ + remaining);
            } else if (amount < 0.0F) {
                float remaining = -amount;
                const float depthUnits = std::min(remaining, extendedZoomDepth_);
                extendedZoomDepth_ -= depthUnits;
                remaining -= depthUnits;
                if (remaining > 0.0F) {
                    state.targetZoomOffset = std::max(kMinZoom, state.targetZoomOffset - remaining / kZoomUnitsPerNativeScalar);
                }
            }
        }

        // FoV is lens-only. Negative=NARROW, Positive=WIDE.
        {
            auto& runtime = autoAxis_[AxisIndex(Axis::Fov)];
            camera.worldFOV = std::clamp(
                camera.worldFOV + DirectionSign(runtime.direction) * tuning.autoFovDegreesPerSecond * dt,
                kMinFov, kMaxFov);
        }

        // Move is a separate local-depth translation channel. Positive=AWAY,
        // Negative=CLOSER; it never mutates native zoom ownership.
        {
            auto& runtime = autoAxis_[AxisIndex(Axis::Move)];
            autoMoveDepth_ = std::clamp(
                autoMoveDepth_ + DirectionSign(runtime.direction) * tuning.autoMoveUnitsPerSecond * dt,
                -kMaxAutoMoveDepth, kMaxAutoMoveDepth);
        }

        // TIMER boundaries are evaluated after this frame's physical/lens step,
        // matching the confirmed TFC solver: the edge frame reaches its limit,
        // then BOUNCE changes the direction used by the following frame.
        applyTimerBoundary(Axis::Zoom, config.zoom);
        applyTimerBoundary(Axis::Fov, config.fov);
        applyTimerBoundary(Axis::Move, config.move);

        // ThirdPerson continues to own physical wall safety. BF25I deliberately
        // does not synthesize a second Havok solver in this adapter. Keep collision
        // limiter intent visible in diagnostics for runtime parity testing.
        bool collisionIntent = false;
        for (Axis axis : { Axis::OrbitX, Axis::OrbitY, Axis::PanX, Axis::PanY, Axis::Zoom, Axis::Move }) {
            const auto& source = AxisConfigFor(config, axis);
            const auto& runtime = autoAxis_[AxisIndex(axis)];
            collisionIntent = collisionIntent ||
                (runtime.direction != Direction::Off && source.limiter != Limiter::Off && HasCollisionBoundary(source.boundary));
        }

        RefreshAutoSnapshot();
        autoLogSeconds_ += dt;
        if (autoLogSeconds_ >= 0.50F) {
            autoLogSeconds_ = 0.0F;
            spdlog::info(
                "M1_ANIMCAM_AUTOMOTION state=TICK orbit=({},{}) pan=({},{}) roll={} zoom={} fov={} move={} zoomDepth={:.1f} moveDepth={:.1f} fovValue={:.1f} collisionIntent={} collisionAuthority=NATIVE_THIRDPERSON refocus={} refocusFrameError={:.3f} refocusStrength={:.3f}",
                DirectionName(autoAxis_[0].direction), DirectionName(autoAxis_[1].direction),
                DirectionName(autoAxis_[2].direction), DirectionName(autoAxis_[3].direction),
                DirectionName(autoAxis_[4].direction), DirectionName(autoAxis_[5].direction),
                DirectionName(autoAxis_[6].direction), DirectionName(autoAxis_[7].direction),
                extendedZoomDepth_, autoMoveDepth_, camera.worldFOV, collisionIntent ? 1 : 0,
                RefocusStateName(refocusRuntime_, refocusAutoMotionMode_ && refocusConfig_.enabled, refocusTargetValid_),
                refocusRuntime_.frameError, refocusRuntime_.strength);
        }
    }

    void AnimCamMovementBridge::ApplyCameraFrame(
        const Cinema::Camera::CameraInputFrame& input,
        const Cinema::Camera::CameraTuning& tuning,
        const Cinema::Camera::AutoMotionConfig& autoMotion,
        bool autoMotionMode,
        Cinema::Core::SceneEpoch sceneEpoch,
        float dtSeconds) noexcept
    {
        if (!active_) return;
        auto* camera = RE::PlayerCamera::GetSingleton();
        auto* state = ActiveThirdPersonState();
        if (!camera || !state) return;

        UpdateRefocusContext(autoMotion.refocus, autoMotionMode, sceneEpoch, input, dtSeconds);

        const bool manualTranslationIntent = input.orbitX != 0.0F || input.orbitY != 0.0F ||
            input.panX != 0.0F || input.panY != 0.0F || input.zoomSteps != 0;
        const bool autoTranslationIntent = autoMotionMode && (
            autoMotion.orbitX.direction != Cinema::Camera::AutoMotionDirection::Off ||
            autoMotion.orbitY.direction != Cinema::Camera::AutoMotionDirection::Off ||
            autoMotion.panX.direction != Cinema::Camera::AutoMotionDirection::Off ||
            autoMotion.panY.direction != Cinema::Camera::AutoMotionDirection::Off ||
            autoMotion.zoom.direction != Cinema::Camera::AutoMotionDirection::Off ||
            autoMotion.move.direction != Cinema::Camera::AutoMotionDirection::Off);
        translationIntentActive_ = manualTranslationIntent || autoTranslationIntent;

        const float horizontalSensitivity = tuning.orbitSensitivity * kHorizontalSensitivityRatio;
        float manualYawDelta = input.orbitX * horizontalSensitivity;
        float manualPitchDelta = input.orbitY * tuning.orbitSensitivity;
        if (input.renderLocalRotationActive && (manualYawDelta != 0.0F || manualPitchDelta != 0.0F)) {
            Cinema::Camera::OrbitControlBasis::CompensateOrbitDelta(
                state->freeRotation.y, input.renderLocalYaw, input.renderLocalPitch, manualYawDelta, manualPitchDelta);
        }
        state->freeRotation.x = NormalizeYaw(state->freeRotation.x + manualYawDelta);
        state->freeRotation.y = std::clamp(state->freeRotation.y + manualPitchDelta, kMinPitch, kMaxPitch);

        // R32: X/Z actual offset is native ThirdPerson interpolation authority unless
        // Cinema is actively authoring that exact Pan axis. R31 runtime proved that
        // Skyrim can switch posOffsetExpected.x by 25-30 units on locomotion reversal;
        // mirroring Expected -> Actual here collapsed native interpolation into a
        // one-frame whole-screen hitch. Keep explicit Cinema Pan immediate, but never
        // copy an unrelated native target into the other lateral axis.
        if (input.panX != 0.0F) {
            state->posOffsetExpected.x -= input.panX * tuning.panSensitivity;
            state->posOffsetActual.x = state->posOffsetExpected.x;
        }
        if (input.panY != 0.0F) {
            state->posOffsetExpected.z += input.panY * tuning.panSensitivity;
            state->posOffsetActual.z = state->posOffsetExpected.z;
        }

        if (input.zoomSteps != 0) {
            int remaining = input.zoomSteps;
            while (remaining != 0) {
                if (remaining < 0) {
                    if (state->targetZoomOffset < kMaxZoom - kEpsilon) {
                        state->targetZoomOffset = std::min(kMaxZoom, state->targetZoomOffset + kZoomStep);
                    } else {
                        extendedZoomDepth_ = std::min(kMaxExtendedZoomDepth, extendedZoomDepth_ + kExtendedZoomStep);
                    }
                    ++remaining;
                } else {
                    if (extendedZoomDepth_ > kEpsilon) {
                        extendedZoomDepth_ = std::max(0.0F, extendedZoomDepth_ - kExtendedZoomStep);
                    } else {
                        state->targetZoomOffset = std::max(kMinZoom, state->targetZoomOffset - kZoomStep);
                    }
                    --remaining;
                }
            }
        }
        if (input.fovSteps != 0) {
            camera->worldFOV = std::clamp(
                camera->worldFOV - static_cast<float>(input.fovSteps) * tuning.fovDegreesPerStep,
                kMinFov, kMaxFov);
        }

        const float dt = std::clamp(dtSeconds, 0.0F, 0.10F);
        const float rollDirection = (input.rollRight ? 1.0F : 0.0F) - (input.rollLeft ? 1.0F : 0.0F);
        if (rollDirection != 0.0F) {
            manualRoll_ = NormalizeYaw(manualRoll_ + rollDirection * tuning.rollRadiansPerSecond * dt);
        }

        if (autoMotionMode) {
            ApplyAutoMotion(autoMotion, tuning, dt, input, *state, *camera);
        } else {
            // Keep the configured camera state, but retire transient limiter/timer
            // ownership so switching back into Auto Motion seeds from the visible pose.
            bool hadAutomation = false;
            for (const auto& axis : autoAxis_) hadAutomation = hadAutomation || axis.direction != Direction::Off || axis.stopped;
            if (hadAutomation) ResetAutoMotionRuntime();
        }

        // Compose Zoom-owned and Move-owned local depth after both manual and
        // automatic channels. This keeps BF25H zoom and C11 Move ownership distinct.
        state->posOffsetExpected.y = savedExpectedOffset_.y - extendedZoomDepth_ - autoMoveDepth_;
        state->posOffsetActual.y = state->posOffsetExpected.y;

        // Auto Pan is an explicit Cinema offset owner and keeps its historical
        // immediate response. With Pan OFF, leave native posOffsetActual X/Z alone
        // so ThirdPersonState can converge toward its own Expected target normally.
        if (autoMotionMode && autoMotion.panX.direction != Cinema::Camera::AutoMotionDirection::Off) {
            state->posOffsetActual.x = state->posOffsetExpected.x;
        }
        if (autoMotionMode && autoMotion.panY.direction != Cinema::Camera::AutoMotionDirection::Off) {
            state->posOffsetActual.z = state->posOffsetExpected.z;
        }

        state->freeRotationEnabled = true;
        state->UpdateRotation();

        if (rollDirection != 0.0F || input.zoomSteps != 0) {
            spdlog::info(
                "M1_ANIMCAM_CAMERA roll={:.4f} rollInput={:.0f} zoomTarget={:.4f} zoomCurrent={:.4f} zoomDepth={:.1f} moveDepth={:.1f} localY={:.1f} zoomSteps={}",
                manualRoll_, rollDirection, state->targetZoomOffset, state->currentZoomOffset,
                extendedZoomDepth_, autoMoveDepth_, state->posOffsetExpected.y, input.zoomSteps);
        }
    }

    bool AnimCamMovementBridge::ApplyRenderedRefocus(RE::NiTransform& transform, const RE::NiCamera& camera) noexcept
    {
        const bool enabled = active_ && refocusAutoMotionMode_ && refocusConfig_.enabled;
        const bool targetValid = refocusTargetValid_ && Cinema::Core::IsFinite(refocusTargetWorld_);

        RE::NiPoint3 localTarget{};
        float frameError = 0.0F;
        if (targetValid) {
            const RE::NiPoint3 worldDelta{
                refocusTargetWorld_.x - transform.translate.x,
                refocusTargetWorld_.y - transform.translate.y,
                refocusTargetWorld_.z - transform.translate.z
            };
            localTarget = transform.rotate.Transpose() * worldDelta;
            const auto* playerCamera = RE::PlayerCamera::GetSingleton();
            const float fallbackFov = playerCamera ? playerCamera->worldFOV : 70.0F;
            frameError = RefocusFrameError(localTarget, camera, fallbackFov);
        }

        const bool beforeActive = refocusRuntime_.active;
        const bool beforeWaiting = refocusRuntime_.waiting;
        const bool beforeHard = refocusRuntime_.hardTrigger;
        const bool beforeOverride = refocusRuntime_.userOverride;
        Cinema::Camera::RenderRefocusPolicy::Step(
            refocusRuntime_, refocusConfig_, frameError,
            enabled && targetValid, refocusManualInput_, refocusDtSeconds_);

        if (beforeActive != refocusRuntime_.active || beforeWaiting != refocusRuntime_.waiting ||
            beforeHard != refocusRuntime_.hardTrigger || beforeOverride != refocusRuntime_.userOverride) {
            ++refocusRevision_;
            spdlog::info(
                "M1_ANIMCAM_REFOCUS state={} frameError={:.3f} strength={:.3f} targetValid={} manualOverride={} local=({:.2f},{:.2f},{:.2f}) orientationOnly=1 positionMutation=0",
                RefocusStateName(refocusRuntime_, enabled, targetValid),
                refocusRuntime_.frameError, refocusRuntime_.strength,
                targetValid ? 1 : 0, refocusRuntime_.userOverride ? 1 : 0,
                localTarget.x, localTarget.y, localTarget.z);
        }
        RefreshAutoSnapshot();

        if (!targetValid || refocusRuntime_.strength <= 0.0001F) return false;
        RE::NiMatrix3 correction{};
        if (!BuildRefocusCorrection(localTarget, refocusRuntime_.strength, correction)) return false;
        transform.rotate = transform.rotate * correction;
        return true;
    }

    bool AnimCamMovementBridge::ApplyRenderedRoll(RE::NiQuaternion& rotation) const noexcept
    {
        if (!active_ || std::abs(manualRoll_) <= 0.00001F) return false;
        rotation = ApplyLocalRoll(rotation, manualRoll_);
        return true;
    }

    void AnimCamMovementBridge::Restore() noexcept
    {
        if (!captured_) {
            active_ = false;
            translationIntentActive_ = false;
            return;
        }

        auto* camera = RE::PlayerCamera::GetSingleton();
        auto* state = camera && camera->cameraStates[RE::CameraState::kThirdPerson]
            ? static_cast<RE::ThirdPersonState*>(camera->cameraStates[RE::CameraState::kThirdPerson].get())
            : nullptr;
        if (state) {
            state->toggleAnimCam = savedToggleAnimCam_;
            state->freeRotationEnabled = savedFreeRotationEnabled_;
            state->applyOffsets = savedApplyOffsets_;
            state->posOffsetExpected = { savedExpectedOffset_.x, savedExpectedOffset_.y, savedExpectedOffset_.z };
            state->posOffsetActual = { savedActualOffset_.x, savedActualOffset_.y, savedActualOffset_.z };
            state->targetZoomOffset = savedTargetZoom_;
            state->currentZoomOffset = savedCurrentZoom_;
            state->UpdateRotation();
        }
        if (camera) camera->worldFOV = savedWorldFov_;

        spdlog::info("M1_ANIMCAM_NATIVE state=RESTORED thirdPersonPresent={} cameraRootMutation=0", state ? 1 : 0);
        captured_ = false;
        active_ = false;
        savedToggleAnimCam_ = false;
        savedFreeRotationEnabled_ = false;
        savedApplyOffsets_ = false;
        savedExpectedOffset_ = {};
        savedActualOffset_ = {};
        savedTargetZoom_ = 0.0F;
        savedCurrentZoom_ = 0.0F;
        savedWorldFov_ = 0.0F;
        manualRoll_ = 0.0F;
        extendedZoomDepth_ = 0.0F;
        autoMoveDepth_ = 0.0F;
        translationIntentActive_ = false;
        ResetAutoMotionRuntime();
    }
}
