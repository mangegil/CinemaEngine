#pragma once

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>
#include <cstdint>
#include <cstddef>
#include <cmath>
#include <string>
#include <string_view>

namespace Cinema::Control::DialoguePolicy
{
    // Actor-specific values only: no Actor, AIProcess, FaceGen, resource or
    // sound ownership is retained. Load/new-game boundaries clear all keys.
    struct CatalogKey final
    {
        std::uint32_t actor{}, base{}, voice{}, race{}, sex{};
        std::size_t topics{};
        bool operator==(const CatalogKey&) const = default;
    };

    // Detached catalogs are moved, never copied. Removing on Take leaves the
    // active catalog with exactly one owner and makes reinsertion most recent.
    template <class Value, std::size_t Capacity = 8>
    class CatalogCache final
    {
    public:
        explicit CatalogCache(std::size_t byteLimit = 128U * 1024U * 1024U) : byteLimit_(byteLimit) {}
        [[nodiscard]] bool Remember(CatalogKey key, Value value, std::size_t bytes)
        {
            ForgetActor(key.actor);
            if (!key.actor || Capacity == 0 || bytes > byteLimit_) return false;
            while (!entries_.empty() && (entries_.size() >= Capacity || bytes > byteLimit_ - bytes_)) {
                bytes_ -= entries_.front().bytes;
                entries_.erase(entries_.begin());
            }
            entries_.push_back({ key, std::move(value), bytes });
            bytes_ += bytes;
            return true;
        }
        [[nodiscard]] std::optional<Value> Take(CatalogKey key)
        {
            for (auto i = entries_.begin(); i != entries_.end(); ++i) {
                if (i->key.actor != key.actor) continue;
                std::optional<Value> out;
                if (i->key == key) out.emplace(std::move(i->value));
                bytes_ -= i->bytes;
                entries_.erase(i);
                return out;
            }
            return std::nullopt;
        }
        void ForgetActor(std::uint32_t actor)
        {
            for (auto i = entries_.begin(); i != entries_.end();) {
                if (i->key.actor == actor) { bytes_ -= i->bytes; i = entries_.erase(i); }
                else ++i;
            }
        }
        void Clear() noexcept { entries_.clear(); bytes_ = 0; }
        [[nodiscard]] std::size_t Count() const noexcept { return entries_.size(); }
        [[nodiscard]] std::size_t Bytes() const noexcept { return bytes_; }
    private:
        struct Entry final { CatalogKey key; Value value; std::size_t bytes; };
        std::vector<Entry> entries_;
        std::size_t byteLimit_, bytes_{};
    };

    // The final window must reach the last line even when the dock shrinks.
    [[nodiscard]] constexpr std::size_t ClampBrowserOffset(
        std::size_t offset, std::size_t total, std::size_t rows) noexcept
    {
        const auto limit = rows != 0 && total > rows ? total - rows : 0;
        return offset < limit ? offset : limit;
    }

    [[nodiscard]] constexpr std::size_t ScrollBrowserOffset(
        std::size_t offset, std::size_t total, std::size_t rows, bool next, std::size_t step) noexcept
    {
        const auto start = ClampBrowserOffset(offset, total, rows);
        const auto limit = ClampBrowserOffset(total, total, rows);
        if (!next) return step < start ? start - step : 0;
        return step < limit - start ? start + step : limit;
    }

    enum class Denial : std::uint8_t { None, NoActor, Provider, Unloaded, Dead, ForeignSpeech, Stale };

    struct Authority final
    {
        std::uint32_t actor{};
        bool session{};
        bool provider{};
        bool loaded{};
        bool dead{};
        bool foreignSpeech{};
    };

    [[nodiscard]] constexpr Denial MayPlay(const Authority& value) noexcept
    {
        if (!value.session || value.actor == 0) return Denial::NoActor;
        if (value.provider) return Denial::Provider;
        if (!value.loaded) return Denial::Unloaded;
        if (value.dead) return Denial::Dead;
        if (value.foreignSpeech) return Denial::ForeignSpeech;
        return Denial::None;
    }

    [[nodiscard]] constexpr bool CurrentRequest(
        std::uint32_t actor, std::uint32_t generation,
        std::uint32_t requestedActor, std::uint32_t requestedGeneration) noexcept
    {
        return actor != 0 && generation != 0 && actor == requestedActor && generation == requestedGeneration;
    }

    [[nodiscard]] constexpr bool OwnsVoiceLane(
        bool sameProcess, std::uintptr_t ownedResource, std::uintptr_t liveResource,
        std::uint32_t expectedSound, std::uint32_t liveSound) noexcept
    {
        return sameProcess && ownedResource != 0 && ownedResource == liveResource && expectedSound == liveSound;
    }

    [[nodiscard]] constexpr bool ScanBudgetAvailable(std::uint32_t processed, std::uint64_t elapsedMicros) noexcept
    {
        return processed < 8U && elapsedMicros < 1500U;
    }

