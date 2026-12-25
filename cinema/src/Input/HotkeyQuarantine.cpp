#include "Input/HotkeyQuarantine.h"

#include <Windows.h>
#include <TlHelp32.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <cwctype>
#include <string>
#include <string_view>

namespace Cinema::Input
{
    namespace
    {
        using GetAsyncKeyStateFn = SHORT (WINAPI*)(int);
        using GetKeyStateFn = SHORT (WINAPI*)(int);
        using GetKeyboardStateFn = BOOL (WINAPI*)(PBYTE);

        GetAsyncKeyStateFn g_realGetAsyncKeyState{};
        GetKeyStateFn g_realGetKeyState{};
        GetKeyboardStateFn g_realGetKeyboardState{};

        [[nodiscard]] HMODULE User32() noexcept
        {
            static HMODULE module = ::GetModuleHandleW(L"user32.dll");
            return module;
        }

        void ResolveRealUser32() noexcept
        {
            const auto user32 = User32();
            if (!user32) return;
            if (!g_realGetAsyncKeyState) {
                g_realGetAsyncKeyState = reinterpret_cast<GetAsyncKeyStateFn>(
                    ::GetProcAddress(user32, "GetAsyncKeyState"));
            }
            if (!g_realGetKeyState) {
                g_realGetKeyState = reinterpret_cast<GetKeyStateFn>(
                    ::GetProcAddress(user32, "GetKeyState"));
            }
            if (!g_realGetKeyboardState) {
                g_realGetKeyboardState = reinterpret_cast<GetKeyboardStateFn>(
                    ::GetProcAddress(user32, "GetKeyboardState"));
            }
        }

        SHORT WINAPI QuarantineGetAsyncKeyState(int vKey)
        {
            auto& quarantine = HotkeyQuarantine::GetSingleton();
            if (quarantine.Active() && !quarantine.IsCallerTrusted(_ReturnAddress())) return 0;
            ResolveRealUser32();
            return g_realGetAsyncKeyState ? g_realGetAsyncKeyState(vKey) : 0;
        }

        SHORT WINAPI QuarantineGetKeyState(int vKey)
        {
            auto& quarantine = HotkeyQuarantine::GetSingleton();
            if (quarantine.Active() && !quarantine.IsCallerTrusted(_ReturnAddress())) return 0;
            ResolveRealUser32();
            return g_realGetKeyState ? g_realGetKeyState(vKey) : 0;
        }

        BOOL WINAPI QuarantineGetKeyboardState(PBYTE state)
        {
            auto& quarantine = HotkeyQuarantine::GetSingleton();
            if (quarantine.Active() && !quarantine.IsCallerTrusted(_ReturnAddress())) {
                if (state) std::memset(state, 0, 256);
                return TRUE;
            }
            ResolveRealUser32();
            return g_realGetKeyboardState ? g_realGetKeyboardState(state) : FALSE;
        }

        [[nodiscard]] std::wstring Lower(std::wstring_view value)
        {
            std::wstring out(value);
            std::transform(out.begin(), out.end(), out.begin(), [](wchar_t c) {
                return static_cast<wchar_t>(std::towlower(c));
            });
            return out;
        }

        [[nodiscard]] std::wstring BaseName(std::wstring_view path)
        {
            const auto pos = path.find_last_of(L"\\/");
            return std::wstring(pos == std::wstring_view::npos ? path : path.substr(pos + 1));
        }

        [[nodiscard]] bool IsSystemPath(std::wstring_view path) noexcept
        {
            wchar_t windowsDir[MAX_PATH]{};
            const auto len = ::GetWindowsDirectoryW(windowsDir, MAX_PATH);
            if (len == 0 || len >= MAX_PATH) return false;
            const auto lowerPath = Lower(path);
            auto lowerWindows = Lower(std::wstring_view(windowsDir, len));
            if (!lowerWindows.empty() && lowerWindows.back() != L'\\') lowerWindows.push_back(L'\\');
            return lowerPath.starts_with(lowerWindows);
        }

        [[nodiscard]] bool SkipModule(void* moduleBase, std::wstring_view path) noexcept
        {
            if (!moduleBase) return true;
            const auto self = ::GetModuleHandleW(L"CinemaEngine.dll");
            if (moduleBase == self) return true;

            const auto name = Lower(BaseName(path));
            if (name == L"skyrimse.exe" ||
                name == L"skse64_1_5_97.dll" ||
                name == L"skse64_loader.exe") {
                return true;
            }
            return IsSystemPath(path);
        }

