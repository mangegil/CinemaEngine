#pragma once

#include <cmath>

namespace Cinema::Control::PosePoleTransaction
{
    // Pole may change bend, but its captured endpoint must remain stationary.
    // A finite, partial improvement is allowed for the bounded solver.
    [[nodiscard]] inline bool AcceptPreview(
        float endpointError, float initialPoleError, float finalPoleError) noexcept
    {
        return std::isfinite(endpointError) && endpointError >= 0.0F &&
            endpointError <= 0.20F &&
            std::isfinite(initialPoleError) && initialPoleError >= 0.0F &&
            initialPoleError <= 2.0F &&
            std::isfinite(finalPoleError) && finalPoleError >= 0.0F &&
            finalPoleError <= 2.0F &&
            finalPoleError <= initialPoleError + 1.0e-4F;
    }

    [[nodiscard]] inline bool HasDragMotion(
        float dx, float dy, float width, float height) noexcept
    {
        if (!std::isfinite(dx) || !std::isfinite(dy) ||
            !std::isfinite(width) || !std::isfinite(height) ||
            width <= 0.0F || height <= 0.0F) return false;
        const float px = dx * width, py = dy * height;
        return px * px + py * py > 4.0F;
    }

    template <class Frame>
    [[nodiscard]] bool IsFiniteHelperFrame(const Frame& frame) noexcept
    {
        if (!std::isfinite(frame.scale) || frame.scale <= 1.0e-6F ||
            !std::isfinite(frame.translate.x) || !std::isfinite(frame.translate.y) ||
            !std::isfinite(frame.translate.z)) return false;
        for (unsigned row = 0; row < 3U; ++row)
            for (unsigned col = 0; col < 3U; ++col)
                if (!std::isfinite(frame.rotate.entry[row][col])) return false;
        return true;
    }

    // Visible control geometry belongs to the current middle joint and its
    // immutable NIF offset. A free solver target must never become mesh state.
    template <class Frame, class Point>
    [[nodiscard]] bool BuildAuthoredHelperFrame(
        const Frame& jointWorld, const Point& authoredAnchor, Frame& helperWorld) noexcept
    {
        if (!IsFiniteHelperFrame(jointWorld) ||
            !std::isfinite(authoredAnchor.x) || !std::isfinite(authoredAnchor.y) ||
            !std::isfinite(authoredAnchor.z)) return false;
        Frame result = jointWorld;
        result.translate = jointWorld.translate +
            (jointWorld.rotate * authoredAnchor) * jointWorld.scale;
        if (!IsFiniteHelperFrame(result)) return false;
        helperWorld = result;
        return true;
    }

    // Restore authored bend priors, never historical PIN membership/targets.
    // Removed pins stay removed; new pins use the restored posture as fallback.
    template <class PreferenceMap, class ActivePins>
    void RestoreActivePinPreferences(
        PreferenceMap& current, const PreferenceMap& history,
        const ActivePins& activePins)
    {
        current.clear();
        for (const auto& [name, value] : history)
            if (activePins.contains(name)) current.emplace(name, value);
    }
}
