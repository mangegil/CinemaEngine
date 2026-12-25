#include "Control/GeneralWorldEditorPolicy.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace P = Cinema::Control::GeneralWorldEditorPolicy;
namespace
{
    void Require(bool ok, const char* message)
    {
        if (!ok) throw std::runtime_error(message);
    }
    struct Point
    {
        float x{},y{},z{};
        Point operator+(const Point& p)const{return {x+p.x,y+p.y,z+p.z};}
        Point operator-(const Point& p)const{return {x-p.x,y-p.y,z-p.z};}
        Point operator*(float a)const{return {x*a,y*a,z*a};}
        float Dot(const Point& p)const{return x*p.x+y*p.y+z*p.z;}
        Point Cross(const Point& p)const{return {y*p.z-z*p.y,z*p.x-x*p.z,x*p.y-y*p.x};}
        float SqrLength()const{return Dot(*this);}
    };
    Point Unit(Point p){return p*(1.0F/std::sqrt(p.SqrLength()));}
    // NiMatrix3 XYZ signs/order taken from the active CommonLib source. The
    // expected rotated basis below uses independent Rodrigues vector rotation.
    struct Matrix
    {
        float entry[3][3]{{1,0,0},{0,1,0},{0,0,1}};
        void SetEulerAnglesXYZ(float x,float y,float z)
        {
            const float sx=std::sin(x),sy=std::sin(y),sz=std::sin(z);
            const float cx=std::cos(x),cy=std::cos(y),cz=std::cos(z);
            entry[0][0]=cy*cz;entry[0][1]=cy*sz;entry[0][2]=-sy;
            entry[1][0]=sx*sy*cz-cx*sz;entry[1][1]=sx*sy*sz+cx*cz;entry[1][2]=sx*cy;
            entry[2][0]=cx*sy*cz+sx*sz;entry[2][1]=cx*sy*sz-sx*cz;entry[2][2]=cx*cy;
        }
        Matrix operator*(const Matrix& b)const
        {
            Matrix out{};for(unsigned r=0;r<3;++r)for(unsigned c=0;c<3;++c){out.entry[r][c]=0;for(unsigned k=0;k<3;++k)out.entry[r][c]+=entry[r][k]*b.entry[k][c];}return out;
        }
        Point Apply(const Point& p)const{return {entry[0][0]*p.x+entry[0][1]*p.y+entry[0][2]*p.z,entry[1][0]*p.x+entry[1][1]*p.y+entry[1][2]*p.z,entry[2][0]*p.x+entry[2][1]*p.y+entry[2][2]*p.z};}
        Point operator*(const Point& p)const{return Apply(p);}
        Matrix Transpose()const{Matrix out;for(unsigned r=0;r<3;++r)for(unsigned c=0;c<3;++c)out.entry[r][c]=entry[c][r];return out;}
    };
    Point Rodrigues(const Point& p,const Point& axis,float angle)
    {return p*std::cos(angle)+axis.Cross(p)*std::sin(angle)+axis*(axis.Dot(p)*(1-std::cos(angle)));}
    struct Camera
    {
        Point position{},right{},up{},forward{};
        float fx{},fy{},near{5},far{10000};
        std::array<float,16> Projection()const
        {
            const float z=far/(far-near);
            return {right.x*fx,up.x*fy,forward.x*z,forward.x,
                    right.y*fx,up.y*fy,forward.y*z,forward.y,
                    right.z*fx,up.z*fy,forward.z*z,forward.z,
                    -right.Dot(position)*fx,-up.Dot(position)*fy,-forward.Dot(position)*z-near*z,-forward.Dot(position)};
        }
        std::array<float,2> Screen(Point p,const std::array<float,4>& viewport,float width,float height)const
        {
            const auto d=p-position;const float z=forward.Dot(d);
            return {(viewport[0]+(right.Dot(d)*fx/z+1)*0.5F*viewport[2])/width,
                    (viewport[1]+(1-up.Dot(d)*fy/z)*0.5F*viewport[3])/height};
        }
    };
    void RotationRegressions()
    {
        constexpr std::array<Point,3> axes{{{1,0,0},{0,1,0},{0,0,1}}};
        unsigned legacyDifferences=0;
        for(unsigned axis=0;axis<3;++axis)for(unsigned i=0;i<300;++i){
            const Point start{0.6F+0.002F*i,-0.7F,6.0214F};const float angle=-1.2F+0.008F*i;
            Point out{};Require(P::RotateWorldEuler<Matrix>(start,axis,angle,out),"Native Euler world rotation rejected");
            Matrix before{},after{};before.SetEulerAnglesXYZ(start.x,start.y,start.z);after.SetEulerAnglesXYZ(out.x,out.y,out.z);
            for(const auto basis:axes){const auto expected=Rodrigues(before.Apply(basis),axes[axis],-angle);Require((after.Apply(basis)-expected).SqrLength()<1.0e-7F,"Tilted reference rotated around a different world axis");}
            Point old=start;if(axis==0)old.x+=angle;else if(axis==1)old.y+=angle;else old.z+=angle;
            Matrix oldMatrix{};oldMatrix.SetEulerAnglesXYZ(old.x,old.y,old.z);
            if((oldMatrix.Apply(axes[0])-after.Apply(axes[0])).SqrLength()>0.01F)++legacyDifferences;
            Point repeat{};Require(P::RotateWorldEuler<Matrix>(start,axis,angle,repeat)&&repeat.x==out.x&&repeat.y==out.y&&repeat.z==out.z,"Repeated drag evaluation accumulated a transform");
        }
        Require(legacyDifferences>300,"Regression fixture did not expose legacy component-angle writes");
        for(const Point start:{Point{0.7F,1.5707963268F,6.0214F},Point{-0.8F,-1.5707963268F,-2.2F}}){
            Point out{};Require(P::RotateWorldEuler<Matrix>(start,1,0,out)&&out.x==start.x&&out.y==start.y&&out.z==start.z,"Selection/release rewrote a zero-motion gimbal start");
            Require(P::RotateWorldEuler<Matrix>(start,0,0.3F,out),"Non-unique gimbal solution rejected");
            Matrix a{},b{};a.SetEulerAnglesXYZ(start.x,start.y,start.z);b.SetEulerAnglesXYZ(out.x,out.y,out.z);
            for(const auto basis:axes)Require((b.Apply(basis)-Rodrigues(a.Apply(basis),axes[0],-0.3F)).SqrLength()<1.0e-6F,"Gimbal solution lost the world rotation");
        }
        const float nan=std::numeric_limits<float>::quiet_NaN();Point unchanged{4,5,6};
        Require(!P::RotateWorldEuler<Matrix>(Point{},3,1,unchanged)&&unchanged.x==4,"Invalid world axis modified output");
        Require(!P::RotateWorldEuler<Matrix>(Point{},1,nan,unchanged)&&unchanged.x==4,"NaN angle modified output");
        for(const auto dimensions:{std::array{1920.0F,1080.0F},std::array{3840.0F,2160.0F},std::array{1080.0F,1920.0F}}){
            const std::array<float,4> viewport{dimensions[0]*0.1F,dimensions[1]*0.15F,dimensions[0]*0.8F,dimensions[1]*0.7F};
            for(const Point pivot:{Point{100,-50,40},Point{26486,-4091,-2705}}){
                Camera camera{};camera.position=pivot+Point{220,240,260};camera.forward=Unit(pivot-camera.position);camera.right=Unit(Point{0,0,1}.Cross(camera.forward));camera.up=camera.forward.Cross(camera.right);camera.fy=1.7F;camera.fx=camera.fy*viewport[3]/viewport[2];
                std::array<double,16> inverse{};Require(P::InvertProjection(camera.Projection(),inverse),"Presented camera projection rejected");
                for(unsigned axis=0;axis<3;++axis){
                    const auto a=axes[(axis+1)%3],b=axes[(axis+2)%3];const float initial=0.24F;
                    const auto startScreen=camera.Screen(pivot+(a*std::cos(initial)+b*std::sin(initial))*35,viewport,dimensions[0],dimensions[1]);
                    Point origin{},direction{},startVector{};
                    Require(P::PresentedRay(inverse,viewport,dimensions[0],dimensions[1],startScreen[0],startScreen[1],origin,direction)&&P::RingVector(origin,direction,pivot,axes[axis],startVector),"Oblique presented ring start failed");
                    for(int step=-90;step<=90;++step){
                        const float expected=step*0.025F;const auto currentScreen=camera.Screen(pivot+(a*std::cos(initial+expected)+b*std::sin(initial+expected))*35,viewport,dimensions[0],dimensions[1]);Point radial{};float angle{};
                        Require(P::PresentedRay(inverse,viewport,dimensions[0],dimensions[1],currentScreen[0],currentScreen[1],origin,direction)&&P::RingVector(origin,direction,pivot,axes[axis],radial)&&P::RingAngle(axes[axis],startVector,radial,angle),"Oblique ring update failed");
                        Require(P::WrappedDistance(angle,expected)<0.003F,"Perspective/viewport ring motion did not follow its selected plane");
                    }
                }
            }
        }
        P::RotationGesture gesture{};float angle{};
        for(int i=0;i<=900;++i){const float expected=i*0.025F;const float wrapped=std::remainder(expected,2*std::numbers::pi_v<float>);Require(gesture.Observe(wrapped,angle)&&std::abs(angle-expected)<0.0003F,"Angle crossed pi with a jump or lost multiple turns");const auto held=angle;Require(gesture.Observe(wrapped,angle)&&angle==held,"Paused pointer accumulated rotation");}
        const auto held=angle;Require(!gesture.Observe(nan,angle)&&angle==held,"Invalid pointer corrupted angle continuity");
        std::array<float,16> singular{};std::array<double,16> inverse{};inverse[0]=77;
        Require(!P::InvertProjection(singular,inverse)&&inverse[0]==77,"Singular frame changed inverse output");
        Point sentinel{4,5,6};Require(!P::RingVector(Point{},Point{0,1,0},Point{0,0,5},Point{0,0,1},sentinel)&&sentinel.x==4,"Edge-on ring plane supplied an unstable radial");
        Require(!P::RingAngle(axes[0],Point{},Point{},angle),"Zero radial accepted");
    }
    void LivePickingRegressions()
    {
        float entry{}, leave{}, distance{};
        Require(P::RaySphere(Point{0,0,0}, Point{0,0,1}, Point{0,0,10}, 2, entry, leave) &&
            std::abs(entry-8)<1.0e-5F && std::abs(leave-12)<1.0e-5F, "Live bound distance");
        Require(P::RaySphere(Point{0,0,10}, Point{0,0,1}, Point{0,0,10}, 2, entry, leave) &&
            entry==0 && std::abs(leave-2)<1.0e-5F, "Camera inside bound");
        Require(!P::RaySphere(Point{},Point{0,0,1},Point{0,0,-10},2,entry,leave), "Bound behind camera rejected");
        Require(!P::RaySphere(Point{},Point{},Point{0,0,10},2,entry,leave), "Zero ray rejected");
        Require(!P::RaySphere(Point{},Point{0,0,1},Point{0,0,10},std::numeric_limits<float>::infinity(),entry,leave), "Invalid bound rejected");
        const Point a{-20,-20,0}, b{20,-20,0}, c{0,20,0};
        const Point axis=Unit(Point{0.3F,0.7F,0.2F});
        // Independent world-space triangles and inverse-transformed local rays
        // must return the same world distance after translate/rotate/scale.
        for (const float scale : {0.05F,1.0F,10.0F}) for (unsigned i=0;i<100;++i) {
            const float angle=0.031F*i;
            const Point placement{26928.81F+7*i,-3686.52F+3*i,-2517.45F};
            const Point normal=Rodrigues(Point{0,0,1},axis,angle);
            const Point origin=placement-normal*800;
            const Point localOrigin=Rodrigues(origin-placement,axis,-angle)*(1/scale);
            const Point localDirection=Rodrigues(normal,axis,-angle)*(1/scale);
            float worldHit{}, localHit{};
            Require(P::RayTriangle(origin,normal,placement+Rodrigues(a,axis,angle)*scale,
                placement+Rodrigues(b,axis,angle)*scale,placement+Rodrigues(c,axis,angle)*scale,worldHit), "World mesh intersection");
            Require(P::RayTriangle(localOrigin,localDirection,a,b,c,localHit), "Local mesh intersection after edit");
            Require(std::abs(worldHit-800)<0.02F && std::abs(localHit-worldHit)<0.02F, "Inverse ray preserves world-distance parameter");
            Require(P::RayTriangle(localOrigin,localDirection,c,b,a,localHit), "Two-sided animated mesh selection");
        }
        // A no-collider mesh moved 500 units must be reacquired at its new ray.
        const Point movedRay{500,0,-100}, ray{0,0,1};
        Require(!P::RayTriangle(movedRay,ray,a,b,c,distance), "Old representation does not own new click");
        Require(P::RayTriangle(movedRay-Point{500,0,0},ray,a,b,c,distance) && distance==100, "Moved geometry owns new click");
        Require(!P::RayTriangle(Point{100,0,-100},ray,a,b,c,distance), "Readable triangle miss must stay a miss");
        Require(!P::RayTriangle(Point{0,0,100},ray,a,b,c,distance), "Triangle behind ray rejected");
        Require(!P::RayTriangle(Point{},ray,a,a,a,distance), "Degenerate triangle rejected");
        Require(!P::RayTriangle(Point{},ray,a,b,Point{0,std::numeric_limits<float>::quiet_NaN(),0},distance), "Nonfinite triangle rejected");
        std::array<std::uint8_t,32> bytes{};
        const std::array<float,3> xyz{7,8,9};
        std::memcpy(bytes.data()+16,xyz.data(),12);
        Point out{};
        Require(P::ReadFloatPosition(bytes.data(),2,16,1,out) && out.x==7 && out.y==8 && out.z==9, "Padded retained vertex stride");
        Require(!P::ReadFloatPosition(bytes.data(),2,16,2,out), "Invalid CPU triangle index rejected before read");
        Require(!P::ReadFloatPosition(bytes.data(),2,8,0,out), "Undersized vertex stride rejected");
        Require(!P::ReadFloatPosition<Point>(nullptr,2,16,0,out), "Absent retained CPU buffer rejected");
        const float invalid=std::numeric_limits<float>::quiet_NaN();
        std::memcpy(bytes.data()+16,&invalid,4);
        Require(!P::ReadFloatPosition(bytes.data(),2,16,1,out), "Nonfinite retained vertex rejected");
    }
    void BoundSelectionRegressions()
    {
        Camera camera{};camera.right={1,0,0};camera.up={0,1,0};camera.forward={0,0,1};camera.fx=1;camera.fy=1;
        const std::array<float,4> viewport{0,0,1920,1080};
        const Point origin{0,0,5},direction{0,0,1},tree{1000,0,300};
        float entry{},leave{},depth{1234};
        Require(P::RaySphere(origin,direction,tree,4000,entry,leave)&&entry==0,
            "Regression must reproduce camera-containing tree's zero sphere entry");
        Require(entry<389,"Legacy priority tree would replace a real foreground collision");
        const bool nearTree=P::ProjectedCenterNearCursor(tree,camera.Projection(),viewport,1920,1080,0.5F,0.5F,P::kAcquirePixels);
        Require(!nearTree&&!P::ApproximatePickDistance(origin,direction,tree,entry,nearTree,depth)&&depth==1234,
            "Off-cursor containing tree cannot intercept the foreground click");

        const Point plant{0,0,100};
        Require(P::RaySphere(origin,direction,plant,200,entry,leave)&&entry==0,"Containing plant fixture");
        Require(P::ProjectedCenterNearCursor(plant,camera.Projection(),viewport,1920,1080,0.5F,0.5F,P::kAcquirePixels)&&
            P::ApproximatePickDistance(origin,direction,plant,entry,true,depth)&&depth==95,
            "A no-collider plant under the cursor remains selectable at positive depth");
        Require(P::PreferApproximatePick(depth,389,false),"Foreground no-collider fallback can beat ground collision");
        Require(!P::PreferApproximatePick(depth,389,true),"Approximate bounds must preserve a precise render hit");

        const Point distant{0,0,1000};
        Require(P::RaySphere(origin,direction,distant,900,entry,leave)&&entry<389,
            "Large distant sphere has a misleading near entry edge");
        Require(P::ApproximatePickDistance(origin,direction,distant,entry,false,depth)&&depth==995&&
            !P::PreferApproximatePick(depth,389,false),"Distant bounds cannot steal a nearer object by sphere radius");
        for (const float bad:{0.0F,-1.0F,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()})
            Require(!P::PreferApproximatePick(bad,389,false),"Invalid approximate depth rejected");
        Require(!P::ApproximatePickDistance(origin,Point{},plant,1,true,depth),"Zero direction rejected before division");
        Require(!P::ApproximatePickDistance(origin,direction,Point{0,0,-100},0,true,depth),"Containing center behind camera rejected");
        Require(!P::ApproximatePickDistance(origin,direction,plant,-1,true,depth),"Invalid sphere entry rejected");
        Require(!P::ProjectedCenterNearCursor(plant,camera.Projection(),{0,0,1,1},1,1,0.5F,0.5F,20),
            "No framebuffer dimensions cannot open the pixel gate");
        Require(!P::ProjectedCenterNearCursor(Point{0,0,-100},camera.Projection(),viewport,1920,1080,0.5F,0.5F,20),
            "Center behind the camera cannot acquire a containing bound");

        // Independent camera projection verifies the fixed pixel budget across
        // render sizes, offset viewports, tilted cameras and live moved models.
        unsigned fixtures=0;
        for(const auto dimensions:{std::array{1920.0F,1080.0F},std::array{3840.0F,2160.0F},std::array{1080.0F,1920.0F}})
            for(const bool inset:{false,true}){
                const std::array<float,4> view=inset?std::array{dimensions[0]*0.1F,dimensions[1]*0.15F,dimensions[0]*0.8F,dimensions[1]*0.7F}:
                    std::array{0.0F,0.0F,dimensions[0],dimensions[1]};
                const Point base{26486,-4091,-2705},local{10,20,30},axis=Unit(Point{0.3F,0.7F,0.2F});
                Camera live{};live.position=base+Point{220,240,260};live.forward=Unit(base-live.position);
                live.right=Unit(Point{0,0,1}.Cross(live.forward));live.up=live.forward.Cross(live.right);
                live.fy=1.7F;live.fx=live.fy*view[3]/view[2];
                const auto projection=live.Projection();std::array<double,16> inverse{};
                Require(P::InvertProjection(projection,inverse),"Tilted live selection camera");
                const auto oldScreen=live.Screen(base+local,view,dimensions[0],dimensions[1]);
                for(unsigned i=0;i<100;++i){
                    const Point moved=base+Point{70.0F+0.2F*i,-40,10}+Rodrigues(local,axis,i*0.03F)*(0.3F+0.01F*i);
                    const auto screen=live.Screen(moved,view,dimensions[0],dimensions[1]);
                    const auto centerAcquires=[&](float x,float y){return P::ProjectedCenterNearCursor(moved,projection,view,
                        dimensions[0],dimensions[1],x,y,P::kAcquirePixels);};
                    Require(centerAcquires(screen[0],screen[1])&&centerAcquires(screen[0]+19/dimensions[0],screen[1]),"Moved center acquires inside 20 pixels");
                    Require(!centerAcquires(screen[0]+21/dimensions[0],screen[1])&&!centerAcquires(screen[0],screen[1]+21/dimensions[1]),
                        "20 pixel gate preserves both axes and framebuffer aspect");
                    Require(!centerAcquires(oldScreen[0],oldScreen[1]),"Default position cannot reacquire a moved containing bound");
                    Point rayOrigin{},rayDirection{};
                    Require(P::PresentedRay(inverse,view,dimensions[0],dimensions[1],screen[0],screen[1],rayOrigin,rayDirection)&&
                        P::RaySphere(rayOrigin,rayDirection,moved,5000,entry,leave)&&entry==0&&
                        P::ApproximatePickDistance(rayOrigin,rayDirection,moved,entry,true,depth),"Moved containing model uses the same live ray and projection");
                    Require(std::abs(depth-std::sqrt((moved-rayOrigin).SqrLength()))<0.08F,"Approximate distance follows live center in world units");
                    ++fixtures;
                }
            }
        Require(fixtures==600,"All projection and moved-selection cases executed");
    }
    void SSEAssetVertexRegressions()
    {
        struct Fixture
        {
            std::uint64_t descriptor{};
            std::uint32_t stride{};
            std::array<std::uint8_t,96> bytes{};
            std::array<Point,3> positions{};
        };
        // Exact indexed triangles extracted from installed JS ShrineTalos and
        // vanilla BSA StatueTalos01 (hashes recorded in the patch evidence).
        const std::array fixtures{
            Fixture{ 0x3b00007650408ULL, 32U,
                { 0x9d,0x94,0x35,0xbf,0x01,0x15,0x0e,0x3f,0xa0,0x09,0xac,0x42,0x58,0x20,0x10,0x3f,0x5d,0x33,0x2f,0x3a,0x18,0x6b,0xc6,0x40,0x69,0x13,0x41,0xd4,0x73,0x73,0x74,0xff,0x9a,0x38,0x49,0xbf,0x1d,0x78,0x21,0x3f,0xa0,0x09,0xac,0x42,0x91,0x7c,0x40,0x3f,0x4c,0x33,0x2f,0x3a,0x39,0x38,0xce,0x2c,0x52,0x3f,0x1c,0x8a,0x73,0x73,0x74,0xff,0x1e,0x75,0x51,0xbf,0xa1,0x53,0x10,0x3f,0xa0,0x09,0xac,0x42,0xee,0xf7,0x3f,0x3f,0x4f,0x33,0x32,0x3a,0x80,0x80,0xff,0x2b,0x2b,0x20,0x80,0x7f,0x73,0x73,0x74,0xff },
                { Point{-0.709298909F,0.555007994F,86.0187988F}, Point{-0.786019921F,0.630739033F,86.0187988F}, Point{-0.818193316F,0.563776076F,86.0187988F} } },
            Fixture{ 0x1b00000650407ULL, 28U,
                { 0xd7,0x5d,0x90,0x41,0xac,0xba,0xb6,0x42,0x74,0x74,0x51,0xc2,0x9e,0x6b,0xc2,0x3e,0x0e,0x39,0x79,0x38,0x09,0xad,0x6f,0xec,0x82,0xb1,0xf4,0x51,0xc2,0x64,0x96,0x41,0xaa,0x89,0xbf,0x42,0xc7,0xc6,0x52,0xc2,0x5c,0x6f,0xf3,0x3e,0x1d,0x39,0x7f,0x38,0x13,0xc3,0x84,0xe2,0xa0,0xab,0xf2,0x4b,0x11,0x7c,0x96,0x41,0xb6,0xd9,0xbf,0x42,0xb7,0x2b,0x6a,0xc2,0xb5,0x04,0xbe,0x3e,0x2c,0x39,0x67,0x38,0x0f,0xbb,0x8b,0xe3,0xa7,0xb2,0xed,0x40,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00 },
                { Point{18.0458202F,91.3645935F,-52.3637238F}, Point{18.7991982F,95.7688751F,-52.6941185F}, Point{18.8105793F,95.9252167F,-58.5426903F} } }
        };
        Require(P::SSEVertexStride(0)==0,"Absent position layout rejected");
        Require(P::SSEVertexStride((1ULL<<44)|3)==0,"Position layout smaller than SE float4 rejected");
        Require(P::SSEVertexStride((0x400ULL<<44)|8)==0,"Legacy full precision bit does not imply position data");
        for(const auto& fixture:fixtures){
            Require(((fixture.descriptor>>44)&0x400U)==0,"Asset fixture must reproduce the legacy FULLPREC rejection");
            const auto stride=P::SSEVertexStride(fixture.descriptor);
            Require(stride==fixture.stride&&P::SSEVertexStride(fixture.descriptor|(0x400ULL<<44))==stride,
                "SE position stride is independent of the legacy FULLPREC bit");
            std::array<Point,3> points{};
            for(unsigned i=0;i<3;++i){
                Require(P::ReadFloatPosition(fixture.bytes.data(),3,stride,i,points[i]),"Installed SSE vertex position decoded");
                Require((points[i]-fixture.positions[i]).SqrLength()<1.0e-10F,"Decoded position differs from independently extracted asset float32");
            }
            const Point center=(points[0]+points[1]+points[2])*(1.0F/3);
            const Point normal=Unit((points[1]-points[0]).Cross(points[2]-points[0]));
            for(const float distance:{10.0F,100.0F,1000.0F}){
                const Point origin=center+normal*distance,direction=normal*(-1);
                float hit{};
                Require(P::RayTriangle(origin,direction,points[0],points[1],points[2],hit)&&std::abs(hit-distance)<0.003F,
                    "Real Shrine/Talos triangle remains pickable without FULLPREC");
                float entry{},leave{},depth{};
                Require(P::RaySphere(origin,direction,center,distance*2,entry,leave)&&entry==0,
                    "Real triangle fixture can be inside broad sphere coverage");
                Require(!P::ApproximatePickDistance(origin,direction,center,entry,false,depth)&&
                    !P::PreferApproximatePick(distance*0.5F,hit,true),
                    "Precise asset surface survives containing-bound rejection/arbitration");
            }
            Point invalid{};
            Require(!P::ReadFloatPosition(fixture.bytes.data(),3,stride,3,invalid),"Real vertex index guard preserved");
        }
    }
    void CollisionPlacementContract()
    {
        // Contract fixture from SE 1.5.97 native disassembly: MoveHavok marks
        // kReset only; a following full update consumes it and updates ancestors.
        struct Scene {
            float local{}, world{}, collision{}, parentBound{};
            bool reset{};
            void Mark(){reset=true;}
            void FullUpdate(){world=local;if(reset){collision=world;reset=false;}parentBound=world;}
        };
        Scene legacy{};legacy.local=100;legacy.FullUpdate();legacy.Mark();
        Require(legacy.collision==0 && legacy.reset, "Fixture exposes old update-then-reset collision lag");
        Scene live{};
        // Move, Undo, Redo, another Move, Reset and Exit all need this flush.
        for (const float placement : {100.0F,0.0F,100.0F,500.0F,0.0F,0.0F}) {
            live.local=placement;
            P::FlushPlacement([&]{live.Mark();},[&]{live.FullUpdate();});
            Require(live.world==placement && live.collision==placement && live.parentBound==placement && !live.reset,
                "Every edit/restore must flush collision before full scene/ancestor update");
        }
    }
    struct Frame
    {
        Matrix rotate{};
        Point translate{};
        float scale{1};
        Point operator*(const Point& p)const{return rotate.Apply(p)*scale+translate;}
        Frame operator*(const Frame& b)const{return {rotate*b.rotate,translate+rotate.Apply(b.translate)*scale,scale*b.scale};}
        Frame Invert()const{const auto r=rotate.Transpose();return {r,r.Apply(translate)*(-1.0F/scale),1.0F/scale};}
    };
    void Close(Point actual,Point expected,const char* message,float tolerance=0.03F)
    {
        if((actual-expected).SqrLength()>=tolerance*tolerance)
            std::cerr<<message<<" actual=("<<actual.x<<','<<actual.y<<','<<actual.z<<") expected=("<<expected.x<<','<<expected.y<<','<<expected.z<<") error="<<std::sqrt((actual-expected).SqrLength())<<'\n';
        Require((actual-expected).SqrLength()<tolerance*tolerance,message);
    }
    void VisualPivotRegressions()
    {
        struct AssetFixture
        {
            std::array<Point,6> vertices;
            Point childOffset, expectedCenter, boundCenter;
            float boundRadius, referenceScale;
        };
        // Real indexed extrema from the active Talos shrine and statue NIFs.
        const std::array assets{
            AssetFixture{ { Point{-15.5832186F,-0.0227713585F,55.8086014F}, Point{-0.0227661133F,-15.5832195F,55.8086014F}, Point{0,0,55.8078003F}, Point{15.5832186F,0.0227713585F,55.8086014F}, Point{0.0227661133F,15.5832195F,55.8086014F}, Point{0,0,97.5299988F} },
                {}, {0,0,76.6688995F}, {0,0,76.6688995F}, 26.0382271F, 2.54F },
            AssetFixture{ { Point{-95.1549072F,-61.7176361F,-132.053528F}, Point{9.83699512F,-143.703735F,-132.056732F}, Point{90.395401F,14.0104599F,-132.070831F}, Point{93.6803894F,-62.6486359F,-132.06813F}, Point{3.33109522F,144.502563F,-132.053528F}, Point{29.652895F,33.6138611F,132.070877F} },
                {0.737258911F,-0.399413973F,132.02948F}, {0,0,132.029503F}, {-0.737258911F,0.399414063F,0.0000228881836F}, 212.085464F, 2.23F }
        };
        unsigned rotatedCases=0,scaledCases=0,legacyDivergences=0;
        const std::array<Point,3> axes{{{1,0,0},{0,1,0},{0,0,1}}};
        for (const auto& asset:assets) {
            Frame child{}; child.translate=asset.childOffset;
            P::VisualBounds<Point> bounds{};
            for (const auto vertex:asset.vertices) Require(bounds.Add(child*vertex),"NIF vertex rejected");
            Point center{}; Require(bounds.Center(center),"Solid mesh center unavailable");
            Close(center,asset.expectedCenter,"Authored child translation must enter visual center",0.0001F);
            Require(center.SqrLength()>1000,"NIF fixture must expose origin versus mesh-center divergence");
            P::VisualBounds<Point> fallback{};
            Require(fallback.AddModelBound(child,asset.boundCenter,asset.boundRadius),"Valid model-bound fallback rejected");
            Point boundCenter{}; Require(fallback.Center(boundCenter),"Fallback center unavailable");
            Close(boundCenter,asset.expectedCenter,"Optional CPU buffers cannot return gizmo to REFR origin",0.0001F);
            Matrix authoredRotation{}; authoredRotation.SetEulerAnglesXYZ(0.12F,-0.23F,0.37F);
            const Frame authored{authoredRotation,{4,-9,15},0.7F};
            const Point anchor=authored*center,origin{25990.209F,-2636.513F,-2971.764F};
            for (unsigned axis=0;axis<3;++axis) for (unsigned i=0;i<300;++i) {
                const Point startAngles{0.6F+0.002F*i,-0.7F,6.0214F};
                Matrix before{};before.SetEulerAnglesXYZ(startAngles.x,startAngles.y,startAngles.z);
                const Point pivot=origin+before.Apply(anchor)*asset.referenceScale;
                const float angle=-2.8F+0.019F*i;
                Point angles{},movedOrigin{};
                Require(P::RotateWorldEuler<Matrix>(startAngles,axis,angle,angles)&&
                    P::RotateOriginAroundPivot<Matrix>(origin,pivot,axis,angle,movedOrigin),"Centered world rotation rejected");
                Matrix after{};after.SetEulerAnglesXYZ(angles.x,angles.y,angles.z);
                Close(movedOrigin+after.Apply(anchor)*asset.referenceScale,pivot,"Rotate must keep displayed mesh center fixed",0.012F);
                Close(movedOrigin,pivot+Rodrigues(origin-pivot,axes[axis],-angle),"Origin orbit uses native world-axis signs",0.004F);
                if ((origin+after.Apply(anchor)*asset.referenceScale-pivot).SqrLength()>1) ++legacyDivergences;
                Point repeated{};
                Require(P::RotateOriginAroundPivot<Matrix>(origin,pivot,axis,angle,repeated)&&
                    repeated.x==movedOrigin.x&&repeated.y==movedOrigin.y&&repeated.z==movedOrigin.z,"Drag must evaluate from captured start without accumulating");
                ++rotatedCases;
            }
            Matrix before{};before.SetEulerAnglesXYZ(0.6F,-0.7F,4.02699F);
            const Point pivot=origin+before.Apply(anchor)*asset.referenceScale;
            for (unsigned i=0;i<300;++i) {
                const float targetScale=static_cast<float>(5U+(i*37U)%996U)/100.0F;
                Point movedOrigin{};
                Require(P::ScaleOriginAroundPivot(origin,pivot,asset.referenceScale,targetScale,movedOrigin),"Percent-quantized centered scale rejected");
                Close(movedOrigin+before.Apply(anchor)*targetScale,pivot,"Scale must preserve center using effective native percent scale",0.012F);
                Point restored{};
                Require(P::ScaleOriginAroundPivot(movedOrigin,pivot,targetScale,asset.referenceScale,restored),"Scale reverse rejected");
                Close(restored,origin,"Scale roundtrip origin",0.09F);
                ++scaledCases;
            }
            const Point move{173,-81,47};
            Close(origin+move+before.Apply(anchor)*asset.referenceScale,pivot+move,"Move must carry visual center by the same delta",0.004F);
            Frame parent{};parent.rotate.SetEulerAnglesXYZ(-0.3F,0.2F,0.5F);parent.translate={120,-230,70};parent.scale=0.75F;
            const Frame root=parent*Frame{before,origin,asset.referenceScale};
            const Frame leaf=root*child;
            P::VisualBounds<Point> acquired{};
            for (const auto vertex:asset.vertices) Require(acquired.Add((root.Invert()*leaf)*vertex),"Nested leaf acquisition failed");
            Point local{};Require(acquired.Center(local),"Nested root-local center unavailable");
            Close(local,center,"Parent transform cannot displace gizmo local anchor",0.01F);
            Point same{1,2,3};
            Require(P::RotateOriginAroundPivot<Matrix>(origin,pivot,0,0,same)&&same.x==origin.x&&same.y==origin.y&&same.z==origin.z,"Zero rotation preserves exact native origin");
            Require(P::ScaleOriginAroundPivot(origin,pivot,asset.referenceScale,asset.referenceScale,same)&&same.x==origin.x&&same.y==origin.y&&same.z==origin.z,"Zero scale preserves exact native origin");
        }
        Require(rotatedCases==1800&&scaledCases==600&&legacyDivergences>1000,"All centered-transform regressions must execute and expose legacy drift");
        P::VisualBounds<Point> empty{};Point sentinel{7,8,9};
        Require(!empty.Center(sentinel)&&sentinel.x==7&&sentinel.y==8&&sentinel.z==9,"Unavailable bounds leave fallback output intact");
        const auto invalid=std::numeric_limits<float>::quiet_NaN();
        Require(!empty.Add({invalid,0,0})&&!empty.populated,"Malformed vertices cannot populate bounds");
        Frame identity{};
        for(const float bad:{0.0F,-1.0F,invalid,std::numeric_limits<float>::infinity()})
            Require(!empty.AddModelBound(identity,Point{},bad)&&!empty.populated,"Malformed bounds are rejected atomically");
        identity.scale=0;Require(!empty.AddModelBound(identity,Point{},1),"Collapsed leaf has no visual extent");
        Require(!P::RotateOriginAroundPivot<Matrix>(Point{},Point{},3,1,sentinel)&&sentinel.x==7,"Bad rotation axis preserves output");
        Require(!P::ScaleOriginAroundPivot(Point{},Point{},0,1,sentinel)&&sentinel.x==7,"Zero baseline scale rejected");
        Require(!P::ScaleOriginAroundPivot(Point{},Point{invalid,0,0},1,2,sentinel)&&sentinel.x==7,"Nonfinite presented pivot rejected");
        P::VisualBounds<Point> combined{},first{},second{};
        Require(first.Add({-10,-10,0})&&first.Add({10,10,20})&&second.Add({100,0,30})&&second.Add({120,20,50})&&
            combined.Merge(first)&&combined.Merge(second),"Multi-part solid bounds unavailable");
        Point center{};Require(combined.Center(center),"Multi-part center unavailable");
        Close(center,{55,5,25},"Visual center must include complete multi-part object extent",0.0001F);
    }

