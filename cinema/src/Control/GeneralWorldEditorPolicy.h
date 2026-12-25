#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <utility>

namespace Cinema::Control::GeneralWorldEditorPolicy
{
    // SCALE slider: 5..100% below the midpoint, 100..1000% above.
    // The neutral 100% is exactly at 500, with native-percent quantization.
    inline std::uint16_t UniformScaleRaw(std::int32_t permille) noexcept
    {
        const float p = static_cast<float>(std::clamp(permille, 0, 1000));
        const float t = (p - 500.0F) / 500.0F;
        return static_cast<std::uint16_t>(std::lround(p <= 500.0F ? 5.0F + 95.0F * p / 500.0F : 100.0F + 900.0F * t * t));
    }
    inline std::int32_t UniformScalePermille(std::uint16_t raw) noexcept
    {
        const float value = static_cast<float>(std::clamp<std::uint16_t>(raw, 5, 1000));
        return static_cast<std::int32_t>(std::lround(value <= 100.0F ? (value - 5.0F) * 500.0F / 95.0F : 500.0F + 500.0F * std::sqrt((value - 100.0F) / 900.0F)));
    }

    // World selection follows live geometry; collision is a separate fallback.
    // Keep ray distances in world units even after transforming the ray locally.
    template <class Point>
    inline bool RaySphere(const Point& origin, const Point& direction,
        const Point& center, float radius, float& entry, float& leave) noexcept
    {
        const double dx = direction.x, dy = direction.y, dz = direction.z;
        const double x = static_cast<double>(origin.x) - center.x;
        const double y = static_cast<double>(origin.y) - center.y;
        const double z = static_cast<double>(origin.z) - center.z;
        const double a = dx * dx + dy * dy + dz * dz;
        const double b = x * dx + y * dy + z * dz;
        const double c = x * x + y * y + z * z - static_cast<double>(radius) * radius;
        const double discriminant = b * b - a * c;
        if (!std::isfinite(radius) || radius <= 0 || !std::isfinite(a) || a < 1.0e-16 ||
            !std::isfinite(discriminant) || discriminant < 0) return false;
        const double end = (-b + std::sqrt(discriminant)) / a;
        const double start = std::max(0.0, (-b - std::sqrt(discriminant)) / a);
        if (!std::isfinite(start) || !std::isfinite(end) || end < 0) return false;
        entry = static_cast<float>(start); leave = static_cast<float>(end);
        return std::isfinite(entry) && std::isfinite(leave);
    }

    // A containing sphere is broad-phase coverage, not a surface at distance 0.
    // Its center must be under the cursor, using the same 20px helper budget.
    template <class Point>
    inline bool ProjectedCenterNearCursor(const Point& center, const std::array<float, 16>& projection,
        const std::array<float, 4>& viewport, float width, float height,
        float screenX, float screenY, float pixels) noexcept
    {
        if (!std::isfinite(width) || !std::isfinite(height) || width <= 1 || height <= 1 ||
            !std::isfinite(pixels) || pixels <= 0 || !std::isfinite(screenX) || !std::isfinite(screenY)) return false;
        for (const auto value : viewport) if (!std::isfinite(value)) return false;
        if (viewport[2] <= 0 || viewport[3] <= 0) return false;
        const double point[4]{ center.x, center.y, center.z, 1.0 };
        double clip[4]{};
        for (unsigned r = 0; r < 4; ++r) for (unsigned c = 0; c < 4; ++c)
            clip[r] += projection[c * 4 + r] * point[c];
        for (const auto value : clip) if (!std::isfinite(value)) return false;
        if (clip[3] <= 1.0e-6 || clip[2] < 0 || clip[2] > clip[3]) return false;
        const double x = viewport[0] + (clip[0] / clip[3] + 1.0) * 0.5 * viewport[2];
        const double y = viewport[1] + (1.0 - clip[1] / clip[3]) * 0.5 * viewport[3];
        return std::hypot(x - static_cast<double>(screenX) * width,
            y - static_cast<double>(screenY) * height) <= pixels;
    }

