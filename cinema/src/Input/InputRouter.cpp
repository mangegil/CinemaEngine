#include "OverlayPresentation.h"
// R010I-A BUILD GATE: this TU must be rebuilt with pre-dispatch authority calls.
#include "Input/InputRouter.h"
#include "UI/PoseDopeSheetLayout.h"
#include "Input/NativeModalInputPolicy.h"
#include "Input/WorldOnlyCinemaOpenPolicy.h"
#include "UI/CinemaMenu.h"

#include "CinemaAPI/V1.h"

#include "Input/InputOwnershipPolicy.h"
#include "Control/SilentDialoguePolicy.h"
#include "Control/WorldTeleportTransfer.h"
#include "Control/WorldTeleportArrivalPolicy.h"
#include "Input/HotkeyQuarantine.h"
#include "Input/InputDispatchFirewall.h"
#include "Control/ControlLeaseManager.h"
#include "Runtime/MainThreadEventPump.h"
#include "Settings/SettingsStore.h"

#include "SKSE/InputMap.h"
#include "RE/B/BSWin32MouseDevice.h"
#include "RE/M/MenuCursor.h"
#include "RE/U/UserEvents.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>

namespace Cinema::Control { bool ProviderEditorInputHeld() noexcept; }

namespace Cinema::Input
{
    namespace
    {
        constexpr std::uint32_t kMouseLeft = 0;
        constexpr std::uint32_t kMouseRight = 1;
        constexpr std::uint32_t kMouseMiddle = 2;
        constexpr std::uint32_t kWheelUp = 8;
        constexpr std::uint32_t kWheelDown = 9;
        constexpr std::uint64_t kProviderReplayRefreshWindowMs = 6000ULL;
        constexpr std::uint64_t kProviderReplayRefreshIntervalMs = 100ULL;
        constexpr std::uint32_t kConsoleScanCode = 41;  // DIK_GRAVE
        constexpr std::uint32_t kProviderWasdModeToggleScanCode = 15;  // DIK_TAB
        constexpr std::uint64_t kProviderKeyTraceLimit = 16ULL;
        constexpr float kMovementIntentEpsilon = 0.0001F;
        std::array<std::atomic_bool,256> g_dopeShortcutHeld{};
        bool DopeShortcutOwned(std::uint32_t scan,bool active,bool pointer,bool ctrl) noexcept
        {
            if(!active||scan>=g_dopeShortcutHeld.size())return false;
            return OwnsDopeShortcut(pointer&&UI::PoseDopeSheet::nativeEditEnabled.load(std::memory_order_acquire),
                ctrl,scan,g_dopeShortcutHeld[scan].load(std::memory_order_acquire));
        }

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

        struct GameplayLocomotionIntent final
        {
            bool forward{};
            bool back{};
            bool left{};
            bool right{};
            std::uint32_t forwardScan{};
            std::uint32_t backScan{};
            std::uint32_t leftScan{};
            std::uint32_t rightScan{};
            RE::NiPoint2 stick{};

            void Reset() noexcept
            {
                forward = back = left = right = false;
                forwardScan = backScan = leftScan = rightScan = 0;
                stick = {};
            }

            [[nodiscard]] RE::NiPoint2 Compose() const noexcept
            {
                RE::NiPoint2 out{};
                const float stickLengthSq = stick.x * stick.x + stick.y * stick.y;
                if (stickLengthSq > kMovementIntentEpsilon * kMovementIntentEpsilon) {
                    out = stick;
                } else {
                    out.x = (right ? 1.0F : 0.0F) - (left ? 1.0F : 0.0F);
                    out.y = (forward ? 1.0F : 0.0F) - (back ? 1.0F : 0.0F);
                }

                const float lengthSq = out.x * out.x + out.y * out.y;
                if (lengthSq > 1.0F) {
                    const float invLength = 1.0F / std::sqrt(lengthSq);
                    out.x *= invLength;
                    out.y *= invLength;
                }
                return out;
            }
        };

        GameplayLocomotionIntent gameplayLocomotionIntent{};

        // Physical polling sees keys from other processes too. Re-arm only
        // after the foreground app switch and held inputs have ended.
        std::atomic_bool focusNeedsRelease{false};
        bool CinemaInputFocused() noexcept
        {
            DWORD owner = 0;
            const auto hwnd = ::GetForegroundWindow();
            if (hwnd) ::GetWindowThreadProcessId(hwnd, &owner);
            if (!hwnd || owner != ::GetCurrentProcessId() || ::IsIconic(hwnd) ||
                ((::GetAsyncKeyState(VK_MENU) & 0x8000) && (::GetAsyncKeyState(VK_TAB) & 0x8000))) {
                focusNeedsRelease.store(true);
                return false;
            }
            if (focusNeedsRelease.load()) {
                for (int vk = 1; vk <= VK_OEM_CLEAR; ++vk)
                    if (::GetAsyncKeyState(vk) & 0x8000) return false;
                focusNeedsRelease.store(false);
            }
            return true;
        }

        [[nodiscard]] bool PhysicalScanCodeDown(std::uint32_t code) noexcept
        {
        if (focusNeedsRelease.load()) return false;
            if (code == 0 || code > 255) return false;
            const auto mapped = (code & 0x80U) ? (0xE000U | (code & 0x7FU)) : code;
            const auto vk = ::MapVirtualKeyW(mapped, MAPVK_VSC_TO_VK_EX);
            return vk != 0 && (::GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0;
        }

        void ReconcileGameplayLocomotionPhysicalState() noexcept
        {
            if (gameplayLocomotionIntent.forward && gameplayLocomotionIntent.forwardScan != 0 &&
                !PhysicalScanCodeDown(gameplayLocomotionIntent.forwardScan)) gameplayLocomotionIntent.forward = false;
            if (gameplayLocomotionIntent.back && gameplayLocomotionIntent.backScan != 0 &&
                !PhysicalScanCodeDown(gameplayLocomotionIntent.backScan)) gameplayLocomotionIntent.back = false;
            if (gameplayLocomotionIntent.left && gameplayLocomotionIntent.leftScan != 0 &&
                !PhysicalScanCodeDown(gameplayLocomotionIntent.leftScan)) gameplayLocomotionIntent.left = false;
            if (gameplayLocomotionIntent.right && gameplayLocomotionIntent.rightScan != 0 &&
                !PhysicalScanCodeDown(gameplayLocomotionIntent.rightScan)) gameplayLocomotionIntent.right = false;
        }

        // HF14A9_PLAYER_POV_NATIVE_LOCOMOTION
        // Native Player first-person is entered after Cinema releases TFC, but the
        // global input chain remains intentionally hard-stopped. On this handoff
        // Skyrim can emit ButtonEvents whose current camera-context userEvent is
        // empty/non-gameplay, so the generic filtered replay cannot reconstruct
        // WASD intent even though the physical bindings are held. Sample only the
        // four mapped Gameplay cardinal bindings while standalone native POV is
        // active. This is locomotion-only; it does not poll mouse, wheel, provider
        // controls, or alter the dispatch firewall.
        [[nodiscard]] bool SampleNativePlayerPovCardinalBindings() noexcept
        {
            auto* controlMap = RE::ControlMap::GetSingleton();
            const auto* events = RE::UserEvents::GetSingleton();
            if (!controlMap || !events) return false;

            const auto sample = [controlMap](
                const RE::BSFixedString& eventName, bool& held, std::uint32_t& scan) noexcept -> bool {
                const auto mapped = controlMap->GetMappedKey(
                    eventName.c_str(), RE::INPUT_DEVICE::kKeyboard, RE::ControlMap::InputContextID::kGameplay);
                if (mapped == RE::ControlMap::kInvalid || mapped > 255U) return false;
                scan = mapped;
                held = PhysicalScanCodeDown(mapped);
                return true;
            };

            bool mappedAny = false;
            mappedAny = sample(events->forward, gameplayLocomotionIntent.forward, gameplayLocomotionIntent.forwardScan) || mappedAny;
            mappedAny = sample(events->back, gameplayLocomotionIntent.back, gameplayLocomotionIntent.backScan) || mappedAny;
            mappedAny = sample(events->strafeLeft, gameplayLocomotionIntent.left, gameplayLocomotionIntent.leftScan) || mappedAny;
            mappedAny = sample(events->strafeRight, gameplayLocomotionIntent.right, gameplayLocomotionIntent.rightScan) || mappedAny;
            return mappedAny;
        }

        [[nodiscard]] bool IsConsoleOpen() noexcept
        {
            auto* ui = RE::UI::GetSingleton();
            return ui && ui->IsMenuOpen("Console");
        }

        [[nodiscard]] bool SkyrimInvertY() noexcept
        {
            auto read = [](RE::INISettingCollection* collection, std::string_view fullName, std::string_view bareName, bool& out) noexcept {
                if (!collection) return false;
                if (auto* setting = collection->GetSetting(fullName); setting && setting->GetType() == RE::Setting::Type::kBool) {
                    out = setting->GetBool();
                    return true;
                }
                if (auto* setting = collection->GetSetting(bareName); setting && setting->GetType() == RE::Setting::Type::kBool) {
                    out = setting->GetBool();
                    return true;
                }
                return false;
            };
            bool invert = false;
            if (!read(RE::INIPrefSettingCollection::GetSingleton(), "bInvertYValues:Controls", "bInvertYValues", invert)) {
                (void)read(RE::INISettingCollection::GetSingleton(), "bInvertYValues:Controls", "bInvertYValues", invert);
            }
            return invert;
        }

        [[nodiscard]] bool IsConsoleKey(const RE::ButtonEvent* button) noexcept
        {
            if (!button) return false;
            const auto device = button->GetDevice();
            return (device == RE::INPUT_DEVICE::kKeyboard || device == RE::INPUT_DEVICE::kVirtualKeyboard) && button->GetIDCode() == kConsoleScanCode;
        }

        [[nodiscard]] RE::BSFixedString ResolveGameplayUserEvent(const RE::ButtonEvent* button) noexcept
        {
            if (!button) return {};
            auto* controls = RE::ControlMap::GetSingleton();
            if (controls) {
                const auto mapped = controls->GetUserEventName(
                    button->GetIDCode(), button->GetDevice(), RE::ControlMap::InputContextID::kGameplay);
                if (!mapped.empty()) return RE::BSFixedString(mapped);
            }
            return button->userEvent;
        }

        [[nodiscard]] bool IsMovementEvent(const RE::BSFixedString& event) noexcept
        {
            const auto* e = RE::UserEvents::GetSingleton();
            if (!e || event.empty()) return false;
            // BF25C domain split: Movement Unlock owns locomotion only.
            // Activate/Grab remain utility interaction; TogglePOV remains camera-state
            // input and must never inherit authority from the C-cycle movement lease.
            return event == e->forward || event == e->back || event == e->strafeLeft ||
                   event == e->strafeRight || event == e->move || event == e->jump ||
                   event == e->sprint || event == e->sneak || event == e->run ||
                   event == e->toggleRun || event == e->autoMove || event == e->sprintStart ||
                   event == e->sprintStop || event == e->sneakStart || event == e->sneakStop ||
                   event == e->reverseDirection;
        }

        void UpdateGameplayCardinalIntent(
            const RE::BSFixedString& mapped,
            const RE::UserEvents* events,
            const RE::ButtonEvent* button) noexcept
        {
            if (!events || !button) return;
            const bool pressed = button->IsPressed();
            const auto device = button->GetDevice();
            const bool keyboard =
                device == RE::INPUT_DEVICE::kKeyboard || device == RE::INPUT_DEVICE::kVirtualKeyboard;
            const auto scan = keyboard ? button->GetIDCode() : 0U;

            if (mapped == events->forward) {
                gameplayLocomotionIntent.forward = pressed;
                if (pressed && scan != 0) gameplayLocomotionIntent.forwardScan = scan;
            } else if (mapped == events->back) {
                gameplayLocomotionIntent.back = pressed;
                if (pressed && scan != 0) gameplayLocomotionIntent.backScan = scan;
            } else if (mapped == events->strafeLeft) {
                gameplayLocomotionIntent.left = pressed;
                if (pressed && scan != 0) gameplayLocomotionIntent.leftScan = scan;
            } else if (mapped == events->strafeRight) {
                gameplayLocomotionIntent.right = pressed;
                if (pressed && scan != 0) gameplayLocomotionIntent.rightScan = scan;
            }
        }

        [[nodiscard]] bool IsCombatEvent(const RE::BSFixedString& event) noexcept
        {
            const auto* e = RE::UserEvents::GetSingleton();
            if (!e || event.empty()) return false;
            return event == e->leftAttack || event == e->rightAttack || event == e->dualAttack ||
                   event == e->forceRelease || event == e->readyWeapon || event == e->shout ||
                   event == e->kinectShout || event == e->blockStart || event == e->blockStop ||
                   event == e->blockBash || event == e->attackStart || event == e->attackPowerStart ||
                   event == e->unequip || event == e->leftEquip || event == e->rightEquip || event == e->equip;
        }

        template <class Handler>
        void DispatchMovementButton(Handler* handler, RE::ButtonEvent* button, RE::PlayerControls* controls) noexcept
        {
            if (!handler || !button || !controls) return;
            auto* base = static_cast<RE::PlayerInputHandler*>(handler);
            if (!base->IsInputEventHandlingEnabled()) return;
            // TFC makes MovementHandler::CanProcess reject locomotion even after
            // Cinema releases its movement lease. This lane is already filtered
            // to explicit Gameplay movement events, so dispatch the approved
            // event directly to the owning Vanilla handler instead of asking
            // PlayerControls to re-run the TFC camera-context gate.
            handler->ProcessButton(button, &controls->data);
        }

        [[nodiscard]] bool DispatchStandaloneMovementButtonDirect(RE::ButtonEvent* button) noexcept
        {
            if (!button) return false;
            auto* controls = RE::PlayerControls::GetSingleton();
            const auto* events = RE::UserEvents::GetSingleton();
            if (!controls || !events) return false;

            const auto mapped = ResolveGameplayUserEvent(button);
            if (mapped.empty() || !IsMovementEvent(mapped)) return false;

            const auto original = button->userEvent;
            const bool rewrite = mapped != original;
            if (rewrite) button->userEvent = mapped;

            bool dispatched = true;
            if (mapped == events->forward || mapped == events->back ||
                mapped == events->strafeLeft || mapped == events->strafeRight ||
                mapped == events->move || mapped == events->reverseDirection) {
                DispatchMovementButton(controls->movementHandler, button, controls);
            } else if (mapped == events->sprint || mapped == events->sprintStart || mapped == events->sprintStop) {
                DispatchMovementButton(controls->sprintHandler, button, controls);
            } else if (mapped == events->autoMove) {
                DispatchMovementButton(controls->autoMoveHandler, button, controls);
            } else if (mapped == events->toggleRun) {
                DispatchMovementButton(controls->toggleRunHandler, button, controls);
            } else if (mapped == events->activate) {
                DispatchMovementButton(controls->activateHandler, button, controls);
            } else if (mapped == events->jump) {
                DispatchMovementButton(controls->jumpHandler, button, controls);
            } else if (mapped == events->run) {
                DispatchMovementButton(controls->runHandler, button, controls);
            } else if (mapped == events->sneak || mapped == events->sneakStart || mapped == events->sneakStop) {
                DispatchMovementButton(controls->sneakHandler, button, controls);
            } else if (mapped == events->togglePOV) {
                DispatchMovementButton(controls->togglePOVHandler, button, controls);
            } else {
                dispatched = false;
            }

            if (rewrite) button->userEvent = original;
            return dispatched;
        }

        [[nodiscard]] bool DispatchStandaloneMovementThumbstickDirect(RE::ThumbstickEvent* stick) noexcept
        {
            if (!stick || !stick->IsLeft()) return false;
            auto* controls = RE::PlayerControls::GetSingleton();
            if (!controls || !controls->movementHandler) return false;
            auto* base = static_cast<RE::PlayerInputHandler*>(controls->movementHandler);
            if (!base->IsInputEventHandlingEnabled()) return false;
            controls->movementHandler->ProcessThumbstick(stick, &controls->data);
            return true;
        }

        class ScopedFilteredEventChain final
        {
        public:
            static constexpr std::size_t kCapacity = 64;

            template <class Predicate>
            bool Build(RE::InputEvent* head, Predicate&& allow) noexcept
            {
                count_ = 0;
                valid_ = true;
                linked_ = false;
                head_ = nullptr;
                rewritten_.fill(false);

                for (auto* event = head; event; event = event->next) {
                    if (!allow(event)) continue;
                    if (count_ >= kCapacity) {
                        valid_ = false;
                        count_ = 0;
                        return false;
                    }
                    nodes_[count_++] = event;
                }

                if (count_ == 0) return true;
                for (std::size_t i = 0; i < count_; ++i) {
                    originalNext_[i] = nodes_[i]->next;
                }
                for (std::size_t i = 0; i < count_; ++i) {
                    nodes_[i]->next = (i + 1 < count_) ? nodes_[i + 1] : nullptr;
                }
                head_ = nodes_[0];
                linked_ = true;
                return true;
            }

            ~ScopedFilteredEventChain()
            {
                Restore();
            }

            [[nodiscard]] unsigned NormalizeMenuPointerClick(bool pointer,
                bool consoleModal) noexcept
            {
                if(!pointer||consoleModal)return 0;
                auto* userEvents=RE::UserEvents::GetSingleton();
                if(!userEvents)return 0;
                unsigned remapped=0;
                for(std::size_t i=0;i<count_;++i){
                    auto* button=nodes_[i]?nodes_[i]->AsButtonEvent():nullptr;
                    if(!button||
                       !ShouldNormalizeMenuPointerClick(pointer,consoleModal,
                           button->GetDevice()==RE::INPUT_DEVICE::kMouse,
                           button->GetIDCode()==kMouseLeft))continue;
                    if(button->userEvent==userEvents->click)continue;
                    originalUserEvents_[i]=button->userEvent;
                    rewritten_[i]=true;
                    button->userEvent=userEvents->click;
                    ++remapped;
                }
                return remapped;
            }

            void NormalizeGameplayButtons() noexcept
            {
                for (std::size_t i = 0; i < count_; ++i) {
                    auto* button = nodes_[i] ? nodes_[i]->AsButtonEvent() : nullptr;
                    if (!button) continue;
                    const auto mapped = ResolveGameplayUserEvent(button);
                    if (mapped.empty() || mapped == button->userEvent) continue;
                    originalUserEvents_[i] = button->userEvent;
                    rewritten_[i] = true;
                    button->userEvent = mapped;
                }
            }

            void Restore() noexcept
            {
                if (!linked_) return;
                for (std::size_t i = 0; i < count_; ++i) {
                    if (rewritten_[i]) {
                        if (auto* button = nodes_[i] ? nodes_[i]->AsButtonEvent() : nullptr) {
                            button->userEvent = originalUserEvents_[i];
                        }
                    }
                    nodes_[i]->next = originalNext_[i];
                }
                linked_ = false;
            }

            [[nodiscard]] bool Empty() const noexcept { return count_ == 0; }
            [[nodiscard]] RE::InputEvent* Head() const noexcept { return head_; }
            [[nodiscard]] RE::InputEvent** HeadAddress() noexcept { return &head_; }
            [[nodiscard]] std::size_t Count() const noexcept { return count_; }

        private:
            std::array<RE::InputEvent*, kCapacity> nodes_{};
            std::array<RE::InputEvent*, kCapacity> originalNext_{};
            std::array<RE::BSFixedString, kCapacity> originalUserEvents_{};
            std::array<bool, kCapacity> rewritten_{};
            std::size_t count_{ 0 };
            RE::InputEvent* head_{ nullptr };
            bool valid_{ true };
            bool linked_{ false };
        };


    }

