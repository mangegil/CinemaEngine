#pragma once

#include "Camera/CameraContracts.h"
#include "Core/CommandInbox.h"
#include "Settings/SettingIds.h"

#include "RE/Skyrim.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace Cinema::Input
{
    class InputRouter final : public RE::BSTEventSink<RE::InputEvent*>
    {
    public:
        static InputRouter& GetSingleton() noexcept;
        [[nodiscard]] bool Register() noexcept;
        void ConfigureSession(bool active, bool pointerMode, Cinema::Camera::CameraModeKind mode) noexcept;
        // HF14A19: Player POV uses Skyrim's real FirstPerson input dispatch.
        // This flag selects the native filtered pass-through lane; Actor POV is
        // intentionally disabled in the A19 foundation.
        void SetNativePlayerPovLook(bool active) noexcept;
        void ConfigureExternalControls(bool active, const Cinema::Core::ExternalControlProfile& profile) noexcept;
        // R20: keep Cinema as BSInputDeviceManager sink index 0 for the full
        // active-session lifetime. Late mod sink registration must not silently
        // move the exclusive gateway behind an unrelated InputEvent sink.
        [[nodiscard]] bool RefreshExclusiveGatewayAuthority() noexcept;
        // Main-thread maintenance for trusted provider sinks that may register
        // after provider Begin (notably OStim Prism). Never call the resolver
        // from inside BSInputDeviceManager notification.
        void RefreshExternalProviderReplayTargets() noexcept;
        // BF26C fallback for provider camera/helper keys that can disappear from
        // ButtonEvent delivery while OStim owns the native TFC input context.
        // Uses physical keyboard state and shares the same edge latches as the
        // normal event path, so a delivered ButtonEvent cannot double-fire.
        void TickExternalProviderKeyboardFallback() noexcept;
        [[nodiscard]] Cinema::Camera::CameraInputFrame ConsumeCameraFrame() noexcept;
        void ClearTransient() noexcept;
        void ArmRebind(Cinema::Settings::LogicalAction action) noexcept;
        void CancelRebind() noexcept;
        void ArmWorldPick() noexcept { worldPickArmed_.store(true, std::memory_order_release); }
        void CancelWorldPick() noexcept { worldPickArmed_.store(false, std::memory_order_release); }
        void SetAnimationBrowserWheelCapture(bool active) noexcept { animationBrowserWheelCapture_.store(active, std::memory_order_release); }
        void SetFaceBrowserWheelCapture(bool active) noexcept { faceBrowserWheelCapture_.store(active, std::memory_order_release); }
        void SetAudioBrowserWheelCapture(bool active) noexcept { audioBrowserWheelCapture_.store(active, std::memory_order_release); }
        void SetBehaviorBrowserWheelCapture(bool active,std::uint64_t identity=0) noexcept
        {behaviorWheelIdentity_.store(identity,std::memory_order_release);behaviorBrowserWheelCapture_.store(active,std::memory_order_release);}
        void SetWorldMarkerBrowserWheelCapture(bool active) noexcept { worldMarkerBrowserWheelCapture_.store(active,std::memory_order_release); }
        void SetBodyMorphBrowserWheelCapture(bool active) noexcept { bodyMorphBrowserWheelCapture_.store(active,std::memory_order_release); }
        void SetEquipmentBrowserWheelCapture(bool active) noexcept { equipmentBrowserWheelCapture_.store(active,std::memory_order_release); }
        void SetDialogueBrowserWheelCapture(bool active) noexcept { dialogueBrowserWheelCapture_.store(active, std::memory_order_release); }
        void SetDialogueTextCapture(bool active) noexcept;
        [[nodiscard]] bool DialogueTextCapture() const noexcept { return dialogueTextCapture_.load(std::memory_order_acquire); }
        [[nodiscard]] bool DialogueTextFinishRequested() const noexcept { return dialogueTextFinishRequested_.load(std::memory_order_acquire); }
        // R45P5ZF: Cinema side docks own pointer presses before any world editor.
        // Bit 0 = left dock, bit 1 = right dock. InputRouter performs the cursor
        // hit test synchronously on the native mouse edge, avoiding UI-frame lag.
        void SetWorldEditorUiDockCapture(bool leftActive, bool rightActive) noexcept
        {
            const std::uint8_t mask = static_cast<std::uint8_t>((leftActive ? 0x1U : 0U) | (rightActive ? 0x2U : 0U));
            worldEditorUiDockMask_.store(mask, std::memory_order_release);
        }
        // R45P5Q: Pose world manipulation owns the pointer independently from
        // camera controls. Published atomically because input dispatch and the
        // runtime command consumer must agree on the same gesture lifetime.
        void SetWorldObjectDragActive(bool active) noexcept;
        void SetActorPlacementDragActive(bool active) noexcept;
        void SetActorPlacementInputEnabled(bool enabled) noexcept
        {
            actorPlacementInputEnabled_.store(enabled, std::memory_order_release);
        }
        void SetActorPoseWorldDragActive(bool active) noexcept;
        [[nodiscard]] bool ActorPoseWorldDragActive() const noexcept { return actorPoseWorldDragActive_.load(std::memory_order_acquire); }
        [[nodiscard]] bool RebindArmed() const noexcept;
        [[nodiscard]] bool OwnsPhysicalInput() const noexcept;
        [[nodiscard]] bool StandaloneMovementFree() const noexcept;
        [[nodiscard]] bool ContainsStandaloneOpeningEdge(RE::InputEvent* const* events) const noexcept;
        // HF14A19: true only while Player POV owns Skyrim native FirstPerson look
        // and Camera mode is active. InputDispatchFirewall uses this to forward a
        // filtered ORIGINAL event chain through Skyrim's normal dispatcher.
        [[nodiscard]] bool NativePlayerPovPassThroughActive() const noexcept;
        [[nodiscard]] bool AllowNativePlayerPovRawEvent(RE::InputEvent* event) const noexcept;
        // HF14A19R8: unlocked gameplay domains use the preserved ORIGINAL Skyrim
        // dispatcher, never Cinema's synthetic PlayerControls movement replay.
        [[nodiscard]] bool NativeGameplayPassThroughActive() const noexcept;
        [[nodiscard]] bool AllowNativeGameplayRawEvent(RE::InputEvent* event) const noexcept;

        RE::BSEventNotifyControl ProcessEvent(
            RE::InputEvent* const* events,
            RE::BSTEventSource<RE::InputEvent*>*) override;

    private:
        [[nodiscard]] bool PromoteToFront() noexcept;
        [[nodiscard]] static bool IsScanCodeDown(std::uint32_t code) noexcept;
        [[nodiscard]] bool Submit(Cinema::Core::CommandKind kind, std::uint64_t arg0 = 0, std::uint64_t arg1 = 0) noexcept;
        void HandleKeyboard(RE::ButtonEvent* button, std::uint32_t code, bool down) noexcept;
        void FilterVanillaButton(RE::ButtonEvent* button) noexcept;
        void DispatchExclusiveVanilla(RE::InputEvent* const* events, RE::BSTEventSource<RE::InputEvent*>* source) noexcept;
        void DispatchExternalProviderNative(RE::InputEvent* const* events, RE::BSTEventSource<RE::InputEvent*>* source) noexcept;
        [[nodiscard]] std::uint32_t ProviderNavigationTarget(std::uint32_t scanCode) const noexcept;
        [[nodiscard]] bool DispatchProviderNavigationSynthetic(std::uint32_t providerKeyCode, bool pressed, const char* action, const char* source) noexcept;
        void ReleaseProviderNavigationSyntheticIfUp(
            std::atomic_bool& physicalLatch,
            std::atomic<std::uint32_t>& syntheticTarget,
            bool physicalDown,
            const char* action,
            const char* source) noexcept;
        void ForceReleaseProviderNavigationSynthetic(
            std::atomic_bool& physicalLatch,
            std::atomic<std::uint32_t>& syntheticTarget,
            const char* action,
            const char* source) noexcept;
        void ForceReleaseProviderDirectionalNavigation(const char* source) noexcept;
        void ForceReleaseAllProviderNavigation(const char* source) noexcept;
        void SetProviderWasdNavigationMode(bool navigation, const char* source) noexcept;
        void ResolveExternalProviderReplayTargets() noexcept;
        void ClearExternalProviderReplayTargets() noexcept;
        [[nodiscard]] bool IsExternalNativeKey(std::uint32_t providerKeyCode) const noexcept;
        [[nodiscard]] bool IsCinemaOwnedKeyboardKey(std::uint32_t scanCode) const noexcept;
        [[nodiscard]] static std::uint32_t ProviderKeyCode(const RE::ButtonEvent* button) noexcept;
        [[nodiscard]] bool WorldEditorUiDockOwnsCursor() const noexcept;
        [[nodiscard]] bool GateActive() const noexcept;
        void SyncNativePlayerPovReadiness() noexcept;
        void AcquireNativePlayerPovReadiness() noexcept;
        void ReleaseNativePlayerPovReadiness() noexcept;
        static void SuppressVanillaUserEvent(RE::ButtonEvent* button) noexcept;

        std::atomic_bool registered_{};
        std::atomic_bool sessionActive_{};
        std::atomic_bool exclusiveOpeningEdge_{};
        std::atomic<std::uint64_t> exclusiveDispatchCount_{};
        std::atomic_bool pointerMode_{ false };
        std::atomic<Cinema::Camera::CameraModeKind> mode_{ Cinema::Camera::CameraModeKind::Orbit };
        std::atomic_bool nativePlayerPovLook_{};
        // HF14A19R6: cooperative lease for the actual Skyrim native look route.
        // It only repairs state left stale by the TFC -> FirstPerson host handoff;
        // no mouse deltas are synthesized and LookHandler is never called directly.
        bool nativePovReadinessOwned_{};
        bool nativePovLookingWasEnabled_{};
        bool nativePovIgnoreKeyboardMouseWas_{};
        bool nativePovBlockPlayerInputWas_{};
        bool nativePovChangedLooking_{};
        bool nativePovChangedIgnoreKeyboardMouse_{};
        bool nativePovChangedBlockPlayerInput_{};
        std::uint32_t nativePovTfcContextsScrubbed_{};
        std::atomic<Cinema::Settings::LogicalAction> rebind_{ Cinema::Settings::LogicalAction::Count };
        std::array<std::atomic_bool, static_cast<std::size_t>(Cinema::Settings::LogicalAction::Count)> heldEdges_{};

        std::atomic<float> orbitX_{};
        std::atomic<float> orbitY_{};
        std::atomic<float> panX_{};
        std::atomic<float> panY_{};
        std::atomic<float> lookX_{};
        std::atomic<float> lookY_{};
        std::atomic_int zoomSteps_{};
        std::atomic_int fovSteps_{};
        std::atomic_bool leftMouse_{};
        std::atomic_bool rightMouse_{};
        std::atomic_bool middleMouse_{};
        std::atomic_bool worldPickArmed_{};
        // R45P5ZF active Cinema UI side-dock ownership mask. World-editor Press
        // is blocked synchronously while the native MenuCursor is inside a dock.
        std::atomic<std::uint8_t> worldEditorUiDockMask_{};
        // R45P5Q authoritative lifetime of a successful Pose world drag.
        std::atomic_bool actorPoseWorldDragActive_{};
        std::atomic_bool worldObjectDragActive_{};
        std::atomic_bool actorPlacementDragActive_{};
        std::atomic_bool actorPlacementInputEnabled_{};
        // HF7A-HF1: while the Animation Player dock is visible, plain mouse
        // wheel scrolls the browser instead of zooming Orbit. The FoV modifier
        // keeps Shift+wheel (or the configured modifier) available for camera FoV.
        std::atomic_bool animationBrowserWheelCapture_{};
        // HF12: Face Editor uses the same hover-local wheel ownership model in
        // both standalone Cinema and OCinema/provider layouts.
        std::atomic_bool faceBrowserWheelCapture_{};
        // HF14A19R43: WORLD Audio adopts the proven hover-local wheel model in
        // both standalone and OCinema/provider layouts.
        std::atomic_bool audioBrowserWheelCapture_{};
        std::atomic_bool worldMarkerBrowserWheelCapture_{};
        std::atomic_bool behaviorBrowserWheelCapture_{};
        std::atomic<std::uint64_t> behaviorWheelIdentity_{};
        std::atomic_bool dialogueBrowserWheelCapture_{};
        std::atomic_bool bodyMorphBrowserWheelCapture_{};
        std::atomic_bool equipmentBrowserWheelCapture_{};
        std::atomic_bool dialogueTextCapture_{};
        std::atomic_bool dialogueTextFinishRequested_{};

        // Provider control profile is installed only by the main-thread runtime.
        // InputEvent dispatch and ConsumeCameraFrame are also main-thread paths.
        Cinema::Core::ExternalControlProfile externalControls_{};
        std::atomic_bool externalControlsActive_{};
        // External providers such as OStim keep ownership of their native input.
        // Cinema observes camera controls but must not hard-stop the global chain.
        std::atomic_bool providerSelectHeld_{};
        std::array<std::atomic_bool, 4> providerNavDirectionHeld_{};
        // Target key that has actually received a synthetic DOWN. Zero means no
        // outstanding provider button lifecycle exists for that physical source.
        std::atomic<std::uint32_t> providerSelectSyntheticTarget_{};
        std::array<std::atomic<std::uint32_t>, 4> providerNavSyntheticTargets_{};
        std::atomic_bool providerWasdNavMode_{};
        std::atomic_bool providerWasdModeToggleHeld_{};
        std::atomic_bool providerAutoHeld_{};
        std::atomic_bool providerFreeHeld_{};
        std::atomic_bool providerNativeReplayActive_{};
        std::atomic<std::uint64_t> providerKeyTraceCount_{};
        std::atomic<std::uint64_t> providerMouseTraceCount_{};
        std::atomic<std::uint64_t> providerDirectMouseTick_{};
        std::atomic_bool consoleOverlayOpen_{};
        std::atomic_bool consoleCharReplayObserved_{};
        static constexpr std::size_t kMaxProviderReplaySinks = 8;
        std::array<RE::BSTEventSink<RE::InputEvent*>*, kMaxProviderReplaySinks> providerReplaySinks_{};
        std::size_t providerReplaySinkCount_{};
        std::atomic<std::uint64_t> providerReplayDispatchCount_{};
        std::atomic_bool providerReplayRefreshRequested_{};
        std::size_t providerReplayTargetModuleCount_{};
        std::size_t providerReplayCoveredModuleCount_{};
        std::uint64_t providerReplayRefreshDeadlineMs_{};
        std::uint64_t providerReplayLastAttemptMs_{};
    };
}
