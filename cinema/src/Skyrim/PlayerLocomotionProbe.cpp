#include "Skyrim/PlayerLocomotionProbe.h"

#include "Input/InputRouter.h"

#include "RE/Skyrim.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace Cinema::Skyrim
{
    namespace
    {
        std::atomic_bool installed{};
        std::atomic_uint64_t standaloneTraceCount{};
        std::atomic_uint64_t vanillaTraceCount{};
        std::atomic_uint64_t recoveryTraceCount{};
        std::atomic<float> calibratedRunScale{};

        constexpr std::uint64_t kStandaloneTraceLimit = 64;
        constexpr std::uint64_t kVanillaTraceLimit = 12;
        constexpr std::uint64_t kRecoveryTraceLimit = 32;
        constexpr float kIntentEpsilon = 0.0001F;
        constexpr float kRequestedEpsilon = 0.0001F;
        constexpr float kMinLearnedScale = 20.0F;
        constexpr float kMaxLearnedScale = 1000.0F;

        [[nodiscard]] bool Executable(std::uintptr_t address) noexcept
        {
            MEMORY_BASIC_INFORMATION info{};
            if (::VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) != sizeof(info)) return false;
            if (info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
            const DWORD p = info.Protect & 0xFFU;
            return p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
        }

        [[nodiscard]] bool HasMovementIntent(const RE::PlayerControls* controls) noexcept
        {
            if (!controls) return false;
            const auto& v = controls->data.moveInputVec;
            return std::fabs(v.x) > kIntentEpsilon || std::fabs(v.y) > kIntentEpsilon;
        }

        [[nodiscard]] bool RequestedHorizontalZero(const RE::NiPoint3& requested) noexcept
        {
            return std::fabs(requested.x) <= kRequestedEpsilon &&
                   std::fabs(requested.y) <= kRequestedEpsilon;
        }

        [[nodiscard]] float VectorLength(const RE::NiPoint2& v) noexcept
        {
            return std::sqrt(v.x * v.x + v.y * v.y);
        }

        [[nodiscard]] float VectorLength(const RE::NiPoint3& v) noexcept
        {
            return std::sqrt(v.x * v.x + v.y * v.y);
        }

        void LearnVanillaScale(
            const RE::PlayerControls* controls,
            float delta,
            const RE::NiPoint3& requested) noexcept
        {
            if (!controls || delta <= 0.0F) return;
            const float intentLength = VectorLength(controls->data.moveInputVec);
            const float requestedLength = VectorLength(requested);
            if (intentLength < 0.90F || requestedLength <= kRequestedEpsilon) return;

            const float observed = requestedLength / (intentLength * delta);
            if (!std::isfinite(observed) || observed < kMinLearnedScale || observed > kMaxLearnedScale) return;

            const float prior = calibratedRunScale.load(std::memory_order_acquire);
            const float learned = prior > 0.0F ? (prior * 0.75F + observed * 0.25F) : observed;
            calibratedRunScale.store(learned, std::memory_order_release);
        }

        [[nodiscard]] float ResolveRecoveryScale(
            RE::PlayerCharacter* player,
            const RE::PlayerControls* controls) noexcept
        {
            const float learned = calibratedRunScale.load(std::memory_order_acquire);
            if (learned >= kMinLearnedScale && learned <= kMaxLearnedScale) return learned;
            if (!player || !controls) return 0.0F;

            const float vanillaSpeed = controls->data.running ? player->GetRunSpeed() : player->GetWalkSpeed();
            if (!std::isfinite(vanillaSpeed) || vanillaSpeed <= 0.0F) return 0.0F;
            return vanillaSpeed;
        }

        [[nodiscard]] RE::NiPoint3 BuildRecoveredRequest(
            RE::PlayerCharacter* player,
            const RE::PlayerControls* controls,
            float delta,
            const RE::NiPoint3& original) noexcept
        {
            RE::NiPoint3 recovered = original;
            if (!player || !controls || delta <= 0.0F) return recovered;

            RE::NiPoint2 intent = controls->data.moveInputVec;
            const float length = VectorLength(intent);
            if (length <= kIntentEpsilon) return recovered;
            if (length > 1.0F) {
                intent.x /= length;
                intent.y /= length;
            }

            const float scale = ResolveRecoveryScale(player, controls);
            if (scale <= 0.0F) return recovered;

            // BF25B source-derived contract:
            // BF25A vanilla calibration showed Actor::Move requested XY parallel
            // to PlayerControlsData::moveInputVec and magnitude ~= speed * dt.
            // Rebuild only that missing requested vector. Camera state, camera yaw,
            // camera root, and ThirdPerson/TFC state are never read or written.
            recovered.x = intent.x * scale * delta;
            recovered.y = intent.y * scale * delta;
            return recovered;
        }

        struct MoveHook final
        {
            static RE::bhkCharacterController* Thunk(
                RE::PlayerCharacter* self,
                float arg2,
                const RE::NiPoint3& requested) noexcept
            {
                const auto before = self ? self->GetPosition() : RE::NiPoint3{};
                auto* controls = RE::PlayerControls::GetSingleton();
                const auto moveVec = controls ? controls->data.moveInputVec : RE::NiPoint2{};
                const auto prevMoveVec = controls ? controls->data.prevMoveVec : RE::NiPoint2{};

                const auto& router = Cinema::Input::InputRouter::GetSingleton();
                const bool standaloneFree = router.StandaloneMovementFree();
                const bool cinemaOwnsInput = router.OwnsPhysicalInput();

                RE::NiPoint3 effectiveRequest = requested;
                bool recovered = false;
                if (self && controls && standaloneFree && HasMovementIntent(controls) &&
                    RequestedHorizontalZero(requested)) {
                    effectiveRequest = BuildRecoveredRequest(self, controls, arg2, requested);
                    recovered = !RequestedHorizontalZero(effectiveRequest);
                }

                auto* result = Original(self, arg2, effectiveRequest);

                if (!self || !HasMovementIntent(controls)) return result;

                const auto after = self->GetPosition();

                if (standaloneFree) {
                    const auto trace = standaloneTraceCount.fetch_add(1, std::memory_order_acq_rel);
                    if (trace < kStandaloneTraceLimit) {
                        spdlog::info(
                            "M1_LOCOMOTION actorMove trace={} lane=CINEMA_TFC_MOVEMENT_FREE moveVec=({:.4f},{:.4f}) prevMove=({:.4f},{:.4f}) arg2={:.5f} requestedIn=({:.3f},{:.3f},{:.3f}) requestedEffective=({:.3f},{:.3f},{:.3f}) recovered={} posBefore=({:.3f},{:.3f},{:.3f}) posAfter=({:.3f},{:.3f},{:.3f}) controller={} cameraMutation=NONE",
                            trace + 1,
                            moveVec.x, moveVec.y,
                            prevMoveVec.x, prevMoveVec.y,
                            arg2,
                            requested.x, requested.y, requested.z,
                            effectiveRequest.x, effectiveRequest.y, effectiveRequest.z,
                            recovered ? 1 : 0,
                            before.x, before.y, before.z,
                            after.x, after.y, after.z,
                            static_cast<const void*>(result));
                    }

                    if (recovered) {
                        const auto recoveryTrace = recoveryTraceCount.fetch_add(1, std::memory_order_acq_rel);
                        if (recoveryTrace < kRecoveryTraceLimit) {
                            spdlog::info(
                                "M1_LOCOMOTION recovery trace={} gate=ACTOR_MOVE_ZERO_REQUEST scale={:.3f} running={} sprinting={} intent=({:.4f},{:.4f}) requested=({:.3f},{:.3f},{:.3f}) cameraMutation=NONE",
                                recoveryTrace + 1,
                                ResolveRecoveryScale(self, controls),
                                controls->data.running ? 1 : 0,
                                self->IsSprinting() ? 1 : 0,
                                moveVec.x, moveVec.y,
                                effectiveRequest.x, effectiveRequest.y, effectiveRequest.z);
                        }
                    }
                } else if (!cinemaOwnsInput) {
                    LearnVanillaScale(controls, arg2, requested);
                    const auto trace = vanillaTraceCount.fetch_add(1, std::memory_order_acq_rel);
                    if (trace < kVanillaTraceLimit) {
                        spdlog::info(
                            "M1_LOCOMOTION calibration trace={} lane=VANILLA_GAMEPLAY moveVec=({:.4f},{:.4f}) prevMove=({:.4f},{:.4f}) arg2={:.5f} requested=({:.3f},{:.3f},{:.3f}) posBefore=({:.3f},{:.3f},{:.3f}) posAfter=({:.3f},{:.3f},{:.3f}) controller={} learnedScale={:.3f}",
                            trace + 1,
                            moveVec.x, moveVec.y,
                            prevMoveVec.x, prevMoveVec.y,
                            arg2,
                            requested.x, requested.y, requested.z,
                            before.x, before.y, before.z,
                            after.x, after.y, after.z,
                            static_cast<const void*>(result),
                            calibratedRunScale.load(std::memory_order_acquire));
                    }
                }

                return result;
            }

            static inline REL::Relocation<decltype(Thunk)> Original{};
        };
    }

    bool PlayerLocomotionProbe::Install() noexcept
    {
        if (installed.load(std::memory_order_acquire)) return true;
        if (REL::Module::get().version() != REL::Version{ 1, 5, 97, 0 }) return false;

        REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_PlayerCharacter[0] };
        const auto table = reinterpret_cast<const std::uintptr_t*>(vtable.address());
        constexpr std::size_t kActorMoveSlot = 0xC8;
        if (!Executable(table[kActorMoveSlot])) return false;

        MoveHook::Original = vtable.write_vfunc(kActorMoveSlot, MoveHook::Thunk);
        installed.store(true, std::memory_order_release);
        spdlog::info(
            "M1_LOCOMOTION bridge=INSTALLED target=PlayerCharacter::Move slot=0xC8 behavior=ZERO_REQUEST_RECOVERY cameraMutation=NONE traceLimitCinema={} traceLimitVanilla={} traceLimitRecovery={}",
            kStandaloneTraceLimit,
            kVanillaTraceLimit,
            kRecoveryTraceLimit);
        return true;
    }

    bool PlayerLocomotionProbe::IsInstalled() noexcept
    {
        return installed.load(std::memory_order_acquire);
    }
}
