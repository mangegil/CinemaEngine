#pragma once

namespace Cinema::Events
{
    class EventAdapterRuntime final
    {
    public:
        static EventAdapterRuntime& GetSingleton() noexcept;
        [[nodiscard]] bool Install() noexcept;
    private:
        bool installed_{};
    };
}
