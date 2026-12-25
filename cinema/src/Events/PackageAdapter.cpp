#include "Events/PackageAdapter.h"
#include "Events/EventAdapterRegistry.h"
#include "Runtime/MainThreadEventPump.h"

#include <spdlog/spdlog.h>

namespace Cinema::Events
{
    void RegisterPackageAdapterProofGate() noexcept
    {
        Runtime::MainThreadEventPump::GetSingleton().AdapterRegistry().SetStatus(
            AdapterId::Package, AdapterProofState::Disabled, kProofSourceKnown);
        spdlog::info("REL-EVENT-01 BLOCKED adapter=Package reason=TESPackageEvent-layout-not-defined-in-CommonLibSSE-NG-3.7.0");
    }
}
