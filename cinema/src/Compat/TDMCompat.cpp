#include "Compat/TDMCompat.h"

#include <Windows.h>

namespace Cinema::Compat
{
    namespace
    {
        constexpr wchar_t kTDMModuleName[] = L"TrueDirectionalMovement.dll";
        constexpr char kTDMRequestExport[] = "RequestPluginAPI";
    }

    TDMCompat& TDMCompat::GetSingleton() noexcept
    {
        static TDMCompat instance;
        return instance;
    }

    bool TDMCompat::TDMLoaded() const noexcept
    {
        return ::GetModuleHandleW(kTDMModuleName) != nullptr;
    }

    std::uint32_t TDMCompat::PluginHandle() const noexcept
    {
        return static_cast<std::uint32_t>(SKSE::GetPluginHandle());
    }

    bool TDMCompat::Granted(APIResult result) noexcept
    {
        return result == APIResult::OK || result == APIResult::AlreadyGiven;
    }

    void TDMCompat::RequestInterface() noexcept
    {
        if (requestAttempted_ || interface_) return;
        requestAttempted_ = true;

        const auto module = ::GetModuleHandleW(kTDMModuleName);
        if (!module) {
            spdlog::info("M1_TDM loaded=0 api=NOT_REQUIRED");
            return;
        }

        const auto request = reinterpret_cast<RequestPluginAPIFn>(::GetProcAddress(module, kTDMRequestExport));
        if (!request) {
            spdlog::error("M1_TDM loaded=1 api=UNAVAILABLE reason=REQUEST_EXPORT_MISSING");
            return;
        }

        // Prefer the complete cooperative surface, but retain compatibility with
        // older TDM releases. V1 already contains movement + headtracking leases;
        // V2 adds player-yaw ownership; V5 adds target-lock ownership.
        if (auto* apiV5 = static_cast<IVTDM5*>(request(InterfaceVersion::V5)); apiV5) {
            interfaceV5_ = apiV5;
            interfaceV2_ = apiV5;
            interface_ = apiV5;
            apiVersion_ = 5;
        } else if (auto* apiV2 = static_cast<IVTDM2*>(request(InterfaceVersion::V2)); apiV2) {
            interfaceV2_ = apiV2;
            interface_ = apiV2;
            apiVersion_ = 2;
        } else {
            interface_ = static_cast<IVTDM1*>(request(InterfaceVersion::V1));
            apiVersion_ = interface_ ? 1 : 0;
        }

        spdlog::info(
            "M1_TDM loaded=1 api={} version=V{} capabilities=directional:{} headtracking:{} yaw:{} targetLock:{}",
            interface_ ? "READY" : "UNAVAILABLE",
            static_cast<unsigned>(apiVersion_),
            interface_ ? 1 : 0,
            interface_ ? 1 : 0,
            interfaceV2_ ? 1 : 0,
            interfaceV5_ ? 1 : 0);
    }

    bool TDMCompat::AcquireDirectionalMovementDisable() noexcept
    {
        if (directionalMovementDisableOwned_) return true;
        if (!TDMLoaded()) return true;
        if (!interface_) RequestInterface();
        if (!interface_) {
            spdlog::error("M1_TDM directionalMovement=DENIED reason=API_UNAVAILABLE");
            return false;
        }

        const bool wasDirectional = interface_->GetDirectionalMovementState();
        const auto result = interface_->RequestDisableDirectionalMovement(PluginHandle());
        directionalMovementDisableOwned_ = Granted(result);

        spdlog::info(
            "M1_TDM directionalMovement={} result={} owner={} previousState={} targetLock={}",
            directionalMovementDisableOwned_ ? "SUSPENDED" : "DENIED",
            static_cast<unsigned>(result),
            interface_->GetDisableDirectionalMovementOwner(),
            wasDirectional ? 1 : 0,
            interface_->GetTargetLockState() ? 1 : 0);
        return directionalMovementDisableOwned_;
    }

    void TDMCompat::ReleaseDirectionalMovementDisable() noexcept
    {
        if (!directionalMovementDisableOwned_) return;
        if (!interface_) {
            directionalMovementDisableOwned_ = false;
            return;
        }

        const auto result = interface_->ReleaseDisableDirectionalMovement(PluginHandle());
        spdlog::info(
            "M1_TDM directionalMovement=RESTORED result={} stateNow={}",
            static_cast<unsigned>(result),
            interface_->GetDirectionalMovementState() ? 1 : 0);
        directionalMovementDisableOwned_ = false;
    }

    bool TDMCompat::AcquireTargetLockDisable() noexcept
    {
        if (targetLockDisableOwned_ || targetLockGuardUnavailable_) return true;
        if (!TDMLoaded()) return true;
        if (!interface_) RequestInterface();
        if (!interface_) {
            spdlog::error("M1_TDM targetLock=DENIED reason=API_UNAVAILABLE");
            return false;
        }

        const bool wasLocked = interface_->GetTargetLockState();
        if (!interfaceV5_) {
            // Older TDM APIs cannot reserve target-lock ownership. If a lock is
            // already active, entering Free Movement would knowingly retain a
            // camera writer, so fail closed. With no active lock, the directional
            // lease is still useful and Cinema's exclusive input prevents normal
            // target-lock activation during the session.
            if (wasLocked) {
                spdlog::error(
                    "M1_TDM targetLock=DENIED reason=API_V5_REQUIRED apiVersion={} previousState=1",
                    static_cast<unsigned>(apiVersion_));
                return false;
            }
            targetLockGuardUnavailable_ = true;
            spdlog::warn(
                "M1_TDM targetLock=UNGUARDED reason=LEGACY_API apiVersion={} previousState=0",
                static_cast<unsigned>(apiVersion_));
            return true;
        }

        const auto result = interfaceV5_->RequestDisableTargetLock(PluginHandle());
        targetLockDisableOwned_ = Granted(result);
        spdlog::info(
            "M1_TDM targetLock={} result={} owner={} previousState={} stateNow={}",
            targetLockDisableOwned_ ? "SUSPENDED" : "DENIED",
            static_cast<unsigned>(result),
            interfaceV5_->GetDisableTargetLockOwner(),
            wasLocked ? 1 : 0,
            interface_->GetTargetLockState() ? 1 : 0);
        return targetLockDisableOwned_;
    }

