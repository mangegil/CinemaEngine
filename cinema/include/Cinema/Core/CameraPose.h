#pragma once

#include "Cinema/Core/Identity.h"

#include <cmath>
#include <cstdint>

namespace Cinema::Core
{
    struct Vec3 final
    {
        float x{};
        float y{};
        float z{};

        friend constexpr bool operator==(const Vec3&, const Vec3&) noexcept = default;
    };

    struct Quaternion final
    {
        float w{ 1.0F };
        float x{};
        float y{};
        float z{};

        friend constexpr bool operator==(const Quaternion&, const Quaternion&) noexcept = default;
    };

    struct CameraPose final
    {
        Vec3 position{};
        Quaternion rotation{};
        float fovDegrees{ 70.0F };
        SceneEpoch sceneEpoch{};
        bool valid{};
    };

    [[nodiscard]] inline bool IsFinite(float value) noexcept
    {
        return std::isfinite(value);
    }

    [[nodiscard]] inline bool IsFinite(const Vec3& value) noexcept
    {
        return IsFinite(value.x) && IsFinite(value.y) && IsFinite(value.z);
    }

    [[nodiscard]] inline bool IsFinite(const Quaternion& value) noexcept
    {
        return IsFinite(value.w) && IsFinite(value.x) && IsFinite(value.y) && IsFinite(value.z);
    }

    [[nodiscard]] inline float LengthSquared(const Vec3& value) noexcept
    {
        return value.x * value.x + value.y * value.y + value.z * value.z;
    }

    [[nodiscard]] inline float Length(const Vec3& value) noexcept
    {
        return std::sqrt(LengthSquared(value));
    }

    [[nodiscard]] inline Vec3 Add(const Vec3& a, const Vec3& b) noexcept
    {
        return { a.x + b.x, a.y + b.y, a.z + b.z };
    }

    [[nodiscard]] inline Vec3 Subtract(const Vec3& a, const Vec3& b) noexcept
    {
        return { a.x - b.x, a.y - b.y, a.z - b.z };
    }

    [[nodiscard]] inline Vec3 Scale(const Vec3& value, float scalar) noexcept
    {
        return { value.x * scalar, value.y * scalar, value.z * scalar };
    }
}
