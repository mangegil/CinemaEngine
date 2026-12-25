#include "Public/PublicApiService.h"

#include "Compat/FreeFlyCamAdapter.h"
#include "Core/CommandInbox.h"
#include "Control/WorldTimeLeaseManager.h"
#include "Runtime/MainThreadEventPump.h"
#include "Runtime/StandaloneCameraRuntime.h"

#include <algorithm>

namespace Cinema::Public
{
    namespace
    {
        [[nodiscard]] std::uint64_t Capabilities() noexcept
        {
            std::uint64_t caps = CinemaAPI::V1::CAP_RUNTIME_SESSION | CinemaAPI::V1::CAP_ORBIT | CinemaAPI::V1::CAP_DRONE |
                CinemaAPI::V1::CAP_EDITOR_STANDALONE | CinemaAPI::V1::CAP_DIAGNOSTICS | CinemaAPI::V1::CAP_EVENT_INSPECTOR |
                CinemaAPI::V1::CAP_SCENE_CONTEXT | CinemaAPI::V1::CAP_CONTROL_PROFILES | CinemaAPI::V1::CAP_WORLD_TIME |
                CinemaAPI::V1::CAP_EXTERNAL_PROVIDER | CinemaAPI::V1::CAP_PROVIDER_CONTROLS | CinemaAPI::V1::CAP_WORLD_PAUSE |
                CinemaAPI::V1::CAP_PROVIDER_NATIVE_REPLAY;
            if (Cinema::Compat::FreeFlyCamAdapter::GetSingleton().Available()) caps |= CinemaAPI::V1::CAP_FREEFLYCAM;
            return caps;
        }

        [[nodiscard]] bool ValidateExternalConfig(const CinemaAPI::V1::ExternalSceneConfigV1* input) noexcept
        {
            if (!input || input->structSize < sizeof(CinemaAPI::V1::ExternalSceneConfigV1)) return false;
            if (input->providerSessionId == 0) return false;
            if (input->actorCount == 0 || input->actorCount > CinemaAPI::V1::kMaxExternalActors) return false;
            if (input->controls.structSize < sizeof(CinemaAPI::V1::ExternalControlProfileV1)) return false;
            return true;
        }

        void CopyExternalPayload(const CinemaAPI::V1::ExternalSceneConfigV1& input, Cinema::Core::ExternalScenePayload& output) noexcept
        {
            output.providerSessionId = input.providerSessionId;
            output.flags = input.flags;
            output.actorCount = std::min<std::uint32_t>(input.actorCount, static_cast<std::uint32_t>(output.actorFormIds.size()));
            for (std::uint32_t i = 0; i < output.actorCount; ++i) output.actorFormIds[i] = input.actorFormIds[i];
            output.controls.enabled = (input.flags & CinemaAPI::V1::EXTERNAL_SCENE_LEFT_HAND_ORBIT) != 0;
            output.controls.flags = input.controls.flags;
            output.controls.orbitUp = input.controls.orbitUp;
            output.controls.orbitDown = input.controls.orbitDown;
            output.controls.orbitLeft = input.controls.orbitLeft;
            output.controls.orbitRight = input.controls.orbitRight;
            output.controls.rollLeft = input.controls.rollLeft;
            output.controls.rollRight = input.controls.rollRight;
            output.controls.select = input.controls.select;
            output.controls.toggleAuto = input.controls.toggleAuto;
            output.controls.panModifier = input.controls.panModifier;
            output.controls.lensModifier = input.controls.lensModifier;
            output.controls.freeCamToggle = input.controls.freeCamToggle;
            output.controls.nativeKeyCount = std::min<std::uint32_t>(
                input.controls.nativeKeyCount,
                static_cast<std::uint32_t>(output.controls.nativeKeys.size()));
            for (std::uint32_t i = 0; i < output.controls.nativeKeyCount; ++i) {
                output.controls.nativeKeys[i] = input.controls.nativeKeys[i];
            }
            output.controls.nativeSinkModule = input.controls.nativeSinkModule;
            output.controls.nativeSinkModule.back() = '\0';
        }

