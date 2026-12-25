#pragma once

#include "Control/GeneralWorldEditorPolicy.h"

#include <array>
#include <cmath>
#include <cstdint>

namespace Cinema::Control::ActorPlacementPolicy
{
    // A target at the gesture origin is valid: a previous drag sample may
    // have already changed the live actor. Compare target to live state later.
    template <class Point>
    inline bool SolveUniformScaleGesture(const Point& origin, const Point& pivot,
        float startScale, float cursorX, float cursorY,
        float& scale, std::uint16_t& rawScale, Point& position) noexcept
    {
        if (!std::isfinite(startScale) || startScale <= 0 ||
            !std::isfinite(cursorX) || !std::isfinite(cursorY)) return false;
        const float delta = (cursorX - cursorY) * 2.5F;
        const float requested = startScale * (1.0F + delta);
        if (!std::isfinite(delta) || !std::isfinite(requested)) return false;
        // Preserve an exact return to the native baseline, including a legacy
        // actor smaller than the authoring limit, without a click-time jump.
        const float candidate = delta == 0 ? startScale : std::clamp(requested, 0.05F, 10.0F);
        if (candidate < 0.01F || candidate > 10.0F) return false;
        const auto percent = static_cast<std::uint16_t>(std::lround(candidate * 100.0F));
        const float effective = static_cast<float>(percent) / 100.0F;
        Point moved{};
        if (!GeneralWorldEditorPolicy::ScaleOriginAroundPivot(origin, pivot,
                startScale, effective, moved)) return false;
        scale = effective; rawScale = percent; position = moved;
        return true;
    }

    // Native SE SetDontMove uses actor life state 9, rather than a bool flag.
    // Acquire only a normal live actor; restore only our still-owned state.
    inline constexpr std::uint32_t kNormalLife = 0;
    inline constexpr std::uint32_t kDontMoveLife = 9;

    enum class ScaleRestore : std::uint8_t { Unchanged, Restored, Unavailable, ForeignScale, ReadbackFailed };
    struct OwnedScale final
    {
        std::uint16_t baseline{100}, expected{100};
        bool owned{};
        void ObserveWrite(std::uint16_t requested, std::uint16_t live) noexcept
        {
            if (live == requested) { expected = live; owned = live != baseline; }
        }
        template <class ReadScale, class WriteScale>
        ScaleRestore Restore(bool actorAvailable, bool sceneOwned, ReadScale readScale, WriteScale writeScale) noexcept
        {
            if (!owned) return ScaleRestore::Unchanged;
            if (!actorAvailable || sceneOwned) return ScaleRestore::Unavailable;
            if (readScale() != expected) { owned = false; return ScaleRestore::ForeignScale; }
            // Scalar ownership survives a retired position/furniture lease.
            // Never send a position/yaw/furniture writer during this recovery.
            writeScale(baseline);
            if (readScale() != baseline) return ScaleRestore::ReadbackFailed;
            expected = baseline; owned = false;
            return ScaleRestore::Restored;
        }
    };

    // Pinned ActorState.h: stable poses are Normal=0, Sitting=3, Sleeping=7.
    // Enter/leave animations and mounted actors keep their existing owners.
    inline constexpr std::uint32_t kSitting = 3, kSleeping = 7;
    inline constexpr bool StableSitSleep(std::uint32_t state) noexcept
    {
        return state == 0 || state == kSitting || state == kSleeping;
    }
    struct FurnitureBinding final
    {
        std::uint32_t sitSleep{}, handle{};
        bool Matches(const FurnitureBinding& live) const noexcept
        {
            return StableSitSleep(sitSleep) && sitSleep == live.sitSleep && handle == live.handle;
        }
    };

    struct PathStamp final
    {
        std::uintptr_t identity{};
        std::array<float, 3> goal{}, euler{};
        float speed{}, rotationSpeed{};
        bool Matches(const PathStamp& other) const noexcept
        {
            if (!identity || identity != other.identity) return false;
            for (unsigned i = 0; i < 3; ++i)
                if (!std::isfinite(goal[i]) || !std::isfinite(euler[i]) ||
                    !std::isfinite(other.goal[i]) || !std::isfinite(other.euler[i]) ||
                    std::abs(goal[i] - other.goal[i]) > 0.001F ||
                    std::abs(euler[i] - other.euler[i]) > 0.00001F) return false;
            return std::isfinite(speed) && std::isfinite(rotationSpeed) &&
                speed == other.speed && rotationSpeed == other.rotationSpeed;
        }
    };

    enum class WriteBlock : std::uint8_t { None, Unavailable, SceneOwner, ForeignTransform, ForeignHold };
    struct WriteAuthority final
    {
        bool identityLive{}, representationLive{}, cellMatches{}, sceneOwned{};
        bool transformMatches{}, holdMatches{};
        WriteBlock Block() const noexcept
        {
            if (!identityLive || !representationLive || !cellMatches) return WriteBlock::Unavailable;
            if (sceneOwned) return WriteBlock::SceneOwner;
            if (!transformMatches) return WriteBlock::ForeignTransform;
            if (!holdMatches) return WriteBlock::ForeignHold;
            return WriteBlock::None;
        }
    };
    inline bool CanAcquireHold(std::uint32_t life, bool pathPresent) noexcept
    {
        return life == kNormalLife && !pathPresent;
    }
    // A retired transform cannot be restored or reused by a background tick.
    // A new explicit movement command may capture a fresh baseline after AI
    // handback, provided the actor has no scene, path or movement-hold owner.
    inline bool CanRecaptureForBehavior(bool explicitCommand, bool retired,
        bool identityLive, bool eligible, bool sceneOwned, bool holdOwned,
        std::uint32_t life, bool pathPresent) noexcept
    {
        return explicitCommand && retired && identityLive && eligible &&
            !sceneOwned && !holdOwned && CanAcquireHold(life, pathPresent);
    }
    inline bool CanReleaseHold(std::uint32_t life, const PathStamp& owned,
        const PathStamp& live, bool sceneOwned) noexcept
    {
        return !sceneOwned && life == kDontMoveLife &&
            (!live.identity || owned.Matches(live));
    }

