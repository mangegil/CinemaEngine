#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Cinema::Control::SilentDialoguePolicy
{
    inline constexpr std::size_t kMaxTextBytes = 4096;
    inline constexpr std::size_t kMaxGlyphs = 1024;
    inline constexpr float kMaxSeconds = 120.0F;
    using Phonemes = std::array<float, 16>;

    enum class Mode : std::uint8_t { Voice, PlayerLines, CustomText };
    [[nodiscard]] constexpr bool ValidMode(std::uint64_t value) noexcept { return value <= 2; }
    [[nodiscard]] constexpr bool AllowTextReplay(bool captured, bool console, bool character,
        bool keyboard, std::uint32_t scan = 0) noexcept
    { return captured && !console && (character || (keyboard && scan != 0x01 && scan != 0x29)); }
    [[nodiscard]] constexpr bool ScanBudgetAvailable(std::uint32_t records, std::uint64_t micros) noexcept
    { return records < 128 && micros < 750; }

    [[nodiscard]] inline std::optional<std::string> Normalize(std::string_view input)
    {
        if (input.size() > kMaxTextBytes) return std::nullopt;
        std::string result;
        result.reserve(input.size());
        bool space = true;
        std::size_t glyphs = 0;
        for (std::size_t p = 0; p < input.size();) {
            const auto start = p;
            auto c = static_cast<std::uint8_t>(input[p++]);
            std::uint32_t code = c;
            std::uint32_t more = 0;
            if (c >= 0xF0 && c <= 0xF4) { code = c & 7; more = 3; }
            else if (c >= 0xE0 && c <= 0xEF) { code = c & 15; more = 2; }
            else if (c >= 0xC2 && c <= 0xDF) { code = c & 31; more = 1; }
            else if (c >= 0x80) return std::nullopt;
            if (p + more > input.size()) return std::nullopt;
            for (std::uint32_t i = 0; i < more; ++i) {
                const auto next = static_cast<std::uint8_t>(input[p++]);
                if ((next & 0xC0) != 0x80) return std::nullopt;
                code = (code << 6) | (next & 63);
            }
            if ((more == 1 && code < 0x80) || (more == 2 && code < 0x800) ||
                (more == 3 && code < 0x10000) || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
                return std::nullopt;
            if (code == 0 || (code < 32 && code != '\n' && code != '\r' && code != '\t')) continue;
            if (code == ' ' || code == '\n' || code == '\r' || code == '\t' || code == 0xA0) {
                if (!space) result.push_back(' ');
                space = true;
                continue;
            }
            if (++glyphs > kMaxGlyphs) return std::nullopt;
            result.append(input.substr(start, p - start));
            space = false;
        }
        if (!result.empty() && result.back() == ' ') result.pop_back();
        return result;
    }

    // UTF-8 is validated before folding. Preserve display text; fold only the
    // pronunciation input, including common Latin diacritics in localized lines.
    [[nodiscard]] inline char Letter(std::string_view text, std::size_t& p) noexcept
    {
        const auto c = static_cast<std::uint8_t>(text[p++]);
        if (c < 128) return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : static_cast<char>(c);
        std::uint32_t code = c & (c < 0xE0 ? 31 : c < 0xF0 ? 15 : 7);
        const auto more = c < 0xE0 ? 1U : c < 0xF0 ? 2U : 3U;
        for (std::uint32_t i = 0; i < more; ++i) code = (code << 6) | (static_cast<std::uint8_t>(text[p++]) & 63);
        if ((code >= 0xC0 && code <= 0xC5) || (code >= 0xE0 && code <= 0xE5)) return 'a';
        if (code == 0xC7 || code == 0xE7) return 'c';
        if ((code >= 0xC8 && code <= 0xCB) || (code >= 0xE8 && code <= 0xEB)) return 'e';
        if ((code >= 0xCC && code <= 0xCF) || (code >= 0xEC && code <= 0xEF)) return 'i';
        if (code == 0xD1 || code == 0xF1) return 'n';
        if ((code >= 0xD2 && code <= 0xD6) || (code >= 0xF2 && code <= 0xF6)) return 'o';
        if ((code >= 0xD9 && code <= 0xDC) || (code >= 0xF9 && code <= 0xFC)) return 'u';
        if (code == 0x2019 || code == 0x2018) return '\'';
        if (code == 0x2026) return '.';
        if (code >= 0x300 && code <= 0x36F) return '\'';
        // Other scripts still produce a bounded generic articulation rather
        // than interpreting UTF-8 bytes as independent syllables.
        return '~';
    }

    struct Cue final { float begin{}, end{}; std::int8_t phoneme{ -1 }; float strength{}; };
    struct Plan final { std::vector<Cue> cues; float seconds{}; std::uint32_t spoken{}; };

    [[nodiscard]] inline Plan Build(std::string_view normalized)
    {
        Plan out;
        std::string letters;
        for (std::size_t p = 0; p < normalized.size();) letters.push_back(Letter(normalized, p));
        const auto add = [&](std::int8_t phoneme, float seconds, float strength) {
            out.cues.push_back({out.seconds, out.seconds + seconds, phoneme, strength});
            out.seconds += seconds;
            if (phoneme >= 0) ++out.spoken;
        };
        add(-1, .075F, 0);
        for (std::size_t i = 0; i < letters.size(); ++i) {
            const char c = letters[i];
            const char next = i + 1 < letters.size() ? letters[i + 1] : 0;
            std::int8_t phoneme = -1;
            float duration = .085F, strength = .62F;
            if ((c == 'c' && next == 'h') || (c == 's' && next == 'h') || (c == 'z' && next == 'h')) {
                phoneme = 3; duration = .12F; ++i;
            } else if (c == 't' && next == 'h') { phoneme = 14; duration = .12F; ++i; }
            else if (c == 'p' && next == 'h') { phoneme = 7; duration = .12F; ++i; }
            else if (c == 'e' && next == 'e') { phoneme = 5; duration = .14F; strength = .72F; ++i; }
            else if (c == 'o' && next == 'o') { phoneme = 12; duration = .14F; strength = .72F; ++i; }
            else if (c == 'n' && next == 'g') { phoneme = 10; duration = .10F; ++i; }
            else if (c == 'q' && next == 'u') { phoneme = 12; duration = .10F; ++i; }
            else switch (c) {
                case 'a': phoneme = 0; duration = .115F; strength = .72F; break;
                case 'e': phoneme = 6; duration = .105F; strength = .70F; break;
                case 'i': case 'y': phoneme = 8; duration = .105F; strength = .70F; break;
                case 'o': phoneme = 11; duration = .115F; strength = .72F; break;
                case 'u': phoneme = 12; duration = .115F; strength = .72F; break;
                case 'b': case 'm': case 'p': phoneme = 2; break;
                case 'j': case 'z': phoneme = 3; break;
                case 'd': case 's': case 't': phoneme = 4; break;
                case 'f': case 'v': phoneme = 7; break;
                case 'c': case 'g': case 'k': case 'q': case 'x': phoneme = 9; break;
                case 'l': case 'n': phoneme = 10; break;
                case 'r': phoneme = 13; break;
                case 'w': phoneme = 15; break;
                case 'h': phoneme = 0; strength = .25F; break;
                case '0': phoneme = 11; break;
                case '1': phoneme = 15; break;
                case '2': case '4': phoneme = 12; break;
                case '3': phoneme = 14; break;
                case '5': phoneme = 7; break;
                case '6': case '7': phoneme = 4; break;
                case '8': phoneme = 6; break;
                case '9': phoneme = 10; break;
                case '~': phoneme = 0; duration = .12F; strength = .5F; break;
                case ' ': duration = .055F; break;
                case ',': case ':': case ';': duration = .18F; break;
                case '.': case '!': case '?': duration = .30F; break;
                default: continue;
            }
            add(phoneme, duration, strength);
            if (out.seconds >= kMaxSeconds - .2F) return {};
        }
        add(-1, .15F, 0);
        return out;
    }

    [[nodiscard]] inline Phonemes Sample(const Plan& plan, float seconds, std::size_t& cursor) noexcept
    {
        Phonemes weights{};
        if (!std::isfinite(seconds) || seconds < 0 || seconds >= plan.seconds || plan.cues.empty()) return weights;
        cursor = std::min(cursor, plan.cues.size() - 1);
        if (seconds < plan.cues[cursor].begin) cursor = 0;
        while (cursor + 1 < plan.cues.size() && seconds >= plan.cues[cursor].end) ++cursor;
        const auto& cue = plan.cues[cursor];
        const float blendSpan = std::min(.035F, (cue.end - cue.begin) * .45F);
        const float t = std::clamp((seconds - cue.begin) / std::max(blendSpan, .001F), 0.0F, 1.0F);
        const float mix = t * t * (3.0F - 2.0F * t);
        const auto put = [&](const Cue& value, float amount) {
            if (value.phoneme >= 0 && value.phoneme < 16) weights[static_cast<std::size_t>(value.phoneme)] += value.strength * amount;
        };
        if (cursor) put(plan.cues[cursor - 1], 1.0F - mix);
        put(cue, mix);
        return weights;
    }

    [[nodiscard]] inline float Mix(float base, float viseme) noexcept
    {
        base = std::isfinite(base) ? std::clamp(base, 0.0F, 1.0F) : 0.0F;
        viseme = std::isfinite(viseme) ? std::clamp(viseme, 0.0F, 1.0F) : 0.0F;
        return base + viseme * (1.0F - base);
    }
    [[nodiscard]] inline float Base(float manual, float native) noexcept
    {
        manual = std::isfinite(manual) ? std::clamp(manual, 0.0F, 1.0F) : 0.0F;
        native = std::isfinite(native) ? std::clamp(native, 0.0F, 1.0F) : 0.0F;
        return std::clamp(manual + native, 0.0F, 1.0F);
    }
    [[nodiscard]] inline bool MayRestore(bool sameFace, bool foreignSpeech, float live, float written) noexcept
    { return sameFace && !foreignSpeech && std::isfinite(live) && std::isfinite(written) && std::fabs(live - written) <= .0001F; }

    class TextInbox final
    {
    public:
        [[nodiscard]] std::uint64_t Stage(std::string text, std::uint64_t identity)
        {
            if (text.size() > kMaxTextBytes || !identity) return 0;
            std::lock_guard guard(lock_);
            if (++sequence_ == 0) ++sequence_;
            pending_ = Item{sequence_, identity, std::move(text)};
            return sequence_;
        }
        [[nodiscard]] std::optional<std::string> Take(std::uint64_t token, std::uint64_t identity)
        {
            std::lock_guard guard(lock_);
            if (!pending_ || pending_->token != token || pending_->identity != identity) return std::nullopt;
            auto text = std::move(pending_->text); pending_.reset(); return text;
        }
        void Clear() noexcept { std::lock_guard guard(lock_); pending_.reset(); }
    private:
        struct Item final { std::uint64_t token{}, identity{}; std::string text; };
        std::mutex lock_;
        std::uint64_t sequence_{};
        std::optional<Item> pending_;
    };
}
