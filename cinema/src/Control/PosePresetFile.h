#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Cinema pose authoring data. No live actor pointers or per-session attachments
// are ever serialized. This is NOT Havok HKX animation data.
namespace Cinema::Control {
struct PosePresetDelta final {
    std::string bone{};
    std::array<float, 7> channels{}; // translation XYZ, rotation XYZ, scale
};
struct PosePresetSemantic final {
    std::string bone{};
    std::array<float, 3> channels{}; // semantic Bend / Swing / Twist
};
struct PosePresetData final {
    std::uint32_t baseMode{};
    std::vector<PosePresetDelta> bones{};
    std::vector<PosePresetDelta> breast{};
    std::vector<PosePresetSemantic> semantic{};
};
class PosePresetFile final {
public:
    [[nodiscard]] static std::filesystem::path SlotPath(std::uint32_t slot);
    [[nodiscard]] static bool Validate(const PosePresetData& data) noexcept;
    [[nodiscard]] static std::uint64_t HashPayload(const std::string& text) noexcept;
    [[nodiscard]] static bool Save(const std::filesystem::path& path,
        const PosePresetData& data, std::string& error) noexcept;
    [[nodiscard]] static bool Load(const std::filesystem::path& path,
        PosePresetData& data, std::string& error) noexcept;
};
}