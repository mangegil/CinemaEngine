#pragma once
#include <mutex>
#include <cstdint>
namespace LiveMove19 {
struct Input {std::uint32_t actor;std::uint64_t session;int delta;};
inline std::mutex gate;
inline Input pending{};
inline void send(std::uint32_t actor,std::uint64_t session,int delta){
    std::scoped_lock lock(gate); pending={actor,session,delta};
}
inline Input take(std::uint32_t actor,std::uint64_t session){
    std::scoped_lock lock(gate);
    if(actor!=pending.actor||session!=pending.session)return {};
    auto p=pending;pending={};return p;
}
}

#include <vector>
namespace LiveMove19 {
struct Preview { const void* owner{}; std::uint64_t session{}, revision{};
    std::vector<std::size_t> tracks; };
inline thread_local Preview preview{};
}
