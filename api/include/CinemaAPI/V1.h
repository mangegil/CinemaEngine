#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#if defined(_WIN32) && defined(CINEMA_API_EXPORTS)
#  define CINEMA_API_EXPORT extern "C" __declspec(dllexport)
#else
#  define CINEMA_API_EXPORT extern "C"
#endif

namespace CinemaAPI::V1
{
    inline constexpr std::uint32_t kAbiVersion = 1;
    inline constexpr char kRequestSymbol[] = "RequestCinemaAPI";
    inline constexpr std::size_t kMaxConsumerName = 48;
    inline constexpr std::size_t kMaxExternalActors = 8;
    inline constexpr std::size_t kMaxExternalNativeKeys = 24;
    inline constexpr std::size_t kMaxExternalSinkModule = 32;

    using SessionId = std::uint64_t;
    using HostId = std::uint64_t;
    using SceneEpoch = std::uint64_t;
    using WriterEpoch = std::uint64_t;
    using Sequence = std::uint64_t;
    using ProviderSessionId = std::uint64_t;

    struct Identity final
    {
        SessionId sessionId;
        HostId hostId;
        SceneEpoch sceneEpoch;
        WriterEpoch writerEpoch;
        Sequence sequence;
    };

    enum class Result : std::uint32_t
    {
        Ok = 0,
        Unsupported = 1,
        InvalidArgument = 2,
        AbiMismatch = 3,
        NotReady = 4,
        QueueFull = 5,
        InternalError = 6,
        Busy = 7,
        Unavailable = 8,
        Stale = 9
    };

    enum Capability : std::uint64_t
    {
        CAP_RUNTIME_SESSION = 1ull << 0,
        CAP_ORBIT = 1ull << 1,
        CAP_DRONE = 1ull << 2,
        CAP_PRESET_PLAYBACK = 1ull << 3,
        CAP_EDITOR_STANDALONE = 1ull << 4,
        CAP_EDITOR_OVERLAY = 1ull << 5,
        CAP_PACKAGE_VALIDATION = 1ull << 6,
        CAP_OSTIM_ADAPTER = 1ull << 7,
        CAP_FREEFLYCAM = 1ull << 8,
        CAP_DIAGNOSTICS = 1ull << 9,
        CAP_EVENT_INSPECTOR = 1ull << 10,
        CAP_SCENE_CONTEXT = 1ull << 11,
        CAP_CONTROL_PROFILES = 1ull << 12,
        CAP_INTERRUPTION_POLICY = 1ull << 13,
        CAP_BODY_MORPH = 1ull << 14,
        CAP_FACE_MORPH = 1ull << 15,
        CAP_FACE_PERFORMANCE = 1ull << 16,
        CAP_SKELETON_POSE = 1ull << 17,
        CAP_LIGHTING = 1ull << 18,
        CAP_ENVIRONMENT = 1ull << 19,
        CAP_ACTOR_BLOCKING = 1ull << 20,
        CAP_ANIMATION_TRACK = 1ull << 21,
        CAP_PROP_TRACK = 1ull << 22,
        CAP_WORLD_TIME = 1ull << 23,
        // Appended to ABI-v1. Old consumers remain valid because the function
        // table prefix is unchanged and structSize is monotonic.
        CAP_EXTERNAL_PROVIDER = 1ull << 24,
        CAP_PROVIDER_CONTROLS = 1ull << 25,
        CAP_WORLD_PAUSE = 1ull << 26,
        CAP_PROVIDER_NATIVE_REPLAY = 1ull << 27
    };

    enum class CameraMode : std::uint32_t
    {
        Orbit = 0,
        Drone = 1,
        Free = 2
    };

