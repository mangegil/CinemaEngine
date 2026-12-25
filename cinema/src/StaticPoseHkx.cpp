#include "Control/StaticPoseHkx.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <utility>
#include <limits>

namespace Cinema::Control::StaticPoseHkx
{
    namespace
    {
        using Bytes = std::vector<std::uint8_t>;
        using Offset = std::uint32_t;
        constexpr Offset Align16(Offset n) { return (n + 15u) & ~15u; }

        void Word(Bytes& out, Offset at, Offset value)
        {
            for (unsigned i = 0; i < 4; ++i) out[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
        }
        void String(Bytes& out, Offset at, std::string_view s)
        {
            std::copy(s.begin(), s.end(), out.begin() + at);
        }
        void Section(Bytes& out, Offset at, std::string_view name, Offset start,
                     Offset local, Offset global, Offset classes, Offset end)
        {
            String(out, at, name);
            out[at + 19] = 0xff;
            Word(out, at + 20, start);
            Word(out, at + 24, local);
            Word(out, at + 28, global);
            Word(out, at + 32, classes);
            for (Offset i : {36u, 40u, 44u}) Word(out, at + i, end);
        }
        // F4: the lowest bit of a string pointer is a flag of Havok: the text belongs to its object, which frees it. A text at an odd place
        // is read from one byte before it, so the game sees an empty name, and it crashes when the animation is unloaded: Havok frees a
        // piece from the middle of the file. Every text is at a multiple of 16 now. The files from before are still opened.
        enum class Layout { Now, TextsAligned, Packed, PackedTablesUnpadded };
        Offset Room(std::size_t length, bool packed)
        {
            const auto size = static_cast<Offset>(length + 1u);
            return packed ? size : Align16(size);
        }
        void Array(Bytes& out, Offset at, Offset count)
        {
            // The pointer is resolved by a section fixup. The high bit denotes packed storage.
            Word(out, at + 8, count);
            Word(out, at + 12, 0x80000000u | count);
        }
    }

    bool ValidTransform(const Transform& t) noexcept
    {
        const auto finite = [](float v) { return std::isfinite(v); };
        if (!std::all_of(t.translation.begin(), t.translation.end(), finite) ||
            !std::all_of(t.scale.begin(), t.scale.end(), finite)) return false;
        float norm = 0;
        for (float v : t.rotation) norm += v * v;
        return std::isfinite(norm) && std::abs(norm - 1.0f) < 0.002f;
    }

