#include "Control/DialoguePlayerPolicy.h"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <unordered_set>

using namespace Cinema::Control::DialoguePolicy;
static void Require(bool value, const char* scenario)
{
    if (!value) { std::cerr << scenario << '\n'; std::exit(1); }
}
struct ScanFixture final
{
    std::size_t topic{ 12 }, info{ 6 }, source{ 2 }, page{ 3 };
    std::uint32_t scanned{ 64 };
    std::uint64_t selected{ 0x101 };
    bool complete{};
    std::vector<std::string> lines{ "first", "second" };
    std::unordered_set<std::uint32_t> seen{ 11, 12, 13 };
};

static void CheckCatalogCache()
{
    // Exercise the exact cache type used by runtime with move-only values.
    // A native audio/face lease belongs to runtime, outside these values.
    using Value = std::unique_ptr<ScanFixture>;
    CatalogCache<Value, 2> cache(100);
    const CatalogKey player{ 0x14, 7, 8, 9, 1, 2500 };
    const CatalogKey npc{ 0x1234, 17, 18, 19, 0, 2500 };
    const CatalogKey third{ 0x2345, 27, 28, 29, 0, 2500 };
    auto partial = std::make_unique<ScanFixture>();
    const auto* original = partial.get();
    Require(cache.Remember(player, std::move(partial), 40) && !partial && cache.Count() == 1,
        "closing Cinema moves the partial catalog without copying ownership");
    auto resume = cache.Take(player);
    Require(resume && resume->get() == original && cache.Count() == 0 && cache.Bytes() == 0,
        "reopen moves the same value back to a single active owner");
    Require(!(*resume)->complete && (*resume)->topic == 12 && (*resume)->info == 6 &&
        (*resume)->scanned == 64 && (*resume)->seen.contains(13) && (*resume)->lines.size() == 2,
        "partial scan retains exact cursor, visited records and accumulated lines");
    Require((*resume)->source == 2 && (*resume)->page == 3 && (*resume)->selected == 0x101,
        "reopen preserves source filter, scroll offset and selected key without autoplay");
    (*resume)->complete = true;
    Require(cache.Remember(player, std::move(*resume), 40), "completed scan can be parked again");
    auto hit = cache.Take(player);
    Require(hit && (*hit)->complete && (*hit)->scanned == 64 && (*hit)->lines.size() == 2,
        "completed catalog reopens without another scan");
    (*hit)->lines.clear();
    Require(cache.Remember(player, std::move(*hit), 20), "empty completed catalog can be retained");
    auto empty = cache.Take(player);
    Require(empty && (*empty)->complete && (*empty)->lines.empty(),
        "valid empty results remain complete rather than restarting on every open");

    // Same form ID can change voice/base/race/sex in the current world. Each
    // identity mismatch must invalidate that actor's previous value.
    for (int change = 0; change < 5; ++change) {
        Require(cache.Remember(player, std::make_unique<ScanFixture>(), 20), "seed stale identity");
        auto changed = player;
        if (change == 0) ++changed.base;
        if (change == 1) ++changed.voice;
        if (change == 2) ++changed.race;
        if (change == 3) ++changed.sex;
        if (change == 4) ++changed.topics;
        Require(!cache.Take(changed) && !cache.Take(player) && cache.Bytes() == 0,
            "changed actor/voice/data identity cannot revive its old catalog");
    }
    Require(cache.Remember(player, std::make_unique<ScanFixture>(), 40) &&
        cache.Remember(npc, std::make_unique<ScanFixture>(), 40), "retain two Muse catalogs");
    Require(!cache.Take(third) && cache.Count() == 2, "foreign Muse cannot consume another catalog");
    cache.ForgetActor(player.actor);
    Require(!cache.Take(player) && cache.Take(npc) && cache.Count() == 0,
        "REFRESH invalidates only the current Muse");
    Require(cache.Remember(player, std::make_unique<ScanFixture>(), 40) &&
        cache.Remember(npc, std::make_unique<ScanFixture>(), 40), "seed prior save catalogs");
    cache.Clear();
    Require(!cache.Take(player) && !cache.Take(npc) && cache.Bytes() == 0,
        "load/new-game invalidation also removes catalogs retained while Cinema is closed");

    Require(cache.Remember(player, std::make_unique<ScanFixture>(), 40) &&
        cache.Remember(npc, std::make_unique<ScanFixture>(), 40), "seed eviction order");
    auto revisited = cache.Take(player);
    Require(revisited && cache.Remember(player, std::move(*revisited), 40) &&
        cache.Remember(third, std::make_unique<ScanFixture>(), 40), "revisit marks a Muse most recent");
    Require(!cache.Take(npc) && cache.Take(player) && cache.Take(third) && cache.Count() == 0,
        "capacity evicts the oldest unused Muse instead of the recently reopened one");
    Require(cache.Remember(player, std::make_unique<ScanFixture>(), 70) &&
        cache.Remember(npc, std::make_unique<ScanFixture>(), 60) && cache.Count() == 1 && cache.Bytes() == 60,
        "byte limit also evicts old catalogs before retaining a larger one");
    Require(!cache.Remember(third, std::make_unique<ScanFixture>(), 101) && cache.Count() == 1 &&
        cache.Bytes() == 60 && cache.Take(npc), "oversized catalog is rejected without evicting other Muse data");
    Require(!cache.Remember({}, std::make_unique<ScanFixture>(), 20), "unbound actors cannot enter the cache");
    CatalogCache<Value, 0> disabled(100);
    Require(!disabled.Remember(player, std::make_unique<ScanFixture>(), 1), "zero-capacity cache is bounded");
    Require(CurrentRequest(player.actor, 11, player.actor, 11) &&
        !CurrentRequest(player.actor, 12, player.actor, 11),
        "catalog reuse never reuses UI authority generation from the previous Cinema session");
}

