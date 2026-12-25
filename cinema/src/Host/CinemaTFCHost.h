#pragma once

#include "Cinema/Core/Identity.h"
#include "Host/HostObservationLedger.h"
#include "Control/ActorInteractionPolicy.h"

namespace RE { class FreeCameraState; }

namespace Cinema::Host
{
    class CinemaTFCHost final
    {
    public:
        static CinemaTFCHost& GetSingleton() noexcept;
        [[nodiscard]] bool Start(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept;
        [[nodiscard]] bool AwaitExternalBegin(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept;
        [[nodiscard]] bool ArmExternalRecovery(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept;
        [[nodiscard]] bool StartRecovery(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept;
        [[nodiscard]] bool AdoptRecovery(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept;
        [[nodiscard]] bool End(const Cinema::Core::Identity& identity, std::uint64_t stamp) noexcept;
        void ForceRelease() noexcept;
        void ObserveBegin(RE::FreeCameraState*) noexcept;
        void ObserveEnd(RE::FreeCameraState*) noexcept;
        [[nodiscard]] bool OwnsNativeTfc() const noexcept { return ownsTfc_; }
        [[nodiscard]] bool BeginArmed() const noexcept { return beginArmed_; }
        [[nodiscard]] bool ConsumeUnexpectedEnd() noexcept;
        [[nodiscard]] std::uint64_t BeginActorInteraction() noexcept;
        void EndActorInteraction(std::uint64_t token) noexcept;

    private:
        void Record(HostObservationKind kind, const Cinema::Core::Identity& hint, std::uint64_t stamp) noexcept;
        Cinema::Core::Identity beginIdentity_{};
        Cinema::Core::Identity endIdentity_{};
        Cinema::Core::Identity recoveryIdentity_{};
        std::uint64_t sourceSequence_{};
        bool beginArmed_{};
        bool endArmed_{};
        bool recoveryArmed_{};
        bool ownsTfc_{};
        bool unexpectedEnd_{};
        bool suppressUnexpected_{};
        Control::ActorInteractionPolicy::CameraScope actorInteraction_{};
        Cinema::Core::Identity actorInteractionIdentity_{};
    };
}