    static std::vector<std::uint8_t> EncodePackfile(std::string_view skeleton,
        float duration, Offset tracks, std::span<const Transform> samplesForClip,
        std::span<const std::string> trackNames, bool repeatPose,
        std::span<const Annotations::Event> annotations = {}, Layout layout = Layout::Now)
    {
        const bool packedText = layout == Layout::Packed || layout == Layout::PackedTablesUnpadded;
        const bool legacyUnpaddedFixups = layout == Layout::PackedTablesUnpadded;
        if (skeleton.empty() || skeleton.size() > 1023 || skeleton.find('\0') != skeleton.npos ||
            !std::isfinite(duration) || duration <= 0.0F || duration > kMaxDuration ||
            tracks == 0 || tracks > kMaxTracks || samplesForClip.size() > kMaxSamples ||
            samplesForClip.size() % tracks != 0) return {};
        const auto frameCount = samplesForClip.size() / tracks;
        if ((repeatPose ? frameCount != 1 : frameCount < 2) || frameCount > kMaxFrames ||
            !std::all_of(samplesForClip.begin(), samplesForClip.end(), ValidTransform)) return {};
        const auto sampleCount = static_cast<Offset>(samplesForClip.size()) * (repeatPose ? 2u : 1u);
        const bool named = !trackNames.empty();
        if (named && trackNames.size() != tracks) return {};
        std::uint64_t annotationStringBytes=0;
        for (const auto& name : trackNames) {
            if (name.empty() || name.size() > 255 || name.find('\0') != name.npos)
                return {};
            annotationStringBytes+=Room(name.size(),packedText);
        }
        if (annotationStringBytes > std::numeric_limits<Offset>::max()/4)
            return {};

        // Skyrim uses a little-endian, 64-bit hk_2010.2.0-r1 packfile with three sections.
        constexpr Offset namesAt = 208, dataAt = 400;
        constexpr Offset container = 112, animation = 240, samples = 336;
        const Offset binding = samples + sampleCount * 48;
        const Offset rigName = binding + 80;
        const Offset indices = Align16(rigName + static_cast<Offset>(skeleton.size()) + 1);
        const Offset annotationArray = Align16(indices + 2u * tracks);
        // hkaAnnotationTrack = 8-byte name ptr + 16-byte hkArray.
        const Offset annotationTracksEnd = annotationArray + (named ? 24u * tracks : 0u);
        const Offset annotationStrings = packedText ? annotationTracksEnd : Align16(annotationTracksEnd);
        if (static_cast<std::uint64_t>(annotationStrings)+annotationStringBytes > 64u*1024u*1024u)
            return {};
        const auto namesEnd = named
            ? annotationStrings + static_cast<Offset>(annotationStringBytes)
            : indices + 2u * tracks;
        // Keep legacy empty-annotation output byte-identical.
        if ((!named && !annotations.empty()) || annotations.size() > 65536u) return {};
        std::vector<std::vector<const Annotations::Event*>> events(tracks);
        std::uint64_t textBytes=0, nonemptyTracks=0;
        for (const auto& e : annotations) {
            if (e.track>=tracks || !std::isfinite(e.seconds) || e.seconds<0 ||
                e.seconds>duration || e.text.size()>1024 || e.text.find('\0')!=e.text.npos) return {};
            if(events[e.track].empty())++nonemptyTracks;
            events[e.track].push_back(&e);textBytes+=Room(e.text.size(),packedText);
        }
        const std::uint64_t dataEnd=Align16(namesEnd)+16ull*annotations.size()+textBytes;
        if (dataEnd>kMaxClipBytes) return {};
        const Offset eventBase=Align16(namesEnd);
        const Offset local=annotations.empty()?Align16(namesEnd):Align16(static_cast<Offset>(dataEnd));
        const Offset localFixupCount = 8u + (named ? 1u+tracks : 0u)
            + static_cast<Offset>(nonemptyTracks+annotations.size());
        const auto tableEnd = [legacyUnpaddedFixups](Offset size) {
            return legacyUnpaddedFixups ? size : Align16(size);
        };
        const Offset global = tableEnd(local + 8u * localFixupCount);
        const Offset classes = tableEnd(global + 4u * 12u);
        const Offset end = tableEnd(classes + 4u * 12u);
        if (dataAt + end > kMaxClipBytes) return {};
        Bytes out(dataAt + end);
        // Havok marks unused fixup words with -1 and aligns each table.
        std::fill(out.begin() + dataAt + local, out.end(), 0xffu);
        Word(out, 0, 0x57e0e057); Word(out, 4, 0x10c0c010);
        Word(out, 12, 8); Word(out, 16, 0x01000108); Word(out, 20, 3); Word(out, 24, 2);
        String(out, 40, "hk_2010.2.0-r1"); out[55] = 0xff; Word(out, 60, 0xffffffffu);
        Section(out, 64, "__classnames__", namesAt, 192, 192, 192, 192);
        Section(out, 112, "__types__", dataAt, 0, 0, 0, 0);
        Section(out, 160, "__data__", dataAt, local, global, classes, end);
        struct ClassName { Offset signature; std::string_view name; };
        constexpr ClassName types[] = {
            {0x75585ef6, "hkClass"}, {0x5c7ea4c2, "hkClassMember"},
            {0x8a3609cf, "hkClassEnum"}, {0xce6f8a6c, "hkClassEnumItem"},
            {0x2772c11e, "hkRootLevelContainer"}, {0x8dc20333, "hkaAnimationContainer"},
            {0x930af031, "hkaInterleavedUncompressedAnimation"}, {0x66eac971, "hkaAnimationBinding"}
        };
        Offset pos = namesAt;
        std::array<Offset, 8> names{};
        for (std::size_t i = 0; i < names.size(); ++i) {
            Word(out, pos, types[i].signature);
            out[pos + 4] = 9;
            names[i] = pos + 5 - namesAt;
            String(out, pos + 5, types[i].name);
            pos += 6 + static_cast<Offset>(types[i].name.size());
        }
        std::fill(out.begin() + pos, out.begin() + dataAt, 0xff);
        Word(out, 36, names[4]);

        Array(out, dataAt, 1); // hkRootLevelContainer::namedVariants
        String(out, dataAt + 40, "Merged Animation Container");
        String(out, dataAt + 80, types[5].name);
        for (Offset i = 0; i < 5; ++i)
            Array(out, dataAt + container + 16 + i * 16, i == 1 || i == 2 ? 1u : 0u);

        const Offset anim = dataAt + animation;
        Word(out, anim + 16, 1); // HK_INTERLEAVED_ANIMATION
        Word(out, anim + 20, std::bit_cast<Offset>(duration));
        Word(out, anim + 24, tracks);
        Array(out, anim + 40, named ? tracks : 0u); // named annotation tracks
        Array(out, anim + 56, sampleCount);
        Array(out, anim + 72, 0); // float tracks
        pos = dataAt + samples;
        for (const auto& t : samplesForClip) {
            for (unsigned i = 0; i < 3; ++i) Word(out, pos + 4*i, std::bit_cast<Offset>(t.translation[i]));
            for (unsigned i = 0; i < 4; ++i) Word(out, pos + 16 + 4*i, std::bit_cast<Offset>(t.rotation[i]));
            for (unsigned i = 0; i < 3; ++i) Word(out, pos + 32 + 4*i, std::bit_cast<Offset>(t.scale[i]));
            pos += 48;
        }
        if (repeatPose)
            std::memcpy(out.data() + pos, out.data() + dataAt + samples, tracks * 48u);
        Array(out, dataAt + binding + 32, tracks);
        Array(out, dataAt + binding + 48, 0);
        String(out, dataAt + rigName, skeleton);
        for (Offset i = 0; i < tracks; ++i) {
            out[dataAt + indices + i*2] = static_cast<std::uint8_t>(i);
            out[dataAt + indices + i*2 + 1] = static_cast<std::uint8_t>(i >> 8);
        }
        std::vector<Offset> nameOffsets;
        if (named) {
            nameOffsets.reserve(tracks);
            auto cursor = annotationStrings;
            for (const auto& name : trackNames) {
                nameOffsets.push_back(cursor);
                // The pointer field and empty annotation hkArray remain zero,
                // with normal section-relative pointer fixups for each name.
                String(out, dataAt + cursor, name);
                cursor += Room(name.size(),packedText);
            }
        }

        std::vector<std::pair<Offset,Offset>> eventFixups;
        Offset eventAt=eventBase;
        Offset textAt=eventBase+static_cast<Offset>(16u*annotations.size());
        if (named && layout == Layout::Now)
            for (Offset i = 0; i < tracks; ++i) Array(out, dataAt + annotationArray + 24u*i + 8u, 0u); // an empty list owns nothing either
        for(Offset i=0;i<tracks;++i)if(!events[i].empty()){
            const Offset track=annotationArray+24u*i;
            Array(out,dataAt+track+8,static_cast<Offset>(events[i].size()));
            eventFixups.emplace_back(track+8,eventAt);
            for(const auto* e:events[i]){
                Word(out,dataAt+eventAt,std::bit_cast<Offset>(e->seconds));
                String(out,dataAt+textAt,e->text);
                eventFixups.emplace_back(eventAt+8,textAt);
                textAt+=Room(e->text.size(),packedText);eventAt+=16;
            }
        }
        // Havok section-relative local pointer fixups.
        pos = dataAt + local;
        const Offset localFixups[] = {
            0,16, 16,40, 24,80, container+32,208, container+48,224,
            animation+56,samples, binding+16,rigName, binding+32,indices
        };
        for (Offset word : localFixups) { Word(out, pos, word); pos += 4; }
        if (named) {
            Word(out, pos, animation+40); pos+=4;
            Word(out, pos, annotationArray); pos+=4;
            for (Offset i = 0; i < tracks; ++i) {
                Word(out, pos, annotationArray + 24u*i); pos+=4;
                Word(out, pos, nameOffsets[i]); pos+=4;
            }
        }
        for(const auto& [src,dst]:eventFixups){Word(out,pos,src);pos+=4;Word(out,pos,dst);pos+=4;}
        // Global construction references and virtual class fixups.
        pos = dataAt + global;
        const Offset globalFixups[] = {
            32,2,container, 208,2,animation, 224,2,binding, binding+24,2,animation
        };
        const Offset classFixups[] = {
            0,0,names[4], container,0,names[5],
            animation,0,names[6], binding,0,names[7]
        };
        for (const Offset word : globalFixups) { Word(out, pos, word); pos+=4; }
        pos = dataAt + classes;
        for (const Offset word : classFixups) { Word(out, pos, word); pos+=4; }
        return out;
    }

