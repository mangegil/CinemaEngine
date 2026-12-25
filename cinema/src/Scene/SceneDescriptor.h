#pragma once

#include "Events/EventSignal.h"

#include <array>
#include <cstdint>
#include <type_traits>

namespace Cinema::Scene
{
    enum class SceneKind : std::uint8_t
    {
        OStim,
        Dialogue,
        CinematicCombat,
        ScriptedEvent
    };

    enum class TriggerOrigin : std::uint8_t
    {
        Unknown,
        Provider,
        Quest,
        Scene,
        Dialogue,
        Package,
        Story,
        Script,
        Editor
    };

    struct ActorRole final
    {
        Cinema::Events::ActorHandle actor{};
        std::uint32_t roleKey{};
        std::uint8_t slot{};
    };

    struct AnchorSnapshot final
    {
        Cinema::Events::ActorHandle actor{};
        Cinema::Events::StableKey nodeKey{};
        std::uint32_t flags{};
    };

    struct SceneDescriptor final
    {
        SceneKind kind{};
        Cinema::Events::ProviderId providerId{};
        Cinema::Events::StableKey bindingKey{};
        Cinema::Events::StableKey phaseKey{};
        TriggerOrigin triggerOrigin{ TriggerOrigin::Unknown };
        Cinema::Events::ContextToken sessionToken{};
        Cinema::Events::ContextToken parentToken{};
        Cinema::Events::Generation generation{};
        Cinema::Events::ControlProfileId controlProfile{};
        std::array<ActorRole, 8> actors{};
        std::uint8_t actorCount{};
        AnchorSnapshot anchor{};

        [[nodiscard]] bool IsStructurallyValid() const noexcept
        {
            return sessionToken != 0 && generation != 0 && actorCount <= actors.size();
        }
    };

    static_assert(std::is_trivially_copyable_v<SceneDescriptor>);
}