    InputRouter& InputRouter::GetSingleton() noexcept
    {
        static InputRouter router;
        return router;
    }

    bool InputRouter::BtsEditorMenuOpen() noexcept {
        auto* ui=RE::UI::GetSingleton();
        return ui && ui->IsMenuOpen("BehindTheSceneMenu");
    }
    std::string_view InputRouter::NativeModalMenu() noexcept
    {
        auto* ui=RE::UI::GetSingleton();
        if(!ui)return {};
        // Only exact, known Skyrim menus; Cinema/BTS menus never qualify.
        return NativeModalInputPolicy::FirstOpen(
            [ui](std::string_view name) {return ui->IsMenuOpen(name);});
    }

    bool InputRouter::PromoteToFront() noexcept
    {
        auto* manager = RE::BSInputDeviceManager::GetSingleton();
        if (!manager) return false;

        // Cinema must be the first BSInputDeviceManager sink. During an active
        // Standalone session it becomes an exclusive input gateway: Cinema
        // handles its own commands, manually forwards a sanitized stream only
        // to the whitelisted Vanilla MenuControls/PlayerControls sinks, then
        // returns kStop so unrelated Vanilla/mod sinks never see the event.
        // Physical idCode is never rewritten.
        RE::BSSpinLockGuard locker(manager->lock);
        if (manager->notifying) {
            spdlog::warn("M1_INPUT front promotion deferred: input manager is notifying");
            return false;
        }

        auto& sinks = manager->sinks;
        if (!sinks.empty() && sinks.front() == this) return true;
        const auto it = std::find(sinks.begin(), sinks.end(), this);
        if (it == sinks.end()) return false;
        sinks.erase(it);
        sinks.push_back(this);
        for (std::uint32_t index = static_cast<std::uint32_t>(sinks.size() - 1); index > 0; --index) {
            sinks[index] = sinks[index - 1];
        }
        sinks[0] = this;
        spdlog::info("M1_INPUT sink promoted front rawIdPreserved=1 exclusiveGatewayReady=1 sinkCount={}", sinks.size());
        return true;
    }

    bool InputRouter::Register() noexcept
    {
        if (registered_.exchange(true, std::memory_order_acq_rel)) return PromoteToFront();
        auto* manager = RE::BSInputDeviceManager::GetSingleton();
        if (!manager) {
            registered_.store(false, std::memory_order_release);
            return false;
        }
        if (!HotkeyQuarantine::GetSingleton().Install()) {
            spdlog::warn("M1_INPUT quarantine unavailable; BSInputDeviceManager hard-stop remains active but USER32 polling bypasses are not covered");
        }
        manager->AddEventSink(this);
        if (!PromoteToFront()) {
            registered_.store(false, std::memory_order_release);
            manager->RemoveEventSink(this);
            return false;
        }
        if (!InputDispatchFirewall::GetSingleton().Install()) {
            spdlog::error("M1_INPUT dispatchFirewall unavailable; pre-dispatch dMenu/Wheeler isolation is not proven");
        }
        spdlog::info("M1_INPUT registered logical-command sink front=1 rawIdPreserved=1 exclusiveGatewayReady=1 preDispatchFirewall=1");
        return true;
    }

    bool InputRouter::RefreshExclusiveGatewayAuthority() noexcept
    {
        if (!sessionActive_.load(std::memory_order_acquire)) return true;

        auto* manager = RE::BSInputDeviceManager::GetSingleton();
        if (!manager) {
            spdlog::error("M1_INPUT sinkAuthority refresh=FAILED reason=input-manager-unavailable");
            return false;
        }

        bool displaced = false;
        {
            RE::BSSpinLockGuard locker(manager->lock);
            if (manager->notifying) {
                // This function is called from the main-thread runtime tick, but
                // fail closed and retry next tick if a nested notification is active.
                return true;
            }
            displaced = manager->sinks.empty() || manager->sinks.front() != this;
        }

        if (!displaced) return true;

        const bool repaired = PromoteToFront();
        if (repaired) {
            spdlog::warn(
                "M1_INPUT sinkAuthority reassert=PASS authority=BSINPUT_SINK_INDEX0 sessionActive=1 rawPhysicalEscape=DENY");
        } else {
            spdlog::error(
                "M1_INPUT sinkAuthority reassert=DEFERRED authority=BSINPUT_SINK_INDEX0 sessionActive=1 retry=NEXT_MAIN_TICK");
        }
        return repaired;
    }

    void InputRouter::ConfigureSession(bool active, bool pointerMode, Cinema::Camera::CameraModeKind mode) noexcept
    {
        const bool wasActive = sessionActive_.exchange(active, std::memory_order_acq_rel);
        const bool wasDroneCamera = wasActive && !pointerMode_.load(std::memory_order_acquire) &&
            mode_.load(std::memory_order_acquire) == Cinema::Camera::CameraModeKind::Drone;
        pointerMode_.store(pointerMode, std::memory_order_release);
        mode_.store(mode, std::memory_order_release);
        const bool droneCamera = active && !pointerMode && mode == Cinema::Camera::CameraModeKind::Drone;
        // Never carry a UI click into Drone camera ownership, or a Drone hold
        // into another mode. A real mouse event owns the next camera hold.
        if (wasDroneCamera != droneCamera) leftMouse_.store(false, std::memory_order_release);

        // BF25M: session transitions must not fabricate a fresh edge for the
        // same physical key that opened/closed Cinema. Preserve the actual
        // ToggleStandalone down-state while clearing every other transient
        // edge. The latch retires naturally on the real key-up event; no timer
        // or heuristic debounce is involved.
        const auto resetHeldEdgesPreservingStandalone = [this]() noexcept {
            for (auto& held : heldEdges_) held.store(false, std::memory_order_release);
            for(auto& held:g_dopeShortcutHeld)held.store(false,std::memory_order_release);
            const auto action = Cinema::Settings::LogicalAction::ToggleStandalone;
            const auto index = static_cast<std::size_t>(action);
            const auto code = Cinema::Settings::SettingsStore::GetSingleton().ScanCode(action);
            const bool physicalDown = IsScanCodeDown(code);
            heldEdges_[index].store(physicalDown, std::memory_order_release);
            const auto orbitAction = Cinema::Settings::LogicalAction::ToggleAutoOrbit;
            heldEdges_[static_cast<std::size_t>(orbitAction)].store(
                IsScanCodeDown(Cinema::Settings::SettingsStore::GetSingleton().ScanCode(orbitAction)),
                std::memory_order_release);
            spdlog::info(
                "M1_INPUT standaloneToggleLatch transition=SESSION physicalDown={} scanCode={} timerDebounce=0",
                physicalDown ? 1 : 0, code);
        };

        if (active) {
            exclusiveOpeningEdge_.store(false, std::memory_order_release);
            if (!wasActive) {
                exclusiveDispatchCount_.store(0, std::memory_order_release);
                resetHeldEdgesPreservingStandalone();
            }

            // BF14: every active Cinema session owns the pre-dispatch physical
            // boundary. External OStim sessions are FILTERED EXCLUSIVE, not raw
            // passthrough: Cinema keys stay private, provider-native keys are
            // replayed only to the declared OStim/Prism sinks.
            if (!InputDispatchFirewall::GetSingleton().SetActive(true)) {
                spdlog::critical("M1_INPUT inputAuthority=FAILED layer=PRE_DISPATCH sessionContinuesFailClosedSinkOnly=1");
            }
            auto& quarantine = HotkeyQuarantine::GetSingleton();
            quarantine.Refresh();
            quarantine.SetActive(true);
            (void)PromoteToFront();
        } else {
            nativePlayerPovLook_.store(false, std::memory_order_release);
            animationBrowserWheelCapture_.store(false, std::memory_order_release);
            faceBrowserWheelCapture_.store(false, std::memory_order_release);
            audioBrowserWheelCapture_.store(false, std::memory_order_release);
            environmentBrowserWheelCapture_.store(false, std::memory_order_release);
            worldFxBrowserWheelCapture_.store(false, std::memory_order_release);
            worldMarkerBrowserWheelCapture_.store(false,std::memory_order_release);
            worldTeleportBrowserWheelCapture_.store(false,std::memory_order_release);
            worldTeleportPanelActive_.store(false,std::memory_order_release);
            behaviorBrowserWheelCapture_.store(false,std::memory_order_release);behaviorWheelIdentity_.store(0,std::memory_order_release);
            dialogueBrowserWheelCapture_.store(false, std::memory_order_release);
            bodyMorphBrowserWheelCapture_.store(false,std::memory_order_release);
            equipmentBrowserWheelCapture_.store(false,std::memory_order_release);
            dialogueTextCapture_.store(false, std::memory_order_release);
            dialogueTextFinishRequested_.store(false, std::memory_order_release);
            exclusiveOpeningEdge_.store(false, std::memory_order_release);
            if (wasActive) {
                ForceReleaseAllProviderNavigation("SESSION_END");
                resetHeldEdgesPreservingStandalone();
            }
            nativeModalOverlayOpen_.store(false, std::memory_order_release);
            consoleCharReplayObserved_.store(false, std::memory_order_release);
            HotkeyQuarantine::GetSingleton().SetActive(false);
            (void)InputDispatchFirewall::GetSingleton().SetActive(false);
        }
        SyncNativePlayerPovReadiness();
        if (!active) { SetActorPlacementDragActive(false); SetActorPlacementInputEnabled(false); }
        if (!AllowCameraInput(active, pointerMode, mode)) ClearTransient();
        if (active != wasActive) {
            spdlog::info(
                "M1_INPUT sessionLease={} policy={} rawIdPreserved=1 uiVisibilityIndependent=1",
                active ? "EXCLUSIVE" : "RELEASED",
                active ? "FILTERED_DEFAULT_DENY" : "NONE");
        }
    }

    void InputRouter::SetNativePlayerPovLook(bool active) noexcept
    {
        const bool previous = nativePlayerPovLook_.exchange(active, std::memory_order_acq_rel);
        if (previous == active) {
            SyncNativePlayerPovReadiness();
            return;
        }
        lookX_.store(0.0F, std::memory_order_release);
        lookY_.store(0.0F, std::memory_order_release);
        SyncNativePlayerPovReadiness();
        spdlog::info(
            "M1_POV_PLAYER_INPUT state={} route=SPLIT_NATIVE_THIRDPERSON_EYE nativeLook=UNVERIFIED privateReplay=0 reconstructedLook=0",
            active ? "ARMED" : "DISARMED");
    }

    void InputRouter::SyncNativePlayerPovReadiness() noexcept
    {
        const bool shouldOwn =
            sessionActive_.load(std::memory_order_acquire) &&
            nativePlayerPovLook_.load(std::memory_order_acquire) &&
            mode_.load(std::memory_order_acquire) == Cinema::Camera::CameraModeKind::FirstPerson &&
            !pointerMode_.load(std::memory_order_acquire) &&
            !IsConsoleOpen() && NativeModalMenu().empty() && !BtsEditorMenuOpen();
        if (shouldOwn) AcquireNativePlayerPovReadiness();
        else ReleaseNativePlayerPovReadiness();
    }

    void InputRouter::AcquireNativePlayerPovReadiness() noexcept
    {
        if (nativePovReadinessOwned_) return;

        auto* camera = RE::PlayerCamera::GetSingleton();
        auto* controls = RE::ControlMap::GetSingleton();
        auto* player = RE::PlayerControls::GetSingleton();
        const bool physicalThirdPerson = camera && !camera->IsInFirstPerson() && camera->currentState &&
            camera->currentState->id == RE::CameraState::kThirdPerson;
        if (!camera || !controls || !player || !physicalThirdPerson || camera->IsInFreeCameraMode()) {
            spdlog::warn(
                "M1_POV_PLAYER_INPUT readiness=DEFER camera={} controls={} playerControls={} physicalThirdPerson={} firstPerson={} freeCamera={}",
                camera ? 1 : 0, controls ? 1 : 0, player ? 1 : 0,
                physicalThirdPerson ? 1 : 0,
                (camera && camera->IsInFirstPerson()) ? 1 : 0,
                (camera && camera->IsInFreeCameraMode()) ? 1 : 0);
            return;
        }

        nativePovLookingWasEnabled_ = controls->IsLookingControlsEnabled();
        nativePovIgnoreKeyboardMouseWas_ = controls->ignoreKeyboardMouse;
        nativePovBlockPlayerInputWas_ = player->blockPlayerInput;
        nativePovChangedLooking_ = false;
        nativePovChangedIgnoreKeyboardMouse_ = false;
        nativePovChangedBlockPlayerInput_ = false;
        nativePovTfcContextsScrubbed_ = 0;

        // ToggleFreeCameraMode is expected to retire kTFCMode. If the physical
        // FreeCamera state is already gone, any remaining TFC context belongs to
        // the source host we just ended and would keep Skyrim in TFC input rules.
        while (!camera->IsInFreeCameraMode() && CountNativePovTfcContexts() > 0 && nativePovTfcContextsScrubbed_ < 8U) {
            controls->PopInputContext(RE::ControlMap::InputContextID::kTFCMode);
            ++nativePovTfcContextsScrubbed_;
        }

        if (!controls->IsLookingControlsEnabled()) {
            controls->ToggleControls(RE::ControlMap::UEFlag::kLooking, true);
            nativePovChangedLooking_ = true;
        }
        if (controls->ignoreKeyboardMouse) {
            controls->ignoreKeyboardMouse = false;
            nativePovChangedIgnoreKeyboardMouse_ = true;
        }
        if (player->blockPlayerInput) {
            // The Cinema firewall still filters Movement/Combat by lease; this only
            // removes a stale global PlayerControls block so LookHandler can run.
            player->blockPlayerInput = false;
            nativePovChangedBlockPlayerInput_ = true;
        }

        nativePovReadinessOwned_ = true;
        const bool handlerEnabled = player->lookHandler && player->lookHandler->IsInputEventHandlingEnabled();
        spdlog::info(
            "M1_POV_PLAYER_INPUT readiness=ACQUIRED physical=THIRDPERSON_EYE firstPerson=0 tfcScrubbed={} tfcRemaining={} lookingBefore={} lookingNow={} ignoreKeyboardMouseBefore={} ignoreKeyboardMouseNow={} blockPlayerInputBefore={} blockPlayerInputNow={} lookHandlerPresent={} lookHandlerEnabled={} directLookInjection=0 reconstructedLook=0",
            nativePovTfcContextsScrubbed_, CountNativePovTfcContexts(),
            nativePovLookingWasEnabled_ ? 1 : 0, controls->IsLookingControlsEnabled() ? 1 : 0,
            nativePovIgnoreKeyboardMouseWas_ ? 1 : 0, controls->ignoreKeyboardMouse ? 1 : 0,
            nativePovBlockPlayerInputWas_ ? 1 : 0, player->blockPlayerInput ? 1 : 0,
            player->lookHandler ? 1 : 0, handlerEnabled ? 1 : 0);
    }

    void InputRouter::ReleaseNativePlayerPovReadiness() noexcept
    {
        if (!nativePovReadinessOwned_) return;
        auto* controls = RE::ControlMap::GetSingleton();
        auto* player = RE::PlayerControls::GetSingleton();

        if (controls) {
            if (nativePovChangedLooking_ && controls->IsLookingControlsEnabled()) {
                controls->ToggleControls(RE::ControlMap::UEFlag::kLooking, false);
            }
            if (nativePovChangedIgnoreKeyboardMouse_ && !controls->ignoreKeyboardMouse) {
                controls->ignoreKeyboardMouse = nativePovIgnoreKeyboardMouseWas_;
            }
        }
        if (player && nativePovChangedBlockPlayerInput_ && !player->blockPlayerInput) {
            player->blockPlayerInput = nativePovBlockPlayerInputWas_;
        }

        spdlog::info(
            "M1_POV_PLAYER_INPUT readiness=RELEASED restoredLooking={} restoredIgnoreKeyboardMouse={} restoredBlockPlayerInput={} tfcContextsRestored=0",
            nativePovChangedLooking_ ? 1 : 0, nativePovChangedIgnoreKeyboardMouse_ ? 1 : 0,
            nativePovChangedBlockPlayerInput_ ? 1 : 0);

        nativePovReadinessOwned_ = false;
        nativePovChangedLooking_ = false;
        nativePovChangedIgnoreKeyboardMouse_ = false;
        nativePovChangedBlockPlayerInput_ = false;
        nativePovTfcContextsScrubbed_ = 0;
    }

    void InputRouter::SetDialogueTextCapture(bool active) noexcept
    {
        active = active && sessionActive_.load(std::memory_order_acquire) && pointerMode_.load(std::memory_order_acquire);
        if (dialogueTextCapture_.exchange(active, std::memory_order_acq_rel) == active) return;
        dialogueTextFinishRequested_.store(false, std::memory_order_release);
        ClearTransient();
        spdlog::info("M1_INPUT dialogueTextCapture={} keyboard=CINEMA_SCALEFORM cameraPolling={}", active ? 1 : 0, active ? "SUSPENDED" : "RESUMED");
    }

    bool InputRouter::NativePlayerPovPassThroughActive() const noexcept
    {
        return sessionActive_.load(std::memory_order_acquire) &&
               nativePlayerPovLook_.load(std::memory_order_acquire) &&
               mode_.load(std::memory_order_acquire) == Cinema::Camera::CameraModeKind::FirstPerson &&
               !pointerMode_.load(std::memory_order_acquire) &&
               !IsConsoleOpen() && !DialogueTextCapture();
    }

    bool InputRouter::AllowNativePlayerPovRawEvent(RE::InputEvent* event) const noexcept
    {
        if (!event || !NativePlayerPovPassThroughActive()) return false;
        const auto& leases = Cinema::Control::ControlLeaseManager::GetSingleton();

        if (event->AsMouseMoveEvent()) return true;
        if (auto* stick = event->AsThumbstickEvent()) {
            if (stick->IsRight()) return true;
            if (stick->IsLeft()) return !leases.MovementLocked();
            return false;
        }
        auto* button = event->AsButtonEvent();
        if (!button) return false;

        const auto device = button->GetDevice();
        if ((device == RE::INPUT_DEVICE::kKeyboard || device == RE::INPUT_DEVICE::kVirtualKeyboard) &&
            IsCinemaOwnedKeyboardKey(button->GetIDCode())) return false;
        if (externalControlsActive_.load(std::memory_order_acquire) && IsExternalNativeKey(ProviderKeyCode(button))) return false;

        const auto gameplayEvent = ResolveGameplayUserEvent(button);
        if (IsMovementEvent(gameplayEvent)) return !leases.MovementLocked();
        if (IsCombatEvent(gameplayEvent)) return !leases.CombatLocked();
        return false;
    }

