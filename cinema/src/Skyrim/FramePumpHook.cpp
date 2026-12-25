#include "Skyrim/FramePumpHook.h"

#include "Diagnostics/Trace.h"
#include "Runtime/MainThreadEventPump.h"
#include "Host/CinemaTFCHost.h"
#include "Control/ActorControlRuntime.h"
#include "Control/ActorPoseRuntime.h"
#include "Control/PoseBreastAuthorityPolicy.h"
#include "Control/AnimationPlayerRuntime.h"
#include "Control/ActorBehaviorRuntime.h"
#include "Control/ActorMovementPolicy.h"
#include "Skyrim/ActorInteractionBridge.h"
#include "Compat/SmoothCamCompat.h"
#include "Compat/FreeFlyCamAdapter.h"
#include "Runtime/RuntimeCoordinator.h"

#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <array>
#include <exception>

namespace Cinema::Skyrim
{
    namespace
    {
        constexpr REL::Version kTargetRuntime{ 1, 5, 97, 0 };
        constexpr std::ptrdiff_t kMainLoopUpdateCallOffset = 0x11F;
        std::atomic<bool> g_installed{ false };
        std::atomic<bool> g_postFrameSyncInstalled{ false };
        std::atomic<bool> g_playerUpdateObserverInstalled{ false };
        std::atomic<bool> g_playerUpdateObservedThisMain{ false };
        std::atomic_bool g_packageObserverInstalled{},g_playerPackageObservedThisMain{};
        std::atomic_uint g_playerPackageInFlight{};
        SKSE::Trampoline g_packageObserverTrampoline{"Cinema Furniture Package Observer"};
        std::atomic<std::uint64_t> g_playerHeartbeatCount{ 0 };
        std::atomic<std::uint64_t> g_tfcPlayerTravelUpdateCount{ 0 };
        std::atomic<bool> g_nativeActorUpdateUnavailableLogged{ false };
        thread_local bool g_syntheticPlayerHeartbeat = false;
        std::atomic<bool> g_threadViolationLogged{ false };
        LARGE_INTEGER g_qpcFrequency{};
        LARGE_INTEGER g_qpcLast{};
        struct NativeCameraReturn final
        {
            bool armed{},firstPerson{},temporaryFlip{};
            std::uint32_t nativeFrames{},lastActionFrame{},healthy{},stage{},exitAttempts{};
            std::uint64_t beganMs{},lastExitAttemptMs{};
        };
        NativeCameraReturn g_nativeCameraReturn{};

        [[nodiscard]] bool FinitePoint(const RE::NiPoint3& p) noexcept
        {return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);}
        [[nodiscard]] RE::NiCamera* FindLiveRenderCamera(RE::NiAVObject* object) noexcept
        {
            if(!object)return nullptr;
            if(auto* view=netimmerse_cast<RE::NiCamera*>(object))return view;
            if(auto* node=object->AsNode())
                for(auto& child:node->GetChildren())
                    if(auto* view=FindLiveRenderCamera(child.get()))return view;
            return nullptr;
        }

        [[nodiscard]] float SampleRealtimeDelta() noexcept
        {
            LARGE_INTEGER now{};
            if (g_qpcFrequency.QuadPart <= 0 || !::QueryPerformanceCounter(&now)) {
                return 1.0F / 60.0F;
            }
            if (g_qpcLast.QuadPart <= 0) {
                g_qpcLast = now;
                return 1.0F / 60.0F;
            }
            const auto ticks = now.QuadPart - g_qpcLast.QuadPart;
            g_qpcLast = now;
            if (ticks <= 0) return 1.0F / 1000.0F;
            const double seconds = static_cast<double>(ticks) / static_cast<double>(g_qpcFrequency.QuadPart);
            // Clamp stalls/load spikes so camera smoothing cannot teleport after
            // a debugger break, loading hitch, or long blocked frame.
            return static_cast<float>(std::clamp(seconds, 0.001, 0.100));
        }

        [[nodiscard]] std::uintptr_t DecodeRelativeCallTarget(std::uintptr_t callsite) noexcept
        {
            std::int32_t displacement = 0;
            std::memcpy(&displacement, reinterpret_cast<const void*>(callsite + 1), sizeof(displacement));
            return callsite + 5 + static_cast<std::intptr_t>(displacement);
        }

