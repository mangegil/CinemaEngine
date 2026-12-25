#pragma once

#include "Cinema/Core/CameraPose.h"

#include <cstdint>

namespace Cinema::Camera
{
    enum class CameraModeKind : std::uint8_t
    {
        Orbit = 0,
        Drone,
        AutoMotion,
        ExternalFree,
        // BF15 appended only: native PlayerCamera first-person hostless view.
        FirstPerson
    };

    enum class FocusNodeKind : std::uint8_t
    {
        Spine2 = 0,
        Head,
        Pelvis,
        Hands,
        Feet
    };

    struct FocusSample final
    {
        // position remains the canonical resolved point for compatibility with
        // older/internal producers. R010F additionally carries the legacy
        // OCamera split focus so Orbit can smooth actor translation separately
        // from animated skeleton-node offset.
        Cinema::Core::Vec3 position{};
        Cinema::Core::SceneEpoch sceneEpoch{};
        bool valid{};
        Cinema::Core::Vec3 rootCenter{};
        Cinema::Core::Vec3 nodeOffset{};
        bool splitValid{};
    };

    struct CameraInputFrame final
    {
        float orbitX{};
        float orbitY{};
        float panX{};
        float panY{};
        float lookX{};
        float lookY{};
        float orbitKeyX{};
        float orbitKeyY{};
        float panKeyX{};
        float panKeyY{};
        float zoomAxis{};
        float fovAxis{};
        std::int32_t zoomSteps{};
        std::int32_t fovSteps{};
        bool forward{};
        bool backward{};
        bool left{};
        bool right{};
        bool up{};
        bool down{};
        bool precision{};
        bool rollLeft{};
        bool rollRight{};
        // BF26B transient render-basis bridge. Auto Rotation is post-native
        // orientation-only, so Orbit input needs the currently rendered local
        // yaw/pitch offsets to remain screen-aligned. These fields are frame
        // context only; they are never serialized.
        float renderLocalYaw{};
        float renderLocalPitch{};
        bool renderLocalRotationActive{};
        // R45P5R transient editor ownership. While a Pose world gesture owns
        // the pointer, Orbit pins the already-smoothed focus anchor and freezes
        // every composition channel (manual input, automation and refocus).
        bool editorInteractionHold{};
    };

    enum class AutoMotionAxis : std::uint8_t
    {
        OrbitX = 0,
        OrbitY,
        PanX,
        PanY,
        Roll,
        // C9 appended only: preserve existing axis values. Zoom changes Orbit distance, not FoV.
        Zoom,
        // C10 appended only: FoV automation is lens-only and TIMER-limited.
        Fov,
        // C11 appended only: physical camera translation along the current aim/view axis.
        Move,
        // BF25Q append-only: camera-local orientation axes. These are rendered
        // after native camera update and never mutate camera translation.
        RotationX,
        RotationY
    };

    enum class AutoMotionDirection : std::int8_t
    {
        Negative = -1,
        Off = 0,
        Positive = 1
    };

    enum class AutoMotionLimiter : std::uint8_t
    {
        Bounce = 0,
        Stop,
        Off
    };

    enum class AutoMotionBoundary : std::uint8_t
    {
        Numeric = 0,
        Collision,
        Both
    };

    struct AutoMotionAxisConfig final
    {
        AutoMotionDirection direction{ AutoMotionDirection::Off };
        AutoMotionLimiter limiter{ AutoMotionLimiter::Bounce };
        AutoMotionBoundary boundary{ AutoMotionBoundary::Numeric };
        float range{ 1.0F };
        std::uint32_t commandRevision{};
    };

    struct AutoRefocusConfig final
    {
        // C12 framing supervisor. It does not own manual/Auto Pan; it contributes
        // a separate correction only after the active AIM drifts too far from the
        // center framing envelope. Thresholds are normalized to half-frame span.
        bool enabled{ false };
        float delaySeconds{ 1.5F };
        float softFrameThreshold{ 0.72F };
        float hardFrameThreshold{ 1.05F };
        float releaseFrameThreshold{ 0.25F };
        float smoothTimeSeconds{ 0.45F };

