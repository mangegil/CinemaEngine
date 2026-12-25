#pragma once
#include "Control/NativeTrackBinding.h"
#include <string>
#include <unordered_map>
#include <span>
namespace Cinema::Control::NativeTrackBinding {
inline std::string FoldBone(std::string_view s) {
    std::string out(s);
    for(auto& c:out) if(c>='A'&&c<='Z') c=static_cast<char>(c-'A'+'a');
    return out;
}
// A complete annotation-track name table is authored with the HKX transform
// array. It is not a guessed positional binding. No aliases beyond ASCII case.
// Only project onto the live Havok hierarchy; missing live tracks retain rest.
// The original HKX is never rewritten by this projection.
inline Plan ResolveNamed(std::string_view sourceSkeleton,std::string_view liveSkeleton,
                        std::span<const std::string> source,
                        std::span<const std::string> live,
                        std::span<const std::int16_t> parents) {
    Plan bad;
    bad.error="INVALID NAMED HKX HIERARCHY";
    if(source.empty()||live.empty()||live.size()!=parents.size()||
       sourceSkeleton.empty()||FoldBone(sourceSkeleton)!=FoldBone(liveSkeleton)||
       live.size()>static_cast<std::size_t>(std::numeric_limits<std::int16_t>::max()))return bad;
    std::unordered_map<std::string,std::size_t> bySource,byLive;
    for(std::size_t i=0;i<source.size();++i)
        if(source[i].empty()||!bySource.emplace(FoldBone(source[i]),i).second)return bad;
    for(std::size_t i=0;i<live.size();++i)
        if(live[i].empty()||!byLive.emplace(FoldBone(live[i]),i).second||
           parents[i]<-1||parents[i]>=static_cast<int>(i))return bad;
    std::vector<std::int16_t> indices(source.size(),-1);
    std::vector<std::size_t> sourceOf(live.size(),source.size());
    for(std::size_t i=0;i<live.size();++i) {
        const auto s=bySource.find(FoldBone(live[i]));
        if(s!=bySource.end()) {
            sourceOf[i]=s->second;
            indices[s->second]=static_cast<std::int16_t>(i);
        }
    }
    // Root identity and ancestor coverage/order are required for local
    // transforms. Missing source ancestry cannot be inferred from names.
    if(parents[0]!=-1||FoldBone(live[0])!=FoldBone(liveSkeleton)||sourceOf[0]!=0)return bad;
    for(std::size_t i=0;i<live.size();++i) {
        if(sourceOf[i]==source.size())continue;
        const auto p=parents[i];
        if(p>=0&&(sourceOf[p]==source.size()||sourceOf[p]>=sourceOf[i]))return bad;
    }
    auto plan=Resolve(sourceSkeleton,liveSkeleton,source.size(),live.size(),indices);
    if(plan.matched<2)return bad;
    return plan;
}
}