    enum ExternalControlFlags : std::uint32_t
    {
        EXTERNAL_CONTROL_NONE = 0,
        // Provider requests a filtered, provider-only replay of its own native
        // configured keys. Cinema still returns kStop to the global input source;
        // only InputEvent sinks whose vtable belongs to nativeSinkModule receive
        // the filtered provider key chain.
        EXTERNAL_CONTROL_NATIVE_REPLAY = 1u << 0,
        // BF26F OCinema contract: TAB switches provider left-hand WASD between
        // Cinema camera control and provider navigation. nativeKeys[0..4] carry
        // the provider's configured Up/Down/Left/Right/Yes keys respectively.
        // This reuses existing ABI-v1 storage; struct sizes remain unchanged.
        EXTERNAL_CONTROL_WASD_NAV_REMAP = 1u << 1
    };

    enum ExternalSceneFlags : std::uint32_t
    {
        EXTERNAL_SCENE_NONE = 0,
        // Provider expects a native FreeCamera begin shortly after the scene
        // starts (OStim default). Cinema arms the host and adopts that begin
        // instead of issuing a competing TFC toggle.
        EXTERNAL_SCENE_ADOPT_NATIVE_TFC = 1u << 0,
        // While Orbit owns the camera, use the provider's left-hand semantic
        // profile instead of the ordinary Orbit mouse-only profile.
        EXTERNAL_SCENE_LEFT_HAND_ORBIT = 1u << 1
    };

    inline constexpr std::size_t kExternalNavUpSlot = 0;
    inline constexpr std::size_t kExternalNavDownSlot = 1;
    inline constexpr std::size_t kExternalNavLeftSlot = 2;
    inline constexpr std::size_t kExternalNavRightSlot = 3;
    inline constexpr std::size_t kExternalNavYesSlot = 4;
    inline constexpr std::size_t kExternalNavSemanticSlots = 5;

    struct ExternalControlProfileV1 final
    {
        std::uint32_t structSize;
        std::uint32_t flags;
        std::uint32_t orbitUp;
        std::uint32_t orbitDown;
        std::uint32_t orbitLeft;
        std::uint32_t orbitRight;
        std::uint32_t rollLeft;
        std::uint32_t rollRight;
        // Optional provider select key. OCinema uses F = native OStim Yes/Select.
        std::uint32_t select;
        // Optional provider helper. OCinema uses Space for Auto/Manual;
        // Shift+Space remains Cinema World Pause and has chord precedence.
        std::uint32_t toggleAuto;
        std::uint32_t panModifier;
        std::uint32_t lensModifier;

        // Camera semantic owned by Cinema while an external scene is active.
        // OCinema maps OStim's configured FreeCam key here instead of allowing
        // OStim to toggle native TFC behind Cinema's host ownership.
        std::uint32_t freeCamToggle;

        // Provider-native control replay. Keys use OStim/SKSE unified key codes
        // (keyboard 0..255, mouse 256+, gamepad macro codes).
        std::uint32_t nativeKeyCount;
        std::array<std::uint32_t, kMaxExternalNativeKeys> nativeKeys;
        std::array<char, kMaxExternalSinkModule> nativeSinkModule;
    };

    struct ExternalSceneConfigV1 final
    {
        std::uint32_t structSize;
        std::uint32_t flags;
        ProviderSessionId providerSessionId;
        std::uint32_t actorCount;
        std::uint32_t reserved;
        std::array<std::uint32_t, kMaxExternalActors> actorFormIds;
        ExternalControlProfileV1 controls;
    };

    enum class CommandType : std::uint32_t
    {
        None = 0,
        RequestEditorOpen = 1,
        SetModeOrbit = 2,
        SetModeDrone = 3,
        SetModeFree = 4,
        ToggleWorldPause = 5
    };

    enum class EventType : std::uint32_t
    {
        None = 0,
        EditorOpenRequested = 1,
        ProviderSelectRequested = 2,
        ProviderAutoToggleRequested = 3,
        ProviderSessionStarted = 4,
        ProviderSessionEnded = 5,
        WorldPauseChanged = 6,
        // Retired in BF26F; values retained for ABI-v1 compatibility only.
        ProviderNextRequested = 7,
        ProviderPreviousRequested = 8
    };

    struct CommandV1 final
    {
        std::uint32_t structSize;
        CommandType type;
        SessionId sessionId;
        std::uint64_t arg0;
        std::uint64_t arg1;
    };

