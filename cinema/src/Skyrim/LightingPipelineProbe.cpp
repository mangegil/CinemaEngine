#include "Skyrim/LightingPipelineProbe.h"

#include "RE/Skyrim.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <string>

namespace Cinema::Skyrim
{
    namespace
    {
        constexpr REL::Version kTargetRuntime{ 1, 5, 97, 0 };
        constexpr std::size_t kSetupGeometrySlot = 0x6;
        constexpr std::uint32_t kSceneLightInspectCap = 64;
        constexpr std::size_t kRenderPassHeaderBytes = sizeof(RE::BSRenderPass);
        static_assert(kRenderPassHeaderBytes == 0x48);

        std::atomic_bool g_installed{ false };
        std::atomic_uint32_t g_seenNumLightsMask{ 0 };
        std::atomic_uint32_t g_maxPassLights{ 0 };
        std::atomic_uint32_t g_maxPropertyLights{ 0 };
        std::atomic_uint32_t g_maxPointLights{ 0 };
        std::atomic_bool g_loggedPropertyRelation{ false };
        std::atomic_bool g_loggedOverFourEvidence{ false };
        std::atomic_bool g_loggedAdjacentStorage{ false };
        std::atomic_bool g_loggedExternalStorage{ false };
        std::atomic_bool g_loggedExpandedStorage{ false };
        std::atomic_bool g_loggedTwentySixStorage{ false };

        struct ModuleOwner final
        {
            std::string name{ "UNKNOWN" };
            std::uintptr_t base{ 0 };
        };

        [[nodiscard]] bool Executable(std::uintptr_t address) noexcept
        {
            MEMORY_BASIC_INFORMATION info{};
            if (::VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) != sizeof(info)) return false;
            if (info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
            const DWORD p = info.Protect & 0xFFU;
            return p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
        }

        [[nodiscard]] ModuleOwner ResolveModuleOwner(std::uintptr_t address) noexcept
        {
            ModuleOwner result{};
            if (address == 0) return result;

            HMODULE module{};
            if (!::GetModuleHandleExA(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCSTR>(address),
                    &module) || !module) {
                return result;
            }

            result.base = reinterpret_cast<std::uintptr_t>(module);
            char path[MAX_PATH]{};
            const auto length = ::GetModuleFileNameA(module, path, static_cast<DWORD>(std::size(path)));
            if (length == 0 || length >= std::size(path)) {
                result.name = "MODULE_PATH_UNAVAILABLE";
                return result;
            }

            const char* baseName = path;
            for (const char* p = path; *p != '\0'; ++p) {
                if (*p == '\\' || *p == '/') baseName = p + 1;
            }
            result.name = baseName;
            return result;
        }

        [[nodiscard]] bool Readable(std::uintptr_t address, std::size_t bytes) noexcept
        {
            if (address == 0 || bytes == 0) return false;
            MEMORY_BASIC_INFORMATION info{};
            if (::VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) != sizeof(info)) return false;
            if (info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
            const auto regionStart = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
            const auto regionEnd = regionStart + info.RegionSize;
            return address >= regionStart && address <= regionEnd && bytes <= regionEnd - address;
        }

        [[nodiscard]] std::uintptr_t ReadRelativeCallTarget(std::uintptr_t callsite) noexcept
        {
            if (!Readable(callsite, 5) || *reinterpret_cast<const std::uint8_t*>(callsite) != 0xE8) return 0;
            std::int32_t displacement{};
            std::memcpy(&displacement, reinterpret_cast<const void*>(callsite + 1), sizeof(displacement));
            return callsite + 5 + static_cast<std::intptr_t>(displacement);
        }

