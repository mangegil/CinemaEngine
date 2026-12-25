#include "Events/EventAdapterRuntime.h"
#include "Events/ActorWorldAdapter.h"
#include "Events/AnimationAdapter.h"
#include "Events/DialogueAdapter.h"
#include "Events/PackageAdapter.h"
#include "Events/ProviderEventAdapter.h"
#include "Events/QuestAdapter.h"
#include "Events/SceneAdapter.h"
#include "Events/StoryAdapter.h"

#include <spdlog/spdlog.h>

namespace Cinema::Events
{
    EventAdapterRuntime& EventAdapterRuntime::GetSingleton() noexcept { static EventAdapterRuntime value; return value; }

    bool EventAdapterRuntime::Install() noexcept
    {
        if (installed_) return true;
        RegisterSceneAdapterProofGate();
        RegisterPackageAdapterProofGate();
        RegisterStoryAdapterProofGate();
        RegisterAnimationAdapterProofGate();
        RegisterProviderEventAdapterProofGate();
        const bool quest = QuestAdapter::GetSingleton().Install();
        const bool dialogue = DialogueAdapter::GetSingleton().Install();
        const bool actorWorld = ActorWorldAdapter::GetSingleton().Install();
        installed_ = quest && dialogue && actorWorld;
        if (!installed_) {
            spdlog::critical("REL-EVENT-01 FAIL required F2 typed event sink registration failed quest={} dialogue={} actorWorld={}",
                quest ? 1 : 0, dialogue ? 1 : 0, actorWorld ? 1 : 0);
        }
        return installed_;
    }
}
