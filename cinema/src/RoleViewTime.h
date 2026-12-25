#pragma once
#include <algorithm>
#include <cmath>
// F3l R21: the frame at which the edit of an actor is shown while another actor of the scene is in the editor.
// time: the playhead of the editor. clock: what drives the clips of the scene; it stops at the end of the clip in the editor.
// clip: the length of the clip of this actor. length: the length of its own timeline.
namespace Cinema::Control {
    inline float RoleViewTime(float time,float clock,float clip,float length) noexcept
    {
        float at=clock;
        // Past the end of this clip it starts over when the clip in the editor is longer, and holds its last frame when both
        // are equally long and only the timeline goes on.
        if(clip>0.0F&&clock>=clip)at=std::fmod(clock,clip);
        else if(time>clip&&clock>=clip-2.0e-4F)at=time;
        return std::clamp(at,0.0F,std::max(length,0.0F));
    }
}