        [[nodiscard]] std::uintptr_t FollowThunkTarget(std::uintptr_t address) noexcept
        {
            auto current = address;
            for (std::uint32_t depth = 0; depth < 6 && Executable(current); ++depth) {
                if (!Readable(current, 16)) break;
                const auto* code = reinterpret_cast<const std::uint8_t*>(current);
                std::uintptr_t next = 0;

                if (code[0] == 0xE9) {
                    std::int32_t displacement{};
                    std::memcpy(&displacement, code + 1, sizeof(displacement));
                    next = current + 5 + static_cast<std::intptr_t>(displacement);
                } else if (code[0] == 0xFF && code[1] == 0x25) {
                    std::int32_t displacement{};
                    std::memcpy(&displacement, code + 2, sizeof(displacement));
                    const auto slot = current + 6 + static_cast<std::intptr_t>(displacement);
                    if (!Readable(slot, sizeof(next))) break;
                    std::memcpy(&next, reinterpret_cast<const void*>(slot), sizeof(next));
                } else if (code[0] == 0x48 && code[1] == 0xB8 && code[10] == 0xFF && code[11] == 0xE0) {
                    std::memcpy(&next, code + 2, sizeof(next));
                } else {
                    break;
                }

                if (next == 0 || next == current) break;
                current = next;
            }
            return current;
        }

        void LogCallsiteOwner(const char* label, std::uintptr_t callsite) noexcept
        {
            const auto opcode = Readable(callsite, 1) ? *reinterpret_cast<const std::uint8_t*>(callsite) : 0u;
            const auto target = opcode == 0xE8 ? ReadRelativeCallTarget(callsite) : 0u;
            const auto owner = ResolveModuleOwner(target);
            const auto offset = owner.base != 0 && target >= owner.base ? target - owner.base : 0u;
            const auto finalTarget = FollowThunkTarget(target);
            const auto finalOwner = ResolveModuleOwner(finalTarget);
            const auto finalOffset = finalOwner.base != 0 && finalTarget >= finalOwner.base ? finalTarget - finalOwner.base : 0u;
            spdlog::info(
                "M1_LIGHT_BOUNDARY callsite={} site=0x{:X} opcode=0x{:02X} target=0x{:X} owner='{}' ownerOffset=0x{:X} finalTarget=0x{:X} finalOwner='{}' finalOwnerOffset=0x{:X} mutation=0",
                label ? label : "UNKNOWN",
                callsite,
                opcode,
                target,
                owner.name,
                offset,
                finalTarget,
                finalOwner.name,
                finalOffset);
        }

        void LogKnownVanillaBoundaryOwners() noexcept
        {
            REL::Relocation<std::uintptr_t> valid1{ RELOCATION_ID(100994, 107781) };
            REL::Relocation<std::uintptr_t> valid2{ RELOCATION_ID(100997, 107784) };
            REL::Relocation<std::uintptr_t> valid3{ RELOCATION_ID(101296, 108283) };
            REL::Relocation<std::uintptr_t> render1{ RELOCATION_ID(100877, 107667) };
            REL::Relocation<std::uintptr_t> render2{ RELOCATION_ID(100852, 107642) };
            REL::Relocation<std::uintptr_t> render3{ RELOCATION_ID(100871, 107661) };

            LogCallsiteOwner("VALID_LIGHT_1", valid1.address() + 0x92);
            LogCallsiteOwner("VALID_LIGHT_2", valid2.address() + 0x139);
            LogCallsiteOwner("VALID_LIGHT_3", valid3.address() + 0xB7);
            LogCallsiteOwner("RENDER_PASS_1", render1.address() + 0x1E5);
            LogCallsiteOwner("RENDER_PASS_2", render2.address() + 0x29E);
            LogCallsiteOwner("RENDER_PASS_3", render3.address() + 0xEE);
        }

        [[nodiscard]] std::uint32_t PropertyLightCount(const RE::BSRenderPass* pass) noexcept
        {
            if (!pass || !pass->shaderProperty || !pass->shaderProperty->lightData) return 0;
            return pass->shaderProperty->lightData->lights.size();
        }

        [[nodiscard]] bool UpdateMax(std::atomic_uint32_t& target, std::uint32_t value) noexcept
        {
            auto current = target.load(std::memory_order_relaxed);
            while (value > current) {
                if (target.compare_exchange_weak(current, value, std::memory_order_relaxed)) return true;
            }
            return false;
        }

