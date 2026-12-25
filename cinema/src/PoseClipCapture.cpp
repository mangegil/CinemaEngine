#include "RegistryDependency.h"
#include "Control/PoseClipCapture.h"
#include "Control/PoseScaleProjection.h"
#include "Control/NativeTrackBinding.h"
#include "NativeNamedTrackBinding.h"
#include "Control/PoseLibrary.h"
#include "Control/PoseMotion.h"
#include "Control/MirrorLocalDeltaRigMath.h"
#include "Control/PoseCmeAuthorityPolicy.h"
#include "Control/StaticPoseHkx.h"
#include "RE/Skyrim.h"
#include "RE/H/hkbCharacterSetup.h"
#include "RE/H/hkQsTransform.h"
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <vector>

namespace Cinema::Control
{
    namespace
    {
        using Transform = StaticPoseHkx::Transform;
        // CommonLib forward-declares hkaSkeleton. These are its reflected Havok 2010
        // fields in both x64 runtimes. Copy the prefix while the animation manager holds the graph.
        template <class T> struct ArrayView { const T* data; std::int32_t size, capacity; };
        struct Bone { std::uintptr_t name; std::uint8_t lockTranslation; std::uint8_t padding[7]; };
        struct RigPrefix {
            std::byte referencedObject[16];
            std::uintptr_t name;
            ArrayView<std::int16_t> parents;
            ArrayView<Bone> bones;
            ArrayView<RE::hkQsTransform> reference;
        };
        static_assert(offsetof(RigPrefix, parents) == 0x18 && offsetof(RigPrefix, bones) == 0x28 &&
                      offsetof(RigPrefix, reference) == 0x38 && sizeof(Bone) == 16);
        struct Track { std::string name; std::int16_t parent; Transform rest; };

        std::string RigString(std::uintptr_t tagged)
        {
            const auto* s = reinterpret_cast<const char*>(tagged & ~std::uintptr_t{1});
            const auto n = s ? strnlen_s(s, 1024) : 0;
            return n && n < 1024 ? std::string(s, n) : std::string{};
        }
        bool ReadRig(RE::Actor& actor, std::string& name, std::vector<Track>& tracks)
        {
            RE::BSAnimationGraphManagerPtr manager;
            if (!actor.GetAnimationGraphManager(manager) || !manager) return false;
            auto& runtime = manager->GetRuntimeData();
            const RE::BSSpinLockGuard guard(runtime.updateLock);
            const auto& graphs = manager->graphs;
            auto active = runtime.activeGraph;
            if(auto* root=actor.Get3D()){
                for(std::size_t i=0;i<graphs.size();++i){
                    const auto& graph=graphs[i];
                    if(graph&&graph->holder==&actor&&static_cast<RE::NiAVObject*>(graph->rootNode)==root){
                        active=static_cast<decltype(active)>(i);break;
                    }
                }
            }
            if (active >= graphs.size() || !graphs[active] || graphs[active]->holder != &actor) {
                active = 0;
                while (active < graphs.size() && (!graphs[active] || graphs[active]->holder != &actor)) ++active;
                if (active == graphs.size()) return false;
            }
            const auto& setup = graphs[active]->characterInstance.setup;
            if (!setup || !setup->animationSkeleton) return false;
            RigPrefix rig{};
            std::memcpy(&rig, setup->animationSkeleton.get(), sizeof(rig));
            auto count = rig.bones.size;
            if (count < 1 || count > 4096 || count != rig.parents.size || count != rig.reference.size ||
                !rig.bones.data || !rig.parents.data || !rig.reference.data) return false;
            name = RigString(rig.name);
            if (name.empty()) return false;
            tracks.reserve(count);
            for (int i = 0; i < count; ++i) {
                Track t{RigString(rig.bones.data[i].name),rig.parents.data[i],{}};
                if (t.name.empty() || t.parent < -1 || t.parent >= i) return false;
                const auto& rest = rig.reference.data[i];
                float v[4];
                _mm_storeu_ps(v, rest.translation.quad);
                std::copy_n(v, 3, t.rest.translation.begin());
                _mm_storeu_ps(t.rest.rotation.data(), rest.rotation.vec.quad);
                _mm_storeu_ps(v, rest.scale.quad);
                std::copy_n(v, 3, t.rest.scale.begin());
                tracks.push_back(std::move(t));
            }
            return true;
        }

        std::array<float,4> ToQuaternion(const RE::NiMatrix3& matrix)
        {
            const auto& m = matrix.entry;
            std::array<float,4> q{};
            const float trace = m[0][0]+m[1][1]+m[2][2];
            if (trace > 0) {
                const float s = 2 * std::sqrt(trace+1);
                q = {(m[2][1]-m[1][2])/s, (m[0][2]-m[2][0])/s, (m[1][0]-m[0][1])/s, 0.25f*s};
            } else {
                const int i = m[1][1] > m[0][0] ? (m[2][2] > m[1][1] ? 2 : 1) : (m[2][2] > m[0][0] ? 2 : 0);
                const int j = (i+1)%3, k = (i+2)%3;
                const float s = 2 * std::sqrt(std::max(0.0f, 1+m[i][i]-m[j][j]-m[k][k]));
                if (s == 0) return {};
                q[i] = 0.25f*s;
                q[j] = (m[j][i]+m[i][j])/s;
                q[k] = (m[k][i]+m[i][k])/s;
                q[3] = (m[k][j]-m[j][k])/s;
            }
            const float norm = std::sqrt(q[0]*q[0]+q[1]*q[1]+q[2]*q[2]+q[3]*q[3]);
            if (norm > 0) for (auto& value : q) value /= norm;
            return q;
        }

        RE::NiTransform FromQuaternion(const std::array<float, 3>& position,
            const std::array<float, 4>& rotation, float scale)
        {
            const auto [x, y, z, w] = rotation;
            RE::NiTransform result{};
            result.translate = {position[0], position[1], position[2]};
            result.rotate.entry[0][0] = 1 - 2 * (y*y + z*z);
            result.rotate.entry[0][1] = 2 * (x*y - w*z);
            result.rotate.entry[0][2] = 2 * (x*z + w*y);
            result.rotate.entry[1][0] = 2 * (x*y + w*z);
            result.rotate.entry[1][1] = 1 - 2 * (x*x + z*z);
            result.rotate.entry[1][2] = 2 * (y*z - w*x);
            result.rotate.entry[2][0] = 2 * (x*z - w*y);
            result.rotate.entry[2][1] = 2 * (y*z + w*x);
            result.rotate.entry[2][2] = 1 - 2 * (x*x + y*y);
            result.scale = scale;
            return result;
        }

