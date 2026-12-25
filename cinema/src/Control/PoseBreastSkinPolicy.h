#pragma once

#include <array>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include <limits>

namespace Cinema::Control::PoseBreastSkinPolicy
{
    using Palette = std::array<float, 12>;

    template <class Frame>
    [[nodiscard]] bool FiniteFrame(const Frame& frame) noexcept
    {
        if (!std::isfinite(frame.scale) || frame.scale <= 1.0e-6F ||
            !std::isfinite(frame.translate.x) || !std::isfinite(frame.translate.y) ||
            !std::isfinite(frame.translate.z)) return false;
        for (unsigned r = 0; r < 3; ++r)
            for (unsigned c = 0; c < 3; ++c)
                if (!std::isfinite(frame.rotate.entry[r][c])) return false;
        return true;
    }

    template <class Frame>
    [[nodiscard]] bool SameFrame(const Frame& a, const Frame& b) noexcept
    {
        if (!FiniteFrame(a) || !FiniteFrame(b)) return false;
        constexpr float epsilon = 1.0e-4F;
        const auto samePosition = [](float x, float y) noexcept {
            // Skyrim world coordinates can be large. Allow float rounding of
            // local inheritance without treating Cinema's output as dynamics.
            const auto tolerance = 1.0e-4F + 4.0F * std::numeric_limits<float>::epsilon() *
                std::max(std::abs(x), std::abs(y));
            return std::abs(x - y) <= tolerance;
        };
        if (std::abs(a.scale - b.scale) > epsilon ||
            !samePosition(a.translate.x, b.translate.x) ||
            !samePosition(a.translate.y, b.translate.y) ||
            !samePosition(a.translate.z, b.translate.z)) return false;
        for (unsigned r = 0; r < 3; ++r)
            for (unsigned c = 0; c < 3; ++c)
                if (std::abs(a.rotate.entry[r][c] - b.rotate.entry[r][c]) > epsilon) return false;
        return true;
    }


    // Native CalcBoneMatrices can reuse its current palette for the frame.
    // The bone's live world may already be Cinema's authoring publication;
    // decode the actual native skin output before temporarily replacing it.
    template <class Frame>
    [[nodiscard]] bool DecodeNativePaletteWorld(const float* source,
        const Frame& skinToBone, Frame& out) noexcept
    {
        if (!source || !FiniteFrame(skinToBone)) return false;
        for (unsigned i = 0; i < 12; ++i)
            if (!std::isfinite(source[i])) return false;
        Frame matrix{};
        matrix.scale = std::sqrt(source[0] * source[0] + source[4] * source[4] +
            source[8] * source[8]);
        if (!std::isfinite(matrix.scale) || matrix.scale <= 1.0e-6F) return false;
        for (unsigned r = 0; r < 3; ++r)
            for (unsigned c = 0; c < 3; ++c)
                matrix.rotate.entry[r][c] = source[r * 4 + c] / matrix.scale;
        // NiTransform has uniform positive scale. Reject corrupt, sheared or
        // reflected matrices rather than turn them into an apparent simulation.
        constexpr float tolerance = 2.0e-3F;
        for (unsigned a = 0; a < 3; ++a) {
            for (unsigned b = a; b < 3; ++b) {
                float dot{};
                for (unsigned r = 0; r < 3; ++r)
                    dot += matrix.rotate.entry[r][a] * matrix.rotate.entry[r][b];
                if (std::abs(dot - (a == b ? 1.0F : 0.0F)) > tolerance) return false;
            }
        }
        const auto& r = matrix.rotate.entry;
        const auto determinant = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
            r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
            r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
        if (std::abs(determinant - 1.0F) > tolerance) return false;
        matrix.translate = { source[3], source[7], source[11] };
        // Native output is world * skinToBone, in three row-major float4s.
        const auto world = matrix * skinToBone.Invert();
        if (!FiniteFrame(world)) return false;
        out = world;
        return true;
    }

    // Advance once per publication, not once per material/shader using the skin.
    // Seed after a discontinuity so old actors/meshes never supply motion history.
    class PaletteHistory final
    {
    public:
        const Palette& Observe(const Palette& current, std::uint64_t generation,
            bool continuous) noexcept
        {
            if (!valid_ || !continuous) {
                current_ = previous_ = current;
                generation_ = generation;
                valid_ = true;
            } else if (generation != generation_) {
                previous_ = current_;
                current_ = current;
                generation_ = generation;
            }
            return previous_;
        }

