#pragma once
#include <cmath>
#include <optional>
// F3l R22: where an actor stands in an OStim scene. The root of every actor of a scene is in the middle of the scene, and the clip
// of each one keeps the body at its own place there. The still pose of a New Pose is moved to that place: its pelvis comes over the
// pelvis in the scene, its height stays, and it is turned the way the body is turned. A body that lies down is turned as if it got up.
namespace Cinema::Control {
    struct ScenePlace {
        float x{},y{};              // from the middle of the scene
        float sine{},cosine{1.0F};  // of half the turn about the vertical axis
    };
    // The pelvis in the scene (body, at) and in the still pose (still, rest), both from the root of the actor.
    template<class Matrix,class Point>
    std::optional<ScenePlace> PlaceInScene(const Matrix& body,const Point& at,const Matrix& still,const Point& rest) noexcept
    {
        const auto turned=[&](int row,int column){
            float sum=0.0F;
            for(int i=0;i<3;++i)sum+=body.entry[row][i]*still.entry[column][i];
            return sum;
        };
        float sine=turned(1,0)-turned(0,1),cosine=turned(0,0)+turned(1,1);
        const float size=std::sqrt(sine*sine+cosine*cosine);
        if(!std::isfinite(size)||!std::isfinite(at.x)||!std::isfinite(at.y)||!std::isfinite(rest.x)||!std::isfinite(rest.y))
            return std::nullopt;
        if(size<0.1F){sine=0.0F;cosine=1.0F;} // upside down: any direction is as good
        else{sine/=size;cosine/=size;}
        const float half=0.5F*std::atan2(sine,cosine);
        return ScenePlace{at.x-(cosine*rest.x-sine*rest.y),at.y-(sine*rest.x+cosine*rest.y),std::sin(half),std::cos(half)};
    }
    // Moves the root of the still pose there. rotation: x, y, z, w.
    template<class Transform>
    void MoveToPlace(Transform& root,const ScenePlace& place) noexcept
    {
        const float s=place.sine,c=place.cosine,sine=2.0F*s*c,cosine=c*c-s*s;
        const auto [x,y,z]=root.translation;
        root.translation={cosine*x-sine*y+place.x,sine*x+cosine*y+place.y,z};
        const auto [i,j,k,w]=root.rotation;
        root.rotation={c*i-s*j,c*j+s*i,c*k+s*w,c*w-s*k};
    }
}