    template <class Point>
    inline bool ApproximatePickDistance(const Point& origin, const Point& direction,
        const Point& center, float sphereEntry, bool centerNearCursor, float& distance) noexcept
    {
        if (!std::isfinite(sphereEntry) || sphereEntry < 0 || (sphereEntry == 0 && !centerNearCursor)) return false;
        const double x = static_cast<double>(center.x) - origin.x;
        const double y = static_cast<double>(center.y) - origin.y;
        const double z = static_cast<double>(center.z) - origin.z;
        const double lengthSquared = static_cast<double>(direction.x) * direction.x +
            static_cast<double>(direction.y) * direction.y + static_cast<double>(direction.z) * direction.z;
        if (!std::isfinite(lengthSquared) || lengthSquared < 1.0e-16) return false;
        const double depth = (x * direction.x + y * direction.y + z * direction.z) / lengthSquared;
        if (!std::isfinite(depth) || depth <= 1.0e-4) return false;
        distance = static_cast<float>(depth);
        return std::isfinite(distance);
    }

    inline bool PreferApproximatePick(float distance, float currentDistance, bool currentRenderSurface) noexcept
    {
        return !currentRenderSurface && std::isfinite(distance) && distance > 0 && distance < currentDistance;
    }

    template <class Point>
    inline bool RayTriangle(const Point& origin, const Point& direction,
        const Point& a, const Point& b, const Point& c, float& distance) noexcept
    {
        const double edge1[3]{ static_cast<double>(b.x) - a.x, static_cast<double>(b.y) - a.y, static_cast<double>(b.z) - a.z };
        const double edge2[3]{ static_cast<double>(c.x) - a.x, static_cast<double>(c.y) - a.y, static_cast<double>(c.z) - a.z };
        const double d[3]{ direction.x, direction.y, direction.z };
        const double p[3]{ d[1] * edge2[2] - d[2] * edge2[1], d[2] * edge2[0] - d[0] * edge2[2], d[0] * edge2[1] - d[1] * edge2[0] };
        const double determinant = edge1[0] * p[0] + edge1[1] * p[1] + edge1[2] * p[2];
        if (!std::isfinite(determinant) || std::abs(determinant) < 1.0e-12) return false;
        const double t[3]{ static_cast<double>(origin.x) - a.x, static_cast<double>(origin.y) - a.y, static_cast<double>(origin.z) - a.z };
        const double u = (t[0] * p[0] + t[1] * p[1] + t[2] * p[2]) / determinant;
        if (!std::isfinite(u) || u < -1.0e-7 || u > 1.0 + 1.0e-7) return false;
        const double q[3]{ t[1] * edge1[2] - t[2] * edge1[1], t[2] * edge1[0] - t[0] * edge1[2], t[0] * edge1[1] - t[1] * edge1[0] };
        const double v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) / determinant;
        const double hit = (edge2[0] * q[0] + edge2[1] * q[1] + edge2[2] * q[2]) / determinant;
        if (!std::isfinite(v) || v < -1.0e-7 || u + v > 1.0 + 1.0e-7 || !std::isfinite(hit) || hit < 0) return false;
        distance = static_cast<float>(hit);
        return std::isfinite(distance);
    }

    // The pinned SE 1.5.97 vertex layout stores float4 position even when the
    // legacy FULLPREC bit is clear. CommonLib VertexDesc::GetSize agrees; decoded
    // Talos/Shrine NIFs have valid float32 positions with this bit absent.
    inline std::uint32_t SSEVertexStride(std::uint64_t descriptor) noexcept
    {
        const auto stride = static_cast<std::uint32_t>(descriptor & 0xFU) * 4U;
        return ((descriptor >> 44) & 1U) && stride >= 16U && stride <= 64U ? stride : 0U;
    }

    template <class Point>
    inline bool ReadFloatPosition(const std::uint8_t* vertices, std::uint32_t count,
        std::uint32_t stride, std::uint32_t index, Point& out) noexcept
    {
        if (!vertices || index >= count || stride < 12U || stride > 64U) return false;
        float xyz[3]{};
        std::memcpy(xyz, vertices + static_cast<std::size_t>(index) * stride, sizeof(xyz));
        if (!std::isfinite(xyz[0]) || !std::isfinite(xyz[1]) || !std::isfinite(xyz[2])) return false;
        out = { xyz[0], xyz[1], xyz[2] };
        return true;
    }

    // SE 1.5.97 MoveTo: set bhkNiCollisionObject::kReset, THEN NiAVObject::Update.
    // MoveHavok only marks this flag; it does not move a rigid body immediately.
    template <class ResetCollision, class UpdateScene>
    inline void FlushPlacement(ResetCollision&& resetCollision, UpdateScene&& updateScene)
    {
        resetCollision();
        updateScene();
    }

    // Discontinuous editor placement needs zero render velocity. SE's normal
    // world update preserves the old matrix once per frame, including restore.
    template <class Object>
    inline void SettleRenderHistory(Object& object) noexcept
    {
        object.previousWorld = object.world;
    }

    struct ParticleRotation
    {
        std::array<std::array<double, 3>, 3> entry{};
        template <class Point>
        inline Point operator*(const Point& p) const noexcept
        {
            return { static_cast<float>(entry[0][0] * p.x + entry[0][1] * p.y + entry[0][2] * p.z),
                static_cast<float>(entry[1][0] * p.x + entry[1][1] * p.y + entry[1][2] * p.z),
                static_cast<float>(entry[2][0] * p.x + entry[2][1] * p.y + entry[2][2] * p.z) };
        }
    };

    struct ParticleMapping
    {
        ParticleRotation rotate{};
        std::array<double, 3> translate{};
        double scale{1.0};
        template <class Point>
        inline Point operator*(const Point& p) const noexcept
        {
            return { static_cast<float>((rotate.entry[0][0] * p.x + rotate.entry[0][1] * p.y + rotate.entry[0][2] * p.z) * scale + translate[0]),
                static_cast<float>((rotate.entry[1][0] * p.x + rotate.entry[1][1] * p.y + rotate.entry[1][2] * p.z) * scale + translate[1]),
                static_cast<float>((rotate.entry[2][0] * p.x + rotate.entry[2][1] * p.y + rotate.entry[2][2] * p.z) * scale + translate[2]) };
        }
    };

    template <class Frame>
    inline ParticleMapping ParticlePlacementMapping(const Frame& beforeRoot, const Frame& afterRoot,
        const Frame& beforeParticles, const Frame& afterParticles) noexcept
    {
        // Equivalent to afterParticles^-1 * afterRoot * beforeRoot^-1 *
        // beforeParticles, with double intermediates. Float frame composition
        // loses small editor motions when world coordinates are around 26000.
        using Matrix = std::array<std::array<double, 3>, 3>;
        const auto matrix = [](const auto& source) {
            Matrix out{};
            for (unsigned r = 0; r < 3; ++r) for (unsigned c = 0; c < 3; ++c) out[r][c] = source.entry[r][c];
            return out;
        };
        const auto transpose = [](const Matrix& a) {
            Matrix out{};
            for (unsigned r = 0; r < 3; ++r) for (unsigned c = 0; c < 3; ++c) out[r][c] = a[c][r];
            return out;
        };
        const auto multiply = [](const Matrix& a, const Matrix& b) {
            Matrix out{};
            for (unsigned r = 0; r < 3; ++r) for (unsigned c = 0; c < 3; ++c)
                for (unsigned k = 0; k < 3; ++k) out[r][c] += a[r][k] * b[k][c];
            return out;
        };
        const auto rootRotation = multiply(matrix(afterRoot.rotate), transpose(matrix(beforeRoot.rotate)));
        const auto inverseParticles = transpose(matrix(afterParticles.rotate));
        const double rootScale = static_cast<double>(afterRoot.scale) / beforeRoot.scale;
        const std::array<double, 3> oldOffset{
            static_cast<double>(beforeParticles.translate.x) - beforeRoot.translate.x,
            static_cast<double>(beforeParticles.translate.y) - beforeRoot.translate.y,
            static_cast<double>(beforeParticles.translate.z) - beforeRoot.translate.z };
        std::array<double, 3> worldOffset{
            static_cast<double>(afterRoot.translate.x) - afterParticles.translate.x,
            static_cast<double>(afterRoot.translate.y) - afterParticles.translate.y,
            static_cast<double>(afterRoot.translate.z) - afterParticles.translate.z };
        for (unsigned r = 0; r < 3; ++r) for (unsigned k = 0; k < 3; ++k)
            worldOffset[r] += rootRotation[r][k] * oldOffset[k] * rootScale;
        ParticleMapping out{};
        out.rotate.entry = multiply(inverseParticles, multiply(rootRotation, matrix(beforeParticles.rotate)));
        out.scale = rootScale * beforeParticles.scale / afterParticles.scale;
        for (unsigned r = 0; r < 3; ++r) for (unsigned k = 0; k < 3; ++k)
            out.translate[r] += inverseParticles[r][k] * worldOffset[k] / afterParticles.scale;
        return out;
    }

    // World-space PSys positions live outside the REFR hierarchy. Transport the
    // existing pool into its new particle frame; preserve age, count and clocks.
    template <class Data, class Frame>
    inline bool TransportParticlePool(Data& data, const Frame& mapping, std::uint32_t& moved) noexcept
    {
        moved = 0;
        const std::uint32_t active = data.numVertices;
        const std::uint32_t added = data.addedParticleCount;
        const std::uint32_t addedBase = data.addedParticlesBase;
        const std::uint32_t count = active + added;
        const auto scale = std::abs(mapping.scale);
        // SE AddParticle reserves [addedBase, addedBase+added) separately from
        // [0, active); ResolveAddedParticles compacts them later. Leave any gap
        // and all counters intact, and include the reserved initialized pool.
        if (active > data.maxNumVertices || (added && (addedBase < active || addedBase + added > data.maxNumVertices)) ||
            (count && !data.positions) ||
            !std::isfinite(scale) || scale < 1.0e-8F) return false;
        const auto index = [=](std::uint32_t slot) { return slot < active ? slot : addedBase + slot - active; };
        const auto finite = [](const auto& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); };
        // Validate the whole pool first: a malformed entry cannot leave a
        // half-transformed emitter or change simulation ownership.
        for (std::uint32_t slot = 0; slot < count; ++slot) {
            const auto i = index(slot);
            if (!finite(data.positions[i]) || !finite(mapping * data.positions[i])) return false;
            if (data.particleInfo && (!finite(data.particleInfo[i].velocity) ||
                !finite((mapping.rotate * data.particleInfo[i].velocity) * mapping.scale))) return false;
            if (data.radii && (!std::isfinite(data.radii[i]) || !std::isfinite(static_cast<float>(data.radii[i] * scale)))) return false;
            if (data.sizes && (!std::isfinite(data.sizes[i]) || !std::isfinite(static_cast<float>(data.sizes[i] * scale)))) return false;
            if (data.rotationAxes && (!finite(data.rotationAxes[i]) || !finite(mapping.rotate * data.rotationAxes[i]))) return false;
        }
        if (!finite(data.bound.center) || !finite(mapping * data.bound.center) ||
            !std::isfinite(data.bound.radius) || !std::isfinite(static_cast<float>(data.bound.radius * scale))) return false;
        for (std::uint32_t slot = 0; slot < count; ++slot) {
            const auto i = index(slot);
            data.positions[i] = mapping * data.positions[i];
            if (data.particleInfo) data.particleInfo[i].velocity = (mapping.rotate * data.particleInfo[i].velocity) * mapping.scale;
            if (data.radii) data.radii[i] *= scale;
            if (data.sizes) data.sizes[i] *= scale;
            if (data.rotationAxes) data.rotationAxes[i] = mapping.rotate * data.rotationAxes[i];
        }
        data.bound.center = mapping * data.bound.center;
        data.bound.radius *= scale;
        moved = count;
        return true;
    }

    // Same acquisition/protection budget as the working technical Pose helpers.
    inline constexpr float kAcquirePixels = 20.0F;
    inline constexpr float kProtectPixels = 28.0F;

    // Values match GWE's private handles, without introducing an engine dependency.
    inline std::uint8_t ClassifyHandle(std::uint8_t tool, float r, float g, float b) noexcept
    {
        if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) return 0U;
        if (tool == 2U) return (r > 0.55F || g > 0.55F || b > 0.55F) ? 10U : 0U;
        if (r > 0.80F && g < 0.20F && b < 0.20F) return tool == 0U ? 1U : 7U;
        if (g > 0.80F && r < 0.20F && b < 0.20F) return tool == 0U ? 2U : 8U;
        if (b > 0.80F && r < 0.20F && g < 0.20F) return tool == 0U ? 3U : 9U;
        if (tool != 0U) return 0U;
        if (r > 0.80F && g > 0.80F && b < 0.25F) return 4U;
        if (r > 0.75F && g > 0.30F && g < 0.80F && b < 0.25F) return 5U;
        if (r > 0.75F && g < 0.25F && b > 0.65F) return 6U;
        return 0U;
    }

    inline bool UsableAxis(float x, float y, float width, float height) noexcept
    {
        const float pixels = std::hypot(x * width, y * height);
        return std::isfinite(pixels) && pixels >= 8.0F;
    }

    inline bool UsablePlane(float ax, float ay, float bx, float by) noexcept
    {
        const float lengths = std::hypot(ax, ay) * std::hypot(bx, by);
        const float det = ax * by - ay * bx;
        return std::isfinite(lengths) && lengths > 0.0F && std::abs(det) / lengths >= 0.04F;
    }

    inline float WrappedDistance(float a, float b) noexcept
    {
        return std::abs(std::remainder(a - b, 2.0F * std::numbers::pi_v<float>));
    }

    // Column-major D3D projection from the frame whose ring was picked.
    // Freeze it at capture so a later camera/FOV update cannot change the solve.
    inline bool InvertProjection(const std::array<float, 16>& projection,
        std::array<double, 16>& inverse) noexcept
    {
        double work[4][8]{};
        for (unsigned r = 0; r < 4; ++r) {
            for (unsigned c = 0; c < 4; ++c) {
                const auto value = projection[c * 4 + r];
                if (!std::isfinite(value)) return false;
                work[r][c] = value;
            }
            work[r][r + 4] = 1.0;
        }
        for (unsigned c = 0; c < 4; ++c) {
            unsigned pivot = c;
            for (unsigned r = c + 1; r < 4; ++r)
                if (std::abs(work[r][c]) > std::abs(work[pivot][c])) pivot = r;
            if (std::abs(work[pivot][c]) < 1.0e-12) return false;
            if (pivot != c)
                for (unsigned k = 0; k < 8; ++k) std::swap(work[pivot][k], work[c][k]);
            const auto divisor = work[c][c];
            for (auto& value : work[c]) value /= divisor;
            for (unsigned r = 0; r < 4; ++r) {
                if (r == c) continue;
                const auto factor = work[r][c];
                for (unsigned k = 0; k < 8; ++k) work[r][k] -= factor * work[c][k];
            }
        }
        std::array<double, 16> candidate{};
        for (unsigned r = 0; r < 4; ++r)
            for (unsigned c = 0; c < 4; ++c) {
                const auto value = work[r][c + 4];
                if (!std::isfinite(value)) return false;
                candidate[c * 4 + r] = value;
            }
        inverse = candidate;
        return true;
    }

    template <class Point>
    inline bool PresentedRay(const std::array<double, 16>& inverse,
        const std::array<float, 4>& viewport, float width, float height,
        float screenX, float screenY, Point& origin, Point& direction) noexcept
    {
        if (!std::isfinite(screenX) || !std::isfinite(screenY) ||
            !std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0) return false;
        for (const auto value : viewport) if (!std::isfinite(value)) return false;
        if (viewport[2] <= 0 || viewport[3] <= 0) return false;
        const double x = ((static_cast<double>(screenX) * width - viewport[0]) / viewport[2]) * 2.0 - 1.0;
        const double y = 1.0 - ((static_cast<double>(screenY) * height - viewport[1]) / viewport[3]) * 2.0;
        const auto unproject = [&](double z, std::array<double, 3>& out) {
            const double clip[4]{ x, y, z, 1.0 };
            double world[4]{};
            for (unsigned r = 0; r < 4; ++r)
                for (unsigned c = 0; c < 4; ++c) world[r] += inverse[c * 4 + r] * clip[c];
            if (!std::isfinite(world[3]) || std::abs(world[3]) < 1.0e-12) return false;
            out = { world[0] / world[3], world[1] / world[3], world[2] / world[3] };
            return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
        };
        std::array<double, 3> nearWorld{}, middleWorld{}, delta{};
        // Mid-depth defines the same ray without an infinite far endpoint.
        if (!unproject(0.0, nearWorld) || !unproject(0.5, middleWorld)) return false;
        double lengthSquared{};
        for (unsigned i = 0; i < 3; ++i) {
            delta[i] = middleWorld[i] - nearWorld[i];
            lengthSquared += delta[i] * delta[i];
        }
        const auto length = std::sqrt(lengthSquared);
        if (!std::isfinite(length) || length < 1.0e-6F) return false;
        origin = { static_cast<float>(nearWorld[0]), static_cast<float>(nearWorld[1]), static_cast<float>(nearWorld[2]) };
        direction = { static_cast<float>(delta[0] / length), static_cast<float>(delta[1] / length),
            static_cast<float>(delta[2] / length) };
        return true;
    }

    template <class Point>
    inline bool RingVector(const Point& origin, const Point& direction,
        const Point& pivot, const Point& axis, Point& out) noexcept
    {
        const auto facing = direction.Dot(axis);
        if (!std::isfinite(facing) || std::abs(facing) < 1.0e-5F) return false;
        const auto distance = (pivot - origin).Dot(axis) / facing;
        if (!std::isfinite(distance) || distance < 0.0F) return false;
        auto radial = origin + direction * distance - pivot;
        radial = radial - axis * radial.Dot(axis);
        const auto length = std::sqrt(radial.SqrLength());
        if (!std::isfinite(length) || length < 1.0e-4F) return false;
        out = radial * (1.0F / length);
        return true;
    }

    template <class Point>
    inline bool RingAngle(const Point& axis, const Point& start,
        const Point& current, float& out) noexcept
    {
        const auto sine = axis.Dot(start.Cross(current));
        const auto cosine = start.Dot(current);
        if (!std::isfinite(sine) || !std::isfinite(cosine) ||
            sine * sine + cosine * cosine < 1.0e-8F) return false;
        out = std::atan2(sine, cosine);
        return true;
    }

    class RotationGesture final
    {
    public:
        bool Observe(float wrapped, float& angle) noexcept
        {
            if (!std::isfinite(wrapped)) return false;
            const auto step = std::remainder(wrapped - previous_, 2.0F * std::numbers::pi_v<float>);
            const auto total = total_ + step;
            if (!std::isfinite(total)) return false;
            previous_ = wrapped;
            total_ = total;
            angle = total_;
            return true;
        }
    private:
        float previous_{}, total_{};
    };

    // Native reference angles use NiMatrix3 XYZ (also used by MoveToNode).
    // Match Lighting's world delta * captured matrix; Euler component addition
    // changes a different axis when the existing object orientation is tilted.
    template <class Matrix, class Point>
    inline bool RotateWorldEuler(const Point& start, unsigned axis,
        float angle, Point& out) noexcept
    {
        if (axis >= 3 || !std::isfinite(angle) || !std::isfinite(start.x) ||
            !std::isfinite(start.y) || !std::isfinite(start.z)) return false;
        angle = std::remainder(angle, 2.0F * std::numbers::pi_v<float>);
        if (std::abs(angle) < 1.0e-6F) { out = start; return true; }
        Matrix base{}, delta{};
        base.SetEulerAnglesXYZ(start.x, start.y, start.z);
        delta.SetEulerAnglesXYZ(axis == 0 ? angle : 0.0F,
            axis == 1 ? angle : 0.0F, axis == 2 ? angle : 0.0F);
        const auto rotated = delta * base;
        Point candidate{};
        for (unsigned r = 0; r < 3; ++r)
            for (unsigned c = 0; c < 3; ++c)
                if (!std::isfinite(rotated.entry[r][c])) return false;
        const auto& r = rotated.entry;
        const auto cosineY = std::hypot(r[0][0], r[0][1]);
        candidate.y = std::atan2(-r[0][2], cosineY);
        if (cosineY > 1.0e-6F) {
            candidate.x = std::atan2(r[1][2], r[2][2]);
            candidate.z = std::atan2(r[0][1], r[0][0]);
        } else {
            // Choose the valid z=0 gimbal branch with the XYZ signs used by
            // NiMatrix3::SetEulerAnglesXYZ. Zero-motion kept the exact start above.
            candidate.x = std::atan2(candidate.y > 0.0F ? r[1][0] : -r[1][0], r[1][1]);
            candidate.z = 0.0F;
        }
        if (!std::isfinite(candidate.x) || !std::isfinite(candidate.y) || !std::isfinite(candidate.z)) return false;
        out = candidate;
        return true;
    }

    // Accumulate solid geometry in the reference root's local frame. Keeping
    // this anchor local avoids rotation-dependent world AABBs and particle drift.
    template <class Point>
    struct VisualBounds final
    {
        Point minimum{}, maximum{};
        bool populated{};

        static bool Finite(const Point& p) noexcept
        {
            return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        }
        bool Add(const Point& p) noexcept
        {
            if (!Finite(p)) return false;
            if (!populated) { minimum = maximum = p; populated = true; return true; }
            minimum = { std::min(minimum.x, p.x), std::min(minimum.y, p.y), std::min(minimum.z, p.z) };
            maximum = { std::max(maximum.x, p.x), std::max(maximum.y, p.y), std::max(maximum.z, p.z) };
            return true;
        }
        bool Merge(const VisualBounds& other) noexcept
        {
            return other.populated && Add(other.minimum) && Add(other.maximum);
        }
        template <class Frame>
        bool AddModelBound(const Frame& frame, const Point& center, float radius) noexcept
        {
            if (!Finite(center) || !std::isfinite(radius) || radius <= 0 ||
                !std::isfinite(frame.scale) || std::abs(frame.scale) < 1.0e-8F) return false;
            VisualBounds leaf{};
            for (unsigned corner = 0; corner < 8; ++corner) {
                const Point point{ center.x + ((corner & 1U) ? radius : -radius),
                    center.y + ((corner & 2U) ? radius : -radius),
                    center.z + ((corner & 4U) ? radius : -radius) };
                if (!leaf.Add(frame * point)) return false;
            }
            return Merge(leaf);
        }
        bool Center(Point& out) const noexcept
        {
            if (!populated) return false;
            const Point candidate{ static_cast<float>((static_cast<double>(minimum.x) + maximum.x) * 0.5),
                static_cast<float>((static_cast<double>(minimum.y) + maximum.y) * 0.5),
                static_cast<float>((static_cast<double>(minimum.z) + maximum.z) * 0.5) };
            if (!Finite(candidate)) return false;
            out = candidate;
            return true;
        }
    };

    // REFR stores the authored origin, while the gizmo displays the mesh center.
    // Orbit that origin with the same world delta matrix used for orientation.
    template <class Matrix, class Point>
    inline bool RotateOriginAroundPivot(const Point& start, const Point& pivot,
        unsigned axis, float angle, Point& out) noexcept
    {
        if (axis >= 3 || !std::isfinite(angle) || !VisualBounds<Point>::Finite(start) ||
            !VisualBounds<Point>::Finite(pivot)) return false;
        angle = std::remainder(angle, 2.0F * std::numbers::pi_v<float>);
        if (std::abs(angle) < 1.0e-6F) { out = start; return true; }
        Matrix delta{};
        delta.SetEulerAnglesXYZ(axis == 0 ? angle : 0.0F,
            axis == 1 ? angle : 0.0F, axis == 2 ? angle : 0.0F);
        const auto candidate = pivot + delta * (start - pivot);
        if (!VisualBounds<Point>::Finite(candidate)) return false;
        out = candidate;
        return true;
    }

    template <class Point>
    inline bool ScaleOriginAroundPivot(const Point& start, const Point& pivot,
        float startScale, float targetScale, Point& out) noexcept
    {
        if (!VisualBounds<Point>::Finite(start) || !VisualBounds<Point>::Finite(pivot) ||
            !std::isfinite(startScale) || startScale <= 0 ||
            !std::isfinite(targetScale) || targetScale <= 0) return false;
        if (startScale == targetScale) { out = start; return true; }
        const double ratio = static_cast<double>(targetScale) / startScale;
        const Point candidate{ static_cast<float>(pivot.x + (static_cast<double>(start.x) - pivot.x) * ratio),
            static_cast<float>(pivot.y + (static_cast<double>(start.y) - pivot.y) * ratio),
            static_cast<float>(pivot.z + (static_cast<double>(start.z) - pivot.z) * ratio) };
        if (!VisualBounds<Point>::Finite(candidate)) return false;
        out = candidate;
        return true;
    }

    // Peeking never advances history. The native owner commits only after the
    // reference identity and transform writer succeeded; rejected writes retain redo.
    template <class Transform, std::size_t Capacity>
    class History final
    {
    public:
        struct Entry final { std::uint32_t formId{}; Transform before{}, after{}; };
        bool Push(std::uint32_t id, const Transform& before, const Transform& after, bool changed) noexcept
        {
            if (!id || !changed) return false;
            if (cursor_ < count_) count_ = cursor_;
            if (count_ == Capacity) {
                for (std::size_t i = 1; i < count_; ++i) items_[i - 1] = items_[i];
                --count_;
                if (cursor_) --cursor_;
            }
            items_[count_++] = { id, before, after };
            cursor_ = count_;
            return true;
        }
        const Entry* UndoEntry() const noexcept { return cursor_ ? &items_[cursor_ - 1] : nullptr; }
        const Entry* RedoEntry() const noexcept { return cursor_ < count_ ? &items_[cursor_] : nullptr; }
        void CommitUndo() noexcept { if (cursor_) --cursor_; }
        void CommitRedo() noexcept { if (cursor_ < count_) ++cursor_; }
        void Erase(std::uint32_t id) noexcept
        {
            std::size_t nextCount{},nextCursor{};
            for(std::size_t i=0;i<count_;++i) if(items_[i].formId!=id) {
                if(i<cursor_) ++nextCursor;
                items_[nextCount++]=items_[i];
            }
            count_=nextCount;cursor_=nextCursor;
        }
        void Clear() noexcept { count_ = cursor_ = 0U; }
        bool CanUndo() const noexcept { return cursor_ != 0U; }
        bool CanRedo() const noexcept { return cursor_ < count_; }
        std::size_t UndoDepth() const noexcept { return cursor_; }
    private:
        static_assert(Capacity > 0U);
        std::array<Entry, Capacity> items_{};
        std::size_t count_{}, cursor_{};
    };
}
