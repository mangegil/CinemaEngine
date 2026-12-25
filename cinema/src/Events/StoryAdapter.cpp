#include "Events/StoryAdapter.h"
#include "Events/EventAdapterRegistry.h"
#include "Runtime/MainThreadEventPump.h"

#include <spdlog/spdlog.h>

namespace Cinema::Events
{
    void RegisterStoryAdapterProofGate() noexcept
    {
        Runtime::MainThreadEventPump::GetSingleton().AdapterRegistry().SetStatus(
            AdapterId::Story, AdapterProofState::Disabled, kProofSemanticLimited);
        spdlog::info("REL-EVENT-01 BLOCKED adapter=Story reason=no-explicit-first-party-binding-in-F2");
    }
}
