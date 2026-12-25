#pragma once

namespace Cinema::Control::PoseBreastAuthority
{
    // New Pose writes the full reference skeleton after native physics.
    // Edit Current leaves dynamic Breast01/02/03 owned by the FSMP bridge.
    [[nodiscard]] constexpr bool UsesPhysicsOverlay(bool referencePose) noexcept
    { return !referencePose; }

    // The live FSMP frame wrapper can write dynamic worlds after Cinema's
    // earlier pump (including its suspended/paused writeTransform path).
    // Always finish that entire chain before enforcing New Pose presentation.
    template <class Chain, class Finalize>
    void ChainThenFinalize(Chain chain, Finalize finalize) noexcept
    {
        chain();
        finalize();
    }

    template <class Node>
    [[nodiscard]] bool FinalizeReferenceWorld(bool referencePose, Node* node) noexcept
    {
        if (!referencePose || !node || !node->parent) return false;
        // FSMP writes world, while reference authoring owns the evaluated local.
        // Do not re-apply a delta, re-run controllers, or change a rigid body.
        node->world = node->parent->world * node->local;
        node->previousWorld = node->world;
        return true;
    }

    template <class Frame>
    [[nodiscard]] Frame PresentationLocal(
        bool referencePose, const Frame& liveLocal, const Frame& manualDelta) noexcept
    {
        // Reference locals already contain manual authoring. Virtual physics
        // presentation composes that authoring onto the untouched dynamic local.
        return referencePose ? liveLocal : liveLocal * manualDelta;
    }
}
