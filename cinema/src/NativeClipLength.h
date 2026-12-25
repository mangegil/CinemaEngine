#pragma once
#include <cstdint>
#include <optional>
// F3l R10: how long the game clip under an actor is. A timeline made longer holds the last frame of its clip, while the clip
// itself starts over past its end, so the clock that drives it stops there.
namespace Cinema::Control {
    void NoteNativeClip(std::uint32_t actor,float duration) noexcept;
    std::optional<float> NativeClipLengthOf(std::uint32_t actor) noexcept;
    float NativeClipTime(std::uint32_t actor,float time) noexcept;
    // F3l R21: the clips of an OStim scene share one clock, and a scene partner that reaches the end of its clip starts over. The
    // last frame of the editor is the last frame of every actor, so that clock stops just before the end.
    float SceneClipTime(std::uint32_t actor,float time) noexcept;
}