    bool InputRouter::NativeGameplayPassThroughActive() const noexcept
    {
        if (!sessionActive_.load(std::memory_order_acquire) || IsConsoleOpen() ||
            (!NativeModalMenu().empty() || BtsEditorMenuOpen()) || DialogueTextCapture()) return false;
        if (externalControlsActive_.load(std::memory_order_acquire)) return false;

        const auto mode = mode_.load(std::memory_order_acquire);
        const bool nativePlayerPov = nativePlayerPovLook_.load(std::memory_order_acquire);
        // Actor/NPC POV is view-only. Never hand Player movement/combat through
        // while FirstPerson is observing a non-player Muse.
        if (mode == Cinema::Camera::CameraModeKind::FirstPerson && !nativePlayerPov) return false;

        const auto& leases = Cinema::Control::ControlLeaseManager::GetSingleton();
        return !leases.MovementLocked() || !leases.CombatLocked();
    }

    bool InputRouter::AllowNativeGameplayRawEvent(RE::InputEvent* event) const noexcept
    {
        if (!event || !NativeGameplayPassThroughActive()) return false;
        const auto& leases = Cinema::Control::ControlLeaseManager::GetSingleton();

        if (auto* stick = event->AsThumbstickEvent()) {
            return stick->IsLeft() && !leases.MovementLocked();
        }

        auto* button = event->AsButtonEvent();
        if (!button) return false;
        const auto device = button->GetDevice();
        if ((device == RE::INPUT_DEVICE::kKeyboard || device == RE::INPUT_DEVICE::kVirtualKeyboard) &&
            IsCinemaOwnedKeyboardKey(button->GetIDCode())) {
            return false;
        }
        const auto gameplayEvent = ResolveGameplayUserEvent(button);
        if (IsMovementEvent(gameplayEvent)) return !leases.MovementLocked();
        if (IsCombatEvent(gameplayEvent)) return !leases.CombatLocked();
        return false;
    }

    void InputRouter::ConfigureExternalControls(bool active, const Cinema::Core::ExternalControlProfile& profile) noexcept
    {
        // Close any synthetic provider buttons against the OLD sink/profile before
        // replacing its mapping or disabling replay. Otherwise OStim can retain a
        // pressed navigation state after scene/profile transition.
        ForceReleaseAllProviderNavigation("PROVIDER_RECONFIGURE");
        externalControls_ = profile;
        const bool controlsActive = active && profile.enabled;
        externalControlsActive_.store(controlsActive, std::memory_order_release);
        providerSelectHeld_.store(false, std::memory_order_release);
        providerSelectSyntheticTarget_.store(0, std::memory_order_release);
        for (auto& held : providerNavDirectionHeld_) held.store(false, std::memory_order_release);
        for (auto& target : providerNavSyntheticTargets_) target.store(0, std::memory_order_release);
        providerWasdNavMode_.store(false, std::memory_order_release);
        providerWasdModeToggleHeld_.store(false, std::memory_order_release);
        providerAutoHeld_.store(false, std::memory_order_release);
        providerFreeHeld_.store(false, std::memory_order_release);
        providerReplayDispatchCount_.store(0, std::memory_order_release);
        providerKeyTraceCount_.store(0, std::memory_order_release);
        providerMouseTraceCount_.store(0, std::memory_order_release);
        providerDirectMouseTick_.store(0, std::memory_order_release);
        providerReplayRefreshRequested_.store(false, std::memory_order_release);
        providerReplayTargetModuleCount_ = 0;
        providerReplayCoveredModuleCount_ = 0;
        providerReplayRefreshDeadlineMs_ = 0;
        providerReplayLastAttemptMs_ = 0;

        const bool nativeReplay = controlsActive &&
            (profile.flags & CinemaAPI::V1::EXTERNAL_CONTROL_NATIVE_REPLAY) != 0 &&
            profile.nativeKeyCount > 0 && profile.nativeSinkModule[0] != '\0';
        providerNativeReplayActive_.store(nativeReplay, std::memory_order_release);
        if (nativeReplay) {
            // Provider UI companions can register their BSInputDeviceManager sink
            // after ThreadStarted. Resolve once now, then keep a short main-thread
            // refresh window so a late OStim Prism sink joins without reopening the
            // global raw InputEvent chain.
            providerReplayRefreshDeadlineMs_ = ::GetTickCount64() + kProviderReplayRefreshWindowMs;
            providerReplayRefreshRequested_.store(true, std::memory_order_release);
            ResolveExternalProviderReplayTargets();
        } else {
            ClearExternalProviderReplayTargets();
        }

        if (controlsActive) {
            spdlog::info(
                "M1_INPUT providerControls=ACTIVE inputMode=FILTERED_EXCLUSIVE_REPLAY orbitCamera=RMB_MMB+LEFT_HAND wheel=ZOOM shiftWheel=FOV providerLeftHand=RESTORED wasdMode=CAMERA wasdToggle=TAB(15) select={} freeCam={} nativeReplay={} nativeKeys={} target='{}' roll=({},{})",
                profile.select, profile.freeCamToggle,
                nativeReplay ? 1 : 0, profile.nativeKeyCount, profile.nativeSinkModule.data(),
                profile.rollLeft, profile.rollRight);
        } else {
            spdlog::info("M1_INPUT providerControls=INACTIVE");
        }
    }

    void InputRouter::ClearExternalProviderReplayTargets() noexcept
    {
        providerReplaySinks_.fill(nullptr);
        providerReplaySinkCount_ = 0;
        providerReplayTargetModuleCount_ = 0;
        providerReplayCoveredModuleCount_ = 0;
        providerReplayRefreshRequested_.store(false, std::memory_order_release);
        providerReplayRefreshDeadlineMs_ = 0;
        providerReplayLastAttemptMs_ = 0;
    }

    void InputRouter::RefreshExternalProviderReplayTargets() noexcept
    {
        if (!providerNativeReplayActive_.load(std::memory_order_acquire)) return;

        const auto now = ::GetTickCount64();
        const bool requested = providerReplayRefreshRequested_.exchange(false, std::memory_order_acq_rel);
        const bool incomplete = providerReplayTargetModuleCount_ == 0 ||
            providerReplayCoveredModuleCount_ < providerReplayTargetModuleCount_;
        const bool withinWindow = providerReplayRefreshDeadlineMs_ != 0 && now <= providerReplayRefreshDeadlineMs_;

        if (!requested && !(withinWindow && incomplete)) return;
        if (providerReplayLastAttemptMs_ != 0 && now - providerReplayLastAttemptMs_ < kProviderReplayRefreshIntervalMs) {
            if (requested) providerReplayRefreshRequested_.store(true, std::memory_order_release);
            return;
        }

        ResolveExternalProviderReplayTargets();
    }

    void InputRouter::TickExternalProviderKeyboardFallback() noexcept
    {
        if (!CinemaInputFocused()) {
            if (sessionActive_.load()) {
                if (externalControlsActive_.load()) {
                    ForceReleaseAllProviderNavigation("FOCUS_LOST");
                    providerWasdModeToggleHeld_.store(false);
                    providerAutoHeld_.store(false);
                    providerFreeHeld_.store(false);
                }
                for (auto& edge : heldEdges_) edge.store(false);
                ClearTransient();
            }
            return;
        }
        if (!sessionActive_.load(std::memory_order_acquire) ||
            !externalControlsActive_.load(std::memory_order_acquire) ||
            IsConsoleOpen() || !NativeModalMenu().empty() || BtsEditorMenuOpen() || DialogueTextCapture()) {
            return;
        }

        const auto& p = externalControls_;
        const auto mode = mode_.load(std::memory_order_acquire);
        auto& settings = Cinema::Settings::SettingsStore::GetSingleton();
        const auto pauseKey = settings.ScanCode(Cinema::Settings::LogicalAction::WorldPause);
        const auto pauseModifier = settings.ScanCode(Cinema::Settings::LogicalAction::WorldPauseModifier);
        const bool pauseChord = pauseKey != 0 && pauseModifier != 0 &&
            IsScanCodeDown(pauseKey) && IsScanCodeDown(pauseModifier);

        // BF26F TAB mode switch uses the same physical fallback as the restored
        // OCinema helpers because native TFC can omit ordinary ButtonEvents.
        const bool tabDown = IsScanCodeDown(kProviderWasdModeToggleScanCode);
        if (tabDown) {
            if (TryClaimProviderPhysicalPress(providerWasdModeToggleHeld_)) {
                SetProviderWasdNavigationMode(
                    !providerWasdNavMode_.load(std::memory_order_acquire),
                    "PHYSICAL_FALLBACK");
            }
        } else {
            (void)ReleaseProviderPhysicalPressIfUp(providerWasdModeToggleHeld_, false);
        }

        // In OSTIM_NAV mode, physical WASD becomes OStim's configured
        // Up/Down/Left/Right. Shared latches prevent event + polling double fire.
        if (providerWasdNavMode_.load(std::memory_order_acquire)) {
            const std::array<std::uint32_t, 4> sourceKeys{ p.orbitUp, p.orbitDown, p.orbitLeft, p.orbitRight };
            const std::array<const char*, 4> actionNames{ "UP", "DOWN", "LEFT", "RIGHT" };
            for (std::size_t i = 0; i < sourceKeys.size(); ++i) {
                const auto scan = sourceKeys[i];
                const bool down = scan != 0 && scan <= 255 && IsScanCodeDown(scan);
                if (down) {
                    if (TryClaimProviderPhysicalPress(providerNavDirectionHeld_[i])) {
                        const auto target = ProviderNavigationTarget(scan);
                        if (DispatchProviderNavigationSynthetic(
                                target, true, actionNames[i], "PHYSICAL_FALLBACK")) {
                            providerNavSyntheticTargets_[i].store(target, std::memory_order_release);
                        }
                    }
                } else {
                    ReleaseProviderNavigationSyntheticIfUp(
                        providerNavDirectionHeld_[i], providerNavSyntheticTargets_[i], false,
                        actionNames[i], "PHYSICAL_FALLBACK");
                }
            }
        } else {
            for (auto& held : providerNavDirectionHeld_) held.store(false, std::memory_order_release);
        }

        // F is OStim Yes/Select in both WASD modes. Shift+F has no separate
        // meaning anymore; the modifier is deliberately ignored here.
        if (p.select != 0 && p.select <= 255) {
            const bool down = IsScanCodeDown(p.select);
            if (down) {
                if (TryClaimProviderPhysicalPress(providerSelectHeld_)) {
                    const auto target = ProviderNavigationTarget(p.select);
                    if (DispatchProviderNavigationSynthetic(
                            target, true, "SELECT", "PHYSICAL_FALLBACK")) {
                        providerSelectSyntheticTarget_.store(target, std::memory_order_release);
                    }
                }
            } else {
                ReleaseProviderNavigationSyntheticIfUp(
                    providerSelectHeld_, providerSelectSyntheticTarget_, false,
                    "SELECT", "PHYSICAL_FALLBACK");
            }
        }

        // Shift+Space keeps precedence over the OCinema Space Auto helper. Use
        // the existing WorldPause held edge so event + polling paths cannot
        // double-toggle the world-time lease.
        if (pauseKey != 0 && pauseKey <= 255) {
            const auto index = static_cast<std::size_t>(Cinema::Settings::LogicalAction::WorldPause);
            const bool was = heldEdges_[index].exchange(pauseChord, std::memory_order_acq_rel);
            if (pauseChord && !was) {
                (void)Submit(Cinema::Core::CommandKind::ToggleWorldPause);
                spdlog::info("M1_INPUT providerKeyboardFallback chord=SHIFT+SPACE route=WORLD_PAUSE");
            }
        }

        if (p.toggleAuto != 0 && p.toggleAuto <= 255) {
            const bool down = IsScanCodeDown(p.toggleAuto);
            const bool was = providerAutoHeld_.exchange(down, std::memory_order_acq_rel);
            if (down && !was && !pauseChord) {
                (void)Submit(Cinema::Core::CommandKind::ProviderAutoToggle);
                spdlog::info("M1_INPUT providerKeyboardFallback helper={} route=AUTO_TOGGLE", p.toggleAuto);
            }
        }

        // OStim FreeCam is still a Cinema camera semantic. Keyboard bindings get
        // the same physical fallback; mouse/gamepad bindings remain event-only.
        if (p.freeCamToggle != 0 && p.freeCamToggle <= 255) {
            const bool down = IsScanCodeDown(p.freeCamToggle);
            const bool was = providerFreeHeld_.exchange(down, std::memory_order_acq_rel);
            if (down && !was) {
                (void)Submit(mode == Cinema::Camera::CameraModeKind::ExternalFree ?
                    Cinema::Core::CommandKind::SetModeOrbit :
                    Cinema::Core::CommandKind::SetModeExternalFree);
                spdlog::info("M1_INPUT providerKeyboardFallback helper={} route=FREE_TOGGLE", p.freeCamToggle);
            }
        }
    }

    void InputRouter::ResolveExternalProviderReplayTargets() noexcept
    {
        if (!providerNativeReplayActive_.load(std::memory_order_acquire)) return;
        providerReplayLastAttemptMs_ = ::GetTickCount64();

        // Keep the R009 hard-stop contract while resolving only the provider's
        // declared trusted module set. The set is rescanned from a safe
        // main-thread tick because OStim Prism can register its input sink after
        // Cinema has already entered the provider session.
        std::array<HMODULE, 4> targetModules{};
        std::size_t targetModuleCount = 0;
        const char* spec = externalControls_.nativeSinkModule.data();
        std::size_t specLength = 0;
        while (specLength < externalControls_.nativeSinkModule.size() && spec[specLength] != '\0') ++specLength;

        std::size_t tokenBegin = 0;
        while (tokenBegin < specLength && targetModuleCount < targetModules.size()) {
            std::size_t tokenEnd = tokenBegin;
            while (tokenEnd < specLength && spec[tokenEnd] != ';') ++tokenEnd;
            if (tokenEnd > tokenBegin) {
                const std::string moduleName(spec + tokenBegin, tokenEnd - tokenBegin);
                if (const auto module = ::GetModuleHandleA(moduleName.c_str())) {
                    bool duplicate = false;
                    for (std::size_t i = 0; i < targetModuleCount; ++i) duplicate = duplicate || targetModules[i] == module;
                    if (!duplicate) targetModules[targetModuleCount++] = module;
                } else {
                    spdlog::info("M1_INPUT providerNativeReplay companion module='{}' loaded=0 skipped=1", moduleName);
                }
            }
            tokenBegin = tokenEnd + 1;
        }

        auto* manager = RE::BSInputDeviceManager::GetSingleton();
        if (targetModuleCount == 0 || !manager) {
            providerReplayTargetModuleCount_ = targetModuleCount;
            providerReplayCoveredModuleCount_ = 0;
            spdlog::warn(
                "M1_INPUT providerNativeReplay targetResolve=FAILED modules='{}' loadedModules={} manager={} failClosed=1",
                spec, targetModuleCount, manager ? 1 : 0);
            return;
        }
        if (manager->notifying) {
            providerReplayRefreshRequested_.store(true, std::memory_order_release);
            spdlog::debug(
                "M1_INPUT providerNativeReplay targetResolve=DEFERRED modules='{}' reason=input-manager-notifying", spec);
            return;
        }

        std::array<RE::BSTEventSink<RE::InputEvent*>*, kMaxProviderReplaySinks> resolvedSinks{};
        std::array<bool, 4> coveredModules{};
        std::size_t resolvedSinkCount = 0;

        {
            RE::BSSpinLockGuard locker(manager->lock);
            for (auto* sink : manager->sinks) {
                if (!sink || sink == this || resolvedSinkCount >= resolvedSinks.size()) continue;

                auto* const vtable = *reinterpret_cast<void* const*>(sink);
                MEMORY_BASIC_INFORMATION mbi{};
                if (!vtable || ::VirtualQuery(vtable, &mbi, sizeof(mbi)) != sizeof(mbi)) continue;

                std::size_t ownerIndex = targetModuleCount;
                for (std::size_t i = 0; i < targetModuleCount; ++i) {
                    if (mbi.AllocationBase == targetModules[i]) {
                        ownerIndex = i;
                        break;
                    }
                }
                if (ownerIndex == targetModuleCount) continue;

                resolvedSinks[resolvedSinkCount++] = sink;
                coveredModules[ownerIndex] = true;
            }
        }

        std::size_t coveredModuleCount = 0;
        for (std::size_t i = 0; i < targetModuleCount; ++i) {
            if (coveredModules[i]) ++coveredModuleCount;
        }

        const bool changed = resolvedSinkCount != providerReplaySinkCount_ ||
            targetModuleCount != providerReplayTargetModuleCount_ ||
            coveredModuleCount != providerReplayCoveredModuleCount_;
        providerReplaySinks_ = resolvedSinks;
        providerReplaySinkCount_ = resolvedSinkCount;
        providerReplayTargetModuleCount_ = targetModuleCount;
        providerReplayCoveredModuleCount_ = coveredModuleCount;

        if (coveredModuleCount >= targetModuleCount) {
            providerReplayRefreshDeadlineMs_ = 0;
            providerReplayRefreshRequested_.store(false, std::memory_order_release);
        }

        if (changed) {
            spdlog::info(
                "M1_INPUT providerNativeReplay targetResolve={} modules='{}' loadedModules={} coveredModules={} sinks={} lateRefresh={} filteredOnly=1 globalDownstreamStop=1",
                providerReplaySinkCount_ > 0 ? "PASS" : "EMPTY",
                spec,
                targetModuleCount,
                coveredModuleCount,
                providerReplaySinkCount_,
                coveredModuleCount < targetModuleCount ? 1 : 0);
        }
    }

    std::uint32_t InputRouter::ProviderKeyCode(const RE::ButtonEvent* button) noexcept
    {
        if (!button) return 0;
        const auto device = button->GetDevice();
        const auto id = button->GetIDCode();
        if (device == RE::INPUT_DEVICE::kMouse) return 256U + id;
        if (device == RE::INPUT_DEVICE::kGamepad) return SKSE::InputMap::GamepadMaskToKeycode(id);
        return id;
    }

    bool InputRouter::IsExternalNativeKey(std::uint32_t providerKeyCode) const noexcept
    {
        const auto count = std::min<std::uint32_t>(
            externalControls_.nativeKeyCount,
            static_cast<std::uint32_t>(externalControls_.nativeKeys.size()));
        for (std::uint32_t i = 0; i < count; ++i) {
            if (externalControls_.nativeKeys[i] == providerKeyCode) return true;
        }
        return false;
    }

    std::uint32_t InputRouter::ProviderNavigationTarget(std::uint32_t scanCode) const noexcept
    {
        const auto& p = externalControls_;
        if ((p.flags & CinemaAPI::V1::EXTERNAL_CONTROL_WASD_NAV_REMAP) == 0 ||
            p.nativeKeyCount < CinemaAPI::V1::kExternalNavSemanticSlots) {
            return 0;
        }

        const auto mode = providerWasdNavMode_.load(std::memory_order_acquire) ?
            ProviderWasdMode::Navigation : ProviderWasdMode::Camera;
        const auto action = ResolveProviderNavigationAction(
            scanCode, mode, p.orbitUp, p.orbitDown, p.orbitLeft, p.orbitRight, p.select);
        switch (action) {
        case ProviderNavigationAction::Up:
            return p.nativeKeys[CinemaAPI::V1::kExternalNavUpSlot];
        case ProviderNavigationAction::Down:
            return p.nativeKeys[CinemaAPI::V1::kExternalNavDownSlot];
        case ProviderNavigationAction::Left:
            return p.nativeKeys[CinemaAPI::V1::kExternalNavLeftSlot];
        case ProviderNavigationAction::Right:
            return p.nativeKeys[CinemaAPI::V1::kExternalNavRightSlot];
        case ProviderNavigationAction::Select:
            return p.nativeKeys[CinemaAPI::V1::kExternalNavYesSlot];
        case ProviderNavigationAction::None:
            return 0;
        }
        return 0;
    }

