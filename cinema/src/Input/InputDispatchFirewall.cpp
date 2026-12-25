// R010I-A BUILD GATE: paired with InputRouter R010I pre-dispatch authority ABI.
#include "Input/InputDispatchFirewall.h"

#include "Input/InputRouter.h"
#include "Input/MovementReversalPolicy.h"
#include "Control/ControlLeaseManager.h"
#include "Skyrim/ThirdPersonRollHook.h"

#include "REL/Relocation.h"
#include "SKSE/SKSE.h"

#include <Windows.h>

#include <cstddef>
#include <cmath>
#include <cstring>
#include <limits>

#include <array>

namespace Cinema::Input
{
    namespace
    {
        thread_local bool g_nativePovForwarding = false;

        [[nodiscard]] std::uint32_t CountNativePovTfcContexts() noexcept
        {
            auto* controls = RE::ControlMap::GetSingleton();
            if (!controls) return 0;
            std::uint32_t count = 0;
            for (const auto context : controls->contextPriorityStack) {
                if (context == RE::ControlMap::InputContextID::kTFCMode) ++count;
            }
            return count;
        }

        enum class CardinalMovement : std::uint8_t
        {
            None = 0,
            Forward,
            Back,
            Left,
            Right
        };

        struct CardinalDispatchTrace final
        {
            RE::ButtonEvent* button{};
            CardinalMovement cardinal{ CardinalMovement::None };
            std::uint64_t trace{};
            RE::NiPoint2 moveBefore{};
            RE::NiPoint2 prevBefore{};
            bool autoMoveBefore{};
            bool axisExpectedClear{};
            RE::BSFixedString rawUserEvent{};
            RE::BSFixedString gameplayBinding{};
        };

        struct PendingCardinalRelease final
        {
            bool active{};
            CardinalMovement cardinal{ CardinalMovement::None };
            std::uint64_t trace{};
            std::uint64_t startedMs{};
            RE::NiPoint3 positionAtRelease{};
            std::uint8_t emittedMask{};
        };

        std::array<bool, 4> g_keyboardCardinalHeld{};
        std::array<PendingCardinalRelease, 2> g_pendingCardinalRelease{};
        std::atomic_uint64_t g_cardinalTrace{};

        // R31 keeps the accepted Player POV movement lane frozen. Non-POV
        // Orbit/Drone gameplay observes true opposite-key reversals only for
        // diagnostic correlation; movement and camera transforms remain
        // byte-for-byte Skyrim-owned at this layer.
        std::array<bool, 4> g_gameplayCardinalHeld{};
        std::array<std::uint64_t, 4> g_gameplayCardinalLastReleaseMs{};
        bool g_gameplayReversalLaneActive = false;

        struct GameplayReversalTrace final
        {
            CardinalMovement cardinal{ CardinalMovement::None };
            std::uint64_t trace{};
            float desiredSign{};
            float moveAxisBefore{};
            float prevAxisBefore{};
        };

        [[nodiscard]] RE::BSFixedString ResolveGameplayBinding(const RE::ButtonEvent* button) noexcept
        {
            if (!button) return {};
            auto* controls = RE::ControlMap::GetSingleton();
            if (!controls) return button->userEvent;
            const auto mapped = controls->GetUserEventName(
                button->GetIDCode(), button->GetDevice(), RE::ControlMap::InputContextID::kGameplay);
            return mapped.empty() ? button->userEvent : RE::BSFixedString(mapped);
        }

        [[nodiscard]] CardinalMovement ResolveCardinalMovement(const RE::ButtonEvent* button) noexcept
        {
            const auto* events = RE::UserEvents::GetSingleton();
            if (!button || !events) return CardinalMovement::None;
            const auto mapped = ResolveGameplayBinding(button);
            if (mapped == events->forward) return CardinalMovement::Forward;
            if (mapped == events->back) return CardinalMovement::Back;
            if (mapped == events->strafeLeft) return CardinalMovement::Left;
            if (mapped == events->strafeRight) return CardinalMovement::Right;
            return CardinalMovement::None;
        }

        [[nodiscard]] const char* CardinalName(CardinalMovement cardinal) noexcept
        {
            switch (cardinal) {
            case CardinalMovement::Forward: return "Forward";
            case CardinalMovement::Back: return "Back";
            case CardinalMovement::Left: return "StrafeLeft";
            case CardinalMovement::Right: return "StrafeRight";
            default: return "None";
            }
        }

        [[nodiscard]] const char* CardinalKeyLabel(std::uint32_t scan) noexcept
        {
            switch (scan) {
            case 17: return "W";
            case 30: return "A";
            case 31: return "S";
            case 32: return "D";
            default: return "REMAPPED";
            }
        }

        [[nodiscard]] const char* ButtonEdge(const RE::ButtonEvent* button) noexcept
        {
            if (!button) return "NONE";
            if (button->Value() <= 0.0F) return "UP";
            return button->HeldDuration() > 0.0F ? "HELD" : "DOWN";
        }

        void UpdateCardinalHeld(CardinalMovement cardinal, bool pressed) noexcept
        {
            switch (cardinal) {
            case CardinalMovement::Forward: g_keyboardCardinalHeld[0] = pressed; break;
            case CardinalMovement::Back: g_keyboardCardinalHeld[1] = pressed; break;
            case CardinalMovement::Left: g_keyboardCardinalHeld[2] = pressed; break;
            case CardinalMovement::Right: g_keyboardCardinalHeld[3] = pressed; break;
            default: break;
            }
        }

        [[nodiscard]] constexpr std::size_t CardinalHeldIndex(CardinalMovement cardinal) noexcept
        {
            switch (cardinal) {
            case CardinalMovement::Forward: return 0U;
            case CardinalMovement::Back: return 1U;
            case CardinalMovement::Left: return 2U;
            case CardinalMovement::Right: return 3U;
            default: return 4U;
            }
        }

        [[nodiscard]] constexpr CardinalMovement OppositeCardinal(CardinalMovement cardinal) noexcept
        {
            switch (cardinal) {
            case CardinalMovement::Forward: return CardinalMovement::Back;
            case CardinalMovement::Back: return CardinalMovement::Forward;
            case CardinalMovement::Left: return CardinalMovement::Right;
            case CardinalMovement::Right: return CardinalMovement::Left;
            default: return CardinalMovement::None;
            }
        }

        [[nodiscard]] constexpr float CardinalDesiredSign(CardinalMovement cardinal) noexcept
        {
            switch (cardinal) {
            case CardinalMovement::Forward:
            case CardinalMovement::Right:
                return 1.0F;
            case CardinalMovement::Back:
            case CardinalMovement::Left:
                return -1.0F;
            default:
                return 0.0F;
            }
        }

