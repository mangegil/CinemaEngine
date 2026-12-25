#include "Skyrim/PlayerCameraBackend.h"
#include "Compat/FreeFlyCamAdapter.h"
#include "Focus/FocusResolver.h"
#include "Camera/SurfaceFlowPolicy.h"
#include "Camera/SurfaceCorridorPolicy.h"
#include "Camera/AutoMotionAssistPolicy.h"
#include "Camera/CameraAuthorityPolicy.h"
#include "Camera/RefocusVisibilityPolicy.h"
#include "Camera/RefocusEnvironmentPlanner.h"
#include "Camera/RefocusClearancePolicy.h"
#include "Camera/RefocusRecoveryTransactionPolicy.h"
#include "Runtime/MainThreadEventPump.h"

#include "RE/Skyrim.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Cinema::Skyrim
{
    namespace
    {
        // R010Y-C2: port the collision query that was runtime-proven in legacy
        // OCamera. Skyrim world coordinates are game units; hkpWorld::CastRay
        // expects Havok units. Keep the proven legacy conversion constant here
        // instead of routing through bhkWorld::PickObject.
        constexpr float kLegacyHavokWorldScale = 0.0142875F;
        constexpr float kCameraProbeRadius = Cinema::Camera::RefocusClearancePolicy::kCameraSphereRadius;
        constexpr float kParticipantIgnoreRadius = 42.0F;
        constexpr std::uint32_t kCollisionClearConfirmFrames = 4U;
        constexpr float kVisibilityTargetIgnoreRadius = 96.0F;

        [[nodiscard]] constexpr bool IsOrbitFamily(Cinema::Camera::CameraModeKind mode) noexcept
        {
            return mode == Cinema::Camera::CameraModeKind::Orbit ||
                mode == Cinema::Camera::CameraModeKind::AutoMotion;
        }

        [[nodiscard]] Cinema::Core::Vec3 Cross(const Cinema::Core::Vec3& a, const Cinema::Core::Vec3& b) noexcept
        {
            return {
                a.y * b.z - a.z * b.y,
                a.z * b.x - a.x * b.z,
                a.x * b.y - a.y * b.x
            };
        }

        [[nodiscard]] float Dot(const Cinema::Core::Vec3& a, const Cinema::Core::Vec3& b) noexcept
        {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }

        [[nodiscard]] Cinema::Core::Vec3 Normalize(const Cinema::Core::Vec3& value) noexcept
        {
            const float length = Cinema::Core::Length(value);
            return length > 0.0001F ? Cinema::Core::Scale(value, 1.0F / length) : Cinema::Core::Vec3{};
        }

        [[nodiscard]] bool TryActorNode(RE::Actor* actor, const char* name, Cinema::Core::Vec3& out) noexcept
        {
            if (!actor || !name) return false;
            auto* root = actor->Get3D();
            if (!root) return false;
            auto* node = root->GetObjectByName(RE::BSFixedString(name));
            if (!node) return false;
            const auto p = node->world.translate;
            out = { p.x, p.y, p.z };
            return Cinema::Core::IsFinite(out);
        }

        [[nodiscard]] float PointSegmentDistance(
            const Cinema::Core::Vec3& point,
            const Cinema::Core::Vec3& a,
            const Cinema::Core::Vec3& b) noexcept
        {
            const auto ab = Cinema::Core::Subtract(b, a);
            const auto ap = Cinema::Core::Subtract(point, a);
            const float denom = Dot(ab, ab);
            if (!Cinema::Core::IsFinite(denom) || denom <= 0.0001F) {
                return Cinema::Core::Length(ap);
            }
            const float t = std::clamp(Dot(ap, ab) / denom, 0.0F, 1.0F);
            const auto closest = Cinema::Core::Add(a, Cinema::Core::Scale(ab, t));
            return Cinema::Core::Length(Cinema::Core::Subtract(point, closest));
        }

        [[nodiscard]] Cinema::Core::Vec3 HavokNormal(const RE::hkVector4& value) noexcept
        {
            alignas(16) float v[4]{};
            _mm_store_ps(v, value.quad);
            return Normalize(Cinema::Core::Vec3{ v[0], v[1], v[2] });
        }

        [[nodiscard]] bool IsIgnoredCameraCollisionLayer(RE::COL_LAYER layer) noexcept
        {
            switch (layer) {
            case RE::COL_LAYER::kBiped:
            case RE::COL_LAYER::kCharController:
            case RE::COL_LAYER::kDeadBip:
            case RE::COL_LAYER::kBipedNoCC:
            case RE::COL_LAYER::kWeapon:
            case RE::COL_LAYER::kProjectile:
            case RE::COL_LAYER::kSpell:
            case RE::COL_LAYER::kTrigger:
            case RE::COL_LAYER::kNonCollidable:
            case RE::COL_LAYER::kCameraSphere:
            case RE::COL_LAYER::kCamera:
            case RE::COL_LAYER::kItemPicker:
                return true;
            default:
                return false;
            }
        }

        [[nodiscard]] bool IsIgnoredVisibilityLayer(RE::COL_LAYER layer) noexcept
        {
            switch (layer) {
            case RE::COL_LAYER::kProjectile:
            case RE::COL_LAYER::kSpell:
            case RE::COL_LAYER::kTrigger:
            case RE::COL_LAYER::kNonCollidable:
            case RE::COL_LAYER::kCameraSphere:
            case RE::COL_LAYER::kCamera:
            case RE::COL_LAYER::kItemPicker:
                return true;
            default:
                return false;
            }
        }

        [[nodiscard]] bool IsKnownCameraCollisionLayer(RE::COL_LAYER layer) noexcept
        {
            const auto raw = static_cast<std::int32_t>(layer);
            return raw >= static_cast<std::int32_t>(RE::COL_LAYER::kStatic) &&
                raw <= static_cast<std::int32_t>(RE::COL_LAYER::kDroppingPick);
        }

        [[nodiscard]] bool IsActorCollision(const RE::hkpCollidable* collidable) noexcept
        {
            if (!collidable) return false;
            auto* reference = RE::TESHavokUtilities::FindCollidableRef(*collidable);
            return reference && reference->As<RE::Actor>();
        }

        [[nodiscard]] const char* AutoFovDirectionName(Cinema::Camera::AutoMotionDirection direction) noexcept
        {
            using D = Cinema::Camera::AutoMotionDirection;
            switch (direction) {
            case D::Negative: return "NARROW";
            case D::Positive: return "WIDE";
            case D::Off: return "OFF";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* AutoMoveDirectionName(Cinema::Camera::AutoMotionDirection direction) noexcept
        {
            using D = Cinema::Camera::AutoMotionDirection;
            switch (direction) {
            case D::Negative: return "CLOSER";
            case D::Positive: return "AWAY";
            case D::Off: return "OFF";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* AutoMotionAxisName(Cinema::Camera::AutoMotionAxis axis) noexcept
        {
            using A = Cinema::Camera::AutoMotionAxis;
            switch (axis) {
            case A::OrbitX: return "ORBIT_X";
            case A::OrbitY: return "ORBIT_Y";
            case A::PanX: return "PAN_X";
            case A::PanY: return "PAN_Y";
            case A::Roll: return "ROLL";
            case A::Zoom: return "ZOOM";
            case A::Fov: return "FOV";
            case A::Move: return "MOVE";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] bool HasManualCameraInput(const Cinema::Camera::CameraInputFrame& input) noexcept
        {
            return input.orbitX != 0.0F || input.orbitY != 0.0F ||
                input.panX != 0.0F || input.panY != 0.0F ||
                input.lookX != 0.0F || input.lookY != 0.0F ||
                input.orbitKeyX != 0.0F || input.orbitKeyY != 0.0F ||
                input.panKeyX != 0.0F || input.panKeyY != 0.0F ||
                input.zoomAxis != 0.0F || input.fovAxis != 0.0F ||
                input.zoomSteps != 0 || input.fovSteps != 0 ||
                input.rollLeft || input.rollRight || input.forward || input.backward ||
                input.left || input.right || input.up || input.down;
        }

        [[nodiscard]] const char* CameraModeName(Cinema::Camera::CameraModeKind mode) noexcept
        {
            using M = Cinema::Camera::CameraModeKind;
            switch (mode) {
            case M::Orbit: return "ORBIT";
            case M::Drone: return "DRONE";
            case M::AutoMotion: return "AUTO_MOTION";
            case M::ExternalFree: return "FREE";
            case M::FirstPerson: return "FIRST_PERSON";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* CameraAuthorityName(Cinema::Camera::CameraAuthorityPolicy::Owner owner) noexcept
        {
            using O = Cinema::Camera::CameraAuthorityPolicy::Owner;
            switch (owner) {
            case O::AutoMotion: return "AUTO_MOTION";
            case O::SurfaceNavigation: return "SURFACE_NAV";
            case O::Refocus: return "REFOCUS";
            case O::User: return "USER";
            }
            return "UNKNOWN";
        }
    }

    PlayerCameraBackend& PlayerCameraBackend::GetSingleton() noexcept
    {
        static PlayerCameraBackend backend;
        return backend;
    }

    Cinema::Camera::AutoMotionRuntimeSnapshot PlayerCameraBackend::AutoMotionSnapshot() const noexcept
    {
        auto out = modes_.AutoMotionSnapshot();
        out.refocusVisibilityClearRatio = refocusVisibilityClearRatio_;
        out.refocusVisibilityOccluded = refocusVisibilityState_ == RefocusVisibilityState::OccludedPending;
        out.refocusVisibilitySearching = refocusVisibilityState_ == RefocusVisibilityState::Searching;
        out.refocusVisibilityRecovering = refocusVisibilityState_ == RefocusVisibilityState::Recovering;
        out.refocusVisibilityLocked = refocusVisibilityState_ == RefocusVisibilityState::ClearLock;
        out.refocusVisibilityReleasing = refocusVisibilityState_ == RefocusVisibilityState::Releasing;
        return out;
    }

    void PlayerCameraBackend::ResetCollisionResponse() noexcept
    {
        collisionContact_.Reset();
        autoMotionLimiterContact_.Reset();
        autoMoveLimiterContact_.Reset();
        collisionHitCount_ = 0;
        radialDistance_.Reset();
        surfaceFlowDirection_ = {};
        surfaceFlowNormal_ = {};
        surfaceCorridorDirection_ = {};
        surfaceCorridorScore_ = 0.0F;
        surfaceFlowActive_ = false;
        surfaceCorridorActive_ = false;
        surfaceCorridorPlanCount_ = 0ULL;
        surfaceCorridorSwitchCount_ = 0ULL;
        cameraAuthorityOwner_ = Cinema::Camera::CameraAuthorityPolicy::Owner::AutoMotion;
        cameraAuthorityPreemptCount_ = 0ULL;
        bounceEscapeLogged_ = false;
        modes_.SetSurfaceFlowOwnership(false);
        modes_.NotifyCollision(false);
    }

    bool PlayerCameraBackend::IdentityCurrent() const noexcept
    {
        if (!writerActive_ || identity_.IsZero()) return false;
        const auto runtime = Cinema::Runtime::MainThreadEventPump::GetSingleton().Lifecycle().Snapshot();
        return runtime.state == Cinema::Runtime::SessionState::Running && runtime.writerActive && runtime.identity == identity_;
    }

    void PlayerCameraBackend::AcquireWriter(const Cinema::Core::Identity& identity) noexcept
    {
        if (identity.IsZero()) return;
        identity_ = identity;
        writerActive_ = true;
        requestedMode_ = Cinema::Camera::CameraModeKind::Orbit;
        appliedMode_ = Cinema::Camera::CameraModeKind::Orbit;
        modes_.Reset();
        committed_ = {};
        musePovPose_ = {};
        musePovActive_ = false;
        ResetCollisionResponse();
        ResetRefocusVisibility();
        spdlog::info("M1_CAMERA writer=ACQUIRED session={} epoch={} writer={}", identity.sessionId, identity.sceneEpoch, identity.writerEpoch);
    }

    void PlayerCameraBackend::RestoreNativeInput() noexcept
    {
        if (inputCaptured_ && attached_) attached_->SetInputEventHandlingEnabled(originalInputEnabled_);
        inputCaptured_ = false;
        attached_ = nullptr;
    }

    void PlayerCameraBackend::RestoreFov() noexcept
    {
        if (fovCaptured_) {
            if (auto* camera = RE::PlayerCamera::GetSingleton()) camera->worldFOV = originalWorldFov_;
        }
        fovCaptured_ = false;
    }

    void PlayerCameraBackend::RevokeWriter() noexcept
    {
        RestoreNativeInput();
        RestoreFov();
        modes_.Reset();
        committed_ = {};
        resumeSeed_ = {};
        musePovPose_ = {};
        musePovActive_ = false;
        identity_ = {};
        writerActive_ = false;
        input_ = {};
        frameCounter_ = 0;
        inputFrameCounter_ = 0;
        ResetCollisionResponse();
        ResetRefocusVisibility();
        spdlog::info("M1_CAMERA writer=REVOKED");
    }

    void PlayerCameraBackend::PrimeResumeSeed(const Cinema::Core::CameraPose& pose) noexcept
    {
        if (!Cinema::Camera::ValidatePose(pose)) {
            resumeSeed_ = {};
            spdlog::warn("M1_CAMERA resumeSeed=REJECTED reason=INVALID_POSE");
            return;
        }
        resumeSeed_ = pose;
        const auto e = Cinema::Camera::EulerFromPose(pose);
        spdlog::info(
            "M1_CAMERA resumeSeed=PRIMED position=({:.2f},{:.2f},{:.2f}) yaw={:.4f} pitch={:.4f} fov={:.2f}",
            pose.position.x, pose.position.y, pose.position.z, e.yaw, e.pitch, pose.fovDegrees);
    }

    void PlayerCameraBackend::SetMusePovPose(const Cinema::Core::CameraPose& pose) noexcept
    {
        if (!writerActive_ || !IdentityCurrent() || !Cinema::Camera::ValidatePose(pose)) return;
        musePovPose_ = pose;
        musePovActive_ = true;
        if (attached_) ApplyState(attached_);
    }

    void PlayerCameraBackend::ClearMusePovPose() noexcept
    {
        musePovActive_ = false;
        musePovPose_ = {};
        if (writerActive_ && attached_ && Cinema::Camera::ValidatePose(committed_)) ApplyState(attached_);
    }

    void PlayerCameraBackend::SetFrameInput(const Cinema::Camera::CameraInputFrame& input, const Cinema::Camera::CameraTuning& tuning) noexcept
    {
        input_ = input;
        tuning_ = tuning;
    }

    bool PlayerCameraBackend::BuildSeed(RE::FreeCameraState* state, const Cinema::Camera::FocusSample& focus, Cinema::Core::CameraPose& seed) noexcept
    {
        if (!state || !focus.valid) return false;
        Cinema::Camera::EulerPose e{};
        e.position = { state->translation.x, state->translation.y, state->translation.z };
        e.yaw = state->rotation.y;
        e.pitch = state->rotation.x;
        e.roll = 0.0F;
        e.sceneEpoch = identity_.sceneEpoch;
        if (auto* camera = RE::PlayerCamera::GetSingleton()) e.fovDegrees = std::clamp(camera->worldFOV, 5.0F, 150.0F);
        e.valid = Cinema::Core::IsFinite(e.position) && Cinema::Core::IsFinite(e.yaw) && Cinema::Core::IsFinite(e.pitch);
        seed = Cinema::Camera::PoseFromEuler(e);

        const auto delta = Cinema::Core::Subtract(focus.position, seed.position);
        const float distance = Cinema::Core::Length(delta);
        if (!Cinema::Camera::ValidatePose(seed) || !Cinema::Core::IsFinite(distance) || distance < 32.0F || distance > 4096.0F) {
            // Actor-node-relative safe seed; never world-root/identity fallback.
            e.position = { focus.position.x, focus.position.y - 180.0F, focus.position.z + 18.0F };
            const auto look = Cinema::Core::Subtract(focus.position, e.position);
            e.yaw = std::atan2(look.x, look.y);
            e.pitch = -std::atan2(look.z, std::sqrt(look.x * look.x + look.y * look.y));
            e.valid = true;
            seed = Cinema::Camera::PoseFromEuler(e);
            spdlog::warn("M1_CAMERA seed=NODE_RELATIVE_SAFE nodeFallback=0");
        }
        return Cinema::Camera::ValidatePose(seed);
    }

    bool PlayerCameraBackend::EnsureMode(RE::FreeCameraState* state, const Cinema::Camera::FocusSample& focus) noexcept
    {
        if (requestedMode_ == Cinema::Camera::CameraModeKind::ExternalFree ||
            requestedMode_ == Cinema::Camera::CameraModeKind::FirstPerson) return false;
        if (modes_.Active() && appliedMode_ == requestedMode_) return true;

        bool usedResumeSeed = false;
        Cinema::Core::CameraPose seed{};
        if (Cinema::Camera::ValidatePose(resumeSeed_)) {
            const auto delta = Cinema::Core::Subtract(focus.position, resumeSeed_.position);
            const float distance = Cinema::Core::Length(delta);
            if (Cinema::Core::IsFinite(distance) && distance >= 32.0F && distance <= 4096.0F) {
                seed = resumeSeed_;
                usedResumeSeed = true;
            } else {
                spdlog::warn(
                    "M1_CAMERA resumeSeed=REJECTED reason=FOCUS_DISTANCE distance={:.2f}",
                    distance);
            }
            resumeSeed_ = {};
        }
        if (!usedResumeSeed) {
            seed = committed_;
            if (!Cinema::Camera::ValidatePose(seed) && !BuildSeed(state, focus, seed)) return false;
        }

        bool ok = false;
        if (requestedMode_ == Cinema::Camera::CameraModeKind::Orbit) ok = modes_.EnterOrbit(seed, focus);
        else if (requestedMode_ == Cinema::Camera::CameraModeKind::Drone) ok = modes_.EnterDrone(seed);
        else if (requestedMode_ == Cinema::Camera::CameraModeKind::AutoMotion) ok = modes_.EnterAutoMotion(seed, focus);
        if (!ok) return false;
        const bool familyChanged = IsOrbitFamily(appliedMode_) != IsOrbitFamily(requestedMode_);
        const bool modeChanged = appliedMode_ != requestedMode_;
        appliedMode_ = requestedMode_;
        if (familyChanged) {
            ResetCollisionResponse();
            ResetRefocusVisibility();
        } else if (modeChanged) {
            ResetRefocusVisibility();
            // Auto Motion limiter latches have no ownership in manual Orbit. Keep
            // the global rendered-collision smoother intact across the family
            // handoff, but retire stale Zoom/Move limiter contact state.
            autoMotionLimiterContact_.Reset();
            autoMoveLimiterContact_.Reset();
        }
        committed_ = modes_.CurrentPose();
        spdlog::info(
            "M1_CAMERA mode={} seedPreserved=1 focusNodeLive=1 seedSource={}",
            CameraModeName(appliedMode_),
            usedResumeSeed ? "POV_RETURN_SNAPSHOT" : "FREE_CAMERA_STATE");
        return true;
    }

    PlayerCameraBackend::CollisionProbeResult PlayerCameraBackend::ProbeCameraCollision(
        const Cinema::Core::Vec3& anchor,
        const Cinema::Core::CameraPose& candidate,
        bool participantAnchored,
        bool ignoreGlobalToggle,
        bool quiet) noexcept
    {
        CollisionProbeResult result{};
        if ((!ignoreGlobalToggle && !tuning_.cameraCollisionEnabled) || !Cinema::Core::IsFinite(anchor) ||
            !Cinema::Camera::ValidatePose(candidate)) {
            return result;
        }

        const auto delta = Cinema::Core::Subtract(candidate.position, anchor);
        const float totalDistance = Cinema::Core::Length(delta);
        result.safeDistance = totalDistance;
        result.hitDistance = totalDistance;
        if (!Cinema::Core::IsFinite(totalDistance) || totalDistance <= 0.001F) return result;

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        auto* bhkWorld = cell ? cell->GetbhkWorld() : nullptr;
        auto* world = bhkWorld ? bhkWorld->GetWorld1() : nullptr;
        if (!world) return result;

        const auto direction = Normalize(delta);
        const Cinema::Core::Vec3 worldUp{ 0.0F, 0.0F, 1.0F };
        auto right = Normalize(Cross(direction, worldUp));
        if (Cinema::Core::Length(right) < 0.0001F) right = { 1.0F, 0.0F, 0.0F };
        const auto up = Normalize(Cross(right, direction));
        const std::array<Cinema::Core::Vec3, 5> offsets{
            Cinema::Core::Vec3{},
            Cinema::Core::Scale(right, kCameraProbeRadius),
            Cinema::Core::Scale(right, -kCameraProbeRadius),
            Cinema::Core::Scale(up, kCameraProbeRadius),
            Cinema::Core::Scale(up, -kCameraProbeRadius)
        };

        const float participantIgnoreRadius = participantAnchored ? kParticipantIgnoreRadius : 0.0F;
        const float margin = std::clamp(tuning_.cameraCollisionClearance, 0.0F, totalDistance);
        RE::COL_LAYER nearestLayer = RE::COL_LAYER::kUnidentified;

        // C2's runtime-proven OCamera CastRay acquisition is intentionally kept.
        // C4 changes response semantics only: this function reports the nearest
        // safe distance and never mutates the logical camera pose.
        for (const auto& offset : offsets) {
            float travelled = participantAnchored ? std::min(4.0F, totalDistance * 0.25F) : 0.0F;
            for (std::size_t pass = 0; pass < 10 && travelled < totalDistance - 0.001F; ++pass) {
                const auto from = Cinema::Core::Add(
                    Cinema::Core::Add(anchor, Cinema::Core::Scale(direction, travelled)),
                    offset);
                const auto to = Cinema::Core::Add(candidate.position, offset);

                RE::hkpWorldRayCastInput input{};
                input.from = RE::hkVector4(
                    from.x * kLegacyHavokWorldScale,
                    from.y * kLegacyHavokWorldScale,
                    from.z * kLegacyHavokWorldScale,
                    1.0F);
                input.to = RE::hkVector4(
                    to.x * kLegacyHavokWorldScale,
                    to.y * kLegacyHavokWorldScale,
                    to.z * kLegacyHavokWorldScale,
                    1.0F);

                RE::hkpWorldRayCastOutput output{};
                output.Reset();
                world->CastRay(input, output);
                if (!output.HasHit()) break;

                const float remaining = totalDistance - travelled;
                const float hitDistance = travelled +
                    remaining * std::clamp(output.hitFraction, 0.0F, 1.0F);
                const auto layer = output.rootCollidable ?
                    output.rootCollidable->GetCollisionLayer() :
                    RE::COL_LAYER::kUnidentified;
                const auto hitNormal = HavokNormal(output.normal);
                const bool participantEnvelopeHit = participantAnchored &&
                    hitDistance <= participantIgnoreRadius;
                const bool actorHit = IsActorCollision(output.rootCollidable);
                const bool invalidLayer = !IsKnownCameraCollisionLayer(layer);

                // Surface Flow can start a follow-up ray almost tangent to the
                // surface it just contacted. A near-zero hit on that same plane
                // must not be treated as another inward collision; otherwise the
                // camera sticks despite having a valid tangent corridor.
                const bool tangentOrLeavingStartContact = !participantAnchored &&
                    Cinema::Core::Length(hitNormal) > 0.0001F &&
                    hitDistance <= std::max(6.0F, margin + 2.0F) &&
                    Dot(direction, hitNormal) >= -0.05F;

                if (participantEnvelopeHit || actorHit || invalidLayer ||
                    IsIgnoredCameraCollisionLayer(layer) || tangentOrLeavingStartContact) {
                    const float skipStep = std::max(6.0F, kCameraProbeRadius * 0.75F);
                    travelled = std::min(totalDistance, hitDistance + skipStep);
                    continue;
                }

                const float safeDistance = std::max(
                    participantIgnoreRadius,
                    hitDistance - margin);
                if (!result.hit || safeDistance < result.safeDistance) {
                    result.hit = true;
                    result.safeDistance = safeDistance;
                    result.hitDistance = hitDistance;
                    result.normal = hitNormal;
                    nearestLayer = layer;
                }
                break;
            }
        }

        result.layer = static_cast<std::int32_t>(nearestLayer);
        if (result.hit && !quiet && collisionHitCount_ < 12ULL) {
            spdlog::info(
                "M1_CAMERA_COLLISION_CAST hit=1 probe={} layer={} safe={:.2f} hit={:.2f} distance={:.2f} radius={:.1f} margin={:.1f}",
                participantAnchored ? "RADIAL" : "MOTION",
                result.layer,
                result.safeDistance,
                result.hitDistance,
                totalDistance,
                kCameraProbeRadius,
                margin);
        }
        return result;
    }

    PlayerCameraBackend::VisibilityProbeResult PlayerCameraBackend::ProbeFocusVisibility(
        const Cinema::Core::Vec3& cameraPosition,
        const Cinema::Core::Vec3& focusPoint,
        float apertureRadius,
        bool centerOnly) noexcept
    {
        VisibilityProbeResult result{};
        if (!Cinema::Core::IsFinite(cameraPosition) || !Cinema::Core::IsFinite(focusPoint)) return result;

        const auto delta = Cinema::Core::Subtract(focusPoint, cameraPosition);
        const float totalDistance = Cinema::Core::Length(delta);
        if (!Cinema::Core::IsFinite(totalDistance) || totalDistance <= 1.0F) return result;

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        auto* bhkWorld = cell ? cell->GetbhkWorld() : nullptr;
        auto* world = bhkWorld ? bhkWorld->GetWorld1() : nullptr;
        if (!world) return result;

        const auto direction = Normalize(delta);
        const Cinema::Core::Vec3 worldUp{ 0.0F, 0.0F, 1.0F };
        auto right = Normalize(Cross(direction, worldUp));
        if (Cinema::Core::Length(right) < 0.0001F) right = { 1.0F, 0.0F, 0.0F };
        const auto up = Normalize(Cross(right, direction));
        const float aperture = std::clamp(apertureRadius, 0.0F, 32.0F);
        const std::array<Cinema::Core::Vec3, 5> targetOffsets{
            Cinema::Core::Vec3{},
            Cinema::Core::Scale(right, aperture),
            Cinema::Core::Scale(right, -aperture),
            Cinema::Core::Scale(up, aperture),
            Cinema::Core::Scale(up, -aperture)
        };
        result.totalRays = centerOnly ? 1U : static_cast<std::uint8_t>(targetOffsets.size());
        result.nearestBlockerDistance = totalDistance;
        result.blockerLayer = static_cast<std::int32_t>(RE::COL_LAYER::kUnidentified);

        const std::size_t rayCount = centerOnly ? 1U : targetOffsets.size();
        for (std::size_t rayIndex = 0; rayIndex < rayCount; ++rayIndex) {
            const auto rayTarget = Cinema::Core::Add(focusPoint, targetOffsets[rayIndex]);
            const auto rayDelta = Cinema::Core::Subtract(rayTarget, cameraPosition);
            const float rayDistance = Cinema::Core::Length(rayDelta);
            if (!Cinema::Core::IsFinite(rayDistance) || rayDistance <= 1.0F) {
                ++result.clearRays;
                continue;
            }
            const auto rayDirection = Normalize(rayDelta);
            float travelled = 0.0F;
            bool blocked = false;
            for (std::size_t pass = 0; pass < 12 && travelled < rayDistance - 0.001F; ++pass) {
                const auto from = Cinema::Core::Add(cameraPosition, Cinema::Core::Scale(rayDirection, travelled));
                RE::hkpWorldRayCastInput input{};
                input.from = RE::hkVector4(
                    from.x * kLegacyHavokWorldScale,
                    from.y * kLegacyHavokWorldScale,
                    from.z * kLegacyHavokWorldScale,
                    1.0F);
                input.to = RE::hkVector4(
                    rayTarget.x * kLegacyHavokWorldScale,
                    rayTarget.y * kLegacyHavokWorldScale,
                    rayTarget.z * kLegacyHavokWorldScale,
                    1.0F);

                RE::hkpWorldRayCastOutput output{};
                output.Reset();
                world->CastRay(input, output);
                if (!output.HasHit()) break;

                const float remaining = rayDistance - travelled;
                const float hitDistance = travelled + remaining * std::clamp(output.hitFraction, 0.0F, 1.0F);
                const auto layer = output.rootCollidable ? output.rootCollidable->GetCollisionLayer() : RE::COL_LAYER::kUnidentified;
                const bool actorHit = IsActorCollision(output.rootCollidable);
                const bool targetActorEnvelope = actorHit && (rayDistance - hitDistance) <= kVisibilityTargetIgnoreRadius;
                const bool invalidLayer = !IsKnownCameraCollisionLayer(layer);

                // C12A-BF4: tangent/start contact is a Surface Flow motion exemption,
                // not a visibility exemption. If the rendered camera begins inside
                // geometry, the Re-Focus sensor must see that contact rather than
                // declaring the anchor visible through the containing surface.
                if (targetActorEnvelope || invalidLayer || IsIgnoredVisibilityLayer(layer)) {
                    travelled = std::min(rayDistance, hitDistance + 6.0F);
                    continue;
                }

                blocked = true;
                if (hitDistance < result.nearestBlockerDistance) {
                    result.nearestBlockerDistance = hitDistance;
                    result.blockerLayer = static_cast<std::int32_t>(layer);
                }
                break;
            }
            if (!blocked) ++result.clearRays;
        }
        return result;
    }

    PlayerCameraBackend::VisibilityProbeResult PlayerCameraBackend::ProbeCameraSphereClearance(
        const Cinema::Core::Vec3& anchor,
        const Cinema::Core::Vec3& cameraPosition) noexcept
    {
        VisibilityProbeResult result{};
        if (!Cinema::Core::IsFinite(anchor) || !Cinema::Core::IsFinite(cameraPosition)) return result;

        const auto delta = Cinema::Core::Subtract(cameraPosition, anchor);
        const float totalDistance = Cinema::Core::Length(delta);
        if (!Cinema::Core::IsFinite(totalDistance) || totalDistance <= 1.0F) return result;

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        auto* bhkWorld = cell ? cell->GetbhkWorld() : nullptr;
        auto* world = bhkWorld ? bhkWorld->GetWorld1() : nullptr;
        if (!world) return result;

        const auto direction = Normalize(delta);
        const Cinema::Core::Vec3 worldUp{ 0.0F, 0.0F, 1.0F };
        auto right = Normalize(Cross(direction, worldUp));
        if (Cinema::Core::Length(right) < 0.0001F) right = { 1.0F, 0.0F, 0.0F };
        const auto up = Normalize(Cross(right, direction));
        const std::array<Cinema::Core::Vec3, 5> cameraOffsets{
            Cinema::Core::Vec3{},
            Cinema::Core::Scale(right, kCameraProbeRadius),
            Cinema::Core::Scale(right, -kCameraProbeRadius),
            Cinema::Core::Scale(up, kCameraProbeRadius),
            Cinema::Core::Scale(up, -kCameraProbeRadius)
        };

        result.totalRays = static_cast<std::uint8_t>(cameraOffsets.size());
        result.nearestBlockerDistance = totalDistance;
        result.blockerLayer = static_cast<std::int32_t>(RE::COL_LAYER::kUnidentified);

        // OCamera P36D contract: probe the *camera sphere*, separately from
        // target-aperture LOS. Actor collision near the semantic anchor can be
        // skipped, but an actor/solid near the camera endpoint is not ignored.
        for (const auto& offset : cameraOffsets) {
            const auto rayTarget = Cinema::Core::Add(cameraPosition, offset);
            const auto rayDelta = Cinema::Core::Subtract(rayTarget, anchor);
            const float rayDistance = Cinema::Core::Length(rayDelta);
            if (!Cinema::Core::IsFinite(rayDistance) || rayDistance <= 1.0F) {
                ++result.clearRays;
                continue;
            }

            const auto rayDirection = Normalize(rayDelta);
            float travelled = std::min(4.0F, rayDistance * 0.25F);
            bool blocked = false;
            for (std::size_t pass = 0; pass < 12 && travelled < rayDistance - 0.001F; ++pass) {
                const auto from = Cinema::Core::Add(anchor, Cinema::Core::Scale(rayDirection, travelled));
                RE::hkpWorldRayCastInput input{};
                input.from = RE::hkVector4(
                    from.x * kLegacyHavokWorldScale,
                    from.y * kLegacyHavokWorldScale,
                    from.z * kLegacyHavokWorldScale,
                    1.0F);
                input.to = RE::hkVector4(
                    rayTarget.x * kLegacyHavokWorldScale,
                    rayTarget.y * kLegacyHavokWorldScale,
                    rayTarget.z * kLegacyHavokWorldScale,
                    1.0F);

                RE::hkpWorldRayCastOutput output{};
                output.Reset();
                world->CastRay(input, output);
                if (!output.HasHit()) break;

                const float remaining = rayDistance - travelled;
                const float hitDistance = travelled + remaining * std::clamp(output.hitFraction, 0.0F, 1.0F);
                const auto layer = output.rootCollidable ? output.rootCollidable->GetCollisionLayer() : RE::COL_LAYER::kUnidentified;
                const bool actorHit = IsActorCollision(output.rootCollidable);
                const bool anchorActorEnvelope = actorHit && hitDistance <= kVisibilityTargetIgnoreRadius;
                const bool invalidLayer = !IsKnownCameraCollisionLayer(layer);

                if (anchorActorEnvelope || invalidLayer || IsIgnoredVisibilityLayer(layer)) {
                    travelled = std::min(rayDistance, hitDistance + 6.0F);
                    continue;
                }

                blocked = true;
                if (hitDistance < result.nearestBlockerDistance) {
                    result.nearestBlockerDistance = hitDistance;
                    result.blockerLayer = static_cast<std::int32_t>(layer);
                }
                break;
            }
            if (!blocked) ++result.clearRays;
        }
        return result;
    }

    PlayerCameraBackend::VisibilityProbeResult PlayerCameraBackend::ProbeLocalCameraOccupancy(
        const Cinema::Core::Vec3& cameraPosition) noexcept
    {
        VisibilityProbeResult result{};
        if (!Cinema::Core::IsFinite(cameraPosition)) return result;

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        auto* bhkWorld = cell ? cell->GetbhkWorld() : nullptr;
        auto* world = bhkWorld ? bhkWorld->GetWorld1() : nullptr;
        if (!world) return result;

        constexpr std::array<Cinema::Core::Vec3, 6> kDirections{
            Cinema::Core::Vec3{ 1.0F, 0.0F, 0.0F },
            Cinema::Core::Vec3{ -1.0F, 0.0F, 0.0F },
            Cinema::Core::Vec3{ 0.0F, 1.0F, 0.0F },
            Cinema::Core::Vec3{ 0.0F, -1.0F, 0.0F },
            Cinema::Core::Vec3{ 0.0F, 0.0F, 1.0F },
            Cinema::Core::Vec3{ 0.0F, 0.0F, -1.0F }
        };
        const float radius = Cinema::Camera::RefocusClearancePolicy::kLocalOccupancyProbeRadius;
        result.totalRays = static_cast<std::uint8_t>(kDirections.size());
        result.nearestBlockerDistance = radius;
        result.blockerLayer = static_cast<std::int32_t>(RE::COL_LAYER::kUnidentified);

        // Endpoint-neighborhood test. BF4's anchor->camera corridor can remain
        // mathematically clear while the rendered camera center has already
        // crossed into a wall/floor/clutter volume. Probe six short spokes from
        // the outside of the local camera sphere back to the endpoint. Actors
        // are handled by the authoritative participant guard below.
        for (const auto& direction : kDirections) {
            const auto from = Cinema::Core::Add(cameraPosition, Cinema::Core::Scale(direction, radius));
            float travelled = 0.0F;
            bool blocked = false;
            for (std::size_t pass = 0; pass < 6 && travelled < radius - 0.001F; ++pass) {
                const auto rayFrom = Cinema::Core::Subtract(from, Cinema::Core::Scale(direction, travelled));
                RE::hkpWorldRayCastInput input{};
                input.from = RE::hkVector4(
                    rayFrom.x * kLegacyHavokWorldScale,
                    rayFrom.y * kLegacyHavokWorldScale,
                    rayFrom.z * kLegacyHavokWorldScale,
                    1.0F);
                input.to = RE::hkVector4(
                    cameraPosition.x * kLegacyHavokWorldScale,
                    cameraPosition.y * kLegacyHavokWorldScale,
                    cameraPosition.z * kLegacyHavokWorldScale,
                    1.0F);

                RE::hkpWorldRayCastOutput output{};
                output.Reset();
                world->CastRay(input, output);
                if (!output.HasHit()) break;

                const float remaining = radius - travelled;
                const float hitFromOuter = travelled + remaining * std::clamp(output.hitFraction, 0.0F, 1.0F);
                const auto layer = output.rootCollidable ? output.rootCollidable->GetCollisionLayer() : RE::COL_LAYER::kUnidentified;
                const bool actorHit = IsActorCollision(output.rootCollidable);
                const bool invalidLayer = !IsKnownCameraCollisionLayer(layer);
                if (actorHit || invalidLayer || IsIgnoredVisibilityLayer(layer)) {
                    travelled = std::min(radius, hitFromOuter + 2.0F);
                    continue;
                }

                blocked = true;
                const float cameraDistance = std::max(0.0F, radius - hitFromOuter);
                if (cameraDistance < result.nearestBlockerDistance) {
                    result.nearestBlockerDistance = cameraDistance;
                    result.blockerLayer = static_cast<std::int32_t>(layer);
                }
                break;
            }
            if (!blocked) ++result.clearRays;
        }
        return result;
    }

    PlayerCameraBackend::ParticipantClearanceResult PlayerCameraBackend::ProbeParticipantClearance(
        const Cinema::Core::Vec3& cameraPosition,
        const Cinema::Camera::FocusSample& focus) noexcept
    {
        ParticipantClearanceResult result{};
        if (!Cinema::Core::IsFinite(cameraPosition) || !focus.valid) return result;

        const auto focusCenter = focus.splitValid && Cinema::Core::IsFinite(focus.rootCenter) ?
            focus.rootCenter : focus.position;
        const auto authoritative = Cinema::Focus::FocusResolver::GetSingleton().ParticipantActors();

        auto evaluateActor = [&](RE::Actor* actor, bool authoritativeSource) noexcept -> bool {
            if (!actor) return false;
            auto* root = actor->Get3D();
            if (!root || !std::isfinite(root->worldBound.radius)) return false;

            const auto center = root->worldBound.center;
            const Cinema::Core::Vec3 actorCenter{ center.x, center.y, center.z };
            if (!Cinema::Core::IsFinite(actorCenter)) return false;

            const float boundRadius = std::clamp(
                root->worldBound.radius,
                Cinema::Camera::RefocusClearancePolicy::kParticipantMinBroadRadius,
                Cinema::Camera::RefocusClearancePolicy::kParticipantMaxBroadRadius);
            if (!authoritativeSource) {
                const float focusDistance = Cinema::Core::Length(Cinema::Core::Subtract(actorCenter, focusCenter));
                const float focusScope = std::max(
                    Cinema::Camera::RefocusClearancePolicy::kParticipantFocusScopeRadius,
                    boundRadius * 2.0F);
                if (!Cinema::Core::IsFinite(focusDistance) || focusDistance > focusScope) return false;
            }

            const float broadDistance = Cinema::Core::Length(Cinema::Core::Subtract(cameraPosition, actorCenter));
            if (!Cinema::Core::IsFinite(broadDistance) ||
                !Cinema::Camera::RefocusClearancePolicy::ParticipantBroadPhaseCandidate(
                    broadDistance, boundRadius)) {
                return false;
            }

            // BF6 narrow phase: OCamera P32A2.5's participant-cluster contract is
            // a framing/corridor rejection, not a whole-worldBound exclusion
            // sphere. Confirm actual camera/body overlap against local body
            // volumes so cinematic close-ups inside a large outfit/actor bound
            // remain legal until the camera sphere approaches real body space.
            Cinema::Core::Vec3 head{}, spine{}, pelvis{};
            const bool haveHead = TryActorNode(actor, "NPC Head [Head]", head) ||
                TryActorNode(actor, "NPC Neck [Neck]", head);
            const bool haveSpine = TryActorNode(actor, "NPC Spine2 [Spn2]", spine) ||
                TryActorNode(actor, "NPC Spine1 [Spn1]", spine);
            const bool havePelvis = TryActorNode(actor, "NPC Pelvis [Pelv]", pelvis);

            const auto actorPos = actor->GetPosition();
            const Cinema::Core::Vec3 lowerRoot{ actorPos.x, actorPos.y, actorPos.z + 30.0F };
            bool hadNarrowGeometry = false;
            float bestIntrudedDistance = 1.0e9F;
            float bestIntrudedRequired = 0.0F;

            auto testDistance = [&](float distance, float regionRadius) noexcept {
                if (!Cinema::Core::IsFinite(distance)) return false;
                hadNarrowGeometry = true;
                const float required = Cinema::Camera::RefocusClearancePolicy::ParticipantRegionRequiredDistance(
                    regionRadius);
                const bool regionIntruded =
                    Cinema::Camera::RefocusClearancePolicy::ParticipantRegionIntruded(distance, regionRadius);
                if (regionIntruded && distance < bestIntrudedDistance) {
                    bestIntrudedDistance = distance;
                    bestIntrudedRequired = required;
                }
                return regionIntruded;
            };

            bool intruded = false;
            if (haveHead) {
                intruded = intruded || testDistance(
                    Cinema::Core::Length(Cinema::Core::Subtract(cameraPosition, head)),
                    Cinema::Camera::RefocusClearancePolicy::kHeadRegionRadius);
            }
            if (haveHead && haveSpine) {
                intruded = intruded || testDistance(
                    PointSegmentDistance(cameraPosition, head, spine),
                    Cinema::Camera::RefocusClearancePolicy::kUpperTorsoRegionRadius);
            }
            if (haveSpine) {
                intruded = intruded || testDistance(
                    Cinema::Core::Length(Cinema::Core::Subtract(cameraPosition, spine)),
                    Cinema::Camera::RefocusClearancePolicy::kUpperTorsoRegionRadius);
            }
            if (haveSpine && havePelvis) {
                intruded = intruded || testDistance(
                    PointSegmentDistance(cameraPosition, spine, pelvis),
                    Cinema::Camera::RefocusClearancePolicy::kLowerTorsoRegionRadius);
            }
            if (havePelvis) {
                intruded = intruded || testDistance(
                    Cinema::Core::Length(Cinema::Core::Subtract(cameraPosition, pelvis)),
                    Cinema::Camera::RefocusClearancePolicy::kLowerTorsoRegionRadius);
                if (Cinema::Core::IsFinite(lowerRoot)) {
                    intruded = intruded || testDistance(
                        PointSegmentDistance(cameraPosition, pelvis, lowerRoot),
                        Cinema::Camera::RefocusClearancePolicy::kLowerBodyRegionRadius);
                }
            }

            // Non-humanoid/custom skeleton fallback: keep a bounded local body
            // sphere instead of falling back to the giant worldBound that caused
            // BF5's false-positive Player close-ups.
            if (!hadNarrowGeometry) {
                intruded = testDistance(
                    broadDistance,
                    Cinema::Camera::RefocusClearancePolicy::kFallbackBodyRegionRadius);
            }

            if (!intruded) return false;
            result.intruded = true;
            result.authoritative = authoritativeSource;
            result.actorFormId = actor->GetFormID();
            result.cameraDistance = bestIntrudedDistance;
            result.requiredDistance = bestIntrudedRequired;
            return true;
        };

        // Player/current target/provider scene actors are authoritative and are
        // evaluated first. Broad phase may use the full actor bound, but only the
        // BF6 narrow phase above is allowed to declare participant intrusion.
        for (std::uint32_t i = 0; i < authoritative.count; ++i) {
            if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(authoritative.formIds[i]);
                evaluateActor(actor, true)) {
                return result;
            }
        }

        // ProcessLists remains a secondary environmental guard for nearby actors
        // that are not part of the active provider/focus set.
        auto* processes = RE::ProcessLists::GetSingleton();
        if (!processes) return result;
        auto authoritativeContains = [&](std::uint32_t formId) noexcept {
            for (std::uint32_t i = 0; i < authoritative.count; ++i) {
                if (authoritative.formIds[i] == formId) return true;
            }
            return false;
        };

        std::uint32_t inspected = 0U;
        processes->ForAllActors([&](RE::Actor* actor) {
            if (!actor || ++inspected > 256U) return inspected > 256U ?
                RE::BSContainer::ForEachResult::kStop : RE::BSContainer::ForEachResult::kContinue;
            if (authoritativeContains(actor->GetFormID())) return RE::BSContainer::ForEachResult::kContinue;
            return evaluateActor(actor, false) ?
                RE::BSContainer::ForEachResult::kStop : RE::BSContainer::ForEachResult::kContinue;
        });
        return result;
    }

    PlayerCameraBackend::VisibilitySearchResult PlayerCameraBackend::FindRefocusVisibilityCorridor(
        const Cinema::Camera::FocusSample& focus,
        const Cinema::Core::CameraPose& candidate,
        std::uint8_t tier) noexcept
    {
        VisibilitySearchResult best{};
        if (!Cinema::Camera::ValidatePose(candidate) || !focus.valid) return best;
        const auto anchor = modes_.CollisionAnchor();
        const auto focusPoint = modes_.SmoothedFocus();
        if (!Cinema::Core::IsFinite(anchor) || !Cinema::Core::IsFinite(focusPoint)) return best;

        const auto look = Cinema::Core::Subtract(anchor, candidate.position);
        const float currentRadius = Cinema::Core::Length(look);
        const float radius = Cinema::Core::IsFinite(refocusVisibilitySearchRadius_) && refocusVisibilitySearchRadius_ > 0.0F ?
            refocusVisibilitySearchRadius_ : currentRadius;
        if (!Cinema::Core::IsFinite(radius) ||
            !Cinema::Camera::RefocusVisibilityPolicy::RecoveryRadiusAllowed(radius)) {
            return best;
        }
        const auto currentForward = Normalize(look);
        const float currentYaw = std::atan2(currentForward.x, currentForward.y);
        const float currentPitch = -std::asin(std::clamp(currentForward.z, -1.0F, 1.0F));
        const auto candidates = Cinema::Camera::RefocusVisibilityPolicy::BuildCandidates(
            refocusVisibilityPreferredYawSign_, tier);
        const float aperture = std::clamp(autoMotion_.refocus.visibilityApertureRadius, 2.0F, 32.0F);

        for (const auto& option : candidates) {
            const float yaw = std::remainder(currentYaw + option.yawDeltaRadians, 6.2831853071795864769F);
            const float pitch = std::clamp(currentPitch + option.pitchDeltaRadians, -1.30F, 1.30F);
            const float cp = std::cos(pitch);
            const Cinema::Core::Vec3 forward{ std::sin(yaw) * cp, std::cos(yaw) * cp, -std::sin(pitch) };
            const auto position = Cinema::Core::Subtract(anchor, Cinema::Core::Scale(forward, radius));
            if (!Cinema::Core::IsFinite(position)) continue;

            // Cheap center-LOS reject first.
            const auto coarse = ProbeFocusVisibility(position, focusPoint, 0.0F, true);
            if (coarse.clearRays == 0U) continue;

            // Smooth recovery requires a direct safe chord while Camera Collision
            // may be disabled globally. If no direct chord exists, BF1 does not
            // pretend it can smoothly tunnel through geometry; bounded retries
            // eventually escalate to the validated near-anchor teleport fallback.
            auto testPose = candidate;
            testPose.position = position;
            const auto travel = ProbeCameraCollision(candidate.position, testPose, false, true, true);
            if (travel.hit) continue;

            const auto full = ProbeFocusVisibility(position, focusPoint, aperture, false);
            if (Cinema::Camera::RefocusVisibilityPolicy::Classify(full.clearRays, full.totalRays) !=
                Cinema::Camera::RefocusVisibilityPolicy::VisibilityClass::Clear) {
                continue;
            }

            const auto clearance = ProbeCameraSphereClearance(focusPoint, position);
            if (!Cinema::Camera::RefocusClearancePolicy::SmoothCandidateAccepted(
                    clearance.clearRays, clearance.totalRays)) {
                continue;
            }
            const auto participant = ProbeParticipantClearance(position, focus);
            if (participant.intruded) continue;
            const auto local = ProbeLocalCameraOccupancy(position);
            if (local.totalRays == 0U || local.clearRays != local.totalRays) continue;

            const float score = Cinema::Camera::RefocusVisibilityPolicy::CandidateScore(
                option.yawDeltaRadians, option.pitchDeltaRadians, refocusVisibilityPreferredYawSign_);
            if (!best.found || score < best.score) {
                best.found = true;
                best.position = position;
                best.yaw = yaw;
                best.pitch = pitch;
                best.score = score;
                best.radius = radius;
                best.clearRays = full.clearRays;
                best.clearanceRays = clearance.clearRays;
                best.localClearRays = local.clearRays;
                best.tier = tier;
                best.kind = RefocusRecoveryKind::Smooth;
                best.finalValidated = true;
            }
        }
        return best;
    }

    bool PlayerCameraBackend::ValidateRefocusRecoveryPose(
        const Cinema::Core::Vec3& anchor,
        const Cinema::Core::Vec3& focusPoint,
        const Cinema::Camera::FocusSample& focus,
        const Cinema::Core::CameraPose& sourcePose,
        VisibilitySearchResult& result,
        bool allowRadialFit) noexcept
    {
        if (!result.found || !Cinema::Core::IsFinite(anchor) || !Cinema::Core::IsFinite(focusPoint) ||
            !Cinema::Camera::ValidatePose(sourcePose) || !Cinema::Core::IsFinite(result.position)) {
            return false;
        }

        auto testPose = sourcePose;
        testPose.position = result.position;
        const float requestedRadius = Cinema::Core::Length(Cinema::Core::Subtract(result.position, anchor));
        if (!Cinema::Core::IsFinite(requestedRadius) || requestedRadius <= 1.0F) return false;

        const auto radial = ProbeCameraCollision(anchor, testPose, true, true, true);
        if (radial.hit) {
            const float framingFloor = Cinema::Camera::RefocusClearancePolicy::RecoveryFramingFloor(requestedRadius);
            if (!allowRadialFit ||
                radial.safeDistance < Cinema::Camera::RefocusVisibilityPolicy::kRecoveryMinRadius ||
                radial.safeDistance < framingFloor) {
                return false;
            }

            // OCamera P36D environment-fit salvage: do not reject a useful angle
            // only because its requested shell intersects geometry. Fit inward to
            // the proven camera-sphere safe radial distance, then validate the
            // *fitted final pose* again before it can own the camera.
            const auto outward = Normalize(Cinema::Core::Subtract(result.position, anchor));
            if (Cinema::Core::Length(outward) <= 0.0001F) return false;
            result.position = Cinema::Core::Add(anchor, Cinema::Core::Scale(outward, radial.safeDistance));
            result.radius = radial.safeDistance;
            result.radialFitted = true;
            testPose.position = result.position;
        } else {
            result.radius = requestedRadius;
        }

        const auto center = ProbeFocusVisibility(result.position, focusPoint, 0.0F, true);
        const bool centerClear = center.clearRays > 0U;
        const float aperture = std::clamp(autoMotion_.refocus.visibilityApertureRadius, 2.0F, 32.0F);
        const auto full = ProbeFocusVisibility(result.position, focusPoint, aperture, false);
        if (!Cinema::Camera::RefocusEnvironmentPlanner::EmergencyVisibilityAccepted(
                centerClear, full.clearRays, full.totalRays)) {
            return false;
        }

        const auto clearance = ProbeCameraSphereClearance(focusPoint, result.position);
        if (!Cinema::Camera::RefocusClearancePolicy::EmergencyCandidateAccepted(
                clearance.clearRays, clearance.totalRays)) {
            return false;
        }

        const auto participant = ProbeParticipantClearance(result.position, focus);
        if (participant.intruded) return false;
        const auto local = ProbeLocalCameraOccupancy(result.position);
        if (local.totalRays == 0U || local.clearRays != local.totalRays) return false;

        const auto look = Cinema::Core::Subtract(anchor, result.position);
        const float distance = Cinema::Core::Length(look);
        if (!Cinema::Core::IsFinite(distance) || distance <= 1.0F) return false;
        const auto forward = Normalize(look);
        result.yaw = std::atan2(forward.x, forward.y);
        result.pitch = -std::asin(std::clamp(forward.z, -1.0F, 1.0F));
        result.clearRays = full.clearRays;
        result.clearanceRays = clearance.clearRays;
        result.localClearRays = local.clearRays;
        result.radius = distance;
        result.finalValidated = true;
        return true;
    }

    PlayerCameraBackend::VisibilitySearchResult PlayerCameraBackend::FindRefocusEmergencyPose(
        const Cinema::Camera::FocusSample& focus,
        const Cinema::Core::CameraPose& candidate) noexcept
    {
        VisibilitySearchResult best{};
        if (!Cinema::Camera::ValidatePose(candidate) || !focus.valid) return best;
        const auto focusPoint = modes_.SmoothedFocus();
        // Hard recovery owns semantic framing, not the currently panned Orbit
        // pivot. Emergency commit retires Pan/Auto Pan, so planning around the
        // actor/node focus guarantees that the validated pose is the pose that
        // will actually be committed after rebase.
        const auto anchor = focusPoint;
        if (!Cinema::Core::IsFinite(anchor)) return best;

        const auto currentLook = Cinema::Core::Subtract(anchor, candidate.position);
        const float currentDistance = Cinema::Core::Length(currentLook);
        if (!Cinema::Core::IsFinite(currentDistance) || currentDistance <= 1.0F) return best;
        const auto currentForward = Normalize(currentLook);
        const float currentYaw = std::atan2(currentForward.x, currentForward.y);
        const float currentPitch = -std::asin(std::clamp(currentForward.z, -1.0F, 1.0F));

        bool lastGoodUsable = false;
        float referenceYaw = currentYaw;
        float referencePitch = currentPitch;
        float referenceRadius = 220.0F;
        if (refocusVisibilityLastGoodValid_ &&
            Cinema::Core::IsFinite(refocusVisibilityLastGoodPosition_) &&
            Cinema::Core::IsFinite(refocusVisibilityLastGoodFocus_)) {
            const float focusDrift = Cinema::Core::Length(
                Cinema::Core::Subtract(focusPoint, refocusVisibilityLastGoodFocus_));
            lastGoodUsable = Cinema::Camera::RefocusEnvironmentPlanner::LastGoodFocusDriftAllowed(focusDrift);
            if (lastGoodUsable) {
                referenceYaw = refocusVisibilityLastGoodYaw_;
                referencePitch = refocusVisibilityLastGoodPitch_;
                referenceRadius = Cinema::Core::Length(
                    Cinema::Core::Subtract(anchor, refocusVisibilityLastGoodPosition_));
                if (!Cinema::Core::IsFinite(referenceRadius) || referenceRadius < 72.0F || referenceRadius > 1200.0F) {
                    referenceRadius = 220.0F;
                }
            }
        }

        auto consider = [&](VisibilitySearchResult option, float requestedRadius, bool lastKnownGood) {
            option.found = true;
            if (!ValidateRefocusRecoveryPose(anchor, focusPoint, focus, candidate, option, true)) return;

            const float yawDelta = std::remainder(option.yaw - referenceYaw,
                Cinema::Camera::RefocusEnvironmentPlanner::kTwoPi);
            const float pitchDelta = option.pitch - referencePitch;
            const float fitDelta = std::max(0.0F, requestedRadius - option.radius);
            option.score = Cinema::Camera::RefocusEnvironmentPlanner::CandidateScore(
                yawDelta, pitchDelta, option.radius, referenceRadius,
                option.clearRays, fitDelta, refocusVisibilityPreferredYawSign_, lastKnownGood);
            option.emergency = true;

            if (!best.found || option.score < best.score) best = option;
        };

        // First reuse the last camera pose that was both visible and radial-safe.
        // This mirrors OCamera's shot-memory behavior and is deliberately tried
        // before a wide environment search.
        if (lastGoodUsable) {
            VisibilitySearchResult remembered{};
            remembered.position = refocusVisibilityLastGoodPosition_;
            remembered.kind = RefocusRecoveryKind::LastKnownGood;
            remembered.tier = 0U;
            consider(remembered, referenceRadius, true);
            // A still-valid remembered shot is already the least disruptive
            // recovery. Four or five clear aperture rays are enough to avoid a
            // broad emergency scan on the game thread.
            if (best.found && best.clearRays >= 4U) return best;
        }

        auto makeEnvironmentCandidate = [&](float yaw, float pitch, float radius,
                                            RefocusRecoveryKind kind, std::uint8_t tier) {
            const float cp = std::cos(pitch);
            const Cinema::Core::Vec3 forward{
                std::sin(yaw) * cp,
                std::cos(yaw) * cp,
                -std::sin(pitch)
            };
            VisibilitySearchResult option{};
            option.position = Cinema::Core::Subtract(anchor, Cinema::Core::Scale(forward, radius));
            option.yaw = yaw;
            option.pitch = pitch;
            option.radius = radius;
            option.tier = tier;
            option.kind = kind;
            consider(option, radius, false);
        };

        // OCamera P36D salvage, stage 1: nearby environment-angle fallback.
        // Keep the planner bounded: 9 yaw offsets x 4 pitch bands x 3 shells.
        // A perfect nearby result ends the search before alternate hemispheres.
        constexpr std::size_t kNearbyYawCount =
            Cinema::Camera::RefocusEnvironmentPlanner::kNearbyYawCount;
        for (const float radius : Cinema::Camera::RefocusEnvironmentPlanner::kLocalRecoveryRadiiUnits) {
            for (const float pitch : Cinema::Camera::RefocusEnvironmentPlanner::kLocalRecoveryPitchBandsRadians) {
                for (std::size_t index = 0; index < kNearbyYawCount; ++index) {
                    const float yawOffset = Cinema::Camera::RefocusEnvironmentPlanner::kEnvironmentYawOffsetsRadians[index];
                    const float yaw = Cinema::Camera::RefocusEnvironmentPlanner::NormalizeAngle(referenceYaw + yawOffset);
                    makeEnvironmentCandidate(yaw, pitch, radius, RefocusRecoveryKind::EnvironmentAngle, 0U);
                    if (best.found && best.clearRays == 5U && !best.radialFitted) return best;
                }
            }
        }
        if (best.found && best.clearRays == 5U && !best.radialFitted) return best;

        // OCamera also proved useful wide environment distances around 420..520
        // units. Probe those only on two conservative pitch bands so BF3 keeps
        // the hard-rescue budget bounded instead of multiplying a full 3D grid.
        constexpr std::array<float, 2> kWidePitch{
            0.0F, 24.0F * Cinema::Camera::RefocusEnvironmentPlanner::kDegToRad
        };
        for (const float radius : Cinema::Camera::RefocusEnvironmentPlanner::kWideRecoveryRadiiUnits) {
            for (const float pitch : kWidePitch) {
                for (std::size_t index = 0; index < kNearbyYawCount; ++index) {
                    const float yawOffset = Cinema::Camera::RefocusEnvironmentPlanner::kEnvironmentYawOffsetsRadians[index];
                    const float yaw = Cinema::Camera::RefocusEnvironmentPlanner::NormalizeAngle(referenceYaw + yawOffset);
                    makeEnvironmentCandidate(yaw, pitch, radius, RefocusRecoveryKind::EnvironmentAngle, 0U);
                    if (best.found && best.clearRays == 5U && !best.radialFitted) return best;
                }
            }
        }

        // Stage 2: alternate hemisphere. Pitch remains absolute anchor-space,
        // never relative to the possibly corrupt current camera pitch.
        for (const float radius : Cinema::Camera::RefocusEnvironmentPlanner::kLocalRecoveryRadiiUnits) {
            for (const float pitch : Cinema::Camera::RefocusEnvironmentPlanner::kHardRecoveryPitchBandsRadians) {
                for (std::size_t index = kNearbyYawCount;
                     index < Cinema::Camera::RefocusEnvironmentPlanner::kEnvironmentYawOffsetsRadians.size(); ++index) {
                    const float yawOffset = Cinema::Camera::RefocusEnvironmentPlanner::kEnvironmentYawOffsetsRadians[index];
                    const float yaw = Cinema::Camera::RefocusEnvironmentPlanner::NormalizeAngle(referenceYaw + yawOffset);
                    makeEnvironmentCandidate(yaw, pitch, radius, RefocusRecoveryKind::AlternateHemisphere, 1U);
                    if (best.found && best.clearRays == 5U && !best.radialFitted) return best;
                }
            }
        }
        if (best.found && best.clearRays == 5U && !best.radialFitted) return best;

        // Stage 3: fixed world-space grid. This is the hard-rescue lane that
        // breaks all dependence on a stale/corrupt source orientation and uses
        // closer shells first for under-floor/outside-world failures.
        constexpr std::array<float, 8> kAbsoluteYaw{
            0.0F,
            45.0F * Cinema::Camera::RefocusEnvironmentPlanner::kDegToRad,
            90.0F * Cinema::Camera::RefocusEnvironmentPlanner::kDegToRad,
            135.0F * Cinema::Camera::RefocusEnvironmentPlanner::kDegToRad,
            Cinema::Camera::RefocusEnvironmentPlanner::kPi,
            -135.0F * Cinema::Camera::RefocusEnvironmentPlanner::kDegToRad,
            -90.0F * Cinema::Camera::RefocusEnvironmentPlanner::kDegToRad,
            -45.0F * Cinema::Camera::RefocusEnvironmentPlanner::kDegToRad
        };
        for (const float radius : Cinema::Camera::RefocusEnvironmentPlanner::kHardRecoveryRadiiUnits) {
            for (const float pitch : Cinema::Camera::RefocusEnvironmentPlanner::kHardRecoveryPitchBandsRadians) {
                for (const float yaw : kAbsoluteYaw) {
                    makeEnvironmentCandidate(yaw, pitch, radius, RefocusRecoveryKind::AbsoluteGrid, 2U);
                    if (best.found && best.clearRays == 5U && !best.radialFitted) return best;
                }
            }
        }
        return best;
    }

    void PlayerCameraBackend::ResetRefocusVisibility() noexcept
    {
        refocusVisibilityState_ = RefocusVisibilityState::Visible;
        refocusVisibilitySampleAccumulator_ = 0.0F;
        refocusVisibilityOccludedSeconds_ = 0.0F;
        refocusVisibilityClearSeconds_ = 0.0F;
        refocusVisibilitySourceClearSeconds_ = 0.0F;
        refocusVisibilitySearchCooldown_ = 0.0F;
        refocusVisibilityFallbackCooldown_ = 0.0F;
        refocusVisibilityLockLostSeconds_ = 0.0F;
        refocusVisibilityUserIdleSeconds_ = 0.0F;
        refocusVisibilityUserOverride_ = false;
        refocusVisibilityRecoveryTransactionSeconds_ = 0.0F;
        refocusVisibilityPostCommitGraceSeconds_ = 0.0F;
        refocusVisibilityRecoveryTransactionId_ = 0ULL;
        refocusVisibilityRecoveryCommitCount_ = 0ULL;
        refocusVisibilityRecoveryRollbackCount_ = 0ULL;
        refocusVisibilityClearRatio_ = 1.0F;
        refocusVisibilityPreferredYawSign_ = 0;
        refocusVisibilitySearchTier_ = 0U;
        refocusVisibilityNoCorridorStreak_ = 0U;
        refocusVisibilitySearchRadius_ = 0.0F;
        refocusVisibilitySearchCount_ = 0ULL;
        refocusVisibilityFallbackCount_ = 0ULL;
        refocusVisibilityExhaustedCount_ = 0ULL;
        refocusVisibilityLastGoodPosition_ = {};
        refocusVisibilityLastGoodFocus_ = {};
        refocusVisibilityLastGoodYaw_ = 0.0F;
        refocusVisibilityLastGoodPitch_ = 0.0F;
        refocusVisibilityLastGoodValid_ = false;
        refocusVisibilityLastGoodCaptureCount_ = 0ULL;
        modes_.SetRefocusVisibilityAutoMotionHold(false);
        modes_.SetRefocusVisibilityUserOverride(false);
        modes_.ReleaseRefocusVisibilityTarget();
    }

    void PlayerCameraBackend::UpdateRefocusVisibility(
        float dt,
        const Cinema::Camera::FocusSample& focus,
        Cinema::Core::CameraPose& candidate,
        bool manualInputActive) noexcept
    {
        const auto& config = autoMotion_.refocus;
        if (!modes_.AutoMotionExecutionActive() ||
            !config.enabled || !config.visibilityEnabled ||
            !Cinema::Camera::ValidatePose(candidate) || !focus.valid) {
            if (refocusVisibilityState_ != RefocusVisibilityState::Visible ||
                std::abs(modes_.RefocusVisibilityYawCorrection()) > 0.0005F ||
                std::abs(modes_.RefocusVisibilityPitchCorrection()) > 0.0005F) {
                modes_.ReleaseRefocusVisibilityTarget();
            }
            modes_.SetRefocusVisibilityAutoMotionHold(false);
            refocusVisibilityState_ = RefocusVisibilityState::Visible;
            refocusVisibilitySampleAccumulator_ = 0.0F;
            refocusVisibilityOccludedSeconds_ = 0.0F;
            refocusVisibilityClearSeconds_ = 0.0F;
            refocusVisibilitySourceClearSeconds_ = 0.0F;
            refocusVisibilitySearchCooldown_ = 0.0F;
            refocusVisibilityFallbackCooldown_ = 0.0F;
            refocusVisibilityLockLostSeconds_ = 0.0F;
            refocusVisibilityUserIdleSeconds_ = 0.0F;
            refocusVisibilityUserOverride_ = false;
            refocusVisibilityRecoveryTransactionSeconds_ = 0.0F;
            refocusVisibilityPostCommitGraceSeconds_ = 0.0F;
            refocusVisibilityClearRatio_ = 1.0F;
            refocusVisibilityNoCorridorStreak_ = 0U;
            refocusVisibilitySearchRadius_ = 0.0F;
            refocusVisibilityExhaustedCount_ = 0ULL;
            modes_.SetRefocusVisibilityUserOverride(false);
            return;
        }

        const float frame = std::clamp(dt, 0.0F, 0.1F);
        refocusVisibilityFallbackCooldown_ = std::max(0.0F, refocusVisibilityFallbackCooldown_ - frame);

        // C12A-BF2: manual camera input has temporary recovery authority. It may
        // steer out of an obstruction, but visibility SEARCH/teleport must not
        // fight the user. Automatic spatial channels stay frozen only when the
        // visibility supervisor already owns recovery; evaluation resumes after
        // a short idle hysteresis window.
        if (manualInputActive) {
            refocusVisibilityUserIdleSeconds_ = 0.0F;
            if (!refocusVisibilityUserOverride_) {
                refocusVisibilityUserOverride_ = true;
                spdlog::info(
                    "M1_AUTOMOTION_REFOCUS_VIS state=USER_OVERRIDE action=ENTER recovery={} autoSpatial={} recoveryDecision=DEFERRED",
                    static_cast<unsigned>(refocusVisibilityState_),
                    refocusVisibilityState_ == RefocusVisibilityState::Visible ||
                        refocusVisibilityState_ == RefocusVisibilityState::OccludedPending ? "UNCHANGED" : "FROZEN");
            }
            modes_.SetRefocusVisibilityUserOverride(true);
            if (refocusVisibilityState_ != RefocusVisibilityState::Visible &&
                refocusVisibilityState_ != RefocusVisibilityState::OccludedPending) {
                modes_.SetRefocusVisibilityAutoMotionHold(true);
            }

            // OCamera P32A1 manual override semantics: user input cancels an
            // in-flight automatic recovery target instead of pausing it and
            // resuming a stale shot later. Keep SEARCH ownership frozen while
            // the user moves; after idle, evaluate the user's new pose first.
            if (refocusVisibilityState_ == RefocusVisibilityState::Recovering) {
                modes_.ClearRefocusVisibilityImmediate();
                ++refocusVisibilityRecoveryRollbackCount_;
                refocusVisibilityState_ = RefocusVisibilityState::Searching;
                refocusVisibilityRecoveryTransactionSeconds_ = 0.0F;
                refocusVisibilitySearchCooldown_ = 0.0F;
                spdlog::info(
                    "M1_AUTOMOTION_REFOCUS_VIS state=TRANSACTION action=CANCEL_USER transaction={} rollbacks={} recoveryDecision=USER_OWNS_CAMERA",
                    refocusVisibilityRecoveryTransactionId_, refocusVisibilityRecoveryRollbackCount_);
            }

            // User motion invalidates a stale smooth-search shell; recapture it
            // from the post-override pose when recovery resumes.
            if (refocusVisibilityState_ == RefocusVisibilityState::Searching) {
                refocusVisibilitySearchRadius_ = 0.0F;
                refocusVisibilityNoCorridorStreak_ = 0U;
                refocusVisibilitySearchTier_ = 0U;
            }
            refocusVisibilityOccludedSeconds_ = 0.0F;
            refocusVisibilitySampleAccumulator_ = 0.0F;
            return;
        }

        if (refocusVisibilityUserOverride_) {
            refocusVisibilityUserIdleSeconds_ += frame;
            modes_.SetRefocusVisibilityUserOverride(true);
            if (!Cinema::Camera::RefocusVisibilityPolicy::UserOverrideIdleReady(refocusVisibilityUserIdleSeconds_)) {
                if (refocusVisibilityState_ != RefocusVisibilityState::Visible &&
                    refocusVisibilityState_ != RefocusVisibilityState::OccludedPending) {
                    modes_.SetRefocusVisibilityAutoMotionHold(true);
                }
                return;
            }
            refocusVisibilityUserOverride_ = false;
            refocusVisibilityUserIdleSeconds_ = 0.0F;
            modes_.SetRefocusVisibilityUserOverride(false);
            if (refocusVisibilityState_ == RefocusVisibilityState::Visible ||
                refocusVisibilityState_ == RefocusVisibilityState::OccludedPending) {
                modes_.SetRefocusVisibilityAutoMotionHold(false);
            }
            refocusVisibilitySampleAccumulator_ = 0.0F;
            spdlog::info(
                "M1_AUTOMOTION_REFOCUS_VIS state=USER_OVERRIDE action=EXIT idle={:.2f} recoveryDecision=RESUME",
                Cinema::Camera::RefocusVisibilityPolicy::kUserOverrideIdleSeconds);
        }

        refocusVisibilitySampleAccumulator_ += frame;
        const float samplePeriod = std::clamp(config.visibilitySampleSeconds, 0.05F, 0.50F);
        if (refocusVisibilitySampleAccumulator_ + 0.0001F < samplePeriod) return;
        const float sampleDt = refocusVisibilitySampleAccumulator_;
        refocusVisibilitySampleAccumulator_ = 0.0F;
        refocusVisibilitySearchCooldown_ = std::max(0.0F, refocusVisibilitySearchCooldown_ - sampleDt);

        const auto focusPoint = modes_.SmoothedFocus();
        const float aperture = std::clamp(config.visibilityApertureRadius, 2.0F, 32.0F);
        auto visibility = ProbeFocusVisibility(candidate.position, focusPoint, aperture, false);
        if (visibility.totalRays == 0U) return;
        auto classification = Cinema::Camera::RefocusVisibilityPolicy::Classify(
            visibility.clearRays, visibility.totalRays);
        auto clearance = ProbeCameraSphereClearance(focusPoint, candidate.position);
        if (clearance.totalRays == 0U) return;
        auto clearanceClass = Cinema::Camera::RefocusClearancePolicy::Classify(
            clearance.clearRays, clearance.totalRays);
        auto local = ProbeLocalCameraOccupancy(candidate.position);
        if (local.totalRays == 0U) return;
        const bool localClear = local.clearRays == local.totalRays;
        auto participant = ProbeParticipantClearance(candidate.position, focus);

        const float visibilityRatio = Cinema::Camera::RefocusVisibilityPolicy::ClearRatio(
            visibility.clearRays, visibility.totalRays);
        const float clearanceRatio = Cinema::Camera::RefocusClearancePolicy::ClearRatio(
            clearance.clearRays, clearance.totalRays);
        const float localRatio = Cinema::Camera::RefocusClearancePolicy::ClearRatio(
            local.clearRays, local.totalRays);
        refocusVisibilityClearRatio_ = std::min(visibilityRatio, std::min(clearanceRatio, localRatio));

        auto isClear = [&]() noexcept {
            return classification == Cinema::Camera::RefocusVisibilityPolicy::VisibilityClass::Clear &&
                clearanceClass == Cinema::Camera::RefocusClearancePolicy::ClearanceClass::Clear &&
                localClear && !participant.intruded;
        };
        auto isPartial = [&]() noexcept {
            if (participant.intruded || !localClear) return false;
            return classification == Cinema::Camera::RefocusVisibilityPolicy::VisibilityClass::Partial ||
                clearanceClass == Cinema::Camera::RefocusClearancePolicy::ClearanceClass::Tight;
        };
        auto obstructionReason = [&]() noexcept -> const char* {
            if (participant.intruded) return "PARTICIPANT_INTRUSION";
            if (!localClear ||
                clearanceClass != Cinema::Camera::RefocusClearancePolicy::ClearanceClass::Clear) return "CAMERA_OCCUPIED";
            if (classification != Cinema::Camera::RefocusVisibilityPolicy::VisibilityClass::Clear) return "OCCLUDED";
            return "CLEAR";
        };
        auto obstructionBlockerLayer = [&]() noexcept {
            if (!localClear) return local.blockerLayer;
            return clearanceClass != Cinema::Camera::RefocusClearancePolicy::ClearanceClass::Clear ?
                clearance.blockerLayer : visibility.blockerLayer;
        };
        auto hardObstruction = [&]() noexcept {
            return participant.intruded || !localClear ||
                clearanceClass == Cinema::Camera::RefocusClearancePolicy::ClearanceClass::Occupied ||
                visibility.clearRays == 0U;
        };
        auto lossWeight = [&]() noexcept {
            const float visibilityLoss = Cinema::Camera::RefocusVisibilityPolicy::LostVisibilityWeight(classification);
            const float clearanceLoss = Cinema::Camera::RefocusClearancePolicy::LostClearanceWeight(clearanceClass);
            const float localLoss = localClear ? 0.0F : 1.0F;
            return participant.intruded ? 1.0F : std::max(localLoss, std::max(visibilityLoss, clearanceLoss));
        };
        auto lossThreshold = [&]() noexcept {
            return hardObstruction() ?
                Cinema::Camera::RefocusVisibilityPolicy::kClearLockHardLostDelaySeconds :
                Cinema::Camera::RefocusVisibilityPolicy::kClearLockLostDelaySeconds;
        };

        // OCamera shot-memory salvage: while the uncorrected source camera is
        // genuinely visible and radial-safe, retain a last-known-good pose. A
        // hard rescue may return here before expanding into the environment
        // planner. Do not learn from a recovery correction or manual override.
        if (isClear() && clearance.clearRays == clearance.totalRays && localClear &&
            refocusVisibilityState_ == RefocusVisibilityState::Visible &&
            !refocusVisibilityUserOverride_) {
            const auto anchor = modes_.CollisionAnchor();
            const auto radial = ProbeCameraCollision(anchor, candidate, true, true, true);
            if (!radial.hit) {
                // Store shot-memory orientation in the same anchor-relative
                // coordinate system used by the environment planner. Rendered
                // Euler orientation can contain pitch-correction/lens framing
                // presentation and is not the authoritative recovery shell.
                const auto goodLook = Cinema::Core::Subtract(focusPoint, candidate.position);
                const float goodDistance = Cinema::Core::Length(goodLook);
                if (Cinema::Core::IsFinite(goodDistance) && goodDistance > 1.0F) {
                    const auto goodForward = Normalize(goodLook);
                    refocusVisibilityLastGoodPosition_ = candidate.position;
                    refocusVisibilityLastGoodFocus_ = focusPoint;
                    refocusVisibilityLastGoodYaw_ = std::atan2(goodForward.x, goodForward.y);
                    refocusVisibilityLastGoodPitch_ = -std::asin(std::clamp(goodForward.z, -1.0F, 1.0F));
                    refocusVisibilityLastGoodValid_ = true;
                    ++refocusVisibilityLastGoodCaptureCount_;
                }
            }
        }

        auto beginSearch = [&](const char* reason) {
            if (refocusVisibilitySearchCooldown_ > 0.0F &&
                refocusVisibilityState_ == RefocusVisibilityState::Searching) return;

            const bool newSearchOwnership = refocusVisibilityState_ != RefocusVisibilityState::Searching;
            refocusVisibilityState_ = RefocusVisibilityState::Searching;
            modes_.SetRefocusVisibilityAutoMotionHold(true);
            if (newSearchOwnership || !Cinema::Core::IsFinite(refocusVisibilitySearchRadius_) ||
                refocusVisibilitySearchRadius_ <= 0.0F) {
                const auto anchor = modes_.CollisionAnchor();
                refocusVisibilitySearchRadius_ = Cinema::Core::Length(
                    Cinema::Core::Subtract(anchor, candidate.position));
                refocusVisibilityNoCorridorStreak_ = 0U;
                refocusVisibilitySearchTier_ = 0U;
                // A stale radial restore state must never survive into visibility
                // recovery; that was the path that resurrected 4096 units in the
                // rejected C12A runtime. SEARCH owns a fresh bounded source pose.
                radialDistance_.Reset();
                autoMotionLimiterContact_.Reset();
                autoMoveLimiterContact_.Reset();
                if (!Cinema::Camera::RefocusVisibilityPolicy::RecoveryRadiusAllowed(refocusVisibilitySearchRadius_)) {
                    refocusVisibilityNoCorridorStreak_ =
                        Cinema::Camera::RefocusVisibilityPolicy::kSearchAttemptsBeforeEmergency - 1U;
                }
                spdlog::info(
                    "M1_AUTOMOTION_REFOCUS_VIS state=SUPERVISOR_HOLD action=ACQUIRE radius={:.2f} autoSpatial=FROZEN manualInput=USER_OVERRIDE",
                    refocusVisibilitySearchRadius_);
            }

            refocusVisibilitySearchCooldown_ = Cinema::Camera::RefocusVisibilityPolicy::kSearchRetrySeconds;
            ++refocusVisibilitySearchCount_;

            auto acceptSmooth = [&](const VisibilitySearchResult& result) {
                const float currentYaw = Cinema::Camera::EulerFromPose(candidate).yaw;
                const float yawDelta = std::remainder(result.yaw - currentYaw, 6.2831853071795864769F);
                refocusVisibilityPreferredYawSign_ = yawDelta < -0.001F ? -1 :
                    (yawDelta > 0.001F ? 1 : refocusVisibilityPreferredYawSign_);
                modes_.SetRefocusVisibilityTargetWorld(result.yaw, result.pitch);
                refocusVisibilityState_ = RefocusVisibilityState::Recovering;
                refocusVisibilityRecoveryTransactionSeconds_ = 0.0F;
                refocusVisibilityPostCommitGraceSeconds_ = 0.0F;
                ++refocusVisibilityRecoveryTransactionId_;
                refocusVisibilityClearSeconds_ = 0.0F;
                refocusVisibilitySourceClearSeconds_ = 0.0F;
                refocusVisibilityNoCorridorStreak_ = 0U;
                refocusVisibilityLockLostSeconds_ = 0.0F;
                refocusVisibilityExhaustedCount_ = 0ULL;
                spdlog::info(
                    "M1_AUTOMOTION_REFOCUS_VIS state=SEARCH result=FOUND reason={} transaction={} tier={} visibility={}/5 clearance={}/5 local={}/6 radius={:.2f} yaw={:.4f} pitch={:.4f} score={:.4f} globalCollision={} autoSpatial=FROZEN",
                    reason, refocusVisibilityRecoveryTransactionId_, result.tier, result.clearRays, result.clearanceRays, result.localClearRays, result.radius, result.yaw, result.pitch, result.score,
                    tuning_.cameraCollisionEnabled ? 1 : 0);
            };

            auto search = FindRefocusVisibilityCorridor(focus, candidate, refocusVisibilitySearchTier_);
            if (!search.found && refocusVisibilitySearchTier_ == 0U) {
                refocusVisibilitySearchTier_ = 1U;
                search = FindRefocusVisibilityCorridor(focus, candidate, refocusVisibilitySearchTier_);
            }
            if (search.found) {
                acceptSmooth(search);
                return;
            }

            refocusVisibilitySearchTier_ = refocusVisibilitySearchTier_ == 0U ? 1U : 0U;
            ++refocusVisibilityNoCorridorStreak_;

            if (refocusVisibilityNoCorridorStreak_ >=
                Cinema::Camera::RefocusVisibilityPolicy::kSearchAttemptsBeforeEmergency) {
                const bool fallbackAllowed = Cinema::Camera::RefocusVisibilityPolicy::TeleportFallbackAllowed(
                    refocusVisibilityFallbackCooldown_, refocusVisibilityUserOverride_);
                if (fallbackAllowed) {
                    auto emergency = FindRefocusEmergencyPose(focus, candidate);
                    if (emergency.found) {
                        const auto recoveryAnchor = focusPoint;
                        const bool finalValid = ValidateRefocusRecoveryPose(
                            recoveryAnchor, focusPoint, focus, candidate, emergency, true);
                        const char* plannerKind = "UNKNOWN";
                        switch (emergency.kind) {
                        case RefocusRecoveryKind::LastKnownGood: plannerKind = "LAST_GOOD"; break;
                        case RefocusRecoveryKind::EnvironmentAngle: plannerKind = "ENV_ANGLE"; break;
                        case RefocusRecoveryKind::AlternateHemisphere: plannerKind = "ALT_HEMISPHERE"; break;
                        case RefocusRecoveryKind::AbsoluteGrid: plannerKind = "ABSOLUTE_GRID"; break;
                        case RefocusRecoveryKind::Smooth: plannerKind = "SMOOTH"; break;
                        }
                        spdlog::info(
                            "M1_AUTOMOTION_REFOCUS_PLANNER source=OCAMERA_P36D_P36E2 phase=FINAL_VALIDATE kind={} outcome={} visibility={}/5 clearance={}/5 local={}/6 radius={:.2f} fitted={} score={:.4f}",
                            plannerKind, finalValid ? "ACCEPT" : "REJECT", emergency.clearRays, emergency.clearanceRays, emergency.localClearRays, emergency.radius,
                            emergency.radialFitted ? 1 : 0, emergency.score);
                        if (!finalValid) emergency.found = false;
                    }
                    if (emergency.found) {
                        candidate = modes_.CommitRefocusEmergencyPose(emergency.position, candidate.fovDegrees);
                        if (Cinema::Camera::ValidatePose(candidate)) {
                            ++refocusVisibilityFallbackCount_;
                            radialDistance_.Reset();
                            collisionContact_.Reset();
                            autoMotionLimiterContact_.Reset();
                            autoMoveLimiterContact_.Reset();
                            surfaceFlowActive_ = false;
                            surfaceFlowDirection_ = {};
                            surfaceFlowNormal_ = {};
                            surfaceCorridorActive_ = false;
                            surfaceCorridorDirection_ = {};
                            surfaceCorridorScore_ = 0.0F;
                            modes_.SetSurfaceFlowOwnership(false);
                            refocusVisibilityState_ = RefocusVisibilityState::Recovering;
                            refocusVisibilityRecoveryTransactionSeconds_ = 0.0F;
                            refocusVisibilityPostCommitGraceSeconds_ = 0.0F;
                            ++refocusVisibilityRecoveryTransactionId_;
                            refocusVisibilityClearSeconds_ = 0.0F;
                            refocusVisibilitySourceClearSeconds_ = 0.0F;
                            refocusVisibilityLockLostSeconds_ = 0.0F;
                            refocusVisibilityNoCorridorStreak_ = 0U;
                            refocusVisibilityExhaustedCount_ = 0ULL;
                            refocusVisibilitySearchRadius_ = emergency.radius;
                            refocusVisibilityFallbackCooldown_ =
                                Cinema::Camera::RefocusVisibilityPolicy::kFallbackTeleportCooldownSeconds;
                            visibility = ProbeFocusVisibility(candidate.position, focusPoint, aperture, false);
                            classification = Cinema::Camera::RefocusVisibilityPolicy::Classify(
                                visibility.clearRays, visibility.totalRays);
                            refocusVisibilityClearRatio_ = Cinema::Camera::RefocusVisibilityPolicy::ClearRatio(
                                visibility.clearRays, visibility.totalRays);
                            const char* committedKind = "UNKNOWN";
                            switch (emergency.kind) {
                            case RefocusRecoveryKind::LastKnownGood: committedKind = "LAST_GOOD"; break;
                            case RefocusRecoveryKind::EnvironmentAngle: committedKind = "ENV_ANGLE"; break;
                            case RefocusRecoveryKind::AlternateHemisphere: committedKind = "ALT_HEMISPHERE"; break;
                            case RefocusRecoveryKind::AbsoluteGrid: committedKind = "ABSOLUTE_GRID"; break;
                            case RefocusRecoveryKind::Smooth: committedKind = "SMOOTH"; break;
                            }
                            spdlog::warn(
                                "M1_AUTOMOTION_REFOCUS_VIS state=FALLBACK action=TELEPORT reason={} transaction={} planner={} visibility={}/5 clearance={}/5 local={}/6 radius={:.2f} yaw={:.4f} pitch={:.4f} fitted={} finalValidated={} fallback={} cooldown={:.2f} radialRestore=RESET autoSpatial=REBASED",
                                reason, refocusVisibilityRecoveryTransactionId_, committedKind, emergency.clearRays, emergency.clearanceRays, emergency.localClearRays, emergency.radius, emergency.yaw, emergency.pitch,
                                emergency.radialFitted ? 1 : 0, emergency.finalValidated ? 1 : 0,
                                refocusVisibilityFallbackCount_, refocusVisibilityFallbackCooldown_);
                            return;
                        }
                    }
                }

                ++refocusVisibilityExhaustedCount_;
                refocusVisibilitySearchCooldown_ = Cinema::Camera::RefocusVisibilityPolicy::kExhaustedRetrySeconds;
                // A bounded exhausted cycle starts over from zero rather than
                // hammering emergency search every retry tick. This makes HOLD_SAFE
                // genuinely slow and keeps teleport a last resort.
                refocusVisibilityNoCorridorStreak_ = 0U;
                refocusVisibilitySearchTier_ = 0U;
                if (refocusVisibilityExhaustedCount_ <= 4ULL ||
                    (refocusVisibilityExhaustedCount_ % 5ULL) == 0ULL) {
                    spdlog::warn(
                        "M1_AUTOMOTION_REFOCUS_VIS state=SEARCH_EXHAUSTED action=HOLD_SAFE reason={} visibility={}/5 clearance={}/5 local={}/6 participant={} participantSource={} blockerLayer={} cycle={} radius={:.2f} retry={:.2f} fallbackCooldown={:.2f} autoSpatial=FROZEN",
                        fallbackAllowed ? reason : "FALLBACK_COOLDOWN", visibility.clearRays, clearance.clearRays, local.clearRays,
                        participant.intruded ? 1 : 0, participant.authoritative ? "AUTHORITATIVE" : "NEARBY", obstructionBlockerLayer(),
                        refocusVisibilityExhaustedCount_, refocusVisibilitySearchRadius_, refocusVisibilitySearchCooldown_,
                        refocusVisibilityFallbackCooldown_);
                }
                return;
            }

            if (refocusVisibilitySearchCount_ <= 4ULL || (refocusVisibilitySearchCount_ % 10ULL) == 0ULL) {
                spdlog::warn(
                    "M1_AUTOMOTION_REFOCUS_VIS state=SEARCH result=NO_CORRIDOR reason={} visibility={}/5 clearance={}/5 local={}/6 participant={} participantSource={} blockerLayer={} search={} streak={} radius={:.2f} globalCollision={} autoSpatial=FROZEN",
                    reason, visibility.clearRays, clearance.clearRays, local.clearRays, participant.intruded ? 1 : 0, participant.authoritative ? "AUTHORITATIVE" : "NEARBY", obstructionBlockerLayer(), refocusVisibilitySearchCount_,
                    refocusVisibilityNoCorridorStreak_, refocusVisibilitySearchRadius_,
                    tuning_.cameraCollisionEnabled ? 1 : 0);
            }
        };

        switch (refocusVisibilityState_) {
        case RefocusVisibilityState::Visible:
        case RefocusVisibilityState::OccludedPending:
            if (isClear()) {
                if (refocusVisibilityState_ == RefocusVisibilityState::OccludedPending) {
                    spdlog::info(
                        "M1_AUTOMOTION_REFOCUS_VIS state=CLEAR reason=PENDING_RECOVERED visibility={}/5 clearance={}/5 local={}/6 participant={}",
                        visibility.clearRays, clearance.clearRays, local.clearRays, participant.intruded ? 1 : 0);
                }
                refocusVisibilityState_ = RefocusVisibilityState::Visible;
                refocusVisibilityOccludedSeconds_ = 0.0F;
                refocusVisibilitySearchTier_ = 0U;
                refocusVisibilityNoCorridorStreak_ = 0U;
                refocusVisibilityLockLostSeconds_ = 0.0F;
                refocusVisibilityExhaustedCount_ = 0ULL;
                refocusVisibilitySearchRadius_ = 0.0F;
                modes_.SetRefocusVisibilityAutoMotionHold(false);
            } else {
                const float accumulation = isPartial() ? sampleDt * 0.50F : sampleDt;
                refocusVisibilityOccludedSeconds_ += accumulation;
                if (refocusVisibilityState_ == RefocusVisibilityState::Visible) {
                    refocusVisibilityState_ = RefocusVisibilityState::OccludedPending;
                    spdlog::info(
                        "M1_AUTOMOTION_REFOCUS_VIS state=OCCLUDED_PENDING reason={} visibility={}/5 clearance={}/5 local={}/6 participant={} participantSource={} actor={:08X} distance={:.2f} required={:.2f} blockerLayer={} delay={:.2f} hardDelay={:.2f}",
                        obstructionReason(), visibility.clearRays, clearance.clearRays, local.clearRays, participant.intruded ? 1 : 0,
                        participant.authoritative ? "AUTHORITATIVE" : "NEARBY", participant.actorFormId, participant.cameraDistance, participant.requiredDistance,
                        obstructionBlockerLayer(), config.occlusionDelaySeconds, config.hardOcclusionDelaySeconds);
                }
                const float hardDelay = std::clamp(config.hardOcclusionDelaySeconds, 0.05F, 2.0F);
                const float normalDelay = std::max(hardDelay, std::clamp(config.occlusionDelaySeconds, 0.10F, 5.0F));
                if ((hardObstruction() && refocusVisibilityOccludedSeconds_ >= hardDelay) ||
                    refocusVisibilityOccludedSeconds_ >= normalDelay) {
                    beginSearch(obstructionReason());
                }
            }
            break;

        case RefocusVisibilityState::Searching:
            if (isClear()) {
                refocusVisibilityState_ = RefocusVisibilityState::Visible;
                refocusVisibilityOccludedSeconds_ = 0.0F;
                refocusVisibilityNoCorridorStreak_ = 0U;
                refocusVisibilityLockLostSeconds_ = 0.0F;
                refocusVisibilityExhaustedCount_ = 0ULL;
                refocusVisibilitySearchRadius_ = 0.0F;
                modes_.ReleaseRefocusVisibilityTarget();
                modes_.SetRefocusVisibilityAutoMotionHold(false);
                spdlog::info(
                    "M1_AUTOMOTION_REFOCUS_VIS state=CLEAR reason=SOURCE_VISIBLE visibility={}/5 clearance={}/5 local={}/6 participant={} autoSpatial=RESUME",
                    visibility.clearRays, clearance.clearRays, local.clearRays, participant.intruded ? 1 : 0);
            } else {
                beginSearch("SEARCH_RETRY");
            }
            break;

        case RefocusVisibilityState::Recovering: {
            // BF6 transactional recovery: one selected corridor owns the camera
            // until it either converges or times out. Do not launch another
            // RECOVERY_BLOCKED search every visibility sample; that BF5 behavior
            // stacked target corrections and produced hundreds of searches.
            refocusVisibilityRecoveryTransactionSeconds_ += sampleDt;
            const float transactionTimeout =
                Cinema::Camera::RefocusRecoveryTransactionPolicy::TransactionTimeout(
                    config.visibilitySmoothTimeSeconds);

            if (isClear()) {
                refocusVisibilityClearSeconds_ += sampleDt;
                if (Cinema::Camera::RefocusRecoveryTransactionPolicy::ClearConfirmed(
                        refocusVisibilityClearSeconds_)) {
                    candidate = modes_.CommitRefocusVisibilityCorrection();
                    if (!Cinema::Camera::ValidatePose(candidate)) {
                        refocusVisibilityState_ = RefocusVisibilityState::Searching;
                        refocusVisibilitySearchRadius_ = 0.0F;
                        refocusVisibilitySearchCooldown_ = 0.0F;
                        ++refocusVisibilityRecoveryRollbackCount_;
                        break;
                    }

                    ++refocusVisibilityRecoveryCommitCount_;
                    refocusVisibilityState_ = RefocusVisibilityState::ClearLock;
                    refocusVisibilityPostCommitGraceSeconds_ = 0.0F;
                    refocusVisibilityClearSeconds_ = 0.0F;
                    refocusVisibilityLockLostSeconds_ = 0.0F;
                    refocusVisibilityExhaustedCount_ = 0ULL;
                    modes_.SetRefocusVisibilityAutoMotionHold(true);
                    spdlog::info(
                        "M1_AUTOMOTION_REFOCUS_VIS state=TRANSACTION action=COMMIT transaction={} elapsed={:.2f} commits={} visibility={}/5 clearance={}/5 local={}/6 participant={} correctionFolded=1 autoSpatial=FROZEN",
                        refocusVisibilityRecoveryTransactionId_, refocusVisibilityRecoveryTransactionSeconds_,
                        refocusVisibilityRecoveryCommitCount_, visibility.clearRays, clearance.clearRays,
                        local.clearRays, participant.intruded ? 1 : 0);
                    refocusVisibilityRecoveryTransactionSeconds_ = 0.0F;
                }
            } else {
                refocusVisibilityClearSeconds_ = 0.0F;
                if (refocusVisibilityRecoveryTransactionSeconds_ + 0.0001F >= transactionTimeout) {
                    modes_.ClearRefocusVisibilityImmediate();
                    ++refocusVisibilityRecoveryRollbackCount_;
                    refocusVisibilityState_ = RefocusVisibilityState::Searching;
                    refocusVisibilitySearchRadius_ = 0.0F;
                    refocusVisibilityNoCorridorStreak_ = 0U;
                    refocusVisibilitySearchTier_ = 0U;
                    refocusVisibilitySearchCooldown_ = 0.0F;
                    refocusVisibilityRecoveryTransactionSeconds_ = 0.0F;
                    spdlog::warn(
                        "M1_AUTOMOTION_REFOCUS_VIS state=TRANSACTION action=ROLLBACK transaction={} reason={} timeout={:.2f} rollbacks={} visibility={}/5 clearance={}/5 local={}/6 participant={} correctionCleared=1 autoSpatial=FROZEN",
                        refocusVisibilityRecoveryTransactionId_, obstructionReason(), transactionTimeout,
                        refocusVisibilityRecoveryRollbackCount_, visibility.clearRays, clearance.clearRays,
                        local.clearRays, participant.intruded ? 1 : 0);
                }
            }
            break;
        }

        case RefocusVisibilityState::ClearLock: {
            // The recovery correction has already been committed into Orbit base
            // ownership. Keep all spatial automation frozen for a short post-
            // commit grace so Zoom/Move/Orbit cannot immediately drive the camera
            // back into the same participant/world surface.
            modes_.SetRefocusVisibilityAutoMotionHold(true);
            if (!isClear()) {
                refocusVisibilityPostCommitGraceSeconds_ = 0.0F;
                refocusVisibilityLockLostSeconds_ += lossWeight() * sampleDt;
                const float lostThreshold = lossThreshold();
                if (refocusVisibilityLockLostSeconds_ + 0.0001F < lostThreshold) {
                    if (refocusVisibilityLockLostSeconds_ <= sampleDt + 0.0001F) {
                        spdlog::info(
                            "M1_AUTOMOTION_REFOCUS_VIS state=POST_COMMIT_DEGRADED reason={} visibility={}/5 clearance={}/5 local={}/6 participant={} lost={:.2f}/{:.2f} action=HOLD_BASE",
                            obstructionReason(), visibility.clearRays, clearance.clearRays,
                            local.clearRays, participant.intruded ? 1 : 0,
                            refocusVisibilityLockLostSeconds_, lostThreshold);
                    }
                    break;
                }
                refocusVisibilityLockLostSeconds_ = 0.0F;
                beginSearch("POST_COMMIT_BLOCKED");
                break;
            }

            refocusVisibilityLockLostSeconds_ = 0.0F;
            refocusVisibilityPostCommitGraceSeconds_ += sampleDt;
            const float grace = std::max(
                Cinema::Camera::RefocusRecoveryTransactionPolicy::kPostCommitGraceSeconds,
                std::clamp(config.visibilityReleaseHoldSeconds, 0.20F, 1.20F));
            if (refocusVisibilityPostCommitGraceSeconds_ + 0.0001F >= grace) {
                modes_.SetRefocusVisibilityAutoMotionHold(false);
                refocusVisibilityState_ = RefocusVisibilityState::Visible;
                refocusVisibilityOccludedSeconds_ = 0.0F;
                refocusVisibilitySourceClearSeconds_ = 0.0F;
                refocusVisibilitySearchTier_ = 0U;
                refocusVisibilityNoCorridorStreak_ = 0U;
                refocusVisibilityExhaustedCount_ = 0ULL;
                refocusVisibilitySearchRadius_ = 0.0F;
                refocusVisibilityPostCommitGraceSeconds_ = 0.0F;
                spdlog::info(
                    "M1_AUTOMOTION_REFOCUS_VIS state=POST_COMMIT_RELEASE transaction={} grace={:.2f} visibility={}/5 clearance={}/5 local={}/6 participant={} autoSpatial=RESUME",
                    refocusVisibilityRecoveryTransactionId_, grace, visibility.clearRays,
                    clearance.clearRays, local.clearRays, participant.intruded ? 1 : 0);
            }
            break;
        }

        case RefocusVisibilityState::Releasing:
            // BF6 no longer uses a hidden correction-release phase. A successful
            // transaction is folded into Orbit before the post-commit grace.
            modes_.ClearRefocusVisibilityImmediate();
            modes_.SetRefocusVisibilityAutoMotionHold(false);
            refocusVisibilityState_ = RefocusVisibilityState::Visible;
            refocusVisibilityPostCommitGraceSeconds_ = 0.0F;
            break;
        }
    }

    PlayerCameraBackend::SurfaceCorridorResult PlayerCameraBackend::FindSurfaceCornerCorridor(
        const Cinema::Core::Vec3& current,
        const Cinema::Core::Vec3& desired,
        const Cinema::Core::Vec3& hitNormal,
        const Cinema::Core::Vec3& preferred,
        bool ignoreGlobalToggle) noexcept
    {
        SurfaceCorridorResult best{};
        const auto desiredDirection = Normalize(desired);
        if (Cinema::Core::Length(desiredDirection) <= 0.0001F ||
            Cinema::Core::Length(hitNormal) <= 0.0001F || !Cinema::Core::IsFinite(current)) {
            return best;
        }

        const auto candidates = Cinema::Camera::SurfaceFlowPolicy::BuildCandidates(
            desired, hitNormal, preferred);
        if (!candidates.valid) return best;

        const auto continuityReference = Normalize(
            surfaceCorridorActive_ ? surfaceCorridorDirection_ : preferred);

        for (const std::size_t index : Cinema::Camera::SurfaceCorridorPolicy::kCandidateIndices) {
            if (index >= candidates.directions.size()) continue;
            const auto direction = Normalize(candidates.directions[index]);
            if (Cinema::Core::Length(direction) <= 0.0001F) continue;

            // Never use a look-ahead direction that points back through the
            // contact plane. Tangent or shallow-away arcs are both valid.
            const float awayAlignment = std::max(0.0F, Dot(direction, candidates.orientedNormal));
            if (Dot(direction, candidates.orientedNormal) < -0.05F) continue;

            for (const float lookAhead : Cinema::Camera::SurfaceCorridorPolicy::kLookAheadDistances) {
                auto firstPose = committed_;
                firstPose.position = Cinema::Core::Add(current, Cinema::Core::Scale(direction, lookAhead));
                const auto firstProbe = ProbeCameraCollision(current, firstPose, false, ignoreGlobalToggle, true);
                const float firstAvailable = firstProbe.hit ?
                    std::clamp(firstProbe.safeDistance, 0.0F, lookAhead) : lookAhead;
                const float firstRatio = lookAhead > 0.001F ? firstAvailable / lookAhead : 0.0F;
                if (!Cinema::Camera::SurfaceCorridorPolicy::FirstLegUsable(firstRatio)) continue;

                const auto waypoint = Cinema::Core::Add(current, Cinema::Core::Scale(direction, firstAvailable));
                auto resumePose = committed_;
                resumePose.position = Cinema::Core::Add(waypoint, Cinema::Core::Scale(desiredDirection, lookAhead));
                const auto resumeProbe = ProbeCameraCollision(waypoint, resumePose, false, ignoreGlobalToggle, true);
                const float resumeAvailable = resumeProbe.hit ?
                    std::clamp(resumeProbe.safeDistance, 0.0F, lookAhead) : lookAhead;
                const float resumeRatio = lookAhead > 0.001F ? resumeAvailable / lookAhead : 0.0F;

                const float intentAlignment = Dot(direction, desiredDirection);
                const float continuityAlignment = Cinema::Core::Length(continuityReference) > 0.0001F ?
                    Dot(direction, continuityReference) : 0.0F;
                float score = Cinema::Camera::SurfaceCorridorPolicy::Score(
                    firstRatio,
                    resumeRatio,
                    intentAlignment,
                    continuityAlignment,
                    awayAlignment,
                    direction.z);

                // Prefer shorter successful look-ahead when two corridors are
                // otherwise equivalent; it reacts locally instead of making a
                // wide camera detour for no reason.
                score -= lookAhead * 0.0005F;
                if (!best.found || score > best.score) {
                    best.direction = direction;
                    best.lookAhead = lookAhead;
                    best.firstAvailable = firstAvailable;
                    best.firstClearRatio = firstRatio;
                    best.resumeClearRatio = resumeRatio;
                    best.score = score;
                    best.candidateIndex = static_cast<std::uint32_t>(index);
                    best.found = true;
                }
            }
        }
        return best;
    }

    PlayerCameraBackend::SurfaceCorridorResult PlayerCameraBackend::FindRadialSurfaceCorridor(
        const Cinema::Core::Vec3& anchor,
        const Cinema::Core::Vec3& current,
        const Cinema::Core::Vec3& tangentialIntent,
        const Cinema::Core::Vec3& hitNormal,
        const Cinema::Core::Vec3& preferred,
        bool ignoreGlobalToggle) noexcept
    {
        SurfaceCorridorResult best{};
        const auto intentDirection = Normalize(tangentialIntent);
        if (!Cinema::Core::IsFinite(anchor) || !Cinema::Core::IsFinite(current) ||
            Cinema::Core::Length(intentDirection) <= 0.0001F ||
            Cinema::Core::Length(hitNormal) <= 0.0001F) {
            return best;
        }

        const auto candidates = Cinema::Camera::SurfaceFlowPolicy::BuildCandidates(
            tangentialIntent, hitNormal, preferred);
        if (!candidates.valid) return best;
        const auto continuityReference = Normalize(
            surfaceCorridorActive_ ? surfaceCorridorDirection_ : preferred);

        for (const std::size_t index : Cinema::Camera::SurfaceCorridorPolicy::kCandidateIndices) {
            if (index >= candidates.directions.size()) continue;
            const auto direction = Normalize(candidates.directions[index]);
            if (Cinema::Core::Length(direction) <= 0.0001F) continue;
            if (Dot(direction, candidates.orientedNormal) < -0.05F) continue;

            for (const float lookAhead : Cinema::Camera::SurfaceCorridorPolicy::kRadialLookAheadDistances) {
                auto firstPose = committed_;
                firstPose.position = Cinema::Core::Add(current, Cinema::Core::Scale(direction, lookAhead));
                const auto firstProbe = ProbeCameraCollision(current, firstPose, false, ignoreGlobalToggle, true);
                const float firstAvailable = firstProbe.hit ?
                    std::clamp(firstProbe.safeDistance, 0.0F, lookAhead) : lookAhead;
                const float firstRatio = lookAhead > 0.001F ? firstAvailable / lookAhead : 0.0F;
                if (!Cinema::Camera::SurfaceCorridorPolicy::FirstLegUsable(firstRatio)) continue;

                const auto waypoint = Cinema::Core::Add(current, Cinema::Core::Scale(direction, firstAvailable));
                auto radialPose = committed_;
                radialPose.position = waypoint;
                const float waypointRadius = Cinema::Core::Length(Cinema::Core::Subtract(waypoint, anchor));
                if (!Cinema::Core::IsFinite(waypointRadius) || waypointRadius <= 1.0F) continue;
                const auto radialProbe = ProbeCameraCollision(anchor, radialPose, true, ignoreGlobalToggle, true);
                const float radialAvailable = radialProbe.hit ?
                    std::clamp(radialProbe.safeDistance, 0.0F, waypointRadius) : waypointRadius;
                const float radialRatio = radialAvailable / waypointRadius;
                if (!Cinema::Camera::SurfaceCorridorPolicy::RadialCorridorUsable(radialRatio)) continue;

                const auto resumeTarget = Cinema::Core::Add(
                    waypoint, Cinema::Core::Scale(intentDirection, lookAhead));
                auto resumePose = committed_;
                resumePose.position = resumeTarget;
                const auto resumeMotionProbe = ProbeCameraCollision(
                    waypoint, resumePose, false, ignoreGlobalToggle, true);
                const float resumeMotionAvailable = resumeMotionProbe.hit ?
                    std::clamp(resumeMotionProbe.safeDistance, 0.0F, lookAhead) : lookAhead;
                const float resumeMotionRatio = resumeMotionAvailable / lookAhead;

                const float resumeRadius = Cinema::Core::Length(Cinema::Core::Subtract(resumeTarget, anchor));
                float resumeRadialRatio = 1.0F;
                if (Cinema::Core::IsFinite(resumeRadius) && resumeRadius > 1.0F) {
                    const auto resumeRadialProbe = ProbeCameraCollision(
                        anchor, resumePose, true, ignoreGlobalToggle, true);
                    const float resumeRadialAvailable = resumeRadialProbe.hit ?
                        std::clamp(resumeRadialProbe.safeDistance, 0.0F, resumeRadius) : resumeRadius;
                    resumeRadialRatio = resumeRadialAvailable / resumeRadius;
                }
                const float resumeRatio = std::min(resumeMotionRatio, resumeRadialRatio);
                const float intentAlignment = Dot(direction, intentDirection);
                const float continuityAlignment = Cinema::Core::Length(continuityReference) > 0.0001F ?
                    Dot(direction, continuityReference) : 0.0F;
                float score = Cinema::Camera::SurfaceCorridorPolicy::RadialScore(
                    firstRatio,
                    radialRatio,
                    resumeRatio,
                    intentAlignment,
                    continuityAlignment,
                    direction.z);
                score -= lookAhead * 0.00035F;

                if (!best.found || score > best.score) {
                    best.direction = direction;
                    best.lookAhead = lookAhead;
                    best.firstAvailable = firstAvailable;
                    best.firstClearRatio = firstRatio;
                    best.resumeClearRatio = resumeRatio;
                    best.radialClearRatio = radialRatio;
                    best.score = score;
                    best.candidateIndex = static_cast<std::uint32_t>(index);
                    best.found = true;
                }
            }
        }
        return best;
    }

    PlayerCameraBackend::AutoMoveAssistPlan PlayerCameraBackend::FindOrbitMoveAssist(
        const Cinema::Core::Vec3& anchor,
        const Cinema::Core::Vec3& current,
        const Cinema::Core::Vec3& tangentialIntent,
        float startRadius,
        float wallSafeRadius) noexcept
    {
        AutoMoveAssistPlan best{};
        if (!Cinema::Core::IsFinite(anchor) || !Cinema::Core::IsFinite(current) ||
            !Cinema::Core::IsFinite(tangentialIntent) || !Cinema::Core::IsFinite(startRadius) ||
            !Cinema::Core::IsFinite(wallSafeRadius)) {
            return best;
        }

        const auto radial = Normalize(Cinema::Core::Subtract(current, anchor));
        const auto tangent = Normalize(Cinema::Camera::SurfaceFlowPolicy::ProjectOntoPlane(tangentialIntent, radial));
        if (Cinema::Core::Length(radial) <= 0.0001F || Cinema::Core::Length(tangent) <= 0.0001F) return best;

        const float currentRadius = Cinema::Core::Length(Cinema::Core::Subtract(current, anchor));
        if (!Cinema::Core::IsFinite(currentRadius) || currentRadius <= 0.001F) return best;

        // OCamera P32A2.5 already tells us the useful near-side radial shell.
        // Give that exact wall-safe shell first refusal (when it remains above
        // the framing floor), then probe smaller bounded passes around it. This
        // makes a deep clamp a real cooperative handoff instead of requiring an
        // arbitrary fixed 88-unit probe to happen to reach the safe side.
        std::array<float, 5> closerTargets{};
        std::size_t closerTargetCount = 0U;
        const float framingFloor = Cinema::Camera::AutoMotionAssistPolicy::FramingFloor(startRadius);
        if (wallSafeRadius + 0.001F >= framingFloor && wallSafeRadius < startRadius - 0.001F) {
            closerTargets[closerTargetCount++] = std::max(framingFloor, wallSafeRadius);
        }
        for (const float displacement : Cinema::Camera::AutoMotionAssistPolicy::kProbeDistances) {
            const float radius = startRadius - displacement;
            if (radius + 0.001F < framingFloor || radius <= 0.001F) continue;
            bool duplicate = false;
            for (std::size_t i = 0; i < closerTargetCount; ++i) {
                if (std::abs(closerTargets[i] - radius) <= 0.50F) { duplicate = true; break; }
            }
            if (!duplicate && closerTargetCount < closerTargets.size()) closerTargets[closerTargetCount++] = radius;
        }

        auto considerTarget = [&](Cinema::Camera::AutoMotionDirection helperDirection, float targetRadius) {
                const float displacement = std::abs(targetRadius - startRadius);
                // The helper target lives in Auto Motion's logical radial
                // space, not the already-clamped rendered shell. This prevents a
                // deep wall clamp from being mislabeled as a tiny AWAY assist.

                if (targetRadius <= 0.001F) return;
                if (helperDirection == Cinema::Camera::AutoMotionDirection::Negative &&
                    !Cinema::Camera::AutoMotionAssistPolicy::CloserRadiusAllowed(targetRadius, startRadius)) {
                    return;
                }

                auto helperPose = modes_.CurrentPose();
                helperPose.position = Cinema::Core::Add(anchor, Cinema::Core::Scale(radial, targetRadius));
                if (!Cinema::Camera::ValidatePose(helperPose)) return;

                // The pass itself must be physically traversable; helpers never
                // teleport through a wall to create a supposedly better lane.
                const auto helperMotion = ProbeCameraCollision(current, helperPose, false, true, true);
                if (helperMotion.hit) return;

                const auto helperRadial = ProbeCameraCollision(anchor, helperPose, true, true, true);
                const float helperRadialRatio = helperRadial.hit ?
                    std::clamp(helperRadial.safeDistance / std::max(targetRadius, 0.001F), 0.0F, 1.0F) : 1.0F;
                if (helperRadial.hit && helperRadialRatio < 0.985F) return;

                auto tangentPose = helperPose;
                tangentPose.position = Cinema::Core::Add(
                    helperPose.position,
                    Cinema::Core::Scale(tangent, Cinema::Camera::AutoMotionAssistPolicy::kTangentLookAhead));
                const auto tangentMotion = ProbeCameraCollision(helperPose.position, tangentPose, false, true, true);
                const float tangentRatio = tangentMotion.hit ?
                    std::clamp(tangentMotion.safeDistance / Cinema::Camera::AutoMotionAssistPolicy::kTangentLookAhead, 0.0F, 1.0F) : 1.0F;
                if (tangentRatio < 0.80F) return;

                const auto tangentRadial = ProbeCameraCollision(anchor, tangentPose, true, true, true);
                const float tangentRadius = Cinema::Core::Length(Cinema::Core::Subtract(tangentPose.position, anchor));
                const float radialRatio = tangentRadial.hit ?
                    std::clamp(tangentRadial.safeDistance / std::max(tangentRadius, 0.001F), 0.0F, 1.0F) : 1.0F;
                if (radialRatio < 0.94F) return;

                const float score = Cinema::Camera::AutoMotionAssistPolicy::Score(
                    tangentRatio, std::min(helperRadialRatio, radialRatio), displacement);
                if (!best.found || score > best.score) {
                    best.helperDirection = helperDirection;
                    best.targetRadius = targetRadius;
                    best.probeDistance = displacement;
                    best.tangentClearRatio = tangentRatio;
                    best.radialClearRatio = std::min(helperRadialRatio, radialRatio);
                    best.score = score;
                    best.found = true;
                }
        };

        for (std::size_t i = 0; i < closerTargetCount; ++i) {
            considerTarget(Cinema::Camera::AutoMotionDirection::Negative, closerTargets[i]);
        }
        // AWAY can still help on shallow/side-biased radial contacts, but only if
        // the physical segment is actually traversable; the motion probe below
        // will reject attempts that would pass through the blocking surface.
        for (const float displacement : Cinema::Camera::AutoMotionAssistPolicy::kProbeDistances) {
            considerTarget(Cinema::Camera::AutoMotionDirection::Positive, startRadius + displacement);
        }
        return best;
    }

    PlayerCameraBackend::SurfaceFlowResult PlayerCameraBackend::ResolveMotionSurfaceFlow(
        const Cinema::Core::CameraPose& logicalBefore,
        const Cinema::Core::CameraPose& attempted,
        const CollisionProbeResult& initialProbe,
        bool ignoreGlobalToggle,
        bool allowCorridorNavigation) noexcept
    {
        SurfaceFlowResult result{};
        result.pose = attempted;
        if (!Cinema::Camera::ValidatePose(logicalBefore) || !Cinema::Camera::ValidatePose(attempted) ||
            !initialProbe.hit || Cinema::Core::Length(initialProbe.normal) <= 0.0001F) {
            result.trapped = true;
            return result;
        }

        constexpr std::uint32_t kMaxSurfaceIterations = 3U;
        constexpr float kMinUsefulMove = 0.25F;
        constexpr float kContinuityWeight = 0.10F;
        constexpr float kIntentWeight = 0.12F;
        constexpr float kVerticalPenalty = 0.025F;

        auto current = logicalBefore.position;
        auto remaining = Cinema::Core::Subtract(attempted.position, logicalBefore.position);
        auto probe = initialProbe;
        auto preferred = surfaceFlowActive_ ? surfaceFlowDirection_ : Cinema::Core::Vec3{};
        Cinema::Core::Vec3 lastNormal = initialProbe.normal;

        for (std::uint32_t iteration = 0U; iteration < kMaxSurfaceIterations; ++iteration) {
            ++result.iterations;
            const float remainingLength = Cinema::Core::Length(remaining);
            if (!Cinema::Core::IsFinite(remainingLength) || remainingLength <= kMinUsefulMove) break;

            if (iteration != 0U) {
                auto segmentPose = attempted;
                segmentPose.position = Cinema::Core::Add(current, remaining);
                probe = ProbeCameraCollision(current, segmentPose, false, ignoreGlobalToggle, true);
                if (!probe.hit) {
                    current = segmentPose.position;
                    result.moved = true;
                    break;
                }
            }

            const auto travelDirection = Normalize(remaining);
            if (Cinema::Core::Length(travelDirection) <= 0.0001F) break;
            const float safeTravel = std::clamp(probe.safeDistance, 0.0F, remainingLength);
            if (safeTravel > kMinUsefulMove) {
                current = Cinema::Core::Add(current, Cinema::Core::Scale(travelDirection, safeTravel));
                result.moved = true;
            }

            const float leftover = std::max(0.0F, remainingLength - safeTravel);
            if (leftover <= kMinUsefulMove) break;

            const auto candidates = Cinema::Camera::SurfaceFlowPolicy::BuildCandidates(
                remaining, probe.normal, preferred);
            if (!candidates.valid) {
                result.trapped = true;
                break;
            }
            lastNormal = candidates.orientedNormal;

            float bestScore = -1.0F;
            float bestAvailable = 0.0F;
            Cinema::Core::Vec3 bestDirection{};
            CollisionProbeResult bestProbe{};
            bool bestProbeHit = false;
            const auto desiredDirection = Normalize(remaining);
            const auto preferredDirection = Normalize(preferred);

            for (std::size_t index = 0; index < candidates.directions.size(); ++index) {
                const auto direction = Normalize(candidates.directions[index]);
                if (Cinema::Core::Length(direction) <= 0.0001F) continue;

                auto testPose = attempted;
                testPose.position = Cinema::Core::Add(current, Cinema::Core::Scale(direction, leftover));
                const auto candidateProbe = ProbeCameraCollision(current, testPose, false, ignoreGlobalToggle, true);
                const float available = candidateProbe.hit ?
                    std::clamp(candidateProbe.safeDistance, 0.0F, leftover) : leftover;
                if (available <= kMinUsefulMove) continue;

                const float intentAlignment = std::max(0.0F, Dot(direction, desiredDirection));
                const float rawContinuity = Cinema::Core::Length(preferredDirection) > 0.0001F ?
                    Dot(direction, preferredDirection) : 0.0F;
                const float continuityAlignment = std::max(0.0F, rawContinuity);
                const float reversalPenalty = rawContinuity < -0.10F ? 0.30F : 0.0F;
                const float score = available + leftover * (
                    intentAlignment * kIntentWeight +
                    continuityAlignment * kContinuityWeight -
                    reversalPenalty -
                    std::abs(direction.z) * kVerticalPenalty) -
                    static_cast<float>(index) * 0.0001F;

                if (score > bestScore) {
                    bestScore = score;
                    bestAvailable = available;
                    bestDirection = direction;
                    bestProbe = candidateProbe;
                    bestProbeHit = candidateProbe.hit;
                }
            }

            // BF7: once Surface Flow already owns a contact (or the one-step
            // solver has reached another surface), stop reasoning only about the
            // tiny remainder of this frame. Scan a bounded two-leg corridor:
            // first move tangent/away around the corner, then ask whether the
            // user's original intent becomes available again. This is the local
            // navigation behavior missing from C9C's one-step deflection.
            const auto priorNormal = Normalize(surfaceFlowNormal_);
            const auto contactNormal = Normalize(probe.normal);
            const bool normalChanged = surfaceFlowActive_ &&
                Cinema::Core::Length(priorNormal) > 0.0001F &&
                Cinema::Core::Length(contactNormal) > 0.0001F &&
                std::abs(Dot(priorNormal, contactNormal)) < 0.78F;
            const bool needsCornerPlan = normalChanged || iteration != 0U ||
                bestScore < 0.0F || bestAvailable <= kMinUsefulMove;
            if (needsCornerPlan && allowCorridorNavigation) {
                const auto corridor = FindSurfaceCornerCorridor(
                    current, remaining, probe.normal, preferred, ignoreGlobalToggle);
                if (corridor.found && Cinema::Core::Length(corridor.direction) > 0.0001F) {
                    auto routedPose = attempted;
                    routedPose.position = Cinema::Core::Add(current, Cinema::Core::Scale(corridor.direction, leftover));
                    const auto routedProbe = ProbeCameraCollision(current, routedPose, false, ignoreGlobalToggle, true);
                    const float routedAvailable = routedProbe.hit ?
                        std::clamp(routedProbe.safeDistance, 0.0F, leftover) : leftover;
                    if (routedAvailable > kMinUsefulMove) {
                        const auto oldCorridor = surfaceCorridorDirection_;
                        const bool acquired = !surfaceCorridorActive_;
                        const bool switched = surfaceCorridorActive_ &&
                            Cinema::Core::Length(oldCorridor) > 0.0001F &&
                            Dot(Normalize(oldCorridor), Normalize(corridor.direction)) < 0.50F;
                        if (switched) ++surfaceCorridorSwitchCount_;
                        ++surfaceCorridorPlanCount_;
                        surfaceCorridorActive_ = true;
                        surfaceCorridorDirection_ = corridor.direction;
                        surfaceCorridorScore_ = corridor.score;

                        bestScore = corridor.score;
                        bestAvailable = routedAvailable;
                        bestDirection = corridor.direction;
                        bestProbe = routedProbe;
                        bestProbeHit = routedProbe.hit;
                        result.corridorPlanned = true;
                        result.corridorCandidate = corridor.candidateIndex;
                        result.corridorLookAhead = corridor.lookAhead;
                        result.corridorResumeRatio = corridor.resumeClearRatio;
                        result.corridorScore = corridor.score;

                        if (acquired || switched) {
                            spdlog::info(
                                "M1_CAMERA_SURFACE_NAV state={} source=OCAMERA_PLANNER_SALVAGE mode={} reason=CONCAVE_CORNER plan={} switches={} candidate={} lookAhead={:.1f} first={:.2f} resume={:.2f} score={:.3f} direction=({:.3f},{:.3f},{:.3f})",
                                acquired ? "ACQUIRE" : "REPLAN",
                                CameraModeName(appliedMode_),
                                surfaceCorridorPlanCount_,
                                surfaceCorridorSwitchCount_,
                                corridor.candidateIndex,
                                corridor.lookAhead,
                                corridor.firstClearRatio,
                                corridor.resumeClearRatio,
                                corridor.score,
                                corridor.direction.x,
                                corridor.direction.y,
                                corridor.direction.z);
                        }
                    }
                }
            }

            if (bestScore < 0.0F || bestAvailable <= kMinUsefulMove ||
                Cinema::Core::Length(bestDirection) <= 0.0001F) {
                result.trapped = true;
                break;
            }

            current = Cinema::Core::Add(current, Cinema::Core::Scale(bestDirection, bestAvailable));
            result.moved = true;
            result.deflected = true;
            result.flowDirection = bestDirection;
            preferred = bestDirection;
            surfaceFlowDirection_ = bestDirection;

            const float unresolved = std::max(0.0F, leftover - bestAvailable);
            if (!bestProbeHit || unresolved <= kMinUsefulMove) break;

            // Another surface/corner was reached while sliding. Continue with the
            // remaining travel and let the next iteration project against the new
            // contact normal, producing crease-following instead of freeze.
            remaining = Cinema::Core::Scale(bestDirection, unresolved);
            probe = bestProbe;
            lastNormal = bestProbe.normal;
        }

        result.pose.position = current;
        result.normal = lastNormal;
        if (Cinema::Core::Length(lastNormal) > 0.0001F) surfaceFlowNormal_ = lastNormal;
        if (!Cinema::Core::IsFinite(result.pose.position)) {
            result.pose = attempted;
            result.moved = false;
            result.deflected = false;
            result.trapped = true;
        }
        return result;
    }

    void PlayerCameraBackend::ApplyRadialCollisionDistance(
        const Cinema::Core::Vec3& anchor,
        const CollisionProbeResult& probe,
        float dt,
        Cinema::Core::CameraPose& candidate) noexcept
    {
        if (!Cinema::Core::IsFinite(anchor) || !Cinema::Camera::ValidatePose(candidate)) return;
        const auto delta = Cinema::Core::Subtract(candidate.position, anchor);
        const float requestedDistance = Cinema::Core::Length(delta);
        if (!Cinema::Core::IsFinite(requestedDistance) || requestedDistance <= 0.001F) return;

        const float resolvedDistance = radialDistance_.Resolve(
            requestedDistance,
            probe.hit,
            probe.safeDistance,
            dt);
        const auto direction = Normalize(delta);
        candidate.position = Cinema::Core::Add(anchor, Cinema::Core::Scale(direction, resolvedDistance));
    }

    void PlayerCameraBackend::ApplyState(RE::FreeCameraState* state) noexcept
    {
        const auto& pose = musePovActive_ ? musePovPose_ : committed_;
        if (!state || !Cinema::Camera::ValidatePose(pose)) return;
        const auto e = Cinema::Camera::EulerFromPose(pose);
        if (!e.valid) return;
        state->translation = { e.position.x, e.position.y, e.position.z };
        state->rotation.x = e.pitch;
        state->rotation.y = e.yaw;
        if (auto* camera = RE::PlayerCamera::GetSingleton()) camera->worldFOV = pose.fovDegrees;
    }

    void PlayerCameraBackend::BeforeUpdate(RE::FreeCameraState* state) noexcept
    {
        if (!writerActive_ || !state) return;
        if (!IdentityCurrent()) { RevokeWriter(); return; }
        if (attached_ != state) {
            RestoreNativeInput();
            attached_ = state;
        }
        if (!inputCaptured_) {
            originalInputEnabled_ = state->IsInputEventHandlingEnabled();
            inputCaptured_ = true;
        }
        state->SetInputEventHandlingEnabled(false);
        if (!fovCaptured_) {
            if (auto* camera = RE::PlayerCamera::GetSingleton()) originalWorldFov_ = camera->worldFOV;
            fovCaptured_ = true;
        }
        // Muse POV is a direct cinematic render pose over the existing TFC host.
        // Do not run Orbit/Drone focus-mode seeding while the override is active.
        if (musePovActive_) {
            ApplyState(state);
            return;
        }
        Cinema::Camera::FocusSample focus{};
        if (!Cinema::Focus::FocusResolver::GetSingleton().Resolve(identity_.sceneEpoch, focus) || !EnsureMode(state, focus)) {
            Cinema::Runtime::MainThreadEventPump::GetSingleton().RequestTerminal(Cinema::Runtime::TerminalReason::Fault);
            return;
        }
        ApplyState(state);
    }

    void PlayerCameraBackend::TickRealtime(float dt) noexcept
    {
        if (!writerActive_ || !IdentityCurrent()) return;
        if (!attached_) {
            // A newly opened TFC has not reached BeforeUpdate yet. Do not keep
            // stale mouse/wheel deltas for a later burst.
            input_ = {};
            return;
        }
        if (musePovActive_) {
            input_ = {};
            ApplyState(attached_);
            return;
        }

        Cinema::Camera::FocusSample focus{};
        if (!Cinema::Focus::FocusResolver::GetSingleton().Resolve(identity_.sceneEpoch, focus) ||
            !EnsureMode(attached_, focus)) {
            Cinema::Runtime::MainThreadEventPump::GetSingleton().RequestTerminal(Cinema::Runtime::TerminalReason::Fault);
            input_ = {};
            return;
        }

        // C4 separates two physically different collision problems:
        //   RADIAL: pivot -> desired Orbit camera obstruction. Keep logical
        //           Orbit/Pan state live and clamp only rendered distance.
        //   MOTION: previous logical camera -> next logical camera crosses world
        //           geometry. Reject that translation and roll back one frame.
        // This is the missing response split from C3.
        const bool manualInputActive = HasManualCameraInput(input_);
        const bool editorInteractionHold = input_.editorInteractionHold;
        const auto assistBeforeInput = modes_.AutoMotionAssistState();
        if (manualInputActive && (assistBeforeInput.requestPending || assistBeforeInput.active)) {
            modes_.CancelAutoMotionAssistPreservePose();
            spdlog::info(
                "M1_AUTOMOTION_ASSIST state=CANCEL owner=USER primary={} helper=MOVE sequence={} posePreserved=1",
                AutoMotionAxisName(assistBeforeInput.primaryAxis), assistBeforeInput.sequence);
        }
        modes_.SetRefocusVisibilityUserOverride(
            manualInputActive || editorInteractionHold || refocusVisibilityUserOverride_);
        if ((manualInputActive || editorInteractionHold) &&
            refocusVisibilityState_ != RefocusVisibilityState::Visible &&
            refocusVisibilityState_ != RefocusVisibilityState::OccludedPending) {
            modes_.SetRefocusVisibilityAutoMotionHold(true);
        }
        const auto logicalBefore = modes_.CurrentPose();
        // A loading door can move Player/Focus tens of thousands of units
        // between adjacent frames without changing Cinema's scene epoch.
        // Re-anchor BEFORE Orbit smoothing and collision; neither native TFC
        // translation nor the previous cell's collision contacts may persist.
        if(modes_.ReanchorDiscontinuousFocus(focus)){
            const auto oldRoot=logicalBefore.position;
            ResetCollisionResponse();
            ResetRefocusVisibility();
            committed_=modes_.CurrentPose();
            const auto diff=Cinema::Core::Length(
                Cinema::Core::Subtract(committed_.position,focus.position));
            spdlog::warn("M1_CAMERA_CELL_REANCHOR state=COMMITTED mode={} prevPose=({:.2f},{:.2f},{:.2f}) focus=({:.2f},{:.2f},{:.2f}) newPose=({:.2f},{:.2f},{:.2f}) distance={:.2f} writer={} nativeActorTeleport=0 collisionHistory=RESET",
                CameraModeName(appliedMode_),oldRoot.x,oldRoot.y,oldRoot.z,
                focus.position.x,focus.position.y,focus.position.z,
                committed_.position.x,committed_.position.y,committed_.position.z,
                diff,identity_.writerEpoch);
            ApplyState(attached_);
        }
        const auto autoBefore = modes_.AutoMotionSnapshot();
        auto candidate = modes_.Tick(dt, focus, input_, tuning_, autoMotion_);
        Cinema::Camera::RadialNormalizationSnapshot radialNormalization{};
        if (modes_.ConsumeRadialNormalization(radialNormalization)) {
            spdlog::info(
                "M1_AUTOMOTION_RADIAL_REBASE state=NORMALIZED baseBefore={:.2f} targetBefore={:.2f} moveBefore={:.2f} composedCurrent={:.2f} composedTarget={:.2f} baseAfter={:.2f} targetAfter={:.2f} moveAfter={:.2f} count={} posePreserved=1",
                radialNormalization.baseBefore, radialNormalization.targetBefore, radialNormalization.moveBefore,
                radialNormalization.composedCurrent, radialNormalization.composedTarget, radialNormalization.baseAfter,
                radialNormalization.targetAfter, radialNormalization.moveAfter, radialNormalization.count);
        }
        const auto autoAfter = modes_.AutoMotionSnapshot();

        // BF11 cooperative hand-back. The primary Orbit axis stayed paused while
        // transient Move translated radially. Once the preflighted helper target
        // is reached, fold that displacement into the Orbit base and return the
        // same original Orbit direction on the next tick. A helper timeout falls
        // back to the configured BOUNCE rather than invoking Re-Focus.
        auto assistAfterTick = modes_.AutoMotionAssistState();
        if (!editorInteractionHold && assistAfterTick.active && assistAfterTick.targetReached) {
            const bool reached = std::abs(assistAfterTick.targetOffset - assistAfterTick.offset) <=
                Cinema::Camera::AutoMotionAssistPolicy::kTargetEpsilon * 2.0F;
            modes_.CompleteAutoMotionAssist(!reached);
            spdlog::info(
                "M1_AUTOMOTION_ASSIST state={} primary={} helper=MOVE direction={} sequence={} offset={:.2f} target={:.2f} elapsed={:.2f} action={}",
                reached ? "HAND_BACK" : "FAILED",
                AutoMotionAxisName(assistAfterTick.primaryAxis),
                AutoMoveDirectionName(assistAfterTick.helperDirection),
                assistAfterTick.sequence, assistAfterTick.offset, assistAfterTick.targetOffset,
                assistAfterTick.elapsedSeconds, reached ? "RESUME_PRIMARY" : "BOUNCE_PRIMARY");
            assistAfterTick = modes_.AutoMotionAssistState();
        }

        // BF10 composition Re-Focus handoff. The temporary Pan correction is
        // folded into base Pan inside OrbitMode once rendered framing is healthy;
        // external Auto Motion commands/runtime remain intact and resume next tick.
        const float refocusRelease = std::min(
            std::clamp(autoMotion_.refocus.softFrameThreshold, 0.05F, 4.0F),
            std::clamp(autoMotion_.refocus.releaseFrameThreshold, 0.0F, 2.0F));
        if (autoMotion_.refocus.enabled && !manualInputActive && !editorInteractionHold &&
            !refocusVisibilityUserOverride_ && autoBefore.refocusActive && !autoAfter.refocusActive &&
            autoAfter.refocusFrameError <= refocusRelease + 0.0001F) {
            spdlog::info(
                "M1_AUTOMOTION_REFOCUS state=COMMIT reason=FRAME_RECOVERED error={:.3f} release={:.3f} autoSpatial=RESUME_NEXT_TICK",
                autoAfter.refocusFrameError, refocusRelease);
        }

        // BF9 Camera Authority Arbiter. OCamera's director established the core
        // ownership lesson: automatic targets have one owner and lower-level
        // motion must not keep rewriting the camera once a higher-priority
        // framing decision takes over. Cinema applies that rule explicitly:
        // USER > REFOCUS > SURFACE_NAV > AUTO_MOTION. Collision probes remain
        // physical safety gates under every owner; only navigation/intent yields.
        const bool refocusVisibilityOwns =
            refocusVisibilityState_ == RefocusVisibilityState::Searching ||
            refocusVisibilityState_ == RefocusVisibilityState::Recovering ||
            refocusVisibilityState_ == RefocusVisibilityState::ClearLock ||
            refocusVisibilityState_ == RefocusVisibilityState::Releasing;
        const auto previousAuthority = cameraAuthorityOwner_;
        // BF10 keeps USER authority through the existing visibility user-idle
        // hysteresis window. Sparse mouse deltas must not let Re-Focus steal a
        // frame between physical input events.
        const bool manualAuthorityActive =
            manualInputActive || editorInteractionHold || refocusVisibilityUserOverride_;
        cameraAuthorityOwner_ = Cinema::Camera::CameraAuthorityPolicy::Decide(
            manualAuthorityActive,
            autoMotion_.refocus.enabled,
            autoAfter.refocusActive,
            autoAfter.refocusFrameError,
            refocusVisibilityOwns,
            surfaceCorridorActive_ || surfaceFlowActive_);
        const bool refocusFramingAuthority =
            cameraAuthorityOwner_ == Cinema::Camera::CameraAuthorityPolicy::Owner::Refocus;
        const bool allowSurfaceNavigation =
            Cinema::Camera::CameraAuthorityPolicy::AllowSurfaceNavigation(cameraAuthorityOwner_);

        if (cameraAuthorityOwner_ != previousAuthority) {
            const char* reason = cameraAuthorityOwner_ == Cinema::Camera::CameraAuthorityPolicy::Owner::User ?
                (editorInteractionHold && !manualInputActive ? "EDITOR_INTERACTION_HOLD" : "MANUAL_INPUT") :
                (cameraAuthorityOwner_ == Cinema::Camera::CameraAuthorityPolicy::Owner::Refocus ?
                    (Cinema::Camera::CameraAuthorityPolicy::AimOutsideFrame(autoAfter.refocusFrameError) ?
                        "FRAME_EXIT" : (refocusVisibilityOwns ? "VISIBILITY_RECOVERY" : "REFOCUS_ACTIVE")) :
                    (previousAuthority == Cinema::Camera::CameraAuthorityPolicy::Owner::Refocus ?
                        "FRAME_RECOVERED" : "LOWER_PRIORITY_RESUME"));
            if (cameraAuthorityOwner_ == Cinema::Camera::CameraAuthorityPolicy::Owner::Refocus ||
                cameraAuthorityOwner_ == Cinema::Camera::CameraAuthorityPolicy::Owner::User) {
                ++cameraAuthorityPreemptCount_;
                spdlog::info(
                    "M1_CAMERA_AUTHORITY state=PREEMPT owner={} previous={} reason={} frameError={:.3f} preempts={}",
                    CameraAuthorityName(cameraAuthorityOwner_), CameraAuthorityName(previousAuthority), reason,
                    autoAfter.refocusFrameError, cameraAuthorityPreemptCount_);
            } else {
                spdlog::info(
                    "M1_CAMERA_AUTHORITY state=RELEASE owner={} previous={} reason={} frameError={:.3f}",
                    CameraAuthorityName(cameraAuthorityOwner_), CameraAuthorityName(previousAuthority), reason,
                    autoAfter.refocusFrameError);
            }
        }

        if (refocusFramingAuthority) {
            const auto assist = modes_.AutoMotionAssistState();
            if (assist.requestPending || assist.active) {
                modes_.CancelAutoMotionAssistPreservePose();
                spdlog::info(
                    "M1_AUTOMOTION_ASSIST state=CANCEL owner=REFOCUS primary={} helper=MOVE sequence={} posePreserved=1",
                    AutoMotionAxisName(assist.primaryAxis), assist.sequence);
            }
        }

        // Re-Focus framing authority cancels sticky collision routes immediately.
        // The physical collision solver still clips/deflects unsafe poses, but it
        // may not choose a new around-corner route until Re-Focus releases.
        if (refocusFramingAuthority && (surfaceCorridorActive_ || surfaceFlowActive_)) {
            if (surfaceCorridorActive_) {
                spdlog::info(
                    "M1_CAMERA_SURFACE_NAV state=SUSPEND mode={} reason=REFOCUS_PREEMPT plans={} switches={} frameError={:.3f}",
                    CameraModeName(appliedMode_), surfaceCorridorPlanCount_, surfaceCorridorSwitchCount_,
                    autoAfter.refocusFrameError);
            }
            surfaceCorridorActive_ = false;
            surfaceCorridorDirection_ = {};
            surfaceCorridorScore_ = 0.0F;
            surfaceFlowActive_ = false;
            surfaceFlowDirection_ = {};
            surfaceFlowNormal_ = {};
            modes_.SetSurfaceFlowOwnership(false);
        }

        if (autoBefore.fov != Cinema::Camera::AutoMotionDirection::Off &&
            (autoBefore.fov != autoAfter.fov || autoBefore.fovStopped != autoAfter.fovStopped)) {
            const char* action = autoAfter.fovStopped ? "STOP" :
                (autoAfter.fov == Cinema::Camera::AutoMotionDirection::Negative ? "BOUNCE_TO_NARROW" :
                    (autoAfter.fov == Cinema::Camera::AutoMotionDirection::Positive ? "BOUNCE_TO_WIDE" : "OFF"));
            spdlog::info(
                "M1_AUTOMOTION_FOV_TIMER state=EDGE from={} to={} limiter={} timer={:.2f} action={}",
                AutoFovDirectionName(autoBefore.fov),
                AutoFovDirectionName(autoAfter.fov),
                autoMotion_.fov.limiter == Cinema::Camera::AutoMotionLimiter::Bounce ? "BOUNCE" :
                    (autoMotion_.fov.limiter == Cinema::Camera::AutoMotionLimiter::Stop ? "STOP" : "OFF"),
                autoMotion_.fov.range,
                action);
        }
        if (!autoBefore.refocusWaiting && autoAfter.refocusWaiting) {
            spdlog::info(
                "M1_AUTOMOTION_REFOCUS state=ARMED error={:.3f} soft={:.2f} delay={:.2f}",
                autoAfter.refocusFrameError, autoMotion_.refocus.softFrameThreshold, autoMotion_.refocus.delaySeconds);
        }
        if (!autoBefore.refocusActive && autoAfter.refocusActive) {
            spdlog::info(
                "M1_AUTOMOTION_REFOCUS state=ENTER reason={} error={:.3f} soft={:.2f} hard={:.2f} delay={:.2f} smooth={:.2f}",
                autoAfter.refocusHardTrigger ? "HARD_DISTANCE" : "TIME_OUTSIDE",
                autoAfter.refocusFrameError, autoMotion_.refocus.softFrameThreshold,
                autoMotion_.refocus.hardFrameThreshold, autoMotion_.refocus.delaySeconds,
                autoMotion_.refocus.smoothTimeSeconds);
        }
        if (autoBefore.refocusActive && !autoAfter.refocusActive) {
            spdlog::info(
                "M1_AUTOMOTION_REFOCUS state=RELEASE error={:.3f} release={:.2f}",
                autoAfter.refocusFrameError, autoMotion_.refocus.releaseFrameThreshold);
        }
        if (autoBefore.refocusWaiting && !autoAfter.refocusWaiting && !autoAfter.refocusActive) {
            spdlog::info(
                "M1_AUTOMOTION_REFOCUS state=DISARMED error={:.3f}", autoAfter.refocusFrameError);
        }

        const bool moveAimBoundaryEdge = modes_.ConsumeAutoMoveAimBoundaryEdge();
        if (autoBefore.move != Cinema::Camera::AutoMotionDirection::Off &&
            (autoBefore.move != autoAfter.move || autoBefore.moveStopped != autoAfter.moveStopped)) {
            const char* action = autoAfter.moveStopped ? "STOP" :
                (autoAfter.move == Cinema::Camera::AutoMotionDirection::Negative ? "BOUNCE_TO_CLOSER" :
                    (autoAfter.move == Cinema::Camera::AutoMotionDirection::Positive ? "BOUNCE_TO_AWAY" : "OFF"));
            spdlog::info(
                "M1_AUTOMOTION_MOVE_TIMER state=EDGE from={} to={} limiter={} timer={:.2f} action={}",
                AutoMoveDirectionName(autoBefore.move), AutoMoveDirectionName(autoAfter.move),
                autoMotion_.move.limiter == Cinema::Camera::AutoMotionLimiter::Bounce ? "BOUNCE" :
                    (autoMotion_.move.limiter == Cinema::Camera::AutoMotionLimiter::Stop ? "STOP" : "OFF"),
                autoMotion_.move.range, action);
        }

        const bool aimBoundaryEdge = modes_.ConsumeAutoZoomAimBoundaryEdge();
        if (aimBoundaryEdge) {
            const auto after = modes_.AutoMotionSnapshot();
            spdlog::info(
                "M1_AUTOMOTION_ZOOM_BOUNDARY state=HIT direction=IN boundary=AIM_ENVELOPE source=FOCUS_POINT safe=42.00 limiter={} action={}",
                autoMotion_.zoom.limiter == Cinema::Camera::AutoMotionLimiter::Bounce ? "BOUNCE" : "STOP",
                after.zoomStopped ? "STOP" :
                    (after.zoom == Cinema::Camera::AutoMotionDirection::Positive ? "BOUNCE_TO_OUT" : "HOLD"));
        }

        const bool bounceEscapeActive = modes_.BounceEscapeActive();
        if (bounceEscapeActive != bounceEscapeLogged_) {
            spdlog::info(
                "M1_AUTOMOTION_BOUNCE_ESCAPE state={} mode={} policy=CONTINUOUS_TANGENT_SEARCH",
                bounceEscapeActive ? "SEARCH" : "CLEAR",
                CameraModeName(appliedMode_));
            bounceEscapeLogged_ = bounceEscapeActive;
        }

        bool rawCollision = false;
        bool motionCollision = false;
        bool radialCollision = false;
        bool zoomLimiterBoundaryHit = false;
        bool moveLimiterBoundaryHit = false;

        // C11: Auto Move COLLISION owns an independent motion-sweep boundary.
        // Probe only this frame's Move delta (base-with-previous-offset ->
        // base-with-current-offset) so simultaneous Orbit/Pan cannot steal Move
        // ownership. The limiter remains active even when global collision is OFF.
        if (!editorInteractionHold && !refocusFramingAuthority && modes_.AutoMoveCollisionProbeRequired(autoMotion_.move) &&
            modes_.AutoMoveProbeValid() && Cinema::Camera::ValidatePose(candidate)) {
            const auto moveStart = modes_.AutoMoveProbeStart();
            const float moveDistance = Cinema::Core::Length(Cinema::Core::Subtract(candidate.position, moveStart));
            if (moveDistance > 0.001F) {
                auto moveStartPose = candidate;
                moveStartPose.position = moveStart;
                const auto moveProbe = ProbeCameraCollision(moveStart, candidate, false, true);
                moveLimiterBoundaryHit = moveProbe.hit;
                const auto moveTransition = autoMoveLimiterContact_.Update(moveProbe.hit, kCollisionClearConfirmFrames);
                if (moveProbe.hit) {
                    const auto beforeCollision = modes_.AutoMotionSnapshot();
                    if (moveTransition == CameraCollisionPolicy::ContactTransition::Hit) {
                        modes_.ResolveAutoMoveCollisionBoundary(autoMotion_.move);
                    }
                    const auto flow = ResolveMotionSurfaceFlow(
                        moveStartPose, candidate, moveProbe, true, allowSurfaceNavigation);
                    const auto safePosition = (flow.moved || flow.deflected) ? flow.pose.position : moveStart;
                    candidate = modes_.CommitAutoMoveCollisionPose(safePosition, candidate.fovDegrees);
                    const auto afterCollision = modes_.AutoMotionSnapshot();
                    if (moveTransition == CameraCollisionPolicy::ContactTransition::Hit) {
                        const char* action = afterCollision.moveStopped ? "STOP" :
                            (afterCollision.move == Cinema::Camera::AutoMotionDirection::Negative ? "BOUNCE_TO_CLOSER" :
                                (afterCollision.move == Cinema::Camera::AutoMotionDirection::Positive ? "BOUNCE_TO_AWAY" : "HOLD"));
                        spdlog::info(
                            "M1_AUTOMOTION_MOVE_BOUNDARY state=HIT direction={} boundary=WORLD limiter={} action={} globalCollision={} layer={} response={} holdPrevious=0 stateRollback=0",
                            AutoMoveDirectionName(beforeCollision.move),
                            autoMotion_.move.limiter == Cinema::Camera::AutoMotionLimiter::Bounce ? "BOUNCE" : "STOP",
                            action, tuning_.cameraCollisionEnabled ? 1 : 0, moveProbe.layer,
                            flow.deflected ? "DEFLECT" : (flow.moved ? "SLIDE" : "HOLD_SAFE"));
                    }
                } else if (moveTransition == CameraCollisionPolicy::ContactTransition::Clear) {
                    spdlog::info(
                        "M1_AUTOMOTION_MOVE_BOUNDARY state=CLEAR boundary=WORLD globalCollision={}",
                        tuning_.cameraCollisionEnabled ? 1 : 0);
                }
            }
        } else {
            autoMoveLimiterContact_.Reset();
        }

        // C11 boundary ordering: a CLOSER frame can reach the AIM envelope and
        // world geometry at once. The world sweep above is physically nearer and
        // wins. Only a clear Move corridor commits the deferred AIM BOUNCE/STOP.
        if (!editorInteractionHold && !refocusFramingAuthority && moveAimBoundaryEdge && !moveLimiterBoundaryHit) {
            modes_.ResolveAutoMoveCollisionBoundary(autoMotion_.move);
            const auto after = modes_.AutoMotionSnapshot();
            spdlog::info(
                "M1_AUTOMOTION_MOVE_BOUNDARY state=HIT direction=CLOSER boundary=AIM_ENVELOPE source=FOCUS_POINT safe=42.00 limiter={} action={}",
                autoMotion_.move.limiter == Cinema::Camera::AutoMotionLimiter::Bounce ? "BOUNCE" : "STOP",
                after.moveStopped ? "STOP" :
                    (after.move == Cinema::Camera::AutoMotionDirection::Positive ? "BOUNCE_TO_AWAY" : "HOLD"));
        }

        // C9B: Auto Zoom COLLISION is a radial requested-distance boundary. It
        // is evaluated before the global rendered-collision response and never
        // routes through translation rollback / dominant-axis attribution. The
        // probe is intentionally independent from the global collision toggle.
        if (!editorInteractionHold && !refocusFramingAuthority && !aimBoundaryEdge && modes_.AutoZoomCollisionProbeRequired(autoMotion_.zoom) &&
            Cinema::Camera::ValidatePose(candidate)) {
            const auto zoomAnchor = modes_.CollisionAnchor();
            const float requestedBefore = modes_.RequestedOrbitDistance();
            const float currentBefore = modes_.CurrentOrbitDistance();
            const float moveOffsetBefore = modes_.AutoMoveOffset();
            const auto zoomProbe = ProbeCameraCollision(zoomAnchor, candidate, true, true);
            const float zoomOwnedSafe = modes_.ZoomOwnedSafeDistance(zoomProbe.safeDistance);
            zoomLimiterBoundaryHit = zoomProbe.hit && zoomOwnedSafe < currentBefore - 0.001F;

            if (zoomLimiterBoundaryHit) {
                candidate = modes_.ResolveAutoZoomCollision(
                    autoMotion_.zoom, zoomProbe.safeDistance, candidate.fovDegrees);
                const auto after = modes_.AutoMotionSnapshot();
                const char* action = after.zoomStopped ? "STOP" :
                    (after.zoom == Cinema::Camera::AutoMotionDirection::Negative ? "BOUNCE_TO_IN" : "HOLD");
                const auto limiterTransition = autoMotionLimiterContact_.Update(true, kCollisionClearConfirmFrames);
                if (limiterTransition != CameraCollisionPolicy::ContactTransition::None) {
                    spdlog::info(
                        "M1_AUTOMOTION_ZOOM_BOUNDARY state=HIT direction=OUT limiter={} requested={:.2f} safe={:.2f} composedSafe={:.2f} moveOffset={:.2f} action={} globalCollision={} layer={}",
                        autoMotion_.zoom.limiter == Cinema::Camera::AutoMotionLimiter::Bounce ? "BOUNCE" : "STOP",
                        requestedBefore,
                        zoomOwnedSafe,
                        zoomProbe.safeDistance,
                        moveOffsetBefore,
                        action,
                        tuning_.cameraCollisionEnabled ? 1 : 0,
                        zoomProbe.layer);
                }
            } else {
                const auto limiterTransition = autoMotionLimiterContact_.Update(false, kCollisionClearConfirmFrames);
                if (limiterTransition == CameraCollisionPolicy::ContactTransition::Clear) {
                    spdlog::info(
                        "M1_AUTOMOTION_ZOOM_BOUNDARY state=CLEAR direction=OUT globalCollision={}",
                        tuning_.cameraCollisionEnabled ? 1 : 0);
                }
            }
        } else {
            // BOUNCE immediately changes runtime direction to IN; STOP halts the
            // runtime. Do not keep a stale radial limiter latch after ownership
            // leaves OUT so a later explicit OUT command can acquire a fresh hit.
            autoMotionLimiterContact_.Reset();
        }

        if (tuning_.cameraCollisionEnabled && Cinema::Camera::ValidatePose(candidate)) {
            if (IsOrbitFamily(appliedMode_)) {
                auto radialAnchor = modes_.CollisionAnchor();
                const auto radialProbe = ProbeCameraCollision(radialAnchor, candidate, true);

                if (radialProbe.hit) {
                    // BF8: a pivot->camera obstruction is not only a distance
                    // problem. BF7 incorrectly put around-corner planning behind
                    // MOTION collision, while the actual Orbit failure in runtime
                    // is overwhelmingly RADIAL. Preserve the requested tangential
                    // orbit intent, clamp to the near-side surface first, then
                    // route that intent along a validated local corridor.
                    radialCollision = true;
                    rawCollision = true;
                    const auto desiredBeforeRadial = candidate.position;
                    const auto rawIntent = Cinema::Camera::ValidatePose(logicalBefore) ?
                        Cinema::Core::Subtract(desiredBeforeRadial, logicalBefore.position) : Cinema::Core::Vec3{};
                    const auto radialAxis = Normalize(Cinema::Core::Subtract(desiredBeforeRadial, radialAnchor));
                    const auto tangentialIntent = Cinema::Camera::SurfaceFlowPolicy::ProjectOntoPlane(rawIntent, radialAxis);
                    const float tangentialStep = Cinema::Core::Length(tangentialIntent);

                    const bool wasRestricted = radialDistance_.restricted;
                    ApplyRadialCollisionDistance(radialAnchor, radialProbe, dt, candidate);
                    if (!wasRestricted) {
                        spdlog::info(
                            "M1_CAMERA_COLLISION_RADIAL state=CLAMP mode={} requested={:.2f} safe={:.2f} layer={}",
                            CameraModeName(appliedMode_),
                            Cinema::Core::Length(Cinema::Core::Subtract(modes_.CurrentPose().position, radialAnchor)),
                            radialProbe.safeDistance,
                            radialProbe.layer);
                    }

                    // BF11 cooperative Auto Motion runs before creative Surface
                    // Navigation. A radial Orbit BOUNCE edge may hand the ball to
                    // transient Move, which probes CLOSER/AWAY lanes and shifts the
                    // radius without touching the user's configured Auto Move state.
                    bool autoAssistOwnsRadial = false;
                    const auto assistRequest = modes_.AutoMotionAssistRequestState();
                    if (assistRequest.valid) {
                        const float assistStartRadius = Cinema::Core::Length(
                            Cinema::Core::Subtract(desiredBeforeRadial, radialAnchor));
                        if (allowSurfaceNavigation && tangentialStep > 0.20F && Cinema::Camera::ValidatePose(candidate)) {
                            const auto assistPlan = FindOrbitMoveAssist(
                                radialAnchor, candidate.position, tangentialIntent, assistStartRadius, radialProbe.safeDistance);
                            if (assistPlan.found && modes_.BeginAutoMoveAssist(
                                    assistRequest, assistPlan.helperDirection, assistPlan.targetRadius)) {
                                autoAssistOwnsRadial = true;
                                spdlog::info(
                                    "M1_AUTOMOTION_ASSIST state=HANDOFF primary={} helper=MOVE direction={} sequence={} reason=RADIAL_BLOCK targetRadius={:.2f} delta={:.2f} tangent={:.2f} radial={:.2f} score={:.3f} action=HOLD_PRIMARY",
                                    AutoMotionAxisName(assistRequest.primaryAxis),
                                    AutoMoveDirectionName(assistPlan.helperDirection),
                                    assistRequest.sequence, assistPlan.targetRadius, assistPlan.probeDistance,
                                    assistPlan.tangentClearRatio, assistPlan.radialClearRatio, assistPlan.score);
                            } else {
                                modes_.CompleteAutoMotionAssist(true);
                                spdlog::info(
                                    "M1_AUTOMOTION_ASSIST state=FAILED primary={} helper=MOVE sequence={} reason=NO_RADIAL_PASS action=BOUNCE_PRIMARY",
                                    AutoMotionAxisName(assistRequest.primaryAxis), assistRequest.sequence);
                            }
                        } else {
                            modes_.CompleteAutoMotionAssist(true);
                            spdlog::info(
                                "M1_AUTOMOTION_ASSIST state=FAILED primary={} helper=MOVE sequence={} reason=NO_TANGENTIAL_INTENT action=BOUNCE_PRIMARY",
                                AutoMotionAxisName(assistRequest.primaryAxis), assistRequest.sequence);
                        }
                    }
                    const auto assistNow = modes_.AutoMotionAssistState();
                    autoAssistOwnsRadial = autoAssistOwnsRadial || assistNow.active || assistNow.requestPending;

                    // Pure zoom/dolly has no tangential intent and must remain a
                    // radial clamp. Orbit/Pan intent gets a chance to flow around
                    // the blocking edge only when cooperative Move did not own the
                    // pass or could not find a valid radial lane.
                    if (!autoAssistOwnsRadial && allowSurfaceNavigation && tangentialStep > 0.20F && Cinema::Camera::ValidatePose(candidate)) {
                        const auto preferred = surfaceCorridorActive_ ?
                            surfaceCorridorDirection_ : surfaceFlowDirection_;
                        const auto corridor = FindRadialSurfaceCorridor(
                            radialAnchor,
                            candidate.position,
                            tangentialIntent,
                            radialProbe.normal,
                            preferred,
                            false);
                        if (corridor.found && Cinema::Core::Length(corridor.direction) > 0.0001F) {
                            const float frameStep = std::min(tangentialStep, 12.0F);
                            auto routedPose = candidate;
                            routedPose.position = Cinema::Core::Add(
                                candidate.position,
                                Cinema::Core::Scale(corridor.direction, frameStep));
                            const auto routeRadial = ProbeCameraCollision(
                                radialAnchor, routedPose, true, false, true);
                            const float routeRadius = Cinema::Core::Length(
                                Cinema::Core::Subtract(routedPose.position, radialAnchor));
                            const float framingFloor = Cinema::Camera::RefocusClearancePolicy::RecoveryFramingFloor(routeRadius);
                            bool routeUsable = Cinema::Core::IsFinite(routeRadius) && routeRadius > 0.001F;
                            if (routeUsable && routeRadial.hit) {
                                // Keep walking the near side of the wall until the
                                // look-ahead corridor reaches open radial sight.
                                // Never commit a behind-wall intermediate pose: clip
                                // this frame's routed target to the same safe radial
                                // shell first, with the frozen OCamera framing floor.
                                routeUsable = routeRadial.safeDistance >= framingFloor;
                                if (routeUsable) {
                                    const auto routeDirection = Normalize(
                                        Cinema::Core::Subtract(routedPose.position, radialAnchor));
                                    routedPose.position = Cinema::Core::Add(
                                        radialAnchor, Cinema::Core::Scale(routeDirection, routeRadial.safeDistance));
                                }
                            }
                            if (routeUsable) {
                                const auto routeMotion = ProbeCameraCollision(
                                    candidate.position, routedPose, false, false, true);
                                routeUsable = !routeMotion.hit;
                            }
                            if (routeUsable) {
                                const auto previousCorridor = surfaceCorridorDirection_;
                                const bool acquired = !surfaceCorridorActive_;
                                const bool switched = surfaceCorridorActive_ &&
                                    Cinema::Core::Length(previousCorridor) > 0.0001F &&
                                    Dot(Normalize(previousCorridor), Normalize(corridor.direction)) < 0.50F;
                                if (switched) ++surfaceCorridorSwitchCount_;
                                ++surfaceCorridorPlanCount_;
                                surfaceCorridorActive_ = true;
                                surfaceCorridorDirection_ = corridor.direction;
                                surfaceCorridorScore_ = corridor.score;
                                surfaceFlowActive_ = true;
                                surfaceFlowDirection_ = corridor.direction;
                                surfaceFlowNormal_ = radialProbe.normal;
                                modes_.SetSurfaceFlowOwnership(true);
                                candidate = modes_.CommitSurfaceFlowPose(
                                    routedPose.position, radialProbe.normal, candidate.fovDegrees);

                                // Re-check after the logical Orbit rebase. The
                                // corridor steers around the edge but never bypasses
                                // the core radial collision channel.
                                radialAnchor = modes_.CollisionAnchor();
                                const auto routedRadial = ProbeCameraCollision(
                                    radialAnchor, candidate, true, false, true);
                                ApplyRadialCollisionDistance(radialAnchor, routedRadial, dt, candidate);
                                radialCollision = routedRadial.hit;
                                rawCollision = rawCollision || radialCollision;

                                if (acquired || switched) {
                                    spdlog::info(
                                        "M1_CAMERA_SURFACE_NAV state={} source=OCAMERA_RADIAL_CORRIDOR mode={} reason=RADIAL_BLOCK plan={} switches={} candidate={} lookAhead={:.1f} first={:.2f} radial={:.2f} resume={:.2f} score={:.3f} step={:.2f} direction=({:.3f},{:.3f},{:.3f})",
                                        acquired ? "ACQUIRE" : "REPLAN",
                                        CameraModeName(appliedMode_),
                                        surfaceCorridorPlanCount_,
                                        surfaceCorridorSwitchCount_,
                                        corridor.candidateIndex,
                                        corridor.lookAhead,
                                        corridor.firstClearRatio,
                                        corridor.radialClearRatio,
                                        corridor.resumeClearRatio,
                                        corridor.score,
                                        frameStep,
                                        corridor.direction.x,
                                        corridor.direction.y,
                                        corridor.direction.z);
                                }
                            }
                        }
                    }
                } else {
                    const auto assistRequest = modes_.AutoMotionAssistRequestState();
                    if (assistRequest.valid) {
                        modes_.CompleteAutoMotionAssist(false);
                        spdlog::info(
                            "M1_AUTOMOTION_ASSIST state=CANCEL primary={} helper=MOVE sequence={} reason=RADIAL_ALREADY_CLEAR action=RESUME_PRIMARY",
                            AutoMotionAxisName(assistRequest.primaryAxis), assistRequest.sequence);
                    }
                    // A clear radial corridor means a camera/pivot translation can
                    // be tested independently. This catches Pan/Drone-style wall
                    // crossing without reclassifying a normal radial clamp as a
                    // motion collision on the next frame.
                    if (Cinema::Camera::ValidatePose(logicalBefore) &&
                        Cinema::Core::Length(Cinema::Core::Subtract(candidate.position, logicalBefore.position)) > 0.001F) {
                        const auto motionProbe = ProbeCameraCollision(logicalBefore.position, candidate, false);
                        if (motionProbe.hit) {
                            motionCollision = true;
                            rawCollision = true;
                            const auto attempted = candidate.position;
                            const auto flow = ResolveMotionSurfaceFlow(
                                logicalBefore, candidate, motionProbe, false, allowSurfaceNavigation);

                            if (flow.moved || flow.deflected) {
                                const bool enteringFlow = !surfaceFlowActive_;
                                surfaceFlowActive_ = true;
                                                        modes_.SetSurfaceFlowOwnership(true);
                                candidate = modes_.CommitSurfaceFlowPose(
                                    flow.pose.position, flow.normal, candidate.fovDegrees);
                                if (Cinema::Core::Length(flow.flowDirection) > 0.0001F) {
                                    surfaceFlowDirection_ = flow.flowDirection;
                                }
                                if (enteringFlow) {
                                    spdlog::info(
                                        "M1_CAMERA_SURFACE_FLOW state=ENTER mode={} response={} iterations={} corridor={} lookAhead={:.1f} resume={:.2f} attempted=({:.2f},{:.2f},{:.2f}) resolved=({:.2f},{:.2f},{:.2f}) normal=({:.3f},{:.3f},{:.3f}) flow=({:.3f},{:.3f},{:.3f}) holdPrevious=0 stateRollback=0",
                                        CameraModeName(appliedMode_),
                                        flow.corridorPlanned ? "AROUND_CORNER" : (flow.deflected ? "DEFLECT" : (flow.trapped ? "ADVANCE_TO_SAFE" : "SLIDE")),
                                        flow.iterations,
                                        flow.corridorPlanned ? 1 : 0,
                                        flow.corridorLookAhead,
                                        flow.corridorResumeRatio,
                                        attempted.x, attempted.y, attempted.z,
                                        candidate.position.x, candidate.position.y, candidate.position.z,
                                        flow.normal.x, flow.normal.y, flow.normal.z,
                                        surfaceFlowDirection_.x, surfaceFlowDirection_.y, surfaceFlowDirection_.z);
                                }
                            } else {
                                // Last resort only: no tangent/crease degree of freedom was
                                // found. Preserve C4 rollback as a fail-safe rather than the
                                // default response to every wall contact.
                                candidate = modes_.ReconcileMotionCollision(candidate.fovDegrees);
                                if (!collisionContact_.active && Cinema::Camera::ValidatePose(candidate)) {
                                    spdlog::warn(
                                        "M1_CAMERA_SURFACE_FLOW state=TRAPPED mode={} response=HOLD_LAST_RESORT attempted=({:.2f},{:.2f},{:.2f}) holdPrevious=1 stateRollback=1",
                                        CameraModeName(appliedMode_), attempted.x, attempted.y, attempted.z);
                                }
                            }

                            // Surface-routed Orbit state can still have a radial pivot->camera
                            // obstruction. Resolve that independently as rendered distance.
                            radialAnchor = modes_.CollisionAnchor();
                            const auto routedRadialProbe = ProbeCameraCollision(radialAnchor, candidate, true);
                            radialCollision = routedRadialProbe.hit;
                            rawCollision = rawCollision || radialCollision;
                            const bool wasRestricted = radialDistance_.restricted;
                            ApplyRadialCollisionDistance(radialAnchor, routedRadialProbe, dt, candidate);
                            if (routedRadialProbe.hit && !wasRestricted) {
                                spdlog::info(
                                    "M1_CAMERA_COLLISION_RADIAL state=CLAMP mode={} requested={:.2f} safe={:.2f} layer={}",
                                    CameraModeName(appliedMode_),
                                    Cinema::Core::Length(Cinema::Core::Subtract(modes_.CurrentPose().position, radialAnchor)),
                                    routedRadialProbe.safeDistance,
                                    routedRadialProbe.layer);
                            }
                        } else {
                            const bool wasRestricted = radialDistance_.restricted;
                            ApplyRadialCollisionDistance(radialAnchor, radialProbe, dt, candidate);
                            if (wasRestricted && !radialDistance_.restricted) {
                                spdlog::info(
                                    "M1_CAMERA_COLLISION_RADIAL state=RELEASED mode={} restoredDistance={:.2f}",
                                    CameraModeName(appliedMode_), radialDistance_.distance);
                            }
                        }
                    } else {
                        const bool wasRestricted = radialDistance_.restricted;
                        ApplyRadialCollisionDistance(radialAnchor, radialProbe, dt, candidate);
                        if (wasRestricted && !radialDistance_.restricted) {
                            spdlog::info(
                                "M1_CAMERA_COLLISION_RADIAL state=RELEASED mode={} restoredDistance={:.2f}",
                                CameraModeName(appliedMode_), radialDistance_.distance);
                        }
                    }
                }
            } else if (appliedMode_ == Cinema::Camera::CameraModeKind::Drone) {
                if (Cinema::Camera::ValidatePose(logicalBefore) &&
                    Cinema::Core::Length(Cinema::Core::Subtract(candidate.position, logicalBefore.position)) > 0.001F) {
                    const auto motionProbe = ProbeCameraCollision(logicalBefore.position, candidate, false);
                    if (motionProbe.hit) {
                        motionCollision = true;
                        rawCollision = true;
                        const auto attempted = candidate.position;
                        const auto flow = ResolveMotionSurfaceFlow(
                            logicalBefore, candidate, motionProbe, false, true);
                        if (flow.moved || flow.deflected) {
                            const bool enteringFlow = !surfaceFlowActive_;
                            surfaceFlowActive_ = true;
                                                candidate = modes_.CommitSurfaceFlowPose(
                                flow.pose.position, flow.normal, candidate.fovDegrees);
                            if (Cinema::Core::Length(flow.flowDirection) > 0.0001F) {
                                surfaceFlowDirection_ = flow.flowDirection;
                            }
                            if (enteringFlow) {
                                spdlog::info(
                                    "M1_CAMERA_SURFACE_FLOW state=ENTER mode={} response={} iterations={} corridor={} lookAhead={:.1f} resume={:.2f} attempted=({:.2f},{:.2f},{:.2f}) resolved=({:.2f},{:.2f},{:.2f}) normal=({:.3f},{:.3f},{:.3f}) flow=({:.3f},{:.3f},{:.3f}) holdPrevious=0 stateRollback=0",
                                    CameraModeName(appliedMode_),
                                    flow.corridorPlanned ? "AROUND_CORNER" : (flow.deflected ? "DEFLECT" : (flow.trapped ? "ADVANCE_TO_SAFE" : "SLIDE")),
                                    flow.iterations,
                                    flow.corridorPlanned ? 1 : 0,
                                    flow.corridorLookAhead,
                                    flow.corridorResumeRatio,
                                    attempted.x, attempted.y, attempted.z,
                                    candidate.position.x, candidate.position.y, candidate.position.z,
                                    flow.normal.x, flow.normal.y, flow.normal.z,
                                    surfaceFlowDirection_.x, surfaceFlowDirection_.y, surfaceFlowDirection_.z);
                            }
                        } else {
                            candidate = modes_.ReconcileMotionCollision(candidate.fovDegrees);
                            if (!collisionContact_.active && Cinema::Camera::ValidatePose(candidate)) {
                                spdlog::warn(
                                    "M1_CAMERA_SURFACE_FLOW state=TRAPPED mode={} response=HOLD_LAST_RESORT attempted=({:.2f},{:.2f},{:.2f}) holdPrevious=1 stateRollback=1",
                                    CameraModeName(appliedMode_), attempted.x, attempted.y, attempted.z);
                            }
                        }
                    }
                }
            }
        } else {
            // Turning collision OFF is an explicit response reset, not a fake
            // CLEAR edge that should wait for hysteresis.
            radialDistance_.Reset();
            collisionContact_.clearFrames = 0U;
            if (collisionContact_.active) {
                collisionContact_.Reset();
                spdlog::info(
                    "M1_CAMERA_COLLISION state=CLEAR mode={} hits={} clearance={} reason=DISABLED",
                    CameraModeName(appliedMode_), collisionHitCount_, tuning_.cameraCollisionClearance);
            }
            if (surfaceFlowActive_) {
                surfaceFlowActive_ = false;
                surfaceFlowDirection_ = {};
                surfaceFlowNormal_ = {};
                surfaceCorridorActive_ = false;
                surfaceCorridorDirection_ = {};
                surfaceCorridorScore_ = 0.0F;
                        modes_.SetSurfaceFlowOwnership(false);
                spdlog::info("M1_CAMERA_SURFACE_FLOW state=CLEAR mode={} reason=COLLISION_DISABLED", CameraModeName(appliedMode_));
            }
        }

        if (tuning_.cameraCollisionEnabled) {
            if (rawCollision) ++collisionHitCount_;

            // C9B keeps the generic translation-oriented limiter lane for
            // Orbit/Pan only. A radial hit already consumed by Auto Zoom must not
            // be reassigned to an unrelated dominant Orbit/Pan axis. A true MOTION
            // crossing still enters the generic lane even on the same frame.
            const bool genericLimiterCollision = motionCollision ||
                (radialCollision && !zoomLimiterBoundaryHit && !moveLimiterBoundaryHit);
            const auto contactTransition = collisionContact_.Update(
                genericLimiterCollision, kCollisionClearConfirmFrames);
            const bool autoAssistEligible =
                modes_.AutoMotionExecutionActive() &&
                radialCollision && !motionCollision && !zoomLimiterBoundaryHit && !moveLimiterBoundaryHit;
            modes_.NotifyCollision(collisionContact_.active, autoAssistEligible);
            if (contactTransition != CameraCollisionPolicy::ContactTransition::None) {
                spdlog::info(
                    "M1_CAMERA_COLLISION state={} mode={} hits={} clearance={} raw={} motion={} radial={} zoomOwned={} clearConfirm={}",
                    collisionContact_.active ? "HIT" : "CLEAR",
                    CameraModeName(appliedMode_),
                    collisionHitCount_,
                    tuning_.cameraCollisionClearance,
                    rawCollision ? 1 : 0,
                    motionCollision ? 1 : 0,
                    radialCollision ? 1 : 0,
                    zoomLimiterBoundaryHit ? 1 : 0,
                    kCollisionClearConfirmFrames);

                if (contactTransition == CameraCollisionPolicy::ContactTransition::Clear && surfaceFlowActive_) {
                    surfaceFlowActive_ = false;
                    surfaceFlowDirection_ = {};
                    surfaceFlowNormal_ = {};
                    if (surfaceCorridorActive_) {
                        spdlog::info(
                            "M1_CAMERA_SURFACE_NAV state=RELEASE mode={} reason=CORRIDOR_CLEAR plans={} switches={}",
                            CameraModeName(appliedMode_), surfaceCorridorPlanCount_, surfaceCorridorSwitchCount_);
                    }
                    surfaceCorridorActive_ = false;
                    surfaceCorridorDirection_ = {};
                    surfaceCorridorScore_ = 0.0F;
                                modes_.SetSurfaceFlowOwnership(false);
                    spdlog::info(
                        "M1_CAMERA_SURFACE_FLOW state=CLEAR mode={} reason=CORRIDOR_CLEAR",
                        CameraModeName(appliedMode_));
                }
            }
        } else {
            // Global collision OFF resets only the rendered-camera response. Auto
            // Zoom's explicit COLLISION limiter was already evaluated above.
            modes_.NotifyCollision(false);
        }

        // C12A visibility is evaluated against the final rendered candidate after
        // normal camera collision/Surface Flow has resolved. Any recovery target
        // is additive and begins on the next Orbit tick, avoiding a second camera
        // writer in this frame.
        UpdateRefocusVisibility(
            dt, focus, candidate, manualInputActive || editorInteractionHold);

        // Compose the two Re-Focus ownership lanes into the next Orbit tick's
        // spatial hold. Composition Re-Focus owns framing; visibility recovery
        // owns a safe replacement pose. Either one outranks Auto Motion.
        const bool visibilityRecoveryHold =
            refocusVisibilityState_ == RefocusVisibilityState::Searching ||
            refocusVisibilityState_ == RefocusVisibilityState::Recovering ||
            refocusVisibilityState_ == RefocusVisibilityState::ClearLock ||
            refocusVisibilityState_ == RefocusVisibilityState::Releasing;
        modes_.SetRefocusVisibilityAutoMotionHold(refocusFramingAuthority || visibilityRecoveryHold);

        committed_ = candidate;
        ++frameCounter_;
        const bool hadInput = manualInputActive;
        if (hadInput) ++inputFrameCounter_;
        if (hadInput || (frameCounter_ % 120ULL) == 0ULL) {
            const auto e = Cinema::Camera::EulerFromPose(committed_);
            spdlog::info(
                "M1_CAMERA_FRAME clock=QPC_MAIN mode={} frame={} inputFrame={} focus=({:.2f},{:.2f},{:.2f}) pose=({:.2f},{:.2f},{:.2f}) yaw={:.4f} pitch={:.4f} input={}",
                CameraModeName(appliedMode_), frameCounter_, inputFrameCounter_,
                focus.position.x, focus.position.y, focus.position.z,
                e.position.x, e.position.y, e.position.z, e.yaw, e.pitch, hadInput);
        }
        input_ = {};
        if (!Cinema::Camera::ValidatePose(committed_)) {
            Cinema::Runtime::MainThreadEventPump::GetSingleton().RequestTerminal(Cinema::Runtime::TerminalReason::Fault);
            return;
        }
        ApplyState(attached_);
    }

    void PlayerCameraBackend::AfterUpdate(RE::FreeCameraState* state, float) noexcept
    {
        if (!writerActive_ || !state || !IdentityCurrent()) return;
        // Native FreeCameraState update is no longer Cinema's camera clock.
        // Re-apply the realtime-pump pose only; do not advance simulation here.
        ApplyState(state);
    }

    bool PlayerCameraBackend::OverrideRotation(RE::FreeCameraState* state, RE::NiQuaternion& rotation) noexcept
    {
        const auto& pose = musePovActive_ ? musePovPose_ : committed_;
        if (!writerActive_ || state != attached_ || !IdentityCurrent() || !Cinema::Camera::ValidatePose(pose)) return false;
        // Yaw/pitch are already committed to state->rotation before the native
        // GetRotation function is called by the hook. Apply only local roll here,
        // matching the proven legacy axis and avoiding a hand-authored Skyrim
        // quaternion convention.
        const auto e = Cinema::Camera::EulerFromPose(pose);
        const float half = e.roll * 0.5F;
        const RE::NiQuaternion localRoll{ std::cos(half), 0.0F, std::sin(half), 0.0F };
        const RE::NiQuaternion a = rotation;
        const RE::NiQuaternion b = localRoll;
        rotation = {
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
            a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w
        };
        return true;
    }

    bool PlayerCameraBackend::OverrideTranslation(RE::FreeCameraState* state, RE::NiPoint3& translation) noexcept
    {
        const auto& pose = musePovActive_ ? musePovPose_ : committed_;
        if (!writerActive_ || state != attached_ || !IdentityCurrent() || !Cinema::Camera::ValidatePose(pose)) return false;
        translation = { pose.position.x, pose.position.y, pose.position.z };
        return true;
    }

    void PlayerCameraBackend::OnNativeEnd(RE::FreeCameraState* state) noexcept
    {
        if (state == attached_) RestoreNativeInput();
    }
}