        std::string_view NodeName(const RE::NiAVObject* node)
        {
            const char* name = node ? node->name.c_str() : nullptr;
            return name ? std::string_view(name) : std::string_view{};
        }

        bool ReadClipBytes(const std::filesystem::path& path, std::uintmax_t size,
            std::vector<std::uint8_t>& bytes)
        {
            if (size == 0 || size > StaticPoseHkx::kMaxClipBytes) return false;
            std::ifstream file(path, std::ios::binary);
            bytes.resize(static_cast<std::size_t>(size));
            return file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)) &&
                file.peek() == std::char_traits<char>::eof();
        }

        bool AtomicSave(const std::filesystem::path& path,
            const std::vector<std::uint8_t>& bytes, bool replaceExisting,
            std::string& status)
        {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec) {
                status = "CREATE HKX DIRECTORY FAILED / " + ec.message();
                return false;
            }
            const auto folder = std::filesystem::absolute(path.parent_path(), ec);
            if (ec) {
                status = "RESOLVE HKX PATH FAILED / " + ec.message();
                return false;
            }
            wchar_t tmp[MAX_PATH]{};
            if (!GetTempFileNameW(folder.c_str(), L"chk", 0, tmp)) {
                status = "HKX TEMP FILE FAILED / WIN32=" + std::to_string(GetLastError());
                return false;
            }
            bool written = false;
            {
                std::ofstream out(std::filesystem::path(tmp),std::ios::binary|std::ios::trunc);
                if (out) {
                    out.write(reinterpret_cast<const char*>(bytes.data()),
                        static_cast<std::streamsize>(bytes.size()));
                    out.close();
                    written = static_cast<bool>(out);
                }
            }
            if (!written) {
                status = "HKX TEMP WRITE FAILED";
                DeleteFileW(tmp);
                return false;
            }
            // Verify the temporary bytes before replacing any existing HKX.
            std::ifstream verify(std::filesystem::path(tmp),std::ios::binary);
            const std::vector<std::uint8_t> readback((std::istreambuf_iterator<char>(verify)),
                std::istreambuf_iterator<char>());
            const bool readOk=!verify.bad()&&readback==bytes;
            verify.close();
            if(!readOk){status="HKX TEMP READBACK FAILED";DeleteFileW(tmp);return false;}
            if (!MoveFileExW(tmp,path.c_str(),
                MOVEFILE_WRITE_THROUGH | (replaceExisting ? MOVEFILE_REPLACE_EXISTING : 0))) {
                const auto winError=GetLastError();
                status = "HKX FINAL MOVE FAILED / WIN32=" + std::to_string(winError);
                DeleteFileW(tmp);
                return false;
            }
            status = "HKX WRITE ATOMIC PASS";
            return true;
        }
    }

    bool WritePresentedPoseClip(RE::Actor& actor, const std::filesystem::path& path,
        std::unordered_set<std::string> authored, std::string& status, bool replaceExisting)
    {
        auto* root = actor.Get3D();
        std::string skeleton;
        std::vector<Track> rig;
        if (!root || !ReadRig(actor, skeleton, rig)) { status = "ANIMATION SKELETON UNAVAILABLE"; return false; }
        std::vector<RE::NiAVObject*> nodes;
        for (const auto& track : rig) nodes.push_back(root->GetObjectByName(RE::BSFixedString(track.name)));
        std::vector<Transform> pose;
        pose.reserve(rig.size());
        std::size_t sampled = 0;
        for (std::size_t i = 0; i < rig.size(); ++i) {
            const auto& track = rig[i];
            auto* node = nodes[i];
            auto* parent = track.parent >= 0 ? nodes[track.parent] : root;
            if (!node || !parent || node == root) { pose.push_back(track.rest); continue; }
            // Collapse intermediate XPMSSE/CME nodes into the local Havok track.
            // Stop at the rig parent, so character world position is never written to a clip.
            RE::NiTransform local = node->local;
            auto* ancestor = node->parent;
            while (ancestor && ancestor != parent && ancestor != root) {
                if (const char* n = ancestor->name.c_str()) authored.erase(n);
                local = ancestor->local * local;
                ancestor = ancestor->parent;
            }
            if (ancestor != parent) {
                if (std::abs(parent->world.scale) < 1e-6f) { pose.push_back(track.rest); continue; }
                local = parent->world.Invert() * node->world;
            }
            authored.erase(track.name);
            pose.push_back({{local.translate.x, local.translate.y, local.translate.z},
                            ToQuaternion(local.rotate), {local.scale, local.scale, local.scale}});
            ++sampled;
        }
        if (!sampled) { status = "NO MATCHING LIVE BONES"; return false; }
        // The transform-to-bone index array alone has no readable names.
        // Preserve bone names inside the standard hkaAnnotationTrack table;
        // SOMBody Pose Studio and other native HKX readers can bind all tracks
        // without depending on external skeleton.hkx or a sibling donor.
        std::vector<std::string> trackNames;
        trackNames.reserve(rig.size());
        for (const auto& bone : rig) trackNames.push_back(bone.name);
        const auto bytes = StaticPoseHkx::Encode(skeleton, pose, trackNames);
        if (bytes.empty()) {
            status = "INVALID BONE TRANSFORM";
            for (std::size_t i=0;i<pose.size();++i) {
                const auto& row=pose[i];
                float norm=0.0F;
                for (const auto value:row.rotation) norm+=value*value;
                bool valid=std::isfinite(norm) && std::abs(norm-1.0F)<0.002F;
                for (const auto value:row.translation) valid=valid && std::isfinite(value);
                for (const auto value:row.scale) valid=valid && std::isfinite(value);
                if (!valid) {
                    status += " / TRACK " + std::to_string(i) + " " + rig[i].name;
                    break;
                }
            }
            spdlog::warn("CINEMA_POSE_HKX action=ENCODE result=FAIL actor={:08X} detail='{}' tracks={}",
                actor.GetFormID(),status,pose.size());
            return false;
        }
        if (!AtomicSave(path,bytes,replaceExisting,status)) {
            const auto utf8=path.generic_u8string();
            spdlog::warn("CINEMA_POSE_HKX action=WRITE result=FAIL actor={:08X} path='{}' replace={} detail='{}'",
                actor.GetFormID(),std::string(utf8.begin(),utf8.end()),replaceExisting,status);
            return false;
        }
        status = std::to_string(sampled) + "/" + std::to_string(rig.size()) + " LIVE TRACKS";
        if (!authored.empty()) status += " / " + std::to_string(authored.size()) + " UNBOUND EDITS";
        const auto utf8Path = path.generic_u8string();
        spdlog::info("CINEMA_POSE_HKX actor={:08X} skeleton='{}' samples=2 live={} tracks={} unboundEdits={} path='{}' bytes={}",
            actor.GetFormID(), skeleton, sampled, rig.size(), authored.size(), std::string(utf8Path.begin(), utf8Path.end()), bytes.size());
        for (const auto& name : authored) spdlog::info("CINEMA_POSE_HKX unboundEdit='{}'", name);
        return true;
    }

    bool RefreshNativePoseRegistry(std::string& status) noexcept
    {
        try {
            auto data = WritablePoseLibraryDirectory();
            for (const auto* component : {L"Poses", L"Cinema", L"Plugins", L"SKSE"}) {
                if (_wcsicmp(data.filename().c_str(), component) != 0) {
                    status = "NATIVE REGISTRY COULD NOT RESOLVE DATA ROOT";
                    return false;
                }
                data = data.parent_path();
            }
            const auto registry =
                data / L"SKSE/Plugins/AnimationInjector/CinemaPoseExports/CinemaPoseExports.xml";
            const auto nativeClips =
                data / L"meshes/actors/character/animations/CinemaPoseExports";

            RegistryDependency::Plan plan;
            std::string previousXml;
            const auto readXml=[&](std::string& out,bool& exists){
                std::error_code error;
                exists=std::filesystem::exists(registry,error);
                if(error)return false;
                out.clear();
                if(!exists)return true;
                const auto size=std::filesystem::file_size(registry,error);
                if(error||!size||size>4*1024*1024)return false;
                std::ifstream input(registry,std::ios::binary);
                out.resize(static_cast<std::size_t>(size));
                return input.read(out.data(),static_cast<std::streamsize>(size)) &&
                    input.peek()==std::char_traits<char>::eof() && !input.bad();
            };
            bool registryExisted{};
            if(!readXml(previousXml,registryExisted)){status="NATIVE REGISTRY UNREADABLE";return false;}
            if(!RegistryDependency::Build(ReadPoseLibrary(),nativeClips,plan,status,previousXml))return false;
            for(const auto& skipped:plan.skipped)spdlog::info("CINEMA_NATIVE_HKX registrySkip='{}'",skipped);
            // Stage only missing content-addressed assets; preserve every old
            // native file for live sessions. XML is replaced only after the
            // complete verified plan and all writes succeed.
            for(const auto& [id,item]:plan.clips){
                std::vector<std::uint8_t> bytes;
                if(!RegistryDependency::ReadClip(item.file,id,bytes)||bytes.size()!=item.size){status="NATIVE SOURCE CHANGED / "+id;return false;}
                const auto installed=nativeClips/(id+".hkx");std::error_code ec;
                if(std::filesystem::exists(installed,ec)){
                    std::vector<std::uint8_t> existing;
                    if(!RegistryDependency::ReadClip(installed,id,existing)||existing!=bytes){
                        status="NATIVE CLIP CONFLICT / "+id;return false;
                    }
                }else if(ec||!AtomicSave(installed,bytes,false,status)){
                    if(ec)status=ec.message();return false;
                }
            }
            std::string currentXml;
            bool registryExistsNow{};
            if(!readXml(currentXml,registryExistsNow)||registryExistsNow!=registryExisted||
                currentXml!=previousXml){
                status="NATIVE REGISTRY CHANGED DURING PREPARATION";return false;
            }
            if(plan.clips.empty()&&!registryExisted){
                status="NO HUMANOID HKX TO REGISTER";return true;
            }
            const auto xml=RegistryDependency::Xml(plan);
            spdlog::info("CINEMA_NATIVE_HKX registryPlan={} dependencies={} groups={} skipped={}",plan.clips.size(),plan.dependencyCount,plan.groupCount,plan.skipped.size());
            // Skip a redundant write for already registered content. Otherwise
            // publish the complete verified plan atomically, leaving older
            // content-addressed clips available to active graphs.
            if(xml!=previousXml){
                const std::vector<std::uint8_t> config(xml.begin(),xml.end());
                if(!AtomicSave(registry,config,registryExisted,status))return false;
            }
            status = fmt::format("{} NATIVE CLIPS / ANIMATION INJECTOR RESTART REQUIRED", plan.clips.size());
            return true;
        } catch (const std::exception& e) {
            status = "NATIVE REGISTRY FAILED / " + std::string(e.what());
            return false;
        }
    }

    bool CaptureEditablePose(RE::Actor& actor, const std::unordered_set<std::string>& authored,
        PosePresetData& preset, std::string& status)
    {
        auto* root = actor.Get3D();
        std::vector<Track> rig;
        std::string skeleton;
        if (!root || !ReadRig(actor, skeleton, rig)) {
            status = "ANIMATION SKELETON UNAVAILABLE";
            return false;
        }
        auto* armature = root->GetObjectByName(RE::BSFixedString("NPC Root [Root]"));
        if (!armature) {
            status = "HUMANOID SKELETON UNAVAILABLE";
            return false;
        }
        std::unordered_set<std::string> saved;
        const auto addChain = [&](RE::NiAVObject* node) {
            auto* ancestor = node;
            while (ancestor && ancestor != armature) ancestor = ancestor->parent;
            if (ancestor != armature) return;
            for (; node && node != root; node = node->parent) {
                const auto name = NodeName(node);
                if (!name.empty() && saved.emplace(name).second) {
                    const auto q = ToQuaternion(node->local.rotate);
                    const auto& t = node->local.translate;
                    preset.locals.push_back({std::string(name),
                        node == armature ? std::string{} : std::string(NodeName(node->parent)),
                        {t.x, t.y, t.z, q[0], q[1], q[2], q[3], node->local.scale}});
                }
                if (node == armature) break;
            }
        };
        for (const auto& track : rig)
            addChain(root->GetObjectByName(RE::BSFixedString(track.name)));
        for (const auto& name : authored)
            addChain(root->GetObjectByName(RE::BSFixedString(name)));

        preset.baseMode = 1;
        if (preset.locals.empty() || !PosePresetFile::Validate(preset)) {
            status = "INVALID POSE SNAPSHOT";
            return false;
        }
        return true;
    }

    bool BindEditablePose(RE::Actor& actor, const PosePresetData& preset,
        std::unordered_map<std::string, RE::NiTransform>& locals, std::string& status)
    {
        auto* root = actor.Get3D();
        if (!root || preset.locals.empty()) return false;
        for (const auto& row : preset.locals) {
            auto* node = root->GetObjectByName(RE::BSFixedString(row.bone));
            // XPMSSE can insert an unnamed NiNode above pelvis. An empty
            // name matches that node while still rejecting a different parent.
            const auto parent = node ? NodeName(node->parent) : std::string_view{};
            if (!node || node == root || (row.bone != "NPC Root [Root]" &&
                    (!node->parent || parent != row.parent))) {
                status = "CURRENT SKELETON DOES NOT MATCH " + row.bone;
                spdlog::warn("CINEMA_POSE_LIBRARY action=BIND result=FAIL bone='{}' expectedParent='{}' actualParent='{}' found={}",
                    row.bone, row.parent, parent, node != nullptr);
                return false;
            }
            const auto& t = row.transform;
            locals.emplace(row.bone, FromQuaternion({t[0], t[1], t[2]},
                {t[3], t[4], t[5], t[6]}, t[7]));
        }
        return true;
    }

    bool ReadPoseClip(const std::filesystem::path& path,
        StaticPoseHkx::Clip& clip, std::string& status)
    {
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (error || size == 0 || size > StaticPoseHkx::kMaxClipBytes) {
            status = "CANNOT READ HKX";
            return false;
        }
        std::vector<std::uint8_t> bytes;
        if (!ReadClipBytes(path, size, bytes)) {
            status = "CANNOT OPEN HKX";
            return false;
        }
        if (!StaticPoseHkx::DecodeClip(bytes, clip)) {
            status = "HKX IS NOT A SUPPORTED CINEMA CLIP";
            return false;
        }
        return true;
    }

    bool WritePoseMotionClip(const std::filesystem::path& path,
        const StaticPoseHkx::Clip& clip, bool replaceExisting, std::string& status)
    {
        const auto bytes = StaticPoseHkx::EncodeClip(clip);
        if (bytes.empty()) {
            status = "INVALID ANIMATION SAMPLES";
            return false;
        }
        StaticPoseHkx::Clip decoded;
        if(!StaticPoseHkx::DecodeClip(bytes,decoded)||decoded.skeleton!=clip.skeleton||
           decoded.trackNames!=clip.trackNames||decoded.trackCount!=clip.trackCount||
           decoded.samples.size()!=clip.samples.size()||std::abs(decoded.duration-clip.duration)>0.0001F||
           !Annotations::SameEvents(decoded.annotations,clip.annotations)||
           !std::equal(decoded.samples.begin(),decoded.samples.end(),clip.samples.begin(),PoseMotion::Equivalent)){
            status="HKX ENCODE PARITY FAILED / ORIGINAL PRESERVED";return false;
        }
        if (!AtomicSave(path, bytes, replaceExisting, status)) return false;
        status = fmt::format("{} FRAMES / {:.2f}S / {} TRACKS",
            clip.FrameCount(), clip.duration, clip.trackCount);
        return true;
    }

    bool MapNativePoseClip(RE::Actor& actor, StaticPoseHkx::Clip& clip,
        std::span<const std::int16_t> indices, std::string& status)
    {
        if(clip.graphAnnotations){status="AUTHORING OVERLAY IS NOT A RAW GRAPH WITNESS";return false;}
        std::string skeleton;
        std::vector<Track> rig;
        if (!ReadRig(actor, skeleton, rig)) {
            status = "ACTOR NATIVE SKELETON UNAVAILABLE";
            return false;
        }
        // The active animation is already evaluated by this actor's Havok
        // character. Its explicit binding indices are authoritative; the
        // legacy originalSkeletonName is not an identity check for those
        // indices. Never assume track order if names differ and no map exists.
        auto plan = NativeTrackBinding::Resolve(
            clip.skeleton, skeleton, clip.trackCount, rig.size(), indices);
        if(!plan.Valid()&&indices.empty()&&clip.trackCount>rig.size()&&
           clip.trackNames.size()==clip.trackCount){
            std::vector<std::string> liveNames;std::vector<std::int16_t> parents;
            liveNames.reserve(rig.size());parents.reserve(rig.size());
            for(const auto& bone:rig){liveNames.push_back(bone.name);parents.push_back(bone.parent);}
            plan=NativeTrackBinding::ResolveNamed(clip.skeleton,skeleton,clip.trackNames,liveNames,parents);
            if(plan.Valid())spdlog::info("CINEMA_MOTION nativeBind=NAMED_HIERARCHY actor={:08X} sampledTracks={} liveBones={} mapped={} outsideLive={} restFilled={} source=HKX_ANNOTATION_TRACK_NAMES originalHKX=UNCHANGED",
                actor.GetFormID(),clip.trackCount,rig.size(),plan.matched,clip.trackCount-plan.matched,rig.size()-plan.matched);
        }
        if (!plan.Valid()) {
            status = std::string(plan.error);
            spdlog::warn("CINEMA_MOTION nativeBind=REJECTED actor={:08X} reason='{}' sourceSkeleton='{}' liveSkeleton='{}' sampledTracks={} liveBones={} nativeMap={} matched={}",
                actor.GetFormID(),status,clip.skeleton,skeleton,clip.trackCount,
                rig.size(),indices.size(),plan.matched);
            return false;
        }
        if (plan.skeletonNameAlias)
            spdlog::info("CINEMA_MOTION nativeBind=LIVE_INDEX_MAP actor={:08X} sourceSkeleton='{}' liveSkeleton='{}' sampledTracks={} liveBones={} mapped={} skipped={}",
                actor.GetFormID(),clip.skeleton,skeleton,clip.trackCount,rig.size(),
                plan.matched,clip.trackCount-plan.matched);
        const auto frames = clip.FrameCount();
        if (frames < 2 || frames > StaticPoseHkx::kMaxFrames ||
            rig.size() > StaticPoseHkx::kMaxTracks ||
            frames * rig.size() > StaticPoseHkx::kMaxSamples) {
            status = "ANIMATION TOO LARGE TO EDIT";
            return false;
        }
        const auto& tracks = plan.indices;
        StaticPoseHkx::Clip mapped{std::move(skeleton), {},
            static_cast<std::uint32_t>(rig.size()), clip.duration, {}};
        for (const auto& bone : rig) mapped.trackNames.push_back(bone.name);
        for(const auto& e:clip.annotations){
            if(e.track>=tracks.size()||tracks[e.track]<0||static_cast<std::size_t>(tracks[e.track])>=rig.size()){
                status="ANNOTATION TRACK UNMAPPED / ORIGINAL PRESERVED";return false;
            }
            auto mappedEvent=e;mappedEvent.track=static_cast<std::uint32_t>(tracks[e.track]);
            mapped.annotations.push_back(std::move(mappedEvent));
        }
        mapped.annotations=Annotations::OrderedEvents(mapped.annotations);
        mapped.samples.resize(frames * rig.size());
        for (std::size_t frame = 0; frame < frames; ++frame) {
            auto* out = mapped.samples.data() + frame * rig.size();
            for (std::size_t bone = 0; bone < rig.size(); ++bone) out[bone] = rig[bone].rest;
            for (std::size_t track = 0; track < tracks.size(); ++track)
                if (tracks[track] >= 0)
                    out[tracks[track]] = clip.samples[frame * tracks.size() + track];
        }
        clip = std::move(mapped);
        return true;
    }

    bool CreateNewPoseMotion(RE::Actor& actor, StaticPoseHkx::Clip& clip,
        PoseClipBinding& binding, std::string& status,const PosePresetData* fixedPreset)
    {
        auto* root=actor.Get3D();
        std::unordered_map<std::string,RE::NiTransform> fixed;
        if(fixedPreset&&!BindEditablePose(actor,*fixedPreset,fixed,status))return false;
        const auto localOf=[&](RE::NiAVObject* node){
            const auto at=fixed.find(std::string(NodeName(node)));
            return at==fixed.end()?node->local:at->second;
        };
        std::string skeleton;
        std::vector<Track> rig;
        if(!root || !ReadRig(actor,skeleton,rig) || rig.empty()) {
            status="NEW POSE / NATIVE SKELETON UNAVAILABLE";
            return false;
        }
        std::vector<RE::NiAVObject*> nodes;
        nodes.reserve(rig.size());
        for(const auto& track:rig)
            nodes.push_back(root->GetObjectByName(RE::BSFixedString(track.name)));
        std::vector<Transform> frame;
        frame.reserve(rig.size());
        for(std::size_t i=0;i<rig.size();++i) {
            const auto& track=rig[i];
            auto* node=nodes[i];
            auto* parent=track.parent>=0?nodes[track.parent]:root;
            Transform local=track.rest;
            if(node && node!=root && parent) {
                RE::NiTransform relative=localOf(node);
                auto* ancestor=node->parent;
                while(ancestor && ancestor!=parent && ancestor!=root) {
                    relative=localOf(ancestor)*relative;
                    ancestor=ancestor->parent;
                }
                if(ancestor==parent || (parent==root && ancestor==root)) {
                    local={{relative.translate.x,relative.translate.y,
                            relative.translate.z},
                           ToQuaternion(relative.rotate),
                           {relative.scale,relative.scale,relative.scale}};
                }
            }
            if(!StaticPoseHkx::ValidTransform(local)) {
                status="NEW POSE / INVALID SKELETON TRACK "+track.name;
                return false;
            }
            frame.push_back(local);
        }
        StaticPoseHkx::Clip candidate;
        candidate.skeleton=std::move(skeleton);
        candidate.trackCount=static_cast<std::uint32_t>(rig.size());
        candidate.duration=4.0F;
        constexpr std::size_t kFrames=241;
        candidate.samples.reserve(kFrames*frame.size());
        for(std::size_t i=0;i<kFrames;++i)
            candidate.samples.insert(candidate.samples.end(),frame.begin(),frame.end());
        for(const auto& track:rig)candidate.trackNames.push_back(track.name);
        if(candidate.samples.size()>StaticPoseHkx::kMaxSamples ||
           !BindPoseClip(actor,candidate,binding,status,false,fixedPreset))return false;
        clip=std::move(candidate);
        status="NEW POSE / EMPTY ANIMATION READY";
        return true;
    }

    bool AppendEditorLocalTracks(RE::Actor& actor, StaticPoseHkx::Clip& clip,
        PoseClipBinding& binding, std::span<const std::string> names,
        const std::unordered_map<std::string, RE::NiTransform>& rest)
    {
        auto* root=actor.Get3D();
        if(!root || binding.nativeAnchored || !binding.editorLocals.empty() ||
           clip.trackCount!=binding.parents.size() ||
           clip.trackCount!=binding.inverseIntermediates.size())return false;
        const auto frames=clip.FrameCount();
        if(!frames)return false;
        std::vector<Transform> values;
        std::vector<std::string> labels;
        std::unordered_map<std::size_t,PoseClipBinding::EditorLocal> extras;
        for(const auto& name:names) {
            if(std::find(clip.trackNames.begin(),clip.trackNames.end(),name)!=clip.trackNames.end() ||
               std::find(labels.begin(),labels.end(),name)!=labels.end())continue;
            const auto at=rest.find(name);
            auto* node=root->GetObjectByName(RE::BSFixedString(name));
            if(at==rest.end() || !node || node==root || !node->parent)continue;
            PoseClipBinding::EditorLocal extra{};
            extra.node=name;
            // Fold an own-CME edit into the sampled child local. Keep the
            // immutable CME in the NIF baseline; never key both authorities.
            const char* raw=node->parent->name.c_str();
            if(raw && PoseCmeAuthorityPolicy::IsOwnCme(raw,name)) {
                const auto cme=rest.find(raw);
                if(cme==rest.end() || !std::isfinite(cme->second.scale) ||
                   std::abs(cme->second.scale)<1e-6F)continue;
                extra.cme=raw;
                extra.inverseRestCme=cme->second.Invert();
            }
            const auto& t=at->second;
            const Transform initial{{t.translate.x,t.translate.y,t.translate.z},
                ToQuaternion(t.rotate),{t.scale,t.scale,t.scale}};
            if(!StaticPoseHkx::ValidTransform(initial))continue;
            extras.emplace(clip.trackCount+labels.size(),std::move(extra));
            labels.push_back(name);
            values.push_back(initial);
        }
        if(labels.empty())return true;
        const auto native=clip.trackCount;
        const auto count=native+labels.size();
        if(count>StaticPoseHkx::kMaxTracks ||
           frames>StaticPoseHkx::kMaxSamples/count)return false;
        std::vector<Transform> expanded;
        expanded.reserve(frames*count);
        for(std::size_t frame=0;frame<frames;++frame) {
            const auto begin=clip.samples.begin()+frame*native;
            expanded.insert(expanded.end(),begin,begin+native);
            expanded.insert(expanded.end(),values.begin(),values.end());
        }
        clip.trackNames.insert(clip.trackNames.end(),labels.begin(),labels.end());
        clip.trackCount=static_cast<std::uint32_t>(count);
        clip.samples=std::move(expanded);
        binding.editorLocals=std::move(extras);
        for(const auto& [track,entry]:binding.editorLocals)
            spdlog::info("CINEMA_MOTION editorLocal=BOUND track={} bone='{}' cme='{}' authority=NIF_REFERENCE_ONLY",
                track,entry.node,entry.cme);
        return true;
    }

    bool BindPoseClip(RE::Actor& actor, StaticPoseHkx::Clip& clip,
        PoseClipBinding& binding, std::string& status, bool nativeGraphBase,const PosePresetData* fixedPreset)
    {
        std::string skeleton;
        std::vector<Track> rig;
        auto* root = actor.Get3D();
        if (!root || !ReadRig(actor, skeleton, rig) || skeleton != clip.skeleton ||
            rig.size() != clip.trackCount ||
            (!clip.trackNames.empty() && clip.trackNames.size() != rig.size())) {
            status = "HKX SKELETON DOES NOT MATCH ACTOR";
            return false;
        }
        const bool anonymous = clip.trackNames.empty();
        if (anonymous) clip.trackNames.reserve(rig.size());
        PoseClipBinding next;
        if(fixedPreset){
            if(!BindEditablePose(actor,*fixedPreset,next.fixedLocals,status))return false;
            next.fixedPreset=fixedPreset->locals;
        }
        next.parents.reserve(rig.size());
        for (std::size_t index = 0; index < rig.size(); ++index) {
            const auto& bone = rig[index];
            if (anonymous) clip.trackNames.push_back(bone.name);
            else if (clip.trackNames[index] != bone.name) {
                status = "HKX BONE ORDER DOES NOT MATCH ACTOR";
                return false;
            }
            next.parents.push_back(bone.parent);
        }
        if (!RefreshPoseClipBinding(actor, clip, next, status, nativeGraphBase)) return false;
        binding = std::move(next);
        return true;
    }

    bool RefreshPoseClipBinding(RE::Actor& actor, const StaticPoseHkx::Clip& clip,
        PoseClipBinding& binding, std::string& status, bool nativeGraphBase)
    {
        auto* root = actor.Get3D();
        if (!root) return false;
        std::vector<RE::NiAVObject*> nodes;
        nodes.reserve(clip.trackCount);
        for (const auto& name : clip.trackNames)
            nodes.push_back(root->GetObjectByName(RE::BSFixedString(name)));

        const bool moving = PoseMotion::ContainsMotion(clip);
        const bool compensate=!nativeGraphBase&&PoseScaleProjection::Needs(clip.samples);
        if(compensate){
            PoseScaleProjection::Plan plan;
            double residual=0.0;std::size_t helpers=0;
            for(std::size_t f=0;f<clip.FrameCount();++f){
                const auto frame=std::span<const Transform>(clip.samples).subspan(f*clip.trackCount,clip.trackCount);
                if(!PoseScaleProjection::Build(binding.parents,clip.trackNames,frame,plan)){
                    const auto bone=plan.failure<clip.trackNames.size()?clip.trackNames[plan.failure]:"UNKNOWN";
                    status="UNREPRESENTABLE NATIVE SCALE / "+bone+" / FRAME "+std::to_string(f);
                    spdlog::warn("CINEMA_NATIVE_PROJECTION validation=REJECTED frame={} bone='{}' residual={}",f,bone,plan.maxBoneResidual);
                    return false;
                }
                residual=std::max(residual,plan.maxBoneResidual);helpers=std::max(helpers,plan.helpers);
            }
            spdlog::info("CINEMA_NATIVE_PROJECTION validation=PASS frames={} maxDeformScaleResidual={} compensatedHelpers={} rawScalePreserved=1",clip.FrameCount(),residual,helpers);
        }
        std::vector<std::optional<RE::NiTransform>> inverses(nodes.size());
        std::size_t bound = 0;
        std::size_t preservedUnboundRoots = 0;
        std::size_t preservedUnboundNativeHelpers = 0;
        std::size_t nativeNonUniformTracks = 0;
        std::vector<std::string> incompatibleBones;
        for (std::size_t index = 0; index < nodes.size(); ++index) {
            auto* node = nodes[index];
            const auto parentIndex = binding.parents[index];
            auto* parent = parentIndex >= 0 ? nodes[parentIndex] : root;
            if (!node || !parent || node == root) continue;
            auto* ancestor = node->parent;
            RE::NiTransform extra{};
            while (ancestor && ancestor != parent && ancestor != root) {
                const auto fixed=binding.fixedLocals.find(std::string(NodeName(ancestor)));
                extra = (fixed==binding.fixedLocals.end()?ancestor->local:fixed->second) * extra;
                ancestor = ancestor->parent;
            }
            if (ancestor != parent || std::abs(extra.scale) < 1e-6F) continue;
            const auto nativeScale = [](const Transform& transform) {
                const auto& scale = transform.scale;
                return scale[0] > 0.0001F && scale[0] <= 20.0F &&
                    std::abs(scale[0] - scale[1]) <= 1e-5F && std::abs(scale[0] - scale[2]) <= 1e-5F;
            };
            if(compensate){
                inverses[index]=extra.Invert();++bound;continue;
            }
            if (!nativeScale(clip.samples[index]) && !moving && !nativeGraphBase) continue;
            std::size_t badSample = clip.samples.size();
            if (moving || nativeGraphBase) {
                for (std::size_t sample = index; sample < clip.samples.size(); sample += nodes.size()) {
                    if (!nativeScale(clip.samples[sample])) {
                        badSample = sample;
                        break;
                    }
                }
            }
            if (badSample != clip.samples.size()) {
                const auto& scale = clip.samples[badSample].scale;
                if (nativeGraphBase) {
                    // The *live* Havok graph, not NiTransform, renders the
                    // source tracks. A non-uniform native scale is legal here;
                    // record it and preserve the original vector during key baking.
                    ++nativeNonUniformTracks;
                    inverses[index] = extra.Invert();
                    ++bound;
                    continue;
                }
                // These four Havok/behavior helper tracks carry the inverse
                // non-uniform scale of the animated root in this native clip.
                // NiTransform only supports one scale, so rendering a 5% axis
                // discrepancy would distort the body. Preserve the ORIGINAL
                // x/y/z samples in PoseMotion for HKX export, but never bind
                // these specific non-representable helpers to the live scene.
                // All other incompatible bones must still fail closed.
                const auto& boneName = clip.trackNames[index];
                const bool protectedHelper = boneName == "NPC COM [COM ]" ||
                    boneName == "AnimObjectA" || boneName == "AnimObjectB" ||
                    boneName == "Camera Control";
                if (parentIndex < 0 || protectedHelper) {
                    if (parentIndex < 0) ++preservedUnboundRoots;
                    else ++preservedUnboundNativeHelpers;
                    spdlog::warn("CINEMA_MOTION nativeScale=UNBOUND_PRESERVED bone='{}' frame={} scale=({:.6f},{:.6f},{:.6f}) parent={} kind={} originalSamplesKept=1",
                        boneName, badSample / nodes.size(), scale[0], scale[1], scale[2],
                        parentIndex, parentIndex < 0 ? "HAVOK_ROOT" : "NATIVE_HELPER");
                    continue;
                }
                incompatibleBones.push_back(clip.trackNames[index]);
                spdlog::warn("CINEMA_MOTION nativeScale=REJECTED bone='{}' frame={} scale=({:.6f},{:.6f},{:.6f}) parent={}",
                    clip.trackNames[index], badSample / nodes.size(), scale[0], scale[1], scale[2], parentIndex);
                continue;
            }
            inverses[index] = extra.Invert();
            ++bound;
        }
        if (nativeNonUniformTracks)
            spdlog::info("CINEMA_MOTION nativeScale=GRAPH_PRESERVED actor={:08X} tracks={} totalBound={} rawXYZ=UNCHANGED authority=HAVOK",
                actor.GetFormID(), nativeNonUniformTracks, bound);
        if (!incompatibleBones.empty()) {
            status = "LIVE BONE SCALE UNSUPPORTED / " + incompatibleBones.front();
            spdlog::warn("CINEMA_MOTION nativeScale=REJECTED_TOTAL bones={} rootPreserved={} bound={} (all rejected bones logged above)",
                incompatibleBones.size(), preservedUnboundRoots, bound);
            return false;
        }
        if (!bound) {
            status = "NO MATCHING LIVE BONES";
            return false;
        }
        if (preservedUnboundRoots || preservedUnboundNativeHelpers)
            spdlog::info("CINEMA_MOTION nativeScale=PARTIAL_PROJECTION rootTracks={} nativeHelperTracks={} boundBones={} originalSamplesKept=1",
                preservedUnboundRoots, preservedUnboundNativeHelpers, bound);
        if(compensate){
            // A bound descendant cannot inherit from an omitted native
            // helper. Do not publish a partially compensated hierarchy.
            for(std::size_t i=0;i<inverses.size();++i){
                if(!inverses[i])continue;
                for(auto p=binding.parents[i];p>=0;p=binding.parents[p]){
                    if(!inverses[p]){
                        status="COMPENSATED PARENT UNBOUND / "+clip.trackNames[p];
                        spdlog::warn("CINEMA_NATIVE_PROJECTION binding=REJECTED child='{}' parent='{}'",clip.trackNames[i],clip.trackNames[p]);
                        return false;
                    }
                }
            }
            spdlog::info("CINEMA_NATIVE_PROJECTION binding=PASS bound={} hierarchy=COMPENSATED",bound);
        }
        binding.inverseIntermediates = std::move(inverses);
        return true;
    }

