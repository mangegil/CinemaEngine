#include "Camera/ModeController.h"

#include <cmath>
#include <iostream>

namespace
{
    bool Near(float a, float b, float eps = 0.02F)
    {
        return std::abs(a - b) <= eps;
    }

    int Fail(const char* message)
    {
        std::cerr << "F3A orbit test failed: " << message << '\n';
        return 1;
    }
}

int main()
{
    using namespace Cinema::Camera;

    const Vec3 anchor{ 100.0F, 200.0F, 300.0F };
    CameraPose seed{};
    seed.position = Vec3{ 100.0F, 20.0F, 320.0F };
    seed.yaw = 0.0F;
    seed.pitch = 0.0F;
    seed.fovDegrees = 70.0F;
    seed.sceneEpoch = 9;
    seed.valid = true;

    ModeController controller;
    if (!controller.EnterOrbit(seed, anchor, false)) return Fail("valid seed rejected");
    if (controller.Mode() != CameraModeKind::Orbit) return Fail("mode did not enter Orbit");
    const auto first = controller.Tick(1.0F / 60.0F, anchor);
    if (!first.valid || first.sceneEpoch != 9) return Fail("first pose invalid or epoch changed");
    const auto dx = first.position.x - anchor.x;
    const auto dy = first.position.y - anchor.y;
    const auto dz = first.position.z - anchor.z;
    const auto distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!(distance > 32.0F && distance < 4096.0F)) return Fail("distance outside orbit envelope");

    const auto staticPose = first;
    const auto second = controller.Tick(0.1F, anchor);
    if (!Near(staticPose.position.x, second.position.x) ||
        !Near(staticPose.position.y, second.position.y) ||
        !Near(staticPose.position.z, second.position.z)) {
        return Fail("non-auto Orbit drifted without input");
    }

    controller.Exit();
    if (controller.Active()) return Fail("Exit left mode active");

    if (!controller.EnterOrbit(seed, anchor, true)) return Fail("auto orbit seed rejected");
    const auto autoA = controller.Tick(0.1F, anchor);
    const auto autoB = controller.Tick(0.1F, anchor);
    if (!autoA.valid || !autoB.valid) return Fail("auto orbit produced invalid pose");
    if (Near(autoA.position.x, autoB.position.x, 0.0001F) &&
        Near(autoA.position.y, autoB.position.y, 0.0001F)) {
        return Fail("diagnostic auto orbit did not move");
    }

    CameraPose bad = seed;
    bad.valid = false;
    controller.Exit();
    if (controller.EnterOrbit(bad, anchor, false)) return Fail("invalid seed accepted");
    if (controller.Active()) return Fail("invalid seed left mode active");

    std::cout << "F3A orbit contracts passed\n";
    return 0;
}
