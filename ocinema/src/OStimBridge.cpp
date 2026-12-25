#include <cmath>
#include "OStimBridge.h"

#include "CinemaClient.h"
#include "BeginSubmissionPolicy.h"
#include "Settings.h"
#include "ThreadIdentity.h"
#include "NavigationSemantics.h"
#include "NodeHotPathPolicy.h"
#include "ProviderUpdatePolicy.h"
#include "ThreadOwnershipPolicy.h"

#include "SKSE/SKSE.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace OCinema
{
    namespace
    {
        const REL::Version kAddonVersion{ 0, 1, 0, 0 };

        constexpr std::uint32_t kMaxNavigation = 64;

        // Appended ABI-v1 event (after TimelineSlotCompleted = 11). arg0 = provider
        // session id, arg1 = 1 while Cinema's Pose Editor / Dope Sheet is open, 0 when
        // closed. Compared numerically so older API headers stay source-compatible.
        constexpr std::uint32_t kProviderEditorStateChanged = 12;

        void AppendNativeKey(CinemaAPI::V1::ExternalControlProfileV1& controls, std::int32_t key) noexcept
        {
            if (key <= 0) return;
            const auto value = static_cast<std::uint32_t>(key);
            for (std::uint32_t i = 0; i < controls.nativeKeyCount; ++i) {
                if (controls.nativeKeys[i] == value) return;
            }
            if (controls.nativeKeyCount >= controls.nativeKeys.size()) return;
            controls.nativeKeys[controls.nativeKeyCount++] = value;
        }

        [[nodiscard]] const char* ResultName(OStimAPI::APIResult result) noexcept
        {
            switch (result) {
            case OStimAPI::APIResult::OK: return "OK";
            case OStimAPI::APIResult::Invalid: return "INVALID";
            case OStimAPI::APIResult::Failed: return "FAILED";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* SceneResultName(OStimAPI::Scene::APIResult result) noexcept
        {
            switch (result) {
            case OStimAPI::Scene::APIResult::OK: return "OK";
            case OStimAPI::Scene::APIResult::Invalid: return "INVALID";
            case OStimAPI::Scene::APIResult::Failed: return "FAILED";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* ThreadEventName(OStimAPI::ThreadEvent event) noexcept
        {
            switch (event) {
            case OStimAPI::ThreadEvent::ThreadStarted: return "START";
            case OStimAPI::ThreadEvent::ThreadEnded: return "END";
            case OStimAPI::ThreadEvent::NodeChanged: return "NODE";
            case OStimAPI::ThreadEvent::ControlInput: return "CONTROL";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* StartDecisionName(ThreadOwnershipPolicy::StartDecision decision) noexcept
        {
            using D = ThreadOwnershipPolicy::StartDecision;
            switch (decision) {
            case D::Adopt: return "ADOPT";
            case D::UpdateOwned: return "UPDATE_OWNED";
            case D::IgnoreInvalid: return "IGNORE_INVALID";
            case D::IgnoreForeignWhileOwned: return "IGNORE_FOREIGN_WHILE_OWNED";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* NodeDecisionName(ThreadOwnershipPolicy::NodeDecision decision) noexcept
        {
            using D = ThreadOwnershipPolicy::NodeDecision;
            switch (decision) {
            case D::UpdateOwned: return "UPDATE_OWNED";
            case D::IgnoreNoOwner: return "IGNORE_NO_OWNER";
            case D::IgnoreForeign: return "IGNORE_FOREIGN";
            case D::IgnoreInvalid: return "IGNORE_INVALID";
            }
            return "UNKNOWN";
        }

        [[nodiscard]] const char* EndDecisionName(ThreadOwnershipPolicy::EndDecision decision) noexcept
        {
            using D = ThreadOwnershipPolicy::EndDecision;
            switch (decision) {
            case D::EndActive: return "END_ACTIVE";
            case D::IgnoreNoOwner: return "IGNORE_NO_OWNER";
            case D::IgnoreForeign: return "IGNORE_FOREIGN_END";
            }
            return "UNKNOWN";
        }
    }

    OStimBridge& OStimBridge::GetSingleton() noexcept
    {
        static OStimBridge bridge;
        return bridge;
    }

    bool OStimBridge::Connect() noexcept
    {
        if (!Settings::GetSingleton().Enabled()) {
            spdlog::info("OCINEMA status=INACTIVE reason=DISABLED_BY_SETTINGS");
            return false;
        }
        if (threadApi_) {
            RefreshExistingThread();
            return true;
        }

        const auto module = ::GetModuleHandleA("OStim.dll");
        if (!module) {
            spdlog::info("OCINEMA status=INACTIVE reason=OSTIM_NOT_FOUND");
            return false;
        }

        const auto requestThread = reinterpret_cast<OStimAPI::RequestThreadAPI>(
            ::GetProcAddress(module, "RequestPluginAPI_Thread"));
        if (!requestThread) {
            spdlog::warn("OCINEMA status=INACTIVE reason=OSTIM_THREAD_API_EXPORT_MISSING");
            return false;
        }

        threadApi_ = requestThread(OStimAPI::InterfaceVersion::V1, "OCinema", kAddonVersion);
        if (!threadApi_) {
            spdlog::warn("OCINEMA status=INACTIVE reason=OSTIM_THREAD_API_REJECTED");
            return false;
        }

        threadApi_->RegisterEventCallback(&OnThreadEvent, this);
        callbackRegistered_.store(true, std::memory_order_release);

        const auto requestScene = reinterpret_cast<OStimAPI::Scene::RequestSceneAPI>(
            ::GetProcAddress(module, "RequestPluginAPI_Scene"));
        if (requestScene) {
            sceneApi_ = requestScene(OStimAPI::Scene::InterfaceVersion::V1, "OCinema", kAddonVersion);
        }

        spdlog::info(
            "OCINEMA OStim connected threadApi=V1 sceneApi={} callback=ThreadStarted+NodeChanged+ThreadEnded",
            sceneApi_ ? "V1" : "UNAVAILABLE");
        RefreshExistingThread();
        return true;
    }

    void OStimBridge::Disconnect() noexcept
    {
        if (threadApi_ && callbackRegistered_.exchange(false, std::memory_order_acq_rel)) {
            threadApi_->UnregisterEventCallback(&OnThreadEvent);
        }
        threadApi_ = nullptr;
        sceneApi_ = nullptr;
        OnWorldBoundary();
    }

    void OStimBridge::OnWorldBoundary() noexcept
    {
        pendingBits_.store(0, std::memory_order_release);
        RawThreadEvent discarded{};
        std::uint64_t discardedEvents = 0;
        while (threadEvents_.TryPop(discarded)) ++discardedEvents;
        activeThread_.store(0, std::memory_order_release);
        activeThreadValid_.store(false, std::memory_order_release);
        cinemaBeginQueued_.store(false, std::memory_order_release);
        cinemaBeginQueuedAtMs_.store(0, std::memory_order_release);
        cinemaSessionActive_.store(false, std::memory_order_release);
        editorHoldActive_.store(false, std::memory_order_release);
        editorHoldAutoWanted_.store(false, std::memory_order_release);
        editorHoldSession_.store(0, std::memory_order_release);
        editorHoldClimaxStalled_.store(false, std::memory_order_release);
        threadLedger_.clear();
        ForgetSubmittedConfig();
        {
            std::lock_guard guard(navLock_);
            navigation_ = {};
            navigationDirty_ = true;
        }
        spdlog::info(
            "OCINEMA worldBoundary localState=RESET cinemaOwnsTerminalCleanup=1 threadEventsDiscarded={} threadEventsDropped={}",
            discardedEvents, threadEventDropped_.load(std::memory_order_acquire));
    }

    void OStimBridge::RefreshExistingThread() noexcept
    {
        PublishPending(PendingRefresh);
    }

    bool OStimBridge::IsPlayerThread(std::uint32_t threadID) const noexcept
    {
        // IMPORTANT: OStim's player thread ID is 0. Zero is therefore a valid
        // OStim thread identity and must never be used as OCinema's "no thread"
        // sentinel. Thread validity + explicit activeThreadValid_ carry presence.
        if (!threadApi_ || !threadApi_->IsThreadValid(threadID)) return false;
        return threadApi_->GetPlayerThreadID() == threadID;
    }

    CinemaAPI::V1::ProviderSessionId OStimBridge::ProviderSessionIdForThread(std::uint32_t threadID) noexcept
    {
        return ThreadIdentity::ToProviderSession(threadID);
    }

    void OStimBridge::OnThreadEvent(OStimAPI::ThreadEvent eventType, std::uint32_t threadID, void* userData) noexcept
    {
        auto* self = static_cast<OStimBridge*>(userData);
        if (!self || eventType == OStimAPI::ThreadEvent::ControlInput) return;

        // Callback safety contract: never query/re-enter OStim here. Capture only
        // POD identity/order and, for the currently-owned thread END only, publish
        // Cinema's lock-free terminal command before OStim continues native TFC
        // shutdown. Foreign thread END events are explicitly forbidden from
        // touching the active provider flags.
        RawThreadEvent event{};
        event.sequence = self->threadEventSequence_.fetch_add(1, std::memory_order_acq_rel) + 1;
        event.type = eventType;
        event.threadId = threadID;

        if (eventType == OStimAPI::ThreadEvent::ThreadEnded) {
            const bool activeValid = self->activeThreadValid_.load(std::memory_order_acquire);
            const auto active = self->activeThread_.load(std::memory_order_acquire);
            const auto decision = ThreadOwnershipPolicy::DecideEnd(activeValid, active, threadID);
            if (decision == ThreadOwnershipPolicy::EndDecision::EndActive) {
                const bool hadBegin = self->cinemaBeginQueued_.load(std::memory_order_acquire);
                const bool hadSession = self->cinemaSessionActive_.load(std::memory_order_acquire);
                if ((hadBegin || hadSession) && CinemaClient::GetSingleton().Connected()) {
                    event.terminalPublishedEarly =
                        CinemaClient::GetSingleton().EndScene(ProviderSessionIdForThread(threadID)) == CinemaAPI::V1::Result::Ok;
                    if (event.terminalPublishedEarly) {
                        self->cinemaBeginQueued_.store(false, std::memory_order_release);
                        self->cinemaBeginQueuedAtMs_.store(0, std::memory_order_release);
                        self->cinemaSessionActive_.store(false, std::memory_order_release);
                    }
                }
            }
        }

        if (!self->threadEvents_.TryPush(event)) {
            self->threadEventDropped_.fetch_add(1, std::memory_order_relaxed);
        }
        self->QueueMainThreadDrain();
    }

    void OStimBridge::PublishPending(PendingBit bit) noexcept
    {
        pendingBits_.fetch_or(static_cast<std::uint32_t>(bit), std::memory_order_release);
        QueueMainThreadDrain();
    }

    void OStimBridge::QueueMainThreadDrain() noexcept
    {
        bool expected = false;
        if (!taskQueued_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
        auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) {
            taskQueued_.store(false, std::memory_order_release);
            spdlog::error("OCINEMA deferred drain unavailable: SKSE task interface missing");
            return;
        }
        tasks->AddTask([]() {
            OStimBridge::GetSingleton().DrainPendingMainThread();
        });
    }

    void OStimBridge::DrainPendingMainThread() noexcept
    {
        std::array<RawThreadEvent, kThreadEventQueueCapacity> batch{};
        std::size_t count = 0;
        while (count < batch.size() && threadEvents_.TryPop(batch[count])) ++count;

        const auto dropped = threadEventDropped_.load(std::memory_order_acquire);
        if (dropped != lastThreadEventDroppedReported_) {
            spdlog::error(
                "OCINEMA_THREAD_QUEUE overflow=1 droppedTotal={} droppedSinceLast={} capacity={} action=EVENTS_LOST",
                dropped, dropped - lastThreadEventDroppedReported_, kThreadEventQueueCapacity);
            lastThreadEventDroppedReported_ = dropped;
        }

        // OCamera-proven coalescing: when several NodeChanged callbacks for the
        // same thread arrive before this main-thread drain, only the latest node
        // has camera/provider meaning. A later END supersedes pending node work
        // entirely. START/END ordering itself remains callback-exact.
        std::array<bool, kThreadEventQueueCapacity> supersededNode{};
        for (std::size_t i = 0; i < count; ++i) {
            if (batch[i].type != OStimAPI::ThreadEvent::NodeChanged) continue;
            for (std::size_t j = i + 1; j < count; ++j) {
                if (batch[j].threadId != batch[i].threadId) continue;
                if (batch[j].type == OStimAPI::ThreadEvent::NodeChanged ||
                    batch[j].type == OStimAPI::ThreadEvent::ThreadEnded) {
                    supersededNode[i] = true;
                    break;
                }
            }
        }

        // Resolve snapshots only for events that can affect the latest state.
        // Superseded node callbacks retain a cheap audit marker without doing
        // OStim actor/name/navigation work.
        for (std::size_t i = 0; i < count; ++i) {
            if (supersededNode[i]) {
                spdlog::debug(
                    "OCINEMA_THREAD_EVENT seq={} type=NODE thread={} action=COALESCED_LATEST_NODE",
                    batch[i].sequence, batch[i].threadId);
                continue;
            }
            LogThreadSnapshot(batch[i]);
        }

        // OStim commonly emits initial NodeChanged immediately before
        // ThreadStarted. Preserve raw sequence in the ledger, but defer only that
        // same-thread initial NODE until its later START in this batch. All other
        // cross-thread and END ordering remains callback-exact.
        std::array<bool, kThreadEventQueueCapacity> deferred{};
        for (std::size_t i = 0; i < count; ++i) {
            if (supersededNode[i]) continue;
            const auto& event = batch[i];
            if (event.type == OStimAPI::ThreadEvent::NodeChanged) {
                const bool ownsThis = activeThreadValid_.load(std::memory_order_acquire) &&
                    activeThread_.load(std::memory_order_acquire) == event.threadId;
                if (!ownsThis) {
                    bool laterStart = false;
                    for (std::size_t j = i + 1; j < count; ++j) {
                        if (batch[j].type == OStimAPI::ThreadEvent::ThreadStarted &&
                            batch[j].threadId == event.threadId) {
                            laterStart = true;
                            break;
                        }
                    }
                    if (laterStart) {
                        deferred[i] = true;
                        continue;
                    }
                }
            }

            ProcessRawThreadEvent(event);
            if (event.type == OStimAPI::ThreadEvent::ThreadStarted) {
                for (std::size_t j = 0; j < i; ++j) {
                    if (deferred[j] && batch[j].threadId == event.threadId) {
                        deferred[j] = false;
                        ProcessRawThreadEvent(batch[j]);
                    }
                }
            }
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (deferred[i]) ProcessRawThreadEvent(batch[i]);
        }

        const auto bits = pendingBits_.exchange(0, std::memory_order_acq_rel);
        if ((bits & PendingRefresh) != 0 && threadApi_) {
            const auto id = threadApi_->GetPlayerThreadID();
            if (threadApi_->IsThreadValid(id)) {
                spdlog::info("OCINEMA_THREAD_REFRESH thread={} decision=PROCESS_PLAYER_THREAD", id);
                ProcessStart(id);
            } else {
                spdlog::info("OCINEMA_THREAD_REFRESH thread={} decision=IGNORE_INVALID", id);
            }
        }
        if ((bits & PendingNext) != 0 && activeThreadValid_.load(std::memory_order_acquire)) {
            ProcessNext(activeThread_.load(std::memory_order_acquire));
        }
        if ((bits & PendingPrevious) != 0 && activeThreadValid_.load(std::memory_order_acquire)) {
            ProcessPrevious(activeThread_.load(std::memory_order_acquire));
        }

        taskQueued_.store(false, std::memory_order_release);
        if (!threadEvents_.Empty() || pendingBits_.load(std::memory_order_acquire) != 0) QueueMainThreadDrain();
    }

    void OStimBridge::ProcessRawThreadEvent(const RawThreadEvent& event) noexcept
    {
        switch (event.type) {
        case OStimAPI::ThreadEvent::ThreadStarted:
            ProcessStart(event.threadId);
            break;
        case OStimAPI::ThreadEvent::NodeChanged:
            ProcessNode(event.threadId);
            break;
        case OStimAPI::ThreadEvent::ThreadEnded:
            ProcessEnd(event.threadId, event.terminalPublishedEarly);
            break;
        case OStimAPI::ThreadEvent::ControlInput:
            break;
        }
    }

    OStimBridge::ThreadLedgerSnapshot OStimBridge::ResolveThreadSnapshot(std::uint32_t threadID, bool includeActors, bool resolveActorNames) noexcept
    {
        ThreadLedgerSnapshot snapshot{};
        snapshot.threadId = threadID;
        if (!threadApi_) return snapshot;

        snapshot.playerThreadId = threadApi_->GetPlayerThreadID();
        snapshot.valid = threadApi_->IsThreadValid(threadID);
        snapshot.isPlayerThread = snapshot.valid && snapshot.playerThreadId == threadID;
        if (!snapshot.valid) return snapshot;

        snapshot.sceneId = Safe(threadApi_->GetCurrentSceneID(threadID));
        snapshot.transition = threadApi_->IsTransition(threadID);
        snapshot.sequence = threadApi_->IsInSequence(threadID);
        snapshot.playerControlDisabled = threadApi_->IsPlayerControlDisabled(threadID);
        snapshot.autoMode = threadApi_->IsAutoMode(threadID);
        snapshot.actorCountReported = threadApi_->GetActorCount(threadID);
        if (!includeActors) return snapshot;

        constexpr std::uint32_t kMaxLedgerActors = 32;
        const auto requested = std::min(snapshot.actorCountReported, kMaxLedgerActors);
        snapshot.actorsTruncated = snapshot.actorCountReported > requested;
        if (requested == 0) return snapshot;

        std::array<OStimAPI::ActorData, kMaxLedgerActors> rawActors{};
        const auto filled = std::min(threadApi_->GetActors(threadID, rawActors.data(), requested), requested);
        snapshot.actors.reserve(filled);
        const auto* player = RE::PlayerCharacter::GetSingleton();
        const auto playerFormId = player ? player->GetFormID() : 0x14U;
        for (std::uint32_t i = 0; i < filled; ++i) {
            ActorLedgerEntry actor{};
            actor.formId = rawActors[i].formID;
            actor.excitement = rawActors[i].excitement;
            actor.isFemale = rawActors[i].isFemale;
            actor.hasSchlong = rawActors[i].hasSchlong;
            actor.timesClimaxed = rawActors[i].timesClimaxed;
            if (resolveActorNames) {
                if (auto* ref = RE::TESForm::LookupByID<RE::Actor>(actor.formId)) actor.name = Safe(ref->GetName());
            }
            if (actor.formId == playerFormId) snapshot.containsPlayer = true;
            snapshot.actors.push_back(std::move(actor));
        }
        return snapshot;
    }

    void OStimBridge::LogThreadSnapshot(const RawThreadEvent& event) noexcept
    {
        const bool activeValid = activeThreadValid_.load(std::memory_order_acquire);
        const auto active = activeThread_.load(std::memory_order_acquire);
        const auto existing = threadLedger_.find(event.threadId);
        const bool nodeHotPath = event.type == OStimAPI::ThreadEvent::NodeChanged && existing != threadLedger_.end();

        // START/END retain the verbose event marker. Ordinary NodeChanged is a
        // high-frequency path and is represented by the final coalescing line;
        // avoid formatting/writing duplicate diagnostics for every transition.
        if (!nodeHotPath) {
            spdlog::debug(
                "OCINEMA_THREAD_EVENT seq={} type={} thread={} activeThread={} activeValid={} terminalPublishedEarly={} droppedTotal={}",
                event.sequence, ThreadEventName(event.type), event.threadId, active, activeValid ? 1 : 0,
                event.terminalPublishedEarly ? 1 : 0, threadEventDropped_.load(std::memory_order_acquire));
        }

        // Existing NodeChanged still resolves the current actor FormIDs once so
        // same-count partner swaps remain material. It deliberately skips
        // TESForm/name lookup; full names are resolved only when membership
        // actually changes.
        auto snapshot = ResolveThreadSnapshot(event.threadId, true, !nodeHotPath);
        bool cached = false;
        bool actorSetChanged = !nodeHotPath;

        if (!snapshot.valid) {
            if (existing != threadLedger_.end()) {
                snapshot = existing->second;
                snapshot.valid = false;
                cached = true;
                actorSetChanged = false;
            }
        } else if (nodeHotPath) {
            actorSetChanged = existing->second.actors.size() != snapshot.actors.size();
            if (!actorSetChanged) {
                for (std::size_t i = 0; i < snapshot.actors.size(); ++i) {
                    if (existing->second.actors[i].formId != snapshot.actors[i].formId) {
                        actorSetChanged = true;
                        break;
                    }
                }
            }

            if (actorSetChanged) {
                // Material membership changes are rare and deserve the full
                // diagnostic snapshot. Ordinary pose/node churn never pays this
                // TESForm/name lookup cost.
                snapshot = ResolveThreadSnapshot(event.threadId, true, true);
            } else {
                // Preserve already-resolved names while keeping fresh lightweight
                // actor metadata from OStim.
                for (std::size_t i = 0; i < snapshot.actors.size(); ++i) {
                    snapshot.actors[i].name = existing->second.actors[i].name;
                }
            }
            threadLedger_[event.threadId] = snapshot;
        } else {
            if (existing != threadLedger_.end()) {
                actorSetChanged = existing->second.actors.size() != snapshot.actors.size();
                if (!actorSetChanged) {
                    for (std::size_t i = 0; i < snapshot.actors.size(); ++i) {
                        if (existing->second.actors[i].formId != snapshot.actors[i].formId) {
                            actorSetChanged = true;
                            break;
                        }
                    }
                }
            }
            threadLedger_[event.threadId] = snapshot;
        }

        // Normal stable NodeChanged no longer writes a second diagnostic line.
        // Keep snapshots when something material/exceptional happened.
        if (!nodeHotPath || actorSetChanged || snapshot.transition || !snapshot.valid) {
            spdlog::debug(
                "OCINEMA_THREAD_SNAPSHOT seq={} type={} thread={} valid={} cached={} snapshotTiming=MAIN_THREAD_RESOLVE playerThread={} isPlayerThread={} containsPlayer={} scene='{}' actorsReported={} actorsResolved={} actorsTruncated={} actorSetChanged={} transition={} sequence={} controlDisabled={} auto={} hotPath={}",
                event.sequence, ThreadEventName(event.type), event.threadId, snapshot.valid ? 1 : 0, cached ? 1 : 0,
                snapshot.playerThreadId, snapshot.isPlayerThread ? 1 : 0, snapshot.containsPlayer ? 1 : 0,
                snapshot.sceneId, snapshot.actorCountReported, snapshot.actors.size(), snapshot.actorsTruncated ? 1 : 0,
                actorSetChanged ? 1 : 0, snapshot.transition ? 1 : 0, snapshot.sequence ? 1 : 0,
                snapshot.playerControlDisabled ? 1 : 0, snapshot.autoMode ? 1 : 0, nodeHotPath ? 1 : 0);
        }

        if (event.type == OStimAPI::ThreadEvent::ThreadStarted || actorSetChanged) {
            for (std::size_t i = 0; i < snapshot.actors.size(); ++i) {
                const auto& actor = snapshot.actors[i];
                spdlog::debug(
                    "OCINEMA_THREAD_ACTOR seq={} thread={} index={} form=0x{:08X} name='{}' female={} schlong={} climaxed={} excitement={:.2f}",
                    event.sequence, event.threadId, i, actor.formId, actor.name, actor.isFemale ? 1 : 0,
                    actor.hasSchlong ? 1 : 0, actor.timesClimaxed, actor.excitement);
            }
        }
    }

    bool OStimBridge::BuildSceneConfig(std::uint32_t threadID, CinemaAPI::V1::ExternalSceneConfigV1& out) noexcept
    {
        if (!threadApi_ || !threadApi_->IsThreadValid(threadID)) return false;

        const auto actorCount = std::min<std::uint32_t>(
            threadApi_->GetActorCount(threadID),
            static_cast<std::uint32_t>(CinemaAPI::V1::kMaxExternalActors));
        if (actorCount == 0) return false;

        std::array<OStimAPI::ActorData, CinemaAPI::V1::kMaxExternalActors> actors{};
        const auto filled = std::min<std::uint32_t>(
            threadApi_->GetActors(threadID, actors.data(), actorCount), actorCount);
        if (filled == 0) return false;

        out = {};
        out.structSize = sizeof(out);
        // OStim owns native player camera/TFC only for its player thread. NPC-only
        // threads are valid OCinema owners too, but they must not wait for or
        // adopt a player-camera TFC transition that OStim will never create.
        const bool playerThread = threadApi_->GetPlayerThreadID() == threadID;
        out.flags = CinemaAPI::V1::EXTERNAL_SCENE_LEFT_HAND_ORBIT;
        if (ThreadOwnershipPolicy::ShouldAdoptNativeTfc(playerThread)) {
            out.flags |= CinemaAPI::V1::EXTERNAL_SCENE_ADOPT_NATIVE_TFC;
        }
        out.providerSessionId = ProviderSessionIdForThread(threadID);
        out.actorCount = filled;
        for (std::uint32_t i = 0; i < filled; ++i) out.actorFormIds[i] = actors[i].formID;

        const auto& keys = Settings::GetSingleton().Controls();
        out.controls = CinemaAPI::V1::EmptyExternalControlProfile();
        out.controls.flags = CinemaAPI::V1::EXTERNAL_CONTROL_NATIVE_REPLAY |
            CinemaAPI::V1::EXTERNAL_CONTROL_WASD_NAV_REMAP;
        out.controls.orbitUp = keys.orbitUp;
        out.controls.orbitDown = keys.orbitDown;
        out.controls.orbitLeft = keys.orbitLeft;
        out.controls.orbitRight = keys.orbitRight;
        out.controls.rollLeft = keys.rollLeft;
        out.controls.rollRight = keys.rollRight;
        out.controls.select = keys.select;  // F = native OStim Yes/Select; Shift has no special route
        out.controls.toggleAuto = keys.autoToggle;     // Space Auto/Manual helper; NumPad Auto stays native too
        out.controls.panModifier = keys.panModifier;
        out.controls.lensModifier = keys.lensModifier;

        OStimAPI::KeyData ostimKeys{};
        threadApi_->GetKeyData(&ostimKeys);
        out.controls.freeCamToggle = ostimKeys.keyFreeCam > 0 ? static_cast<std::uint32_t>(ostimKeys.keyFreeCam) : 0U;

        // Preserve OStim's own configured control semantics. BF26F reserves the
        // first five ABI-v1 native key slots as Up/Down/Left/Right/Yes so Cinema
        // can remap physical WASD/F without understanding OStim's graph. These
        // are still OStim's own configured keys; the remaining native controls
        // are appended normally. FreeCam stays excluded because Cinema owns TFC.
        out.controls.nativeKeyCount = static_cast<std::uint32_t>(CinemaAPI::V1::kExternalNavSemanticSlots);
        out.controls.nativeKeys[CinemaAPI::V1::kExternalNavUpSlot] = ostimKeys.keyUp > 0 ? static_cast<std::uint32_t>(ostimKeys.keyUp) : 0U;
        out.controls.nativeKeys[CinemaAPI::V1::kExternalNavDownSlot] = ostimKeys.keyDown > 0 ? static_cast<std::uint32_t>(ostimKeys.keyDown) : 0U;
        out.controls.nativeKeys[CinemaAPI::V1::kExternalNavLeftSlot] = ostimKeys.keyLeft > 0 ? static_cast<std::uint32_t>(ostimKeys.keyLeft) : 0U;
        out.controls.nativeKeys[CinemaAPI::V1::kExternalNavRightSlot] = ostimKeys.keyRight > 0 ? static_cast<std::uint32_t>(ostimKeys.keyRight) : 0U;
        out.controls.nativeKeys[CinemaAPI::V1::kExternalNavYesSlot] = ostimKeys.keyYes > 0 ? static_cast<std::uint32_t>(ostimKeys.keyYes) : 0U;
        AppendNativeKey(out.controls, ostimKeys.keyEnd);
        AppendNativeKey(out.controls, ostimKeys.keyToggle);
        AppendNativeKey(out.controls, ostimKeys.keySearch);
        AppendNativeKey(out.controls, ostimKeys.keyAlignment);
        AppendNativeKey(out.controls, ostimKeys.keySceneStart);
        AppendNativeKey(out.controls, ostimKeys.keyNpcSceneStart);
        AppendNativeKey(out.controls, ostimKeys.keySpeedUp);
        AppendNativeKey(out.controls, ostimKeys.keySpeedDown);
        AppendNativeKey(out.controls, ostimKeys.keyPullOut);
        AppendNativeKey(out.controls, ostimKeys.keyAutoMode);
        AppendNativeKey(out.controls, ostimKeys.keyHideUI);

        std::string nativeSinkModules = "OStim.dll";
        if (::GetModuleHandleA("OStimPrism.dll")) nativeSinkModules += ";OStimPrism.dll";
        const auto copyCount = std::min(nativeSinkModules.size(), out.controls.nativeSinkModule.size() - 1);
        std::copy_n(nativeSinkModules.data(), copyCount, out.controls.nativeSinkModule.begin());
        out.controls.nativeSinkModule[copyCount] = '\0';
        return true;
    }

    void OStimBridge::RememberSubmittedConfig(const CinemaAPI::V1::ExternalSceneConfigV1& config) noexcept
    {
        lastSubmittedConfig_ = config;
        lastSubmittedConfigValid_ = true;
    }

    void OStimBridge::ForgetSubmittedConfig() noexcept
    {
        lastSubmittedConfig_ = {};
        lastSubmittedConfigValid_ = false;
    }

    void OStimBridge::ProcessStart(std::uint32_t threadID) noexcept
    {
        if (!threadApi_ || !CinemaClient::GetSingleton().Connected()) {
            spdlog::info("OCINEMA_THREAD_OWNERSHIP type=START thread={} decision=IGNORE reason=BRIDGE_NOT_READY", threadID);
            return;
        }

        const bool valid = threadApi_->IsThreadValid(threadID);
        const bool playerThread = valid && threadApi_->GetPlayerThreadID() == threadID;
        const bool activeValid = activeThreadValid_.load(std::memory_order_acquire);
        const auto active = activeThread_.load(std::memory_order_acquire);
        const auto decision = ThreadOwnershipPolicy::DecideStart(valid, playerThread, activeValid, active, threadID);
        spdlog::info(
            "OCINEMA_THREAD_OWNERSHIP type=START thread={} activeThread={} activeValid={} decision={}",
            threadID, active, activeValid ? 1 : 0, StartDecisionName(decision));
        if (decision != ThreadOwnershipPolicy::StartDecision::Adopt &&
            decision != ThreadOwnershipPolicy::StartDecision::UpdateOwned) return;

        CinemaAPI::V1::ExternalSceneConfigV1 config{};
        if (!BuildSceneConfig(threadID, config)) {
            spdlog::warn("OCINEMA ThreadStarted ignored id={} reason=ACTOR_CONFIG_INVALID", threadID);
            return;
        }

        activeThread_.store(threadID, std::memory_order_release);
        activeThreadValid_.store(true, std::memory_order_release);
        RefreshNavigation(threadID);

        if (decision == ThreadOwnershipPolicy::StartDecision::UpdateOwned ||
            cinemaSessionActive_.load(std::memory_order_acquire) ||
            cinemaBeginQueued_.load(std::memory_order_acquire)) {
            if (ProviderUpdatePolicy::ShouldSubmitNodeUpdate(false, lastSubmittedConfigValid_, config, lastSubmittedConfig_)) {
                const auto updateResult = CinemaClient::GetSingleton().UpdateScene(config);
                if (updateResult == CinemaAPI::V1::Result::Ok) RememberSubmittedConfig(config);
                spdlog::debug(
                    "OCINEMA ThreadStarted existing-owner update ostimThread={} providerSession={} beginQueued={} sessionActive={} result={}",
                    threadID, config.providerSessionId, cinemaBeginQueued_.load(std::memory_order_acquire) ? 1 : 0,
                    cinemaSessionActive_.load(std::memory_order_acquire) ? 1 : 0, static_cast<unsigned>(updateResult));
            } else {
                spdlog::debug(
                    "OCINEMA ThreadStarted existing-owner coalesced ostimThread={} providerSession={} action=NOOP_SAME_PROVIDER_PAYLOAD",
                    threadID, config.providerSessionId);
            }
            return;
        }

        const auto result = CinemaClient::GetSingleton().BeginScene(config);
        if (result == CinemaAPI::V1::Result::Ok) {
            cinemaBeginQueuedAtMs_.store(::GetTickCount64(), std::memory_order_release);
            cinemaBeginQueued_.store(true, std::memory_order_release);
            RememberSubmittedConfig(config);
            OStimAPI::KeyData keyAudit{};
            threadApi_->GetKeyData(&keyAudit);
            spdlog::info(
                "OCINEMA_KEYMAP thread={} up={} down={} left={} right={} yes={} end={} toggle={} search={} align={} startPlayer={} startNpc={} speedUp={} speedDown={} pullOut={} auto={} freeCam={} hideUi={}",
                threadID, keyAudit.keyUp, keyAudit.keyDown, keyAudit.keyLeft, keyAudit.keyRight, keyAudit.keyYes,
                keyAudit.keyEnd, keyAudit.keyToggle, keyAudit.keySearch, keyAudit.keyAlignment, keyAudit.keySceneStart,
                keyAudit.keyNpcSceneStart, keyAudit.keySpeedUp, keyAudit.keySpeedDown, keyAudit.keyPullOut,
                keyAudit.keyAutoMode, keyAudit.keyFreeCam, keyAudit.keyHideUI);
            const bool adoptNativeTfc = (config.flags & CinemaAPI::V1::EXTERNAL_SCENE_ADOPT_NATIVE_TFC) != 0;
            spdlog::info(
                "OCINEMA ThreadStarted ostimThread={} providerSession={} scene='{}' cameraDefault=ORBIT orbitCamera=RMB_MMB+LEFT_HAND nativeTfc={} nativeOStimReplay={} nativeKeys={} wasdToggle=TAB_CAMERA_OSTIM_NAV select=F ownerPolicy=FIRST_VALID_THREAD_WINS isPlayerThread={}",
                threadID, config.providerSessionId, Navigation().currentSceneId, adoptNativeTfc ? "ADOPT" : "CINEMA_OWNED",
                config.controls.nativeSinkModule.data(), config.controls.nativeKeyCount, playerThread ? 1 : 0);
        } else {
            activeThread_.store(0, std::memory_order_release);
            activeThreadValid_.store(false, std::memory_order_release);
            spdlog::warn("OCINEMA ThreadStarted id={} Cinema begin rejected result={} ownership=RELEASED", threadID, static_cast<unsigned>(result));
        }
    }

    void OStimBridge::ProcessNode(std::uint32_t threadID) noexcept
    {
        if (!threadApi_) return;

        // LogThreadSnapshot() runs before ProcessNode in the same main-thread
        // drain. Reuse that resolved state instead of re-querying validity,
        // player-thread identity and actors a second time.
        ThreadLedgerSnapshot snapshot{};
        if (const auto it = threadLedger_.find(threadID); it != threadLedger_.end()) {
            snapshot = it->second;
        } else {
            snapshot = ResolveThreadSnapshot(threadID, true, false);
            if (snapshot.valid) threadLedger_[threadID] = snapshot;
        }

        const bool activeValid = activeThreadValid_.load(std::memory_order_acquire);
        const auto active = activeThread_.load(std::memory_order_acquire);
        const auto decision = ThreadOwnershipPolicy::DecideNode(
            snapshot.valid, snapshot.isPlayerThread, activeValid, active, threadID);
        if (decision != ThreadOwnershipPolicy::NodeDecision::UpdateOwned) {
            spdlog::debug(
                "OCINEMA_THREAD_OWNERSHIP type=NODE thread={} activeThread={} activeValid={} decision={}",
                threadID, active, activeValid ? 1 : 0, NodeDecisionName(decision));
            return;
        }

        // OCamera-proven transition contract: NodeChanged is a camera-continuity
        // marker, not a demand to rebuild provider state. Keep navigation lazy
        // and hold Cinema's current camera/provider payload through transitions.
        UpdateNavigationMetadata(snapshot);
        if (snapshot.transition) {
            spdlog::info(
                "OCINEMA NodeChanged id={} scene='{}' transition=1 action=HOLD_CAMERA providerUpdate=SKIP configRebuild=SKIP navigationRefresh=DEFERRED",
                threadID, snapshot.sceneId);
            return;
        }

        const auto nowMs = ::GetTickCount64();
        const bool sessionActive = cinemaSessionActive_.load(std::memory_order_acquire);
        const bool beginQueued = cinemaBeginQueued_.load(std::memory_order_acquire);
        const auto queuedAtMs = cinemaBeginQueuedAtMs_.load(std::memory_order_acquire);
        const bool beginStillCoalesced = BeginSubmissionPolicy::ShouldCoalesceQueuedBegin(beginQueued, queuedAtMs, nowMs);

        // C8 hot path: compare exact actor FormIDs against the last submitted
        // provider payload before rebuilding controls/key data. This preserves
        // same-count partner-swap correctness while eliminating GetKeyData,
        // GetModuleHandle and a second GetActors pass on ordinary transitions.
        std::array<std::uint32_t, CinemaAPI::V1::kMaxExternalActors> actorFormIds{};
        const bool actorSnapshotComplete = snapshot.valid && !snapshot.actorsTruncated &&
            snapshot.actorCountReported > 0 &&
            snapshot.actorCountReported <= CinemaAPI::V1::kMaxExternalActors &&
            snapshot.actors.size() == snapshot.actorCountReported;
        if (actorSnapshotComplete) {
            for (std::size_t i = 0; i < snapshot.actors.size(); ++i) {
                actorFormIds[i] = snapshot.actors[i].formId;
            }
        }

        std::uint32_t expectedFlags = CinemaAPI::V1::EXTERNAL_SCENE_LEFT_HAND_ORBIT;
        if (ThreadOwnershipPolicy::ShouldAdoptNativeTfc(snapshot.isPlayerThread)) {
            expectedFlags |= CinemaAPI::V1::EXTERNAL_SCENE_ADOPT_NATIVE_TFC;
        }
        const bool sameActorSession = actorSnapshotComplete && lastSubmittedConfigValid_ &&
            NodeHotPathPolicy::SameActorSessionPayload(
                lastSubmittedConfig_, ProviderSessionIdForThread(threadID), expectedFlags,
                std::span<const std::uint32_t>(actorFormIds.data(), snapshot.actors.size()));

        if (sameActorSession && sessionActive) {
            spdlog::debug(
                "OCINEMA NodeChanged id={} scene='{}' transition=0 action=NOOP_SAME_PROVIDER_PAYLOAD configRebuild=SKIP uiRevisionStable=1 navigationRefresh=DEFERRED",
                threadID, snapshot.sceneId);
            return;
        }
        if (sameActorSession && beginStillCoalesced) {
            spdlog::debug(
                "OCINEMA BeginExternalScene coalesced providerSession={} pendingMs={} action=NOOP_SAME_PROVIDER_PAYLOAD configRebuild=SKIP",
                ProviderSessionIdForThread(threadID), nowMs - queuedAtMs);
            return;
        }

        // Material actor/session change, incomplete snapshot, or stale Begin
        // recovery: rebuild the full provider payload exactly as before.
        CinemaAPI::V1::ExternalSceneConfigV1 config{};
        if (!BuildSceneConfig(threadID, config)) {
            spdlog::debug(
                "OCINEMA NodeChanged id={} scene='{}' transition=0 action=NOOP reason=ACTOR_CONFIG_INVALID",
                threadID, snapshot.sceneId);
            return;
        }

        const bool payloadChanged = ProviderUpdatePolicy::ShouldSubmitNodeUpdate(
            false, lastSubmittedConfigValid_, config, lastSubmittedConfig_);

        if (sessionActive) {
            if (payloadChanged) {
                const auto result = CinemaClient::GetSingleton().UpdateScene(config);
                if (result == CinemaAPI::V1::Result::Ok) RememberSubmittedConfig(config);
                spdlog::info(
                    "OCINEMA NodeChanged id={} scene='{}' transition=0 action=UPDATE_MATERIAL_PROVIDER_STATE result={} configRebuild=FULL navigationRefresh=DEFERRED",
                    threadID, snapshot.sceneId, static_cast<unsigned>(result));
            } else {
                spdlog::debug(
                    "OCINEMA NodeChanged id={} scene='{}' transition=0 action=NOOP_SAME_PROVIDER_PAYLOAD configRebuild=FULL uiRevisionStable=1 navigationRefresh=DEFERRED",
                    threadID, snapshot.sceneId);
            }
            return;
        }

        if (beginStillCoalesced) {
            if (payloadChanged) {
                const auto result = CinemaClient::GetSingleton().UpdateScene(config);
                if (result == CinemaAPI::V1::Result::Ok) RememberSubmittedConfig(config);
                spdlog::debug(
                    "OCINEMA BeginExternalScene coalesced providerSession={} pendingMs={} action=UPDATE_MATERIAL_PROVIDER_STATE result={} configRebuild=FULL",
                    config.providerSessionId, nowMs - queuedAtMs, static_cast<unsigned>(result));
            } else {
                spdlog::debug(
                    "OCINEMA BeginExternalScene coalesced providerSession={} pendingMs={} action=NOOP_SAME_PROVIDER_PAYLOAD configRebuild=FULL",
                    config.providerSessionId, nowMs - queuedAtMs);
            }
            return;
        }

        // Preserve the bounded retry path when a Begin acknowledgement never
        // arrives. This is lifecycle recovery, not ordinary NodeChanged churn.
        const auto result = CinemaClient::GetSingleton().BeginScene(config);
        if (result == CinemaAPI::V1::Result::Ok) {
            cinemaBeginQueuedAtMs_.store(nowMs, std::memory_order_release);
            cinemaBeginQueued_.store(true, std::memory_order_release);
            RememberSubmittedConfig(config);
        }
        spdlog::debug(
            "OCINEMA BeginExternalScene retry providerSession={} queuedBefore={} elapsedMs={} result={} configRebuild=FULL",
            config.providerSessionId, beginQueued ? 1 : 0,
            (beginQueued && nowMs >= queuedAtMs) ? (nowMs - queuedAtMs) : 0ULL,
            static_cast<unsigned>(result));
    }

    void OStimBridge::ProcessEnd(std::uint32_t threadID, bool terminalPublishedEarly) noexcept
    {
        const bool activeValid = activeThreadValid_.load(std::memory_order_acquire);
        const auto active = activeThread_.load(std::memory_order_acquire);
        const auto decision = ThreadOwnershipPolicy::DecideEnd(activeValid, active, threadID);
        spdlog::info(
            "OCINEMA_THREAD_END thread={} activeThread={} activeValid={} decision={} terminalPublishedEarly={}",
            threadID, active, activeValid ? 1 : 0, EndDecisionName(decision), terminalPublishedEarly ? 1 : 0);

        if (decision != ThreadOwnershipPolicy::EndDecision::EndActive) {
            threadLedger_.erase(threadID);
            return;
        }

        // If the callback already published EndExternalScene for this exact
        // owner, do not publish it twice. Otherwise main-thread cleanup supplies
        // the terminal command. Foreign ends never reach this path.
        const bool hadBegin = cinemaBeginQueued_.exchange(false, std::memory_order_acq_rel);
        cinemaBeginQueuedAtMs_.store(0, std::memory_order_release);
        const bool hadSession = cinemaSessionActive_.exchange(false, std::memory_order_acq_rel);
        if (!terminalPublishedEarly && (hadBegin || hadSession)) {
            (void)CinemaClient::GetSingleton().EndScene(ProviderSessionIdForThread(threadID));
        }
        activeThread_.store(0, std::memory_order_release);
        activeThreadValid_.store(false, std::memory_order_release);
        // The OStim thread is gone, so there is nothing left to restore.
        if (editorHoldActive_.load(std::memory_order_acquire)) ReleaseEditorHold("THREAD_ENDED", false);
        threadLedger_.erase(threadID);
        ForgetSubmittedConfig();
        {
            std::lock_guard guard(navLock_);
            navigation_ = {};
            navigationDirty_ = true;
        }
        spdlog::info(
            "OCINEMA ThreadEnded id={} deferred=1 ostimReentry=0 tfcToggle=0 terminalPublishedEarly={}",
            threadID, terminalPublishedEarly ? 1 : 0);
    }

    void OStimBridge::RefreshNavigation(std::uint32_t threadID) noexcept
    {
        if (!threadApi_ || !threadApi_->IsThreadValid(threadID)) return;

        NavigationSnapshot next{};
        next.threadId = threadID;
        next.currentSceneId = Safe(threadApi_->GetCurrentSceneID(threadID));
        next.transition = threadApi_->IsTransition(threadID);
        next.sequence = threadApi_->IsInSequence(threadID);
        next.playerControlDisabled = threadApi_->IsPlayerControlDisabled(threadID);
        next.autoMode = threadApi_->IsAutoMode(threadID);

        const auto count = std::min<std::uint32_t>(threadApi_->GetNavigationCount(threadID), kMaxNavigation);
        if (count > 0) {
            std::vector<OStimAPI::NavigationData> raw(count);
            const auto filled = std::min<std::uint32_t>(threadApi_->GetNavigationOptions(threadID, raw.data(), count), count);
            next.options.reserve(filled);
            for (std::uint32_t i = 0; i < filled; ++i) {
                NavigationOption option{};
                option.firstHopSceneId = Safe(raw[i].sceneId);
                option.destinationSceneId = Safe(raw[i].destinationId);
                option.description = Safe(raw[i].description);
                option.icon = Safe(raw[i].icon);
                option.border = Safe(raw[i].border);
                option.transitionHint = raw[i].isTransition ||
                    (!option.firstHopSceneId.empty() && option.firstHopSceneId != option.destinationSceneId);
                if (!option.firstHopSceneId.empty()) next.options.push_back(std::move(option));
            }
        }

        std::lock_guard guard(navLock_);
        navigation_ = std::move(next);
        navigationDirty_ = false;
    }

    void OStimBridge::UpdateNavigationMetadata(const ThreadLedgerSnapshot& snapshot) noexcept
    {
        if (!snapshot.valid) return;
        std::lock_guard guard(navLock_);
        navigation_.threadId = snapshot.threadId;
        navigation_.currentSceneId = snapshot.sceneId;
        navigation_.transition = snapshot.transition;
        navigation_.sequence = snapshot.sequence;
        navigation_.playerControlDisabled = snapshot.playerControlDisabled;
        navigation_.autoMode = snapshot.autoMode;
        // Navigation choices are intentionally not rebuilt on NodeChanged.
        // BF26F left-hand navigation no longer consumes this heuristic cache;
        // it remains only for compatibility diagnostics / retired helper paths.
        navigationDirty_ = true;
    }

    NavigationSnapshot OStimBridge::Navigation() const
    {
        std::lock_guard guard(navLock_);
        return navigation_;
    }

    void OStimBridge::ProcessNext(std::uint32_t threadID) noexcept
    {
        ProcessNavigationHelper(threadID, false);
    }

    void OStimBridge::ProcessPrevious(std::uint32_t threadID) noexcept
    {
        ProcessNavigationHelper(threadID, true);
    }

    void OStimBridge::ProcessNavigationHelper(std::uint32_t threadID, bool previous) noexcept
    {
        if (!threadApi_ || !threadApi_->IsThreadValid(threadID)) return;
        RefreshNavigation(threadID);
        const auto nav = Navigation();
        if (nav.playerControlDisabled || nav.transition || nav.sequence) {
            spdlog::info(
                "OCINEMA NavHelper blocked thread={} direction={} reason=ostim-navigation-gate transition={} sequence={} controlDisabled={}",
                threadID, previous ? "PREVIOUS" : "NEXT", nav.transition, nav.sequence, nav.playerControlDisabled);
            return;
        }

        // BF26E: restore legacy P28 stage semantics, but only across navigation
        // choices OStim itself exposed for the current node. We never synthesize
        // a scene ID or reconstruct the provider graph.
        const auto currentStage = NavigationSemantics::ParseStageIdentity(nav.currentSceneId);
        const NavigationOption* stageSelected = nullptr;
        int bestDistance = std::numeric_limits<int>::max();
        std::uint32_t stageMatchesAtBestDistance = 0;
        int selectedStage = 0;

        for (const auto& option : nav.options) {
            // Hub/Climax remain separate OStim semantics; F/Shift+F must not
            // silently turn into those commands just because an ID is numeric.
            const auto authoredRole = NavigationSemantics::Classify(
                option.firstHopSceneId, option.destinationSceneId, option.description, option.icon);
            if (authoredRole == NavigationSemantics::Role::Hub || authoredRole == NavigationSemantics::Role::Climax) continue;

            auto candidateStage = NavigationSemantics::ParseStageIdentity(option.destinationSceneId);
            if (!NavigationSemantics::SameStageFamily(currentStage, candidateStage)) {
                candidateStage = NavigationSemantics::ParseStageIdentity(option.firstHopSceneId);
            }
            const int distance = NavigationSemantics::DirectionalStageDistance(currentStage, candidateStage, previous);
            if (distance <= 0) continue;

            if (distance < bestDistance) {
                bestDistance = distance;
                stageSelected = &option;
                stageMatchesAtBestDistance = 1;
                selectedStage = candidateStage.ordinal;
            } else if (distance == bestDistance) {
                ++stageMatchesAtBestDistance;
            }
        }

        if (stageSelected && stageMatchesAtBestDistance == 1) {
            const auto result = threadApi_->NavigateToScene(threadID, stageSelected->firstHopSceneId.c_str());
            spdlog::info(
                "OCINEMA NavHelper thread={} direction={} strategy=STAGE_ADJACENT current='{}' currentStage={} candidateStage={} distance={} firstHop='{}' destination='{}' result={}",
                threadID, previous ? "PREVIOUS" : "NEXT", nav.currentSceneId,
                currentStage.ordinal, selectedStage, bestDistance, stageSelected->firstHopSceneId,
                stageSelected->destinationSceneId, ResultName(result));
            return;
        }
        if (stageSelected && stageMatchesAtBestDistance != 1) {
            spdlog::info(
                "OCINEMA NavHelper blocked thread={} direction={} strategy=STAGE_ADJACENT current='{}' currentStage={} distance={} matches={} reason=ambiguous-stage-route providerUiWake=DENY useNativeNumpad=1",
                threadID, previous ? "PREVIOUS" : "NEXT", nav.currentSceneId,
                currentStage.ordinal, bestDistance, stageMatchesAtBestDistance);
            return;
        }

        // Non-stage graphs retain the conservative authored semantic fallback.
        const auto wanted = previous ? NavigationSemantics::Role::Previous : NavigationSemantics::Role::Next;
        const NavigationOption* selected = nullptr;
        std::uint32_t matches = 0;
        for (const auto& option : nav.options) {
            if (NavigationSemantics::Classify(option.firstHopSceneId, option.destinationSceneId, option.description, option.icon) != wanted) continue;
            ++matches;
            if (!selected) selected = &option;
        }
        if (!selected) {
            spdlog::info(
                "OCINEMA NavHelper unavailable thread={} direction={} options={} reason=no-stage-adjacent-and-no-unique-authored-route nativeNumpadStillOwnedByOStim=1",
                threadID, previous ? "PREVIOUS" : "NEXT", nav.options.size());
            return;
        }
        if (matches != 1) {
            spdlog::info(
                "OCINEMA NavHelper blocked thread={} direction={} strategy=AUTHORED_UNIQUE matches={} reason=ambiguous-authored-route providerUiWake=DENY useNativeNumpad=1",
                threadID, previous ? "PREVIOUS" : "NEXT", matches);
            return;
        }

        const auto result = threadApi_->NavigateToScene(threadID, selected->firstHopSceneId.c_str());
        spdlog::info(
            "OCINEMA NavHelper thread={} direction={} strategy=AUTHORED_UNIQUE firstHop='{}' destination='{}' matches={} result={}",
            threadID, previous ? "PREVIOUS" : "NEXT", selected->firstHopSceneId,
            selected->destinationSceneId, matches, ResultName(result));
    }

    namespace
    {
        // OStim Standalone "Auto Speed Control" (MCM) is the GlobalVariable
        // OStimAutoSpeedControl (1 = on). While on, OStim changes the running scene's
        // speed on a timer, which swaps the clip (S2 -> S3 -> S4) under the Pose Editor.
        RE::TESGlobal* FindOStimAutoSpeedGlobal() noexcept
        {
            static RE::TESGlobal* cached = nullptr;
            if (cached) return cached;
            try {
                if (auto* global = RE::TESForm::LookupByEditorID<RE::TESGlobal>("OStimAutoSpeedControl"))
                    return cached = global;
                if (auto* data = RE::TESDataHandler::GetSingleton()) {
                    for (auto* global : data->GetFormArray<RE::TESGlobal>()) {
                        const char* id = global ? global->GetFormEditorID() : nullptr;
                        if (id && _stricmp(id, "OStimAutoSpeedControl") == 0) return cached = global;
                    }
                }
            } catch (...) {
            }
            return nullptr;
        }
        float editorHoldAutoSpeedSaved = 0.0F;
        bool editorHoldAutoSpeedSuppressed = false;

        // OStim exposes climax gating only through its Papyrus natives
        // (OThread.StallClimax / OThread.PermitClimax). Dispatch them as static
        // calls; OStim itself executes them. No OStim memory is touched.
        bool DispatchOThreadClimax(const char* function, std::uint32_t threadID, bool permitActors) noexcept
        {
            auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
            if (!vm) return false;
            RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback;
            RE::BSScript::IFunctionArguments* args = std::string_view(function) == "PermitClimax"
                ? RE::MakeFunctionArguments(static_cast<std::int32_t>(threadID), static_cast<bool>(permitActors))
                : RE::MakeFunctionArguments(static_cast<std::int32_t>(threadID));
            return vm->DispatchStaticCall(RE::BSFixedString("OThread"), RE::BSFixedString(function), args, callback);
        }

        // OActor.SetExcitement(Actor, float): OStim's own native; re-applied on
        // every hold heartbeat so excitement cannot progress behind the editor.
        bool DispatchOActorSetExcitement(std::uint32_t formId, float value) noexcept
        {
            auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
            auto* actor = RE::TESForm::LookupByID<RE::Actor>(formId);
            if (!vm || !actor) return false;
            RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback;
            auto* args = RE::MakeFunctionArguments(static_cast<RE::Actor*>(actor), static_cast<float>(value));
            return vm->DispatchStaticCall(RE::BSFixedString("OActor"), RE::BSFixedString("SetExcitement"), args, callback);
        }
    }

    void OStimBridge::HandleEditorHold(std::uint64_t providerSession, bool open) noexcept
    {
        const bool threadValid = activeThreadValid_.load(std::memory_order_acquire);
        const auto threadID = activeThread_.load(std::memory_order_acquire);
        if (!threadValid || !threadApi_ || !sceneApi_ || providerSession == 0 ||
            providerSession != ProviderSessionIdForThread(threadID)) {
            return;
        }

        if (!open) {
            if (editorHoldActive_.load(std::memory_order_acquire) &&
                editorHoldSession_.load(std::memory_order_acquire) == providerSession) {
                ReleaseEditorHold("EDITOR_CLOSED", true);
            }
            return;
        }

        // Open (also the heartbeat while open): idempotent. Re-suppress auto if it
        // came back behind the hold, e.g. through OStim's own native Auto key.
        const bool wasActive = editorHoldActive_.exchange(true, std::memory_order_acq_rel);
        editorHoldSession_.store(providerSession, std::memory_order_release);
        const bool autoNow = threadApi_->IsAutoMode(threadID);
        if (!wasActive) {
            editorHoldAutoWanted_.store(autoNow, std::memory_order_release);
            spdlog::info(
                "OCINEMA EditorHold ACQUIRED thread={} providerSession={} autoBefore={}",
                threadID, providerSession, autoNow ? "AUTO" : "MANUAL");
            spdlog::default_logger()->flush();
        } else if (autoNow) {
            editorHoldAutoWanted_.store(true, std::memory_order_release);
        }
        // Freeze excitement: snapshot once on acquire, re-apply on each heartbeat.
        {
            std::lock_guard guard(editorHoldExcitementLock_);
            if (!wasActive || editorHoldExcitement_.empty()) {
                editorHoldExcitement_.clear();
                std::array<OStimAPI::ActorData, 32> raw{};
                const auto count = std::min<std::uint32_t>(threadApi_->GetActorCount(threadID), 32U);
                const auto filled = count ? std::min(threadApi_->GetActors(threadID, raw.data(), count), count) : 0U;
                for (std::uint32_t i = 0; i < filled; ++i) {
                    if (raw[i].formID && std::isfinite(raw[i].excitement))
                        editorHoldExcitement_.emplace_back(raw[i].formID, raw[i].excitement);
                }
                for (const auto& [formId, value] : editorHoldExcitement_)
                    spdlog::info("OCINEMA EditorHold EXCITEMENT_FREEZE thread={} actor=0x{:08X} value={:.2f}", threadID, formId, value);
            }
            std::uint32_t applied = 0;
            for (const auto& [formId, value] : editorHoldExcitement_)
                if (DispatchOActorSetExcitement(formId, value)) ++applied;
            if (!wasActive)
                spdlog::info("OCINEMA EditorHold EXCITEMENT_FREEZE thread={} actors={} dispatched={}", threadID, editorHoldExcitement_.size(), applied);
        }
        // Pose Editor owns the clip: OStim must not climax (and then end the
        // thread / free the actors) behind it. Retried on each heartbeat until
        // the dispatch is accepted.
        if (!editorHoldClimaxStalled_.load(std::memory_order_acquire)) {
            const bool ok = DispatchOThreadClimax("StallClimax", threadID, false);
            if (ok) editorHoldClimaxStalled_.store(true, std::memory_order_release);
            spdlog::info("OCINEMA EditorHold CLIMAX_STALL thread={} dispatched={}", threadID, ok ? 1 : 0);
            spdlog::default_logger()->flush();
        }
        // Keep the clip fixed: hold off OStim's timed speed changes while the editor
        // owns the clip (restored on release). Re-checked on every heartbeat.
        if (auto* speedControl = FindOStimAutoSpeedGlobal()) {
            if (speedControl->value != 0.0F) {
                if (!editorHoldAutoSpeedSuppressed) {
                    editorHoldAutoSpeedSaved = speedControl->value;
                    editorHoldAutoSpeedSuppressed = true;
                }
                speedControl->value = 0.0F;
                spdlog::info("OCINEMA EditorHold AUTO_SPEED_SUPPRESSED thread={} previous={:.0f}", threadID, editorHoldAutoSpeedSaved);
                spdlog::default_logger()->flush();
            } else if (!wasActive) {
                spdlog::info("OCINEMA EditorHold AUTO_SPEED_CONTROL thread={} value=0 action=ALREADY_OFF", threadID);
            }
        } else if (!wasActive) {
            spdlog::warn("OCINEMA EditorHold AUTO_SPEED_CONTROL thread={} action=GLOBAL_NOT_FOUND", threadID);
        }
        if (autoNow) {
            const auto result = sceneApi_->SetAutoMode("OCinema", threadID, false);
            spdlog::info(
                "OCINEMA EditorHold AUTO_SUPPRESSED thread={} result={}",
                threadID, static_cast<std::uint32_t>(result));
            spdlog::default_logger()->flush();
        }
    }

    void OStimBridge::ReleaseEditorHold(const char* reason, bool restoreAuto) noexcept
    {
        const bool wasActive = editorHoldActive_.exchange(false, std::memory_order_acq_rel);
        const bool wanted = editorHoldAutoWanted_.exchange(false, std::memory_order_acq_rel);
        editorHoldSession_.store(0, std::memory_order_release);
        const bool climaxStalled = editorHoldClimaxStalled_.exchange(false, std::memory_order_acq_rel);
        std::size_t frozenActors = 0;
        {
            // Nothing to restore: excitement simply resumes from the frozen value.
            std::lock_guard guard(editorHoldExcitementLock_);
            frozenActors = editorHoldExcitement_.size();
            editorHoldExcitement_.clear();
        }
        bool autoSpeedRestored = false;
        if (editorHoldAutoSpeedSuppressed) {
            if (auto* speedControl = FindOStimAutoSpeedGlobal()) {
                speedControl->value = editorHoldAutoSpeedSaved;
                autoSpeedRestored = true;
            }
            editorHoldAutoSpeedSuppressed = false;
        }
        if (!wasActive) return;

        const bool threadValid = activeThreadValid_.load(std::memory_order_acquire);
        const auto threadID = activeThread_.load(std::memory_order_acquire);
        bool restored = false;
        if (restoreAuto && wanted && threadValid && threadApi_ && sceneApi_ &&
            !threadApi_->IsAutoMode(threadID)) {
            restored = sceneApi_->SetAutoMode("OCinema", threadID, true) == OStimAPI::Scene::APIResult::OK;
        }
        bool climaxPermitted = false;
        if (climaxStalled && threadValid && threadApi_ && threadApi_->IsThreadValid(threadID)) {
            // Undo only our own thread-level stall; per-actor stalls owned by
            // other mods stay untouched (PermitActors=false).
            climaxPermitted = DispatchOThreadClimax("PermitClimax", threadID, false);
        }
        spdlog::info(
            "OCINEMA EditorHold RELEASED reason={} thread={} autoWanted={} restored={} climaxStalled={} climaxPermitted={} excitementUnfrozen={} autoSpeedRestored={}",
            Safe(reason), threadID, wanted ? 1 : 0, restored ? 1 : 0, climaxStalled ? 1 : 0, climaxPermitted ? 1 : 0, frozenActors, autoSpeedRestored ? 1 : 0);
        spdlog::default_logger()->flush();
    }

    void OStimBridge::OnCinemaEvent(const CinemaAPI::V1::EventV1& event) noexcept
    {
        const bool threadValid = activeThreadValid_.load(std::memory_order_acquire);
        const auto threadID = activeThread_.load(std::memory_order_acquire);
        const auto providerSessionID = threadValid ? ProviderSessionIdForThread(threadID) : 0ULL;

        if (static_cast<std::uint32_t>(event.type) == kProviderEditorStateChanged) {
            HandleEditorHold(event.arg0, event.arg1 != 0);
            return;
        }

        switch (event.type) {
        case CinemaAPI::V1::EventType::ProviderNextRequested:
        case CinemaAPI::V1::EventType::ProviderPreviousRequested:
            // ABI values are retained, but BF26F retires universal Next/Previous
            // because OStim navigation is branching. TAB+WASD/F uses native
            // OStim Up/Down/Left/Right/Yes replay instead.
            spdlog::debug("OCINEMA NavHelper event={} action=RETIRED reason=BRANCHING_GRAPH",
                event.type == CinemaAPI::V1::EventType::ProviderNextRequested ? "NEXT" : "PREVIOUS");
            break;
        case CinemaAPI::V1::EventType::ProviderAutoToggleRequested:
            if (threadValid && event.arg0 == providerSessionID && sceneApi_) {
                if (editorHoldActive_.load(std::memory_order_acquire)) {
                    // Auto is held off while the Pose Editor owns the clip. Space still
                    // records what the user wants once the editor closes.
                    const bool wanted = !editorHoldAutoWanted_.load(std::memory_order_acquire);
                    editorHoldAutoWanted_.store(wanted, std::memory_order_release);
                    spdlog::info(
                        "OCINEMA AutoHelper thread={} held=EDITOR queuedAfterEditor={}",
                        threadID, wanted ? "AUTO" : "MANUAL");
                    break;
                }
                const bool current = threadApi_->IsAutoMode(threadID);
                const auto result = sceneApi_->SetAutoMode("OCinema", threadID, !current);
                spdlog::info(
                    "OCINEMA AutoHelper thread={} from={} to={} result={}",
                    threadID, current ? "AUTO" : "MANUAL", (!current) ? "AUTO" : "MANUAL",
                    static_cast<std::uint32_t>(result));
            }
            break;
        case CinemaAPI::V1::EventType::ProviderSelectRequested:
            // Reserved API event. BF26F F Select is replayed directly as OStim keyYes.
            break;
        case CinemaAPI::V1::EventType::ProviderSessionStarted:
            if (threadValid && event.arg0 == providerSessionID) {
                cinemaBeginQueued_.store(false, std::memory_order_release);
                cinemaBeginQueuedAtMs_.store(0, std::memory_order_release);
                cinemaSessionActive_.store(true, std::memory_order_release);
                spdlog::info(
                    "OCINEMA Cinema provider session STARTED cinemaSession={} providerSession={} ostimThread={}",
                    event.sessionId, event.arg0, threadID);
            }
            break;
        case CinemaAPI::V1::EventType::ProviderSessionEnded:
            if (event.arg0 != 0) {
                if (editorHoldActive_.load(std::memory_order_acquire) &&
                    editorHoldSession_.load(std::memory_order_acquire) == event.arg0) {
                    // Cinema left while the hold was active: give the user their auto
                    // mode back if the OStim thread is still alive.
                    ReleaseEditorHold("CINEMA_SESSION_ENDED", threadValid);
                }
                if (!threadValid || event.arg0 == providerSessionID) {
                    cinemaBeginQueued_.store(false, std::memory_order_release);
                    cinemaBeginQueuedAtMs_.store(0, std::memory_order_release);
                    cinemaSessionActive_.store(false, std::memory_order_release);
                    ForgetSubmittedConfig();
                }
                spdlog::info(
                    "OCINEMA Cinema provider session ENDED cinemaSession={} providerSession={} ostimThread={} activeValid={}",
                    event.sessionId, event.arg0, threadID, threadValid ? 1 : 0);
            }
            break;
        case CinemaAPI::V1::EventType::WorldPauseChanged:
            spdlog::info("OCINEMA WorldPause state={}", event.arg0 ? "PAUSED" : "RUNNING");
            break;
        default:
            break;
        }
    }
}