    struct StateSnapshotV1 final
    {
        std::uint32_t structSize;
        std::uint32_t abiVersion;
        std::uint64_t capabilities;
        std::uint64_t revision;
        SessionId sessionId;
        std::uint32_t sessionState;
        std::uint32_t cameraMode;
        std::uint32_t flags;
        std::uint32_t reserved;
    };

    struct EventV1 final
    {
        std::uint32_t structSize;
        EventType type;
        Sequence sequence;
        SessionId sessionId;
        std::uint64_t arg0;
        std::uint64_t arg1;
    };

    struct CommandTicket final
    {
        std::uint64_t value;
    };

    struct SinkToken final
    {
        std::uint64_t value;
    };

    using EventCallbackV1 = void (*)(const EventV1*, void*) noexcept;

    struct CinemaAPIv1 final
    {
        std::uint32_t structSize;
        std::uint32_t abiVersion;
        std::uint64_t capabilities;
        Result (*Submit)(const CommandV1*, CommandTicket*) noexcept;
        Result (*CopyState)(StateSnapshotV1*) noexcept;
        Result (*RegisterSink)(EventCallbackV1, void*, SinkToken*) noexcept;
        Result (*UnregisterSink)(SinkToken) noexcept;

        // ABI-v1 tail extension used by optional provider DLLs such as OCinema.
        // Existing BTS/older consumers only read the unchanged prefix above.
        Result (*BeginExternalScene)(const ExternalSceneConfigV1*, CommandTicket*) noexcept;
        Result (*UpdateExternalScene)(const ExternalSceneConfigV1*, CommandTicket*) noexcept;
        Result (*EndExternalScene)(ProviderSessionId, CommandTicket*) noexcept;
    };

    using RequestCinemaAPIFn = const CinemaAPIv1* (*)(
        std::uint32_t requestedAbi,
        const char* consumerName,
        std::uint32_t consumerVersion) noexcept;

    [[nodiscard]] constexpr ExternalControlProfileV1 EmptyExternalControlProfile() noexcept
    {
        ExternalControlProfileV1 out{};
        out.structSize = sizeof(ExternalControlProfileV1);
        return out;
    }

    [[nodiscard]] constexpr CinemaAPIv1 EmptyAPI() noexcept
    {
        return CinemaAPIv1{
            sizeof(CinemaAPIv1),
            kAbiVersion,
            0,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr
        };
    }

    [[nodiscard]] constexpr bool HasCapability(const CinemaAPIv1& api, Capability capability) noexcept
    {
        return (api.capabilities & static_cast<std::uint64_t>(capability)) != 0;
    }

    static_assert(std::is_trivial_v<Identity> && std::is_standard_layout_v<Identity>);
    static_assert(std::is_trivial_v<ExternalControlProfileV1> && std::is_standard_layout_v<ExternalControlProfileV1>);
    static_assert(std::is_trivial_v<ExternalSceneConfigV1> && std::is_standard_layout_v<ExternalSceneConfigV1>);
    static_assert(std::is_trivial_v<CommandV1> && std::is_standard_layout_v<CommandV1>);
    static_assert(std::is_trivial_v<StateSnapshotV1> && std::is_standard_layout_v<StateSnapshotV1>);
    static_assert(std::is_trivial_v<EventV1> && std::is_standard_layout_v<EventV1>);
    static_assert(std::is_trivial_v<CommandTicket> && std::is_standard_layout_v<CommandTicket>);
    static_assert(std::is_trivial_v<SinkToken> && std::is_standard_layout_v<SinkToken>);
    static_assert(std::is_trivial_v<CinemaAPIv1> && std::is_standard_layout_v<CinemaAPIv1>);
}

CINEMA_API_EXPORT const CinemaAPI::V1::CinemaAPIv1* RequestCinemaAPI(
    std::uint32_t requestedAbi,
    const char* consumerName,
    std::uint32_t consumerVersion) noexcept;