        [[nodiscard]] bool StorageSlotsReadable(const RE::BSRenderPass* pass, std::uint32_t passLights) noexcept
        {
            if (!pass || !pass->sceneLights || passLights == 0) return false;
            const auto inspect = std::min(passLights, kSceneLightInspectCap);
            return Readable(reinterpret_cast<std::uintptr_t>(pass->sceneLights), static_cast<std::size_t>(inspect) * sizeof(RE::BSLight*));
        }

        void ObserveStorage(const RE::BSRenderPass* pass, std::uint32_t passLights, std::uint32_t pointLights, bool newPassHighWater) noexcept
        {
            if (!pass || !pass->sceneLights) return;

            const auto passAddress = reinterpret_cast<std::uintptr_t>(pass);
            const auto lightsAddress = reinterpret_cast<std::uintptr_t>(pass->sceneLights);
            const auto expectedAdjacent = passAddress + kRenderPassHeaderBytes;
            const bool adjacent = lightsAddress == expectedAdjacent;
            const auto delta = lightsAddress >= passAddress ? lightsAddress - passAddress : std::numeric_limits<std::uintptr_t>::max();
            const bool slotsReadable = StorageSlotsReadable(pass, passLights);
            const auto minimumInlineBytes = kRenderPassHeaderBytes + static_cast<std::size_t>(passLights) * sizeof(RE::BSLight*);

            auto& layoutGate = adjacent ? g_loggedAdjacentStorage : g_loggedExternalStorage;
            if (!layoutGate.exchange(true, std::memory_order_relaxed)) {
                spdlog::info(
                    "M1_LIGHT_STORAGE layout={} pass=0x{:X} sceneLights=0x{:X} sceneLightsDelta={} headerBytes={} pointerBytes={} passLights={} pointLights={} minimumInlineBytes={} slotsReadable={} cachePoolId=0x{:X} accumulationHint={} mutation=0",
                    adjacent ? "ADJACENT_AFTER_PASS" : "EXTERNAL_OR_REBASED",
                    passAddress,
                    lightsAddress,
                    delta == std::numeric_limits<std::uintptr_t>::max() ? 0u : delta,
                    kRenderPassHeaderBytes,
                    sizeof(RE::BSLight*),
                    passLights,
                    pointLights,
                    minimumInlineBytes,
                    slotsReadable ? 1 : 0,
                    pass->cachePoolId,
                    pass->accumulationHint);
            }

            if (newPassHighWater && (passLights == 4u || passLights == 5u || passLights == 7u || passLights == 8u || passLights == 16u || passLights == 17u || passLights >= 25u)) {
                spdlog::info(
                    "M1_LIGHT_STORAGE highWater passLights={} pointLights={} layout={} sceneLightsDelta={} minimumInlineBytes={} slotsReadable={} mutation=0",
                    passLights,
                    pointLights,
                    adjacent ? "ADJACENT_AFTER_PASS" : "EXTERNAL_OR_REBASED",
                    delta == std::numeric_limits<std::uintptr_t>::max() ? 0u : delta,
                    minimumInlineBytes,
                    slotsReadable ? 1 : 0);
            }

            if (passLights > 16u && !g_loggedExpandedStorage.exchange(true, std::memory_order_relaxed)) {
                spdlog::info(
                    "M1_LIGHT_STORAGE result=EXPANDED_STORAGE_RUNTIME_EVIDENCE passLights={} pointLights={} minimumSlots={} layout={} minimumInlineBytes={} interpretation=CPU_STORAGE_ONLY mutation=0",
                    passLights,
                    pointLights,
                    passLights,
                    adjacent ? "ADJACENT_AFTER_PASS" : "EXTERNAL_OR_REBASED",
                    minimumInlineBytes);
            }
            if (passLights >= 26u && !g_loggedTwentySixStorage.exchange(true, std::memory_order_relaxed)) {
                spdlog::info(
                    "M1_LIGHT_STORAGE result=TWENTY_SIX_ENTRY_RUNTIME_EVIDENCE passLights={} pointLights={} minimumSlots={} layout={} minimumInlineBytes={} interpretation=CPU_STORAGE_ONLY mutation=0",
                    passLights,
                    pointLights,
                    passLights,
                    adjacent ? "ADJACENT_AFTER_PASS" : "EXTERNAL_OR_REBASED",
                    minimumInlineBytes);
            }
        }