    bool InputRouter::DispatchProviderNavigationSynthetic(
        std::uint32_t providerKeyCode,
        bool pressed,
        const char* action,
        const char* source) noexcept
    {
        if (providerKeyCode == 0 || providerKeyCode >= 282 ||
            !providerNativeReplayActive_.load(std::memory_order_acquire)) {
            return false;
        }
        if (pressed && Cinema::Control::ProviderEditorInputHeld()) {
            spdlog::info("M1_INPUT providerNavReplay action={} target={} source={} result=HELD_BY_POSE_EDITOR",
                action ? action : "UNKNOWN", providerKeyCode, source ? source : "UNKNOWN");
            return false;
        }
        if (providerReplaySinkCount_ == 0) {
            providerReplayRefreshRequested_.store(true, std::memory_order_release);
            spdlog::warn(
                "M1_INPUT providerNavReplay action={} edge={} target={} source={} result=NO_PROVIDER_SINK refresh=REQUESTED",
                action ? action : "UNKNOWN", pressed ? "DOWN" : "UP", providerKeyCode,
                source ? source : "UNKNOWN");
            return false;
        }

        RE::INPUT_DEVICE device = RE::INPUT_DEVICE::kKeyboard;
        std::uint32_t idCode = providerKeyCode;
        if (providerKeyCode >= 256 && providerKeyCode < 266) {
            device = RE::INPUT_DEVICE::kMouse;
            idCode = providerKeyCode - 256;
        } else if (providerKeyCode >= 266) {
            device = RE::INPUT_DEVICE::kGamepad;
            idCode = SKSE::InputMap::GamepadKeycodeToMask(providerKeyCode);
            if (idCode == 0) {
                spdlog::warn(
                    "M1_INPUT providerNavReplay action={} edge={} target={} source={} result=INVALID_GAMEPAD_CODE",
                    action ? action : "UNKNOWN", pressed ? "DOWN" : "UP", providerKeyCode,
                    source ? source : "UNKNOWN");
                return false;
            }
        }

        const auto buttonState = ProviderSyntheticButtonStateFor(pressed);
        auto* synthetic = RE::ButtonEvent::Create(
            device, RE::BSFixedString{}, idCode, buttonState.value, buttonState.heldDuration);
        if (!synthetic) {
            spdlog::error(
                "M1_INPUT providerNavReplay action={} edge={} target={} source={} result=ALLOC_FAILED",
                action ? action : "UNKNOWN", pressed ? "DOWN" : "UP", providerKeyCode,
                source ? source : "UNKNOWN");
            return false;
        }

        RE::InputEvent* head = synthetic;
        for (std::size_t i = 0; i < providerReplaySinkCount_; ++i) {
            if (auto* sink = providerReplaySinks_[i]) {
                (void)sink->ProcessEvent(&head, nullptr);
            }
        }
        synthetic->~ButtonEvent();
        RE::free(synthetic);

        spdlog::info(
            "M1_INPUT providerNavReplay action={} edge={} target={} source={} sinks={} wasdMode={}",
            action ? action : "UNKNOWN", pressed ? "DOWN" : "UP", providerKeyCode,
            source ? source : "UNKNOWN", providerReplaySinkCount_,
            providerWasdNavMode_.load(std::memory_order_acquire) ? "OSTIM_NAV" : "CAMERA");
        return true;
    }

    void InputRouter::ReleaseProviderNavigationSyntheticIfUp(
        std::atomic_bool& physicalLatch,
        std::atomic<std::uint32_t>& syntheticTarget,
        bool physicalDown,
        const char* action,
        const char* source) noexcept
    {
        if (physicalDown) return;
        (void)ReleaseProviderPhysicalPressIfUp(physicalLatch, false);

        // exchange(0) makes ButtonEvent UP and physical-fallback UP mutually
        // exclusive. If dispatch cannot start (e.g. sink refresh gap), restore the
        // target so a later safe tick can retry the release.
        const auto target = syntheticTarget.exchange(0, std::memory_order_acq_rel);
        if (target == 0) return;
        if (!DispatchProviderNavigationSynthetic(target, false, action, source)) {
            std::uint32_t expected = 0;
            (void)syntheticTarget.compare_exchange_strong(
                expected, target, std::memory_order_acq_rel, std::memory_order_acquire);
        }
    }

    void InputRouter::ForceReleaseProviderNavigationSynthetic(
        std::atomic_bool& physicalLatch,
        std::atomic<std::uint32_t>& syntheticTarget,
        const char* action,
        const char* source) noexcept
    {
        physicalLatch.store(false, std::memory_order_release);
        const auto target = syntheticTarget.exchange(0, std::memory_order_acq_rel);
        if (target == 0) return;
        if (!DispatchProviderNavigationSynthetic(target, false, action, source)) {
            // A forced lifecycle boundary cannot safely keep a stale target after
            // the provider mapping/sinks are about to change. Log the inability to
            // close, but retire local ownership so the next scene starts clean.
            spdlog::warn(
                "M1_INPUT providerNavReplay action={} edge=UP target={} source={} result=FORCED_RELEASE_UNDELIVERED localState=RETIRED",
                action ? action : "UNKNOWN", target, source ? source : "UNKNOWN");
        }
    }

    void InputRouter::ForceReleaseProviderDirectionalNavigation(const char* source) noexcept
    {
        static constexpr std::array<const char*, 4> names{ "UP", "DOWN", "LEFT", "RIGHT" };
        for (std::size_t i = 0; i < providerNavDirectionHeld_.size(); ++i) {
            ForceReleaseProviderNavigationSynthetic(
                providerNavDirectionHeld_[i], providerNavSyntheticTargets_[i], names[i], source);
        }
    }

    void InputRouter::ForceReleaseAllProviderNavigation(const char* source) noexcept
    {
        ForceReleaseProviderDirectionalNavigation(source);
        ForceReleaseProviderNavigationSynthetic(
            providerSelectHeld_, providerSelectSyntheticTarget_, "SELECT", source);
    }

    void InputRouter::SetProviderWasdNavigationMode(bool navigation, const char* source) noexcept
    {
        const bool previous = providerWasdNavMode_.load(std::memory_order_acquire);
        if (previous == navigation) return;

        // Leaving navigation retires every synthetic directional DOWN first, even
        // if the physical W/A/S/D key remains held. When entering navigation, held
        // physical keys seed the latch so they cannot become a surprise navigation
        // click until the user releases and presses again.
        if (previous && !navigation) {
            ForceReleaseProviderDirectionalNavigation("WASD_MODE_EXIT");
        }
        providerWasdNavMode_.store(navigation, std::memory_order_release);
        if (navigation) {
            providerNavDirectionHeld_[0].store(IsScanCodeDown(externalControls_.orbitUp), std::memory_order_release);
            providerNavDirectionHeld_[1].store(IsScanCodeDown(externalControls_.orbitDown), std::memory_order_release);
            providerNavDirectionHeld_[2].store(IsScanCodeDown(externalControls_.orbitLeft), std::memory_order_release);
            providerNavDirectionHeld_[3].store(IsScanCodeDown(externalControls_.orbitRight), std::memory_order_release);
            for (auto& target : providerNavSyntheticTargets_) target.store(0, std::memory_order_release);
        }
        ClearTransient();
        spdlog::info(
            "M1_INPUT providerWASDMode from={} to={} toggle=TAB scan={} source={} mouseCamera=RETAINED select=F syntheticDirectionalLifecycle=CLOSED_ON_EXIT",
            previous ? "OSTIM_NAV" : "CAMERA", navigation ? "OSTIM_NAV" : "CAMERA",
            kProviderWasdModeToggleScanCode, source ? source : "UNKNOWN");
    }

    bool InputRouter::IsCinemaOwnedKeyboardKey(std::uint32_t code) const noexcept
    {
        const bool active = sessionActive_.load(std::memory_order_acquire);
        const bool pointer = pointerMode_.load(std::memory_order_acquire);
        const auto mode = mode_.load(std::memory_order_acquire);
        const auto& settings = Cinema::Settings::SettingsStore::GetSingleton();
        if (active && DialogueTextCapture()) return true;
        if(DopeShortcutOwned(code,active,pointer,PoseCtrlDown()))return true;

        // Cinema ownership wins before any provider replay. WorldPause is a
        // chord exception: its base key (Space by default) is not Cinema-owned
        // unless the configured modifier is physically held. This preserves
        // OCinema Space=Auto/Manual while Shift+Space remains Cinema Pause.
        const auto pauseKey = settings.ScanCode(Cinema::Settings::LogicalAction::WorldPause);
        const auto pauseModifier = settings.ScanCode(Cinema::Settings::LogicalAction::WorldPauseModifier);
        if (active && code == pauseKey && IsScanCodeDown(pauseModifier)) return true;

        for (const auto& descriptor : Cinema::Settings::kActions) {
            if (descriptor.action == Cinema::Settings::LogicalAction::WorldPause) continue;
            if (settings.ScanCode(descriptor.action) == code &&
                OwnsKeyboardAction(descriptor.action, active, pointer, mode)) {
                return true;
            }
        }

        if (!active || !externalControlsActive_.load(std::memory_order_acquire)) return false;
        const auto& p = externalControls_;
        if (code == kProviderWasdModeToggleScanCode ||
            (p.select != 0 && code == p.select) ||
            (p.freeCamToggle != 0 && code == p.freeCamToggle)) {
            return true;
        }

        if (providerWasdNavMode_.load(std::memory_order_acquire)) {
            const auto ownsNavSource = [code](std::uint32_t key) noexcept { return key != 0 && code == key; };
            if (ownsNavSource(p.orbitUp) || ownsNavSource(p.orbitDown) ||
                ownsNavSource(p.orbitLeft) || ownsNavSource(p.orbitRight)) {
                return true;
            }
        }

        if (IsOrbitFamily(mode)) {
            const auto owns = [code](std::uint32_t key) noexcept { return key != 0 && code == key; };
            // BF26C: mouse-first Orbit remains available, but OCinema's original
            // left-hand WASD camera profile is restored as an additive input
            // layer. Modifiers are sampled physically; the base camera keys are
            // claimed here so they cannot leak into Vanilla/mod hotkeys.
            return owns(p.orbitUp) || owns(p.orbitDown) || owns(p.orbitLeft) || owns(p.orbitRight) ||
                owns(p.rollLeft) || owns(p.rollRight);
        }
        return false;
    }

    namespace
    {
        bool PoseDopeSheetOwnsCursor() noexcept
        {
            const auto* cursor = RE::MenuCursor::GetSingleton();
            return cursor && UI::PoseDopeSheet::OwnsPointer(UI::OverlayInputX(cursor->cursorPosX,cursor->screenWidthX),UI::OverlayInputY(cursor->cursorPosY,cursor->screenWidthY),cursor->screenWidthX,cursor->screenWidthY);
        }
    }

    bool InputRouter::WorldEditorUiDockOwnsCursor() const noexcept
    {
        if (PoseDopeSheetOwnsCursor()) return true;
        const auto mask = worldEditorUiDockMask_.load(std::memory_order_acquire);
        if (mask == 0U) return false;

        auto* cursor = RE::MenuCursor::GetSingleton();
        if (!cursor) return false;
        const float width = cursor->screenWidthX;
        const float cursorX = cursor->cursorPosX;
        if (!std::isfinite(width) || !std::isfinite(cursorX) || width < 16.0F)
            return false;

        const int owned=Cinema::UI::OverlayOwnsPointer(cursorX,cursor->cursorPosY,width,cursor->screenWidthY,mask);
        if(owned>=0)return owned!=0;
        const float nx = std::clamp(cursorX / width, 0.0F, 1.0F);
        constexpr float kLeftDockMaxX = (28.0F + 370.0F) / 1920.0F;
        constexpr float kRightDockMinX = 1522.0F / 1920.0F;
        const bool leftOwned = (mask & 0x1U) != 0U && nx <= kLeftDockMaxX;
        const bool rightOwned = (mask & 0x2U) != 0U && nx >= kRightDockMinX;
        return leftOwned || rightOwned;
    }

    bool InputRouter::GateActive() const noexcept
    {
        return ExclusiveSessionGate(
            sessionActive_.load(std::memory_order_acquire),
            exclusiveOpeningEdge_.load(std::memory_order_acquire));
    }

    bool InputRouter::OwnsPhysicalInput() const noexcept
    {
        return GateActive();
    }

    void InputRouter::CancelPendingStandaloneOpening() noexcept
    {
        if (sessionActive_.load(std::memory_order_acquire)) return;
        exclusiveOpeningEdge_.store(false, std::memory_order_release);
        HotkeyQuarantine::GetSingleton().SetActive(false);
        (void)InputDispatchFirewall::GetSingleton().SetActive(false);
        spdlog::info("QSI21_OPEN_GUARD pendingOpen=ABORTED provisionalInputClaims=RELEASED worldMenuState=NOT_READY");
    }

    bool InputRouter::ContainsStandaloneOpeningEdge(RE::InputEvent* const* events) const noexcept
    {
        if (!CinemaInputFocused()) return false;
        if (!events || sessionActive_.load(std::memory_order_acquire)) return false;
        const auto toggle = Cinema::Settings::SettingsStore::GetSingleton().ScanCode(
            Cinema::Settings::LogicalAction::ToggleStandalone);
        if (toggle == 0) return false;

        for (auto* event = *events; event; event = event->next) {
            auto* button = event->AsButtonEvent();
            if (!button || !button->IsDown()) continue;
            const auto device = button->GetDevice();
            if ((device == RE::INPUT_DEVICE::kKeyboard || device == RE::INPUT_DEVICE::kVirtualKeyboard) &&
                button->GetIDCode() == toggle) {
                // QSI22: don't reinterpret a held key as a NEW opening press
                // after Map/Inventory closes. Require release then press.
                const auto index = static_cast<std::size_t>(
                    Cinema::Settings::LogicalAction::ToggleStandalone);
                if (heldEdges_[index].load(std::memory_order_acquire)) return false;
                // Probe UI ONLY on the physical opening key, never for all
                // idle keyboard/mouse events. Rejected keys stay native.
                return WorldOnlyCinemaOpenPolicy::Probe() == WorldOpeningBlock::None;
            }
        }
        return false;
    }