    struct ParticleInfo
    {
        Point velocity{};
        float age{3},lifespan{11},lastUpdate{147.25F};
        std::uint16_t identity{73};
    };
    struct Bound{Point center{};float radius{12};};
    struct ParticleData
    {
        std::uint16_t maxNumVertices{4},numVertices{3};
        Bound bound{};
        Point* positions{};
        ParticleInfo* particleInfo{};
        float* radii{};float* sizes{};Point* rotationAxes{};
        std::uint16_t addedParticleCount{0},addedParticlesBase{3};
        float emitterLastUpdate{147.25F};bool resetSystem{false};
    };
    struct Pool
    {
        std::array<Point,4> positions{{{1,2,3},{-4,5,6},{7,-8,9},{123,456,789}}};
        std::array<ParticleInfo,4> info{};
        std::array<float,4> radii{2,3,4,567},sizes{0.5F,0.6F,0.7F,678};
        std::array<Point,4> axes{{{1,0,0},{0,1,0},{0,0,1},{11,12,13}}};
        ParticleData Data(){return {4,3,{{2,3,4},12},positions.data(),info.data(),radii.data(),sizes.data(),axes.data()};}
    };
    void RenderHistoryContract()
    {
        struct Object
        {
            Frame world{},previousWorld{};
            unsigned lastUpdatedFrame{9};
            void NativePlace(float x,unsigned frame)
            {if(lastUpdatedFrame!=frame){previousWorld=world;lastUpdatedFrame=frame;}world.translate.x=x;}
        };
        Object legacy{};legacy.NativePlace(100,10);legacy.NativePlace(200,10);legacy.NativePlace(0,11);
        Require(legacy.world.translate.x==0 && legacy.previousWorld.translate.x==200,
            "Native restore can leave the last edited render-history matrix");
        std::array<Object,5> scene{};
        for(unsigned frame=10;frame<20;++frame)for(auto& object:scene){
            object.NativePlace(100,frame);object.NativePlace(200,frame);
            P::SettleRenderHistory(object);
            Require(object.previousWorld.translate.x==200 && object.lastUpdatedFrame==frame,
                "Placement must settle every node without changing native frame counters");
            object.NativePlace(0,frame);P::SettleRenderHistory(object);
            Require(object.previousWorld.translate.x==0 && object.world.translate.x==0,
                "Same-frame restore must not retain the last edited matrix");
        }
    }
    void WorldParticlePlacementContract()
    {
        constexpr Point zAxis{0,0,1};
        constexpr float authoredParticleScale=2.5F;
        unsigned legacyFailures=0;
        for(unsigned fixture=0;fixture<100;++fixture){
            Pool pool;auto data=pool.Data();
            const Frame baseline{Matrix{},Point{26486.0F+fixture*11,-4091,-2705},0.5F+fixture*0.007F};
            const Frame baselineParticles{Matrix{},Point{},baseline.scale*authoredParticleScale};
            std::array<Point,3> local{},localVelocity{};
            for(unsigned i=0;i<3;++i){
                local[i]=pool.positions[i];localVelocity[i]={1.0F+i,-2.0F,0.25F};
                pool.positions[i]=(baseline.translate+local[i]*baseline.scale)*(1.0F/baselineParticles.scale);
                pool.info[i].velocity=localVelocity[i]*(1.0F/authoredParticleScale);
            }
            const Point localBound{2,3,4};
            data.bound.center=(baseline.translate+localBound*baseline.scale)*(1.0F/baselineParticles.scale);
            const auto initial=pool;
            Frame previous=baseline,previousParticles=baselineParticles;
            // Move, scale, rotate, Undo, Redo and exact exit restore. Expectations
            // use analytic root-local points/Rodrigues, not matrix composition.
            for(const auto state:{std::array{100.0F,1.0F,0.0F},std::array{-80.0F,0.3F,0.0F},
                std::array{50.0F,0.3F,0.7F},std::array{-80.0F,0.3F,0.0F},
                std::array{50.0F,0.3F,0.7F},std::array{0.0F,1.0F,0.0F}}){
                Frame current{Matrix{},baseline.translate+Point{state[0],-2*state[0],3*state[0]},baseline.scale*state[1]};
                current.rotate.SetEulerAnglesXYZ(0,0,-state[2]);
                const Frame currentParticles{Matrix{},Point{},current.scale*authoredParticleScale};
                const auto expected=current.translate+Rodrigues(local[0],zAxis,state[2])*current.scale;
                if((currentParticles*pool.positions[0]-expected).SqrLength()>1)++legacyFailures;
                const auto mapping=P::ParticlePlacementMapping(previous,current,previousParticles,currentParticles);
                std::uint32_t moved=99;
                Require(P::TransportParticlePool(data,mapping,moved)&&moved==3,"Active particle transport rejected");
                for(unsigned i=0;i<3;++i){
                    Close(currentParticles*pool.positions[i],current.translate+Rodrigues(local[i],zAxis,state[2])*current.scale,
                        "World-space particle must follow its edited root without double scale",0.055F);
                    Close(currentParticles.rotate.Apply(pool.info[i].velocity)*currentParticles.scale,
                        Rodrigues(localVelocity[i],zAxis,state[2])*current.scale,"Particle velocity must rotate/scale without translation");
                    Close(pool.axes[i],Rodrigues(initial.axes[i],zAxis,state[2]),"Particle rotation axis must follow root rotation");
                    Require(std::abs(pool.radii[i]-initial.radii[i])<0.0001F && std::abs(pool.sizes[i]-initial.sizes[i])<0.0001F,
                        "Native particle-world scale must not also scale particle dimensions twice");
                    Require(pool.info[i].age==3 && pool.info[i].lifespan==11 && pool.info[i].lastUpdate==147.25F && pool.info[i].identity==73,
                        "Placement must preserve particle lifetime, time and identity");
                }
                Close(currentParticles*data.bound.center,current.translate+Rodrigues(localBound,zAxis,state[2])*current.scale,
                    "Transported particle bound must follow placement",0.055F);
                Require(data.numVertices==3 && data.addedParticleCount==0 && data.addedParticlesBase==3 &&
                    data.emitterLastUpdate==147.25F && !data.resetSystem && pool.positions[3].x==123 && pool.radii[3]==567 && pool.sizes[3]==678,
                    "Transport must preserve inactive entries, pool counts and simulation ownership");
                previous=current;previousParticles=currentParticles;
            }
        }
        Require(legacyFailures>300,"Particle fixture must expose parent-only placement failures");
        // A particle frame can remain fixed while its root scales: dimensions
        // then need the placement scale instead of the native cancellation above.
        Pool scaled;auto scaledData=scaled.Data();const Frame identity{};
        Frame target{};target.scale=2;target.translate={10,20,30};
        std::uint32_t moved{};
        Require(P::TransportParticlePool(scaledData,P::ParticlePlacementMapping(identity,target,identity,identity),moved),
            "Fixed particle frame scale transport rejected");
        Close(scaled.positions[0],Point{12,24,36},"Particle position scaling uses the correct pivot");
        Require(scaled.radii[0]==4 && scaled.sizes[0]==1 && scaledData.bound.radius==24,
            "Particle dimensions and bounds scale when the particle frame does not");
        Pool pending;auto pendingData=pending.Data();pendingData.numVertices=2;
        pendingData.addedParticleCount=1;pendingData.addedParticlesBase=3;
        Frame pendingMove{};pendingMove.translate={10,20,30};
        Require(P::TransportParticlePool(pendingData,pendingMove,moved)&&moved==3,
            "Native pending particle range must follow placement before ResolveAddedParticles");
        Close(pending.positions[0],Point{11,22,33},"Active particle must follow the pending-range move");
        Close(pending.positions[3],Point{133,476,819},"New pending particle must follow placement too");
        Close(pending.positions[2],Point{7,-8,9},"Inactive gap before pending particles must remain untouched");
        Require(pendingData.numVertices==2 && pendingData.addedParticleCount==1 && pendingData.addedParticlesBase==3,
            "Placement must not resolve or compact the native pending range");
        for(unsigned bad=0;bad<9;++bad){
            Pool malformed;auto invalid=malformed.Data();Frame mapping{};mapping.translate={10,20,30};
            if(bad==0)malformed.positions[2].x=std::numeric_limits<float>::quiet_NaN();
            if(bad==1)invalid.numVertices=5;
            if(bad==2)invalid.positions=nullptr;
            if(bad==3)mapping.scale=0;
            if(bad==4)mapping.scale=std::numeric_limits<float>::infinity();
            if(bad==5)malformed.info[2].velocity.z=std::numeric_limits<float>::quiet_NaN();
            if(bad==6){invalid.addedParticleCount=1;invalid.addedParticlesBase=4;}
            if(bad==7){invalid.addedParticleCount=1;invalid.addedParticlesBase=2;}
            if(bad==8){invalid.addedParticleCount=1;invalid.addedParticlesBase=3;malformed.positions[3].z=std::numeric_limits<float>::quiet_NaN();}
            const auto first=malformed.positions[0];const auto bound=invalid.bound;moved=17;
            Require(!P::TransportParticlePool(invalid,mapping,moved)&&moved==0,"Malformed particle pool accepted");
            Close(malformed.positions[0],first,"Rejected pool must not partially move an earlier vertex");
            Close(invalid.bound.center,bound.center,"Rejected pool must not partially move its bound");
            Require(malformed.radii[0]==2 && malformed.sizes[0]==0.5F,"Rejected pool changed particle dimensions");
        }
        ParticleData empty{};empty.numVertices=0;Frame move{};move.translate={100,200,300};
        Require(P::TransportParticlePool(empty,move,moved)&&moved==0,"Empty emitter with absent arrays must remain valid");
        Close(empty.bound.center,move.translate,"Empty emitter bounds must follow placement");
    }
    struct Transform
    {
        std::array<float, 3> position{}, angles{};
        std::uint16_t rawScale{ 100U };
    };
}

