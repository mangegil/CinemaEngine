#pragma once
// F4e: a limb whose foot or hand is pinned keeps one freedom: the knee goes round the line from hip to foot. What the pointer asks
// for becomes that one angle here. No engine types, so that offline_limb.cpp can run it on the numbers of the real skeleton.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace Cinema::Control::PinnedLimb
{
    // What is left of a direction without its part along the unit axis.
    template<class V> [[nodiscard]] V Square(const V& axis, const V& out) noexcept { return out - axis * out.Dot(axis); }

    // The angle about the axis from one direction to the other, right-handed. None while either lies along the axis.
    template<class V> [[nodiscard]] std::optional<float> Between(const V& axis, const V& from, const V& to, float least = 0.05F) noexcept
    {
        const auto a = Square(axis, from), b = Square(axis, to);
        if (!(a.Length() > least) || !(b.Length() > least)) return std::nullopt;
        const float angle = std::atan2(axis.Dot(a.Cross(b)), a.Dot(b));
        return std::isfinite(angle) ? std::optional<float>(angle) : std::nullopt;
    }

    // The same angle, with as many whole turns as bring it nearest to where the limb is now.
    [[nodiscard]] inline float Nearest(float angle, float now) noexcept
    {
        constexpr float kTurn = 6.2831853F;
        return angle + kTurn * std::round((now - angle) / kTurn);
    }

    // A ring turns a bone about an axis of its own. With both ends of the limb held, the part about the line between them is what is
    // left. Bend lies square to that line and leaves nothing: 0, and the knee follows the pointer instead.
    [[nodiscard]] inline float RingGain(float along) noexcept
    {
        const float size = std::abs(along);
        return !(size >= 0.25F) ? 0.0F : std::copysign(std::max(size, 0.5F), along);
    }

    // The knee follows the pointer along its circle. (jx, jy): pixels it moves for one radian; size: the same if the circle were seen
    // face on. Seen from its edge it hardly moves on the screen, and must not spin for that.
    [[nodiscard]] inline float Follow(float dx, float dy, float jx, float jy, float size) noexcept
    {
        const float length = jx * jx + jy * jy + 0.09F * size * size;
        if (!(length > 1.0F)) return 0.0F;
        const float step = (dx * jx + dy * jy) / length;
        return std::isfinite(step) ? std::clamp(step, -0.35F, 0.35F) : 0.0F;
    }

    // From where the limb is towards `to`, as far as its joint goes. It walks there, so a stretch the joint cannot reach is never jumped.
    template<class Fits> [[nodiscard]] float Furthest(float from, float to, Fits&& fits)
    {
        if (!std::isfinite(to)) return from;
        const int steps = std::clamp(static_cast<int>(std::ceil(std::abs(to - from) / 0.05F)), 1, 512);
        float good = from;
        for (int step = 1; step <= steps; ++step) {
            const float at = step == steps ? to : from + (to - from) * static_cast<float>(step) / static_cast<float>(steps);
            if (fits(at)) {
                good = at;
                continue;
            }
            float bad = at;
            for (int half = 0; half < 8; ++half) {
                const float middle = (good + bad) * 0.5F;
                (fits(middle) ? good : bad) = middle;
            }
            break;
        }
        return good;
    }

    // Two sampled rows that hold the same pose. The tolerance is far below what a pin is measured with.
    template<class Row> [[nodiscard]] bool SamePose(const Row& a, const Row& b) noexcept
    {
        if (a.empty() || a.size() != b.size()) return false;
        const auto close = [](const auto& p, const auto& q, float by) {
            for (std::size_t i = 0; i < p.size(); ++i)
                if (!(std::abs(p[i] - q[i]) <= by)) return false;
            return true;
        };
        for (std::size_t t = 0; t < a.size(); ++t)
            if (!close(a[t].translation, b[t].translation, 1.0e-5F) || !close(a[t].rotation, b[t].rotation, 1.0e-6F) ||
                !close(a[t].scale, b[t].scale, 1.0e-6F)) return false;
        return true;
    }

    // How many frames of a curve differ from the frame before them, that is how many must be measured. Stops counting past the limit.
    template<class Row, class Motion>
    [[nodiscard]] std::uint32_t DifferentRows(const Motion& motion, std::size_t tracks, std::uint32_t limit)
    {
        std::vector<Row> row(tracks), last;
        std::uint32_t found = 0;
        for (std::uint32_t f = 0; f < motion.FrameCount() && found <= limit; ++f) {
            motion.Sample(motion.TimeAt(f), row);
            if (!SamePose(row, last)) { ++found; last = row; }
        }
        return found;
    }
}
