#pragma once
// F4: what a preset changes in the animation itself before it is written: the way NPC Root goes becomes the way the actor goes, and the
// events a framework waits for are added. Works on a finished clip and uses nothing of the game (offline_preset.cpp).
#include "ExportPreset.h"
#include "Control/StaticPoseHkx.h"

namespace Cinema::Control::ExportPresets
{
    inline std::size_t RootTrack(const StaticPoseHkx::Clip& clip){
        for(std::size_t i=0;i<clip.trackNames.size()&&i<clip.trackCount;++i)if(Fold(clip.trackNames[i])=="npc root [root]")return i;
        return clip.trackCount;
    }
    inline float Yaw(const std::array<float,4>& q){return std::atan2(2.0F*(q[3]*q[2]+q[0]*q[1]),1.0F-2.0F*(q[1]*q[1]+q[2]*q[2]));}
    // The same rotation after a turn about the vertical, on the outside.
    inline std::array<float,4> Turned(const std::array<float,4>& q,float angle){
        const float s=std::sin(angle*0.5F),c=std::cos(angle*0.5F);
        return {c*q[0]-s*q[1],c*q[1]+s*q[0],c*q[2]+s*q[3],c*q[3]-s*q[2]};
    }
    // All actors of an OStim scene stand on one point, and the place of each and the way it looks are in NPC Root. One of them alone starts
    // where the actor stands and looks ahead: the place and the turn of the first frame go out of all frames. The height stays.
    inline bool StartAtActor(StaticPoseHkx::Clip& clip){
        const auto root=RootTrack(clip);
        const auto frames=clip.FrameCount();
        if(root>=clip.trackCount||!frames)return false;
        const auto first=clip.samples[root];
        const float turn=Yaw(first.rotation),c=std::cos(turn),s=std::sin(turn);
        if(std::hypot(first.translation[0],first.translation[1])<0.5F&&std::abs(turn)<0.01F)return false;
        for(std::size_t f=0;f<frames;++f){
            auto& now=clip.samples[f*clip.trackCount+root];
            const float x=now.translation[0]-first.translation[0],y=now.translation[1]-first.translation[1];
            now.translation[0]=c*x+s*y;now.translation[1]=c*y-s*x;
            now.rotation=Turned(now.rotation,-turn);
        }
        return true;
    }
    // In a clip NPC Root moves the body only: the actor stays where it is and the body jumps back at the end. Animation Motion Revolution
    // reads the way of the actor from events instead: animmotion X Y Z, from the start and in units, and animrotation in degrees, to the
    // right. Up and down stays in the body, because the ground carries the actor. Returns how far it goes; 0: nothing was changed.
    inline float RootToMotion(StaticPoseHkx::Clip& clip){
        const auto frames=clip.FrameCount();
        const auto root=RootTrack(clip);
        if(root>=clip.trackCount||frames<2U||clip.duration<=0.0F)return 0.0F;
        const auto at=[&](std::size_t frame)->StaticPoseHkx::Transform&{return clip.samples[frame*clip.trackCount+root];};
        struct Point {float x{},y{},turn{};};
        std::vector<Point> way(frames);
        float reach=0.0F,most=0.0F,previous=Yaw(at(0).rotation),turned=0.0F;
        for(std::size_t f=0;f<frames;++f){
            const auto now=Yaw(at(f).rotation);
            auto step=now-previous;
            while(step>3.14159265F)step-=6.2831853F;
            while(step<-3.14159265F)step+=6.2831853F;
            turned+=step;previous=now;
            way[f]={at(f).translation[0]-at(0).translation[0],at(f).translation[1]-at(0).translation[1],-turned*57.29578F};
            reach=std::max(reach,std::hypot(way[f].x,way[f].y));most=std::max(most,std::abs(way[f].turn));
        }
        const bool moves=reach>=1.0F,turns=most>=2.0F;
        if(!moves&&!turns)return 0.0F;
        const auto first=at(0);
        for(std::size_t f=0;f<frames;++f){
            auto& now=at(f);
            if(moves){now.translation[0]=first.translation[0];now.translation[1]=first.translation[1];}
            if(turns)now.rotation=Turned(now.rotation,way[f].turn*0.01745329F); // the turn of the actor goes out of the body
        }
        // As few points as keep the way within half a unit or half a degree: the game goes straight from one to the next.
        std::vector<std::size_t> keep{0,frames-1U};
        const auto reduce=[&](auto value,float allowed){
            std::vector<std::pair<std::size_t,std::size_t>> open{{0U,frames-1U}};
            while(!open.empty()){
                const auto [a,b]=open.back();open.pop_back();
                std::size_t worst=a;float gap=allowed;
                for(auto f=a+1U;f<b;++f){
                    const float t=static_cast<float>(f-a)/static_cast<float>(b-a);
                    const auto off=std::abs(value(way[f])-(value(way[a])+(value(way[b])-value(way[a]))*t));
                    if(off>gap){gap=off;worst=f;}
                }
                if(worst==a)continue;
                keep.push_back(worst);open.push_back({a,worst});open.push_back({worst,b});
            }
        };
        if(moves){reduce([](const Point& p){return p.x;},0.5F);reduce([](const Point& p){return p.y;},0.5F);}
        if(turns)reduce([](const Point& p){return p.turn;},0.5F);
        std::sort(keep.begin(),keep.end());keep.erase(std::unique(keep.begin(),keep.end()),keep.end());
        std::vector<Annotations::Event> added;
        const auto number=[](float value){
            auto text=Seconds(std::abs(value)<0.0005F?0.0F:value);
            if(text.ends_with(".0"))text.resize(text.size()-2U);
            return text;
        };
        // A way that was there already, from an attack somebody opened, is not thrown away: the new one replaces it only when it moves.
        std::erase_if(clip.annotations,[&](const Annotations::Event& event){
            const auto text=Fold(event.text);
            return (moves&&text.starts_with("animmotion"))||(turns&&text.starts_with("animrotation"));
        });
        for(const auto f:keep){
            const float time=clip.duration*static_cast<float>(f)/static_cast<float>(frames-1U);
            if(moves)added.push_back({0U,time,"animmotion "+number(way[f].x)+" "+number(way[f].y)+" 0"});
            if(turns)added.push_back({0U,time,"animrotation "+number(way[f].turn)});
        }
        clip.annotations.insert(clip.annotations.end(),added.begin(),added.end());
        return std::max(reach,turns?1.0F:0.0F);
    }
    inline void SortEvents(std::vector<Annotations::Event>& events){
        std::stable_sort(events.begin(),events.end(),[](const Annotations::Event& a,const Annotations::Event& b){
            return a.track!=b.track?a.track<b.track:a.seconds<b.seconds;
        });
    }
    inline std::vector<Event> PlainEvents(const std::vector<Annotations::Event>& events){
        std::vector<Event> out;
        out.reserve(events.size());
        for(const auto& event:events)out.push_back({event.seconds,event.text});
        return out;
    }
    // Adds events that are not there yet, by name. True when at least one was new.
    inline bool AddEvents(std::vector<Annotations::Event>& events,const std::vector<Event>& wanted,float duration){
        bool changed=false;
        for(const auto& event:wanted){
            if(std::any_of(events.begin(),events.end(),[&](const Annotations::Event& have){return EventKey(have.text)==EventKey(event.text);}))continue;
            events.push_back({0U,std::clamp(event.seconds,0.0F,duration),event.text});changed=true;
        }
        if(changed)SortEvents(events);
        return changed;
    }
    inline bool RenameEvents(std::vector<Annotations::Event>& events,const std::vector<Renamed>& renamed){
        bool changed=false;
        for(auto& event:events)for(const auto& row:renamed)if(Fold(Trim(event.text))==Fold(row.from)){event.text=row.to;changed=true;break;}
        return changed;
    }
    // What an export changed in the events, for the timeline.
    struct Changes {
        std::vector<Event> added;
        std::vector<Renamed> renamed;
        bool empty() const {return added.empty()&&renamed.empty();}
    };
    // The clip as this preset writes it.
    inline Changes Prepare(StaticPoseHkx::Clip& clip,const Choice& choice){
        if(choice.kind!=Kind::Text||!choice.text)return {};
        Changes out;
        const auto have=PlainEvents(clip.annotations);
        out.renamed=FollowSlot(choice,have);
        out.added=MissingEvents(*choice.text,choice.slot,have,clip.duration,clip.FrameCount());
        (void)RenameEvents(clip.annotations,out.renamed);
        (void)AddEvents(clip.annotations,out.added,clip.duration);
        if(choice.alone)(void)StartAtActor(clip);
        if(choice.text->motion)(void)RootToMotion(clip);
        SortEvents(clip.annotations);
        return out;
    }
}
