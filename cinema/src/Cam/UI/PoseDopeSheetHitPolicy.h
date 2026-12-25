#pragma once
// Distinguishes deliberate marquee drag from an ordinary mouse click.
// All distances are in the same Scaleform stage-local units used for
// drawing key diamonds. No changes to key data or playback.
#include "UI/PoseDopeSheetViewport.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <limits>
#include <utility>
#include <vector>

namespace Cinema::UI::PoseDopeSheetHit
{
    // The summary is a virtual row; it must not swallow real rows in a marquee.
    // A single contiguous row interval is traversed once, including row zero.
    template<class Visit> inline void VisitMarqueeRows(std::size_t first,
        std::size_t last, std::size_t count, Visit visit)
    {
        if(first>last || first>=count)return;
        last=std::min(last,count-1);
        for(auto row=first;row<=last;++row)visit(row);
    }
    inline constexpr float kDragThreshold = 7.0F;
    inline constexpr float kSingleKeyRadius = 5.0F;
    inline constexpr float kDrawDecimation = 3.0F;
    inline constexpr float kSpanHandleRadius=5.0F;
    enum class SpanGrip:std::uint8_t{None,Body,Left,Right};
    [[nodiscard]] inline SpanGrip PickSpan(const PoseDopeViewport::View& view,float x,float width,
        std::uint32_t first,std::uint32_t last) noexcept
    {
        if(first>=last||width<=0||!std::isfinite(x)||x<0||x>width)return SpanGrip::None;
        const auto a=view.FractionAt(static_cast<float>(first))*width;
        const auto b=view.FractionAt(static_cast<float>(last))*width;
        const bool left=a>=0&&a<=width&&std::abs(x-a)<=kSpanHandleRadius;
        const bool right=b>=0&&b<=width&&std::abs(x-b)<=kSpanHandleRadius;
        if(left||right)return left&&(!right||std::abs(x-a)<=std::abs(x-b))?SpanGrip::Left:SpanGrip::Right;
        return x>a&&x<b?SpanGrip::Body:SpanGrip::None;
    }
    [[nodiscard]] inline std::pair<std::uint32_t,std::uint32_t> AdjustSpan(
        std::uint32_t first,std::uint32_t last,std::int64_t delta,std::uint32_t frames,SpanGrip grip) noexcept
    {
        if(frames<2||first>=last||last>=frames)return {first,last};
        const auto a=static_cast<std::int64_t>(first),b=static_cast<std::int64_t>(last);
        const auto end=static_cast<std::int64_t>(frames-1);
        if(grip==SpanGrip::Left)return {static_cast<std::uint32_t>(std::clamp<std::int64_t>(a+delta,0,b-1)),last};
        if(grip==SpanGrip::Right)return {first,static_cast<std::uint32_t>(std::clamp(b+delta,a+1,end))};
        if(grip==SpanGrip::Body){delta=std::clamp(delta,-a,end-b);return {
            static_cast<std::uint32_t>(a+delta),static_cast<std::uint32_t>(b+delta)};}
        return {first,last};
    }
    // Visual geometry and picking use the same minimum-width capsule.
    // Even a zero-duration key has a centre grip and two resize edges.
    struct ObjectBounds{float left{},right{};};
    [[nodiscard]] inline ObjectBounds KeyObjectBounds(const PoseDopeViewport::View& view,
        float width,std::uint32_t first,std::uint32_t last) noexcept
    {
        const auto a=view.FractionAt(static_cast<float>(first))*width;
        const auto b=view.FractionAt(static_cast<float>(last))*width;
        const auto pad=first==last ? std::min(6.0F,width*0.5F/std::max(1.0F,view.Span())) :
            std::max(0.0F,(12.0F-(b-a))*0.5F);
        return {a-pad,b+pad};
    }
    template<class Objects> [[nodiscard]] inline std::vector<std::size_t> VisibleObjects(
        const Objects& objects,const PoseDopeViewport::View& view,float width)
    {
        std::vector<std::size_t> result;
        // A frame's visibility depends only on the viewport, never on its neighbours.
        result.reserve(objects.size());
        for(std::size_t i=0;i<objects.size();++i){
            const auto& o=objects[i];
            const auto bounds=KeyObjectBounds(view,width,o.first,o.last);
            if(bounds.right>=0 && bounds.left<=width)result.push_back(i);
        }
        return result;
    }
    struct ObjectHit {std::size_t index{};SpanGrip grip{SpanGrip::None};};
    template<class Objects> [[nodiscard]] inline std::optional<ObjectHit> PickObject(
        const Objects& objects,const PoseDopeViewport::View& view,float x,float width)
    {
        if(!std::isfinite(x)||x<0||x>width)return std::nullopt;
        std::optional<ObjectHit> hit;float best=std::numeric_limits<float>::max();
        for(auto i:VisibleObjects(objects,view,width)){
            const auto& o=objects[i];const auto b=KeyObjectBounds(view,width,o.first,o.last);
            if(x<b.left-2.0F||x>b.right+2.0F)continue;
            const auto dl=std::abs(x-b.left),dr=std::abs(x-b.right);
            const bool left=b.left>=-1.0F&&dl<=3.5F,right=b.right<=width+1.0F&&dr<=3.5F;
            const auto grip=left&&(!right||dl<=dr)?SpanGrip::Left:right?SpanGrip::Right:SpanGrip::Body;
            // Point centre wins over an overlapping aggregate duration;
            // exact edges then win over bodies. Shortest body wins ties.
            const auto middle=std::abs(x-(b.left+b.right)*0.5F);
            const auto score=o.first==o.last&&middle<=2.5F?middle:
                grip==SpanGrip::Left?3.0F+dl:grip==SpanGrip::Right?3.0F+dr:
                10.0F+std::min(10000.0F,b.right-b.left)*0.001F+middle*0.000001F;
            if(score<best){best=score;hit=ObjectHit{i,grip};}
        }
        return hit;
    }
    [[nodiscard]] inline std::pair<std::uint32_t,std::uint32_t> AdjustObject(
        std::uint32_t first,std::uint32_t last,std::int64_t delta,std::uint32_t frames,SpanGrip grip) noexcept
    {
        if(frames<2||first>last||last>=frames)return {first,last};
        const auto a=static_cast<std::int64_t>(first),b=static_cast<std::int64_t>(last);
        const auto end=static_cast<std::int64_t>(frames-1);
        if(grip==SpanGrip::Left)return {static_cast<std::uint32_t>(std::clamp<std::int64_t>(a+delta,0,b)),last};
        if(grip==SpanGrip::Right)return {first,static_cast<std::uint32_t>(std::clamp(b+delta,a,end))};
        if(grip==SpanGrip::Body){delta=std::clamp(delta,-a,end-b);return {
            static_cast<std::uint32_t>(a+delta),static_cast<std::uint32_t>(b+delta)};}
        return {first,last};
    }
    [[nodiscard]] inline bool IsDrag(float startX,float startY,
        float x,float y) noexcept
    {
        if(!std::isfinite(startX)||!std::isfinite(startY)||
           !std::isfinite(x)||!std::isfinite(y))return false;
        const auto dx=x-startX,dy=y-startY;
        return dx*dx+dy*dy>=kDragThreshold*kDragThreshold;
    }
    [[nodiscard]] inline std::optional<std::uint32_t> PickVisibleKey(
        const std::vector<std::uint32_t>& frames,
        const PoseDopeViewport::View& view,float x,float width) noexcept
    {
        if(!std::isfinite(x)||!std::isfinite(width)||width<=0)return std::nullopt;
        float previous=-10.0F,best=kSingleKeyRadius+0.001F;
        std::optional<std::uint32_t> result;
        for(const auto frame:frames){
            const auto center=view.FractionAt(static_cast<float>(frame))*width;
            if(center<-4.0F || center>width+4.0F ||
               center-previous<kDrawDecimation)continue;
            previous=center;
            const auto distance=std::abs(center-x);
            if(distance<=kSingleKeyRadius && distance<best){
                best=distance;result=frame;
            }
        }
        return result;
    }
    [[nodiscard]] inline std::optional<std::pair<std::uint32_t,std::uint32_t>>
    StrictBoxFrames(const PoseDopeViewport::View& view,float x0,float x1,
        float width,std::uint32_t frames) noexcept
    {
        if(frames<2||width<=0||!std::isfinite(x0)||!std::isfinite(x1))
            return std::nullopt;
        const auto a=std::clamp(std::min(x0,x1)/width,0.0F,1.0F);
        const auto b=std::clamp(std::max(x0,x1)/width,0.0F,1.0F);
        // Only markers whose centers actually lie inside the rectangle.
        // Tiny FP slack guards exact-on-border coordinates, NOT a hit radius.
        const auto lo=std::clamp(std::ceil(view.FrameAt(a)-0.0001F),
            0.0F,static_cast<float>(frames-1));
        const auto hi=std::clamp(std::floor(view.FrameAt(b)+0.0001F),
            0.0F,static_cast<float>(frames-1));
        if(lo>hi)return std::nullopt;
        return std::pair{static_cast<std::uint32_t>(lo),
                         static_cast<std::uint32_t>(hi)};
    }
}