static void CheckOptionalLipAndReplacement()
{
    // Reproduce the headers exported from the current failed Daedra FUZs;
    // their INFO lip flag is true, but the embedded payload size is zero.
    Require(KnownEmptyFuzLip(0x455A5546U, 1, 0, false), "Daedra audio-only FUZ is not a valid lip track");
    Require(!KnownEmptyFuzLip(0x455A5546U, 1, 2047, false) &&
        !KnownEmptyFuzLip(0x455A5546U, 1, 16145, false), "the two real lip controls retain their driver");
    Require(!KnownEmptyFuzLip(0x455A5546U, 1, 0, true) &&
        !KnownEmptyFuzLip(0, 1, 0, false) && !KnownEmptyFuzLip(0x455A5546U, 2, 0, false),
        "sidecar and unknown resource formats retain deferred native lip loading");

    const auto drive = PlanLipContinuation(true, true, true, 0x1000, 0x1000);
    const auto nativeFinished = PlanLipContinuation(true, true, true, 0x1000, 0);
    const auto foreignFace = PlanLipContinuation(true, true, true, 0x1000, 0x2000);
    Require(drive == LipContinuation::Drive, "normal Player and NPC lip still advances");
    Require(nativeFinished == LipContinuation::AudioOnly && foreignFace == LipContinuation::AudioOnly &&
        PlanLipContinuation(true, false, true, 0x1000, 0x1000) == LipContinuation::AudioOnly &&
        PlanLipContinuation(true, true, false, 0x1000, 0x1000) == LipContinuation::AudioOnly,
        "empty/finished lip, head change and foreign lip do not end the owned audio lease");
    Require(PlanLipContinuation(false, true, true, 0x1000, 0x1000) == LipContinuation::VoiceLost,
        "a real process/resource/sound takeover still ends Cinema playback");
    Require(MayRetireLip(true, true, 0x1000, 0) && !MayRetireLip(true, true, 0x1000, 0x2000),
        "optional lip suspension restores matching writes while preserving foreign lip");

    // A copied Stop handle is not the published HighProcess handle. Replay
    // replacement in the same frame, without a delay or a waived busy gate.
    std::uint32_t published = 1151;
    bool resource = true;
    Require(MayClearVoiceSound(true, true, 0x1000, 0x1000, 1151, published), "owned replacement publication is eligible");
    resource = false;  // narrow native ClearVoice releases its resource
    if (MayClearVoiceSound(true, true, 0x1000, 0, 1151, published)) published = UINT32_MAX;
    const auto replacementBusy = VoiceBusyMask(true, false, published != UINT32_MAX, resource, false, false);
    Require(replacementBusy == 0 && MayPlay({0x14,true,false,true,false,replacementBusy != 0}) == Denial::None,
        "a same-frame row replacement is not rejected for Cinema's retired sound");
    Require(!MayClearVoiceSound(false, true, 0x1000, 0x1000, 1151, 1151) &&
        !MayClearVoiceSound(true, false, 0x1000, 0x1000, 1151, 1151) &&
        !MayClearVoiceSound(true, true, 0x1000, 0x2000, 1151, 1151) &&
        !MayClearVoiceSound(true, true, 0x1000, 0x1000, 1151, 1152) &&
        !MayClearVoiceSound(true, true, 0x1000, 0x1000, UINT32_MAX, UINT32_MAX),
        "different process, resource, handle or unstarted/invalid sound cannot be cleared");
    Require(VoiceBusyMask(false,false,false,false,false,false) == 0x01 &&
        VoiceBusyMask(true,true,false,false,false,false) == 0x02 &&
        VoiceBusyMask(true,false,true,false,false,false) == 0x04 &&
        VoiceBusyMask(true,false,false,true,false,false) == 0x08 &&
        VoiceBusyMask(true,false,false,false,true,false) == 0x10 &&
        VoiceBusyMask(true,false,false,false,false,true) == 0x20,
        "busy diagnostics identify every native blocker");
    for (std::uint32_t bit : {0x02U,0x04U,0x08U,0x10U,0x20U}) {
        Require(MayPlay({0x14,true,false,true,false,bit != 0}) == Denial::ForeignSpeech,
            "no foreign speech predicate is bypassed after replacement");
    }
    std::cout << "Optional lip/audio continuation, exact owned sound replacement and busy predicate scenarios passed\n";
}

