#include "Control/FsmpBreastPoseBridge.h"
#include <BulletDynamics/Dynamics/btRigidBody.h>
#include <LinearMath/btAlignedObjectArray.h>
#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <spdlog/spdlog.h>

namespace Cinema::Control::FsmpBreastPoseBridge {
namespace {
using namespace std::chrono_literals;
constexpr std::size_t N=6;
constexpr float acquireR2=100.0F, bindR2=256.0F;
constexpr auto freshFor=250ms;

namespace fsmp {
struct PreStepEvent { const btAlignedObjectArray<btCollisionObject*>& objects; float timeStep{}; };
struct PostStepEvent { const btAlignedObjectArray<btCollisionObject*>& objects; float timeStep{}; };
using IPreStepListener=RE::BSTEventSink<PreStepEvent>;
using IPostStepListener=RE::BSTEventSink<PostStepEvent>;
class PluginInterface {
public:
    enum MessageType:unsigned long { MSG_STARTUP=0 };
    struct Version { int major,minor,patch; };
    struct VersionInfo { Version interfaceVersion,bulletVersion; };
    virtual ~PluginInterface()=default;
    virtual const VersionInfo& getVersionInfo() const=0;
    virtual void addListener(IPreStepListener*)=0;
    virtual void removeListener(IPreStepListener*)=0;
    virtual void addListener(IPostStepListener*)=0;
    virtual void removeListener(IPostStepListener*)=0;
};
}

struct Buffer { std::array<Target,N> t{}; std::uint32_t count{}; std::uint64_t stamp{}; };
std::array<Buffer,4> buffers{};
std::atomic<std::uint32_t> active{};
std::atomic<std::uint64_t> published{},restores{},overlays{};
std::atomic<std::uint32_t> boundMask{};
std::atomic<std::int32_t> objectCount{};
std::atomic_bool registered{},connected{},preSeen{},postSeen{};
fsmp::PluginInterface* api{};
std::array<btRigidBody*,N> bound{};
std::array<btTransform,N> raw{};
std::array<bool,N> rawValid{};

std::uint64_t nowMs() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
bool senderOk(const char* s) noexcept {
    if(!s) return false;
#if defined(_WIN32)
    return _stricmp(s,"hdtsmp64")==0 || _stricmp(s,"hdtSMP64")==0;
#else
    return std::strcmp(s,"hdtsmp64")==0 || std::strcmp(s,"hdtSMP64")==0;
#endif
}
bool readVersion(fsmp::PluginInterface* p,fsmp::PluginInterface::VersionInfo& v) noexcept {
    if(!p) return false;
#if defined(_MSC_VER)
    __try { v=p->getVersionInfo(); return true; } __except(1) { return false; }
#else
    v=p->getVersionInfo(); return true;
#endif
}
std::size_t slot(const Target& t) noexcept {
    if(t.side>1U || t.chainIndex<1U || t.chainIndex>3U) return N;
    return static_cast<std::size_t>(t.side)*3U+t.chainIndex-1U;
}
float dist2(const btVector3& p,const Target& t) noexcept {
    const float x=static_cast<float>(p.x())-t.matchWorld[0];
    const float y=static_cast<float>(p.y())-t.matchWorld[1];
    const float z=static_cast<float>(p.z())-t.matchWorld[2];
    return x*x+y*y+z*z;
}
bool observed(const btAlignedObjectArray<btCollisionObject*>& a,const btRigidBody* r) noexcept {
    if(!r) return false;
    for(int i=0;i<a.size();++i) if(a[i]==r) return true;
    return false;
}
btRigidBody* resolve(const btAlignedObjectArray<btCollisionObject*>& a,const Target& t,
    const std::array<btRigidBody*,N>& used) noexcept {
    const auto s=slot(t); if(s>=N) return nullptr;
    auto* r=bound[s];
    if(r && observed(a,r) && !r->isStaticOrKinematicObject() && r->getInvMass()>0 &&
       dist2(r->getWorldTransform().getOrigin(),t)<=bindR2 &&
       std::find(used.begin(),used.end(),r)==used.end()) return r;
    bound[s]=nullptr; rawValid[s]=false;
    btRigidBody* best=nullptr; float bestD=acquireR2;
    for(int i=0;i<a.size();++i) {
        auto* q=btRigidBody::upcast(a[i]);
        if(!q || q->isStaticOrKinematicObject() || q->getInvMass()<=0 ||
           std::find(used.begin(),used.end(),q)!=used.end()) continue;
        const float d=dist2(q->getWorldTransform().getOrigin(),t);
        if(d<bestD){bestD=d;best=q;}
    }
    if(best) bound[s]=best;
    return best;
}
btTransform delta(const Target& t) noexcept {
    btMatrix3x3 m;
    m[0][0]=t.rotation[0];m[0][1]=t.rotation[1];m[0][2]=t.rotation[2];
    m[1][0]=t.rotation[3];m[1][1]=t.rotation[4];m[1][2]=t.rotation[5];
    m[2][0]=t.rotation[6];m[2][1]=t.rotation[7];m[2][2]=t.rotation[8];
    return btTransform(m,btVector3(t.translation[0],t.translation[1],t.translation[2]));
}
void restoreRaw(const btAlignedObjectArray<btCollisionObject*>& a) noexcept {
    for(std::size_t i=0;i<N;++i) {
        if(!rawValid[i]) continue;
        auto* r=bound[i];
        if(r && observed(a,r)) {
            r->setWorldTransform(raw[i]);
            r->setInterpolationWorldTransform(raw[i]);
            restores.fetch_add(1,std::memory_order_relaxed);
        }
        rawValid[i]=false;
    }
}
void overlay(const btAlignedObjectArray<btCollisionObject*>& a) noexcept {
    const auto& b=buffers[active.load(std::memory_order_acquire)];
    if(!b.count || nowMs()-b.stamp>static_cast<std::uint64_t>(freshFor.count())) return;
    std::array<const Target*,N> tb{};
    for(std::uint32_t i=0;i<b.count;++i){const auto s=slot(b.t[i]);if(s<N)tb[s]=&b.t[i];}
    std::array<btRigidBody*,N> used{},rig{};
    std::uint32_t mask=0;
    for(std::size_t i=0;i<N;++i){
        if(!tb[i]) continue;
        rig[i]=resolve(a,*tb[i],used);
        if(rig[i]){used[i]=rig[i];mask|=1U<<i;}
    }
    boundMask.store(mask,std::memory_order_relaxed);
    for(std::size_t base=0;base<N;base+=3){
        auto *r1=rig[base],*r2=rig[base+1],*r3=rig[base+2];
        if(!r1||!r2||!r3||!tb[base]||!tb[base+1]||!tb[base+2]) continue;
        const auto a1=r1->getWorldTransform(),a2=r2->getWorldTransform(),a3=r3->getWorldTransform();
        raw[base]=a1;raw[base+1]=a2;raw[base+2]=a3;
        rawValid[base]=rawValid[base+1]=rawValid[base+2]=true;
        const auto l12=a1.inverse()*a2,l23=a2.inverse()*a3;
        const auto p1=a1*delta(*tb[base]);
        const auto p2=p1*l12*delta(*tb[base+1]);
        const auto p3=p2*l23*delta(*tb[base+2]);
        r1->setWorldTransform(p1);r1->setInterpolationWorldTransform(p1);
        r2->setWorldTransform(p2);r2->setInterpolationWorldTransform(p2);
        r3->setWorldTransform(p3);r3->setInterpolationWorldTransform(p3);
        overlays.fetch_add(3,std::memory_order_relaxed);
    }
}
struct PreSink final:RE::BSTEventSink<fsmp::PreStepEvent>{
    RE::BSEventNotifyControl ProcessEvent(const fsmp::PreStepEvent* e,RE::BSTEventSource<fsmp::PreStepEvent>*) override {
        if(e){preSeen.store(true);objectCount.store(e->objects.size());restoreRaw(e->objects);}
        return RE::BSEventNotifyControl::kContinue;
    }
} preSink;
struct PostSink final:RE::BSTEventSink<fsmp::PostStepEvent>{
    RE::BSEventNotifyControl ProcessEvent(const fsmp::PostStepEvent* e,RE::BSTEventSource<fsmp::PostStepEvent>*) override {
        if(e){postSeen.store(true);objectCount.store(e->objects.size());overlay(e->objects);}
        return RE::BSEventNotifyControl::kContinue;
    }
} postSink;
}

bool Register() noexcept {
    if(registered.load()) return true;
    auto* m=SKSE::GetMessagingInterface(); if(!m) return false;
    const bool lo=m->RegisterListener("hdtsmp64",HandlePluginMessage);
    const bool hi=lo?false:m->RegisterListener("hdtSMP64",HandlePluginMessage);
    if(!(lo||hi)) return false;
    registered.store(true);
    spdlog::info("M1_ACTOR_POSE fsmpBridge=LISTENER_REGISTERED phase=POST_LOAD");
    return true;
}
void HandlePluginMessage(SKSE::MessagingInterface::Message* m) {
    if(!m||!senderOk(m->sender)||m->type!=fsmp::PluginInterface::MSG_STARTUP||!m->data||connected.load()) return;
    auto* p=static_cast<fsmp::PluginInterface*>(m->data);
    fsmp::PluginInterface::VersionInfo v{}; if(!readVersion(p,v)) return;
    if(v.interfaceVersion.major!=2||v.bulletVersion.major!=3||
       (v.bulletVersion.minor!=24&&v.bulletVersion.minor!=25)){
        spdlog::error("M1_ACTOR_POSE fsmpBridge=REJECTED interface={}.{} bullet={}.{}",
            v.interfaceVersion.major,v.interfaceVersion.minor,v.bulletVersion.major,v.bulletVersion.minor);
        return;
    }
    api=p;api->addListener(static_cast<fsmp::IPreStepListener*>(&preSink));
    api->addListener(static_cast<fsmp::IPostStepListener*>(&postSink));connected.store(true);
    spdlog::info("M1_ACTOR_POSE fsmpBridge=CONNECTED authority=FSMP_RIGID_PREWRITE contract=01_TO_02_TO_03_NEVER_UPWARD");
}
void PublishTargets(const Target* t,std::size_t n) noexcept {
    n=std::min(n,N);if(n&&!t)n=0;
    const auto next=(active.load(std::memory_order_relaxed)+1U)&3U;
    auto& b=buffers[next];b.count=static_cast<std::uint32_t>(n);
    for(std::size_t i=0;i<n;++i)b.t[i]=t[i];
    b.stamp=nowMs();published.fetch_add(1);active.store(next,std::memory_order_release);
}
void ClearTargets() noexcept { PublishTargets(nullptr,0); }
Telemetry GetTelemetry() noexcept {
    Telemetry t{};t.connected=connected.load();t.preStepSeen=preSeen.load();t.postStepSeen=postSeen.load();
    t.objectCount=objectCount.load();t.published=published.load();t.restores=restores.load();
    t.overlays=overlays.load();t.boundMask=boundMask.load();return t;
}
}
