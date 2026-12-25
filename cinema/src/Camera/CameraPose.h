#pragma once

#include "Cinema/Core/Identity.h"

#include <cstdint>

namespace Cinema::Camera
{
    struct Vec3 final
    {
        float x{};
        float y{};
        float z{};
    };

    struct CameraPose final
    {
        Vec3 position{};
        float yaw{};
        float pitch{};
        float roll{};
        float fovDegrees{ 70.0F };
        Cinema::Core::SceneEpoch sceneEpoch{};
        bool valid{};
    };
}