        // C12A visibility supervisor. This is intentionally independent from the
        // global Camera Collision toggle: visibility asks whether the active
        // actor/node/anchor can actually be seen from the rendered camera, not
        // whether the camera body itself is colliding. Physics-backed world
        // geometry is sampled through a five-ray aperture.
        bool visibilityEnabled{ true };
        float visibilitySampleSeconds{ 0.10F };
        float occlusionDelaySeconds{ 0.65F };
        float hardOcclusionDelaySeconds{ 0.20F };
        float visibilitySmoothTimeSeconds{ 0.55F };
        float visibilityReleaseHoldSeconds{ 0.80F };
        float visibilityApertureRadius{ 10.0F };
    };

    struct AutoMotionConfig final
    {
        AutoMotionAxisConfig orbitX{ AutoMotionDirection::Off, AutoMotionLimiter::Off, AutoMotionBoundary::Numeric, 1.57079632679F };
        AutoMotionAxisConfig orbitY{ AutoMotionDirection::Off, AutoMotionLimiter::Bounce, AutoMotionBoundary::Numeric, 0.78539816339F };
        AutoMotionAxisConfig panX{ AutoMotionDirection::Off, AutoMotionLimiter::Bounce, AutoMotionBoundary::Numeric, 80.0F };
        AutoMotionAxisConfig panY{ AutoMotionDirection::Off, AutoMotionLimiter::Bounce, AutoMotionBoundary::Numeric, 80.0F };
        AutoMotionAxisConfig roll{ AutoMotionDirection::Off, AutoMotionLimiter::Bounce, AutoMotionBoundary::Numeric, 0.78539816339F };
        // Zoom range is TIMER seconds when boundary=Numeric, COLLISION when
        // boundary=Collision, and TIMER+COLLISION when boundary=Both.
        AutoMotionAxisConfig zoom{ AutoMotionDirection::Off, AutoMotionLimiter::Bounce, AutoMotionBoundary::Numeric, 3.0F };
        // C10: FoV is TIMER-only. Negative=NARROW, Positive=WIDE. The boundary
        // field remains Numeric and is immutable at the runtime/UI boundary.
        AutoMotionAxisConfig fov{ AutoMotionDirection::Off, AutoMotionLimiter::Bounce, AutoMotionBoundary::Numeric, 3.0F };
        // C11: Move is physical translation, not Orbit distance. Negative=CLOSER,
        // Positive=AWAY. Numeric means TIMER; Both means TIMER+COLLISION.
        AutoMotionAxisConfig move{ AutoMotionDirection::Off, AutoMotionLimiter::Bounce, AutoMotionBoundary::Numeric, 3.0F };
        // C12: framing supervisor, intentionally not an AutoMotionAxis.
        AutoRefocusConfig refocus{};
        // BF25Q append-only: Auto Rotation now participates in the same Auto
        // Motion direction/limiter/range contract as Orbit/Pan. Numeric means
        // ANGLE for Rotation; Collision is reused internally as TIMER (there is
        // intentionally no physical collision boundary for orientation-only motion).
        AutoMotionAxisConfig rotationX{ AutoMotionDirection::Off, AutoMotionLimiter::Bounce, AutoMotionBoundary::Numeric, 1.57079632679F };
        AutoMotionAxisConfig rotationY{ AutoMotionDirection::Off, AutoMotionLimiter::Bounce, AutoMotionBoundary::Numeric, 0.78539816339F };
    };

