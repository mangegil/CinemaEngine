#include "Compat/FreeFlyCamAdapter.h"

#include "SKSE/SKSE.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace Cinema::Compat
{
    namespace
    {
        constexpr std::uint32_t kTimestamp = 0x6386E165;
        constexpr std::uint32_t kImageSize = 0x00073000;
        constexpr std::uintptr_t kNativeBeginSlot = 0x00067338;
        constexpr std::uintptr_t kNativeEndSlot = 0x00067340;
        constexpr std::uintptr_t kNativeRotationSlot = 0x00067348;
        constexpr std::uintptr_t kUpdateHelperCall = 0x000294C9;
        constexpr std::uintptr_t kUpdateHelper = 0x00025DD0;
        constexpr std::uintptr_t kInputOwnership = 0x000021E0;
        constexpr std::uintptr_t kInputState = 0x00067180;
        constexpr std::uintptr_t kXInputProbeLoad = 0x00002CEC;
        constexpr std::uintptr_t kXInputGetStateSlot = 0x0006B788;

        SKSE::Trampoline& CompatTrampoline()
        {
            static SKSE::Trampoline trampoline{ "Cinema FreeFlyCam Compat" };
            return trampoline;
        }
    }

    FreeFlyCamAdapter& FreeFlyCamAdapter::GetSingleton() noexcept
    {
        static FreeFlyCamAdapter adapter;
        return adapter;
    }

    bool FreeFlyCamAdapter::Executable(const void* ptr) noexcept
    {
        if (!ptr) return false;
        MEMORY_BASIC_INFORMATION info{};
        if (::VirtualQuery(ptr, &info, sizeof(info)) != sizeof(info) || info.State != MEM_COMMIT) return false;
        if ((info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
        const DWORD p = info.Protect & 0xFFU;
        return p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
    }

    bool FreeFlyCamAdapter::InsideModule(const void* ptr, HMODULE module) noexcept
    {
        if (!ptr || !module) return false;
        const auto base = reinterpret_cast<std::uintptr_t>(module);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<std::uintptr_t>(dos->e_lfanew));
        if (!nt || nt->Signature != IMAGE_NT_SIGNATURE) return false;
        const auto value = reinterpret_cast<std::uintptr_t>(ptr);
        return value >= base && value < base + nt->OptionalHeader.SizeOfImage;
    }

    void* FreeFlyCamAdapter::AllocateNear(std::uintptr_t source, std::size_t size) noexcept
    {
        SYSTEM_INFO info{};
        ::GetSystemInfo(&info);
        const auto granularity = static_cast<std::uintptr_t>(info.dwAllocationGranularity);
        if (!source || !size || !granularity) return nullptr;
        constexpr std::uintptr_t range = 0x40000000ULL; // comfortably inside rel32
        const auto low = source > range ? source - range : granularity;
        const auto high = source < std::numeric_limits<std::uintptr_t>::max() - range ? source + range : source;
        const auto alignDown = [granularity](std::uintptr_t v) { return v - (v % granularity); };
        for (std::uintptr_t delta = 0; delta < range; delta += granularity) {
            const std::uintptr_t candidates[2]{
                source >= delta ? alignDown(source - delta) : 0,
                source <= std::numeric_limits<std::uintptr_t>::max() - delta ? alignDown(source + delta) : 0
            };
            for (auto candidate : candidates) {
                if (candidate < low || candidate > high || !candidate) continue;
                if (void* memory = ::VirtualAlloc(reinterpret_cast<void*>(candidate), size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) {
                    return memory;
                }
            }
        }
        return nullptr;
    }

    bool FreeFlyCamAdapter::DetectExactProfile() noexcept
    {
        if (!base_) return false;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base_);
        if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base_ + static_cast<std::uintptr_t>(dos->e_lfanew));
        if (!nt || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.TimeDateStamp != kTimestamp || nt->OptionalHeader.SizeOfImage != kImageSize) {
            return false;
        }

        nativeBegin_ = *reinterpret_cast<LifecycleFn*>(base_ + kNativeBeginSlot);
        nativeEnd_ = *reinterpret_cast<LifecycleFn*>(base_ + kNativeEndSlot);
        nativeRotation_ = *reinterpret_cast<RotationFn*>(base_ + kNativeRotationSlot);
        const auto skyrim = ::GetModuleHandleW(nullptr);
        const auto nativeBeginPtr = reinterpret_cast<const void*>(nativeBegin_);
        const auto nativeEndPtr = reinterpret_cast<const void*>(nativeEnd_);
        const auto nativeRotationPtr = reinterpret_cast<const void*>(nativeRotation_);
        if (!Executable(nativeBeginPtr) || !Executable(nativeEndPtr) || !Executable(nativeRotationPtr) ||
            InsideModule(nativeBeginPtr, module_) || InsideModule(nativeEndPtr, module_) || InsideModule(nativeRotationPtr, module_) ||
            !InsideModule(nativeBeginPtr, skyrim) || !InsideModule(nativeEndPtr, skyrim) || !InsideModule(nativeRotationPtr, skyrim)) return false;

        const auto callSite = base_ + kUpdateHelperCall;
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(callSite);
        if (!Executable(bytes) || bytes[0] != 0xE8) return false;
        std::int32_t rel{};
        std::memcpy(&rel, bytes + 1, sizeof(rel));
        const auto target = callSite + 5 + static_cast<std::intptr_t>(rel);
        if (target != base_ + kUpdateHelper || !Executable(reinterpret_cast<const void*>(target)) || !InsideModule(reinterpret_cast<const void*>(target), module_)) return false;

        const auto inputAddress = base_ + kInputOwnership;
        static constexpr std::array<std::uint8_t, 10> signature{ 0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20 };
        if (!Executable(reinterpret_cast<const void*>(inputAddress)) || !InsideModule(reinterpret_cast<const void*>(inputAddress), module_) ||
            !InsideModule(reinterpret_cast<const void*>(base_ + kInputState), module_) ||
            std::memcmp(reinterpret_cast<const void*>(inputAddress), signature.data(), signature.size()) != 0) return false;
        inputOwnership_ = reinterpret_cast<InputOwnershipFn>(inputAddress);
        inputState_ = reinterpret_cast<void*>(base_ + kInputState);

        static constexpr std::array<std::uint8_t, 12> xinputProbeSignature{
            0x48, 0x8B, 0x05, 0x95, 0x8A, 0x06, 0x00,
            0xC6, 0x05, 0xB9, 0x89, 0x06
        };
        const auto* xinputProbe = reinterpret_cast<const std::uint8_t*>(base_ + kXInputProbeLoad);
        auto** xinputSlot = reinterpret_cast<void**>(base_ + kXInputGetStateSlot);
        if (!Executable(xinputProbe) ||
            std::memcmp(xinputProbe, xinputProbeSignature.data(), xinputProbeSignature.size()) != 0 ||
            !InsideModule(xinputSlot, module_)) return false;
        MEMORY_BASIC_INFORMATION xinputMemory{};
        if (::VirtualQuery(xinputSlot, &xinputMemory, sizeof(xinputMemory)) != sizeof(xinputMemory) || xinputMemory.State != MEM_COMMIT) return false;
        const DWORD xinputProtection = xinputMemory.Protect & 0xFFU;
        const bool xinputWritable = xinputProtection == PAGE_READWRITE ||
            xinputProtection == PAGE_WRITECOPY ||
            xinputProtection == PAGE_EXECUTE_READWRITE ||
            xinputProtection == PAGE_EXECUTE_WRITECOPY;
        if (!xinputWritable) return false;
        return true;
    }

    void FreeFlyCamAdapter::UpdateHelperGateThunk()
    {
        auto& self = GetSingleton();
        const bool parked = self.CinemaLifecycleOwned() || self.ExternalInputPaused();
        if (!parked && self.originalUpdateHelper_) self.originalUpdateHelper_();
    }

    bool FreeFlyCamAdapter::InstallHelperGate() noexcept
    {
        const auto callSite = base_ + kUpdateHelperCall;
        auto& trampoline = CompatTrampoline();
        if (trampoline.empty()) {
            auto* relay = AllocateNear(callSite, 32);
            if (!relay) return false;
            trampoline.set_trampoline(relay, 32, [](void* memory, std::size_t) { ::VirtualFree(memory, 0, MEM_RELEASE); });
        }
        const auto original = trampoline.write_call<5>(callSite, reinterpret_cast<std::uintptr_t>(&FreeFlyCamAdapter::UpdateHelperGateThunk));
        if (original != base_ + kUpdateHelper) return false;
        originalUpdateHelper_ = reinterpret_cast<UpdateHelperFn>(original);
        return true;
    }

    void FreeFlyCamAdapter::Probe() noexcept
    {
        if (probed_) return;
        probed_ = true;
        module_ = ::GetModuleHandleW(L"FreeFlyCam.dll");
        if (!module_) {
            spdlog::info("M1_FREEFLY profile=ABSENT handoff=DISABLED");
            return;
        }
        base_ = reinterpret_cast<std::uintptr_t>(module_);
        profileMatched_ = DetectExactProfile();
        if (profileMatched_) helperGateInstalled_ = InstallHelperGate();
        if (!profileMatched_ || !helperGateInstalled_) {
            nativeBegin_ = nullptr;
            nativeEnd_ = nullptr;
            nativeRotation_ = nullptr;
            inputOwnership_ = nullptr;
            inputState_ = nullptr;
            spdlog::warn("M1_FREEFLY profile=MISMATCH_OR_UNCHAINABLE expected=13.2.5 failClosed=1");
            return;
        }
        spdlog::info("M1_FREEFLY profile=MATCH expected=13.2.5 helperGate=CHAINED nativeInputGate=VALIDATED xinputEntryGuard=VALIDATED diskMutation=0");
    }

    bool FreeFlyCamAdapter::BeginExternalEntryXInputGuard() noexcept
    {
        std::lock_guard locker(xInputGuardLock_);
        if (!Available() || !base_ || xInputEntryGuardActive_) return false;

        auto* devices = RE::BSInputDeviceManager::GetSingleton();
        if (!devices || devices->IsGamepadEnabled()) return false;

        static constexpr std::array<std::uint8_t, 12> signature{
            0x48, 0x8B, 0x05, 0x95, 0x8A, 0x06, 0x00,
            0xC6, 0x05, 0xB9, 0x89, 0x06
        };
        const auto* probe = reinterpret_cast<const std::uint8_t*>(base_ + kXInputProbeLoad);
        if (!Executable(probe) || std::memcmp(probe, signature.data(), signature.size()) != 0) {
            spdlog::error("M1_FREEFLY xinputGuard=REJECT probeMismatch=1 rva=0x{:X}", kXInputProbeLoad);
            return false;
        }

        auto** slot = reinterpret_cast<void**>(base_ + kXInputGetStateSlot);
        if (!InsideModule(slot, module_)) return false;
        MEMORY_BASIC_INFORMATION memory{};
        if (::VirtualQuery(slot, &memory, sizeof(memory)) != sizeof(memory) || memory.State != MEM_COMMIT) return false;
        const DWORD protection = memory.Protect & 0xFFU;
        const bool writable = protection == PAGE_READWRITE ||
            protection == PAGE_WRITECOPY ||
            protection == PAGE_EXECUTE_READWRITE ||
            protection == PAGE_EXECUTE_WRITECOPY;
        if (!writable) return false;

        guardedXInputGetState_ = *slot;
        *slot = nullptr;
        xInputEntryGuardActive_ = true;
        spdlog::info("M1_FREEFLY xinputGuard=ARMED gamepadEnabled=0 slot=0x{:X} savedDelegatePresent={}",
            kXInputGetStateSlot, guardedXInputGetState_ != nullptr);
        return true;
    }

    void FreeFlyCamAdapter::EndExternalEntryXInputGuard() noexcept
    {
        std::lock_guard locker(xInputGuardLock_);
        if (!xInputEntryGuardActive_ || !base_) return;
        auto** slot = reinterpret_cast<void**>(base_ + kXInputGetStateSlot);
        bool restored = false;
        if (InsideModule(slot, module_) && *slot == nullptr) {
            *slot = guardedXInputGetState_;
            restored = true;
        }
        guardedXInputGetState_ = nullptr;
        xInputEntryGuardActive_ = false;
        spdlog::info("M1_FREEFLY xinputGuard=RELEASED restored={}", restored);
    }

    bool FreeFlyCamAdapter::ApplyPluginInputOwnership(bool enabled) noexcept
    {
        if (!Available() || !inputOwnership_ || !inputState_ || CinemaLifecycleOwned()) return false;
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || !camera->IsInFreeCameraMode()) return false;
        inputOwnership_(inputState_, enabled);
        return true;
    }

    void FreeFlyCamAdapter::SetCinemaLifecycleOwnership(bool owned) noexcept
    {
        cinemaLifecycleOwned_.store(owned, std::memory_order_release);
        if (owned) {
            externalInputPaused_.store(false, std::memory_order_release);
            externalActive_.store(false, std::memory_order_release);
        }
        spdlog::info("M1_FREEFLY lifecycleOwner={}", owned ? "CINEMA_NATIVE_TFC" : "EXTERNAL_ALLOWED");
    }

    void FreeFlyCamAdapter::SetExternalInputPaused(bool paused) noexcept
    {
        externalInputPaused_.store(paused, std::memory_order_release);
        const bool nativeApplied = ApplyPluginInputOwnership(!paused);
        spdlog::info("M1_FREEFLY pointerMode={} pluginInput={} helper={} nativeInputGateApplied={}",
            paused ? "POINTER" : "CAMERA", paused ? "OFF" : "ON", paused ? "PARKED" : "RUNNING", nativeApplied);
    }

    void FreeFlyCamAdapter::MarkExternalActive(bool active) noexcept
    {
        externalActive_.store(active, std::memory_order_release);
        if (!active) externalInputPaused_.store(false, std::memory_order_release);
    }

    bool FreeFlyCamAdapter::EnterExternalFree() noexcept
    {
        if (!Available() || CinemaLifecycleOwned() || ExternalActive()) return false;
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || camera->IsInFreeCameraMode()) return false;
        const bool xinputGuard = BeginExternalEntryXInputGuard();
        camera->ToggleFreeCameraMode(false);
        if (xinputGuard) EndExternalEntryXInputGuard();
        if (!camera->IsInFreeCameraMode()) return false;
        MarkExternalActive(true);
        spdlog::info("M1_FREEFLY handoff=ENTER observedNativeTFC=1 owner=FREEFLYCAM");
        return true;
    }

    bool FreeFlyCamAdapter::ExitExternalFree() noexcept
    {
        if (!Available() || !ExternalActive()) return false;
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || !camera->IsInFreeCameraMode()) {
            MarkExternalActive(false);
            return true;
        }
        SetExternalInputPaused(true);
        camera->ToggleFreeCameraMode(false);
        if (camera->IsInFreeCameraMode()) return false;
        MarkExternalActive(false);
        spdlog::info("M1_FREEFLY handoff=EXIT observedNativeTFC=0 owner=GAMEPLAY_PENDING_CINEMA");
        return true;
    }
}
