#pragma once

#include "Control/GeneralWorldEditorPolicy.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace Cinema::Control::MarkerPlacementPolicy
{
    inline constexpr std::uint32_t kXMarker = 0x3B;
    inline constexpr std::uint32_t kXMarkerHeading = 0x34;
    inline constexpr float kCreateDistance = 256.0F;
    inline constexpr float kMinimumDistance = 32.0F;
    inline constexpr float kSurfaceClearance = 24.0F;

    inline bool IsMarkerBase(std::uint32_t id) noexcept
    { return id == kXMarker || id == kXMarkerHeading; }

    inline bool CanDeleteOwned(bool owned, std::uint32_t expectedId,
        std::uint32_t liveId, std::uint32_t expectedBase, std::uint32_t liveBase) noexcept
    {
        return owned && expectedId == liveId && (liveId >> 24U) == 0xFFU &&
            IsMarkerBase(expectedBase) && expectedBase == liveBase;
    }

    template<class Point>
    inline bool Finite(const Point& p) noexcept
    { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

    inline std::uint32_t ScrollFirst(std::uint32_t current, std::uint32_t total,
        std::uint32_t visibleRows, bool forward, std::uint32_t rows) noexcept
    {
        const auto last = visibleRows && total > visibleRows ? total - visibleRows : 0U;
        current = std::min(current, last);
        return forward ? current + std::min(rows, last - current) : current - std::min(rows, current);
    }

    template<class Point>
    inline bool RotateHeading(const Point& start, unsigned axis, float delta, Point& target) noexcept
    {
        if(axis != 2U || !Finite(start) || !std::isfinite(delta)) return false;
        constexpr double twoPi = 6.28318530717958647692;
        target = start;
        target.z = static_cast<float>(std::remainder(static_cast<double>(start.z) + delta, twoPi));
        return Finite(target);
    }

    template<class Point>
    inline bool ProjectCenter(const std::array<float,16>& projection,
        const Point& position, float& x, float& y) noexcept
    {
        if (!Finite(position)) return false;
        const double p[4]{position.x,position.y,position.z,1};
        double clip[4]{};
        for(unsigned r=0;r<4;++r) for(unsigned c=0;c<4;++c)
            clip[r]+=projection[c*4+r]*p[c];
        for(const auto v:clip) if(!std::isfinite(v)) return false;
        if(clip[3]<=1.0e-6 || clip[2]<0 || clip[2]>clip[3]) return false;
        x=static_cast<float>((clip[0]/clip[3]+1)*0.5);
        y=static_cast<float>((1-clip[1]/clip[3])*0.5);
        return std::abs(x-0.5F)<=0.005F && std::abs(y-0.5F)<=0.005F;
    }

    // Use the optical center, including pitch/roll/FOV. A node-axis fallback
    // can place objects off screen even when its telemetry says CAMERA_FORWARD.
    template<class Point>
    inline bool CenterPose(const std::array<float,16>& projection, const Point& eye,
        float distance, Point& position, Point& direction) noexcept
    {
        if(!Finite(eye) || !std::isfinite(distance) || distance<kMinimumDistance || distance>kCreateDistance) return false;
        std::array<double,16> inverse{};
        Point nearPoint{}, ray{};
        if(!GeneralWorldEditorPolicy::InvertProjection(projection,inverse) ||
            !GeneralWorldEditorPolicy::PresentedRay(inverse,{0,0,1,1},1,1,0.5F,0.5F,nearPoint,ray) || !Finite(ray)) return false;
        const Point candidate{eye.x+ray.x*distance,eye.y+ray.y*distance,eye.z+ray.z*distance};
        float x{},y{};
        if(!ProjectCenter(projection,candidate,x,y)) return false;
        position=candidate;direction=ray;return true;
    }

    inline bool ShortenForSurface(float hitDistance, float& distance) noexcept
    {
        if(!std::isfinite(hitDistance) || hitDistance<0) return false;
        const auto candidate=std::min(kCreateDistance,hitDistance-kSurfaceClearance);
        if(candidate<kMinimumDistance) return false;
        distance=candidate;return true;
    }

    inline bool CellCoordinate(float position, std::int32_t& coordinate) noexcept
    {
        if(!std::isfinite(position)) return false;
        const double value=std::floor(static_cast<double>(position)/4096.0);
        if(value<std::numeric_limits<std::int32_t>::min() || value>std::numeric_limits<std::int32_t>::max()) return false;
        coordinate=static_cast<std::int32_t>(value);return true;
    }
}
