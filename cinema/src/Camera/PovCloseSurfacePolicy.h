#pragma once

#include <algorithm>
#include <cmath>

namespace Cinema::Camera::PovCloseSurface
{
    struct Vec3
    {
        float x{};
        float y{};
        float z{};
    };

    struct Result
    {
        Vec3 position{};
        float sourceDistance{};
        float sourceSurfaceGap{};
        float surfaceRadius{};
        float requestedPush{};
        float backwardRejected{};
        float tangentSlide{};
        float finalDistance{};
        float finalSurfaceGap{};
        float selfProjection{};
        float nearDistance{ 4.0F };
        bool constrained{};
        bool surfaceProxy{};
        bool valid{};
    };

    struct DampedOffsetResult
    {
        Vec3 offset{};
        float alpha{};
        float stepDistance{};
        bool targetActive{};
        bool valid{};
    };

    [[nodiscard]] inline float Dot(const Vec3& a, const Vec3& b) noexcept
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    [[nodiscard]] inline Vec3 Add(const Vec3& a, const Vec3& b) noexcept
    {
        return { a.x + b.x, a.y + b.y, a.z + b.z };
    }

    [[nodiscard]] inline Vec3 Subtract(const Vec3& a, const Vec3& b) noexcept
    {
        return { a.x - b.x, a.y - b.y, a.z - b.z };
    }

    [[nodiscard]] inline Vec3 Scale(const Vec3& value, float scale) noexcept
    {
        return { value.x * scale, value.y * scale, value.z * scale };
    }

    [[nodiscard]] inline float Length(const Vec3& value) noexcept
    {
        const float lengthSq = Dot(value, value);
        return std::isfinite(lengthSq) && lengthSq > 0.0F ? std::sqrt(lengthSq) : 0.0F;
    }

    [[nodiscard]] inline Vec3 NormalizeOr(const Vec3& value, const Vec3& fallback) noexcept
    {
        const float length = Length(value);
        if (length > 0.0001F) return Scale(value, 1.0F / length);
        return fallback;
    }

    [[nodiscard]] inline float AdaptiveNearDistance(float participantHeadDistance) noexcept
    {
        // R35: do not move the camera merely because a partner surface is close.
        // The near plane shrinks first, bounded to a depth-safe 0.75..4.0 range.
        // 4 units from the partner head center -> 0.75 near; 16+ -> normal 4.0.
        if (!std::isfinite(participantHeadDistance)) return 4.0F;
        constexpr float kClose = 4.0F;
        constexpr float kFar = 16.0F;
        constexpr float kNearMin = 0.75F;
        constexpr float kNearNormal = 4.0F;
        const float t = std::clamp((participantHeadDistance - kClose) / (kFar - kClose), 0.0F, 1.0F);
        return kNearMin + (kNearNormal - kNearMin) * t;
    }