        [[nodiscard]] bool WriteIatPointer(ULONG_PTR* slot, ULONG_PTR value) noexcept
        {
            if (!slot) return false;
            DWORD oldProtect{};
            if (!::VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &oldProtect)) return false;
            *slot = value;
            DWORD ignored{};
            (void)::VirtualProtect(slot, sizeof(*slot), oldProtect, &ignored);
            return true;
        }
    }

    HotkeyQuarantine& HotkeyQuarantine::GetSingleton() noexcept
    {
        static HotkeyQuarantine instance;
        return instance;
    }

    bool HotkeyQuarantine::Install() noexcept
    {
        bool expected = false;
        if (!installed_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            return true;
        }
        ResolveRealUser32();
        if (!g_realGetAsyncKeyState || !g_realGetKeyState || !g_realGetKeyboardState) {
            installed_.store(false, std::memory_order_release);
            spdlog::error("M1_INPUT quarantine install=FAILED reason=user32-resolution");
            return false;
        }
        Refresh();
        spdlog::info(
            "M1_INPUT quarantine install=PASS strategy=IAT_USER32 polling=GetAsyncKeyState+GetKeyState+GetKeyboardState patchedModules={} patchedSlots={} idlePassThrough=1",
            PatchedModuleCount(), PatchedSlotCount());
        return true;
    }

    void HotkeyQuarantine::SetActive(bool active) noexcept
    {
        const bool old = active_.exchange(active, std::memory_order_acq_rel);
        if (active == old) return;
        spdlog::info(
            "M1_INPUT quarantine={} scope=thirdPartyPolling cinemaOwnsPhysicalInput=1",
            active ? "ACQUIRED" : "RELEASED");
    }

    bool HotkeyQuarantine::Active() const noexcept
    {
        return active_.load(std::memory_order_acquire);
    }

    void HotkeyQuarantine::ClearTrustedPollingModules() noexcept
    {
        for (auto& range : trustedPolling_) {
            range.begin.store(0, std::memory_order_release);
            range.end.store(0, std::memory_order_release);
        }
    }

    bool HotkeyQuarantine::IsCallerTrusted(const void* returnAddress) const noexcept
    {
        const auto address = reinterpret_cast<std::uintptr_t>(returnAddress);
        if (address == 0) return false;

        for (const auto& range : trustedPolling_) {
            const auto begin = range.begin.load(std::memory_order_acquire);
            if (begin == 0) continue;
            const auto end = range.end.load(std::memory_order_acquire);
            if (address >= begin && address < end) return true;
        }
        return false;
    }

    void HotkeyQuarantine::SetTrustedPollingModules(const char* semicolonSeparatedModules) noexcept
    {
        ClearTrustedPollingModules();
        if (!semicolonSeparatedModules || semicolonSeparatedModules[0] == '\0') {
            spdlog::info("M1_INPUT quarantine trustedPolling=NONE");
            return;
        }

        std::array<std::string, kMaxTrustedPollingModules> accepted{};
        std::size_t acceptedCount = 0;
        const std::string_view spec(semicolonSeparatedModules);

        std::size_t tokenBegin = 0;
        while (tokenBegin < spec.size() && acceptedCount < trustedPolling_.size()) {
            auto tokenEnd = spec.find(';', tokenBegin);
            if (tokenEnd == std::string_view::npos) tokenEnd = spec.size();

            if (tokenEnd > tokenBegin) {
                const std::string moduleName(spec.substr(tokenBegin, tokenEnd - tokenBegin));
                if (const auto module = ::GetModuleHandleA(moduleName.c_str())) {
                    const auto base = reinterpret_cast<const std::byte*>(module);
                    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
                    if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0) {
                        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
                        if (nt->Signature == IMAGE_NT_SIGNATURE &&
                            nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
                            nt->OptionalHeader.SizeOfImage != 0) {
                            const auto begin = reinterpret_cast<std::uintptr_t>(module);
                            const auto end = begin + static_cast<std::uintptr_t>(nt->OptionalHeader.SizeOfImage);
                            trustedPolling_[acceptedCount].end.store(end, std::memory_order_release);
                            trustedPolling_[acceptedCount].begin.store(begin, std::memory_order_release);
                            accepted[acceptedCount] = moduleName;
                            ++acceptedCount;
                        }
                    }
                }
            }

            tokenBegin = tokenEnd + 1;
        }

        std::string joined;
        for (std::size_t i = 0; i < acceptedCount; ++i) {
            if (!joined.empty()) joined.push_back(';');
            joined += accepted[i];
        }
        spdlog::info(
            "M1_INPUT quarantine trustedPolling={} modules='{}' scope=EXTERNAL_PROVIDER_ONLY",
            acceptedCount,
            joined);
    }

    std::uint64_t HotkeyQuarantine::PatchedModuleCount() const noexcept
    {
        return patchedModules_.load(std::memory_order_acquire);
    }

    std::uint64_t HotkeyQuarantine::PatchedSlotCount() const noexcept
    {
        return patchedSlots_.load(std::memory_order_acquire);
    }

    void HotkeyQuarantine::Refresh() noexcept
    {
        if (!installed_.load(std::memory_order_acquire)) return;

        const HANDLE snapshot = ::CreateToolhelp32Snapshot(
            TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
            ::GetCurrentProcessId());
        if (snapshot == INVALID_HANDLE_VALUE) {
            spdlog::warn("M1_INPUT quarantine refresh=FAILED reason=module-snapshot");
            return;
        }

        MODULEENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        std::uint64_t modulesPatchedThisPass = 0;
        std::uint64_t slotsPatchedThisPass = 0;
        if (::Module32FirstW(snapshot, &entry)) {
            do {
                if (SkipModule(entry.modBaseAddr, entry.szExePath)) continue;
                const auto before = patchedSlots_.load(std::memory_order_acquire);
                if (PatchModule(entry.modBaseAddr, entry.szExePath)) {
                    const auto after = patchedSlots_.load(std::memory_order_acquire);
                    if (after > before) {
                        ++modulesPatchedThisPass;
                        slotsPatchedThisPass += after - before;
                    }
                }
            } while (::Module32NextW(snapshot, &entry));
        }
        ::CloseHandle(snapshot);

        if (slotsPatchedThisPass != 0) {
            patchedModules_.fetch_add(modulesPatchedThisPass, std::memory_order_relaxed);
            spdlog::info(
                "M1_INPUT quarantine refresh=PATCHED modules={} slots={} totalModules={} totalSlots={}",
                modulesPatchedThisPass,
                slotsPatchedThisPass,
                PatchedModuleCount(),
                PatchedSlotCount());
        }
    }

    bool HotkeyQuarantine::PatchModule(void* moduleBase, const wchar_t* modulePath) noexcept
    {
        if (!moduleBase) return false;
        const auto base = reinterpret_cast<std::byte*>(moduleBase);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;

        const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (directory.VirtualAddress == 0 || directory.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR)) return true;

        auto* descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress);
        for (; descriptor->Name != 0; ++descriptor) {
            const auto* importName = reinterpret_cast<const char*>(base + descriptor->Name);
            if (!importName || _stricmp(importName, "USER32.dll") != 0) continue;

            auto* first = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + descriptor->FirstThunk);
            auto* original = descriptor->OriginalFirstThunk != 0 ?
                reinterpret_cast<IMAGE_THUNK_DATA64*>(base + descriptor->OriginalFirstThunk) : nullptr;
            if (!first) continue;

            for (std::size_t i = 0; first[i].u1.Function != 0; ++i) {
                if (!original || original[i].u1.AddressOfData == 0 || IMAGE_SNAP_BY_ORDINAL64(original[i].u1.Ordinal)) continue;
                const auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + original[i].u1.AddressOfData);
                if (!byName) continue;

                ULONG_PTR replacement = 0;
                const auto* name = reinterpret_cast<const char*>(byName->Name);
                if (std::strcmp(name, "GetAsyncKeyState") == 0) {
                    replacement = reinterpret_cast<ULONG_PTR>(&QuarantineGetAsyncKeyState);
                } else if (std::strcmp(name, "GetKeyState") == 0) {
                    replacement = reinterpret_cast<ULONG_PTR>(&QuarantineGetKeyState);
                } else if (std::strcmp(name, "GetKeyboardState") == 0) {
                    replacement = reinterpret_cast<ULONG_PTR>(&QuarantineGetKeyboardState);
                } else {
                    continue;
                }

                auto* slot = &first[i].u1.Function;
                if (*slot == replacement) continue;
                if (WriteIatPointer(slot, replacement)) {
                    patchedSlots_.fetch_add(1, std::memory_order_relaxed);
                } else {
                    const auto nameW = modulePath ? BaseName(modulePath) : std::wstring(L"<unknown>");
                    spdlog::warn(
                        "M1_INPUT quarantine patch=FAILED module='{}' import='{}'",
                        std::string(nameW.begin(), nameW.end()),
                        name);
                }
            }
            break;
        }
        return true;
    }
}
