#pragma once

#include <atomic>

namespace Cinema::Compat
{
    class ImprovedCameraCompat final
    {
    public:
        static ImprovedCameraCompat& GetSingleton() noexcept;

        void Probe() noexcept;
        void Refresh() noexcept;
        [[nodiscard]] bool Detected() const noexcept { return detected_.load(std::memory_order_acquire); }
        [[nodiscard]] const char* ModuleName() const noexcept;

    private:
        std::atomic_bool detected_{ false };
        std::atomic_int moduleKind_{ 0 };  // 0 absent, 1 ImprovedCameraSE.dll, 2 alternate NG name
        bool loggedPresence_{};
    };
}