    void TDMCompat::ReleaseTargetLockDisable() noexcept
    {
        targetLockGuardUnavailable_ = false;
        if (!targetLockDisableOwned_) return;
        if (!interfaceV5_) {
            targetLockDisableOwned_ = false;
            return;
        }
        const auto result = interfaceV5_->ReleaseDisableTargetLock(PluginHandle());
        spdlog::info(
            "M1_TDM targetLock=RESTORED result={} stateNow={}",
            static_cast<unsigned>(result),
            interface_ && interface_->GetTargetLockState() ? 1 : 0);
        targetLockDisableOwned_ = false;
    }

    bool TDMCompat::AcquireFreeMovementIsolation() noexcept
    {
        if (!TDMLoaded()) return true;
        if (!AcquireTargetLockDisable()) return false;
        if (!AcquireDirectionalMovementDisable()) {
            ReleaseTargetLockDisable();
            return false;
        }
        spdlog::info(
            "M1_TDM freeMovementIsolation=ACQUIRED directional={} targetLock={} targetLockLegacyGuard={}",
            directionalMovementDisableOwned_ ? 1 : 0,
            targetLockDisableOwned_ ? 1 : 0,
            targetLockGuardUnavailable_ ? 1 : 0);
        return true;
    }

    void TDMCompat::ReleaseFreeMovementIsolation() noexcept
    {
        ReleaseDirectionalMovementDisable();
        ReleaseTargetLockDisable();
        spdlog::info("M1_TDM freeMovementIsolation=RELEASED");
    }

    bool TDMCompat::FreeMovementIsolationOwned() const noexcept
    {
        if (!TDMLoaded()) return true;
        return directionalMovementDisableOwned_ && (targetLockDisableOwned_ || targetLockGuardUnavailable_);
    }

    bool TDMCompat::AcquireHeadtrackingDisable() noexcept
    {
        if (headtrackingDisableOwned_) return true;
        if (!TDMLoaded()) return true;
        if (!interface_) RequestInterface();
        if (!interface_) {
            spdlog::error("M1_TDM headtracking=DENIED reason=API_UNAVAILABLE");
            return false;
        }

        const auto result = interface_->RequestDisableHeadtracking(PluginHandle());
        headtrackingDisableOwned_ = Granted(result);
        spdlog::info(
            "M1_TDM headtracking={} result={} owner={}",
            headtrackingDisableOwned_ ? "SUSPENDED" : "DENIED",
            static_cast<unsigned>(result),
            interface_->GetDisableHeadtrackingOwner());
        return headtrackingDisableOwned_;
    }

    void TDMCompat::ReleaseHeadtrackingDisable() noexcept
    {
        if (!headtrackingDisableOwned_) return;
        if (!interface_) {
            headtrackingDisableOwned_ = false;
            return;
        }
        const auto result = interface_->ReleaseDisableHeadtracking(PluginHandle());
        spdlog::info("M1_TDM headtracking=RESTORED result={}", static_cast<unsigned>(result));
        headtrackingDisableOwned_ = false;
    }

    bool TDMCompat::AcquirePlayerYawControl(float rotationSpeedMultiplier) noexcept
    {
        if (playerYawControlOwned_) return true;
        if (!TDMLoaded()) return true;
        if (!interface_) RequestInterface();
        if (!interfaceV2_) {
            spdlog::error(
                "M1_TDM playerYaw=DENIED reason=API_V2_REQUIRED apiVersion={}",
                static_cast<unsigned>(apiVersion_));
            return false;
        }

        const auto result = interfaceV2_->RequestYawControl(PluginHandle(), rotationSpeedMultiplier);
        playerYawControlOwned_ = Granted(result);
        spdlog::info(
            "M1_TDM playerYaw={} result={} speedMult={:.3f}",
            playerYawControlOwned_ ? "ACQUIRED" : "DENIED",
            static_cast<unsigned>(result),
            rotationSpeedMultiplier);
        return playerYawControlOwned_;
    }

    bool TDMCompat::SetPlayerYaw(float desiredYaw) noexcept
    {
        if (!TDMLoaded()) return true;
        if (!playerYawControlOwned_ || !interfaceV2_) return false;
        const auto result = interfaceV2_->SetPlayerYaw(PluginHandle(), desiredYaw);
        return result == APIResult::OK;
    }

    void TDMCompat::ReleasePlayerYawControl() noexcept
    {
        if (!playerYawControlOwned_) return;
        if (!interfaceV2_) {
            playerYawControlOwned_ = false;
            return;
        }
        const auto result = interfaceV2_->ReleaseYawControl(PluginHandle());
        spdlog::info("M1_TDM playerYaw=RESTORED result={}", static_cast<unsigned>(result));
        playerYawControlOwned_ = false;
    }

    void TDMCompat::ReleaseAllCinemaAuthority() noexcept
    {
        // Release actor-facing/head writers before movement so normal TDM can
        // resume from a clean state after Cinema terminal cleanup.
        ReleasePlayerYawControl();
        ReleaseHeadtrackingDisable();
        ReleaseFreeMovementIsolation();
    }
}
