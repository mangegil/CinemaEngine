#pragma once

#include "Runtime/MainThreadEventPump.h"

#include <cstdint>

namespace Cinema::Diagnostics
{
    void TracePumpInstall(std::uintptr_t callsite, std::uintptr_t vanillaTarget,
        std::uintptr_t previousTarget, bool chained) noexcept;
    void TracePumpTick(const Cinema::Runtime::PumpSnapshot& snapshot, float dt) noexcept;
    void TracePumpSnapshot(const char* reason, const Cinema::Runtime::PumpSnapshot& snapshot) noexcept;
    void TracePumpThreadViolation(std::uint32_t currentThreadId, std::uint32_t expectedThreadId) noexcept;
}