int main()
{
    CheckCatalogCache();
    CheckOptionalLipAndReplacement();
    // Wheel down reaches the final line for both a full and shortened dock;
    // enlarging the dock clamps its start, without overflowing at either end.
    Require(ScrollBrowserOffset(0, 37, 20, true, 3) == 3, "wheel advances three rows");
    Require(ScrollBrowserOffset(15, 37, 20, true, 3) == 17, "full final window reaches line 37");
    Require(ScrollBrowserOffset(17, 37, 17, true, 3) == 20, "short dock still reaches line 37");
    Require(ClampBrowserOffset(20, 37, 20) == 17, "expanded dock keeps a full final window");
    Require(ScrollBrowserOffset(2, 37, 20, false, 3) == 0, "wheel up saturates at the first line");
    Require(ScrollBrowserOffset(0, 5, 20, true, 3) == 0 &&
        ScrollBrowserOffset(9, 0, 20, true, 3) == 0 &&
        ScrollBrowserOffset(9, 37, 0, true, 3) == 0, "short, empty and hidden lists stay at zero");
    Require(ScrollBrowserOffset(17, 37, 20, true, std::numeric_limits<std::size_t>::max()) == 17 &&
        ScrollBrowserOffset(17, 37, 20, false, std::numeric_limits<std::size_t>::max()) == 0,
        "large wheel steps cannot overflow or underflow");
    // Queue a click for Muse A, then change Muse or refresh the catalog before
    // draining it. A row reused in B's browser must not execute on B.
    Require(CurrentRequest(0x14, 7, 0x14, 7), "current request");
    Require(!CurrentRequest(0x1234, 7, 0x14, 7), "changed Muse");
    Require(!CurrentRequest(0x14, 8, 0x14, 7), "refreshed catalog");
    Require(!CurrentRequest(0, 7, 0, 7), "unbound request");
    Require(MayPlay({0x14, true, false, true, false, false}) == Denial::None, "standalone actor");
    Require(MayPlay({0x14, true, true, true, false, false}) == Denial::Provider, "provider handoff");
    Require(MayPlay({0x14, false, false, true, false, false}) != Denial::None, "terminal click");
    Require(MayPlay({0x14, true, false, false, false, false}) == Denial::Unloaded, "unloaded actor");
    Require(MayPlay({0x14, true, false, true, true, false}) == Denial::Dead, "dead actor");
    Require(MayPlay({0x14, true, false, true, false, true}) == Denial::ForeignSpeech, "quest speech");
    // A late Cinema stop must preserve a replacement voice/resource/process.
    Require(OwnsVoiceLane(true, 0x1000, 0x1000, 17, 17), "owned lane");
    Require(!OwnsVoiceLane(false, 0x1000, 0x1000, 17, 17), "process replaced");
    Require(!OwnsVoiceLane(true, 0x1000, 0x2000, 17, 17), "foreign resource");
    Require(!OwnsVoiceLane(true, 0x1000, 0x1000, 17, 18), "foreign sound");
    Require(!OwnsVoiceLane(true, 0, 0, 17, 17), "empty lane");
    // The DP2 runtime failed before audio when native loading=false but the
    // payload was still unavailable. Replay that condition, deferred readiness,
    // missing-face/resource cases, and a foreign attachment without denying audio.
    Require(PlanLipBinding(true, false, true, 0x1000, 0) == LipBinding::Wait,
        "unready lip must wait independently of native loading=false");
    Require(PlanLipBinding(true, true, true, 0x1000, 0) == LipBinding::Bind,
        "ready payload can attach after audio starts");
    Require(PlanLipBinding(true, true, true, 0x1000, 0x1000) == LipBinding::Bind,
        "native attachment uses the same counted resource");
    Require(PlanLipBinding(true, true, false, 0x1000, 0) == LipBinding::Wait &&
        PlanLipBinding(true, true, true, 0, 0) == LipBinding::Wait, "missing head or payload entry does not deny audio");
    Require(PlanLipBinding(true, false, true, 0x1000, 0x2000) == LipBinding::PreserveForeign &&
        PlanLipBinding(true, true, true, 0x1000, 0x2000) == LipBinding::PreserveForeign,
        "foreign lip is preserved both before and after readiness");
    Require(PlanLipBinding(false, true, true, 0x1000, 0) == LipBinding::None, "INFO without lip leaves the face alone");
    // Late attachment samples at the running transport time, then a repeated
    // observer adds no time. Stop/handoff while waiting must never clear a lip
    // reference that Cinema has not attached.
    float delayedClock = 0.0F;
    delayedClock += LipCatchup(0.40F, delayedClock);
    Require(std::fabs(delayedClock - 0.40F) < 0.0001F && LipCatchup(0.40F, delayedClock) == 0.0F,
        "deferred lip binding catches up to audio without a second advance");
    Require(!MayRetireLip(true, true, 0, 0) && !MayRetireLip(false, true, 0, 0x2000),
        "cancelled pending lip cannot retire another face reference");
    // Simulate a five-frame transport. TFC stalls native Player time; NPC
    // time may already advance, stall for a frame, or lead the audio clock.
    // Both clocks reach transport time, and native work is never counted twice.
    float playerClock = 0.0F, npcClock = 0.0F, playerAdded = 0.0F, npcAdded = 0.0F;
    const float transport[] = { 0.02F, 0.05F, 0.10F, 0.12F, 0.20F };
    const float nativeNpc[] = { 0.02F, 0.02F, 0.10F, 0.15F, 0.20F };
    for (std::size_t frame = 0; frame < 5; ++frame) {
        const float playerDelta = LipCatchup(transport[frame], playerClock);
        playerAdded += playerDelta; playerClock += playerDelta;
        npcClock = nativeNpc[frame];
        const float npcDelta = LipCatchup(transport[frame], npcClock);
        npcAdded += npcDelta; npcClock += npcDelta;
        Require(playerClock >= transport[frame] - 0.0001F && npcClock >= transport[frame] - 0.0001F,
            "clock fills missing native time");
        Require(LipCatchup(transport[frame], playerClock) == 0.0F && LipCatchup(transport[frame], npcClock) == 0.0F,
            "second observer must not double-advance");
    }
    Require(std::fabs(playerAdded - 0.20F) < 0.0001F && std::fabs(npcAdded - 0.03F) < 0.0001F,
        "only the stalled Player/NPC intervals are filled");
    Require(LipCatchup(1.0F, -1.0F) == 0.0F && LipCatchup(-1.0F, 0.0F) == 0.0F &&
        LipCatchup(std::numeric_limits<float>::infinity(), 0.0F) == 0.0F &&
        LipCatchup(1.0F, std::numeric_limits<float>::quiet_NaN()) == 0.0F, "invalid clocks never reach native sampler");
    Require(OwnsLipLane(true, true, 0x1000, 0x1000), "bound lip track");
    Require(!OwnsLipLane(false, true, 0x1000, 0x1000) && !OwnsLipLane(true, false, 0x1000, 0x1000) &&
        !OwnsLipLane(true, true, 0x1000, 0x2000), "head, voice or lip replacement stops the driver");
    Require(MayRetireLip(true, true, 0x1000, 0x1000) && MayRetireLip(true, true, 0x1000, 0),
        "Stop and native-finished cleanup");
    Require(MayRetireLip(false, false, 0x1000, 0x1000), "detached retained head releases old track");
    Require(!MayRetireLip(false, true, 0x1000, 0x1000) && !MayRetireLip(true, true, 0x1000, 0x2000) &&
        !MayRetireLip(false, false, 0x1000, 0x2000), "handoff and replacement lip resource survive cleanup");
    Require(MayRestorePhoneme(0.3F, 0.3F) && !MayRestorePhoneme(0.7F, 0.3F) &&
        !MayRestorePhoneme(std::numeric_limits<float>::quiet_NaN(), 0.3F), "restore only a matching final phoneme write");
    Require(ScanBudgetAvailable(7, 1499), "available scan budget");
    Require(!ScanBudgetAvailable(8, 1) && !ScanBudgetAvailable(1, 1500), "bounded indexing");
    Require(ResourceStem("Data\\Sound\\Voice\\Skyrim.esm\\FemaleNord\\Hello_00001234_1.wav") ==
        "sound\\voice\\skyrim.esm\\femalenord\\hello_00001234_1", "native extension must be replaced");
    Require(ResourceStem("sound/voice/Test.esp/MaleNord/Hi.fuz") == "sound\\voice\\test.esp\\malenord\\hi", "packed asset path");
    Require(ResourceStem("Data\\Sound\\Voice\\%s\\x.wav").empty(), "no unchecked format string");
    Require(ResourceStem("../voice.wav").empty(), "reject malformed path");
    std::cout << "Dialogue cache reuse/resume/invalidation, authority, lip transport, cleanup and asset-path scenarios passed\n";
}
