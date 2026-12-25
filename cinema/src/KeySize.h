#pragma once
// F3l R22: how large a key is drawn in the Dope Sheet and how near a click has to be to take it. Both used to follow the number of
// frames alone, so in a long animation even a key with nothing around it was a dot of one or two pixels. A key now keeps its full
// size while it has room, gives way where the next key is close, and never gets smaller than what can still be seen and clicked.
#include "UI/PoseDopeSheetHitPolicy.h"

namespace Cinema::UI::KeySize
{
    inline constexpr float kFull=5.0F;    // half the diamond, as in a short animation until now
    inline constexpr float kSmallest=3.5F;
    inline constexpr float kReach=8.0F;   // from the middle of the key, also as in a short animation
    inline constexpr float kMiddle=2.5F;  // closer than this is the key itself, whatever bar lies under it

    // First and last frame of everything in the row, in order. The keys that are out of view count too: a key at the edge of the view
    // does not change its size when the one next to it scrolls out.
    template<class Objects> [[nodiscard]] inline std::vector<std::uint32_t> Edges(const Objects& objects)
    {
        std::vector<std::uint32_t> edges;
        edges.reserve(objects.size()*2U);
        for(const auto& o:objects){
            edges.push_back(o.first);
            if(o.last!=o.first)edges.push_back(o.last);
        }
        std::sort(edges.begin(),edges.end());
        edges.erase(std::unique(edges.begin(),edges.end()),edges.end());
        return edges;
    }

    [[nodiscard]] inline float Half(const std::vector<std::uint32_t>& edges,std::uint32_t frame,float pixelsPerFrame) noexcept
    {
        if(!std::isfinite(pixelsPerFrame)||pixelsPerFrame<=0.0F)return kSmallest;
        auto at=std::lower_bound(edges.begin(),edges.end(),frame);
        std::uint32_t room=std::numeric_limits<std::uint32_t>::max();
        if(at!=edges.begin())room=frame-*std::prev(at);
        if(at!=edges.end()&&*at==frame)++at;
        if(at!=edges.end())room=std::min(room,*at-frame);
        return std::clamp(static_cast<float>(room)*pixelsPerFrame*0.42F,kSmallest,kFull);
    }

    // PoseDopeSheetHit::PickObject with the reach of a key no longer tied to the number of frames. Among keys the nearest one wins.
    // Bars are taken exactly as before, and so is the order between a key and a bar.
    template<class Objects> [[nodiscard]] inline std::optional<PoseDopeSheetHit::ObjectHit> Pick(
        const Objects& objects,const PoseDopeViewport::View& view,float x,float width)
    {
        using PoseDopeSheetHit::SpanGrip;
        if(!std::isfinite(x)||x<0||x>width)return std::nullopt;
        std::optional<PoseDopeSheetHit::ObjectHit> hit;
        float best=std::numeric_limits<float>::max();
        for(std::size_t i=0;i<objects.size();++i){
            const auto& o=objects[i];
            SpanGrip grip=SpanGrip::Body;
            float score{};
            if(o.first==o.last){
                const float middle=view.FractionAt(static_cast<float>(o.first))*width,off=std::abs(x-middle);
                if(middle<0.0F||middle>width||off>kReach)continue;
                if(off<=kMiddle)score=off;
                else{score=3.0F+off;grip=x<middle?SpanGrip::Left:SpanGrip::Right;}
            }else{
                const auto b=PoseDopeSheetHit::KeyObjectBounds(view,width,o.first,o.last);
                if(b.right<0||b.left>width||x<b.left-2.0F||x>b.right+2.0F)continue;
                const auto dl=std::abs(x-b.left),dr=std::abs(x-b.right);
                const bool left=b.left>=-1.0F&&dl<=3.5F,right=b.right<=width+1.0F&&dr<=3.5F;
                grip=left&&(!right||dl<=dr)?SpanGrip::Left:right?SpanGrip::Right:SpanGrip::Body;
                score=grip==SpanGrip::Left?3.0F+dl:grip==SpanGrip::Right?3.0F+dr:
                    10.0F+std::min(10000.0F,b.right-b.left)*0.001F+std::abs(x-(b.left+b.right)*0.5F)*0.000001F;
            }
            if(score<best){best=score;hit=PoseDopeSheetHit::ObjectHit{i,grip};}
        }
        return hit;
    }
}
