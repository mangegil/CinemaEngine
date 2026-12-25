#pragma once
// F4c R6: A-Pose Fix (APoseFix.dll) writes HKX files again while a save loads: the same objects and numbers, in another order. The name of a
// native copy is the hash of the bytes Cinema wrote, so such a file no longer matched it, and Cinema refused to play and to export.
// Read the objects through the packfile's own pointer tables, write them the way Cinema does, and compare that hash. Equal hash: the file
// holds exactly this clip. Anything else (another motion, another rig map, damage) is still refused.
#include "Control/StaticPoseHkx.h"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
namespace Cinema::Control::NativeClipIdentity {
    using Bytes = std::vector<std::uint8_t>;
    inline std::uint64_t Hash(std::span<const std::uint8_t> bytes) noexcept
    {
        std::uint64_t h = 14695981039346656037ULL;
        for (const auto b : bytes) { h ^= b; h *= 1099511628211ULL; }
        return h;
    }
    inline bool ReadObjects(std::span<const std::uint8_t> b, StaticPoseHkx::Clip& out)
    {
        using namespace StaticPoseHkx;
        using U = std::uint32_t;
        if (b.size() < 400 || b.size() > kMaxClipBytes) return false;
        bool ok = true;
        const auto word = [&](std::uint64_t at) -> U {
            if (at + 4 > b.size()) { ok = false; return 0; }
            return U(b[at]) | U(b[at + 1]) << 8 | U(b[at + 2]) << 16 | U(b[at + 3]) << 24;
        };
        const auto real = [&](std::uint64_t at) { return std::bit_cast<float>(word(at)); };
        const auto text = [&](std::uint64_t at, std::size_t cap, std::string& s) {
            s.clear();
            for (; at < b.size() && b[at]; ++at) { if (s.size() >= cap) return false; s.push_back(static_cast<char>(b[at])); }
            return at < b.size();
        };
        if (word(0) != 0x57e0e057 || word(4) != 0x10c0c010 || word(12) != 8 || word(16) != 0x01000108 || word(20) != 3) return false;
        const std::uint64_t classes = word(84), data = word(180);
        const U local = word(184), global = word(188), virtuals = word(192), stop = word(196);
        if (local > global || global > virtuals || virtuals > stop || data + stop > b.size()) return false;
        std::unordered_map<U, U> to, across;
        for (U i = local; i + 8 <= global; i += 8) if (const U from = word(data + i); from != 0xffffffffU && !to.emplace(from, word(data + i + 4)).second) return false;
        for (U i = global; i + 12 <= virtuals; i += 12) if (const U from = word(data + i); from != 0xffffffffU) {
            if (word(data + i + 4) != 2 || !across.emplace(from, word(data + i + 8)).second) return false;
        }
        std::uint64_t anim = 0, bind = 0; unsigned anims = 0, binds = 0; std::string name;
        for (U i = virtuals; i + 12 <= stop; i += 12) if (const U at = word(data + i); at != 0xffffffffU) {
            if (word(data + i + 4) != 0 || !text(classes + word(data + i + 8), 128, name)) return false;
            if (name == "hkaInterleavedUncompressedAnimation") { anim = at; ++anims; }
            else if (name == "hkaAnimationBinding") { bind = at; ++binds; }
            else if (name != "hkRootLevelContainer" && name != "hkaAnimationContainer") return false;
        }
        if (anims != 1 || binds != 1) return false;
        const auto pointer = [&](std::uint64_t from, std::uint64_t& at) {
            const auto it = to.find(static_cast<U>(from)); if (it == to.end()) return false; at = it->second; return true;
        };
        const U tracks = word(data + anim + 24), count = word(data + anim + 64), names = word(data + anim + 48), map = word(data + bind + 40);
        const float duration = real(data + anim + 20);
        if (!ok || word(data + anim + 16) != 1 || word(data + anim + 28) != 0 || word(data + anim + 80) != 0 || across.contains(static_cast<U>(anim + 32)) ||
            word(data + bind + 56) != 0 || (word(data + bind + 64) & 0xff) != 0 || !tracks || tracks > kMaxTracks || !count || count > kMaxSamples || count % tracks ||
            count / tracks < 2 || count / tracks > kMaxFrames || (names && names != tracks) || map != tracks) return false;
        if (const auto it = across.find(static_cast<U>(bind + 24)); it == across.end() || it->second != anim) return false;
        Clip c; c.trackCount = tracks; c.duration = duration;
        std::uint64_t at = 0;
        if (!pointer(bind + 16, at) || !text(data + at, 1023, c.skeleton)) return false;
        if (!pointer(bind + 32, at) || data + at + 2ULL * tracks > b.size()) return false;
        for (U i = 0; i < tracks; ++i) if ((U(b[data + at + 2 * i]) | U(b[data + at + 2 * i + 1]) << 8) != i) return false;
        if (!pointer(anim + 56, at) || data + at + 48ULL * count > b.size()) return false;
        c.samples.resize(count);
        for (U i = 0; i < count; ++i) {
            const auto p = data + at + 48ULL * i; auto& t = c.samples[i];
            for (unsigned k = 0; k < 3; ++k) { t.translation[k] = real(p + 4 * k); t.scale[k] = real(p + 32 + 4 * k); }
            for (unsigned k = 0; k < 4; ++k) t.rotation[k] = real(p + 16 + 4 * k);
        }
        if (names) {
            std::uint64_t rows = 0;
            if (!pointer(anim + 40, rows) || data + rows + 24ULL * tracks > b.size()) return false;
            for (U i = 0; i < tracks; ++i) {
                const auto row = rows + 24ULL * i; std::string s; std::uint64_t ev = 0;
                if (!pointer(row, at) || !text(data + at, 255, s)) return false;
                c.trackNames.push_back(std::move(s));
                const U n = word(data + row + 16); if (n > 65536 || (n && !pointer(row + 8, ev))) return false;
                for (U k = 0; k < n; ++k) {
                    std::string note; if (!pointer(ev + 16ULL * k + 8, at) || !text(data + at, 1024, note)) return false;
                    c.annotations.push_back({i, real(data + ev + 16ULL * k), std::move(note)});
                }
            }
        }
        if (!ok) return false;
        out = std::move(c); return true;
    }
    // The bytes Cinema wrote for this file, if it was only written again by another mod.
    inline Bytes AsWritten(std::span<const std::uint8_t> bytes)
    {
        StaticPoseHkx::Clip clip;
        return ReadObjects(bytes, clip) ? StaticPoseHkx::EncodeClip(clip) : Bytes{};
    }
    // Reading 3 MB of objects again for every look at the Library would be slow: remember which file was which clip.
    inline bool Holds(std::span<const std::uint8_t> bytes, std::uint64_t id)
    {
        const auto raw = Hash(bytes);
        if (raw == id) return true;
        static std::mutex gate; static std::map<std::uint64_t, std::uint64_t> known;
        { const std::scoped_lock lock(gate); if (const auto it = known.find(raw); it != known.end()) return it->second == id && id != 0; }
        const auto same = AsWritten(bytes); const auto found = same.empty() ? 0ULL : Hash(same);
        const std::scoped_lock lock(gate); if (known.size() > 4096) known.clear(); known[raw] = found;
        return found != 0 && found == id;
    }
    inline std::uint64_t Parse(std::string_view name) noexcept // CinemaPose_<16 hex>
    {
        if (name.size() != 27) return 0;
        std::uint64_t v = 0;
        for (const char c : name.substr(11)) { if (c >= '0' && c <= '9') v = v << 4 | unsigned(c - '0'); else if (c >= 'a' && c <= 'f') v = v << 4 | unsigned(c - 'a' + 10); else return 0; }
        return v;
    }
    // Makes the bytes those of the clip with this name. False: the file holds something else.
    inline bool Restore(Bytes& bytes, std::string_view name)
    {
        const auto id = Parse(name);
        if (!id) return false;
        if (Hash(bytes) == id) return true;
        auto same = AsWritten(bytes);
        if (same.empty() || Hash(same) != id) return false;
        bytes = std::move(same); return true;
    }
}
