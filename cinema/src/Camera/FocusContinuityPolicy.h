#pragma once
#include <cmath>

namespace Cinema::Camera::FocusContinuityPolicy
{
    // A loading door can warp the focus root between distant worlds without
    // incrementing Cinema's scene epoch. Never smooth through two cells.
    inline constexpr float kHardReanchorDistance = 4096.0F;
    [[nodiscard]] inline bool HardDiscontinuity(
        float px,float py,float pz,float nx,float ny,float nz) noexcept
    {
        if(!std::isfinite(px)||!std::isfinite(py)||!std::isfinite(pz)||
           !std::isfinite(nx)||!std::isfinite(ny)||!std::isfinite(nz))
           return false;
        const float dx=nx-px,dy=ny-py,dz=nz-pz;
        const float len=std::sqrt(dx*dx+dy*dy+dz*dz);
        return std::isfinite(len)&&len>kHardReanchorDistance;
    }
}
