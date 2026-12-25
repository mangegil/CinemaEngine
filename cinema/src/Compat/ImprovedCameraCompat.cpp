#include "Compat/ImprovedCameraCompat.h"

#include <Windows.h>

#include <spdlog/spdlog.h>

namespace Cinema::Compat
{
    ImprovedCameraCompat& ImprovedCameraCompat::GetSingleton() noexcept
    {
        static ImprovedCameraCompat compat;
        return compat;
    }

    const char* ImprovedCameraCompat::ModuleName() const noexcept
    {
        switch (moduleKind_.load(std::memory_order_acquire)) {
        case 1: return "ImprovedCameraSE.dll";
        case 2: return "ImprovedCameraSE-NG.dll";
        default: return "";
        }
    }

    void ImprovedCameraCompat::Probe() noexcept
    {
        Refresh();
        if (!loggedPresence_) {
            loggedPresence_ = true;
            if (Detected()) {
                spdlog::info(
                    "M1_COMPAT improvedCamera=DETECTED module='{}' policy=CAMERA_FIRST_TFC noBinaryPatch=1 publicYieldApi=0",
                    ModuleName());
            } else {
                spdlog::info("M1_COMPAT improvedCamera=ABSENT policy=CAMERA_FIRST_TFC_GENERIC");
            }
        }
    }

    void ImprovedCameraCompat::Refresh() noexcept
    {
        int kind = 0;
        if (::GetModuleHandleW(L"ImprovedCameraSE.dll")) {
            kind = 1;
        } else if (::GetModuleHandleW(L"ImprovedCameraSE-NG.dll")) {
            // Defensive alternate filename. The upstream VS project currently
            // builds ImprovedCameraSE.dll, but do not make the compat probe
            // depend on one packaging convention.
            kind = 2;
        }

        const auto previous = moduleKind_.exchange(kind, std::memory_order_acq_rel);
        detected_.store(kind != 0, std::memory_order_release);
        if (loggedPresence_ && previous != kind) {
            spdlog::info(
                "M1_COMPAT improvedCamera={} module='{}' policy=CAMERA_FIRST_TFC",
                kind != 0 ? "DETECTED" : "ABSENT",
                kind != 0 ? ModuleName() : "");
        }
    }
}
