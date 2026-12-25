#pragma once
#include <SKSE/SKSE.h>
#include <array>
#include <cstddef>
#include <cstdint>
namespace Cinema::Control::FsmpBreastPoseBridge {
struct Target final {
    std::array<float,3> matchWorld{};
    std::array<float,3> translation{};
    std::array<float,9> rotation{};
    std::uint32_t actorFormId{};
    std::uint8_t side{};
    std::uint8_t chainIndex{};
};
struct Telemetry final {
    bool connected{}, preStepSeen{}, postStepSeen{};
    std::int32_t objectCount{};
    std::uint64_t published{}, restores{}, overlays{};
    std::uint32_t boundMask{};
};
bool Register() noexcept;
void HandlePluginMessage(SKSE::MessagingInterface::Message*);
void PublishTargets(const Target*, std::size_t) noexcept;
void ClearTargets() noexcept;
Telemetry GetTelemetry() noexcept;
}
