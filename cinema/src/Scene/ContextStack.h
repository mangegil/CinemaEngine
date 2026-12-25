#pragma once

#include "Scene/SceneDescriptor.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace Cinema::Scene
{
    enum class ContextStackResult : std::uint8_t
    {
        Applied,
        Invalid,
        ParentMismatch,
        Full,
        Stale
    };

    struct ContextStackSnapshot final
    {
        std::size_t depth{};
        Cinema::Events::ContextToken activeToken{};
        std::uint64_t suspendedCount{};
    };

    class ContextStack final
    {
    public:
        static constexpr std::size_t kCapacity = 8;

        [[nodiscard]] ContextStackResult Push(const SceneDescriptor& descriptor) noexcept;
        [[nodiscard]] ContextStackResult Pop(Cinema::Events::ContextToken token, Cinema::Events::Generation generation) noexcept;
        void Clear() noexcept;
        [[nodiscard]] const SceneDescriptor* Top() const noexcept;
        [[nodiscard]] ContextStackSnapshot Snapshot() const noexcept;

    private:
        struct Frame final
        {
            SceneDescriptor descriptor{};
            bool suspended{};
        };
        std::array<Frame, kCapacity> frames_{};
        std::size_t size_{};
    };
}