        void ObservePass(const RE::BSRenderPass* pass) noexcept
        {
            if (!pass) return;

            const auto passLights = static_cast<std::uint32_t>(pass->numLights);
            const auto propertyLights = PropertyLightCount(pass);
            const bool newPassHighWater = UpdateMax(g_maxPassLights, passLights);
            UpdateMax(g_maxPropertyLights, propertyLights);

            std::uint32_t portalStrict = 0;
            std::uint32_t pointLights = 0;
            std::uint32_t liveNiLights = 0;
            const bool sceneSlotsReadable = StorageSlotsReadable(pass, passLights);
            if (pass->sceneLights && sceneSlotsReadable) {
                const auto inspect = std::min(passLights, kSceneLightInspectCap);
                for (std::uint32_t i = 0; i < inspect; ++i) {
                    const auto* light = pass->sceneLights[i];
                    if (!light) continue;
                    portalStrict += light->portalStrict ? 1u : 0u;
                    pointLights += light->pointLight ? 1u : 0u;
                    liveNiLights += light->light ? 1u : 0u;
                }
            }
            UpdateMax(g_maxPointLights, pointLights);
            ObserveStorage(pass, passLights, pointLights, newPassHighWater);

            bool logCount = false;
            if (passLights < 32u) {
                const auto bit = 1u << passLights;
                const auto previous = g_seenNumLightsMask.fetch_or(bit, std::memory_order_relaxed);
                logCount = (previous & bit) == 0;
            }

            // R46 deliberately stops treating BSShaderManager::currentShaderTechnique as
            // the raw lighting technique. Public reverse-engineering shows the native
            // geometry upload consumes a separate current *raw* technique value. The
            // manager field remains useful correlation telemetry only.
            const auto managerTechnique = RE::BSShaderManager::State::GetSingleton().currentShaderTechnique;
            const auto advisoryPointBits = (managerTechnique >> 3u) & 0x7u;
            const auto advisoryShadowBits = (managerTechnique >> 6u) & 0x7u;

            if (logCount) {
                spdlog::info(
                    "M1_LIGHT_PROBE passClass=FIRST_SEEN passEnum=0x{:X} managerTechnique=0x{:X} advisoryPointBits={} advisoryShadowBits={} passLights={} propertyLights={} sceneLights={} pointLights={} portalStrict={} liveNiLights={} maxPassLights={} maxPointLights={} geometry=0x{:X} shaderProperty=0x{:X}",
                    pass->passEnum,
                    managerTechnique,
                    advisoryPointBits,
                    advisoryShadowBits,
                    passLights,
                    propertyLights,
                    pass->sceneLights ? 1 : 0,
                    pointLights,
                    portalStrict,
                    liveNiLights,
                    g_maxPassLights.load(std::memory_order_relaxed),
                    g_maxPointLights.load(std::memory_order_relaxed),
                    reinterpret_cast<std::uintptr_t>(pass->geometry),
                    reinterpret_cast<std::uintptr_t>(pass->shaderProperty));
            }

            if (propertyLights > passLights && !g_loggedPropertyRelation.exchange(true, std::memory_order_relaxed)) {
                spdlog::info(
                    "M1_LIGHT_PROBE relation=PROPERTY_GT_PASS passEnum=0x{:X} managerTechnique=0x{:X} passLights={} propertyLights={} delta={} maxPassLights={} maxPropertyLights={} interpretation=CORRELATION_ONLY mutation=0",
                    pass->passEnum,
                    managerTechnique,
                    passLights,
                    propertyLights,
                    propertyLights - passLights,
                    g_maxPassLights.load(std::memory_order_relaxed),
                    g_maxPropertyLights.load(std::memory_order_relaxed));
            }

            if (pointLights > 4u && !g_loggedOverFourEvidence.exchange(true, std::memory_order_relaxed)) {
                spdlog::info(
                    "M1_LIGHT_PROBE selection=LOCAL_POINT_OVER_FOUR passEnum=0x{:X} managerTechnique=0x{:X} passLights={} pointLights={} propertyLights={} portalStrict={} maxPassLights={} maxPointLights={} interpretation=CPU_PASS_ONLY mutation=0",
                    pass->passEnum,
                    managerTechnique,
                    passLights,
                    pointLights,
                    propertyLights,
                    portalStrict,
                    g_maxPassLights.load(std::memory_order_relaxed),
                    g_maxPointLights.load(std::memory_order_relaxed));
            }
        }