        void UpdateGameplayCardinalHeld(CardinalMovement cardinal, bool pressed) noexcept
        {
            const auto index = CardinalHeldIndex(cardinal);
            if (index < g_gameplayCardinalHeld.size()) g_gameplayCardinalHeld[index] = pressed;
        }

        [[nodiscard]] bool GameplayCardinalHeld(CardinalMovement cardinal) noexcept
        {
            const auto index = CardinalHeldIndex(cardinal);
            return index < g_gameplayCardinalHeld.size() && g_gameplayCardinalHeld[index];
        }

        [[nodiscard]] std::uint8_t GameplayCardinalMask() noexcept
        {
            std::uint8_t mask = 0;
            if (g_gameplayCardinalHeld[0]) mask |= 0x01U; // W / Forward
            if (g_gameplayCardinalHeld[1]) mask |= 0x02U; // S / Back
            if (g_gameplayCardinalHeld[2]) mask |= 0x04U; // A / Left
            if (g_gameplayCardinalHeld[3]) mask |= 0x08U; // D / Right
            return mask;
        }

        [[nodiscard]] bool CardinalAxisExpectedClear(CardinalMovement cardinal) noexcept
        {
            if (cardinal == CardinalMovement::Forward || cardinal == CardinalMovement::Back) {
                return !g_keyboardCardinalHeld[0] && !g_keyboardCardinalHeld[1];
            }
            if (cardinal == CardinalMovement::Left || cardinal == CardinalMovement::Right) {
                return !g_keyboardCardinalHeld[2] && !g_keyboardCardinalHeld[3];
            }
            return false;
        }

        [[nodiscard]] bool CardinalAxisCleared(CardinalMovement cardinal, const RE::NiPoint2& move) noexcept
        {
            constexpr float epsilon = 0.0001F;
            if (cardinal == CardinalMovement::Forward || cardinal == CardinalMovement::Back) {
                return std::fabs(move.y) <= epsilon;
            }
            if (cardinal == CardinalMovement::Left || cardinal == CardinalMovement::Right) {
                return std::fabs(move.x) <= epsilon;
            }
            return true;
        }

        [[nodiscard]] std::size_t CardinalAxisIndex(CardinalMovement cardinal) noexcept
        {
            return (cardinal == CardinalMovement::Forward || cardinal == CardinalMovement::Back) ? 0U : 1U;
        }

        [[nodiscard]] float CardinalAxisValue(CardinalMovement cardinal, const RE::NiPoint2& move) noexcept
        {
            return (cardinal == CardinalMovement::Forward || cardinal == CardinalMovement::Back) ? move.y : move.x;
        }

        void ScheduleCardinalReleaseObservation(CardinalMovement cardinal, std::uint64_t trace) noexcept
        {
            if (cardinal == CardinalMovement::None) return;
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player) return;
            auto& pending = g_pendingCardinalRelease[CardinalAxisIndex(cardinal)];
            pending.active = true;
            pending.cardinal = cardinal;
            pending.trace = trace;
            pending.startedMs = ::GetTickCount64();
            pending.positionAtRelease = player->GetPosition();
            pending.emittedMask = 0;
        }

        void ObserveCardinalRelease() noexcept
        {
            auto* controls = RE::PlayerControls::GetSingleton();
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!controls || !player) return;

            constexpr std::array<std::uint64_t, 3> checkpoints{ 50ULL, 125ULL, 250ULL };
            constexpr float settledEpsilon = 0.05F;
            const auto now = ::GetTickCount64();
            const auto currentPos = player->GetPosition();

