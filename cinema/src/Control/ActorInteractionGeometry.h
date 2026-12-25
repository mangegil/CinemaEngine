#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace Cinema::Control::ActorInteractionGeometry
{
    // Leave margin inside the 64-unit Player arrival radius: the path watcher
    // must never stop an approach before the object itself is reachable.
    inline constexpr float kApproachOffset=48.0F;
    inline constexpr float kFurnitureApproachOffset=24.0F;
    inline constexpr float kFurnitureEntryRadius=96.0F;
    // Probe progressively farther from the native entry anchor *along the
    // Skyrim-allowed entrance directions*. Strictly within the 96-unit
    // physical entry envelope; no raw-origin shortcut or actor teleport.
    inline constexpr std::array<float,3> kFurnitureProbeOffsets{24.0F,40.0F,56.0F};
    [[nodiscard]] inline bool FurnitureProbeOffsetAllowed(float radius) noexcept
    {return std::isfinite(radius)&&radius>=kFurnitureApproachOffset&&
        radius<=kFurnitureEntryRadius-32.0F;}
    struct Point final
    {
        float x{},y{},z{};
        Point operator+(Point b) const noexcept {return {x+b.x,y+b.y,z+b.z};}
        Point operator-(Point b) const noexcept {return {x-b.x,y-b.y,z-b.z};}
        Point operator*(float s) const noexcept {return {x*s,y*s,z*s};}
    };
    inline bool Finite(Point p) noexcept {return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);}
    inline float Dot(Point a,Point b) noexcept {return a.x*b.x+a.y*b.y+a.z*b.z;}
    inline bool ValidBounds(Point lo,Point hi) noexcept
    {return Finite(lo)&&Finite(hi)&&hi.x>=lo.x&&hi.y>=lo.y&&hi.z>=lo.z&&
        hi.x-lo.x<=4096&&hi.y-lo.y<=4096&&hi.z-lo.z<=4096&&
        (hi.x-lo.x)+(hi.y-lo.y)+(hi.z-lo.z)>=8.0F;}
    inline Point BoundSurface(Point p,Point lo,Point hi) noexcept
    {
        Point out{std::clamp(p.x,lo.x,hi.x),std::clamp(p.y,lo.y,hi.y),std::clamp(p.z,lo.z,hi.z)};
        if(p.x<lo.x||p.x>hi.x||p.y<lo.y||p.y>hi.y||p.z<lo.z||p.z>hi.z)return out;
        const std::array<float,6> gaps{p.x-lo.x,hi.x-p.x,p.y-lo.y,hi.y-p.y,p.z-lo.z,hi.z-p.z};
        const auto side=static_cast<unsigned>(std::min_element(gaps.begin(),gaps.end())-gaps.begin());
        switch(side){case 0:out.x=lo.x;break;case 1:out.x=hi.x;break;
        case 2:out.y=lo.y;break;case 3:out.y=hi.y;break;
        case 4:out.z=lo.z;break;default:out.z=hi.z;break;}
        return out;
    }
    // Prefer the Player's current floor and a visible side, not merely the
    // closest point in 3D (which may be across a wall or on another platform).
    inline float ApproachCost(Point from,Point ground,bool clear) noexcept
    {
        if(!Finite(from)||!Finite(ground))return std::numeric_limits<float>::infinity();
        const float rise=std::abs(from.z-ground.z);
        return std::hypot(from.x-ground.x,from.y-ground.y)+rise*3.0F+
            (rise>48.0F?600.0F:0.0F)+(clear?0.0F:500.0F);
    }
    inline bool AlternativeGround(Point oldGoal,Point next) noexcept
    {return Finite(oldGoal)&&Finite(next)&&std::hypot(oldGoal.x-next.x,oldGoal.y-next.y)>48.0F;}
    inline bool MayReplanActivator(bool player,bool approach,bool nativeFailed,unsigned attempts) noexcept
    {return player&&approach&&nativeFailed&&attempts==0U;}
    // A target above/below the actor can require traversing a different navmesh
    // level before a physical contact is available. Never mistake it for reach.
    inline bool ElevatedStageEligible(float actorZ,float objectZ) noexcept
    {return std::isfinite(actorZ)&&std::isfinite(objectZ)&&
        std::abs(actorZ-objectZ)>256.0F&&std::abs(actorZ-objectZ)<4096.0F;}
    inline bool ShouldResolveStage(bool nativeCompleted,bool arrived) noexcept
    {return nativeCompleted||arrived;}
    inline Point Segment(Point p,Point a,Point b) noexcept
    {
        const auto d=b-a;const auto length=Dot(d,d);
        return a+d*(length>1.0e-8F?std::clamp(Dot(p-a,d)/length,0.0F,1.0F):0.0F);
    }
    inline Point Triangle(Point p,Point a,Point b,Point c) noexcept
    {
        const auto ab=b-a,ac=c-a,ap=p-a;
        const auto d1=Dot(ab,ap),d2=Dot(ac,ap);
        if(d1<=0&&d2<=0)return a;
        const auto bp=p-b;const auto d3=Dot(ab,bp),d4=Dot(ac,bp);
        if(d3>=0&&d4<=d3)return b;
        const auto vc=d1*d4-d3*d2;
        if(vc<=0&&d1>=0&&d3<=0)return a+ab*(d1/std::max(d1-d3,1.0e-8F));
        const auto cp=p-c;const auto d5=Dot(ab,cp),d6=Dot(ac,cp);
        if(d6>=0&&d5<=d6)return c;
        const auto vb=d5*d2-d1*d6;
        if(vb<=0&&d2>=0&&d6<=0)return a+ac*(d2/std::max(d2-d6,1.0e-8F));
        const auto va=d3*d6-d5*d4;
        if(va<=0&&(d4-d3)>=0&&(d5-d6)>=0)return b+(c-b)*((d4-d3)/std::max((d4-d3)+(d5-d6),1.0e-8F));
        const auto sum=va+vb+vc;
        if(std::abs(sum)>1.0e-8F)return a+ab*(vb/sum)+ac*(vc/sum);
        const auto x=Segment(p,a,b),y=Segment(p,b,c),z=Segment(p,c,a);
        return Dot(p-x,p-x)<=Dot(p-y,p-y)?(Dot(p-x,p-x)<=Dot(p-z,p-z)?x:z):(Dot(p-y,p-y)<=Dot(p-z,p-z)?y:z);
    }
    inline float BodyGap(float feet,float top,float surface) noexcept
    {return surface<feet?feet-surface:surface>top?surface-top:0.0F;}
    inline bool FurnitureInReach(Point feet,Point entry,Point ground) noexcept
    {
        return Finite(feet)&&Finite(entry)&&Finite(ground)&&
            std::hypot(feet.x-entry.x,feet.y-entry.y)<=kFurnitureEntryRadius&&
            std::abs(feet.z-ground.z)<=32.0F&&std::abs(entry.z-ground.z)<=64.0F;
    }
    inline bool InReach(Point feet,float height,Point surface) noexcept
    {
        return Finite(feet)&&Finite(surface)&&std::isfinite(height)&&height>0&&
            std::hypot(feet.x-surface.x,feet.y-surface.y)<=128.0F&&
            BodyGap(feet.z,feet.z+height,surface.z)<=64.0F;
    }
    // Probe the actor's own floor before casting from above a tall object.
    // A high cast can land on a ceiling/platform before reaching that floor.
    inline std::array<float,3> GroundProbeHeights(float feet,float height,float surface) noexcept
    {return {feet+48.0F,feet+height,surface+128.0F};}
    inline bool GoalIdentity(unsigned expected,unsigned live,unsigned base,bool dynamic) noexcept
    {return dynamic&&expected!=0&&expected==live&&base==0x3BU;}
}