    [[nodiscard]] inline Result ConstrainPartnerHead(
        const Vec3& cameraPosition,
        const Vec3& eyePosition,
        const Vec3& museForwardUnit,
        const Vec3& partnerHeadPosition,
        float clearanceRadius = 12.0F,
        float maxRadialPush = 8.0F,
        float selfPlane = 5.0F,
        float maxTangentSlide = 8.0F) noexcept
    {
        Result result{};
        result.position = cameraPosition;
        result.nearDistance = 4.0F;

        const Vec3 forward = NormalizeOr(museForwardUnit, { 0.0F, 1.0F, 0.0F });
        Vec3 separation = Subtract(cameraPosition, partnerHeadPosition);
        const float distance = Length(separation);
        result.sourceDistance = distance;
        result.nearDistance = AdaptiveNearDistance(distance);
        if (!std::isfinite(distance) || clearanceRadius <= 0.0F) {
            result.selfProjection = Dot(Subtract(result.position, eyePosition), forward);
            result.finalDistance = distance;
            result.valid = false;
            return result;
        }

        if (distance < clearanceRadius) {
            result.requestedPush = std::min(clearanceRadius - distance, std::max(0.0F, maxRadialPush));
            // Exact center overlap has no radial direction. Use the deterministic
            // inward normal so the self-plane rejection converts it into the
            // same stable tangent slide used by frontal contact.
            const Vec3 radialDirection = distance > 0.0001F
                ? Scale(separation, 1.0F / distance)
                : Scale(forward, -1.0F);
            Vec3 candidate = Add(cameraPosition, Scale(radialDirection, result.requestedPush));

            // Hard self-safety boundary: partner collision may never push the
            // camera behind the Muse's proven 5-unit optical plane.
            float projection = Dot(Subtract(candidate, eyePosition), forward);
            if (projection < selfPlane) {
                result.backwardRejected = selfPlane - projection;
                candidate = Add(candidate, Scale(forward, result.backwardRejected));
                projection = selfPlane;
                result.constrained = true;
            }

            // If rejecting the backward component leaves the partner too close,
            // slide within the Muse face plane instead of retreating through the
            // Muse head. Extending the existing tangential separation is the
            // minimum-displacement solution inside that plane.
            separation = Subtract(candidate, partnerHeadPosition);
            const float normalSeparation = Dot(separation, forward);
            const Vec3 tangent = Subtract(separation, Scale(forward, normalSeparation));
            const float tangentLength = Length(tangent);
            const float requiredTangentSq = std::max(0.0F, clearanceRadius * clearanceRadius - normalSeparation * normalSeparation);
            const float requiredTangentLength = std::sqrt(requiredTangentSq);
            if (tangentLength + 0.0001F < requiredTangentLength) {
                Vec3 tangentFallback{ forward.y, -forward.x, 0.0F };
                if (Length(tangentFallback) <= 0.0001F) tangentFallback = { 1.0F, 0.0F, 0.0F };
                const Vec3 stableTangent = NormalizeOr(tangentFallback, { 1.0F, 0.0F, 0.0F });
                const Vec3 tangentDirection = tangentLength > 0.5F
                    ? Scale(tangent, 1.0F / tangentLength)
                    : stableTangent;
                result.tangentSlide = std::min(requiredTangentLength - tangentLength, std::max(0.0F, maxTangentSlide));
                candidate = Add(candidate, Scale(tangentDirection, result.tangentSlide));
                result.constrained = true;
            }

            // Numerical reassertion of the self plane. This must never become a
            // new radial retreat path.
            projection = Dot(Subtract(candidate, eyePosition), forward);
            if (projection < selfPlane) {
                const float repair = selfPlane - projection;
                candidate = Add(candidate, Scale(forward, repair));
                result.backwardRejected += repair;
                projection = selfPlane;
                result.constrained = true;
            }
            result.position = candidate;
        }

        result.selfProjection = Dot(Subtract(result.position, eyePosition), forward);
        result.finalDistance = Length(Subtract(result.position, partnerHeadPosition));
        result.valid = std::isfinite(result.selfProjection) && std::isfinite(result.finalDistance) &&
            std::isfinite(result.position.x) && std::isfinite(result.position.y) && std::isfinite(result.position.z);
        return result;
    }

    [[nodiscard]] inline float AdaptiveNearDistanceFromSurfaceGap(float surfaceGap) noexcept
    {
        // R36: once live face/head geometry is available, drive the near plane
        // from distance to that rendered-visual envelope, not distance to an
        // arbitrary eye/head bone center. A sub-unit gap is allowed to use a
        // temporary 0.25 near plane; geometry intersection itself is resolved
        // by the constrained surface solver below rather than by near clip.
        if (!std::isfinite(surfaceGap)) return 4.0F;
        constexpr float kGapClose = 0.75F;
        constexpr float kGapFar = 8.0F;
        constexpr float kNearMin = 0.25F;
        constexpr float kNearNormal = 4.0F;
        const float t = std::clamp((surfaceGap - kGapClose) / (kGapFar - kGapClose), 0.0F, 1.0F);
        return kNearMin + (kNearNormal - kNearMin) * t;
    }

