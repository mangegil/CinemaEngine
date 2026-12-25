#pragma once
#include <array>
#include <string_view>
namespace Cinema::Skyrim::GeneratedPosePoleHelpers
{
    struct Binding final { std::string_view meshKey; std::array<float,3> anchorLocal; };
    // Asset centroid expressed in the matching calibrated middle-joint bind.
    // Centered vertices plus this anchor reconstruct every authored NIF vertex.
    inline constexpr std::array<Binding,4> Bindings{{
        Binding{"__pole_l_knee", {-0.595719993F, 3.680295944F, -2.948140860F}},
        Binding{"__pole_r_knee", {0.594822109F, 3.679885626F, -2.947732687F}},
        Binding{"__pole_l_elbow", {1.379592061F, -1.360701203F, -2.824188709F}},
        Binding{"__pole_r_elbow", {-1.379838943F, -1.359670401F, -2.824632883F}},
    }};
    [[nodiscard]] inline const Binding* Find(std::string_view key) noexcept
    { for (const auto& b : Bindings) if (b.meshKey == key) return &b; return nullptr; }
}
