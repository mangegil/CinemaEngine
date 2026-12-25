#pragma once

namespace Cinema::Control::ProviderHeadtrackingPolicy
{
    // BF27A-2-HF3: an external provider may intentionally disable the
    // animation-graph headtracking gates while it owns full-body animation.
    // Cinema only re-opens those gates for the single provider participant
    // whose Head Look authority it currently owns.
    [[nodiscard]] constexpr bool ShouldBridgeGraph(
        bool isProviderSceneActor,
        bool ownsHeadLook) noexcept
    {
        return isProviderSceneActor && ownsHeadLook;
    }

    // Normal ownership changes inside a live provider scene return the graph
    // variables to the state observed at bind. At normal provider terminal,
    // ownership hands back to the provider's own unlock path instead: writing
    // the old (usually false) values after OStim unlocks would create a race and
    // could leave vanilla headtracking disabled after the scene.
    [[nodiscard]] constexpr bool ShouldRestoreObservedGraphState(
        bool graphOverrideOwned,
        bool providerTerminalHandoff) noexcept
    {
        return graphOverrideOwned && !providerTerminalHandoff;
    }
}
