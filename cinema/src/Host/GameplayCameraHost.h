#pragma once

#include "Cinema/Core/Identity.h"
#include "Host/HostObservationLedger.h"

namespace RE { class ThirdPersonState; }

namespace Cinema::Host
{
    // Standalone Orbit/Auto host. Unlike CinemaTFCHost this host never
    // enters native FreeCameraState; it keeps Skyrim on the normal gameplay
    // camera so PlayerControls locomotion remains authoritative.
    class GameplayCameraHost final
    {
    public:
        static GameplayCameraHost& GetSingleton() noexcept;

        [[nodiscard]] bool Start(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept;
        [[nodiscard]] bool End(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept;
        void ObserveBegin(RE::ThirdPersonState* state) noexcept;
        void PollBegin() noexcept;
        void ForceRelease() noexcept;
        [[nodiscard]] bool OwnsGameplayCamera() const noexcept { return ownsGameplay_; }
        [[nodiscard]] bool BeginArmed() const noexcept { return beginArmed_; }

    private:
        void Record(HostObservationKind kind, const Cinema::Core::Identity& hint, std::uint64_t stamp) noexcept;
        [[nodiscard]] bool SameSessionHostScene(const Cinema::Core::Identity& identity) const noexcept;

        Cinema::Core::Identity identity_{};
        std::uint64_t sourceSequence_{};
        bool ownsGameplay_{};
        bool beginArmed_{};
    };
}
