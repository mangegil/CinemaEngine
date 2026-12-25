#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace Cinema::Control::EquipmentPolicy
{
    constexpr std::uint32_t kRows = 16, kMaxEntries = 200000, kMaxQuantity = 999;
    constexpr std::uint64_t Identity(std::uint32_t actor, std::uint32_t generation) noexcept
    { return (std::uint64_t(generation) << 32U) | actor; }
    constexpr bool Current(std::uint64_t shown, std::uint32_t actor, std::uint32_t generation) noexcept
    { return actor && generation && shown == Identity(actor, generation); }
    constexpr std::size_t Offset(std::size_t offset, std::size_t count, std::size_t rows) noexcept
    { return rows && count > rows ? std::min(offset, count - rows) : 0; }
    inline std::string Lower(std::string text)
    { for (auto& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A'; return text; }
    inline bool Matches(std::string_view name, std::string_view plugin, std::string_view query)
    { const auto q = Lower(std::string(query)); return q.empty() || Lower(std::string(name)).find(q) != std::string::npos || Lower(std::string(plugin)).find(q) != std::string::npos; }
    inline std::string ArmorSlots(std::uint32_t mask)
    {
        constexpr const char* names[] = {"Head", "Hair", "Body", "Hands", "Forearms", "Amulet", "Ring", "Feet", "Calves", "Shield", "Tail", "Long Hair", "Circlet", "Ears"};
        std::string out;
        for (unsigned bit = 0; bit < 32; ++bit) if (mask & (std::uint32_t(1) << bit)) {
            if (!out.empty()) out += ", ";
            out += std::to_string(bit + 30) + " " + (bit < 14 ? names[bit] : "Slot");
        }
        return out.empty() ? "No armor slot" : out;
    }
    constexpr bool MayToggle(bool pending, bool present, bool equippable, bool wornNow, bool wornShown) noexcept
    { return !pending && present && equippable && wornNow == wornShown; }
    // Inventory flags acknowledge a native request; rendered equipment also
    // needs a live model owner and a later-frame model readback.
    constexpr bool ModelReady(bool required, bool known, bool present) noexcept
    { return !required || (known && present); }
    constexpr bool Committed(bool wantedWorn, bool worn, bool modelRequired,
        bool modelKnown, bool modelPresent, bool laterFrame) noexcept
    { return laterFrame && worn == wantedWorn && (!modelRequired || (modelKnown && modelPresent == wantedWorn)); }
    constexpr bool RepairModel(bool worn, bool modelRequired, bool modelKnown, bool modelPresent) noexcept
    { return worn && !ModelReady(modelRequired, modelKnown, modelPresent); }
    // CyberCritters.esp owns these exact presentation pairs. A shared slot or
    // similar item name alone is never sufficient to follow a replacement.
    constexpr std::array<std::uint32_t,10> kCyberShoes{0x888,0x88A,0x88C,0x88E,0x890,0x892,0x894,0x896,0x898,0x89A};
    constexpr std::array<std::uint32_t,10> kCyberShoesNS{0xE15,0xE17,0xE19,0xE1B,0xE1D,0xE1F,0xE21,0xE23,0xE25,0xE27};
    constexpr std::uint32_t CyberShoeBase(std::uint32_t local) noexcept {
        for (std::size_t n=0;n<kCyberShoes.size();++n)
            if(local==kCyberShoes[n]||local==kCyberShoesNS[n])return kCyberShoes[n];
        return 0;
    }
    constexpr std::uint32_t CyberShoePartner(std::uint32_t local) noexcept {
        for (std::size_t n=0;n<kCyberShoes.size();++n) {
            if(local==kCyberShoes[n])return kCyberShoesNS[n];
            if(local==kCyberShoesNS[n])return kCyberShoes[n];
        }
        return 0;
    }
    constexpr std::int32_t OwnedExcess(std::int32_t current, std::int32_t baseline, std::int32_t owned) noexcept
    { return std::min(std::max(0,owned),std::max(0,current-std::max(0,baseline))); }
}
