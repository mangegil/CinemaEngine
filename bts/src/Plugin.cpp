#include <BuildIdentity.h>

#include "Interop/CinemaClient.h"
#include "UI/BehindTheSceneMenu.h"

#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

namespace
{
    constexpr REL::Version kTargetRuntime{ 1, 5, 97, 0 };

    void InitializeLog()
    {
        const auto logDirectory = SKSE::log::log_directory();
        if (!logDirectory) SKSE::stl::report_and_fail("BehindTheScene: SKSE log directory is unavailable.");
        const auto logPath = *logDirectory / "BehindTheScene.log";
        auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(logPath.string(), true);
        auto logger = std::make_shared<spdlog::logger>("BehindTheScene", std::move(sink));
        spdlog::set_default_logger(std::move(logger));
        spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");
        spdlog::set_level(spdlog::level::trace);
        spdlog::flush_on(spdlog::level::debug);
        spdlog::info(
            "CINEMA_BUILD product=BehindTheScene version={} api={} runtime={} skse={} revision={} build={} fingerprint={} blueprint={} legacy={} commonlib={} vcpkg={}",
            CinemaBTSBuild::kProductVersion, CinemaBTSBuild::kApiAbi, CinemaBTSBuild::kSkyrimRuntime,
            CinemaBTSBuild::kSkseRuntime, CinemaBTSBuild::kSourceRevision, CinemaBTSBuild::kBuildId,
            CinemaBTSBuild::kSourceFingerprint, CinemaBTSBuild::kBlueprint, CinemaBTSBuild::kLegacyEvidence,
            CinemaBTSBuild::kCommonLib, CinemaBTSBuild::kVcpkgBaseline);
    }

    void OnMessage(SKSE::MessagingInterface::Message* message)
    {
        if (!message) return;
        using Message = SKSE::MessagingInterface;
        switch (message->type) {
        case Message::kPostPostLoad:
            (void)BTS::Interop::CinemaClient::GetSingleton().Connect();
            break;
        case Message::kDataLoaded:
            BTS::UI::BehindTheSceneMenu::Register();
            // Retry after all game data is live in case DLL ordering delayed the
            // public export during PostPostLoad.
            (void)BTS::Interop::CinemaClient::GetSingleton().Connect();
            spdlog::info("M1_BTS_READY uiShell=1 publicCinemaHandoff={}", BTS::Interop::CinemaClient::GetSingleton().Connected());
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
        spdlog::critical("Unsupported runtime. BehindTheScene M1-R010A-OC-A0 only supports Skyrim SE 1.5.97.0.");
        return false;
    }
    const auto messaging = SKSE::GetMessagingInterface();
    if (!messaging || !messaging->RegisterListener("SKSE", OnMessage)) {
        spdlog::critical("M1_BTS messaging registration failed");
        return false;
    }
    return true;
}