    struct AutoMotionRuntimeSnapshot final
    {
        AutoMotionDirection orbitX{ AutoMotionDirection::Off };
        AutoMotionDirection orbitY{ AutoMotionDirection::Off };
        AutoMotionDirection panX{ AutoMotionDirection::Off };
        AutoMotionDirection panY{ AutoMotionDirection::Off };
        AutoMotionDirection roll{ AutoMotionDirection::Off };
        AutoMotionDirection zoom{ AutoMotionDirection::Off };
        AutoMotionDirection fov{ AutoMotionDirection::Off };
        AutoMotionDirection move{ AutoMotionDirection::Off };
        bool orbitXStopped{};
        bool orbitYStopped{};
        bool panXStopped{};
        bool panYStopped{};
        bool rollStopped{};
        bool zoomStopped{};
        bool fovStopped{};
        bool moveStopped{};
        bool refocusActive{};
        bool refocusWaiting{};
        bool refocusHardTrigger{};
        float refocusFrameError{};
        // C12A visibility recovery state. Appended only; existing snapshot fields
        // retain their meaning and order.
        bool refocusVisibilityOccluded{};
        bool refocusVisibilitySearching{};
        bool refocusVisibilityRecovering{};
        bool refocusVisibilityLocked{};
        bool refocusVisibilityReleasing{};
        float refocusVisibilityClearRatio{ 1.0F };
        bool collisionHit{};
        std::uint64_t revision{};
        // BF25Q append-only runtime truth from the final render-only rotation hook.
        AutoMotionDirection rotationX{ AutoMotionDirection::Off };
        AutoMotionDirection rotationY{ AutoMotionDirection::Off };
        bool rotationXStopped{};
        bool rotationYStopped{};
    };

    struct CameraTuning final
    {
        float orbitSensitivity{ 0.0035F };
        // HF14A15: POV owns an independent direct-look sensitivity. The value
        // is radians per physical mouse count and is shared by Player/NPC POV.
        float povLookSensitivity{ 0.0008F };
        float panSensitivity{ 0.18F };
        float zoomUnitsPerStep{ 18.0F };
        float fovDegreesPerStep{ 2.0F };
        float rollRadiansPerSecond{ 0.85F };
        float autoOrbitRadiansPerSecond{ 0.25F };
        float autoRotationRadiansPerSecond{ 0.25F };
        float autoPanUnitsPerSecond{ 40.0F };
        float autoRollRadiansPerSecond{ 0.15F };
        float autoZoomUnitsPerSecond{ 85.0F };
        float autoFovDegreesPerSecond{ 12.0F };
        float autoMoveUnitsPerSecond{ 85.0F };
        float keyboardOrbitRadiansPerSecond{ 1.10F };
        float keyboardPanUnitsPerSecond{ 120.0F };
        float keyboardZoomUnitsPerSecond{ 260.0F };
        float keyboardFovDegreesPerSecond{ 55.0F };
        float droneLookSensitivity{ 0.0035F };
        float droneMoveSensitivity{ 1.0F };
        float droneUnitsPerSecond{ 260.0F };
        float dronePrecisionScale{ 0.25F };
        bool droneInvertX{ false };
        bool droneInvertY{ false };
        bool cameraCollisionEnabled{ true };
        float cameraCollisionClearance{ 8.0F };
    };

    struct EulerPose final
    {
        Cinema::Core::Vec3 position{};
        float yaw{};
        float pitch{};
        float roll{};
        float fovDegrees{ 70.0F };
        Cinema::Core::SceneEpoch sceneEpoch{};
        bool valid{};
    };

    [[nodiscard]] Cinema::Core::Quaternion QuaternionFromEuler(float yaw, float pitch, float roll) noexcept;
    [[nodiscard]] EulerPose EulerFromPose(const Cinema::Core::CameraPose& pose) noexcept;
    [[nodiscard]] Cinema::Core::CameraPose PoseFromEuler(const EulerPose& pose) noexcept;
    [[nodiscard]] bool ValidatePose(const Cinema::Core::CameraPose& pose) noexcept;
}
