#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace Cinema::Control::ActorMovementPolicy
{
    enum class Gait : std::uint8_t { Walk, Run, Sprint };
    // Native free camera may skip PlayerCharacter::Update. Allow one native
    // Actor::Update *only* for an owned, AI-driven Player Travel, when Skyrim
    // did not already update Player in this Main frame. Never double-tick.
    inline bool NeedsTfcPlayerTravelUpdate(bool nativePlayerUpdated,bool cinemaTfcOwned,bool hasOwnedPlayerTravel) noexcept
    {return !nativePlayerUpdated&&cinemaTfcOwned&&hasOwnedPlayerTravel;}
    enum class Result : std::uint8_t { Pending, Moving, Arrived, Blocked, Unsupported };
    // PathToReference normalizes path speed rather than choosing a gait.
    // R45B2J: 0.5 caused half-speed Walk animation; 1.0 normal Walk.
    // Walk/Sprint keep their proven full path rate. Run needs the request's
    // native MovementParameters; ActorState2::forceRun alone was insufficient.
    inline float PlayerPathSpeed(Gait) noexcept {return 1.0F;}
    inline bool PlayerForceRun(Gait gait) noexcept {return gait!=Gait::Walk;}
    // SE 1.5.97 PathToReference rejects percentages above 1, yet the engine's
    // Run MovementParameters factory uses 2 for its two linear speed fields.
    // A unique invalid native argument tags only Cinema's own latent Run call;
    // the bridge consumes it, calls the ordinary path builder at 1, and uses
    // the native Run factory on that request before its first submission.
    inline bool UsePlayerRunPathParameters(Gait gait) noexcept {return gait==Gait::Run;}
    inline constexpr std::uint64_t kMaxRunPathTicket=0x007FFFFFULL;
    inline float RunPathWireToken(std::uint64_t ticket) noexcept
    {return ticket&&ticket<=kMaxRunPathTicket?std::bit_cast<float>(0xBF800000U|static_cast<std::uint32_t>(ticket)):0.0F;}
    inline std::uint64_t RunPathWireTicket(float token) noexcept
    {
        const auto bits=std::bit_cast<std::uint32_t>(token);
        return (bits&0xFF800000U)==0xBF800000U?(bits&0x007FFFFFU):0ULL;
    }
    inline bool AcceptRunPathToken(std::uint64_t token,std::uint64_t active,std::uint64_t pending,
                                   bool sameActor,bool sameTarget) noexcept
    {return token!=0&&token==active&&token==pending&&sameActor&&sameTarget;}
    inline bool NativeGaitMatches(Gait gait,bool running,bool sprinting) noexcept
    {return gait==Gait::Walk?(!running&&!sprinting):gait==Gait::Run?(running&&!sprinting):sprinting;}
    // R45B3N: the Player sometimes returns false from PathToReference after
    // making useful navmesh progress. A second request from the new position
    // should be automatic once, rather than requiring another UI GO click.
    // Door and Activator retain their own geometry-aware retry policies.
    // Absolutely no NPC, foreign owner, stale target or duplicate retry.
    [[nodiscard]] constexpr bool MayRetryTransientPlayerPath(
        bool player,bool ownedPlayerPath,bool nativeFailure,bool targetLive,
        bool supportedIntent,unsigned attempts) noexcept
    {return player&&ownedPlayerPath&&nativeFailure&&targetLive&&supportedIntent&&attempts==0U;}
    inline bool SameActivePlayerPath(bool isPlayer,bool moving,bool playerPath,bool sameTarget,bool sameGait) noexcept
    {return isPlayer&&moving&&playerPath&&sameTarget&&sameGait;}
    // Native NPC Travel uses 24-unit NearReference radius and the existing
    // 32-unit arrival tolerance. Player PathToReference (latent VM pathing)
    // consistently settles 55-60 units from non-actor targets in Skyrim SE.
    // Separate the Player tolerance so working NPC native Travel is unchanged.
    inline float ArrivalRadius(bool actorTarget,bool playerPath=false) noexcept
    {return actorTarget?96.0F:playerPath?64.0F:32.0F;}
    inline bool Arrived(float horizontal,float height,bool actorTarget,bool playerPath=false) noexcept
    {return std::isfinite(horizontal)&&std::isfinite(height)&&horizontal<=ArrivalRadius(actorTarget,playerPath)&&std::abs(height)<=64.0F;}
    // If Player is already there, START is a no-op, not a successful new
    // journey. This avoids repeated queued latent calls and false ARRIVED logs.
    inline bool SkipRedundantPlayerPath(bool isPlayer,bool moving,float horizontal,float height,bool actorTarget) noexcept
    {return isPlayer&&!moving&&Arrived(horizontal,height,actorTarget,true);}
    inline bool GaitMatches(Gait requested,bool walking,bool running,bool sprinting) noexcept
    {return requested==Gait::Sprint?sprinting:requested==Gait::Walk?(walking&&!sprinting):(running&&!sprinting);}
    struct Watch final
    {
        float elapsed{},stalled{},gaitWait{};
        unsigned arrivalSamples{};
        bool moved{},confirmed{};
        Result Observe(float dt,float displacement,float horizontal,float height,bool actorTarget,
                       Gait gait,bool walking,bool running,bool sprinting,bool paused,bool playerPath=false) noexcept
        {
            if(paused)return Result::Pending;
            if(!std::isfinite(dt)||dt<=0)return Result::Pending;
            dt=std::min(dt,0.25F);elapsed+=dt;
            const bool actualMove=std::isfinite(displacement)&&displacement>0.5F;
            moved|=actualMove;stalled=actualMove?0.0F:stalled+dt;
            const bool matches=GaitMatches(gait,walking,running,sprinting);
            confirmed|=actualMove&&matches;
            if(actualMove&&!matches)gaitWait+=dt;
            if(Arrived(horizontal,height,actorTarget,playerPath)){
                if(++arrivalSamples>=2)return Result::Arrived;
            }else arrivalSamples=0;
            if(gait==Gait::Sprint&&gaitWait>=3.0F&&!confirmed)return Result::Unsupported;
            if(stalled>=8.0F||elapsed>=180.0F)return Result::Blocked;
            return actualMove&&matches?Result::Moving:Result::Pending;
        }
    };
}