    [[nodiscard]] constexpr bool OwnsLipLane(bool sameFace, bool voiceCurrent,
        std::uintptr_t owned, std::uintptr_t live) noexcept
    {
        return sameFace && voiceCurrent && owned != 0 && owned == live;
    }

    enum class LipContinuation : std::uint8_t { Drive, AudioOnly, VoiceLost };

    // Losing optional FaceGen/lip data does not transfer the audio lane.
    [[nodiscard]] constexpr LipContinuation PlanLipContinuation(bool voiceCurrent,
        bool sameFace, bool faceAvailable, std::uintptr_t owned, std::uintptr_t live) noexcept
    {
        if (!voiceCurrent) return LipContinuation::VoiceLost;
        return faceAvailable && OwnsLipLane(sameFace, true, owned, live) ?
            LipContinuation::Drive : LipContinuation::AudioOnly;
    }

    [[nodiscard]] constexpr bool KnownEmptyFuzLip(std::uint32_t magic,
        std::uint32_t version, std::uint32_t lipBytes, bool sidecar) noexcept
    {
        return !sidecar && magic == 0x455A5546U && version == 1 && lipBytes == 0;
    }

    // Only retire the published copy of our started sound. A native-finished
    // resource may already be null; a different process/resource/ID is foreign.
    [[nodiscard]] constexpr bool MayClearVoiceSound(bool sameProcess, bool started,
        std::uintptr_t ownedResource, std::uintptr_t liveResource,
        std::uint32_t expectedSound, std::uint32_t liveSound) noexcept
    {
        return sameProcess && started && ownedResource != 0 &&
            (liveResource == ownedResource || liveResource == 0) &&
            expectedSound != UINT32_MAX && expectedSound == liveSound;
    }

    // Log the exact refusing predicates rather than conflating every busy
    // voice with native quest speech. No bit is waived for a replacement.
    [[nodiscard]] constexpr std::uint32_t VoiceBusyMask(bool process, bool lip,
        bool sound, bool resource, bool greeting, bool sayTo) noexcept
    {
        if (!process) return 0x01U;
        return (lip ? 0x02U : 0) | (sound ? 0x04U : 0) | (resource ? 0x08U : 0) |
            (greeting ? 0x10U : 0) | (sayTo ? 0x20U : 0);
    }

    enum class LipBinding : std::uint8_t { None, Wait, Bind, PreserveForeign };

    // Resource requests publish a counted entry before its lip payload is ready.
    // These decisions govern lip attachment only; none deny audio playback.
    [[nodiscard]] constexpr LipBinding PlanLipBinding(bool requested, bool ready, bool faceAvailable,
        std::uintptr_t resource, std::uintptr_t liveLip) noexcept
    {
        if (!requested) return LipBinding::None;
        if (liveLip != 0 && liveLip != resource) return LipBinding::PreserveForeign;
        if (!ready || !faceAvailable || resource == 0) return LipBinding::Wait;
        return LipBinding::Bind;
    }

    // A post-Main tick fills only the time native FaceGen has not advanced.
    // NPC/native updates can already be ahead of the audio transport clock.
    [[nodiscard]] inline float LipCatchup(float elapsed, float nativeTime) noexcept
    {
        if (!std::isfinite(elapsed) || !std::isfinite(nativeTime) || elapsed < 0.0F || nativeTime < 0.0F) return 0.0F;
        return elapsed > nativeTime + 0.0001F ? elapsed - nativeTime : 0.0F;
    }

    [[nodiscard]] constexpr bool MayRetireLip(bool voiceCurrent, bool sameFace,
        std::uintptr_t owned, std::uintptr_t live) noexcept
    {
        // A retained, detached head can release its old owned reference. Never
        // clear a replacement lip reference, or the active face after handoff.
        return owned != 0 && (live == owned || live == 0) && (voiceCurrent || !sameFace);
    }

    [[nodiscard]] inline bool MayRestorePhoneme(float live, float written) noexcept
    {
        return std::isfinite(live) && std::isfinite(written) && std::fabs(live - written) <= 0.0001F;
    }

    // ResponseData produces Data\Sound\Voice\...\name.wav, already with an
    // extension. BSResource streams take a Data-relative path. The native
    // player receives the original engine string; only existence probes use
    // this normalized stem and replace its extension.
    [[nodiscard]] inline std::string ResourceStem(std::string_view voice)
    {
        if (voice.empty() || voice.find('%') != voice.npos || voice.find("..") != voice.npos) return {};
        std::string path(voice);
        for (auto& c : path) { if (c == '/') c = '\\'; if (c >= 'A' && c <= 'Z') c += 'a' - 'A'; }
        if (path.starts_with("data\\")) path.erase(0, 5);
        if (!path.starts_with("sound\\voice\\")) return {};
        const auto dot = path.rfind('.');
        if (dot != path.npos && dot > path.rfind('\\')) {
            const auto ext = std::string_view(path).substr(dot);
            if (ext != ".wav" && ext != ".xwm" && ext != ".fuz") return {};
            path.resize(dot);
        }
        return path;
    }
}