        [[nodiscard]] CinemaAPI::V1::Result SubmitInternal(Cinema::Core::Command& command, CinemaAPI::V1::CommandTicket* ticket) noexcept
        {
            if (!ticket) return CinemaAPI::V1::Result::InvalidArgument;
            Cinema::Core::CommandTicket internal{};
            if (Cinema::Runtime::MainThreadEventPump::GetSingleton().CommandInbox().Submit(command, internal) != Cinema::Core::CommandSubmitResult::Accepted) {
                return CinemaAPI::V1::Result::QueueFull;
            }
            ticket->value = internal;
            return CinemaAPI::V1::Result::Ok;
        }
    }

    PublicApiService& PublicApiService::GetSingleton() noexcept
    {
        static PublicApiService service;
        return service;
    }

    const CinemaAPI::V1::CinemaAPIv1* PublicApiService::Api() noexcept
    {
        api_.structSize = sizeof(api_);
        api_.abiVersion = CinemaAPI::V1::kAbiVersion;
        api_.capabilities = Capabilities();
        api_.Submit = &Submit;
        api_.CopyState = &CopyState;
        api_.RegisterSink = &RegisterSink;
        api_.UnregisterSink = &UnregisterSink;
        api_.BeginExternalScene = &BeginExternalScene;
        api_.UpdateExternalScene = &UpdateExternalScene;
        api_.EndExternalScene = &EndExternalScene;
        return &api_;
    }

    bool PublicApiService::HasSink() const noexcept
    {
        std::lock_guard guard(lock_);
        for (const auto& sink : sinks_) if (sink.token.value != 0 && sink.callback) return true;
        return false;
    }

    CinemaAPI::V1::Result PublicApiService::Submit(const CinemaAPI::V1::CommandV1* input, CinemaAPI::V1::CommandTicket* ticket) noexcept
    {
        if (!input || !ticket || input->structSize < sizeof(CinemaAPI::V1::CommandV1)) return CinemaAPI::V1::Result::InvalidArgument;
        Cinema::Core::Command command{};
        switch (input->type) {
        case CinemaAPI::V1::CommandType::RequestEditorOpen:
            command.kind = Cinema::Core::CommandKind::RequestEditor;
            break;
        case CinemaAPI::V1::CommandType::SetModeOrbit:
            command.kind = Cinema::Core::CommandKind::SetModeOrbit;
            break;
        case CinemaAPI::V1::CommandType::SetModeDrone:
            command.kind = Cinema::Core::CommandKind::SetModeDrone;
            break;
        case CinemaAPI::V1::CommandType::SetModeFree:
            command.kind = Cinema::Core::CommandKind::SetModeExternalFree;
            break;
        case CinemaAPI::V1::CommandType::ToggleWorldPause:
            command.kind = Cinema::Core::CommandKind::ToggleWorldPause;
            break;
        default:
            return CinemaAPI::V1::Result::Unsupported;
        }
        command.arg0 = input->arg0;
        command.arg1 = input->arg1;
        return SubmitInternal(command, ticket);
    }

    CinemaAPI::V1::Result PublicApiService::BeginExternalScene(
        const CinemaAPI::V1::ExternalSceneConfigV1* input,
        CinemaAPI::V1::CommandTicket* ticket) noexcept
    {
        if (!ValidateExternalConfig(input) || !ticket) return CinemaAPI::V1::Result::InvalidArgument;
        Cinema::Core::Command command{};
        command.kind = Cinema::Core::CommandKind::BeginExternalScene;
        CopyExternalPayload(*input, command.external);
        return SubmitInternal(command, ticket);
    }

    CinemaAPI::V1::Result PublicApiService::UpdateExternalScene(
        const CinemaAPI::V1::ExternalSceneConfigV1* input,
        CinemaAPI::V1::CommandTicket* ticket) noexcept
    {
        if (!ValidateExternalConfig(input) || !ticket) return CinemaAPI::V1::Result::InvalidArgument;
        Cinema::Core::Command command{};
        command.kind = Cinema::Core::CommandKind::UpdateExternalScene;
        CopyExternalPayload(*input, command.external);
        return SubmitInternal(command, ticket);
    }

