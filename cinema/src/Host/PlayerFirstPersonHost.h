#pragma once

#include "Cinema/Core/Identity.h"
#include "Host/HostObservationLedger.h"

namespace Cinema::Host
{
    // HF14A19R21: conceptual Player POV host backed by physical Skyrim
    // ThirdPersonState. The final render camera receives a complete optical pose elsewhere;
    // canonical body/skeleton/animation ownership stays entirely native 3P.
    class PlayerFirstPersonHost final
    {
    public:
        static PlayerFirstPersonHost& GetSingleton() noexcept;

        [[nodiscard]] bool Start(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept;
        [[nodiscard]] bool End(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept;
        void Poll() noexcept;
        void ForceRelease() noexcept;

        [[nodiscard]] bool OwnsFirstPerson() const noexcept { return ownsFirstPerson_; }
        [[nodiscard]] bool BeginArmed() const noexcept { return beginArmed_; }
        [[nodiscard]] bool EndArmed() const noexcept { return endArmed_; }

    private:
        void Record(HostObservationKind kind, std::uint64_t stamp) noexcept;
        [[nodiscard]] bool SameSessionHostScene(const Cinema::Core::Identity& identity) const noexcept;

        Cinema::Core::Identity identity_{};
        std::uint64_t sourceSequence_{};
        bool ownsFirstPerson_{};
        bool beginArmed_{};
        bool endArmed_{};
        std::uint32_t thirdPersonStableSamples_{};
    };
}
