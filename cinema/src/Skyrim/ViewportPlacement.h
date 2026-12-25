#pragma once
#include "RE/Skyrim.h"
#include <array>

namespace Cinema::Skyrim
{
    struct ViewportCreatePlacement final
    {
        RE::NiPoint3 eye{}, position{}, direction{};
        RE::NiMatrix3 cameraRotation{};
        std::array<float,16> projection{};
        RE::TESObjectCELL* cell{};
        float distance{};
        float screenX{},screenY{};
        bool shortened{};
    };
    [[nodiscard]] RE::TESObjectCELL* AttachedCellAt(const RE::NiPoint3& position) noexcept;
    [[nodiscard]] bool BuildViewportDestinationPlacement(ViewportCreatePlacement& out, const char*& reason) noexcept;
    [[nodiscard]] bool BuildViewportCreatePlacement(ViewportCreatePlacement& out, const char*& reason) noexcept;
}