int main()
{
    try {
        RotationRegressions();
        LivePickingRegressions();
        BoundSelectionRegressions();
        SSEAssetVertexRegressions();
        VisualPivotRegressions();
        CollisionPlacementContract();
        RenderHistoryContract();
        WorldParticlePlacementContract();
        // Authored colors must distinguish plane controls from axes. A rounded
        // edge/color blend cannot silently turn XY/XZ/YZ into a different axis.
        Require(P::ClassifyHandle(0, 1, 0, 0) == 1U, "Move X");
        Require(P::ClassifyHandle(0, 0, 1, 0) == 2U, "Move Y");
        Require(P::ClassifyHandle(0, 0, 0, 1) == 3U, "Move Z");
        Require(P::ClassifyHandle(0, 1, 1, 0) == 4U, "Move XY");
        Require(P::ClassifyHandle(0, 1, 0.5F, 0) == 5U, "Move XZ");
        Require(P::ClassifyHandle(0, 1, 0, 0.8F) == 6U, "Move YZ");
        Require(P::ClassifyHandle(1, 1, 0, 0) == 7U && P::ClassifyHandle(1, 0, 1, 0) == 8U && P::ClassifyHandle(1, 0, 0, 1) == 9U, "Rotate axes");
        Require(P::ClassifyHandle(1, 1, 1, 0) == 0U, "Plane cannot become Rotate X");
        Require(P::ClassifyHandle(2, 1, 1, 1) == 10U, "Uniform scale");
        Require(P::ClassifyHandle(0, std::numeric_limits<float>::quiet_NaN(), 0, 0) == 0U, "NaN color rejected");

        // Pixel guard must behave consistently at 1080p, 4K and portrait aspect.
        for (const auto dimensions : { std::array{1920.0F, 1080.0F}, std::array{3840.0F, 2160.0F}, std::array{1080.0F, 1920.0F} }) {
            Require(P::UsableAxis(10.0F / dimensions[0], 0, dimensions[0], dimensions[1]), "10px axis accepted");
            Require(!P::UsableAxis(1.0F / dimensions[0], 0, dimensions[0], dimensions[1]), "1px axis rejected");
            Require(P::UsableAxis(0, 10.0F / dimensions[1], dimensions[0], dimensions[1]), "Y pixel aspect");
        }
        Require(!P::UsablePlane(10, 0, 20, 0.001F), "Near-collinear plane rejected");
        Require(P::UsablePlane(20, 0, 0, 10), "Stable plane accepted");
        Require(!P::UsableAxis(std::numeric_limits<float>::infinity(), 0, 1920, 1080), "Nonfinite basis rejected");
        Require(P::WrappedDistance(0, 6.283185307F) < 0.0001F, "Equivalent wrapped angle");

        P::History<Transform, 64> history;
        Transform original{}, a{}, b{};
        a.position = { 5, 6, 7 }; a.rawScale = 105U;
        b.angles = { 0.1F, 0.2F, 0.3F }; b.rawScale = 0U;
        Require(history.Push(0x1234U, original, a, true), "First edit");
        Require(history.Push(0x5678U, original, b, true), "Second reference edit");
        auto entry = *history.UndoEntry();
        Require(entry.formId == 0x5678U && entry.after.rawScale == 0U, "Identity and zero sentinel preserved");
        // Simulated native writer refusal: no CommitUndo, so retry targets the same entry.
        Require(history.UndoEntry()->formId == 0x5678U && history.UndoDepth() == 2U, "Rejected write must not consume history");
        history.CommitUndo();
        Require(history.RedoEntry()->formId == 0x5678U, "Redo retains exact reference");
        Require(!history.Push(0x1234U, a, a, false) && history.CanRedo(), "No-op does not destroy redo branch");
        Require(!history.Push(0U, original, a, true) && history.CanRedo(), "Invalid ID preserves redo");
        history.CommitRedo();
        history.CommitUndo();
        Require(history.Push(0x9999U, original, a, true) && !history.CanRedo(), "New edit branches history");
        Require(history.UndoEntry()->formId == 0x9999U, "Branched identity");
        history.Clear();
        for (std::uint32_t i = 1; i <= 1000U; ++i) {
            a.position[0] = static_cast<float>(i);
            Require(history.Push(i, original, a, true), "Bounded stream");
        }
        Require(history.UndoDepth() == 64U, "History bounded");
        for (std::uint32_t i = 1000U; i >= 937U; --i) {
            Require(history.UndoEntry()->formId == i, "History ordering after eviction");
            history.CommitUndo();
        }
        Require(!history.CanUndo() && history.CanRedo(), "Capacity undo reaches first retained edit");
        history.Clear();
        Require(!history.CanUndo() && !history.CanRedo(), "Session cleanup");
        std::cout << "PASS: visual mesh-center pivot from active NIF extrema, optional model-bound fallback, nonidentity parent acquisition, centered world rotation x1800 and percent-scale x600, origin compensation and zero-motion contracts; GWE actual Shrine/Talos NIF triangles without FULLPREC; SSE position descriptor/stride guards; camera-containing bound rejection; positive center-depth arbitration and precise render protection; pixel/moved-bound projection x600; render-history same-frame placement/restore; world-space particle move/scale/rotate/undo/redo/restore x600; particle frame scale cancellation, bounds, lifetime and atomic malformed-pool guards; live geometry inverse-ray transforms x300; CPU buffer guards; native collision-order/restore contract; oblique ring planes x3/1080p/4K/portrait; frozen viewport rays; tilted native-Euler world matrices x900; zero-motion/gimbal/multiple-turn regressions; authored handles; aspect/degenerate basis; writer-rejected history; cross-reference identity; raw-scale sentinel; redo branches; bounded history\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
