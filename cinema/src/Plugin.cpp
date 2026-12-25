#include <BuildIdentity.h>

#include "Diagnostics/Trace.h"
#include "Compat/SmoothCamCompat.h"
#include "Control/ActorControlRuntime.h"
#include "Control/DialoguePlayerRuntime.h"
#include "Control/FsmpBreastPoseBridge.h"
#include "Control/AnimationPlayerRuntime.h"
#include "Events/EventAdapterRuntime.h"
#include "Input/InputRouter.h"
#include "Runtime/MainThreadEventPump.h"
#include "Runtime/StandaloneCameraRuntime.h"
#include "Skyrim/FramePumpHook.h"
#include "Skyrim/ActorTravelBridge.h"
#include "Skyrim/CombatAIGate.h"
#include "Skyrim/LightingPipelineProbe.h"
#include "Skyrim/PoseBreastSkinBridge.h"
#include "Skyrim/EditorGizmoRenderer.h"
#include "Skyrim/FreeCameraHooks.h"
#include "Skyrim/ThirdPersonRollHook.h"
#include "UI/CinemaMenu.h"

#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

#include <Windows.h>

namespace
{
    constexpr REL::Version kTargetRuntime{ 1, 5, 97, 0 };

    void InitializeLog()
    {
        const auto logDirectory = SKSE::log::log_directory();
        if (!logDirectory) {
            SKSE::stl::report_and_fail("CinemaEngine: SKSE log directory is unavailable.");
        }

        const auto logPath = *logDirectory / "CinemaEngine.log";
        auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(logPath.string(), true);
        auto logger = std::make_shared<spdlog::logger>("CinemaEngine", std::move(sink));
        spdlog::set_default_logger(std::move(logger));
        spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");
        spdlog::set_level(spdlog::level::trace);
        spdlog::flush_on(spdlog::level::warn);

        HMODULE selfModule{};
        char selfPath[32768]{};
        if (::GetModuleHandleExA(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(&InitializeLog), &selfModule) &&
            ::GetModuleFileNameA(selfModule, selfPath, static_cast<DWORD>(sizeof(selfPath))) != 0) {
            spdlog::info("CINEMA_MODULE path='{}'", selfPath);
        } else {
            spdlog::warn("CINEMA_MODULE path=UNRESOLVED");
        }

        spdlog::info(
            "CINEMA_BUILD product=CinemaEngine version={} api={} runtime={} skse={} revision={} build={} fingerprint={} blueprint={} legacy={} commonlib={} vcpkg={}",
            CinemaBTSBuild::kProductVersion,
            CinemaBTSBuild::kApiAbi,
            CinemaBTSBuild::kSkyrimRuntime,
            CinemaBTSBuild::kSkseRuntime,
            CinemaBTSBuild::kSourceRevision,
            CinemaBTSBuild::kBuildId,
            CinemaBTSBuild::kSourceFingerprint,
            CinemaBTSBuild::kBlueprint,
            CinemaBTSBuild::kLegacyEvidence,
            CinemaBTSBuild::kCommonLib,
            CinemaBTSBuild::kVcpkgBaseline);
    }

    void LogPumpSnapshot(const char* reason)
    {
        Cinema::Diagnostics::TracePumpSnapshot(reason, Cinema::Runtime::MainThreadEventPump::GetSingleton().Snapshot());
    }

    void ApplyWorldBoundary(Cinema::Runtime::TerminalReason reason, const char* label)
    {
        Cinema::Skyrim::PoseBreastSkinBridge::Clear();
        const auto currentThread = ::GetCurrentThreadId();
        const auto* main = RE::Main::GetSingleton();
        const auto expectedThread = main ? main->threadID : 0u;
        if (expectedThread != 0 && currentThread != expectedThread) {
            spdlog::critical("F2_TERMINAL_BOUNDARY_FAIL reason={} currentThread={} expectedMainThread={}",
                label ? label : "unknown", currentThread, expectedThread);
            Cinema::Runtime::MainThreadEventPump::GetSingleton().RequestTerminal(reason);
            return;
        }

        auto& pump = Cinema::Runtime::MainThreadEventPump::GetSingleton();
        const auto ok = pump.ApplyWorldBoundary(reason, currentThread);
        if (!ok) {
            spdlog::critical("F2_TERMINAL_BOUNDARY_FAIL reason={}", label ? label : "unknown");
        }
        LogPumpSnapshot(label);
    }

