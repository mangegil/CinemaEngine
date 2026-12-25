#pragma once
#include <atomic>
#include <cstdint>
#include <utility>

namespace Cinema::Control
{
    class CombatAIGatePolicy final
    {
    public:
        void Begin() noexcept {active_.store(true,std::memory_order_seq_cst);}
        void End() noexcept {active_.store(false,std::memory_order_seq_cst);}
        [[nodiscard]] bool Active() const noexcept {return active_.load(std::memory_order_seq_cst);}
        [[nodiscard]] bool Quiescent() const noexcept {return nativeInFlight_.load(std::memory_order_seq_cst)==0;}
        [[nodiscard]] std::uint64_t Suppressed() const noexcept {return suppressed_.load(std::memory_order_relaxed);}
        template<class Original> void Dispatch(bool eligibleNPC,Original&& original)
        {
            if(!eligibleNPC){std::forward<Original>(original)();return;}
            if(Active()){suppressed_.fetch_add(1,std::memory_order_relaxed);return;}
            nativeInFlight_.fetch_add(1,std::memory_order_seq_cst);
            struct Exit final {
                std::atomic_uint32_t& counter;
                ~Exit(){counter.fetch_sub(1,std::memory_order_seq_cst);}
            } exit{nativeInFlight_};
            // Arming may occur between the first test and increment. The second
            // test prevents a new original call after a quiescent entry read.
            if(Active()){suppressed_.fetch_add(1,std::memory_order_relaxed);return;}
            std::forward<Original>(original)();
        }
    private:
        std::atomic_bool active_{};
        std::atomic_uint32_t nativeInFlight_{};
        std::atomic_uint64_t suppressed_{};
    };
}