    bool InputRouter::IsScanCodeDown(std::uint32_t code) noexcept
    {
        if (focusNeedsRelease.load()) return false;
        if (code == 0 || code > 255) return false;
        const auto mapped = (code & 0x80U) ? (0xE000U | (code & 0x7FU)) : code;
        const auto vk = ::MapVirtualKeyW(mapped, MAPVK_VSC_TO_VK_EX);
        return vk != 0 && (::GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0;
    }

    void InputRouter::SuppressVanillaUserEvent(RE::ButtonEvent* button) noexcept
    {
        if (!button) return;

        // NEVER rewrite idCode to an invalid/sentinel value. InputEvent objects
        // are shared with other SKSE sinks. A downstream mod can legitimately
        // use -1/0xFFFFFFFF as its "unbound" sentinel; fabricating that raw
        // code can make an unrelated hotkey appear pressed. Keep the physical
        // scan code intact and suppress only the vanilla mapped userEvent.
        button->userEvent = RE::BSFixedString{};
    }

    bool InputRouter::Submit(Cinema::Core::CommandKind kind, std::uint64_t arg0, std::uint64_t arg1) noexcept
    {
        Cinema::Core::Command command{};
        command.kind = kind;
        command.arg0 = arg0;
        command.arg1 = arg1;
        Cinema::Core::CommandTicket ticket{};
        if (Cinema::Runtime::MainThreadEventPump::GetSingleton().CommandInbox().Submit(command, ticket) != Cinema::Core::CommandSubmitResult::Accepted) {
            spdlog::warn("M1_INPUT command dropped kind={} queueFull=1", static_cast<unsigned>(kind));
            return false;
        }
        return true;
    }

    void InputRouter::HandleKeyboard(RE::ButtonEvent* button, std::uint32_t code, bool down) noexcept
    {
        auto& settings = Cinema::Settings::SettingsStore::GetSingleton();
        const bool active = sessionActive_.load(std::memory_order_acquire);
        // QSI21: while Map/Inventory/MCM or any other UI owns input,
        // the opening hotkey is NOT a Cinema-owned event. Leave the original
        // ButtonEvent/userEvent untouched for the native input callchain.
        if (!active && code == settings.ScanCode(Cinema::Settings::LogicalAction::ToggleStandalone)) {
            const auto openingStatus = WorldOnlyCinemaOpenPolicy::Probe();
            if (openingStatus != WorldOpeningBlock::None) {
                const bool wasHeld = heldEdges_[static_cast<std::size_t>(
                    Cinema::Settings::LogicalAction::ToggleStandalone)]
                    .exchange(down, std::memory_order_acq_rel);
                // One diagnostic per real key press, not dozens of repeated
                // ButtonEvent::IsDown samples while the key is held.
                if (down && !wasHeld) {
                    spdlog::info("QSI22_OPEN_GUARD hotkey=IGNORED reason={} nativeButton=UNMODIFIED",
                        WorldOnlyCinemaOpenPolicy::Name(openingStatus));
                }
                return;
            }
        }
        const bool consoleOpen = active && IsConsoleOpen();
        const bool pointer = pointerMode_.load(std::memory_order_acquire);
        const auto mode = mode_.load(std::memory_order_acquire);
        const bool externalProvider = active && externalControlsActive_.load(std::memory_order_acquire);
        const bool cinemaOwnedKey = IsCinemaOwnedKeyboardKey(code);
        const bool providerNativeKey = externalProvider && !cinemaOwnedKey &&
            IsExternalNativeKey(ProviderKeyCode(button));

        if (externalProvider && down && !consoleOpen) {
            const auto sample = providerKeyTraceCount_.fetch_add(1, std::memory_order_relaxed) + 1;
            if (sample <= kProviderKeyTraceLimit) {
                const char* route = cinemaOwnedKey ? "CINEMA" : (providerNativeKey ? "PROVIDER" : "BLOCKED");
                spdlog::info(
                    "M1_INPUT providerKeyEdge sample={} scan={} providerCode={} route={} cinemaOwned={} nativeKey={} sinks={} coverage={}/{} mode={} pointer={}",
                    sample, code, ProviderKeyCode(button), route, cinemaOwnedKey ? 1 : 0, providerNativeKey ? 1 : 0,
                    providerReplaySinkCount_, providerReplayCoveredModuleCount_, providerReplayTargetModuleCount_,
                    static_cast<unsigned>(mode), pointer ? 1 : 0);
            }
        }

        // While Console is open, Cinema hotkeys and provider-native replay are
        // suspended. The raw keyboard + CharEvent stream is privately replayed
        // to MenuControls by DispatchExclusiveVanilla.
        if (consoleOpen && code != kConsoleScanCode) return;
        if (active && !consoleOpen && DialogueTextCapture()) {
            // Editing receives physical scan/CharEvent privately. No Cinema
            // hotkey or provider action is executed while this field owns keys.
            if (code == 0x01 && button->IsDown()) dialogueTextFinishRequested_.store(true, std::memory_order_release);
            SuppressVanillaUserEvent(button);
            return;
        }

        const auto rebind = rebind_.load(std::memory_order_acquire);
        if (rebind != Cinema::Settings::LogicalAction::Count) {
            if (down) {
                rebind_.store(Cinema::Settings::LogicalAction::Count, std::memory_order_release);
                (void)Submit(Cinema::Core::CommandKind::RebindCaptured, static_cast<std::uint64_t>(rebind), code);
            }
            SuppressVanillaUserEvent(button);
            return;
        }

        // Dope Sheet polls physical G/Ctrl+C/V/D/Delete itself. Claim that
        // complete key lifecycle here before generic single-letter commands,
        // provider replay, or the native gameplay chain can see it.
        if(!consoleOpen&&DopeShortcutOwned(code,active,pointer,PoseCtrlDown())){
            const bool was=g_dopeShortcutHeld[code].exchange(down,std::memory_order_acq_rel);
            for(const auto& descriptor:Cinema::Settings::kActions)
                if(settings.ScanCode(descriptor.action)==code)
                    heldEdges_[static_cast<std::size_t>(descriptor.action)].store(
                        descriptor.action==Cinema::Settings::LogicalAction::ToggleAutoOrbit &&
                        (down || IsScanCodeDown(code)),std::memory_order_release);
            if(down&&!was)spdlog::info("M1_INPUT dopeShortcut=CLAIMED scan={} owner=DOPE_SHEET gameplay=BLOCKED",code);
            SuppressVanillaUserEvent(button);
            return;
        }

        bool suppressVanilla = false;
        const bool externalOrbit = active && IsOrbitFamily(mode) &&
            externalControlsActive_.load(std::memory_order_acquire);

        // Cinema owns arbitration first. Provider-native replay is only a
        // private exception for keys that Cinema did not claim. Therefore a
        // conflict such as F can never execute both Cinema and OStim/Prism.
        if (cinemaOwnedKey) suppressVanilla = true;
        if (providerNativeKey) suppressVanilla = true;

        // Shift+Space is owned by Cinema core for global world pause. OCinema
        // also owns unmodified Space as its Auto/Manual convenience helper; the
        // chord check below keeps those semantics mutually exclusive. Native
        // OStim controls are replayed privately to OStim itself.
        const auto pauseKey = settings.ScanCode(Cinema::Settings::LogicalAction::WorldPause);
        const auto pauseModifier = settings.ScanCode(Cinema::Settings::LogicalAction::WorldPauseModifier);
        const bool pauseModifierDown = IsScanCodeDown(pauseModifier);
        if (active && !providerNativeKey && code == pauseKey && pauseModifierDown) {
            const auto index = static_cast<std::size_t>(Cinema::Settings::LogicalAction::WorldPause);
            const bool was = heldEdges_[index].exchange(down, std::memory_order_acq_rel);
            suppressVanilla = true;
            if (down && !was) {
                (void)Submit(Cinema::Core::CommandKind::ToggleWorldPause);
            }
        }

        if (externalProvider) {
            const auto& p = externalControls_;

            // OStim's configured FreeCam key is a camera semantic, not animation
            // navigation. Cinema owns the TFC host, so map it to Cinema FREE /
            // ORBIT instead of replaying it to OStim's native TFC toggle.
            if (p.freeCamToggle != 0 && ProviderKeyCode(button) == p.freeCamToggle) {
                const bool was = providerFreeHeld_.exchange(down, std::memory_order_acq_rel);
                suppressVanilla = true;
                if (down && !was) {
                    (void)Submit(mode == Cinema::Camera::CameraModeKind::ExternalFree ?
                        Cinema::Core::CommandKind::SetModeOrbit :
                        Cinema::Core::CommandKind::SetModeExternalFree);
                }
            }

            // Optional OCinema helper: Space = Auto/Manual. Shift+Space is
            // reserved for Cinema global World Pause and must never double-fire.
            if (p.toggleAuto != 0 && code == p.toggleAuto && !pauseModifierDown) {
                const bool was = providerAutoHeld_.exchange(down, std::memory_order_acq_rel);
                suppressVanilla = true;
                if (down && !was) (void)Submit(Cinema::Core::CommandKind::ProviderAutoToggle);
            }

            // BF26F: TAB switches only the left-hand WASD semantic. Mouse camera,
            // Q/E Roll, Space Auto/Manual and F Select remain independent.
            if (code == kProviderWasdModeToggleScanCode) {
                suppressVanilla = true;
                if (button->IsDown()) {
                    if (TryClaimProviderPhysicalPress(providerWasdModeToggleHeld_)) {
                        SetProviderWasdNavigationMode(
                            !providerWasdNavMode_.load(std::memory_order_acquire),
                            "BUTTON_EDGE");
                    }
                } else {
                    (void)ReleaseProviderPhysicalPressIfUp(
                        providerWasdModeToggleHeld_, IsScanCodeDown(kProviderWasdModeToggleScanCode));
                }
            }

            const auto navMode = providerWasdNavMode_.load(std::memory_order_acquire) ?
                ProviderWasdMode::Navigation : ProviderWasdMode::Camera;
            const auto navAction = ResolveProviderNavigationAction(
                code, navMode, p.orbitUp, p.orbitDown, p.orbitLeft, p.orbitRight, p.select);
            if (navAction != ProviderNavigationAction::None) {
                suppressVanilla = true;

                std::atomic_bool* held = nullptr;
                std::atomic<std::uint32_t>* syntheticTarget = nullptr;
                const char* actionName = "UNKNOWN";
                switch (navAction) {
                case ProviderNavigationAction::Up:
                    held = &providerNavDirectionHeld_[0]; syntheticTarget = &providerNavSyntheticTargets_[0]; actionName = "UP"; break;
                case ProviderNavigationAction::Down:
                    held = &providerNavDirectionHeld_[1]; syntheticTarget = &providerNavSyntheticTargets_[1]; actionName = "DOWN"; break;
                case ProviderNavigationAction::Left:
                    held = &providerNavDirectionHeld_[2]; syntheticTarget = &providerNavSyntheticTargets_[2]; actionName = "LEFT"; break;
                case ProviderNavigationAction::Right:
                    held = &providerNavDirectionHeld_[3]; syntheticTarget = &providerNavSyntheticTargets_[3]; actionName = "RIGHT"; break;
                case ProviderNavigationAction::Select:
                    held = &providerSelectHeld_; syntheticTarget = &providerSelectSyntheticTarget_; actionName = "SELECT"; break;
                case ProviderNavigationAction::None:
                    break;
                }

                if (held && syntheticTarget) {
                    if (button->IsDown()) {
                        if (TryClaimProviderPhysicalPress(*held)) {
                            const auto target = ProviderNavigationTarget(code);
                            if (DispatchProviderNavigationSynthetic(
                                    target, true, actionName, "BUTTON_EDGE")) {
                                syntheticTarget->store(target, std::memory_order_release);
                            }
                        }
                    } else {
                        // A stale/early producer-side UP must not release the
                        // shared press while the real keyboard key is still DOWN.
                        ReleaseProviderNavigationSyntheticIfUp(
                            *held, *syntheticTarget, IsScanCodeDown(code), actionName, "BUTTON_EDGE");
                    }
                }
            }
        }

        if (externalOrbit) {
            const auto& p = externalControls_;
            const auto owns = [code](std::uint32_t key) noexcept { return key != 0 && code == key; };
            // BF26C restores the provider left-hand camera layer in addition to
            // RMB/MMB/wheel. Base WASD and Q/E are Cinema-owned while Orbit is
            // active; Shift/Alt only modify those keys and remain chord state.
            suppressVanilla = suppressVanilla || owns(p.orbitUp) || owns(p.orbitDown) ||
                owns(p.orbitLeft) || owns(p.orbitRight) || owns(p.rollLeft) || owns(p.rollRight);
        }

        for (const auto& descriptor : Cinema::Settings::kActions) {
            if (providerNativeKey || settings.ScanCode(descriptor.action) != code) continue;

            const auto index = static_cast<std::size_t>(descriptor.action);
            const bool orbitAction = descriptor.action == Cinema::Settings::LogicalAction::ToggleAutoOrbit;
            // A producer-side UP must not rearm Auto Orbit while the physical key is held.
            const bool edgeDown = down || (orbitAction && IsScanCodeDown(code));
            const bool was = heldEdges_[index].exchange(edgeDown, std::memory_order_acq_rel);
            suppressVanilla = suppressVanilla || OwnsKeyboardAction(descriptor.action, active, pointer, mode);

            switch (descriptor.action) {
            case Cinema::Settings::LogicalAction::ToggleStandalone:
                // The exact opening key must also be exclusive. Arm the gate
                // immediately, before the main-thread command is committed, so
                // another mod bound to the same physical key cannot fire on the
                // frame that Cinema opens.
                if (down && !was) {
                    if (!active) {
                        // The open guard is deliberately skipped on a close
                        // command. Never trap an existing Cinema session.
                        const auto worldStatus = WorldOnlyCinemaOpenPolicy::Probe();
                        if (worldStatus != WorldOpeningBlock::None) {
                            spdlog::info("QSI21_OPEN_GUARD input=DENIED reason={} quarantineNotArmed=1 commandQueued=0",
                                WorldOnlyCinemaOpenPolicy::Name(worldStatus));
                            break;
                        }
                    }
                    if (!Cinema::Control::WorldTeleportArrivalPolicy::CanOpenCinema(
                         Cinema::Control::WorldTeleportTransfer::GetSingleton().Pending(),active)) {
                        spdlog::info("M3_TP8 input=OPEN_BLOCKED reason=TELEPORT_TRANSACTION_PENDING quarantineNotArmed=1");
                        break;
                    }
                    if (Submit(Cinema::Core::CommandKind::ToggleStandalone) && !active) {
                        // Arm both event-chain and polling quarantine on the same
                        // physical edge. A third-party DLL polling USER32 later in
                        // this frame must not see Cinema's opening hotkey.
                        HotkeyQuarantine::GetSingleton().SetActive(true);
                        exclusiveOpeningEdge_.store(true, std::memory_order_release);
                    }
                }
                break;
            case Cinema::Settings::LogicalAction::CycleGameplayControls:
                if (active && down && !was) (void)Submit(Cinema::Core::CommandKind::CycleGameplayControls);
                break;
            case Cinema::Settings::LogicalAction::TogglePointerCamera:
                if (active && down && !was) (void)Submit(Cinema::Core::CommandKind::TogglePointerCamera);
                break;
            case Cinema::Settings::LogicalAction::ToggleUiVisibility:
                if (active && down && !was) (void)Submit(Cinema::Core::CommandKind::ToggleUiVisibility);
                break;
            case Cinema::Settings::LogicalAction::VanillaUiVisibility:
                if (active && down && !was) (void)Submit(Cinema::Core::CommandKind::ToggleVanillaUiVisibility);
                break;
            case Cinema::Settings::LogicalAction::ModsUiVisibility:
                if (active && down && !was) (void)Submit(Cinema::Core::CommandKind::ToggleModsUiVisibility);
                break;
            case Cinema::Settings::LogicalAction::CleanView:
                if (active && down && !was) (void)Submit(Cinema::Core::CommandKind::ToggleCleanView);
                break;
            case Cinema::Settings::LogicalAction::ToggleAutoOrbit:
                // Plain key only. Keep the physical latch even for rejected chords.
                if (active && down && !was && button->IsDown()) {
                    const bool modified = IsScanCodeDown(0x2A) || IsScanCodeDown(0x36) ||
                        IsScanCodeDown(0x1D) || IsScanCodeDown(0x9D) ||
                        IsScanCodeDown(0x38) || IsScanCodeDown(0xB8);
                    const bool accepted = !modified && Submit(Cinema::Core::CommandKind::ToggleAutoOrbit);
                    spdlog::info("M1_INPUT autoOrbitEdge scan={} modified={} accepted={}", code, modified, accepted);
                }
                break;
            case Cinema::Settings::LogicalAction::ToggleSlowMotion:
                if (active && down && !was) (void)Submit(Cinema::Core::CommandKind::ToggleSlowMotion);
                break;
            case Cinema::Settings::LogicalAction::WorldPause:
            case Cinema::Settings::LogicalAction::WorldPauseModifier:
                // WorldPause is handled above as a chord so an unmodified Space
                // remains available to an external provider such as OCinema.
                break;
            case Cinema::Settings::LogicalAction::RollLeft:
            case Cinema::Settings::LogicalAction::RollRight:
                if (active && was != down) {
                    spdlog::info(
                        "M1_ANIMCAM_INPUT action={} down={} scan={} source=BUTTON_EDGE",
                        descriptor.action == Cinema::Settings::LogicalAction::RollLeft ? "ROLL_LEFT" : "ROLL_RIGHT",
                        down ? 1 : 0, code);
                }
                break;
            case Cinema::Settings::LogicalAction::FovModifier:
                break;
            case Cinema::Settings::LogicalAction::DroneForward:
            case Cinema::Settings::LogicalAction::DroneBackward:
            case Cinema::Settings::LogicalAction::DroneLeft:
            case Cinema::Settings::LogicalAction::DroneRight:
            case Cinema::Settings::LogicalAction::DronePrecision:
                break;
            case Cinema::Settings::LogicalAction::ToggleFirstPerson:
                if (active && down && !was) {
                    (void)Submit(Cinema::Core::CommandKind::SetModeFirstPerson);
                    spdlog::info("M1_POV_PLAYER_INPUT hotkey=SUBMITTED action=TOGGLE_PLAYER_POV");
                }
                break;
            case Cinema::Settings::LogicalAction::Count:
                break;
            }
        }

        // Cinema owns the Vanilla menu/utility layer for the full Standalone
        // session. Inventory, Magic/Stats, Favorites, Tween, Journal, Map, Wait,
        // Console, save/load shortcuts, etc. must not open on top of an active
        // camera session because closing those menus can leave TFC/input state
        // stuck. Movement and combat are the only pass-through domains and only
        // when the C-cycle explicitly unlocks them. Raw idCode is NEVER changed;
        // unrelated InputEvent sinks are stopped after the Vanilla whitelist.
        if (active && !IsConsoleKey(button) && !IsConsoleOpen()) {
            const auto gameplayEvent = ResolveGameplayUserEvent(button);
            const auto& leases = Cinema::Control::ControlLeaseManager::GetSingleton();
            if (!gameplayEvent.empty()) {
                if (IsMovementEvent(gameplayEvent)) {
                    suppressVanilla = suppressVanilla || leases.MovementLocked();
                } else if (IsCombatEvent(gameplayEvent)) {
                    suppressVanilla = suppressVanilla || leases.CombatLocked();
                } else {
                    suppressVanilla = true;
                }
            }
        }
        // Suppress on BOTH press and release so no Vanilla action remains latched.
        if (suppressVanilla) SuppressVanillaUserEvent(button);
    }

    void InputRouter::FilterVanillaButton(RE::ButtonEvent* button) noexcept
    {
        if (!button || !GateActive()) return;
        if (IsConsoleKey(button) || IsConsoleOpen()) return;

        const auto gameplayEvent = ResolveGameplayUserEvent(button);
        if (gameplayEvent.empty()) {
            // An unmapped button must not be invented into a Vanilla action.
            // Keep raw idCode intact for Cinema's own handling, but the only
            // downstream consumers during the lease are the explicit whitelist.
            return;
        }

        const auto& leases = Cinema::Control::ControlLeaseManager::GetSingleton();
        const bool active = sessionActive_.load(std::memory_order_acquire);
        if (!active) {
            // GateActive while sessionActive=false means the Standalone opening
            // edge has been accepted but the main-thread begin has not committed
            // yet. Fail closed for that frame; default Cinema controls are LOCK.
            SuppressVanillaUserEvent(button);
            return;
        }
        if (IsMovementEvent(gameplayEvent) && AllowVanillaMovement(active, leases.MovementLocked())) return;
        if (IsCombatEvent(gameplayEvent) && AllowVanillaCombat(active, leases.CombatLocked())) return;
        SuppressVanillaUserEvent(button);
    }

    void InputRouter::DispatchExclusiveVanilla(
        RE::InputEvent* const* events,
        RE::BSTEventSource<RE::InputEvent*>* source) noexcept
    {
        if (!events || !GateActive()) return;

        // R008 still leaked raw physical input because it manually called the
        // whitelisted Vanilla sinks with the *original* event chain. A mod that
        // hooks MenuControls/PlayerControls can therefore observe ALT or another
        // hotkey even though Cinema later returns kStop to BSInputDeviceManager.
        //
        // R009 replays only a surgically filtered subset. We temporarily relink
        // selected original nodes into a private short chain, call the approved
        // Vanilla sink, then restore every next pointer before returning. No raw
        // blocked node is ever presented to MenuControls or PlayerControls.

        const bool pointer = pointerMode_.load(std::memory_order_acquire);
        const bool active = sessionActive_.load(std::memory_order_acquire);
        const auto& leases = Cinema::Control::ControlLeaseManager::GetSingleton();

        std::size_t menuReplayCount = 0;
        std::size_t playerReplayCount = 0;

        // MenuControls gets Cinema pointer traffic plus a dedicated Console
        // modal lane. R010Q replayed only keyboard ButtonEvent nodes, which was
        // enough to open/close Console but dropped CharEvent nodes used for text
        // entry. R010U replays keyboard + CharEvent + pointer traffic privately
        // to MenuControls while Console is open; the global chain still stops.
        const bool consoleOpen = IsConsoleOpen();
        if (active && !consoleOpen && DialogueTextCapture() && !DialogueTextFinishRequested()) {
            // MenuControls also runs Skyrim's menu handlers. Only Cinema's
            // movie should receive keys while a Cinema text field owns focus.
            Cinema::UI::CinemaMenu::DispatchFocusedTextInput(*events);
        }
        ScopedFilteredEventChain menuChain;
        if (!menuChain.Build(*events, [pointer, consoleOpen](RE::InputEvent* event) noexcept {
                if (event->AsCharEvent()) {
                    return AllowConsoleReplay(ConsoleReplayDomain::Character, consoleOpen);
                }
                if (auto* button = event->AsButtonEvent()) {
                    const auto device = button->GetDevice();
                    if (device == RE::INPUT_DEVICE::kKeyboard || device == RE::INPUT_DEVICE::kVirtualKeyboard) {
                        const auto domain = IsConsoleKey(button) ?
                            ConsoleReplayDomain::ToggleKey : ConsoleReplayDomain::KeyboardButton;
                        if (AllowConsoleReplay(domain, consoleOpen)) return true;
                    } else if (device == RE::INPUT_DEVICE::kMouse &&
                               AllowConsoleReplay(ConsoleReplayDomain::PointerMouse, consoleOpen)) {
                        return true;
                    }
                }
                if (event->AsMouseMoveEvent() &&
                    AllowConsoleReplay(ConsoleReplayDomain::PointerMouse, consoleOpen)) {
                    return true;
                }

                ExclusiveReplayDomain domain = ExclusiveReplayDomain::Blocked;
                if (event->AsMouseMoveEvent()) {
                    domain = ExclusiveReplayDomain::PointerMouse;
                } else if (auto* button = event->AsButtonEvent(); button && button->GetDevice() == RE::INPUT_DEVICE::kMouse) {
                    domain = ExclusiveReplayDomain::PointerMouse;
                }
                return AllowMenuReplay(domain, pointer);
            })) {
            spdlog::error("M1_INPUT filteredReplay overflow target=MenuControls failClosed=1");
        } else if (!menuChain.Empty()) {
            menuReplayCount = menuChain.Count();
            if (consoleOpen && !consoleCharReplayObserved_.load(std::memory_order_acquire)) {
                bool hasChar = false;
                for (auto* event = *events; event; event = event->next) {
                    if (event->AsCharEvent()) { hasChar = true; break; }
                }
                if (hasChar && !consoleCharReplayObserved_.exchange(true, std::memory_order_acq_rel)) {
                    spdlog::info(
                        "M1_INPUT consoleTextReplay firstChar=PASS target=MenuControls globalDownstream=STOP providerReplay=SUSPENDED cameraInput=SUSPENDED");
                }
            }
            const unsigned clickRemapped=menuChain.NormalizeMenuPointerClick(pointer,consoleOpen);
            // QSI16: keep a bounded native observation of Drone POINTER after
            // gameplay movement UNLOCK. This verifies real MenuCursor motion,
            // not just P hotkey/usesCursor state. Never modify raw mouse nodes.
            const bool traceDronePointer = pointer && !consoleOpen &&
                mode_.load(std::memory_order_acquire) == Cinema::Camera::CameraModeKind::Drone;
            auto* traceCursor = traceDronePointer ? RE::MenuCursor::GetSingleton() : nullptr;
            const float cursorBeforeX = traceCursor ? traceCursor->cursorPosX : 0.0F;
            const float cursorBeforeY = traceCursor ? traceCursor->cursorPosY : 0.0F;
            std::int32_t traceDx = 0, traceDy = 0;
            if (traceDronePointer) {
                for (auto* e = *menuChain.HeadAddress(); e; e = e->next) {
                    if (const auto* move = e->AsMouseMoveEvent()) {
                        traceDx += move->mouseInputX;
                        traceDy += move->mouseInputY;
                    }
                }
            }
            if (auto* menu = RE::MenuControls::GetSingleton()) {
                (void)menu->ProcessEvent(menuChain.HeadAddress(), source);
            }
            if (traceDronePointer && (traceDx != 0 || traceDy != 0)) {
                static std::atomic_uint32_t pointerReplayTraces{};
                const auto sample = pointerReplayTraces.fetch_add(1, std::memory_order_relaxed) + 1;
                if (sample <= 12U || sample % 120U == 0U) {
                    const auto* cm = RE::ControlMap::GetSingleton();
                    spdlog::info(
                        "QSI16_POINTER_REPLAY sample={} mode=DRONE pointer=1 nativeGameplay={} nodes={} dx={} dy={} menuEnabled={} cursorPresent={} before=({:.2f},{:.2f}) after=({:.2f},{:.2f})",
                        sample, NativeGameplayPassThroughActive() ? 1 : 0, menuReplayCount,
                        traceDx, traceDy, cm && cm->IsMenuControlsEnabled() ? 1 : 0,
                        traceCursor ? 1 : 0, cursorBeforeX, cursorBeforeY,
                        traceCursor ? traceCursor->cursorPosX : 0.0F,
                        traceCursor ? traceCursor->cursorPosY : 0.0F);
                }
            }
            if(clickRemapped){
                auto* cm=RE::ControlMap::GetSingleton();
                const bool menuEnabled=cm&&cm->IsMenuControlsEnabled();
                const auto count=exclusiveDispatchCount_.load(std::memory_order_relaxed);
                if(count<20U||count%300U==0U)
                    spdlog::info("M1_UI_POINTER_REPLAY action=CLICK_NATIVE_MAPPING restoredOriginal=1 count={} nativeMenuEnabled={} pointer={} consoleModal={} src=LMB_PRIVATE_MENU_ONLY",
                        clickRemapped,menuEnabled,pointer,consoleOpen);
            }
        }
        menuChain.Restore();

        // HF14A19R8: Movement/Combat UNLOCK no longer enters this private replay
        // function. InputDispatchFirewall forwards approved ORIGINAL gameplay
        // nodes through Skyrim before this path is considered. Therefore no
        // locomotion intent reconstruction or moveInputVec mutation is permitted
        // here. Locked gameplay domains remain absent from the private chain.
        const auto mode = mode_.load(std::memory_order_acquire);
        const bool nativePlayerPovLook = nativePlayerPovLook_.load(std::memory_order_acquire);

        // Private PlayerControls replay is now reserved for non-gameplay camera
        // input only. Movement/Combat are never reconstructed here; unlocked
        // gameplay domains already took the ORIGINAL dispatcher lane above.
        ScopedFilteredEventChain playerChain;
        if (!playerChain.Build(*events, [this, active, mode, &leases, nativePlayerPovLook](RE::InputEvent* event) noexcept {
                ExclusiveReplayDomain domain = ExclusiveReplayDomain::Blocked;
                if (event->AsMouseMoveEvent()) {
                    // HF14A16: POV mouse is always consumed by the shared angular
                    // producer, never privately replayed. NPC POV must never
                    // rotate Player while viewing another actor.
                    if (mode == Cinema::Camera::CameraModeKind::FirstPerson) return false;
                    domain = ExclusiveReplayDomain::FirstPersonLook;
                } else if (auto* stick = event->AsThumbstickEvent()) {
                    if (stick->IsRight()) {
                        if (mode == Cinema::Camera::CameraModeKind::FirstPerson && !nativePlayerPovLook) return false;
                        domain = ExclusiveReplayDomain::FirstPersonLook;
                    } else if (stick->IsLeft()) domain = ExclusiveReplayDomain::Movement;
                } else if (auto* button = event->AsButtonEvent()) {
                    // BF15 preserves BF14's hard arbitration even when gameplay
                    // domains are unlocked: a Cinema/OCinema key or an OStim
                    // native key may never be replayed a second time to Vanilla.
                    const auto device = button->GetDevice();
                    if ((device == RE::INPUT_DEVICE::kKeyboard || device == RE::INPUT_DEVICE::kVirtualKeyboard) &&
                        IsCinemaOwnedKeyboardKey(button->GetIDCode())) {
                        return false;
                    }
                    if (externalControlsActive_.load(std::memory_order_acquire) &&
                        IsExternalNativeKey(ProviderKeyCode(button))) {
                        return false;
                    }
                    const auto gameplayEvent = ResolveGameplayUserEvent(button);
                    if (IsMovementEvent(gameplayEvent)) {
                        domain = ExclusiveReplayDomain::Movement;
                    } else if (IsCombatEvent(gameplayEvent)) {
                        domain = ExclusiveReplayDomain::Combat;
                    }
                }
                if (domain == ExclusiveReplayDomain::Movement || domain == ExclusiveReplayDomain::Combat) {
                    return false;
                }
                if (mode == Cinema::Camera::CameraModeKind::FirstPerson && !nativePlayerPovLook &&
                    domain == ExclusiveReplayDomain::FirstPersonLook) {
                    return false;
                }
                return AllowPlayerReplay(domain, active, leases.MovementLocked(), leases.CombatLocked(), mode);
            })) {
            spdlog::error("M1_INPUT filteredReplay overflow target=PlayerControls failClosed=1");
        } else if (!playerChain.Empty()) {
            playerReplayCount = playerChain.Count();
            // TFC/other camera contexts may leave ButtonEvent::userEvent empty or
            // mapped to a non-gameplay context. Normalize only this private
            // PlayerControls replay lane to kGameplay, then restore the shared
            // event objects before returning to the hard-stopped global chain.
            playerChain.NormalizeGameplayButtons();
            if (auto* player = RE::PlayerControls::GetSingleton()) {
                // PlayerControls inherits several BSTEventSink specializations.
                // Select the InputEvent sink explicitly so MSVC does not see an
                // ambiguous ProcessEvent member across the other event-sink bases.
                auto* inputSink = static_cast<RE::BSTEventSink<RE::InputEvent*>*>(player);

                (void)inputSink->ProcessEvent(playerChain.HeadAddress(), source);
            }
        }
        playerChain.Restore();

        // HF14A19R8: no synthetic movement release reconciliation. Skyrim
        // receives the original key-up through the same native gameplay lane.

        const auto count = exclusiveDispatchCount_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (count == 1) {
            spdlog::info(
                "M1_INPUT exclusiveGateway firstDispatch=1 downstream=STOP replay=FILTERED_ONLY originalChainForwarded=0 menuNodes={} playerNodes={}",
                menuReplayCount,
                playerReplayCount);
        }
    }

    void InputRouter::DispatchExternalProviderNative(
        RE::InputEvent* const* events,
        RE::BSTEventSource<RE::InputEvent*>* source) noexcept
    {
        if (!events || !GateActive() || IsConsoleOpen() ||
            !NativeModalMenu().empty() || BtsEditorMenuOpen() ||
            !providerNativeReplayActive_.load(std::memory_order_acquire)) {
            return;
        }

        if (providerReplayTargetModuleCount_ == 0 ||
            providerReplayCoveredModuleCount_ < providerReplayTargetModuleCount_) {
            // BSInputDeviceManager is notifying here, so never rescan in-place.
            // Ask the next safe runtime tick to pick up late provider UI sinks.
            providerReplayRefreshRequested_.store(true, std::memory_order_release);
        }
        if (providerReplaySinkCount_ == 0) return;

        // R010D: provider-native controls are replayed ONLY to the provider's
        // own InputEvent sink(s), identified by module ownership. The original
        // event chain is never forwarded and Cinema still returns kStop to the
        // global BSInputDeviceManager dispatch, preserving the R009 isolation
        // guarantee for every other mod and Vanilla sink.
        ScopedFilteredEventChain providerChain;
        if (!providerChain.Build(*events, [this](RE::InputEvent* event) noexcept {
                auto* button = event->AsButtonEvent();
                if (!button || !IsExternalNativeKey(ProviderKeyCode(button))) return false;
                // Pose Editor owns the provider scene: no provider key presses reach
                // OStim/Prism. Releases still pass so OStim never keeps a stuck key.
                if (Cinema::Control::ProviderEditorInputHeld() && button->Value() > 0.0F) return false; // F3l R19: every release
                if ((button->GetDevice() == RE::INPUT_DEVICE::kKeyboard ||
                     button->GetDevice() == RE::INPUT_DEVICE::kVirtualKeyboard) &&
                    IsCinemaOwnedKeyboardKey(button->GetIDCode())) {
                    return false;
                }
                return true;
            })) {
            spdlog::error("M1_INPUT providerNativeReplay overflow failClosed=1");
            return;
        }
        if (providerChain.Empty()) return;

        const auto replayNodes = providerChain.Count();
        for (std::size_t i = 0; i < providerReplaySinkCount_; ++i) {
            if (auto* sink = providerReplaySinks_[i]) {
                (void)sink->ProcessEvent(providerChain.HeadAddress(), source);
            }
        }
        providerChain.Restore();

        const auto count = providerReplayDispatchCount_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (count == 1) {
            auto* firstEvent = *providerChain.HeadAddress();
            auto* firstButton = firstEvent ? firstEvent->AsButtonEvent() : nullptr;
            spdlog::info(
                "M1_INPUT providerNativeReplay firstDispatch=1 modules='{}' sinks={} nodes={} firstKey={} device={} originalChainForwarded=0 globalDownstream=STOP",
                externalControls_.nativeSinkModule.data(), providerReplaySinkCount_, replayNodes,
                firstButton ? ProviderKeyCode(firstButton) : 0U,
                firstButton ? static_cast<unsigned>(firstButton->GetDevice()) : 0U);
        }
    }

    RE::BSEventNotifyControl InputRouter::ProcessEvent(
        RE::InputEvent* const* events,
        RE::BSTEventSource<RE::InputEvent*>* source)
    {
        if (!events) return RE::BSEventNotifyControl::kContinue;
        // During HF14A19 native POV forwarding this sink is encountered again
        // through either the preserved gameplay callchain or the proven direct
        // look sink route. Do not double-handle Cinema edges; simply continue so
        // the approved original physical event nodes reach Vanilla once.
        if (Cinema::Input::InputDispatchFirewall::NativePovForwarding()) {
            return RE::BSEventNotifyControl::kContinue;
        }
        if (!CinemaInputFocused())
            return RE::BSEventNotifyControl::kContinue;
        const bool active = sessionActive_.load(std::memory_order_acquire);
        const bool pointer = pointerMode_.load(std::memory_order_acquire);
        const auto mode = mode_.load(std::memory_order_acquire);
        const bool externalProvider = active && externalControlsActive_.load(std::memory_order_acquire);
        const bool poseDrag = actorPoseWorldDragActive_.load(std::memory_order_acquire) ||
            worldObjectDragActive_.load(std::memory_order_acquire) ||
            actorPlacementDragActive_.load(std::memory_order_acquire);
        const bool consoleOpen = active && IsConsoleOpen();
        const auto modalMenu=active?NativeModalMenu():std::string_view{};
        const bool btsEditorOpen=active && BtsEditorMenuOpen();
        const bool modalOpen=consoleOpen || !modalMenu.empty() || btsEditorOpen;
        bool sawMouseMoveEvent = false;
        bool sawMouseMoveDelta = false;
        bool sawMouseWheelEvent = false;
        const bool modalWasOpen=nativeModalOverlayOpen_.exchange(modalOpen,std::memory_order_acq_rel);
        // Native Skyrim menus may open asynchronously (e.g. ForceGreet -> Trade)
        // while Cinema is active. Stop Camera/Provider keyboard processing and
        // let the ORIGINAL event list reach the native menu input stack.
        SyncNativePlayerPovReadiness();
        if(active && modalOpen){
            // QSI18: screenshot mode is the ONLY Cinema hotkey admitted while
            // BTS (our own experimental editor) holds the native menu context.
            // Do not steal keyboard input from Console, trade, dialogue, or
            // any external native modal. BTS is explicitly closed by CleanView
            // and releases its pointer lease through its normal kHide path.
            if (btsEditorOpen && !consoleOpen && modalMenu.empty()) {
                const auto& settings = Cinema::Settings::SettingsStore::GetSingleton();
                for (auto* event = *events; event; event = event->next) {
                    auto* button = event->AsButtonEvent();
                    if (!button || (button->GetDevice() != RE::INPUT_DEVICE::kKeyboard &&
                                    button->GetDevice() != RE::INPUT_DEVICE::kVirtualKeyboard)) continue;
                    const auto scan = button->GetIDCode();
                    for (const auto action : { Cinema::Settings::LogicalAction::ToggleUiVisibility,
                                                Cinema::Settings::LogicalAction::CleanView }) {
                        if (settings.ScanCode(action) != scan) continue;
                        const auto index = static_cast<std::size_t>(action);
                        const bool down = button->Value() > 0.0F;
                        const bool was = heldEdges_[index].exchange(down, std::memory_order_acq_rel);
                        if (down && !was) {
                            (void)Submit(Cinema::Core::CommandKind::ToggleCleanView);
                            spdlog::info("M1_SCREENSHOT_VIEW hotkey=ACCEPTED_BTS_MODAL scan={} action={} menuNodes=UNCHANGED",
                                scan, static_cast<unsigned>(action));
                        }
                    }
                }
            }
            if(!modalWasOpen){
                consoleCharReplayObserved_.store(false,std::memory_order_release);
                ClearTransient();
                spdlog::warn(
                    "M1_NATIVE_MODAL state=OPEN menu='{}' route=NATIVE_ORIGINAL_CHAIN cameraInput=SUSPENDED providerReplay=SUSPENDED inputNodes=UNMUTATED",
                    consoleOpen?"Console":(btsEditorOpen?"BehindTheSceneMenu":modalMenu));
            }
            return RE::BSEventNotifyControl::kContinue;
        }
        if(active && modalWasOpen){
            ClearTransient();
            spdlog::info("M1_NATIVE_MODAL state=CLOSED route=CINEMA_EXCLUSIVE cameraInput=RESUMED transient=CLEARED");
        }

        // R010W: OStim/native-TFC can preserve MouseMoveEvent nodes while
        // omitting the RMB/MMB ButtonEvent nodes that Cinema previously used
        // to classify those deltas. Sample the physical mouse buttons BEFORE
        // walking the event list, matching the proven OCamera baseline.
        // CinemaEngine.dll is intentionally excluded from HotkeyQuarantine, so
        // these USER32 reads remain physical even while third-party polling is
        // quarantined. This makes a present MouseMoveEvent usable immediately
        // instead of discovering the hold state only after the event was lost.
        if (externalProvider && !consoleOpen && AllowCameraInput(active, pointer, mode)) {
            const bool leftPhysical = (::GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            const bool rightPhysical = (::GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
            const bool middlePhysical = (::GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0;
            const bool oldRight = rightMouse_.exchange(rightPhysical &&
                !UI::PoseDopeSheet::rightCaptured.load() && !(pointer&&PoseDopeSheetOwnsCursor()), std::memory_order_acq_rel);
            const bool oldMiddle = middleMouse_.exchange(middlePhysical, std::memory_order_acq_rel);
            leftMouse_.store(leftPhysical, std::memory_order_release);
            if (oldRight != rightPhysical || oldMiddle != middlePhysical) {
                spdlog::info(
                    "M1_INPUT providerMousePhysical RMB={} MMB={} source=USER32_PRE_EVENT mode={} pointer={}",
                    rightPhysical ? 1 : 0, middlePhysical ? 1 : 0,
                    static_cast<unsigned>(mode), pointer ? 1 : 0);
            }
        }

        const auto submitWorldEditorPointer = [this](std::uint64_t phase) noexcept {
            auto* cursor = RE::MenuCursor::GetSingleton();
            if (!cursor) return false;
            const float width = cursor->screenWidthX;
            const float height = cursor->screenWidthY;
            const float cursorX = cursor->cursorPosX;
            const float cursorY = cursor->cursorPosY;
            const bool valid = std::isfinite(width) && std::isfinite(height) &&
                std::isfinite(cursorX) && std::isfinite(cursorY) && width >= 16.0F && height >= 16.0F;
            if (!valid) return false;
            const double normalizedX = std::clamp(static_cast<double>(cursorX / width), 0.0, 1.0);
            const double normalizedY = std::clamp(static_cast<double>(cursorY / height), 0.0, 1.0);
            // R45P5ZF: a Press beginning on an active Cinema UI side dock belongs
            // exclusively to Scaleform. Move/Release remain routable so a world
            // drag that began in the viewport can still finish across a dock.
            if (phase == 0ULL && WorldEditorUiDockOwnsCursor()) {
                spdlog::info(
                    "M1_WORLD_EDITOR worldPointer=BLOCKED_UI_DOCK nx={:.5f} ny={:.5f} posePick=BLOCKED lightingPick=BLOCKED objectPick=BLOCKED",
                    normalizedX, normalizedY);
                return true;
            }
            const auto nx = static_cast<std::uint64_t>(normalizedX * 1000000.0);
            const auto ny = static_cast<std::uint64_t>(normalizedY * 1000000.0);
            if (phase == 0ULL) {
                spdlog::info(
                    "M1_WORLD_EDITOR cursor=NATIVE_MENU x={:.2f} y={:.2f} width={:.2f} height={:.2f} nx={:.5f} ny={:.5f}",
                    cursorX, cursorY, width, height, normalizedX, normalizedY);
            }
            const std::uint64_t packed = (nx << 32U) | ny;
            // Actor's owner publishes this lease at open/close. Route only that
            // owner instead of adding a fourth dormant command per mouse event.
            if (actorPlacementInputEnabled_.load(std::memory_order_acquire)) {
                if (phase == 0ULL && worldPickArmed_.load(std::memory_order_acquire)) return true;
                return Submit(Cinema::Core::CommandKind::ActorPlacementPointer, phase, packed);
            }

            const bool lightingSubmitted =
                Submit(Cinema::Core::CommandKind::LightingWorldEditorPointer, phase, packed);
            const bool poseSubmitted =
                Submit(Cinema::Core::CommandKind::ActorPoseWorldPointer, phase | 0x100ULL | (PoseShiftDown()?0x200ULL:0ULL) | (PoseCtrlDown()?0x400ULL:0ULL), packed);
            const bool objectSubmitted =
                Submit(Cinema::Core::CommandKind::WorldObjectPointer, phase, packed);
            return lightingSubmitted || poseSubmitted || objectSubmitted;
        };

        for (auto* event = *events; event; event = event->next) {
            if (auto* button = event->AsButtonEvent()) {
                const auto device = button->GetDevice();
                const auto code = button->GetIDCode();
                const bool down = button->Value() > 0.0F;
                if (device == RE::INPUT_DEVICE::kKeyboard || device == RE::INPUT_DEVICE::kVirtualKeyboard) {
                    HandleKeyboard(button, code, down);
                    FilterVanillaButton(button);
                    continue;
                }
                if (device != RE::INPUT_DEVICE::kMouse) {
                    FilterVanillaButton(button);
                    continue;
                }
                if (consoleOpen) continue;

                if (code == kMouseLeft && button->IsDown() && active && pointer &&
                    !WorldEditorUiDockOwnsCursor() && worldPickArmed_.exchange(false,std::memory_order_acq_rel)) {
                    auto* cursor=RE::MenuCursor::GetSingleton();
                    bool submitted=false;
                    if(cursor&&std::isfinite(cursor->cursorPosX)&&std::isfinite(cursor->cursorPosY)&&
                        std::isfinite(cursor->screenWidthX)&&std::isfinite(cursor->screenWidthY)&&cursor->screenWidthX>=16.0F&&cursor->screenWidthY>=16.0F){
                        const auto nx=static_cast<std::uint64_t>(std::clamp(double(cursor->cursorPosX/cursor->screenWidthX),0.0,1.0)*1000000.0);
                        const auto ny=static_cast<std::uint64_t>(std::clamp(double(cursor->cursorPosY/cursor->screenWidthY),0.0,1.0)*1000000.0);
                        submitted=Submit(Cinema::Core::CommandKind::MusePointerPick,nx,ny);
                        spdlog::info("CINEMA_WORLD_PICK edge=PRESS nativeMenuCursor=1 nx={} ny={} submitted={}",nx,ny,submitted);
                    }
                    if(!submitted)worldPickArmed_.store(true,std::memory_order_release);
                    SuppressVanillaUserEvent(button);continue;
                }

                if (code == kMouseLeft && active && pointer) {
                    // R48N5R3: ButtonEvent::Value() remains non-zero while LMB is held,
                    // so treating every held event as a new press restarts picking and can
                    // select a marker underneath the cursor after a gizmo drag has begun.
                    // Only the true button edges own Press/Release; MouseMove owns Update.
                    if (button->IsDown()) {
                        leftMouse_.store(true, std::memory_order_release);
                        if(auto* c=RE::MenuCursor::GetSingleton())
                            (void)UI::PoseDopeSheet::NativeLeftEdge(UI::OverlayInputX(c->cursorPosX,c->screenWidthX),UI::OverlayInputY(c->cursorPosY,c->screenWidthY),c->screenWidthX,c->screenWidthY,true,
                                IsScanCodeDown(0x2A)||IsScanCodeDown(0x36),IsScanCodeDown(0x1D)||IsScanCodeDown(0x9D),
                                IsScanCodeDown(0x38)||IsScanCodeDown(0xB8));
                        spdlog::info("M1_WORLD_EDITOR inputEdge=PRESS source=BUTTON_ISDOWN");
                        (void)submitWorldEditorPointer(0ULL);
                    } else if (!down) {
                        // F3l R19: a click that begins and ends around one long frame is released with a held time of 0, which
                        // IsUp() does not count. A gizmo or timeline drag it began then followed the mouse until the next click.
                        leftMouse_.store(false, std::memory_order_release);
                        if(auto* c=RE::MenuCursor::GetSingleton())
                            (void)UI::PoseDopeSheet::NativeLeftEdge(UI::OverlayInputX(c->cursorPosX,c->screenWidthX),UI::OverlayInputY(c->cursorPosY,c->screenWidthY),c->screenWidthX,c->screenWidthY,false,false,false,false);
                        spdlog::info("M1_WORLD_EDITOR inputEdge=RELEASE source={}",button->IsUp()?"BUTTON_ISUP":"BUTTON_UP_HELD_0");
                        (void)submitWorldEditorPointer(2ULL);
                    }
                }

                // DRONE-01: Camera-mode LMB is the vertical Up input.
                // The pointer-mode branch above owns editor edges exclusively.
                if (code == kMouseLeft && active && !pointer &&
                    mode == Cinema::Camera::CameraModeKind::Drone) {
                    leftMouse_.store(down, std::memory_order_release);
                }

                if (code == kMouseRight) {
                    if(active&&pointer){
                        if(auto* c=RE::MenuCursor::GetSingleton()){
                            if(button->IsDown())(void)UI::PoseDopeSheet::NativeRightEdge(UI::OverlayInputX(c->cursorPosX,c->screenWidthX),UI::OverlayInputY(c->cursorPosY,c->screenWidthY),c->screenWidthX,c->screenWidthY,true);
                            else if(!down)(void)UI::PoseDopeSheet::NativeRightEdge(UI::OverlayInputX(c->cursorPosX,c->screenWidthX),UI::OverlayInputY(c->cursorPosY,c->screenWidthY),c->screenWidthX,c->screenWidthY,false);
                        }
                    }
                    rightMouse_.store(down&&!UI::PoseDopeSheet::rightCaptured.load(),std::memory_order_release);
                }
                if (code == kMouseMiddle) middleMouse_.store(down, std::memory_order_release);
                // Unified Library is a pointer-owned native UI domain, not camera input.
                // Scope this early admission to the standalone library rectangle.
                if(active&&pointer&&!externalProvider&&!consoleOpen&&!poseDrag&&
                    (code==kWheelUp||code==kWheelDown)&&button->IsDown()){
                    const int step=code==kWheelUp?1:-1;
                    if(auto* c=RE::MenuCursor::GetSingleton();c&&UI::OverlayUnifiedLibraryWheel(c->cursorPosX,c->cursorPosY,c->screenWidthX,c->screenWidthY,step)){
                        sawMouseWheelEvent=true;SuppressVanillaUserEvent(button);continue;
                    }
                }
                const bool cameraInputAllowed = AllowCameraInput(active, pointer, mode);
                if (!cameraInputAllowed) {
                    if (active) FilterVanillaButton(button);
                    continue;
                }

                if ((code == kWheelUp || code == kWheelDown) && button->IsDown()) {
                    sawMouseWheelEvent = true;
                    if (poseDrag) {
                        SuppressVanillaUserEvent(button);
                        continue;
                    }
                    const int step = code == kWheelUp ? 1 : -1;
                    if(pointer){
                        if(auto* c=RE::MenuCursor::GetSingleton();c&&UI::OverlayBrowserWheel(c->cursorPosX,c->cursorPosY,c->screenWidthX,c->screenWidthY,step)){
                            SuppressVanillaUserEvent(button);continue;
                        }
                    }
                    if (pointer && PoseDopeSheetOwnsCursor()) {
                        // Dope Sheet owns these wheel notches. Local viewport
                        // interprets wheel as zoom over key area or bone-list
                        // scrolling, with Shift+Wheel as horizontal pan.
                        const bool shift = PoseShiftDown()||
                            (::GetAsyncKeyState(VK_SHIFT)&0x8000)!=0||
                            (::GetAsyncKeyState(VK_LSHIFT)&0x8000)!=0||
                            (::GetAsyncKeyState(VK_RSHIFT)&0x8000)!=0;
                        UI::PoseDopeSheet::PublishWheel(step,shift);
                        SuppressVanillaUserEvent(button);
                        continue;
                    }
                    const bool fovModifier =
                        IsScanCodeDown(Cinema::Settings::SettingsStore::GetSingleton().ScanCode(Cinema::Settings::LogicalAction::FovModifier));
                    const bool markerWheel=pointer && !fovModifier && worldMarkerBrowserWheelCapture_.load(std::memory_order_acquire);
                    const bool inDock=pointer&&WorldEditorUiDockOwnsCursor();
                    const bool teleportWheel=pointer&&
                        ((worldTeleportPanelActive_.load(std::memory_order_acquire)&&inDock)||
                         (!fovModifier&&worldTeleportBrowserWheelCapture_.load(std::memory_order_acquire)));
                    const bool faceWheel =
                        pointer && !fovModifier &&
                        faceBrowserWheelCapture_.load(std::memory_order_acquire);
                    const bool bodyMorphWheel=pointer && !externalProvider && !fovModifier && bodyMorphBrowserWheelCapture_.load(std::memory_order_acquire);
                    const bool equipmentWheel=pointer && !externalProvider && !fovModifier && equipmentBrowserWheelCapture_.load(std::memory_order_acquire);
                    const bool dialogueWheel =
                        pointer && !externalProvider && !fovModifier &&
                        dialogueBrowserWheelCapture_.load(std::memory_order_acquire);
                    const bool fxWheel=pointer && !fovModifier &&
                        worldFxBrowserWheelCapture_.load(std::memory_order_acquire);
                    const bool environmentWheel =
                        pointer && !fovModifier &&
                        environmentBrowserWheelCapture_.load(std::memory_order_acquire);
                    const bool audioWheel =
                        pointer && !fovModifier &&
                        audioBrowserWheelCapture_.load(std::memory_order_acquire);
                    const bool browserWheel =
                        pointer && !externalProvider && !fovModifier &&
                        animationBrowserWheelCapture_.load(std::memory_order_acquire);

                    if(pointer&&!fovModifier&&behaviorBrowserWheelCapture_.load(std::memory_order_acquire)) {
                        (void)Submit(Core::CommandKind::ActorBehaviorDestinationScroll,behaviorWheelIdentity_.load(std::memory_order_acquire),step<0?1ULL:0ULL);
                    } else if(teleportWheel){
                        // Three item rows per notch, all cursor positions over
                        // the TELEPORT dock; never apply camera zoom here.
                        for(unsigned i=0;i<3;++i)
                            (void)Submit(Cinema::Core::CommandKind::WorldTeleportBrowse,step<0?2ULL:1ULL);
                        spdlog::info("M3_TP5 wheel=TELEPORT_UI_SCROLL direction={} nativeDock={} cameraZoomSuppressed=1",
                            step<0?"DOWN":"UP",inDock?1:0);
                    } else if(markerWheel) {
                        (void)Submit(Cinema::Core::CommandKind::WorldMarkerScroll,step<0?1ULL:0ULL,1);
                        spdlog::info("M1_INPUT markerBrowserWheel direction={} rows=1 provider={} cameraZoomSuppressed=1 source=NATIVE_EVENT",
                            step>0?"UP":"DOWN",externalProvider?1:0);
                    } else if (faceWheel) {
                        constexpr std::uint64_t kChannelsPerWheelNotch = 6;
                        (void)Submit(
                            step > 0 ? Cinema::Core::CommandKind::ActorFacePagePrevious
                                     : Cinema::Core::CommandKind::ActorFacePageNext,
                            kChannelsPerWheelNotch);
                        spdlog::info(
                            "M1_INPUT faceBrowserWheel direction={} channels={} provider={} cameraZoomSuppressed=1",
                            step > 0 ? "UP" : "DOWN", kChannelsPerWheelNotch, externalProvider ? 1 : 0);
                    } else if(bodyMorphWheel) {
                        (void)Submit(Cinema::Core::CommandKind::ActorBodyMorphScroll,step<0?1ULL:0ULL,3);
                    } else if(equipmentWheel) {
                        (void)Submit(Cinema::Core::CommandKind::ActorEquipmentScroll,step<0?1ULL:0ULL,3);
                    } else if (dialogueWheel) {
                        constexpr std::uint64_t kRowsPerWheelNotch = 3;
                        (void)Submit(
                            Cinema::Core::CommandKind::ActorDialogueScroll,
                            step < 0 ? 1ULL : 0ULL,
                            kRowsPerWheelNotch);
                        spdlog::info(
                            "M1_INPUT dialogueBrowserWheel direction={} rows={} cameraZoomSuppressed=1",
                            step > 0 ? "UP" : "DOWN", kRowsPerWheelNotch);
                    } else if(fxWheel) {
                        (void)Submit(Cinema::Core::CommandKind::WorldFxBrowseScroll,
                            step < 0 ? 1ULL : 0ULL,3ULL);
                    } else if (environmentWheel) {
                        (void)Submit(Cinema::Core::CommandKind::WorldEnvironmentBrowseScroll,
                            step < 0 ? 1ULL : 0ULL, 3ULL);
                    } else if (audioWheel) {
                        constexpr std::uint64_t kRowsPerWheelNotch = 3;
                        (void)Submit(
                            Cinema::Core::CommandKind::AudioScroll,
                            step < 0 ? 1ULL : 0ULL,
                            kRowsPerWheelNotch);
                        spdlog::info(
                            "M1_INPUT audioBrowserWheel direction={} rows={} provider={} cameraZoomSuppressed=1",
                            step > 0 ? "UP" : "DOWN", kRowsPerWheelNotch, externalProvider ? 1 : 0);
                    } else if (browserWheel) {
                        constexpr std::uint64_t kRowsPerWheelNotch = 3;
                        (void)Submit(
                            step > 0 ? Cinema::Core::CommandKind::ActorAnimationPagePrevious
                                     : Cinema::Core::CommandKind::ActorAnimationPageNext,
                            kRowsPerWheelNotch);
                        spdlog::info(
                            "M1_INPUT animationBrowserWheel direction={} rows={} cameraZoomSuppressed=1",
                            step > 0 ? "UP" : "DOWN", kRowsPerWheelNotch);
                    } else if(inDock){
                        // UI dock owns the wheel even when this panel contains
                        // buttons/text rather than a scrollable list.
                        spdlog::info("M3_TP5 wheel=UI_DOCK_CONSUMED cameraZoomSuppressed=1");
                    } else if (mode == Cinema::Camera::CameraModeKind::FirstPerson) {
                        // POV is an eye/head orientation mode. Mouse wheel never
                        // owns lens distance or FoV here; consume the event only.
                        static std::atomic_uint32_t povWheelRejectTrace{};
                        const auto sample = povWheelRejectTrace.fetch_add(1, std::memory_order_relaxed) + 1U;
                        if (sample <= 8U) {
                            spdlog::info(
                                "M1_FIRST_PERSON wheel=REJECTED sample={} reason=POV_NO_ZOOM_NO_FOV step={} fovModifier={}",
                                sample, step, fovModifier ? 1 : 0);
                        }
                    } else if (fovModifier) {
                        fovSteps_.fetch_add(step, std::memory_order_relaxed);
                    } else {
                        zoomSteps_.fetch_add(step, std::memory_order_relaxed);
                    }
                    SuppressVanillaUserEvent(button);
                }
                // Mouse button edges are filtered by the same default-deny
                // Vanilla domain gate. Combat-unlocked Camera mode may pass the
                // explicit attack/block domain; Pointer mode is neutralized again
                // before PlayerControls after MenuControls receives the click.
                FilterVanillaButton(button);
            } else if (auto* move = event->AsMouseMoveEvent()) {
                sawMouseMoveEvent = true;
                if (active && pointer && leftMouse_.load(std::memory_order_acquire) && !consoleOpen) {
                    (void)submitWorldEditorPointer(1ULL);
                }

                // R45P5Q: once Actor Pose accepted the LMB transaction, this
                // MouseMove belongs exclusively to the world gizmo/helper/arc.
                // Keep the event byte-for-byte intact for MenuCursor, but never
                // turn the same physical delta into Orbit/Pan/Drone motion.
                if (active && pointer && (poseDrag||leftMouse_.load(std::memory_order_acquire)) && !consoleOpen) {
                    if (move->mouseInputX != 0 || move->mouseInputY != 0)
                        sawMouseMoveDelta = true;
                    continue;
                }

                // Frozen Player POV never converts mouse motion into Cinema
                // angular state. Leave the original MouseMoveEvent byte-for-byte
                // intact; InputDispatchFirewall forwards that same node through
                // Skyrim's normal dispatcher.
                if (active && mode == Cinema::Camera::CameraModeKind::FirstPerson && !pointer && !consoleOpen &&
                    nativePlayerPovLook_.load(std::memory_order_acquire)) {
                    if (move->mouseInputX != 0 || move->mouseInputY != 0) sawMouseMoveDelta = true;
                    continue;
                }

                // R33 NPC POV is the inverse authority split: physical host stays
                // Cinema TFC, so mouse counts become Cinema angular deltas and
                // are never replayed to PlayerControls. No RMB drag is required.
                if (active && mode == Cinema::Camera::CameraModeKind::FirstPerson && !pointer && !consoleOpen &&
                    !nativePlayerPovLook_.load(std::memory_order_acquire)) {
                    const float x = static_cast<float>(move->mouseInputX);
                    const float y = static_cast<float>(move->mouseInputY);
                    if (x != 0.0F || y != 0.0F) sawMouseMoveDelta = true;
                    const auto tuning = Cinema::Settings::SettingsStore::GetSingleton().Snapshot().camera;
                    const float pitchSign = SkyrimInvertY() ? -1.0F : 1.0F;
                    lookX_.fetch_add(x * tuning.povLookSensitivity, std::memory_order_relaxed);
                    lookY_.fetch_add(y * tuning.povLookSensitivity * pitchSign, std::memory_order_relaxed);
                    move->mouseInputX = 0;
                    move->mouseInputY = 0;
                    continue;
                }

                if (consoleOpen || !AllowCameraInput(active, pointer, mode)) continue;
                const float x = static_cast<float>(move->mouseInputX);
                const float y = static_cast<float>(move->mouseInputY);
                if (x != 0.0F || y != 0.0F) sawMouseMoveDelta = true;
                if (IsOrbitFamily(mode)) {
                    if (middleMouse_.load(std::memory_order_acquire)) {
                        panX_.fetch_add(x, std::memory_order_relaxed);
                        panY_.fetch_add(y, std::memory_order_relaxed);
                    } else if (rightMouse_.load(std::memory_order_acquire)) {
                        orbitX_.fetch_add(x, std::memory_order_relaxed);
                        orbitY_.fetch_add(y, std::memory_order_relaxed);
                    }
                    // Hybrid Orbit deliberately leaves mouse delta intact while
                    // the pointer cursor is active so the filtered MenuControls
                    // replay can update the cursor in the same physical frame.
                    if (!pointer) {
                        move->mouseInputX = 0;
                        move->mouseInputY = 0;
                    }
                } else if (mode == Cinema::Camera::CameraModeKind::Drone) {
                    lookX_.fetch_add(x, std::memory_order_relaxed);
                    lookY_.fetch_add(y, std::memory_order_relaxed);
                    move->mouseInputX = 0;
                    move->mouseInputY = 0;
                }
            }
        }

        // External native-TFC providers can change ControlMap input context
        // (OStim uses kTFCMode). Some stacks then omit MouseMove/Button nodes
        // even though DirectInput has valid physical state. Keep Cinema camera
        // ownership independent from that provider mapping layer by reading the
        // already-polled BSWin32MouseDevice state once per runtime tick. This is
        // a fallback only: normal InputEvent mouse data always wins.
        if (externalProvider && !consoleOpen && (AllowCameraInput(active, pointer, mode) ||
            (active && mode == Cinema::Camera::CameraModeKind::FirstPerson && !pointer))) {
            const auto tick = Cinema::Runtime::MainThreadEventPump::GetSingleton().Snapshot().tickCount;
            const auto previousTick = providerDirectMouseTick_.exchange(tick, std::memory_order_acq_rel);
            if (tick != 0 && previousTick != tick) {
                if (auto* manager = RE::BSInputDeviceManager::GetSingleton()) {
                    if (auto* mouse = manager->GetMouse()) {
                        const auto& raw = mouse->dInputNextState;
                        // Button truth comes from the pre-event USER32 sample above.
                        // dInputNextState can be zero/stale under provider TFC routing;
                        // keep it only as a missing delta/wheel fallback.
                        const bool leftDown = leftMouse_.load(std::memory_order_acquire);
                        const bool rightDown = rightMouse_.load(std::memory_order_acquire);
                        const bool middleDown = middleMouse_.load(std::memory_order_acquire);

                        // R48N5R6: provider TFC stacks can omit MouseMoveEvent nodes while
                        // MenuCursor still advances. Keep an active gizmo drag alive from
                        // the authoritative cursor once per runtime tick in that case.
                        if (active && pointer && leftDown && !sawMouseMoveEvent) {
                            (void)submitWorldEditorPointer(1ULL);
                        }

                        bool applied = false;
                        if (!poseDrag && !(pointer&&leftDown) && !sawMouseMoveDelta && (raw.x != 0 || raw.y != 0)) {
                            const float x = static_cast<float>(raw.x);
                            const float y = static_cast<float>(raw.y);
                            if (mode == Cinema::Camera::CameraModeKind::FirstPerson && !pointer) {
                                const auto tuning = Cinema::Settings::SettingsStore::GetSingleton().Snapshot().camera;
                                const float pitchSign = SkyrimInvertY() ? -1.0F : 1.0F;
                                lookX_.fetch_add(x * tuning.povLookSensitivity, std::memory_order_relaxed);
                                lookY_.fetch_add(y * tuning.povLookSensitivity * pitchSign, std::memory_order_relaxed);
                                applied = true;
                            } else if (IsOrbitFamily(mode)) {
                                if (middleDown) {
                                    panX_.fetch_add(x, std::memory_order_relaxed);
                                    panY_.fetch_add(y, std::memory_order_relaxed);
                                    applied = true;
                                } else if (rightDown) {
                                    orbitX_.fetch_add(x, std::memory_order_relaxed);
                                    orbitY_.fetch_add(y, std::memory_order_relaxed);
                                    applied = true;
                                }
                            } else if (mode == Cinema::Camera::CameraModeKind::Drone && !pointer) {
                                lookX_.fetch_add(x, std::memory_order_relaxed);
                                lookY_.fetch_add(y, std::memory_order_relaxed);
                                applied = true;
                            }
                        }

                        if (!poseDrag && !(pointer&&leftDown) && !sawMouseWheelEvent && raw.z != 0 && mode != Cinema::Camera::CameraModeKind::FirstPerson) {
                            const int step = raw.z > 0 ? 1 : -1;
                            const bool dockOwnsWheel=pointer&&WorldEditorUiDockOwnsCursor();
                            auto* c=RE::MenuCursor::GetSingleton();
                            if(pointer&&c&&UI::OverlayBrowserWheel(c->cursorPosX,c->cursorPosY,c->screenWidthX,c->screenWidthY,step)){
                            } else if(pointer&&PoseDopeSheetOwnsCursor()){
                                UI::PoseDopeSheet::PublishWheel(step,PoseShiftDown()||
                                    (::GetAsyncKeyState(VK_SHIFT)&0x8000)!=0||
                                    (::GetAsyncKeyState(VK_LSHIFT)&0x8000)!=0||
                                    (::GetAsyncKeyState(VK_RSHIFT)&0x8000)!=0);
                            } else if(dockOwnsWheel&&worldTeleportPanelActive_.load(std::memory_order_acquire)){
                                for(unsigned i=0;i<3;++i)
                                    (void)Submit(Cinema::Core::CommandKind::WorldTeleportBrowse,step<0?2ULL:1ULL);
                            } else if(dockOwnsWheel){
                                // Provider fallback input must never zoom a camera
                                // while pointer is over any Cinema-owned UI dock.
                            } else if (IsScanCodeDown(Cinema::Settings::SettingsStore::GetSingleton().ScanCode(Cinema::Settings::LogicalAction::FovModifier))) {
                                fovSteps_.fetch_add(step, std::memory_order_relaxed);
                            } else if(pointer&&behaviorBrowserWheelCapture_.load(std::memory_order_acquire)) {
                                (void)Submit(Core::CommandKind::ActorBehaviorDestinationScroll,behaviorWheelIdentity_.load(std::memory_order_acquire),step<0?1ULL:0ULL);
                            } else if(pointer && worldTeleportBrowserWheelCapture_.load(std::memory_order_acquire)){
                                (void)Submit(Cinema::Core::CommandKind::WorldTeleportBrowse,step<0?2ULL:1ULL);
                            } else if(pointer && worldMarkerBrowserWheelCapture_.load(std::memory_order_acquire)) {
                                (void)Submit(Cinema::Core::CommandKind::WorldMarkerScroll,step<0?1ULL:0ULL,1);
                                spdlog::info("M1_INPUT markerBrowserWheel direction={} rows=1 provider=1 cameraZoomSuppressed=1 source=PROVIDER_FALLBACK",step>0?"UP":"DOWN");
                            } else if(pointer && worldFxBrowserWheelCapture_.load(std::memory_order_acquire)) {
                                (void)Submit(Cinema::Core::CommandKind::WorldFxBrowseScroll,step<0?1ULL:0ULL,3);
                            } else if(pointer && environmentBrowserWheelCapture_.load(std::memory_order_acquire)) {
                                (void)Submit(Cinema::Core::CommandKind::WorldEnvironmentBrowseScroll,step<0?1ULL:0ULL,3);
                            } else {
                                zoomSteps_.fetch_add(step, std::memory_order_relaxed);
                            }
                            applied = true;
                        }

                        if (applied) {
                            const auto sample = providerMouseTraceCount_.fetch_add(1, std::memory_order_relaxed) + 1;
                            if (sample <= 8) {
                                spdlog::info(
                                    "M1_INPUT providerMouseFallback sample={} source=DIRECTINPUT eventMove={} eventDelta={} eventWheel={} dx={} dy={} dz={} buttons=L{}R{}M{} mode={} pointer={}",
                                    sample, sawMouseMoveEvent ? 1 : 0, sawMouseMoveDelta ? 1 : 0, sawMouseWheelEvent ? 1 : 0,
                                    raw.x, raw.y, raw.z, leftDown ? 1 : 0, rightDown ? 1 : 0, middleDown ? 1 : 0,
                                    static_cast<unsigned>(mode), pointer ? 1 : 0);
                            }
                        }
                    }
                }
            }
        }

        if (GateActive()) {
            // R34: provider-native replay is orthogonal to the Player POV native
            // look lane. Keep OStim/OStimPrism navigation alive while OCinema is
            // viewing through the Player; the provider dispatcher is already a
            // filtered private sink and is a no-op outside an external provider.
            // InputDispatchFirewall's NativePovForwarding guard prevents recursive
            // native-look forwarding from replaying provider keys a second time.
            DispatchExternalProviderNative(events, source);

            // QSI16: native gameplay pass-through forwards ONLY movement/combat,
            // never MouseMove or pointer clicks. Suppressing the private filtered
            // MenuControls replay when movement is unlocked made Drone+POINTER
            // report cursor ownership while the mouse could not move/click UI.
            // Keep native gameplay forwarding intact and replay pointer/menu
            // nodes separately; do not replay native Player POV look here.
            if (!NativePlayerPovPassThroughActive()) {
                DispatchExclusiveVanilla(events, source);
            }

            // HARD STOP here is still correct: InputDispatchFirewall owns the
            // decision to perform the filtered native forward after this returns.
            // All other Cinema modes remain exclusive/default-deny.

            // HARD STOP: while Cinema owns an active session, no unapproved
            // InputEvent sink (Vanilla or mod) receives this physical event.
            // This is independent of Pointer/Camera and UI Show/Hide state.
            return RE::BSEventNotifyControl::kStop;
        }
        return RE::BSEventNotifyControl::kContinue;
    }

    void InputRouter::SetActorPoseWorldDragActive(bool active) noexcept
    {
        const bool previous = actorPoseWorldDragActive_.exchange(active, std::memory_order_acq_rel);
        if (active && !previous) {
            // Drop any camera delta sampled immediately before the Pose press was
            // resolved. The gesture begins with a clean, composition-stable frame.
            orbitX_.store(0.0F, std::memory_order_release);
            orbitY_.store(0.0F, std::memory_order_release);
            panX_.store(0.0F, std::memory_order_release);
            panY_.store(0.0F, std::memory_order_release);
            lookX_.store(0.0F, std::memory_order_release);
            lookY_.store(0.0F, std::memory_order_release);
            zoomSteps_.store(0, std::memory_order_release);
            fovSteps_.store(0, std::memory_order_release);
            spdlog::info("M1_INPUT posePointerCapture=ACQUIRE cameraComposition=HOLD cameraFocus=PINNED cameraDelta=CLEARED");
        } else if (!active && previous) {
            spdlog::info("M1_INPUT posePointerCapture=RELEASE cameraComposition=RESUME cameraFocus=TRACKING");
        }
    }

    void InputRouter::SetWorldObjectDragActive(bool active) noexcept
    {
        const bool previous = worldObjectDragActive_.exchange(active, std::memory_order_acq_rel);
        if (active && !previous) {
            // Drop any camera delta sampled immediately before the World Object press was
            // resolved. The gesture begins with a clean, composition-stable frame.
            orbitX_.store(0.0F, std::memory_order_release);
            orbitY_.store(0.0F, std::memory_order_release);
            panX_.store(0.0F, std::memory_order_release);
            panY_.store(0.0F, std::memory_order_release);
            lookX_.store(0.0F, std::memory_order_release);
            lookY_.store(0.0F, std::memory_order_release);
            zoomSteps_.store(0, std::memory_order_release);
            fovSteps_.store(0, std::memory_order_release);
            spdlog::info("M1_INPUT worldObjectPointerCapture=ACQUIRE cameraComposition=HOLD cameraFocus=PINNED cameraDelta=CLEARED");
        } else if (!active && previous) {
            spdlog::info("M1_INPUT worldObjectPointerCapture=RELEASE cameraComposition=RESUME cameraFocus=TRACKING");
        }
    }

    void InputRouter::SetActorPlacementDragActive(bool active) noexcept
    {
        const bool previous = actorPlacementDragActive_.exchange(active, std::memory_order_acq_rel);
        if (active && !previous) {
            // Drop any camera delta sampled immediately before the World Object press was
            // resolved. The gesture begins with a clean, composition-stable frame.
            orbitX_.store(0.0F, std::memory_order_release);
            orbitY_.store(0.0F, std::memory_order_release);
            panX_.store(0.0F, std::memory_order_release);
            panY_.store(0.0F, std::memory_order_release);
            lookX_.store(0.0F, std::memory_order_release);
            lookY_.store(0.0F, std::memory_order_release);
            zoomSteps_.store(0, std::memory_order_release);
            fovSteps_.store(0, std::memory_order_release);
            spdlog::info("M1_INPUT actorPlacementPointerCapture=ACQUIRE cameraComposition=HOLD cameraFocus=PINNED cameraDelta=CLEARED");
        } else if (!active && previous) {
            spdlog::info("M1_INPUT actorPlacementPointerCapture=RELEASE cameraComposition=RESUME cameraFocus=TRACKING");
        }
    }

    Cinema::Camera::CameraInputFrame InputRouter::ConsumeCameraFrame() noexcept
    {
        // Console is a true modal input owner. Do not rely only on ProcessEvent
        // filtering: keyboard camera actions are also polled in this function,
        // so without this fence typed keys (for example Q/E) can still move the
        // camera while Console is open.
        if (sessionActive_.load(std::memory_order_acquire) &&
            (IsConsoleOpen() || !NativeModalMenu().empty() || BtsEditorMenuOpen() || DialogueTextCapture())) {
            ClearTransient();
            return {};
        }

        if (!CinemaInputFocused()) { ClearTransient(); return {}; }
        Cinema::Camera::CameraInputFrame out{};
        out.orbitX = orbitX_.exchange(0.0F);
        out.orbitY = orbitY_.exchange(0.0F);
        out.panX = panX_.exchange(0.0F);
        out.panY = panY_.exchange(0.0F);
        out.lookX = lookX_.exchange(0.0F);
        out.lookY = lookY_.exchange(0.0F);
        out.zoomSteps = zoomSteps_.exchange(0);
        out.fovSteps = fovSteps_.exchange(0);

        // R45P5R: a successful Pose world drag owns the pointer and the current
        // camera composition. Do not poll keyboard camera controls while the
        // gesture is active; OrbitMode also pins the pre-drag focus anchor.
        if ((sessionActive_.load(std::memory_order_acquire)&&pointerMode_.load(std::memory_order_acquire)&&leftMouse_.load(std::memory_order_acquire)) ||
            actorPoseWorldDragActive_.load(std::memory_order_acquire) ||
            worldObjectDragActive_.load(std::memory_order_acquire) ||
            actorPlacementDragActive_.load(std::memory_order_acquire)) {
            out = {};
            out.editorInteractionHold = true;
            return out;
        }

        const bool active = sessionActive_.load(std::memory_order_acquire);
        const bool pointer = pointerMode_.load(std::memory_order_acquire);
        const auto mode = mode_.load(std::memory_order_acquire);
        auto& settings = Cinema::Settings::SettingsStore::GetSingleton();

        // FirstPerson reserves Q/E for POV roll in both backends. Player keeps
        // native yaw/pitch and consumes only roll here; R33 NPC POV additionally
        // consumes the direct Cinema look deltas accumulated above.
        if (active && !pointer && mode == Cinema::Camera::CameraModeKind::FirstPerson) {
            const auto rollLeftIndex = static_cast<std::size_t>(Cinema::Settings::LogicalAction::RollLeft);
            const auto rollRightIndex = static_cast<std::size_t>(Cinema::Settings::LogicalAction::RollRight);
            out.rollLeft = heldEdges_[rollLeftIndex].load(std::memory_order_acquire);
            out.rollRight = heldEdges_[rollRightIndex].load(std::memory_order_acquire);
            return out;
        }

        if (!AllowCameraInput(active, pointer, mode)) return out;
        const bool externalProvider = externalControlsActive_.load(std::memory_order_acquire);
        const bool providerOrbit = IsOrbitFamily(mode) && externalProvider;
        const auto cameraKeyDown = [this, externalProvider,active,pointer](std::uint32_t scanCode) noexcept {
            return scanCode != 0 && !DopeShortcutOwned(scanCode,active,pointer,PoseCtrlDown()) &&
                (!externalProvider || !IsExternalNativeKey(scanCode)) && IsScanCodeDown(scanCode);
        };
        if (providerOrbit) {
            const auto& p = externalControls_;
            if (!providerWasdNavMode_.load(std::memory_order_acquire)) {
                const bool up = cameraKeyDown(p.orbitUp);
                const bool down = cameraKeyDown(p.orbitDown);
                const bool left = cameraKeyDown(p.orbitLeft);
                const bool right = cameraKeyDown(p.orbitRight);
                const bool panModifier = cameraKeyDown(p.panModifier);
                const bool lensModifier = cameraKeyDown(p.lensModifier);
                const auto axes = ComposeProviderOrbitKeyboardAxes(
                    up, down, left, right, panModifier, lensModifier);
                out.orbitKeyX = axes.orbitX;
                out.orbitKeyY = axes.orbitY;
                out.panKeyX = axes.panX;
                out.panKeyY = axes.panY;
                out.zoomAxis = axes.zoom;
                out.fovAxis = axes.fov;
            }
            // Q/E Roll remains a camera control in both CAMERA and OSTIM_NAV.
            out.rollLeft = cameraKeyDown(p.rollLeft);
            out.rollRight = cameraKeyDown(p.rollRight);
        } else {
            // ButtonEvent edge-held state is authoritative for ordinary Cinema roll.
            // Native Player POV was handled above before the generic camera gate.
            const auto rollLeftIndex = static_cast<std::size_t>(Cinema::Settings::LogicalAction::RollLeft);
            const auto rollRightIndex = static_cast<std::size_t>(Cinema::Settings::LogicalAction::RollRight);
            out.rollLeft = heldEdges_[rollLeftIndex].load(std::memory_order_acquire);
            out.rollRight = heldEdges_[rollRightIndex].load(std::memory_order_acquire);
        }
        if (mode == Cinema::Camera::CameraModeKind::Drone) {
            if (!externalProvider || !providerWasdNavMode_.load(std::memory_order_acquire)) {
                out.forward = cameraKeyDown(settings.ScanCode(Cinema::Settings::LogicalAction::DroneForward));
                out.backward = cameraKeyDown(settings.ScanCode(Cinema::Settings::LogicalAction::DroneBackward));
                out.left = cameraKeyDown(settings.ScanCode(Cinema::Settings::LogicalAction::DroneLeft));
                out.right = cameraKeyDown(settings.ScanCode(Cinema::Settings::LogicalAction::DroneRight));
            }
            out.precision = cameraKeyDown(settings.ScanCode(Cinema::Settings::LogicalAction::DronePrecision));
            out.up = leftMouse_.load(std::memory_order_acquire);
            out.down = rightMouse_.load(std::memory_order_acquire);
        }
        return out;
    }

    void InputRouter::ClearTransient() noexcept
    {
        orbitX_.store(0); orbitY_.store(0); panX_.store(0); panY_.store(0);
        lookX_.store(0); lookY_.store(0); zoomSteps_.store(0); fovSteps_.store(0);
        leftMouse_.store(false); rightMouse_.store(false); middleMouse_.store(false);
    }

    void InputRouter::ArmRebind(Cinema::Settings::LogicalAction action) noexcept
    {
        rebind_.store(action, std::memory_order_release);
    }

    void InputRouter::CancelRebind() noexcept
    {
        rebind_.store(Cinema::Settings::LogicalAction::Count, std::memory_order_release);
    }

    bool InputRouter::RebindArmed() const noexcept
    {
        return rebind_.load(std::memory_order_acquire) != Cinema::Settings::LogicalAction::Count;
    }
}
