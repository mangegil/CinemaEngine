#include "Events/SceneAdapter.h"
#include "Events/EventAdapterRegistry.h"
#include "Runtime/MainThreadEventPump.h"

#include <spdlog/spdlog.h>

namespace Cinema::Events
{
    void RegisterSceneAdapterProofGate() noexcept
    {
        Runtime::MainThreadEventPump::GetSingleton().AdapterRegistry().SetStatus(
            AdapterId::Scene, AdapterProofState::Disabled, kProofSourceKnown);
        spdlog::info("REL-EVENT-01 BLOCKED adapter=Scene reason=TESSceneEvent/TESScenePhaseEvent-layouts-not-defined-in-CommonLibSSE-NG-3.7.0");
    }
}
