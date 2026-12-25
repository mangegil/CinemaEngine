#pragma once
#include <cmath>
#include <array>
#include <cstdint>
#include <cstddef>

namespace Cinema::Control::ActorInteractionPolicy
{
    enum class Kind : std::uint8_t { None,Furniture,Door,Activator };
    enum class Phase : std::uint8_t { None,Approach,Pending,Using,Exiting,Sent };
    enum class ActivationReceipt : std::uint8_t { None,Activated,DoorOpened,DoorClosed };
    // R45B3T: passive sampling offsets; no timers retained in native cells.
    [[nodiscard]] constexpr bool CrossWorldProbeSampleDue(
        unsigned stage,std::int64_t elapsedMs) noexcept
    {
        constexpr std::array<std::int64_t,4> at{0,250,1000,3000};
        return stage<at.size()&&elapsedMs>=at[stage];
    }

    // Native Skyrim load doors use XTEL; animated-door open events are not
    // evidence of crossing an XTEL portal. Only an actual actor cell change
    // can confirm the load-door transition. Never teleport the actor here.
    [[nodiscard]] constexpr bool ObservedLoadDoorTransition(bool isLoadDoor,
        std::uint32_t initialCell,std::uint32_t currentCell) noexcept
    {return isLoadDoor&&initialCell!=0U&&currentCell!=0U&&initialCell!=currentCell;}
    // A native load-door cell crossing transfers ownership of the NPC's AI
    // and attached scene to Skyrim. A *terminal* Cinema cleanup must not
    // attempt StopMoving/EndInterruptPackage/EvaluatePackage against that
    // actor's former-cell AIProcess. Release only Cinema's tracking.
    [[nodiscard]] constexpr bool NativeAIRestoreAllowedOnTerminal(bool loadDoorCellCrossed) noexcept
    {return !loadDoorCellCrossed;}
    [[nodiscard]] constexpr const char* DoorResultLabel(bool loadDoor,bool transferred,
        bool opened,bool closed,bool activated) noexcept
    {
        if(loadDoor)return transferred?"LOAD_DOOR_CELL_TRANSITION_OBSERVED":
            activated?"LOAD_DOOR_ACTIVATION_ONLY_TRANSITION_UNCONFIRMED":
            "LOAD_DOOR_UNCONFIRMED";
        if(opened)return "DOOR_OPEN_OBSERVED";
        if(closed)return "DOOR_CLOSE_OBSERVED";
        return activated?"NATIVE_ACTIVATION_OBSERVED":"UNCONFIRMED";
    }
    [[nodiscard]] constexpr bool ExpectedForcedTfcEnd(bool suppressUnexpected,
        bool ownedNativeTfc,bool regularEndArmed) noexcept
    {return suppressUnexpected&&ownedNativeTfc&&!regularEndArmed;}
    // Skyrim.esm 0010DEC2 -> ACTI 000F1BFC "DefaultInvisibleActivator".
    // This base is an engine/quest invisible collision marker, not a normal
    // user-facing activate target. Limit this exclusion to Cinema Behavior,
    // never modify native references or third-party scripted activators.
    [[nodiscard]] constexpr bool NonGameplayActivatorBase(std::uint32_t base) noexcept
    {return base==0x000F1BFCU;}
    [[nodiscard]] constexpr const char* NoActivationEventStatus(bool nativeAccepted) noexcept
    {return nativeAccepted?
        "ACTIVATION SENT / NO NATIVE EVENT OBSERVED":
        "ENGINE REFUSED ACTIVATION / NO NATIVE EVENT OBSERVED";}
    constexpr bool MatchesNativeEvent(std::uintptr_t actor,std::uintptr_t target,
        std::uintptr_t actionRef,std::uintptr_t objectRef) noexcept
    {return actor!=0&&target!=0&&actor==actionRef&&target==objectRef;}
    // Matching TESActivate means native event receipt, never arbitrary Papyrus success.
    constexpr ActivationReceipt ClassifyNativeReceipt(Kind kind,bool activated,bool opened,bool closed) noexcept
    {if(kind==Kind::Door){if(opened)return ActivationReceipt::DoorOpened;if(closed)return ActivationReceipt::DoorClosed;}
     return activated?ActivationReceipt::Activated:ActivationReceipt::None;}
    // Retry the *path request*, not the door activation. A stale/foreign
    // callback, a replaced command or an already-reached door is not eligible.
    constexpr bool MayRetryDoorPath(bool player,bool approachingDoor,bool nativeFailed,
        bool directTarget,bool targetLive,unsigned attempts) noexcept
    {return player&&approachingDoor&&nativeFailed&&directTarget&&targetLive&&attempts==0U;}
    constexpr bool FurnitureConfirmed(bool sameReference,std::uint32_t sitSleep) noexcept
    {return sameReference&&(sitSleep==3U||sitSleep==7U);}
    inline bool InReach(Kind kind,float horizontal,float height) noexcept
    {
        return kind!=Kind::None&&kind!=Kind::Furniture&&std::isfinite(horizontal)&&std::isfinite(height)&&horizontal>=0.0F&&
            horizontal<=128.0F&&std::abs(height)<=96.0F;
    }
    enum class FurnitureOwner : std::uint8_t { PrivatePackage,NativeBaseline,Foreign };
    constexpr FurnitureOwner FurnitureOwnership(bool sameProcess,bool samePackage,bool sameSlot,bool baseline,bool runOnce) noexcept
    {
        if(!sameProcess)return FurnitureOwner::Foreign;
        if(samePackage&&sameSlot)return FurnitureOwner::PrivatePackage;
        return baseline&&!runOnce?FurnitureOwner::NativeBaseline:FurnitureOwner::Foreign;
    }
    // A baseline package can occur during entry. It is a failed Player entry
    // only after all native entry/exit and occupancy signals stay neutral.
    constexpr bool NeutralPlayerEntry(bool baseline,unsigned posture,bool occupied,bool toPos,bool fromPos) noexcept
    {return baseline&&posture==0U&&!occupied&&!toPos&&!fromPos;}
    constexpr bool PlayerEntryEnded(bool neutral,float seconds) noexcept
    {return neutral&&seconds>=1.0F;}
    enum class PendingAction : std::uint8_t { Wait,Confirm,Timeout,Handoff };
    constexpr PendingAction ObservePending(FurnitureOwner owner,bool sameFurniture,unsigned posture,bool timedOut) noexcept
    {
        if(owner==FurnitureOwner::Foreign)return PendingAction::Handoff;
        if(FurnitureConfirmed(sameFurniture,posture))return PendingAction::Confirm;
        return timedOut?PendingAction::Timeout:PendingAction::Wait;
    }
    constexpr bool NeedsFurnitureDriver(bool nativePlayerUpdated,bool tfcOwned,bool furnitureOwned) noexcept
    {return !nativePlayerUpdated&&tfcOwned&&furnitureOwned;}
    // Main may update package execution independently from Player::Update.
    // Supply only that missing step, before the ToPos/FromPos supervisor can
    // inspect completion, and recheck ownership after native package callbacks.
    template<class Live,class Package,class PlayerAI>
    inline bool DriveFurnitureFrame(bool packageObserved,bool packageEligible,
        Live live,Package package,PlayerAI playerAI) noexcept
    {
        if(!live())return false;
        if(!packageObserved&&packageEligible){package();if(!live())return false;}
        playerAI();return true;
    }
    // A native camera End is expected only within one explicitly scoped engine call.
    struct CameraScope final
    {
        std::uint64_t sequence{},token{};bool ended{};
        std::uint64_t Begin(bool eligible) noexcept
        {if(!eligible||token)return 0;ended=false;return token=++sequence;}
        bool ObserveEnd(bool requestedEnd) noexcept
        {if(!token||requestedEnd)return false;ended=true;return true;}
        bool Finish(std::uint64_t value) noexcept
        {if(!value||value!=token)return false;const bool lost=ended;token=0;ended=false;return lost;}
        void Invalidate() noexcept {token=0;ended=false;}
    };
    // Restore only a boolean value last observed after our own native writer.
    struct BooleanWrite final
    {
        bool baseline{},authored{},owned{};
        void Capture(bool value) noexcept {baseline=authored=value;owned=false;}
        void Record(bool value) noexcept {authored=value;owned=value!=baseline;}
        [[nodiscard]] bool MayRestore(bool current) const noexcept {return owned&&current==authored;}
        void Clear() noexcept {owned=false;}
    };
    struct PlayerFurnitureLease final
    {bool active{};BooleanWrite toPosition{},fromPosition{},aiEnabled{};};
    constexpr bool FurnitureReturned(bool sameProcess,bool baselinePackage,bool runOnce,bool sameFurniture,std::uint32_t posture) noexcept
    {return sameProcess&&baselinePackage&&!runOnce&&sameFurniture&&posture>=1U&&posture<=8U;}
    // Approach is the only phase allowed to dispatch. Consuming that permission
    // before calling Skyrim prevents a false/latent return from retrying a door
    // toggle or an OnActivate script on the following frame.
    struct Task final
    {
        Kind kind{Kind::None};Phase phase{Phase::None};
        [[nodiscard]] bool Active() const noexcept {return phase!=Phase::None;}
        [[nodiscard]] bool NativeFurniture() const noexcept
        {return kind==Kind::Furniture&&(phase==Phase::Pending||phase==Phase::Using||phase==Phase::Exiting);}
        void Arm(Kind value) noexcept {kind=value;phase=value==Kind::None?Phase::None:Phase::Approach;}
        bool TakeActivation() noexcept
        {if(phase!=Phase::Approach)return false;phase=Phase::Pending;return true;}
        void Cancel() noexcept {kind=Kind::None;phase=Phase::None;}
    };
}
