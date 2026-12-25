#pragma once
// F4: which file plays and which animation the game asked for. Open Animation Replacer plays another file in the place of an animation, and
// the clip keeps the name of the one it was asked for. Uses nothing of the game (offline_preset.cpp).
#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace Cinema::Control::PlayedClip
{
    // The file as the graph names it, from actors\character and in lower case: "animations\female\mt_idle.hkx". Empty for everything that
    // is not an animation with its folder: the name of a pose, a skeleton, a file alone.
    inline std::string File(std::string_view source){
        std::string path(source);
        for(auto& c:path)c=c=='/'?'\\':static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        // Open Animation Replacer names a variant "...\_variants_mt_idle / one.hkx"; it is a file in that folder.
        if(const auto at=path.find(" \\ ");at!=std::string::npos){
            const auto folder=path.find_last_of('\\',at?at-1U:0U);
            if(folder==std::string::npos||path.compare(folder+1U,10U,"_variants_")!=0)return {};
            path.replace(at,3U,"\\");
        }
        for(const std::string_view front:{"data\\","meshes\\","actors\\character\\"})if(path.starts_with(front))path.erase(0,front.size());
        return path.starts_with("animations\\")&&path.ends_with(".hkx")&&path.find(':')==std::string::npos&&path.find(" \\ ")==std::string::npos?
            path:std::string{};
    }
    inline std::mutex mutex;
    inline std::map<std::string,std::string> asked; // the file that plays -> the animation it plays for
    inline void Note(std::string_view played,std::string name){
        auto file=File(played);
        if(file.empty()||name.empty()||file==name)return;
        const std::scoped_lock lock(mutex);
        if(asked.size()>=1024U)asked.clear();
        asked[std::move(file)]=std::move(name);
    }
    // Empty when nothing plays in the place of another animation here.
    inline std::string Asked(std::string_view played){
        const auto file=File(played);
        const std::scoped_lock lock(mutex);
        const auto it=asked.find(file);
        return it==asked.end()?std::string{}:it->second;
    }
    inline std::size_t Depth(std::string_view path){return static_cast<std::size_t>(std::count(path.begin(),path.end(),'\\'));}
    // The animation that a file of a replacer stands for. Below the folder of the replacer it has the path of that animation. The name in the
    // clip is not enough: the graph calls the idle of a woman male\mt_idle.hkx, and her replacers are in female.
    inline std::string Original(std::string_view played){
        auto file=File(played);
        const bool oar=file.starts_with("animations\\openanimationreplacer\\");
        if(!oar&&!file.starts_with("animations\\dynamicanimationreplacer\\"))return {};
        // "_variants_mt_idle\one.hkx" is one of the files for mt_idle.hkx.
        auto cut=file.find_last_of('\\');
        const auto folder=file.find_last_of('\\',cut-1U)+1U;
        if(file.compare(folder,10U,"_variants_")==0)file=file.substr(0,folder)+file.substr(folder+10U,cut-folder-10U)+".hkx";
        const auto name=Asked(played);
        // animations, the replacer, its mod and its condition set stand before it; the name in the clip knows better how deep it is.
        const auto depth=Depth(file);
        const auto keep=name.empty()?(depth>3U?depth-3U:0U):std::min(Depth(name),depth);
        if(!keep)return name;
        auto at=file.size();
        for(std::size_t i=0;i<keep;++i)at=file.find_last_of('\\',at-1U);
        const auto tail=file.substr(at+1U);
        const auto leaf=[](const std::string& path){return path.substr(path.find_last_of('\\')+1U);};
        return !name.empty()&&leaf(tail)!=leaf(name)?name:"animations\\"+tail;
    }
}
