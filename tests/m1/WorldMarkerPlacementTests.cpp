#include "Control/MarkerPlacementPolicy.h"
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace P= Cinema::Control::MarkerPlacementPolicy;
namespace G= Cinema::Control::GeneralWorldEditorPolicy;
struct Point {float x{},y{},z{};};
static void Check(bool ok,const char* label)
{if(!ok){std::cerr<<"FAIL: "<<label<<'\n';std::exit(1);}}
static Point Cross(Point a,Point b)
{return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static float Dot(Point a,Point b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
static Point Normalize(Point a)
{const auto n=std::sqrt(Dot(a,a));return {a.x/n,a.y/n,a.z/n};}
static std::array<float,16> Projection(Point eye,Point forward,float roll)
{
    auto right=Normalize(Cross({0,0,1},forward));
    auto up=Normalize(Cross(forward,right));
    const auto c=std::cos(roll),s=std::sin(roll);
    Point r{right.x*c+up.x*s,right.y*c+up.y*s,right.z*c+up.z*s};
    Point u{up.x*c-right.x*s,up.y*c-right.y*s,up.z*c-right.z*s};
    constexpr float near=1.0F,far=10000.0F,a=far/(far-near);
    float rows[4][4]{
        {r.x*0.8F,r.y*0.8F,r.z*0.8F,-Dot(r,eye)*0.8F},
        {u.x*1.4F,u.y*1.4F,u.z*1.4F,-Dot(u,eye)*1.4F},
        {forward.x*a,forward.y*a,forward.z*a,-Dot(forward,eye)*a-near*a},
        {forward.x,forward.y,forward.z,-Dot(forward,eye)}
    };
    std::array<float,16> out{};
    for(unsigned r0=0;r0<4;++r0) for(unsigned c0=0;c0<4;++c0) out[c0*4+r0]=rows[r0][c0];
    return out;
}
int main()
{
    unsigned cases{};
    for(const auto eye:{Point{0,0,0},Point{26371,-14289,2190}})
    for(const auto yaw:{-2.4F,0.0F,0.9F,2.8F})
    for(const auto pitch:{-1.3F,-0.4F,0.0F,0.7F,1.3F})
    for(const auto roll:{-0.9F,0.0F,1.7F}) {
        Point forward{std::sin(yaw)*std::cos(pitch),std::cos(yaw)*std::cos(pitch),std::sin(pitch)};
        const auto projection=Projection(eye,forward,roll);
        Point position{},direction{};
        Check(P::CenterPose(projection,eye,256,position,direction),"pitched/rolled camera must create at optical center");
        Check(Dot(direction,forward)>0.9999F,"heading must follow projection, independent of actor axes");
        const Point delta{position.x-eye.x,position.y-eye.y,position.z-eye.z};
        Check(std::abs(std::sqrt(Dot(delta,delta))-256)<0.02F,"fixed camera distance");
        float x{},y{};Check(P::ProjectCenter(projection,position,x,y),"round-trip to viewport center");
        ++cases;
    }
    const Point eye{0,0,0},forward{0,1,0};
    auto projection=Projection(eye,forward,0);
    Point pos{},dir{};
    Check(!P::CenterPose(projection,Point{1000,0,0},256,pos,dir),"stale camera root cannot become a fallback spawn");
    Check(!P::CenterPose(projection,eye,0,pos,dir),"zero spawn distance rejected");
    Check(!P::CenterPose(projection,eye,300,pos,dir),"unbounded distance rejected");
    auto invalid=projection;invalid[0]=std::numeric_limits<float>::quiet_NaN();
    Check(!P::CenterPose(invalid,eye,256,pos,dir),"nonfinite projection rejected");
    invalid.fill(0);Check(!P::CenterPose(invalid,eye,256,pos,dir),"singular projection rejected");
    float distance=256;
    Check(P::ShortenForSurface(100,distance) && distance==76,"obstruction shortens on same ray");
    Check(P::CenterPose(projection,eye,distance,pos,dir) && std::abs(pos.y-76)<0.001F && pos.x==0,"shortened placement stays in front");
    Check(!P::ShortenForSurface(30,distance) && distance==76,"near wall rejects without relocating object");
    Check(!P::ShortenForSurface(std::numeric_limits<float>::infinity(),distance),"invalid surface rejected");
    std::int32_t cell{};
    Check(P::CellCoordinate(-0.1F,cell) && cell==-1,"negative exterior coordinate floors correctly");
    Check(P::CellCoordinate(-4096,cell) && cell==-1,"exterior cell edge");
    Check(!P::CellCoordinate(std::numeric_limits<float>::quiet_NaN(),cell),"invalid cell rejected");
    Check(P::CanDeleteOwned(true,0xFF000042,0xFF000042,0x34,0x34),"own dynamic marker can be retired");
    Check(!P::CanDeleteOwned(true,0x100,0x100,0x34,0x34),"game reference never deleted");
    Check(!P::CanDeleteOwned(false,0xFF000042,0xFF000042,0x34,0x34),"foreign dynamic reference never deleted");
    Check(!P::CanDeleteOwned(true,0xFF000042,0xFF000043,0x34,0x34),"reused handle id rejected");
    Check(!P::CanDeleteOwned(true,0xFF000042,0xFF000042,0x34,0x3B),"changed base identity rejected");
    G::History<int,8> history;
    history.Push(1,0,1,true);history.Push(2,1,2,true);history.Push(3,2,3,true);history.CommitUndo();
    history.Erase(2);
    Check(history.UndoDepth()==1 && history.UndoEntry()->formId==1 && history.RedoEntry()->formId==3,"deleting one marker preserves other undo/redo entries");
    history.Erase(3);Check(!history.CanRedo() && history.CanUndo(),"retired redo removed without blocking other objects");
    history.Erase(1);Check(!history.CanUndo() && !history.CanRedo(),"empty history after final retirement");
    // A seven-item list must scroll one row, retaining a full five-row window.
    Check(P::ScrollFirst(0,7,5,true,1)==1,"wheel advances one row rather than a page");
    Check(P::ScrollFirst(1,7,5,true,1)==2,"last two markers remain reachable");
    Check(P::ScrollFirst(2,7,5,true,1)==2,"scroll bottom cannot expose an empty page");
    Check(P::ScrollFirst(2,7,5,false,1)==1,"wheel up reverses one row");
    Check(P::ScrollFirst(1,7,5,false,16)==0,"large upward step cannot underflow");
    Check(P::ScrollFirst(99,3,5,true,1)==0,"deleted list entries clamp stale scroll offset");
    Check(P::ScrollFirst(0,0,5,true,1)==0,"empty list is stable");
    for(std::uint32_t total=0;total<=128;++total) {
        std::uint32_t first=0,previous=0;
        for(unsigned n=0;n<140;++n) {
            first=P::ScrollFirst(first,total,5,true,1);
            Check(first>=previous && first-previous<=1,"wheel steps stay continuous");
            Check(first==0 || (first+5<=total),"every scrolled window has five valid rows");
            previous=first;
        }
        Check(total<=5 ? first==0 : first+5==total,"downward scrolling reaches final marker");
        for(unsigned n=0;n<140;++n) first=P::ScrollFirst(first,total,5,false,1);
        Check(first==0,"upward scrolling returns to first marker");
    }
    const Point originalAngle{0.37F,-0.41F,2.9F};
    Point targetAngle{9,8,7};
    Check(!P::RotateHeading(originalAngle,0,0.5F,targetAngle) && targetAngle.x==9 && targetAngle.y==8 && targetAngle.z==7,"X rotation rejected without a write");
    Check(!P::RotateHeading(originalAngle,1,0.5F,targetAngle),"Y rotation rejected");
    for(const float delta:{-20.0F,-3.0F,-0.5F,0.0F,0.5F,3.0F,20.0F}) {
        Check(P::RotateHeading(originalAngle,2,delta,targetAngle),"Z heading accepted");
        Check(targetAngle.x==originalAngle.x && targetAngle.y==originalAngle.y,"marker pitch and roll remain exact");
        Check(std::abs(std::sin(targetAngle.z)-std::sin(static_cast<double>(originalAngle.z)+delta))<0.00001,"wrapped heading retains direction");
        Check(std::abs(targetAngle.z)<=3.141593F,"heading stays in signed angular range");
    }
    Check(!P::RotateHeading(originalAngle,2,std::numeric_limits<float>::quiet_NaN(),targetAngle),"invalid heading delta rejected");
    Check(!P::RotateHeading(Point{0,0,std::numeric_limits<float>::infinity()},2,0,targetAngle),"invalid original heading rejected");
    std::cout<<"PASS: "<<cases<<" optical-center cases, occlusion, ownership, cells, selective history, continuous scroll, and Z-only heading\n";
}
