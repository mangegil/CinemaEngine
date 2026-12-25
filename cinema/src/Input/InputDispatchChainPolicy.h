#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace Cinema::Input
{
    // BF26F-HF2: model the preserved pre-dispatch wrapper chain explicitly.
    // Every late hook normally saves Cinema as its original target. Once Cinema
    // reclaims the callsite, nested Cinema reentry must therefore advance to the
    // next preserved late wrapper instead of jumping straight to the install-time
    // base chain.
    enum class IdleDispatchChainObserveResult : unsigned char
    {
        Unchanged = 0,
        Added,
        Reordered,
        Full
    };

    template <std::size_t Capacity>
    class IdleDispatchChain final
    {
    public:
        static_assert(Capacity > 0);

        void Reset(std::uintptr_t baseTarget) noexcept
        {
            baseTarget_ = baseTarget;
            lateTargets_.fill(0);
            lateCount_ = 0;
        }

        [[nodiscard]] IdleDispatchChainObserveResult Observe(
            std::uintptr_t target,
            std::uintptr_t cinemaTarget) noexcept
        {
            if (target == 0 || target == cinemaTarget || target == baseTarget_) {
                return IdleDispatchChainObserveResult::Unchanged;
            }

            for (std::size_t i = 0; i < lateCount_; ++i) {
                if (lateTargets_[i] != target) continue;
                if (i == 0) return IdleDispatchChainObserveResult::Unchanged;

                for (std::size_t j = i; j > 0; --j) {
                    lateTargets_[j] = lateTargets_[j - 1];
                }
                lateTargets_[0] = target;
                return IdleDispatchChainObserveResult::Reordered;
            }

            if (lateCount_ >= Capacity) return IdleDispatchChainObserveResult::Full;
            for (std::size_t i = lateCount_; i > 0; --i) {
                lateTargets_[i] = lateTargets_[i - 1];
            }
            lateTargets_[0] = target;
            ++lateCount_;
            return IdleDispatchChainObserveResult::Added;
        }

        [[nodiscard]] std::uintptr_t TargetAtDepth(std::size_t depth) const noexcept
        {
            return depth < lateCount_ ? lateTargets_[depth] : baseTarget_;
        }

        [[nodiscard]] std::uintptr_t BaseTarget() const noexcept { return baseTarget_; }
        [[nodiscard]] std::uintptr_t OutermostTarget() const noexcept { return TargetAtDepth(0); }
        [[nodiscard]] std::size_t LateCount() const noexcept { return lateCount_; }

    private:
        std::uintptr_t baseTarget_{};
        std::array<std::uintptr_t, Capacity> lateTargets_{};
        std::size_t lateCount_{};
    };
}
