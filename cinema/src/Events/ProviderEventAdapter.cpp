#include "Events/ProviderEventAdapter.h"
#include "Events/EventAdapterRegistry.h"
#include "Runtime/MainThreadEventPump.h"

#include <spdlog/spdlog.h>

namespace Cinema::Events
{
    void RegisterProviderEventAdapterProofGate() noexcept
    {
        Runtime::MainThreadEventPump::GetSingleton().AdapterRegistry().SetStatus(
            AdapterId::Provider, AdapterProofState::Disabled, kProofSemanticLimited);
        spdlog::info("REL-EVENT-01 BLOCKED adapter=Provider reason=provider-registration-begins-F5");
    }
}
