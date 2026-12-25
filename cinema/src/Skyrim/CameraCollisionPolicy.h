#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Cinema::Skyrim::CameraCollisionPolicy
{
    inline constexpr std::uint32_t kCollisionLayerMask = 0x7FU;
    inline constexpr std::uint32_t kCameraLayer = 39U;

    // Preserve Havok/system-group bits from a live actor collision filter and
    // replace only Skyrim's low collision-layer bits with the camera layer.
    [[nodiscard]] constexpr std::uint32_t ComposeCameraFilter(std::uint32_t sourceFilter) noexcept
    {
        return (sourceFilter & ~kCollisionLayerMask) | kCameraLayer;
    }

    // Geometry that should physically stop a movie camera. Actor/controller,
    // trigger, water and gameplay-only layers are deliberately excluded.
    [[nodiscard]] constexpr bool IsBlockingLayer(std::uint32_t layer) noexcept
    {
        switch (layer & kCollisionLayerMask) {
        case 1U:   // Static
        case 2U:   // AnimStatic
        case 3U:   // Transparent
        case 4U:   // Clutter
        case 9U:   // Trees
        case 10U:  // Props
        case 13U:  // Terrain
        case 14U:  // Trap
        case 17U:  // Ground
        case 19U:  // DebrisSmall
        case 20U:  // DebrisLarge
        case 26U:  // TransparentWall
        case 27U:  // InvisibleWall
        case 28U:  // TransparentSmallAnim
        case 29U:  // ClutterLarge
        case 31U:  // StairHelper
        case 35U:  // CollisionBox
            return true;
        default:
            return false;
        }
    }
    enum class ContactTransition : std::uint8_t
    {
        None = 0,
        Hit,
        Clear
    };

    struct ContactLatch final
    {
        bool active{};
        std::uint32_t clearFrames{};

        [[nodiscard]] constexpr ContactTransition Update(
            bool rawCollision,
            std::uint32_t clearConfirmFrames = 4U) noexcept
        {
            clearConfirmFrames = clearConfirmFrames == 0U ? 1U : clearConfirmFrames;
            if (rawCollision) {
                clearFrames = 0U;
                if (!active) {
                    active = true;
                    return ContactTransition::Hit;
                }
                return ContactTransition::None;
            }
            if (!active) {
                clearFrames = 0U;
                return ContactTransition::None;
            }
            ++clearFrames;
            if (clearFrames >= clearConfirmFrames) {
                active = false;
                clearFrames = 0U;
                return ContactTransition::Clear;
            }
            return ContactTransition::None;
        }

        constexpr void Reset() noexcept
        {
            active = false;
            clearFrames = 0U;
        }
    };

    struct RadialDistanceState final
    {
        float distance{ 180.0F };
        float velocity{};
        bool initialized{};
        bool restricted{};

        constexpr void Reset() noexcept
        {
            distance = 180.0F;
            velocity = 0.0F;
            initialized = false;
            restricted = false;
        }

        [[nodiscard]] float Resolve(
            float requestedDistance,
            bool hit,
            float safeDistance,
            float dt,
            float clampSmoothTime = 0.18F,
            float releaseSmoothTime = 0.30F) noexcept
        {
            requestedDistance = std::max(0.0F, requestedDistance);
            if (!std::isfinite(requestedDistance) || requestedDistance <= 0.001F) {
                return requestedDistance;
            }
            dt = std::clamp(dt, 0.0F, 0.1F);
            if (!initialized) {
                distance = requestedDistance;
                velocity = 0.0F;
                initialized = true;
            }

            const auto smoothDamp = [](float current, float target, float& inOutVelocity, float smoothTime, float deltaSeconds) noexcept {
                smoothTime = std::max(0.0001F, smoothTime);
                const float omega = 2.0F / smoothTime;
                const float x = omega * deltaSeconds;
                const float decay = 1.0F / (1.0F + x + 0.48F * x * x + 0.235F * x * x * x);
                const float change = current - target;
                const float temporary = (inOutVelocity + omega * change) * deltaSeconds;
                inOutVelocity = (inOutVelocity - omega * temporary) * decay;
                return target + (change + temporary) * decay;
            };

            if (hit) {
                const float safeLimit = std::clamp(safeDistance, 0.0F, requestedDistance);
                restricted = true;
                if (distance > safeLimit) {
                    // Entering obstruction is fail-closed: clamp this frame.
                    distance = safeLimit;
                    velocity = 0.0F;
                } else {
                    distance = smoothDamp(distance, safeLimit, velocity, clampSmoothTime, dt);
                }
                return std::min(safeLimit, distance);
            }

            if (restricted) {
                distance = smoothDamp(distance, requestedDistance, velocity, releaseSmoothTime, dt);
                distance = std::clamp(distance, 0.0F, requestedDistance);
                if (std::abs(distance - requestedDistance) < 0.25F && std::abs(velocity) < 0.25F) {
                    distance = requestedDistance;
                    velocity = 0.0F;
                    restricted = false;
                }
                return distance;
            }

            // Clear-space zoom/orbit gets no extra collision smoother.
            distance = requestedDistance;
            velocity = 0.0F;
            return requestedDistance;
        }
    };

}