    [[nodiscard]] inline Result ConstrainPartnerSurfaceSphere(
        const Vec3& cameraPosition,
        const Vec3& eyePosition,
        const Vec3& museForwardUnit,
        const Vec3& surfaceCenter,
        float surfaceRadius,
        float surfaceClearance = 0.75F,
        float maxRadialPush = 8.0F,
        float selfPlane = 5.0F,
        float maxTangentSlide = 10.0F) noexcept
    {
        Result result{};
        result.position = cameraPosition;
        result.surfaceProxy = true;
        result.surfaceRadius = surfaceRadius;
        result.nearDistance = 4.0F;

        const Vec3 forward = NormalizeOr(museForwardUnit, { 0.0F, 1.0F, 0.0F });
        Vec3 separation = Subtract(cameraPosition, surfaceCenter);
        const float centerDistance = Length(separation);
        result.sourceDistance = centerDistance;
        if (!std::isfinite(centerDistance) || !std::isfinite(surfaceRadius) ||
            surfaceRadius <= 0.0F || !std::isfinite(surfaceClearance) || surfaceClearance < 0.0F) {
            result.selfProjection = Dot(Subtract(result.position, eyePosition), forward);
            result.finalDistance = centerDistance;
            result.valid = false;
            return result;
        }

        result.sourceSurfaceGap = centerDistance - surfaceRadius;
        result.nearDistance = AdaptiveNearDistanceFromSurfaceGap(result.sourceSurfaceGap);
        const float requiredRadius = surfaceRadius + surfaceClearance;

        if (centerDistance < requiredRadius) {
            result.requestedPush = std::min(requiredRadius - centerDistance, std::max(0.0F, maxRadialPush));
            const Vec3 radialDirection = centerDistance > 0.0001F
                ? Scale(separation, 1.0F / centerDistance)
                : Scale(forward, -1.0F);
            Vec3 candidate = Add(cameraPosition, Scale(radialDirection, result.requestedPush));

            float projection = Dot(Subtract(candidate, eyePosition), forward);
            if (projection < selfPlane) {
                result.backwardRejected = selfPlane - projection;
                candidate = Add(candidate, Scale(forward, result.backwardRejected));
                projection = selfPlane;
                result.constrained = true;
            }

            // If the self-plane rejected the direct surface normal, solve the
            // remaining clearance in the Muse face plane. This is the sphere
            // analogue of sliding along the partner's local surface instead of
            // retreating through the Muse skull.
            separation = Subtract(candidate, surfaceCenter);
            const float normalSeparation = Dot(separation, forward);
            const Vec3 tangent = Subtract(separation, Scale(forward, normalSeparation));
            const float tangentLength = Length(tangent);
            const float requiredTangentSq = std::max(0.0F, requiredRadius * requiredRadius - normalSeparation * normalSeparation);
            const float requiredTangentLength = std::sqrt(requiredTangentSq);
            if (tangentLength + 0.0001F < requiredTangentLength) {
                Vec3 tangentFallback{ forward.y, -forward.x, 0.0F };
                if (Length(tangentFallback) <= 0.0001F) tangentFallback = { 1.0F, 0.0F, 0.0F };
                const Vec3 tangentDirection = tangentLength > 0.5F
                    ? Scale(tangent, 1.0F / tangentLength)
                    : NormalizeOr(tangentFallback, { 1.0F, 0.0F, 0.0F });
                result.tangentSlide = std::min(requiredTangentLength - tangentLength, std::max(0.0F, maxTangentSlide));
                candidate = Add(candidate, Scale(tangentDirection, result.tangentSlide));
                result.constrained = true;
            }

            projection = Dot(Subtract(candidate, eyePosition), forward);
            if (projection < selfPlane) {
                const float repair = selfPlane - projection;
                candidate = Add(candidate, Scale(forward, repair));
                result.backwardRejected += repair;
                projection = selfPlane;
                result.constrained = true;
            }
            result.position = candidate;
        }

        result.selfProjection = Dot(Subtract(result.position, eyePosition), forward);
        result.finalDistance = Length(Subtract(result.position, surfaceCenter));
        result.finalSurfaceGap = result.finalDistance - surfaceRadius;
        result.valid = std::isfinite(result.selfProjection) && std::isfinite(result.finalDistance) &&
            std::isfinite(result.finalSurfaceGap) &&
            std::isfinite(result.position.x) && std::isfinite(result.position.y) && std::isfinite(result.position.z);
        return result;
    }

    [[nodiscard]] inline DampedOffsetResult DampCollisionOffset(
        const Vec3& current,
        const Vec3& target,
        float dt,
        float attackRate = 14.0F,
        float releaseRate = 5.0F,
        float maxAttackSpeed = 60.0F,
        float maxReleaseSpeed = 24.0F) noexcept
    {
        DampedOffsetResult result{};
        result.offset = current;
        if (!std::isfinite(dt) || dt <= 0.0F || !std::isfinite(attackRate) || !std::isfinite(releaseRate)) {
            result.valid = false;
            return result;
        }

        const float targetLength = Length(target);
        const float currentLength = Length(current);
        result.targetActive = targetLength > 0.001F;
        const bool attacking = result.targetActive && (targetLength >= currentLength || Dot(current, target) < 0.0F);
        const float rate = std::max(0.0F, attacking ? attackRate : releaseRate);
        result.alpha = 1.0F - std::exp(-rate * std::clamp(dt, 0.0F, 0.1F));

        Vec3 delta = Scale(Subtract(target, current), result.alpha);
        const float deltaLength = Length(delta);
        const float speed = std::max(0.0F, attacking ? maxAttackSpeed : maxReleaseSpeed);
        const float maxStep = speed * std::clamp(dt, 0.0F, 0.1F);
        if (deltaLength > maxStep && deltaLength > 0.0001F) {
            delta = Scale(delta, maxStep / deltaLength);
        }

        result.stepDistance = Length(delta);
        result.offset = Add(current, delta);
        if (!result.targetActive && Length(result.offset) < 0.02F) result.offset = {};
        result.valid = std::isfinite(result.offset.x) && std::isfinite(result.offset.y) && std::isfinite(result.offset.z) &&
            std::isfinite(result.alpha) && std::isfinite(result.stepDistance);
        return result;
    }

}
