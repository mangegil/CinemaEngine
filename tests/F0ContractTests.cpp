#include <CinemaAPI/V1.h>
#include "Cinema/Core/F0Core.h"

#include <cstdint>
#include <type_traits>

int main()
{
    using namespace CinemaAPI::V1;

    static_assert(kAbiVersion == 1u);
    static_assert(Cinema::Core::F0ContractVersion() == 1u);
    static_assert(sizeof(Identity) == sizeof(std::uint64_t) * 5u);
    static_assert(std::is_trivial_v<Identity> && std::is_standard_layout_v<Identity>);
    static_assert(std::is_trivial_v<CinemaAPIv1> && std::is_standard_layout_v<CinemaAPIv1>);

    constexpr auto empty = EmptyAPI();
    static_assert(empty.structSize == sizeof(CinemaAPIv1));
    static_assert(empty.abiVersion == kAbiVersion);
    static_assert(empty.capabilities == 0u);
    static_assert(empty.Submit == nullptr);
    static_assert(empty.CopyState == nullptr);
    static_assert(empty.RegisterSink == nullptr);
    static_assert(empty.UnregisterSink == nullptr);
    static_assert(!HasCapability(empty, CAP_RUNTIME_SESSION));

    const Identity zero{};
    if (zero.sessionId != 0 || zero.hostId != 0 || zero.sceneEpoch != 0 ||
        zero.writerEpoch != 0 || zero.sequence != 0) {
        return 1;
    }

    return 0;
}
