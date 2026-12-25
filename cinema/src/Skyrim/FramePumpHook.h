#pragma once

#include <cstdint>
#include <cmath>

namespace Cinema::Skyrim::CameraReturnPolicy
{
    // A first/third-person camera farther than the native gameplay envelope
    // is suspect after an interaction-owned TFC session. Never infer reach
    // from a NaN or uninitialized camera translation.
    [[nodiscard]] inline bool SevereDrift(float px,float py,float pz,float cx,float cy,float cz) noexcept
    {
        return std::isfinite(px)&&std::isfinite(py)&&std::isfinite(pz)&&
            std::isfinite(cx)&&std::isfinite(cy)&&std::isfinite(cz)&&
            (((px-cx)*(px-cx)+(py-cy)*(py-cy))>1536.0F*1536.0F||
             std::abs(pz-cz)>512.0F);
    }
    // Interior floors can be only a small offset above feet. A camera 72
    // game units below the Player's feet is a confirmed invalid 3P envelope
    // even if the previous broad 768-unit drift guard said "healthy".
    [[nodiscard]] inline bool BelowPlayerFloor(float playerZ,float cameraZ) noexcept
    {return std::isfinite(playerZ)&&std::isfinite(cameraZ)&&cameraZ<playerZ-72.0F;}
    [[nodiscard]] constexpr bool ShouldAwaitNative(bool closing,bool freeCamera) noexcept
    {return closing||freeCamera;}
    [[nodiscard]] constexpr bool MayRetryNativeFree(bool sessionIdle,bool nativeTfc,
        bool playerReady,bool seated,bool externalActive,bool smoothCameraOwned,
        unsigned previousAttempts) noexcept
    {return sessionIdle&&nativeTfc&&playerReady&&!seated&&!externalActive&&
        !smoothCameraOwned&&previousAttempts<2U;}
    [[nodiscard]] constexpr bool MayInspect(bool sessionIdle,bool nativeTfc,bool playerReady,
        bool sitting,bool cameraLeaseOwned) noexcept
    {return sessionIdle&&!nativeTfc&&playerReady&&!sitting&&!cameraLeaseOwned;}
    [[nodiscard]] constexpr bool NativeReturnState(unsigned id) noexcept
    {return id==0U||id==5U||id==6U||id==9U;}
    [[nodiscard]] constexpr bool IsPreferred(unsigned id,bool firstPerson) noexcept
    {return id==(firstPerson?0U:9U);}
}

namespace Cinema::Skyrim
{
    class FramePumpHook final
    {
    public:
        [[nodiscard]] static bool Install() noexcept;
        [[nodiscard]] static bool IsInstalled() noexcept;
        // R45P5ZB observes native PlayerCharacter::Update cadence so Cinema-owned
        // TFC can synthesize one missing external-hook heartbeat without entering
        // Skyrim's native PlayerCharacter::Update body.
        [[nodiscard]] static bool InstallPlayerUpdateObserver() noexcept;
        [[nodiscard]] static bool IsPlayerPackageUpdateObserverInstalled() noexcept;

        // R45P5ZQ: chain the complete live Main/FSMP wrapper before finalizing
        // reference-owned breast worlds. Current Animation and rigid bodies are
        // untouched; the late path never re-runs controllers or the pose solver.
        [[nodiscard]] static bool InstallPostFrameSync() noexcept;
        [[nodiscard]] static bool IsPostFrameSyncInstalled() noexcept;
        // R45B3K: arming precedes the native End request. Observations are
        // still deferred until the physical TFC host has yielded to vanilla.
        // R45B3J: one bounded gameplay-camera handback after a *completed*
        // standalone native furniture, door or activator interaction.
        static void ArmNativeCameraExit(bool restoreFirstPerson) noexcept;
        static void CancelNativeCameraExit() noexcept;
        static void TickDeferredNativeCameraExit() noexcept;
    };
}
