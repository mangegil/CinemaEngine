#include "Control/ActorBehaviorPolicy.h"
#include <cstdlib>
#include <iostream>

namespace P=Cinema::Control::ActorBehaviorPolicy;
static void Check(bool result,const char* label)
{if(!result){std::cerr<<"FAIL: "<<label<<'\n';std::exit(1);}}
int main()
{
    Check(P::StanceMatches(3,3),"initially drawn stance stays drawn");
    Check(!P::StanceMatches(3,0),"successful sheathing of an initially drawn actor is a failed Cinema entry");
    Check(P::StanceMatches(0,0)&&!P::StanceMatches(0,3),"Cinema cannot draw a previously sheathed weapon");
    Check(P::StanceMatches(1,3)&&P::StanceMatches(2,3),"an existing draw transition can finish naturally");
    Check(P::StanceMatches(4,0)&&P::StanceMatches(5,0),"an existing sheathe transition can finish naturally");
    Check(!P::StanceMatches(3,2)&&!P::StanceMatches(6,0),"incomplete or unknown stance cannot confirm success");
    for(const bool initial:{false,true}) {
        bool detection=initial;unsigned writes{};P::DetectionLease lease;
        auto read=[&]{return detection;};auto write=[&](bool v){detection=v;++writes;};
        Check(lease.Acquire(read,write)&&!detection,"Cinema entry disables detection");
        Check(lease.Acquire(read,write)&&writes==(initial?1U:0U),"repeated entry cannot invert the baseline");
        const auto result=lease.Restore(true,read,write);
        Check(detection==initial,"exit preserves prior detection setting, including OFF");
        Check(result==(initial?P::RestoreResult::Restored:P::RestoreResult::Unchanged),"correct detection restore ownership");
        const auto count=writes;lease.Restore(true,read,write);Check(writes==count,"double close is idempotent");
    }
    {
        bool d=true;P::DetectionLease lease;lease.Acquire([&]{return d;},[&](bool v){d=v;});
        Check(lease.Restore(false,[&]{return d;},[&](bool v){d=v;})==P::RestoreResult::Unavailable&&lease.owned,"unavailable singleton retains restoration ownership");
        Check(lease.Restore(true,[&]{return d;},[&](bool v){d=v;})==P::RestoreResult::Restored&&d,"deferred detection restore succeeds when native state returns");
    }
    {
        bool d=true;P::DetectionLease lease;lease.Acquire([&]{return d;},[&](bool v){d=v;});
        d=true;unsigned writes{};
        Check(lease.Restore(true,[&]{return d;},[&](bool v){d=v;++writes;})==P::RestoreResult::Foreign&&d&&writes==0,"foreign detection write is preserved");
    }
    const P::PackageStamp own{11,22,33,true};
    Check(own.Matches(own),"owned native package accepted");
    Check(!own.Matches({12,22,33,true}),"replacement actor process rejected");
    Check(!own.Matches({11,23,33,true}),"quest/provider package takeover rejected");
    Check(!own.Matches({11,22,34,true}),"same form with different runtime package data rejected");
    Check(!own.Matches({11,22,33,false}),"current versus interrupt package slot matters");
    Check(!P::PackageStamp{}.Matches({}),"empty package cannot grant ownership");
    const auto token=P::Identity(0x123,7);
    Check(P::Current(token,0x123,7),"same actor and generation accepted");
    Check(!P::Current(token,0x124,7)&&!P::Current(token,0x123,8),"Muse changes and stale UI generation rejected");
    Check(!P::Current(0,0,0),"scene group cannot grant implicit actor mutation");
    std::cout<<"PASS: entry stance preservation, detection lifecycle, native package identity, and stale UI fences\n";
}
