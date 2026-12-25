#pragma once
#include "Control/PoseProjectFile.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
// F3l R10: the length of an animation can be changed in the editor (PoseMotion::ResizeTimeline): a shorter one keeps the
// first frames, a longer one holds the last. A project saved after that still names the game clip it came from, but its
// source is no longer that whole clip. This tells such a source from a foreign one: every sample has to be the clip's own,
// up to a last frame that is held to the end, on the same rig, at the same rate and with the same annotations.
namespace Cinema::Control::ResizedSource {
    inline float Step(const StaticPoseHkx::Clip& clip){
        const auto frames=clip.FrameCount();
        return frames>1?clip.duration/static_cast<float>(frames-1):0.0F;
    }
    inline bool Of(const StaticPoseHkx::Clip& have,const StaticPoseHkx::Clip& clip){
        if(!clip.trackCount||have.trackCount!=clip.trackCount||have.skeleton!=clip.skeleton||have.trackNames!=clip.trackNames||
            have.graphAnnotations||clip.graphAnnotations||!Annotations::SameEvents(have.annotations,clip.annotations))return false;
        const float a=Step(have),b=Step(clip);
        if(!(a>0.0F)||!(b>0.0F)||std::abs(a-b)>1.0e-5F)return false;
        const std::size_t tracks=clip.trackCount,count=have.FrameCount(),shared=std::min<std::size_t>(count,clip.FrameCount());
        const auto same=[&](const StaticPoseHkx::Clip& x,std::size_t f,const StaticPoseHkx::Clip& y,std::size_t g){
            for(std::size_t t=0;t<tracks;++t){
                const auto& p=x.samples[f*tracks+t];const auto& q=y.samples[g*tracks+t];
                if(p.translation!=q.translation||p.rotation!=q.rotation||p.scale!=q.scale)return false;
            }
            return true;
        };
        std::size_t kept=0;
        while(kept<shared&&same(have,kept,clip,kept))++kept;
        if(kept<2)return false;
        for(std::size_t f=kept;f<count;++f)if(!same(have,f,have,kept-1))return false;
        return true;
    }
}