        struct SetupGeometryHook final
        {
            static void Thunk(RE::BSShader* self, RE::BSRenderPass* pass, std::uint32_t renderFlags)
            {
                ObservePass(pass);
                Original(self, pass, renderFlags);
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
        };
    }

    bool LightingPipelineProbe::Install() noexcept
    {
        if (g_installed.load(std::memory_order_acquire)) return true;
        if (REL::Module::get().version() != kTargetRuntime) {
            spdlog::critical("REL-LIGHT-01 FAIL reason=runtime-mismatch");
            return false;
        }

        REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_BSLightingShader[0] };
        const auto table = reinterpret_cast<const std::uintptr_t*>(vtable.address());
        if (!table || !Executable(table[kSetupGeometrySlot])) {
            spdlog::critical("REL-LIGHT-01 FAIL reason=setup-geometry-vfunc-not-executable slot={}", kSetupGeometrySlot);
            return false;
        }

        const auto previous = table[kSetupGeometrySlot];
        const auto previousOwner = ResolveModuleOwner(previous);
        const auto previousOffset = previousOwner.base != 0 && previous >= previousOwner.base ? previous - previousOwner.base : 0u;
        const auto previousFinal = FollowThunkTarget(previous);
        const auto previousFinalOwner = ResolveModuleOwner(previousFinal);
        const auto previousFinalOffset = previousFinalOwner.base != 0 && previousFinal >= previousFinalOwner.base ? previousFinal - previousFinalOwner.base : 0u;
        const bool communityShadersPresent = ::GetModuleHandleW(L"CommunityShaders.dll") != nullptr;
        const bool nativeMeshLightFlickerFixPresent = ::GetModuleHandleW(L"NativeMeshLightFlickerFix.dll") != nullptr;

        LogKnownVanillaBoundaryOwners();

        auto* collection = RE::GameSettingCollection::GetSingleton();
        auto* magicLightSetting = collection ? collection->GetSetting("iMagicLightMaxCount") : nullptr;
        spdlog::info(
            "M1_LIGHT_UPLOAD contract=PROBE_ONLY renderPassHeaderBytes={} sceneLightPointerBytes={} magicLightMaxCount={} managerTechniqueAuthority=ADVISORY_ONLY rawTechniqueRuntimeCapture=0 publicReferenceRequired=1 mutation=0",
            kRenderPassHeaderBytes,
            sizeof(RE::BSLight*),
            magicLightSetting ? magicLightSetting->data.i : -1);

        SetupGeometryHook::Original = vtable.write_vfunc(kSetupGeometrySlot, SetupGeometryHook::Thunk);
        g_installed.store(true, std::memory_order_release);

        spdlog::info(
            "REL-LIGHT-01 PASS mode=LIGHT_STORAGE_UPLOAD_CONTRACT_PROBE runtime=1.5.97 shader=BSLightingShader slot=6 previous=0x{:X} previousOwner='{}' previousOwnerOffset=0x{:X} previousFinal=0x{:X} previousFinalOwner='{}' previousFinalOwnerOffset=0x{:X} communityShadersPresent={} nativeMeshLightFlickerFixPresent={} settingMutation=0 rendererMutation=0 lightObjectMutation=0 shaderMutation=0 d3dMutation=0 callsiteMutation=0",
            previous,
            previousOwner.name,
            previousOffset,
            previousFinal,
            previousFinalOwner.name,
            previousFinalOffset,
            communityShadersPresent ? 1 : 0,
            nativeMeshLightFlickerFixPresent ? 1 : 0);
        return true;
    }

    bool LightingPipelineProbe::IsInstalled() noexcept
    {
        return g_installed.load(std::memory_order_acquire);
    }
}
