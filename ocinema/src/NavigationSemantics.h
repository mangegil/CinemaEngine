#pragma once

#include <algorithm>
#include <charconv>
#include <cctype>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>

namespace OCinema::NavigationSemantics
{
    enum class Role : unsigned char
    {
        Other,
        Previous,
        Next,
        Hub,
        Climax
    };

    struct StageIdentity
    {
        std::string stem;
        int ordinal{ 1 };
        bool explicitOrdinal{ false };
        bool valid{ false };
    };

    [[nodiscard]] inline std::string LowerCopy(std::string_view value)
    {
        std::string result(value);
        std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return result;
    }

    [[nodiscard]] inline bool ContainsAny(
        std::string_view value,
        std::initializer_list<std::string_view> needles) noexcept
    {
        for (const auto needle : needles) {
            if (value.find(needle) != std::string_view::npos) return true;
        }
        return false;
    }

    // BF26E: stage identity is intentionally lexical and local to the set of
    // navigation choices OStim already exposed. It does NOT reconstruct the
    // OStim graph. Supported proven pack conventions:
    //   Foo_4, Foo-4, Foo4, and suffixless Foo as implicit stage 1.
    // Only the final digit run is considered, so Foo01_4 keeps Foo01 as stem.
    [[nodiscard]] inline StageIdentity ParseStageIdentity(std::string_view sceneId)
    {
        StageIdentity out{};
        auto value = LowerCopy(sceneId);
        if (value.empty()) return out;

        std::size_t digitStart = value.size();
        while (digitStart > 0 && std::isdigit(static_cast<unsigned char>(value[digitStart - 1]))) {
            --digitStart;
        }

        if (digitStart == value.size()) {
            out.stem = std::move(value);
            out.ordinal = 1;
            out.explicitOrdinal = false;
            out.valid = !out.stem.empty();
            return out;
        }

        int ordinal = 0;
        const char* begin = value.data() + digitStart;
        const char* end = value.data() + value.size();
        const auto parsed = std::from_chars(begin, end, ordinal);
        if (parsed.ec != std::errc{} || parsed.ptr != end || ordinal <= 0) return out;

        value.resize(digitStart);
        if (!value.empty() && (value.back() == '_' || value.back() == '-')) value.pop_back();
        if (value.empty()) return out;

        out.stem = std::move(value);
        out.ordinal = ordinal;
        out.explicitOrdinal = true;
        out.valid = true;
        return out;
    }

    [[nodiscard]] inline bool SameStageFamily(const StageIdentity& a, const StageIdentity& b) noexcept
    {
        return a.valid && b.valid && !a.stem.empty() && a.stem == b.stem;
    }

    // Returns a positive directional distance when candidate is a valid stage
    // in the requested direction; 0 means not a stage candidate. Exact
    // adjacency therefore has rank 1 and always wins over skipped ordinals.
    [[nodiscard]] inline int DirectionalStageDistance(
        const StageIdentity& current,
        const StageIdentity& candidate,
        bool previous) noexcept
    {
        if (!SameStageFamily(current, candidate)) return 0;
        const int delta = candidate.ordinal - current.ordinal;
        if (previous) return delta < 0 ? -delta : 0;
        return delta > 0 ? delta : 0;
    }

    // Semantic fallback retained for graphs whose IDs do not encode a stage
    // sequence. sceneId is the first hop; destinationId is final destination.
    [[nodiscard]] inline Role Classify(
        std::string_view sceneId,
        std::string_view destinationId,
        std::string_view description,
        std::string_view icon)
    {
        const auto scene = LowerCopy(sceneId);
        const auto destination = LowerCopy(destinationId);
        const auto text = LowerCopy(description);
        const auto image = LowerCopy(icon);

        // Climax must win over Next because converted packs often label the
        // final route as "Next (Climax)" while using the climax symbol.
        if (ContainsAny(image, { "/symbols/climax", "symbols/climax" }) ||
            ContainsAny(text, { "climax", "_nav_climax" })) {
            return Role::Climax;
        }

        if (ContainsAny(image, { "/symbols/next", "symbols/next" }) ||
            ContainsAny(text, { "_nav_next", "next" })) {
            return Role::Next;
        }

        // Generic return is Previous. Only explicit hub metadata is Hub.
        if (ContainsAny(text, { "hub" }) ||
            ContainsAny(scene, { "hub" }) ||
            ContainsAny(destination, { "hub" })) {
            return Role::Hub;
        }

        if (ContainsAny(image, { "/symbols/return", "symbols/return" }) ||
            ContainsAny(text, { "_nav_return", "return", "back" })) {
            return Role::Previous;
        }

        return Role::Other;
    }
}
