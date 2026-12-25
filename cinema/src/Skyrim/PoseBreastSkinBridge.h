#pragma once

#include <cstdint>
#include <array>
#include "RE/N/NiTransform.h"

namespace RE { class Actor; class NiAVObject; }

namespace Cinema::Skyrim::PoseBreastSkinBridge
{
    bool Install() noexcept;
    struct NativeBase final { RE::NiAVObject* bone{}; RE::NiAVObject* anchor{}; RE::NiTransform world{}; };
    void CaptureReferenceBase(RE::Actor* actor, const std::array<NativeBase, 6>& bases) noexcept;
    void PublishReference(RE::Actor* actor, std::uint64_t auditSequence) noexcept;
    void Clear() noexcept;
}
