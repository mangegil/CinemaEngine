#pragma once

#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

#include <cstdint>

namespace Cinema::Compat
{
    class TDMCompat final
    {
    public:
        static TDMCompat& GetSingleton() noexcept;

        // Free Movement authority: Cinema's camera must remain independent from
        // TDM movement/target-lock writers for the complete ThirdPerson host lease.
        [[nodiscard]] bool AcquireFreeMovementIsolation() noexcept;
        void ReleaseFreeMovementIsolation() noexcept;
        [[nodiscard]] bool FreeMovementIsolationOwned() const noexcept;

        [[nodiscard]] bool AcquireDirectionalMovementDisable() noexcept;
        void ReleaseDirectionalMovementDisable() noexcept;
        [[nodiscard]] bool DirectionalMovementDisableOwned() const noexcept { return directionalMovementDisableOwned_; }

        // BF27 foundation: Actor Control may claim these independently. They are
        // intentionally not acquired just because Cinema is open.
        [[nodiscard]] bool AcquireHeadtrackingDisable() noexcept;
        void ReleaseHeadtrackingDisable() noexcept;
        [[nodiscard]] bool HeadtrackingDisableOwned() const noexcept { return headtrackingDisableOwned_; }

        [[nodiscard]] bool AcquirePlayerYawControl(float rotationSpeedMultiplier = 0.0F) noexcept;
        [[nodiscard]] bool SetPlayerYaw(float desiredYaw) noexcept;
        void ReleasePlayerYawControl() noexcept;
        [[nodiscard]] bool PlayerYawControlOwned() const noexcept { return playerYawControlOwned_; }

        [[nodiscard]] bool AcquireTargetLockDisable() noexcept;
        void ReleaseTargetLockDisable() noexcept;
        [[nodiscard]] bool TargetLockDisableOwned() const noexcept { return targetLockDisableOwned_; }

        void ReleaseAllCinemaAuthority() noexcept;

        [[nodiscard]] bool TDMLoaded() const noexcept;
        [[nodiscard]] bool ApiReady() const noexcept { return interface_ != nullptr; }
        [[nodiscard]] std::uint8_t ApiVersion() const noexcept { return apiVersion_; }

    private:
        enum class InterfaceVersion : std::uint8_t { V1 = 0, V2, V3, V4, V5 };
        enum class APIResult : std::uint8_t { OK, NotOwner, MustKeep, AlreadyGiven, AlreadyTaken, BadThread };
        enum class DirectionalMovementMode : std::uint8_t { Disabled, VanillaStyle, Directional, TargetLock };

        class IVTDM1
        {
        public:
            virtual unsigned long GetTDMThreadId() const noexcept = 0;
            virtual bool GetDirectionalMovementState() const noexcept = 0;
            virtual bool GetTargetLockState() const noexcept = 0;
            virtual RE::ActorHandle GetCurrentTarget() const noexcept = 0;
            virtual APIResult RequestDisableDirectionalMovement(std::uint32_t) noexcept = 0;
            virtual APIResult RequestDisableHeadtracking(std::uint32_t) noexcept = 0;
            virtual std::uint32_t GetDisableDirectionalMovementOwner() const noexcept = 0;
            virtual std::uint32_t GetDisableHeadtrackingOwner() const noexcept = 0;
            virtual APIResult ReleaseDisableDirectionalMovement(std::uint32_t) noexcept = 0;
            virtual APIResult ReleaseDisableHeadtracking(std::uint32_t) noexcept = 0;
        };

        class IVTDM2 : public IVTDM1
        {
        public:
            virtual APIResult RequestYawControl(std::uint32_t, float) noexcept = 0;
            virtual APIResult SetPlayerYaw(std::uint32_t, float) noexcept = 0;
            virtual APIResult ReleaseYawControl(std::uint32_t) noexcept = 0;
        };

        class IVTDM3 : public IVTDM2
        {
        public:
            virtual DirectionalMovementMode GetDirectionalMovementMode() const noexcept = 0;
            virtual RE::NiPoint2 GetActualMovementInput() const noexcept = 0;
        };

        class IVTDM4 : public IVTDM3
        {
        public:
            virtual bool IsTargetLockBehindTarget() const noexcept = 0;
        };

        class IVTDM5 : public IVTDM4
        {
        public:
            virtual APIResult RequestDisableTargetLock(std::uint32_t) noexcept = 0;
            virtual APIResult ReleaseDisableTargetLock(std::uint32_t) noexcept = 0;
            virtual std::uint32_t GetDisableTargetLockOwner() const noexcept = 0;
        };

        using RequestPluginAPIFn = void* (*)(InterfaceVersion);

        void RequestInterface() noexcept;
        [[nodiscard]] std::uint32_t PluginHandle() const noexcept;
        [[nodiscard]] static bool Granted(APIResult result) noexcept;

        IVTDM1* interface_{};
        IVTDM2* interfaceV2_{};
        IVTDM5* interfaceV5_{};
        bool requestAttempted_{};
        std::uint8_t apiVersion_{};
        bool directionalMovementDisableOwned_{};
        bool headtrackingDisableOwned_{};
        bool playerYawControlOwned_{};
        bool targetLockDisableOwned_{};
        bool targetLockGuardUnavailable_{};
    };
}