    void OnMessage(SKSE::MessagingInterface::Message* message)
    {
        if (!message) {
            return;
        }

        using Message = SKSE::MessagingInterface;
        switch (message->type) {
        case Message::kPostLoad:
            spdlog::debug("M1 SKSE message PostLoad");
            if (!Cinema::Control::FsmpBreastPoseBridge::Register()) {
                spdlog::warn("M1_ACTOR_POSE fsmpBridge=LISTENER_REGISTRATION_FAILED breastPoseFallsBackToNative=1");
            }
            Cinema::Compat::SmoothCamCompat::GetSingleton().RegisterInterfaceListener();
            LogPumpSnapshot("PostLoad");
            break;
        case Message::kPostPostLoad:
            spdlog::debug("M1 SKSE message PostPostLoad");
            Cinema::Compat::SmoothCamCompat::GetSingleton().RequestInterface();
            Cinema::Runtime::StandaloneCameraRuntime::GetSingleton().Initialize();
            if (!Cinema::Skyrim::FreeCameraHooks::Install()) {
                spdlog::critical("M1_DISABLED FreeCamera hook proof failed; standalone camera remains fail-closed.");
            }
            if (!Cinema::Skyrim::ThirdPersonRollHook::Install()) {
                spdlog::critical("M1_DISABLED ThirdPerson roll output hook proof failed; AnimCam roll remains fail-closed.");
            }
            LogPumpSnapshot("PostPostLoad");
            break;
        case Message::kDataLoaded:
            if (!Cinema::Skyrim::CombatAIGate::Install()) {
                spdlog::critical("M1_DISABLED R45B1B combat AI gate unavailable; Cinema entry remains blocked.");
            }
            Cinema::Control::DialoguePlayerRuntime::GetSingleton().InvalidateCatalogCache();
            spdlog::debug("M1 SKSE message DataLoaded");
            // HF5A: build the actor-independent FNIS catalog before Cinema is
            // opened. The worker is background-only; DataLoaded never waits.
            Cinema::Control::AnimationPlayerRuntime::GetSingleton().WarmCatalogAsync();
            // R44 is deliberately installed at DataLoaded rather than PostPostLoad so
            // renderer mods that hook BSLightingShader during PostPostLoad are already
            // present. The probe chains the live slot and observes only.
            if (!Cinema::Skyrim::LightingPipelineProbe::Install()) {
                spdlog::critical("M1_DISABLED REL-LIGHT-01 lighting pipeline probe failed; renderer remains untouched.");
            }
            if (!Cinema::Skyrim::PoseBreastSkinBridge::Install()) {
                spdlog::critical("M1_ACTOR_POSE breastSkin=INSTALL_FAILED referenceMeshPublication=UNAVAILABLE");
            }
            if (!Cinema::Skyrim::EditorGizmoRenderer::GetSingleton().Install()) {
                spdlog::critical("M1_DISABLED R48N3 editor gizmo render pass failed to install.");
            }
            if (!Cinema::Control::ActorControlRuntime::InstallHeadtrackAuthorityBoundary()) {
                spdlog::critical("M1_DISABLED R38 ProcessTracking selective pose-restore boundary failed to install.");
            }
            // R45P5ZQ: FSMP's suspended FrameEvent writer can run after the
            // earlier Cinema pump. Chain its complete live target, then finalize
            // reference-owned breast worlds; Edit Current remains a no-op here.
            if (!Cinema::Skyrim::FramePumpHook::InstallPostFrameSync()) {
                spdlog::critical("M1_DISABLED R45P5ZQ reference breast finalization boundary failed to install.");
            }
            if (!Cinema::Skyrim::FramePumpHook::InstallPlayerUpdateObserver()) {
                spdlog::critical("M1_DISABLED R45P5ZB external-hook heartbeat observer failed to install.");
            }
            if (!Cinema::Events::EventAdapterRuntime::GetSingleton().Install()) {
                spdlog::critical("M1_DISABLED REL-EVENT-01 required adapter registration failed.");
            }
            Cinema::UI::CinemaMenu::Register();
            if (!Cinema::Input::InputRouter::GetSingleton().Register()) {
                spdlog::critical("M1_DISABLED input router registration failed.");
            }
            LogPumpSnapshot("DataLoaded");
            break;
        case Message::kPreLoadGame:
            Cinema::Control::DialoguePlayerRuntime::GetSingleton().InvalidateCatalogCache();
            spdlog::debug("F2 SKSE message PreLoadGame");
            ApplyWorldBoundary(Cinema::Runtime::TerminalReason::LoadGame, "PreLoadGame");
            break;
        case Message::kPostLoadGame:
            Cinema::Control::DialoguePlayerRuntime::GetSingleton().InvalidateCatalogCache();
            spdlog::debug("F2 SKSE message PostLoadGame");
            LogPumpSnapshot("PostLoadGame");
            break;
        case Message::kNewGame:
            Cinema::Control::DialoguePlayerRuntime::GetSingleton().InvalidateCatalogCache();
            spdlog::debug("F2 SKSE message NewGame");
            ApplyWorldBoundary(Cinema::Runtime::TerminalReason::NewGame, "NewGame");
            break;
        default:
            break;
        }
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* skse)
{
    SKSE::Init(skse);
    InitializeLog();

    const auto runtime = REL::Module::get().version();
    spdlog::info("Runtime observed: {}", runtime.string());
    if (runtime != kTargetRuntime) {
        spdlog::critical("Unsupported runtime. CinemaEngine M1-R010I-OC-A0 only supports Skyrim SE 1.5.97.0.");
        return false;
    }

    if (!Cinema::Skyrim::ActorTravelBridge::InstallPlayerRunPathBridge()) {
        spdlog::error("M1_ACTOR_RUN_PATH install=UNAVAILABLE Run disabled; Walk and Sprint remain available.");
    }

    const auto messaging = SKSE::GetMessagingInterface();
    if (!messaging || !messaging->RegisterListener("SKSE", OnMessage)) {
        spdlog::critical("Failed to register SKSE message listener.");
        return false;
    }

    auto& standalone = Cinema::Runtime::StandaloneCameraRuntime::GetSingleton();
    Cinema::Runtime::MainThreadEventPump::GetSingleton().BindDomain(&standalone, &standalone);

    if (!Cinema::Skyrim::FramePumpHook::Install()) {
        spdlog::critical("M1_DISABLED REL-PUMP-01 proof failed; independent pump is not installed.");
        return true;
    }

    spdlog::info("M1_READY parent=F2-R001 integratedUI=1 orbit=1 drone=1 externalFree=profile-gated actorNode=Spine2 controls=PRE_DISPATCH_R010I+EXCLUSIVE_R009 providerApi=EXTERNAL_V1 providerNativeReplay=MODULE_FILTERED worldPause=1 BTS=publicAPI");
    return true;
}
