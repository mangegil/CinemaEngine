#include "Camera/CameraContracts.h"

#include <algorithm>
#include <cmath>

namespace Cinema::Camera
{
    namespace
    {
        constexpr float kMinQuaternionNorm = 0.5F;
        constexpr float kMaxQuaternionNorm = 1.5F;

        [[nodiscard]] Cinema::Core::Quaternion Normalize(Cinema::Core::Quaternion q) noexcept
        {
            const float norm = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
            if (!Cinema::Core::IsFinite(norm) || norm <= 0.00001F) {
                return {};
            }
            const float inv = 1.0F / norm;
            q.w *= inv;
            q.x *= inv;
            q.y *= inv;
            q.z *= inv;
            return q;
        }
    }

    Cinema::Core::Quaternion QuaternionFromEuler(float yaw, float pitch, float roll) noexcept
    {
        // Skyrim free-camera uses yaw around world Z and pitch around camera X.
        // Compose yaw(Z) * pitch(X) * local roll(Y), matching the legacy roll
        // axis used by OCamera's proven FreeCamera GetRotation path.
        const float hy = yaw * 0.5F;
        const float hp = pitch * 0.5F;
        const float hr = roll * 0.5F;
        const float cy = std::cos(hy);
        const float sy = std::sin(hy);
        const float cp = std::cos(hp);
        const float sp = std::sin(hp);
        const float cr = std::cos(hr);
        const float sr = std::sin(hr);

        Cinema::Core::Quaternion q{};
        q.w = cy * cp * cr + sy * sp * sr;
        q.x = cy * sp * cr + sy * cp * sr;
        q.y = cy * cp * sr - sy * sp * cr;
        q.z = sy * cp * cr - cy * sp * sr;
        return Normalize(q);
    }

    EulerPose EulerFromPose(const Cinema::Core::CameraPose& pose) noexcept
    {
        EulerPose out{};
        if (!ValidatePose(pose)) {
            return out;
        }
        const auto q = Normalize(pose.rotation);

        // Inverse of the composition above. These formulae are stable for the
        // camera pitch envelope used by Orbit/Drone (< ~86 degrees).
        const float sinPitch = 2.0F * (q.w * q.x - q.y * q.z);
        out.pitch = std::asin(std::clamp(sinPitch, -1.0F, 1.0F));
        out.yaw = std::atan2(
            2.0F * (q.w * q.z + q.x * q.y),
            1.0F - 2.0F * (q.x * q.x + q.z * q.z));
        out.roll = std::atan2(
            2.0F * (q.w * q.y + q.x * q.z),
            1.0F - 2.0F * (q.x * q.x + q.y * q.y));
        out.position = pose.position;
        out.fovDegrees = pose.fovDegrees;
        out.sceneEpoch = pose.sceneEpoch;
        out.valid = true;
        return out;
    }

    Cinema::Core::CameraPose PoseFromEuler(const EulerPose& pose) noexcept
    {
        Cinema::Core::CameraPose out{};
        if (!pose.valid || !Cinema::Core::IsFinite(pose.position) ||
            !Cinema::Core::IsFinite(pose.yaw) || !Cinema::Core::IsFinite(pose.pitch) ||
            !Cinema::Core::IsFinite(pose.roll) || !Cinema::Core::IsFinite(pose.fovDegrees)) {
            return out;
        }
        out.position = pose.position;
        out.rotation = QuaternionFromEuler(pose.yaw, pose.pitch, pose.roll);
        out.fovDegrees = pose.fovDegrees;
        out.sceneEpoch = pose.sceneEpoch;
        // ValidatePose() intentionally requires the explicit valid bit. Set it
        // before structural validation so a newly composed pose does not fail
        // solely because the default-initialized flag is false.
        out.valid = true;
        out.valid = ValidatePose(out);
        return out;
    }

    bool ValidatePose(const Cinema::Core::CameraPose& pose) noexcept
    {
        if (!pose.valid || !Cinema::Core::IsFinite(pose.position) || !Cinema::Core::IsFinite(pose.rotation) ||
            !Cinema::Core::IsFinite(pose.fovDegrees) || pose.fovDegrees < 5.0F || pose.fovDegrees > 150.0F) {
            return false;
        }
        const float norm = std::sqrt(
            pose.rotation.w * pose.rotation.w + pose.rotation.x * pose.rotation.x +
            pose.rotation.y * pose.rotation.y + pose.rotation.z * pose.rotation.z);
        return Cinema::Core::IsFinite(norm) && norm >= kMinQuaternionNorm && norm <= kMaxQuaternionNorm;
    }
}
