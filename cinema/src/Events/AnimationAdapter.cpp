#include "Events/AnimationAdapter.h"
#include "Events/EventAdapterRegistry.h"
#include "Runtime/MainThreadEventPump.h"

#include <spdlog/spdlog.h>

namespace Cinema::Events
{
    void RegisterAnimationAdapterProofGate() noexcept
    {
        Runtime::MainThreadEventPump::GetSingleton().AdapterRegistry().SetStatus(
            AdapterId::Animation, AdapterProofState::Disabled, kProofSemanticLimited);
        spdlog::info("REL-EVENT-01 BLOCKED adapter=Animation reason=allowlisted-graph-source-not-proven-in-F2");
    }
}
