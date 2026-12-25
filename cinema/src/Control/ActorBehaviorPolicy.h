#pragma once
#include <cstdint>

namespace Cinema::Control::ActorBehaviorPolicy
{
    enum class RestoreResult : std::uint8_t { Unchanged, Restored, Foreign, Unavailable, Failed };
    struct DetectionLease final
    {
        bool captured{},baseline{},owned{};
        template<class Read,class Write> bool Acquire(Read read,Write write)
        {
            if(captured)return !read();
            captured=true;baseline=read();owned=baseline;
            if(owned)write(false);
            return !read();
        }
        template<class Read,class Write> RestoreResult Restore(bool available,Read read,Write write)
        {
            if(!captured||!owned){captured=false;return RestoreResult::Unchanged;}
            if(!available)return RestoreResult::Unavailable;
            if(read()!=false){owned=captured=false;return RestoreResult::Foreign;}
            write(baseline);
            if(read()!=baseline)return RestoreResult::Failed;
            owned=captured=false;return RestoreResult::Restored;
        }
    };
    inline bool StableWeapon(std::uint32_t state) noexcept {return state==0U||state==3U;}
    inline std::uint32_t IntendedWeapon(std::uint32_t entry) noexcept
    {return entry==1U||entry==2U||entry==3U?3U:entry<=5U?0U:0xFFFFFFFFU;}
    inline bool StanceMatches(std::uint32_t entry,std::uint32_t live) noexcept
    {return StableWeapon(live)&&live==IntendedWeapon(entry);}
    struct PackageStamp final
    {
        std::uintptr_t process{},package{},data{};
        bool runOnce{};
        bool Matches(const PackageStamp& live) const noexcept
        {return process&&package&&process==live.process&&package==live.package&&data==live.data&&runOnce==live.runOnce;}
    };
    inline std::uint64_t Identity(std::uint32_t actor,std::uint32_t generation) noexcept
    {return (static_cast<std::uint64_t>(generation)<<32U)|actor;}
    inline bool Current(std::uint64_t token,std::uint32_t actor,std::uint32_t generation) noexcept
    {return actor&&token==Identity(actor,generation);}
}
