#include "Control/PlayerVoicePolicy.h"
#include "Control/DialoguePlayerPolicy.h"
#include <cstdlib>
#include <iostream>

using namespace Cinema::Control::PlayerVoicePolicy;
void Require(bool test, const char* message) { if (!test) { std::cerr << message << '\n'; std::exit(1); } }
void Put(std::vector<std::uint8_t>& b, std::uint32_t value)
{ for (unsigned i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>(value >> (8 * i))); }
std::vector<std::uint8_t> Wave(bool compressed)
{
    std::vector<std::uint8_t> b;
    Put(b, 0x46464952); Put(b, 1000000); Put(b, compressed ? 0x414D5758 : 0x45564157);
    Put(b, 0x20746D66); Put(b, 16);
    b.push_back(compressed ? 0x62 : 1); b.push_back(compressed ? 1 : 0); b.push_back(1); b.push_back(0);
    Put(b, 24000); Put(b, 48000); b.push_back(2); b.push_back(0); b.push_back(16); b.push_back(0);
    if (compressed) { Put(b, 0x73647064); Put(b, 8); Put(b, 120000); Put(b, 240000); }
    Put(b, 0x61746164); Put(b, compressed ? 12000 : 240000);
    return b;
}
int main()
{
    const auto bella = Metadata(R"json({"voice_pack_name":"bella","voice_pack_id":"voicebella"})json", Format::Legacy);
    const auto rangiku = Metadata(R"json({"voice_pack_name":"Rangiku DBVO (WIP)","voice_pack_id":"rangiku_dbvo"})json", Format::Legacy);
    const auto evanora = Metadata(R"json({"voice_pack_name":"Evanora","voice_pack_id":"Danagis_EvanoraVoice"})json", Format::Legacy);
    Require(bella && rangiku && evanora, "all three actual active MO2 metadata shapes are accepted");
    const auto escaped = Metadata("\xEF\xBB\xBF" R"json({"settings":{"voice_pack_id":"ignored"},"voice_pack_name":"Caf\u00e9 \"Voice\"","voice_pack_id":"cafe"})json", Format::Legacy);
    Require(escaped && escaped->name == "Caf\xC3\xA9 \"Voice\"" && escaped->id == "cafe", "top-level UTF-8 escaped names do not become resource IDs");
    Require(!Metadata(R"json({"voice_pack_name":"Bad","voice_pack_id":"../Other"})json", Format::Legacy) &&
        !Metadata(R"json({"voice_pack_name":"Bad","voice_pack_id":"C:\\Other"})json", Format::Legacy) &&
        !Metadata(R"json({"voice_pack_name":"Bad","voice_pack_id":"x","voice_pack_id":"y"})json", Format::Legacy),
        "traversal, absolute IDs and ambiguous duplicate IDs are rejected");
    Require(!Metadata(R"json({"voice_pack_name":"Bad\uD800","voice_pack_id":"x"})json", Format::Legacy) &&
        !Metadata(R"json({"voice_pack_name":"Bad\nVoice","voice_pack_id":"x"})json", Format::Legacy) &&
        !Metadata(std::string(kMaxMetadataBytes + 1, ' '), Format::Legacy), "malformed display strings and oversized metadata cannot enter the catalog");
    Require(PackKey(Format::Legacy, "VoiceBella") == bella->key &&
        PackKey(Format::ReVoiced, "voicebella") != bella->key, "voice selection keys deduplicate Windows casing and distinguish format namespaces");
    Require(LegacyNames("Are we ready?").front() == "Are_we_ready_", "Rangiku's real filename convention matches the player prompt");
    const auto ellipsis = LegacyNames("...dead.");
    Require(ellipsis.front() == "...dead." && !NormalizeAudioPath("Sound/DBVO/rangiku_dbvo/...dead..fuz").empty(),
        "actual ellipsis filenames are valid rather than mistaken for traversal");
    const auto legacyWav = LegacyNames("Are you Hircine?");
    Require(legacyWav.back() == "Are you Hircine", "the installed disabled Irshin WAV convention remains resolvable when enabled");
    Require(LegacyNames("[Persuade] I can help.").size() == 4, "a dialogue-tag fallback does not erase the exact first candidate");
    Require(NormalizeAudioPath("Data/Sound/DBVO/voicebella/Hello.fuz") == "Sound\\DBVO\\voicebella\\Hello.fuz", "resource reads use active Data-relative paths for MO2 and Vortex");
    Require(NormalizeAudioPath("Sound/DBVO/x/../y.fuz").empty() && NormalizeAudioPath("Sound/DBVO/x/y.exe").empty() &&
        NormalizeAudioPath("Sound/Voice/x/y.fuz").empty() && NormalizeAudioPath("D:/Sound/DBVO/x/y.fuz").empty(),
        "third-party voice playback stays inside declared DBVO/DBReV audio resources");

    Require(NativeVoicePath("Sound/DBVO/voicebella/Never_mind..fuz") ==
        "Data\\Sound\\DBVO\\voicebella\\Never_mind..wav",
        "the observed failed FUZ is requested as the same Data/WAV contract used by working native speech");
    Require(NativeVoicePath("Data/Sound/DBReV/pack/Skyrim.esm/dbrev_line_00099da2.FUZ") ==
        "Data\\Sound\\DBReV\\pack\\Skyrim.esm\\dbrev_line_00099da2.wav",
        "DBReV physical FUZ requests retain the plugin/local record layout through native loading");
    Require(NativeVoicePath("Sound/DBVO/rangiku_dbvo/...dead..fuz") ==
        "Data\\Sound\\DBVO\\rangiku_dbvo\\...dead..wav" &&
        NativeVoicePath("Sound/DBVO/x/../y.fuz").empty(),
        "real punctuation survives logical voice mapping while path traversal remains rejected");
    Require(NativeVoicePath("Sound/DBVO/voiceirshin/Are you Hircine.wav").empty() &&
        NativeVoicePath("Sound/DBVO/x/line.xwm").empty(),
        "raw WAV/XWM resources never enter the FUZ resource/LIP lease");

    auto wav = Wave(false); auto xwm = Wave(true);
    auto seconds = Duration(wav, 240044); auto compressed = Duration(xwm, 12060);
    Require(seconds && compressed && *seconds == 5 && *compressed == 5, "PCM bytes and xWMA decoded samples give the same exact duration");
    std::vector<std::uint8_t> fuz; Put(fuz, 0x455A5546); Put(fuz, 1); Put(fuz, 8); Put(fuz, 0); Put(fuz, 0);
    fuz.insert(fuz.end(), xwm.begin(), xwm.end());
    const auto fuzSeconds = Duration(fuz, 12080);
    Require(fuzSeconds && *fuzSeconds == 5, "FUZ LIP length is skipped before reading audio timings");
    Require(!Duration(fuz, 40), "truncated physical audio is rejected instead of pretending to be playable");
    fuz[8] = 0xFF; fuz[9] = 0xFF; fuz[10] = 0xFF; fuz[11] = 0x7F;
    Require(!Duration(fuz, 12080), "oversized FUZ LIP offsets cannot overrun the bounded header");
    auto bad = Wave(false); bad[32] = 0; bad[33] = 0; bad[34] = 0; bad[35] = 0;
    bad[28] = 0; bad[29] = 0; bad[30] = 0; bad[31] = 0;
    Require(!Duration(bad, 240044), "invalid byte rates do not divide by zero or arm an unbounded transport");
    Require(LipTime(2.5F, 5, 3) == 1.5F && LipTime(100, 5, 3) == 3 && LipTime(1, 0, 3) == 0,
        "accepted silent phonemes follow measured audio time and end neutral");
    Require(Cinema::Control::DialoguePolicy::ScrollBrowserOffset(0, 20, 4, true, 3) == 3 &&
        Cinema::Control::DialoguePolicy::ClampBrowserOffset(99, 20, 4) == 16,
        "voice lists scroll with the actual small dock viewport rather than fixed page clicks");
    std::cout << "PASS Player voice compatibility: active metadata, filename mapping, FUZ durations, selection identity and lip timing\n";
}
