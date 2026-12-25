#include "Control/SilentDialoguePolicy.h"
#include "Control/DialoguePlayerPolicy.h"
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace Cinema::Control::SilentDialoguePolicy;
static void Require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

int main()
{
    auto text = Normalize("  Halo,\tEgil!\r\n How are you?  ");
    Require(text && *text == "Halo, Egil! How are you?", "typing and pasted line endings produce the same phrase");
    Require(!Normalize(std::string(kMaxTextBytes + 1, 'a')) && !Normalize(std::string(kMaxGlyphs + 1, 'a')),
        "oversized requests are rejected rather than silently clipped");
    Require(!Normalize(std::string("\xC0\xAF", 2)) && !Normalize(std::string("\xED\xA0\x80", 3)) &&
        !Normalize(std::string("\xF4\x90\x80\x80", 4)) && !Normalize(std::string("\xE2\x82", 2)),
        "overlong, surrogate, out-of-range and truncated UTF-8 never reaches phoneme decoding");
    const auto localized = Normalize("caf\xC3\xA9 \xC3\xBC" "ber");
    Require(localized && *localized == "caf\xC3\xA9 \xC3\xBC" "ber", "display text retains accents");
    const auto accentPlan = Build(*localized);
    Require(accentPlan.spoken == 8, "accented UTF-8 is counted as a glyph, not bytewise articulation");
    const auto plan = Build(*text);
    Require(plan.spoken > 0 && plan.seconds > 1 && plan.seconds < 10, "a real short sentence produces a bounded performance");
    Require(Build("   ... !!! ???").spoken == 0, "punctuation-only input cannot start a face lease");
    Require(Build(std::string(800, 'a') + std::string(200, '.')).spoken == 0,
        "overlong timing is rejected without showing a partial phrase as complete");

    const auto bilabial = Build("mama");
    const auto digraph = Build("cheese");
    Require(bilabial.cues[1].phoneme == 2 && bilabial.cues[2].phoneme == 0, "BMP closure alternates with open vowels");
    Require(digraph.cues[1].phoneme == 3 && digraph.cues[2].phoneme == 5 && digraph.spoken == 4,
        "ch and ee produce one viseme each rather than doubled mouth movements");
    const auto plain = Build("halo");
    const auto punctuated = Build("halo!");
    Require(punctuated.seconds > plain.seconds + .25F, "sentence punctuation makes a visible pause");

    std::size_t cursor = 0;
    auto start = Sample(plan, 0, cursor);
    Require(std::all_of(start.begin(), start.end(), [](float v) { return v == 0; }), "start is neutral");
    float peak = 0;
    Phonemes previous{};
    for (float t = 0; t < plan.seconds; t += .002F) {
        const auto sample = Sample(plan, t, cursor);
        for (std::size_t i = 0; i < 16; ++i) {
            Require(std::isfinite(sample[i]) && sample[i] >= 0 && sample[i] <= 1, "every viseme stays in the engine channel range");
            Require(std::fabs(sample[i] - previous[i]) < .09F, "coarticulation is continuous rather than jumping between mouth shapes");
            peak = std::max(peak, sample[i]);
        }
        previous = sample;
    }
    Require(peak > .6F, "the timeline actually drives nonzero mouth shapes");
    const auto end = Sample(plan, plan.seconds, cursor);
    Require(std::all_of(end.begin(), end.end(), [](float v) { return v == 0; }), "finished phrase is neutral");
    const auto rewind = Sample(plan, .1F, cursor);
    std::size_t freshCursor = 0;
    Require(cursor < 3 && rewind == Sample(plan, .1F, freshCursor), "sampling a replacement from its start cannot retain the old cursor");
    const auto invalid = Sample(plan, std::numeric_limits<float>::quiet_NaN(), cursor);
    Require(std::all_of(invalid.begin(), invalid.end(), [](float v) { return v == 0; }), "invalid transport time writes no mouth motion");

    // Exercise the production composition/cleanup rules against a face's
    // manual value, our last rendered output, and a replacement native speaker.
    const float manual = .35F;
    Require(std::fabs(Base(.3F, .2F) - .5F) < .0001F && Base(.8F, .8F) == 1,
        "manual/native base keeps the accepted clamped additive composition");
    const float own = Mix(manual, .7F);
    Require(own > manual && own < 1 && Mix(manual, 0) == manual && Mix(1, .7F) == 1,
        "silent motion retains the manual layer and saturates safely");
    Require(MayRestore(true, false, own, own), "owned final output may return to the live baseline");
    Require(!MayRestore(true, false, .9F, own) && !MayRestore(true, true, own, own) &&
        !MayRestore(false, false, own, own), "foreign final values, native speech and a replacement face are preserved");

    TextInbox inbox;
    constexpr auto player = (7ULL << 32) | 0x14;
    constexpr auto npc = (8ULL << 32) | 0x1234;
    auto first = inbox.Stage("first", player);
    auto latest = inbox.Stage("latest", player);
    Require(first && latest != first && !inbox.Take(first, player), "only the latest bounded staged request can execute");
    Require(!inbox.Take(latest, npc), "a stale Muse/generation cannot consume text destined for another actor");
    auto taken = inbox.Take(latest, player);
    Require(taken && *taken == "latest" && !inbox.Take(latest, player), "text commands consume their value once");
    auto terminal = inbox.Stage("terminal", player); inbox.Clear();
    Require(!inbox.Take(terminal, player) && !inbox.Stage("none", 0), "terminal and unbound requests retain no executable text");

    Require(AllowTextReplay(true, false, true, false) && AllowTextReplay(true, false, false, true, 0x11),
        "focused text privately receives CharEvent and editing keys");
    Require(!AllowTextReplay(true, false, false, true, 0x01) && !AllowTextReplay(true, false, false, true, 0x29) &&
        !AllowTextReplay(false, false, true, false) && !AllowTextReplay(true, true, true, false) &&
        !AllowTextReplay(true, false, false, false), "Escape, Console priority, inactive typing and unrelated input stay outside the text replay lane");
    Require(ValidMode(0) && ValidMode(1) && ValidMode(2) && !ValidMode(3), "only the three supported browser modes are accepted");
    Require(ScanBudgetAvailable(127, 749) && !ScanBudgetAvailable(128, 749) && !ScanBudgetAvailable(0, 750),
        "player prompt indexing has a count and time budget");
    for (auto busy : {1U, 2U, 4U, 8U, 16U, 32U}) {
        Require(Cinema::Control::DialoguePolicy::MayPlay({0x14, true, false, true, false, busy != 0}) !=
            Cinema::Control::DialoguePolicy::Denial::None, "silent playback cannot waive any native speech blocker");
    }
    std::cout << "Silent Dialogue UTF-8, punctuation, viseme continuity, manual composition, cooperative cleanup, stale Muse requests and text input scenarios passed\n";
}
