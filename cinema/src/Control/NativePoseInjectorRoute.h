#pragma once
#include "Control/PoseLibrary.h"
#include "Control/InjectorRegistryXml.h"
#include "Control/StaticPoseHkx.h"
#include "../NativeClipIdentity.h"
#include <Windows.h>
#include <algorithm>
#include <limits>
#include <cstdint>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
namespace Cinema::Control::NativePoseInjectorRoute { inline namespace R6 {
    struct Route {std::string event,path;};
    struct Probe {std::optional<Route> route;bool claimed{};std::string detail;};
    inline std::string Fold(std::string s){
        for(auto& c:s)c=c=='/'?'\\':static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }
    inline bool IsEvent(std::string_view s){
        return s.size()==27&&s.starts_with("CinemaPose_")&&std::all_of(s.begin()+11,s.end(),
            [](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');});
    }
    inline std::optional<std::filesystem::path> RootOfLibrary(std::filesystem::path p){
        for(const auto* part:{L"Poses",L"Cinema",L"Plugins",L"SKSE"}){
            if(_wcsicmp(p.filename().c_str(),part)!=0)return {};
            p=p.parent_path();
        }
        return p;
    }
    inline std::vector<std::filesystem::path> Roots(const std::filesystem::path& clip={}){
        namespace fs=std::filesystem;
        std::vector<fs::path> roots;
        const auto add=[&](fs::path p){
            if(p.empty())return;
            p=p.lexically_normal();p.make_preferred();
            if(std::none_of(roots.begin(),roots.end(),[&](const auto& r){return _wcsicmp(r.c_str(),p.c_str())==0;}))
                roots.push_back(std::move(p));
        };
        // Skyrim's virtual Data is the runtime asset authority. USVFS can
        // expose different results for relative, absolute and physical paths.
        wchar_t exe[32768]{};
        const auto len=GetModuleFileNameW(nullptr,exe,32768);
        if(len&&len<32768){
            fs::path process(exe);
            if(_wcsicmp(process.filename().c_str(),L"SkyrimSE.exe")==0)
                add(process.parent_path()/L"Data");
        }
        std::error_code ec;
        auto cwd=fs::current_path(ec);
        if(!ec&&_wcsicmp(cwd.filename().c_str(),L"Data")==0)add(cwd);
        else if(!ec)add(cwd/L"Data");
        add(L"Data");
        if(!clip.empty()){
            for(auto p=clip.parent_path();!p.empty();){
                if(auto root=RootOfLibrary(p)){add(*root);break;}
                const auto parent=p.parent_path();if(parent==p)break;p=parent;
            }
        }
        if(auto r=RootOfLibrary(WritablePoseLibraryDirectory()))add(*r);
        return roots;
    }
    inline std::optional<std::vector<std::uint8_t>> Bytes(const std::filesystem::path& path,std::uintmax_t max){
        auto p=path;p.make_preferred();
        // Use a single opened file handle for size and contents. Avoid separate
        // filesystem::file_size vs ifstream lookups across USVFS redirects.
        const auto f=CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
            nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(f==INVALID_HANDLE_VALUE)return {};
        struct Close {HANDLE h;~Close(){CloseHandle(h);}} close{f};
        LARGE_INTEGER size{};
        if(!GetFileSizeEx(f,&size)||size.QuadPart<=0||
            static_cast<std::uintmax_t>(size.QuadPart)>max||
            static_cast<std::uintmax_t>(size.QuadPart)>(std::numeric_limits<DWORD>::max)())return {};
        std::vector<std::uint8_t> b(static_cast<std::size_t>(size.QuadPart));
        DWORD n{};
        if(!ReadFile(f,b.data(),static_cast<DWORD>(b.size()),&n,nullptr)||n!=b.size())return {};
        std::uint8_t extra{};
        if(!ReadFile(f,&extra,1,&n,nullptr)||n!=0)return {};
        return b;
    }
    inline std::string Id(const std::vector<std::uint8_t>& b){
        std::uint64_t key=14695981039346656037ULL;
        for(auto v:b){key^=v;key*=1099511628211ULL;}
        return std::format("CinemaPose_{:016x}",key);
    }
    inline Probe Inspect(std::string_view event,const std::vector<std::uint8_t>* source=nullptr,
        const std::filesystem::path& clip={}){
        Probe out;
        if(!IsEvent(event)){out.detail="INVALID_EVENT_ID";return out;}
        const std::string id(event);
        const std::filesystem::path registryRel(L"SKSE\\Plugins\\AnimationInjector\\CinemaPoseExports\\CinemaPoseExports.xml");
        const std::filesystem::path nativeRel=std::filesystem::path(L"meshes\\actors\\character\\animations\\CinemaPoseExports")/(id+".hkx");
        std::string details;
        bool earlierRegistryWithoutId=false;
        bool earlierClaimInvalid=false;
        for(const auto& data:Roots(clip)){
            const auto reg=data/registryRel;
            const auto installed=data/nativeRel;
            auto config=Bytes(reg,4*1024*1024);
            const std::string xml=config?std::string(config->begin(),config->end()):std::string{};
            const auto registry=InjectorRegistryXml::Inspect(xml,id);
            const bool claimed=registry.claimed;
            auto native=Bytes(installed,StaticPoseHkx::kMaxClipBytes);
            const bool matching=native&&NativeClipIdentity::Holds(*native,NativeClipIdentity::Parse(id))&&(!source||Id(*source)==id);
            const bool valid=registry.valid&&matching;
            const auto state=valid?"VERIFIED":!config?"REGISTRY_UNREADABLE":!registry.parsed?"REGISTRY_XML_INVALID":!claimed?"NOT_REGISTERED":
                !native?"NATIVE_UNREADABLE":!matching?"NATIVE_MISMATCH":"REGISTRY_ACTION_INVALID";
            if(!details.empty())details+="; ";
            details+=data.string()+"="+state;
            out.claimed=out.claimed||claimed||matching;
            if(valid){
                // Do not let an older physical copy override a readable
                // virtual registry which explicitly excludes or corrupts this ID.
                if(earlierRegistryWithoutId||earlierClaimInvalid){
                    out.detail="VIRTUAL_REGISTRY_CONFLICT / "+details;return out;
                }
                out.route=Route{id,"animations\\CinemaPoseExports\\"+id+".hkx"};
                out.detail="VERIFIED / "+details;return out;
            }
            if(config&&(!registry.parsed||!claimed))earlierRegistryWithoutId=true;
            if(claimed&&!valid)earlierClaimInvalid=true;
        }
        out.detail=details.empty()?"NO_DATA_ROOT":details;
        return out;
    }
    inline std::optional<Route> Registered(std::string_view event,const std::vector<std::uint8_t>* source=nullptr){
        return Inspect(event,source).route;
    }
    inline Probe InspectLibrary(const PoseLibraryEntry& e){
        if(e.legacy||e.clip.empty())return {{},false,"NOT_NAMED_HKX"};
        auto bytes=Bytes(e.clip,StaticPoseHkx::kMaxClipBytes);
        if(!bytes)return {{},true,"LIBRARY_HKX_UNREADABLE / "+e.clip.string()};
        auto probe=Inspect(Id(*bytes),&*bytes,e.clip);
        probe.detail="clip="+e.clip.string()+" id="+Id(*bytes)+" / "+probe.detail;
        return probe;
    }
    inline std::optional<Route> Library(const PoseLibraryEntry& e){
        return InspectLibrary(e).route;
    }
    inline std::optional<Route> Path(std::string_view path){
        const auto f=Fold(std::string(path));constexpr std::string_view prefix="animations\\cinemaposeexports\\cinemapose_";
        if(!f.starts_with(prefix)||f.size()!=prefix.size()+20||!f.ends_with(".hkx"))return {};
        return Registered("CinemaPose_"+f.substr(prefix.size(),16));
    }
}}