    CinemaAPI::V1::Result PublicApiService::EndExternalScene(
        CinemaAPI::V1::ProviderSessionId providerSessionId,
        CinemaAPI::V1::CommandTicket* ticket) noexcept
    {
        if (providerSessionId == 0 || !ticket) return CinemaAPI::V1::Result::InvalidArgument;
        Cinema::Core::Command command{};
        command.kind = Cinema::Core::CommandKind::EndExternalScene;
        command.arg0 = providerSessionId;
        return SubmitInternal(command, ticket);
    }

    CinemaAPI::V1::Result PublicApiService::CopyState(CinemaAPI::V1::StateSnapshotV1* output) noexcept
    {
        if (!output || output->structSize < sizeof(CinemaAPI::V1::StateSnapshotV1)) return CinemaAPI::V1::Result::InvalidArgument;
        const auto snapshot = Cinema::Runtime::MainThreadEventPump::GetSingleton().Snapshot();
        const auto ui = Cinema::Runtime::StandaloneCameraRuntime::GetSingleton().UiState();
        output->abiVersion = CinemaAPI::V1::kAbiVersion;
        output->capabilities = Capabilities();
        output->revision = snapshot.ledgerSequence;
        output->sessionId = snapshot.runtime.identity.sessionId;
        output->sessionState = static_cast<std::uint32_t>(snapshot.runtime.state);
        output->cameraMode = static_cast<std::uint32_t>(ui.mode);
        output->flags = snapshot.invariant.ZeroResourceGate() ? 1U : 0U;
        if (Cinema::Control::WorldTimeLeaseManager::GetSingleton().Paused()) output->flags |= 1U << 1;
        output->reserved = 0U;
        return CinemaAPI::V1::Result::Ok;
    }

    CinemaAPI::V1::Result PublicApiService::RegisterSink(CinemaAPI::V1::EventCallbackV1 callback, void* user, CinemaAPI::V1::SinkToken* token) noexcept
    {
        if (!callback || !token) return CinemaAPI::V1::Result::InvalidArgument;
        auto& service = GetSingleton();
        std::lock_guard guard(service.lock_);
        for (auto& slot : service.sinks_) {
            if (slot.token.value == 0) {
                slot = { CinemaAPI::V1::SinkToken{ service.nextSink_++ }, callback, user };
                *token = slot.token;
                return CinemaAPI::V1::Result::Ok;
            }
        }
        return CinemaAPI::V1::Result::Busy;
    }

    CinemaAPI::V1::Result PublicApiService::UnregisterSink(CinemaAPI::V1::SinkToken token) noexcept
    {
        auto& service = GetSingleton();
        std::lock_guard guard(service.lock_);
        for (auto& slot : service.sinks_) {
            if (slot.token.value == token.value) {
                slot = {};
                return CinemaAPI::V1::Result::Ok;
            }
        }
        return CinemaAPI::V1::Result::Unavailable;
    }

    void PublicApiService::PublishProviderEvent(
        CinemaAPI::V1::EventType type,
        std::uint64_t sessionId,
        std::uint64_t arg0,
        std::uint64_t arg1) noexcept
    {
        std::array<Sink, 8> copy{};
        std::uint64_t sequence{};
        {
            std::lock_guard guard(lock_);
            copy = sinks_;
            sequence = ++eventSequence_;
        }
        CinemaAPI::V1::EventV1 event{};
        event.structSize = sizeof(event);
        event.type = type;
        event.sequence = sequence;
        event.sessionId = sessionId;
        event.arg0 = arg0;
        event.arg1 = arg1;
        for (const auto& sink : copy) if (sink.token.value != 0 && sink.callback) sink.callback(&event, sink.user);
    }

    void PublicApiService::PublishEditorOpen(std::uint64_t sessionId) noexcept
    {
        PublishProviderEvent(CinemaAPI::V1::EventType::EditorOpenRequested, sessionId);
    }
}

CINEMA_API_EXPORT const CinemaAPI::V1::CinemaAPIv1* RequestCinemaAPI(
    std::uint32_t requestedAbi,
    const char* consumerName,
    std::uint32_t consumerVersion) noexcept
{
    (void)consumerName;
    (void)consumerVersion;
    if (requestedAbi != CinemaAPI::V1::kAbiVersion) return nullptr;
    return Cinema::Public::PublicApiService::GetSingleton().Api();
}