    std::vector<std::uint8_t> Encode(std::string_view skeleton,
        std::span<const Transform> pose, std::span<const std::string> trackNames)
    {
        if (pose.size() > kMaxTracks) return {};
        return EncodePackfile(skeleton, 1.0F, static_cast<Offset>(pose.size()), pose,
            trackNames, true);
    }

    std::vector<std::uint8_t> EncodeClip(const Clip& clip)
    {
        if(clip.graphAnnotations)return {}; // require explicit authoring bake or original witness projection
        return EncodePackfile(clip.skeleton, clip.duration, clip.trackCount, clip.samples,
            clip.trackNames, false, clip.annotations);
    }

    bool DecodeClip(std::span<const std::uint8_t> bytes, Clip& clip)
    {
        constexpr std::size_t firstSample = 400 + 336;
        const auto readWord = [&](std::size_t at) {
            std::uint32_t value = 0;
            for (unsigned i = 0; i < 4; ++i)
                value |= static_cast<std::uint32_t>(bytes[at + i]) << (i * 8);
            return value;
        };
        if (bytes.size() < firstSample || bytes.size() > kMaxClipBytes ||
            readWord(0) != 0x57e0e057 || readWord(4) != 0x10c0c010) return false;
        constexpr Offset animation = 400 + 240;
        const auto tracks = readWord(animation + 24);
        const auto sampleCount = readWord(animation + 56 + 8);
        const float duration = std::bit_cast<float>(readWord(animation + 20));
        if (tracks == 0 || tracks > kMaxTracks || sampleCount > kMaxSamples ||
            sampleCount % tracks != 0 || sampleCount / tracks < 2 ||
            sampleCount / tracks > kMaxFrames ||
            !std::isfinite(duration) || duration <= 0.0F || duration > kMaxDuration) return false;
        const auto rigAt = firstSample + static_cast<std::size_t>(sampleCount) * 48 + 80;
        if (rigAt >= bytes.size()) return false;
        const auto stop = std::min<std::size_t>(rigAt + 1024, bytes.size());
        const auto beginName = bytes.begin() + rigAt;
        const auto endName = std::find(beginName, bytes.begin() + stop, 0);
        if (endName == bytes.begin() + stop || endName == beginName) return false;
        std::string candidateName(beginName, endName);
        std::vector<Transform> candidate(sampleCount);
        const auto readFloat = [&](std::size_t at) { return std::bit_cast<float>(readWord(at)); };
        for (std::size_t index = 0; index < sampleCount; ++index) {
            const auto start = firstSample + index * 48;
            auto& transform = candidate[index];
            for (unsigned i = 0; i < 3; ++i) {
                transform.translation[i] = readFloat(start + i * 4);
                transform.scale[i] = readFloat(start + 32 + i * 4);
            }
            for (unsigned i = 0; i < 4; ++i)
                transform.rotation[i] = readFloat(start + 16 + i * 4);
        }
        // Independently inspect annotations; preserve exact event seconds and text.
        std::vector<Annotations::Event> decodedEvents;
        try{
            auto animations=Annotations::Read(bytes);
            if(animations.size()!=1||animations[0].encoding!="hkaInterleavedUncompressedAnimation"||
                animations[0].duration!=duration)return false;
            decodedEvents=std::move(animations[0].events);
        }catch(const std::runtime_error&){return false;}
        // Collect a name for each track only when the hkaAnnotationTrack
        // count precisely matches the transform count. Anonymous HKX retains
        // the original byte-identical encoding and strict canonical check.
        std::vector<std::string> decodedNames;
        const auto annotationCount = readWord(400 + 240 + 40 + 8);
        if (annotationCount != 0) {
            if (annotationCount != tracks) return false;
            const auto local = readWord(160+24);
            const auto global = readWord(160+28);
            if (local >= global || 400ull+global > bytes.size() ||
                (global-local)%8u != 0u) return false;
            const auto ptr = [&](const Offset at)->Offset {
                for (Offset i=local;i<global;i+=8u)
                    if (readWord(400+i)==at) return readWord(400+i+4u);
                return 0xffffffffu;
            };
            const auto arrayAt=ptr(240+40);
            if (arrayAt==0xffffffffu || 400ull+arrayAt+24ull*tracks > bytes.size())
                return false;
            decodedNames.reserve(tracks);
            for (Offset i=0;i<tracks;++i) {
                const auto nameAt=ptr(arrayAt+24u*i);
                if (nameAt==0xffffffffu || 400ull+nameAt>=bytes.size())
                    return false;
                const auto begin=bytes.begin()+400+nameAt;
                const auto limit=bytes.begin()+std::min<std::size_t>(
                    bytes.size(),400ull+nameAt+256u);
                const auto end=std::find(begin,limit,0);
                if (end==begin || end==limit) return false;
                decodedNames.emplace_back(begin,end);
            }
        }
        const auto matches = [&](const Bytes& encoding) {
            return std::equal(bytes.begin(), bytes.end(), encoding.begin(), encoding.end());
        };
        // F4: as it is written now, or as one of the versions before it wrote the file
        const auto written = [&](Layout layout) {
            return matches(EncodePackfile(candidateName, duration, tracks, candidate, decodedNames, false, decodedEvents, layout));
        };
        if (!written(Layout::Now) && !written(Layout::Packed) && !written(Layout::TextsAligned) && !written(Layout::PackedTablesUnpadded)) return false;
        clip = {std::move(candidateName), std::move(decodedNames), tracks, duration, std::move(candidate), std::move(decodedEvents)};
        return true;
    }

    bool Decode(std::span<const std::uint8_t> bytes, std::string& skeleton,
        std::vector<Transform>& pose, std::vector<std::string>* trackNames)
    {
        Clip clip;
        if (!DecodeClip(bytes, clip) || clip.FrameCount() != 2 || clip.duration != 1.0F || !clip.annotations.empty()) return false;
        const auto first = std::span(clip.samples).first(clip.trackCount);
        const auto same = [](const Transform& a, const Transform& b) {
            return std::memcmp(&a, &b, sizeof(Transform)) == 0;
        };
        static_assert(sizeof(Transform) == 10 * sizeof(float));
        if (!std::equal(first.begin(), first.end(), clip.samples.begin() + clip.trackCount, same))
            return false;
        clip.samples.resize(clip.trackCount);
        skeleton = std::move(clip.skeleton);
        pose = std::move(clip.samples);
        if (trackNames) *trackNames = std::move(clip.trackNames);
        return true;
    }
}
