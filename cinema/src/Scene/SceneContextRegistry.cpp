#include "Scene/SceneContextRegistry.h"

namespace Cinema::Scene
{
    SceneContextRegistry::Record* SceneContextRegistry::Find(Cinema::Events::ContextToken token) noexcept
    {
        for (auto& record : records_) if (record.active && record.descriptor.sessionToken == token) return &record;
        return nullptr;
    }

    ContextRegistryResult SceneContextRegistry::OpenExplicit(SceneDescriptor descriptor, ContextStack& stack,
        Cinema::Events::ContextToken& outToken) noexcept
    {
        outToken = 0;
        Record* slot = nullptr;
        for (auto& record : records_) if (!record.active) { slot = &record; break; }
        if (!slot) { ++rejectedCount_; return ContextRegistryResult::Full; }

        descriptor.sessionToken = nextToken_++;
        descriptor.generation = nextGeneration_++;
        if (descriptor.actorCount > descriptor.actors.size()) { ++rejectedCount_; return ContextRegistryResult::Invalid; }
        const auto stackResult = stack.Push(descriptor);
        if (stackResult != ContextStackResult::Applied) { ++rejectedCount_; return ContextRegistryResult::StackRejected; }
        *slot = Record{ true, descriptor };
        outToken = descriptor.sessionToken;
        ++explicitOpenCount_;
        return ContextRegistryResult::Applied;
    }

    ContextRegistryResult SceneContextRegistry::CloseExplicit(Cinema::Events::ContextToken token,
        Cinema::Events::Generation generation, ContextStack& stack) noexcept
    {
        auto* record = Find(token);
        if (!record || record->descriptor.generation != generation) { ++rejectedCount_; return ContextRegistryResult::Stale; }
        if (stack.Pop(token, generation) != ContextStackResult::Applied) { ++rejectedCount_; return ContextRegistryResult::StackRejected; }
        *record = {};
        ++explicitCloseCount_;
        return ContextRegistryResult::Applied;
    }

    void SceneContextRegistry::ResetForTerminal() noexcept
    {
        for (auto& record : records_) record = {};
    }

    ContextRegistrySnapshot SceneContextRegistry::Snapshot() const noexcept
    {
        ContextRegistrySnapshot snapshot{};
        for (const auto& record : records_) if (record.active) ++snapshot.registered;
        snapshot.observedSignals = observedSignals_;
        snapshot.explicitOpenCount = explicitOpenCount_;
        snapshot.explicitCloseCount = explicitCloseCount_;
        snapshot.rejectedCount = rejectedCount_;
        return snapshot;
    }
}
