#include <BuildIdentity.h>

#include "CinemaClient.h"
#include "OStimBridge.h"
#include "Settings.h"

#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

namespace
{
    constexpr REL::Version kTargetRuntime{ 1, 5, 97, 0 };

    void InitializeLog()
    {
        const auto logDirectory = SKSE::log::log_directory();
        if (!logDirectory) SKSE::stl::report_and_fail("OCinema: SKSE log directory is unavailable.");

        const auto logPath = *logDirectory / "OCinema.log";
        auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(logPath.string(), true);
        auto logger = std::make_shared<spdlog::logger>("OCinema", std::move(sink));
        spdlog::set_default_logger(std::move(logger));
        spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");
        spdlog::set_level(spdlog::level::trace);
        spdlog::flush_on(spdlog::level::warn);

        spdlog::info(
            "CINEMA_BUILD product=OCinema version={} api={} runtime={} skse={} revision={} build={} fingerprint={} blueprint={} legacy={} commonlib={} vcpkg={}",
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

    void ConnectAll()
    {
        OCinema::Settings::GetSingleton().Load();
        if (!OCinema::Settings::GetSingleton().Enabled()) {
            spdlog::info("OCINEMA status=INACTIVE reason=DISABLED_BY_SETTINGS");
            return;
        }
        const bool cinema = OCinema::CinemaClient::GetSingleton().Connect();
        const bool ostim = OCinema::OStimBridge::GetSingleton().Connect();
        spdlog::info("OCINEMA status={} cinemaApi={} ostimApi={}",
            cinema && ostim ? "ACTIVE" : "INACTIVE",
            cinema ? 1 : 0,
            ostim ? 1 : 0);
    }

    void OnMessage(SKSE::MessagingInterface::Message* message)
    {
        if (!message) return;
        using Message = SKSE::MessagingInterface;
        switch (message->type) {
        case Message::kPostPostLoad:
            ConnectAll();
            break;
        case Message::kDataLoaded:
            ConnectAll();
            OCinema::OStimBridge::GetSingleton().RefreshExistingThread();
            break;
        case Message::kPreLoadGame:
        case Message::kNewGame:
            OCinema::OStimBridge::GetSingleton().OnWorldBoundary();
            break;
        case Message::kPostLoadGame:
            OCinema::OStimBridge::GetSingleton().RefreshExistingThread();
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
        spdlog::critical("Unsupported runtime. OCinema only supports Skyrim SE 1.5.97.0 in this build.");
        return false;
    }

    const auto messaging = SKSE::GetMessagingInterface();
    if (!messaging || !messaging->RegisterListener("SKSE", OnMessage)) {
        spdlog::critical("OCINEMA SKSE messaging registration failed");
        return false;
    }

    spdlog::info("OCINEMA_READY optionalAddon=1 defaultOStimMode=ORBIT free=CINEMA drone=CINEMA orbitSemantics=RMB_MMB_POINTER_HYBRID+LEFT_HAND nativeOStim=FILTERED_DIRECT_REPLAY wasdToggle=TAB_CAMERA_OSTIM_NAV select=F shiftF=RETIRED");
    return true;
}