        [[nodiscard]] bool IsExecutableAddress(std::uintptr_t address) noexcept
        {
            MEMORY_BASIC_INFORMATION info{};
            if (::VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) == 0) {
                return false;
            }
            if (info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) != 0 || (info.Protect & PAGE_NOACCESS) != 0) {
                return false;
            }
            constexpr DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
            return (info.Protect & executable) != 0;
        }

        template<unsigned Index> struct PlayerPackageObservationHook final
        {
            static void Thunk(RE::AIProcess* process,RE::Actor* actor)
            {
                const bool player=actor&&actor->IsPlayerRef();
                if(player){
                    g_playerPackageInFlight.fetch_add(1,std::memory_order_acq_rel);
                    g_playerPackageObservedThisMain.store(true,std::memory_order_release);
                }
                Original(process,actor); // never suppress an engine/NPC update
                if(player)g_playerPackageInFlight.fetch_sub(1,std::memory_order_acq_rel);
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };
        bool InstallPlayerPackageObserver() noexcept
        {
            if(g_packageObserverInstalled.load(std::memory_order_acquire))return true;
            // SE Actor AI (36356), alive/dead branches, both call the same
            // AIProcess package dispatcher (38150). Observe both original calls.
            REL::Relocation<std::uintptr_t> actorAI{REL::ID(36356)},packageUpdate{REL::ID(38150)};
            const std::array<std::uintptr_t,2> sites{actorAI.address()+0x54A,actorAI.address()+0x64D};
            std::array<std::array<std::uint8_t,5>,2> original{};
            for(std::size_t i=0;i<sites.size();++i){
                std::memcpy(original[i].data(),reinterpret_cast<const void*>(sites[i]),5);
                if(original[i][0]!=0xE8||DecodeRelativeCallTarget(sites[i])!=packageUpdate.address()||!IsExecutableAddress(packageUpdate.address())){
                    spdlog::error("M1_ACTOR_INTERACTION packageObserver=UNAVAILABLE site={} reason=NATIVE_CALL_GUARD furnitureOnly=1",i);return false;
                }
            }
            try{
                g_packageObserverTrampoline.create(64);
                PlayerPackageObservationHook<0>::Original=g_packageObserverTrampoline.write_call<5>(sites[0],PlayerPackageObservationHook<0>::Thunk);
                PlayerPackageObservationHook<1>::Original=g_packageObserverTrampoline.write_call<5>(sites[1],PlayerPackageObservationHook<1>::Thunk);
            }catch(const std::exception& error){
                for(std::size_t i=0;i<sites.size();++i)REL::safe_write(sites[i],original[i].data(),5);
                spdlog::error("M1_ACTOR_INTERACTION packageObserver=UNAVAILABLE reason={} furnitureOnly=1",error.what());return false;
            }
            (void)ActorInteractionBridge::InstallFurniturePackageGuard();
            g_packageObserverInstalled.store(true,std::memory_order_release);
            spdlog::info("M1_ACTOR_INTERACTION packageObserver=READY actorAI=36356 packageUpdate=38150 callsites=2 originalChain=1 npcUnchanged=1");
            return true;
        }

        struct PlayerUpdateObservationHook final
        {
            static void Thunk(RE::PlayerCharacter* player, float delta)
            {
                g_playerUpdateObservedThisMain.store(true, std::memory_order_release);
                // R45P5ZB: synthetic Animated Object heartbeats are only for
                // runtime hooks chained above Cinema. Do not enter Skyrim's
                // native PlayerCharacter::Update while native TFC owns camera
                // state; that path can mutate/retire FreeCamera session state.
                if (g_syntheticPlayerHeartbeat) return;
                // If Main itself updates the owned furniture Player, retain
                // its native call once and scope only its camera handoff.
                // The missing-only driver below will then stay disabled.
                auto& behavior=Cinema::Control::ActorBehaviorRuntime::GetSingleton();
                auto& host=Cinema::Host::CinemaTFCHost::GetSingleton();
                const auto scope=behavior.PlayerFurnitureNeedsNativeUpdate()?host.BeginActorInteraction():0;
                Original(player, delta);
                host.EndActorInteraction(scope);
            }
            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        struct MainUpdateCallHook final
        {
            static void Thunk(RE::Main* main)
            {
                g_playerUpdateObservedThisMain.store(false, std::memory_order_release);
                g_playerPackageObservedThisMain.store(false,std::memory_order_release);
                Original(main);

                const auto currentThread = ::GetCurrentThreadId();
                const auto expectedThread = main ? main->threadID : 0u;
                if (!main || expectedThread == 0 || currentThread != expectedThread) {
                    if (!g_threadViolationLogged.exchange(true, std::memory_order_relaxed)) {
                        Cinema::Diagnostics::TracePumpThreadViolation(currentThread, expectedThread);
                    }
                    return;
                }

                auto& pump = Cinema::Runtime::MainThreadEventPump::GetSingleton();
                // Do not use BSTimer::realTimeDelta here. R010L runtime proved it
                // becomes 0.0 while the game is paused, so camera input was still
                // consumed but Orbit/Drone integrated with dt=0 and could not move.
                const float realDt = SampleRealtimeDelta();

                // R45P5ZB: native FreeCamera can skip PlayerCharacter::Update
                // even though external runtime hooks attached to that vfunc still
                // need a cadence. Invoke the current vtable chain only when Skyrim
                // skipped the player this frame, then stop the synthetic chain at
                // Cinema's observer before native PlayerCharacter::Update executes.
                const bool playerUpdated =
                    g_playerUpdateObservedThisMain.load(std::memory_order_acquire);

                // R45B2F: TFC skips native PlayerCharacter::Update entirely.
                // That protects the free-camera host, but also starves Player
                // Travel's native AI pathing/locomotion. Drive the native Actor
                // base update instead, precisely once, only when Cinema owns
                // an AI-driven Player Travel and Main did not update Player.
                // Never call PlayerCharacter::Update's native body in TFC.
                if(g_playerUpdateObserverInstalled.load(std::memory_order_acquire)&&
                   g_packageObserverInstalled.load(std::memory_order_acquire)&&
                   g_playerPackageInFlight.load(std::memory_order_acquire)==0U&&
                   Cinema::Control::ActorInteractionPolicy::NeedsFurnitureDriver(playerUpdated,
                       Cinema::Host::CinemaTFCHost::GetSingleton().OwnsNativeTfc(),
                       Cinema::Control::ActorBehaviorRuntime::GetSingleton().PlayerFurnitureNeedsNativeUpdate())){
                    Cinema::Skyrim::ActorInteractionBridge::UpdatePlayerFurniture(RE::PlayerCharacter::GetSingleton(),realDt,
                        g_playerPackageObservedThisMain.load(std::memory_order_acquire));
                } else if (g_playerUpdateObserverInstalled.load(std::memory_order_acquire) &&
                    Cinema::Control::ActorMovementPolicy::NeedsTfcPlayerTravelUpdate(
                        playerUpdated,
                        Cinema::Host::CinemaTFCHost::GetSingleton().OwnsNativeTfc(),
                        Cinema::Control::ActorBehaviorRuntime::GetSingleton().PlayerTravelNeedsNativeUpdate())) {
                    constexpr std::size_t kActorUpdateSlot = 0x0AD;
                    static REL::Relocation<std::uintptr_t> actorVtable{ RE::VTABLE_Actor[0] };
                    auto* player = RE::PlayerCharacter::GetSingleton();
                    const auto* vfuncs = reinterpret_cast<const std::uintptr_t*>(actorVtable.address());
                    if (player && vfuncs && IsExecutableAddress(vfuncs[kActorUpdateSlot]) &&
                        std::isfinite(realDt) && realDt > 0.0F) {
                        using NativeActorUpdate = void(RE::Actor*,float);
                        const auto nativeUpdate = reinterpret_cast<NativeActorUpdate*>(vfuncs[kActorUpdateSlot]);
                        nativeUpdate(player,std::clamp(realDt,0.0F,0.1F));
                        const auto count = g_tfcPlayerTravelUpdateCount.fetch_add(1,std::memory_order_relaxed)+1U;
                        if(count<=8U || count%300U==0U)spdlog::info("M1_ACTOR_TRAVEL player=00000014 update=NATIVE_ACTOR_BASE count={} dt={:.4f} tfcOwned=1 skippedPlayerNativeUpdate=1 cameraHostPreserved=1",count,realDt);
                    } else if (!g_nativeActorUpdateUnavailableLogged.exchange(true,std::memory_order_relaxed)) {
                        spdlog::error("M1_ACTOR_TRAVEL player=00000014 update=NATIVE_ACTOR_BASE_UNAVAILABLE fallback=NONE cameraPreserved=1");
                    }
                }
                if (g_playerUpdateObserverInstalled.load(std::memory_order_acquire) &&
                    Cinema::Host::CinemaTFCHost::GetSingleton().OwnsNativeTfc() &&
                    Cinema::Control::ActorPoseRuntime::GetSingleton().AnimatedObjectsEnabled() &&
                    !playerUpdated) {
                    if (auto* player = RE::PlayerCharacter::GetSingleton()) {
                        g_syntheticPlayerHeartbeat = true;
                        player->Update(realDt);
                        g_syntheticPlayerHeartbeat = false;
                        const auto heartbeat =
                            g_playerHeartbeatCount.fetch_add(1, std::memory_order_relaxed) + 1U;
                        if (heartbeat <= 8U || (heartbeat % 300U) == 0U) {
                            spdlog::info(
                                "M1_ANIMATED_OBJECT heartbeat=PLAYER_UPDATE_HOOK_CHAIN count={} dt={:.4f} nativeObserved=0 tfcOwned=1 nativePlayerUpdate=BLOCKED policy=MISSING_ONLY_EXTERNAL_HOOKS",
                                heartbeat, realDt);
                        }
                    }
                }

                // R45P4X: final Head Only handoff is intentionally outside
                // the dead Cinema session. Phase A clears Cinema's positional
                // writer during pump.Tick on frame N while keeping the native
                // graph suppressed. Only after completed vanilla Main::Update
                // frames may Phase B return graph/TDM ownership.
                Cinema::Control::ActorControlRuntime::GetSingleton()
                    .TickDeferredTerminalHeadtrack(realDt);

                // R45P4W: final Animation Player reset is intentionally outside
                // the dead Cinema session. Release() arms the transaction during
                // pump.Tick on frame N; this call cannot see it until frame N+1,
                // after one complete vanilla Main::Update has already finished.
                Cinema::Control::AnimationPlayerRuntime::GetSingleton()
                    .TickDeferredTerminalReset(realDt);

                // R45B3J: the previous native Main update has just rebuilt
                // the Player/ThirdPerson scene after Cinema stopped TFC.
                // Observe/recover here, never within a TFC End callback.
                FramePumpHook::TickDeferredNativeCameraExit();
                if (!pump.Tick(realDt, currentThread)) {
                    if (!g_threadViolationLogged.exchange(true, std::memory_order_relaxed)) {
                        Cinema::Diagnostics::TracePumpThreadViolation(currentThread, pump.Snapshot().mainThreadId);
                    }
                    return;
                }
                Cinema::Diagnostics::TracePumpTick(pump.Snapshot(), realDt);
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
        };

        struct PostFrameSyncCallHook final
        {
            static void Thunk(RE::Main* main)
            {
                // R45P5ZQ: after the complete live Main/FSMP wrapper, enforce
                // only New Pose breast worlds. This also runs after the paused
                // FSMP FrameEvent writeTransform(), not just vanilla Main.
                Cinema::Control::PoseBreastAuthority::ChainThenFinalize(
                    [&] { Original(main); },
                    [] {
                        Cinema::Control::ActorPoseRuntime::GetSingleton()
                            .TickPostPhysicsPresentation();
                    });
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
        };
    }

    void FramePumpHook::CancelNativeCameraExit() noexcept
    {
        if(g_nativeCameraReturn.armed)
            spdlog::info("M1_CAMERA_EXIT_RECOVERY result=CANCEL reason=NEW_SESSION_OR_FOREIGN_CAMERA corrections={} frames={}",
                g_nativeCameraReturn.stage,g_nativeCameraReturn.nativeFrames);
        g_nativeCameraReturn={};
    }
    void FramePumpHook::ArmNativeCameraExit(bool restoreFirstPerson) noexcept
    {
        auto* camera=RE::PlayerCamera::GetSingleton();
        auto* player=RE::PlayerCharacter::GetSingleton();
        if(!camera||!player)return;
        // The target camera may still be FreeCamera or the Player model may
        // be transiently unavailable at the time of native End. Neither is a
        // reason to silently discard an interaction-owned recovery request.
        g_nativeCameraReturn={};
        g_nativeCameraReturn.armed=true;
        g_nativeCameraReturn.firstPerson=restoreFirstPerson;
        g_nativeCameraReturn.beganMs=::GetTickCount64();
        spdlog::info("M1_CAMERA_EXIT_RECOVERY state=ARMED preferred={} afterInteraction=1 nativeTfc={} playerLoaded={} player=00000014 playerCell={:08X} playerPos=({:.2f},{:.2f},{:.2f}) phase=PRE_NATIVE_END correction=DEFERRED_NO_TELEPORT",
            restoreFirstPerson?"FIRSTPERSON":"THIRDPERSON",camera->IsInFreeCameraMode(),
            player->Is3DLoaded(),player->GetParentCell()?player->GetParentCell()->GetFormID():0U,
            player->GetPositionX(),player->GetPositionY(),player->GetPositionZ());
    }
    void FramePumpHook::TickDeferredNativeCameraExit() noexcept
    {
        auto& tx=g_nativeCameraReturn;
        if(!tx.armed)return;
        const auto now=::GetTickCount64();
        if(now-tx.beganMs>10000ULL||tx.nativeFrames>=600){
            spdlog::warn("M1_CAMERA_EXIT_RECOVERY result=UNVERIFIED reason=TIMEOUT stage={} samples={} nativeCorrectionOnly=1",
                tx.stage,tx.nativeFrames);
            tx={};return;
        }
        auto* camera=RE::PlayerCamera::GetSingleton();
        auto* player=RE::PlayerCharacter::GetSingleton();
        const auto runtime=Runtime::MainThreadEventPump::GetSingleton().Snapshot().runtime;
        if(!camera||!player){CancelNativeCameraExit();return;}
        // R45B3K: FreeCamera is expected while the End transaction is
        // pending. Never cancel the observation before the native host yields.
        // If a foreign FreeCamera remains active after terminal cleanup, do
        // not force it into a different mode.
        if(runtime.state==Runtime::SessionState::Closing||
           runtime.state==Runtime::SessionState::Faulted)return;
        if(runtime.state!=Runtime::SessionState::Idle){
            CancelNativeCameraExit();return;
        }
        if(camera->IsInFreeCameraMode()){
            const auto& flags=player->GetPlayerRuntimeData().playerFlags;
            const bool posture=static_cast<unsigned>(player->GetSitSleepState())!=0U||
                static_cast<bool>(flags.aiControlledToPos)||
                static_cast<bool>(flags.aiControlledFromPos);
            auto& ffc=Compat::FreeFlyCamAdapter::GetSingleton();
            const bool eligible=CameraReturnPolicy::MayRetryNativeFree(true,true,
                player->Is3DLoaded(),posture,ffc.ExternalActive(),
                Compat::SmoothCamCompat::GetSingleton().CameraControlOwned(),tx.exitAttempts);
            if(tx.exitAttempts==0U&&now-tx.beganMs>=1000ULL&&tx.stage==0U){
                tx.stage=5U;
                spdlog::warn("M1_CAMERA_EXIT_RECOVERY state=WAIT_NATIVE_EXIT nativeTfc=1 posture={} actorToPos={} actorFromPos={} elapsedMs={} retryEligible={}",
                    static_cast<unsigned>(player->GetSitSleepState()),
                    static_cast<bool>(flags.aiControlledToPos),
                    static_cast<bool>(flags.aiControlledFromPos),now-tx.beganMs,eligible);
            }
            if(!eligible||now-tx.beganMs<800ULL||
                (tx.exitAttempts>0U&&now-tx.lastExitAttemptMs<650ULL))return;
            ++tx.exitAttempts;tx.lastExitAttemptMs=now;
            if(tx.exitAttempts==1U){
                // A native FreeCamera-state End ACK was already observed but
                // gameplay state never committed. Retry the same native exit
                // once, never while seated or after a foreign camera takeover.
                const bool previous=ffc.CinemaLifecycleOwned();
                if(!previous)ffc.SetCinemaLifecycleOwnership(true);
                camera->ToggleFreeCameraMode(false);
                if(!previous)ffc.SetCinemaLifecycleOwnership(false);
                spdlog::warn("M1_CAMERA_EXIT_RECOVERY action=RETRY_NATIVE_TFC_EXIT attempt=1 nativeStillFree={} playerPosture={} thirdPartyFree=0 playerTeleport=0",
                    camera->IsInFreeCameraMode(),static_cast<unsigned>(player->GetSitSleepState()));
            }else{
                if(tx.firstPerson)(void)camera->ForceFirstPerson();
                else (void)camera->ForceThirdPerson();
                spdlog::warn("M1_CAMERA_EXIT_RECOVERY action=FORCE_NATIVE_GAMEPLAY_STATE attempt=2 nativeStillFree={} desired={} playerTeleport=0",
                    camera->IsInFreeCameraMode(),tx.firstPerson?"FIRSTPERSON":"THIRDPERSON");
            }
            return;
        }
        if(tx.stage==5U)tx.stage=0U;
        if(!player->Is3DLoaded())return; // transient cell transfer
        const auto* native=camera->currentState.get();
        if(!native)return;
        const auto id=static_cast<unsigned>(native->id);
        if(!CameraReturnPolicy::NativeReturnState(id)){
            spdlog::info("M1_CAMERA_EXIT_RECOVERY result=HANDOFF reason=OTHER_NATIVE_MODE cameraState={} noForce=1",id);
            tx={};return;
        }
        ++tx.nativeFrames;
        if(tx.nativeFrames<=2)return; // two full vanilla Main updates
        if(!CameraReturnPolicy::MayInspect(true,false,player->Is3DLoaded(),
            static_cast<unsigned>(player->GetSitSleepState())!=0U,
            Compat::SmoothCamCompat::GetSingleton().CameraControlOwned())){
            if(tx.nativeFrames==3||tx.nativeFrames%120==0)
                spdlog::info("M1_CAMERA_EXIT_RECOVERY state=WAIT_NATIVE_POSTURE nativeState={} posture={} cameraLease={} frames={}",
                    id,static_cast<unsigned>(player->GetSitSleepState()),
                    Compat::SmoothCamCompat::GetSingleton().CameraControlOwned(),tx.nativeFrames);
            return;
        }
        const auto playerPos=player->GetPosition();
        RE::NiPoint3 cameraPos{};
        camera->currentState->GetTranslation(cameraPos);
        const bool finite=FinitePoint(playerPos)&&FinitePoint(cameraPos);
        const bool nativeSevere=finite&&(
            CameraReturnPolicy::SevereDrift(playerPos.x,playerPos.y,playerPos.z,
                cameraPos.x,cameraPos.y,cameraPos.z)||
            CameraReturnPolicy::BelowPlayerFloor(playerPos.z,cameraPos.z));
        const auto* render=FindLiveRenderCamera(camera->cameraRoot.get());
        const auto renderPos=render?render->world.translate:cameraPos;
        const bool renderValid=render&&FinitePoint(renderPos);
        const bool renderSevere=renderValid&&(
            CameraReturnPolicy::SevereDrift(playerPos.x,playerPos.y,playerPos.z,
                renderPos.x,renderPos.y,renderPos.z)||
            CameraReturnPolicy::BelowPlayerFloor(playerPos.z,renderPos.z));
        const bool severe=nativeSevere||renderSevere;
        const bool preferred=CameraReturnPolicy::IsPreferred(id,tx.firstPerson);
        if(tx.nativeFrames<=4||tx.stage!=0&&tx.nativeFrames==tx.lastActionFrame+1U||tx.nativeFrames%90==0)
            spdlog::info("M1_CAMERA_EXIT_RECOVERY state=SAMPLE frame={} stage={} preferred={} cameraState={} nativePos=({:.2f},{:.2f},{:.2f}) renderPos=({:.2f},{:.2f},{:.2f}) playerPos=({:.2f},{:.2f},{:.2f}) nativeValid={} renderValid={} nativeSevere={} renderSevere={} cameraTarget={:08X}",
                tx.nativeFrames,tx.stage,tx.firstPerson?"FIRSTPERSON":"THIRDPERSON",id,
                cameraPos.x,cameraPos.y,cameraPos.z,
                renderPos.x,renderPos.y,renderPos.z,
                playerPos.x,playerPos.y,playerPos.z,finite,renderValid,nativeSevere,renderSevere,
                camera->cameraTarget.get()?camera->cameraTarget.get()->GetFormID():0U);
        // No render sample is not evidence of a bad camera. If the native
        // state is already healthy, observe and report; do not blindly flip POV.
        if(finite&&preferred&&!nativeSevere&&!renderValid){
            if(tx.nativeFrames>=12U){
                spdlog::warn("M1_CAMERA_EXIT_RECOVERY result=UNVERIFIED reason=RENDER_CAMERA_UNAVAILABLE nativeHealthy=1 mutation=0");
                tx={};
            }
            return;
        }
        if(!finite){
            if(tx.nativeFrames>=30U){
                spdlog::warn("M1_CAMERA_EXIT_RECOVERY result=UNVERIFIED reason=NATIVE_CAMERA_POSITION_INVALID mutation=0");
                tx={};
            }
            return;
        }
        if(finite&&renderValid&&preferred&&!severe){
            if(++tx.healthy>=3U){
                spdlog::info("M1_CAMERA_EXIT_RECOVERY result=VERIFIED preferred={} samples={} correctionStage={} noActorTeleport=1",
                    tx.firstPerson?"FIRSTPERSON":"THIRDPERSON",tx.nativeFrames,tx.stage);
                tx={};
            }
            return;
        }
        tx.healthy=0;
        if(tx.nativeFrames-tx.lastActionFrame<4U)return;
        // Repair only a stale, interaction-owned native camera. Prefer the
        // engine's own third-person refresh before any camera-mode reset.
        if(tx.stage==0U){
            if(preferred&&!tx.firstPerson){
                const auto state=static_cast<unsigned>(player->AsActorState()->GetWeaponState());
                camera->UpdateThirdPerson(state!=0U);
                spdlog::warn("M1_CAMERA_EXIT_RECOVERY action=NATIVE_THIRDPERSON_REFRESH cameraState={} weaponState={} severeDrift={} actorPositionWrite=0",
                    id,state,severe);
            }else{
                if(tx.firstPerson)(void)camera->ForceFirstPerson();
                else (void)camera->ForceThirdPerson();
                spdlog::warn("M1_CAMERA_EXIT_RECOVERY action=RESTORE_PREFERRED_NATIVE_STATE cameraState={} target={} actorPositionWrite=0",
                    id,tx.firstPerson?"FIRSTPERSON":"THIRDPERSON");
            }
            tx.stage=1U;tx.lastActionFrame=tx.nativeFrames;return;
        }
        if(tx.stage==1U){
            if(tx.firstPerson)(void)camera->ForceFirstPerson();
            else (void)camera->ForceThirdPerson();
            tx.stage=2U;tx.lastActionFrame=tx.nativeFrames;
            spdlog::warn("M1_CAMERA_EXIT_RECOVERY action=FORCE_PREFERRED_ONCE currentState={} target={} stillSevere={} actorPositionWrite=0",
                id,tx.firstPerson?"FIRSTPERSON":"THIRDPERSON",severe);
            return;
        }
        if(tx.stage==2U){
            // Last bounded native reinitialization, only when the saved POV
            // still has a severe world-position mismatch. Do not touch actors.
            if(!severe||!preferred){return;}
            if(tx.firstPerson)(void)camera->ForceThirdPerson();
            else (void)camera->ForceFirstPerson();
            tx.stage=3U;tx.lastActionFrame=tx.nativeFrames;
            spdlog::warn("M1_CAMERA_EXIT_RECOVERY action=NATIVE_MODE_REINITIALIZE_STEP1 cameraState={} desired={} actorPositionWrite=0",
                id,tx.firstPerson?"FIRSTPERSON":"THIRDPERSON");
            return;
        }
        if(tx.stage==3U){
            if(tx.firstPerson)(void)camera->ForceFirstPerson();
            else (void)camera->ForceThirdPerson();
            tx.stage=4U;tx.lastActionFrame=tx.nativeFrames;
            spdlog::warn("M1_CAMERA_EXIT_RECOVERY action=NATIVE_MODE_REINITIALIZE_STEP2 target={} actorPositionWrite=0",
                tx.firstPerson?"FIRSTPERSON":"THIRDPERSON");
            return;
        }
        if(tx.stage==4U&&tx.nativeFrames-tx.lastActionFrame>=16U){
            spdlog::warn("M1_CAMERA_EXIT_RECOVERY result=UNVERIFIED reason=NATIVE_RESET_INSUFFICIENT currentState={} severeDrift={} noFurtherMutation=1",
                id,severe);
            tx={};
        }
    }

    bool FramePumpHook::Install() noexcept
    {
        if (g_installed.load(std::memory_order_acquire)) {
            return true;
        }

        if (REL::Module::get().version() != kTargetRuntime) {
            spdlog::critical("REL-PUMP-01 FAIL reason=runtime-mismatch");
            return false;
        }

        // Proven 1.5.97 main-loop site: MainLoop (ID 35551) + 0x11F calls Main::Update (ID 35565).
        // This is the same callsite family used by established Skyrim frame hooks, but Cinema validates
        // the live instruction before chaining it.
        REL::Relocation<std::uintptr_t> mainLoop{ REL::VariantID(35551, 36544, 0x05B6D70) };
        REL::Relocation<std::uintptr_t> vanillaMainUpdate{ REL::VariantID(35565, 36564, 0x05BAB10) };
        const auto callsite = mainLoop.address() + kMainLoopUpdateCallOffset;

        const auto opcode = *reinterpret_cast<const std::uint8_t*>(callsite);
        if (opcode != 0xE8) {
            spdlog::critical("REL-PUMP-01 FAIL reason=opcode-guard callsite=0x{:X} expected=E8 actual={:02X}", callsite, opcode);
            return false;
        }

        const auto previousTarget = DecodeRelativeCallTarget(callsite);
        if (!IsExecutableAddress(previousTarget)) {
            spdlog::critical("REL-PUMP-01 FAIL reason=target-not-executable callsite=0x{:X} target=0x{:X}", callsite, previousTarget);
            return false;
        }

        const bool chained = previousTarget != vanillaMainUpdate.address();
        if (!::QueryPerformanceFrequency(&g_qpcFrequency) || g_qpcFrequency.QuadPart <= 0) {
            spdlog::critical("REL-PUMP-01 FAIL reason=qpc-unavailable");
            return false;
        }
        g_qpcLast = {};

        SKSE::AllocTrampoline(14);
        auto& trampoline = SKSE::GetTrampoline();
        MainUpdateCallHook::Original = trampoline.write_call<5>(callsite, MainUpdateCallHook::Thunk);

        g_installed.store(true, std::memory_order_release);
        Cinema::Diagnostics::TracePumpInstall(callsite, vanillaMainUpdate.address(), previousTarget, chained);
        return true;
    }

    bool FramePumpHook::InstallPlayerUpdateObserver() noexcept
    {
        if (g_playerUpdateObserverInstalled.load(std::memory_order_acquire)) return true;
        if (REL::Module::get().version() != kTargetRuntime) return false;

        REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_PlayerCharacter[0] };
        constexpr std::size_t kUpdateSlot = 0x0AD;
        const auto table = reinterpret_cast<const std::uintptr_t*>(vtable.address());
        if (!table || !IsExecutableAddress(table[kUpdateSlot])) {
            spdlog::critical("REL-PUMP-PLAYER FAIL reason=update-slot-invalid slot=0x{:X}", kUpdateSlot);
            return false;
        }

        PlayerUpdateObservationHook::Original =
            vtable.write_vfunc(kUpdateSlot, PlayerUpdateObservationHook::Thunk);
        g_playerUpdateObserverInstalled.store(true, std::memory_order_release);
        (void)InstallPlayerPackageObserver();
        spdlog::info(
            "REL-PUMP-PLAYER PASS slot=0x{:X} policy=OBSERVE_NATIVE+MISSING_ONLY_TFC_HEARTBEAT chain=1",
            kUpdateSlot);
        return true;
    }

    bool FramePumpHook::IsPlayerPackageUpdateObserverInstalled() noexcept
    {return g_packageObserverInstalled.load(std::memory_order_acquire);}

    bool FramePumpHook::InstallPostFrameSync() noexcept
    {
        if (g_postFrameSyncInstalled.load(std::memory_order_acquire)) {
            return true;
        }

        if (REL::Module::get().version() != kTargetRuntime) {
            spdlog::critical("REL-PUMP-02 FAIL reason=runtime-mismatch");
            return false;
        }

        // Re-hook the proven MainLoop -> Main::Update call site late.
        // The current live target is chained rather than replaced, making this
        // the outer reference-breast finalization boundary regardless of whether FSMP wrapped
        // Cinema's earlier pump hook or Cinema's pump wrapped FSMP.
        REL::Relocation<std::uintptr_t> mainLoop{
            REL::VariantID(35551, 36544, 0x05B6D70)
        };
        const auto callsite =
            mainLoop.address() +
            kMainLoopUpdateCallOffset;

        const auto opcode =
            *reinterpret_cast<const std::uint8_t*>(callsite);
        if (opcode != 0xE8) {
            spdlog::critical(
                "REL-PUMP-02 FAIL reason=opcode-guard callsite=0x{:X} expected=E8 actual={:02X}",
                callsite,
                opcode);
            return false;
        }

        const auto previousTarget =
            DecodeRelativeCallTarget(callsite);
        if (!IsExecutableAddress(previousTarget)) {
            spdlog::critical(
                "REL-PUMP-02 FAIL reason=target-not-executable callsite=0x{:X} target=0x{:X}",
                callsite,
                previousTarget);
            return false;
        }

        SKSE::AllocTrampoline(14);
        auto& trampoline = SKSE::GetTrampoline();
        PostFrameSyncCallHook::Original =
            trampoline.write_call<5>(
                callsite,
                PostFrameSyncCallHook::Thunk);

        g_postFrameSyncInstalled.store(
            true,
            std::memory_order_release);
        spdlog::info(
            "REL-PUMP-02 PASS stage=DATA_LOADED boundary=LATE_REFERENCE_BREAST_WORLD callsite=0x{:X} previousTarget=0x{:X} contract=CHAIN_FIRST_THEN_REFERENCE_BREAST_WORLD_ONLY",
            callsite,
            previousTarget);
        return true;
    }

    bool FramePumpHook::IsInstalled() noexcept
    {
        return g_installed.load(std::memory_order_acquire);
    }

    bool FramePumpHook::IsPostFrameSyncInstalled() noexcept
    {
        return g_postFrameSyncInstalled.load(
            std::memory_order_acquire);
    }
}