            for (auto& pending : g_pendingCardinalRelease) {
                if (!pending.active) continue;
                if (!CardinalAxisExpectedClear(pending.cardinal)) {
                    spdlog::info(
                        "M1_POV_MOVE_RELEASE_RESULT trace={} action={} result=SUPERSEDED reason=SAME_AXIS_KEY_ACTIVE privateReplay=0 moveVectorMutation=0",
                        pending.trace, CardinalName(pending.cardinal));
                    pending.active = false;
                    continue;
                }

                const auto elapsed = now >= pending.startedMs ? now - pending.startedMs : 0ULL;
                for (std::size_t i = 0; i < checkpoints.size(); ++i) {
                    const auto bit = static_cast<std::uint8_t>(1U << i);
                    if ((pending.emittedMask & bit) != 0 || elapsed < checkpoints[i]) continue;

                    const auto move = controls->data.moveInputVec;
                    const auto prev = controls->data.prevMoveVec;
                    const float axis = CardinalAxisValue(pending.cardinal, move);
                    const float dx = currentPos.x - pending.positionAtRelease.x;
                    const float dy = currentPos.y - pending.positionAtRelease.y;
                    const float displacementXY = std::sqrt(dx * dx + dy * dy);
                    const bool settled = std::fabs(axis) <= settledEpsilon;
                    spdlog::info(
                        "M1_POV_MOVE_RELEASE_OBS trace={} action={} elapsedMs={} move=({:.4f},{:.4f}) prev=({:.4f},{:.4f}) axis={:.4f} settled={} displacementXY={:.3f} autoMove={} sameAxisHeld=0 privateReplay=0 moveVectorMutation=0",
                        pending.trace, CardinalName(pending.cardinal), elapsed,
                        move.x, move.y, prev.x, prev.y, axis, settled ? 1 : 0, displacementXY, controls->data.autoMove ? 1 : 0);
                    pending.emittedMask |= bit;

                    if (i + 1 == checkpoints.size()) {
                        if (settled) {
                            spdlog::info(
                                "M1_POV_MOVE_RELEASE_RESULT trace={} action={} result=PASS stage=DEFERRED_NATIVE_SETTLE elapsedMs={} displacementXY={:.3f} privateReplay=0 moveVectorMutation=0",
                                pending.trace, CardinalName(pending.cardinal), elapsed, displacementXY);
                        } else {
                            spdlog::warn(
                                "M1_POV_MOVE_RELEASE_RESULT trace={} action={} result=FAIL stage=DEFERRED_NATIVE_INTENT_NOT_SETTLED elapsedMs={} axis={:.4f} displacementXY={:.3f} privateReplay=0 moveVectorMutation=0",
                                pending.trace, CardinalName(pending.cardinal), elapsed, axis, displacementXY);
                        }
                        pending.active = false;
                    }
                }
            }
        }

        enum class NativeEventChainKind : std::uint8_t
        {
            PlayerLook = 0,
            Gameplay
        };

        class ScopedNativePovEventChain final
        {
        public:
            static constexpr std::size_t kCapacity = 64;

            bool Build(RE::InputEvent* head, const InputRouter& router, NativeEventChainKind kind) noexcept
            {
                count_ = 0;
                linked_ = false;
                head_ = nullptr;
                for (auto* event = head; event; event = event->next) {
                    bool allowed = false;
                    if (kind == NativeEventChainKind::Gameplay) {
                        allowed = router.AllowNativeGameplayRawEvent(event);
                    } else if (router.AllowNativePlayerPovRawEvent(event)) {
                        if (event->AsMouseMoveEvent()) {
                            allowed = true;
                        } else if (auto* stick = event->AsThumbstickEvent()) {
                            allowed = stick->IsRight();
                        }
                    }
                    if (!allowed) continue;
                    if (count_ >= kCapacity) { count_ = 0; return false; }
                    nodes_[count_++] = event;
                }
                if (count_ == 0) return true;
                for (std::size_t i = 0; i < count_; ++i) originalNext_[i] = nodes_[i]->next;
                for (std::size_t i = 0; i < count_; ++i) nodes_[i]->next = (i + 1 < count_) ? nodes_[i + 1] : nullptr;
                head_ = nodes_[0];
                linked_ = true;
                return true;
            }

            ~ScopedNativePovEventChain() { Restore(); }

            void Restore() noexcept
            {
                if (!linked_) return;
                for (std::size_t i = 0; i < count_; ++i) nodes_[i]->next = originalNext_[i];
                linked_ = false;
            }
            [[nodiscard]] bool Empty() const noexcept { return count_ == 0; }
            [[nodiscard]] RE::InputEvent** HeadAddress() noexcept { return &head_; }
            [[nodiscard]] std::size_t Count() const noexcept { return count_; }

        private:
            std::array<RE::InputEvent*, kCapacity> nodes_{};
            std::array<RE::InputEvent*, kCapacity> originalNext_{};
            RE::InputEvent* head_{};
            std::size_t count_{};
            bool linked_{};
        };
    }
    namespace
    {
        constexpr std::ptrdiff_t kInputDispatchCallOffsetSE = 0x7B;
    }

    InputDispatchFirewall& InputDispatchFirewall::GetSingleton() noexcept
    {
        static InputDispatchFirewall firewall;
        return firewall;
    }

    bool InputDispatchFirewall::ResolveCallsite() noexcept
    {
        if (callsite_ != 0) return true;

        REL::Relocation<std::uintptr_t> pollInputDevices{ RELOCATION_ID(67315, 68617) };
        callsite_ = pollInputDevices.address() + kInputDispatchCallOffsetSE;
        if (callsite_ == 0) {
            spdlog::error("M1_INPUT dispatchFirewall install=FAILED reason=callsite-resolution");
            return false;
        }

        const auto opcode = *reinterpret_cast<const std::uint8_t*>(callsite_);
        if (opcode != 0xE8) {
            spdlog::error(
                "M1_INPUT dispatchFirewall install=FAILED reason=unexpected-opcode callsite=0x{:X} opcode=0x{:02X}",
                callsite_, opcode);
            callsite_ = 0;
            return false;
        }
        return true;
    }

    std::uintptr_t InputDispatchFirewall::ReadCurrentTarget() const noexcept
    {
        if (callsite_ == 0) return 0;
        if (*reinterpret_cast<const std::uint8_t*>(callsite_) != 0xE8) return 0;

        std::int32_t displacement{};
        std::memcpy(&displacement, reinterpret_cast<const void*>(callsite_ + 1), sizeof(displacement));
        return callsite_ + 5 + static_cast<std::intptr_t>(displacement);
    }

    bool InputDispatchFirewall::WriteTarget(std::uintptr_t target) noexcept
    {
        if (callsite_ == 0 || target == 0) return false;
        const auto next = callsite_ + 5;
        const auto delta = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(next);
        if (delta < (std::numeric_limits<std::int32_t>::min)() ||
            delta > (std::numeric_limits<std::int32_t>::max)()) {
            spdlog::error(
                "M1_INPUT dispatchFirewall write=FAILED reason=rel32-range callsite=0x{:X} target=0x{:X}",
                callsite_, target);
            return false;
        }

#pragma pack(push, 1)
        struct RelativeCall
        {
            std::uint8_t opcode{ 0xE8 };
            std::int32_t displacement{};
        };
#pragma pack(pop)
        static_assert(sizeof(RelativeCall) == 5);

        RelativeCall call{};
        call.displacement = static_cast<std::int32_t>(delta);
        REL::safe_write(callsite_, &call, sizeof(call));
        ::FlushInstructionCache(::GetCurrentProcess(), reinterpret_cast<const void*>(callsite_), sizeof(call));
        return ReadCurrentTarget() == target;
    }

    bool InputDispatchFirewall::CreateRelay() noexcept
    {
        if (relay_ && cinemaCallTarget_ != 0) return true;
        if (callsite_ == 0) return false;

        SYSTEM_INFO info{};
        ::GetSystemInfo(&info);
        const auto granularity = static_cast<std::uintptr_t>(info.dwAllocationGranularity);
        if (!granularity) return false;

        constexpr std::uintptr_t range = 0x40000000ULL;
        const auto low = callsite_ > range ? callsite_ - range : granularity;
        const auto high = callsite_ < (std::numeric_limits<std::uintptr_t>::max)() - range ? callsite_ + range : callsite_;
        const auto alignDown = [granularity](std::uintptr_t value) noexcept {
            return value - (value % granularity);
        };

        void* memory = nullptr;
        for (std::uintptr_t delta = 0; delta < range && !memory; delta += granularity) {
            const std::uintptr_t candidates[2]{
                callsite_ >= delta ? alignDown(callsite_ - delta) : 0,
                callsite_ <= (std::numeric_limits<std::uintptr_t>::max)() - delta ? alignDown(callsite_ + delta) : 0
            };
            for (const auto candidate : candidates) {
                if (!candidate || candidate < low || candidate > high) continue;
                memory = ::VirtualAlloc(
                    reinterpret_cast<void*>(candidate), 14, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
                if (memory) break;
            }
        }
        if (!memory) {
            spdlog::error("M1_INPUT dispatchFirewall install=FAILED reason=relay-allocation");
            return false;
        }

#pragma pack(push, 1)
        struct AbsoluteJump
        {
            std::uint8_t jmp{ 0xFF };
            std::uint8_t modrm{ 0x25 };
            std::int32_t displacement{};
            std::uint64_t target{};
        };
#pragma pack(pop)
        static_assert(sizeof(AbsoluteJump) == 14);

        AbsoluteJump jump{};
        jump.target = static_cast<std::uint64_t>(
            reinterpret_cast<std::uintptr_t>(&InputDispatchFirewall::DispatchThunk));
        std::memcpy(memory, &jump, sizeof(jump));
        ::FlushInstructionCache(::GetCurrentProcess(), memory, sizeof(jump));
        DWORD oldProtect{};
        if (!::VirtualProtect(memory, sizeof(jump), PAGE_EXECUTE_READ, &oldProtect)) {
            spdlog::warn("M1_INPUT dispatchFirewall relayProtect=FAILED relayRemainsRWX=1");
        }

        relay_ = memory;
        cinemaCallTarget_ = reinterpret_cast<std::uintptr_t>(memory);
        return true;
    }

    bool InputDispatchFirewall::Install() noexcept
    {
        if (installed_.load(std::memory_order_acquire)) return true;
        if (!ResolveCallsite()) return false;

        const auto current = ReadCurrentTarget();
        if (current == 0) {
            spdlog::error("M1_INPUT dispatchFirewall install=FAILED reason=target-read");
            return false;
        }
        if (!CreateRelay()) return false;

        // DataLoaded is deliberately late: dMenu and Wheeler both hook
        // PollInputDevices (67315) + 0x7B before BSInputDeviceManager::SendEvent.
        // Preserve the complete existing chain as Cinema's idle pass-through,
        // then become the outermost pre-dispatch owner.
        idleDispatchChain_.Reset(current);
        if (!WriteTarget(cinemaCallTarget_)) {
            spdlog::error(
                "M1_INPUT dispatchFirewall install=FAILED reason=write callsite=0x{:X} observedTarget=0x{:X}",
                callsite_, current);
            idleDispatchChain_.Reset(0);
            return false;
        }

        installed_.store(true, std::memory_order_release);
        spdlog::info(
            "M1_INPUT dispatchFirewall install=PASS authority=PRE_DISPATCH callsite=0x{:X} cinemaRelay=0x{:X} idlePassThrough=0x{:X} sameBoundary=dMenu+Wheeler",
            callsite_, cinemaCallTarget_, idleDispatchChain_.OutermostTarget());
        return true;
    }

    bool InputDispatchFirewall::AcquireBoundary() noexcept
    {
        if (!installed_.load(std::memory_order_acquire) && !Install()) return false;

        // Refresh() owns both ACTIVE and IDLE reassertion. Keeping Cinema as the
        // outer callsite wrapper while idle is what lets the Standalone opening
        // edge be captured before dMenu/Wheeler as well.
        Refresh();
        if (ReadCurrentTarget() != cinemaCallTarget_) {
            spdlog::error("M1_INPUT dispatchFirewall acquire=FAILED reason=outermost-not-owned");
            return false;
        }

        active_.store(true, std::memory_order_release);
        ownedDispatchCount_.store(0, std::memory_order_release);
        spdlog::info(
            "M1_INPUT dispatchFirewall=ACQUIRED authority=PRE_DISPATCH rawPhysicalEscape=DENY providerReplay=PRIVATE_ONLY");
        return true;
    }

    void InputDispatchFirewall::ReleaseBoundary() noexcept
    {
        active_.store(false, std::memory_order_release);
        if (!installed_.load(std::memory_order_acquire)) return;

        // Keep Cinema's outer wrapper installed while idle. ForwardIdle() sends
        // the untouched event list through every pre-existing/late wrapper. Late
        // wrappers that chain back to Cinema advance through the preserved reentry
        // ladder until the install-time base chain is reached.
        Refresh();
        spdlog::info(
            "M1_INPUT dispatchFirewall=RELEASED wrapperRetained=1 idlePassThrough=1 rawPhysicalEscape=ALLOW");
    }

    bool InputDispatchFirewall::SetActive(bool active) noexcept
    {
        if (active) {
            return AcquireBoundary();
        }
        ReleaseBoundary();
        return true;
    }

    void InputDispatchFirewall::Refresh() noexcept
    {
        if (!installed_.load(std::memory_order_acquire)) return;

        const auto current = ReadCurrentTarget();
        if (current == cinemaCallTarget_) return;
        if (current == 0) {
            spdlog::error(
                "M1_INPUT dispatchFirewall refresh=FAILED reason=target-read active={} failClosedSinkStillActive=1",
                active_.load(std::memory_order_acquire) ? 1 : 0);
            return;
        }

        // A late plugin became outermost. Preserve every distinct late wrapper
        // in newest-to-oldest order, then reclaim the physical boundary. Each
        // wrapper usually saved Cinema as its original target, so nested Cinema
        // reentry must advance one preserved level at a time before reaching the
        // install-time base chain.
        const auto observed = idleDispatchChain_.Observe(current, cinemaCallTarget_);
        if (observed == IdleDispatchChainObserveResult::Full) {
            spdlog::critical(
                "M1_INPUT dispatchFirewall refresh=FAILED reason=late-chain-capacity displacedOuter=0x{:X} preservedLateWrappers={} reclaim=SKIPPED",
                current, idleDispatchChain_.LateCount());
            return;
        }
        if (!WriteTarget(cinemaCallTarget_)) {
            spdlog::error(
                "M1_INPUT dispatchFirewall refresh=FAILED reason=write displacedOuter=0x{:X} active={} failClosedSinkStillActive=1",
                current,
                active_.load(std::memory_order_acquire) ? 1 : 0);
            return;
        }

        const auto count = reassertCount_.fetch_add(1, std::memory_order_relaxed) + 1;
        spdlog::warn(
            "M1_INPUT dispatchFirewall reassert=PASS count={} displacedOuter=0x{:X} cinemaOutermost=1 mode={} idleChainPreserved=1 lateWrappers={}",
            count,
            current,
            active_.load(std::memory_order_acquire) ? "ACTIVE" : "IDLE",
            idleDispatchChain_.LateCount());
    }

    void InputDispatchFirewall::ForwardIdle(
        RE::BSTEventSource<RE::InputEvent*>* dispatcher,
        RE::InputEvent** events,
        const char* route) noexcept
    {
        // Every late wrapper normally saved Cinema as its original call target.
        // With two late wrappers the real idle call graph is therefore:
        //   Cinema -> Newest -> Cinema -> Older -> Cinema -> install-time base
        // Track same-thread reentry depth so each nested Cinema call advances one
        // preserved wrapper. A boolean guard would skip Older and lose hooks.
        static thread_local std::size_t forwardingDepth = 0;

        // R20 audit: any ORIGINAL-chain forward while Cinema owns input is
        // exceptional and must be attributable. Report keyboard content only at
        // the outermost forward so late-wrapper reentry cannot duplicate evidence.
        if (forwardingDepth == 0 && active_.load(std::memory_order_acquire)) {
            std::uint32_t nodeCount = 0;
            std::uint32_t keyboardButtons = 0;
            std::uint32_t firstScan = 0xFFFFFFFFU;
            const char* firstEdge = "NONE";
            for (auto* event = events ? *events : nullptr; event && nodeCount < 128U; event = event->next) {
                ++nodeCount;
                auto* button = event->AsButtonEvent();
                if (!button) continue;
                const auto device = button->GetDevice();
                if (device != RE::INPUT_DEVICE::kKeyboard &&
                    device != RE::INPUT_DEVICE::kVirtualKeyboard) {
                    continue;
                }
                ++keyboardButtons;
                if (firstScan == 0xFFFFFFFFU) {
                    firstScan = button->GetIDCode();
                    firstEdge = button->Value() > 0.0F ?
                        (button->HeldDuration() <= 0.0F ? "DOWN" : "HELD") : "UP";
                }
            }
            if (keyboardButtons != 0 || (route && std::strcmp(route, "CONSOLE_MODAL") == 0)) {
                static std::atomic_uint64_t rawForwardAudit{};
                const auto audit = rawForwardAudit.fetch_add(1, std::memory_order_relaxed) + 1;
                // F3l R22: behind another window this lane is taken every frame without a key in it, which wrote 2,000 rows a minute.
                // Such a stretch has its first three rows and then one in 600. A row with a key in it is always written.
                static std::atomic_uint64_t emptyRows{}, emptyTick{};
                std::uint64_t emptyRow = 0;
                if (keyboardButtons == 0) {
                    const auto tick = GetTickCount64();
                    if (tick - emptyTick.exchange(tick, std::memory_order_relaxed) > 1000)
                        emptyRows.store(0, std::memory_order_relaxed);
                    emptyRow = emptyRows.fetch_add(1, std::memory_order_relaxed) + 1;
                }
                if (emptyRow <= 3 || emptyRow % 600 == 0) spdlog::warn(
                    "M1_INPUT rawForward audit={} route={} active=1 nodes={} keyboardButtons={} firstScan={} firstEdge={} lateWrappers={} originalChainForwarded=1",
                    audit,
                    route ? route : "UNKNOWN",
                    nodeCount,
                    keyboardButtons,
                    firstScan == 0xFFFFFFFFU ? 0U : firstScan,
                    firstEdge,
                    idleDispatchChain_.LateCount());
            }
        }

        const auto target = idleDispatchChain_.TargetAtDepth(forwardingDepth);
        if (target == 0 || target == cinemaCallTarget_) {
            spdlog::critical(
                "M1_INPUT dispatchFirewall idleForward=FAILED reason=invalid-pass-through depth={} lateWrappers={}",
                forwardingDepth, idleDispatchChain_.LateCount());
            return;
        }

        struct ScopedForwardDepth final
        {
            explicit ScopedForwardDepth(std::size_t& value) noexcept : depth(value) { ++depth; }
            ~ScopedForwardDepth() { --depth; }
            std::size_t& depth;
        } guard{ forwardingDepth };

        reinterpret_cast<DispatchFn>(target)(dispatcher, events);
    }

    bool InputDispatchFirewall::NativePovForwarding() noexcept
    {
        return g_nativePovForwarding;
    }

    void InputDispatchFirewall::DispatchThunk(
        RE::BSTEventSource<RE::InputEvent*>* dispatcher,
        RE::InputEvent** events) noexcept
    {
        auto& self = GetSingleton();
        auto& router = InputRouter::GetSingleton();

        // A late wrapper may call back into Cinema while the filtered native
        // chain is already being forwarded. Advance the preserved wrapper chain
        // directly; never preprocess/re-filter the same physical events twice.
        if (g_nativePovForwarding) {
            self.ForwardIdle(dispatcher, events, "NATIVE_REENTRY");
            return;
        }

        const bool cinemaOwnsInput = self.active_.load(std::memory_order_acquire) || router.OwnsPhysicalInput();
        // Native UI priority beats all Cinema modes (including native POV and
        // movement pass-through). A ForceGreet/Trade popup must be closable.
        // Do not pre-filter, mutate userEvent, or privately replay its events.
        // This exception applies only while an exact Skyrim modal is open.
        if(cinemaOwnsInput &&
           (router.NativeModalMenu().size()!=0 || router.BtsEditorMenuOpen() ||
            (RE::UI::GetSingleton() &&
              RE::UI::GetSingleton()->IsMenuOpen("Console")))){
            const auto decision=router.ProcessEvent(events,dispatcher);
            if(decision==RE::BSEventNotifyControl::kContinue){
                self.ForwardIdle(dispatcher,events,
                    router.BtsEditorMenuOpen()?"BTS_EDITOR_ORIGINAL_INPUT":"SKYRIM_MODAL_ORIGINAL_INPUT");
                return;
            }
            spdlog::error("M1_NATIVE_MODAL route=FAIL_CLOSED reason=router-rejected");
            return;
        }
        const bool universalGameplayLane = cinemaOwnsInput &&
            !router.NativePlayerPovPassThroughActive() && router.NativeGameplayPassThroughActive();
        if (!universalGameplayLane) {
            g_gameplayReversalLaneActive = false;
            g_gameplayCardinalHeld.fill(false);
            g_gameplayCardinalLastReleaseMs.fill(0);
        }

        // HF14A19R12 P3 rebaseline: gameplay authority and native look are
        // deliberately split. Movement/Combat ORIGINAL nodes leave Cinema BEFORE
        // any Cinema preprocessing and traverse the preserved pre-dispatch chain
        // byte-for-byte. No userEvent normalization, replay, or PlayerControls
        // vector mutation is permitted. Mouse/right-stick look keeps the proven
        // R6 direct native sink route after Cinema command preprocessing.
        if ((self.active_.load(std::memory_order_acquire) || router.OwnsPhysicalInput()) &&
            router.NativePlayerPovPassThroughActive()) {
            auto* playerControls = RE::PlayerControls::GetSingleton();
            const auto& playerPovLeases = Cinema::Control::ControlLeaseManager::GetSingleton();
            if (playerPovLeases.MovementLocked()) {
                g_keyboardCardinalHeld.fill(false);
                for (auto& pending : g_pendingCardinalRelease) pending = {};
            }

            // P3 GAMEPLAY LANE -- untouched original event objects, before Cinema.
            ScopedNativePovEventChain gameplayChain;
            if (!gameplayChain.Build(events ? *events : nullptr, router, NativeEventChainKind::Gameplay)) {
                spdlog::error("M1_POV_GAMEPLAY_NATIVE nativeChain=OVERFLOW failClosed=1");
                return;
            }

            std::array<CardinalDispatchTrace, 16> cardinalTraces{};
            std::size_t cardinalTraceCount = 0;
            if (!gameplayChain.Empty() && playerControls) {
                for (auto* event = *gameplayChain.HeadAddress(); event && cardinalTraceCount < cardinalTraces.size(); event = event->next) {
                    auto* button = event->AsButtonEvent();
                    if (!button) continue;
                    const auto device = button->GetDevice();
                    if (device != RE::INPUT_DEVICE::kKeyboard && device != RE::INPUT_DEVICE::kVirtualKeyboard) continue;
                    const auto cardinal = ResolveCardinalMovement(button);
                    if (cardinal == CardinalMovement::None) continue;

                    const bool pressed = button->Value() > 0.0F;
                    UpdateCardinalHeld(cardinal, pressed);
                    if (pressed && button->HeldDuration() > 0.0F) continue;

                    auto& trace = cardinalTraces[cardinalTraceCount++];
                    trace.button = button;
                    trace.cardinal = cardinal;
                    trace.trace = g_cardinalTrace.fetch_add(1, std::memory_order_relaxed) + 1;
                    trace.moveBefore = playerControls->data.moveInputVec;
                    trace.prevBefore = playerControls->data.prevMoveVec;
                    trace.autoMoveBefore = playerControls->data.autoMove;
                    trace.rawUserEvent = button->userEvent;
                    trace.gameplayBinding = ResolveGameplayBinding(button);
                    trace.axisExpectedClear = !pressed && CardinalAxisExpectedClear(cardinal);
                    spdlog::info(
                        "M1_POV_MOVE_INPUT trace={} key={} scan={} action={} edge={} value={:.3f} heldSecs={:.4f} movement=UNLOCK route=PRESERVED_ORIGINAL_CALLCHAIN rawUserEvent='{}' gameplayBinding='{}' userEventMutation=0 privateReplay=0",
                        trace.trace, CardinalKeyLabel(button->GetIDCode()), button->GetIDCode(), CardinalName(cardinal), ButtonEdge(button),
                        button->Value(), button->HeldDuration(),
                        trace.rawUserEvent.c_str(), trace.gameplayBinding.c_str());
                }
            }

            // HF14A19R13: preserve the *cadence* of the original dispatcher, not
            // just its non-empty event payloads. PlayerControls continues its
            // native movement settling on dispatcher ticks where the filtered
            // gameplay head is nullptr. R12 skipped those calls, which could
            // leave moveInputVec frozen half-way to prevMoveVec after key-up.
            // This remains a callchain pass-through only: no replay, no cloned
            // events, no userEvent rewrite, and no movement-vector mutation.
            {
                struct ScopedNativeForward final
                {
                    ScopedNativeForward() noexcept { g_nativePovForwarding = true; }
                    ~ScopedNativeForward() { g_nativePovForwarding = false; }
                } nativeForward;
                self.ForwardIdle(dispatcher, gameplayChain.HeadAddress(), "PLAYER_POV_GAMEPLAY");

                static std::atomic_uint64_t gameplayTrace{};
                const auto sample = gameplayTrace.fetch_add(1, std::memory_order_relaxed) + 1;
                if (sample <= 32 || (sample % 120ULL) == 0ULL) {
                    const auto& leases = Cinema::Control::ControlLeaseManager::GetSingleton();
                    spdlog::info(
                        "M1_POV_GAMEPLAY_NATIVE originalDispatch=PASS sample={} nodes={} cadence={} movement={} combat={} route=PRESERVED_ORIGINAL_CALLCHAIN preCinema=1 userEventMutation=0 privateReplay=0 moveVectorMutation=0",
                        sample, gameplayChain.Count(), gameplayChain.Empty() ? "EMPTY_TICK" : "EVENT_TICK",
                        leases.MovementLocked() ? "LOCK" : "UNLOCK",
                        leases.CombatLocked() ? "LOCK" : "UNLOCK");
                }
            }

            for (std::size_t i = 0; i < cardinalTraceCount; ++i) {
                const auto& trace = cardinalTraces[i];
                const auto moveAfter = playerControls ? playerControls->data.moveInputVec : RE::NiPoint2{};
                const auto prevAfter = playerControls ? playerControls->data.prevMoveVec : RE::NiPoint2{};
                const bool autoMoveAfter = playerControls && playerControls->data.autoMove;
                const bool immediateAxisCleared = !trace.axisExpectedClear || CardinalAxisCleared(trace.cardinal, moveAfter);
                spdlog::info(
                    "M1_POV_MOVE_STATE trace={} key={} scan={} action={} edge={} nativeDispatch=PASS route=PRESERVED_ORIGINAL_CALLCHAIN moveBefore=({:.4f},{:.4f}) moveAfter=({:.4f},{:.4f}) prevBefore=({:.4f},{:.4f}) prevAfter=({:.4f},{:.4f}) autoMoveBefore={} autoMoveAfter={} axisExpectedClear={} immediateAxisCleared={} userEventMutation=0 privateReplay=0 moveVectorMutation=0",
                    trace.trace, CardinalKeyLabel(trace.button->GetIDCode()), trace.button->GetIDCode(), CardinalName(trace.cardinal), ButtonEdge(trace.button),
                    trace.moveBefore.x, trace.moveBefore.y, moveAfter.x, moveAfter.y,
                    trace.prevBefore.x, trace.prevBefore.y, prevAfter.x, prevAfter.y,
                    trace.autoMoveBefore ? 1 : 0, autoMoveAfter ? 1 : 0,
                    trace.axisExpectedClear ? 1 : 0, immediateAxisCleared ? 1 : 0);
                if (trace.axisExpectedClear) {
                    ScheduleCardinalReleaseObservation(trace.cardinal, trace.trace);
                }
            }
            gameplayChain.Restore();

            // Cinema command ownership is evaluated only after the untouched
            // gameplay lane has completed. This keeps C/P/V/Q/E/menu arbitration
            // authoritative without reshaping Player locomotion events.
            (void)router.ProcessEvent(events, dispatcher);

            // P2 LOOK LANE -- keep the already runtime-proven native mouse route.
            ScopedNativePovEventChain lookChain;
            if (!lookChain.Build(events ? *events : nullptr, router, NativeEventChainKind::PlayerLook)) {
                spdlog::error("M1_POV_PLAYER_INPUT lookChain=OVERFLOW failClosed=1");
                ObserveCardinalRelease();
                return;
            }
            if (!lookChain.Empty()) {
                RE::MouseMoveEvent* firstMouseMove = nullptr;
                std::int64_t mouseDx = 0;
                std::int64_t mouseDy = 0;
                for (auto* event = *lookChain.HeadAddress(); event; event = event->next) {
                    if (auto* move = event->AsMouseMoveEvent()) {
                        if (!firstMouseMove) firstMouseMove = move;
                        mouseDx += move->mouseInputX;
                        mouseDy += move->mouseInputY;
                    }
                }

                auto* controls = RE::ControlMap::GetSingleton();
                auto* player = RE::PlayerControls::GetSingleton();
                auto* camera = RE::PlayerCamera::GetSingleton();
                const auto lookBefore = player ? player->data.lookInputVec : RE::NiPoint2{};
                const bool lookHandlerPresent = player && player->lookHandler;
                const bool lookHandlerEnabled = lookHandlerPresent && player->lookHandler->IsInputEventHandlingEnabled();
                const bool lookHandlerCanProcess = lookHandlerPresent && firstMouseMove && player->lookHandler->CanProcess(firstMouseMove);
                const bool lookingEnabled = controls && controls->IsLookingControlsEnabled();
                const bool ignoreKeyboardMouse = controls && controls->ignoreKeyboardMouse;
                const bool blockPlayerInput = player && player->blockPlayerInput;
                const bool firstPerson = camera && camera->IsInFirstPerson();
                const bool freeCamera = camera && camera->IsInFreeCameraMode();
                const auto tfcDepth = CountNativePovTfcContexts();

                struct ScopedNativeForward final
                {
                    ScopedNativeForward() noexcept { g_nativePovForwarding = true; }
                    ~ScopedNativeForward() { g_nativePovForwarding = false; }
                } nativeForward;
                dispatcher->SendEvent(lookChain.HeadAddress());

                const auto lookAfter = player ? player->data.lookInputVec : RE::NiPoint2{};
                const bool nonZeroMouse = mouseDx != 0 || mouseDy != 0;
                const bool lookEffect = player &&
                    (lookAfter.x != lookBefore.x || lookAfter.y != lookBefore.y);
                static std::atomic_uint64_t nativeTrace{};
                const auto sample = nativeTrace.fetch_add(1, std::memory_order_relaxed) + 1;
                if (nonZeroMouse || sample <= 8 || (sample % 120ULL) == 0ULL) {
                    spdlog::info(
                        "M1_POV_PLAYER_INPUT MouseMove nativeDispatch={} sample={} nodes={} dx={} dy={} lookBefore=({:.4f},{:.4f}) lookAfter=({:.4f},{:.4f}) lookEffect={} lookHandlerPresent={} lookHandlerEnabled={} lookHandlerCanProcess={} lookingEnabled={} ignoreKeyboardMouse={} blockPlayerInput={} firstPerson={} freeCamera={} tfcDepth={} originalEvents=1 gameplayUserEventNormalized=0 privateReplay=0 reconstructedLook=0 pointer=CAMERA",
                        nonZeroMouse ? (lookEffect ? "CONSUMED" : "NO_EFFECT") : "FORWARDED_NO_DELTA",
                        sample, lookChain.Count(), mouseDx, mouseDy,
                        lookBefore.x, lookBefore.y, lookAfter.x, lookAfter.y, lookEffect ? 1 : 0,
                        lookHandlerPresent ? 1 : 0, lookHandlerEnabled ? 1 : 0, lookHandlerCanProcess ? 1 : 0,
                        lookingEnabled ? 1 : 0, ignoreKeyboardMouse ? 1 : 0, blockPlayerInput ? 1 : 0,
                        firstPerson ? 1 : 0, freeCamera ? 1 : 0, tfcDepth);
                    if (nonZeroMouse && !lookEffect) {
                        spdlog::warn(
                            "M1_POV_PLAYER_INPUT nativeDispatch=NO_EFFECT stage=DOWNSTREAM_LOOK_CONSUMPTION dx={} dy={} lookHandlerEnabled={} lookHandlerCanProcess={} lookingEnabled={} ignoreKeyboardMouse={} blockPlayerInput={} tfcDepth={}",
                            mouseDx, mouseDy, lookHandlerEnabled ? 1 : 0, lookHandlerCanProcess ? 1 : 0,
                            lookingEnabled ? 1 : 0, ignoreKeyboardMouse ? 1 : 0, blockPlayerInput ? 1 : 0, tfcDepth);
                    }
                }
            }
            ObserveCardinalRelease();
            return;
        }

        // HF14A19R15 universal gameplay lane. Camera mode no longer selects a
        // different definition of "native" movement/combat. Whenever an approved
        // gameplay category is UNLOCKED, its untouched ORIGINAL nodes traverse the
        // same preserved pre-dispatch callchain and the same empty-tick cadence that
        // fixed Player POV in R13. Cinema evaluates its own camera/menu commands only
        // AFTER that native lane completes. R31 observes opposite-axis reversals but
        // never mutates moveInputVec/prevMoveVec or camera transforms; the observation
        // only arms high-resolution ThirdPerson diagnostic logging.
        if (universalGameplayLane) {
            ScopedNativePovEventChain chain;
            if (!chain.Build(events ? *events : nullptr, router, NativeEventChainKind::Gameplay)) {
                spdlog::error("M1_GAMEPLAY_NATIVE nativeChain=OVERFLOW failClosed=1");
                return;
            }

            auto* playerControls = RE::PlayerControls::GetSingleton();
            const auto& leases = Cinema::Control::ControlLeaseManager::GetSingleton();
            if (!g_gameplayReversalLaneActive) {
                g_gameplayCardinalHeld.fill(false);
                g_gameplayCardinalLastReleaseMs.fill(0);
                g_gameplayReversalLaneActive = true;
            }
            if (leases.MovementLocked()) {
                g_gameplayCardinalHeld.fill(false);
                g_gameplayCardinalLastReleaseMs.fill(0);
            }

            std::array<GameplayReversalTrace, 8> reversalTraces{};
            std::size_t reversalTraceCount = 0;
            if (!chain.Empty() && playerControls && !leases.MovementLocked()) {
                // Device event ordering is not guaranteed to put the old-key UP
                // before the new-key DOWN. Pre-scan releases so a same-poll A->D
                // or D->A reversal is recognized regardless of node order.
                std::array<bool, 4> releasedThisDispatch{};
                for (auto* event = *chain.HeadAddress(); event; event = event->next) {
                    auto* button = event->AsButtonEvent();
                    if (!button) continue;
                    const auto device = button->GetDevice();
                    if (device != RE::INPUT_DEVICE::kKeyboard && device != RE::INPUT_DEVICE::kVirtualKeyboard) continue;
                    const auto cardinal = ResolveCardinalMovement(button);
                    const auto index = CardinalHeldIndex(cardinal);
                    if (index >= releasedThisDispatch.size()) continue;
                    if (button->Value() <= 0.0F) {
                        releasedThisDispatch[index] = true;
                        g_gameplayCardinalLastReleaseMs[index] = ::GetTickCount64();
                    }
                }

                for (auto* event = *chain.HeadAddress(); event; event = event->next) {
                    auto* button = event->AsButtonEvent();
                    if (!button) continue;
                    const auto device = button->GetDevice();
                    if (device != RE::INPUT_DEVICE::kKeyboard && device != RE::INPUT_DEVICE::kVirtualKeyboard) continue;
                    const auto cardinal = ResolveCardinalMovement(button);
                    if (cardinal == CardinalMovement::None) continue;

                    const bool pressed = button->Value() > 0.0F;
                    const bool downEdge = pressed && button->HeldDuration() <= 0.0F;
                    if (downEdge && reversalTraceCount < reversalTraces.size()) {
                        const auto opposite = OppositeCardinal(cardinal);
                        const auto oppositeIndex = CardinalHeldIndex(opposite);
                        const bool oppositeReleasedThisDispatch =
                            oppositeIndex < releasedThisDispatch.size() && releasedThisDispatch[oppositeIndex];
                        const bool oppositeStillHeld = GameplayCardinalHeld(opposite) && !oppositeReleasedThisDispatch;
                        const auto nowMs = ::GetTickCount64();
                        const auto lastOppositeReleaseMs = oppositeIndex < g_gameplayCardinalLastReleaseMs.size() ?
                            g_gameplayCardinalLastReleaseMs[oppositeIndex] : 0ULL;
                        const bool recentOppositeRelease = oppositeReleasedThisDispatch ||
                            (lastOppositeReleaseMs != 0ULL && nowMs >= lastOppositeReleaseMs &&
                                nowMs - lastOppositeReleaseMs <= 250ULL);
                        const float desiredSign = CardinalDesiredSign(cardinal);
                        const float moveAxis = CardinalAxisValue(cardinal, playerControls->data.moveInputVec);
                        const float prevAxis = CardinalAxisValue(cardinal, playerControls->data.prevMoveVec);

                        if (MovementReversalPolicy::IsReversal(oppositeStillHeld, recentOppositeRelease)) {
                            auto& trace = reversalTraces[reversalTraceCount++];
                            trace.cardinal = cardinal;
                            trace.trace = g_cardinalTrace.fetch_add(1, std::memory_order_relaxed) + 1;
                            trace.desiredSign = desiredSign;
                            trace.moveAxisBefore = moveAxis;
                            trace.prevAxisBefore = prevAxis;
                            Cinema::Skyrim::ThirdPersonRollHook::NotifyGameplayMovementReversal();

                            spdlog::info(
                                "M1_MOVEMENT_REVERSAL trace={} action={} stage=PRE_NATIVE desiredSign={:.0f} moveBefore={:.4f} prevBefore={:.4f} oppositeHeld=0 recentOppositeRelease=1 diagnostic=ARMED moveVectorMutation=0 cameraTranslationMutation=0 userEventMutation=0 privateReplay=0 actorYawMutation=0",
                                trace.trace, CardinalName(cardinal), desiredSign, moveAxis, prevAxis);
                        }
                    }

                    UpdateGameplayCardinalHeld(cardinal, pressed);
                }
            }

            Cinema::Skyrim::ThirdPersonRollHook::PublishGameplayMovementDiagnosticInputMask(
                GameplayCardinalMask());

            {
                struct ScopedNativeForward final
                {
                    ScopedNativeForward() noexcept { g_nativePovForwarding = true; }
                    ~ScopedNativeForward() { g_nativePovForwarding = false; }
                } nativeForward;
                self.ForwardIdle(dispatcher, chain.HeadAddress(), "NATIVE_GAMEPLAY");

                static std::atomic_uint64_t gameplayTrace{};
                const auto sample = gameplayTrace.fetch_add(1, std::memory_order_relaxed) + 1;
                if (sample <= 32 || (sample % 120ULL) == 0ULL) {
                    spdlog::info(
                        "M1_GAMEPLAY_NATIVE originalDispatch=PASS sample={} nodes={} cadence={} movement={} combat={} route=PRESERVED_ORIGINAL_CALLCHAIN preCinema=1 userEventMutation=0 privateReplay=0 moveVectorMutation=0 cameraTranslationMutation=0 diagnostic=REVERSAL_FRAME_TRACE cameraModeIndependent=1",
                        sample, chain.Count(), chain.Empty() ? "EMPTY_TICK" : "EVENT_TICK",
                        leases.MovementLocked() ? "LOCK" : "UNLOCK",
                        leases.CombatLocked() ? "LOCK" : "UNLOCK");
                }
            }

            for (std::size_t i = 0; i < reversalTraceCount; ++i) {
                const auto& trace = reversalTraces[i];
                const float moveAfter = playerControls ? CardinalAxisValue(trace.cardinal, playerControls->data.moveInputVec) : 0.0F;
                const float prevAfter = playerControls ? CardinalAxisValue(trace.cardinal, playerControls->data.prevMoveVec) : 0.0F;
                spdlog::info(
                    "M1_MOVEMENT_REVERSAL_RESULT trace={} action={} nativeMoveAfter={:.4f} nativePrevAfter={:.4f} diagnostic=ARMED moveVectorMutation=0 cameraTranslationMutation=0",
                    trace.trace, CardinalName(trace.cardinal), moveAfter, prevAfter);
            }

            chain.Restore();
            (void)router.ProcessEvent(events, dispatcher);
            ObserveCardinalRelease();
            return;
        }

        // All other active Cinema modes remain hard exclusive. Cinema handles
        // the original list itself and privately replays only explicit subsets.
        if (self.active_.load(std::memory_order_acquire) || router.OwnsPhysicalInput()) {
            const auto decision = router.ProcessEvent(events, dispatcher);
            if (decision == RE::BSEventNotifyControl::kContinue) {
                // HF14A5: the only active-session continue decision is the modal
                // Skyrim Console lane. Forward the ORIGINAL event chain through
                // the preserved pre-dispatch wrappers instead of attempting a
                // private MenuControls replay. This restores real Console text
                // entry while Cinema camera/provider input stays suspended.
                self.ForwardIdle(dispatcher, events, "CONSOLE_MODAL");
                static std::atomic_uint64_t consolePassTrace{};
                const auto passCount = consolePassTrace.fetch_add(1, std::memory_order_relaxed) + 1;
                if (passCount == 1) {
                    spdlog::info(
                        "M1_INPUT dispatchFirewall consoleModal=PASS_THROUGH originalChainForwarded=1 cinemaFiltering=0 providerReplay=0 cameraInput=0");
                }
                return;
            }
            const auto count = self.ownedDispatchCount_.fetch_add(1, std::memory_order_relaxed) + 1;
            if (count == 1) {
                spdlog::info(
                    "M1_INPUT dispatchFirewall firstOwnedDispatch=1 downstreamPreHooks=SKIPPED rawPhysicalEscape=DENY");
            }
            return;
        }

        // Capture the exact Standalone opening edge before the preserved dMenu /
        // Wheeler hook chain. InputRouter arms exclusiveOpeningEdge synchronously
        // when ToggleStandalone is accepted; if that happens, this same physical
        // event is swallowed and cannot open another mod on Cinema's start frame.
        if (router.ContainsStandaloneOpeningEdge(events)) {
            (void)router.ProcessEvent(events, dispatcher);
            if (router.OwnsPhysicalInput()) {
                self.active_.store(true, std::memory_order_release);
                self.ownedDispatchCount_.store(1, std::memory_order_release);
                spdlog::info(
                    "M1_INPUT dispatchFirewall openingEdge=CAPTURED downstreamPreHooks=SKIPPED rawPhysicalEscape=DENY");
                return;
            }
        }

        self.ForwardIdle(dispatcher, events, "IDLE_PASS_THROUGH");
    }
}