#include "Control/PoseNativeParity.inc"

    bool ExpandPoseClipFrame(const PoseClipBinding& binding, std::span<const std::string> names,
        std::span<const StaticPoseHkx::Transform> frame,
        std::unordered_map<std::string, RE::NiTransform>& locals, std::string* status)
    {
        if (binding.nativeAnchored)
            return ProjectNativeAnchorFrame(binding,names,frame,locals,status);
        // Static/library clips retain their existing direct Ni projection.
        if(names.size()!=frame.size())return false;
        PoseScaleProjection::Plan projection;
        const bool compensate=PoseScaleProjection::Needs(frame.first(std::min(frame.size(),binding.parents.size())));
        if(compensate&&!PoseScaleProjection::Build(binding.parents,names,frame,projection)){
            if(status)*status="UNREPRESENTABLE COMPENSATED FRAME / "+(projection.failure<names.size()?names[projection.failure]:"UNKNOWN");
            return false;
        }
        for (std::size_t index = 0; index < names.size(); ++index) {
            if(const auto extra=binding.editorLocals.find(index);extra!=binding.editorLocals.end()) {
                const auto& t=frame[index];
                locals.insert_or_assign(extra->second.node,FromQuaternion(t.translation,t.rotation,t.scale[0]));
                continue;
            }
            if(index>=binding.inverseIntermediates.size())return false;
            if (const auto& inverse = binding.inverseIntermediates[index]) {
                const auto transform = compensate?PoseScaleProjection::Project(frame[index],projection.tracks[index]):frame[index];
                locals.insert_or_assign(names[index], *inverse * FromQuaternion(
                    transform.translation, transform.rotation, transform.scale[0]));
            }
        }
        return true;
    }

    bool MirrorPoseClipKey(RE::Actor& actor,const PoseClipBinding& binding,
        std::span<const std::string> names,std::size_t source,std::size_t target,
        const std::unordered_map<std::string,RE::NiTransform>& rest,
        const StaticPoseHkx::Transform& input,StaticPoseHkx::Transform& output)
    {
        auto* root=actor.Get3D();
        if(!root||binding.nativeAnchored||source>=names.size()||target>=names.size()||
           !StaticPoseHkx::ValidTransform(input))return false;
        // Native Havok transform includes any intermediate NIF ancestors;
        // convert to the same NIF-local space as the immutable race skeleton.
        auto bound=[&](std::size_t i,RE::NiTransform& inverse,std::string& name){
            name=names[i];
            inverse=FromQuaternion({0,0,0},{0,0,0,1},1.0F);
            if(auto e=binding.editorLocals.find(i);e!=binding.editorLocals.end()){
                name=e->second.node;return true;
            }
            if(i>=binding.inverseIntermediates.size()||!binding.inverseIntermediates[i])return false;
            inverse=*binding.inverseIntermediates[i];return true;
        };
        RE::NiTransform si{},ti{};std::string sn,tn;
        if(!bound(source,si,sn)||!bound(target,ti,tn))return false;
        const auto sr=rest.find(sn),tr=rest.find(tn);
        if(sr==rest.end()||tr==rest.end())return false;
        const auto world=[&](const std::string& name,RE::NiTransform& result){
            auto* node=root->GetObjectByName(RE::BSFixedString(name.c_str()));
            auto* anchor=root->GetObjectByName(RE::BSFixedString("NPC Root [Root]"));
            if(!node||!anchor)return false;
            std::vector<const RE::NiTransform*> chain;
            for(;node&&node!=anchor;node=node->parent){
                auto it=rest.find(std::string(NodeName(node)));
                if(it==rest.end())return false;
                chain.push_back(&it->second);
            }
            if(node!=anchor)return false;
            result=MirrorLocalDeltaRigMath::WorldRestBasis(
                FromQuaternion({0,0,0},{0,0,0,1},1.0F),chain);
            return std::isfinite(result.scale)&&std::abs(result.scale)>1.e-5F;
        };
        RE::NiTransform sw{},tw{};
        if(!world(sn,sw)||!world(tn,tw))return false;
        // Non-uniform/reflected native scale needs affine authority, not a
        // guessed uniform transform. Reject rather than damage the key.
        if(input.scale[0]<=0||std::abs(input.scale[1]-input.scale[0])>1.e-5F||
           std::abs(input.scale[2]-input.scale[0])>1.e-5F)return false;
        const auto local=si*FromQuaternion(input.translation,input.rotation,input.scale[0]);
        const auto delta=sr->second.Invert()*local;
        auto reflection=FromQuaternion({0,0,0},{0,0,0,1},1.0F).rotate;
        reflection.entry[0][0]=-1.0F;
        RE::NiTransform mirrored{};
        mirrored.rotate=MirrorLocalDeltaRigMath::MirrorDeltaRotation(reflection,sw.rotate,tw.rotate,delta.rotate);
        mirrored.translate=MirrorLocalDeltaRigMath::MirrorDeltaTranslation(reflection,sw.rotate,tw.rotate,
            delta.translate,sw.scale,tw.scale);
        mirrored.scale=delta.scale;
        const auto raw=ti.Invert()*tr->second*mirrored;
        output={{raw.translate.x,raw.translate.y,raw.translate.z},ToQuaternion(raw.rotate),
            {raw.scale,raw.scale,raw.scale}};
        return StaticPoseHkx::ValidTransform(output);
    }

    void CapturePoseClipFrame(RE::Actor& actor, const PoseClipBinding& binding,
        std::span<const std::string> names, std::span<StaticPoseHkx::Transform> frame,
        std::unordered_set<std::size_t>* capturedEditor)
    {
        if(capturedEditor)capturedEditor->clear();
        auto* root = actor.Get3D();
        if (!root) return;
        if(names.size()!=frame.size())return;
        PoseScaleProjection::Plan projection;
        const bool compensate=!binding.nativeAnchored&&PoseScaleProjection::Needs(frame.first(std::min(frame.size(),binding.parents.size())));
        if(compensate&&!PoseScaleProjection::Build(binding.parents,names,frame,projection))return;
        for (std::size_t index = 0; index < names.size(); ++index) {
            if(const auto extra=binding.editorLocals.find(index);extra!=binding.editorLocals.end()) {
                auto* node=root->GetObjectByName(RE::BSFixedString(extra->second.node));
                if(!node)continue;
                auto local=node->local;
                if(!extra->second.cme.empty()) {
                    if(!node->parent || node->parent->name!=extra->second.cme.c_str())continue;
                    local=extra->second.inverseRestCme*node->parent->local*local;
                }
                const Transform captured{{local.translate.x,local.translate.y,local.translate.z},
                    ToQuaternion(local.rotate),{local.scale,local.scale,local.scale}};
                if(!StaticPoseHkx::ValidTransform(captured))continue;
                frame[index]=captured;
                if(capturedEditor)capturedEditor->insert(index);
                continue;
            }
            if(index>=binding.inverseIntermediates.size() || !binding.inverseIntermediates[index]) continue;
            auto* node = root->GetObjectByName(RE::BSFixedString(names[index]));
            if (!node || node == root) continue;
            const auto parentIndex = binding.parents[index];
            auto* parent = parentIndex < 0 ? root :
                root->GetObjectByName(RE::BSFixedString(names[parentIndex]));
            if (!parent) continue;
            auto local = node->local;
            auto* ancestor = node->parent;
            while (ancestor && ancestor != parent && ancestor != root) {
                local = ancestor->local * local;
                ancestor = ancestor->parent;
            }
            if (ancestor != parent) continue;
            const Transform captured{{local.translate.x,local.translate.y,local.translate.z},
                ToQuaternion(local.rotate),{local.scale,local.scale,local.scale}};
            if(compensate){
                Transform recovered;
                if(PoseScaleProjection::Recover(frame[index],projection.tracks[index],captured,recovered)&&
                    StaticPoseHkx::ValidTransform(recovered))frame[index]=recovered;
            }else frame[index]=captured;
        }
    }
}
