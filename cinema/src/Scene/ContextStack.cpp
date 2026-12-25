#include "Scene/ContextStack.h"

namespace Cinema::Scene
{
    ContextStackResult ContextStack::Push(const SceneDescriptor& descriptor) noexcept
    {
        if (!descriptor.IsStructurallyValid()) return ContextStackResult::Invalid;
        if (size_ >= frames_.size()) return ContextStackResult::Full;
        if (size_ != 0) {
            const auto& parent = frames_[size_ - 1].descriptor;
            if (descriptor.parentToken != parent.sessionToken) return ContextStackResult::ParentMismatch;
            frames_[size_ - 1].suspended = true;
        } else if (descriptor.parentToken != 0) {
            return ContextStackResult::ParentMismatch;
        }
        frames_[size_++] = Frame{ descriptor, false };
        return ContextStackResult::Applied;
    }

    ContextStackResult ContextStack::Pop(Cinema::Events::ContextToken token, Cinema::Events::Generation generation) noexcept
    {
        if (size_ == 0) return ContextStackResult::Stale;
        const auto& top = frames_[size_ - 1].descriptor;
        if (top.sessionToken != token || top.generation != generation) return ContextStackResult::Stale;
        frames_[--size_] = {};
        if (size_ != 0) frames_[size_ - 1].suspended = false;
        return ContextStackResult::Applied;
    }

    void ContextStack::Clear() noexcept
    {
        for (auto& frame : frames_) frame = {};
        size_ = 0;
    }

    const SceneDescriptor* ContextStack::Top() const noexcept
    {
        return size_ == 0 ? nullptr : &frames_[size_ - 1].descriptor;
    }

    ContextStackSnapshot ContextStack::Snapshot() const noexcept
    {
        ContextStackSnapshot snapshot{};
        snapshot.depth = size_;
        if (size_ != 0) snapshot.activeToken = frames_[size_ - 1].descriptor.sessionToken;
        for (std::size_t i = 0; i < size_; ++i) if (frames_[i].suspended) ++snapshot.suspendedCount;
        return snapshot;
    }
}
