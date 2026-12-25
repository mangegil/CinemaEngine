#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Cinema::Control::PlayerVoicePolicy
{
    constexpr std::size_t kMaxPacks = 64, kMaxMetadataBytes = 65536, kHeaderBytes = 65536;
    enum class Format : std::uint8_t { Legacy, ReVoiced, DBVO2 };
    struct Pack final { std::uint64_t key{}; std::string id, name; Format format{}; };
    struct Record final { std::string plugin; std::uint32_t local{}; };

    inline std::string Lower(std::string text)
    {
        for (auto& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        return text;
    }
    inline bool SafeId(std::string_view id) noexcept
    {
        return !id.empty() && id.size() <= 96 && id != "." && id != ".." &&
            std::all_of(id.begin(), id.end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
            });
    }
    inline std::uint64_t PackKey(Format format, std::string_view id) noexcept
    {
        std::uint64_t hash = 14695981039346656037ULL;
        hash = (hash ^ static_cast<unsigned>(format)) * 1099511628211ULL;
        for (auto c : id) {
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
        }
        return hash ? hash : 1;
    }
    // Metadata is tiny. Read the declared top-level string members, including
    // escaped display names; never use a display name as a resource path.
    inline std::optional<std::string> Quoted(std::string_view json, std::size_t& at)
    {
        if (at >= json.size() || json[at++] != '"') return {};
        std::string out;
        auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
        auto code = [&]() -> std::optional<std::uint32_t> {
            if (at + 4 > json.size()) return {};
            std::uint32_t value = 0;
            for (int i = 0; i < 4; ++i) { const int v = hex(json[at++]); if (v < 0) return {}; value = value * 16 + v; }
            return value;
        };
        while (at < json.size()) {
            auto c = json[at++];
            if (c == '"') return out;
            if (static_cast<unsigned char>(c) < 32) return {};
            if (c != '\\') { out += c; continue; }
            if (at == json.size()) return {};
            c = json[at++];
            switch (c) {
            case '"': case '\\': case '/': out += c; break;
            case 'n': out += '\n'; break; case 'r': out += '\r'; break; case 't': out += '\t'; break;
            case 'b': out += '\b'; break; case 'f': out += '\f'; break;
            case 'u': {
                auto value = code(); if (!value) return {};
                if (*value >= 0xD800 && *value <= 0xDBFF) {
                    if (at + 2 > json.size() || json.substr(at, 2) != "\\u") return {};
                    at += 2; auto tail = code(); if (!tail || *tail < 0xDC00 || *tail > 0xDFFF) return {};
                    *value = 0x10000 + ((*value - 0xD800) << 10) + *tail - 0xDC00;
                } else if (*value >= 0xDC00 && *value <= 0xDFFF) return {};
                const auto v = *value;
                if (v < 128) out += static_cast<char>(v);
                else if (v < 2048) { out += static_cast<char>(0xC0 | v >> 6); out += static_cast<char>(0x80 | (v & 63)); }
                else if (v < 65536) { out += static_cast<char>(0xE0 | v >> 12); out += static_cast<char>(0x80 | (v >> 6 & 63)); out += static_cast<char>(0x80 | (v & 63)); }
                else { out += static_cast<char>(0xF0 | v >> 18); out += static_cast<char>(0x80 | (v >> 12 & 63)); out += static_cast<char>(0x80 | (v >> 6 & 63)); out += static_cast<char>(0x80 | (v & 63)); }
                break;
            }
            default: return {};
            }
        }
        return {};
    }
    inline std::optional<Pack> Metadata(std::string_view json, Format format)
    {
        if (json.size() > kMaxMetadataBytes) return {};
        auto space = [&](std::size_t& at) { while (at < json.size() && (json[at] == ' ' || json[at] == '\r' || json[at] == '\n' || json[at] == '\t')) ++at; };
        std::size_t at = json.starts_with("\xEF\xBB\xBF") ? 3 : 0; space(at);
        if (at == json.size() || json[at] != '{') return {};
        int depth = 0; Pack pack{}; pack.format = format; bool closed = false, gotName = false, gotId = false;
        while (at < json.size()) {
            const auto c = json[at];
            if (c == '"') {
                auto key = Quoted(json, at); if (!key) return {};
                space(at);
                if (depth == 1 && at < json.size() && json[at] == ':') {
                    ++at; space(at);
                    if (*key == "voice_pack_name" || *key == "voice_pack_id") {
                        auto value = Quoted(json, at); if (!value) return {};
                        const bool name = *key == "voice_pack_name";
                        if ((name && gotName) || (!name && gotId)) return {};
                        if (name) { pack.name = std::move(*value); gotName = true; }
                        else { pack.id = std::move(*value); gotId = true; }
                    }
                }
                continue;
            }
            ++at;
            if (c == '{' || c == '[') { if (++depth > 16) return {}; }
            if (c == '}' || c == ']') { if (--depth < 0) return {}; if (!depth) { closed = c == '}'; break; } }
        }
        space(at);
        if (!closed || at != json.size() || !gotName || !gotId || !SafeId(pack.id) || pack.name.empty() || pack.name.size() > 192 ||
            std::any_of(pack.name.begin(), pack.name.end(), [](unsigned char c) { return c < 32; })) return {};
        pack.key = PackKey(format, pack.id); return pack;
    }
    // DBVO 1 packs encode spaces and Windows-forbidden filename characters as
    // underscores. Older WAV packs retain spaces and remove forbidden chars.
    // Dots/ellipses inside a filename are valid; only path segments can traverse.
    inline std::vector<std::string> LegacyNames(std::string_view text)
    {
        std::vector<std::string> names;
        auto add = [&](std::string_view value) {
            std::string encoded, old;
            for (const auto c : value) {
                const bool bad = static_cast<unsigned char>(c) < 32 || std::string_view("\\/:*?\"<>|").find(c) != std::string_view::npos;
                encoded += bad || c == ' ' ? '_' : c;
                if (!bad) old += c;
            }
            for (auto& n : {encoded, old}) if (!n.empty() && n.size() <= 180 && n != "." && n != ".." &&
                std::find(names.begin(), names.end(), n) == names.end()) names.push_back(n);
        };
        add(text);
        if (!text.empty() && text.front() == '[') {
            const auto end = text.find(']');
            if (end != text.npos && end + 1 < text.size()) { auto rest = text.substr(end + 1); while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1); add(rest); }
        }
        return names;
    }
    inline std::string NormalizeAudioPath(std::string path)
    {
        for (auto& c : path) if (c == '/') c = '\\';
        auto lower = Lower(path);
        if (lower.starts_with("data\\")) { path.erase(0, 5); lower.erase(0, 5); }
        if (!(lower.starts_with("sound\\dbvo\\") || lower.starts_with("sound\\dbrev\\")) || path.size() > 235 || path.find(':') != path.npos) return {};
        std::size_t from = 0;
        while (from < path.size()) { const auto end = path.find('\\', from); const auto part = std::string_view(path).substr(from, end == path.npos ? path.size() - from : end - from);
            if (part.empty() || part == "." || part == ".." || part.find_first_of("*?\"<>|") != part.npos ||
                std::any_of(part.begin(), part.end(), [](unsigned char c) { return c < 32; })) return {};
            if (end == path.npos) break;
            from = end + 1;
        }
        if (!lower.ends_with(".fuz") && !lower.ends_with(".wav") && !lower.ends_with(".xwm")) return {};
        return path;
    }
    // Native Actor speech takes the logical Data/WAV request. Its voice
    // resource loader resolves the physical FUZ and prepares both audio/LIP.
    // A physical FUZ filename is not a generic raw-audio playback request.
    inline std::string NativeVoicePath(std::string path)
    {
        path = NormalizeAudioPath(std::move(path));
        if (path.empty() || !Lower(path).ends_with(".fuz")) return {};
        path.replace(path.size() - 4, 4, ".wav");
        return "Data\\" + path;
    }
    inline std::uint32_t U32(std::span<const std::uint8_t> b, std::size_t at) noexcept
    { return std::uint32_t(b[at]) | std::uint32_t(b[at + 1]) << 8 | std::uint32_t(b[at + 2]) << 16 | std::uint32_t(b[at + 3]) << 24; }
    inline std::optional<float> Duration(std::span<const std::uint8_t> bytes, std::uint64_t fileBytes)
    {
        std::size_t base = 0;
        if (bytes.size() >= 12 && U32(bytes, 0) == 0x455A5546) {
            if (U32(bytes, 4) != 1) return {};
            base = std::size_t(12) + U32(bytes, 8);
        }
        if (base > bytes.size() || bytes.size() - base < 12 || U32(bytes, base) != 0x46464952 ||
            (U32(bytes, base + 8) != 0x45564157 && U32(bytes, base + 8) != 0x414D5758)) return {};
        std::uint32_t sampleRate = 0, byteRate = 0, channels = 0, decoded = 0, data = 0, format = 0;
        std::uint64_t at = base + 12;
        for (unsigned chunks = 0; chunks < 64 && at + 8 <= bytes.size(); ++chunks) {
            const auto id = U32(bytes, at), count = U32(bytes, at + 4); at += 8;
            if (at + count > fileBytes) return {};
            if (id == 0x20746D66 && count >= 16 && at + 16 <= bytes.size()) {
                format = bytes[at] | std::uint32_t(bytes[at + 1]) << 8;
                channels = bytes[at + 2] | std::uint32_t(bytes[at + 3]) << 8;
                sampleRate = U32(bytes, at + 4); byteRate = U32(bytes, at + 8);
            } else if (id == 0x73647064 && count >= 4 && count % 4 == 0 && at + count <= bytes.size()) decoded = U32(bytes, at + count - 4);
            else if (id == 0x61746164) data = count;
            at += std::uint64_t(count) + (count & 1U);
        }
        double seconds = 0;
        if (decoded && sampleRate && channels && channels <= 8) seconds = double(decoded) / (double(sampleRate) * channels * 2);
        else if (data && byteRate && (format == 1 || format == 3)) seconds = double(data) / byteRate;
        if (!std::isfinite(seconds) || seconds < .05 || seconds > 600) return {};
        return static_cast<float>(seconds);
    }
    inline float LipTime(float elapsed, float audioSeconds, float planSeconds) noexcept
    {
        if (!std::isfinite(elapsed) || !std::isfinite(audioSeconds) || audioSeconds <= 0 || !std::isfinite(planSeconds) || planSeconds <= 0) return 0;
        return std::clamp(elapsed / audioSeconds, 0.0F, 1.0F) * planSeconds;
    }
}
