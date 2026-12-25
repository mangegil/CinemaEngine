#pragma once

namespace Cinema::Input
{
    // Mouse gameplay mappings are suppressed by Cinema's pre-dispatch gate.
    // Only the private menu replay temporarily maps physical LMB to native Click.
    // Restore the original InputEvent before any other sink or domain observes it.
    [[nodiscard]] constexpr bool ShouldNormalizeMenuPointerClick(bool pointer,
        bool consoleModal,bool mouse,bool leftButton) noexcept
    {return pointer&&!consoleModal&&mouse&&leftButton;}
}
