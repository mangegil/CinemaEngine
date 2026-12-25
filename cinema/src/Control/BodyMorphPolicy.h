#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace Cinema::Control::BodyMorphPolicy
{
    inline constexpr std::string_view kPreviewKey = "Cinema.SessionBodyMorph";
    inline constexpr float kMinimum = -1.0F, kMaximum = 2.0F;
    inline constexpr std::uint32_t kCommitIntervalMs = 120;
    inline constexpr std::uint64_t Identity(std::uint32_t actor, std::uint32_t generation) noexcept
    { return (static_cast<std::uint64_t>(actor) << 32U) | generation; }
    inline constexpr bool Current(std::uint64_t shown, std::uint32_t actor, std::uint32_t generation) noexcept
    { return actor && generation && shown == Identity(actor, generation); }
    inline bool Near(float a, float b) noexcept
    { return std::isfinite(a) && std::isfinite(b) && std::fabs(a-b) <= 0.0001F; }
    inline float FromSlider(std::uint32_t value) noexcept
    { return kMinimum + (kMaximum-kMinimum)*static_cast<float>(std::min(value,1000U))/1000.0F; }
    inline std::uint32_t ToSlider(float value) noexcept
    { return std::isfinite(value) ? static_cast<std::uint32_t>(std::lround(std::clamp((value-kMinimum)/(kMaximum-kMinimum),0.0F,1.0F)*1000.0F)) : 0; }
    // The foreign keys remain untouched. Solve only Cinema's contribution.
    inline float Contribution(float desired, float foreignSum, std::uint32_t foreignCount, std::uint32_t mode) noexcept
    { return mode == 1 ? desired*static_cast<float>(foreignCount+1U)-foreignSum : desired-foreignSum; }
    inline std::uint32_t NameID(std::string_view name) noexcept
    { std::uint32_t h=2166136261U;for(unsigned char c:name){h^=c;h*=16777619U;}return h?h:1U; }
}
