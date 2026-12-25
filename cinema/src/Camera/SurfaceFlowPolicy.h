#pragma once

#include "Cinema/Core/CameraPose.h"

#include <array>
#include <cmath>

namespace Cinema::Camera::SurfaceFlowPolicy
{
    struct CandidateSet final
    {
        std::array<Cinema::Core::Vec3, 12> directions{};
        Cinema::Core::Vec3 orientedNormal{};
        bool projectedPrimary{};
        bool valid{};
    };

    [[nodiscard]] inline float Dot(const Cinema::Core::Vec3& a, const Cinema::Core::Vec3& b) noexcept
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    [[nodiscard]] inline Cinema::Core::Vec3 Cross(const Cinema::Core::Vec3& a, const Cinema::Core::Vec3& b) noexcept
    {
        return {
            a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x
        };
    }

    [[nodiscard]] inline Cinema::Core::Vec3 Normalize(const Cinema::Core::Vec3& value) noexcept
    {
        const float length = Cinema::Core::Length(value);
        if (!Cinema::Core::IsFinite(length) || length <= 0.0001F) return {};
        return Cinema::Core::Scale(value, 1.0F / length);
    }

    [[nodiscard]] inline Cinema::Core::Vec3 ProjectOntoPlane(
        const Cinema::Core::Vec3& value,
        const Cinema::Core::Vec3& unitNormal) noexcept
    {
        return Cinema::Core::Subtract(value, Cinema::Core::Scale(unitNormal, Dot(value, unitNormal)));
    }

    // C9C: collision is a steering constraint, not a command to erase movement.
    // Orient the contact normal against desired travel, preserve the component
    // already tangent to the surface, and provide stable tangent alternatives for
    // a head-on hit/corner. Runtime probes these candidates and chooses the best
    // corridor; this header stays pure so the contract is host-testable.
    [[nodiscard]] inline CandidateSet BuildCandidates(
        const Cinema::Core::Vec3& desired,
        const Cinema::Core::Vec3& hitNormal,
        const Cinema::Core::Vec3& preferredFlow = {}) noexcept
    {
        CandidateSet out{};
        const auto desiredDir = Normalize(desired);
        auto normal = Normalize(hitNormal);
        if (Cinema::Core::Length(desiredDir) <= 0.0001F || Cinema::Core::Length(normal) <= 0.0001F) return out;

        // Havok normally returns a surface normal facing the ray origin. Be
        // defensive: the solver always wants N opposed to incoming travel.
        if (Dot(desiredDir, normal) > 0.0F) normal = Cinema::Core::Scale(normal, -1.0F);
        out.orientedNormal = normal;

        const auto projected = Normalize(ProjectOntoPlane(desiredDir, normal));
        const auto preferred = Normalize(ProjectOntoPlane(preferredFlow, normal));
        out.projectedPrimary = Cinema::Core::Length(projected) > 0.0001F;

        const Cinema::Core::Vec3 worldUp{ 0.0F, 0.0F, 1.0F };
        auto tangentA = Normalize(Cross(normal, worldUp));
        if (Cinema::Core::Length(tangentA) <= 0.0001F) {
            tangentA = Normalize(Cross(normal, Cinema::Core::Vec3{ 1.0F, 0.0F, 0.0F }));
        }
        if (Cinema::Core::Length(tangentA) <= 0.0001F) return out;
        const auto tangentB = Normalize(Cross(normal, tangentA));

        // Order matters only as a deterministic tie-break. Projected intent and
        // previous flow win first; then surface tangents/diagonals. The last four
        // candidates are shallow *away-from-surface* arcs. Those are the missing
        // degree of freedom at a concave corner: a pure tangent can be pinched by
        // two surfaces even though a small outward arc immediately opens a route.
        out.directions[0] = projected;
        out.directions[1] = preferred;
        out.directions[2] = tangentA;
        out.directions[3] = Cinema::Core::Scale(tangentA, -1.0F);
        out.directions[4] = tangentB;
        out.directions[5] = Cinema::Core::Scale(tangentB, -1.0F);
        out.directions[6] = Normalize(Cinema::Core::Add(tangentA, tangentB));
        out.directions[7] = Normalize(Cinema::Core::Subtract(tangentA, tangentB));

        constexpr float kCornerArcAway = 0.45F;
        const auto away = Cinema::Core::Scale(normal, kCornerArcAway);
        out.directions[8] = Normalize(Cinema::Core::Add(tangentA, away));
        out.directions[9] = Normalize(Cinema::Core::Add(Cinema::Core::Scale(tangentA, -1.0F), away));
        out.directions[10] = Normalize(Cinema::Core::Add(tangentB, away));
        out.directions[11] = Normalize(Cinema::Core::Add(Cinema::Core::Scale(tangentB, -1.0F), away));
        out.valid = true;
        return out;
    }
}
