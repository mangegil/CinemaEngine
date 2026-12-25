#pragma once
#include "Control/SpecialistExport.h"
#include "Control/GroupProjectFile.h"
#include "NativeClipIdentity.h"
#include <map>
#include <set>
#include <format>
namespace Cinema::Control::RegistryDependency {
namespace P=PoseProjectFile;
namespace G=GroupProjectFile;
namespace S=SpecialistExport;
namespace F=std::filesystem;
using Bytes=std::vector<std::uint8_t>;
struct Item { F::path file; std::uintmax_t size{}; };
struct Plan {std::map<std::string,Item> clips; std::vector<std::string> skipped; std::size_t dependencyCount{},groupCount{};};
inline std::string Id(std::span<const std::uint8_t> bytes){return std::format("CinemaPose_{:016x}",P::Hash(bytes));}
inline std::string ManagedId(std::string path){
 for(auto& c:path)c=c=='/'?'\\':static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
 constexpr std::string_view prefix="animations\\cinemaposeexports\\cinemapose_";
 if(!path.starts_with(prefix))return {};
 if(path.size()!=prefix.size()+20||!path.ends_with(".hkx"))return "INVALID";
 auto id=path.substr(prefix.size(),16);
 if(!std::all_of(id.begin(),id.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');}))return "INVALID";
 return "CinemaPose_"+id;
}
inline bool Read(const F::path& file,Bytes& bytes){
 std::error_code ec;auto n=F::file_size(file,ec);
 if(ec||!n||n>StaticPoseHkx::kMaxClipBytes)return false;
 std::ifstream f(file,std::ios::binary);
 Bytes b(static_cast<std::size_t>(n));if(!f.read(reinterpret_cast<char*>(b.data()),static_cast<std::streamsize>(n)))return false;
 char extra;if(f.get(extra)||!f.eof())return false;bytes=std::move(b);return true;
}
// The bytes of the clip with this name, also when another mod wrote the file again.
inline bool ReadClip(const F::path& file,const std::string& id,Bytes& bytes){return Read(file,bytes)&&NativeClipIdentity::Restore(bytes,id);}
inline bool Compatible(const P::Project& p,const StaticPoseHkx::Clip& clip){
 // Native engine may roundtrip floats differently from disk decoding;
 // this is registration metadata, not runtime SameSource admission.
 // F3l R10: the editor can change the length of a project (the frame rate stays). It still depends on its whole clip, whose
 // bytes the content id proves. Refusing it here failed the registration of every other export as well.
 const auto step=[](std::size_t frames,float duration){return frames>1?duration/static_cast<float>(frames-1):0.0F;};
 const float a=step(clip.FrameCount(),clip.duration),b=step(p.source.FrameCount(),p.source.duration);
 const bool length=(clip.FrameCount()==p.source.FrameCount()&&clip.duration==p.source.duration)||
  (a>0.0F&&b>0.0F&&(a>b?a-b:b-a)<=1.0e-5F);
 return clip.skeleton==p.source.skeleton&&clip.trackCount==p.nativeCount&&length&&
 clip.trackNames.size()==p.nativeCount&&std::equal(clip.trackNames.begin(),clip.trackNames.end(),p.source.trackNames.begin());
}
inline bool Build(const std::vector<PoseLibraryEntry>& entries,const F::path& nativeDir,Plan& output,std::string& error,std::string_view previousXml={}){
 Plan plan; error.clear();
 // 1. Register independently playable library HKX only. Complete rigid pair
 // is Cinema-dependent; its baked HKX must not be admitted as standalone.
 for(const auto& e:entries){
  if(e.legacy||e.clip.empty())continue;
  auto state=S::Inspect(e);
  if(state==S::PairState::Invalid){plan.skipped.push_back(e.name.Label()+" / INVALID_PAIR");continue;}
  if(state==S::PairState::Complete){
   P::Project p;if(!P::Read(e.preset,p)){error="PAIR PROJECT CHANGED / "+e.name.Label();return false;}
   if(RigidPhysicsReplay::Claimed(p)){plan.skipped.push_back(e.name.Label()+" / RIGID_COMPANION_ONLY");continue;}
  }
  Bytes b;std::error_code ec;auto size=F::file_size(e.clip,ec);
  if(ec){error="NATIVE REGISTRY COULD NOT READ "+e.name.Label();return false;}
  if(!size||size>StaticPoseHkx::kMaxClipBytes)continue;
  if(!Read(e.clip,b)){error="NATIVE REGISTRY COULD NOT OPEN "+e.name.Label();return false;}
  StaticPoseHkx::Clip clip;if(!StaticPoseHkx::DecodeClip(b,clip)||clip.skeleton!="NPC Root [Root]")continue;
  auto id=Id(b);auto [it,added]=plan.clips.try_emplace(id,Item{e.clip,b.size()});
  if(!added){Bytes previous;if(!Read(it->second.file,previous)||previous!=b){error="CONTENT ID COLLISION / "+id;return false;}}
 }
 // 2. Every readable native authoring project contributes its original
 // graph dependency, even if a sibling HKX is absent or invalid. Group
 // members are included. Never derive an ID from an unvalidated path.
 const auto dependency=[&](const P::Project& p,const std::string& label){
  auto id=ManagedId(p.nativePath);if(id.empty())return true;
  if(id=="INVALID"){error="INVALID NATIVE DEPENDENCY / "+label;return false;}
  auto found=plan.clips.find(id);
  const auto path=found==plan.clips.end()?nativeDir/(id+".hkx"):found->second.file;
  std::error_code missingEc;
  const bool exists=F::exists(path,missingEc);
  if(!exists&&!missingEc&&found==plan.clips.end()&&previousXml.find(id)==std::string_view::npos){
   // Already-orphaned recovery data is preserved; no playable ID is lost.
   plan.skipped.push_back(label+" / ORPHAN_UNREGISTERED / "+id);return true;
  }
  Bytes b;StaticPoseHkx::Clip clip;
  if(!ReadClip(path,id,b)||!StaticPoseHkx::DecodeClip(b,clip)||!Compatible(p,clip)){
   error="UNRESOLVED NATIVE DEPENDENCY / "+label+" / "+id;return false;
  }
  if(found==plan.clips.end())plan.clips.emplace(id,Item{path,b.size()});
  ++plan.dependencyCount;return true;
 };
 for(const auto& e:entries){
  if(e.legacy||e.preset.empty())continue;
  if(G::IsGroup(e.preset)){
   G::Project p;if(!G::Read(e.preset,p)){error="UNREADABLE GROUP PROJECT / "+e.name.Label();return false;}
   ++plan.groupCount;
   for(const auto& member:p.roles)if(!dependency(member.pose,e.name.Label()+" role="+std::to_string(member.actor)))return false;
  }else if(P::IsProject(e.preset)){
   P::Project p;if(!P::Read(e.preset,p)){error="UNREADABLE POSE PROJECT / "+e.name.Label();return false;}
   if(!dependency(p,e.name.Label()))return false;
  }
 }
 // Verify all existing immutable installed assets, BEFORE any new write.
 for(const auto& [id,item]:plan.clips){
  Bytes wanted;if(!ReadClip(item.file,id,wanted)||wanted.size()!=item.size){error="SOURCE CHANGED / "+id;return false;}
  auto installed=nativeDir/(id+".hkx");std::error_code ec;
  if(F::exists(installed,ec)){Bytes actual;if(!ReadClip(installed,id,actual)||actual!=wanted){error="NATIVE CLIP CONFLICT / "+id;return false;}}
  else if(ec){error="NATIVE CLIP ACCESS FAILED / "+id;return false;}
 }
 output=std::move(plan);return true;
}
inline std::string Xml(const Plan& plan){
 std::string xml="<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<AnimationSet version=\"6\" id=\"CinemaPoseExports\">\n";
 for(const auto& [id,item]:plan.clips){
  xml+=std::format("  <Start event=\"{0}\" actor=\"both\" to=\"{0}\"/>\n"
  "  <Action id=\"{0}\" clip=\"Animations\\CinemaPoseExports\\{0}.hkx\" enter=\"0.1\" loop=\"true\" maxHold=\"600\">\n"
  "    <Transition end=\"true\" event=\"CinemaPoseStop\"/>\n"
  "    <Exit blend=\"0.1\"/>\n"
  "  </Action>\n",id);
 }
 return xml+"</AnimationSet>\n";
}
}
