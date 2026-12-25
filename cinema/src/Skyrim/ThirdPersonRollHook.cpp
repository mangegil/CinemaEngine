#include "Skyrim/ThirdPersonRollHook.h"

#include "Skyrim/AnimCamMovementBridge.h"

#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace Cinema::Skyrim
{
    namespace
    {
        std::atomic_bool installed{};
        std::atomic_bool renderAutoRotation{};
        // BF25K/BF25M: camera-local Auto Rotation is published as one coherent
        // yaw+pitch snapshot. The main thread owns integration; camera hooks only
        // consume the snapshot.
        std::atomic_uint64_t autoRotationAngles{};
        // HF14A16 Player POV orientation is published independently from Auto
        // Rotation. Each component is an IEEE-754 float bit-pattern.
        std::atomic_uint32_t firstPersonPovYawBits{};
        std::atomic_uint32_t firstPersonPovPitchBits{};
        std::atomic_uint32_t firstPersonPovRollBits{};
        std::atomic_uint32_t playerPovRenderRollBits{};
        std::atomic_bool playerPovHeadtrackEnabled{};
        std::atomic_uint32_t playerPovHeadtrackXBits{};
        std::atomic_uint32_t playerPovHeadtrackYBits{};
        std::atomic_uint32_t playerPovHeadtrackZBits{};
        std::atomic_bool firstPersonPovEnabled{};

        // HF14A19R17: strict native-skinning authority for Player POV body presentation.
        // Cinema may lease reversible render visibility only. The canonical 3P player
        // root must stay under Skyrim's natural hierarchy: no DynamicNode reparent,
        // no root-local writes, no body Update(), and no skinning-matrix ownership.
        std::atomic_bool firstPersonBodyBridgeEnabled{};
        constexpr std::size_t kBodyVisualLeaseCapacity = 512;
        struct BodyVisualLease final
        {
            RE::NiPointer<RE::NiAVObject> object{};
            bool originalHidden{};
            bool originalAlwaysDraw{};
            bool originalAppCulled{};
        };
        struct FirstPersonBodyBridgeState final
        {
            RE::NiPointer<RE::NiAVObject> body{};
            RE::NiPointer<RE::NiNode> naturalParent{};
            float originalWorldScale{ 1.0F };
            bool prepared{};
            bool originalHidden{};
            bool originalAlwaysDraw{};
            bool originalAppCulled{};
            bool originalFadeValid{};
            float originalFade{ 1.0F };
            std::array<BodyVisualLease, kBodyVisualLeaseCapacity> visualLeases{};
            std::size_t visualLeaseCount{};
            // Native FirstPerson ARMA/ARMO body pieces are a second render
            // representation. Keep weapon slots native, but lease/cull unique
            // editor/body partClones while Cinema presents the 3P body.
            std::array<BodyVisualLease, kBodyVisualLeaseCapacity> firstPersonVisualLeases{};
            std::size_t firstPersonVisualLeaseCount{};
            bool firstPersonVisualsCaptured{};
            std::uint64_t frame{};
        };
        FirstPersonBodyBridgeState firstPersonBodyBridge{};

        // HF14A19R25: Player POV remains physically ThirdPerson. The R21 Head-local
        // optical position is retained, but rotation authority is now taken from the
        // native ThirdPerson GetRotation output itself (the same quaternion produced
        // by UpdateRotation and consumed by the camera state). Cinema does not mutate
        // HandleLookInput, freeRotation, Actor yaw, or head/neck bones. It only applies
        // an anatomical saturating envelope to successive authoritative rotation
        // deltas at the final render boundary, so excess motion beyond the stop is
        // discarded and reverse input leaves the stop immediately with no hidden debt.
        std::atomic_bool playerPovEyeCameraEnabled{};
        constexpr float kPlayerPovOpticalClearance = 5.0F;
        constexpr float kPlayerPovHeadFallbackClearance = 8.0F;
        constexpr float kPlayerPovYawLimit = 1.2217304764F;       // 70 degrees left/right
        constexpr float kPlayerPovPitchUpLimit = 1.2217304764F;   // 70 degrees up
        constexpr float kPlayerPovPitchDownLimit = 1.3962634016F; // 80 degrees down
        // HF14A19R27: native ThirdPerson GetRotation can change Euler/forward
        // representation by almost PI without equivalent physical mouse motion.
        // Treat that as an authority discontinuity, never as look input.
        constexpr float kPlayerPovAuthorityDiscontinuity = 2.0943951024F; // 120 degrees/sample
        constexpr float kPlayerPovAuthorityStableDelta = 0.0872664626F;   // 5 degrees/sample
        constexpr float kPlayerPovAuthorityResyncError = 0.2094395102F;   // 12 degrees
        constexpr float kPlayerPovAuthorityResyncStep = 0.1745329252F;    // 10 degrees/frame
        struct PlayerPovEyeCameraState final
        {
            RE::NiPointer<RE::NiAVObject> body{};
            RE::NiPointer<RE::NiAVObject> head{};
            RE::NiPointer<RE::NiAVObject> eye{};
            RE::NiPoint3 opticalLocal{};
            RE::NiPoint3 measuredEyeLocal{};
            std::uint8_t nativeForwardMapping{ 0xFFU };
            std::uint8_t nativeRightMapping{ 0xFFU };
            RE::NiQuaternion authoritativeRotation{};
            float lastNativeYaw{};
            float lastNativePitch{};
            float lastBodyYaw{};
            float boundedRelativeYaw{};
            float boundedPitch{};
            bool lastFreeRotationEnabled{};
            bool authoritativeRotationValid{};
            bool rotationEnvelopeInitialized{};
            bool anchorIsEye{};
            bool prepared{};
            std::uint64_t authoritySequence{};
            std::uint64_t frame{};
        };
        PlayerPovEyeCameraState playerPovEyeCamera{};

        float integrationYaw{};
        float integrationPitch{};
        float traceSeconds{};

        // BF25Q: Rotation H/V use the same direction/limiter contract as the
        // other Auto Motion axes, while the final render transform remains
        // orientation-only. Runtime direction is separate from requested
        // direction so BOUNCE can reverse without mutating config ownership.
        struct RotationAxisRuntime final
        {
            Cinema::Camera::AutoMotionDirection direction{ Cinema::Camera::AutoMotionDirection::Off };
            bool stopped{};
            std::uint32_t commandRevision{};
            float anchor{};
            float elapsed{};
        };
        RotationAxisRuntime rotationHorizontal{};
        RotationAxisRuntime rotationVertical{};
        std::atomic_uint64_t autoRotationRuntimeState{};
        std::atomic_uint32_t autoRotationRuntimeRevision{};

        // BF25M: TFC -> gameplay ThirdPerson is still required for Vanilla
        // locomotion/animation. Preserve rendered continuity only during that
        // finite host handoff. This is NOT a permanent ThirdPerson world-pose
        // writer (the rejected BF21-BF23 architecture remains rejected).
        std::atomic_bool handoffPending{};
        std::atomic_bool handoffActive{};
        RE::NiTransform handoffSource{};
        std::uint64_t handoffStartMs{};
        constexpr std::uint64_t kHandoffDurationMs = 300ULL;

        // HF14A19R31: diagnostic only. R29 movement mutation and R30 camera
        // transport are both rejected. Keep a small rolling pre-history and emit
        // native ThirdPerson/Actor/root/input telemetry around each genuine
        // opposite-cardinal reversal. No transform or gameplay state is written.
        std::atomic_uint64_t gameplayReversalSequence{};
        std::atomic_uint32_t gameplayDiagnosticInputMask{};
        constexpr std::size_t kGameplayDiagnosticHistory = 10;
        constexpr std::uint32_t kGameplayDiagnosticPostFrames = 18;
        struct GameplayMovementDiagnosticFrame final
        {
            std::uint64_t frame{};
            std::uint64_t tickMs{};
            std::uint32_t inputMask{};
            RE::NiPoint2 move{};
            RE::NiPoint2 prevMove{};
            RE::NiPoint3 actorPos{};
            RE::NiPoint3 rootPos{};
            RE::NiPoint3 stateTranslation{};
            RE::NiPoint3 expectedOffset{};
            RE::NiPoint3 actualOffset{};
            RE::NiPoint3 collisionPos{};
            RE::NiPoint3 stateCameraObjPos{};
            RE::NiPoint3 cameraWorld{};
            RE::NiPoint3 cameraPrevious{};
            RE::NiPoint3 actorDelta{};
            RE::NiPoint3 rootDelta{};
            RE::NiPoint3 stateTranslationDelta{};
            RE::NiPoint3 stateCameraObjDelta{};
            RE::NiPoint3 cameraWorldDelta{};
            RE::NiPoint3 expectedOffsetDelta{};
            RE::NiPoint3 actualOffsetDelta{};
            float actorYaw{};
            float targetYaw{};
            float currentYaw{};
            float targetZoom{};
            float currentZoom{};
            float freeYaw{};
            float freePitch{};
            float collisionValid{};
            std::uint32_t deltaMs{};
            bool freeRotationEnabled{};
            bool toggleAnimCam{};
            bool applyOffsets{};
            bool stateCameraObjValid{};
        };
        struct GameplayMovementDiagnosticState final
        {
            std::array<GameplayMovementDiagnosticFrame, kGameplayDiagnosticHistory> history{};
            GameplayMovementDiagnosticFrame last{};
            std::size_t historyWrite{};
            std::size_t historyCount{};
            std::uint64_t frame{};
            std::uint64_t lastReversalSequence{};
            std::uint32_t postFramesRemaining{};
            bool lastValid{};
        };
        GameplayMovementDiagnosticState gameplayMovementDiagnostic{};

        constexpr float kTwoPi = 6.28318530717958647692F;

        [[nodiscard]] float NormalizeAngle(float angle) noexcept
        {
            return std::remainder(angle, kTwoPi);
        }

        [[nodiscard]] float MoveTowardLinear(float current, float target, float maxStep) noexcept
        {
            if (!std::isfinite(current) || !std::isfinite(target) || !std::isfinite(maxStep) || maxStep <= 0.0F) return target;
            const float delta = target - current;
            if (std::abs(delta) <= maxStep) return target;
            return current + std::copysign(maxStep, delta);
        }

        [[nodiscard]] float DirectionSign(Cinema::Camera::AutoMotionDirection direction) noexcept
        {
            using D = Cinema::Camera::AutoMotionDirection;
            if (direction == D::Positive) return 1.0F;
            if (direction == D::Negative) return -1.0F;
            return 0.0F;
        }

        [[nodiscard]] std::uint64_t EncodeDirection(Cinema::Camera::AutoMotionDirection direction) noexcept
        {
            using D = Cinema::Camera::AutoMotionDirection;
            if (direction == D::Negative) return 1ULL;
            if (direction == D::Positive) return 2ULL;
            return 0ULL;
        }

        [[nodiscard]] Cinema::Camera::AutoMotionDirection DecodeDirection(std::uint64_t encoded) noexcept
        {
            using D = Cinema::Camera::AutoMotionDirection;
            if (encoded == 1ULL) return D::Negative;
            if (encoded == 2ULL) return D::Positive;
            return D::Off;
        }

        void PublishAutoRotationRuntime() noexcept
        {
            const auto revision = autoRotationRuntimeRevision.load(std::memory_order_relaxed);
            std::uint64_t packed = EncodeDirection(rotationHorizontal.direction);
            packed |= EncodeDirection(rotationVertical.direction) << 2U;
            if (rotationHorizontal.stopped) packed |= 1ULL << 4U;
            if (rotationVertical.stopped) packed |= 1ULL << 5U;
            packed |= static_cast<std::uint64_t>(revision) << 32U;
            autoRotationRuntimeState.store(packed, std::memory_order_release);
        }

        void ArmRotationAxis(
            RotationAxisRuntime& runtime,
            const Cinema::Camera::AutoMotionAxisConfig& config,
            float currentAngle,
            const char* axisName) noexcept
        {
            if (runtime.commandRevision == config.commandRevision) return;
            runtime.commandRevision = config.commandRevision;
            runtime.direction = config.direction;
            runtime.stopped = false;
            runtime.anchor = currentAngle;
            runtime.elapsed = 0.0F;
            autoRotationRuntimeRevision.fetch_add(1, std::memory_order_relaxed);
            spdlog::info(
                "M1_AUTO_ROTATION state=ARM axis={} direction={} limiter={} boundary={} range={:.3f} commandRevision={} positionMutation=0",
                axisName, static_cast<int>(runtime.direction), static_cast<int>(config.limiter),
                config.boundary == Cinema::Camera::AutoMotionBoundary::Numeric ? "ANGLE" : "TIMER",
                config.range, config.commandRevision);
        }

        void StepRotationAxis(
            RotationAxisRuntime& runtime,
            const Cinema::Camera::AutoMotionAxisConfig& config,
            float& angle,
            float speed,
            float dt,
            const char* axisName) noexcept
        {
            using D = Cinema::Camera::AutoMotionDirection;
            using L = Cinema::Camera::AutoMotionLimiter;
            using B = Cinema::Camera::AutoMotionBoundary;

            ArmRotationAxis(runtime, config, angle, axisName);
            if (runtime.stopped || runtime.direction == D::Off || speed <= 0.0F || dt <= 0.0F) return;

            const float step = DirectionSign(runtime.direction) * speed * dt;
            if (config.limiter == L::Off) {
                angle += step;
                return;
            }

            if (config.boundary == B::Numeric) {
                const float range = std::max(0.0001F, config.range);
                const float candidate = angle + step;
                const float delta = candidate - runtime.anchor;
                if (std::abs(delta) < range) {
                    angle = candidate;
                    return;
                }

                angle = runtime.anchor + std::copysign(range, delta);
                if (config.limiter == L::Bounce) {
                    runtime.direction = runtime.direction == D::Positive ? D::Negative : D::Positive;
                    runtime.elapsed = 0.0F;
                    autoRotationRuntimeRevision.fetch_add(1, std::memory_order_relaxed);
                    spdlog::info(
                        "M1_AUTO_ROTATION state=EDGE axis={} source=ANGLE action=BOUNCE direction={} positionMutation=0",
                        axisName, static_cast<int>(runtime.direction));
                } else {
                    runtime.direction = D::Off;
                    runtime.stopped = true;
                    autoRotationRuntimeRevision.fetch_add(1, std::memory_order_relaxed);
                    spdlog::info(
                        "M1_AUTO_ROTATION state=EDGE axis={} source=ANGLE action=STOP positionMutation=0", axisName);
                }
                return;
            }

            // Rotation has no meaningful physical collision boundary. BF25Q
            // intentionally reuses the enum's Collision value internally as TIMER.
            angle += step;
            runtime.elapsed += dt;
            const float seconds = std::max(0.05F, config.range);
            if (runtime.elapsed < seconds) return;

            runtime.elapsed = 0.0F;
            if (config.limiter == L::Bounce) {
                runtime.direction = runtime.direction == D::Positive ? D::Negative : D::Positive;
                autoRotationRuntimeRevision.fetch_add(1, std::memory_order_relaxed);
                spdlog::info(
                    "M1_AUTO_ROTATION state=EDGE axis={} source=TIMER action=BOUNCE direction={} positionMutation=0",
                    axisName, static_cast<int>(runtime.direction));
            } else {
                runtime.direction = D::Off;
                runtime.stopped = true;
                autoRotationRuntimeRevision.fetch_add(1, std::memory_order_relaxed);
                spdlog::info(
                    "M1_AUTO_ROTATION state=EDGE axis={} source=TIMER action=STOP positionMutation=0", axisName);
            }
        }

        [[nodiscard]] std::uint64_t PackAngles(float yaw, float pitch) noexcept
        {
            const auto y = static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(yaw));
            const auto p = static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(pitch));
            return y | (p << 32U);
        }

        void UnpackAngles(std::uint64_t packed, float& yaw, float& pitch) noexcept
        {
            yaw = std::bit_cast<float>(static_cast<std::uint32_t>(packed & 0xFFFFFFFFULL));
            pitch = std::bit_cast<float>(static_cast<std::uint32_t>(packed >> 32U));
        }

        [[nodiscard]] bool FiniteQuaternion(const RE::NiQuaternion& q) noexcept
        {
            return std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z);
        }

        [[nodiscard]] bool NormalizeQuaternion(RE::NiQuaternion& q) noexcept
        {
            if (!FiniteQuaternion(q)) return false;
            const float norm2 = q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z;
            if (!std::isfinite(norm2) || norm2 < 0.25F || norm2 > 2.25F) return false;
            const float invNorm = 1.0F / std::sqrt(norm2);
            q.w *= invNorm;
            q.x *= invNorm;
            q.y *= invNorm;
            q.z *= invNorm;
            return FiniteQuaternion(q);
        }

        [[nodiscard]] RE::NiQuaternion Multiply(const RE::NiQuaternion& a, const RE::NiQuaternion& b) noexcept
        {
            return {
                a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
                a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w
            };
        }

        [[nodiscard]] bool ApplyCameraLocalYawPitch(RE::NiQuaternion& rotation) noexcept
        {
            if (!renderAutoRotation.load(std::memory_order_acquire)) return false;

            float yaw{};
            float pitch{};
            UnpackAngles(autoRotationAngles.load(std::memory_order_acquire), yaw, pitch);
            if (!std::isfinite(yaw) || !std::isfinite(pitch)) return false;
            if (std::abs(yaw) <= 0.00001F && std::abs(pitch) <= 0.00001F) return false;
            if (!FiniteQuaternion(rotation)) return false;

            const float yawHalf = yaw * 0.5F;
            const float pitchHalf = pitch * 0.5F;
            const RE::NiQuaternion localYaw{ std::cos(yawHalf), 0.0F, 0.0F, std::sin(yawHalf) };
            const RE::NiQuaternion localPitch{ std::cos(pitchHalf), std::sin(pitchHalf), 0.0F, 0.0F };
            auto candidate = Multiply(Multiply(rotation, localYaw), localPitch);
            if (!NormalizeQuaternion(candidate)) return false;
            rotation = candidate;
            return true;
        }

        [[nodiscard]] bool ApplyFirstPersonPovOrientation(RE::NiQuaternion& rotation) noexcept
        {
            if (!firstPersonPovEnabled.load(std::memory_order_acquire)) return false;
            if (!FiniteQuaternion(rotation)) return false;

            const float yaw = std::bit_cast<float>(firstPersonPovYawBits.load(std::memory_order_acquire));
            const float pitch = std::bit_cast<float>(firstPersonPovPitchBits.load(std::memory_order_acquire));
            const float roll = std::bit_cast<float>(firstPersonPovRollBits.load(std::memory_order_acquire));
            if (!std::isfinite(yaw) || !std::isfinite(pitch) || !std::isfinite(roll)) return false;
            if (std::abs(yaw) <= 0.00001F && std::abs(pitch) <= 0.00001F && std::abs(roll) <= 0.00001F) return false;

            const float yawHalf = yaw * 0.5F;
            const float pitchHalf = pitch * 0.5F;
            const float rollHalf = roll * 0.5F;
            const RE::NiQuaternion localYaw{ std::cos(yawHalf), 0.0F, 0.0F, std::sin(yawHalf) };
            const RE::NiQuaternion localPitch{ std::cos(pitchHalf), std::sin(pitchHalf), 0.0F, 0.0F };
            const RE::NiQuaternion localRoll{ std::cos(rollHalf), 0.0F, std::sin(rollHalf), 0.0F };
            auto candidate = Multiply(Multiply(Multiply(rotation, localYaw), localPitch), localRoll);
            if (!NormalizeQuaternion(candidate)) return false;
            rotation = candidate;
            return true;
        }

        [[nodiscard]] bool FiniteMatrix(const RE::NiMatrix3& m) noexcept
        {
            for (std::size_t r = 0; r < 3; ++r) {
                for (std::size_t c = 0; c < 3; ++c) {
                    if (!std::isfinite(m.entry[r][c])) return false;
                }
            }
            return true;
        }

        [[nodiscard]] bool FinitePoint(const RE::NiPoint3& p) noexcept
        {
            return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        }

        [[nodiscard]] float LengthSquared(const RE::NiPoint3& p) noexcept
        {
            return p.x * p.x + p.y * p.y + p.z * p.z;
        }

        [[nodiscard]] bool NormalizePoint(RE::NiPoint3& p) noexcept
        {
            const float length2 = LengthSquared(p);
            if (!std::isfinite(length2) || length2 <= 0.000001F) return false;
            const float invLength = 1.0F / std::sqrt(length2);
            p.x *= invLength;
            p.y *= invLength;
            p.z *= invLength;
            return FinitePoint(p);
        }

        [[nodiscard]] RE::NiPoint3 Cross(const RE::NiPoint3& a, const RE::NiPoint3& b) noexcept
        {
            return {
                a.y * b.z - a.z * b.y,
                a.z * b.x - a.x * b.z,
                a.x * b.y - a.y * b.x
            };
        }

        [[nodiscard]] float Dot(const RE::NiPoint3& a, const RE::NiPoint3& b) noexcept
        {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }

        [[nodiscard]] RE::NiMatrix3 QuaternionMatrix(RE::NiQuaternion q) noexcept
        {
            RE::NiMatrix3 out{};
            if (!NormalizeQuaternion(q)) return out;
            const float xx = q.x * q.x;
            const float yy = q.y * q.y;
            const float zz = q.z * q.z;
            const float xy = q.x * q.y;
            const float xz = q.x * q.z;
            const float yz = q.y * q.z;
            const float wx = q.w * q.x;
            const float wy = q.w * q.y;
            const float wz = q.w * q.z;
            out.entry[0][0] = 1.0F - 2.0F * (yy + zz);
            out.entry[0][1] = 2.0F * (xy - wz);
            out.entry[0][2] = 2.0F * (xz + wy);
            out.entry[1][0] = 2.0F * (xy + wz);
            out.entry[1][1] = 1.0F - 2.0F * (xx + zz);
            out.entry[1][2] = 2.0F * (yz - wx);
            out.entry[2][0] = 2.0F * (xz - wy);
            out.entry[2][1] = 2.0F * (yz + wx);
            out.entry[2][2] = 1.0F - 2.0F * (xx + yy);
            return out;
        }

        [[nodiscard]] RE::NiPoint3 ForwardCandidate(const RE::NiMatrix3& m, std::uint8_t mapping) noexcept
        {
            const bool row = mapping >= 6U;
            const std::uint8_t local = static_cast<std::uint8_t>(mapping % 6U);
            const std::uint8_t axis = static_cast<std::uint8_t>(local / 2U);
            const float sign = (local & 1U) != 0U ? -1.0F : 1.0F;
            if (row) {
                return {
                    m.entry[axis][0] * sign,
                    m.entry[axis][1] * sign,
                    m.entry[axis][2] * sign
                };
            }
            return {
                m.entry[0][axis] * sign,
                m.entry[1][axis] * sign,
                m.entry[2][axis] * sign
            };
        }

        [[nodiscard]] std::uint8_t ResolveNativeAxisMapping(
            const RE::NiQuaternion& nativeLook,
            const RE::NiMatrix3& nativeCameraRotation,
            std::uint8_t cameraColumn,
            bool horizontalPriority) noexcept
        {
            if (!FiniteQuaternion(nativeLook) || !FiniteMatrix(nativeCameraRotation) || cameraColumn > 2U) return 0xFFU;
            auto targetAxis = RE::NiPoint3{
                nativeCameraRotation.entry[0][cameraColumn],
                nativeCameraRotation.entry[1][cameraColumn],
                nativeCameraRotation.entry[2][cameraColumn]
            };
            if (!NormalizePoint(targetAxis)) return 0xFFU;
            const auto qMatrix = QuaternionMatrix(nativeLook);
            if (!FiniteMatrix(qMatrix)) return 0xFFU;

            std::uint8_t best = 0xFFU;
            float bestScore = -2.0F;
            for (std::uint8_t mapping = 0; mapping < 12U; ++mapping) {
                auto candidate = ForwardCandidate(qMatrix, mapping);
                if (!NormalizePoint(candidate)) continue;

                float score = Dot(targetAxis, candidate);
                if (horizontalPriority) {
                    auto targetHorizontal = targetAxis;
                    auto candidateHorizontal = candidate;
                    targetHorizontal.z = 0.0F;
                    candidateHorizontal.z = 0.0F;
                    const bool targetHorizontalValid = NormalizePoint(targetHorizontal);
                    const bool candidateHorizontalValid = NormalizePoint(candidateHorizontal);
                    const float horizontalScore = targetHorizontalValid && candidateHorizontalValid ?
                        Dot(targetHorizontal, candidateHorizontal) : score;
                    score = horizontalScore * 0.85F + score * 0.15F;
                }
                if (score > bestScore) {
                    bestScore = score;
                    best = mapping;
                }
            }
            return bestScore >= 0.25F ? best : 0xFFU;
        }

        [[nodiscard]] std::uint8_t ResolveNativeForwardMapping(
            const RE::NiQuaternion& nativeLook,
            const RE::NiMatrix3& nativeCameraRotation) noexcept
        {
            return ResolveNativeAxisMapping(nativeLook, nativeCameraRotation, 0U, true);
        }

        [[nodiscard]] std::uint8_t ResolveNativeRightMapping(
            const RE::NiQuaternion& nativeLook,
            const RE::NiMatrix3& nativeCameraRotation) noexcept
        {
            // NiCamera local +Z is screen-right. Unlike the projected forward axis,
            // this horizontal basis remains well-conditioned near +/-90 degree pitch.
            return ResolveNativeAxisMapping(nativeLook, nativeCameraRotation, 2U, true);
        }

        [[nodiscard]] bool ExtractPlayerPovAuthoritativeLook(
            const RE::NiQuaternion& nativeRotation,
            std::uint8_t forwardMapping,
            std::uint8_t rightMapping,
            float& yawOut,
            float& pitchOut) noexcept
        {
            if (forwardMapping == 0xFFU || rightMapping == 0xFFU || !FiniteQuaternion(nativeRotation)) return false;
            const auto qMatrix = QuaternionMatrix(nativeRotation);
            if (!FiniteMatrix(qMatrix)) return false;
            auto forward = ForwardCandidate(qMatrix, forwardMapping);
            auto right = ForwardCandidate(qMatrix, rightMapping);
            if (!NormalizePoint(forward) || !NormalizePoint(right)) return false;

            const float forwardHorizontal = std::sqrt(forward.x * forward.x + forward.y * forward.y);
            pitchOut = -std::atan2(forward.z, std::max(0.0001F, forwardHorizontal));

            // R27: yaw MUST NOT come from projected forward when the camera is
            // near vertical. At the 80-degree down stop that projection is tiny and
            // R26 runtime evidence showed +/-PI yaw branch jumps. Camera-right stays
            // horizontal and therefore remains authoritative across the pitch stop.
            const float rightHorizontal = std::sqrt(right.x * right.x + right.y * right.y);
            if (rightHorizontal >= 0.25F) {
                yawOut = std::atan2(-right.y, right.x);
            } else if (forwardHorizontal >= 0.25F) {
                yawOut = std::atan2(forward.x, forward.y);
            } else {
                return false;
            }
            return std::isfinite(yawOut) && std::isfinite(pitchOut);
        }

        [[nodiscard]] bool BuildPlayerPovLookBasis(
            const RE::NiQuaternion& nativeRotation,
            std::uint8_t forwardMapping,
            std::uint8_t rightMapping,
            float bodyYaw,
            bool freeRotationEnabled,
            RE::NiMatrix3& out,
            float& yawOut,
            float& pitchOut,
            float& relativeYawOut,
            float& rawRelativeYawOut,
            float& relativeDeltaOut,
            bool& modeReseedOut,
            bool& discontinuityRejectedOut,
            bool& authorityResyncOut,
            float& authorityYawErrorOut) noexcept
        {
            if (!std::isfinite(bodyYaw)) return false;

            float nativeYaw{};
            float nativePitch{};
            if (!ExtractPlayerPovAuthoritativeLook(nativeRotation, forwardMapping, rightMapping, nativeYaw, nativePitch)) return false;

            const float rawRelativeYaw = NormalizeAngle(nativeYaw - bodyYaw);
            float relativeDelta = 0.0F;
            bool modeReseed = false;
            bool discontinuityRejected = false;
            bool authorityResync = false;

            if (!playerPovEyeCamera.rotationEnvelopeInitialized) {
                playerPovEyeCamera.boundedRelativeYaw = std::clamp(
                    rawRelativeYaw, -kPlayerPovYawLimit, kPlayerPovYawLimit);
                playerPovEyeCamera.boundedPitch = std::clamp(
                    nativePitch, -kPlayerPovPitchUpLimit, kPlayerPovPitchDownLimit);
                playerPovEyeCamera.rotationEnvelopeInitialized = true;
            } else if (playerPovEyeCamera.lastFreeRotationEnabled != freeRotationEnabled) {
                // Native ThirdPerson can change quaternion semantics when its mode
                // bit flips. Advance the baseline but preserve the visible view for
                // this sample. A stable in-envelope authority sample then converges
                // back without a side jump.
                modeReseed = true;
            } else {
                const float nativeYawDelta = NormalizeAngle(nativeYaw - playerPovEyeCamera.lastNativeYaw);
                const float bodyYawDelta = NormalizeAngle(bodyYaw - playerPovEyeCamera.lastBodyYaw);
                relativeDelta = NormalizeAngle(nativeYawDelta - bodyYawDelta);
                const float pitchDelta = NormalizeAngle(nativePitch - playerPovEyeCamera.lastNativePitch);

                const bool yawDiscontinuity = std::abs(relativeDelta) >= kPlayerPovAuthorityDiscontinuity;
                const bool pitchDiscontinuity = std::abs(pitchDelta) >= kPlayerPovAuthorityDiscontinuity;
                discontinuityRejected = yawDiscontinuity || pitchDiscontinuity;

                if (!yawDiscontinuity) {
                    const bool rawYawInside =
                        std::abs(rawRelativeYaw) <= kPlayerPovYawLimit + 0.0001F;
                    const float yawError = rawRelativeYaw - playerPovEyeCamera.boundedRelativeYaw;
                    const bool staleBoundedYaw =
                        rawYawInside &&
                        std::abs(yawError) >= kPlayerPovAuthorityResyncError &&
                        std::abs(relativeDelta) <= kPlayerPovAuthorityStableDelta;

                    if (staleBoundedYaw) {
                        // Runtime R25 evidence showed rawRelativeYaw returning to ~0
                        // while the rendered accumulator remained pinned near +/-70.
                        // That makes native W appear to travel sideways. Rejoin the
                        // already-processed native authority with a bounded visual
                        // correction instead of mutating movement or Actor yaw.
                        playerPovEyeCamera.boundedRelativeYaw = MoveTowardLinear(
                            playerPovEyeCamera.boundedRelativeYaw,
                            rawRelativeYaw,
                            kPlayerPovAuthorityResyncStep);
                        authorityResync = true;
                    } else if (rawYawInside) {
                        // Inside the anatomical envelope the authoritative native
                        // look is already valid. Follow it directly; there is no
                        // reason to preserve a second drifting Cinema angle.
                        playerPovEyeCamera.boundedRelativeYaw = rawRelativeYaw;
                    } else {
                        const float targetBoundary = std::copysign(kPlayerPovYawLimit, rawRelativeYaw);
                        const bool staleOppositeSide =
                            playerPovEyeCamera.boundedRelativeYaw * rawRelativeYaw < 0.0F &&
                            std::abs(relativeDelta) <= kPlayerPovAuthorityStableDelta;
                        if (staleOppositeSide) {
                            playerPovEyeCamera.boundedRelativeYaw = MoveTowardLinear(
                                playerPovEyeCamera.boundedRelativeYaw,
                                targetBoundary,
                                kPlayerPovAuthorityResyncStep);
                            authorityResync = true;
                        } else {
                            playerPovEyeCamera.boundedRelativeYaw = std::clamp(
                                playerPovEyeCamera.boundedRelativeYaw + relativeDelta,
                                -kPlayerPovYawLimit,
                                kPlayerPovYawLimit);
                        }
                    }
                }

                if (!pitchDiscontinuity) {
                    const bool nativePitchInside =
                        nativePitch >= -kPlayerPovPitchUpLimit - 0.0001F &&
                        nativePitch <= kPlayerPovPitchDownLimit + 0.0001F;
                    const float pitchError = nativePitch - playerPovEyeCamera.boundedPitch;
                    const bool staleBoundedPitch =
                        nativePitchInside &&
                        std::abs(pitchError) >= kPlayerPovAuthorityResyncError &&
                        std::abs(pitchDelta) <= kPlayerPovAuthorityStableDelta;

                    if (staleBoundedPitch) {
                        playerPovEyeCamera.boundedPitch = MoveTowardLinear(
                            playerPovEyeCamera.boundedPitch,
                            nativePitch,
                            kPlayerPovAuthorityResyncStep);
                        authorityResync = true;
                    } else if (nativePitchInside) {
                        playerPovEyeCamera.boundedPitch = nativePitch;
                    } else {
                        playerPovEyeCamera.boundedPitch = std::clamp(
                            playerPovEyeCamera.boundedPitch + pitchDelta,
                            -kPlayerPovPitchUpLimit,
                            kPlayerPovPitchDownLimit);
                    }
                }
            }

            // Always advance the raw native baseline, including rejected PI-class
            // representation jumps. This makes a discontinuity a one-sample reseed
            // instead of a repeated synthetic look delta.
            playerPovEyeCamera.lastNativeYaw = nativeYaw;
            playerPovEyeCamera.lastNativePitch = nativePitch;
            playerPovEyeCamera.lastBodyYaw = bodyYaw;
            playerPovEyeCamera.lastFreeRotationEnabled = freeRotationEnabled;

            const float relativeYaw = playerPovEyeCamera.boundedRelativeYaw;
            const float yaw = NormalizeAngle(bodyYaw + relativeYaw);
            const float pitch = playerPovEyeCamera.boundedPitch;

            const float cp = std::cos(pitch);
            auto forward = RE::NiPoint3{
                std::sin(yaw) * cp,
                std::cos(yaw) * cp,
                -std::sin(pitch)
            };
            auto right = RE::NiPoint3{ std::cos(yaw), -std::sin(yaw), 0.0F };
            if (!NormalizePoint(right)) return false;
            auto up = Cross(right, forward);
            if (!NormalizePoint(up)) return false;

            // NiCamera runtime evidence: local +X optical, +Y screen-up,
            // +Z screen-right. Columns therefore carry those world-space axes.
            out.entry[0][0] = forward.x; out.entry[1][0] = forward.y; out.entry[2][0] = forward.z;
            out.entry[0][1] = up.x;      out.entry[1][1] = up.y;      out.entry[2][1] = up.z;
            out.entry[0][2] = right.x;   out.entry[1][2] = right.y;   out.entry[2][2] = right.z;
            if (!FiniteMatrix(out)) return false;

            yawOut = yaw;
            pitchOut = pitch;
            relativeYawOut = relativeYaw;
            rawRelativeYawOut = rawRelativeYaw;
            relativeDeltaOut = relativeDelta;
            modeReseedOut = modeReseed;
            discontinuityRejectedOut = discontinuityRejected;
            authorityResyncOut = authorityResync;
            authorityYawErrorOut = rawRelativeYaw - relativeYaw;
            return true;
        }

        [[nodiscard]] bool ApplyPlayerPovHeadtrackAndRoll(
            const RE::NiPoint3& cameraPosition,
            float bodyYaw,
            RE::NiMatrix3& rotation,
            float& headtrackRelativeYaw,
            float& headtrackPitch,
            bool& headtrackApplied,
            float& rollApplied) noexcept
        {
            headtrackApplied = false;
            headtrackRelativeYaw = 0.0F;
            headtrackPitch = 0.0F;
            rollApplied = 0.0F;
            if (!FiniteMatrix(rotation) || !FinitePoint(cameraPosition) || !std::isfinite(bodyYaw)) return false;

            if (playerPovHeadtrackEnabled.load(std::memory_order_acquire)) {
                const RE::NiPoint3 target{
                    std::bit_cast<float>(playerPovHeadtrackXBits.load(std::memory_order_acquire)),
                    std::bit_cast<float>(playerPovHeadtrackYBits.load(std::memory_order_acquire)),
                    std::bit_cast<float>(playerPovHeadtrackZBits.load(std::memory_order_acquire))
                };
                if (FinitePoint(target)) {
                    auto direction = target - cameraPosition;
                    const float distanceSq = LengthSquared(direction);
                    if (std::isfinite(distanceSq) && distanceSq > 0.0001F && NormalizePoint(direction)) {
                        const float targetYaw = std::atan2(direction.x, direction.y);
                        const float planar = std::sqrt(std::max(0.000001F, direction.x * direction.x + direction.y * direction.y));
                        const float targetPitch = -std::atan2(direction.z, planar);
                        const float relativeYaw = std::clamp(
                            NormalizeAngle(targetYaw - bodyYaw),
                            -kPlayerPovYawLimit, kPlayerPovYawLimit);
                        const float boundedPitch = std::clamp(
                            targetPitch, -kPlayerPovPitchUpLimit, kPlayerPovPitchDownLimit);
                        const float yaw = NormalizeAngle(bodyYaw + relativeYaw);
                        const float cp = std::cos(boundedPitch);
                        auto forward = RE::NiPoint3{
                            std::sin(yaw) * cp,
                            std::cos(yaw) * cp,
                            -std::sin(boundedPitch)
                        };
                        auto right = RE::NiPoint3{ std::cos(yaw), -std::sin(yaw), 0.0F };
                        if (NormalizePoint(forward) && NormalizePoint(right)) {
                            auto up = Cross(right, forward);
                            if (NormalizePoint(up)) {
                                rotation.entry[0][0] = forward.x; rotation.entry[1][0] = forward.y; rotation.entry[2][0] = forward.z;
                                rotation.entry[0][1] = up.x;      rotation.entry[1][1] = up.y;      rotation.entry[2][1] = up.z;
                                rotation.entry[0][2] = right.x;   rotation.entry[1][2] = right.y;   rotation.entry[2][2] = right.z;
                                headtrackRelativeYaw = relativeYaw;
                                headtrackPitch = boundedPitch;
                                headtrackApplied = FiniteMatrix(rotation);
                            }
                        }
                    }
                }
            }

            const float roll = std::bit_cast<float>(playerPovRenderRollBits.load(std::memory_order_acquire));
            if (std::isfinite(roll) && std::abs(roll) > 0.00001F) {
                RE::NiMatrix3 localRoll{};
                // R27 render proof: local +X is the optical axis. Compose Q/E
                // roll only after native/headtrack yaw+pitch so it cannot feed
                // back into the right-axis yaw authority or locomotion basis.
                localRoll.SetEulerAnglesXYZ(roll, 0.0F, 0.0F);
                const auto candidate = rotation * localRoll;
                if (FiniteMatrix(candidate)) {
                    rotation = candidate;
                    rollApplied = roll;
                }
            }
            return headtrackApplied || std::abs(rollApplied) > 0.00001F;
        }

        [[nodiscard]] bool ApplyCameraLocalYawPitch(RE::NiMatrix3& rotation) noexcept
        {
            if (!renderAutoRotation.load(std::memory_order_acquire)) return false;

            float yaw{};
            float pitch{};
            UnpackAngles(autoRotationAngles.load(std::memory_order_acquire), yaw, pitch);
            if (!std::isfinite(yaw) || !std::isfinite(pitch)) return false;
            if (std::abs(yaw) <= 0.00001F && std::abs(pitch) <= 0.00001F) return false;
            if (!FiniteMatrix(rotation)) return false;

            RE::NiMatrix3 localYaw{};
            RE::NiMatrix3 localPitch{};
            // BF25P: lock the final NiCamera render basis from runtime visual evidence,
            // not from ThirdPersonState Euler naming. BF25M proved local X is the
            // optical/roll axis. BF25O then proved the remaining Y/Z interpretation
            // was swapped on screen: the old yaw(Z) moved vertically, while the old
            // pitch(Y) moved sideways. Therefore this render surface is treated as:
            //   local X = optical axis / roll
            //   local Y = screen-up axis -> yaw / horizontal look
            //   local Z = screen-right axis -> pitch / vertical look
            // Positive UI RIGHT maps to +yaw about Y. Positive UI UP maps to -pitch
            // about Z so DOWN/UP retain their existing command semantics.
            localYaw.SetEulerAnglesXYZ(0.0F, yaw, 0.0F);
            localPitch.SetEulerAnglesXYZ(0.0F, 0.0F, -pitch);
            const auto candidate = rotation * localYaw * localPitch;
            if (!FiniteMatrix(candidate)) return false;
            rotation = candidate;
            return true;
        }

        [[nodiscard]] RE::NiTransform BlendTransform(const RE::NiTransform& from, const RE::NiTransform& to, float t) noexcept
        {
            const float eased = t * t * (3.0F - 2.0F * t);
            RE::NiTransform out = to;
            // BF25M deliberately blends translation only. Native ThirdPerson
            // remains orientation authority during the host transition, avoiding
            // any return to the rejected BF21-BF23 world-rotation writer. Auto
            // Rotation, when enabled, is already present in to.rotate as a final
            // render-only delta.
            out.translate.x = from.translate.x + (to.translate.x - from.translate.x) * eased;
            out.translate.y = from.translate.y + (to.translate.y - from.translate.y) * eased;
            out.translate.z = from.translate.z + (to.translate.z - from.translate.z) * eased;
            return out;
        }

        [[nodiscard]] RE::NiCamera* FindRenderCamera(RE::NiAVObject* object) noexcept
        {
            if (!object) return nullptr;
            if (auto* camera = netimmerse_cast<RE::NiCamera*>(object)) return camera;
            auto* node = object->AsNode();
            if (!node) return nullptr;
            for (auto& child : node->GetChildren()) {
                if (!child) continue;
                if (auto* camera = FindRenderCamera(child.get())) return camera;
            }
            return nullptr;
        }

        [[nodiscard]] RE::NiCamera* LiveRenderCamera() noexcept
        {
            auto* playerCamera = RE::PlayerCamera::GetSingleton();
            if (!playerCamera || !playerCamera->cameraRoot) return nullptr;
            return FindRenderCamera(playerCamera->cameraRoot.get());
        }

        [[nodiscard]] bool IsHeadSemanticBipedSlot(std::uint32_t slot) noexcept
        {
            using B = RE::BIPED_OBJECTS;
            switch (slot) {
            case B::kHead:
            case B::kHair:
            case B::kLongHair:
            case B::kCirclet:
            case B::kEars:
            case B::kModMouth:
            case B::kDecapitateHead:
            case B::kModFaceJewelry:
                return true;
            default:
                return false;
            }
        }

        [[nodiscard]] bool IsBodyPresentationBipedSlot(std::uint32_t slot) noexcept
        {
            // R15 deliberately leases editor/body presentation slots only. Native
            // FirstPerson remains authority for weapon/arms presentation above
            // kEditorTotal; P5 and weapon-specific blending remain deferred.
            if (slot >= RE::BIPED_OBJECTS::kEditorTotal) return false;
            return !IsHeadSemanticBipedSlot(slot);
        }

        [[nodiscard]] BodyVisualLease* FindBodyVisualLease(RE::NiAVObject* object) noexcept
        {
            if (!object) return nullptr;
            for (std::size_t i = 0; i < firstPersonBodyBridge.visualLeaseCount; ++i) {
                auto& lease = firstPersonBodyBridge.visualLeases[i];
                if (lease.object.get() == object) return &lease;
            }
            return nullptr;
        }

        [[nodiscard]] BodyVisualLease* CaptureBodyVisualLease(RE::NiAVObject* object) noexcept
        {
            if (!object) return nullptr;
            if (auto* existing = FindBodyVisualLease(object)) return existing;
            if (firstPersonBodyBridge.visualLeaseCount >= kBodyVisualLeaseCapacity) return nullptr;

            auto& lease = firstPersonBodyBridge.visualLeases[firstPersonBodyBridge.visualLeaseCount++];
            lease.object.reset(object);
            lease.originalHidden = object->GetFlags().any(RE::NiAVObject::Flag::kHidden);
            lease.originalAlwaysDraw = object->GetFlags().any(RE::NiAVObject::Flag::kAlwaysDraw);
            lease.originalAppCulled = object->GetAppCulled();
            return &lease;
        }

        void CaptureBodyVisualTree(RE::NiAVObject* object) noexcept
        {
            if (!object) return;
            if (!CaptureBodyVisualLease(object)) return;
            if (auto* node = object->AsNode()) {
                for (auto& child : node->GetChildren()) {
                    if (child) CaptureBodyVisualTree(child.get());
                }
            }
        }

        void CaptureThirdPersonBipedVisuals(RE::PlayerCharacter* player) noexcept
        {
            if (!player) return;
            const auto& biped = player->GetBiped(false);
            if (!biped) return;
            for (std::uint32_t slot = 0; slot < RE::BIPED_OBJECTS::kTotal; ++slot) {
                if (!IsBodyPresentationBipedSlot(slot)) continue;
                auto* clone = biped->objects[slot].partClone.get();
                if (clone) CaptureBodyVisualTree(clone);
            }
        }

        void ReassertThirdPersonBipedVisuals() noexcept
        {
            for (std::size_t i = 0; i < firstPersonBodyBridge.visualLeaseCount; ++i) {
                auto& lease = firstPersonBodyBridge.visualLeases[i];
                auto* object = lease.object.get();
                if (!object) continue;

                // Preserve things that were intentionally hidden/cull-disabled before
                // POV. Only counter visibility gates that became stricter after the
                // native FirstPerson transition.
                if (!lease.originalHidden) object->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
                if (!lease.originalAppCulled) object->SetAppCulled(false);
                object->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw);
            }
        }

        void RestoreThirdPersonBipedVisuals() noexcept
        {
            for (std::size_t i = 0; i < firstPersonBodyBridge.visualLeaseCount; ++i) {
                auto& lease = firstPersonBodyBridge.visualLeases[i];
                auto* object = lease.object.get();
                if (!object) continue;
                if (lease.originalHidden) object->GetFlags().set(RE::NiAVObject::Flag::kHidden);
                else object->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
                if (lease.originalAlwaysDraw) object->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw);
                else object->GetFlags().reset(RE::NiAVObject::Flag::kAlwaysDraw);
                object->SetAppCulled(lease.originalAppCulled);
            }
        }

        [[nodiscard]] BodyVisualLease* FindFirstPersonVisualLease(RE::NiAVObject* object) noexcept
        {
            if (!object) return nullptr;
            for (std::size_t i = 0; i < firstPersonBodyBridge.firstPersonVisualLeaseCount; ++i) {
                auto& lease = firstPersonBodyBridge.firstPersonVisualLeases[i];
                if (lease.object.get() == object) return &lease;
            }
            return nullptr;
        }

        [[nodiscard]] BodyVisualLease* CaptureFirstPersonVisualLease(RE::NiAVObject* object) noexcept
        {
            if (!object) return nullptr;
            if (auto* existing = FindFirstPersonVisualLease(object)) return existing;
            if (firstPersonBodyBridge.firstPersonVisualLeaseCount >= kBodyVisualLeaseCapacity) return nullptr;

            auto& lease = firstPersonBodyBridge.firstPersonVisualLeases[firstPersonBodyBridge.firstPersonVisualLeaseCount++];
            lease.object.reset(object);
            lease.originalHidden = object->GetFlags().any(RE::NiAVObject::Flag::kHidden);
            lease.originalAlwaysDraw = object->GetFlags().any(RE::NiAVObject::Flag::kAlwaysDraw);
            lease.originalAppCulled = object->GetAppCulled();
            return &lease;
        }

        void CaptureFirstPersonVisualTree(RE::NiAVObject* object) noexcept
        {
            if (!object) return;
            if (!CaptureFirstPersonVisualLease(object)) return;
            if (auto* node = object->AsNode()) {
                for (auto& child : node->GetChildren()) {
                    if (child) CaptureFirstPersonVisualTree(child.get());
                }
            }
        }

        [[nodiscard]] bool IsThirdPersonBipedClone(RE::BipedAnim* biped, RE::NiAVObject* candidate) noexcept
        {
            if (!biped || !candidate) return false;
            for (std::uint32_t slot = 0; slot < RE::BIPED_OBJECTS::kTotal; ++slot) {
                if (biped->objects[slot].partClone.get() == candidate) return true;
            }
            return false;
        }

        void SuppressNativeFirstPersonBipedVisuals(RE::PlayerCharacter* player) noexcept
        {
            if (!player) return;
            const auto& firstBiped = player->GetBiped(true);
            const auto& thirdBiped = player->GetBiped(false);
            if (!firstBiped) return;

            const auto leasesBefore = firstPersonBodyBridge.firstPersonVisualLeaseCount;
            std::uint32_t uniqueSlots = 0;
            for (std::uint32_t slot = 0; slot < RE::BIPED_OBJECTS::kEditorTotal; ++slot) {
                if (!IsBodyPresentationBipedSlot(slot)) continue;
                auto* clone = firstBiped->objects[slot].partClone.get();
                if (!clone) continue;
                if (thirdBiped && IsThirdPersonBipedClone(thirdBiped.get(), clone)) continue;
                CaptureFirstPersonVisualTree(clone);
                ++uniqueSlots;
            }
            firstPersonBodyBridge.firstPersonVisualsCaptured = true;
            const auto newlyLeased = firstPersonBodyBridge.firstPersonVisualLeaseCount - leasesBefore;
            if (newlyLeased != 0 || leasesBefore == 0) {
                spdlog::info(
                    "M1_POV_FIRSTPERSON_VISUAL state=CAPTURED uniqueEditorSlots={} newlyLeased={} leasedObjects={} policy=UNIQUE_1P_ARMA_ARMO_EDITOR_PARTCLONES weaponSlotsPreserved=1 rootCull=0",
                    uniqueSlots, newlyLeased, firstPersonBodyBridge.firstPersonVisualLeaseCount);
            }

            std::size_t suppressed = 0;
            for (std::size_t i = 0; i < firstPersonBodyBridge.firstPersonVisualLeaseCount; ++i) {
                auto& lease = firstPersonBodyBridge.firstPersonVisualLeases[i];
                auto* object = lease.object.get();
                if (!object) continue;
                if (!object->GetAppCulled()) {
                    object->SetAppCulled(true);
                    ++suppressed;
                }
            }

            const auto frame = firstPersonBodyBridge.frame + 1;
            if (frame <= 12 || suppressed != 0 || (frame % 240ULL) == 0ULL) {
                spdlog::info(
                    "M1_POV_FIRSTPERSON_VISUAL state=SUPPRESSED sample={} leasedObjects={} recull={} weaponSlotsPreserved=1 thirdPersonBodyUntouched=1",
                    frame, firstPersonBodyBridge.firstPersonVisualLeaseCount, suppressed);
            }
        }

        void RestoreNativeFirstPersonBipedVisuals() noexcept
        {
            const auto count = firstPersonBodyBridge.firstPersonVisualLeaseCount;
            for (std::size_t i = 0; i < count; ++i) {
                auto& lease = firstPersonBodyBridge.firstPersonVisualLeases[i];
                auto* object = lease.object.get();
                if (!object) continue;
                if (lease.originalHidden) object->GetFlags().set(RE::NiAVObject::Flag::kHidden);
                else object->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
                if (lease.originalAlwaysDraw) object->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw);
                else object->GetFlags().reset(RE::NiAVObject::Flag::kAlwaysDraw);
                object->SetAppCulled(lease.originalAppCulled);
            }
            if (count != 0 || firstPersonBodyBridge.firstPersonVisualsCaptured) {
                spdlog::info(
                    "M1_POV_FIRSTPERSON_VISUAL state=RESTORED leasedObjects={} restore=EXACT_PREVIOUS_STATE", count);
            }
        }

        struct GeometryVisibilityAudit final
        {
            std::uint32_t total{};
            std::uint32_t appCulled{};
            std::uint32_t hidden{};
            std::uint32_t zeroScale{};
        };

        void GatherGeometryVisibility(RE::NiAVObject* object, GeometryVisibilityAudit& audit) noexcept
        {
            if (!object) return;
            if (object->AsGeometry()) {
                ++audit.total;
                if (object->GetAppCulled()) ++audit.appCulled;
                if (object->GetFlags().any(RE::NiAVObject::Flag::kHidden)) ++audit.hidden;
                if (!std::isfinite(object->world.scale) || std::abs(object->world.scale) <= 0.0001F) ++audit.zeroScale;
            }
            if (auto* node = object->AsNode()) {
                for (auto& child : node->GetChildren()) {
                    if (child) GatherGeometryVisibility(child.get(), audit);
                }
            }
        }

        void TraceBipedVisualSlot(RE::BipedAnim* biped, std::uint32_t slot, const char* label, std::uint64_t frame) noexcept
        {
            if (!biped || !label) return;
            auto* clone = biped->objects[slot].partClone.get();
            GeometryVisibilityAudit audit{};
            if (clone) GatherGeometryVisibility(clone, audit);
            spdlog::info(
                "M1_POV_BIPED_VISUAL sample={} slot={} clone={} parent='{}' rootAppCulled={} rootHidden={} rootScale={:.4f} geometryTotal={} geometryAppCulled={} geometryHidden={} geometryZeroScale={} leased={} authority=THIRDPERSON_PARTCLONE",
                frame, label, clone ? 1 : 0, clone && clone->parent ? clone->parent->name.c_str() : "NONE",
                clone ? (clone->GetAppCulled() ? 1 : 0) : -1,
                clone ? (clone->GetFlags().any(RE::NiAVObject::Flag::kHidden) ? 1 : 0) : -1,
                clone ? clone->world.scale : -1.0F,
                audit.total, audit.appCulled, audit.hidden, audit.zeroScale,
                clone && FindBodyVisualLease(clone) ? 1 : 0);
        }

        void ResetFirstPersonBodyBridgeState() noexcept
        {
            firstPersonBodyBridge = {};
        }

        void RestoreFirstPersonBodyBridgeInternal(const char* reason) noexcept
        {
            auto* body = firstPersonBodyBridge.body.get();
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* liveBody = player ? player->Get3D(false) : nullptr;
            if (!firstPersonBodyBridge.prepared || !body) {
                RestoreNativeFirstPersonBipedVisuals();
                ResetFirstPersonBodyBridgeState();
                return;
            }

            if (liveBody != body) {
                RestoreNativeFirstPersonBipedVisuals();
                RestoreThirdPersonBipedVisuals();
                spdlog::info(
                    "M1_POV_BODY_BRIDGE state=RESTORE_SKIPPED reason=ROOT_CHANGED cleanup={} leasedVisualsRestored={} hierarchyMutation=0 bodyUpdate=0 cameraMutation=0 actorTransformMutation=0",
                    reason ? reason : "UNKNOWN", firstPersonBodyBridge.visualLeaseCount);
                ResetFirstPersonBodyBridgeState();
                return;
            }

            const bool parentUnchanged = !firstPersonBodyBridge.naturalParent || body->parent == firstPersonBodyBridge.naturalParent.get();
            if (firstPersonBodyBridge.originalHidden) {
                body->GetFlags().set(RE::NiAVObject::Flag::kHidden);
            } else {
                body->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
            }
            if (firstPersonBodyBridge.originalAlwaysDraw) {
                body->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw);
            } else {
                body->GetFlags().reset(RE::NiAVObject::Flag::kAlwaysDraw);
            }
            body->SetAppCulled(firstPersonBodyBridge.originalAppCulled);
            if (firstPersonBodyBridge.originalFadeValid) {
                if (auto* fade = body->AsFadeNode()) {
                    fade->GetRuntimeData().currentFade = firstPersonBodyBridge.originalFade;
                }
            }
            RestoreNativeFirstPersonBipedVisuals();
            RestoreThirdPersonBipedVisuals();

            spdlog::info(
                "M1_POV_BODY_BRIDGE state=RESTORED cleanup={} parentUnchanged={} hidden={} appCulled={} alwaysDraw={} fadeRestored={} leasedVisualsRestored={} hierarchyMutation=0 rootLocalWrite=0 bodyUpdate=0 cameraMutation=0 actorTransformMutation=0",
                reason ? reason : "UNKNOWN", parentUnchanged ? 1 : 0,
                firstPersonBodyBridge.originalHidden ? 1 : 0,
                firstPersonBodyBridge.originalAppCulled ? 1 : 0,
                firstPersonBodyBridge.originalAlwaysDraw ? 1 : 0,
                firstPersonBodyBridge.originalFadeValid ? 1 : 0,
                firstPersonBodyBridge.visualLeaseCount);
            ResetFirstPersonBodyBridgeState();
        }

        [[nodiscard]] bool PrepareFirstPersonBodyBridgeInternal() noexcept
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* body = player ? player->Get3D(false) : nullptr;
            if (!player || !player->Is3DLoaded() || !body) return false;

            if (firstPersonBodyBridge.prepared && firstPersonBodyBridge.body.get() == body) return true;
            if (firstPersonBodyBridge.prepared) {
                RestoreFirstPersonBodyBridgeInternal("REPREPARE");
            }

            firstPersonBodyBridge.body.reset(body);
            firstPersonBodyBridge.naturalParent.reset(body->parent);
            firstPersonBodyBridge.originalWorldScale = body->world.scale;
            CaptureThirdPersonBipedVisuals(player);
            firstPersonBodyBridge.originalHidden = body->GetFlags().any(RE::NiAVObject::Flag::kHidden);
            firstPersonBodyBridge.originalAlwaysDraw = body->GetFlags().any(RE::NiAVObject::Flag::kAlwaysDraw);
            firstPersonBodyBridge.originalAppCulled = body->GetAppCulled();
            if (auto* fade = body->AsFadeNode()) {
                firstPersonBodyBridge.originalFadeValid = true;
                firstPersonBodyBridge.originalFade = fade->GetRuntimeData().currentFade;
            }
            firstPersonBodyBridge.prepared = true;
            firstPersonBodyBridge.frame = 0;

            spdlog::info(
                "M1_POV_BODY_BRIDGE state=PREPARED body=THIRDPERSON parent='{}' hidden={} appCulled={} alwaysDraw={} fade={:.3f} worldScale={:.4f} leasedVisuals={} authority=NATIVE_HIERARCHY_VISIBILITY_ONLY hierarchyMutation=0 rootLocalWrite=0 bodyUpdate=0 cameraMutation=0 actorTransformMutation=0",
                body->parent ? body->parent->name.c_str() : "NONE",
                firstPersonBodyBridge.originalHidden ? 1 : 0,
                firstPersonBodyBridge.originalAppCulled ? 1 : 0,
                firstPersonBodyBridge.originalAlwaysDraw ? 1 : 0,
                firstPersonBodyBridge.originalFadeValid ? firstPersonBodyBridge.originalFade : -1.0F,
                firstPersonBodyBridge.originalWorldScale, firstPersonBodyBridge.visualLeaseCount);
            return true;
        }

        void ApplyFirstPersonBodyBridge() noexcept
        {
            if (!firstPersonBodyBridgeEnabled.load(std::memory_order_acquire)) return;
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* body = player ? player->Get3D(false) : nullptr;
            if (!player || !player->Is3DLoaded() || !body) return;

            if (!firstPersonBodyBridge.prepared || firstPersonBodyBridge.body.get() != body) {
                if (!PrepareFirstPersonBodyBridgeInternal()) return;
            }

            // R17 hard authority boundary: the canonical third-person player root
            // stays exactly where Skyrim owns it. Do not attach it to FirstPerson
            // DynamicNode, do not write body->local, and do not issue body->Update().
            // Reversible visibility is the only Cinema-authored body state.
            body->SetAppCulled(false);
            body->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
            body->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw);
            if (auto* fade = body->AsFadeNode()) fade->GetRuntimeData().currentFade = 1.0F;
            ReassertThirdPersonBipedVisuals();

            // First-person ARMA/ARMO editor/body clones can be recreated by native
            // equipment/combat transitions. Capture incrementally every post-native
            // frame, but preserve weapon slots and all gameplay/equipment state.
            SuppressNativeFirstPersonBipedVisuals(player);

            const auto frame = ++firstPersonBodyBridge.frame;
            const bool parentUnchanged = !firstPersonBodyBridge.naturalParent || body->parent == firstPersonBodyBridge.naturalParent.get();
            const bool traceFrame = frame <= 12 || (frame % 240ULL) == 0ULL || !parentUnchanged;
            if (traceFrame) {
                const auto& biped = player->GetBiped(false);
                if (biped) {
                    TraceBipedVisualSlot(biped.get(), RE::BIPED_OBJECTS::kBody, "BODY", frame);
                    TraceBipedVisualSlot(biped.get(), RE::BIPED_OBJECTS::kHands, "HANDS", frame);
                    TraceBipedVisualSlot(biped.get(), RE::BIPED_OBJECTS::kForearms, "FOREARMS", frame);
                    TraceBipedVisualSlot(biped.get(), RE::BIPED_OBJECTS::kFeet, "FEET", frame);
                    TraceBipedVisualSlot(biped.get(), RE::BIPED_OBJECTS::kCalves, "CALVES", frame);
                }
                spdlog::info(
                    "M1_POV_BODY_BRIDGE state={} sample={} renderHome=NATIVE_HIERARCHY parent='{}' parentUnchanged={} alignment=NATIVE_SKINNING_VISIBILITY_ONLY rootWorld=({:.2f},{:.2f},{:.2f}) bodyYawMutation=0 bodyScaleMutation=0 headBoneScaleMutation=0 stanceTrim=0 leasedVisuals={} hidden=0 appCulled=0 alwaysDraw=1 fade=1.000 hierarchyMutation=0 rootLocalWrite=0 bodyUpdate=0 cameraMutation=0 actorTransformMutation=0",
                    frame == 1 ? "ACQUIRED" : "ACTIVE", frame,
                    body->parent ? body->parent->name.c_str() : "NONE",
                    parentUnchanged ? 1 : 0,
                    body->world.translate.x, body->world.translate.y, body->world.translate.z,
                    firstPersonBodyBridge.visualLeaseCount);
            }
        }

        [[nodiscard]] bool PreparePlayerPovEyeCameraInternal() noexcept
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* body = player ? player->Get3D(false) : nullptr;
            if (!player || !player->Is3DLoaded() || !body) return false;

            auto* eye = body->GetObjectByName(RE::BSFixedString("NPCEyeBone"));
            auto* head = body->GetObjectByName(RE::BSFixedString("NPC Head [Head]"));
            if (!head) return false;

            const float headScale = head->world.scale;
            if (!std::isfinite(headScale) || std::abs(headScale) <= 0.0001F || !FiniteMatrix(head->world.rotate)) return false;

            RE::NiPoint3 measuredEyeLocal{};
            if (eye && FinitePoint(eye->world.translate)) {
                measuredEyeLocal = head->world.rotate.Transpose() * (eye->world.translate - head->world.translate);
                measuredEyeLocal.x /= headScale;
                measuredEyeLocal.y /= headScale;
                measuredEyeLocal.z /= headScale;
            } else {
                // Rare custom skeleton fallback: use the live native optical axis
                // only to place a bounded point in front of the Head origin.
                auto* renderCamera = LiveRenderCamera();
                if (!renderCamera) return false;
                auto nativeForward = RE::NiPoint3{
                    renderCamera->world.rotate.entry[0][0],
                    renderCamera->world.rotate.entry[1][0],
                    renderCamera->world.rotate.entry[2][0]
                };
                if (!NormalizePoint(nativeForward)) return false;
                measuredEyeLocal = head->world.rotate.Transpose() * nativeForward;
                if (!NormalizePoint(measuredEyeLocal)) return false;
                measuredEyeLocal.x *= kPlayerPovHeadFallbackClearance;
                measuredEyeLocal.y *= kPlayerPovHeadFallbackClearance;
                measuredEyeLocal.z *= kPlayerPovHeadFallbackClearance;
            }
            if (!FinitePoint(measuredEyeLocal)) return false;

            // Build an anatomical outward ray from Head origin through the measured
            // Eye point. This avoids treating NPCEyeBone's exact runtime translation
            // as a literal camera socket while remaining race/head-shape adaptive.
            auto outwardLocal = measuredEyeLocal;
            if (!NormalizePoint(outwardLocal)) return false;
            const float clearance = eye ? kPlayerPovOpticalClearance : 0.0F;
            const RE::NiPoint3 opticalLocal{
                measuredEyeLocal.x + outwardLocal.x * clearance,
                measuredEyeLocal.y + outwardLocal.y * clearance,
                measuredEyeLocal.z + outwardLocal.z * clearance
            };
            if (!FinitePoint(opticalLocal)) return false;

            // Resolve the native ThirdPerson look-quaternion -> NiCamera optical
            // axis mapping lazily on the first post-native ThirdPerson frame. The
            // source host can be TFC, so its last render orientation is not a safe
            // mapping reference during preparation.
            constexpr std::uint8_t mapping = 0xFFU;

            playerPovEyeCamera.body.reset(body);
            playerPovEyeCamera.head.reset(head);
            playerPovEyeCamera.eye.reset(eye);
            playerPovEyeCamera.opticalLocal = opticalLocal;
            playerPovEyeCamera.measuredEyeLocal = measuredEyeLocal;
            playerPovEyeCamera.nativeForwardMapping = mapping;
            playerPovEyeCamera.nativeRightMapping = 0xFFU;
            playerPovEyeCamera.authoritativeRotationValid = false;
            playerPovEyeCamera.rotationEnvelopeInitialized = false;
            playerPovEyeCamera.authoritySequence = 0;
            playerPovEyeCamera.anchorIsEye = eye != nullptr;
            playerPovEyeCamera.prepared = true;
            playerPovEyeCamera.frame = 0;
            spdlog::info(
                "M1_POV_OPTICAL_POSE state=PREPARED physical=THIRDPERSON positionAuthority=HEAD_LOCAL_OPTICAL_FROM_{} orientationAuthority=THIRDPERSON_GETROTATION_OUTPUT yawAuthority=CAMERA_RIGHT_AXIS rotationEnvelope=AUTHORITATIVE_ROTATION_BOUNDARY yawLimitDeg=70 pitchUpLimitDeg=70 pitchDownLimitDeg=80 mapping=DEFER_POST_NATIVE measuredEyeLocal=({:.2f},{:.2f},{:.2f}) opticalLocal=({:.2f},{:.2f},{:.2f}) opticalClearance={:.1f} faceNoseClearance=FORWARD_EYE_OFFSET chaseRotationRejected=1 temporalFilter=0 bodyHierarchyMutation=0 bodyVisibilityMutation=0 bodyUpdate=0 cameraWriter=NiCameraWorld_POST_NATIVE",
                eye ? "NPCEYEBONE" : "HEAD_FALLBACK",
                measuredEyeLocal.x, measuredEyeLocal.y, measuredEyeLocal.z,
                opticalLocal.x, opticalLocal.y, opticalLocal.z,
                clearance);
            return true;
        }

        [[nodiscard]] bool AcquirePlayerPovNativeFacingMode() noexcept
        {
            auto* playerCamera = RE::PlayerCamera::GetSingleton();
            auto* state = playerCamera && playerCamera->currentState &&
                playerCamera->currentState->id == RE::CameraState::kThirdPerson ?
                static_cast<RE::ThirdPersonState*>(playerCamera->currentState.get()) : nullptr;
            if (!state) return false;

            // R25 leaves Skyrim's ThirdPerson state untouched. Native input and
            // state evolution remain authoritative upstream; the anatomical stop
            // is applied only to the authoritative GetRotation output consumed by
            // Cinema's eye-camera render boundary.
            spdlog::info(
                "M1_POV_NATIVE_FACING state=ACQUIRED authority=NATIVE_PRESERVED rotationEnvelope=AUTHORITATIVE_ROTATION_BOUNDARY freeRotation={} freeRot=({:.4f},{:.4f}) nativeStateMutation=0 playerYawApi=0 actorYawMutation=0 boneRotationMutation=0",
                state->freeRotationEnabled ? 1 : 0,
                state->freeRotation.x, state->freeRotation.y);
            return true;
        }

        void RestorePlayerPovNativeFacingMode(const char* reason) noexcept
        {
            // R25 never toggles freeRotation mode and never writes freeRotation,
            // Actor yaw, or head/neck bones. Release is telemetry-only.
            spdlog::info(
                "M1_POV_NATIVE_FACING state=RELEASED reason={} policy=NATIVE_PRESERVED rotationEnvelope=AUTHORITATIVE_ROTATION_BOUNDARY playerYawApi=0 actorYawMutation=0 boneRotationMutation=0",
                reason ? reason : "UNKNOWN");
        }

        void ClearPlayerPovEyeCameraInternal(const char* reason) noexcept
        {
            const bool wasPrepared = playerPovEyeCamera.prepared;
            playerPovEyeCameraEnabled.store(false, std::memory_order_release);
            RestorePlayerPovNativeFacingMode(reason);
            playerPovEyeCamera = {};
            if (wasPrepared) {
                spdlog::info(
                    "M1_POV_OPTICAL_POSE state=CLEARED reason={} physical=THIRDPERSON bodyHierarchyMutation=0 bodyVisibilityMutation=0 bodyUpdate=0",
                    reason ? reason : "UNKNOWN");
            }
        }

        [[nodiscard]] bool ApplyPlayerPovEyeCamera(RE::NiCamera& camera, RE::NiTransform& target) noexcept
        {
            if (!playerPovEyeCameraEnabled.load(std::memory_order_acquire)) return false;
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* playerCamera = RE::PlayerCamera::GetSingleton();
            auto* body = player ? player->Get3D(false) : nullptr;
            auto* state = playerCamera && playerCamera->currentState &&
                playerCamera->currentState->id == RE::CameraState::kThirdPerson ?
                static_cast<RE::ThirdPersonState*>(playerCamera->currentState.get()) : nullptr;
            if (!player || !player->Is3DLoaded() || !body || !state) return false;
            if (!playerPovEyeCamera.prepared || playerPovEyeCamera.body.get() != body) {
                if (!PreparePlayerPovEyeCameraInternal()) return false;
            }

            auto* head = playerPovEyeCamera.head.get();
            if (!head || !FiniteMatrix(head->world.rotate) || !FinitePoint(head->world.translate) ||
                !std::isfinite(head->world.scale) || std::abs(head->world.scale) <= 0.0001F) {
                if (!PreparePlayerPovEyeCameraInternal()) return false;
                head = playerPovEyeCamera.head.get();
                if (!head) return false;
            }

            const auto scaledOpticalLocal = RE::NiPoint3{
                playerPovEyeCamera.opticalLocal.x * head->world.scale,
                playerPovEyeCamera.opticalLocal.y * head->world.scale,
                playerPovEyeCamera.opticalLocal.z * head->world.scale
            };
            const auto position = head->world.translate + head->world.rotate * scaledOpticalLocal;
            if (!FinitePoint(position)) return false;

            RE::NiMatrix3 opticalRotation{};
            float yaw{};
            float pitch{};
            float relativeYaw{};
            float rawRelativeYaw{};
            float relativeDelta{};
            bool modeReseed{};
            bool discontinuityRejected{};
            bool authorityResync{};
            float authorityYawError{};
            const float bodyYaw = player->GetAngleZ();
            if (!std::isfinite(bodyYaw)) return false;

            // Source proof: ThirdPersonState::GetRotation is the final native camera
            // rotation surface. The hook captures its post-native quaternion before
            // any Cinema roll delta. Fall back to the backing state.rotation only if
            // GetRotation was not sampled during this native update.
            const auto nativeAuthorityRotation = playerPovEyeCamera.authoritativeRotationValid ?
                playerPovEyeCamera.authoritativeRotation : state->rotation;
            const char* authoritySource = playerPovEyeCamera.authoritativeRotationValid ?
                "GETROTATION_OUTPUT" : "STATE_ROTATION_FALLBACK";

            if (playerPovEyeCamera.nativeForwardMapping == 0xFFU ||
                playerPovEyeCamera.nativeRightMapping == 0xFFU) {
                const auto forwardMapping = ResolveNativeForwardMapping(nativeAuthorityRotation, target.rotate);
                const auto rightMapping = ResolveNativeRightMapping(nativeAuthorityRotation, target.rotate);
                if (forwardMapping == 0xFFU || rightMapping == 0xFFU) return false;
                playerPovEyeCamera.nativeForwardMapping = forwardMapping;
                playerPovEyeCamera.nativeRightMapping = rightMapping;
                playerPovEyeCamera.rotationEnvelopeInitialized = false;
                spdlog::info(
                    "M1_POV_ROTATION_AUTHORITY state=MAPPED forwardMapping={} rightMapping={} yawAuthority=CAMERA_RIGHT_AXIS source={} sequence={} finalBoundary=1",
                    forwardMapping, rightMapping, authoritySource, playerPovEyeCamera.authoritySequence);
            }
            if (!BuildPlayerPovLookBasis(
                    nativeAuthorityRotation,
                    playerPovEyeCamera.nativeForwardMapping,
                    playerPovEyeCamera.nativeRightMapping,
                    bodyYaw,
                    state->freeRotationEnabled,
                    opticalRotation,
                    yaw,
                    pitch,
                    relativeYaw,
                    rawRelativeYaw,
                    relativeDelta,
                    modeReseed,
                    discontinuityRejected,
                    authorityResync,
                    authorityYawError)) {
                const auto remappedForward = ResolveNativeForwardMapping(nativeAuthorityRotation, target.rotate);
                const auto remappedRight = ResolveNativeRightMapping(nativeAuthorityRotation, target.rotate);
                if (remappedForward == 0xFFU || remappedRight == 0xFFU) return false;
                playerPovEyeCamera.nativeForwardMapping = remappedForward;
                playerPovEyeCamera.nativeRightMapping = remappedRight;
                playerPovEyeCamera.rotationEnvelopeInitialized = false;
                if (!BuildPlayerPovLookBasis(
                        nativeAuthorityRotation,
                        remappedForward,
                        remappedRight,
                        bodyYaw,
                        state->freeRotationEnabled,
                        opticalRotation,
                        yaw,
                        pitch,
                        relativeYaw,
                        rawRelativeYaw,
                        relativeDelta,
                        modeReseed,
                        discontinuityRejected,
                        authorityResync,
                        authorityYawError)) return false;
                spdlog::info(
                    "M1_POV_ROTATION_AUTHORITY state=REMAPPED forwardMapping={} rightMapping={} yawAuthority=CAMERA_RIGHT_AXIS source={} reason=NATIVE_QUATERNION_BASIS_CHANGE sequence={}",
                    remappedForward, remappedRight, authoritySource, playerPovEyeCamera.authoritySequence);
            }

            float headtrackRelativeYaw{};
            float headtrackPitch{};
            bool headtrackApplied{};
            float renderRoll{};
            (void)ApplyPlayerPovHeadtrackAndRoll(
                position, bodyYaw, opticalRotation,
                headtrackRelativeYaw, headtrackPitch, headtrackApplied, renderRoll);

            target.translate = position;
            target.rotate = opticalRotation;
            camera.world.translate = position;
            camera.previousWorld.translate = position;
            camera.world.rotate = opticalRotation;
            camera.previousWorld.rotate = opticalRotation;

            const auto frame = ++playerPovEyeCamera.frame;
            if (frame <= 12ULL || (frame % 240ULL) == 0ULL) {
                const auto rootDelta = position - body->world.translate;
                const auto* eye = playerPovEyeCamera.eye.get();
                RE::NiPoint3 liveEyeDelta{};
                bool liveEyeValid = false;
                if (eye && FinitePoint(eye->world.translate)) {
                    liveEyeDelta = position - eye->world.translate;
                    liveEyeValid = FinitePoint(liveEyeDelta);
                }
                const bool boundedViewValid =
                    std::abs(relativeYaw) <= kPlayerPovYawLimit + 0.0001F &&
                    pitch >= -kPlayerPovPitchUpLimit - 0.0001F &&
                    pitch <= kPlayerPovPitchDownLimit + 0.0001F;
                spdlog::info(
                    "M1_POV_OPTICAL_POSE state=ACTIVE sample={} physical=THIRDPERSON positionAuthority=HEAD_LOCAL_OPTICAL_FROM_{} orientationAuthority=THIRDPERSON_GETROTATION_OUTPUT yawAuthority=CAMERA_RIGHT_AXIS rotationEnvelope=AUTHORITATIVE_ROTATION_BOUNDARY nativeFacing=NATIVE_PRESERVED pos=({:.2f},{:.2f},{:.2f}) rootDelta=({:.2f},{:.2f},{:.2f}) liveEyeDelta=({:.2f},{:.2f},{:.2f}) liveEyeDeltaValid={} bodyYaw={:.4f} rawRelativeYaw={:.4f} boundedRelativeYaw={:.4f} relativeDelta={:.4f} yaw={:.4f} pitch={:.4f} boundedViewValid={} authoritySource={} authoritySequence={} modeReseed={} discontinuityRejected={} authorityResync={} authorityYawError={:.4f} yawLimitDeg=70 pitchUpLimitDeg=70 pitchDownLimitDeg=80 forwardMapping={} rightMapping={} yawAuthority=CAMERA_RIGHT_AXIS headtrack={} headtrackRelativeYaw={:.4f} headtrackPitch={:.4f} renderRoll={:.4f} opticalClearance={:.1f} sideSwitch=BLOCKED_AT_GETROTATION_AUTHORITY hiddenAngularDebt=0 nativeInputMutation=0 nativeStateMutation=0 chaseRotationRejected=1 nativeLookReconstruction=0 temporalFilter=0 cameraPoseMutation=1 bodyHierarchyMutation=0 bodyVisibilityMutation=0 bodyUpdate=0 actorYawMutation=0 playerYawApi=0",
                    frame,
                    playerPovEyeCamera.anchorIsEye ? "NPCEYEBONE" : "HEAD_FALLBACK",
                    position.x, position.y, position.z,
                    rootDelta.x, rootDelta.y, rootDelta.z,
                    liveEyeDelta.x, liveEyeDelta.y, liveEyeDelta.z,
                    liveEyeValid ? 1 : 0,
                    bodyYaw,
                    rawRelativeYaw, relativeYaw, relativeDelta,
                    yaw, pitch,
                    boundedViewValid ? 1 : 0,
                    authoritySource,
                    playerPovEyeCamera.authoritySequence,
                    modeReseed ? 1 : 0,
                    discontinuityRejected ? 1 : 0,
                    authorityResync ? 1 : 0,
                    authorityYawError,
                    playerPovEyeCamera.nativeForwardMapping,
                    playerPovEyeCamera.nativeRightMapping,
                    headtrackApplied ? 1 : 0,
                    headtrackRelativeYaw, headtrackPitch, renderRoll,
                    playerPovEyeCamera.anchorIsEye ? kPlayerPovOpticalClearance : 0.0F);
            }
            return true;
        }

        [[nodiscard]] bool FiniteDiagnosticPoint(const RE::NiPoint3& point) noexcept
        {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        }

        [[nodiscard]] RE::NiPoint3 DiagnosticDelta(
            const RE::NiPoint3& current,
            const RE::NiPoint3& previous) noexcept
        {
            return { current.x - previous.x, current.y - previous.y, current.z - previous.z };
        }

        void LogGameplayMovementDiagnosticFrame(
            const GameplayMovementDiagnosticFrame& snapshot,
            std::uint64_t reversalSequence,
            const char* phase) noexcept
        {
            spdlog::info(
                "M1_MOVEMENT_DIAG_FRAME seq={} phase={} frame={} dtMs={} inputMask=0x{:02X} move=({:.4f},{:.4f}) prev=({:.4f},{:.4f}) actor=({:.3f},{:.3f},{:.3f}) actorD=({:.3f},{:.3f},{:.3f}) actorYaw={:.4f} root=({:.3f},{:.3f},{:.3f}) rootD=({:.3f},{:.3f},{:.3f}) stateT=({:.3f},{:.3f},{:.3f}) stateTD=({:.3f},{:.3f},{:.3f}) camObj=({:.3f},{:.3f},{:.3f}) camObjD=({:.3f},{:.3f},{:.3f}) camObjValid={} camWorld=({:.3f},{:.3f},{:.3f}) camWorldD=({:.3f},{:.3f},{:.3f}) camPrev=({:.3f},{:.3f},{:.3f}) offsetExpected=({:.3f},{:.3f},{:.3f}) offsetExpectedD=({:.3f},{:.3f},{:.3f}) offsetActual=({:.3f},{:.3f},{:.3f}) offsetActualD=({:.3f},{:.3f},{:.3f}) targetYaw={:.4f} currentYaw={:.4f} freeRot=({:.4f},{:.4f}) freeEnabled={} toggleAnimCam={} applyOffsets={} zoom=({:.4f},{:.4f}) collisionValid={:.4f} collision=({:.3f},{:.3f},{:.3f}) movementMutation=0 cameraTranslationMutation=0 actorMutation=0 povMutation=0",
                reversalSequence, phase, snapshot.frame, snapshot.deltaMs, snapshot.inputMask,
                snapshot.move.x, snapshot.move.y, snapshot.prevMove.x, snapshot.prevMove.y,
                snapshot.actorPos.x, snapshot.actorPos.y, snapshot.actorPos.z,
                snapshot.actorDelta.x, snapshot.actorDelta.y, snapshot.actorDelta.z,
                snapshot.actorYaw,
                snapshot.rootPos.x, snapshot.rootPos.y, snapshot.rootPos.z,
                snapshot.rootDelta.x, snapshot.rootDelta.y, snapshot.rootDelta.z,
                snapshot.stateTranslation.x, snapshot.stateTranslation.y, snapshot.stateTranslation.z,
                snapshot.stateTranslationDelta.x, snapshot.stateTranslationDelta.y, snapshot.stateTranslationDelta.z,
                snapshot.stateCameraObjPos.x, snapshot.stateCameraObjPos.y, snapshot.stateCameraObjPos.z,
                snapshot.stateCameraObjDelta.x, snapshot.stateCameraObjDelta.y, snapshot.stateCameraObjDelta.z,
                snapshot.stateCameraObjValid ? 1 : 0,
                snapshot.cameraWorld.x, snapshot.cameraWorld.y, snapshot.cameraWorld.z,
                snapshot.cameraWorldDelta.x, snapshot.cameraWorldDelta.y, snapshot.cameraWorldDelta.z,
                snapshot.cameraPrevious.x, snapshot.cameraPrevious.y, snapshot.cameraPrevious.z,
                snapshot.expectedOffset.x, snapshot.expectedOffset.y, snapshot.expectedOffset.z,
                snapshot.expectedOffsetDelta.x, snapshot.expectedOffsetDelta.y, snapshot.expectedOffsetDelta.z,
                snapshot.actualOffset.x, snapshot.actualOffset.y, snapshot.actualOffset.z,
                snapshot.actualOffsetDelta.x, snapshot.actualOffsetDelta.y, snapshot.actualOffsetDelta.z,
                snapshot.targetYaw, snapshot.currentYaw, snapshot.freeYaw, snapshot.freePitch,
                snapshot.freeRotationEnabled ? 1 : 0, snapshot.toggleAnimCam ? 1 : 0, snapshot.applyOffsets ? 1 : 0,
                snapshot.targetZoom, snapshot.currentZoom, snapshot.collisionValid,
                snapshot.collisionPos.x, snapshot.collisionPos.y, snapshot.collisionPos.z);
        }

        void ObserveGameplayMovementHitch(RE::ThirdPersonState* state, const RE::NiCamera& camera) noexcept
        {
            auto& bridge = Cinema::Skyrim::AnimCamMovementBridge::GetSingleton();
            const bool playerPov = playerPovEyeCameraEnabled.load(std::memory_order_acquire);
            if (!state || !bridge.Active() || playerPov || handoffActive.load(std::memory_order_acquire) ||
                handoffPending.load(std::memory_order_acquire)) {
                gameplayMovementDiagnostic = {};
                return;
            }

            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* body = player ? player->Get3D(false) : nullptr;
            auto* controls = RE::PlayerControls::GetSingleton();
            if (!player || !body || !controls) {
                gameplayMovementDiagnostic = {};
                return;
            }

            GameplayMovementDiagnosticFrame snapshot{};
            snapshot.frame = ++gameplayMovementDiagnostic.frame;
            snapshot.tickMs = ::GetTickCount64();
            snapshot.inputMask = gameplayDiagnosticInputMask.load(std::memory_order_acquire);
            snapshot.move = controls->data.moveInputVec;
            snapshot.prevMove = controls->data.prevMoveVec;
            snapshot.actorPos = player->GetPosition();
            snapshot.rootPos = body->world.translate;
            snapshot.stateTranslation = state->translation;
            snapshot.expectedOffset = state->posOffsetExpected;
            snapshot.actualOffset = state->posOffsetActual;
            snapshot.collisionPos = state->collisionPos;
            snapshot.cameraWorld = camera.world.translate;
            snapshot.cameraPrevious = camera.previousWorld.translate;
            snapshot.actorYaw = player->GetAngleZ();
            snapshot.targetYaw = state->targetYaw;
            snapshot.currentYaw = state->currentYaw;
            snapshot.targetZoom = state->targetZoomOffset;
            snapshot.currentZoom = state->currentZoomOffset;
            snapshot.freeYaw = state->freeRotation.x;
            snapshot.freePitch = state->freeRotation.y;
            snapshot.collisionValid = state->collisionPosValid;
            snapshot.freeRotationEnabled = state->freeRotationEnabled;
            snapshot.toggleAnimCam = state->toggleAnimCam;
            snapshot.applyOffsets = state->applyOffsets;
            if (state->thirdPersonCameraObj && FiniteDiagnosticPoint(state->thirdPersonCameraObj->world.translate)) {
                snapshot.stateCameraObjPos = state->thirdPersonCameraObj->world.translate;
                snapshot.stateCameraObjValid = true;
            }

            if (gameplayMovementDiagnostic.lastValid) {
                const auto& previous = gameplayMovementDiagnostic.last;
                snapshot.deltaMs = snapshot.tickMs >= previous.tickMs ?
                    static_cast<std::uint32_t>(std::min<std::uint64_t>(snapshot.tickMs - previous.tickMs, 1000ULL)) : 0U;
                snapshot.actorDelta = DiagnosticDelta(snapshot.actorPos, previous.actorPos);
                snapshot.rootDelta = DiagnosticDelta(snapshot.rootPos, previous.rootPos);
                snapshot.stateTranslationDelta = DiagnosticDelta(snapshot.stateTranslation, previous.stateTranslation);
                snapshot.cameraWorldDelta = DiagnosticDelta(snapshot.cameraWorld, previous.cameraWorld);
                snapshot.expectedOffsetDelta = DiagnosticDelta(snapshot.expectedOffset, previous.expectedOffset);
                snapshot.actualOffsetDelta = DiagnosticDelta(snapshot.actualOffset, previous.actualOffset);
                if (snapshot.stateCameraObjValid && previous.stateCameraObjValid) {
                    snapshot.stateCameraObjDelta = DiagnosticDelta(snapshot.stateCameraObjPos, previous.stateCameraObjPos);
                }
            }

            const auto reversalSequence = gameplayReversalSequence.load(std::memory_order_acquire);
            const bool newReversal = reversalSequence != 0ULL &&
                reversalSequence != gameplayMovementDiagnostic.lastReversalSequence;
            if (newReversal) {
                gameplayMovementDiagnostic.lastReversalSequence = reversalSequence;
                spdlog::info(
                    "M1_MOVEMENT_DIAG_BEGIN seq={} historyFrames={} postFrames={} observeOnly=1 movementMutation=0 cameraTranslationMutation=0 actorMutation=0 povMutation=0",
                    reversalSequence, gameplayMovementDiagnostic.historyCount, kGameplayDiagnosticPostFrames);
                const auto oldest = (gameplayMovementDiagnostic.historyWrite + kGameplayDiagnosticHistory -
                    gameplayMovementDiagnostic.historyCount) % kGameplayDiagnosticHistory;
                for (std::size_t i = 0; i < gameplayMovementDiagnostic.historyCount; ++i) {
                    const auto index = (oldest + i) % kGameplayDiagnosticHistory;
                    LogGameplayMovementDiagnosticFrame(
                        gameplayMovementDiagnostic.history[index], reversalSequence, "HISTORY");
                }
                gameplayMovementDiagnostic.postFramesRemaining = kGameplayDiagnosticPostFrames;
                LogGameplayMovementDiagnosticFrame(snapshot, reversalSequence, "REVERSAL");
                if (gameplayMovementDiagnostic.postFramesRemaining > 0U) {
                    --gameplayMovementDiagnostic.postFramesRemaining;
                }
            } else if (gameplayMovementDiagnostic.postFramesRemaining > 0U) {
                LogGameplayMovementDiagnosticFrame(snapshot, gameplayMovementDiagnostic.lastReversalSequence, "POST");
                --gameplayMovementDiagnostic.postFramesRemaining;
                if (gameplayMovementDiagnostic.postFramesRemaining == 0U) {
                    spdlog::info(
                        "M1_MOVEMENT_DIAG_END seq={} observeOnly=1 movementMutation=0 cameraTranslationMutation=0 actorMutation=0 povMutation=0",
                        gameplayMovementDiagnostic.lastReversalSequence);
                }
            }

            gameplayMovementDiagnostic.history[gameplayMovementDiagnostic.historyWrite] = snapshot;
            gameplayMovementDiagnostic.historyWrite =
                (gameplayMovementDiagnostic.historyWrite + 1U) % kGameplayDiagnosticHistory;
            gameplayMovementDiagnostic.historyCount =
                std::min<std::size_t>(gameplayMovementDiagnostic.historyCount + 1U, kGameplayDiagnosticHistory);
            gameplayMovementDiagnostic.last = snapshot;
            gameplayMovementDiagnostic.lastValid = true;
        }

        void ApplyThirdPersonRenderSurface(RE::ThirdPersonState* state) noexcept
        {
            auto* camera = LiveRenderCamera();
            if (!camera) return;

            // Native ThirdPerson owns the position. Auto Rotation is composed
            // only onto the final render-camera orientation, after native state
            // has completed. This is the key orbit-vs-rotation separation:
            // camera->world.translate is never altered by Auto Rotation.
            RE::NiTransform target = camera->world;
            const bool rotated = ApplyCameraLocalYawPitch(target.rotate);
            const bool refocused = Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().ApplyRenderedRefocus(target, *camera);

            const auto now = ::GetTickCount64();
            if (handoffPending.exchange(false, std::memory_order_acq_rel)) {
                handoffStartMs = now;
                handoffActive.store(true, std::memory_order_release);
                spdlog::info(
                    "M1_CAMERA_HANDOFF state=BEGIN source=TFC target=THIRDPERSON durationMs={} renderSurface=NiCameraWorld translationBlendOnly=1 permanentPoseOwnership=0",
                    kHandoffDurationMs);
            }

            bool blended = false;
            if (handoffActive.load(std::memory_order_acquire)) {
                const auto elapsed = now >= handoffStartMs ? now - handoffStartMs : 0ULL;
                const float t = std::clamp(static_cast<float>(elapsed) / static_cast<float>(kHandoffDurationMs), 0.0F, 1.0F);
                if (t < 1.0F) {
                    const auto output = BlendTransform(handoffSource, target, t);
                    camera->world = output;
                    camera->previousWorld = output;
                    blended = true;
                } else {
                    handoffActive.store(false, std::memory_order_release);
                    spdlog::info(
                        "M1_CAMERA_HANDOFF state=SETTLED target=THIRDPERSON renderOnly=1 permanentPoseOwnership=0");
                }
            }

            if (!blended) {
                ObserveGameplayMovementHitch(state, *camera);
            }
            const bool playerPovEye = ApplyPlayerPovEyeCamera(*camera, target);
            if (playerPovEye) {
                // R25 POV owns only the bounded authoritative GetRotation render envelope plus the final render-camera surface. Physical
                // ThirdPerson state, body hierarchy, skinning, animation and input
                // remain Skyrim-native. Synchronize orientation to the same native
                // post-update target so previousWorld cannot pull toward the chase camera.
                camera->world.rotate = target.rotate;
                camera->previousWorld.rotate = target.rotate;
            } else if (!blended && (rotated || refocused)) {
                // Preserve native world translation byte-for-byte; only the two
                // orientation matrices are synchronized to avoid interpolation
                // pulling the camera back toward the unrotated/unrefocused frame.
                camera->world.rotate = target.rotate;
                camera->previousWorld.rotate = target.rotate;
            }

            if (rotated) {
                static std::atomic_uint32_t traceCount{};
                const auto sample = traceCount.fetch_add(1, std::memory_order_relaxed) + 1;
                if (sample <= 24) {
                    spdlog::info(
                        "M1_CAMERA_LOCAL_ROTATION host=THIRDPERSON surface=NiCameraWorld output=POST_NATIVE sample={} orientationOnly=1 positionMutation=0",
                        sample);
                }
            }
            if (refocused) {
                static std::atomic_uint32_t refocusTraceCount{};
                const auto sample = refocusTraceCount.fetch_add(1, std::memory_order_relaxed) + 1;
                if (sample <= 24) {
                    spdlog::info(
                        "M1_CAMERA_REFOCUS_RENDER host=THIRDPERSON surface=NiCameraWorld output=POST_AUTOROTATION sample={} orientationOnly=1 positionMutation=0",
                        sample);
                }
            }
        }

        [[nodiscard]] bool Executable(std::uintptr_t address) noexcept
        {
            MEMORY_BASIC_INFORMATION info{};
            if (::VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) != sizeof(info)) return false;
            if (info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
            const DWORD p = info.Protect & 0xFFU;
            return p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
        }

        struct ThirdPersonUpdateHook final
        {
            static void Thunk(RE::ThirdPersonState* self, RE::BSTSmartPointer<RE::TESCameraState>& nextState)
            {
                if (playerPovEyeCameraEnabled.load(std::memory_order_acquire)) {
                    // Require a fresh GetRotation sample from this native update when
                    // available. ApplyPlayerPovEyeCamera can still use state.rotation
                    // as a conservative fallback if Skyrim does not call GetRotation.
                    playerPovEyeCamera.authoritativeRotationValid = false;
                }
                Original(self, nextState);
                ApplyThirdPersonRenderSurface(self);
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        struct ThirdPersonRotationHook final
        {
            static void Thunk(RE::ThirdPersonState* self, RE::NiQuaternion& rotation)
            {
                // BF25M: Auto Rotation MUST NOT touch ThirdPersonState rotation.
                // Native ThirdPerson derives camera position from that state, so
                // injecting yaw/pitch here visually becomes Orbit/revolution.
                // Keep only the already-confirmed local Roll path here.
                Original(self, rotation);
                if (playerPovEyeCameraEnabled.load(std::memory_order_acquire) &&
                    playerPovEyeCamera.prepared && FiniteQuaternion(rotation)) {
                    playerPovEyeCamera.authoritativeRotation = rotation;
                    playerPovEyeCamera.authoritativeRotationValid = true;
                    ++playerPovEyeCamera.authoritySequence;
                }
                const bool rolled = Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().ApplyRenderedRoll(rotation);
                if (rolled) {
                    const auto sample = traceCount.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (sample <= 24) {
                        spdlog::info(
                            "M1_CAMERA_LOCAL_ROTATION host=THIRDPERSON_STATE output=POST_NATIVE sample={} autoRotation=0 roll=1 positionMutation=0",
                            sample);
                    }
                }
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
            static inline std::atomic_uint32_t traceCount{};
        };

        struct FirstPersonUpdateHook final
        {
            static void Thunk(RE::FirstPersonState* self, RE::BSTSmartPointer<RE::TESCameraState>& nextState)
            {
                // R17: Skyrim first completes native FirstPerson + animation/skinning.
                // Cinema then reasserts reversible visibility only; the canonical
                // third-person root/hierarchy/skin matrices are never rewritten.
                Original(self, nextState);
                ApplyFirstPersonBodyBridge();
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        struct FirstPersonRotationHook final
        {
            static void Thunk(RE::FirstPersonState* self, RE::NiQuaternion& rotation)
            {
                Original(self, rotation);
                // P5 remains gated/deferred in R15. Critically, no body visibility
                // or camera-translation work is coupled to GetRotation anymore.
                if (ApplyFirstPersonPovOrientation(rotation)) {
                    const auto sample = traceCount.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (sample <= 24 || (sample % 240U) == 0U) {
                        spdlog::info(
                            "M1_FIRST_PERSON renderOrientation=APPLIED host=FIRSTPERSON_STATE sample={} source=POV_SHARED_ORIENTATION orientationOnly=1 positionMutation=0",
                            sample);
                    }
                }
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
            static inline std::atomic_uint32_t traceCount{};
        };

        struct FirstPersonTranslationHook final
        {
            static void Thunk(RE::FirstPersonState* self, RE::NiPoint3& translation)
            {
                // Native optical authority is immutable in R15. No NPCEyeBone
                // replacement, fixed forward offset, or body-to-camera inversion.
                Original(self, translation);
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        struct FreeCameraRotationHook final
        {
            static void Thunk(RE::FreeCameraState* self, RE::NiQuaternion& rotation)
            {
                // FreeCamera translation is independent of its GetRotation
                // output, so camera-local yaw/pitch remains safe on this host.
                Original(self, rotation);
                if (ApplyCameraLocalYawPitch(rotation)) {
                    const auto sample = traceCount.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (sample <= 24) {
                        spdlog::info(
                            "M1_CAMERA_LOCAL_ROTATION host=FREECAMERA output=POST_NATIVE sample={} autoRotation=1 orientationOnly=1 positionMutation=0",
                            sample);
                    }
                }
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
            static inline std::atomic_uint32_t traceCount{};
        };
    }

    bool ThirdPersonRollHook::Install() noexcept
    {
        if (installed.load(std::memory_order_acquire)) return true;
        if (REL::Module::get().version() != REL::Version{ 1, 5, 97, 0 }) return false;

        constexpr std::size_t updateSlot = 3;
        constexpr std::size_t rotationSlot = 4;
        constexpr std::size_t translationSlot = 5;

        REL::Relocation<std::uintptr_t> thirdPersonVtable{ RE::VTABLE_ThirdPersonState[0] };
        const auto thirdPersonTable = reinterpret_cast<const std::uintptr_t*>(thirdPersonVtable.address());
        if (!Executable(thirdPersonTable[updateSlot]) ||
            !Executable(thirdPersonTable[rotationSlot])) return false;

        REL::Relocation<std::uintptr_t> freeCameraVtable{ RE::VTABLE_FreeCameraState[0] };
        const auto freeCameraTable = reinterpret_cast<const std::uintptr_t*>(freeCameraVtable.address());
        if (!Executable(freeCameraTable[rotationSlot])) return false;

        REL::Relocation<std::uintptr_t> firstPersonVtable{ RE::VTABLE_FirstPersonState[0] };
        const auto firstPersonTable = reinterpret_cast<const std::uintptr_t*>(firstPersonVtable.address());
        if (!Executable(firstPersonTable[updateSlot]) || !Executable(firstPersonTable[rotationSlot]) || !Executable(firstPersonTable[translationSlot])) return false;

        ThirdPersonUpdateHook::Original = thirdPersonVtable.write_vfunc(updateSlot, ThirdPersonUpdateHook::Thunk);
        ThirdPersonRotationHook::Original = thirdPersonVtable.write_vfunc(rotationSlot, ThirdPersonRotationHook::Thunk);
        FreeCameraRotationHook::Original = freeCameraVtable.write_vfunc(rotationSlot, FreeCameraRotationHook::Thunk);
        FirstPersonUpdateHook::Original = firstPersonVtable.write_vfunc(updateSlot, FirstPersonUpdateHook::Thunk);
        FirstPersonRotationHook::Original = firstPersonVtable.write_vfunc(rotationSlot, FirstPersonRotationHook::Thunk);
        FirstPersonTranslationHook::Original = firstPersonVtable.write_vfunc(translationSlot, FirstPersonTranslationHook::Thunk);
        installed.store(true, std::memory_order_release);
        spdlog::info(
            "REL-HOST-03 PASS M1 ThirdPerson hooks updateSlot=3 rotationSlot=4 authoritativeRotation=GetRotationOutput autoRotationSurface=NiCameraWorld rollPostNative=1 povOpticalPose=HEAD_LOCAL_AUTHORITATIVE_ROTATION_LIMIT bodyMutation=0");
        spdlog::info(
            "REL-HOST-04 PASS M1 FreeCamera GetRotation chained guard slot=4 autoRotationPostNative=1 orientationOnly=1 translationMutation=0");
        spdlog::info(
            "REL-HOST-05 PASS M1 FirstPerson GetRotation chained guard slot=4 hookInstalled=1 runtimeGate=P5_DEFERRED orientationOnly=1");
        spdlog::info(
            "REL-HOST-06 PASS M1 FirstPerson GetTranslation chained guard slot=5 hookInstalled=1 runtimeGate=NATIVE_PRESERVED nativeTranslationPreserved=1 actorMutation=0");
        spdlog::info(
            "REL-HOST-07 PASS M1 FirstPerson Update chained guard slot=3 hookInstalled=1 legacyBodyBridge=DISARMED_R26 playerPovPhysicalState=THIRDPERSON bodyMutation=0");
        return true;
    }

    bool ThirdPersonRollHook::IsInstalled() noexcept
    {
        return installed.load(std::memory_order_acquire);
    }

    void ThirdPersonRollHook::SetAutoRotationRenderEnabled(bool enabled) noexcept
    {
        renderAutoRotation.store(enabled, std::memory_order_release);
    }

    bool ThirdPersonRollHook::PrepareFirstPersonBodyBridge() noexcept
    {
        firstPersonBodyBridgeEnabled.store(false, std::memory_order_release);
        return PrepareFirstPersonBodyBridgeInternal();
    }

    void ThirdPersonRollHook::SetFirstPersonBodyBridgeEnabled(bool enabled) noexcept
    {
        if (enabled && !firstPersonBodyBridge.prepared) {
            if (!PrepareFirstPersonBodyBridgeInternal()) {
                firstPersonBodyBridgeEnabled.store(false, std::memory_order_release);
                spdlog::warn(
                    "M1_POV_BODY_BRIDGE state=ARM_FAILED reason=NO_PREPARED_THIRDPERSON_ROOT cameraMutation=0 actorTransformMutation=0");
                return;
            }
        }
        firstPersonBodyBridgeEnabled.store(enabled, std::memory_order_release);
        spdlog::info(
            "M1_POV_BODY_BRIDGE state={} prepared={} postNativeHook=FIRSTPERSON_UPDATE cameraMutation=0 actorTransformMutation=0",
            enabled ? "ARMED" : "DISARMED", firstPersonBodyBridge.prepared ? 1 : 0);
    }

    void ThirdPersonRollHook::ClearFirstPersonBodyBridge() noexcept
    {
        firstPersonBodyBridgeEnabled.store(false, std::memory_order_release);
        RestoreFirstPersonBodyBridgeInternal("CLEAR");
    }

    bool ThirdPersonRollHook::PreparePlayerPovEyeCamera() noexcept
    {
        playerPovEyeCameraEnabled.store(false, std::memory_order_release);
        return PreparePlayerPovEyeCameraInternal();
    }

    void ThirdPersonRollHook::SetPlayerPovEyeCameraEnabled(bool enabled) noexcept
    {
        if (enabled && !playerPovEyeCamera.prepared && !PreparePlayerPovEyeCameraInternal()) {
            playerPovEyeCameraEnabled.store(false, std::memory_order_release);
            spdlog::warn("M1_POV_EYE_CAMERA state=ARM_FAILED reason=NO_THIRDPERSON_BODY");
            return;
        }
        if (enabled && !AcquirePlayerPovNativeFacingMode()) {
            playerPovEyeCameraEnabled.store(false, std::memory_order_release);
            spdlog::warn("M1_POV_EYE_CAMERA state=ARM_FAILED reason=NO_THIRDPERSON_FACING_STATE");
            return;
        }
        if (!enabled) {
            RestorePlayerPovNativeFacingMode("DISARM");
        }
        playerPovEyeCameraEnabled.store(enabled, std::memory_order_release);
        spdlog::info(
            "M1_POV_EYE_CAMERA state={} prepared={} physical=THIRDPERSON nativeFacing=NATIVE_PRESERVED rotationEnvelope=AUTHORITATIVE_ROTATION_BOUNDARY yawLimitDeg=70 pitchUpLimitDeg=70 pitchDownLimitDeg=80 cameraWriter=NiCameraWorld_POST_NATIVE bodyHierarchyMutation=0 bodyVisibilityMutation=0 bodyUpdate=0",
            enabled ? "ARMED" : "DISARMED", playerPovEyeCamera.prepared ? 1 : 0);
    }

    void ThirdPersonRollHook::ClearPlayerPovEyeCamera() noexcept
    {
        ClearPlayerPovEyeCameraInternal("CLEAR");
    }

    void ThirdPersonRollHook::SetPlayerPovRenderRoll(float roll) noexcept
    {
        if (!std::isfinite(roll)) roll = 0.0F;
        constexpr float kLimit = 0.43633231299F; // 25 deg
        roll = std::clamp(roll, -kLimit, kLimit);
        playerPovRenderRollBits.store(std::bit_cast<std::uint32_t>(roll), std::memory_order_release);
    }

    void ThirdPersonRollHook::ClearPlayerPovRenderRoll() noexcept
    {
        playerPovRenderRollBits.store(0, std::memory_order_release);
    }

    void ThirdPersonRollHook::SetPlayerPovHeadtrackTarget(float x, float y, float z, bool enabled) noexcept
    {
        if (!enabled || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            ClearPlayerPovHeadtrackTarget();
            return;
        }
        playerPovHeadtrackXBits.store(std::bit_cast<std::uint32_t>(x), std::memory_order_release);
        playerPovHeadtrackYBits.store(std::bit_cast<std::uint32_t>(y), std::memory_order_release);
        playerPovHeadtrackZBits.store(std::bit_cast<std::uint32_t>(z), std::memory_order_release);
        playerPovHeadtrackEnabled.store(true, std::memory_order_release);
    }

    void ThirdPersonRollHook::ClearPlayerPovHeadtrackTarget() noexcept
    {
        playerPovHeadtrackEnabled.store(false, std::memory_order_release);
        playerPovHeadtrackXBits.store(0, std::memory_order_release);
        playerPovHeadtrackYBits.store(0, std::memory_order_release);
        playerPovHeadtrackZBits.store(0, std::memory_order_release);
    }

    void ThirdPersonRollHook::SetFirstPersonPovOrientation(float yaw, float pitch, float roll, bool enabled) noexcept
    {
        if (!std::isfinite(yaw) || !std::isfinite(pitch) || !std::isfinite(roll)) {
            ClearFirstPersonPovOrientation();
            return;
        }
        firstPersonPovYawBits.store(std::bit_cast<std::uint32_t>(yaw), std::memory_order_release);
        firstPersonPovPitchBits.store(std::bit_cast<std::uint32_t>(pitch), std::memory_order_release);
        firstPersonPovRollBits.store(std::bit_cast<std::uint32_t>(roll), std::memory_order_release);
        firstPersonPovEnabled.store(enabled, std::memory_order_release);
    }

    void ThirdPersonRollHook::ClearFirstPersonPovOrientation() noexcept
    {
        firstPersonPovEnabled.store(false, std::memory_order_release);
        firstPersonPovYawBits.store(0, std::memory_order_release);
        firstPersonPovPitchBits.store(0, std::memory_order_release);
        firstPersonPovRollBits.store(0, std::memory_order_release);
        FirstPersonRotationHook::traceCount.store(0, std::memory_order_relaxed);
    }

    void ThirdPersonRollHook::NotifyGameplayMovementReversal() noexcept
    {
        gameplayReversalSequence.fetch_add(1, std::memory_order_acq_rel);
    }

    void ThirdPersonRollHook::PublishGameplayMovementDiagnosticInputMask(std::uint8_t mask) noexcept
    {
        gameplayDiagnosticInputMask.store(mask & 0x0FU, std::memory_order_release);
    }

    void ThirdPersonRollHook::ClearGameplayMovementDiagnostic() noexcept
    {
        gameplayReversalSequence.store(0ULL, std::memory_order_release);
        gameplayDiagnosticInputMask.store(0U, std::memory_order_release);
        gameplayMovementDiagnostic = {};
    }

    void ThirdPersonRollHook::BeginThirdPersonHandoff() noexcept
    {
        ClearGameplayMovementDiagnostic();
        auto* camera = LiveRenderCamera();
        if (!camera) {
            handoffPending.store(false, std::memory_order_release);
            handoffActive.store(false, std::memory_order_release);
            spdlog::warn("M1_CAMERA_HANDOFF state=SKIP reason=NO_RENDER_CAMERA");
            return;
        }
        handoffSource = camera->world;
        handoffStartMs = 0;
        handoffActive.store(false, std::memory_order_release);
        handoffPending.store(true, std::memory_order_release);
        spdlog::info(
            "M1_CAMERA_HANDOFF state=CAPTURED source=TFC surface=NiCameraWorld position=({:.2f},{:.2f},{:.2f})",
            handoffSource.translate.x, handoffSource.translate.y, handoffSource.translate.z);
    }

    void ThirdPersonRollHook::CancelThirdPersonHandoff() noexcept
    {
        ClearGameplayMovementDiagnostic();
        const bool had = handoffPending.exchange(false, std::memory_order_acq_rel) ||
            handoffActive.exchange(false, std::memory_order_acq_rel);
        handoffStartMs = 0;
        if (had) spdlog::info("M1_CAMERA_HANDOFF state=CANCELLED");
    }

    void ThirdPersonRollHook::TickAutoRotation(
        const Cinema::Camera::AutoMotionAxisConfig& horizontal,
        const Cinema::Camera::AutoMotionAxisConfig& vertical,
        float radiansPerSecond,
        float dtSeconds,
        bool integrate) noexcept
    {
        if (!integrate) return;
        const float dt = std::clamp(dtSeconds, 0.0F, 0.10F);
        const float speed = std::max(0.0F, radiansPerSecond);
        if (dt <= 0.0F || speed <= 0.0F) return;

        StepRotationAxis(rotationHorizontal, horizontal, integrationYaw, speed, dt, "ROTATION_H");
        StepRotationAxis(rotationVertical, vertical, integrationPitch, speed, dt, "ROTATION_V");

        if (!std::isfinite(integrationYaw) || !std::isfinite(integrationPitch)) {
            integrationYaw = 0.0F;
            integrationPitch = 0.0F;
            rotationHorizontal = {};
            rotationVertical = {};
            autoRotationAngles.store(0, std::memory_order_release);
            autoRotationRuntimeRevision.fetch_add(1, std::memory_order_relaxed);
            PublishAutoRotationRuntime();
            spdlog::warn("M1_AUTO_ROTATION state=RESET reason=NONFINITE_INTEGRATOR positionMutation=0");
            return;
        }

        autoRotationAngles.store(
            PackAngles(NormalizeAngle(integrationYaw), NormalizeAngle(integrationPitch)),
            std::memory_order_release);
        PublishAutoRotationRuntime();

        traceSeconds += dt;
        if (traceSeconds >= 0.50F) {
            traceSeconds = 0.0F;
            spdlog::info(
                "M1_AUTO_ROTATION state=TICK domain=CAMERA_LOCAL yaw={:.4f} pitch={:.4f} horizontal={} vertical={} hStopped={} vStopped={} positionMutation=0",
                NormalizeAngle(integrationYaw), NormalizeAngle(integrationPitch),
                static_cast<int>(rotationHorizontal.direction), static_cast<int>(rotationVertical.direction),
                rotationHorizontal.stopped ? 1 : 0, rotationVertical.stopped ? 1 : 0);
        }
    }

    ThirdPersonRollHook::AutoRotationRuntimeSnapshot ThirdPersonRollHook::AutoRotationSnapshot() noexcept
    {
        const auto packed = autoRotationRuntimeState.load(std::memory_order_acquire);
        AutoRotationRuntimeSnapshot out{};
        out.horizontal = DecodeDirection(packed & 0x3ULL);
        out.vertical = DecodeDirection((packed >> 2U) & 0x3ULL);
        out.horizontalStopped = (packed & (1ULL << 4U)) != 0;
        out.verticalStopped = (packed & (1ULL << 5U)) != 0;
        out.revision = packed >> 32U;
        return out;
    }

    ThirdPersonRollHook::AutoRotationAnglesSnapshot ThirdPersonRollHook::AutoRotationAngles() noexcept
    {
        AutoRotationAnglesSnapshot out{};
        UnpackAngles(autoRotationAngles.load(std::memory_order_acquire), out.yaw, out.pitch);
        if (!std::isfinite(out.yaw) || !std::isfinite(out.pitch)) {
            out.yaw = 0.0F;
            out.pitch = 0.0F;
            out.renderEnabled = false;
            return out;
        }
        out.renderEnabled = renderAutoRotation.load(std::memory_order_acquire);
        return out;
    }

    void ThirdPersonRollHook::ResetAutoRotation() noexcept
    {
        integrationYaw = 0.0F;
        integrationPitch = 0.0F;
        rotationHorizontal = {};
        rotationVertical = {};
        autoRotationRuntimeRevision.fetch_add(1, std::memory_order_relaxed);
        autoRotationAngles.store(0, std::memory_order_release);
        PublishAutoRotationRuntime();
        traceSeconds = 0.0F;
        renderAutoRotation.store(false, std::memory_order_release);
        ThirdPersonRotationHook::traceCount.store(0, std::memory_order_relaxed);
        FreeCameraRotationHook::traceCount.store(0, std::memory_order_relaxed);
        CancelThirdPersonHandoff();
    }
}
