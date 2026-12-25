#include "UI/PoseNumericPolicy.h"
#include "Control/MultiPoseHelpers.h"
#include "Control/ActorSlotCommand.h"
#include "PartySheetHudLease.h"
#include "OStimAPI.h"
#include <cstring>
// R010I-A BUILD GATE: this TU owns safe main-thread firewall reassertion.
#include "Runtime/StandaloneCameraRuntime.h"

#include "CinemaAPI/V1.h"
#include "Camera/PovCloseSurfacePolicy.h"

#include "Compat/FreeFlyCamAdapter.h"
#include "Compat/ImprovedCameraCompat.h"
#include "Compat/SmoothCamCompat.h"
#include "Compat/TDMCompat.h"
#include "Control/ControlLeaseManager.h"
#include "Control/GameplayAnimationCatalog.h"
#include "Control/ActorControlRuntime.h"
#include "Skyrim/CombatAIGate.h"
#include "Control/WorldTimeLeaseManager.h"
#include "Control/WorldAudioRuntime.h"
#include "Control/WorldLightingRuntime.h"
#include "Control/WorldEnvironmentRuntime.h"
#include "Control/WorldFxRuntime.h"
#include "Control/WorldTeleportTransfer.h"
#include "Control/WorldTeleportArrivalPolicy.h"
#include "Control/CellTransferResumePolicy.h"
#include "Control/QuickSceneFile.h"
#include "Control/WorldEnvironmentPolicy.h"
#include "Focus/FocusResolver.h"
#include "Host/CinemaTFCHost.h"
#include "Host/GameplayCameraHost.h"
#include "Host/PlayerFirstPersonHost.h"
#include "Input/InputRouter.h"
#include "Input/WorldOnlyCinemaOpenPolicy.h"
#include "Input/HotkeyQuarantine.h"
#include "Input/InputDispatchFirewall.h"
#include "Public/PublicApiService.h"
#include "Runtime/MainThreadEventPump.h"
#include "Runtime/TerminalCoordinator.h"
#include "Settings/SettingsStore.h"
#include "Skyrim/PlayerCameraBackend.h"
#include "Skyrim/FramePumpHook.h"
#include "Skyrim/AnimCamMovementBridge.h"
#include "Skyrim/ThirdPersonRollHook.h"
#include "UI/CinemaMenu.h"

#include "RE/Skyrim.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "ProviderCaptureIdentity.h"
#include <mutex>
namespace Cinema::Control { void ProviderClockDisarm(const char*) noexcept; void ProviderClockTouch() noexcept; }
namespace Cinema::Control {
    // Set while the provider Pose Editor hold is active; read by InputRouter to
    // stop replaying provider (OStim/Prism) native keys during authoring.
    std::atomic_bool providerEditorInputHeld{false};
    bool ProviderEditorInputHeld() noexcept { return providerEditorInputHeld.load(std::memory_order_acquire); }
}
namespace Cinema::Runtime
{
    namespace {
        std::uint64_t providerCaptureSession{},providerCaptureGeneration{};
        std::array<std::uint32_t,Cinema::Core::ExternalScenePayload::kMaxActors> providerCaptureActors{};
        unsigned providerCaptureCount{};
        std::mutex providerCaptureMutex;
        void ClearProviderCaptureUnlocked() noexcept{
            providerCaptureSession=0;++providerCaptureGeneration;
            providerCaptureCount=0;providerCaptureActors.fill(0);
        }
        void ClearProviderCapture() noexcept{
            const std::scoped_lock lock(providerCaptureMutex);
            ClearProviderCaptureUnlocked();
        }
        void PublishProviderCapture(const Cinema::Core::ExternalScenePayload& p) noexcept{
            const std::scoped_lock lock(providerCaptureMutex);
            ClearProviderCaptureUnlocked();
            providerCaptureSession=p.providerSessionId;
            providerCaptureCount=std::min<unsigned>(p.actorCount,static_cast<unsigned>(providerCaptureActors.size()));
            providerCaptureActors=p.actorFormIds;
        }
    }
    std::array<std::uint32_t,3> ProviderPresentationRoster() noexcept{
        const std::scoped_lock lock(providerCaptureMutex);
        std::array<std::uint32_t,3> ids{};
        if(providerCaptureSession)for(unsigned i=0;i<ids.size()&&i<providerCaptureCount;++i)ids[i]=providerCaptureActors[i];
        return ids;
    }
    ProviderCaptureIdentity ProviderCaptureActor(std::uint32_t actor) noexcept{
        const std::scoped_lock lock(providerCaptureMutex);
        if(!actor||!providerCaptureSession)return {};
        unsigned role{};
        for(unsigned i=0;i<providerCaptureCount;++i)if(providerCaptureActors[i]==actor){
            if(role)return {};role=i+1;
        }
        return role?ProviderCaptureIdentity{providerCaptureSession,providerCaptureGeneration,role}:ProviderCaptureIdentity{};
    }
    namespace
    {
        // External providers can legitimately create native TFC many frames
        // after ThreadStarted. Keep the generic standalone host contract strict,
        // but give provider-bound observations a large secondary tick window.
        // Physical fallback/recovery remains wall-clock bounded below.
        constexpr std::uint64_t kExternalHostCoordinatorWindowTicks = 4096;
        constexpr std::uint32_t kProviderHostRecoveryMax = 3;
        // HF14A: PlayerCamera::ForceThirdPerson() can leave Skyrim in
        // PCTransitionState for several rendered frames. Never recreate Cinema
        // TFC until the native camera has positively ACKed ThirdPersonState.
        constexpr std::uint64_t kFirstPersonExitAckTimeoutMs = 2000ULL;
        // HF14A2: ThirdPersonState flips before the player 3D visibility pass has
        // necessarily run. Require several consecutive native ThirdPerson frames
        // plus a short wall-clock settle window before Cinema TFC may resume.
        constexpr std::uint32_t kFirstPersonExitStableSamples = 4U;
        constexpr std::uint64_t kFirstPersonExitVisibilitySettleMs = 120ULL;
        // HF14A16 anatomical Muse/NPC POV contract. Player yaw/pitch stays
        // Skyrim-native after HF14A19R6; Cinema owns only additive Q/E roll for
        // Player POV. Muse/NPC POV still uses the bounded custom orientation
        // channels below. Provider scenes clamp body takeover for alignment.
        constexpr float kPovHeadYawLimit = 1.22173047640F;   // 70 deg
        constexpr float kPovPitchLimit = 1.48352986420F;    // 85 deg
        constexpr float kPovRollLimit = 0.43633231299F;     // 25 deg
        constexpr float kTwoPi = 6.28318530718F;

        [[nodiscard]] float NormalizePovAngle(float value) noexcept
        {
            return std::isfinite(value) ? std::remainder(value, kTwoPi) : 0.0F;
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
            case A::RotationX: return "ROTATION_H";
            case A::RotationY: return "ROTATION_V";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* AutoMotionDirectionName(Cinema::Camera::AutoMotionDirection direction) noexcept
        {
            using D = Cinema::Camera::AutoMotionDirection;
            switch (direction) {
            case D::Negative: return "NEGATIVE";
            case D::Off: return "OFF";
            case D::Positive: return "POSITIVE";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* AutoMotionLimiterName(Cinema::Camera::AutoMotionLimiter limiter) noexcept
        {
            using L = Cinema::Camera::AutoMotionLimiter;
            switch (limiter) {
            case L::Bounce: return "BOUNCE";
            case L::Stop: return "STOP";
            case L::Off: return "OFF";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* AutoMotionBoundaryName(
            Cinema::Camera::AutoMotionAxis axis, Cinema::Camera::AutoMotionBoundary boundary) noexcept
        {
            using A = Cinema::Camera::AutoMotionAxis;
            using B = Cinema::Camera::AutoMotionBoundary;
            if (axis == A::RotationX || axis == A::RotationY) {
                return boundary == B::Numeric ? "ANGLE" : "TIMER";
            }
            if (axis == A::Zoom || axis == A::Fov || axis == A::Move) {
                switch (boundary) {
                case B::Numeric: return "TIMER";
                case B::Collision: return "COLLISION";
                case B::Both: return "TIMER+COLLISION";
                }
            }
            switch (boundary) {
            case B::Numeric: return "NUMERIC";
            case B::Collision: return "COLLISION";
            case B::Both: return "BOTH";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] constexpr bool IsOrbitFamily(Cinema::Camera::CameraModeKind mode) noexcept
        {
            return mode == Cinema::Camera::CameraModeKind::Orbit || mode == Cinema::Camera::CameraModeKind::AutoMotion;
        }


        [[nodiscard]] bool ResolveMusePovAnchor(
            RE::Actor* actor,
            RE::NiPoint3& eyePosition,
            float& lookYaw,
            float& lookPitch,
            const char*& anchorLabel) noexcept
        {
            eyePosition = {};
            lookYaw = 0.0F;
            lookPitch = 0.0F;
            anchorLabel = "NONE";
            if (!actor || !actor->Is3DLoaded()) return false;
            auto* root = actor->Get3D();
            if (!root) return false;

            auto* eye = root->GetObjectByName(RE::BSFixedString("NPCEyeBone"));
            auto* head = root->GetObjectByName(RE::BSFixedString("NPC Head [Head]"));
            auto* positionNode = eye ? eye : head;
            auto* orientationNode = head ? head : positionNode;
            if (!positionNode || !orientationNode) return false;

            const auto forwardRaw = orientationNode->world.rotate * RE::NiPoint3{ 0.0F, 1.0F, 0.0F };
            const float lengthSq = forwardRaw.x * forwardRaw.x + forwardRaw.y * forwardRaw.y + forwardRaw.z * forwardRaw.z;
            if (!std::isfinite(lengthSq) || lengthSq < 0.0001F) return false;
            const float invLength = 1.0F / std::sqrt(lengthSq);
            const RE::NiPoint3 forward{ forwardRaw.x * invLength, forwardRaw.y * invLength, forwardRaw.z * invLength };
            const float planar = std::sqrt(std::max(0.000001F, forward.x * forward.x + forward.y * forward.y));

            eyePosition = positionNode->world.translate;
            lookYaw = std::atan2(forward.x, forward.y);
            lookPitch = -std::atan2(forward.z, planar);
            anchorLabel = eye ? "NPCEyeBone" : "NPC Head [Head]";
            return std::isfinite(lookYaw) && std::isfinite(lookPitch);
        }

        [[nodiscard]] RE::NiPoint3 MusePovForward(float lookYaw, float lookPitch) noexcept
        {
            const float cp = std::cos(lookPitch);
            return RE::NiPoint3{
                std::sin(lookYaw) * cp,
                std::cos(lookYaw) * cp,
                -std::sin(lookPitch)
            };
        }

        [[nodiscard]] const char* PovHeadtrackNodeLabel(Cinema::Control::ActorHeadLookTargetNode node) noexcept
        {
            using N = Cinema::Control::ActorHeadLookTargetNode;
            switch (node) {
            case N::Eyes: return "EYES";
            case N::Head: return "HEAD";
            case N::Spine2: return "SPINE2";
            case N::Pelvis: return "PELVIS";
            case N::LeftHand: return "L HAND";
            case N::RightHand: return "R HAND";
            case N::LeftFoot: return "L FOOT";
            case N::RightFoot: return "R FOOT";
            }
            return "EYES";
        }

        struct MusePovCollisionTelemetry
        {
            float nearestHeadCenter{ 1.0e9F };
            float nearestSurfaceGap{ 1.0e9F };
            float dominantSurfaceRadius{};
            float requestedPush{};
            float backwardRejected{};
            float tangentSlide{};
            float finalSurfaceGap{ 1.0e9F };
            float selfProjection{ 5.0F };
            std::uint32_t faceVisualProxies{};
            std::uint32_t headBoneHints{};
            std::uint32_t bodyRegionProxies{};
            const char* dominantRegion{ "NONE" };
            bool constrained{};
            bool desiredActive{};
        };

        struct PovGeometrySphere
        {
            Cinema::Camera::PovCloseSurface::Vec3 center{};
            float radius{};
            std::uint32_t geometryCount{};
            bool valid{};
        };

        void AccumulatePovGeometrySphere(RE::NiAVObject* object, PovGeometrySphere& best) noexcept
        {
            if (!object) return;
            if (auto* geometry = object->AsGeometry()) {
                const auto& bound = geometry->worldBound;
                const float radius = bound.radius;
                const bool visible = !geometry->GetFlags().any(RE::NiAVObject::Flag::kHidden) && !geometry->GetAppCulled();
                const bool finite = std::isfinite(radius) && radius >= 2.0F && radius <= 48.0F &&
                    std::isfinite(bound.center.x) && std::isfinite(bound.center.y) && std::isfinite(bound.center.z);
                if (visible && finite) {
                    ++best.geometryCount;
                    // HeadPart roots are often NiNodes. Prefer the tightest live
                    // geometry sphere below that root rather than assuming the
                    // HeadPart object itself is a NiGeometry (R36 miss).
                    if (!best.valid || radius < best.radius) {
                        best.center = { bound.center.x, bound.center.y, bound.center.z };
                        best.radius = radius;
                        best.valid = true;
                    }
                }
            }
            if (auto* node = object->AsNode()) {
                for (auto& child : node->GetChildren()) {
                    if (child) AccumulatePovGeometrySphere(child.get(), best);
                }
            }
        }

        [[nodiscard]] bool BuildMusePovPose(
            RE::Actor* actor,
            Cinema::Core::SceneEpoch sceneEpoch,
            float fovDegrees,
            float lookYaw,
            float lookPitch,
            float lookRoll,
            Cinema::Core::CameraPose& out,
            const char*& anchorLabel,
            float& nearDistanceOut,
            Cinema::Camera::PovCloseSurface::Vec3& desiredCollisionOffsetOut,
            bool collisionLatched,
            MusePovCollisionTelemetry& collisionTelemetry) noexcept
        {
            out = {};
            desiredCollisionOffsetOut = {};
            collisionTelemetry = {};
            RE::NiPoint3 eyePosition{};
            float ignoredYaw = 0.0F;
            float ignoredPitch = 0.0F;
            if (!ResolveMusePovAnchor(actor, eyePosition, ignoredYaw, ignoredPitch, anchorLabel)) return false;

            lookYaw = NormalizePovAngle(lookYaw);
            lookPitch = std::clamp(lookPitch, -kPovPitchLimit, kPovPitchLimit);
            lookRoll = std::clamp(lookRoll, -kPovRollLimit, kPovRollLimit);
            if (!std::isfinite(lookYaw) || !std::isfinite(lookPitch) || !std::isfinite(lookRoll)) return false;
            const auto opticalForward = MusePovForward(ignoredYaw, ignoredPitch);

            Cinema::Camera::EulerPose e{};
            constexpr float kEyeForwardOffset = 5.0F;
            constexpr float kSelfSafePlane = kEyeForwardOffset;
            constexpr float kFacePushMax = 5.5F;
            constexpr float kBodyPushMax = 4.5F;
            constexpr float kSlideMax = 7.0F;

            const RE::NiPoint3 baseCameraPosition{
                eyePosition.x + opticalForward.x * kEyeForwardOffset,
                eyePosition.y + opticalForward.y * kEyeForwardOffset,
                eyePosition.z + opticalForward.z * kEyeForwardOffset
            };
            const Cinema::Camera::PovCloseSurface::Vec3 baseCamera{
                baseCameraPosition.x, baseCameraPosition.y, baseCameraPosition.z
            };
            const Cinema::Camera::PovCloseSurface::Vec3 museEye{
                eyePosition.x, eyePosition.y, eyePosition.z
            };
            const Cinema::Camera::PovCloseSurface::Vec3 museForward{
                opticalForward.x, opticalForward.y, opticalForward.z
            };

            nearDistanceOut = 4.0F;
            Cinema::Camera::PovCloseSurface::Result dominant{};
            bool haveDominant = false;
            float dominantSeverity = 0.0F;

            const auto considerSolved = [&](const Cinema::Camera::PovCloseSurface::Result& solved,
                                             const char* region,
                                             bool faceVisual,
                                             bool bodyRegion) noexcept {
                if (!solved.valid) return;
                nearDistanceOut = std::min(nearDistanceOut, solved.nearDistance);
                collisionTelemetry.nearestSurfaceGap = std::min(collisionTelemetry.nearestSurfaceGap, solved.sourceSurfaceGap);
                if (faceVisual) ++collisionTelemetry.faceVisualProxies;
                if (bodyRegion) ++collisionTelemetry.bodyRegionProxies;
                const float severity = std::max(0.0F, solved.requestedPush);
                if (severity > dominantSeverity + 0.0001F ||
                    (!haveDominant && severity > 0.0F) ||
                    (severity > 0.0F && std::abs(severity - dominantSeverity) <= 0.0001F &&
                     solved.sourceSurfaceGap < dominant.sourceSurfaceGap)) {
                    dominant = solved;
                    dominantSeverity = severity;
                    collisionTelemetry.dominantRegion = region;
                    haveDominant = true;
                }
            };

            const auto participants = Cinema::Focus::FocusResolver::GetSingleton().ParticipantActors();
            for (std::uint32_t i = 0; i < participants.count; ++i) {
                const auto formId = participants.formIds[i];
                if (formId == 0 || formId == actor->GetFormID()) continue;
                auto* other = RE::TESForm::LookupByID<RE::Actor>(formId);
                if (!other || !other->Is3DLoaded()) continue;
                auto* otherRoot = other->Get3D();
                if (!otherRoot) continue;

                auto* otherEye = otherRoot->GetObjectByName(RE::BSFixedString("NPCEyeBone"));
                auto* otherHead = otherRoot->GetObjectByName(RE::BSFixedString("NPC Head [Head]"));
                auto* otherHeadHint = otherEye ? otherEye : otherHead;
                if (otherHeadHint) {
                    const Cinema::Camera::PovCloseSurface::Vec3 headPoint{
                        otherHeadHint->world.translate.x, otherHeadHint->world.translate.y, otherHeadHint->world.translate.z
                    };
                    const float headDistance = Cinema::Camera::PovCloseSurface::Length(
                        Cinema::Camera::PovCloseSurface::Subtract(baseCamera, headPoint));
                    if (std::isfinite(headDistance)) {
                        collisionTelemetry.nearestHeadCenter = std::min(collisionTelemetry.nearestHeadCenter, headDistance);
                    }
                }

                // R37: resolve through the HeadPart subtree. R36 incorrectly
                // required GetHeadPartObject(kFace) itself to be NiGeometry and
                // therefore never reached the live visual path in runtime.
                RE::NiAVObject* faceVisual = other->GetHeadPartObject(RE::BGSHeadPart::HeadPartType::kFace);
                PovGeometrySphere faceSphere{};
                if (faceVisual) AccumulatePovGeometrySphere(faceVisual, faceSphere);
                if (faceSphere.valid) {
                    const float faceClearance = collisionLatched ? 1.00F : 0.55F;
                    const auto solved = Cinema::Camera::PovCloseSurface::ConstrainPartnerSurfaceSphere(
                        baseCamera, museEye, museForward, faceSphere.center, faceSphere.radius,
                        faceClearance, kFacePushMax, kSelfSafePlane, kSlideMax);
                    considerSolved(solved, "FACE_VISUAL", true, false);
                } else if (otherHeadHint) {
                    // Bone fallback is now HINT ONLY. It may shrink near clip,
                    // but it is forbidden from producing camera translation.
                    ++collisionTelemetry.headBoneHints;
                    const Cinema::Camera::PovCloseSurface::Vec3 headPoint{
                        otherHeadHint->world.translate.x, otherHeadHint->world.translate.y, otherHeadHint->world.translate.z
                    };
                    const float headDistance = Cinema::Camera::PovCloseSurface::Length(
                        Cinema::Camera::PovCloseSurface::Subtract(baseCamera, headPoint));
                    nearDistanceOut = std::min(nearDistanceOut,
                        Cinema::Camera::PovCloseSurface::AdaptiveNearDistance(headDistance));
                }

                const auto findNode = [&](const char* name) noexcept -> RE::NiAVObject* {
                    return otherRoot->GetObjectByName(RE::BSFixedString(name));
                };
                const auto considerRegion = [&](const char* region, RE::NiAVObject* node, float radius) noexcept {
                    if (!node || !std::isfinite(radius) || radius <= 0.0F) return;
                    const Cinema::Camera::PovCloseSurface::Vec3 center{
                        node->world.translate.x, node->world.translate.y, node->world.translate.z
                    };
                    const float clearance = collisionLatched ? 0.85F : 0.40F;
                    const auto solved = Cinema::Camera::PovCloseSurface::ConstrainPartnerSurfaceSphere(
                        baseCamera, museEye, museForward, center, radius,
                        clearance, kBodyPushMax, kSelfSafePlane, kSlideMax);
                    considerSolved(solved, region, false, true);
                };

                // R37 visual-region collision coverage. These are deliberately
                // modest skin-envelope proxies around live animated nodes; they
                // prevent gross chest/breast/torso/limb penetration without
                // pretending a bone is an exact rendered surface.
                considerRegion("NECK", findNode("NPC Neck [Neck]"), 7.0F);
                considerRegion("CHEST", findNode("NPC Spine2 [Spn2]"), 15.5F);
                considerRegion("TORSO", findNode("NPC Spine1 [Spn1]"), 13.5F);
                considerRegion("PELVIS", findNode("NPC Pelvis [Pelv]"), 13.5F);
                considerRegion("BREAST_L", findNode("NPC L Breast"), 8.5F);
                considerRegion("BREAST_R", findNode("NPC R Breast"), 8.5F);
                considerRegion("BREAST_L1", findNode("NPC L Breast01"), 7.5F);
                considerRegion("BREAST_R1", findNode("NPC R Breast01"), 7.5F);
                considerRegion("BUTT_L", findNode("NPC L Butt"), 8.5F);
                considerRegion("BUTT_R", findNode("NPC R Butt"), 8.5F);
                considerRegion("UPPERARM_L", findNode("NPC L UpperArm [LUar]"), 6.5F);
                considerRegion("UPPERARM_R", findNode("NPC R UpperArm [RUar]"), 6.5F);
                considerRegion("FOREARM_L", findNode("NPC L Forearm [LLar]"), 5.5F);
                considerRegion("FOREARM_R", findNode("NPC R Forearm [RLar]"), 5.5F);
                considerRegion("HAND_L", findNode("NPC L Hand [LHnd]"), 5.0F);
                considerRegion("HAND_R", findNode("NPC R Hand [RHnd]"), 5.0F);
                considerRegion("THIGH_L", findNode("NPC L Thigh [LThg]"), 8.5F);
                considerRegion("THIGH_R", findNode("NPC R Thigh [RThg]"), 8.5F);
                considerRegion("CALF_L", findNode("NPC L Calf [LClf]"), 6.5F);
                considerRegion("CALF_R", findNode("NPC R Calf [RClf]"), 6.5F);
            }

            if (haveDominant && dominant.requestedPush > 0.0F) {
                desiredCollisionOffsetOut = Cinema::Camera::PovCloseSurface::Subtract(dominant.position, baseCamera);
                collisionTelemetry.requestedPush = dominant.requestedPush;
                collisionTelemetry.backwardRejected = dominant.backwardRejected;
                collisionTelemetry.tangentSlide = dominant.tangentSlide;
                collisionTelemetry.finalSurfaceGap = dominant.finalSurfaceGap;
                collisionTelemetry.dominantSurfaceRadius = dominant.surfaceRadius;
                collisionTelemetry.selfProjection = dominant.selfProjection;
                collisionTelemetry.constrained = dominant.constrained;
                collisionTelemetry.desiredActive = true;
            } else {
                collisionTelemetry.selfProjection = kSelfSafePlane;
            }

            e.position = { baseCameraPosition.x, baseCameraPosition.y, baseCameraPosition.z };
            e.yaw = lookYaw;
            e.pitch = lookPitch;
            e.roll = lookRoll;
            e.fovDegrees = std::clamp(fovDegrees, 5.0F, 150.0F);
            e.sceneEpoch = sceneEpoch;
            e.valid = true;
            out = Cinema::Camera::PoseFromEuler(e);
            return Cinema::Camera::ValidatePose(out);
        }

        [[nodiscard]] bool AnyAutoMotionConfigured(const Cinema::Camera::AutoMotionConfig& config) noexcept
        {
            const auto enabled = [](const Cinema::Camera::AutoMotionAxisConfig& axis) noexcept {
                return axis.direction != Cinema::Camera::AutoMotionDirection::Off;
            };
            return enabled(config.orbitX) || enabled(config.orbitY) || enabled(config.panX) ||
                enabled(config.panY) || enabled(config.roll) || enabled(config.zoom) ||
                enabled(config.fov) || enabled(config.move) || enabled(config.rotationX) ||
                enabled(config.rotationY) || config.refocus.enabled;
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

        [[nodiscard]] std::uint32_t CountInputContext(RE::ControlMap::InputContextID context) noexcept
        {
            auto* controls = RE::ControlMap::GetSingleton();
            if (!controls) return 0;
            std::uint32_t count = 0;
            for (const auto value : controls->contextPriorityStack) {
                if (value == context) ++count;
            }
            return count;
        }

        [[nodiscard]] std::uint32_t CountTfcInputContext() noexcept
        {
            return CountInputContext(RE::ControlMap::InputContextID::kTFCMode);
        }

        std::uint32_t ScrubStaleTfcInputContext(std::uint32_t maxRemovals) noexcept
        {
            auto* controls = RE::ControlMap::GetSingleton();
            auto* camera = RE::PlayerCamera::GetSingleton();
            if (!controls || !camera || camera->IsInFreeCameraMode() || maxRemovals == 0) return 0;

            std::uint32_t removed = 0;
            while (removed < maxRemovals && CountTfcInputContext() > 0) {
                controls->PopInputContext(RE::ControlMap::InputContextID::kTFCMode);
                ++removed;
            }
            return removed;
        }

        class UiMovieVisibilityLease final
        {
        public:
            static UiMovieVisibilityLease& Get() noexcept { static UiMovieVisibilityLease v; return v; }

            void SetVanilla(bool visible) noexcept
            {
                vanillaVisible_ = visible;
                ApplyVanilla();
                ApplyFullHudRoot();
            }

            void SetMods(bool visible) noexcept
            {
                const bool transition = modsVisible_ != visible;
                if (transition && !visible) LogStbDisplayBoundary("BEFORE_WIDGET_HIDE");
                modsVisible_ = visible;
                ApplyMods();
                ApplyFullHudRoot();
                if (transition) LogStbDisplayBoundary(visible?"AFTER_WIDGET_SHOW":"AFTER_WIDGET_HIDE");
                if (transition) Discover(true);
            }

            void Refresh() noexcept
            {
                ReconcileProviderMenus();
                if (!vanillaVisible_ || providerSessionPresentation_) ApplyVanilla();
                if (!modsVisible_ || providerSessionPresentation_) ApplyMods();
                ApplyFullHudRoot();
                // tm-compatible mods (Custom Markers >= 1.3.2 among them)
                // inspect IsShowingMenus(), not HUDMovieBaseInstance.
                if (screenshotMenuSnapshotValid_) SetScreenshotMenus(true);
                Discover(false);
            }

            // This is a temporary presentation reason, not a persisted user
            // HUD setting or a provider transport command. All existing
            // snapshot/restore lanes remain the sole visibility owners.
            void SetProviderEditorPresentation(bool session, bool open) noexcept
            {
                if (session == providerSessionPresentation_ && open == providerEditorPresentation_) return;
                providerSessionPresentation_ = session;
                providerEditorPresentation_ = open;
                ReconcileProviderMenus();
                ApplyVanilla();
                ApplyMods();
                ApplyFullHudRoot();
                spdlog::info("CINEMA_HUD_LEASE providerEditorPresentation={} visual=UNVERIFIED",open);
            }

            void ReconcilePosePresentation(bool open) noexcept
            {
                if (open == posePresentationOpen_) return;
                posePresentationOpen_ = open;
                if (!modsVisible_ && open) {
                    LogStbDisplayBoundary("BEFORE_NATIVE_POSE_RECONCILE");
                    ApplyStbWidgets(false);
                    LogStbDisplayBoundary("AFTER_NATIVE_POSE_RECONCILE");
                }
            }

            void LogStbDisplayBoundary(const char* boundary) noexcept
            {
                auto* ui = RE::UI::GetSingleton();
                if (!ui || ui->IsMenuOpen("Loading Menu")) {
                    spdlog::info("CINEMA_HUD_DISPLAY boundary={} state=UNAVAILABLE",boundary);
                    return;
                }
                for (const auto name : kStbWidgetMenus) {
                    auto movie = ui->GetMovieView(name);
                    if (!movie) {
                        spdlog::info("CINEMA_HUD_DISPLAY boundary={} menu='{}' state=NO_MOVIE",boundary,name);
                        continue;
                    }
                    const auto it = stbWidgetRootSnapshot_.find(std::string{name});
                    const bool owned = it != stbWidgetRootSnapshot_.end() && it->second.movie.get() == movie.get();
                    RE::GFxValue visible, alpha, root, child, url;
                    const bool vr=movie->GetVariable(&visible,kStbStageVisiblePath)&&visible.IsBool();
                    const bool ar=movie->GetVariable(&alpha,kStbStageAlphaPath)&&alpha.IsNumber();
                    const bool rr=movie->GetVariable(&root,"_root")&&root.IsDisplayObject();
                    const bool cr=movie->GetVariable(&child,"_root.widget")&&child.IsDisplayObject();
                    RE::GFxValue::DisplayInfo rootInfo,childInfo;
                    const bool rd=rr&&root.GetDisplayInfo(&rootInfo);
                    const bool cd=cr&&child.GetDisplayInfo(&childInfo);
                    const bool ur=movie->GetVariable(&url,"_root._url")&&url.IsString();
                    spdlog::info("CINEMA_HUD_DISPLAY boundary={} menu='{}' movie={:x} url='{}' open={} owned={} movieVisible={} asVisible={} asAlpha={} rootDisplay={} rootVisible={} rootAlpha={} childDisplay={} childVisible={} childAlpha={} childX={} childY={}",
                        boundary,name,reinterpret_cast<std::uintptr_t>(movie.get()),ur?url.GetString():"UNREADABLE",
                        ui->IsMenuOpen(name)?1:0,owned?1:0,movie->GetVisible()?1:0,vr?int(visible.GetBool()):-1,ar?alpha.GetNumber():-1.0,
                        rd?1:0,rd?int(rootInfo.GetVisible()):-1,rd?rootInfo.GetAlpha():-1.0,
                        cd?1:0,cd?int(childInfo.GetVisible()):-1,cd?childInfo.GetAlpha():-1.0,
                        cd?childInfo.GetX():0.0,cd?childInfo.GetY():0.0);
                }
                // Read-only inventory of the actual live movie objects; do not
                // suppress unknown menus or assume every counter belongs to STB.
                if (std::string_view{boundary}=="AFTER_WIDGET_HIDE" ||
                    std::string_view{boundary}=="AFTER_NATIVE_POSE_RECONCILE") {
                    for (auto& [name,entry]:ui->menuMap) {
                        if (!entry.menu || !entry.menu->uiMovie) continue;
                        auto movie=entry.menu->uiMovie;
                        RE::GFxValue url;
                        const bool ur=movie->GetVariable(&url,"_root._url")&&url.IsString();
                        spdlog::info("CINEMA_HUD_DISPLAY_ROSTER boundary={} menu='{}' movie={:x} url='{}' movieVisible={}",
                            boundary,name.c_str(),reinterpret_cast<std::uintptr_t>(movie.get()),
                            ur?url.GetString():"UNREADABLE",movie->GetVisible()?1:0);
                    }
                }
            }

            void SetScreenshotMenus(bool hide) noexcept
            {
                auto* ui = RE::UI::GetSingleton();
                if (!ui) return;
                if (hide) {
                    if (!screenshotMenuSnapshotValid_) {
                        screenshotMenusOriginallyVisible_ = ui->IsShowingMenus();
                        screenshotMenuSnapshotValid_ = true;
                    }
                    if (ui->IsShowingMenus()) ui->ShowMenus(false);
                } else if (screenshotMenuSnapshotValid_) {
                    // Restore the original native flag, even when the player
                    // entered Cinema with console tm already active.
                    if (ui->IsShowingMenus() != screenshotMenusOriginallyVisible_)
                        ui->ShowMenus(screenshotMenusOriginallyVisible_);
                    screenshotMenuSnapshotValid_ = false;
                }
            }

            void Restore() noexcept
            {
                // Native menu visibility must never leak past a Cinema session.
                providerSessionPresentation_=false;providerEditorPresentation_=false;
                ReconcileProviderMenus();
                SetScreenshotMenus(false);
                Cinema::Compat::PartySheetHud::Reconcile(false);
                const auto mods=modMenuSnapshot_.size(),stb=stbWidgetRootSnapshot_.size();
                RestoreHudVariableSnapshots();
                hudMovie_.reset();
                RestoreStbWidgetSnapshots();
                RestoreModSnapshots();
                if (stb) LogStbDisplayBoundary("AFTER_TERMINAL_RESTORE");
                posePresentationOpen_ = false;
                providerEditorPresentation_ = false;
                providerSessionPresentation_ = false;
                stbReadState_.fill(0);
                if(mods||stb||!vanillaVisible_||!modsVisible_)
                    spdlog::info("CINEMA_HUD_LEASE restore=COMPLETE modMovies={} stbRoots={} menuGate=RESTORED",mods,stb);
                skyUiWidgetContainerSeen_ = false;
                discovery_.clear();lastDiscovery_=0;nativeObservation_.clear();
                vanillaVisible_ = true;
                modsVisible_ = true;
            }

            [[nodiscard]] std::size_t HiddenModMenuCount() const noexcept { return modMenuSnapshot_.size(); }
            [[nodiscard]] std::size_t HiddenStbWidgetCount() const noexcept { return stbWidgetRootSnapshot_.size(); }
            [[nodiscard]] bool SkyUiWidgetContainerSeen() const noexcept { return skyUiWidgetContainerSeen_; }

        private:
            static constexpr const char* kVanillaHudVisiblePath = "_root.HUDMovieBaseInstance._visible";
            static constexpr const char* kFullHudRootVisiblePath = "_root._visible";
            static constexpr const char* kSkyUiWidgetAlphaPath = "_root.WidgetContainer._alpha";
            static constexpr const char* kHudExtensionVisiblePath = "_root.hudExtension._visible";
            static constexpr const char* kStbStageVisiblePath = "_root._visible";
            static constexpr const char* kStbStageAlphaPath = "_root._alpha";
            static constexpr std::array<std::string_view, 8> kStbWidgetMenus{
                "resistWidget", "goldWidget", "shoutWidget", "equipWidget_STB",
                "weightWidget", "lvlWidget", "playtimeWidget", "gametimeWidget"};

            static bool IsStbWidget(std::string_view name) noexcept
            {
                return std::find(kStbWidgetMenus.begin(), kStbWidgetMenus.end(), name) != kStbWidgetMenus.end();
            }

            static bool IsVanilla(std::string_view name) noexcept
            {
                constexpr std::array<std::string_view, 28> names{
                    "HUD Menu","Console","InventoryMenu","MagicMenu","MapMenu","Journal Menu","FavoritesMenu","TweenMenu",
                    "StatsMenu","ContainerMenu","BarterMenu","Dialogue Menu","Book Menu","Sleep/Wait Menu","RaceSex Menu",
                    "Crafting Menu","Lockpicking Menu","Loading Menu","Main Menu","Mist Menu","Fader Menu","Cursor Menu",
                    "Training Menu","Quantity Menu","GiftMenu","MessageBoxMenu","LevelUp Menu","Tutorial Menu"};
                return std::find(names.begin(), names.end(), name) != names.end();
            }

            struct MovieSnapshot {
                RE::GPtr<RE::GFxMovieView> movie;
                bool visible{};
                bool providerRootOwned{},rootVisible{};
                double rootAlpha{};
            };
            struct StbStageSnapshot {
                RE::GPtr<RE::GFxMovieView> movie;
                bool visible{};
                double alpha{};
            };
            static bool IsProtected(std::string_view name,const RE::IMenu& menu) noexcept
            {
                if(name==Cinema::UI::CinemaMenu::MENU_NAME||IsVanilla(name)||
                    name=="BehindTheSceneMenu"||name=="OCinemaMenu"||name=="OStimMenu"||
                    name=="OStim Menu"||name=="OStimStandaloneMenu"||
                    name=="OstimSceneMenu"||name=="OStimAlignMenu"||name=="LoadWaitSpinner")return true;
                using F=RE::UI_MENU_FLAGS;
                return menu.menuFlags.any(F::kPausesGame,F::kModal,F::kUsesCursor,F::kUsesMenuContext,
                    F::kInventoryItemMenu,F::kApplicationMenu);
            }
            // Unknown menus are inventoried, not automatically trusted.
            static bool IsPassiveOverlay(std::string_view name,const RE::IMenu& menu) noexcept
            {
                if(IsProtected(name,menu)||IsStbWidget(name))return false;
                // Unknown always-open menus can be providers or required native UI.
                // Only identified passive gameplay overlays are eligible.
                constexpr std::array<std::string_view,14> gameplay{
                    "TrueHUD","TrueHUDMenu","LootMenu","LootMenuIE",
                    "BTPSOverlayMenu","BTPS Ovelay Menu","DetectionMeter","AchievementWidget",
                    "StatusIndicator","BestiaryWidget","oxygenMeter2","STBActiveEffects",
                    "SkyParkour","StatusIndicatorMenu"};
                return std::find(gameplay.begin(),gameplay.end(),name)!=gameplay.end();
            }
            void Discover(bool force) noexcept
            {
                auto* ui=RE::UI::GetSingleton();
                if(!ui||ui->IsMenuOpen("Loading Menu"))return;
                const auto now=::GetTickCount64();
                if(!force&&lastDiscovery_&&now-lastDiscovery_<500)return;
                lastDiscovery_=now;
                std::unordered_map<std::string,std::string> current;
                for(auto& [name,entry]:ui->menuMap){
                    const char* raw=name.c_str();
                    if(!raw||!*raw||!entry.menu||!entry.menu->uiMovie)continue;
                    const std::string key(raw);
                    auto movie=entry.menu->uiMovie;
                    RE::GFxValue url,root,widget;
                    const bool ur=movie->GetVariable(&url,"_root._url")&&url.IsString();
                    const bool rr=movie->GetVariable(&root,"_root")&&root.IsDisplayObject();
                    const bool wr=movie->GetVariable(&widget,"_root.widget")&&widget.IsDisplayObject();
                    RE::GFxValue::DisplayInfo ri,wi;
                    const bool rd=rr&&root.GetDisplayInfo(&ri),wd=wr&&widget.GetDisplayInfo(&wi);
                    const auto lane=key=="HUD Menu"?"HUD_VARIABLES":IsProtected(key,*entry.menu)?"PROTECTED":
                        IsStbWidget(key)?"STB_STAGE":IsPassiveOverlay(key,*entry.menu)?"MOVIE":"DISCOVERED_UNCLASSIFIED";
                    const auto id=reinterpret_cast<std::uintptr_t>(movie.get());
                    const std::string source=ur&&url.GetString()?url.GetString():"UNREADABLE";
                    const bool opened=ui->IsMenuOpen(name);
                    // Ignore geometry jitter; identity, capability and open
                    // state changes are durable discovery events.
                    const auto signature=std::format("{}|{}|{}|{}",id,source,lane,opened);
                    current.emplace(key,signature);
                    const auto prev=discovery_.find(key);
                    if(force||prev==discovery_.end()||prev->second!=signature){
                        spdlog::info("CINEMA_HUD_AUTHORITY event=DISCOVER menu='{}' movie={:x} url='{}' class={} open={} movieVisible={} rootReadable={} rootVisible={} rootAlpha={} widgetReadable={} widgetVisible={} widgetAlpha={} widgetX={} widgetY={}",
                            key,id,source,lane,opened,movie->GetVisible(),rd,rd?int(ri.GetVisible()):-1,rd?ri.GetAlpha():-1.0,
                            wd,wd?int(wi.GetVisible()):-1,wd?wi.GetAlpha():-1.0,wd?wi.GetX():0.0,wd?wi.GetY():0.0);
                    }
                }
                for(const auto& [key,id]:discovery_)if(!current.contains(key))
                    spdlog::info("CINEMA_HUD_AUTHORITY event=RETIRED menu='{}'",key);
                discovery_.swap(current);
                // Module presence is not proof that its overlay is drawing.
                // TM is the only verified cooperation path for Custom Markers.
                const bool loaded=::GetModuleHandleW(L"CustomMarkers.dll")!=nullptr;
                const std::string observation=!loaded?"NOT_LOADED":
                    screenshotMenuSnapshotValid_&&!ui->IsShowingMenus()?"CLEAN_VIEW_TM_REQUESTED":
                    "LOADED_NO_SELECTIVE_API";
                if(force||nativeObservation_!=observation){
                    spdlog::info("CINEMA_HUD_AUTHORITY renderer=CustomMarkers moduleLoaded={} capability={} visualSuppression=UNVERIFIED",loaded,observation);
                    nativeObservation_=observation;
                }
            }
            [[nodiscard]] RE::GPtr<RE::GFxMovieView> HudMovie() noexcept
            {
                auto* ui=RE::UI::GetSingleton();
                auto movie=ui?ui->GetMovieView("HUD Menu"):RE::GPtr<RE::GFxMovieView>{};
                if(movie.get()!=hudMovie_.get()){
                    RestoreHudVariableSnapshots();
                    hudMovie_=movie;
                }
                return movie;
            }
            static void RestoreMovie(const std::string& name,const MovieSnapshot& snap) noexcept
            {
                if(!snap.movie)return;
                if(snap.providerRootOwned){
                    (void)snap.movie->SetVariable("_root._alpha",RE::GFxValue(snap.rootAlpha));
                    (void)snap.movie->SetVariable("_root._visible",RE::GFxValue(snap.rootVisible));
                }
                if(snap.movie->GetVisible()!=snap.visible)snap.movie->SetVisible(snap.visible);
                spdlog::info("CINEMA_HUD_LEASE restore={} menu='{}' prior={} lane=MOVIE",
                    snap.movie->GetVisible()==snap.visible?"PASS":"UNCONFIRMED",name,snap.visible?1:0);
            }
            static void RestoreStbStage(const std::string& name,const StbStageSnapshot& snap) noexcept
            {
                if(!snap.movie)return;
                // Restore the parent only. The mod's own dynamic child and
                // menu visibility (including user hotkeys) remain untouched.
                (void)snap.movie->SetVariable(kStbStageAlphaPath,RE::GFxValue(snap.alpha));
                (void)snap.movie->SetVariable(kStbStageVisiblePath,RE::GFxValue(snap.visible));
                RE::GFxValue v,a;
                const bool vok=snap.movie->GetVariable(&v,kStbStageVisiblePath)&&v.IsBool()&&v.GetBool()==snap.visible;
                const bool aok=snap.movie->GetVariable(&a,kStbStageAlphaPath)&&a.IsNumber()&&a.GetNumber()==snap.alpha;
                spdlog::info("CINEMA_HUD_LEASE restore={} menu='{}' prior={} lane=STB_STAGE_VISIBLE",
                    vok?"PASS":"UNCONFIRMED",name,snap.visible?1:0);
                spdlog::info("CINEMA_HUD_LEASE restore={} menu='{}' prior={} lane=STB_STAGE_ALPHA",
                    aok?"PASS":"UNCONFIRMED",name,snap.alpha);
            }
            void RestoreModSnapshots() noexcept
            {
                for(const auto& [name,snap]:modMenuSnapshot_)RestoreMovie(name,snap);
                modMenuSnapshot_.clear();
            }

            void ApplyFullHudRoot() noexcept
            {
                // Screenshot-only fail-safe: some HUD replacers render compass,
                // markers and quest labels outside HUDMovieBaseInstance. Hide
                // the shared root ONLY when both vanilla and mod HUD are hidden.
                // F9 alone keeps the mod HUD independent; restore is exact.
                auto movie = HudMovie();
                if (!movie) return;
                RE::GFxValue current;
                if (!movie->GetVariable(&current, kFullHudRootVisiblePath) ||
                    !current.IsBool()) return;
                if ((!vanillaVisible_ || providerSessionPresentation_) && (!modsVisible_ || providerSessionPresentation_)) {
                    if (!fullHudRootSnapshotValid_) {
                        fullHudRootSnapshot_ = current.GetBool();
                        fullHudRootSnapshotValid_ = true;
                        spdlog::info("CINEMA_HUD_LEASE capture=HUD_ROOT prior={}",fullHudRootSnapshot_?1:0);
                    }
                    if(current.GetBool())(void)movie->SetVariable(kFullHudRootVisiblePath, RE::GFxValue(false));
                } else if (fullHudRootSnapshotValid_) {
                    (void)movie->SetVariable(
                        kFullHudRootVisiblePath, RE::GFxValue(fullHudRootSnapshot_));
                    fullHudRootSnapshotValid_ = false;
                }
            }

            void ApplyVanilla() noexcept
            {
                auto movie = HudMovie();
                if (!movie) return;

                RE::GFxValue current;
                if (!movie->GetVariable(&current, kVanillaHudVisiblePath) || !current.IsBool()) return;

                if (!vanillaVisible_ || providerSessionPresentation_) {
                    if (!vanillaHudSnapshotValid_) {
                        vanillaHudSnapshot_ = current.GetBool();
                        vanillaHudSnapshotValid_ = true;
                    }
                    if(current.GetBool())(void)movie->SetVariable(kVanillaHudVisiblePath, RE::GFxValue(false));
                } else if (vanillaHudSnapshotValid_) {
                    (void)movie->SetVariable(kVanillaHudVisiblePath, RE::GFxValue(vanillaHudSnapshot_));
                    vanillaHudSnapshotValid_ = false;
                }
            }

            void ApplyHudWidgetContainers(bool visible) noexcept
            {
                auto movie = HudMovie();
                if (!movie) return;

                RE::GFxValue current;
                if (movie->GetVariable(&current, kSkyUiWidgetAlphaPath) && current.IsNumber()) {
                    skyUiWidgetContainerSeen_ = true;
                    if (!visible) {
                        if (!skyUiWidgetAlphaSnapshotValid_) {
                            skyUiWidgetAlphaSnapshot_ = current.GetNumber();
                            skyUiWidgetAlphaSnapshotValid_ = true;
                        }
                        if(current.GetNumber()!=0.0)(void)movie->SetVariable(kSkyUiWidgetAlphaPath, RE::GFxValue(0.0));
                    } else if (skyUiWidgetAlphaSnapshotValid_) {
                        (void)movie->SetVariable(kSkyUiWidgetAlphaPath, RE::GFxValue(skyUiWidgetAlphaSnapshot_));
                        skyUiWidgetAlphaSnapshotValid_ = false;
                    }
                }

                // Legacy HUD Extension and mods built on it live beside HUDMovieBaseInstance.
                // Keep them in the Widget Mods lane instead of coupling them to Vanilla HUD.
                if (movie->GetVariable(&current, kHudExtensionVisiblePath) && current.IsBool()) {
                    if (!visible) {
                        if (!hudExtensionSnapshotValid_) {
                            hudExtensionSnapshot_ = current.GetBool();
                            hudExtensionSnapshotValid_ = true;
                        }
                        if(current.GetBool())(void)movie->SetVariable(kHudExtensionVisiblePath, RE::GFxValue(false));
                    } else if (hudExtensionSnapshotValid_) {
                        (void)movie->SetVariable(kHudExtensionVisiblePath, RE::GFxValue(hudExtensionSnapshot_));
                        hudExtensionSnapshotValid_ = false;
                    }
                }
            }

            void ApplyStbWidgets(bool visible) noexcept
            {
                if(visible){RestoreStbWidgetSnapshots();return;}
                auto* ui=RE::UI::GetSingleton();
                if(!ui||ui->IsMenuOpen("Loading Menu"))return;
                for(auto it=stbWidgetRootSnapshot_.begin();it!=stbWidgetRootSnapshot_.end();){
                    bool same=false;
                    for(auto& [name,entry]:ui->menuMap){
                        if(it->first==name.c_str()&&entry.menu&&entry.menu->uiMovie.get()==it->second.movie.get()&&
                            !IsProtected(it->first,*entry.menu)){same=true;break;}
                    }
                    if(!same){RestoreStbStage(it->first,it->second);it=stbWidgetRootSnapshot_.erase(it);}
                    else ++it;
                }
                for(std::size_t index=0;index<kStbWidgetMenus.size();++index){
                    const auto menuName=kStbWidgetMenus[index];
                    auto movie=ui->GetMovieView(menuName);
                    const auto note=[&](unsigned state,const char* reason){
                        if(stbReadState_[index]!=state){
                            stbReadState_[index]=state;
                            spdlog::info("CINEMA_HUD_DISPLAY_READ menu='{}' state={}",menuName,reason);
                        }
                    };
                    if(!movie){note(1,"NO_MOVIE");continue;}
                    const std::string key{menuName};
                    bool eligible=false;
                    for(auto& [name,entry]:ui->menuMap){
                        if(key==name.c_str()&&entry.menu&&entry.menu->uiMovie.get()==movie.get()&&!IsProtected(key,*entry.menu)){
                            eligible=true;break;
                        }
                    }
                    if(!eligible){note(4,"PROTECTED_OR_REPLACED");continue;}
                    auto it=stbWidgetRootSnapshot_.find(key);
                    if(it!=stbWidgetRootSnapshot_.end()&&it->second.movie.get()!=movie.get()){
                        RestoreStbStage(key,it->second);stbWidgetRootSnapshot_.erase(it);
                    }
                    RE::GFxValue stageVisible,stageAlpha;
                    if(!movie->GetVariable(&stageVisible,kStbStageVisiblePath)||!stageVisible.IsBool()||
                       !movie->GetVariable(&stageAlpha,kStbStageAlphaPath)||!stageAlpha.IsNumber()||
                       !std::isfinite(stageAlpha.GetNumber())){note(2,"STAGE_UNREADABLE");continue;}
                    note(3,"STAGE_READABLE");
                    const bool first=!stbWidgetRootSnapshot_.contains(key);
                    if(first){
                        stbWidgetRootSnapshot_.emplace(key,StbStageSnapshot{movie,stageVisible.GetBool(),stageAlpha.GetNumber()});
                        spdlog::info("CINEMA_HUD_LEASE capture=STB_STAGE_VISIBLE menu='{}' prior={}",key,stageVisible.GetBool()?1:0);
                        spdlog::info("CINEMA_HUD_LEASE capture=STB_STAGE_ALPHA menu='{}' prior={}",key,stageAlpha.GetNumber());
                    }
                    const bool changed=stageVisible.GetBool()||stageAlpha.GetNumber()!=0.0;
                    if(stageAlpha.GetNumber()!=0.0)(void)movie->SetVariable(kStbStageAlphaPath,RE::GFxValue(0.0));
                    if(stageVisible.GetBool())(void)movie->SetVariable(kStbStageVisiblePath,RE::GFxValue(false));
                    if(first||changed){
                        RE::GFxValue v,a;
                        const bool ok=movie->GetVariable(&v,kStbStageVisiblePath)&&v.IsBool()&&!v.GetBool()&&
                            movie->GetVariable(&a,kStbStageAlphaPath)&&a.IsNumber()&&a.GetNumber()==0.0;
                        spdlog::info("CINEMA_HUD_LEASE suppress={} menu='{}' lane=STB_STAGE",
                            ok?"PASS":"UNCONFIRMED",key);
                    }
                }
            }
            void RestoreStbWidgetSnapshots() noexcept
            {
                for(const auto& [name,snap]:stbWidgetRootSnapshot_)RestoreStbStage(name,snap);
                stbWidgetRootSnapshot_.clear();
            }
            // OStim 7.5.1.2 exact binary/PDB identity. Native methods update
            // OStimMenu::_isOpen as well as Skyrim's menu stack. Raw messages
            // left those states inconsistent. No offsets are used on an
            // unmatched module, and no provider object memory is written.
            struct ProviderMenuMethod {
                const char* name;
                std::uintptr_t vtable,hide,show;
            };
            static constexpr std::array<ProviderMenuMethod,3> providerMethods_{{
                {"OstimSceneMenu",0x676410,0x3930E0,0x392FB0},
                {"OStimSearchMenu",0x6767F0,0x39BFF0,0x39BEB0},
                {"OStimAlignMenu",0x675BD8,0x38D040,0x38CB70}
            }};
            static const std::uint8_t* ProviderNativeImage() noexcept
            {
                auto* base=reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(L"OStim.dll"));
                if(!base)return nullptr;
                auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
                if(dos->e_magic!=IMAGE_DOS_SIGNATURE||dos->e_lfanew<=0||dos->e_lfanew>0x1000)return nullptr;
                auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
                if(nt->Signature!=IMAGE_NT_SIGNATURE||nt->FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64||
                    nt->FileHeader.TimeDateStamp!=0x6AB43905||nt->OptionalHeader.SizeOfImage!=0x884000)return nullptr;
                const auto dir=nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
                if(!dir.VirtualAddress||dir.VirtualAddress>=0x884000||dir.Size>0x884000-dir.VirtualAddress)return nullptr;
                const auto* entry=reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base+dir.VirtualAddress);
                bool match=false;
                for(std::size_t i=0;i<dir.Size/sizeof(*entry);++i){
                    const auto pos=entry[i].AddressOfRawData;
                    if(entry[i].Type==IMAGE_DEBUG_TYPE_CODEVIEW&&entry[i].SizeOfData>=24&&pos&&pos<=0x884000-24&&
                        std::memcmp(base+pos,"\x52\x53\x44\x53\xf0\x67\xd6\x93\x71\x8d\xc6\x43\x80\xc9\xb8\xbe\xa7\x28\x57\x5d\x0b\x00\x00\x00",24)==0){match=true;break;}
                }
                if(!match)return nullptr;
                if(std::memcmp(base+0x391250,"\x48\x89\x5c\x24\x10\x57\x48\x83\xec\x20\x48\x8b\xd9\x80\x79\x50\x00\x75\x5c\xe8\x98\xc4\x0b\x00\x48\x8b\xf8\x48\x85\xc0\x74\x4b\x48\xc7\x44\x24\x30\x00\x00\x00\x00\x48\x8d\x53\x30\x48\x83\x7b\x48\x0f\x76\x04\x48\x8b\x53\x30\x48\x83\x7b\x40\x00\x74\x0b\x48\x8d\x4c\x24\x30\xe8\x07\xf6\xd1\xff\x90\x45\x33\xc9\x41\xb8\x01\x00\x00\x00\x48\x8d\x54\x24\x30\x48\x8b\xcf\xe8\xa0\xc2\x0b\x00\x90\x48\x8d\x4c\x24\x30\xe8\x25\xf3\xd1\xff\xc6\x43\x50\x01\x48\x8b\x5c\x24\x38\x48\x83\xc4\x20\x5f\xc3",122)!=0)return nullptr;
                if(std::memcmp(base+0x3912D0,"\x48\x89\x5c\x24\x10\x57\x48\x83\xec\x20\x48\x8b\xd9\x80\x79\x50\x00\x74\x5c\xe8\x18\xc4\x0b\x00\x48\x8b\xf8\x48\x85\xc0\x74\x4b\x48\xc7\x44\x24\x30\x00\x00\x00\x00\x48\x8d\x53\x30\x48\x83\x7b\x48\x0f\x76\x04\x48\x8b\x53\x30\x48\x83\x7b\x40\x00\x74\x0b\x48\x8d\x4c\x24\x30\xe8\x87\xf5\xd1\xff\x90\x45\x33\xc9\x41\xb8\x03\x00\x00\x00\x48\x8d\x54\x24\x30\x48\x8b\xcf\xe8\x20\xc2\x0b\x00\x90\x48\x8d\x4c\x24\x30\xe8\xa5\xf2\xd1\xff\xc6\x43\x50\x00\x48\x8b\x5c\x24\x38\x48\x83\xc4\x20\x5f\xc3",122)!=0)return nullptr;
                if(std::memcmp(base+0x392FB0,"\x40\x53\x48\x81\xec\xe0\x00\x00\x00\x48\x8b\x05\x80\x48\x3f\x00\x48\x33\xc4\x48\x89\x84\x24\xd0\x00\x00\x00\x48\x8b\xd9\x80\x3d",32)!=0)return nullptr;
                if(std::memcmp(base+0x3930E0,"\xe9\xeb\xe1\xff\xff",5)!=0)return nullptr;
                if(std::memcmp(base+0x38CB70,"\x40\x53\x48\x83\xec\x60\x80\x3d\xff\x3f\x48\x00\x00\x48\x8b\xd9\x75\x70\xe8\xc9\x46\x00\x00\xe8\xa4\xcc\xd0\xff\x48\x85\xc0\x74",32)!=0)return nullptr;
                if(std::memcmp(base+0x38D040,"\x40\x53\x48\x83\xec\x60\x48\x8b\xd9\xe8\x82\x42\x00\x00\xe8\xfd\xc4\xcd\xff\x48\xc7\x44\x24\x58\x00\x00\x00\x00\xe8\x7f\x1a\x00",32)!=0)return nullptr;
                if(std::memcmp(base+0x39BEB0,"\x40\x53\x48\x83\xec\x60\x80\x3d\xbf\x4c\x47\x00\x00\x48\x8b\xd9\x75\x56\xe8\x89\x53\xff\xff\x48\x8b\xcb\xe8\x51\x02\x00\x00\xe8",32)!=0)return nullptr;
                if(std::memcmp(base+0x39BFF0,"\x40\x53\x48\x83\xec\x60\x48\x8b\xd9\xe8\xd2\x52\xff\xff\xe8\x5d\x13\x09\x00\x33\xd2\x48\x8b\xc8\xe8\x43\x0c\x09\x00\x48\xc7\x44",32)!=0)return nullptr;
                if(std::memcmp(base+0x1A3B90,"\x88\x0d\xe6\xcf\x66\x00\xc3",7)!=0)return nullptr;
                return base;
            }
            static bool NativeMenuMatches(const std::uint8_t* base,const ProviderMenuMethod& method,const RE::IMenu* menu) noexcept
            {
                return base&&menu&&*reinterpret_cast<const std::uintptr_t*>(menu)==
                    reinterpret_cast<std::uintptr_t>(base)+method.vtable;
            }
            static bool NativeMenuOpen(const RE::IMenu* menu) noexcept
            {
                // _isOpen offset 0x50 verified in both native methods.
                return *(reinterpret_cast<const std::uint8_t*>(menu)+0x50)==1;
            }
            static bool NativeExternalUI(const std::uint8_t* base) noexcept
            {
                // Read-only witness for the public API setter's actual target.
                return base[0x810B7C]!=0;
            }
            static bool PrismPresent() noexcept
            {
                return GetModuleHandleW(L"OStimPrism.dll")&&GetModuleHandleW(L"PrismaUI.dll");
            }
            static bool PrismTrackedMenuConfigured() noexcept
            {
                // Only read the effective VFS configuration. The original
                // provider INI is never changed by Cinema.
                char list[4096]{};
                const auto n=GetPrivateProfileStringA("UIBehaviour","TrackedMenus","",list,
                    static_cast<DWORD>(sizeof(list)),".\\Data\\SKSE\\Plugins\\OStimPrism.ini");
                if(n==0||n>=sizeof(list)-1)return false;
                std::string_view rest(list,n);
                while(!rest.empty()){
                    const auto comma=rest.find(',');
                    auto item=rest.substr(0,comma);
                    const auto first=item.find_first_not_of(" \t\r\n");
                    if(first!=std::string_view::npos){
                        item=item.substr(first,item.find_last_not_of(" \t\r\n")-first+1);
                        if(item=="CinemaProviderEditorMenu")return true;
                    }
                    if(comma==std::string_view::npos)break;
                    rest.remove_prefix(comma+1);
                }
                return false;
            }
            void ReconcilePrismPresentation(bool hide) noexcept
            {
                auto* queue=RE::UIMessageQueue::GetSingleton();
                if(!queue||hide==prismEditorRequested_)return;
                // Real registered menu lifecycle; Prism's supported handler
                // owns renderer hide/show and keyboard blocker restoration.
                // A single ordered message per transition prevents duplicate
                // open/close counter updates in Prism.
                queue->AddMessage(RE::BSFixedString("CinemaProviderEditorMenu"),
                    hide?RE::UI_MESSAGE_TYPE::kShow:RE::UI_MESSAGE_TYPE::kHide,nullptr);
                prismEditorRequested_=hide;
            }
        public:
            bool ProviderNativeReady() noexcept
            {
                if(PrismPresent())return PrismTrackedMenuConfigured();
                const auto* base=ProviderNativeImage();auto* ui=RE::UI::GetSingleton();
                if(!base||!ui)return false;
                const auto menu=ui->GetMenu(providerMethods_[0].name);
                if(!NativeMenuMatches(base,providerMethods_[0],menu.get()))return false;
                spdlog::info("CINEMA_OSTIM_NATIVE compatible=true externalUIAlready={}",NativeExternalUI(base));
                return true;
            }
        private:
            void ReconcileProviderMenus() noexcept
            {
                if(PrismPresent()){
                    const bool hide=providerSessionPresentation_&&providerEditorPresentation_;
                    if(!hide||prismEditorRequested_||PrismTrackedMenuConfigured())
                        ReconcilePrismPresentation(hide);
                    return; // Prism owns the external UI. Never touch Flash or its external flag.
                }
                if(prismEditorRequested_)ReconcilePrismPresentation(false);
                auto* ui=RE::UI::GetSingleton();
                const auto* base=ProviderNativeImage();
                if(!ui||!base)return;
                const bool hide=providerSessionPresentation_&&providerEditorPresentation_;
                using NativeMethod=void(*)(RE::IMenu*);
                if(!hide){
                    if(!providerMenuLease_)return;
                    // Release external UI first: OStim's own Show refuses
                    // while external UI is active.
                    if(providerThreadApi_&&providerExternalOwned_&&NativeExternalUI(base))
                        providerThreadApi_->SetExternalUIEnabled(false);
                    const bool sameThread=providerThreadApi_&&
                        providerThreadApi_->GetPlayerThreadID()==providerMenuThread_&&
                        providerThreadApi_->IsThreadValid(providerMenuThread_)&&
                        providerThreadApi_->GetCurrentSceneID(providerMenuThread_)!=nullptr&&
                        providerThreadApi_->GetActorCount(providerMenuThread_)>0;
                    if(sameThread&&(providerExternalPrior_||!NativeExternalUI(base))){
                        for(std::size_t i=0;i<providerMethods_.size();++i){
                            if(!providerMenuPrior_[i])continue;
                            const auto& m=providerMethods_[i];
                            auto menu=ui->GetMenu(m.name);
                            if(NativeMenuMatches(base,m,menu.get())&&!NativeMenuOpen(menu.get()))
                                reinterpret_cast<NativeMethod>(const_cast<std::uint8_t*>(base)+
                                    (providerExternalPrior_?0x391250:m.show))(menu.get());
                        }
                    }
                    providerMenuPrior_.fill(false);
                    providerMenuLease_=false;providerExternalOwned_=false;providerExternalPrior_=false;providerThreadApi_=nullptr;
                    return;
                }
                if(!providerMenuLease_){
                    const bool externalAlready=NativeExternalUI(base);
                    const auto request=reinterpret_cast<OCinema::OStimAPI::RequestThreadAPI>(
                        GetProcAddress(GetModuleHandleW(L"OStim.dll"),"RequestPluginAPI_Thread"));
                    if(!request)return;
                    auto* api=request(OCinema::OStimAPI::InterfaceVersion::V1,"OCinema",REL::Version{0,1,0,0});
                    if(!api)return;
                    const auto thread=api->GetPlayerThreadID();
                    if(!api->IsThreadValid(thread)||!api->GetCurrentSceneID(thread)||!api->GetActorCount(thread))return;
                    for(std::size_t i=0;i<providerMethods_.size();++i){
                        const auto& m=providerMethods_[i];auto menu=ui->GetMenu(m.name);
                        if(!NativeMenuMatches(base,m,menu.get())){
                            if(ui->IsMenuOpen(m.name))return;
                            providerMenuPrior_[i]=false;continue;
                        }
                        providerMenuPrior_[i]=NativeMenuOpen(menu.get());
                    }
                    providerThreadApi_=api;providerMenuThread_=thread;
                    providerExternalPrior_=externalAlready;
                    if(!externalAlready){
                        api->SetExternalUIEnabled(true);
                        if(!NativeExternalUI(base)){providerThreadApi_=nullptr;return;}
                    }
                    // Do not reset a pre-existing external UI flag. For that
                    // case use the validated base native Hide/Show pair, which
                    // changes only menu-stack presentation and _isOpen.
                    providerExternalOwned_=!externalAlready;providerMenuLease_=true;
                    spdlog::info("CINEMA_OSTIM_NATIVE acquired presentation=true externalUIOwned={} prior={}",providerExternalOwned_,providerExternalPrior_);
                }
                for(const auto& m:providerMethods_){
                    auto menu=ui->GetMenu(m.name);
                    if(NativeMenuMatches(base,m,menu.get())&&NativeMenuOpen(menu.get()))
                        reinterpret_cast<NativeMethod>(const_cast<std::uint8_t*>(base)+
                            (providerExternalPrior_?0x3912D0:m.hide))(menu.get());
                }
            }
            bool EligibleOverlay(std::string_view name,const RE::IMenu& menu) const noexcept
            {
                return (!modsVisible_||providerSessionPresentation_)&&IsPassiveOverlay(name,menu);
            }

            void ApplyMods() noexcept
            {
                const bool effectiveVisible=modsVisible_&&!providerSessionPresentation_;
                Cinema::Compat::PartySheetHud::Reconcile(!effectiveVisible);
                ApplyHudWidgetContainers(effectiveVisible);
                ApplyStbWidgets(effectiveVisible);
                if(effectiveVisible){RestoreModSnapshots();return;}
                auto* ui=RE::UI::GetSingleton();
                if(!ui||ui->IsMenuOpen("Loading Menu"))return;
                for(auto it=modMenuSnapshot_.begin();it!=modMenuSnapshot_.end();){
                    bool same=false;
                    for(auto& [name,entry]:ui->menuMap){
                        if(it->first==name.c_str()&&entry.menu&&entry.menu->uiMovie.get()==it->second.movie.get()&&
                            EligibleOverlay(it->first,*entry.menu)){same=true;break;}
                    }
                    if(!same){RestoreMovie(it->first,it->second);it=modMenuSnapshot_.erase(it);}
                    else ++it;
                }
                for(auto& [name,entry]:ui->menuMap){
                    const char* raw=name.c_str();
                    if(!raw||!*raw||!entry.menu||!entry.menu->uiMovie)continue;
                    const std::string_view menuName{raw};
                    std::string key{menuName};
                    auto movie=entry.menu->uiMovie;
                    auto it=modMenuSnapshot_.find(key);
                    if(it!=modMenuSnapshot_.end()&&
                       (it->second.movie.get()!=movie.get()||!EligibleOverlay(menuName,*entry.menu))){
                        RestoreMovie(key,it->second);modMenuSnapshot_.erase(it);
                    }
                    if(!EligibleOverlay(menuName,*entry.menu))continue;
                    const bool first=!modMenuSnapshot_.contains(key);
                    const bool changed=movie->GetVisible();
                    if(first){
                        modMenuSnapshot_.emplace(key,MovieSnapshot{movie,changed});
                        spdlog::info("CINEMA_HUD_LEASE capture=MOVIE menu='{}' prior={}",key,changed?1:0);
                    }
                    if(changed)movie->SetVisible(false);
                    if(first||changed)spdlog::info("CINEMA_HUD_AUTHORITY suppress={} menu='{}' lane=MOVIE visual=UNVERIFIED",
                        movie->GetVisible()?"UNCONFIRMED":"PROPERTY_PASS",key);
                }
            }

            void RestoreHudVariableSnapshots() noexcept
            {
                auto movie = hudMovie_;
                if (movie) {
                    if (vanillaHudSnapshotValid_) {
                        (void)movie->SetVariable(kVanillaHudVisiblePath, RE::GFxValue(vanillaHudSnapshot_));
                        RE::GFxValue after;
                        const bool ok=movie->GetVariable(&after,kVanillaHudVisiblePath)&&after.IsBool()&&after.GetBool()==vanillaHudSnapshot_;
                        spdlog::info("CINEMA_HUD_LEASE restore={} menu=HUD_VANILLA prior={}",ok?"PASS":"UNCONFIRMED",vanillaHudSnapshot_);
                    }
                    if (fullHudRootSnapshotValid_) {
                        (void)movie->SetVariable(
                            kFullHudRootVisiblePath, RE::GFxValue(fullHudRootSnapshot_));
                        RE::GFxValue after;
                        const bool ok=movie->GetVariable(&after,kFullHudRootVisiblePath)&&after.IsBool()&&after.GetBool()==fullHudRootSnapshot_;
                        spdlog::info("CINEMA_HUD_LEASE restore={} menu=HUD_ROOT prior={}",ok?"PASS":"UNCONFIRMED",fullHudRootSnapshot_?1:0);
                    }
                    if (skyUiWidgetAlphaSnapshotValid_) {
                        (void)movie->SetVariable(kSkyUiWidgetAlphaPath, RE::GFxValue(skyUiWidgetAlphaSnapshot_));
                        RE::GFxValue after;
                        const bool ok=movie->GetVariable(&after,kSkyUiWidgetAlphaPath)&&after.IsNumber()&&after.GetNumber()==skyUiWidgetAlphaSnapshot_;
                        spdlog::info("CINEMA_HUD_LEASE restore={} menu=SKYUI_ALPHA prior={}",ok?"PASS":"UNCONFIRMED",skyUiWidgetAlphaSnapshot_);
                    }
                    if (hudExtensionSnapshotValid_) {
                        (void)movie->SetVariable(kHudExtensionVisiblePath, RE::GFxValue(hudExtensionSnapshot_));
                        RE::GFxValue after;
                        const bool ok=movie->GetVariable(&after,kHudExtensionVisiblePath)&&after.IsBool()&&after.GetBool()==hudExtensionSnapshot_;
                        spdlog::info("CINEMA_HUD_LEASE restore={} menu=HUD_EXTENSION prior={}",ok?"PASS":"UNCONFIRMED",hudExtensionSnapshot_);
                    }
                }

                vanillaHudSnapshotValid_ = false;
                fullHudRootSnapshotValid_ = false;
                skyUiWidgetAlphaSnapshotValid_ = false;
                hudExtensionSnapshotValid_ = false;
            }

            bool vanillaVisible_{true};
            bool modsVisible_{true};
            bool posePresentationOpen_{};
            bool providerEditorPresentation_{};
            bool providerSessionPresentation_{};
            bool providerMenuLease_{};
            bool prismEditorRequested_{};
            std::array<bool,3> providerMenuPrior_{};
            std::uint32_t providerMenuThread_{};
            bool providerExternalOwned_{};
            bool providerExternalPrior_{};
            OCinema::OStimAPI::IThreadInterface* providerThreadApi_{};
            std::array<unsigned,8> stbReadState_{};
            bool screenshotMenusOriginallyVisible_{true};
            bool screenshotMenuSnapshotValid_{};
            bool fullHudRootSnapshot_{true};
            bool fullHudRootSnapshotValid_{};
            bool vanillaHudSnapshot_{};
            bool vanillaHudSnapshotValid_{};
            double skyUiWidgetAlphaSnapshot_{100.0};
            bool skyUiWidgetAlphaSnapshotValid_{};
            bool skyUiWidgetContainerSeen_{};
            bool hudExtensionSnapshot_{};
            bool hudExtensionSnapshotValid_{};
            RE::GPtr<RE::GFxMovieView> hudMovie_{};
            std::unordered_map<std::string, StbStageSnapshot> stbWidgetRootSnapshot_{};
            std::unordered_map<std::string, MovieSnapshot> modMenuSnapshot_{};
            std::unordered_map<std::string,std::string> discovery_{};
            std::uint64_t lastDiscovery_{};
            std::string nativeObservation_;
        };
    }

    StandaloneCameraRuntime& StandaloneCameraRuntime::GetSingleton() noexcept
    {
        static StandaloneCameraRuntime runtime;
        return runtime;
    }

    void StandaloneCameraRuntime::Initialize() noexcept
    {
        Cinema::Compat::FreeFlyCamAdapter::GetSingleton().Probe();
        Cinema::Compat::ImprovedCameraCompat::GetSingleton().Probe();
        Cinema::Settings::SettingsStore::GetSingleton().Load();
        Cinema::Focus::FocusResolver::GetSingleton().ResetPlayerSpine2();
        Bump("READY");
    }

    void StandaloneCameraRuntime::Bump(std::string status)
    {
        if (!status.empty()) status_ = std::move(status);
        ++revision_;
    }

    void StandaloneCameraRuntime::ResetAutoMotion() noexcept
    {
        autoMotion_ = {};
        autoRotationXAngleRange_ = autoMotion_.rotationX.range;
        autoRotationYAngleRange_ = autoMotion_.rotationY.range;
        autoRotationXTimerSeconds_ = 3.0F;
        autoRotationYTimerSeconds_ = 3.0F;
        autoMotionOpen_ = false;
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetAutoMotion(autoMotion_);
        Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().ResetAutoMotionRuntime();
    }

    void StandaloneCameraRuntime::ResetAutoRotation() noexcept
    {
        using D = Cinema::Camera::AutoMotionDirection;
        autoRotationX_ = D::Off;
        autoRotationY_ = D::Off;
        autoMotion_.rotationX.direction = D::Off;
        autoMotion_.rotationY.direction = D::Off;
        ++autoMotion_.rotationX.commandRevision;
        ++autoMotion_.rotationY.commandRevision;
        Cinema::Skyrim::ThirdPersonRollHook::ResetAutoRotation();
        // Permanently retire the BF15 revolution transport for this feature.
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetOrbitAutoRotation(D::Off, D::Off);
    }

    void StandaloneCameraRuntime::SetAutoMotionDirection(
        Cinema::Camera::AutoMotionAxis axis,
        Cinema::Camera::AutoMotionDirection direction) noexcept
    {
        using A = Cinema::Camera::AutoMotionAxis;
        using D = Cinema::Camera::AutoMotionDirection;
        Cinema::Camera::AutoMotionAxisConfig* target = nullptr;
        switch (axis) {
        case A::OrbitX: target = &autoMotion_.orbitX; break;
        case A::OrbitY: target = &autoMotion_.orbitY; break;
        case A::PanX: target = &autoMotion_.panX; break;
        case A::PanY: target = &autoMotion_.panY; break;
        case A::Roll: target = &autoMotion_.roll; break;
        case A::Zoom: target = &autoMotion_.zoom; break;
        case A::Fov: target = &autoMotion_.fov; break;
        case A::Move: target = &autoMotion_.move; break;
        case A::RotationX: target = &autoMotion_.rotationX; break;
        case A::RotationY: target = &autoMotion_.rotationY; break;
        }
        if (!target) return;

        const auto runtime = movementGameplayHostActive_
            ? Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().AutoMotionSnapshot()
            : Cinema::Skyrim::PlayerCameraBackend::GetSingleton().AutoMotionSnapshot();
        bool stopped = false;
        switch (axis) {
        case A::OrbitX: stopped = runtime.orbitXStopped; break;
        case A::OrbitY: stopped = runtime.orbitYStopped; break;
        case A::PanX: stopped = runtime.panXStopped; break;
        case A::PanY: stopped = runtime.panYStopped; break;
        case A::Roll: stopped = runtime.rollStopped; break;
        case A::Zoom: stopped = runtime.zoomStopped; break;
        case A::Fov: stopped = runtime.fovStopped; break;
        case A::Move: stopped = runtime.moveStopped; break;
        case A::RotationX:
        case A::RotationY: {
            const auto rotation = Cinema::Skyrim::ThirdPersonRollHook::AutoRotationSnapshot();
            stopped = axis == A::RotationX ? rotation.horizontalStopped : rotation.verticalStopped;
            break;
        }
        }

        if (direction == D::Off) {
            target->direction = D::Off;
        } else if (target->direction == direction && !stopped) {
            // Same live direction is a user toggle-off. A STOP-limited axis,
            // however, treats the same direction as an explicit re-arm.
            target->direction = D::Off;
        } else {
            // Opposite direction replaces the current direction. Same direction
            // while STOPPED re-arms from the current limit without a snap.
            target->direction = direction;
        }
        ++target->commandRevision;
        if (axis == A::RotationX) autoRotationX_ = target->direction;
        else if (axis == A::RotationY) autoRotationY_ = target->direction;
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetAutoMotion(autoMotion_);
        spdlog::info(
             "M1_AUTOMOTION action=DIRECTION axis={} requested={} limiter={} boundary={} range={} commandRevision={}",
            AutoMotionAxisName(axis), AutoMotionDirectionName(target->direction), AutoMotionLimiterName(target->limiter),
            AutoMotionBoundaryName(axis, target->boundary), target->range, target->commandRevision);
        if (axis == A::RotationX || axis == A::RotationY) {
            spdlog::info(
                "M1_AUTO_ROTATION axis={} direction={} domain=CAMERA_LOCAL positionMutation=0 mode=AUTO_MOTION",
                AutoMotionAxisName(axis), AutoMotionDirectionName(target->direction));
        }
    }

    void StandaloneCameraRuntime::CycleAutoMotionLimiter(Cinema::Camera::AutoMotionAxis axis) noexcept
    {
        using A = Cinema::Camera::AutoMotionAxis;
        Cinema::Camera::AutoMotionAxisConfig* target = nullptr;
        switch (axis) {
        case A::OrbitX: target = &autoMotion_.orbitX; break;
        case A::OrbitY: target = &autoMotion_.orbitY; break;
        case A::PanX: target = &autoMotion_.panX; break;
        case A::PanY: target = &autoMotion_.panY; break;
        case A::Roll: target = &autoMotion_.roll; break;
        case A::Zoom: target = &autoMotion_.zoom; break;
        case A::Fov: target = &autoMotion_.fov; break;
        case A::Move: target = &autoMotion_.move; break;
        case A::RotationX: target = &autoMotion_.rotationX; break;
        case A::RotationY: target = &autoMotion_.rotationY; break;
        }
        if (!target) return;
        using L = Cinema::Camera::AutoMotionLimiter;
        target->limiter = target->limiter == L::Bounce ? L::Stop : (target->limiter == L::Stop ? L::Off : L::Bounce);
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetAutoMotion(autoMotion_);
        spdlog::info(
            "M1_AUTOMOTION action=LIMITER axis={} limiter={} range={}",
            AutoMotionAxisName(axis), AutoMotionLimiterName(target->limiter), target->range);
    }

    void StandaloneCameraRuntime::CycleAutoMotionBoundary(Cinema::Camera::AutoMotionAxis axis) noexcept
    {
        using A = Cinema::Camera::AutoMotionAxis;
        using B = Cinema::Camera::AutoMotionBoundary;

        // Roll has no positional sweep. C10 FoV is explicitly TIMER-only. Keep
        // both numeric-only even if a stale UI/API command attempts to cycle.
        if (axis == A::Roll || axis == A::Fov) {
            auto& fixed = axis == A::Roll ? autoMotion_.roll : autoMotion_.fov;
            fixed.boundary = B::Numeric;
            Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetAutoMotion(autoMotion_);
            spdlog::info("M1_AUTOMOTION action=BOUNDARY axis={} boundary={} immutable=1",
                AutoMotionAxisName(axis), axis == A::Fov ? "TIMER" : "NUMERIC");
            return;
        }

        if (axis == A::RotationX || axis == A::RotationY) {
            auto& target = axis == A::RotationX ? autoMotion_.rotationX : autoMotion_.rotationY;
            float& angleCache = axis == A::RotationX ? autoRotationXAngleRange_ : autoRotationYAngleRange_;
            float& timerCache = axis == A::RotationX ? autoRotationXTimerSeconds_ : autoRotationYTimerSeconds_;
            if (target.boundary == B::Numeric) {
                angleCache = target.range;
                target.boundary = B::Collision; // BF25Q internal value = TIMER for Rotation.
                target.range = timerCache;
            } else {
                timerCache = target.range;
                target.boundary = B::Numeric;
                target.range = angleCache;
            }
            ++target.commandRevision; // re-anchor/restart the selected limiter domain.
            Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetAutoMotion(autoMotion_);
            spdlog::info(
                "M1_AUTOMOTION action=BOUNDARY axis={} boundary={} limiter={} range={}",
                AutoMotionAxisName(axis), AutoMotionBoundaryName(axis, target.boundary),
                AutoMotionLimiterName(target.limiter), target.range);
            return;
        }

        Cinema::Camera::AutoMotionAxisConfig* target = nullptr;
        switch (axis) {
        case A::OrbitX: target = &autoMotion_.orbitX; break;
        case A::OrbitY: target = &autoMotion_.orbitY; break;
        case A::PanX: target = &autoMotion_.panX; break;
        case A::PanY: target = &autoMotion_.panY; break;
        case A::Roll: break;
        case A::Zoom: target = &autoMotion_.zoom; break;
        case A::Fov: break;
        case A::Move: target = &autoMotion_.move; break;
        case A::RotationX: target = &autoMotion_.rotationX; break;
        case A::RotationY: target = &autoMotion_.rotationY; break;
        }
        if (!target) return;
        target->boundary = target->boundary == B::Numeric ? B::Collision :
            (target->boundary == B::Collision ? B::Both : B::Numeric);
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetAutoMotion(autoMotion_);
        spdlog::info(
            "M1_AUTOMOTION action=BOUNDARY axis={} boundary={} limiter={} range={}",
            AutoMotionAxisName(axis), AutoMotionBoundaryName(axis, target->boundary),
            AutoMotionLimiterName(target->limiter), target->range);
    }

    void StandaloneCameraRuntime::AdjustAutoMotionRange(Cinema::Camera::AutoMotionAxis axis, bool increase) noexcept
    {
        using A = Cinema::Camera::AutoMotionAxis;
        Cinema::Camera::AutoMotionAxisConfig* target = nullptr;
        float step = 1.0F;
        float minimum = 1.0F;
        float maximum = 1000.0F;
        switch (axis) {
        case A::OrbitX: target = &autoMotion_.orbitX; step = 0.0872664626F; minimum = 0.0872664626F; maximum = 6.283185307F; break; // 5 deg, max 360 deg
        case A::OrbitY: target = &autoMotion_.orbitY; step = 0.0872664626F; minimum = 0.0872664626F; maximum = 3.141592654F; break; // 5 deg, max 180 deg
        case A::PanX: target = &autoMotion_.panX; step = 10.0F; minimum = 5.0F; maximum = 5000.0F; break;
        case A::PanY: target = &autoMotion_.panY; step = 10.0F; minimum = 5.0F; maximum = 5000.0F; break;
        case A::Roll: target = &autoMotion_.roll; step = 0.0872664626F; minimum = 0.0872664626F; maximum = 6.283185307F; break; // 5 deg; default is 45 deg
        case A::Zoom: target = &autoMotion_.zoom; step = 0.5F; minimum = 0.5F; maximum = 60.0F; break; // timer seconds
        case A::Fov: target = &autoMotion_.fov; step = 0.5F; minimum = 0.5F; maximum = 60.0F; break; // timer seconds
        case A::Move: target = &autoMotion_.move; step = 0.5F; minimum = 0.5F; maximum = 60.0F; break; // timer seconds
        case A::RotationX:
            target = &autoMotion_.rotationX;
            if (target->boundary == Cinema::Camera::AutoMotionBoundary::Numeric) { step = 0.0872664626F; minimum = 0.0872664626F; maximum = 6.283185307F; }
            else { step = 0.5F; minimum = 0.5F; maximum = 60.0F; }
            break;
        case A::RotationY:
            target = &autoMotion_.rotationY;
            if (target->boundary == Cinema::Camera::AutoMotionBoundary::Numeric) { step = 0.0872664626F; minimum = 0.0872664626F; maximum = 3.141592654F; }
            else { step = 0.5F; minimum = 0.5F; maximum = 60.0F; }
            break;
        }
        if (!target) return;
        target->range = std::clamp(target->range + (increase ? step : -step), minimum, maximum);
        if (axis == A::RotationX) {
            if (target->boundary == Cinema::Camera::AutoMotionBoundary::Numeric) autoRotationXAngleRange_ = target->range;
            else autoRotationXTimerSeconds_ = target->range;
        } else if (axis == A::RotationY) {
            if (target->boundary == Cinema::Camera::AutoMotionBoundary::Numeric) autoRotationYAngleRange_ = target->range;
            else autoRotationYTimerSeconds_ = target->range;
        }
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetAutoMotion(autoMotion_);
        spdlog::info(
            "M1_AUTOMOTION action=RANGE axis={} range={} limiter={}",
            AutoMotionAxisName(axis), target->range, AutoMotionLimiterName(target->limiter));
    }

    bool StandaloneCameraRuntime::Begin(CommandContext context) noexcept
    {
        if (active_) return true;
        // QSI21 second fence: the input edge may be valid in the world, but
        // another menu can open before this queued command commits. Reject
        // safely, and release the provisional opening input firewall/quarantine.
        const auto worldStatus = Cinema::Input::WorldOnlyCinemaOpenPolicy::Probe();
        if (worldStatus != Cinema::Input::WorldOpeningBlock::None) {
            Cinema::Input::InputRouter::GetSingleton().CancelPendingStandaloneOpening();
            Bump("OPEN BLOCKED / RETURN TO WORLD");
            spdlog::warn("QSI21_OPEN_GUARD runtime=DENIED reason={} sessionStarted=0 cameraHostChanged=0",
                Cinema::Input::WorldOnlyCinemaOpenPolicy::Name(worldStatus));
            return false;
        }
        if (!Cinema::Control::WorldTeleportArrivalPolicy::CanOpenCinema(
             Cinema::Control::WorldTeleportTransfer::GetSingleton().Pending(),active_)) {
            Cinema::Input::InputRouter::GetSingleton().CancelPendingStandaloneOpening();
            Bump("TELEPORT SETTLING / CAMERA OPEN DEFERRED");
            spdlog::warn("M3_TP8 camera=STANDALONE_BEGIN_BLOCKED reason=TELEPORT_TRANSACTION_PENDING");
            return false;
        }
        if (!Cinema::Skyrim::CombatAIGate::IsInstalled()) {
            Cinema::Input::InputRouter::GetSingleton().CancelPendingStandaloneOpening();
            Bump("COMBAT AI GATE UNAVAILABLE");
            return false;
        }
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* camera = RE::PlayerCamera::GetSingleton();
        auto* ui = RE::UI::GetSingleton();
        if (!player || !player->Is3DLoaded() || !camera || camera->IsInFreeCameraMode() || (ui && ui->GameIsPaused())) {
            Cinema::Input::InputRouter::GetSingleton().CancelPendingStandaloneOpening();
            Bump("OPEN BLOCKED");
            return false;
        }

        Cinema::Core::Identity identity{};
        if (context.runtime.BeginSession(SessionKind::Standalone, identity) != RuntimeTransitionResult::Applied) {
            Bump("SESSION BUSY");
            return false;
        }
        if (context.host.RequestStart(Cinema::Host::HostKind::CinemaTFC, identity, context.tickCount) != Cinema::Host::HostTransitionResult::Applied) {
            context.terminal.Request(TerminalReason::Fault);
            return false;
        }

        Cinema::Skyrim::FramePumpHook::CancelNativeCameraExit();
        deferredNativeClose_=false;deferredNativeCloseAt_=0;
        active_ = true;
        ReleaseMusePovHeadtrack();
        Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonPovOrientation();
        Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonBodyBridge();
        Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovEyeCamera();
        RestoreMusePovSelfOcclusionGuard();
        RestorePlayerPovBodyVisibilityGuard();
        RestorePovNearDistance();
        Cinema::Input::InputRouter::GetSingleton().SetNativePlayerPovLook(false);
        entryWasFirstPerson_ = camera->IsInFirstPerson();
        firstPersonEnterPending_ = false;
        firstPersonActive_ = false;
        musePovActive_ = false;
        musePovActorFormId_ = 0;
        musePovActorLabel_ = "None";
        musePovLookYaw_ = 0.0F;
        musePovLookPitch_ = 0.0F;
        musePovLookRoll_ = 0.0F;
        musePovFovDegrees_ = 80.0F;
        musePovCollisionOffsetX_ = 0.0F;
        musePovCollisionOffsetY_ = 0.0F;
        musePovCollisionOffsetZ_ = 0.0F;
        musePovCollisionLatched_ = false;
        musePovCollisionTraceCount_ = 0;
        playerPovRoll_ = 0.0F;
        playerPovRollTraceCount_ = 0;
        playerPovHeadtrackActive_ = false;
        playerPovHeadtrackActorFormId_ = 0;
        playerPovHeadtrackActorLabel_ = "None";
        playerPovHeadtrackNode_ = Cinema::Control::ActorHeadLookTargetNode::Eyes;
        playerPovHeadtrackTraceCount_ = 0;
        Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovRenderRoll();
        Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovHeadtrackTarget();
        musePovInputTraceCount_ = 0;
        firstPersonExitPending_ = false;
        firstPersonExitTarget_ = Cinema::Camera::CameraModeKind::Orbit;
        firstPersonExitDeadlineMs_ = 0;
        firstPersonExitThirdPersonObserved_ = false;
        firstPersonExitThirdPersonStableSamples_ = 0;
        firstPersonExitThirdPersonObservedMs_ = 0;
        firstPersonUsed_ = false;
        droneTracking_ = false;
        ResetAutoRotation();
        btsEditorPointerLease_=false;
        btsEditorRestorePointer_=false;
        btsEditorSession_=0;
        pointerMode_ = true;  // Orbit hybrid: pointer cursor + camera input coexist.
        uiVisible_ = true;
        vanillaUiVisible_ = true; modsUiVisible_ = true; cleanView_ = false; UiMovieVisibilityLease::Get().Restore();
        ResetAutoMotion();
        slowMotion_ = false;
        settingsOpen_ = false;
        pickArmed_ = false;
        pairPickSlot_ = -1;
        nearbyOpen_ = false;
        nearbyChooserPurpose_ = NearbyChooserPurpose::None;
        nearbyCount_ = 0;
        nearbyFormIds_.fill(0);
        nearbyNames_.fill(std::string{});
        nearbyDistances_.fill(0.0F);
        requestedMode_ = Cinema::Camera::CameraModeKind::Orbit;
        lastInternalMode_ = requestedMode_;
        externalEnterPending_ = externalExitPending_ = externalClosePending_ = false;
        controlState_.Reset();
        movementGameplayHostActive_ = false;
        movementHostTransition_ = MovementHostTransition::None;
        playerPovTransition_ = PlayerPovTransition::None;
        playerPovSourceGameplay_ = false;
        playerPovResumeGameplay_ = false;
        playerPovEyeCameraPrepared_ = false;
        playerPovTdmHeadtrackingLeaseOwned_ = false;
        Cinema::Host::PlayerFirstPersonHost::GetSingleton().ForceRelease();
        Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().Restore();
        Cinema::Control::BodyMorphRuntime::GetSingleton().Release();
        Cinema::Control::EquipmentRuntime::GetSingleton().Release();
        Cinema::Control::ActorBehaviorRuntime::GetSingleton().QuiesceMovement();
        Cinema::Control::ActorPlacementRuntime::GetSingleton().Release();
        Cinema::Control::ActorBehaviorRuntime::GetSingleton().Release();
        Cinema::Control::ActorControlRuntime::GetSingleton().Release();
        Cinema::Control::ActorPoseRuntime::GetSingleton().Release();
        Cinema::Control::FaceEditorRuntime::GetSingleton().Release();
        Cinema::Control::AnimationPlayerRuntime::GetSingleton().Release();
        Cinema::Compat::SmoothCamCompat::GetSingleton().ReleaseCameraControl();
        Cinema::Compat::TDMCompat::GetSingleton().ReleaseAllCinemaAuthority();
        Cinema::Focus::FocusResolver::GetSingleton().ResetPlayerSpine2();
        ApplyControlState();
        auto& time = Cinema::Control::WorldTimeLeaseManager::GetSingleton();
        time.BeginSession();
        (void)time.SetPercent(Cinema::Settings::SettingsStore::GetSingleton().Snapshot().slowMotionPercent);
        Cinema::Control::WorldEnvironmentRuntime::GetSingleton().BeginSession();
        Cinema::Control::WorldFxRuntime::GetSingleton().BeginSession();
        Cinema::Control::WorldAudioRuntime::GetSingleton().BeginSession();
        Cinema::Control::WorldLightingRuntime::GetSingleton().BeginSession();
        Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().BeginSession();
        Cinema::Control::WorldMarkerRuntime::GetSingleton().BeginSession();
        Cinema::Control::WorldTeleportRuntime::GetSingleton().BeginSession();
        Cinema::Control::ActorPlacementRuntime::GetSingleton().BeginSession();
        Cinema::Control::ActorBehaviorRuntime::GetSingleton().BeginSession();
        Cinema::Input::InputRouter::GetSingleton().ConfigureSession(true, pointerMode_, requestedMode_);
        Cinema::UI::CinemaMenu::SetPointerActive(pointerMode_);
        Cinema::UI::CinemaMenu::Show();
        Cinema::Compat::FreeFlyCamAdapter::GetSingleton().SetCinemaLifecycleOwnership(true);

        if (!Cinema::Host::CinemaTFCHost::GetSingleton().Start(identity, context.tickCount)) {
            context.terminal.Request(TerminalReason::Fault);
            return false;
        }
        SetVanillaUiVisible(false);
        SetModsUiVisible(false);
        spdlog::info("CINEMA_HUD_LEASE standalone=ACQUIRED vanilla=0 mods=0 cinema=1 nativeGlobalGate=UNCHANGED");
        Bump("ORBIT / POINTER+CAMERA / UI SHOW");
        spdlog::info("M1_STANDALONE BEGIN defaultMuse=Player defaultNode=Spine2 movement=LOCK combat=LOCK pointer=ON cameraMouse=ON orbitHybrid=1 ui=SHOW");
        return true;
    }

    bool StandaloneCameraRuntime::BeginExternalScene(const Cinema::Core::ExternalScenePayload& payload, CommandContext context) noexcept
    {
        spdlog::info(
            "M1_PROVIDER_BEGIN checkpoint=ENTER providerSession={} actors={} active={} external={} freeCam={} tick={}",
            payload.providerSessionId, payload.actorCount, active_ ? 1 : 0, externalScene_ ? 1 : 0,
            (RE::PlayerCamera::GetSingleton() && RE::PlayerCamera::GetSingleton()->IsInFreeCameraMode()) ? 1 : 0,
            context.tickCount);
        if (payload.providerSessionId == 0 || payload.actorCount == 0) return false;
        if (!Cinema::Skyrim::CombatAIGate::IsInstalled()) { Bump("COMBAT AI GATE UNAVAILABLE"); return false; }
        if (active_) {
            if (externalScene_ && providerSessionId_ == payload.providerSessionId) {
                UpdateExternalScene(payload);
                return true;
            }
            Bump("PROVIDER BUSY");
            return false;
        }
        if (!Cinema::Control::WorldTeleportArrivalPolicy::CanOpenCinema(
             Cinema::Control::WorldTeleportTransfer::GetSingleton().Pending(),active_)) {
            Bump("TELEPORT SETTLING / PROVIDER CAMERA DEFERRED");
            spdlog::warn("M3_TP8 camera=EXTERNAL_BEGIN_BLOCKED reason=TELEPORT_TRANSACTION_PENDING providerSession={}",
                payload.providerSessionId);
            return false;
        }

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* camera = RE::PlayerCamera::GetSingleton();
        auto* ui = RE::UI::GetSingleton();
        if (!player || !player->Is3DLoaded() || !camera || (ui && ui->GameIsPaused())) {
            Bump("PROVIDER OPEN BLOCKED");
            return false;
        }

        Cinema::Core::Identity identity{};
        if (context.runtime.BeginSession(SessionKind::ExternalScene, identity) != RuntimeTransitionResult::Applied) {
            Bump("PROVIDER SESSION BUSY");
            return false;
        }
        // Provider-native TFC can arrive many rendered frames after ThreadStarted.
        // Keep standalone strict, but give this exact provider identity a broad
        // secondary claim/timeout window. Physical fallback remains wall-clock bounded.
        if (context.host.RequestStart(
                Cinema::Host::HostKind::CinemaTFC, identity, context.tickCount,
                kExternalHostCoordinatorWindowTicks, kExternalHostCoordinatorWindowTicks) !=
            Cinema::Host::HostTransitionResult::Applied) {
            context.terminal.Request(TerminalReason::Fault);
            return false;
        }
        spdlog::info(
            "M1_PROVIDER_BEGIN checkpoint=SESSION_ARMED providerSession={} session={} host={} epoch={} writer={} tick={}",
            payload.providerSessionId, identity.sessionId, identity.hostId, identity.sceneEpoch, identity.writerEpoch, context.tickCount);

        Cinema::Skyrim::FramePumpHook::CancelNativeCameraExit();
        deferredNativeClose_=false;deferredNativeCloseAt_=0;
        active_ = true;
        ReleaseMusePovHeadtrack();
        Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonPovOrientation();
        Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonBodyBridge();
        Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovEyeCamera();
        RestoreMusePovSelfOcclusionGuard();
        RestorePlayerPovBodyVisibilityGuard();
        RestorePovNearDistance();
        Cinema::Input::InputRouter::GetSingleton().SetNativePlayerPovLook(false);
        entryWasFirstPerson_ = camera && camera->IsInFirstPerson();
        firstPersonEnterPending_ = false;
        firstPersonActive_ = false;
        musePovActive_ = false;
        musePovActorFormId_ = 0;
        musePovActorLabel_ = "None";
        musePovLookYaw_ = 0.0F;
        musePovLookPitch_ = 0.0F;
        musePovLookRoll_ = 0.0F;
        musePovFovDegrees_ = 80.0F;
        musePovCollisionOffsetX_ = 0.0F;
        musePovCollisionOffsetY_ = 0.0F;
        musePovCollisionOffsetZ_ = 0.0F;
        musePovCollisionLatched_ = false;
        musePovCollisionTraceCount_ = 0;
        musePovInputTraceCount_ = 0;
        firstPersonExitPending_ = false;
        firstPersonExitTarget_ = Cinema::Camera::CameraModeKind::Orbit;
        firstPersonExitDeadlineMs_ = 0;
        firstPersonExitThirdPersonObserved_ = false;
        firstPersonExitThirdPersonStableSamples_ = 0;
        firstPersonExitThirdPersonObservedMs_ = 0;
        firstPersonUsed_ = false;
        playerPovTransition_ = PlayerPovTransition::None;
        playerPovSourceGameplay_ = false;
        playerPovResumeGameplay_ = false;
        playerPovEyeCameraPrepared_ = false;
        playerPovTdmHeadtrackingLeaseOwned_ = false;
        Cinema::Host::PlayerFirstPersonHost::GetSingleton().ForceRelease();
        droneTracking_ = false;
        ResetAutoRotation();
        externalScene_ = true;
        providerEndPending_ = false;
        providerHostRecovering_ = false;
        providerAuthorityReady_ = false;
        providerSessionId_ = payload.providerSessionId;
        PublishProviderCapture(payload);
        externalSceneFlags_ = payload.flags;
        externalActorCount_ = payload.actorCount;
        externalActorFormIds_ = payload.actorFormIds;
        externalControls_ = payload.controls;
        btsEditorPointerLease_=false;
        btsEditorRestorePointer_=false;
        btsEditorSession_=0;
        pointerMode_ = true;  // Orbit hybrid: pointer cursor + camera input coexist.
        uiVisible_ = true;
        vanillaUiVisible_ = true; modsUiVisible_ = true; cleanView_ = false; UiMovieVisibilityLease::Get().Restore();
        ResetAutoMotion();
        slowMotion_ = false;
        settingsOpen_ = false;
        pickArmed_ = false;
        pairPickSlot_ = -1;
        nearbyOpen_ = false;
        nearbyChooserPurpose_ = NearbyChooserPurpose::None;
        nearbyCount_ = 0;
        nearbyFormIds_.fill(0);
        nearbyNames_.fill(std::string{});
        nearbyDistances_.fill(0.0F);
        requestedMode_ = Cinema::Camera::CameraModeKind::Orbit;
        lastInternalMode_ = requestedMode_;
        externalEnterPending_ = externalExitPending_ = externalClosePending_ = false;
        providerHostRecoveryDeadlineMs_ = 0;
        providerHostRecoveryCount_ = 0;
        providerTfcContextDepthObserved_ = 0;
        controlState_.Reset();

        spdlog::info("M1_PROVIDER_BEGIN checkpoint=STATE_RESET providerSession={} actors={}", payload.providerSessionId, payload.actorCount);
        Cinema::Focus::FocusResolver::GetSingleton().SetSceneActors(payload.actorFormIds.data(), payload.actorCount, true);
        auto& improvedCamera = Cinema::Compat::ImprovedCameraCompat::GetSingleton();
        improvedCamera.Refresh();
        spdlog::info(
            "M1_PROVIDER_BEGIN checkpoint=FOCUS_COMPAT_READY providerSession={} improvedCamera={}",
            payload.providerSessionId, improvedCamera.Detected() ? 1 : 0);

        // R010P authority order: establish/adopt native TFC FIRST. Only after
        // RuntimeCoordinator commits the host do we lock ControlMap, acquire the
        // input firewall/quarantine, and show Cinema UI. Improved Camera SE-NG
        // classifies disabled movement in ThirdPerson as a scripted-camera state;
        // locking first can therefore make two camera frameworks react at once.
        auto& tfc = Cinema::Host::CinemaTFCHost::GetSingleton();
        const bool adoptNative = (payload.flags & CinemaAPI::V1::EXTERNAL_SCENE_ADOPT_NATIVE_TFC) != 0;
        bool hostReady = false;
        spdlog::info(
            "M1_PROVIDER_BEGIN checkpoint=HOST_ARM_ENTER providerSession={} adoptNative={} freeCam={}",
            payload.providerSessionId, adoptNative ? 1 : 0, camera->IsInFreeCameraMode() ? 1 : 0);
        if (adoptNative) {
            hostReady = tfc.AwaitExternalBegin(identity, context.tickCount);
            // OStim normally issues its native FreeCamera begin about 250 ms
            // after ThreadStarted. Use a wall-clock grace window rather than a
            // frame-count window so high FPS cannot make Cinema start TFC first
            // and then have OStim's delayed toggle turn it back off.
            externalHostFallbackDeadlineMs_ = ::GetTickCount64() + 400ULL;
        } else {
            Cinema::Compat::FreeFlyCamAdapter::GetSingleton().SetCinemaLifecycleOwnership(true);
            hostReady = tfc.Start(identity, context.tickCount);
            externalHostFallbackDeadlineMs_ = 0;
        }
        spdlog::info(
            "M1_PROVIDER_BEGIN checkpoint=HOST_ARM_EXIT providerSession={} hostReady={} freeCam={} beginArmed={}",
            payload.providerSessionId, hostReady ? 1 : 0, camera->IsInFreeCameraMode() ? 1 : 0, tfc.BeginArmed() ? 1 : 0);
        if (!hostReady) {
            context.terminal.Request(TerminalReason::Fault);
            return false;
        }

        Bump("PROVIDER / CAMERA AUTHORITY PENDING");
        spdlog::info(
            "M1_PROVIDER BEGIN providerSession={} actors={} defaultMode=ORBIT adoptNativeTfc={} leftHandOrbit={} authorityOrder=TFC>CONTROL>INPUT>UI controls=DEFERRED improvedCamera={}",
            providerSessionId_, payload.actorCount, adoptNative ? 1 : 0, payload.controls.enabled ? 1 : 0,
            improvedCamera.Detected() ? 1 : 0);
        Cinema::Public::PublicApiService::GetSingleton().PublishProviderEvent(
            CinemaAPI::V1::EventType::ProviderSessionStarted,
            identity.sessionId,
            providerSessionId_,
            payload.actorCount);
        return true;
    }

    void StandaloneCameraRuntime::UpdateExternalScene(const Cinema::Core::ExternalScenePayload& payload) noexcept
    {
        if (!active_ || !externalScene_ || payload.providerSessionId != providerSessionId_) return;

        const bool flagsChanged = payload.flags != externalSceneFlags_;
        bool actorsChanged = payload.actorCount != externalActorCount_;
        if (!actorsChanged) {
            for (std::size_t i = 0; i < externalActorFormIds_.size(); ++i) {
                if (payload.actorFormIds[i] != externalActorFormIds_[i]) {
                    actorsChanged = true;
                    break;
                }
            }
        }

        // Provider node metadata is not part of ABI-v1. If actors and flags are
        // unchanged, this update cannot alter Cinema runtime state. Treat it as
        // an idempotent no-op: no FocusResolver churn, no revision bump, and no
        // Scaleform repaint. This is a provider-independent backstop even when a
        // consumer accidentally publishes redundant NodeChanged updates.
        if (!flagsChanged && !actorsChanged) {
            spdlog::debug(
                "M1_PROVIDER UPDATE providerSession={} action=NOOP_SAME_PAYLOAD uiRevisionStable=1 mode={}",
                providerSessionId_, CameraModeName(requestedMode_));
            return;
        }

        externalSceneFlags_ = payload.flags;
        if (actorsChanged) {
            Cinema::Control::DialoguePlayerRuntime::GetSingleton().Release();
            Cinema::Control::BodyMorphRuntime::GetSingleton().Release();
            Cinema::Control::EquipmentRuntime::GetSingleton().Release();
            PublishProviderCapture(payload);
            externalActorCount_ = payload.actorCount;
            externalActorFormIds_ = payload.actorFormIds;
            // Input and focus-node ownership are session-scoped. Preserve the
            // selected focus node and let Orbit continuity blend real membership
            // changes instead of resetting the camera on a provider node change.
            Cinema::Focus::FocusResolver::GetSingleton().SetSceneActors(
                payload.actorFormIds.data(), payload.actorCount, false);
        }
        Bump("PROVIDER MATERIAL UPDATE");
        spdlog::info(
            "M1_PROVIDER UPDATE providerSession={} actors={} flagsChanged={} actorsChanged={} mode={}",
            providerSessionId_, payload.actorCount, flagsChanged ? 1 : 0, actorsChanged ? 1 : 0,
            CameraModeName(requestedMode_));
    }

    void StandaloneCameraRuntime::ActivateExternalAuthorityIfReady(CommandContext context) noexcept
    {
        if (!active_ || !externalScene_ || providerAuthorityReady_ || providerEndPending_) return;

        const auto runtime = context.runtime.Snapshot();
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (runtime.state != SessionState::Running || !runtime.writerActive || !camera || !camera->IsInFreeCameraMode()) {
            return;
        }

        // Camera authority is physically established. Apply the OStim context
        // gameplay lease now: Vanilla movement/combat remain isolated while
        // OStim-native controls are admitted through the provider replay lane.
        // This prevents leaked ReadyWeapon/Activate/UI actions without freezing
        // OStim navigation or Cinema camera input.
        ApplyControlState();
        Bump("PROVIDER CONTROLS FILTERED");

        auto& time = Cinema::Control::WorldTimeLeaseManager::GetSingleton();
        time.BeginSession();
        (void)time.SetPercent(Cinema::Settings::SettingsStore::GetSingleton().Snapshot().slowMotionPercent);
        Cinema::Control::WorldEnvironmentRuntime::GetSingleton().BeginSession();
        Cinema::Control::WorldFxRuntime::GetSingleton().BeginSession();
        Cinema::Control::WorldAudioRuntime::GetSingleton().BeginSession();
        Cinema::Control::WorldLightingRuntime::GetSingleton().BeginSession();
        Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().BeginSession();
        Cinema::Control::WorldMarkerRuntime::GetSingleton().BeginSession();
        Cinema::Control::WorldTeleportRuntime::GetSingleton().BeginSession();
        Cinema::Control::ActorPlacementRuntime::GetSingleton().BeginSession();
        Cinema::Control::ActorBehaviorRuntime::GetSingleton().BeginSession();

        auto& input = Cinema::Input::InputRouter::GetSingleton();
        // Publish provider polling trust before enabling the process-wide
        // quarantine. OStim 7.5.x imports GetKeyState while its BSInput sinks
        // are also privately replayed; zeroing that polling path creates an
        // intermittent start-state dead zone even when replay later resolves.
        if (externalControls_.enabled && externalControls_.nativeSinkModule[0] != '\0') {
            Cinema::Input::HotkeyQuarantine::GetSingleton().SetTrustedPollingModules(
                externalControls_.nativeSinkModule.data());
        } else {
            Cinema::Input::HotkeyQuarantine::GetSingleton().ClearTrustedPollingModules();
        }
        // BF14: OStim uses filtered exclusive input. Cinema owns the physical
        // boundary; native OStim keys are replayed only to declared provider
        // sinks, while Cinema hotkeys and unrelated actions never escape.
        input.ConfigureExternalControls(true, externalControls_);
        input.ConfigureSession(true, pointerMode_, requestedMode_);

        Cinema::UI::CinemaMenu::SetPointerActive(pointerMode_);
        if (uiVisible_) Cinema::UI::CinemaMenu::Show(); else Cinema::UI::CinemaMenu::Hide();

        providerAuthorityReady_ = true;
        providerTfcContextDepthObserved_ = CountTfcInputContext();
        Bump("OCINEMA / ORBIT");
        const auto& improvedCamera = Cinema::Compat::ImprovedCameraCompat::GetSingleton();
        spdlog::info(
            "M1_PROVIDER authority=STABLE providerSession={} session={} order=TFC>CONTROL>INPUT>UI movement=LOCK combat=LOCK input=FILTERED_EXCLUSIVE ui={} improvedCamera={} module='{}' tfcContextDepth={}",
            providerSessionId_, runtime.identity.sessionId, uiVisible_ ? "SHOW" : "HIDE",
            improvedCamera.Detected() ? 1 : 0, improvedCamera.ModuleName(), providerTfcContextDepthObserved_);
    }

    void StandaloneCameraRuntime::RequestExternalSceneEnd(std::uint64_t providerSessionId, CommandContext context) noexcept
    {
        if (!active_ || !externalScene_ || providerSessionId == 0 || providerSessionId != providerSessionId_) return;
        if (providerEndPending_) return;

        providerEndPending_ = true;
        Cinema::Control::DialoguePlayerRuntime::GetSingleton().Release();
        Cinema::Control::BodyMorphRuntime::GetSingleton().Release();
        Cinema::Control::EquipmentRuntime::GetSingleton().Release();
        ClearProviderCapture();
        providerHostRecovering_ = false;
        providerHostRecoveryDeadlineMs_ = 0;
        spdlog::info(
            "M1_PROVIDER END_CONTEXT providerSession={} tfcContextDepth={} freeCam={} observedDepth={}",
            providerSessionId_, CountTfcInputContext(),
            (RE::PlayerCamera::GetSingleton() && RE::PlayerCamera::GetSingleton()->IsInFreeCameraMode()) ? 1 : 0,
            providerTfcContextDepthObserved_);
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().RevokeWriter();
        // Keep provider-native replay armed through WAIT_NATIVE_END. OStim owns
        // the physical TFC shutdown and can still emit final key-up/control edges;
        // dropping the provider lane early can create a stuck/latching action.
        Cinema::UI::CinemaMenu::Hide();
        uiVisible_ = false;
        Bump("PROVIDER END PENDING");

        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || !camera->IsInFreeCameraMode()) {
            spdlog::info("M1_PROVIDER END providerSession={} nativeTfc=0 terminal=NOW", providerSessionId_);
            context.terminal.Request(TerminalReason::NormalCompletion);
            return;
        }

        // IMPORTANT: never toggle TFC here. This command is reached from the
        // deferred OCinema ThreadEnded path while OStim owns its own shutdown.
        // Orbit/Drone waits for CinemaTFCHost::ObserveEnd; external FREE waits
        // for PlayerCamera::IsInFreeCameraMode() to become false.
        spdlog::info("M1_PROVIDER END providerSession={} nativeTfc=1 terminal=WAIT_NATIVE_END noToggle=1", providerSessionId_);
    }

    bool StandaloneCameraRuntime::ArmCellTransferResume(
        Control::CellTransferResumePolicy::Kind kind,std::uint32_t sourceCell,
        std::uint32_t reference,std::uint32_t targetCell) noexcept
    {
        using Kind=Control::CellTransferResumePolicy::Kind;
        if(kind==Kind::None||!active_||externalScene_||!sourceCell||
           cellTransferResume_.kind!=Kind::None)return false;
        if(!Cinema::Skyrim::CombatAIGate::BeginSession())return false;
        cellTransferResume_={};
        auto& tx=cellTransferResume_;
        tx.kind=kind;tx.sourceCell=sourceCell;tx.targetCell=targetCell;
        tx.reference=reference;tx.combatHeld=true;
        tx.beganAt=std::chrono::steady_clock::now();
        spdlog::info("M3_TP11 transfer=RESUME_ARMED kind={} origin={:08X} expected={:08X} reference={:08X} combatBridge=HELD menuWillReopen=1",
            Control::CellTransferResumePolicy::Name(kind),sourceCell,targetCell,reference);
        return true;
    }

    void StandaloneCameraRuntime::CancelCellTransferResume(const char* reason) noexcept
    {
        using Kind=Control::CellTransferResumePolicy::Kind;
        auto& tx=cellTransferResume_;
        if(tx.kind==Kind::None)return;
        spdlog::info("M3_TP11 transfer=RESUME_RETIRED kind={} outcome={} combatBridgeRelease={}",
            Control::CellTransferResumePolicy::Name(tx.kind),
            reason?reason:"UNKNOWN",tx.combatHeld);
        if(tx.combatHeld)Cinema::Skyrim::CombatAIGate::EndSession();
        tx={};
    }

    void StandaloneCameraRuntime::TickCellTransferResume(CommandContext context) noexcept
    {
        using namespace Control::CellTransferResumePolicy;
        auto& tx=cellTransferResume_;
        if(tx.kind==Kind::None)return;
        const auto now=std::chrono::steady_clock::now();
        if(tx.kind==Kind::Teleport){
            const auto& transfer=Control::WorldTeleportTransfer::GetSingleton();
            if(const auto actual=transfer.DestinationCell();actual)tx.targetCell=actual;
            // Native transfer owns its global and rollback timeouts.
            // Do not retire the camera resume while an authorized transfer is still active.
            if(transfer.Pending()){tx.beganAt=now;tx.stableFrames=0;tx.stableAt={};}
        }
        if(now-tx.beganAt>std::chrono::seconds(45)){
            spdlog::warn("M3_TP11 transfer=RESUME_ABORT kind={} reason=NATIVE_CELL_OR_CAMERA_NOT_READY_45S",Name(tx.kind));
            CancelCellTransferResume("TIMEOUT_45S");
            return;
        }
        if(active_){
            if(tx.kind==Kind::PlayerLoadDoor){
                // An accepted Activate() does not prove XTEL completed.
                // Do not tear down ActorBehavior's native handoff before the
                // Player actually leaves the source Cell.
                const auto* doorPlayer=RE::PlayerCharacter::GetSingleton();
                const auto* doorCell=doorPlayer?doorPlayer->GetParentCell():nullptr;
                if(!doorCell||doorCell->GetFormID()==tx.sourceCell)return;
            }
            if(!tx.closeIssued){
                tx.closeIssued=true;
                spdlog::info("M3_TP11 transfer=YIELD_NATIVE kind={} next=CLOSE_TFC_KEEP_COMBAT_BRIDGE",Name(tx.kind));
                RequestClose(context);
            }
            return;
        }
        // Never open Cinema before the old session's host and terminal have
        // finished. On real Save Load/New Game, Plugin.cpp cancels this intent.
        const auto session=context.runtime.Snapshot();
        if(session.state!=SessionState::Idle||!session.identity.IsZero())return;
        auto* player=RE::PlayerCharacter::GetSingleton();
        auto* camera=RE::PlayerCamera::GetSingleton();
        auto* ui=RE::UI::GetSingleton();
        if(!player||!camera)return;
        const auto* cell=player->GetParentCell();
        const bool attached=cell&&cell->IsAttached();
        const bool worldMatched=!cell?false:
            cell->IsInteriorCell() ||
            (cell->GetRuntimeData().worldSpace&&
             player->GetWorldspace()==cell->GetRuntimeData().worldSpace);
        const bool cameraReady=camera->currentState.get()&&
            Skyrim::CameraReturnPolicy::NativeReturnState(
                static_cast<unsigned>(camera->currentState->id))&&
            !camera->IsInFreeCameraMode()&&
            !Skyrim::FramePumpHook::IsNativeCameraExitPending();
        const bool changed=cell&&cell->GetFormID()!=tx.sourceCell;
        const bool teleportPending=Control::WorldTeleportTransfer::GetSingleton().Pending();
        // Detect settling on an actual native Player position, not a moving
        // reference or its stale editor transform.
        bool sampledStable=false;
        if(attached&&player->Is3DLoaded()&&
           std::isfinite(player->GetPositionX())&&
           std::isfinite(player->GetPositionY())&&
           std::isfinite(player->GetPositionZ())){
            const auto actual=player->GetPosition();
            if(tx.stableFrames==0||
               actual.GetDistance(tx.stablePosition)>=32.f){
                tx.stablePosition=actual;tx.stableAt=now;tx.stableFrames=1;
            }else ++tx.stableFrames;
            sampledStable=tx.stableFrames>=8U&&
               now-tx.stableAt>=std::chrono::milliseconds(500);
        }else{
            tx.stableFrames=0;tx.stableAt={};
        }
        const Observation sample{
            true,cameraReady,player->Is3DLoaded(),attached,worldMatched,
            ui&&ui->GameIsPaused(),teleportPending,changed,sampledStable
        };
        if(!Eligible(tx.kind,sample))return;
        // A Player teleport can also fail safely at its origin; report the
        // failure inside Cinema rather than leaving the UI permanently closed.
        if(tx.kind==Kind::Teleport&&tx.targetCell!=0&&cell&&
           cell->GetFormID()!=tx.targetCell&&cell->GetFormID()!=tx.sourceCell)
            return;
        spdlog::info("M3_TP11 transfer=RESUME_READY kind={} cell={:08X} source={:08X} expected={:08X} changed={} combatHeld={} camera=NATIVE positionStable=1",
            Name(tx.kind),cell?cell->GetFormID():0U,tx.sourceCell,
            tx.targetCell,changed,tx.combatHeld);
        if(Begin(context)){
            // Begin->ScenePassive acquires a new combat lease before the
            // bridge lease is released. No hostile update gap is introduced.
            CancelCellTransferResume("CINEMA_MENU_OPEN_COMBAT_REACQUIRED");
            spdlog::info("M3_TP11 transfer=RESUMED menu=OPEN combatGate={} nativeCell={:08X}",
                Skyrim::CombatAIGate::Active(),cell?cell->GetFormID():0U);
        }
    }

    void StandaloneCameraRuntime::RequestClose(CommandContext context) noexcept
    {
        if (!active_) return;

        // BF25D: a physical TFC <-> ThirdPerson handoff is deliberately short,
        // but Close must still be safe if the user hits it in that window.
        // Terminal cleanup owns the emergency release of both hosts and the
        // SmoothCam lease; do not try to manufacture an End ACK for a host that
        // has not finished becoming active yet.
        if(deferredNativeClose_){
            Bump("CLOSING / WAITING FOR NATIVE GET UP");
            return;
        }
        if (movementHostTransition_ != MovementHostTransition::None) {
            context.terminal.Request(TerminalReason::NormalCompletion);
            Bump("CLOSING / HOST HANDOFF CLEANUP");
            spdlog::info("M1_MOVEMENT_HOST close=TERMINAL_CLEANUP transition={}", static_cast<int>(movementHostTransition_));
            return;
        }

        if (musePovActive_) {
            Cinema::Skyrim::PlayerCameraBackend::GetSingleton().ClearMusePovPose();
            const auto actorFormId = musePovActorFormId_;
            ReleaseMusePovHeadtrack();
            RestoreMusePovSelfOcclusionGuard();
            RestorePovNearDistance();
            musePovActive_ = false;
            musePovActorFormId_ = 0;
            musePovActorLabel_ = "None";
            musePovLookYaw_ = 0.0F;
            musePovLookPitch_ = 0.0F;
            musePovLookRoll_ = 0.0F;
            musePovFovDegrees_ = 80.0F;
            musePovInputTraceCount_ = 0;
            firstPersonActive_ = false;
            context.terminal.Request(TerminalReason::NormalCompletion);
            Bump("MUSE POV EXIT / CLOSE");
            spdlog::info(
                "M1_FIRST_PERSON state=CLOSE backend=MUSE_TFC muse={:08X} nativeCameraMutation=0 playerVisibilityMutation=0",
                actorFormId);
            return;
        }
        if (firstPersonActive_ || firstPersonEnterPending_ || firstPersonExitPending_ ||
            playerPovTransition_ != PlayerPovTransition::None) {
            playerPovRoll_ = 0.0F;
            Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovRenderRoll();
            ClearPlayerPovHeadtrack("CLOSE");
            Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonPovOrientation();
            ReleaseMusePovHeadtrack();
            RestorePovNearDistance();
            Cinema::Input::InputRouter::GetSingleton().SetNativePlayerPovLook(false);
            Cinema::Host::PlayerFirstPersonHost::GetSingleton().ForceRelease();
            playerPovTransition_ = PlayerPovTransition::None;
            playerPovSourceGameplay_ = false;
            playerPovResumeGameplay_ = false;
            if (auto* camera = RE::PlayerCamera::GetSingleton(); camera && (firstPersonActive_ || firstPersonExitPending_)) {
                if (entryWasFirstPerson_) (void)camera->ForceFirstPerson();
                else (void)camera->ForceThirdPerson();
            }
            // Restore render ownership only after the native camera destination
            // is selected, preventing a one-frame head/body flash at eye level.
            Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonBodyBridge();
            Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovEyeCamera();
            playerPovEyeCameraPrepared_ = false;
            RestoreMusePovSelfOcclusionGuard();
            firstPersonActive_ = false;
            firstPersonEnterPending_ = false;
            firstPersonExitPending_ = false;
            firstPersonExitDeadlineMs_ = 0;
            firstPersonExitThirdPersonObserved_ = false;
            firstPersonExitThirdPersonStableSamples_ = 0;
            firstPersonExitThirdPersonObservedMs_ = 0;
            context.terminal.Request(TerminalReason::NormalCompletion);
            Bump("FIRST PERSON EXIT / CLOSE");
            return;
        }
        if (Cinema::Compat::FreeFlyCamAdapter::GetSingleton().ExternalActive()) {
            auto& ffc = Cinema::Compat::FreeFlyCamAdapter::GetSingleton();
            if (!ffc.ExitExternalFree()) {
                context.terminal.Request(TerminalReason::Fault);
                return;
            }
            ffc.SetCinemaLifecycleOwnership(true);
            context.terminal.Request(TerminalReason::NormalCompletion);
            Bump("FREE EXIT / CLOSE");
            return;
        }

        const auto runtime = context.runtime.Snapshot();
        if (runtime.identity.IsZero()) {
            context.terminal.Request(TerminalReason::Cancelled);
            return;
        }
        // R45B3J: never initiate gameplay-camera reentry while the owned
        // Player path/furniture request is still being driven by Cinema.
        // Native seated actors finish their get-up via their own animation;
        // terminal cleanup owns the remaining furniture lease.
        auto& actorBehavior = Cinema::Control::ActorBehaviorRuntime::GetSingleton();
        const bool hadNativeInteraction = actorBehavior.NativeInteractionIssuedThisSession();
        actorBehavior.QuiesceMovement();
        if(!externalScene_&&!movementGameplayHostActive_&&hadNativeInteraction&&
           actorBehavior.PlayerNativeFurnitureExitPending()){
            deferredNativeClose_=true;
            deferredNativeCloseAt_=::GetTickCount64();
            Bump("CLOSING / WAITING FOR NATIVE FURNITURE GET UP");
            spdlog::info("M1_CAMERA_EXIT_HANDOFF state=WAIT_FURNITURE_GETUP player=00000014 posture={} nativeTfc=1 actorUpdateLease=RETAINED noCameraEnd=1",
                RE::PlayerCharacter::GetSingleton()?static_cast<unsigned>(RE::PlayerCharacter::GetSingleton()->GetSitSleepState()):0U);
            return;
        }
        spdlog::info("M1_CAMERA_EXIT_HANDOFF phase=PRE_TFC_END interaction={} actorQuiesced=1 restorePov={} nativeMotionTeleport=0",
            hadNativeInteraction,entryWasFirstPerson_?"FIRSTPERSON":"THIRDPERSON");
        Cinema::Core::Identity closing{};
        if (context.runtime.BeginClose(runtime.identity, closing) != RuntimeTransitionResult::Applied) return;
        (void)context.host.RefreshIdentity(closing);
        if (context.host.RequestEnd(closing, context.tickCount) != Cinema::Host::HostTransitionResult::Applied) {
            context.terminal.Request(TerminalReason::Fault);
            return;
        }
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().RevokeWriter();
        const bool endingGameplayHost = movementGameplayHostActive_;
        // R45B3K regression: the native FreeCamera End ACK can be observed
        // even when CinemaTFCHost::End returns false. R45B3J armed recovery
        // only AFTER the call returned true; Jorrvaskr produced interaction=1
        // and ACK_END but no recovery ARMED, leaving a below-floor POV.
        // Arm BEFORE any native End mutation; the deferred observer waits
        // for a real gameplay camera and never writes during TFC ownership.
        if(hadNativeInteraction&&!endingGameplayHost&&!externalScene_)
            Cinema::Skyrim::FramePumpHook::ArmNativeCameraExit(entryWasFirstPerson_);
        if (endingGameplayHost) {
            Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().Restore();
        }
        const bool hostEnded = endingGameplayHost
            ? Cinema::Host::GameplayCameraHost::GetSingleton().End(closing, context.tickCount)
            : Cinema::Host::CinemaTFCHost::GetSingleton().End(closing, context.tickCount);
        auto* finalCamera=RE::PlayerCamera::GetSingleton();
        spdlog::info("M1_CAMERA_EXIT_HANDOFF phase=HOST_END_RESULT accepted={} nativeTfc={} endingGameplayHost={} interaction={} fallback=TERMINAL_RELEASE_IF_NEEDED",
            hostEnded,finalCamera&&finalCamera->IsInFreeCameraMode(),
            endingGameplayHost,hadNativeInteraction);
        if (!hostEnded) {
            context.terminal.Request(TerminalReason::Fault);
        }
        Bump(endingGameplayHost ? "CLOSING / GAMEPLAY HOST" : "CLOSING");
    }

    void StandaloneCameraRuntime::ApplyControlState() noexcept
    {
        const auto state = controlState_.Snapshot();
        (void)Cinema::Control::ControlLeaseManager::GetSingleton().Apply(state.movementLocked || Cinema::Control::ActorBehaviorRuntime::GetSingleton().PlayerIdleRequested(), state.combatLocked);

        // BF25D: AnimCam is no longer a flag written into an inactive cached
        // ThirdPersonState. The bridge is enabled only after the physical camera
        // host has completed its TFC -> ThirdPerson handoff.
        if (externalScene_) Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().Restore();

        Bump(state.movementLocked ? "MOVEMENT+COMBAT LOCK" : (state.combatLocked ? "MOVEMENT FREE / COMBAT LOCK" : "MOVEMENT+COMBAT FREE"));
    }

    void StandaloneCameraRuntime::ReconcileMovementCameraHost(CommandContext context) noexcept
    {
        if (!active_ || externalScene_ || firstPersonActive_ || firstPersonEnterPending_ || firstPersonExitPending_ ||
            Cinema::Compat::FreeFlyCamAdapter::GetSingleton().ExternalActive()) return;
        if (movementHostTransition_ != MovementHostTransition::None) return;

        const auto state = controlState_.Snapshot();
        const bool wantGameplayHost = !state.movementLocked && IsOrbitFamily(requestedMode_);
        if (wantGameplayHost == movementGameplayHostActive_) return;

        const auto runtime = context.runtime.Snapshot();
        if (runtime.state != SessionState::Running || runtime.identity.IsZero()) return;

        if (wantGameplayHost) {
            // BF25M: native ThirdPerson is still mandatory for Vanilla locomotion,
            // but capture the current rendered Cinema camera before TFC is
            // released so the visual handoff cannot pop to the gameplay rig in
            // one frame. The bridge is finite/render-only and self-retires.
            Cinema::Skyrim::ThirdPersonRollHook::BeginThirdPersonHandoff();
            Cinema::Skyrim::ThirdPersonRollHook::SetAutoRotationRenderEnabled(false);
            spdlog::info("M1_AUTO_ROTATION hostTransition=TO_GAMEPLAY render=DISABLED integrate=PAUSED");
            auto& tdm = Cinema::Compat::TDMCompat::GetSingleton();
            if (!tdm.AcquireFreeMovementIsolation()) {
                controlState_.Reset();
                ApplyControlState();
                spdlog::error("M1_MOVEMENT_HOST transition=TO_GAMEPLAY result=TDM_DENIED hostPreserved=TFC movement=LOCK");
                return;
            }

            auto& smoothCam = Cinema::Compat::SmoothCamCompat::GetSingleton();
            if (!smoothCam.AcquireCameraControl()) {
                tdm.ReleaseFreeMovementIsolation();
                controlState_.Reset();
                ApplyControlState();
                spdlog::error("M1_MOVEMENT_HOST transition=TO_GAMEPLAY result=SMOOTHCAM_DENIED hostPreserved=TFC movement=LOCK");
                return;
            }
            Cinema::Skyrim::PlayerCameraBackend::GetSingleton().RevokeWriter();
            if (context.host.RequestEnd(runtime.identity, context.tickCount) != Cinema::Host::HostTransitionResult::Applied ||
                !Cinema::Host::CinemaTFCHost::GetSingleton().End(runtime.identity, context.tickCount)) {
                smoothCam.ReleaseCameraControl();
                tdm.ReleaseFreeMovementIsolation();
                spdlog::error("M1_MOVEMENT_HOST transition=TO_GAMEPLAY request=FAILED");
                context.terminal.Request(TerminalReason::Fault);
                return;
            }
            movementHostTransition_ = MovementHostTransition::AwaitTfcEnd;
            spdlog::info("M1_MOVEMENT_HOST transition=TO_GAMEPLAY phase=AWAIT_TFC_END session={} mode={}",
                runtime.identity.sessionId, CameraModeName(requestedMode_));
            return;
        }

        // Relock (or leave Orbit family): stop native AnimCam input first, but
        // keep SmoothCam leased until CinemaTFC is physically active again.
        Cinema::Skyrim::ThirdPersonRollHook::CancelThirdPersonHandoff();
        Cinema::Skyrim::ThirdPersonRollHook::SetAutoRotationRenderEnabled(false);
        spdlog::info("M1_AUTO_ROTATION hostTransition=TO_TFC render=DISABLED integrate=PAUSED");
        Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().Restore();
        if (context.host.RequestEnd(runtime.identity, context.tickCount) != Cinema::Host::HostTransitionResult::Applied ||
            !Cinema::Host::GameplayCameraHost::GetSingleton().End(runtime.identity, context.tickCount)) {
            spdlog::error("M1_MOVEMENT_HOST transition=TO_TFC request=FAILED");
            context.terminal.Request(TerminalReason::Fault);
            return;
        }
        movementHostTransition_ = MovementHostTransition::AwaitGameplayEnd;
        spdlog::info("M1_MOVEMENT_HOST transition=TO_TFC phase=AWAIT_GAMEPLAY_END session={} mode={}",
            runtime.identity.sessionId, CameraModeName(requestedMode_));
    }

    void StandaloneCameraRuntime::PollMovementCameraHost(CommandContext context) noexcept
    {
        auto& gameplay = Cinema::Host::GameplayCameraHost::GetSingleton();
        gameplay.PollBegin();

        const auto host = context.host.Snapshot();
        if (movementHostTransition_ == MovementHostTransition::AwaitGameplayBegin &&
            host.state == Cinema::Host::HostState::Active && host.kind == Cinema::Host::HostKind::Gameplay) {
            movementGameplayHostActive_ = true;
            movementHostTransition_ = MovementHostTransition::None;
            if (!Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().SetMovementUnlocked(true)) {
                spdlog::error("M1_MOVEMENT_HOST transition=TO_GAMEPLAY result=ANIMCAM_ENABLE_FAIL fallback=TFC");
                controlState_.Reset();
                ApplyControlState();
                ReconcileMovementCameraHost(context);
                return;
            }
            spdlog::info("M1_MOVEMENT_HOST transition=TO_GAMEPLAY result=ACTIVE thirdPerson=1 smoothCamOwned={}",
                Cinema::Compat::SmoothCamCompat::GetSingleton().CameraControlOwned() ? 1 : 0);
            spdlog::info("M1_AUTO_ROTATION hostTransition=TO_GAMEPLAY host=THIRDPERSON state=ACTIVE render=ELIGIBLE");
        }

        if (movementHostTransition_ == MovementHostTransition::AwaitTfcBegin &&
            host.state == Cinema::Host::HostState::Active && host.kind == Cinema::Host::HostKind::CinemaTFC) {
            movementGameplayHostActive_ = false;
            movementHostTransition_ = MovementHostTransition::None;
            Cinema::Compat::SmoothCamCompat::GetSingleton().ReleaseCameraControl();
            Cinema::Compat::TDMCompat::GetSingleton().ReleaseFreeMovementIsolation();
            spdlog::info("M1_MOVEMENT_HOST transition=TO_TFC result=ACTIVE freeCamera=1 smoothCamReleased=1 tdmIsolationReleased=1");
            spdlog::info("M1_AUTO_ROTATION hostTransition=TO_TFC host=FREECAMERA state=ACTIVE render=ELIGIBLE");
        }
    }

    void StandaloneCameraRuntime::SetPointerMode(bool pointer) noexcept
    {
        if (!active_ || pointerMode_ == pointer) return;
        pointerMode_ = pointer;
        const bool authorityReady = !externalScene_ || providerAuthorityReady_;
        if (authorityReady) {
            // R40: while MUSE_TFC POV owns the camera, P may only switch pointer-vs-camera
            // presentation. Keep the input router in FirstPerson so Camera mode restores the
            // direct POV mouse lane instead of silently reconfiguring it as Orbit/Drone.
            const auto inputMode = musePovActive_ ? Cinema::Camera::CameraModeKind::FirstPerson : requestedMode_;
            Cinema::Input::InputRouter::GetSingleton().ConfigureSession(true, pointerMode_, inputMode);
            Cinema::UI::CinemaMenu::SetPointerActive(pointerMode_);
        }
        if (Cinema::Compat::FreeFlyCamAdapter::GetSingleton().ExternalActive()) {
            Cinema::Compat::FreeFlyCamAdapter::GetSingleton().SetExternalInputPaused(pointerMode_);
        }
        const bool orbitHybrid = IsOrbitFamily(requestedMode_);
        Bump(orbitHybrid ? (pointerMode_ ? "ORBIT POINTER+CAMERA" : "ORBIT CAMERA / CURSOR OFF")
                         : (pointerMode_ ? "POINTER MODE" : "CAMERA MODE"));
        spdlog::info("M1_POINTER mode={} uiIndependent={} cameraMouse={} orbitHybrid={} povRoute={}",
            orbitHybrid ? (pointerMode_ ? "POINTER+CAMERA" : "CAMERA") : (pointerMode_ ? "POINTER" : "CAMERA"),
            uiVisible_ ? "SHOW" : "HIDE",
            (orbitHybrid || !pointerMode_) ? "ON" : "OFF",
            orbitHybrid ? 1 : 0,
            musePovActive_ ? "FIRST_PERSON_R40" : "MODE_NATIVE");
    }

    void StandaloneCameraRuntime::SetUiVisible(bool visible) noexcept
    {
        if (!active_ || uiVisible_ == visible) return;
        uiVisible_ = visible;
        if (!externalScene_ || providerAuthorityReady_) { if (uiVisible_) Cinema::UI::CinemaMenu::Show(); else Cinema::UI::CinemaMenu::Hide(); }
        Bump(uiVisible_ ? "CINEMA UI SHOW" : "CINEMA UI HIDE");
        spdlog::info("M1_UI_VISIBILITY domain=CINEMA visible={} pointerMode={}", uiVisible_ ? 1 : 0, pointerMode_ ? "POINTER" : "CAMERA");
    }

    void StandaloneCameraRuntime::SetVanillaUiVisible(bool visible) noexcept
    {
        if (!active_ || vanillaUiVisible_ == visible) return;
        vanillaUiVisible_ = visible; UiMovieVisibilityLease::Get().SetVanilla(visible); cleanView_ = false;
        Bump(visible ? "VANILLA UI SHOW" : "VANILLA UI HIDE");
        spdlog::info("M1_UI_VISIBILITY domain=VANILLA visible={} target=HUDMovieBaseInstance", visible ? 1 : 0);
    }

    void StandaloneCameraRuntime::SetModsUiVisible(bool visible) noexcept
    {
        if (!active_ || modsUiVisible_ == visible) return;
        auto& lease = UiMovieVisibilityLease::Get();
        modsUiVisible_ = visible; lease.SetMods(visible); cleanView_ = false;
        Bump(visible ? "WIDGET MODS SHOW" : "WIDGET MODS HIDE");
        spdlog::info("M1_UI_VISIBILITY domain=WIDGET_MODS visible={} skyuiContainer={} stbWidgets={} separateMenus={}",
            visible ? 1 : 0, lease.SkyUiWidgetContainerSeen() ? 1 : 0, lease.HiddenStbWidgetCount(), lease.HiddenModMenuCount());
    }

    void StandaloneCameraRuntime::SetCleanView(bool enabled) noexcept
    {
        if (!active_ || cleanView_ == enabled) return;
        if (enabled) {
            cleanViewRestoreCinemaVisible_ = uiVisible_;
            cleanViewRestoreVanillaVisible_ = vanillaUiVisible_;
            cleanViewRestoreModsVisible_ = modsUiVisible_;
            // BTS is a separate native cursor-owning menu. Screenshot mode
            // must close it, not just hide its movie and strand the cursor.
            if (auto* ui = RE::UI::GetSingleton(); ui && ui->IsMenuOpen("BehindTheSceneMenu")) {
                if (auto* queue = RE::UIMessageQueue::GetSingleton()) {
                    queue->AddMessage(RE::BSFixedString("BehindTheSceneMenu"),
                        RE::UI_MESSAGE_TYPE::kHide, nullptr);
                    spdlog::info("M1_SCREENSHOT_VIEW bts=HIDE_REQUESTED pointerLease=RELEASE_BY_BTS");
                }
            }
        }
        cleanView_ = enabled;
        uiVisible_ = enabled ? false : cleanViewRestoreCinemaVisible_;
        vanillaUiVisible_ = enabled ? false : cleanViewRestoreVanillaVisible_;
        modsUiVisible_ = enabled ? false : cleanViewRestoreModsVisible_;
        auto& uiLease = UiMovieVisibilityLease::Get();
        // Release the native global menu visibility gate BEFORE restoring
        // Cinema's UI; otherwise a freshly shown Scaleform movie stays blank.
        if (!enabled) uiLease.SetScreenshotMenus(false);
        if (!externalScene_ || providerAuthorityReady_) {
            if (uiVisible_) Cinema::UI::CinemaMenu::Show();
            else Cinema::UI::CinemaMenu::Hide();
        }
        uiLease.SetVanilla(vanillaUiVisible_);
        uiLease.SetMods(modsUiVisible_);
        // The original TM visibility flag is now the single screenshot gate
        // for native UI and cooperating ImGui overlays (not a GPU hook).
        if (enabled) uiLease.SetScreenshotMenus(true);
        else uiLease.Refresh();
        Bump(enabled ? "SCREENSHOT MODE / UI HIDDEN" : "SCREENSHOT MODE / UI RESTORED");
        spdlog::info(
            "M1_UI_VISIBILITY cleanView={} cinema={} vanilla={} mods={} restore=({},{},{}) hudRoot=FULL_CLEAN_ONLY nativeMenus=TM_COMPAT",
            enabled ? 1 : 0, uiVisible_ ? 1 : 0, vanillaUiVisible_ ? 1 : 0, modsUiVisible_ ? 1 : 0,
            cleanViewRestoreCinemaVisible_ ? 1 : 0, cleanViewRestoreVanillaVisible_ ? 1 : 0,
            cleanViewRestoreModsVisible_ ? 1 : 0);
    }

    void StandaloneCameraRuntime::RefreshUiVisibility() noexcept
    {
        auto& lease=UiMovieVisibilityLease::Get();
        const bool authoring=active_&&externalScene_&&(!uiVisible_||
            Cinema::Control::ActorPoseRuntime::GetSingleton().EditorOpen()||
            Cinema::Control::FaceEditorRuntime::GetSingleton().Snapshot().editorOpen);
        lease.SetProviderEditorPresentation(active_&&externalScene_,authoring);
        lease.Refresh();
    }
    void StandaloneCameraRuntime::RestoreUiVisibility() noexcept { UiMovieVisibilityLease::Get().Restore(); }

    void StandaloneCameraRuntime::SwitchInternal(Cinema::Camera::CameraModeKind mode, CommandContext context) noexcept
    {
        if (!active_ || mode == Cinema::Camera::CameraModeKind::ExternalFree ||
            mode == Cinema::Camera::CameraModeKind::FirstPerson) return;
        // R40: MUSE_TFC POV is a mode overlay inside the existing Cinema/provider TFC.
        // Orbit/Drone must leave that overlay through its provider-preserving return path;
        // directly mutating requestedMode_ leaves POV and host lifecycle authority split.
        if (musePovActive_) {
            ReturnFromMusePov(mode, "MODE_SWITCH_R40");
            return;
        }
        if (firstPersonActive_) {
            RequestReturnFromFirstPerson(mode, context);
            return;
        }
        if (Cinema::Compat::FreeFlyCamAdapter::GetSingleton().ExternalActive()) {
            RequestReturnFromExternal(mode, context);
            return;
        }

        requestedMode_ = mode == Cinema::Camera::CameraModeKind::AutoMotion
            ? Cinema::Camera::CameraModeKind::Orbit : mode;
        lastInternalMode_ = requestedMode_;
        settingsOpen_ = false;

        // Orbit owns the hybrid pointer+camera input contract. AUTO is a workspace
        // overlay and never changes this host/input identity. Drone remains camera-exclusive.
        pointerMode_ = IsOrbitFamily(requestedMode_);
        const bool authorityReady = !externalScene_ || providerAuthorityReady_;
        if (authorityReady) {
            Cinema::UI::CinemaMenu::SetPointerActive(pointerMode_);
            auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
            backend.SetRequestedMode(requestedMode_);
            Cinema::Input::InputRouter::GetSingleton().ConfigureSession(true, pointerMode_, requestedMode_);
        }
        ReconcileMovementCameraHost(context);
        Bump(requestedMode_ == Cinema::Camera::CameraModeKind::Orbit ? "ORBIT / POINTER+CAMERA" : "DRONE / CAMERA");
        spdlog::info("M1_CAMERA_MODE requested={} autoWorkspaceDecoupled=1 autoConfigured={} pointerHybrid={}",
            CameraModeName(requestedMode_), AnyAutoMotionConfigured(autoMotion_) ? 1 : 0, pointerMode_ ? 1 : 0);
    }

    void StandaloneCameraRuntime::ApplyPovNearDistance(float nearDistance, const char* domain) noexcept
    {
        nearDistance = std::clamp(nearDistance, 0.5F, 15.0F);
        auto* settings = RE::INISettingCollection::GetSingleton();
        auto* setting = settings ? settings->GetSetting("fNearDistance:Display") : nullptr;
        if (!setting || setting->GetType() != RE::Setting::Type::kFloat) {
            static bool warned{};
            if (!warned) {
                warned = true;
                spdlog::warn("M1_FIRST_PERSON nearDistance=UNAVAILABLE setting='fNearDistance:Display'");
            }
            return;
        }

        if (!povNearDistanceActive_) {
            povNearDistanceOriginal_ = setting->data.f;
            povNearDistanceOriginalValid_ = std::isfinite(povNearDistanceOriginal_);
            povNearDistanceActive_ = true;
        }
        povNearDistanceApplied_ = nearDistance;
        setting->data.f = nearDistance;

        // Force the current render camera's frustum for this frame as well.
        // SceneGraph will use fNearDistance again on its next normal update.
        if (auto* camera = RE::Main::WorldRootCamera()) {
            camera->GetRuntimeData2().viewFrustum.fNear = nearDistance;
        }

        static float lastLogged = -1.0F;
        // R35 adaptive NPC POV can legitimately update the near plane every
        // frame. Keep telemetry useful without turning normal close contact into
        // a per-frame log flood; the applied render value is still continuous.
        if (lastLogged < 0.0F || std::abs(lastLogged - nearDistance) > 0.25F) {
            lastLogged = nearDistance;
            spdlog::info(
                "M1_FIRST_PERSON nearDistance=APPLIED domain={} value={:.2f} source=fNearDistance:Display+WorldRootCamera persistentFileWrite=0",
                domain ? domain : "POV", nearDistance);
        }
    }

    void StandaloneCameraRuntime::RestorePovNearDistance() noexcept
    {
        if (!povNearDistanceActive_) return;

        auto* settings = RE::INISettingCollection::GetSingleton();
        auto* setting = settings ? settings->GetSetting("fNearDistance:Display") : nullptr;
        if (setting && setting->GetType() == RE::Setting::Type::kFloat && povNearDistanceOriginalValid_) {
            const float current = setting->data.f;
            if (std::abs(current - povNearDistanceApplied_) <= 0.001F) {
                setting->data.f = povNearDistanceOriginal_;
                if (auto* camera = RE::Main::WorldRootCamera()) {
                    camera->GetRuntimeData2().viewFrustum.fNear = povNearDistanceOriginal_;
                }
                spdlog::info(
                    "M1_FIRST_PERSON nearDistance=RESTORED value={:.2f} foreignMutation=0",
                    povNearDistanceOriginal_);
            } else {
                spdlog::warn(
                    "M1_FIRST_PERSON nearDistance=RESTORE_SKIPPED current={:.2f} cinemaApplied={:.2f} reason=FOREIGN_MUTATION",
                    current, povNearDistanceApplied_);
            }
        }

        povNearDistanceActive_ = false;
        povNearDistanceOriginalValid_ = false;
        povNearDistanceOriginal_ = 0.0F;
        povNearDistanceApplied_ = 0.0F;
    }

    namespace
    {
        constexpr std::uint32_t kPovCullCapacity = 128U;
        constexpr std::uint32_t kHeadBipedMask =
            (1U << RE::BIPED_OBJECTS::kHead) |
            (1U << RE::BIPED_OBJECTS::kHair) |
            (1U << RE::BIPED_OBJECTS::kLongHair) |
            (1U << RE::BIPED_OBJECTS::kCirclet) |
            (1U << RE::BIPED_OBJECTS::kEars) |
            (1U << RE::BIPED_OBJECTS::kModMouth) |
            (1U << RE::BIPED_OBJECTS::kDecapitateHead) |
            (1U << RE::BIPED_OBJECTS::kModFaceJewelry);

        void AppendUniquePovCullObject(
            RE::NiAVObject* object,
            std::array<RE::NiAVObject*, kPovCullCapacity>& out,
            std::uint32_t& count) noexcept
        {
            if (!object || count >= kPovCullCapacity) return;
            for (std::uint32_t i = 0; i < count; ++i) {
                if (out[i] == object) return;
            }
            out[count++] = object;
        }

        [[nodiscard]] bool IsHeadSemanticPovSlot(std::uint32_t slot) noexcept
        {
            if (slot >= 32U) return false;
            return (kHeadBipedMask & (1U << slot)) != 0U;
        }

        [[nodiscard]] bool IsCloneSharedWithBodySemanticSlot(RE::BipedAnim* biped, RE::NiAVObject* clone) noexcept
        {
            if (!biped || !clone) return false;
            for (std::uint32_t slot = 0; slot < RE::BIPED_OBJECTS::kEditorTotal; ++slot) {
                if (IsHeadSemanticPovSlot(slot)) continue;
                if (biped->objects[slot].partClone.get() == clone) return true;
            }
            return false;
        }

        [[nodiscard]] bool IsHeadBipedObject(const RE::BIPOBJECT& object, std::uint32_t slot) noexcept
        {
            if (slot < 32U && (kHeadBipedMask & (1U << slot)) != 0U) return true;
            if (object.addon) {
                const auto mask = static_cast<std::uint32_t>(object.addon->GetSlotMask());
                if ((mask & kHeadBipedMask) != 0U) return true;
            }
            if (object.item) {
                if (auto* armor = object.item->As<RE::TESObjectARMO>()) {
                    const auto mask = static_cast<std::uint32_t>(armor->GetSlotMask());
                    if ((mask & kHeadBipedMask) != 0U) return true;
                }
            }
            return false;
        }

        void CollectPovHeadPartRecursive(
            RE::BGSHeadPart* part,
            std::array<RE::BGSHeadPart*, kPovCullCapacity>& parts,
            std::uint32_t& partCount) noexcept
        {
            if (!part || partCount >= kPovCullCapacity) return;
            const auto formId = part->GetFormID();
            for (std::uint32_t i = 0; i < partCount; ++i) {
                if (parts[i] && parts[i]->GetFormID() == formId) return;
            }
            parts[partCount++] = part;
            for (auto* extra : part->extraParts) {
                CollectPovHeadPartRecursive(extra, parts, partCount);
            }
        }

        [[nodiscard]] std::uint32_t CollectPovHeadVisuals(
            RE::Actor* actor,
            std::array<RE::NiAVObject*, kPovCullCapacity>& out) noexcept
        {
            out.fill(nullptr);
            std::uint32_t count = 0;
            if (!actor || !actor->Is3DLoaded()) return count;

            auto* root = actor->Get3D(false);
            auto* faceNode = actor->GetFaceNodeSkinned();
            std::array<RE::BGSHeadPart*, kPovCullCapacity> headParts{};
            std::uint32_t headPartCount = 0;

            // Enumerate the actor's live race/head-part definition rather than
            // hardcoding vanilla Face/Eyes/Hair/etc. This includes custom-race
            // HeadParts and recursive extraParts. Base overlays are included too.
            if (auto* npc = actor->GetActorBase()) {
                const auto baseHeadPartCount = static_cast<std::uint32_t>(std::max<int>(0, npc->numHeadParts));
                for (std::uint32_t i = 0; i < baseHeadPartCount; ++i) {
                    CollectPovHeadPartRecursive(npc->headParts ? npc->headParts[i] : nullptr, headParts, headPartCount);
                }
                if (auto** overlays = npc->GetBaseOverlays()) {
                    const auto overlayCount = npc->GetNumBaseOverlays();
                    for (std::uint32_t i = 0; i < overlayCount; ++i) {
                        CollectPovHeadPartRecursive(overlays[i], headParts, headPartCount);
                    }
                }
            }

            // HF14A19R26: never AppCull the aggregate BSFaceGenNiNode. R25 did
            // so and removed the main Face skin that closes the neck/body seam,
            // exposing a small hole when looking down. Keep the aggregate alive
            // and cull only individual non-Face HeadParts below.
            std::uint32_t resolvedHeadParts = 0;
            std::uint32_t preservedFaceParts = 0;
            for (std::uint32_t i = 0; i < headPartCount; ++i) {
                auto* part = headParts[i];
                if (!part) continue;
                RE::NiAVObject* object = nullptr;
                if (!part->formEditorID.empty()) {
                    if (faceNode) object = faceNode->GetObjectByName(part->formEditorID);
                    if (!object && root) object = root->GetObjectByName(part->formEditorID);
                }
                if (!object) {
                    const auto typeValue = static_cast<RE::BGSHeadPart::HeadPartType>(part->type.get());
                    object = actor->GetHeadPartObject(typeValue);
                }
                if (!object) continue;
                ++resolvedHeadParts;
                const auto typeValue = static_cast<RE::BGSHeadPart::HeadPartType>(part->type.get());
                if (typeValue == RE::BGSHeadPart::HeadPartType::kFace) {
                    ++preservedFaceParts;
                    continue;
                }
                AppendUniquePovCullObject(object, out, count);
            }

            // Headgear is not necessarily parented under FaceGen. R15 must not
            // AppCull a whole third-person clone merely because one ARMA mask also
            // contains a head bit: custom outfits can share one clone across Body +
            // Head and that was capable of taking hands/feet/body with the helmet.
            // Such clones stay visible in the R15 authority baseline. Dedicated
            // head-only clones and FaceGen remain render-culled here; R15 never
            // deforms a shared skinned clone by scaling the canonical head bone.
            std::uint32_t sharedHeadgearPreserved = 0;
            for (bool firstPerson : { false, true }) {
                auto biped = actor->GetBiped(firstPerson);
                if (!biped) continue;
                for (std::uint32_t slot = 0; slot < RE::BIPED_OBJECTS::kTotal; ++slot) {
                    const auto& object = biped->objects[slot];
                    auto* clone = object.partClone.get();
                    if (!clone || !IsHeadBipedObject(object, slot)) continue;
                    if (!firstPerson && IsCloneSharedWithBodySemanticSlot(biped.get(), clone)) {
                        ++sharedHeadgearPreserved;
                        continue;
                    }
                    AppendUniquePovCullObject(clone, out, count);
                }
            }

            static std::uint64_t discoveryTrace{};
            const auto trace = ++discoveryTrace;
            if (trace <= 12 || (trace % 240ULL) == 0ULL) {
                spdlog::info(
                    "M1_FIRST_PERSON selfOcclusionDiscovery muse={:08X} headPartsDefined={} headPartsResolved={} faceAggregatePreserved={} facePartsPreserved={} renderObjects={} customDynamic=1 headgearBiped=1 sharedHeadgearPreserved={}",
                    actor->GetFormID(), headPartCount, resolvedHeadParts, faceNode ? 1 : 0, preservedFaceParts, count, sharedHeadgearPreserved);
            }
            return count;
        }
    }

    void StandaloneCameraRuntime::ApplyMusePovSelfOcclusionGuard(RE::Actor* actor) noexcept
    {
        if (!actor || !actor->Is3DLoaded()) return;
        const auto formId = actor->GetFormID();
        if (musePovSelfCullActive_ && musePovSelfCullActorFormId_ != formId) {
            RestoreMusePovSelfOcclusionGuard();
        }

        std::array<RE::NiAVObject*, kPovCullCapacity> live{};
        const auto liveCount = CollectPovHeadVisuals(actor, live);
        if (!musePovSelfCullActive_) {
            musePovSelfCullObjectIds_.fill(0);
            musePovSelfCullWasCulled_.fill(false);
            musePovSelfCullObjectCount_ = 0;
            musePovSelfCullActorFormId_ = formId;
            musePovSelfCullActive_ = true;
        }

        std::uint32_t hiddenNow = 0;
        std::uint32_t capturedNow = 0;
        for (std::uint32_t i = 0; i < liveCount; ++i) {
            auto* object = live[i];
            if (!object) continue;
            const auto identity = reinterpret_cast<std::uintptr_t>(object);
            std::uint32_t ownedIndex = musePovSelfCullObjectCount_;
            for (std::uint32_t j = 0; j < musePovSelfCullObjectCount_; ++j) {
                if (musePovSelfCullObjectIds_[j] == identity) {
                    ownedIndex = j;
                    break;
                }
            }
            if (ownedIndex == musePovSelfCullObjectCount_) {
                if (musePovSelfCullObjectCount_ >= kMusePovCullObjectCapacity) continue;
                ownedIndex = musePovSelfCullObjectCount_++;
                musePovSelfCullObjectIds_[ownedIndex] = identity;
                musePovSelfCullWasCulled_[ownedIndex] = object->GetAppCulled();
                ++capturedNow;
            }
            if (!musePovSelfCullWasCulled_[ownedIndex] && !object->GetAppCulled()) {
                object->SetAppCulled(true);
                ++hiddenNow;
            }
        }

        if (capturedNow != 0 || hiddenNow != 0) {
            const auto* player = RE::PlayerCharacter::GetSingleton();
            const bool playerMuse = player && player->GetFormID() == formId;
            spdlog::info(
                "M1_FIRST_PERSON selfOcclusion={} backend={} muse={:08X} captured={} hidden={} tracked={} policy=SELECTIVE_HEADPARTS_FACE_SEAM_PRESERVED+HEAD_ONLY_BIPED+NO_BONE_SCALE restore=PREVIOUS_STATE actorAlphaMutation=0",
                capturedNow == musePovSelfCullObjectCount_ ? "APPLIED" : "REASSERTED",
                playerMuse ? "PLAYER_NATIVE" : "MUSE_TFC", formId,
                capturedNow, hiddenNow, musePovSelfCullObjectCount_);
        }
    }

    void StandaloneCameraRuntime::RestoreMusePovSelfOcclusionGuard() noexcept
    {
        if (!musePovSelfCullActive_) return;

        std::uint32_t restored = 0;
        if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(musePovSelfCullActorFormId_); actor && actor->Is3DLoaded()) {
            std::array<RE::NiAVObject*, kPovCullCapacity> live{};
            const auto liveCount = CollectPovHeadVisuals(actor, live);
            for (std::uint32_t i = 0; i < liveCount; ++i) {
                auto* object = live[i];
                if (!object) continue;
                const auto identity = reinterpret_cast<std::uintptr_t>(object);
                for (std::uint32_t j = 0; j < musePovSelfCullObjectCount_; ++j) {
                    if (musePovSelfCullObjectIds_[j] != identity || musePovSelfCullWasCulled_[j]) continue;
                    if (object->GetAppCulled()) {
                        object->SetAppCulled(false);
                        ++restored;
                    }
                    break;
                }
            }
        }
        const auto* player = RE::PlayerCharacter::GetSingleton();
        const bool playerMuse = player && player->GetFormID() == musePovSelfCullActorFormId_;
        spdlog::info(
            "M1_FIRST_PERSON selfOcclusion=RESTORED backend={} muse={:08X} objectsRestored={} tracked={} actorMutation=RENDER_VISIBILITY_ONLY actorAlphaMutation=0",
            playerMuse ? "PLAYER_NATIVE" : "MUSE_TFC", musePovSelfCullActorFormId_, restored, musePovSelfCullObjectCount_);

        musePovSelfCullActive_ = false;
        musePovSelfCullActorFormId_ = 0;
        musePovSelfCullObjectIds_.fill(0);
        musePovSelfCullWasCulled_.fill(false);
        musePovSelfCullObjectCount_ = 0;
    }

    void StandaloneCameraRuntime::ApplyPlayerPovBodyVisibilityGuard(RE::PlayerCharacter* player) noexcept
    {
        if (!player || !player->Is3DLoaded()) return;
        auto* bodyRoot = player->Get3D(false);
        if (!bodyRoot) return;

        const auto identity = reinterpret_cast<std::uintptr_t>(bodyRoot);
        if (!playerPovBodyVisibilityOwned_ || playerPovBodyRootId_ != identity) {
            playerPovBodyVisibilityOwned_ = true;
            playerPovBodyRootId_ = identity;
            playerPovBodyRootWasCulled_ = bodyRoot->GetAppCulled();
            spdlog::info(
                "M1_POV_PLAYER_BODY state=ACQUIRED root=THIRDPERSON previousAppCulled={} policy=NECK_DOWN_VISIBLE headCull=SEPARATE actorAlphaMutation=0",
                playerPovBodyRootWasCulled_ ? 1 : 0);
        }

        if (bodyRoot->GetAppCulled()) {
            bodyRoot->SetAppCulled(false);
            spdlog::info(
                "M1_POV_PLAYER_BODY state=REASSERT_VISIBLE root=THIRDPERSON headCull=SEPARATE actorAlphaMutation=0");
        }
    }

    void StandaloneCameraRuntime::RestorePlayerPovBodyVisibilityGuard() noexcept
    {
        if (!playerPovBodyVisibilityOwned_) return;
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* bodyRoot = player ? player->Get3D(false) : nullptr;
        const auto identity = reinterpret_cast<std::uintptr_t>(bodyRoot);
        if (bodyRoot && identity == playerPovBodyRootId_) {
            bodyRoot->SetAppCulled(playerPovBodyRootWasCulled_);
            spdlog::info(
                "M1_POV_PLAYER_BODY state=RESTORED root=THIRDPERSON appCulled={} actorAlphaMutation=0",
                playerPovBodyRootWasCulled_ ? 1 : 0);
        } else {
            spdlog::info(
                "M1_POV_PLAYER_BODY state=RESTORE_SKIPPED reason=ROOT_CHANGED actorAlphaMutation=0");
        }
        playerPovBodyVisibilityOwned_ = false;
        playerPovBodyRootId_ = 0;
        playerPovBodyRootWasCulled_ = false;
    }

    bool StandaloneCameraRuntime::AcquireMusePovHeadtrack(RE::Actor* actor) noexcept
    {
        if (!actor) return false;
        ReleaseMusePovHeadtrack();

        // POV temporarily supersedes the normal Cinema Head Look service for
        // this Muse, then restores the exact requested mode on exit.
        musePovActorControlSnapshot_ = Cinema::Control::ActorControlRuntime::GetSingleton().Snapshot();
        musePovActorControlSuspended_ = musePovActorControlSnapshot_.headLook != Cinema::Control::ActorHeadLookMode::Off;
        if (musePovActorControlSuspended_) {
            (void)Cinema::Control::ActorControlRuntime::GetSingleton().SetHeadLookMode(Cinema::Control::ActorHeadLookMode::Off);
        }

        auto* process = actor->GetActorRuntimeData().currentProcess;
        if (!process || !process->high) {
            ReleaseMusePovHeadtrack();
            return false;
        }
        constexpr auto kAction = RE::HighProcessData::HEAD_TRACK_TYPE::kAction;
        const auto actionIndex = static_cast<std::size_t>(kAction);
        if (process->high->headTrackTarget[actionIndex]) {
            spdlog::warn(
                "M1_FIRST_PERSON povHeadtrack=DENIED muse={:08X} reason=FOREIGN_ACTION_OBJECT_TARGET cameraLookRemains=1",
                actor->GetFormID());
            ReleaseMusePovHeadtrack();
            return false;
        }

        musePovHeadtrackSpineValid_ = actor->GetGraphVariableBool(RE::BSFixedString("bHeadTrackSpine"), musePovHeadtrackSpineOriginal_);
        musePovHeadtrackTrackingValid_ = actor->GetGraphVariableBool(RE::BSFixedString("bHeadTracking"), musePovHeadtrackTrackingOriginal_);
        if (musePovHeadtrackSpineValid_) (void)actor->SetGraphVariableBool(RE::BSFixedString("bHeadTrackSpine"), false);
        if (musePovHeadtrackTrackingValid_) (void)actor->SetGraphVariableBool(RE::BSFixedString("bHeadTracking"), true);
        povHeadtrackActorFormId_ = actor->GetFormID();
        musePovHeadtrackOwned_ = true;
        spdlog::info(
            "M1_FIRST_PERSON povHeadtrack=ACQUIRED muse={:08X} source=POV_LOOK_ORIENTATION spine=HEAD_ONLY tracking=1 actorControlSuspended={}",
            actor->GetFormID(), musePovActorControlSuspended_ ? 1 : 0);
        return true;
    }

    void StandaloneCameraRuntime::UpdateMusePovHeadtrack(RE::Actor* actor) noexcept
    {
        if (!musePovHeadtrackOwned_ || !actor) return;
        auto* process = actor->GetActorRuntimeData().currentProcess;
        if (!process || !process->high) return;
        constexpr auto kAction = RE::HighProcessData::HEAD_TRACK_TYPE::kAction;
        const auto actionIndex = static_cast<std::size_t>(kAction);
        if (process->high->headTrackTarget[actionIndex]) {
            spdlog::warn(
                "M1_FIRST_PERSON povHeadtrack=PREEMPTED muse={:08X} reason=FOREIGN_ACTION_OBJECT_TARGET cameraLookRemains=1",
                actor->GetFormID());
            bool current = false;
            if (musePovHeadtrackSpineValid_ &&
                actor->GetGraphVariableBool(RE::BSFixedString("bHeadTrackSpine"), current) && !current) {
                (void)actor->SetGraphVariableBool(RE::BSFixedString("bHeadTrackSpine"), musePovHeadtrackSpineOriginal_);
            }
            if (musePovHeadtrackTrackingValid_ &&
                actor->GetGraphVariableBool(RE::BSFixedString("bHeadTracking"), current) && current) {
                (void)actor->SetGraphVariableBool(RE::BSFixedString("bHeadTracking"), musePovHeadtrackTrackingOriginal_);
            }
            musePovHeadtrackOwned_ = false;
            musePovHeadtrackSpineValid_ = false;
            musePovHeadtrackTrackingValid_ = false;
            return;
        }

        if (musePovHeadtrackSpineValid_) (void)actor->SetGraphVariableBool(RE::BSFixedString("bHeadTrackSpine"), false);
        if (musePovHeadtrackTrackingValid_) (void)actor->SetGraphVariableBool(RE::BSFixedString("bHeadTracking"), true);

        RE::NiPoint3 eye{};
        float ignoredYaw = 0.0F;
        float ignoredPitch = 0.0F;
        const char* ignoredAnchor = "NONE";
        if (!ResolveMusePovAnchor(actor, eye, ignoredYaw, ignoredPitch, ignoredAnchor)) return;
        const float worldYaw = NormalizePovAngle(actor->GetAngleZ() + musePovLookYaw_);
        const auto forward = MusePovForward(worldYaw, musePovLookPitch_);
        RE::NiPoint3 target{
            eye.x + forward.x * 1000.0F,
            eye.y + forward.y * 1000.0F,
            eye.z + forward.z * 1000.0F
        };
        process->SetHeadtrackTarget(actor, target);
    }

    void StandaloneCameraRuntime::ReleaseMusePovHeadtrack() noexcept
    {
        const auto actorFormId = povHeadtrackActorFormId_;
        if (musePovHeadtrackOwned_ && actorFormId != 0) {
            if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(actorFormId)) {
                if (auto* process = actor->GetActorRuntimeData().currentProcess; process && process->high) {
                    constexpr auto kAction = RE::HighProcessData::HEAD_TRACK_TYPE::kAction;
                    const auto actionIndex = static_cast<std::size_t>(kAction);
                    if (!process->high->headTrackTarget[actionIndex]) {
                        process->ClearActionHeadtrackTarget(true);
                    }
                }
                bool current = false;
                if (musePovHeadtrackSpineValid_ &&
                    actor->GetGraphVariableBool(RE::BSFixedString("bHeadTrackSpine"), current) && !current) {
                    (void)actor->SetGraphVariableBool(RE::BSFixedString("bHeadTrackSpine"), musePovHeadtrackSpineOriginal_);
                }
                if (musePovHeadtrackTrackingValid_ &&
                    actor->GetGraphVariableBool(RE::BSFixedString("bHeadTracking"), current) && current) {
                    (void)actor->SetGraphVariableBool(RE::BSFixedString("bHeadTracking"), musePovHeadtrackTrackingOriginal_);
                }
            }
        }

        const bool restoreActorControl = musePovActorControlSuspended_;
        const auto snapshot = musePovActorControlSnapshot_;
        musePovHeadtrackOwned_ = false;
        povHeadtrackActorFormId_ = 0;
        musePovHeadtrackSpineValid_ = false;
        musePovHeadtrackTrackingValid_ = false;
        musePovHeadtrackSpineOriginal_ = false;
        musePovHeadtrackTrackingOriginal_ = false;
        musePovActorControlSuspended_ = false;
        musePovActorControlSnapshot_ = {};

        if (restoreActorControl && snapshot.headLook != Cinema::Control::ActorHeadLookMode::Off) {
            auto& control = Cinema::Control::ActorControlRuntime::GetSingleton();
            (void)control.SetHeadLookTargetNode(snapshot.targetNode);
            (void)control.SetHeadLookMotion(snapshot.headMotion);
            if (snapshot.headLook == Cinema::Control::ActorHeadLookMode::NearbyActor && snapshot.targetActorFormId != 0) {
                (void)control.SetNearbyHeadLookTarget(snapshot.targetActorFormId);
            }
            (void)control.SetHeadLookMode(snapshot.headLook);
        }
    }

    void StandaloneCameraRuntime::PopulateMuseChooser() noexcept
    {
        nearbyCount_ = 0;
        nearbyFormIds_.fill(0);
        nearbyNames_.fill(std::string{});
        nearbyDistances_.fill(0.0F);

        if (externalScene_) {
            // R41: OCinema owns an authoritative participant list. Do not use a
            // generic ProcessLists world scan for provider POV switching: the
            // chooser must contain only actors that actually belong to the
            // current OStim scene, in provider order.
            RE::Actor* origin = nullptr;
            std::uint32_t currentMuseFormId = 0;
            if (musePovActive_ && musePovActorFormId_ != 0) {
                currentMuseFormId = musePovActorFormId_;
                origin = RE::TESForm::LookupByID<RE::Actor>(currentMuseFormId);
            }
            if (!origin) {
                origin = Cinema::Focus::FocusResolver::GetSingleton().ControlledActor();
                if (origin) currentMuseFormId = origin->GetFormID();
            }
            if (!origin) origin = RE::PlayerCharacter::GetSingleton();

            const auto participantCount = std::min<std::uint32_t>(
                externalActorCount_, static_cast<std::uint32_t>(externalActorFormIds_.size()));
            for (std::uint32_t i = 0; i < participantCount && nearbyCount_ < nearbyFormIds_.size(); ++i) {
                const auto formId = externalActorFormIds_[i];
                if (formId == 0 || formId == currentMuseFormId) continue;
                auto* actor = RE::TESForm::LookupByID<RE::Actor>(formId);
                if (!actor || !actor->Is3DLoaded()) continue;

                const auto outIndex = static_cast<std::size_t>(nearbyCount_++);
                nearbyFormIds_[outIndex] = formId;
                const char* name = actor->GetName();
                nearbyNames_[outIndex] = (name && name[0] != '\0') ? name : (actor == RE::PlayerCharacter::GetSingleton() ? "Player" : "Actor");
                if (origin && origin != actor) {
                    const auto a = origin->GetPosition();
                    const auto b = actor->GetPosition();
                    const float dx = b.x - a.x;
                    const float dy = b.y - a.y;
                    const float dz = b.z - a.z;
                    nearbyDistances_[outIndex] = std::sqrt(std::max(0.0F, dx * dx + dy * dy + dz * dz));
                }
            }

            nearbyChooserPurpose_ = nearbyCount_ > 0 ? NearbyChooserPurpose::Muse : NearbyChooserPurpose::None;
            nearbyOpen_ = nearbyChooserPurpose_ == NearbyChooserPurpose::Muse;
            spdlog::info(
                "M1_FOCUS providerParticipantChooser count={} sceneActors={} currentMuse={:08X} source=OCINEMA_EXTERNAL_ACTORS worldScan=0",
                nearbyCount_, participantCount, currentMuseFormId);
            return;
        }

        const auto snapshot = Cinema::Focus::FocusResolver::GetSingleton().NearbyActors();
        nearbyCount_ = snapshot.count;
        nearbyFormIds_ = snapshot.formIds;
        nearbyNames_ = snapshot.labels;
        nearbyDistances_ = snapshot.distances;
        nearbyChooserPurpose_ = nearbyCount_ > 0 ? NearbyChooserPurpose::Muse : NearbyChooserPurpose::None;
        nearbyOpen_ = nearbyChooserPurpose_ == NearbyChooserPurpose::Muse;
    }

    bool StandaloneCameraRuntime::RebindMusePovActor(
        RE::Actor* actor, CommandContext context, const char* source) noexcept
    {
        if (!musePovActive_ || !externalScene_ || !actor || !actor->Is3DLoaded()) return false;
        const auto formId = actor->GetFormID();
        if (formId == 0) return false;

        // Fail closed: a direct POV swap may only target the exact provider
        // actor payload. This prevents the generic nearby world list from ever
        // becoming an OCinema camera authority by accident.
        bool providerParticipant = false;
        const auto participantCount = std::min<std::uint32_t>(
            externalActorCount_, static_cast<std::uint32_t>(externalActorFormIds_.size()));
        for (std::uint32_t i = 0; i < participantCount; ++i) {
            if (externalActorFormIds_[i] == formId) {
                providerParticipant = true;
                break;
            }
        }
        if (!providerParticipant) {
            spdlog::warn(
                "M1_POV_PROVIDER state=SWAP_DENIED from={:08X} to={:08X} reason=NOT_PROVIDER_PARTICIPANT source={}",
                musePovActorFormId_, formId, source ? source : "UNKNOWN");
            return false;
        }

        if (formId == musePovActorFormId_) return true;
        const auto runtime = context.runtime.Snapshot();
        if (runtime.state != SessionState::Running || !runtime.writerActive || runtime.identity.IsZero()) return false;

        RE::NiPoint3 eyePosition{};
        float headYaw = 0.0F;
        float headPitch = 0.0F;
        const char* anchorLabel = "NONE";
        if (!ResolveMusePovAnchor(actor, eyePosition, headYaw, headPitch, anchorLabel)) return false;

        const float bodyYaw = actor->GetAngleZ();
        const float relativeYaw = std::clamp(
            NormalizePovAngle(headYaw - bodyYaw), -kPovHeadYawLimit, kPovHeadYawLimit);
        const float initialPitch = std::clamp(headPitch, -kPovPitchLimit, kPovPitchLimit);
        const float fov = std::clamp(
            std::isfinite(musePovFovDegrees_) ? musePovFovDegrees_ : 80.0F, 5.0F, 150.0F);

        Cinema::Core::CameraPose pose{};
        const char* poseAnchorLabel = "NONE";
        float nearDistance = 4.0F;
        Cinema::Camera::PovCloseSurface::Vec3 collisionOffset{};
        MusePovCollisionTelemetry collisionTelemetry{};
        if (!BuildMusePovPose(
                actor, runtime.identity.sceneEpoch, fov,
                NormalizePovAngle(bodyYaw + relativeYaw), initialPitch, 0.0F,
                pose, poseAnchorLabel, nearDistance, collisionOffset, false, collisionTelemetry)) {
            return false;
        }

        auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
        if (!backend.WriterActive()) backend.AcquireWriter(runtime.identity);
        if (!backend.WriterActive()) return false;

        auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
        auto* player = RE::PlayerCharacter::GetSingleton();
        const bool targetIsPlayer = player && actor == player;
        if (targetIsPlayer) {
            focus.UsePlayer();
        } else if (!focus.SelectActor(formId)) {
            return false;
        }

        const auto fromFormId = musePovActorFormId_;
        const auto fromLabel = musePovActorLabel_;
        ReleaseMusePovHeadtrack();
        RestoreMusePovSelfOcclusionGuard();

        musePovActorFormId_ = formId;
        const char* targetName = actor->GetName();
        musePovActorLabel_ = (targetName && targetName[0] != '\0') ? targetName : (targetIsPlayer ? "Player" : "Muse");
        // Preserve R39 for Player and R37 for NPC. A swap is a fresh local
        // viewpoint seed, not a carry-over of the previous actor's look offsets.
        musePovLookYaw_ = targetIsPlayer ? 0.0F : relativeYaw;
        musePovLookPitch_ = targetIsPlayer ? 0.0F : initialPitch;
        musePovLookRoll_ = 0.0F;
        musePovFovDegrees_ = fov;
        musePovInputTraceCount_ = 0;
        musePovCollisionOffsetX_ = collisionOffset.x;
        musePovCollisionOffsetY_ = collisionOffset.y;
        musePovCollisionOffsetZ_ = collisionOffset.z;
        musePovCollisionLatched_ = Cinema::Camera::PovCloseSurface::Length(collisionOffset) > 0.001F;
        musePovCollisionTraceCount_ = 0;
        pose.position.x += musePovCollisionOffsetX_;
        pose.position.y += musePovCollisionOffsetY_;
        pose.position.z += musePovCollisionOffsetZ_;

        ApplyPovNearDistance(nearDistance, "MUSE_TFC_R37_REGION_ADAPTIVE");
        backend.SetRequestedMode(Cinema::Camera::CameraModeKind::FirstPerson);
        backend.SetMusePovPose(pose);

        // R40 input/pointer ownership is intentionally preserved. The actor
        // chooser is normally used in Pointer mode, and swapping Muse must not
        // force the user out of that mode or restart the provider/TFC host.
        if (uiVisible_) Cinema::UI::CinemaMenu::Show(); else Cinema::UI::CinemaMenu::Hide();
        Bump(std::string("POV SWAP -> ") + musePovActorLabel_);
        spdlog::info(
            "M1_POV_PROVIDER state=SWAP backend=MUSE_TFC providerSession={} from={:08X} fromName='{}' to={:08X} toName='{}' toKind={} source={} anchor={} providerReplay=RETAINED providerControls=RETAINED host=CINEMA_TFC hostRestart=0 providerSessionMutation=0 pointerPreserved={} collision=R37_UNCHANGED playerOrientation={}",
            providerSessionId_, fromFormId, fromLabel, formId, musePovActorLabel_, targetIsPlayer ? "PLAYER" : "NPC",
            source ? source : "UNKNOWN", poseAnchorLabel, pointerMode_ ? 1 : 0,
            targetIsPlayer ? "LIVE_HEAD_R39" : "R37_UNCHANGED");
        return true;
    }

    void StandaloneCameraRuntime::RequestFirstPerson(CommandContext context) noexcept
    {
        if (!active_) return;

        // R38: provider Muse POV is a direct TFC render override for both NPC
        // and Player Muse. Standalone Player POV remains on the frozen R28/R32
        // physical-ThirdPerson optical-eye lifecycle. The same POV command
        // toggles the active backend back to the previous internal Cinema mode.
        if (musePovActive_) {
            ReturnFromMusePov(lastInternalMode_, "USER_TOGGLE");
            return;
        }

        // Standalone Player POV remains the frozen R28/R32 physical-ThirdPerson
        // eye backend. Provider Player Muse never enters this lifecycle in R38.
        if (firstPersonActive_) {
            RequestReturnFromFirstPerson(lastInternalMode_, context);
            return;
        }
        if (firstPersonEnterPending_ || firstPersonExitPending_ ||
            playerPovTransition_ != PlayerPovTransition::None) return;
        // R34: OCinema/provider POV is allowed only after provider camera/control/input
        // authority is fully stable. Never enter while the provider is ending or
        // recovering its TFC host; that would create competing host ownership.
        if (externalScene_ && (!providerAuthorityReady_ || providerEndPending_ || providerHostRecovering_)) {
            Bump("WAIT PROVIDER CAMERA AUTHORITY");
            spdlog::info(
                "M1_POV_PROVIDER state=DENIED reason=PROVIDER_AUTHORITY_UNSTABLE providerSession={} authorityReady={} endPending={} recovering={}",
                providerSessionId_, providerAuthorityReady_ ? 1 : 0, providerEndPending_ ? 1 : 0,
                providerHostRecovering_ ? 1 : 0);
            return;
        }
        if (providerHostRecovering_ || Cinema::Compat::FreeFlyCamAdapter::GetSingleton().ExternalActive()) {
            Bump("RETURN FROM FREE BEFORE POV");
            return;
        }
        if (movementHostTransition_ != MovementHostTransition::None) {
            Bump("WAIT CAMERA HOST");
            spdlog::info("M1_POV_PLAYER state=DENIED reason=CAMERA_HOST_TRANSITION transition={}",
                static_cast<int>(movementHostTransition_));
            return;
        }

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
        auto* muse = focus.ControlledActor();
        bool providerSceneFallback = false;
        if (!muse && externalScene_) {
            // SceneGroup has no singular ControlledActor. Resolve only within the
            // provider actor set: Player when participating, otherwise the first
            // valid OStim participant. NPC-only threads must never fall through to
            // an unrelated Player POV.
            muse = focus.PreferredSceneActor();
            providerSceneFallback = muse != nullptr;
        }
        if (!player) return;
        if (externalScene_ && !muse) {
            Bump("PROVIDER POV ACTOR UNAVAILABLE");
            spdlog::info(
                "M1_POV_PROVIDER state=DENIED reason=NO_PROVIDER_ACTOR providerSession={} actorCount={} playerFallback=0",
                providerSessionId_, externalActorCount_);
            return;
        }

        const auto runtime = context.runtime.Snapshot();
        if (runtime.state != SessionState::Running || runtime.identity.IsZero()) return;

        // R38 provider parity: while OCinema/OStim owns an external scene, a
        // Player Muse uses the exact same MUSE_TFC POV runtime as an NPC Muse.
        // Outside external scenes, Player keeps the frozen R28/R32 standalone
        // physical-ThirdPerson optical-eye path. Keep the physical Cinema TFC
        // host/writer, never request native First/ThirdPerson, and never mutate
        // the Muse actor. GameplayHost remains fail-closed for this MUSE_TFC path.
        if (muse && (muse != player || externalScene_)) {
            if (movementGameplayHostActive_) {
                Bump("LOCK MOVEMENT BEFORE MUSE TFC POV");
                spdlog::info(
                    "M1_POV_NPC state=DENIED reason=GAMEPLAY_HOST_ACTIVE muse={:08X} movementMutation=0 actorMutation=0 playerMutation=0",
                    muse->GetFormID());
                return;
            }
            if (!muse->Is3DLoaded()) {
                Bump("MUSE TFC POV TARGET NOT LOADED");
                spdlog::info(
                    "M1_POV_NPC state=DENIED reason=TARGET_3D_UNAVAILABLE muse={:08X} nativeFirstPerson=0 playerVisibilityMutation=0",
                    muse->GetFormID());
                return;
            }

            RE::NiPoint3 eyePosition{};
            float headYaw = 0.0F;
            float headPitch = 0.0F;
            const char* anchorLabel = "NONE";
            if (!ResolveMusePovAnchor(muse, eyePosition, headYaw, headPitch, anchorLabel)) {
                Bump("MUSE TFC POV ANCHOR MISSING");
                spdlog::info(
                    "M1_POV_NPC state=DENIED reason=ANCHOR_UNAVAILABLE muse={:08X} nativeFirstPerson=0 playerVisibilityMutation=0",
                    muse->GetFormID());
                return;
            }

            const float bodyYaw = muse->GetAngleZ();
            const float relativeYaw = std::clamp(
                NormalizePovAngle(headYaw - bodyYaw),
                -kPovHeadYawLimit,
                kPovHeadYawLimit);
            const float initialPitch = std::clamp(headPitch, -kPovPitchLimit, kPovPitchLimit);
            float initialFov = 80.0F;
            if (auto* camera = RE::PlayerCamera::GetSingleton()) {
                if (std::isfinite(camera->worldFOV)) initialFov = std::clamp(camera->worldFOV, 5.0F, 150.0F);
            }

            Cinema::Core::CameraPose initialPose{};
            const char* poseAnchorLabel = "NONE";
            float initialNearDistance = 4.0F;
            Cinema::Camera::PovCloseSurface::Vec3 initialCollisionOffset{};
            MusePovCollisionTelemetry initialCollisionTelemetry{};
            if (!BuildMusePovPose(
                    muse, runtime.identity.sceneEpoch, initialFov,
                    NormalizePovAngle(bodyYaw + relativeYaw), initialPitch, 0.0F,
                    initialPose, poseAnchorLabel, initialNearDistance, initialCollisionOffset, false, initialCollisionTelemetry)) {
                Bump("MUSE TFC POV POSE INVALID");
                spdlog::info(
                    "M1_POV_NPC state=DENIED reason=INITIAL_POSE_INVALID muse={:08X} nativeFirstPerson=0 playerVisibilityMutation=0",
                    muse->GetFormID());
                return;
            }

            auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
            if (!backend.WriterActive()) backend.AcquireWriter(runtime.identity);
            if (!backend.WriterActive()) {
                Bump("MUSE TFC POV WRITER UNAVAILABLE");
                spdlog::error(
                    "M1_POV_NPC state=DENIED reason=CAMERA_WRITER_UNAVAILABLE muse={:08X} hostMutation=0 actorMutation=0",
                    muse->GetFormID());
                return;
            }

            lastInternalMode_ = requestedMode_ == Cinema::Camera::CameraModeKind::FirstPerson
                ? Cinema::Camera::CameraModeKind::Orbit : requestedMode_;
            requestedMode_ = Cinema::Camera::CameraModeKind::FirstPerson;
            firstPersonActive_ = true;
            firstPersonUsed_ = true;
            firstPersonEnterPending_ = false;
            firstPersonExitPending_ = false;
            musePovActive_ = true;
            musePovActorFormId_ = muse->GetFormID();
            const char* museName = muse->GetName();
            musePovActorLabel_ = (museName && museName[0] != '\0') ? museName : "Muse";
            const bool providerPlayerMuse = externalScene_ && muse == player;
            // R39: provider Player POV is anchored to the live animated head every
            // frame. Keep these values as manual look offsets for Player Muse so
            // camera orientation cannot drift away from the head/eye frame while
            // OStim animates the Player. NPC Muse keeps the frozen R37 semantics.
            musePovLookYaw_ = providerPlayerMuse ? 0.0F : relativeYaw;
            musePovLookPitch_ = providerPlayerMuse ? 0.0F : initialPitch;
            musePovLookRoll_ = 0.0F;
            musePovFovDegrees_ = initialFov;
            musePovInputTraceCount_ = 0;
            musePovCollisionOffsetX_ = initialCollisionOffset.x;
            musePovCollisionOffsetY_ = initialCollisionOffset.y;
            musePovCollisionOffsetZ_ = initialCollisionOffset.z;
            musePovCollisionLatched_ = Cinema::Camera::PovCloseSurface::Length(initialCollisionOffset) > 0.001F;
            musePovCollisionTraceCount_ = 0;
            initialPose.position.x += musePovCollisionOffsetX_;
            initialPose.position.y += musePovCollisionOffsetY_;
            initialPose.position.z += musePovCollisionOffsetZ_;
            autoMotionOpen_ = false;
            settingsOpen_ = false;
            pointerMode_ = false;
            ResetAutoRotation();

            // Legacy A16 self-cull/headtrack/body-takeover are intentionally not
            // revived. R33 uses the same nose-safe 5-unit optical clearance
            // principle as confirmed Player POV while keeping the full NPC mesh.
            ReleaseMusePovHeadtrack();
            RestoreMusePovSelfOcclusionGuard();
            Cinema::Input::InputRouter::GetSingleton().SetNativePlayerPovLook(false);
            Cinema::Input::InputRouter::GetSingleton().ConfigureSession(
                true, false, Cinema::Camera::CameraModeKind::FirstPerson);
            Cinema::UI::CinemaMenu::SetPointerActive(false);
            ApplyPovNearDistance(initialNearDistance, "MUSE_TFC_R37_REGION_ADAPTIVE");
            backend.SetRequestedMode(Cinema::Camera::CameraModeKind::FirstPerson);
            backend.SetMusePovPose(initialPose);
            if (uiVisible_) Cinema::UI::CinemaMenu::Show(); else Cinema::UI::CinemaMenu::Hide();

            Bump(externalScene_ && muse == player ? "PLAYER MUSE POV / MUSE TFC" : "NPC POV / MUSE TFC");
            spdlog::info(
                "M1_POV_NPC state=ACTIVE backend=MUSE_TFC muse={:08X} name='{}' anchor={} physicalHost=CINEMA_TFC nativeFirstPerson=0 nativeThirdPersonRequest=0 playerVisibilityMutation=0 playerLookReplay=0 movement=VIEW_ONLY actorYawMutation=0 bodyMutation=0 headtrackMutation=0 selfCull=0 opticalClearance=5.0 nearDistance=REGION_ADAPTIVE_0.25_TO_4.0 selfSafePlane=5.0 partnerCollision=FACE_VISUAL_RECURSIVE+BODY_REGION_PROXY headBoneFallback=HINT_ONLY response=DAMPED_R37 yawLimitDeg=70 pitchLimitDeg=85 qERoll=LOCAL_X",
                musePovActorFormId_, musePovActorLabel_, poseAnchorLabel);
            if (externalScene_) {
                spdlog::info(
                    "M1_POV_PROVIDER state=ACTIVE backend=MUSE_TFC providerSession={} muse={:08X} museKind={} sceneFallback={} providerReplay=RETAINED host=CINEMA_TFC playerVisibilityMutation=0 actorMutation=0 routing=R38_PROVIDER_PARITY playerOrientation={}",
                    providerSessionId_, musePovActorFormId_, muse == player ? "PLAYER" : "NPC", providerSceneFallback ? 1 : 0,
                    muse == player ? "LIVE_HEAD_R39" : "R37_UNCHANGED");
            }
            return;
        }

        lastInternalMode_ = requestedMode_ == Cinema::Camera::CameraModeKind::FirstPerson
            ? Cinema::Camera::CameraModeKind::Orbit : requestedMode_;
        playerPovSourceGameplay_ = movementGameplayHostActive_;
        playerPovResumeGameplay_ = false;

        // Camera-host handoff only. RuntimeCoordinator stays RUNNING and the
        // ControlLeaseManager is intentionally untouched.
        if (playerPovSourceGameplay_) {
            Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().Restore();
            Cinema::Skyrim::ThirdPersonRollHook::CancelThirdPersonHandoff();
            Cinema::Skyrim::ThirdPersonRollHook::SetAutoRotationRenderEnabled(false);
        } else {
            auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
            const auto returnPose = backend.CommittedPose();
            backend.RevokeWriter();
            backend.PrimeResumeSeed(returnPose);
        }

        if (context.host.RequestEnd(runtime.identity, context.tickCount) != Cinema::Host::HostTransitionResult::Applied) {
            context.terminal.Request(TerminalReason::Fault);
            return;
        }
        const bool ended = playerPovSourceGameplay_
            ? Cinema::Host::GameplayCameraHost::GetSingleton().End(runtime.identity, context.tickCount)
            : Cinema::Host::CinemaTFCHost::GetSingleton().End(runtime.identity, context.tickCount);
        if (!ended) {
            context.terminal.Request(TerminalReason::Fault);
            return;
        }

        firstPersonEnterPending_ = true;
        playerPovTransition_ = PlayerPovTransition::AwaitSourceEnd;
        spdlog::info(
            "M1_POV_PLAYER state=REQUESTED from={} sourceHost={} runtimeState=RUNNING session={} movement={} combat={} controlOverride=0 privateLookReplay=0",
            CameraModeName(lastInternalMode_), playerPovSourceGameplay_ ? "GAMEPLAY" : "TFC",
            runtime.identity.sessionId,
            Cinema::Control::ControlLeaseManager::GetSingleton().MovementLocked() ? "LOCK" : "FREE",
            Cinema::Control::ControlLeaseManager::GetSingleton().CombatLocked() ? "LOCK" : "FREE");
        Bump("PLAYER POV / HOST HANDOFF");
    }

    void StandaloneCameraRuntime::RequestReturnFromFirstPerson(
        Cinema::Camera::CameraModeKind mode, CommandContext context) noexcept
    {
        if (!active_ || !firstPersonActive_ || firstPersonExitPending_ ||
            playerPovTransition_ != PlayerPovTransition::None ||
            mode == Cinema::Camera::CameraModeKind::FirstPerson ||
            mode == Cinema::Camera::CameraModeKind::ExternalFree) return;

        const auto target = mode == Cinema::Camera::CameraModeKind::AutoMotion
            ? Cinema::Camera::CameraModeKind::Orbit : mode;
        const auto runtime = context.runtime.Snapshot();
        if (runtime.state != SessionState::Running || runtime.identity.IsZero()) return;

        firstPersonExitTarget_ = target;
        const auto control = controlState_.Snapshot();
        playerPovResumeGameplay_ = !control.movementLocked && IsOrbitFamily(target);

        // Stop the additive roll immediately, but keep body presence + selective
        // head/headgear cull owned until PlayerFirstPersonHost positively ACKs
        // ThirdPerson. Restoring head visuals here would expose the Player head
        // for several transition frames while the camera is still at eye level.
        Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonPovOrientation();
        musePovLookRoll_ = 0.0F;
        Cinema::Input::InputRouter::GetSingleton().SetNativePlayerPovLook(false);
        Cinema::Input::InputRouter::GetSingleton().ConfigureSession(true, pointerMode_, Cinema::Camera::CameraModeKind::FirstPerson);

        if (context.host.RequestEnd(runtime.identity, context.tickCount) != Cinema::Host::HostTransitionResult::Applied ||
            !Cinema::Host::PlayerFirstPersonHost::GetSingleton().End(runtime.identity, context.tickCount)) {
            context.terminal.Request(TerminalReason::Fault);
            return;
        }

        firstPersonExitPending_ = true;
        playerPovTransition_ = PlayerPovTransition::AwaitFirstPersonEnd;
        spdlog::info(
            "M1_POV_PLAYER state=EXIT_REQUEST target={} resumeHost={} runtimeState=RUNNING movement={} combat={} controlOverride=0",
            CameraModeName(target), playerPovResumeGameplay_ ? "GAMEPLAY" : "TFC",
            control.movementLocked ? "LOCK" : "FREE", control.combatLocked ? "LOCK" : "FREE");
        Bump("PLAYER POV / EXIT HANDOFF");
    }

    void StandaloneCameraRuntime::PollFirstPersonExit(CommandContext) noexcept
    {
        // A19 lifecycle is observation/HostCoordinator driven. Poll only the
        // native camera state host; do not run the legacy wall-clock/self-cull
        // exit machinery.
        Cinema::Host::PlayerFirstPersonHost::GetSingleton().Poll();
    }

    void StandaloneCameraRuntime::CompleteReturnFromFirstPerson(CommandContext) noexcept
    {
        // Kept for source/ABI continuity. A19 completes native POV exit from
        // HandleHostAck(AwaitResumeBegin), never from the legacy path.
    }

    void StandaloneCameraRuntime::ReturnFromMusePov(
        Cinema::Camera::CameraModeKind mode, const char* reason) noexcept
    {
        if (!musePovActive_) return;
        const auto target = mode == Cinema::Camera::CameraModeKind::AutoMotion
            ? Cinema::Camera::CameraModeKind::Orbit : mode;
        const auto actorFormId = musePovActorFormId_;
        const auto actorLabel = musePovActorLabel_;

        auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
        ReleaseMusePovHeadtrack();
        RestoreMusePovSelfOcclusionGuard();
        backend.ClearMusePovPose();
        RestorePovNearDistance();
        Cinema::Input::InputRouter::GetSingleton().SetNativePlayerPovLook(false);
        musePovActive_ = false;
        musePovActorFormId_ = 0;
        musePovActorLabel_ = "None";
        musePovLookYaw_ = 0.0F;
        musePovLookPitch_ = 0.0F;
        musePovLookRoll_ = 0.0F;
        musePovFovDegrees_ = 80.0F;
        musePovCollisionOffsetX_ = 0.0F;
        musePovCollisionOffsetY_ = 0.0F;
        musePovCollisionOffsetZ_ = 0.0F;
        musePovCollisionLatched_ = false;
        musePovCollisionTraceCount_ = 0;
        musePovInputTraceCount_ = 0;
        firstPersonActive_ = false;
        firstPersonEnterPending_ = false;
        firstPersonExitPending_ = false;
        requestedMode_ = target;
        lastInternalMode_ = target;
        pointerMode_ = IsOrbitFamily(target);
        settingsOpen_ = false;
        backend.SetRequestedMode(target);
        Cinema::UI::CinemaMenu::SetPointerActive(pointerMode_);
        Cinema::Input::InputRouter::GetSingleton().ConfigureSession(true, pointerMode_, target);
        if (uiVisible_) Cinema::UI::CinemaMenu::Show(); else Cinema::UI::CinemaMenu::Hide();
        Bump(pointerMode_ ? "MUSE POV > ORBIT" : "MUSE POV > CAMERA");
        spdlog::info(
            "M1_FIRST_PERSON state=EXIT_ACK backend=MUSE_TFC muse={:08X} name='{}' target={} reason={} nativeThirdPersonRequest=0 playerVisibilityMutation=0 hostRestart=0",
            actorFormId, actorLabel, CameraModeName(target), reason ? reason : "UNKNOWN");
        if (externalScene_) {
            spdlog::info(
                "M1_POV_PROVIDER state=RETURNED backend=MUSE_TFC providerSession={} muse={:08X} target={} providerReplay=RETAINED providerControls=RETAINED host=CINEMA_TFC providerSessionMutation=0",
                providerSessionId_, actorFormId, CameraModeName(target));
        }
    }

    void StandaloneCameraRuntime::StepPovOrientation(
        RE::Actor* actor,
        const Cinema::Camera::CameraInputFrame& input,
        float dt) noexcept
    {
        if (!actor) return;
        const float yawDelta = std::isfinite(input.lookX) ? input.lookX : 0.0F;
        const float pitchDelta = std::isfinite(input.lookY) ? input.lookY : 0.0F;
        musePovLookYaw_ = NormalizePovAngle(musePovLookYaw_ + yawDelta);
        musePovLookPitch_ = std::clamp(musePovLookPitch_ + pitchDelta, -kPovPitchLimit, kPovPitchLimit);

        const auto tuning = Cinema::Settings::SettingsStore::GetSingleton().Snapshot().camera;
        const float frame = std::clamp(dt, 0.0F, 0.10F);
        const float rollDirection = (input.rollRight ? 1.0F : 0.0F) - (input.rollLeft ? 1.0F : 0.0F);
        if (rollDirection != 0.0F && frame > 0.0F) {
            musePovLookRoll_ = std::clamp(
                musePovLookRoll_ + rollDirection * tuning.rollRadiansPerSecond * frame,
                -kPovRollLimit, kPovRollLimit);
        }

        float bodyTakeover = 0.0F;
        if (musePovLookYaw_ > kPovHeadYawLimit) {
            bodyTakeover = musePovLookYaw_ - kPovHeadYawLimit;
            musePovLookYaw_ = kPovHeadYawLimit;
        } else if (musePovLookYaw_ < -kPovHeadYawLimit) {
            bodyTakeover = musePovLookYaw_ + kPovHeadYawLimit;
            musePovLookYaw_ = -kPovHeadYawLimit;
        }

        if (bodyTakeover != 0.0F) {
            // R33 foundation is camera-only. Excess yaw clamps at the anatomical
            // limit; NPC root/body rotation remains entirely actor/animation-owned.
            spdlog::info(
                "M1_POV_NPC yawBoundary=CLAMPED muse={:08X} excess={:.5f} headYaw={:.5f} actorYawMutation=0 bodyMutation=0",
                actor->GetFormID(), bodyTakeover, musePovLookYaw_);
        }
    }

    bool StandaloneCameraRuntime::ResolvePlayerPovHeadtrackNode(
        RE::Actor* actor, Cinema::Control::ActorHeadLookTargetNode node, RE::NiPoint3& out) const noexcept
    {
        if (!actor || !actor->Is3DLoaded()) return false;
        auto* root = actor->Get3D();
        if (!root) return false;

        const auto named = [&](const char* name) -> bool {
            if (!name) return false;
            if (auto* object = root->GetObjectByName(RE::BSFixedString(name))) {
                out = object->world.translate;
                return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
            }
            return false;
        };

        using N = Cinema::Control::ActorHeadLookTargetNode;
        switch (node) {
        case N::Eyes: if (named("NPCEyeBone") || named("NPC Head [Head]")) return true; break;
        case N::Head: if (named("NPC Head [Head]") || named("NPC Neck [Neck]")) return true; break;
        case N::Spine2: if (named("NPC Spine2 [Spn2]") || named("NPC Spine1 [Spn1]")) return true; break;
        case N::Pelvis: if (named("NPC Pelvis [Pelv]") || named("NPC Spine1 [Spn1]")) return true; break;
        case N::LeftHand: if (named("NPC L Hand [LHnd]")) return true; break;
        case N::RightHand: if (named("NPC R Hand [RHnd]")) return true; break;
        case N::LeftFoot: if (named("NPC L Foot [Lft ]") || named("NPC L Toe0 [LToe]")) return true; break;
        case N::RightFoot: if (named("NPC R Foot [Rft ]") || named("NPC R Toe0 [RToe]")) return true; break;
        }
        // Same conservative fallback used by ActorControlRuntime: explicit node
        // selection may fall back only to the historical eye/head anchor.
        return named("NPCEyeBone") || named("NPC Head [Head]");
    }

    void StandaloneCameraRuntime::ClearPlayerPovHeadtrack(const char* reason) noexcept
    {
        const bool wasActive = playerPovHeadtrackActive_;
        const auto actorFormId = playerPovHeadtrackActorFormId_;
        playerPovHeadtrackActive_ = false;
        playerPovHeadtrackActorFormId_ = 0;
        playerPovHeadtrackActorLabel_ = "None";
        playerPovHeadtrackTraceCount_ = 0;
        Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovHeadtrackTarget();
        if (wasActive) {
            spdlog::info(
                "M1_POV_HEADTRACK state=RELEASED target={:08X} reason={} actorMutation=0 playerHeadMutation=0",
                actorFormId, reason ? reason : "UNKNOWN");
        }
    }

    void StandaloneCameraRuntime::TickPlayerPov(CommandContext context, float dt) noexcept
    {
        if (!firstPersonActive_ || musePovActive_ || firstPersonExitPending_) return;
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!player || !player->Is3DLoaded() || !camera) return;

        // R28 keeps the accepted R27 physical contract. Native ThirdPerson owns
        // yaw/pitch, locomotion, body and skeleton. Cinema consumes only Q/E held
        // state for local optical-axis roll and an optional external target node
        // for final render-only POV headtrack.
        ApplyPovNearDistance(4.0F, "PLAYER_3P_EYE");
        Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonPovOrientation();
        ApplyMusePovSelfOcclusionGuard(player);

        const auto input = Cinema::Input::InputRouter::GetSingleton().ConsumeCameraFrame();
        const auto tuning = Cinema::Settings::SettingsStore::GetSingleton().Snapshot().camera;
        const float frame = std::clamp(dt, 0.0F, 0.10F);
        const float rollDirection = (input.rollRight ? 1.0F : 0.0F) - (input.rollLeft ? 1.0F : 0.0F);
        if (rollDirection != 0.0F && frame > 0.0F) {
            playerPovRoll_ = std::clamp(
                playerPovRoll_ + rollDirection * tuning.rollRadiansPerSecond * frame,
                -kPovRollLimit, kPovRollLimit);
            ++playerPovRollTraceCount_;
            if (playerPovRollTraceCount_ <= 12U || (playerPovRollTraceCount_ % 30U) == 0U) {
                spdlog::info(
                    "M1_POV_ROLL state=INPUT direction={:.0f} roll={:.5f} limitDeg=25 renderOnly=1 nativeYawPitchMutation=0 movementMutation=0",
                    rollDirection, playerPovRoll_);
            }
        }
        Cinema::Skyrim::ThirdPersonRollHook::SetPlayerPovRenderRoll(playerPovRoll_);

        if (playerPovHeadtrackActive_) {
            auto* targetActor = RE::TESForm::LookupByID<RE::Actor>(playerPovHeadtrackActorFormId_);
            RE::NiPoint3 target{};
            if (!targetActor || targetActor == player ||
                !ResolvePlayerPovHeadtrackNode(targetActor, playerPovHeadtrackNode_, target)) {
                ClearPlayerPovHeadtrack("TARGET_LOST");
            } else {
                Cinema::Skyrim::ThirdPersonRollHook::SetPlayerPovHeadtrackTarget(
                    target.x, target.y, target.z, true);
                ++playerPovHeadtrackTraceCount_;
                if (playerPovHeadtrackTraceCount_ <= 12U || (playerPovHeadtrackTraceCount_ % 120U) == 0U) {
                    spdlog::info(
                        "M1_POV_HEADTRACK state=ACTIVE target={:08X} name='{}' node={} targetWorld=({:.2f},{:.2f},{:.2f}) renderOnly=1 playerHeadMutation=0 actorYawMutation=0 movementMutation=0",
                        playerPovHeadtrackActorFormId_, playerPovHeadtrackActorLabel_,
                        PovHeadtrackNodeLabel(playerPovHeadtrackNode_),
                        target.x, target.y, target.z);
                }
            }
        } else {
            Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovHeadtrackTarget();
        }

        static std::atomic_uint32_t auditTrace{};
        const auto sample = auditTrace.fetch_add(1, std::memory_order_relaxed) + 1U;
        if (sample <= 2U || (sample % 300U) == 0U) {
            auto* thirdRoot = player->Get3D(false);
            spdlog::info(
                "M1_POV_BODY_AUDIT stage=P4_BODY_AUTHORITY_R28 sample={} physicalThirdPerson={} firstPersonState={} thirdRoot={} thirdRootHidden={} thirdRootAppCulled={} renderAuthority=NATIVE_THIRDPERSON_UNTOUCHED bodyHierarchyMutation=0 bodyVisibilityMutation=0 rootLocalWrite=0 bodyUpdate=0 cameraMutation=NiCameraWorld_POST_NATIVE_ONLY actorTransformMutation=0",
                sample,
                (!camera->IsInFirstPerson() && camera->currentState && camera->currentState->id == RE::CameraState::kThirdPerson) ? 1 : 0,
                camera->IsInFirstPerson() ? 1 : 0,
                thirdRoot ? 1 : 0,
                (thirdRoot && thirdRoot->GetFlags().any(RE::NiAVObject::Flag::kHidden)) ? 1 : 0,
                (thirdRoot && thirdRoot->GetAppCulled()) ? 1 : 0);
        }

        (void)context;
    }

    void StandaloneCameraRuntime::TickMusePov(CommandContext context, float dt) noexcept
    {
        if (!musePovActive_) return;
        const auto runtime = context.runtime.Snapshot();
        if (runtime.state != SessionState::Running || !runtime.writerActive || runtime.identity.IsZero()) return;

        auto* actor = RE::TESForm::LookupByID<RE::Actor>(musePovActorFormId_);
        if (!actor || !actor->Is3DLoaded()) {
            spdlog::warn(
                "M1_FIRST_PERSON state=TARGET_LOST backend=MUSE_TFC muse={:08X} action=RETURN_TO_{} nativeFirstPersonFallback=0",
                musePovActorFormId_, CameraModeName(lastInternalMode_));
            ReturnFromMusePov(lastInternalMode_, "TARGET_LOST");
            return;
        }
        // R33 preserves the NPC head/face mesh; optical clearance prevents self-intersection.

        // R39 Player-provider correction: R38 moved Player Muse onto the proven
        // MUSE_TFC/R37 collision path, but the shared R33 orientation integrator
        // still derived camera facing from Actor root yaw + a seeded offset while
        // camera position/optical clearance followed the live animated head.
        // During OStim that split can put the camera in front of the Player face
        // while it continues looking on the stale/root-relative heading. For a
        // provider Player Muse only, use the current live Head/Eye orientation as
        // the base every frame and apply Cinema mouse/QE as relative offsets.
        // NPC Muse remains R37 behavior: Actor root + bounded offset.
        const auto input = Cinema::Input::InputRouter::GetSingleton().ConsumeCameraFrame();
        StepPovOrientation(actor, input, dt);

        auto* player = RE::PlayerCharacter::GetSingleton();
        const bool providerPlayerMuse = externalScene_ && player && actor == player;
        float worldYaw = NormalizePovAngle(actor->GetAngleZ() + musePovLookYaw_);
        float worldPitch = musePovLookPitch_;
        const char* orientationBase = "ACTOR_ROOT_R37";
        if (providerPlayerMuse) {
            RE::NiPoint3 liveEye{};
            float liveHeadYaw = 0.0F;
            float liveHeadPitch = 0.0F;
            const char* liveAnchor = "NONE";
            if (!ResolveMusePovAnchor(actor, liveEye, liveHeadYaw, liveHeadPitch, liveAnchor)) {
                spdlog::warn(
                    "M1_FIRST_PERSON state=ANCHOR_LOST backend=MUSE_TFC muse={:08X} action=RETURN_TO_{} nativeFirstPersonFallback=0",
                    musePovActorFormId_, CameraModeName(lastInternalMode_));
                ReturnFromMusePov(lastInternalMode_, "ANCHOR_LOST");
                return;
            }
            worldYaw = NormalizePovAngle(liveHeadYaw + musePovLookYaw_);
            worldPitch = std::clamp(liveHeadPitch + musePovLookPitch_, -kPovPitchLimit, kPovPitchLimit);
            orientationBase = "LIVE_HEAD_R39";
        }

        Cinema::Core::CameraPose povPose{};
        const char* anchorLabel = "NONE";
        float adaptiveNearDistance = 4.0F;
        Cinema::Camera::PovCloseSurface::Vec3 desiredCollisionOffset{};
        MusePovCollisionTelemetry collisionTelemetry{};
        if (!BuildMusePovPose(
                actor, runtime.identity.sceneEpoch, musePovFovDegrees_,
                worldYaw, worldPitch, musePovLookRoll_, povPose, anchorLabel, adaptiveNearDistance,
                desiredCollisionOffset, musePovCollisionLatched_, collisionTelemetry)) {
            spdlog::warn(
                "M1_FIRST_PERSON state=ANCHOR_LOST backend=MUSE_TFC muse={:08X} action=RETURN_TO_{} nativeFirstPersonFallback=0",
                musePovActorFormId_, CameraModeName(lastInternalMode_));
            ReturnFromMusePov(lastInternalMode_, "ANCHOR_LOST");
            return;
        }

        ApplyPovNearDistance(adaptiveNearDistance, "MUSE_TFC_R37_REGION_ADAPTIVE");

        const Cinema::Camera::PovCloseSurface::Vec3 currentCollisionOffset{
            musePovCollisionOffsetX_, musePovCollisionOffsetY_, musePovCollisionOffsetZ_
        };
        const auto dampedCollision = Cinema::Camera::PovCloseSurface::DampCollisionOffset(
            currentCollisionOffset, desiredCollisionOffset, std::clamp(dt, 0.001F, 0.1F));
        if (dampedCollision.valid) {
            musePovCollisionOffsetX_ = dampedCollision.offset.x;
            musePovCollisionOffsetY_ = dampedCollision.offset.y;
            musePovCollisionOffsetZ_ = dampedCollision.offset.z;
        }
        const float appliedCollisionDistance = Cinema::Camera::PovCloseSurface::Length({
            musePovCollisionOffsetX_, musePovCollisionOffsetY_, musePovCollisionOffsetZ_
        });
        if (collisionTelemetry.desiredActive) {
            musePovCollisionLatched_ = true;
        } else if (appliedCollisionDistance < 0.05F) {
            musePovCollisionOffsetX_ = 0.0F;
            musePovCollisionOffsetY_ = 0.0F;
            musePovCollisionOffsetZ_ = 0.0F;
            musePovCollisionLatched_ = false;
        }
        povPose.position.x += musePovCollisionOffsetX_;
        povPose.position.y += musePovCollisionOffsetY_;
        povPose.position.z += musePovCollisionOffsetZ_;

        if (collisionTelemetry.desiredActive || musePovCollisionLatched_ || adaptiveNearDistance < 3.999F) {
            ++musePovCollisionTraceCount_;
            if (musePovCollisionTraceCount_ <= 20 || (musePovCollisionTraceCount_ % 90U) == 0U) {
                spdlog::info(
                    "M1_FIRST_PERSON state=POV_COLLISION_R37 backend=MUSE_TFC muse={:08X} region={} desiredOffset={:.2f} appliedOffset={:.2f} dampAlpha={:.3f} dampStep={:.2f} requestedPush={:.2f} backwardRejected={:.2f} tangentSlide={:.2f} surfaceGap={:.2f} finalSurfaceGap={:.2f} surfaceRadius={:.2f} nearestHead={:.2f} selfProjection={:.2f} nearDistance={:.2f} faceVisualProxies={} headBoneHints={} bodyRegionProxies={} latched={} actorMutation=0 worldCollision=UNCHANGED",
                    musePovActorFormId_, collisionTelemetry.dominantRegion,
                    Cinema::Camera::PovCloseSurface::Length(desiredCollisionOffset), appliedCollisionDistance,
                    dampedCollision.alpha, dampedCollision.stepDistance, collisionTelemetry.requestedPush,
                    collisionTelemetry.backwardRejected, collisionTelemetry.tangentSlide,
                    collisionTelemetry.nearestSurfaceGap < 1.0e8F ? collisionTelemetry.nearestSurfaceGap : -1.0F,
                    collisionTelemetry.finalSurfaceGap < 1.0e8F ? collisionTelemetry.finalSurfaceGap : -1.0F,
                    collisionTelemetry.dominantSurfaceRadius,
                    collisionTelemetry.nearestHeadCenter < 1.0e8F ? collisionTelemetry.nearestHeadCenter : -1.0F,
                    collisionTelemetry.selfProjection, adaptiveNearDistance, collisionTelemetry.faceVisualProxies,
                    collisionTelemetry.headBoneHints, collisionTelemetry.bodyRegionProxies, musePovCollisionLatched_ ? 1 : 0);
            }
        }

        // R33 foundation is camera-only. Do not drive Skyrim action headtrack or
        // Cinema Actor Control from the POV orientation; those are a later gate.
        auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
        if (!backend.WriterActive()) backend.AcquireWriter(runtime.identity);
        backend.SetMusePovPose(povPose);

        const bool hadLookInput = input.lookX != 0.0F || input.lookY != 0.0F || input.rollLeft || input.rollRight;
        if (hadLookInput) {
            ++musePovInputTraceCount_;
            if (musePovInputTraceCount_ <= 12 || (musePovInputTraceCount_ % 30U) == 0U) {
                spdlog::info(
                    "M1_POV_NPC state=INPUT backend=MUSE_TFC muse={:08X} anchor={} orientationBase={} yawWorld={:.5f} yawOffset={:.5f} pitchWorld={:.5f} pitchOffset={:.5f} roll={:.5f} delta=({:.6f},{:.6f}) sensitivity={:.6f} mouse=DIRECT_R33 rmbRequired=0 zoom=DISABLED movement=VIEW_ONLY actorYawMutation=0 headtrackMutation=0 selfCull=0 playerLookReplay=0",
                    musePovActorFormId_, anchorLabel, orientationBase, worldYaw, musePovLookYaw_, worldPitch, musePovLookPitch_, musePovLookRoll_, input.lookX, input.lookY,
                    Cinema::Settings::SettingsStore::GetSingleton().Snapshot().camera.povLookSensitivity);
            }
        }

    }

    void StandaloneCameraRuntime::SetAutoRotationDirection(std::uint64_t encoded, CommandContext context) noexcept
    {
        using A = Cinema::Camera::AutoMotionAxis;
        using D = Cinema::Camera::AutoMotionDirection;
        // BF25Q compatibility adapter for the retired compact five-button UI.
        // New UI controls Rotation H/V independently through SetAutoMotionDirection.
        if (!active_ || encoded > 4) return;

        if (encoded == 0) {
            SetAutoMotionDirection(A::RotationX, D::Off);
            SetAutoMotionDirection(A::RotationY, D::Off);
        } else if (encoded == 1) {
            SetAutoMotionDirection(A::RotationY, D::Off);
            SetAutoMotionDirection(A::RotationX, D::Negative);
        } else if (encoded == 2) {
            SetAutoMotionDirection(A::RotationY, D::Off);
            SetAutoMotionDirection(A::RotationX, D::Positive);
        } else if (encoded == 3) {
            SetAutoMotionDirection(A::RotationX, D::Off);
            SetAutoMotionDirection(A::RotationY, D::Negative);
        } else if (encoded == 4) {
            SetAutoMotionDirection(A::RotationX, D::Off);
            SetAutoMotionDirection(A::RotationY, D::Positive);
        }

        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetOrbitAutoRotation(D::Off, D::Off);
        Bump(encoded == 0 ? "AUTO ROTATION OFF" : "AUTO ROTATION / CAMERA LOCAL");
    }

    void StandaloneCameraRuntime::RequestExternalFree(CommandContext context) noexcept
    {
        if (!active_ || externalEnterPending_ || Cinema::Compat::FreeFlyCamAdapter::GetSingleton().ExternalActive()) return;
        if (musePovActive_) {
            ReturnFromMusePov(lastInternalMode_, "FREE_REQUEST");
        } else if (firstPersonActive_ || firstPersonEnterPending_ || firstPersonExitPending_) {
            Bump("EXIT PLAYER FPS BEFORE FREE");
            return;
        }
        if (movementGameplayHostActive_ || movementHostTransition_ != MovementHostTransition::None) {
            Bump("LOCK MOVEMENT BEFORE FREE");
            return;
        }
        if (providerHostRecovering_) {
            Bump("HOST RECOVERING");
            return;
        }
        if (!Cinema::Compat::FreeFlyCamAdapter::GetSingleton().Available()) {
            Bump("FREE UNAVAILABLE");
            return;
        }
        const auto runtime = context.runtime.Snapshot();
        if (runtime.state != SessionState::Running) return;
        lastInternalMode_ = requestedMode_ == Cinema::Camera::CameraModeKind::ExternalFree ? lastInternalMode_ : requestedMode_;
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().RevokeWriter();
        Cinema::Core::Identity yielded{};
        if (context.runtime.YieldToExternal(runtime.identity, yielded) != RuntimeTransitionResult::Applied) return;
        (void)context.host.RefreshIdentity(yielded);
        if (context.host.RequestEnd(yielded, context.tickCount) != Cinema::Host::HostTransitionResult::Applied ||
            !Cinema::Host::CinemaTFCHost::GetSingleton().End(yielded, context.tickCount)) {
            context.terminal.Request(TerminalReason::Fault);
            return;
        }
        externalEnterPending_ = true;
        externalTransitionStart_ = context.tickCount;
        Bump("FREE HANDOFF");
    }

    void StandaloneCameraRuntime::RequestReturnFromExternal(Cinema::Camera::CameraModeKind mode, CommandContext context) noexcept
    {
        auto& ffc = Cinema::Compat::FreeFlyCamAdapter::GetSingleton();
        if (!ffc.ExternalActive()) return;
        requestedMode_ = mode == Cinema::Camera::CameraModeKind::AutoMotion ? Cinema::Camera::CameraModeKind::Orbit : mode;
        lastInternalMode_ = requestedMode_;
        pointerMode_ = IsOrbitFamily(requestedMode_);
        settingsOpen_ = false;
        Cinema::UI::CinemaMenu::SetPointerActive(pointerMode_);
        if (!ffc.ExitExternalFree()) {
            context.terminal.Request(TerminalReason::Fault);
            return;
        }
        ffc.SetCinemaLifecycleOwnership(true);

        const auto runtime = context.runtime.Snapshot();
        Cinema::Core::Identity resuming{};
        if (context.runtime.ResumeFromExternal(runtime.identity, resuming) != RuntimeTransitionResult::Applied ||
            context.host.RequestStart(Cinema::Host::HostKind::CinemaTFC, resuming, context.tickCount) != Cinema::Host::HostTransitionResult::Applied ||
            !Cinema::Host::CinemaTFCHost::GetSingleton().Start(resuming, context.tickCount)) {
            context.terminal.Request(TerminalReason::Fault);
            return;
        }
        Cinema::Input::InputRouter::GetSingleton().ConfigureSession(true, pointerMode_, requestedMode_);
        if (uiVisible_) Cinema::UI::CinemaMenu::Show(); else Cinema::UI::CinemaMenu::Hide();
        Bump(pointerMode_ ? "POINTER / RETURNING" : "CAMERA / RETURNING");
    }

    namespace {std::uint64_t slotPickCommand{};std::uint32_t slotPickExpected{};}

    void StandaloneCameraRuntime::HandleCommand(const Cinema::Core::CommandEnvelope& envelope, CommandContext context) noexcept
    {
        const auto& command = envelope.command;
        using K = Cinema::Core::CommandKind;
        const auto keepSoloEditForMuse=[&](std::uint32_t target) {
            if(externalScene_||target==0)return false;
            auto& pose=Cinema::Control::ActorPoseRuntime::GetSingleton();
            if(!pose.EditorOpen())return false;
            auto* current=Cinema::Focus::FocusResolver::GetSingleton().ControlledActor();
            if(current&&current->GetFormID()==target)return false;
            spdlog::info("CINEMA_MUSE_HANDOFF outcome=EDIT_RETAINED from={:08X} target={:08X} action=SAVE_CLOSE_SELECT_REOPEN",
                current?current->GetFormID():0U,target);
            Bump("SAVE / CLOSE POSE BEFORE CHANGING MUSE");
            return true;
        };
        using SlotAction=Control::ActorSlot::Action;
        const auto editActorSlot=[&](std::uint64_t encoded,std::uint64_t actors) -> bool {
            namespace AS=Control::ActorSlot;
            if(!AS::Valid(encoded))return false;
            if(AS::Op(encoded)==SlotAction::Cancel){
                if(pairPickSlot_!=-3||!slotPickCommand||AS::Slot(slotPickCommand)!=AS::Slot(encoded)||AS::Pair(slotPickCommand)!=AS::Pair(encoded))return false;
                Input::InputRouter::GetSingleton().CancelWorldPick();pairPickSlot_=-1;pickArmed_=false;
                slotPickCommand=0;slotPickExpected=0;Bump("ACTOR SLOT / PICK CANCELLED");
                spdlog::info("CINEMA_ACTOR_SLOT pick=CANCELLED role=A{} domain={}",AS::Slot(encoded)+1,AS::Pair(encoded)?"PAIR":"GROUP");return true;
            }
            if(!active_||!uiVisible_||!pointerMode_)return false;
            const auto slot=AS::Slot(encoded),targetId=AS::Target(actors),expectedId=AS::Expected(actors);
            if(externalScene_){
                if(AS::Pair(encoded)||AS::Op(encoded)!=SlotAction::Activate||slot>=3)return false;
                const auto roster=ProviderPresentationRoster();
                if(!targetId||targetId!=expectedId||roster[slot]!=targetId)return false;
                auto& editor=Control::ActorPoseRuntime::GetSingleton();
                if(!editor.EditorOpen())return false;
                const bool accepted=editor.ActivateGroupDraftActor(targetId);
                Bump(editor.Snapshot().status);
                return accepted;
            }
            const auto op=AS::Op(encoded);
            auto& editor=Control::ActorPoseRuntime::GetSingleton();
            auto& animation=Control::AnimationPlayerRuntime::GetSingleton();
            auto& focus=Focus::FocusResolver::GetSingleton();
            auto* active=focus.ControlledActor();
            const auto activeId=active?active->GetFormID():0U;
            const bool pair=AS::Pair(encoded);
            const auto snapshot=animation.Snapshot();
            if(pair?(editor.EditorOpen()||!snapshot.editorOpen||snapshot.providerLocked):!editor.EditorOpen()){
                Bump("ACTOR SLOT / CONTEXT CHANGED");return false;
            }
            using namespace Control::MultiPoseHelpers;
            const auto cast=animation.SceneCast();
            if(pair&&slot>=cast.count)return false;
            auto actual=pair?cast.ids[slot]:animation.GroupActorAtRole(slot);
            if(!pair&&slot==0&&!actual&&!roster.owner)actual=activeId;
            if(!pair&&slot==0&&!actual&&roster.owner&&roster.members.empty())actual=activeId;
            if(actual!=expectedId){Bump("ACTOR SLOT / STALE SELECTION");return false;}
            const auto groupFailure=[&](std::string reason){
                Bump(reason);editor.ReportNativeSwitchStatus(reason);
                spdlog::warn("CINEMA_ACTOR_SLOT group=REJECTED role=A{} actor={:08X} reason='{}'",slot+1,targetId,reason);
                return false;
            };
            // F3l R20: a group has no gap. With A3 filled and A2 empty it plays, but Save and Export need every role.
            if(!pair&&slot>1&&!actual&&(op==SlotAction::Pick||op==SlotAction::Assign)&&!animation.GroupActorAtRole(1))
                return groupFailure("GROUP / FILL A2 BEFORE A3");
            if(op==SlotAction::Pick){
                Input::InputRouter::GetSingleton().CancelWorldPick();
                nearbyOpen_=false;nearbyCount_=0;nearbyChooserPurpose_=NearbyChooserPurpose::None;
                slotPickCommand=AS::Encode(SlotAction::Assign,slot,pair);
                slotPickExpected=expectedId;pairPickSlot_=-3;pickArmed_=true;
                Input::InputRouter::GetSingleton().ArmWorldPick();
                spdlog::info("CINEMA_ACTOR_SLOT pick=ARMED domain={} role=A{} expected={:08X}",pair?"PAIR":"GROUP",slot+1,expectedId);
                Bump(std::format("PICK ACTOR FOR A{} / CLICK VIEWPORT",slot+1));return true;
            }
            if(op==SlotAction::Activate){
                if(!actual||targetId!=actual)return false;
                bool ok=false;
                if(!pair)ok=editor.ActivateGroupDraftActor(actual);
                else if(actual==0x14U){focus.UsePlayer();ok=true;}
                else ok=focus.SelectActor(actual);
                spdlog::info("CINEMA_ACTOR_SLOT action=MUSE domain={} role=A{} actor={:08X} result={}",pair?"PAIR":"GROUP",slot+1,actual,ok);
                if(pair)Bump(ok?"MUSE SELECTED / PAIR UNCHANGED":"MUSE UNAVAILABLE");
                else Bump(editor.Snapshot().status);
                return ok;
            }
            if(pair){
                bool ok=false;
                if(op==SlotAction::Clear)ok=actual&&animation.ClearPairActorSlot(static_cast<std::uint8_t>(slot));
                else if(op==SlotAction::Assign&&targetId){
                    const auto other=std::find(cast.ids.begin(),cast.ids.begin()+cast.count,targetId);
                    if(targetId==actual)ok=true;
                    else if(other!=cast.ids.begin()+cast.count)ok=animation.SwapSceneRoles(slot,static_cast<unsigned>(other-cast.ids.begin()));
                    else ok=animation.SetPairActorFormId(static_cast<std::uint8_t>(slot),targetId);
                }
                const auto after=animation.Snapshot();
                spdlog::info("CINEMA_ACTOR_SLOT pair=EDIT role=A{} action={} result={} A1={:08X} A2={:08X} muse={:08X}",slot+1,unsigned(op),ok,after.pairA1FormId,after.pairA2FormId,activeId);
                Bump(after.status);return ok;
            }
            if(!active||!active->Get3D()||!editor.CanStageGroupOrigin()){
                return groupFailure("GROUP / PAUSE AND FINISH EDIT");
            }
            if(op==SlotAction::Assign&&targetId==actual&&actual)return true;
            if(op==SlotAction::Clear&&(!actual||slot==0))return groupFailure("GROUP / A1 REQUIRED");
            if(op==SlotAction::Assign&&targetId){
                const unsigned other=animation.GroupOriginRole(targetId);
                if(other&&!actual)return groupFailure(std::format("GROUP / THIS ACTOR IS ALREADY A{}",other)); // F3l R20
                if(other){
                    const bool ok=animation.SwapGroupOriginRoles(other-1,slot);
                    if(ok)ClearFrame();
                    const std::string said=ok?std::format("GROUP / A{} AND A{} SWAPPED",std::min<unsigned>(other,slot+1U),std::max<unsigned>(other,slot+1U)):"GROUP / ROLE SWAP UNAVAILABLE";
                    Bump(said);editor.ReportNativeSwitchStatus(said);return ok; // F3l R19: the editor shows it too
                }
            }
            // A retained actor context or current Muse cannot be discarded by a roster edit.
            if(actual&&(actual==activeId||Control::ActorPoseRuntime::GroupDraftHasActor(actual))){
                return groupFailure(std::format("GROUP / A{} IS OPEN IN THE EDITOR / PRESS EXIT TO CHANGE OR CLEAR IT",slot+1)); // F3l R19
            }
            if(slot==0&&!animation.GroupActorAtRole(0)){
                return groupFailure("GROUP / PRESS EXIT TO CHANGE A1");
            }
            auto proposed=roster;
            if(op==SlotAction::Clear){
                if(slot==1&&animation.GroupActorAtRole(2))return groupFailure("GROUP / CLEAR A3 BEFORE A2"); // F3l R20
                if(proposed.Toggle(activeId,actual)!=Change::Removed||!animation.RemoveGroupOrigin(actual))return groupFailure("GROUP / SLOT NOT CLEARED");
                roster=std::move(proposed);ClearFrame();
                const auto said=std::format("GROUP / A{} CLEARED",slot+1);Bump(said);editor.ReportNativeSwitchStatus(said);return true;
            }
            auto* target=RE::TESForm::LookupByID<RE::Actor>(targetId);
            if(op!=SlotAction::Assign||!target||!target->Get3D()||target==active)return groupFailure("GROUP / SELECT A DIFFERENT LOADED ACTOR");
            if(proposed.Toggle(activeId,targetId)!=Change::Added)return groupFailure("GROUP / ROSTER CAPACITY OR DUPLICATE ACTOR");
            if(actual&&proposed.Toggle(activeId,actual)!=Change::Removed)return groupFailure("GROUP / REPLACE REJECTED");
            if(!animation.StageGroupOrigin(active,target))return groupFailure(animation.Snapshot().status);
            const unsigned staged=animation.GroupOriginRole(targetId);
            if(!staged||(staged-1!=slot&&!animation.SwapGroupOriginRoles(staged-1,slot))){
                (void)animation.RemoveGroupOrigin(targetId);return groupFailure("GROUP / ROLE ASSIGN REJECTED");
            }
            if(actual&&!animation.RemoveGroupOrigin(actual)){
                if(staged-1!=slot)(void)animation.SwapGroupOriginRoles(slot,staged-1);
                (void)animation.RemoveGroupOrigin(targetId);return groupFailure("GROUP / REPLACE REJECTED");
            }
            roster=std::move(proposed);ClearFrame();
            spdlog::info("CINEMA_ACTOR_SLOT group=ASSIGN role=A{} actor={:08X} prior={:08X}",slot+1,targetId,actual);
            const auto message=std::format("GROUP / A{} ASSIGNED",slot+1);Bump(message);editor.ReportNativeSwitchStatus(message);return true;
        };
        switch (command.kind) {
        case K::ToggleStandalone:
            if (active_) {
                if (!externalScene_) RequestClose(context);
                else Bump("PROVIDER SESSION ACTIVE");
            } else {
                (void)Begin(context);
            }
            break;
        case K::BeginStandalone: if (!externalScene_) (void)Begin(context); break;
        case K::EndStandalone: if (!externalScene_) RequestClose(context); break;
        case K::BeginExternalScene: (void)BeginExternalScene(command.external, context); break;
        case K::UpdateExternalScene: UpdateExternalScene(command.external); break;
        case K::EndExternalScene: RequestExternalSceneEnd(command.arg0, context); break;
        case K::SetModeOrbit: SwitchInternal(Cinema::Camera::CameraModeKind::Orbit, context); break;
        case K::SetModeDrone: SwitchInternal(Cinema::Camera::CameraModeKind::Drone, context); break;
        case K::SetModeAutoMotion:
            // Compatibility command: AUTO no longer owns a camera mode.
            SwitchInternal(Cinema::Camera::CameraModeKind::Orbit, context);
            spdlog::info("M1_AUTOMOTION compat=SET_MODE translatedHost=ORBIT hostMutation=0");
            break;
        case K::SetModeExternalFree: RequestExternalFree(context); break;
        case K::SetModeFirstPerson:
            RequestFirstPerson(context);
            break;
        case K::ToggleDroneTracking:
            if (active_) {
                droneTracking_ = !droneTracking_;
                Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetDroneTracking(droneTracking_);
                Bump(droneTracking_ ? "DRONE TRACK ON" : "DRONE TRACK OFF");
                spdlog::info("M1_DRONE_TRACK enabled={} mode={}", droneTracking_ ? 1 : 0, CameraModeName(requestedMode_));
            }
            break;
        case K::SetAutoRotationDirection: SetAutoRotationDirection(command.arg0, context); break;
        case K::SetFocusSpine2: Cinema::Focus::FocusResolver::GetSingleton().SetNode(Cinema::Camera::FocusNodeKind::Spine2); Bump("NODE SPINE2"); break;
        case K::SetFocusHead: Cinema::Focus::FocusResolver::GetSingleton().SetNode(Cinema::Camera::FocusNodeKind::Head); Bump("NODE HEAD"); break;
        case K::SetFocusPelvis: Cinema::Focus::FocusResolver::GetSingleton().SetNode(Cinema::Camera::FocusNodeKind::Pelvis); Bump("NODE PELVIS"); break;
        case K::SetFocusHands: Cinema::Focus::FocusResolver::GetSingleton().SetNode(Cinema::Camera::FocusNodeKind::Hands); Bump("NODE HANDS"); break;
        case K::SetFocusFeet: Cinema::Focus::FocusResolver::GetSingleton().SetNode(Cinema::Camera::FocusNodeKind::Feet); Bump("NODE FEET"); break;
        case K::MusePlayer: {
            if(Control::ActorSlot::Tagged(command.arg1)){
                (void)editActorSlot(command.arg1,command.arg0);
                break;
            }
            if(command.arg1==Cinema::Control::MultiPoseHelpers::kRosterFlag){Bump("USE ACTOR SLOT ASSIGNMENT");break;}
            Cinema::Input::InputRouter::GetSingleton().CancelWorldPick();
            pickArmed_ = false;
            pairPickSlot_ = -1;
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            auto* player = RE::PlayerCharacter::GetSingleton();
            if(!externalScene_&&Cinema::Control::MultiPoseHelpers::roster.owner&&
                !Cinema::Control::MultiPoseHelpers::roster.members.empty()&&
                (Cinema::Control::ActorPoseRuntime::GetSingleton().EditorOpen()||Cinema::Control::ActorPoseRuntime::GroupDraftActive())){
                (void)Cinema::Control::ActorPoseRuntime::GetSingleton().ActivateGroupDraftActor(0x14U);
                Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);break;
            }
            if (musePovActive_ && externalScene_) {
                if (RebindMusePovActor(player, context, "PLAYER_BUTTON_R41")) {
                    PopulateMuseChooser();
                } else {
                    Bump("PLAYER POV SWAP UNAVAILABLE");
                }
            } else {
                if(keepSoloEditForMuse(0x14U))break;
                Cinema::Focus::FocusResolver::GetSingleton().UsePlayer();
                Bump("MUSE PLAYER");
            }
            break;
        }
        case K::MuseNearby: {
            Cinema::Input::InputRouter::GetSingleton().CancelWorldPick();
            pickArmed_ = false;
            pairPickSlot_ = -1;
            // R41: in OCinema this is a provider-participant POV chooser, not a
            // generic world-nearby actor scan. Outside provider scenes the old
            // Nearby semantics remain unchanged.
            if (nearbyOpen_ && nearbyChooserPurpose_ == NearbyChooserPurpose::Muse) {
                nearbyOpen_ = false;
                nearbyChooserPurpose_ = NearbyChooserPurpose::None;
                nearbyCount_ = 0;
                Bump(externalScene_ ? "SCENE ACTORS CLOSED" : "NEARBY ACTORS CLOSED");
                break;
            }
            PopulateMuseChooser();
            Bump(nearbyOpen_ ? (externalScene_ ? "SELECT SCENE POV ACTOR" : "SELECT MUSE ACTOR")
                             : (externalScene_ ? "NO OTHER SCENE ACTOR" : "NO NEARBY ACTOR"));
            break;
        }
        case K::SelectMuseNearby: {
            const auto index = static_cast<std::size_t>(command.arg0);
            if (!nearbyOpen_ || index >= nearbyCount_ || index >= nearbyFormIds_.size()) {
                Bump("NEARBY SELECTION INVALID");
                break;
            }
            const auto formId = nearbyFormIds_[index];
            const auto purpose = nearbyChooserPurpose_;
            if(command.arg1==Cinema::Control::MultiPoseHelpers::kRosterFlag){Bump("USE ACTOR SLOT ASSIGNMENT");break;}
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            if (purpose == NearbyChooserPurpose::PlayerPovHeadtrack) {
                auto* target = RE::TESForm::LookupByID<RE::Actor>(formId);
                auto* player = RE::PlayerCharacter::GetSingleton();
                if (firstPersonActive_ && !musePovActive_ && target && target != player && target->Is3DLoaded()) {
                    playerPovHeadtrackActive_ = true;
                    playerPovHeadtrackActorFormId_ = formId;
                    const auto* targetName = target->GetName();
                    playerPovHeadtrackActorLabel_ = (targetName && targetName[0] != '\0') ? targetName : "Actor";
                    playerPovHeadtrackTraceCount_ = 0;
                    Bump(std::string("POV HEADTRACK -> ") + playerPovHeadtrackActorLabel_ + " / " + PovHeadtrackNodeLabel(playerPovHeadtrackNode_));
                    spdlog::info(
                        "M1_POV_HEADTRACK state=ACQUIRED target={:08X} name='{}' node={} source=NEARBY_CHOOSER renderOnly=1 playerHeadMutation=0",
                        formId, playerPovHeadtrackActorLabel_, PovHeadtrackNodeLabel(playerPovHeadtrackNode_));
                } else {
                    ClearPlayerPovHeadtrack("SELECT_INVALID");
                    Bump("POV HEADTRACK TARGET INVALID");
                }
            } else if (purpose == NearbyChooserPurpose::HeadLook) {
                auto& actorControl = Cinema::Control::ActorControlRuntime::GetSingleton();
                if (actorControl.SetNearbyHeadLookTarget(formId))
                    Bump("HEAD LOOK TARGET SELECTED");
                else
                    Bump(actorControl.Snapshot().status);
            } else if (purpose == NearbyChooserPurpose::Muse) {
                if(!externalScene_&&Cinema::Control::MultiPoseHelpers::roster.owner&&
                    !Cinema::Control::MultiPoseHelpers::roster.members.empty()&&
                    (Cinema::Control::ActorPoseRuntime::GetSingleton().EditorOpen()||Cinema::Control::ActorPoseRuntime::GroupDraftActive())){
                    (void)Cinema::Control::ActorPoseRuntime::GetSingleton().ActivateGroupDraftActor(formId);
                    Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);break;
                }
                auto* target = RE::TESForm::LookupByID<RE::Actor>(formId);
                if(target&&target->Get3D()&&keepSoloEditForMuse(formId))break;
                if (musePovActive_ && externalScene_) {
                    if (RebindMusePovActor(target, context, "ACTOR_CHOOSER_R41")) {
                        // Keep the participant chooser live after the swap so a
                        // two-person scene can flip POV back again immediately.
                        PopulateMuseChooser();
                    } else {
                        Bump("POV ACTOR SWAP UNAVAILABLE");
                    }
                } else if (target == RE::PlayerCharacter::GetSingleton()) {
                    Cinema::Focus::FocusResolver::GetSingleton().UsePlayer();
                    Bump("MUSE PLAYER SELECTED");
                } else {
                    Bump(Cinema::Focus::FocusResolver::GetSingleton().SelectActor(formId) ? "MUSE ACTOR SELECTED" : "MUSE ACTOR UNAVAILABLE");
                }
            } else if (purpose == NearbyChooserPurpose::PairA1 || purpose == NearbyChooserPurpose::PairA2) {
                const auto slot = static_cast<std::uint8_t>(purpose == NearbyChooserPurpose::PairA1 ? 0 : 1);
                auto& animation = Cinema::Control::AnimationPlayerRuntime::GetSingleton();
                (void)animation.SetPairActorFormId(slot, formId);
                Bump(animation.Snapshot().status);
            } else {
                Bump("NEARBY SELECTION STALE");
            }
            break;
        }
        case K::ArmMusePointerPick:
            // HF5A: pointer-pick changes global Muse without dismissing the
            // active actor workspace/editor.
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            pairPickSlot_ = -1;
            pickArmed_ = true;
            Cinema::Input::InputRouter::GetSingleton().ArmWorldPick();
            Bump("PICK ACTOR: CLICK WORLD");
            break;
        case K::MusePointerPick: {
            const float x = static_cast<float>(command.arg0) / 1000000.0F;
            const float y = static_cast<float>(command.arg1) / 1000000.0F;
            if(pairPickSlot_==-3) {
                const auto target=Focus::FocusResolver::GetSingleton().PickActorFormIdAtNormalized(x,y);
                const auto pendingSlot=slotPickCommand;
                const bool picked=target&&editActorSlot(slotPickCommand,Control::ActorSlot::Actors(target,slotPickExpected));
                spdlog::info("CINEMA_ACTOR_SLOT pick=RESULT domain={} role=A{} actor={:08X} accepted={}",Control::ActorSlot::Pair(pendingSlot)?"PAIR":"GROUP",Control::ActorSlot::Slot(pendingSlot)+1,target,picked);
                // A miss may retry; a stale/denied assignment ends the request.
                pickArmed_=!target;
                if(target){pairPickSlot_=-1;slotPickCommand=0;slotPickExpected=0;Input::InputRouter::GetSingleton().CancelWorldPick();}
                else Input::InputRouter::GetSingleton().ArmWorldPick();
                if(!picked&&!target)Bump("ACTOR SLOT / PICK MISS: RETRY");
                break;
            } else if(pairPickSlot_==-2) {
                const bool picked=Control::ActorBehaviorRuntime::GetSingleton().PickDestination(x,y);
                pickArmed_=!picked;
                if(picked)pairPickSlot_=-1;
                else Input::InputRouter::GetSingleton().ArmWorldPick();
                Bump(picked?"BEHAVIOR DESTINATION PICKED":"DESTINATION PICK MISS: RETRY");
            } else if (pairPickSlot_ >= 0 && pairPickSlot_ < 2) {
                auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
                const auto formId = focus.PickActorFormIdAtNormalized(x, y);
                const bool picked = formId != 0 && Cinema::Control::AnimationPlayerRuntime::GetSingleton().SetPairActorFormId(
                    static_cast<std::uint8_t>(pairPickSlot_), formId);
                pickArmed_ = !picked;
                if (picked) {
                    pairPickSlot_ = -1;
                } else {
                    Cinema::Input::InputRouter::GetSingleton().ArmWorldPick();
                }
                Bump(picked ? Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().status : "PAIR PICK MISS: RETRY");
            } else {
                const bool grouped=!externalScene_&&Cinema::Control::MultiPoseHelpers::roster.owner&&
                    !Cinema::Control::MultiPoseHelpers::roster.members.empty()&&
                    (Cinema::Control::ActorPoseRuntime::GetSingleton().EditorOpen()||Cinema::Control::ActorPoseRuntime::GroupDraftActive());
                auto& focus=Cinema::Focus::FocusResolver::GetSingleton();
                const auto target=focus.PickActorFormIdAtNormalized(x,y);
                if(!grouped&&keepSoloEditForMuse(target)){
                    pickArmed_=false;
                    Cinema::Input::InputRouter::GetSingleton().CancelWorldPick();
                    break;
                }
                const bool picked=grouped?Cinema::Control::ActorPoseRuntime::GetSingleton().ActivateGroupDraftActor(target):
                    (target!=0&&focus.SelectActor(target));
                pickArmed_ = !picked;
                if (!picked) {
                    // OCamera behavior: MISS is retryable without pressing PICK again.
                    Cinema::Input::InputRouter::GetSingleton().ArmWorldPick();
                }
                Bump(picked ? "MUSE PICKED" : "PICK MISS: RETRY");
            }
            break;
        }
        case K::ActorHeadLookOff:
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            if (firstPersonActive_ && !musePovActive_) {
                ClearPlayerPovHeadtrack("USER_OFF");
                Bump("POV HEADTRACK OFF");
            } else {
                (void)Cinema::Control::ActorControlRuntime::GetSingleton().SetHeadLookMode(Cinema::Control::ActorHeadLookMode::Off);
                Bump("HEAD LOOK OFF");
            }
            break;
        case K::ActorHeadLookCamera:
            if (firstPersonActive_ && !musePovActive_) {
                ClearPlayerPovHeadtrack("CAMERA_MODE_NOT_APPLICABLE");
                Bump("POV HEADTRACK: USE NEARBY");
                break;
            }
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            if (Cinema::Control::ActorControlRuntime::GetSingleton().SetHeadLookMode(Cinema::Control::ActorHeadLookMode::Camera))
                Bump("HEAD LOOK CAMERA");
            else
                Bump(Cinema::Control::ActorControlRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorHeadLookPlayer:
            if (firstPersonActive_ && !musePovActive_) {
                ClearPlayerPovHeadtrack("PLAYER_MODE_NOT_APPLICABLE");
                Bump("POV HEADTRACK: USE NEARBY");
                break;
            }
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            if (Cinema::Control::ActorControlRuntime::GetSingleton().SetHeadLookMode(Cinema::Control::ActorHeadLookMode::Player))
                Bump("HEAD LOOK PLAYER");
            else
                Bump(Cinema::Control::ActorControlRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorHeadLookNearby: {
            Cinema::Control::FaceEditorRuntime::GetSingleton().SetEditorOpen(false);
            Cinema::Control::AnimationPlayerRuntime::GetSingleton().SetEditorOpen(false);
            auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
            if (firstPersonActive_ && !musePovActive_) {
                auto* player = RE::PlayerCharacter::GetSingleton();
                if (!player) {
                    Bump("POV HEADTRACK PLAYER UNAVAILABLE");
                    break;
                }
                const auto snapshot = focus.NearbyActorsAround(player);
                nearbyCount_ = 0;
                nearbyFormIds_.fill(0);
                nearbyNames_.fill(std::string{});
                nearbyDistances_.fill(0.0F);
                for (std::size_t src = 0; src < snapshot.count && src < snapshot.formIds.size() && nearbyCount_ < nearbyFormIds_.size(); ++src) {
                    if (snapshot.formIds[src] == 0 || snapshot.formIds[src] == player->GetFormID()) continue;
                    const auto dst = static_cast<std::size_t>(nearbyCount_++);
                    nearbyFormIds_[dst] = snapshot.formIds[src];
                    nearbyNames_[dst] = snapshot.labels[src];
                    nearbyDistances_[dst] = snapshot.distances[src];
                }
                nearbyChooserPurpose_ = nearbyCount_ > 0 ? NearbyChooserPurpose::PlayerPovHeadtrack : NearbyChooserPurpose::None;
                nearbyOpen_ = nearbyChooserPurpose_ == NearbyChooserPurpose::PlayerPovHeadtrack;
                spdlog::info(
                    "M1_POV_HEADTRACK chooser=NEARBY_TARGET player={:08X} candidates={} node={}",
                    player->GetFormID(), nearbyCount_, PovHeadtrackNodeLabel(playerPovHeadtrackNode_));
                Bump(nearbyOpen_ ? "SELECT POV HEADTRACK TARGET" : "NO OTHER NEARBY ACTOR");
                break;
            }
            auto* controlled = focus.ControlledActor();
            if (!controlled && externalScene_) {
                auto* player = RE::PlayerCharacter::GetSingleton();
                if (player && focus.IsSceneActor(player)) controlled = player;
            }
            if (!controlled) {
                Bump("SELECT SINGLE MUSE ACTOR");
                break;
            }

            const auto snapshot = focus.NearbyActorsAround(controlled);
            nearbyCount_ = 0;
            nearbyFormIds_.fill(0);
            nearbyNames_.fill(std::string{});
            nearbyDistances_.fill(0.0F);
            for (std::size_t src = 0; src < snapshot.count && src < snapshot.formIds.size() && nearbyCount_ < nearbyFormIds_.size(); ++src) {
                if (snapshot.formIds[src] == 0 || snapshot.formIds[src] == controlled->GetFormID()) continue;
                const auto dst = static_cast<std::size_t>(nearbyCount_++);
                nearbyFormIds_[dst] = snapshot.formIds[src];
                nearbyNames_[dst] = snapshot.labels[src];
                nearbyDistances_[dst] = snapshot.distances[src];
            }
            nearbyChooserPurpose_ = nearbyCount_ > 0 ? NearbyChooserPurpose::HeadLook : NearbyChooserPurpose::None;
            nearbyOpen_ = nearbyChooserPurpose_ == NearbyChooserPurpose::HeadLook;
            spdlog::info(
                "M1_ACTOR_CONTROL chooser=NEARBY_TARGET muse={:08X} candidates={} mode={} provider={}",
                controlled->GetFormID(), nearbyCount_, CameraModeName(requestedMode_), externalScene_ ? 1 : 0);
            Bump(nearbyOpen_ ? "SELECT HEAD LOOK TARGET" : "NO OTHER NEARBY ACTOR");
            break;
        }
        case K::ActorHeadMotionFull:
            if (firstPersonActive_ && !musePovActive_) {
                Bump("POV HEADTRACK IS CAMERA ONLY");
                break;
            }
            if (Cinema::Control::ActorControlRuntime::GetSingleton().SetHeadLookMotion(Cinema::Control::ActorHeadLookMotion::Full))
                Bump("HEAD MOTION FULL");
            else
                Bump(Cinema::Control::ActorControlRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorHeadMotionHeadOnly:
            if (firstPersonActive_ && !musePovActive_) {
                Bump("POV HEADTRACK IS CAMERA ONLY");
                break;
            }
            if (Cinema::Control::ActorControlRuntime::GetSingleton().SetHeadLookMotion(Cinema::Control::ActorHeadLookMotion::HeadOnly))
                Bump("HEAD MOTION HEAD ONLY");
            else
                Bump(Cinema::Control::ActorControlRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorHeadMotionEyeOnly:
            if (firstPersonActive_ && !musePovActive_) {
                Bump("POV HEADTRACK IS CAMERA ONLY");
                break;
            }
            if (Cinema::Control::ActorControlRuntime::GetSingleton().SetHeadLookMotion(Cinema::Control::ActorHeadLookMotion::EyeOnly))
                Bump("HEAD MOTION EYE ONLY");
            else
                Bump(Cinema::Control::ActorControlRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorHeadTargetNode: {
            const auto raw = static_cast<std::uint8_t>(command.arg0);
            if (raw > static_cast<std::uint8_t>(Cinema::Control::ActorHeadLookTargetNode::RightFoot)) {
                Bump("HEAD TARGET NODE INVALID");
                break;
            }
            const auto node = static_cast<Cinema::Control::ActorHeadLookTargetNode>(raw);
            if (firstPersonActive_ && !musePovActive_) {
                playerPovHeadtrackNode_ = node;
                playerPovHeadtrackTraceCount_ = 0;
                Bump(std::string("POV TARGET NODE ") + PovHeadtrackNodeLabel(node));
                spdlog::info(
                    "M1_POV_HEADTRACK targetNode={} target={:08X} active={}",
                    PovHeadtrackNodeLabel(node), playerPovHeadtrackActorFormId_, playerPovHeadtrackActive_ ? 1 : 0);
            } else {
                (void)Cinema::Control::ActorControlRuntime::GetSingleton().SetHeadLookTargetNode(node);
                Bump(std::string("HEAD TARGET NODE ") + Cinema::Control::ActorControlRuntime::GetSingleton().Snapshot().targetNodeLabel);
            }
            break;
        }
        case K::ActorPoseEditorToggle: {
            auto& pose = Cinema::Control::ActorPoseRuntime::GetSingleton();
            const bool opening = !pose.EditorOpen();
            if(externalScene_ && opening){
                auto& lease=UiMovieVisibilityLease::Get();
                const bool ready=lease.ProviderNativeReady();
                spdlog::info("CINEMA_F1 editor=Pose phase=preflight ready={}",ready);
                if(!ready){Bump("OSTIM UI COMPATIBILITY CONFIG REQUIRED");break;}
            }
            if(!opening&&command.arg0==0x434C4F53U){
                if(pose.CloseAuthoredProject()){RefreshUiVisibility();Bump("POSE EDITOR CLOSED");}
                else Bump("FINISH PENDING EDIT BEFORE CLOSING");
                break;
            }
            auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
            auto* poseActor = focus.ControlledActor();
            // OCinema intentionally keeps camera framing on SceneGroup. For Pose,
            // use the same participant-only fallback as Face Editor; never change
            // FocusResolver's camera target as a side effect of opening this tool.
            const bool providerSceneFallback = opening && !poseActor && externalScene_ &&
                focus.TargetKind() == Cinema::Focus::FocusTargetKind::SceneGroup;
            if (providerSceneFallback) poseActor = focus.PreferredSceneActor();
            if (opening && !poseActor) {
                Bump("SELECT SINGLE MUSE ACTOR");
                break;
            }
            if (providerSceneFallback) {
                spdlog::info(
                    "M1_ACTOR_POSE providerSceneMuseFallback=ACQUIRED actor={:08X} cameraTarget=SCENE_GROUP cameraFraming=PRESERVED",
                    poseActor->GetFormID());
            }
            if (opening) {
                Cinema::Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
                Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().SetEditorEnabled(false);
                Cinema::Control::FaceEditorRuntime::GetSingleton().SetEditorOpen(false);
                Cinema::Control::AnimationPlayerRuntime::GetSingleton().SetEditorOpen(false);
            }
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            if(externalScene_&&opening){
                auto& visibility=UiMovieVisibilityLease::Get();
                
                visibility.SetProviderEditorPresentation(true,true);
            }
            pose.SetEditorOpen(opening);
            if(externalScene_)spdlog::info("CINEMA_F1 editor=Pose phase=runtime requested={} actual={}",opening,pose.EditorOpen());
            if(externalScene_)RefreshUiVisibility();
            if(opening&&pose.EditorOpen()){
                const auto current=pose.Snapshot();
                if(current.baseMode==Cinema::Control::ActorPoseBaseMode::CurrentAnimation&&
                    !current.motion.moving&&!current.savedPoseBase&&current.namedPose.Empty()&&
                    !current.undoAvailable&&!current.redoAvailable&&current.pinCount==0){
                    const bool accepted=pose.EditCurrentAnimation();
                    spdlog::info("CINEMA_GAMEPLAY_CURRENT autoImport={} actor={:08X} source=POSE_OPEN",
                        accepted?"REQUESTED":"REJECTED",current.actorFormId);
                }
            }
            Bump(pose.Snapshot().status);
            break;
        }
        case K::ActorPoseScroll:
            Cinema::Control::ActorPoseRuntime::GetSingleton().Scroll(
                command.arg0 != 0U, command.arg1 == 0U ? 1U : static_cast<std::uint32_t>(command.arg1));
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseSelectSlot:
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().SelectVisibleSlot(
                static_cast<std::size_t>(command.arg0));
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseSetTool:
            if (command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::ActorPoseTool::Universal)) {
                Cinema::Control::ActorPoseRuntime::GetSingleton().SetTool(
                    static_cast<Cinema::Control::ActorPoseTool>(command.arg0));
                Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            }
            break;
        case K::ActorPoseSetSpace:
            if (command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::ActorPoseSpace::World)) {
                Cinema::Control::ActorPoseRuntime::GetSingleton().SetSpace(
                    static_cast<Cinema::Control::ActorPoseSpace>(command.arg0));
                Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            }
            break;
        case K::ActorPoseSetChannel:
            if (command.arg0 <= 2U) {
                (void)Cinema::Control::ActorPoseRuntime::GetSingleton().SetChannel(
                    static_cast<std::uint32_t>(command.arg0), static_cast<std::int32_t>(command.arg1));
                Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            } else if(const auto exact=Cinema::UI::PoseNumericPolicy::DecodeTranslation(command.arg0)){
                auto& pose=Cinema::Control::ActorPoseRuntime::GetSingleton();
                const auto snapshot=pose.Snapshot();
                namespace N=Cinema::UI::PoseNumericPolicy;
                if(active_&&!externalScene_&&snapshot.editorOpen&&snapshot.actorFormId==exact->actor&&
                    snapshot.revision==command.arg1&&!snapshot.motion.playing&&!snapshot.constraintArmed&&
                    !snapshot.selectedPinned&&!snapshot.selectedBone.empty()&&snapshot.selectedBone!="None"&&
                    snapshot.tool==Cinema::Control::ActorPoseTool::Translate){
                    const auto before=N::ReadTranslation(snapshot.actorFormId,snapshot.revision);
                    const bool accepted=pose.SetChannel(N::nativeTranslationFlag|exact->channel,exact->milli);
                    const auto after=pose.Snapshot();
                    const auto actual=N::ReadTranslation(after.actorFormId,after.revision);
                    if(before&&actual)spdlog::info("CINEMA_POSE numericTranslation={} actor={:08X} bone='{}' channel={} requested={} before={} actual={} revision={}",
                        accepted?"APPLIED":"REJECTED",exact->actor,snapshot.selectedBone,exact->channel,N::TranslationValue(exact->milli),
                        (*before)[exact->channel],(*actual)[exact->channel],after.revision);
                    else spdlog::info("CINEMA_POSE numericTranslation={} readback=UNAVAILABLE",accepted?"APPLIED":"REJECTED");
                    Bump(after.status);
                }else{Bump("NUMERIC EDIT / TARGET CHANGED");}
            } else if(const auto request=Cinema::UI::PoseNumericPolicy::Decode(command.arg0)){
                auto& pose=Cinema::Control::ActorPoseRuntime::GetSingleton();
                const auto snapshot=pose.Snapshot();
                using T=Cinema::Control::ActorPoseTool;
                if(active_&&!externalScene_&&snapshot.editorOpen&&snapshot.actorFormId==request->actor&&
                    snapshot.revision==command.arg1&&!snapshot.motion.playing&&!snapshot.constraintArmed&&
                    !snapshot.selectedPinned&&!snapshot.selectedBone.empty()&&snapshot.selectedBone!="None"&&
                    (snapshot.tool==T::Rotate||(snapshot.tool==T::Scale&&request->channel==0))){
                    const bool accepted=pose.SetChannel(request->channel,static_cast<std::int32_t>(request->value));
                    spdlog::info("CINEMA_POSE numericCommit={} actor={:08X} channel={} permille={}",accepted?"APPLIED":"REJECTED",request->actor,request->channel,request->value);
                    Bump(pose.Snapshot().status);
                }else{Bump("NUMERIC EDIT / TARGET CHANGED");}
            }
            break;
        case K::ActorPoseConstraintToggle:
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().ToggleConstraintPick();
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseSetBaseMode:
            if (command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::ActorPoseBaseMode::SkyrimReference)) {
                auto& pose=Cinema::Control::ActorPoseRuntime::GetSingleton();
                const auto mode=static_cast<Cinema::Control::ActorPoseBaseMode>(command.arg0);
                if(mode==Cinema::Control::ActorPoseBaseMode::CurrentAnimation)(void)pose.EditCurrentAnimation();
                else (void)pose.SetBaseMode(mode);
                Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            }
            break;
        case K::ActorPoseHistoryBegin: {
            auto& pose = Cinema::Control::ActorPoseRuntime::GetSingleton();
            if (command.arg0 == 0U) {
                pose.BeginAuthoringTransaction();
            } else if (command.arg0 == 1U) {
                pose.RequestPoseWrite(command.arg1);
            } else if (command.arg0 == 2U && active_ && !externalScene_) {
                pose.SetEditorOpen(false);
                Cinema::Control::AnimationPlayerRuntime::GetSingleton().OpenPoseLoadBrowser();
            } else if(command.arg0==3U&&active_&&!externalScene_){
                const auto state=pose.Snapshot();
                const auto id=state.editorOpen?state.actorFormId:Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().actorFormId;
                if(id&&id==command.arg1)
                    Cinema::Control::GameplayAnimation::RequestCatalog(RE::TESForm::LookupByID<RE::Actor>(id));
            }
            if (command.arg0 != 0U) Bump(pose.Snapshot().status);
            break;
        }
        case K::ActorPoseHistoryCommit:
            Cinema::Control::ActorPoseRuntime::GetSingleton().CommitAuthoringTransaction("SLIDER");
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseUndo: {
            auto& pose=Cinema::Control::ActorPoseRuntime::GetSingleton();
            const bool applied=pose.Undo();
            const auto after=pose.Snapshot();
            const auto values=Cinema::UI::PoseNumericPolicy::ReadTranslation(after.actorFormId,after.revision);
            if(values&&after.tool==Cinema::Control::ActorPoseTool::Translate)
                spdlog::info("CINEMA_POSE numericHistory action=UNDO result={} actor={:08X} bone='{}' xyz={},{},{} revision={}",
                    applied?"APPLIED":"REJECTED",after.actorFormId,after.selectedBone,(*values)[0],(*values)[1],(*values)[2],after.revision);
            Bump(after.status);
            break;
        }
        case K::ActorPoseRedo: {
            auto& pose=Cinema::Control::ActorPoseRuntime::GetSingleton();
            const bool applied=pose.Redo();
            const auto after=pose.Snapshot();
            const auto values=Cinema::UI::PoseNumericPolicy::ReadTranslation(after.actorFormId,after.revision);
            if(values&&after.tool==Cinema::Control::ActorPoseTool::Translate)
                spdlog::info("CINEMA_POSE numericHistory action=REDO result={} actor={:08X} bone='{}' xyz={},{},{} revision={}",
                    applied?"APPLIED":"REJECTED",after.actorFormId,after.selectedBone,(*values)[0],(*values)[1],(*values)[2],after.revision);
            Bump(after.status);
            break;
        }
        case K::ActorPoseMirrorSelected:
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().ToggleMirrorMode();
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseCrossToggle:
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().ToggleCrossMode();
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseAnimatedObjectToggle:
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().ToggleAnimatedObjects();
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPosePinToggle:
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().TogglePinSelected();
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseIkToggle:
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().ToggleIkMode();
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPosePoleToggle:
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().TogglePoleSelected();
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseResetBone:
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().ResetSelected();
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseResetAll:
            Cinema::Control::ActorPoseRuntime::GetSingleton().ResetAll();
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseSelectCatalogIndex:
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().SelectCatalogIndex(
                static_cast<std::size_t>(command.arg0));
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorPoseGizmoDrag: {
            const auto handle = static_cast<Cinema::Control::ActorPoseGizmoHandle>(command.arg0 & 0xFFU);
            const auto phase = static_cast<Cinema::Control::ActorPoseGizmoPhase>((command.arg0 >> 8U) & 0xFFU);
            const auto xi = static_cast<std::uint32_t>(command.arg1 >> 32U);
            const auto yi = static_cast<std::uint32_t>(command.arg1 & 0xFFFFFFFFU);
            const float x = static_cast<float>(std::min<std::uint32_t>(xi, 1000000U)) / 1000000.0F;
            const float y = static_cast<float>(std::min<std::uint32_t>(yi, 1000000U)) / 1000000.0F;
            (void)Cinema::Control::ActorPoseRuntime::GetSingleton().GizmoDrag(handle, phase, x, y);
            Bump(Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot().status);
            break;
        }
        case K::ActorPoseWorldPointer: {
            if ((command.arg0&~0x7FFULL)==0 && (command.arg0&0xFFULL) <= static_cast<std::uint64_t>(Cinema::Control::ActorPosePointerPhase::Release)) {
                const auto phase = static_cast<Cinema::Control::ActorPosePointerPhase>(command.arg0&0xFFULL);
                const auto xPacked = static_cast<std::uint32_t>((command.arg1 >> 32ULL) & 0xFFFFFFFFULL);
                const auto yPacked = static_cast<std::uint32_t>(command.arg1 & 0xFFFFFFFFULL);
                auto& pose=Cinema::Control::ActorPoseRuntime::GetSingleton();
                const auto x=static_cast<float>(xPacked)/1000000.0F;
                const auto y=static_cast<float>(yPacked)/1000000.0F;
                if(command.arg0&0x100ULL)pose.PointerInput(phase,x,y,(command.arg0&0x200ULL)!=0,(command.arg0&0x400ULL)!=0);
                else pose.PointerInput(phase,x,y);
            }
            break;
        }
        case K::ActorFaceEditorToggle: {
            auto& face = Cinema::Control::FaceEditorRuntime::GetSingleton();
            auto& focus = Cinema::Focus::FocusResolver::GetSingleton();
            const bool opening = !face.EditorOpen();
            if(externalScene_ && opening){
                auto& lease=UiMovieVisibilityLease::Get();
                const bool ready=lease.ProviderNativeReady();
                spdlog::info("CINEMA_F1 editor=Face phase=preflight ready={}",ready);
                if(!ready){Bump("OSTIM UI COMPATIBILITY CONFIG REQUIRED");break;}
            }
            if (opening) {
                Cinema::Control::DialoguePlayerRuntime::GetSingleton().Stop("FACE_EDITOR_OPENED");
                Cinema::Control::DialoguePlayerRuntime::GetSingleton().SetEditorOpen(false);
                Cinema::Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
                Cinema::Control::AnimationPlayerRuntime::GetSingleton().SetEditorOpen(false);
                Cinema::Control::ActorPoseRuntime::GetSingleton().SetEditorOpen(false);
            }

            auto* faceActor = focus.ControlledActor();
            const bool providerSceneFallback = opening && !faceActor && externalScene_ &&
                focus.TargetKind() == Cinema::Focus::FocusTargetKind::SceneGroup;
            if (providerSceneFallback) faceActor = focus.PreferredSceneActor();
            if (opening && !faceActor) {
                Bump("SELECT SINGLE MUSE ACTOR");
                break;
            }
            if (providerSceneFallback && faceActor) {
                spdlog::info(
                    "M1_FACE_EDITOR providerSceneMuseFallback=ACQUIRED actor={:08X} name='{}' cameraTarget=SCENE_GROUP cameraFraming=PRESERVED",
                    faceActor->GetFormID(),
                    faceActor->GetDisplayFullName() ? faceActor->GetDisplayFullName() : "Actor");
            }
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            if(externalScene_&&opening){
                auto& visibility=UiMovieVisibilityLease::Get();
                
                visibility.SetProviderEditorPresentation(true,true);
            }
            face.SetEditorOpen(opening);
            if(externalScene_)spdlog::info("CINEMA_F1 editor=Face phase=runtime requested={} actual={}",opening,face.EditorOpen());
            if(externalScene_)RefreshUiVisibility();
            Bump(opening ? "FACE EDITOR OPEN" : "FACE EDITOR CLOSED");
            break;
        }
        case K::ActorFaceTabExpression:
            Cinema::Control::FaceEditorRuntime::GetSingleton().SetTab(Cinema::Control::ActorFaceEditorTab::Expression);
            Bump("FACE TAB EXPRESSION");
            break;
        case K::ActorFaceTabPhoneme:
            Cinema::Control::FaceEditorRuntime::GetSingleton().SetTab(Cinema::Control::ActorFaceEditorTab::Phoneme);
            Bump("FACE TAB PHONEME");
            break;
        case K::ActorFaceTabCustomMorph:
            Cinema::Control::FaceEditorRuntime::GetSingleton().SetTab(Cinema::Control::ActorFaceEditorTab::CustomMorph);
            Bump("FACE TAB CUSTOM MORPH");
            break;
        case K::ActorFacePagePrevious:
            Cinema::Control::FaceEditorRuntime::GetSingleton().PagePrevious(
                command.arg0 == 0U ? 2U : static_cast<std::uint32_t>(command.arg0));
            Bump(Cinema::Control::FaceEditorRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorFacePageNext:
            Cinema::Control::FaceEditorRuntime::GetSingleton().PageNext(
                command.arg0 == 0U ? 2U : static_cast<std::uint32_t>(command.arg0));
            Bump(Cinema::Control::FaceEditorRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorFaceSelectSlot:
            if (Cinema::Control::FaceEditorRuntime::GetSingleton().SelectSlot(static_cast<std::size_t>(command.arg0)))
                Bump(Cinema::Control::FaceEditorRuntime::GetSingleton().Snapshot().status);
            else
                Bump(Cinema::Control::FaceEditorRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorFaceSetValuePercent:
            if (Cinema::Control::FaceEditorRuntime::GetSingleton().SetValuePercent(static_cast<std::int32_t>(command.arg0)))
                Bump(Cinema::Control::FaceEditorRuntime::GetSingleton().Snapshot().status);
            else
                Bump(Cinema::Control::FaceEditorRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorFaceResetAll:
            Cinema::Control::FaceEditorRuntime::GetSingleton().ResetAll();
            Bump("FACE MIX RESET ALL");
            break;

        case K::ActorBehaviorToggle: case K::ActorBehaviorClose:
        case K::ActorBehaviorIdle: case K::ActorBehaviorStop: case K::ActorBehaviorRestoreAI:
        case K::ActorBehaviorGait: case K::ActorBehaviorDestinationKind: case K::ActorBehaviorDestinationSelect:
        case K::ActorBehaviorInteract: case K::ActorBehaviorAction: case K::ActorBehaviorDestinationScroll: case K::ActorBehaviorDestinationPick: case K::ActorBehaviorGo: case K::ActorBehaviorDestinationCreate: case K::ActorBehaviorAllowSneaking: {
            if(externalScene_&&command.kind!=K::ActorBehaviorClose)break;
            auto& behavior=Control::ActorBehaviorRuntime::GetSingleton();
            auto* ui=RE::UI::GetSingleton();
            behavior.Tick(active_&&uiVisible_&&pointerMode_&&!(ui&&ui->IsMenuOpen(RE::Console::MENU_NAME)));
            if(!active_)break;
            if(command.kind!=K::ActorBehaviorDestinationPick&&command.kind!=K::ActorBehaviorDestinationScroll&&
                (pairPickSlot_==-2||command.kind==K::ActorBehaviorToggle)){
                Input::InputRouter::GetSingleton().CancelWorldPick();
                pickArmed_=false;pairPickSlot_=-1;behavior.CancelDestinationPick();
            }
            if(command.kind==K::ActorBehaviorToggle) {
                const bool opening=!behavior.Snapshot().editorOpen;
                if(opening) {
                    Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
                    Control::GeneralWorldEditorRuntime::GetSingleton().SetEditorEnabled(false);
                    Control::ActorPoseRuntime::GetSingleton().SetEditorOpen(false);
                    Control::FaceEditorRuntime::GetSingleton().SetEditorOpen(false);
                    Control::AnimationPlayerRuntime::GetSingleton().SetEditorOpen(false);
                    Control::DialoguePlayerRuntime::GetSingleton().SetEditorOpen(false);
                    Control::EquipmentRuntime::GetSingleton().SetEditorOpen(false);
                    Control::BodyMorphRuntime::GetSingleton().SetEditorOpen(false);
                    auto& lighting=Control::WorldLightingRuntime::GetSingleton();
                    if(lighting.Snapshot().existingEditorEnabled)lighting.ToggleExistingEditor();
                }
                behavior.SetEditorOpen(opening);
            } else if(command.kind==K::ActorBehaviorClose)behavior.SetEditorOpen(false);
            else if(command.kind==K::ActorBehaviorIdle)behavior.Idle(command.arg0);
            else if(command.kind==K::ActorBehaviorStop)behavior.Stop(command.arg0);
            else if(command.kind==K::ActorBehaviorRestoreAI)behavior.RestoreAI(command.arg0);
            else if(command.kind==K::ActorBehaviorGait)behavior.Move(command.arg0,static_cast<std::uint32_t>(command.arg1));
            else if(command.kind==K::ActorBehaviorAllowSneaking)behavior.SetAllowSneaking(command.arg0,command.arg1!=0);
            else if(command.kind==K::ActorBehaviorAction)behavior.Action(command.arg0,static_cast<std::uint32_t>(command.arg1));
            else if(command.kind==K::ActorBehaviorDestinationKind)behavior.SetDestinationKind(command.arg0,static_cast<std::uint32_t>(command.arg1));
            else if(command.kind==K::ActorBehaviorDestinationSelect)behavior.SelectDestination(command.arg0,command.arg1);
            else if(command.kind==K::ActorBehaviorDestinationScroll)behavior.ScrollDestinations(command.arg0,command.arg1!=0);
            else if(command.kind==K::ActorBehaviorGo)behavior.Go(command.arg0);
            else if(command.kind==K::ActorBehaviorInteract)behavior.Interact(command.arg0);
            else if(command.kind==K::ActorBehaviorDestinationCreate)behavior.CreateDestination(command.arg0);
            else if(behavior.ArmDestinationPick(command.arg0)) {
                nearbyOpen_=false;nearbyChooserPurpose_=NearbyChooserPurpose::None;nearbyCount_=0;
                pairPickSlot_=-2;pickArmed_=true;Input::InputRouter::GetSingleton().ArmWorldPick();
            }
            ApplyControlState();Bump("ACTOR BEHAVIOR");break;
        }
        case K::ActorBodyMorphToggle: case K::ActorBodyMorphClose:
        case K::ActorBodyMorphRows: case K::ActorBodyMorphScroll:
        case K::ActorBodyMorphCategory: case K::ActorBodyMorphSearch:
        case K::ActorBodyMorphSelect: case K::ActorBodyMorphSlider:
        case K::ActorBodyMorphSliderEnd: case K::ActorBodyMorphLess:
        case K::ActorBodyMorphMore: case K::ActorBodyMorphReset:
        case K::ActorBodyMorphResetActor: case K::ActorBodyMorphRefresh: {
            auto& morph=Control::BodyMorphRuntime::GetSingleton();
            auto* ui=RE::UI::GetSingleton();
            morph.Tick(active_,externalScene_,uiVisible_ && pointerMode_ && !(ui && ui->IsMenuOpen(RE::Console::MENU_NAME)));
            if(!active_)break;
            if(externalScene_&&command.kind!=K::ActorBodyMorphClose){
                auto* muse=Cinema::Focus::FocusResolver::GetSingleton().ControlledActor();
                if(!providerAuthorityReady_||providerEndPending_||providerHostRecovering_||
                    !muse||!ProviderCaptureActor(muse->GetFormID())||
                    Cinema::Control::ActorPoseRuntime::GetSingleton().EditorOpen()){
                    Bump("SELECT A SCENE MUSE / CLOSE ANIMATION EDITOR");break;
                }
            }
            if(command.kind==K::ActorBodyMorphToggle) {
                const bool opening=!morph.EditorOpen();
                if(opening) {
                    Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
                    Control::GeneralWorldEditorRuntime::GetSingleton().SetEditorEnabled(false);
                    Control::FaceEditorRuntime::GetSingleton().SetEditorOpen(false);
                    Control::ActorPoseRuntime::GetSingleton().SetEditorOpen(false);
                    Control::AnimationPlayerRuntime::GetSingleton().SetEditorOpen(false);
                    Control::DialoguePlayerRuntime::GetSingleton().SetEditorOpen(false);
                    Control::EquipmentRuntime::GetSingleton().SetEditorOpen(false);
                    auto& lighting=Control::WorldLightingRuntime::GetSingleton();
                    if(lighting.Snapshot().existingEditorEnabled)lighting.ToggleExistingEditor();
                    Input::InputRouter::GetSingleton().CancelWorldPick();
                    pickArmed_=false;pairPickSlot_=-1;
                    nearbyOpen_=false;nearbyChooserPurpose_=NearbyChooserPurpose::None;nearbyCount_=0;
                }
                morph.SetEditorOpen(opening);
            } else if(command.kind==K::ActorBodyMorphClose)morph.SetEditorOpen(false);
            else if(command.kind==K::ActorBodyMorphRows)morph.SetRows(static_cast<std::uint32_t>(command.arg0),command.arg1);
            else if(command.kind==K::ActorBodyMorphScroll)morph.Scroll(command.arg0!=0,static_cast<std::uint32_t>(std::clamp(command.arg1,1ULL,16ULL)));
            else if(command.kind==K::ActorBodyMorphCategory)morph.CycleCategory();
            else if(command.kind==K::ActorBodyMorphSearch)morph.Search(command.arg0,command.arg1);
            else if(command.kind==K::ActorBodyMorphSelect)morph.Select(static_cast<std::uint32_t>(command.arg0),command.arg1);
            else if(command.kind==K::ActorBodyMorphSlider || command.kind==K::ActorBodyMorphSliderEnd)morph.Slider(command.arg0,command.arg1,command.kind==K::ActorBodyMorphSliderEnd);
            else if(command.kind==K::ActorBodyMorphLess || command.kind==K::ActorBodyMorphMore)morph.Step(command.kind==K::ActorBodyMorphMore,static_cast<std::uint32_t>(command.arg0),command.arg1);
            else if(command.kind==K::ActorBodyMorphReset || command.kind==K::ActorBodyMorphResetActor)morph.Reset(command.kind==K::ActorBodyMorphResetActor,static_cast<std::uint32_t>(command.arg0),command.arg1);
            else if(command.kind==K::ActorBodyMorphRefresh)morph.Refresh();
            Bump("BODY MORPH");break;
        }
        case K::ActorEquipmentToggle: case K::ActorEquipmentClose:
        case K::ActorEquipmentToggleAdd: case K::ActorEquipmentScroll:
        case K::ActorEquipmentRows: case K::ActorEquipmentSource:
        case K::ActorEquipmentCategory: case K::ActorEquipmentSearch:
        case K::ActorEquipmentSelect: case K::ActorEquipmentToggleItem:
        case K::ActorEquipmentAddItem: case K::ActorEquipmentQuantity:
        case K::ActorEquipmentRefresh: {
            auto& equipment = Cinema::Control::EquipmentRuntime::GetSingleton();
            auto* ui = RE::UI::GetSingleton();
            equipment.Tick(active_, externalScene_, uiVisible_ && pointerMode_ && !(ui && ui->IsMenuOpen(RE::Console::MENU_NAME)));
            if(!active_)break;
            if(externalScene_&&command.kind!=K::ActorEquipmentClose){
                auto* muse=Cinema::Focus::FocusResolver::GetSingleton().ControlledActor();
                if(!providerAuthorityReady_||providerEndPending_||providerHostRecovering_||
                    !muse||!ProviderCaptureActor(muse->GetFormID())||
                    Cinema::Control::ActorPoseRuntime::GetSingleton().EditorOpen()){
                    Bump("SELECT A SCENE MUSE / CLOSE ANIMATION EDITOR");break;
                }
            }
            if (command.kind == K::ActorEquipmentToggle) {
                const bool opening = !equipment.EditorOpen();
                if (opening) {
                    Cinema::Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
                    Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().SetEditorEnabled(false);
                    Cinema::Control::FaceEditorRuntime::GetSingleton().SetEditorOpen(false);
                    Cinema::Control::ActorPoseRuntime::GetSingleton().SetEditorOpen(false);
                    Cinema::Control::AnimationPlayerRuntime::GetSingleton().SetEditorOpen(false);
                    Cinema::Control::DialoguePlayerRuntime::GetSingleton().SetEditorOpen(false);
                    auto& lighting = Cinema::Control::WorldLightingRuntime::GetSingleton();
                    if (lighting.Snapshot().existingEditorEnabled) lighting.ToggleExistingEditor();
                    Cinema::Input::InputRouter::GetSingleton().CancelWorldPick();
                    pickArmed_ = false; pairPickSlot_ = -1;
                    nearbyOpen_ = false; nearbyChooserPurpose_ = NearbyChooserPurpose::None; nearbyCount_ = 0;
                }
                equipment.SetEditorOpen(opening);
            } else if (command.kind == K::ActorEquipmentClose) equipment.SetEditorOpen(false);
            else if (command.kind == K::ActorEquipmentToggleAdd) equipment.ToggleAdd(command.arg1);
            else if (command.kind == K::ActorEquipmentScroll) equipment.Scroll(command.arg0 != 0, static_cast<std::uint32_t>(std::clamp(command.arg1,1ULL,16ULL)));
            else if (command.kind == K::ActorEquipmentRows) equipment.SetRows(static_cast<std::uint32_t>(command.arg0),command.arg1);
            else if (command.kind == K::ActorEquipmentSource) equipment.CycleSource(command.arg0 != 0);
            else if (command.kind == K::ActorEquipmentCategory) equipment.CycleCategory();
            else if (command.kind == K::ActorEquipmentSearch) equipment.Search(command.arg0,command.arg1);
            else if (command.kind == K::ActorEquipmentSelect) equipment.SelectLibraryItem(static_cast<std::uint32_t>(command.arg0),command.arg1);
            else if (command.kind == K::ActorEquipmentToggleItem) equipment.ToggleItem(command.arg0,command.arg1);
            else if (command.kind == K::ActorEquipmentAddItem) equipment.AddItem(static_cast<std::uint32_t>(command.arg0),command.arg1);
            else if (command.kind == K::ActorEquipmentQuantity) equipment.Quantity(command.arg0 != 0);
            else if (command.kind == K::ActorEquipmentRefresh) equipment.Refresh();
            Bump("EQUIPMENT");
            break;
        }
        case K::ActorDialogueToggle:
        case K::ActorDialogueClose:
        case K::ActorDialogueSelect:
        case K::ActorDialoguePlay:
        case K::ActorDialogueStop:
        case K::ActorDialogueScroll:
        case K::ActorDialogueCycleSource:
        case K::ActorDialogueRefresh:
        case K::ActorDialogueSetMode:
        case K::ActorDialoguePlayText:
        case K::ActorDialogueToggleVoicePicker:
        case K::ActorDialogueSelectVoice:
        case K::ActorDialogueSetViewportRows: {
            auto& dialogue = Cinema::Control::DialoguePlayerRuntime::GetSingleton();
            dialogue.Tick(active_, externalScene_, Cinema::Control::WorldTimeLeaseManager::GetSingleton().Paused());
            if(!active_)break;
            if(externalScene_&&command.kind!=K::ActorDialogueClose){
                auto* muse=Cinema::Focus::FocusResolver::GetSingleton().ControlledActor();
                if(!providerAuthorityReady_||providerEndPending_||providerHostRecovering_||
                    !muse||!ProviderCaptureActor(muse->GetFormID())||
                    Cinema::Control::ActorPoseRuntime::GetSingleton().EditorOpen()){
                    Bump("SELECT A SCENE MUSE / CLOSE ANIMATION EDITOR");break;
                }
            }
            if (command.kind == K::ActorDialogueToggle) {
                const bool opening = !dialogue.EditorOpen();
                if (opening) {
                    Cinema::Control::FaceEditorRuntime::GetSingleton().SetEditorOpen(false);
                    Cinema::Control::AnimationPlayerRuntime::GetSingleton().SetEditorOpen(false);
                    Cinema::Control::ActorPoseRuntime::GetSingleton().SetEditorOpen(false);
                    Cinema::Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
                    Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().SetEditorEnabled(false);
                    nearbyOpen_ = false; nearbyChooserPurpose_ = NearbyChooserPurpose::None; nearbyCount_ = 0;
                }
                dialogue.SetEditorOpen(opening);
            } else if (command.kind == K::ActorDialogueClose) dialogue.SetEditorOpen(false);
            else if (command.kind == K::ActorDialogueSelect) (void)dialogue.Select(command.arg0, command.arg1);
            else if (command.kind == K::ActorDialoguePlay) (void)dialogue.PlayLibraryLine(command.arg0, command.arg1);
            else if (command.kind == K::ActorDialogueStop) dialogue.Stop();
            else if (command.kind == K::ActorDialogueScroll) dialogue.Scroll(command.arg0 != 0,
                static_cast<std::uint32_t>(std::clamp<std::uint64_t>(command.arg1, 1ULL, Cinema::Control::DialoguePlayerSnapshot::kRows)));
            else if (command.kind == K::ActorDialogueSetViewportRows) dialogue.SetViewportRows(
                static_cast<std::uint32_t>(std::min<std::uint64_t>(command.arg0, Cinema::Control::DialoguePlayerSnapshot::kRows)), command.arg1);
            else if (command.kind == K::ActorDialogueCycleSource) dialogue.CycleSource(command.arg0 != 0);
            else if (command.kind == K::ActorDialogueRefresh) dialogue.Refresh();
            else if (command.kind == K::ActorDialogueSetMode) dialogue.SetMode(command.arg0, command.arg1);
            else if (command.kind == K::ActorDialoguePlayText) (void)dialogue.PlayText(command.arg0, command.arg1);
            else if (command.kind == K::ActorDialogueToggleVoicePicker) dialogue.ToggleVoicePicker(command.arg1);
            else if (command.kind == K::ActorDialogueSelectVoice) dialogue.SelectVoice(command.arg0, command.arg1);
            Bump("DIALOGUE PLAYER");
            break;
        }
        case K::ActorAnimationPlayerToggle: {
            auto& animation = Cinema::Control::AnimationPlayerRuntime::GetSingleton();
            const bool opening = !animation.EditorOpen();
            if (opening && !Cinema::Focus::FocusResolver::GetSingleton().ControlledActor()) {
                Bump("SELECT SINGLE MUSE ACTOR");
                break;
            }
            if (opening) {
                Cinema::Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
                Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().SetEditorEnabled(false);
                Cinema::Control::FaceEditorRuntime::GetSingleton().SetEditorOpen(false);
                Cinema::Control::ActorPoseRuntime::GetSingleton().SetEditorOpen(false);
            }
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            animation.SetEditorOpen(opening);
            Bump(animation.Snapshot().status);
            break;
        }
        case K::ActorAnimationPagePrevious: {
            const auto rows = static_cast<std::uint32_t>(command.arg0 == 0 ? 1 : std::min<std::uint64_t>(command.arg0, 12));
            Cinema::Control::AnimationPlayerRuntime::GetSingleton().PagePrevious(rows);
            Bump(Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().status);
            break;
        }
        case K::ActorAnimationPageNext: {
            const auto rows = static_cast<std::uint32_t>(command.arg0 == 0 ? 1 : std::min<std::uint64_t>(command.arg0, 12));
            Cinema::Control::AnimationPlayerRuntime::GetSingleton().PageNext(rows);
            Bump(Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().status);
            break;
        }
        case K::ActorAnimationSelectSlot: {
            auto& animation=Cinema::Control::AnimationPlayerRuntime::GetSingleton();
            if((command.arg1&0xffffffff00000000ULL)==Cinema::Control::kNativeLibraryRevealTag){
                if(active_&&!externalScene_&&!Cinema::Control::ActorPoseRuntime::GetSingleton().EditorOpen()){
                    if(!animation.RevealNativeLibrary(static_cast<std::uint32_t>(command.arg0>>32),
                        static_cast<std::uint32_t>(command.arg0),static_cast<std::uint32_t>(command.arg1))){
                        Bump("Close or stop the current preview before revealing a Library row");break;
                    }
                }else break;
            }else if((command.arg1&0xffffffff00000000ULL)==Cinema::Control::kNativeLibraryPlayTag||
                     (command.arg1&0xffffffff00000000ULL)==Cinema::Control::kNativeLibraryEditTag){
                if(!active_||externalScene_||Cinema::Control::ActorPoseRuntime::GetSingleton().EditorOpen())break;
                const auto actor=static_cast<std::uint32_t>(command.arg1);
                const bool edit=(command.arg1&0xffffffff00000000ULL)==Cinema::Control::kNativeLibraryEditTag;
                if(!animation.ConsumeUnifiedNativeAction(command.arg0,actor,edit)){
                    Bump("Library action rejected / verify exact selection and playback owner");break;
                }
            }else (void)animation.SelectSlot(static_cast<std::size_t>(command.arg0));
            Bump(animation.Snapshot().status);
            break;
        }
        case K::ActorAnimationPlay: {
            auto& animation = Cinema::Control::AnimationPlayerRuntime::GetSingleton();
            if (command.arg0 == 1U && !externalScene_) (void)animation.EditCurrentPose();
            else if (command.arg0 == 2U) animation.ClosePoseLoadBrowser();
            else (void)animation.PlaySelected();
            Bump(animation.Snapshot().status);
            break;
        }
        case K::ActorAnimationPause:
            (void)Cinema::Control::AnimationPlayerRuntime::GetSingleton().Pause();
            Bump(Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorAnimationResume:
            (void)Cinema::Control::AnimationPlayerRuntime::GetSingleton().Resume();
            Bump(Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorAnimationStop: {
            auto& anim=Cinema::Control::AnimationPlayerRuntime::GetSingleton();
            auto& pose=Cinema::Control::ActorPoseRuntime::GetSingleton();
            constexpr std::uint64_t unifiedStop=0x434C535400000000ULL;
            if((command.arg0&0xffffffff00000000ULL)==unifiedStop){
                const auto actor=static_cast<std::uint32_t>(command.arg0);
                if(externalScene_)break;
                if(command.arg1){
                    if(pose.EditorOpen()&&pose.BoundActorFormId()==actor&&pose.GameplayNativeSession()==command.arg1){
                        Cinema::Control::GameplayAnimation::Cancel(false);
                        if(pose.OwnsUnifiedPreview(actor,command.arg1))
                            (void)pose.StopUnifiedPreview(actor,command.arg1);
                        Bump(pose.Snapshot().status);
                    }
                }else if(!pose.EditorOpen()&&anim.Snapshot().actorFormId==actor){
                    Cinema::Control::GameplayAnimation::Cancel(false);
                    const auto s=pose.GameplayNativeSession();
                    if(pose.OwnsUnifiedPreview(actor,s)){(void)pose.StopUnifiedPreview(actor,s);Bump(pose.Snapshot().status);}
                    else {anim.Stop();Bump(anim.Snapshot().status);}
                }
            }else{anim.Stop();Bump(anim.Snapshot().status);}
            break;
        }
        case K::ActorAnimationBack:
            Cinema::Control::AnimationPlayerRuntime::GetSingleton().BackToPacks();
            Bump(Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorAnimationSetFilter: {
            const auto raw = static_cast<std::uint8_t>(std::min<std::uint64_t>(command.arg0, 2));
            Cinema::Control::AnimationPlayerRuntime::GetSingleton().SetFilter(
                static_cast<Cinema::Control::AnimationBrowserFilter>(raw));
            Bump(Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().status);
            break;
        }
        case K::ActorAnimationPairA1Player:
            Cinema::Input::InputRouter::GetSingleton().CancelWorldPick();
            pickArmed_ = false;
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            pairPickSlot_ = -1;
            (void)Cinema::Control::AnimationPlayerRuntime::GetSingleton().SetPairActorPlayer(0);
            Bump(Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorAnimationPairA2Player:
            Cinema::Input::InputRouter::GetSingleton().CancelWorldPick();
            pickArmed_ = false;
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            pairPickSlot_ = -1;
            (void)Cinema::Control::AnimationPlayerRuntime::GetSingleton().SetPairActorPlayer(1);
            Bump(Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().status);
            break;
        case K::ActorAnimationPairA1Nearby:
        case K::ActorAnimationPairA2Nearby: {
            Cinema::Input::InputRouter::GetSingleton().CancelWorldPick();
            pickArmed_ = false;
            const auto slot = static_cast<std::uint8_t>(command.kind == K::ActorAnimationPairA1Nearby ? 0 : 1);
            const auto snapshot = Cinema::Focus::FocusResolver::GetSingleton().NearbyActors();
            nearbyCount_ = 0;
            nearbyFormIds_.fill(0);
            nearbyNames_.fill(std::string{});
            nearbyDistances_.fill(0.0F);
            for (std::size_t src = 0; src < snapshot.count && src < snapshot.formIds.size() && nearbyCount_ < nearbyFormIds_.size(); ++src) {
                const auto dst = static_cast<std::size_t>(nearbyCount_++);
                nearbyFormIds_[dst] = snapshot.formIds[src];
                nearbyNames_[dst] = snapshot.labels[src];
                nearbyDistances_[dst] = snapshot.distances[src];
            }
            nearbyChooserPurpose_ = nearbyCount_ > 0 ? (slot == 0 ? NearbyChooserPurpose::PairA1 : NearbyChooserPurpose::PairA2) : NearbyChooserPurpose::None;
            nearbyOpen_ = nearbyChooserPurpose_ != NearbyChooserPurpose::None;
            pairPickSlot_ = -1;
            Bump(nearbyOpen_ ? (slot == 0 ? "SELECT PAIR A1" : "SELECT PAIR A2") : "NO NEARBY ACTOR");
            break;
        }
        case K::ActorAnimationPairA1Pick:
        case K::ActorAnimationPairA2Pick:
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            pairPickSlot_ = command.kind == K::ActorAnimationPairA1Pick ? 0 : 1;
            pickArmed_ = true;
            Cinema::Input::InputRouter::GetSingleton().ArmWorldPick();
            Bump(pairPickSlot_ == 0 ? "PICK PAIR A1: CLICK WORLD" : "PICK PAIR A2: CLICK WORLD");
            break;
        case K::ActorAnimationPairSwap:
            Cinema::Input::InputRouter::GetSingleton().CancelWorldPick();
            pickArmed_ = false;
            nearbyOpen_ = false;
            nearbyChooserPurpose_ = NearbyChooserPurpose::None;
            nearbyCount_ = 0;
            pairPickSlot_ = -1;
            (void)Cinema::Control::AnimationPlayerRuntime::GetSingleton().SwapPairActors();
            Bump(Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot().status);
            break;
        case K::CycleGameplayControls:
            // Gameplay replay is a standalone Cinema foundation feature. Keep
            // provider scenes isolated: OStim owns actor locomotion/lifecycle and
            // must not inherit standalone Movement/Combat replay semantics.
            if (active_ && !externalScene_) {
                (void)controlState_.Advance();
                ApplyControlState();
                ReconcileMovementCameraHost(context);
                const auto state = controlState_.Snapshot();
                spdlog::info("M1_PLAYER_CONTROL movement={} combat={} external=0 playerPovControlOverride=0 cameraMode={}",
                    state.movementLocked ? "LOCK" : "UNLOCK",
                    state.combatLocked ? "LOCK" : "UNLOCK",
                    CameraModeName(requestedMode_));
            } else if (active_ && externalScene_) {
                Bump("PROVIDER CONTROLS LOCKED");
                spdlog::info("M1_PLAYER_CONTROL providerGuard=LOCKED movement=LOCK combat=LOCK external=1");
            }
            break;
        case K::TogglePointerCamera:
            if(btsEditorPointerLease_){
                spdlog::info("M1_BTS_POINTER action=TOGGLE_DEFERRED reason=EDITOR_HAS_POINTER session={}",btsEditorSession_);
            } else {
                SetPointerMode(!pointerMode_);
            }
            break;
        case K::ToggleUiVisibility:
            // QSI18: the familiar U "Hide UI" key now performs a REAL clean
            // screenshot: Cinema, Skyrim HUD, and supported mod widgets.
            // Legacy F11 Clean View remains a second alias.
            SetCleanView(!cleanView_);
            break;
        case K::ToggleVanillaUiVisibility:
            SetVanillaUiVisible(!vanillaUiVisible_);
            break;
        case K::ToggleModsUiVisibility:
            SetModsUiVisible(!modsUiVisible_);
            break;
        case K::ToggleCleanView:
            SetCleanView(!cleanView_);
            break;
        case K::ToggleAutoOrbit:
            if (active_) {
                const bool enable = autoMotion_.orbitX.direction == Cinema::Camera::AutoMotionDirection::Off;
                autoMotion_.orbitX.direction = enable ? Cinema::Camera::AutoMotionDirection::Positive : Cinema::Camera::AutoMotionDirection::Off;
                autoMotion_.orbitX.limiter = Cinema::Camera::AutoMotionLimiter::Off;
                ++autoMotion_.orbitX.commandRevision;
                Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetAutoMotion(autoMotion_);
                Bump(enable ? "AUTO MOTION / ORBIT X RIGHT" : "AUTO MOTION / ORBIT X OFF");
            }
            break;
        case K::SetAutoOrbitSpeedMilli:
            Cinema::Settings::SettingsStore::GetSingleton().SetAutoOrbitSpeed(static_cast<float>(command.arg0) / 1000.0F);
            Bump("AUTO ORBIT SPEED");
            break;
        case K::SetAutoRotationSpeedMilli:
            Cinema::Settings::SettingsStore::GetSingleton().SetAutoRotationSpeed(static_cast<float>(command.arg0) / 1000.0F);
            Bump("AUTO ROTATION SPEED");
            break;
        case K::SetAutoPanSpeedMilli:
            Cinema::Settings::SettingsStore::GetSingleton().SetAutoPanSpeed(static_cast<float>(command.arg0) / 1000.0F);
            Bump("AUTO PAN SPEED");
            break;
        case K::SetAutoRollSpeedMilli:
            Cinema::Settings::SettingsStore::GetSingleton().SetAutoRollSpeed(static_cast<float>(command.arg0) / 1000.0F);
            Bump("AUTO ROLL SPEED");
            break;
        case K::SetAutoZoomSpeedMilli:
            Cinema::Settings::SettingsStore::GetSingleton().SetAutoZoomSpeed(static_cast<float>(command.arg0) / 1000.0F);
            Bump("AUTO ZOOM SPEED");
            break;
        case K::SetAutoFovSpeedMilli:
            Cinema::Settings::SettingsStore::GetSingleton().SetAutoFovSpeed(static_cast<float>(command.arg0) / 1000.0F);
            Bump("AUTO FOV SPEED");
            break;
        case K::SetAutoMoveSpeedMilli:
            Cinema::Settings::SettingsStore::GetSingleton().SetAutoMoveSpeed(static_cast<float>(command.arg0) / 1000.0F);
            Bump("AUTO MOVE SPEED");
            break;
        case K::ToggleAutoRefocus:
            if (active_) {
                autoMotion_.refocus.enabled = !autoMotion_.refocus.enabled;
                Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetAutoMotion(autoMotion_);
                spdlog::info(
                    "M1_AUTOMOTION action=REFOCUS enabled={} soft={:.2f} hard={:.2f} delay={:.2f} release={:.2f} smooth={:.2f} visibility={} visSample={:.2f} visDelay={:.2f} visHard={:.2f} visSmooth={:.2f} visRelease={:.2f} aperture={:.1f}",
                    autoMotion_.refocus.enabled ? 1 : 0,
                    autoMotion_.refocus.softFrameThreshold,
                    autoMotion_.refocus.hardFrameThreshold,
                    autoMotion_.refocus.delaySeconds,
                    autoMotion_.refocus.releaseFrameThreshold,
                    autoMotion_.refocus.smoothTimeSeconds,
                    autoMotion_.refocus.visibilityEnabled ? 1 : 0,
                    autoMotion_.refocus.visibilitySampleSeconds,
                    autoMotion_.refocus.occlusionDelaySeconds,
                    autoMotion_.refocus.hardOcclusionDelaySeconds,
                    autoMotion_.refocus.visibilitySmoothTimeSeconds,
                    autoMotion_.refocus.visibilityReleaseHoldSeconds,
                    autoMotion_.refocus.visibilityApertureRadius);
                Bump(autoMotion_.refocus.enabled ? "AUTO RE-FOCUS ON" : "AUTO RE-FOCUS OFF");
            }
            break;
        case K::OpenAutoMotion:
            // Compatibility-only presentation hint. Camera host remains unchanged.
            autoMotionOpen_ = true;
            settingsOpen_ = false;
            Bump("AUTO WORKSPACE");
            spdlog::info("M1_AUTOMOTION workspace=OPEN cameraHost={} hostMutation=0 configured={}",
                CameraModeName(requestedMode_), AnyAutoMotionConfigured(autoMotion_) ? 1 : 0);
            break;
        case K::SetAutoMotionDirection:
            if (active_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Camera::AutoMotionAxis::RotationY) && command.arg1 <= 2) {
                const auto encoded = static_cast<std::uint32_t>(command.arg1);
                const auto direction = encoded == 0 ? Cinema::Camera::AutoMotionDirection::Off :
                    (encoded == 1 ? Cinema::Camera::AutoMotionDirection::Negative : Cinema::Camera::AutoMotionDirection::Positive);
                SetAutoMotionDirection(static_cast<Cinema::Camera::AutoMotionAxis>(command.arg0), direction);
                Bump("AUTO MOTION DIRECTION");
            }
            break;
        case K::CycleAutoMotionLimiter:
            if (command.arg0 <= static_cast<std::uint64_t>(Cinema::Camera::AutoMotionAxis::RotationY)) {
                CycleAutoMotionLimiter(static_cast<Cinema::Camera::AutoMotionAxis>(command.arg0));
                Bump("AUTO MOTION LIMITER");
            }
            break;
        case K::CycleAutoMotionBoundary:
            if (command.arg0 <= static_cast<std::uint64_t>(Cinema::Camera::AutoMotionAxis::RotationY)) {
                CycleAutoMotionBoundary(static_cast<Cinema::Camera::AutoMotionAxis>(command.arg0));
                const auto axis = static_cast<Cinema::Camera::AutoMotionAxis>(command.arg0);
                Bump(axis == Cinema::Camera::AutoMotionAxis::Roll ? "AUTO ROLL BOUNDARY: NUMERIC ONLY" :
                    (axis == Cinema::Camera::AutoMotionAxis::Fov ? "AUTO FOV BOUNDARY: TIMER ONLY" : "AUTO MOTION BOUNDARY"));
            }
            break;
        case K::AdjustAutoMotionRange:
            if (command.arg0 <= static_cast<std::uint64_t>(Cinema::Camera::AutoMotionAxis::RotationY)) {
                AdjustAutoMotionRange(static_cast<Cinema::Camera::AutoMotionAxis>(command.arg0), command.arg1 != 0);
                Bump("AUTO MOTION RANGE");
            }
            break;
        case K::ToggleCameraCollision:
            if (active_) {
                auto& store = Cinema::Settings::SettingsStore::GetSingleton();
                const auto enabled = !store.Snapshot().camera.cameraCollisionEnabled;
                store.SetCameraCollisionEnabled(enabled);
                Bump(enabled ? "CAMERA COLLISION ON" : "CAMERA COLLISION OFF");
                spdlog::info("M1_CAMERA_COLLISION setting={}", enabled ? "ON" : "OFF");
            }
            break;
        case K::TogglePitchCorrection:
            if (active_) {
                auto& store = Cinema::Settings::SettingsStore::GetSingleton();
                const bool enabled = !store.PitchCorrectionEnabled();
                store.SetPitchCorrectionEnabled(enabled);
                Bump(enabled ? "PITCH CORRECTION ON" : "PITCH CORRECTION OFF");
                spdlog::info(
                    "M1_PITCH_CORRECTION setting={} scope=AUTO_ORBIT_Y stateLayout=ISOLATED",
                    enabled ? "ON" : "OFF");
            }
            break;
        case K::ToggleSlowMotion:
            if (active_) { slowMotion_ = !slowMotion_; (void)Cinema::Control::WorldTimeLeaseManager::GetSingleton().SetEnabled(slowMotion_); Bump(slowMotion_ ? "SLOW MOTION ON" : "SLOW MOTION OFF"); }
            break;
        case K::SetSlowMotionPercent:
            Cinema::Settings::SettingsStore::GetSingleton().SetSlowMotionPercent(static_cast<std::int32_t>(command.arg0));
            (void)Cinema::Control::WorldTimeLeaseManager::GetSingleton().SetPercent(static_cast<std::int32_t>(command.arg0));
            Bump("SLOW MOTION SPEED");
            break;
        case K::PreviewSlowMotionPercent:
            if (active_) {
                (void)Cinema::Control::WorldTimeLeaseManager::GetSingleton().SetPercent(static_cast<std::int32_t>(command.arg0));
            }
            break;
        case K::ToggleWorldPause:
            if (active_) {
                auto& time = Cinema::Control::WorldTimeLeaseManager::GetSingleton();
                const bool paused = !time.Paused();
                if (time.SetPaused(paused)) {
                    Bump(paused ? "WORLD PAUSED" : "WORLD RESUMED");
                    Cinema::Public::PublicApiService::GetSingleton().PublishProviderEvent(
                        CinemaAPI::V1::EventType::WorldPauseChanged,
                        context.runtime.Snapshot().identity.sessionId,
                        paused ? 1 : 0);
                }
            }
            break;
        // Old step and cycle IDs are reserved; restore remains functional.
        case K::WorldEnvironmentStepHour:
        case K::WorldEnvironmentCycleWeather:
        case K::WorldEnvironmentApplyWeather:
            break;
        case K::WorldEnvironmentResetHour:
            if(active_)Cinema::Control::WorldEnvironmentRuntime::GetSingleton().ResetHour();
            break;
        case K::WorldEnvironmentResetWeather:
            if(active_)Cinema::Control::WorldEnvironmentRuntime::GetSingleton().ResetWeather();
            break;
        case K::WorldEnvironmentSetHourMinute:
            if(active_)Cinema::Control::WorldEnvironmentRuntime::GetSingleton().SetHourMinute(static_cast<std::uint32_t>(command.arg0));
            break;
        case K::WorldEnvironmentBrowsePlugins:
            if(active_)Cinema::Control::WorldEnvironmentRuntime::GetSingleton().BrowsePlugins();
            break;
        case K::WorldEnvironmentBrowseScroll:
            if(active_)Cinema::Control::WorldEnvironmentRuntime::GetSingleton().BrowseScroll(command.arg0!=0,static_cast<std::uint32_t>(command.arg1));
            break;
        case K::WorldEnvironmentBrowseSelect:
            if(active_){
                auto& environment=Control::WorldEnvironmentRuntime::GetSingleton();
                if(command.arg1&(1ULL<<63))environment.SelectLibraryRecord(static_cast<std::uint32_t>(command.arg0),command.arg1&~(1ULL<<63));
                else environment.BrowseSelect(static_cast<std::uint32_t>(command.arg0),command.arg1);
            }
            break;
        case K::WorldFxToggleDof:
            if(active_)Control::WorldFxRuntime::GetSingleton().ToggleDof();break;
        case K::WorldFxResetDof:
            if(active_)Control::WorldFxRuntime::GetSingleton().ResetDof();break;
        case K::WorldFxSetBlur:
            if(active_)Control::WorldFxRuntime::GetSingleton().SetBlur(static_cast<std::uint32_t>(command.arg0));break;
        case K::WorldFxSetRange:
            if(active_)Control::WorldFxRuntime::GetSingleton().SetRange(static_cast<std::uint32_t>(command.arg0));break;
        case K::WorldFxSetManual:
            if(active_)Control::WorldFxRuntime::GetSingleton().SetManualDistance(static_cast<std::uint32_t>(command.arg0));break;
        case K::WorldFxSetFocusTarget:
            if(active_ && command.arg0<=static_cast<std::uint64_t>(Control::WorldFxFocusTarget::WorldObject))
                Control::WorldFxRuntime::GetSingleton().SelectFocusTarget(static_cast<Control::WorldFxFocusTarget>(command.arg0));break;
        case K::WorldFxOpenActors:
            if(active_)Control::WorldFxRuntime::GetSingleton().OpenNearbyActorPicker();break;
        case K::WorldFxSelectActor:
            if(active_)Control::WorldFxRuntime::GetSingleton().SelectNearbyActor(
                static_cast<std::uint32_t>(command.arg0),command.arg1);break;
        case K::WorldFxBrowseSources:
            if(active_)Control::WorldFxRuntime::GetSingleton().BrowseSources();break;
        case K::WorldFxBrowseScroll:
            if(active_)Control::WorldFxRuntime::GetSingleton().BrowseScroll(command.arg0!=0,
                static_cast<std::uint32_t>(command.arg1));break;
        case K::WorldFxBrowseSelect:
            if(active_){
                auto& fx=Control::WorldFxRuntime::GetSingleton();
                if(command.arg1&(1ULL<<63))fx.SelectLibraryRecord(static_cast<std::uint32_t>(command.arg0),command.arg1&~(1ULL<<63));
                else fx.BrowseSelect(static_cast<std::uint32_t>(command.arg0),command.arg1);
            }break;
        case K::WorldFxSetImadStrength:
            if(active_)Control::WorldFxRuntime::GetSingleton().SetModifierStrength(
                static_cast<std::uint32_t>(command.arg0));break;
        case K::WorldFxResetImageSpace:
            if(active_)Control::WorldFxRuntime::GetSingleton().ResetImageSpace();break;
        case K::QuickSceneSave:
            if(active_&&!externalScene_)(void)SaveQuickScene();
            break;
        case K::QuickSceneLoad:
            if(active_&&!externalScene_)(void)LoadQuickScene(context);
            break;
        case K::AudioSetCategory:
            if (active_ && command.arg0 < static_cast<std::uint64_t>(Cinema::Control::WorldAudioCategory::Count)) {
                Cinema::Control::WorldAudioRuntime::GetSingleton().SetCategory(
                    static_cast<Cinema::Control::WorldAudioCategory>(command.arg0));
                Bump("WORLD AUDIO CATEGORY");
            }
            break;
        case K::AudioCycleSource:
            if (active_) {
                Cinema::Control::WorldAudioRuntime::GetSingleton().CycleSource(command.arg0 != 0);
                Bump("WORLD AUDIO SOURCE");
            }
            break;
        case K::AudioScroll:
            if (active_) Cinema::Control::WorldAudioRuntime::GetSingleton().Scroll(
                command.arg0 != 0, command.arg1 == 0 ? 1U : static_cast<std::uint32_t>(command.arg1));
            break;
        case K::AudioSelectSlot:
            if (active_) {
                auto& audio=Control::WorldAudioRuntime::GetSingleton();
                if(command.arg1&(1ULL<<63))audio.SelectLibraryRecord(static_cast<std::uint32_t>(command.arg0),command.arg1&~(1ULL<<63));
                else audio.SelectVisibleSlot(static_cast<std::uint32_t>(command.arg0));
            }
            break;
        case K::AudioPreview:
            if (active_) Cinema::Control::WorldAudioRuntime::GetSingleton().PreviewSelected();
            break;
        case K::AudioActivate:
            if (active_) Cinema::Control::WorldAudioRuntime::GetSingleton().ActivateSelected();
            break;
        case K::AudioStopCategory:
            if (active_) Cinema::Control::WorldAudioRuntime::GetSingleton().StopCurrentCategory();
            break;
        case K::AudioTogglePause:
            if (active_) Cinema::Control::WorldAudioRuntime::GetSingleton().ToggleManualPause();
            break;
        case K::AudioMasterVolume:
            if (active_) Cinema::Control::WorldAudioRuntime::GetSingleton().AdjustMasterVolume(command.arg0 != 0);
            break;
        case K::AudioStopPreview:
            if (active_) Cinema::Control::WorldAudioRuntime::GetSingleton().StopPreviewOnly();
            break;
        case K::AudioToggleNativeMusic:
            if (active_) Cinema::Control::WorldAudioRuntime::GetSingleton().ToggleNativeMusic();
            break;
        case K::LightingToggleCameraLight:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().ToggleCameraLight();
                Bump("WORLD LIGHTING CAMERA LIGHT");
            }
            break;
        case K::LightingSetCameraParameter:
            if (active_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::CameraLightParameter::Blue)) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().SetCameraLightParameter(
                    static_cast<Cinema::Control::CameraLightParameter>(command.arg0),
                    static_cast<std::int32_t>(command.arg1));
                Bump("WORLD LIGHTING CAMERA LIGHT PARAM");
            }
            break;
        case K::LightingSetCameraPalette:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().SetCameraLightPalette(
                    static_cast<std::int32_t>(command.arg0),
                    static_cast<std::int32_t>(command.arg1));
                Bump("WORLD LIGHTING CAMERA LIGHT COLOR");
            }
            break;
        case K::LightingToggleExistingEditor:
            if (active_) {
                Cinema::Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
                Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().SetEditorEnabled(false);
                Cinema::Control::WorldLightingRuntime::GetSingleton().ToggleExistingEditor();
                Bump("WORLD LIGHTING EXISTING EDITOR");
            }
            break;
        case K::LightingSelectExistingLight:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().SelectExistingLight(static_cast<std::uint32_t>(command.arg0));
                Bump("WORLD LIGHTING EXISTING SELECT");
            }
            break;
        case K::LightingToggleExistingEnabled:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().ToggleSelectedExistingLight();
                Bump("WORLD LIGHTING EXISTING ENABLED");
            }
            break;
        case K::LightingSetExistingParameter:
            if (active_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::ExistingLightParameter::Blue)) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().SetExistingLightParameter(
                    static_cast<Cinema::Control::ExistingLightParameter>(command.arg0),
                    static_cast<std::int32_t>(command.arg1));
                Bump("WORLD LIGHTING EXISTING PARAM");
            }
            break;
        case K::LightingSetExistingGizmoMode:
            if (active_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::ExistingLightGizmoMode::Rotate)) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().SetExistingGizmoMode(
                    static_cast<Cinema::Control::ExistingLightGizmoMode>(command.arg0));
                Bump("WORLD LIGHTING EXISTING GIZMO MODE");
            }
            break;
        case K::LightingResetExistingLight:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().ResetSelectedExistingLight();
                Bump("WORLD LIGHTING EXISTING RESET");
            }
            break;
        case K::LightingDuplicateExistingLight:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().DuplicateSelectedExistingLight();
                Bump("WORLD LIGHTING EXISTING DUPLICATE");
            }
            break;
        case K::LightingSetExistingType:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().SetSelectedExistingLightType(
                    static_cast<Cinema::Control::ExistingLightType>(command.arg0));
                Bump("WORLD LIGHTING EXISTING TYPE");
            }
            break;
        case K::LightingSetExistingMotionMode:
            if (active_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::ExistingLightMotionMode::PulseSlow)) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().SetSelectedExistingLightMotionMode(
                    static_cast<Cinema::Control::ExistingLightMotionMode>(command.arg0));
                Bump("WORLD LIGHTING EXISTING MOTION");
            }
            break;
        case K::LightingAddEnsureCatalog:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().EnsureAddCatalog();
                Bump("WORLD LIGHTING ADD CATALOG");
            }
            break;
        case K::LightingAddCycleSource:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().CycleAddSource(command.arg0 != 0);
                Bump("WORLD LIGHTING ADD SOURCE");
            }
            break;
        case K::LightingAddScroll:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().ScrollAddCatalog(command.arg0 != 0);
                Bump("WORLD LIGHTING ADD SCROLL");
            }
            break;
        case K::LightingAddSelectSlot:
            if (active_) {
                auto& lighting=Control::WorldLightingRuntime::GetSingleton();
                if(command.arg1&(1ULL<<63))lighting.SelectLibraryRecord(static_cast<std::uint32_t>(command.arg0));
                else lighting.SelectAddVisibleSlot(static_cast<std::uint32_t>(command.arg0));
                Bump("WORLD LIGHTING ADD SELECT");
            }
            break;
        case K::LightingAddSpawn:
            if (active_) {
                Cinema::Control::WorldLightingRuntime::GetSingleton().AddSelectedCatalogLight();
                Bump("WORLD LIGHTING ADD SPAWN");
            }
            break;
        case K::LightingGizmoDrag:
            if (active_) {
                const auto handle = static_cast<Cinema::Control::ExistingLightGizmoHandle>(command.arg0 & 0xFFULL);
                const auto phase = static_cast<Cinema::Control::ExistingLightGizmoPhase>((command.arg0 >> 8ULL) & 0xFFULL);
                const auto xPacked = static_cast<std::uint32_t>((command.arg1 >> 32ULL) & 0xFFFFFFFFULL);
                const auto yPacked = static_cast<std::uint32_t>(command.arg1 & 0xFFFFFFFFULL);
                Cinema::Control::WorldLightingRuntime::GetSingleton().GizmoDrag(
                    handle, phase,
                    static_cast<float>(xPacked) / 1000000.0F,
                    static_cast<float>(yPacked) / 1000000.0F);
            }
            break;
        case K::LightingGizmoCancel:
            if (active_) Cinema::Control::WorldLightingRuntime::GetSingleton().CancelGizmoDrag();
            break;
        case K::LightingWorldEditorPointer:
            if (active_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::ExistingLightPointerPhase::Release)) {
                const auto phase = static_cast<Cinema::Control::ExistingLightPointerPhase>(command.arg0);
                const auto xPacked = static_cast<std::uint32_t>((command.arg1 >> 32ULL) & 0xFFFFFFFFULL);
                const auto yPacked = static_cast<std::uint32_t>(command.arg1 & 0xFFFFFFFFULL);
                Cinema::Control::WorldLightingRuntime::GetSingleton().PointerInput(
                    phase, static_cast<float>(xPacked) / 1000000.0F, static_cast<float>(yPacked) / 1000000.0F);
            }
            break;
        case K::ActorPlacementToggleEditor:
            if (active_) {
                auto& placement = Cinema::Control::ActorPlacementRuntime::GetSingleton();
                const bool opening = !placement.EditorEnabled();
                if (opening) {
                    Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().SetEditorEnabled(false);
                    Cinema::Control::ActorPoseRuntime::GetSingleton().SetEditorOpen(false);
                    Cinema::Control::FaceEditorRuntime::GetSingleton().SetEditorOpen(false);
                    Cinema::Control::AnimationPlayerRuntime::GetSingleton().SetEditorOpen(false);
                    auto& lighting = Cinema::Control::WorldLightingRuntime::GetSingleton();
                    if (lighting.Snapshot().existingEditorEnabled) lighting.ToggleExistingEditor();
                    Cinema::Input::InputRouter::GetSingleton().CancelWorldPick();
                    pickArmed_ = false; pairPickSlot_ = -1;
                    nearbyOpen_ = false; nearbyChooserPurpose_ = NearbyChooserPurpose::None; nearbyCount_ = 0;
                }
                placement.SetEditorEnabled(opening);
            }
            break;
        case K::ActorPlacementCloseEditor:
            if (active_) Cinema::Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
            break;
        case K::ActorPlacementSetTool:
            if (active_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::WorldObjectTool::Scale))
                Cinema::Control::ActorPlacementRuntime::GetSingleton().SetTool(static_cast<Cinema::Control::WorldObjectTool>(command.arg0));
            break;
        case K::ActorPlacementReset:
            if (active_) Cinema::Control::ActorPlacementRuntime::GetSingleton().ResetSelected();
            break;
        case K::ActorPlacementUndo:
            if (active_) Cinema::Control::ActorPlacementRuntime::GetSingleton().Undo();
            break;
        case K::ActorPlacementRedo:
            if (active_) Cinema::Control::ActorPlacementRuntime::GetSingleton().Redo();
            break;
        case K::ActorPlacementScaleSlider:
        case K::WorldObjectScaleSlider:
            if (active_ && pointerMode_ && uiVisible_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::WorldObjectPointerPhase::Release)) {
                const auto phase = static_cast<Cinema::Control::WorldObjectPointerPhase>(command.arg0);
                const auto id = static_cast<std::uint32_t>(command.arg1 >> 32ULL);
                const auto value = static_cast<std::uint32_t>(command.arg1 & 0xFFFFFFFFULL);
                if (value <= 1000) {
                    if (command.kind == K::ActorPlacementScaleSlider) Cinema::Control::ActorPlacementRuntime::GetSingleton().ScaleSlider(phase, static_cast<std::int32_t>(value), id);
                    else Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().ScaleSlider(phase, static_cast<std::int32_t>(value), id);
                }
            }
            break;
        case K::ActorPlacementPointer:
            if (active_ && pointerMode_ && uiVisible_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::WorldObjectPointerPhase::Release)) {
                Cinema::Control::ActorPlacementRuntime::GetSingleton().PointerInput(
                    static_cast<Cinema::Control::WorldObjectPointerPhase>(command.arg0),
                    static_cast<float>(static_cast<std::uint32_t>(command.arg1 >> 32ULL)) / 1000000.0F,
                    static_cast<float>(static_cast<std::uint32_t>(command.arg1 & 0xFFFFFFFFULL)) / 1000000.0F);
            }
            break;
        case K::WorldTeleportSearch:
            if(active_&&!externalScene_)
                Control::WorldTeleportRuntime::GetSingleton().ApplySearch(command.arg0);
            break;
        case K::WorldTeleportRefresh:
            if(active_&&!externalScene_)
                Control::WorldTeleportRuntime::GetSingleton().Refresh();
            break;
        case K::WorldTeleportBrowse:
            if(active_&&!externalScene_)
                Control::WorldTeleportRuntime::GetSingleton().Browse(static_cast<std::uint32_t>(command.arg0));
            break;
        case K::WorldTeleportSelect:
            if(active_&&!externalScene_){
                auto& teleport=Control::WorldTeleportRuntime::GetSingleton();
                if(command.arg1&(1ULL<<63))teleport.SelectLibrary(command.arg0,command.arg1&~(1ULL<<63));
                else teleport.Select(static_cast<std::uint32_t>(command.arg0),command.arg1);
            }
            break;
        case K::WorldTeleportExecute:
            if(command.arg0||command.arg1){
                const auto selected=Control::WorldTeleportRuntime::GetSingleton().Snapshot();
                if(!selected.canTeleport||selected.selectedMarker!=command.arg0||
                    ((std::uint64_t(selected.selectedActor)<<32)|selected.selectedCell)!=command.arg1){
                    spdlog::info("M3_TP5 command=STALE_OR_NOT_READY actor={:08X} ref={:08X} cell={:08X}",
                        selected.selectedActor,selected.selectedMarker,selected.selectedCell);
                    break;
                }
            }
            if(active_&&!externalScene_&&
                Control::WorldTeleportRuntime::GetSingleton().Execute()){
                const auto selection=Control::WorldTeleportRuntime::GetSingleton().Snapshot();
                auto* player=RE::PlayerCharacter::GetSingleton();
                const auto sourceCell=player&&player->GetParentCell()?
                    player->GetParentCell()->GetFormID():0U;
                // Native relocation requires a temporary camera-host release.
                // Only Player transfer is a worldspace/UI continuation.
                if(selection.selectedActor==0x14U){
                    (void)ArmCellTransferResume(Control::CellTransferResumePolicy::Kind::Teleport,
                        sourceCell,selection.selectedMarker,Control::WorldTeleportTransfer::GetSingleton().DestinationCell());
                }
                RequestClose(context);
            }
            break;
        case K::WorldMarkerOpen:
            if(active_) {
                Control::ActorBehaviorRuntime::GetSingleton().SetEditorOpen(false);
                Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
                Control::ActorPoseRuntime::GetSingleton().SetEditorOpen(false);
                auto& lighting=Control::WorldLightingRuntime::GetSingleton();
                if(lighting.Snapshot().existingEditorEnabled) lighting.ToggleExistingEditor();
                Control::WorldMarkerRuntime::GetSingleton().SetEditorEnabled(command.arg0!=0);
                Bump("WORLD MARKERS");
            }
            break;
        case K::WorldMarkerShow:
            if(active_) Control::WorldMarkerRuntime::GetSingleton().ToggleVisible();
            break;
        case K::WorldMarkerCreate:
            if(active_ && command.arg0<=1) Control::WorldMarkerRuntime::GetSingleton().Create(command.arg0!=0);
            break;
        case K::WorldMarkerDelete:
            if(active_) Control::WorldMarkerRuntime::GetSingleton().DeleteSelected(static_cast<std::uint32_t>(command.arg0));
            break;
        case K::WorldMarkerRefresh:
            if(active_) Control::WorldMarkerRuntime::GetSingleton().Refresh();
            break;
        case K::WorldMarkerSelect:
            if(active_) Control::WorldMarkerRuntime::GetSingleton().Select(static_cast<std::uint32_t>(command.arg0),command.arg1);
            break;
        case K::WorldMarkerScroll:
            if(active_) Control::WorldMarkerRuntime::GetSingleton().Scroll(command.arg0!=0,static_cast<std::uint32_t>(std::clamp(command.arg1,1ULL,16ULL)));
            break;
        case K::WorldObjectToggleEditor:
            if (active_) {
                Control::WorldMarkerRuntime::GetSingleton().SetEditorEnabled(false);
                auto& objects = Cinema::Control::GeneralWorldEditorRuntime::GetSingleton();
                objects.SetMarkerOnly(false);
                if (!objects.EditorEnabled()) {
                    Cinema::Control::ActorPlacementRuntime::GetSingleton().SetEditorEnabled(false);
                    Cinema::Control::ActorPoseRuntime::GetSingleton().SetEditorOpen(false);
                    auto& lighting = Cinema::Control::WorldLightingRuntime::GetSingleton();
                    if (lighting.Snapshot().existingEditorEnabled) lighting.ToggleExistingEditor();
                }
                objects.ToggleEditor();
            }
            break;
        case K::WorldObjectCloseEditor:
            if (active_) Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().SetEditorEnabled(false);
            if(active_) Control::WorldMarkerRuntime::GetSingleton().SetEditorEnabled(false);
            break;
        case K::WorldObjectSetTool:
            if (active_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::WorldObjectTool::Scale))
                Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().SetTool(
                    static_cast<Cinema::Control::WorldObjectTool>(command.arg0));
            break;
        case K::WorldObjectReset:
            if (active_) Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().ResetSelected();
            break;
        case K::WorldObjectUndo:
            if (active_) Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().Undo();
            break;
        case K::WorldObjectRedo:
            if (active_) Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().Redo();
            break;
        case K::WorldObjectPointer:
            if (active_ && pointerMode_ && uiVisible_ && command.arg0 <= static_cast<std::uint64_t>(Cinema::Control::WorldObjectPointerPhase::Release)) {
                const auto phase = static_cast<Cinema::Control::WorldObjectPointerPhase>(command.arg0);
                const auto xPacked = static_cast<std::uint32_t>((command.arg1 >> 32ULL) & 0xFFFFFFFFULL);
                const auto yPacked = static_cast<std::uint32_t>(command.arg1 & 0xFFFFFFFFULL);
                Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().PointerInput(
                    phase, static_cast<float>(xPacked) / 1000000.0F, static_cast<float>(yPacked) / 1000000.0F);
            }
            break;
        case K::ProviderNext:
        case K::ProviderPrevious:
            // BF26F: append-only command values are retained for source/ABI stability,
            // but universal OStim Next/Previous is retired. OStim is a branching
            // graph; TAB+WASD/F now replays its native Up/Down/Left/Right/Yes.
            spdlog::debug("M1_INPUT legacyProviderNavCommand kind={} action=RETIRED reason=BRANCHING_GRAPH",
                command.kind == K::ProviderNext ? "NEXT" : "PREVIOUS");
            break;
        case K::ProviderAutoToggle:
            if (active_ && externalScene_ && providerSessionId_ != 0) {
                Cinema::Public::PublicApiService::GetSingleton().PublishProviderEvent(
                    CinemaAPI::V1::EventType::ProviderAutoToggleRequested,
                    context.runtime.Snapshot().identity.sessionId,
                    providerSessionId_);
                Bump("OSTIM AUTO / MANUAL");
            }
            break;
        case K::OpenSettings:
            settingsOpen_ = !settingsOpen_;
            if (settingsOpen_) autoMotionOpen_ = false;
            Bump(settingsOpen_ ? "SETTINGS" : "CAMERA");
            break;
        case K::AdjustSetting: {
            auto settings = Cinema::Settings::SettingsStore::GetSingleton().Snapshot();
            auto& store = Cinema::Settings::SettingsStore::GetSingleton();
            const auto setting = static_cast<Cinema::Settings::CameraSettingId>(command.arg0);

            // HF14A16 numeric sliders reuse the append-stable AdjustSetting command:
            // 1000..2000 = live preview at 0..1000 permille (no INI write),
            // 2001..3001 = release/commit at 0..1000 permille (persist once).
            if (Cinema::Settings::IsNumericCameraSetting(setting) && command.arg1 >= 1000ULL) {
                const bool persist = command.arg1 >= 2001ULL;
                const auto encoded = persist ? command.arg1 - 2001ULL : command.arg1 - 1000ULL;
                const float normalized = static_cast<float>(std::min<std::uint64_t>(encoded, 1000ULL)) / 1000.0F;
                if (store.SetNumericCameraSettingNormalized(setting, normalized, persist)) {
                    Bump(persist ? "SETTING SLIDER COMMIT" : "SETTING SLIDER PREVIEW");
                }
                break;
            }

            const int direction = command.arg1 == 0 ? -1 : 1;
            switch (setting) {
            case Cinema::Settings::CameraSettingId::OrbitSensitivity: store.SetOrbitSensitivity(settings.camera.orbitSensitivity + direction * 0.0005F); break;
            case Cinema::Settings::CameraSettingId::PovLookSensitivity: store.SetPovLookSensitivity(settings.camera.povLookSensitivity + direction * 0.0001F); break;
            case Cinema::Settings::CameraSettingId::PanSensitivity: store.SetPanSensitivity(settings.camera.panSensitivity + direction * 0.05F); break;
            case Cinema::Settings::CameraSettingId::ZoomSpeed: store.SetZoomSpeed(settings.camera.zoomUnitsPerStep + direction * 2.0F); break;
            case Cinema::Settings::CameraSettingId::DroneLookSensitivity: store.SetDroneLookSensitivity(settings.camera.droneLookSensitivity + direction * 0.0005F); break;
            case Cinema::Settings::CameraSettingId::DroneMoveSensitivity: store.SetDroneMoveSensitivity(settings.camera.droneMoveSensitivity + direction * 0.10F); break;
            case Cinema::Settings::CameraSettingId::DroneMoveSpeed: store.SetDroneMoveSpeed(settings.camera.droneUnitsPerSecond + direction * 25.0F); break;
            case Cinema::Settings::CameraSettingId::DroneInvertX: store.SetDroneInvertX(!settings.camera.droneInvertX); break;
            case Cinema::Settings::CameraSettingId::DroneInvertY: store.SetDroneInvertY(!settings.camera.droneInvertY); break;
            case Cinema::Settings::CameraSettingId::CameraCollision: store.SetCameraCollisionEnabled(!settings.camera.cameraCollisionEnabled); break;
            default: break;
            }
            Bump("SETTING UPDATED");
            break;
        }
        case K::BeginRebind:
            if (command.arg0 < static_cast<std::uint64_t>(Cinema::Settings::LogicalAction::Count)) {
                Cinema::Input::InputRouter::GetSingleton().ArmRebind(static_cast<Cinema::Settings::LogicalAction>(command.arg0));
                Bump("PRESS NEW KEY");
            }
            break;
        case K::RebindCaptured:
            if (command.arg0 < static_cast<std::uint64_t>(Cinema::Settings::LogicalAction::Count)) {
                const auto action = static_cast<Cinema::Settings::LogicalAction>(command.arg0);
                Bump(Cinema::Settings::SettingsStore::GetSingleton().Rebind(action, static_cast<std::uint32_t>(command.arg1)) ? "KEY REBOUND" : "KEY CONFLICT / REJECTED");
            }
            break;
        case K::RequestEditor: {
            // BTS authoring is postponed until funded development resumes.
            // Never acquire Cinema pointer/host ownership in WIP.
            spdlog::info("CINEMA_WIP_FREEZE feature=BTS action=REJECT");
            Bump("BTS FROZEN / WIP");
            break;
            auto& publicApi=Cinema::Public::PublicApiService::GetSingleton();
            const auto session=context.runtime.Snapshot().identity.sessionId;
            if(active_ && uiVisible_ && publicApi.HasSink() && session!=0) {
                if(!btsEditorPointerLease_) {
                    btsEditorPointerLease_=true;
                    btsEditorRestorePointer_=pointerMode_;
                    btsEditorSession_=session;
                    // Use Cinema's existing real pointer+MenuControls route.
                    // This is NOT a second Cursor Menu owner.
                    SetPointerMode(true);
                    // When the pointer was already ON, SetPointerMode() returns
                    // early; reassert native Cursor Menu once. When pointer was
                    // OFF, SetPointerMode(true) itself queues the cursor show.
                    if(btsEditorRestorePointer_){
                        Cinema::UI::CinemaMenu::SetPointerActive(true);
                        spdlog::info("M1_BTS_CURSOR action=REASSERT session={} previousPointer=1 menu=CursorMenu",session);
                    }
                    spdlog::info("M1_BTS_POINTER action=ACQUIRE session={} previousPointer={} cursorOwner=CINEMA inputRoute=MENU",
                                 session,btsEditorRestorePointer_?1:0);
                }
                publicApi.PublishEditorOpen(session);
                Bump("BTS EDITOR - POINTER");
            } else {
                Bump("BTS UNAVAILABLE");
            }
            break;
        }
        case K::StartTimelineSlot: {
            // WIP release scope: BTS + Timeline are intentionally frozen.
            // Keep native implementations and authored files intact.
            spdlog::info("CINEMA_WIP_FREEZE feature=TIMELINE action=REJECT");
            Bump("TIMELINE FROZEN / WIP");
            break;
            // QSI14 internal camera-only transport, deliberately not a public API command.
            const auto op=Cinema::Timeline::DecodeTransport(command.arg0);
            if(op!=Cinema::Timeline::TransportOp::None){
                const auto session=context.runtime.Snapshot().identity.sessionId;
                if(!active_||externalScene_||deferredNativeClose_||
                   firstPersonActive_||musePovActive_||btsEditorPointerLease_||
                   !cameraCueTimeline_.running||session==0||
                   session!=command.identity.sessionId||cameraCueSession_!=session){
                    spdlog::warn("CINEMA_TIMELINE action=TRANSPORT_REJECT reason=SESSION_INVALID");
                    break;
                }
                if(op==Cinema::Timeline::TransportOp::PauseToggle){
                    (void)cameraCueTimeline_.SetPaused(!cameraCueTimeline_.paused);
                    Bump(cameraCueTimeline_.paused?"TIMELINE PAUSED":"TIMELINE RESUMED");
                    spdlog::info("CINEMA_TIMELINE action=PAUSE_TOGGLE paused={} atMs={}",
                                 cameraCueTimeline_.paused,cameraCueTimeline_.elapsedMs);
                }else{
                    const auto before=cameraCueTimeline_.elapsedMs;
                    const auto target=op==Cinema::Timeline::TransportOp::Back1000?
                        (before>=1000?before-1000:0):
                        std::min<std::uint32_t>(61000,before+1000);
                    if(const auto cue=cameraCueTimeline_.Seek(target)){
                        const auto mode=*cue==Cinema::Timeline::Mode::Orbit?
                            Cinema::Camera::CameraModeKind::Orbit:Cinema::Camera::CameraModeKind::Drone;
                        SwitchInternal(mode,context);
                        auto& backend=Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
                        if(const auto pose=cameraCueTimeline_.EvaluatePose(cameraCueTimeline_.elapsedMs))
                            (void)backend.SetTimelinePose(*pose);
                        else backend.ClearTimelinePose(cameraCueRestorePose_);
                        Bump("TIMELINE CAMERA SEEK");
                        spdlog::info("CINEMA_TIMELINE action=SEEK slot={} beforeMs={} atMs={} mode={}",
                                     cameraCueTimeline_.activeSlot,before,cameraCueTimeline_.elapsedMs,
                                     mode==Cinema::Camera::CameraModeKind::Orbit?"ORBIT":"DRONE");
                    }
                }
                break;
            }
            const auto nonce=command.arg1;
            const auto slot=static_cast<std::uint8_t>(command.arg0);
            const auto session=context.runtime.Snapshot().identity.sessionId;
            auto reject=[&](const char* reason) {
                spdlog::warn("CINEMA_TIMELINE action=REJECT slot={} nonce={} session={} reason={}",
                             slot,nonce,session,reason);
                Cinema::Public::PublicApiService::GetSingleton().PublishProviderEvent(
                    CinemaAPI::V1::EventType::TimelineSlotRejected,session,nonce,slot);
            };
            if(!active_||externalScene_||deferredNativeClose_||
               firstPersonActive_||musePovActive_||btsEditorPointerLease_||
               !uiVisible_||session==0||session!=command.identity.sessionId){
                reject("SESSION_OR_CAMERA_BUSY");break;
            }
            if(cameraCueTimeline_.running){reject("TIMELINE_ALREADY_RUNNING");break;}
            const std::filesystem::path path=
                std::filesystem::path(L"Data")/L"SKSE"/L"Plugins"/L"Cinema"/L"TimelineSlots.ctln";
            std::error_code ec;
            const auto length=std::filesystem::file_size(path,ec);
            if(ec||length==0||length>16384){reject("NO_AUTHORED_TIMELINE");break;}
            std::ifstream input(path,std::ios::binary);
            if(!input){reject("TIMELINE_FILE_INACCESSIBLE");break;}
            const std::string content{std::istreambuf_iterator<char>(input),{}};
            Cinema::Timeline::CameraCueTimeline proposed{};
            if(!proposed.Load(content)){reject("INVALID_TIMELINE_FILE");break;}
            if(!proposed.HasSlot(slot)){reject("SLOT_NOT_AUTHORED");break;}
            const auto initial=proposed.Begin(slot);
            if(!initial){reject("TIMELINE_NOT_STARTABLE");break;}
            cameraCueRestoreMode_=requestedMode_;
            cameraCueRestorePose_=Cinema::Skyrim::PlayerCameraBackend::GetSingleton().CommittedPose();
            cameraCueTimeline_=proposed;
            cameraCueSession_=session;
            cameraCueNonce_=nonce;
            const auto mode=*initial==Cinema::Timeline::Mode::Orbit?
                Cinema::Camera::CameraModeKind::Orbit:Cinema::Camera::CameraModeKind::Drone;
            SwitchInternal(mode,context);
            if(const auto pose=cameraCueTimeline_.EvaluatePose(0))
                (void)Cinema::Skyrim::PlayerCameraBackend::GetSingleton().SetTimelinePose(*pose);
            spdlog::info("CINEMA_TIMELINE action=STARTED slot={} nonce={} session={} firstCue={} totalCues={}",
                         slot,nonce,session,mode==Cinema::Camera::CameraModeKind::Orbit?"ORBIT":"DRONE",
                         proposed.count);
            Cinema::Public::PublicApiService::GetSingleton().PublishProviderEvent(
                CinemaAPI::V1::EventType::TimelineSlotStarted,session,nonce,slot);
            break;
        }
        case K::ReleaseEditorPointer: {
            const auto session=command.arg0;
            if(btsEditorPointerLease_ && btsEditorSession_==session && active_){
                const bool restore=btsEditorRestorePointer_;
                btsEditorPointerLease_=false;
                btsEditorRestorePointer_=false;
                btsEditorSession_=0;
                // Conditional: release only what BTS acquired. A pre-existing
                // Cinema pointer mode stays on; camera modes stay unchanged.
                if(pointerMode_!=restore)SetPointerMode(restore);
                spdlog::info("M1_BTS_POINTER action=RELEASE session={} restoredPointer={} cursorOwner=CINEMA",
                             session,restore?1:0);
            } else {
                spdlog::info("M1_BTS_POINTER action=RELEASE_IGNORED session={} active={} lease={} ownerSession={}",
                             session,active_?1:0,btsEditorPointerLease_?1:0,btsEditorSession_);
            }
            break;
        }
        case K::DiagnosticPing:
            break;
        }
    }

    bool StandaloneCameraRuntime::HandleHostAck(Cinema::Host::HostAckKind ack, const Cinema::Core::Identity& identity, CommandContext context) noexcept
    {
        if (ack == Cinema::Host::HostAckKind::Timeout && playerPovTransition_ != PlayerPovTransition::None) {
            spdlog::error("M1_POV_PLAYER state=HOST_TIMEOUT transition={} session={}",
                static_cast<int>(playerPovTransition_), identity.sessionId);
            context.terminal.Request(TerminalReason::Fault);
            return true;
        }

        // Existing Movement Free camera-host handoff remains unchanged outside POV.
        if (ack == Cinema::Host::HostAckKind::End && movementHostTransition_ == MovementHostTransition::AwaitTfcEnd) {
            if (context.host.Release(identity) != Cinema::Host::HostTransitionResult::Applied) {
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }

            auto& smoothCam = Cinema::Compat::SmoothCamCompat::GetSingleton();
            if (!smoothCam.CameraControlOwned() && smoothCam.SmoothCamLoaded()) {
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }

            if (context.host.RequestStart(Cinema::Host::HostKind::Gameplay, identity, context.tickCount) != Cinema::Host::HostTransitionResult::Applied ||
                !Cinema::Host::GameplayCameraHost::GetSingleton().Start(identity, context.tickCount)) {
                smoothCam.ReleaseCameraControl();
                Cinema::Compat::TDMCompat::GetSingleton().ReleaseAllCinemaAuthority();
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }
            movementHostTransition_ = MovementHostTransition::AwaitGameplayBegin;
            spdlog::info("M1_MOVEMENT_HOST transition=TO_GAMEPLAY phase=AWAIT_THIRDPERSON_BEGIN session={}", identity.sessionId);
            return true;
        }

        if (ack == Cinema::Host::HostAckKind::End && movementHostTransition_ == MovementHostTransition::AwaitGameplayEnd) {
            if (context.host.Release(identity) != Cinema::Host::HostTransitionResult::Applied) {
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }
            if (context.host.RequestStart(Cinema::Host::HostKind::CinemaTFC, identity, context.tickCount) != Cinema::Host::HostTransitionResult::Applied ||
                !Cinema::Host::CinemaTFCHost::GetSingleton().Start(identity, context.tickCount)) {
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }
            movementHostTransition_ = MovementHostTransition::AwaitTfcBegin;
            spdlog::info("M1_MOVEMENT_HOST transition=TO_TFC phase=AWAIT_TFC_BEGIN session={}", identity.sessionId);
            return true;
        }

        // HF14A19R25 Player POV: keep the RuntimeCoordinator session and keep
        // Skyrim physically in ThirdPerson. The POV effect is a post-native
        // NiCameraWorld eye-level render overlay; canonical player body/skeleton,
        // Biped, animation and combat stay under one native ThirdPerson authority.
        if (ack == Cinema::Host::HostAckKind::End &&
            playerPovTransition_ == PlayerPovTransition::AwaitSourceEnd) {
            if (context.host.Release(identity) != Cinema::Host::HostTransitionResult::Applied) {
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }

            if (playerPovSourceGameplay_) {
                movementGameplayHostActive_ = false;
                // Preserve existing SmoothCam/TDM isolation across the conceptual
                // Gameplay -> POV host handoff. Physical state remains ThirdPerson.
            } else {
                auto& tdm = Cinema::Compat::TDMCompat::GetSingleton();
                if (!tdm.AcquireFreeMovementIsolation()) {
                    context.terminal.Request(TerminalReason::Fault);
                    return true;
                }
                auto& smoothCam = Cinema::Compat::SmoothCamCompat::GetSingleton();
                if (!smoothCam.AcquireCameraControl()) {
                    tdm.ReleaseFreeMovementIsolation();
                    context.terminal.Request(TerminalReason::Fault);
                    return true;
                }
            }

            Cinema::Skyrim::ThirdPersonRollHook::CancelThirdPersonHandoff();
            Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonBodyBridge();
            Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovEyeCamera();
            playerPovEyeCameraPrepared_ = Cinema::Skyrim::ThirdPersonRollHook::PreparePlayerPovEyeCamera();
            if (!playerPovEyeCameraPrepared_) {
                spdlog::error("M1_POV_EYE_CAMERA state=PREPARE_FAILED hostTransition=ABORT");
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }

            if (context.host.RequestStart(Cinema::Host::HostKind::PlayerFirstPerson, identity, context.tickCount) != Cinema::Host::HostTransitionResult::Applied ||
                !Cinema::Host::PlayerFirstPersonHost::GetSingleton().Start(identity, context.tickCount)) {
                Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovEyeCamera();
                playerPovEyeCameraPrepared_ = false;
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }
            playerPovTransition_ = PlayerPovTransition::AwaitFirstPersonBegin;
            spdlog::info(
                "M1_POV_PLAYER hostTransition=SOURCE_END_ACK next=THIRDPERSON_EYE_BEGIN runtimeState=RUNNING session={} controlOverride=0",
                identity.sessionId);
            return true;
        }

        if (ack == Cinema::Host::HostAckKind::Begin &&
            playerPovTransition_ == PlayerPovTransition::AwaitFirstPersonBegin) {
            firstPersonEnterPending_ = false;
            firstPersonActive_ = true;
            firstPersonUsed_ = true;
            playerPovRoll_ = 0.0F;
            playerPovRollTraceCount_ = 0;
            ClearPlayerPovHeadtrack("POV_ENTER_RESET");
            Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovRenderRoll();
            playerPovTransition_ = PlayerPovTransition::None;
            requestedMode_ = Cinema::Camera::CameraModeKind::FirstPerson;
            autoMotionOpen_ = false;
            settingsOpen_ = false;
            pointerMode_ = false;
            ResetAutoRotation();
            Cinema::UI::CinemaMenu::SetPointerActive(false);

            musePovLookYaw_ = 0.0F;
            musePovLookPitch_ = 0.0F;
            musePovLookRoll_ = 0.0F;
            musePovInputTraceCount_ = 0;
            Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonPovOrientation();
            RestorePlayerPovBodyVisibilityGuard();

            // R25 Player POV preserves R20/R21 TDM + optical-position authority and constrains the authoritative native ThirdPerson GetRotation output at the final eye-camera boundary; external TDM writers that can rotate
            // the player relative to the eye camera. Directional movement and
            // target lock were already isolated in R19; headtracking is now a
            // hard POV gate as well. Cinema still does NOT request TDM player-yaw
            // control and does not write any head/neck/body bone rotation.
            auto& playerPovTdm = Cinema::Compat::TDMCompat::GetSingleton();
            if (!playerPovTdm.AcquireFreeMovementIsolation()) {
                spdlog::error("M1_POV_PLAYER state=BEGIN_DENIED reason=TDM_MOVEMENT_ISOLATION_FAILED nativeMovementPreserved=1");
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }
            const bool headtrackingWasOwned = playerPovTdm.HeadtrackingDisableOwned();
            if (!playerPovTdm.AcquireHeadtrackingDisable()) {
                spdlog::error("M1_POV_PLAYER state=BEGIN_DENIED reason=TDM_HEADTRACK_ISOLATION_FAILED nativeMovementPreserved=1 playerYawControl=0");
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }
            playerPovTdmHeadtrackingLeaseOwned_ =
                !headtrackingWasOwned && playerPovTdm.HeadtrackingDisableOwned();
            spdlog::info(
                "M1_POV_TDM_HEADTRACK state=ISOLATED preOwned={} povLeaseOwned={} playerYawControl=0 boneRotationMutation=0",
                headtrackingWasOwned ? 1 : 0, playerPovTdmHeadtrackingLeaseOwned_ ? 1 : 0);

            auto& playerPovSmoothCam = Cinema::Compat::SmoothCamCompat::GetSingleton();
            if (!playerPovSmoothCam.AcquireCameraControl()) {
                if (playerPovTdmHeadtrackingLeaseOwned_) {
                    playerPovTdm.ReleaseHeadtrackingDisable();
                    playerPovTdmHeadtrackingLeaseOwned_ = false;
                }
                playerPovTdm.ReleaseFreeMovementIsolation();
                spdlog::error("M1_POV_PLAYER state=BEGIN_DENIED reason=SMOOTHCAM_CAMERA_CONTROL_FAILED");
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }

            Cinema::Skyrim::ThirdPersonRollHook::SetFirstPersonBodyBridgeEnabled(false);
            Cinema::Skyrim::ThirdPersonRollHook::SetPlayerPovEyeCameraEnabled(playerPovEyeCameraPrepared_);
            if (auto* player = RE::PlayerCharacter::GetSingleton(); player && player->Is3DLoaded()) {
                ApplyMusePovSelfOcclusionGuard(player);
            }
            Cinema::Input::InputRouter::GetSingleton().SetNativePlayerPovLook(true);
            Cinema::Input::InputRouter::GetSingleton().ConfigureSession(
                true, false, Cinema::Camera::CameraModeKind::FirstPerson);
            if (uiVisible_) Cinema::UI::CinemaMenu::Show(); else Cinema::UI::CinemaMenu::Hide();
            ApplyPovNearDistance(4.0F, "PLAYER_3P_EYE");

            const auto control = controlState_.Snapshot();
            spdlog::info(
                "M1_POV_PLAYER state=ACTIVE camera=SKYRIM_THIRDPERSON_OPTICAL_EYE input=SPLIT_NATIVE_THIRDPERSON_EYE mouseLook=ARMED_UNVERIFIED movement={} combat={} controlOverride=0 runtimeState=RUNNING privateLookReplay=0 reconstructedLook=0 visualStage=P4_BODY_AUTHORITY_R28 qERoll=RENDER_LOCAL_X headtrack=EXTERNAL_ACTOR_NODE_RENDER_ONLY renderBody=THIRDPERSON_NATIVE_UNTOUCHED firstPersonBodySuppression=NOT_ACTIVE eyeAnchor=HEAD_LOCAL_OPTICAL_FROM_NPCEYEBONE_HEAD_FALLBACK eyeOrientation=THIRDPERSON_GETROTATION_OUTPUT yawAuthority=CAMERA_RIGHT_AXIS rotationEnvelope=AUTHORITATIVE_ROTATION_BOUNDARY yawLimitDeg=70 pitchUpLimitDeg=70 pitchDownLimitDeg=80 nativeFacing=NATIVE_PRESERVED sideSwitch=BLOCKED_AT_GETROTATION_AUTHORITY chaseRotationRejected=1 eyeTemporalFilter=0 tdmIsolation=1 tdmHeadtrackingIsolation=1 tdmPlayerYawControl=0 smoothCamIsolation=1 headCull=RENDER_VISIBILITY_ONLY bodyHierarchyMutation=0 bodyVisibilityMutation=0 bodyUpdate=0 actorAlphaMutation=0 nearClipOverride=4.0 cameraPoseOverride=NiCameraWorld_POST_NATIVE session={}",
                control.movementLocked ? "LOCK" : "FREE", control.combatLocked ? "LOCK" : "FREE", identity.sessionId);
            Bump("PLAYER POV / ANATOMICAL LIMIT");
            return true;
        }

        if (ack == Cinema::Host::HostAckKind::End &&
            playerPovTransition_ == PlayerPovTransition::AwaitFirstPersonEnd) {
            if (context.host.Release(identity) != Cinema::Host::HostTransitionResult::Applied) {
                context.terminal.Request(TerminalReason::Fault);
                return true;
            }
            Cinema::Host::PlayerFirstPersonHost::GetSingleton().ForceRelease();
            firstPersonActive_ = false;
            playerPovRoll_ = 0.0F;
            playerPovRollTraceCount_ = 0;
            Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovRenderRoll();
            ClearPlayerPovHeadtrack("POV_EXIT");
            RestorePovNearDistance();
            Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovEyeCamera();
            playerPovEyeCameraPrepared_ = false;
            Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonBodyBridge();
            RestoreMusePovSelfOcclusionGuard();

            // R25 retains the R20 headtracking isolation lease under the POV host, not Gameplay/TFC.
            // Release only the lease that POV itself acquired; a pre-existing
            // Actor Control lease remains owned by that subsystem.
            if (playerPovTdmHeadtrackingLeaseOwned_) {
                Cinema::Compat::TDMCompat::GetSingleton().ReleaseHeadtrackingDisable();
                playerPovTdmHeadtrackingLeaseOwned_ = false;
                spdlog::info("M1_POV_TDM_HEADTRACK state=RELEASED povLeaseOwned=0 playerYawControl=0");
            }

            if (playerPovResumeGameplay_) {
                // TDM + SmoothCam leases are already owned by the 3P-eye POV and
                // intentionally carry straight into the Gameplay host.
                if (context.host.RequestStart(Cinema::Host::HostKind::Gameplay, identity, context.tickCount) != Cinema::Host::HostTransitionResult::Applied ||
                    !Cinema::Host::GameplayCameraHost::GetSingleton().Start(identity, context.tickCount)) {
                    Cinema::Compat::SmoothCamCompat::GetSingleton().ReleaseCameraControl();
                    Cinema::Compat::TDMCompat::GetSingleton().ReleaseFreeMovementIsolation();
                    context.terminal.Request(TerminalReason::Fault);
                    return true;
                }
            } else {
                Cinema::Compat::SmoothCamCompat::GetSingleton().ReleaseCameraControl();
                Cinema::Compat::TDMCompat::GetSingleton().ReleaseFreeMovementIsolation();
                if (context.host.RequestStart(Cinema::Host::HostKind::CinemaTFC, identity, context.tickCount) != Cinema::Host::HostTransitionResult::Applied ||
                    !Cinema::Host::CinemaTFCHost::GetSingleton().Start(identity, context.tickCount)) {
                    context.terminal.Request(TerminalReason::Fault);
                    return true;
                }
            }

            playerPovTransition_ = PlayerPovTransition::AwaitResumeBegin;
            spdlog::info(
                "M1_POV_PLAYER hostTransition=THIRDPERSON_EYE_END_ACK next={} session={} runtimeState=RUNNING",
                playerPovResumeGameplay_ ? "GAMEPLAY_BEGIN" : "TFC_BEGIN", identity.sessionId);
            return true;
        }

        if (ack == Cinema::Host::HostAckKind::Begin &&
            playerPovTransition_ == PlayerPovTransition::AwaitResumeBegin) {
            firstPersonExitPending_ = false;
            playerPovTransition_ = PlayerPovTransition::None;
            requestedMode_ = firstPersonExitTarget_;
            lastInternalMode_ = requestedMode_;

            if (playerPovResumeGameplay_) {
                movementGameplayHostActive_ = true;
                if (!Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().SetMovementUnlocked(true)) {
                    context.terminal.Request(TerminalReason::Fault);
                    return true;
                }
            } else {
                movementGameplayHostActive_ = false;
                Cinema::Compat::SmoothCamCompat::GetSingleton().ReleaseCameraControl();
                Cinema::Compat::TDMCompat::GetSingleton().ReleaseFreeMovementIsolation();
                auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
                if (!backend.WriterActive()) backend.AcquireWriter(identity);
                backend.SetRequestedMode(requestedMode_);
                backend.SetAutoMotion(autoMotion_);
                backend.SetDroneTracking(droneTracking_);
            }

            Cinema::Input::InputRouter::GetSingleton().ConfigureSession(true, pointerMode_, requestedMode_);
            Cinema::UI::CinemaMenu::SetPointerActive(pointerMode_);
            if (uiVisible_) Cinema::UI::CinemaMenu::Show(); else Cinema::UI::CinemaMenu::Hide();
            const auto control = controlState_.Snapshot();
            spdlog::info(
                "M1_POV_PLAYER state=EXIT_ACK target={} resumeHost={} movement={} combat={} controlOverride=0 runtimeState=RUNNING session={}",
                CameraModeName(requestedMode_), playerPovResumeGameplay_ ? "GAMEPLAY" : "TFC",
                control.movementLocked ? "LOCK" : "FREE", control.combatLocked ? "LOCK" : "FREE", identity.sessionId);
            Bump(pointerMode_ ? "POINTER / RETURNED" : "CAMERA / RETURNED");
            return true;
        }

        // Existing External Free handoff remains separate and still uses the
        // RuntimeCoordinator external lifecycle.
        if (ack != Cinema::Host::HostAckKind::End || !externalEnterPending_) return false;
        if (context.host.Release(identity) != Cinema::Host::HostTransitionResult::Applied) return false;
        externalEnterPending_ = false;
        auto& ffc = Cinema::Compat::FreeFlyCamAdapter::GetSingleton();
        ffc.SetCinemaLifecycleOwnership(false);
        if (!ffc.EnterExternalFree()) {
            ffc.SetCinemaLifecycleOwnership(true);
            context.terminal.Request(TerminalReason::Fault);
            return true;
        }
        ResetAutoRotation();
        requestedMode_ = Cinema::Camera::CameraModeKind::ExternalFree;
        autoMotionOpen_ = false;
        settingsOpen_ = false;
        pointerMode_ = false;
        Cinema::UI::CinemaMenu::SetPointerActive(false);
        Cinema::Input::InputRouter::GetSingleton().ConfigureSession(true, pointerMode_, requestedMode_);
        ffc.SetExternalInputPaused(false);
        if (uiVisible_) Cinema::UI::CinemaMenu::Show(); else Cinema::UI::CinemaMenu::Hide();
        Bump(pointerMode_ ? "FREE / POINTER" : "FREE / CAMERA");
        return true;
    }

    void StandaloneCameraRuntime::TickDomain(float dt, CommandContext context) noexcept
    {
        if (!active_ && Cinema::Compat::PartySheetHud::Owned()) Cinema::Compat::PartySheetHud::Reconcile(false);
        // Pending native package cleanup remains pumpable after full Cinema exit.
        auto* behaviorUi=RE::UI::GetSingleton();
        const bool playerBehaviorBefore=Control::ActorBehaviorRuntime::GetSingleton().PlayerIdleRequested();
        Control::ActorBehaviorRuntime::GetSingleton().Tick(active_&&uiVisible_&&pointerMode_&&
            !(behaviorUi&&behaviorUi->IsMenuOpen(RE::Console::MENU_NAME)));
        Control::ActorBehaviorRuntime::GetSingleton().AdvanceMovement(dt);
        if(active_&&playerBehaviorBefore!=Control::ActorBehaviorRuntime::GetSingleton().PlayerIdleRequested())ApplyControlState();
        const auto accepted=Control::ActorBehaviorRuntime::GetSingleton().TakePlayerLoadDoorAccepted();
        if(accepted.valid&&active_&&!externalScene_){
            (void)ArmCellTransferResume(Control::CellTransferResumePolicy::Kind::PlayerLoadDoor,
                accepted.sourceCell,accepted.doorReference);
        }
        TickCellTransferResume(context);
        if (!active_) return;
        if(cameraCueTimeline_.running){
            if(externalScene_||deferredNativeClose_||
               context.runtime.Snapshot().identity.sessionId!=cameraCueSession_){
                spdlog::warn("CINEMA_TIMELINE action=ABORT reason=SESSION_CHANGED slot={} nonce={}",
                             cameraCueTimeline_.activeSlot,cameraCueNonce_);
                cameraCueTimeline_.Stop();
                Cinema::Skyrim::PlayerCameraBackend::GetSingleton().ClearTimelinePose(cameraCueRestorePose_);
                cameraCueSession_=0;
                cameraCueNonce_=0;
            } else {
                const auto priorSlot=cameraCueTimeline_.activeSlot;
                const auto ms=std::isfinite(dt)&&dt>0.0F?
                    static_cast<std::uint32_t>(std::clamp(dt*1000.0F,0.0F,100.0F)):0U;
                const auto cue=cameraCueTimeline_.Advance(ms);
                if(cue){
                    const auto mode=*cue==Cinema::Timeline::Mode::Orbit?
                        Cinema::Camera::CameraModeKind::Orbit:Cinema::Camera::CameraModeKind::Drone;
                    SwitchInternal(mode,context);
                    spdlog::info("CINEMA_TIMELINE action=CUE slot={} nonce={} atMs={} mode={}",
                                 priorSlot,cameraCueNonce_,cameraCueTimeline_.elapsedMs,
                                 mode==Cinema::Camera::CameraModeKind::Orbit?"ORBIT":"DRONE");
                }
                if(cameraCueTimeline_.running){
                    auto& backend=Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
                    if(const auto pose=cameraCueTimeline_.EvaluatePose(cameraCueTimeline_.elapsedMs))
                        (void)backend.SetTimelinePose(*pose);
                }
                if(!cameraCueTimeline_.running){
                    // Restore the exact pre-Timeline camera/input mode, including
                    // Orbit pointer ownership. Never strand the user in Drone.
                    SwitchInternal(cameraCueRestoreMode_,context);
                    Cinema::Skyrim::PlayerCameraBackend::GetSingleton().ClearTimelinePose(cameraCueRestorePose_);
                    spdlog::info("CINEMA_TIMELINE action=RESTORE mode={} slot={} nonce={}",
                                 CameraModeName(requestedMode_),priorSlot,cameraCueNonce_);
                    spdlog::info("CINEMA_TIMELINE action=COMPLETED slot={} nonce={}",
                                 priorSlot,cameraCueNonce_);
                    Cinema::Public::PublicApiService::GetSingleton().PublishProviderEvent(
                        CinemaAPI::V1::EventType::TimelineSlotCompleted,
                        cameraCueSession_,cameraCueNonce_,priorSlot);
                    cameraCueSession_=0;
                    cameraCueNonce_=0;
                }
            }
        }
        // Provider editor hold: tell the provider when the Pose Editor / Dope Sheet owns
        // the playing clip so it can keep its own scene from advancing (OStim auto mode).
        // Edge-driven, plus a slow heartbeat while open so a late-attaching or re-enabled
        // provider converges. Providers that do not know event 12 ignore it.
        {
            static std::uint64_t heldSession=0;
            static ULONGLONG heartbeatAt=0;
            constexpr auto kEditorHoldEvent=static_cast<CinemaAPI::V1::EventType>(12U);
            const bool editorOpen=externalScene_&&providerSessionId_!=0&&
                Cinema::Control::ActorPoseRuntime::GetSingleton().EditorOpen();
            if(Cinema::Control::providerEditorInputHeld.exchange(editorOpen,std::memory_order_acq_rel)!=editorOpen)
                spdlog::info("CINEMA_PROVIDER_EDITOR input={}",editorOpen?"HELD_PROVIDER_KEYS_BLOCKED":"RELEASED");
            const auto cinemaSession=context.runtime.Snapshot().identity.sessionId;
            auto& publicApi=Cinema::Public::PublicApiService::GetSingleton();
            if(heldSession!=0&&(!editorOpen||heldSession!=providerSessionId_)){
                publicApi.PublishProviderEvent(kEditorHoldEvent,cinemaSession,heldSession,0ULL);
                spdlog::info("CINEMA_PROVIDER_EDITOR hold=RELEASED providerSession={}",heldSession);
                Cinema::Control::ProviderClockDisarm("EDITOR_HOLD_RELEASED");
                heldSession=0;heartbeatAt=0;
            }
            if(editorOpen){
                Cinema::Control::ProviderClockTouch(); // per-update liveness for the provider clip clock
                const auto nowMs=::GetTickCount64();
                if(heldSession==0){
                    heldSession=providerSessionId_;heartbeatAt=nowMs+500ULL;
                    publicApi.PublishProviderEvent(kEditorHoldEvent,cinemaSession,heldSession,1ULL);
                    spdlog::info("CINEMA_PROVIDER_EDITOR hold=ACQUIRED providerSession={}",heldSession);
                }else if(nowMs>=heartbeatAt){
                    heartbeatAt=nowMs+500ULL;
                    publicApi.PublishProviderEvent(kEditorHoldEvent,cinemaSession,heldSession,1ULL);
                }
            }
        }
        if(deferredNativeClose_){
            auto& behavior=Control::ActorBehaviorRuntime::GetSingleton();
            const bool pending=behavior.PlayerNativeFurnitureExitPending();
            if(!pending){
                deferredNativeClose_=false;
                spdlog::info("M1_CAMERA_EXIT_HANDOFF state=FURNITURE_GETUP_FINISHED elapsedMs={} nativeTfc={} next=REQUEST_END",
                    ::GetTickCount64()-deferredNativeCloseAt_,
                    RE::PlayerCamera::GetSingleton()&&RE::PlayerCamera::GetSingleton()->IsInFreeCameraMode());
                deferredNativeCloseAt_=0;
                RequestClose(context);return;
            }
            if(::GetTickCount64()-deferredNativeCloseAt_>=18000ULL){
                deferredNativeClose_=false;deferredNativeCloseAt_=0;
                spdlog::error("M1_CAMERA_EXIT_HANDOFF state=FURNITURE_GETUP_STALLED action=CANCEL_CLOSE_RETAIN_CINEMA noForcedTfcEnd=1");
                Bump("GET UP UNCONFIRMED / CINEMA STAYS ACTIVE");
                return;
            }
            // Native Player furniture driver continues under TFC until the
            // actual sit/stand graph and ToPos/FromPos flags have retired.
            return;
        }
        RefreshUiVisibility();
        PollMovementCameraHost(context);
        PollFirstPersonExit(context);
        // HF14A19R7: Player yaw/pitch remains Skyrim-native. Cinema layers only
        // Q/E roll plus selective head/headgear self-cull and third-person body
        // presence; no Player yaw/pitch reconstruction or body rotation takeover.
        TickPlayerPov(context, dt);
        Cinema::Control::ActorControlRuntime::GetSingleton().Tick(dt);
        Cinema::Control::DialoguePlayerRuntime::GetSingleton().Tick(active_, externalScene_,
            Cinema::Control::WorldTimeLeaseManager::GetSingleton().Paused());
        Cinema::Control::FaceEditorRuntime::GetSingleton().Tick(dt);
        Cinema::Control::AnimationPlayerRuntime::GetSingleton().Tick(dt);
        Cinema::Control::GameplayAnimation::Poll();
        auto* editorUi = RE::UI::GetSingleton();
        Cinema::Control::BodyMorphRuntime::GetSingleton().Tick(active_,externalScene_,uiVisible_ && pointerMode_ &&
            !(RE::UI::GetSingleton() && RE::UI::GetSingleton()->IsMenuOpen(RE::Console::MENU_NAME)));
        Cinema::Control::EquipmentRuntime::GetSingleton().Tick(active_, externalScene_, uiVisible_ && pointerMode_ &&
            !(editorUi && editorUi->IsMenuOpen(RE::Console::MENU_NAME)));
        Cinema::Control::ActorPlacementRuntime::GetSingleton().Tick(uiVisible_ && pointerMode_ &&
            !(editorUi && editorUi->IsMenuOpen(RE::Console::MENU_NAME)));

        Cinema::Control::WorldAudioRuntime::GetSingleton().Tick(
            Cinema::Control::WorldTimeLeaseManager::GetSingleton().Paused());
        Cinema::Control::WorldFxRuntime::GetSingleton().Tick();

        auto& tfc = Cinema::Host::CinemaTFCHost::GetSingleton();
        auto& ffc = Cinema::Compat::FreeFlyCamAdapter::GetSingleton();
        // HF6: Auto Rotation is an Orbit-host automation channel. It renders only
        // after the physical camera host has fully ACKed ACTIVE. Never publish a
        // local orientation delta across the TFC <-> ThirdPerson handoff window.
        const bool autoRotationHostStable = movementHostTransition_ == MovementHostTransition::None;
        const bool autoRotationEligible =
            requestedMode_ == Cinema::Camera::CameraModeKind::Orbit &&
            !ffc.ExternalActive() && !firstPersonActive_ && !firstPersonExitPending_ &&
            playerPovTransition_ == PlayerPovTransition::None && autoRotationHostStable;
        Cinema::Skyrim::ThirdPersonRollHook::SetAutoRotationRenderEnabled(autoRotationEligible);
        const bool unexpectedEnd = tfc.ConsumeUnexpectedEnd();

        // OStim owns native TFC shutdown. ThreadEnded only publishes an
        // EndExternalScene command; Cinema must wait until the native camera
        // actually leaves FreeCameraState before committing terminal cleanup.
        // Treat that observed End as normal completion instead of the generic
        // "host disappeared" fault used by Standalone Cinema.
        if (externalScene_ && providerEndPending_) {
            auto* camera = RE::PlayerCamera::GetSingleton();
            const bool nativeEnded = unexpectedEnd || !camera || !camera->IsInFreeCameraMode();
            if (nativeEnded) {
                spdlog::info(
                    "M1_PROVIDER END providerSession={} nativeTfcObservedEnd=1 terminal=NORMAL noToggle=1",
                    providerSessionId_);
                context.terminal.Request(TerminalReason::NormalCompletion);
            }
            return;
        }

        const bool nativePlayerFirstPersonHandoff = firstPersonActive_ && !musePovActive_;
        if (unexpectedEnd && !ffc.ExternalActive() && !nativePlayerFirstPersonHandoff && !firstPersonExitPending_) {
            if (externalScene_ && !providerEndPending_ &&
                requestedMode_ != Cinema::Camera::CameraModeKind::ExternalFree &&
                (requestedMode_ != Cinema::Camera::CameraModeKind::FirstPerson || musePovActive_)) {
                const auto runtimeForRecovery = context.runtime.Snapshot();
                if (providerHostRecoveryCount_ >= kProviderHostRecoveryMax) {
                    spdlog::error(
                        "M1_PROVIDER hostRecovery=FAILED providerSession={} count={} reason=retry-budget-exhausted",
                        providerSessionId_, providerHostRecoveryCount_);
                    context.terminal.Request(TerminalReason::Fault);
                    return;
                }
                providerHostRecovering_ = true;
                providerHostRecoveryDeadlineMs_ = ::GetTickCount64() + 400ULL;
                ++providerHostRecoveryCount_;
                if (!tfc.ArmExternalRecovery(runtimeForRecovery.identity, context.tickCount)) {
                    spdlog::error(
                        "M1_PROVIDER hostRecovery=FAILED providerSession={} count={} reason=arm-failed",
                        providerSessionId_, providerHostRecoveryCount_);
                    context.terminal.Request(TerminalReason::Fault);
                    return;
                }
                spdlog::warn(
                    "M1_PROVIDER hostRecovery=BEGIN providerSession={} count={} session={} preserveProvider=1 preserveUiIntent={} preserveInputLease=1",
                    providerSessionId_, providerHostRecoveryCount_, runtimeForRecovery.identity.sessionId, uiVisible_ ? 1 : 0);
            } else {
                context.terminal.Request(TerminalReason::Fault);
                return;
            }
        }

        // External providers such as OStim normally open native TFC after
        // their ThreadStarted callback. When the user's OStim configuration
        // disables that native FreeCam begin, fall back to Cinema's own TFC
        // host after a short grace period. The HostCoordinator start request
        // is already armed; this call only creates the physical host.
        if (externalScene_ && externalHostFallbackDeadlineMs_ != 0 &&
            ::GetTickCount64() >= externalHostFallbackDeadlineMs_) {
            const auto runtimeBeforeFallback = context.runtime.Snapshot();
            auto* camera = RE::PlayerCamera::GetSingleton();
            if (runtimeBeforeFallback.state == SessionState::Opening && tfc.BeginArmed() &&
                camera && !camera->IsInFreeCameraMode()) {
                externalHostFallbackDeadlineMs_ = 0;
                if (!tfc.Start(runtimeBeforeFallback.identity, context.tickCount)) {
                    spdlog::error(
                        "M1_PROVIDER hostFallback=FAILED providerSession={} tick={}",
                        providerSessionId_, context.tickCount);
                    context.terminal.Request(TerminalReason::Fault);
                    return;
                }
                spdlog::info(
                    "M1_PROVIDER hostFallback=CINEMA_TFC providerSession={} tick={} reason=no-external-begin",
                    providerSessionId_, context.tickCount);
            } else if (camera && camera->IsInFreeCameraMode()) {
                // The external Begin happened between HostCoordinator::Advance
                // and this domain tick. ObserveBegin will commit it next tick.
                externalHostFallbackDeadlineMs_ = 0;
            }
        }

        // A provider thread is the external-scene lifecycle authority. Losing
        // the physical TFC host mid-thread is therefore a recoverable camera-host
        // interruption, not scene termination. Give the provider a short chance
        // to recreate native TFC; if it does not, rebuild only the physical host
        // under the same Cinema/provider session and writer epoch.
        if (providerHostRecovering_) {
            const auto runtimeForRecovery = context.runtime.Snapshot();
            auto* camera = RE::PlayerCamera::GetSingleton();
            if (camera && camera->IsInFreeCameraMode()) {
                if (!tfc.OwnsNativeTfc() && !tfc.AdoptRecovery(runtimeForRecovery.identity, context.tickCount)) {
                    spdlog::error(
                        "M1_PROVIDER hostRecovery=FAILED providerSession={} count={} reason=adopt-failed",
                        providerSessionId_, providerHostRecoveryCount_);
                    context.terminal.Request(TerminalReason::Fault);
                    return;
                }
                providerHostRecovering_ = false;
                providerHostRecoveryDeadlineMs_ = 0;
                spdlog::info(
                    "M1_PROVIDER hostRecovery=ADOPTED providerSession={} count={} session={} sameSession=1 uiIntentPreserved={}",
                    providerSessionId_, providerHostRecoveryCount_, runtimeForRecovery.identity.sessionId, uiVisible_ ? 1 : 0);
            } else if (providerHostRecoveryDeadlineMs_ != 0 && ::GetTickCount64() >= providerHostRecoveryDeadlineMs_) {
                providerHostRecoveryDeadlineMs_ = 0;
                if (!tfc.StartRecovery(runtimeForRecovery.identity, context.tickCount)) {
                    spdlog::error(
                        "M1_PROVIDER hostRecovery=FAILED providerSession={} count={} reason=fallback-start-failed",
                        providerSessionId_, providerHostRecoveryCount_);
                    context.terminal.Request(TerminalReason::Fault);
                    return;
                }
                providerHostRecovering_ = false;
                spdlog::info(
                    "M1_PROVIDER hostRecovery=FALLBACK providerSession={} count={} session={} sameSession=1 uiIntentPreserved={}",
                    providerSessionId_, providerHostRecoveryCount_, runtimeForRecovery.identity.sessionId, uiVisible_ ? 1 : 0);
            }
        }

        ActivateExternalAuthorityIfReady(context);

        Cinema::Control::ControlLeaseManager::GetSingleton().Reassert();
        // Provider UI sinks can appear after provider Begin (OStim Prism starts
        // listening after its DOM/UI initialization). Refresh only from this
        // safe main-thread domain tick; never while BSInputDeviceManager is
        // actively notifying InputEvent sinks.
        // Reassert both input authorities on the safe main-thread tick.
        // R20 closes the second late-registration window: even if another mod
        // appends/reorders BSInputDeviceManager sinks after Cinema registration,
        // the exclusive gateway is restored to sink index 0 before the next poll.
        (void)Cinema::Input::InputRouter::GetSingleton().RefreshExclusiveGatewayAuthority();
        // Keep Cinema outermost at the pre-dispatch callsite as well if a
        // late-loaded wrapper rewrites PollInputDevices + 0x7B.
        Cinema::Input::InputDispatchFirewall::GetSingleton().Refresh();
        Cinema::Input::InputRouter::GetSingleton().RefreshExternalProviderReplayTargets();
        Cinema::Input::InputRouter::GetSingleton().TickExternalProviderKeyboardFallback();
        const auto runtime = context.runtime.Snapshot();
        auto& backend = Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
        if (providerHostRecovering_) {
            // Keep the physical input lease, but drain accumulated mouse/wheel
            // deltas while no TFC host exists so recovery cannot apply a burst
            // of stale camera motion on the first recovered frame.
            (void)Cinema::Input::InputRouter::GetSingleton().ConsumeCameraFrame();
        }
        if (runtime.state == SessionState::Running && runtime.writerActive && !providerHostRecovering_ && musePovActive_) {
            TickMusePov(context, dt);
            Cinema::Control::WorldLightingRuntime::GetSingleton().Tick();
            Cinema::Control::WorldMarkerRuntime::GetSingleton().Tick();
            Cinema::Control::WorldTeleportRuntime::GetSingleton().Tick();
        Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().Tick(uiVisible_ && pointerMode_);
            return;
        }
        if (runtime.state == SessionState::Running && runtime.writerActive && !providerHostRecovering_ &&
            playerPovTransition_ == PlayerPovTransition::None &&
            requestedMode_ != Cinema::Camera::CameraModeKind::ExternalFree &&
            requestedMode_ != Cinema::Camera::CameraModeKind::FirstPerson) {
            const auto settings = Cinema::Settings::SettingsStore::GetSingleton().Snapshot();
            auto* ui = RE::UI::GetSingleton();
            const bool consoleModal = ui && ui->IsMenuOpen("Console");

            Cinema::Skyrim::ThirdPersonRollHook::TickAutoRotation(
                autoMotion_.rotationX, autoMotion_.rotationY, settings.camera.autoRotationRadiansPerSecond, dt,
                autoRotationEligible && !consoleModal);
            const auto autoRotationBasis = Cinema::Skyrim::ThirdPersonRollHook::AutoRotationAngles();
            const auto consumeCameraFrameWithRenderBasis = [&]() noexcept {
                auto frame = Cinema::Input::InputRouter::GetSingleton().ConsumeCameraFrame();
                frame.renderLocalRotationActive = autoRotationBasis.renderEnabled;
                frame.renderLocalYaw = autoRotationBasis.renderEnabled ? autoRotationBasis.yaw : 0.0F;
                frame.renderLocalPitch = autoRotationBasis.renderEnabled ? autoRotationBasis.pitch : 0.0F;
                return frame;
            };

            if (movementGameplayHostActive_) {
                // BF25K retains the BF25I real AnimCam host: movement/animation stays entirely in
                // Vanilla PlayerControls. Manual camera input and Auto Motion are
                // transported only through ThirdPersonState local rotation/offset/
                // zoom/FOV ownership. PlayerCameraBackend remains revoked so the
                // BF21/BF23 world-pose writer conflict cannot recur.
                if (!consoleModal) {
                    Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().ApplyCameraFrame(
                        consumeCameraFrameWithRenderBasis(),
                        settings.camera, autoMotion_,
                        requestedMode_ == Cinema::Camera::CameraModeKind::Orbit,
                        runtime.identity.sceneEpoch, dt);
                } else {
                    (void)Cinema::Input::InputRouter::GetSingleton().ConsumeCameraFrame();
                }
            } else if (movementHostTransition_ == MovementHostTransition::None ||
                       movementHostTransition_ == MovementHostTransition::AwaitTfcBegin) {
                if (!backend.WriterActive()) backend.AcquireWriter(runtime.identity);
                backend.SetRequestedMode(requestedMode_);
                backend.SetAutoMotion(autoMotion_);
                backend.SetOrbitAutoRotation(Cinema::Camera::AutoMotionDirection::Off, Cinema::Camera::AutoMotionDirection::Off);
                backend.SetDroneTracking(droneTracking_);

                if (consoleModal) {
                    backend.SetFrameInput({}, settings.camera);
                } else {
                    backend.SetFrameInput(consumeCameraFrameWithRenderBasis(), settings.camera);
                    backend.TickRealtime(dt);
                }
            } else {
                // Physical host is between TFC and ThirdPerson. Drain camera
                // deltas so no stale RMB/MMB burst is replayed after handoff.
                (void)Cinema::Input::InputRouter::GetSingleton().ConsumeCameraFrame();
            }
        }
        // R47 Lighting is session-owned and UI-lifetime independent. Tick after
        // camera hosts so the emitter follows the final rendered camera pose.
        Cinema::Control::WorldLightingRuntime::GetSingleton().Tick();
        Cinema::Control::WorldMarkerRuntime::GetSingleton().Tick();
        Cinema::Control::WorldTeleportRuntime::GetSingleton().Tick();
        Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().Tick(uiVisible_ && pointerMode_);

        // R45P3C Pose presentation is also frame-owned, not UI-snapshot-owned
        // and not conditional on a post-animation/headtracking callback.
        auto& posePresentation = Cinema::Control::ActorPoseRuntime::GetSingleton();
        posePresentation.TickPresentation();
        // The actual native editor state is the transition authority, whether
        // the command was a direct toggle, animation edit, or async import.
        // One reconciliation on the edge, not a second write pass every frame.
        if (!externalScene_)
            UiMovieVisibilityLease::Get().ReconcilePosePresentation(posePresentation.EditorOpen());
    }

    void StandaloneCameraRuntime::RevokeWriterForTerminal() noexcept
    {
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().RevokeWriter();
    }

    void StandaloneCameraRuntime::ReleaseOwnedResourcesForTerminal() noexcept
    {
        Cinema::Control::GameplayAnimation::Cancel(true);
        const bool wasExternalScene = externalScene_;
        const auto endedProviderSession = providerSessionId_;
        const auto endedCinemaSession = Cinema::Runtime::MainThreadEventPump::GetSingleton().Snapshot().runtime.identity.sessionId;

        auto& ffc = Cinema::Compat::FreeFlyCamAdapter::GetSingleton();
        if (ffc.ExternalActive()) {
            (void)ffc.ExitExternalFree();
        }
        ffc.SetCinemaLifecycleOwnership(true);
        Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().Restore();
        const bool providerTerminalHandoff = wasExternalScene && providerEndPending_;
        // R45B3R: the default file sink flushes on WARNING, not INFO.
        // Preserve discrete, durable cleanup checkpoints to distinguish a
        // normal early game exit from an interrupted native cleanup. This
        // does not call any camera/actor/gameplay writers.
        const auto terminalCheckpoint=[&](const char* stage) noexcept {
            spdlog::info("M1_TERMINAL_CLEANUP checkpoint={} session={} provider={} host=CINEMA_GUARDED",
                stage,endedCinemaSession,endedProviderSession);
            if(auto logger=spdlog::default_logger())logger->flush();
        };
        terminalCheckpoint("BEGIN");
        // R45DP1: voice/lip ends before face and actor ownership handback.
        Cinema::Control::DialoguePlayerRuntime::GetSingleton().Release();
        // R45A7: placement leases end with Cinema, before actor/control ownership
        // is handed back. Begin's defensive cleanup cannot own the prior exit.
        spdlog::info("M1_ACTOR_PLACEMENT cleanup=TERMINAL session={} providerSession={} providerHandoff={}",
            endedCinemaSession, endedProviderSession, providerTerminalHandoff);
        Cinema::Control::BodyMorphRuntime::GetSingleton().Release();
        terminalCheckpoint("AFTER_BODY_MORPH");
        Cinema::Control::EquipmentRuntime::GetSingleton().Release();
        terminalCheckpoint("AFTER_EQUIPMENT");
        Cinema::Control::ActorBehaviorRuntime::GetSingleton().QuiesceMovement();
        terminalCheckpoint("AFTER_BEHAVIOR_QUIESCE");
        Cinema::Control::ActorPlacementRuntime::GetSingleton().Release();
        terminalCheckpoint("AFTER_ACTOR_PLACEMENT");
        Cinema::Control::ActorBehaviorRuntime::GetSingleton().Release();
        terminalCheckpoint("AFTER_ACTOR_BEHAVIOR");
        Cinema::Control::ActorControlRuntime::GetSingleton().Release(providerTerminalHandoff);
        // R45P3B: Pose presentation and manual bone deltas are session-owned.
        // Terminal cleanup must retire both even when the Cinema menu is already hidden.
        Cinema::Control::ActorPoseRuntime::GetSingleton().Release();
        // Face Editor owns only explicitly touched FaceGen channels. Unlike the
        // OStim headtracking graph bridge, there is no provider-side unlock that
        // is guaranteed to restore these values for us. Always run cooperative
        // per-channel cleanup; ReleaseBound() preserves a foreign value whenever
        // the current channel no longer matches Cinema's last write.
        Cinema::Control::FaceEditorRuntime::GetSingleton().Release(false);
        Cinema::Control::AnimationPlayerRuntime::GetSingleton().Release();
        Cinema::Compat::SmoothCamCompat::GetSingleton().ReleaseCameraControl();
        Cinema::Compat::TDMCompat::GetSingleton().ReleaseAllCinemaAuthority();
        playerPovTdmHeadtrackingLeaseOwned_ = false;
        Cinema::Host::GameplayCameraHost::GetSingleton().ForceRelease();
        Cinema::Host::CinemaTFCHost::GetSingleton().ForceRelease();
        Cinema::Host::PlayerFirstPersonHost::GetSingleton().ForceRelease();
        terminalCheckpoint("AFTER_NATIVE_HOSTS");
        // The native camera hosts have ended. Retire the exclusive input
        // firewall NOW, ahead of presentation/visibility cleanup. A popup or
        // third-party UI teardown must never strand Skyrim with default-deny.
        Cinema::Input::InputRouter::GetSingleton().SetNativePlayerPovLook(false);
        Cinema::Input::InputRouter::GetSingleton().ConfigureSession(
            false,false,Cinema::Camera::CameraModeKind::Orbit);
        Cinema::Input::InputRouter::GetSingleton().ConfigureExternalControls(false,{});
        Cinema::Input::HotkeyQuarantine::GetSingleton().ClearTrustedPollingModules();
        Cinema::Input::InputRouter::GetSingleton().CancelRebind();
        terminalCheckpoint("AFTER_INPUT_RELEASE");
        movementGameplayHostActive_ = false;
        movementHostTransition_ = MovementHostTransition::None;
        playerPovTransition_ = PlayerPovTransition::None;
        playerPovSourceGameplay_ = false;
        playerPovResumeGameplay_ = false;

        // OStim/native TFC pairs PushInputContext(kTFCMode) with their TFC
        // toggle. If an external camera stack leaves that context behind after
        // FreeCameraState is already gone, Skyrim keeps look/pointer routing in
        // TFC semantics even though Cinema has released its own input lease.
        // Only scrub a context that was actually observed during this external
        // provider session, and only once FreeCamera is physically inactive.
        const auto tfcContextBefore = CountTfcInputContext();
        const bool adoptedExternalNativeTfc =
            (externalSceneFlags_ & CinemaAPI::V1::EXTERNAL_SCENE_ADOPT_NATIVE_TFC) != 0;
        std::uint32_t tfcContextScrubbed = 0;
        if (wasExternalScene && adoptedExternalNativeTfc && providerTfcContextDepthObserved_ > 0) {
            tfcContextScrubbed = ScrubStaleTfcInputContext(providerTfcContextDepthObserved_);
        }
        const auto tfcContextAfter = CountTfcInputContext();
        if (wasExternalScene) {
            auto* controls = RE::ControlMap::GetSingleton();
            auto* camera = RE::PlayerCamera::GetSingleton();
            spdlog::info(
                "M1_PROVIDER CLEANUP_CONTEXT providerSession={} adoptedExternalTfc={} observedDepth={} before={} scrubbed={} after={} freeCam={} movementEnabled={} lookingEnabled={} menuEnabled={}",
                endedProviderSession, adoptedExternalNativeTfc ? 1 : 0, providerTfcContextDepthObserved_, tfcContextBefore, tfcContextScrubbed, tfcContextAfter,
                (camera && camera->IsInFreeCameraMode()) ? 1 : 0,
                controls && controls->IsMovementControlsEnabled() ? 1 : 0,
                controls && controls->IsLookingControlsEnabled() ? 1 : 0,
                controls && controls->IsMenuControlsEnabled() ? 1 : 0);
        }

        // Retire orientation immediately, select the native exit camera, then
        // restore the render-body parent/visibility snapshot. This ordering avoids
        // exposing a restored head/body to the departing eye camera.
        Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonPovOrientation();
        RestorePovNearDistance();
        if (firstPersonUsed_) {
            if (auto* camera = RE::PlayerCamera::GetSingleton()) {
                if (entryWasFirstPerson_) (void)camera->ForceFirstPerson();
                else (void)camera->ForceThirdPerson();
            }
        }
        Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonBodyBridge();
        Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovEyeCamera();
        playerPovEyeCameraPrepared_ = false;
        RestoreMusePovSelfOcclusionGuard();
        RestorePlayerPovBodyVisibilityGuard();
        // R42 WORLD Audio is a session-owned presentation lease. Retire all
        // Cinema-owned sound handles before the pre-existing control/time/input
        // teardown order proceeds unchanged.
        Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().Release();
        Cinema::Control::WorldTeleportRuntime::GetSingleton().Release();
        Cinema::Control::WorldMarkerRuntime::GetSingleton().Release();
        Cinema::Control::WorldLightingRuntime::GetSingleton().Release();
        Cinema::Control::WorldFxRuntime::GetSingleton().Release();
        Cinema::Control::WorldEnvironmentRuntime::GetSingleton().Release();
        Cinema::Control::WorldAudioRuntime::GetSingleton().Release();
        Cinema::Control::ControlLeaseManager::GetSingleton().ReleaseAll();
        Cinema::Control::WorldTimeLeaseManager::GetSingleton().Release();
        Cinema::Control::ScenePassiveRuntime::GetSingleton().Release();
        // Input lease was released immediately after AFTER_NATIVE_HOSTS,
        // before long-running presentation/UI restoration work above.
        Cinema::UI::CinemaMenu::SetPointerActive(false);
        Cinema::UI::CinemaMenu::Hide();
        RestoreUiVisibility();
        terminalCheckpoint("AFTER_HUD_RESTORE");
        Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonPovOrientation();
        Cinema::Skyrim::ThirdPersonRollHook::ClearFirstPersonBodyBridge();
        playerPovRoll_ = 0.0F;
        playerPovRollTraceCount_ = 0;
        Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovRenderRoll();
        ClearPlayerPovHeadtrack("TERMINAL");
        Cinema::Skyrim::ThirdPersonRollHook::ClearPlayerPovEyeCamera();
        playerPovEyeCameraPrepared_ = false;
        ReleaseMusePovHeadtrack();
        RestoreMusePovSelfOcclusionGuard();
        RestorePlayerPovBodyVisibilityGuard();
        RestorePovNearDistance();
        Cinema::Focus::FocusResolver::GetSingleton().ResetPlayerSpine2();
        active_ = false;
        if(cameraCueTimeline_.running)
            spdlog::info("CINEMA_TIMELINE action=ABORT reason=SESSION_END slot={} nonce={}",
                         cameraCueTimeline_.activeSlot,cameraCueNonce_);
        cameraCueTimeline_.Stop();
        Cinema::Skyrim::PlayerCameraBackend::GetSingleton().ClearTimelinePose();
        cameraCueRestorePose_={};
        cameraCueSession_=0;
        cameraCueNonce_=0;
        btsEditorPointerLease_=false;
        btsEditorRestorePointer_=false;
        btsEditorSession_=0;
        pointerMode_ = false;
        uiVisible_ = true; vanillaUiVisible_ = true; modsUiVisible_ = true; cleanView_ = false;
        ResetAutoMotion();
        slowMotion_ = false;
        droneTracking_ = false;
        ResetAutoRotation();
        firstPersonEnterPending_ = false;
        firstPersonActive_ = false;
        musePovActive_ = false;
        musePovActorFormId_ = 0;
        musePovActorLabel_ = "None";
        musePovLookYaw_ = 0.0F;
        musePovLookPitch_ = 0.0F;
        musePovLookRoll_ = 0.0F;
        musePovFovDegrees_ = 80.0F;
        musePovCollisionOffsetX_ = 0.0F;
        musePovCollisionOffsetY_ = 0.0F;
        musePovCollisionOffsetZ_ = 0.0F;
        musePovCollisionLatched_ = false;
        musePovCollisionTraceCount_ = 0;
        musePovInputTraceCount_ = 0;
        playerPovRoll_ = 0.0F;
        playerPovRollTraceCount_ = 0;
        playerPovHeadtrackActive_ = false;
        playerPovHeadtrackActorFormId_ = 0;
        playerPovHeadtrackActorLabel_ = "None";
        playerPovHeadtrackNode_ = Cinema::Control::ActorHeadLookTargetNode::Eyes;
        playerPovHeadtrackTraceCount_ = 0;
        firstPersonExitPending_ = false;
        firstPersonExitTarget_ = Cinema::Camera::CameraModeKind::Orbit;
        firstPersonExitDeadlineMs_ = 0;
        firstPersonExitThirdPersonObserved_ = false;
        firstPersonExitThirdPersonStableSamples_ = 0;
        firstPersonExitThirdPersonObservedMs_ = 0;
        firstPersonUsed_ = false;
        entryWasFirstPerson_ = false;
        settingsOpen_ = false;
        pickArmed_ = false;
        pairPickSlot_ = -1;
        nearbyOpen_ = false;
        nearbyChooserPurpose_ = NearbyChooserPurpose::None;
        nearbyCount_ = 0;
        nearbyFormIds_.fill(0);
        nearbyNames_.fill(std::string{});
        nearbyDistances_.fill(0.0F);
        externalEnterPending_ = externalExitPending_ = externalClosePending_ = false;
        externalScene_ = false;
        providerEndPending_ = false;
        providerHostRecovering_ = false;
        providerAuthorityReady_ = false;
        providerSessionId_ = 0;
        ClearProviderCapture();
        externalSceneFlags_ = 0;
        externalActorCount_ = 0;
        externalActorFormIds_.fill(0);
        externalHostFallbackDeadlineMs_ = 0;
        providerHostRecoveryDeadlineMs_ = 0;
        providerHostRecoveryCount_ = 0;
        providerTfcContextDepthObserved_ = 0;
        externalControls_ = {};
        requestedMode_ = Cinema::Camera::CameraModeKind::Orbit;
        lastInternalMode_ = requestedMode_;
        controlState_.Reset();
        Bump("IDLE");

        if (wasExternalScene && endedProviderSession != 0) {
            Cinema::Public::PublicApiService::GetSingleton().PublishProviderEvent(
                CinemaAPI::V1::EventType::ProviderSessionEnded,
                endedCinemaSession,
                endedProviderSession);
            spdlog::info(
                "M1_PROVIDER CLEANUP providerSession={} zeroOwnership=1",
                endedProviderSession);
        }
        terminalCheckpoint("COMPLETE");
    }

    Cinema::Diagnostics::DomainResourceSnapshot StandaloneCameraRuntime::ResourceSnapshot() const noexcept
    {
        Cinema::Diagnostics::DomainResourceSnapshot out{};
        const auto& controls = Cinema::Control::ControlLeaseManager::GetSingleton();
        out.playerMask = controls.MovementMask();
        out.combatMask = controls.CombatMask();
        out.pointerRequestToken = active_ && pointerMode_ && (!externalScene_ || providerAuthorityReady_) ? 1 : 0;
        out.worldTimeLeaseCount = Cinema::Control::WorldTimeLeaseManager::GetSingleton().OwnsLease() ? 1 : 0;
        out.appearanceLeaseCount = Cinema::Control::DialoguePlayerRuntime::GetSingleton().OwnedLeaseCount();
        out.editorOverlayToken = Cinema::Compat::PartySheetHud::Owned() ? 1 : 0;
        out.compatPatchToken = Cinema::Compat::FreeFlyCamAdapter::GetSingleton().CompatToken();
        out.cameraWriterToken = Cinema::Skyrim::PlayerCameraBackend::GetSingleton().WriterToken();
        return out;
    }

    bool StandaloneCameraRuntime::SaveQuickScene() noexcept
    {
        if(!active_||externalScene_||firstPersonActive_||musePovActive_||
           movementGameplayHostActive_||deferredNativeClose_){
            Bump("QUICK SCENE / USE ORBIT OR DRONE");return false;
        }
        auto& backend=Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
        auto* player=RE::PlayerCharacter::GetSingleton();
        auto* clock=RE::Calendar::GetSingleton();
        const auto* cell=player?player->GetParentCell():nullptr;
        if(!backend.WriterActive()||!cell||!clock){
            Bump("QUICK SCENE / CAMERA OR CELL NOT READY");return false;
        }
        Cinema::Control::QuickSceneData data{};
        data.camera=backend.CommittedPose();
        data.cellId=cell->GetFormID();
        data.worldId=player->GetWorldspace()?player->GetWorldspace()->GetFormID():0U;
        const auto* focused=Cinema::Focus::FocusResolver::GetSingleton().ControlledActor();
        data.focusActorId=focused?focused->GetFormID():0U;
        data.clockMinute=Cinema::Control::EnvironmentPolicy::SliderMinuteFromHour(clock->GetHour());
        const auto* sky=RE::Sky::GetSingleton();
        const RE::TESWeather* w=sky?(sky->overrideWeather?sky->overrideWeather:sky->currentWeather):nullptr;
        if(w){
            data.weatherId=w->GetFormID();
            if(auto* f=w->GetFile(0)){
                const auto name=f->GetFilename();
                if(!name.empty())data.weatherPlugin=std::string(name);
            }
        }
        const auto fx=Cinema::Control::WorldFxRuntime::GetSingleton().Snapshot();
        data.dofEnabled=fx.dofEnabled?1U:0U;
        data.blurPermille=fx.blurPermille;
        data.rangePermille=fx.rangePermille;
        data.manualPermille=fx.manualPermille;
        data.focusTargetKind=static_cast<std::uint32_t>(fx.focusTarget);
        data.focusTargetId=fx.focusTargetId;
        data.effectPermille=fx.effectPermille;
        data.imageRecordId=fx.activeRecordId;
        data.imageRecordKind=fx.activeRecordKind;
        if(data.imageRecordId){
            const RE::TESForm* form=data.imageRecordKind==1U?
                static_cast<const RE::TESForm*>(RE::TESForm::LookupByID<RE::TESImageSpace>(data.imageRecordId)):
                static_cast<const RE::TESForm*>(RE::TESForm::LookupByID<RE::TESImageSpaceModifier>(data.imageRecordId));
            if(form)if(auto* file=form->GetFile(0)){
                const auto name=file->GetFilename();
                if(!name.empty())data.imagePlugin=std::string(name);
            }
        }
        std::string result;
        const bool ok=Cinema::Control::QuickSceneFile::Save(
            Cinema::Control::QuickSceneFile::DefaultPath(),data,result);
        Bump(ok?"QUICK SCENE SAVED / FILE READY":"QUICK SCENE SAVE FAILED / "+result);
        spdlog::info("QSC1 save={} reason={} cell={:08X} cameraValid={} weather={:08X} imagespace={:08X}",
            ok,result,data.cellId,data.camera.valid,data.weatherId,data.imageRecordId);
        return ok;
    }

    bool StandaloneCameraRuntime::LoadQuickScene(CommandContext context) noexcept
    {
        if(!active_||externalScene_||firstPersonActive_||musePovActive_||
           movementGameplayHostActive_||deferredNativeClose_){
            Bump("QUICK SCENE / USE ORBIT OR DRONE");return false;
        }
        auto& backend=Cinema::Skyrim::PlayerCameraBackend::GetSingleton();
        auto* player=RE::PlayerCharacter::GetSingleton();
        const auto* cell=player?player->GetParentCell():nullptr;
        if(!backend.WriterActive()||!cell){
            Bump("QUICK SCENE / CAMERA NOT READY");return false;
        }
        Cinema::Control::QuickSceneData data{};
        std::string reason;
        if(!Cinema::Control::QuickSceneFile::Load(
            Cinema::Control::QuickSceneFile::DefaultPath(),data,reason)){
            Bump("QUICK SCENE LOAD FAILED / "+reason);return false;
        }
        const auto currentWorld=player->GetWorldspace()?player->GetWorldspace()->GetFormID():0U;
        if(data.cellId!=cell->GetFormID()||data.worldId!=currentWorld){
            Bump("QUICK SCENE / LOAD SAME CELL FIRST");return false;
        }
        const auto pluginValid=[](const RE::TESForm* form,const std::string& expected){
            if(!form)return false;
            if(expected.empty())return true;
            auto* file=form->GetFile(0);
            return file&&file->GetFilename()==expected;
        };
        if(data.weatherId&&!pluginValid(
            RE::TESForm::LookupByID<RE::TESWeather>(data.weatherId),data.weatherPlugin)){
            Bump("QUICK SCENE / WEATHER PLUGIN NOT MATCHED");return false;
        }
        if(data.imageRecordId){
            const RE::TESForm* form=data.imageRecordKind==1U?
                static_cast<const RE::TESForm*>(RE::TESForm::LookupByID<RE::TESImageSpace>(data.imageRecordId)):
                static_cast<const RE::TESForm*>(RE::TESForm::LookupByID<RE::TESImageSpaceModifier>(data.imageRecordId));
            if(!pluginValid(form,data.imagePlugin)){
                Bump("QUICK SCENE / IMAGE SPACE PLUGIN NOT MATCHED");return false;
            }
        }
        if(data.focusActorId && data.focusActorId!=0x14U){
            auto* actor=RE::TESForm::LookupByID<RE::Actor>(data.focusActorId);
            if(!actor||!actor->Get3D()||actor->GetParentCell()!=cell){
                Bump("QUICK SCENE / FOCUS ACTOR NOT IN CELL");return false;
            }
        }
        if(data.focusTargetKind==3U||data.focusTargetKind==4U){
            auto* target=RE::TESForm::LookupByID<RE::TESObjectREFR>(data.focusTargetId);
            if(!target||!target->Get3D()||target->GetParentCell()!=cell){
                Bump("QUICK SCENE / DOF TARGET NOT IN CELL");return false;
            }
        }
        // Camera first. On failure, leave the world and FX unchanged.
        SwitchInternal(Cinema::Camera::CameraModeKind::Drone,context);
        if(!backend.RecallQuickSceneDronePose(data.camera)){
            Bump("QUICK SCENE / CAMERA RECALL FAILED");return false;
        }
        if(data.focusActorId&&data.focusActorId!=0x14U)
            (void)Cinema::Focus::FocusResolver::GetSingleton().SelectActor(data.focusActorId);
        else Cinema::Focus::FocusResolver::GetSingleton().UsePlayer();

        auto& environment=Cinema::Control::WorldEnvironmentRuntime::GetSingleton();
        environment.SetHourMinute(data.clockMinute);
        if(data.weatherId)environment.ApplyWeatherFormId(data.weatherId);
        else environment.ResetWeather();

        auto& fx=Cinema::Control::WorldFxRuntime::GetSingleton();
        fx.ResetImageSpace();
        fx.ResetDof();
        fx.SetBlur(data.blurPermille);
        fx.SetRange(data.rangePermille);
        fx.SetManualDistance(data.manualPermille);
        fx.SetModifierStrength(data.effectPermille);
        fx.ApplySceneFocus(static_cast<Cinema::Control::WorldFxFocusTarget>(data.focusTargetKind),
            data.focusTargetId);
        if(data.dofEnabled)fx.ToggleDof();
        fx.ApplySceneRecord(data.imageRecordId,data.imageRecordKind);
        Bump("QUICK SCENE LOADED / CAMERA + ENV + FX");
        spdlog::info("QSC1 load=RESTORED cell={:08X} focus={:08X} weather={:08X} image={:08X} dof={}",
            data.cellId,data.focusActorId,data.weatherId,data.imageRecordId,data.dofEnabled);
        return true;
    }

    StandaloneUiState StandaloneCameraRuntime::UiState() const
    {
        StandaloneUiState out{};
        out.active = active_;
        out.pointerMode = pointerMode_;
        out.uiVisible = uiVisible_;
        out.vanillaUiVisible = vanillaUiVisible_; out.modsUiVisible = modsUiVisible_; out.cleanView = cleanView_;
        out.externalScene = externalScene_;
        out.timelineRunning=cameraCueTimeline_.running;
        out.timelinePaused=cameraCueTimeline_.paused;
        out.timelineElapsedMs=cameraCueTimeline_.elapsedMs;
        out.timelineSlot=cameraCueTimeline_.activeSlot;
        out.timelineCameraPose=Cinema::Skyrim::PlayerCameraBackend::GetSingleton().CommittedPose();
        out.mode = requestedMode_;
        out.autoOrbit = autoMotion_.orbitX.direction != Cinema::Camera::AutoMotionDirection::Off;
        out.autoMotionOpen = autoMotionOpen_;
        out.autoMotion = autoMotion_;
        out.autoMotionRuntime = movementGameplayHostActive_
            ? Cinema::Skyrim::AnimCamMovementBridge::GetSingleton().AutoMotionSnapshot()
            : Cinema::Skyrim::PlayerCameraBackend::GetSingleton().AutoMotionSnapshot();
        out.slowMotion = slowMotion_;
        out.worldPaused = Cinema::Control::WorldTimeLeaseManager::GetSingleton().Paused();
        out.worldEnvironment = Cinema::Control::WorldEnvironmentRuntime::GetSingleton().Snapshot();
        out.worldFx = Cinema::Control::WorldFxRuntime::GetSingleton().Snapshot();
        out.worldAudio = Cinema::Control::WorldAudioRuntime::GetSingleton().Snapshot();
        out.worldLighting = Cinema::Control::WorldLightingRuntime::GetSingleton().Snapshot();
        out.worldObjects = Cinema::Control::GeneralWorldEditorRuntime::GetSingleton().Snapshot();
        out.worldMarkers = Cinema::Control::WorldMarkerRuntime::GetSingleton().Snapshot();
        out.worldTeleport = Cinema::Control::WorldTeleportRuntime::GetSingleton().Snapshot();
        out.actorPlacement = Cinema::Control::ActorPlacementRuntime::GetSingleton().Snapshot();
        out.dialogue = Cinema::Control::DialoguePlayerRuntime::GetSingleton().Snapshot();
        out.equipment = Cinema::Control::EquipmentRuntime::GetSingleton().Snapshot();
        out.bodyMorph = Cinema::Control::BodyMorphRuntime::GetSingleton().Snapshot();
        out.actorBehavior = Cinema::Control::ActorBehaviorRuntime::GetSingleton().Snapshot();
        out.droneTracking = droneTracking_;
        const auto rotationRuntime = Cinema::Skyrim::ThirdPersonRollHook::AutoRotationSnapshot();
        out.autoRotationX = rotationRuntime.horizontal;
        out.autoRotationY = rotationRuntime.vertical;
        out.autoMotionRuntime.rotationX = rotationRuntime.horizontal;
        out.autoMotionRuntime.rotationY = rotationRuntime.vertical;
        out.autoMotionRuntime.rotationXStopped = rotationRuntime.horizontalStopped;
        out.autoMotionRuntime.rotationYStopped = rotationRuntime.verticalStopped;
        const auto control = controlState_.Snapshot();
        const bool controlLeaseActive = !externalScene_ || providerAuthorityReady_;
        out.movementLocked = (control.movementLocked || Control::ActorBehaviorRuntime::GetSingleton().PlayerIdleRequested()) && controlLeaseActive;
        out.combatLocked = control.combatLocked && controlLeaseActive;
        out.settingsOpen = settingsOpen_;
        out.freeAvailable = Cinema::Compat::FreeFlyCamAdapter::GetSingleton().Available();
        out.btsAvailable = Cinema::Public::PublicApiService::GetSingleton().HasSink();
        out.pickArmed = pickArmed_;
        out.nearbyOpen = nearbyOpen_;
        out.nearbyForHeadLook = nearbyOpen_ &&
            (nearbyChooserPurpose_ == NearbyChooserPurpose::HeadLook ||
             nearbyChooserPurpose_ == NearbyChooserPurpose::PlayerPovHeadtrack);
        out.nearbyCount = nearbyCount_;
        out.nearbyNames = nearbyNames_;
        if(nearbyChooserPurpose_==NearbyChooserPurpose::Muse&&!externalScene_){
            auto& alignment=Cinema::Control::AnimationPlayerRuntime::GetSingleton();
            for(std::size_t i=0;i<nearbyCount_&&i<out.nearbyNames.size();++i){
                const auto role=alignment.GroupOriginRole(nearbyFormIds_[i]);
                if(role)out.nearbyNames[i]="A"+std::to_string(role)+" / "+out.nearbyNames[i];
            }
        }
        out.nearbyDistances = nearbyDistances_;
        const auto actorControl = Cinema::Control::ActorControlRuntime::GetSingleton().Snapshot();
        if (firstPersonActive_ && !musePovActive_) {
            out.actorControlActive = playerPovHeadtrackActive_;
            out.actorControlTdmIsolated = true;
            out.actorHeadLook = playerPovHeadtrackActive_
                ? Cinema::Control::ActorHeadLookMode::NearbyActor
                : Cinema::Control::ActorHeadLookMode::Off;
            out.actorHeadMotion = Cinema::Control::ActorHeadLookMotion::HeadOnly;
            out.actorHeadTargetNode = playerPovHeadtrackNode_;
            out.actorControlActor = "PLAYER POV";
            out.actorControlTarget = playerPovHeadtrackActorLabel_;
            out.actorHeadTargetNodeLabel = PovHeadtrackNodeLabel(playerPovHeadtrackNode_);
            out.actorControlStatus = playerPovHeadtrackActive_ ? "POV HEADTRACK ACTIVE" : "POV HEADTRACK OFF";
        } else {
            out.actorControlActive = actorControl.active;
            out.actorControlTdmIsolated = actorControl.tdmHeadtrackingIsolated;
            out.actorHeadLook = actorControl.headLook;
            out.actorHeadMotion = actorControl.headMotion;
            out.actorHeadTargetNode = actorControl.targetNode;
            out.actorControlActor = actorControl.actorFormId != 0
                ? actorControl.actorLabel
                : Cinema::Focus::FocusResolver::GetSingleton().TargetLabel();
            out.actorControlTarget = actorControl.targetActorLabel;
            out.actorHeadTargetNodeLabel = actorControl.targetNodeLabel;
            out.actorControlStatus = actorControl.status;
        }
        out.actorPose = Cinema::Control::ActorPoseRuntime::GetSingleton().Snapshot();
        if(const auto role=Cinema::Control::AnimationPlayerRuntime::GetSingleton().GroupOriginRole(out.actorPose.actorFormId);role)
            out.actorPose.actorLabel="A"+std::to_string(role)+" / "+out.actorPose.actorLabel;
        const auto faceEditor = Cinema::Control::FaceEditorRuntime::GetSingleton().Snapshot();
        out.faceEditorOpen = faceEditor.editorOpen;
        out.faceEditorActive = faceEditor.active;
        out.faceEditorTab = faceEditor.tab;
        out.faceEditorPage = faceEditor.page;
        out.faceEditorPageCount = faceEditor.pageCount;
        out.faceEditorSelectedSlot = faceEditor.selectedSlot;
        out.faceEditorValuePercent = faceEditor.valuePercent;
        out.faceEditorSlotCount = faceEditor.slotCount;
        out.faceEditorSlotLabels = faceEditor.slotLabels;
        out.faceEditorSlotValuesPercent = faceEditor.slotValuesPercent;
        out.faceEditorSlotOwned = faceEditor.slotOwned;
        out.faceEditorActor = faceEditor.actorLabel;
        out.faceEditorChannel = faceEditor.channelLabel;
        out.faceEditorStatus = faceEditor.status;
        const auto animationPlayer = Cinema::Control::AnimationPlayerRuntime::GetSingleton().Snapshot();
        out.animationPlayerOpen = animationPlayer.editorOpen;
        out.animationPlayerActive = animationPlayer.active;
        out.animationPlayerPaused = animationPlayer.paused;
        out.animationPlayerProviderLocked = animationPlayer.providerLocked;
        out.animationCanEditPose = animationPlayer.canEditPose;
        out.animationPoseLoadBrowser = animationPlayer.poseLoadBrowser;
        out.animationPlayerRunState = animationPlayer.runState;
        out.animationPlayerCatalogView = animationPlayer.catalogView;
        out.animationPlayerFilter = animationPlayer.filter;
        out.animationPlayerPage = animationPlayer.page;
        out.animationPlayerPageCount = animationPlayer.pageCount;
        out.animationPlayerSelectedSlot = animationPlayer.selectedSlot;
        out.animationPlayerSlotCount = animationPlayer.slotCount;
        out.animationPlayerSlotLabels = animationPlayer.slotLabels;
        out.animationPlayerActor = animationPlayer.actorLabel;
        out.animationPlayerBrowser = animationPlayer.browserLabel;
        out.animationPlayerCurrent = animationPlayer.currentLabel;
        out.animationPlayerStatus = animationPlayer.status;
        out.animationPlayerVisibleSoloCount = animationPlayer.visibleSoloCount;
        out.animationPlayerVisiblePairSceneCount = animationPlayer.visiblePairSceneCount;
        out.animationPlayerSelectedPairScene = animationPlayer.selectedPairScene;
        out.animationPlayerPairPlaying = animationPlayer.pairPlaying;
        out.animationPlayerPairAlignmentApplied = animationPlayer.pairAlignmentApplied;
        out.animationPlayerPairA1FormId = animationPlayer.pairA1FormId;
        out.animationPlayerPairA2FormId = animationPlayer.pairA2FormId;
        out.animationPlayerPairA1 = animationPlayer.pairA1Label;
        out.animationPlayerPairA2 = animationPlayer.pairA2Label;
        out.animationPlayerPairA1Ready = animationPlayer.pairA1Ready;
        out.animationPlayerPairA2Ready = animationPlayer.pairA2Ready;
        const auto settings = Cinema::Settings::SettingsStore::GetSingleton().Snapshot();
        out.slowMotionPercent = settings.slowMotionPercent;
        out.autoOrbitSpeed = settings.camera.autoOrbitRadiansPerSecond;
        out.autoRotationSpeed = settings.camera.autoRotationRadiansPerSecond;
        out.autoPanSpeed = settings.camera.autoPanUnitsPerSecond;
        out.autoRollSpeed = settings.camera.autoRollRadiansPerSecond;
        out.autoZoomSpeed = settings.camera.autoZoomUnitsPerSecond;
        out.autoFovSpeed = settings.camera.autoFovDegreesPerSecond;
        out.autoMoveSpeed = settings.camera.autoMoveUnitsPerSecond;
        out.cameraCollision = settings.camera.cameraCollisionEnabled;
        out.muse = Cinema::Focus::FocusResolver::GetSingleton().TargetLabel();
        out.node = Cinema::Focus::FocusResolver::GetSingleton().NodeLabel();
        out.status = status_;
        out.revision = revision_ + out.autoMotionRuntime.revision + actorControl.revision + out.actorPose.revision + faceEditor.revision + animationPlayer.revision + out.worldAudio.revision + out.worldLighting.revision + out.actorPlacement.revision + out.dialogue.revision + out.equipment.revision + out.bodyMorph.revision + out.worldObjects.revision + out.worldMarkers.revision + out.worldTeleport.revision + out.actorBehavior.revision + out.worldEnvironment.revision + out.worldFx.revision + static_cast<std::uint64_t>(std::clamp(std::lround(out.worldEnvironment.hour*60.0F),0L,1439L));
        return out;
    }
}