    private:
        Palette current_{}, previous_{};
        std::uint64_t generation_{};
        bool valid_{};
    };

    // Pose and simulation have separate parents. Extract the simulation's
    // deviation from the native rest LOCAL, then carry it through the authored
    // chain. Repeating this with the same raw frame cannot accumulate edits.
    template <class Frame>
    [[nodiscard]] bool IsAuthoredPhysicsInput(const Frame& authoredParent,
        const Frame& authoredWorld, const Frame& restLocal,
        const Frame& physicsParent, const Frame& physicsWorld) noexcept
    {
        if (!FiniteFrame(authoredParent) || !FiniteFrame(authoredWorld) ||
            !FiniteFrame(restLocal) || !FiniteFrame(physicsParent) ||
            !FiniteFrame(physicsWorld)) return false;
        const auto authoredLocal = authoredParent.Invert() * authoredWorld;
        const auto simulatedLocal = physicsParent.Invert() * physicsWorld;
        // Neutral, unedited parents are valid inputs: their dynamic children
        // must still compose. Only a non-rest authored local copied back as
        // simulation is rejected, preventing the helper from being doubled.
        return !SameFrame(authoredLocal, restLocal) && SameFrame(simulatedLocal, authoredLocal);
    }

    template <class Frame>
    [[nodiscard]] bool ComposePhysicsWorld(
        const Frame& composedParent, const Frame& authoredParent,
        const Frame& authoredWorld, const Frame& restLocal,
        const Frame& physicsParent, const Frame& physicsWorld, Frame& out) noexcept
    {
        if (!FiniteFrame(composedParent) || !FiniteFrame(authoredParent) ||
            !FiniteFrame(authoredWorld) || !FiniteFrame(restLocal) ||
            !FiniteFrame(physicsParent) || !FiniteFrame(physicsWorld) ||
            IsAuthoredPhysicsInput(authoredParent, authoredWorld, restLocal,
                physicsParent, physicsWorld)) return false;
        const auto authoredLocal = authoredParent.Invert() * authoredWorld;
        const auto simulatedLocal = physicsParent.Invert() * physicsWorld;
        const auto result = composedParent * authoredLocal * restLocal.Invert() * simulatedLocal;
        if (!FiniteFrame(result)) return false;
        out = result;
        return true;
    }

    template <class Frame>
    [[nodiscard]] Frame ReferenceRestLocal(
        const Frame& skeletonReference, const Frame& actorRestLocal) noexcept
    {
        auto result = skeletonReference;
        // Physics writes world. The actor's load/equipment profile owns these
        // local offsets; capture once before replacing the skeleton with New Pose.
        result.translate = actorRestLocal.translate;
        return result;
    }

    template <class Frame>
    [[nodiscard]] bool BuildWorldPalette(
        const Frame& authoredWorld, const Frame& skinToBone, Palette& out) noexcept
    {
        const auto transform = authoredWorld * skinToBone;
        Palette candidate{};
        for (unsigned row = 0; row < 3; ++row) {
            for (unsigned col = 0; col < 3; ++col)
                candidate[row * 4 + col] = transform.rotate.entry[row][col] * transform.scale;
        }
        candidate[3] = transform.translate.x;
        candidate[7] = transform.translate.y;
        candidate[11] = transform.translate.z;
        for (const auto value : candidate)
            if (!std::isfinite(value)) return false;
        out = candidate;
        return true;
    }

    class TemporaryPalette final
    {
    public:
        TemporaryPalette() = default;
        TemporaryPalette(const TemporaryPalette&) = delete;
        TemporaryPalette& operator=(const TemporaryPalette&) = delete;
        ~TemporaryPalette() { (void)Restore(); }

        bool Apply(bool referencePose, float* destination, const Palette& authored) noexcept
        {
            if (!referencePose || !destination || matrix_) return false;
            for (const auto value : authored)
                if (!std::isfinite(value)) return false;
            matrix_ = destination;
            replacement_ = authored;
            std::memcpy(original_.data(), matrix_, sizeof(original_));
            std::memcpy(matrix_, replacement_.data(), sizeof(replacement_));
            return true;
        }

        bool Restore() noexcept
        {
            if (!matrix_) return true;
            const bool owned = std::memcmp(matrix_, replacement_.data(), sizeof(replacement_)) == 0;
            if (owned) std::memcpy(matrix_, original_.data(), sizeof(original_));
            matrix_ = nullptr;
            return owned;
        }

    private:
        float* matrix_{};
        Palette original_{}, replacement_{};
    };
}