    // SE 1.5.97 Actor::SetRotationZ (ID 36248) rejects life state 9.
    // Open the native yaw writer only inside our synchronous main-thread hold;
    // no Tick/AI/graph update runs in this window. Never unlock a borrowed hold.
    template <class ReadLife, class OwnsPath, class SetHold, class WriteYaw>
    inline bool WriteYawInsideOwnedHold(bool holdOwned, ReadLife readLife,
        OwnsPath ownsPath, SetHold setHold, WriteYaw writeYaw) noexcept
    {
        if (!holdOwned || readLife() != kDontMoveLife || !ownsPath()) return false;
        setHold(false);
        if (readLife() != kNormalLife || !ownsPath()) return false;
        writeYaw();
        // A native callback may transfer authority. Do not replace its state.
        if (readLife() != kNormalLife || !ownsPath()) return false;
        setHold(true);
        return readLife() == kDontMoveLife && ownsPath();
    }

    enum class AccessBlock : std::uint8_t
    {
        None, NoActor, Deleted, Disabled, Missing3D, Ragdoll, Mounted,
        Furniture, SceneOwner, RetiredLease, LifeState, ForeignPath, LostHold, FurnitureChanged
    };
    struct EditAccess final
    {
        bool actorPresent{}, deleted{}, disabled{}, loaded{}, ragdoll{}, mounted{}, sceneOwned{};
        bool retired{}, holdOwned{}, pathPresent{}, pathMatches{};
        bool furnitureMatches{true};
        std::uint32_t furnitureHandle{};
        std::uint32_t life{99}, sitSleep{99};
        bool Eligible() const noexcept
        {
            return actorPresent && !deleted && !disabled && loaded && !ragdoll && !mounted && StableSitSleep(sitSleep);
        }
        AccessBlock Block() const noexcept
        {
            if (!actorPresent) return AccessBlock::NoActor;
            if (deleted) return AccessBlock::Deleted;
            if (disabled) return AccessBlock::Disabled;
            if (!loaded) return AccessBlock::Missing3D;
            if (ragdoll) return AccessBlock::Ragdoll;
            if (mounted) return AccessBlock::Mounted;
            if (!StableSitSleep(sitSleep)) return AccessBlock::Furniture;
            if (sceneOwned) return AccessBlock::SceneOwner;
            if (retired) return AccessBlock::RetiredLease;
            if (!furnitureMatches) return AccessBlock::FurnitureChanged;
            if (holdOwned) {
                if (life != kDontMoveLife) return AccessBlock::LostHold;
                if (pathPresent && !pathMatches) return AccessBlock::ForeignPath;
            } else {
                if (life != kNormalLife) return AccessBlock::LifeState;
                if (pathPresent) return AccessBlock::ForeignPath;
            }
            return AccessBlock::None;
        }
    };

    inline const char* AccessReason(AccessBlock block) noexcept
    {
        switch (block) {
        case AccessBlock::None: return "READY";
        case AccessBlock::NoActor: return "NO_ACTOR";
        case AccessBlock::Deleted: return "DELETED";
        case AccessBlock::Disabled: return "DISABLED";
        case AccessBlock::Missing3D: return "MISSING_3D";
        case AccessBlock::Ragdoll: return "RAGDOLL";
        case AccessBlock::Mounted: return "MOUNTED";
        case AccessBlock::Furniture: return "SIT_SLEEP_TRANSITION";
        case AccessBlock::FurnitureChanged: return "FURNITURE_BINDING_CHANGED";
        case AccessBlock::SceneOwner: return "SCENE_OR_PAIR_OWNER";
        case AccessBlock::RetiredLease: return "RETIRED_LEASE";
        case AccessBlock::LifeState: return "BORROWED_OR_SPECIAL_LIFE_STATE";
        case AccessBlock::ForeignPath: return "FOREIGN_TRANSLATION_PATH";
        case AccessBlock::LostHold: return "OWNED_HOLD_CHANGED";
        }
        return "UNKNOWN";
    }
    inline const char* AccessStatus(AccessBlock block) noexcept
    {
        switch (block) {
        case AccessBlock::None: return "ACTOR SELECTED";
        case AccessBlock::NoActor: return "SELECT AN ACTOR";
        case AccessBlock::Deleted: return "ACTOR REMOVED";
        case AccessBlock::Disabled: return "ACTOR DISABLED";
        case AccessBlock::Missing3D: return "ACTOR 3D NOT READY";
        case AccessBlock::Ragdoll: return "ACTOR IN RAGDOLL";
        case AccessBlock::Mounted: return "ACTOR ON MOUNT";
        case AccessBlock::Furniture: return "ACTOR ENTERING/LEAVING FURNITURE";
        case AccessBlock::FurnitureChanged: return "ACTOR FURNITURE CHANGED - EDIT STOPPED";
        case AccessBlock::SceneOwner: return "ACTOR CONTROLLED BY SCENE";
        case AccessBlock::RetiredLease: return "ACTOR CHANGED - EDIT STOPPED";
        case AccessBlock::LifeState: return "ACTOR ALREADY HELD OR NOT READY";
        case AccessBlock::ForeignPath: return "ACTOR HAS ANOTHER TRANSLATION OWNER";
        case AccessBlock::LostHold: return "ACTOR MOVEMENT HOLD CHANGED";
        }
        return "ACTOR NOT READY";
    }
}
