#pragma once
// F4: export presets. The editor makes the animation; this file knows where a framework looks for it: the names of the files, their
// folders and the small text files beside them. It uses nothing of the game, so all of it is tested outside (offline_preset.cpp).
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "BehaviorPatch.h"

namespace Cinema::Control::ExportPresets
{
    namespace fs=std::filesystem;
    using Bytes=std::vector<std::uint8_t>;

    // Text: everything about it stands in a small text, one of those below or a file of the user.
    enum class Kind : unsigned {Plain,Replace,Oar,OStim,Text};

    struct Event {
        float seconds{};
        std::string text;
    };
    // One actor of the scene or the group that is open.
    struct Role {
        std::uint32_t actor{};
        unsigned index{};      // A1 is 0
        std::string origin;    // the animation the edit came from, as the graph names it; empty for a New Pose
        std::string asked;     // the animation that one plays for, when a replacer put it there
        bool known{true};      // false: nobody opened this actor yet, so its animation is not known
        bool female{},feetOnGround{};
        Bytes hkx;             // the finished file; the writer fills it
    };
    struct Sources {
        std::vector<Role> roles;
        std::size_t active{};
        bool everyone{};       // a plain export writes all of them, not only the active one
        bool scene{};          // OStim put the actors in this order itself
        bool jumps{};          // the last frame is not like the first
        bool human{true};
        float duration{},travel{}; // of the active actor; travel: how far NPC Root moves over the ground
        int weapon{-1};        // what its right hand holds, as Open Animation Replacer counts; -1: nothing
        std::vector<Event> events;
        std::uint64_t session{}; // of this edit
    };
    struct TextPreset;
    struct Choice {
        Kind kind{Kind::Plain};
        std::string pack,name;
        bool overwrite{};
        std::string label{"HKX"};
        std::shared_ptr<const TextPreset> text;
        std::size_t slot{};
        int weapon{-1};        // -1: every weapon
        std::vector<std::string> before; // the events a preset wrote for the slot this animation had, when that is known
        bool alone{};          // one actor out of a scene: its animation has to start where the actor stands, not at its place in the scene
    };
    // path is relative to Data. keep: a settings file that somebody may have changed since; it stays as it is.
    struct File {
        fs::path path;
        Bytes bytes;
        bool keep{};
    };
    struct Plan {
        std::vector<File> files;
        std::string error,said,note;
        std::string news;      // the patch in Nemesis_Engine that this export changes, so Pandora has something to read
    };
    using ReadText=std::function<std::optional<std::string>(const fs::path&)>;
    using Exists=std::function<bool(const fs::path&)>;

    inline std::string Fold(std::string text){
        for(auto& c:text)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    }
    // Pandora, Nemesis and FNIS split their lists at spaces, and event names are plain ASCII.
    inline std::string Token(std::string_view text){
        std::string out;
        for(const char raw:text){
            const auto c=static_cast<unsigned char>(raw);
            if(c<0x80U&&(std::isalnum(c)||c=='_'||c=='-'))out+=raw;
            else if(!out.empty()&&out.back()!='_')out+='_';
        }
        while(!out.empty()&&out.back()=='_')out.pop_back();
        return out;
    }
    inline std::string Escaped(std::string_view text){
        std::string out;
        for(const char raw:text){
            const auto c=static_cast<unsigned char>(raw);
            if(c=='"'||c=='\\'){out+='\\';out+=raw;}
            else if(c>=0x20U)out+=raw;
        }
        return out;
    }
    inline std::string Quoted(std::string_view text){return '"'+Escaped(text)+'"';}
    inline Bytes ToBytes(std::string_view text){return Bytes(text.begin(),text.end());}
    inline std::string Tag(const Role& role){return "A"+std::to_string(role.index+1U);}
    inline std::string Trim(std::string_view text){
        while(!text.empty()&&std::isspace(static_cast<unsigned char>(text.front())))text.remove_prefix(1);
        while(!text.empty()&&std::isspace(static_cast<unsigned char>(text.back())))text.remove_suffix(1);
        return std::string(text);
    }
    inline std::string Swap(std::string text,std::string_view from,std::string_view to){
        for(std::size_t at=0;(at=text.find(from,at))!=std::string::npos;at+=to.size())text.replace(at,from.size(),to);
        return text;
    }

    // "Animations\Pack\..\X.hkx" is named from actors\character; the result is relative to Data.
    inline std::optional<fs::path> OriginPath(std::string_view origin){
        std::string text(origin);
        std::replace(text.begin(),text.end(),'\\','/');
        if(text.size()<5U||text.front()=='/'||text.find(':')!=std::string::npos||Fold(text.substr(text.size()-4U))!=".hkx")return {};
        const auto inside=(fs::path("actors")/"character"/text).lexically_normal();
        if(inside.empty()||*inside.begin()==".."||*inside.begin()==".")return {};
        return fs::path("meshes")/inside;
    }
    // A hash name of the Library's own registration is no animation of the game.
    inline bool OwnRegistration(std::string_view origin){return Fold(std::string(origin)).find("cinemaposeexports")!=std::string::npos;}
    // The same animation as a replacer names it: below animations, or nothing when it belongs to a replacer already.
    inline std::optional<fs::path> ReplacedPath(std::string_view origin){
        const auto path=OriginPath(origin);
        if(!path)return {};
        std::vector<std::string> part;
        for(const auto& p:*path)part.push_back(p.generic_string());
        if(part.size()<5U||Fold(part[3])!="animations")return {};
        const auto first=Fold(part[4]);
        if(first=="openanimationreplacer"||first=="dynamicanimationreplacer")return {};
        fs::path out;
        for(std::size_t i=4;i<part.size();++i)out/=part[i];
        return out;
    }

    // The folder new files go to: the one that holds SKSE\Plugins\Cinema\Poses. In MO2 that is overwrite, otherwise Data itself.
    inline std::optional<fs::path> RootOf(fs::path poses){
        poses=poses.lexically_normal();
        if(poses.filename().empty())poses=poses.parent_path();
        for(const char* name:{"poses","cinema","plugins","skse"}){
            if(Fold(poses.filename().generic_string())!=name)return {};
            poses=poses.parent_path();
        }
        return poses.empty()?std::nullopt:std::optional(poses);
    }
    inline bool IsData(const std::optional<fs::path>& root){return root&&Fold(root->filename().generic_string())=="data";}
    inline bool Inside(const fs::path& path){
        return !path.empty()&&!path.is_absolute()&&!path.has_root_name()&&!path.has_root_directory()&&
            std::none_of(path.begin(),path.end(),[](const fs::path& part){return part=="..";});
    }

    inline fs::path AnimationFolder(const Choice& choice){return fs::path("meshes")/"actors"/"character"/"animations"/Token(choice.pack);}
    inline fs::path ReplacerFolder(const Choice& choice){
        return fs::path("meshes")/"actors"/"character"/"animations"/"OpenAnimationReplacer"/Token(choice.pack);
    }
    inline fs::path SceneFolder(){return fs::path("SKSE")/"Plugins"/"OStim"/"scenes";}
    inline fs::path ScenePath(const Choice& choice){return SceneFolder()/Token(choice.pack)/(Token(choice.name)+".json");}
    inline std::string RoleEvent(const Choice& choice,std::size_t index){return Token(choice.name)+"_"+std::to_string(index);}
    inline std::string Seconds(float value){
        char text[32]{};
        std::snprintf(text,sizeof(text),"%.3f",static_cast<double>(value));
        std::string out(text);
        std::replace(out.begin(),out.end(),',','.');
        while(out.ends_with("0")&&!out.ends_with(".0"))out.pop_back();
        return out;
    }

    // What the right hand can hold, as Open Animation Replacer numbers it.
    struct Weapon {int type;const char* label;const char* many;};
    inline constexpr std::array<Weapon,9> kWeapons{{{-1,"Every weapon","every weapon"},{0,"Unarmed","bare hands"},{1,"Sword","swords"},{2,"Dagger","daggers"},
        {3,"War axe","war axes"},{4,"Mace","maces"},{5,"Greatsword","greatswords"},{6,"Battleaxe","battleaxes"},{10,"Warhammer","warhammers"}}};
    inline const Weapon& WeaponOf(int type){
        for(const auto& row:kWeapons)if(row.type==type)return row;
        return kWeapons.front();
    }
    inline std::string WeaponCondition(int type){
        if(type<0)return {};
        return "\r\n        {\r\n            \"condition\": \"IsEquippedType\",\r\n            \"requiredVersion\": \"1.0.0.0\",\r\n            \"Type\": {\r\n"
            "                \"value\": "+std::to_string(type)+".0\r\n            },\r\n            \"Left hand\": false\r\n        }\r\n    ";
    }

    // A preset that stands in a text. The format is described in Preset_File.md (Indonesian); the presets below are written in it as well.
    struct TextPreset {
        struct Slot {std::string label,value,group;unsigned number{};};
        struct Usual {std::string group;float part{};std::string text;}; // an event the framework expects, and where it usually is
        struct Extra {std::string path,text;};
        std::string name,hkx,list,line,clip,after;
        bool everyone{},motion{},weapon{};
        std::vector<Slot> slots;
        std::vector<Usual> events;
        std::vector<Extra> files;
    };
    // The next one of the same group follows on it: Attack 1 leads to Attack 2, the last one back to 1.
    inline unsigned NextNumber(const TextPreset& preset,std::size_t slot){
        if(slot>=preset.slots.size())return 1;
        const auto& own=preset.slots[slot];
        for(const auto& row:preset.slots)if(own.number&&row.group==own.group&&row.number==own.number+1U)return row.number;
        return 1;
    }
    // Nothing when the text can be used, otherwise what is wrong with it.
    inline std::string ParsePreset(const std::string& text,TextPreset& out){
        out={};
        std::size_t at=0;unsigned number=0;
        TextPreset::Extra* open=nullptr;
        const auto wrong=[&](const std::string& what){return "line "+std::to_string(number)+": "+what;};
        while(at<text.size()){
            auto end=text.find('\n',at);
            if(end==std::string::npos)end=text.size();
            std::string raw=text.substr(at,end-at);
            at=end+1U;++number;
            if(!raw.empty()&&raw.back()=='\r')raw.pop_back();
            const auto row=Trim(raw);
            if(row.starts_with("[file ")&&row.ends_with("]")){
                out.files.push_back({Trim(row.substr(6,row.size()-7U)),{}});
                if(!Inside(Swap(out.files.back().path,"\\","/")))return wrong("this path is not inside Data");
                open=&out.files.back();continue;
            }
            if(open){open->text+=raw+"\r\n";continue;}
            if(row.empty()||row.front()==';')continue;
            const auto cut=row.find('=');
            if(cut==std::string::npos)return wrong("no = in it");
            auto key=Fold(Trim(row.substr(0,cut)));
            const auto value=Trim(row.substr(cut+1U));
            const auto yes=[&]{return Fold(value)=="yes";};
            if(key=="name")out.name=value;
            else if(key=="hkx")out.hkx=value;
            else if(key=="list")out.list=value;
            else if(key=="line")out.line=value;
            else if(key=="clip")out.clip=value;
            else if(key=="after")out.after=value;
            else if(key=="actors")out.everyone=Fold(value)=="all";
            else if(key=="motion")out.motion=yes();
            else if(key=="weapon")out.weapon=yes();
            else if(key=="slot"){
                // label | what {slot} becomes | group.  {1-10} in the label makes ten of them, and {#} is the number.
                std::array<std::string,3> part;std::size_t from=0;
                for(auto& p:part){
                    if(from>value.size())break;
                    const auto to=std::min(value.find('|',from),value.size());
                    p=Trim(value.substr(from,to-from));from=to+1U;
                }
                if(part[0].empty())return wrong("a slot needs a name");
                unsigned first=0,last=0;
                const auto range=part[0].find('{');
                if(range!=std::string::npos){
                    const auto close=part[0].find('}',range);
                    if(close==std::string::npos||std::sscanf(part[0].c_str()+range,"{%u-%u}",&first,&last)!=2||!first||last<first||last>64U)
                        return wrong("a range looks like {1-10}");
                    part[0].replace(range,close-range+1U,"{#}");
                }
                for(unsigned n=first;n<=last;++n)
                    out.slots.push_back({Swap(part[0],"{#}",std::to_string(n)),Swap(part[1],"{#}",std::to_string(n)),Fold(part[2]),n});
            }else if(key=="event"||key.starts_with("event ")){
                float part=0.0F;int used=0;
                if(std::sscanf(value.c_str(),"%f%%%n",&part,&used)!=1||!used||part<0.0F||part>100.0F||Trim(value.substr(static_cast<std::size_t>(used))).empty())
                    return wrong("an event looks like 30% HitFrame");
                out.events.push_back({key=="event"?std::string{}:Trim(key.substr(6)),part/100.0F,Trim(value.substr(static_cast<std::size_t>(used)))});
            }else return wrong("\""+key+"\" is not known");
        }
        if(out.name.empty())return "no name";
        if(!Fold(out.hkx).ends_with(".hkx"))return "hkx has to be the name of an .hkx file";
        if(!Inside(Swap(out.hkx,"\\","/")))return "hkx is not inside Data";
        if(!out.list.empty()&&(!Inside(Swap(out.list,"\\","/"))||out.line.empty()))return "list needs a path inside Data and a line";
        if(out.slots.empty())out.slots.push_back({});
        if(!out.clip.empty()){
            if(!Fold(Swap(out.hkx,"\\","/")).starts_with("meshes/actors/character/animations/"))return "clip needs an hkx in meshes\\actors\\character\\animations";
            for(const auto& slot:out.slots)
                if(const auto clip=Trim(Swap(out.clip,"{slot}",slot.value));!BehaviorPatch::PlayOf(clip.substr(0,clip.find(' ')))||clip.find(' ')==std::string::npos)
                    return "clip looks like loop {name}{role}, once {name}{role} or scene {name}_{i}";
        }
        return {};
    }

    // Everything the words in braces can stand for.
    struct Words {
        const Choice& choice;
        const std::vector<Role>& roles;
        float duration{};
        bool escape{};         // inside a JSON text
    };
    inline std::string Expand(std::string text,const Words& words,std::size_t role){
        // {each} ... {/each} is repeated for every actor; {,} is a comma, but not after the last one.
        for(std::size_t at=0;(at=text.find("{each}",at))!=std::string::npos;){
            const auto end=text.find("{/each}",at);
            if(end==std::string::npos)break;
            const auto body=text.substr(at+6U,end-at-6U);
            std::string all;
            for(std::size_t i=0;i<words.roles.size();++i)all+=Expand(Swap(body,"{,}",i+1U<words.roles.size()?",":""),words,i);
            text.replace(at,end+7U-at,all);at+=all.size();
        }
        const auto& choice=words.choice;
        const auto& preset=*choice.text;
        const auto slot=std::min(choice.slot,preset.slots.size()-1U);
        const auto raw=[&](const std::string& value){return words.escape?Escaped(value):value;};
        const std::pair<std::string_view,std::string> row[]{
            {"{slot}",preset.slots[slot].value},
            {"{pack}",Token(choice.pack)},{"{name}",Token(choice.name)},{"{packtitle}",raw(choice.pack)},{"{title}",raw(choice.name)},
            {"{role}",words.roles.size()>1U?"_a"+std::to_string(role+1U):std::string{}},
            {"{n}",std::to_string(role+1U)},{"{i}",std::to_string(role)},{"{count}",std::to_string(words.roles.size())},
            {"{sex}",role<words.roles.size()&&words.roles[role].female?"female":"male"},
            {"{Sex}",role<words.roles.size()&&words.roles[role].female?"Female":"Male"},
            {"{#}",std::to_string(preset.slots[slot].number)},{"{next}",std::to_string(NextNumber(preset,slot))},
            {"{seconds}",Seconds(words.duration)},{"{weapon}",WeaponCondition(choice.weapon)}};
        for(const auto& [word,value]:row)text=Swap(std::move(text),word,value);
        return text;
    }
    inline fs::path ExpandPath(const std::string& text,const Words& words,std::size_t role){
        return fs::path(Swap(Expand(text,words,role),"\\","/")).lexically_normal();
    }

    // What an event is, without its number: PIE.@SGVI|MCO_nextattack|2 and |3 say the same thing.
    inline std::string EventKey(const std::string& text){
        auto key=Fold(Trim(text));
        if(key.starts_with("pie.")){
            const auto cut=key.find_last_of('|');
            if(cut!=std::string::npos&&cut>key.find('|'))key.resize(cut);
        }
        return key;
    }
    // The events a framework expects and this animation does not have, on whole frames. They keep the order of the preset: one that
    // stands between two that are there already goes between them, and one before or behind them moves along with the nearest.
    inline std::vector<Event> MissingEvents(const TextPreset& preset,std::size_t slot,const std::vector<Event>& have,float duration,std::size_t frames){
        std::vector<Event> out;
        if(slot>=preset.slots.size()||duration<=0.0F||frames<2U)return out;
        const auto& group=preset.slots[slot].group;
        Choice choice;choice.text=std::make_shared<const TextPreset>(preset);choice.slot=slot;
        const std::vector<Role> none;
        struct Row {float usual{};std::string text;std::optional<float> found;};
        std::vector<Row> rows;
        for(const auto& usual:preset.events){
            if(!usual.group.empty()&&usual.group!=group)continue;
            Row row{usual.part,Expand(usual.text,{choice,none,duration,false},0),{}};
            const auto it=std::find_if(have.begin(),have.end(),[&](const Event& event){return EventKey(event.text)==EventKey(row.text);});
            if(it!=have.end())row.found=std::clamp(it->seconds/duration,0.0F,1.0F);
            rows.push_back(std::move(row));
        }
        for(std::size_t i=0;i<rows.size();++i){
            if(rows[i].found)continue;
            const Row *before=nullptr,*behind=nullptr;
            for(std::size_t k=0;k<i;++k)if(rows[k].found&&rows[k].usual>0.0F)before=&rows[k];
            for(std::size_t k=rows.size();k-->i+1U;)if(rows[k].found&&rows[k].usual>0.0F)behind=&rows[k];
            auto part=rows[i].usual;
            if(part>0.0F){
                if(before&&behind)part=behind->usual>before->usual?*before->found+std::max(0.0F,*behind->found-*before->found)*
                    (part-before->usual)/(behind->usual-before->usual):*before->found;
                else if(before)part+=std::max(0.0F,*before->found-before->usual);
                else if(behind)part+=*behind->found-behind->usual;
            }
            const auto frame=std::lround(std::clamp(part,0.0F,1.0F)*static_cast<float>(frames-1U));
            out.push_back({duration*static_cast<float>(frame)/static_cast<float>(frames-1U),rows[i].text});
        }
        return out;
    }

    // The events a preset writes for a slot, as they stand in the file.
    inline std::vector<std::string> SlotEvents(const std::shared_ptr<const TextPreset>& preset,std::size_t slot){
        std::vector<std::string> out;
        if(!preset||slot>=preset->slots.size())return out;
        Choice choice;choice.text=preset;choice.slot=slot;
        const std::vector<Role> none;
        for(const auto& usual:preset->events)
            if(usual.group.empty()||usual.group==preset->slots[slot].group)out.push_back(Expand(usual.text,{choice,none,0.0F,false},0));
        return out;
    }
    // An event that names the next attack follows the slot: Attack 1 leads to 2, and the same animation as Attack 2 has to lead to 3. It is
    // changed only while it still says what a preset wrote for the slot this animation had before; a number of somebody stays.
    struct Renamed {std::string from,to;};
    inline std::vector<Renamed> FollowSlot(const Choice& choice,const std::vector<Event>& have){
        std::vector<Renamed> out;
        const auto now=SlotEvents(choice.text,choice.slot);
        for(const auto& from:choice.before)for(const auto& to:now){
            if(EventKey(from)!=EventKey(to)||Fold(from)==Fold(to))continue;
            if(std::any_of(have.begin(),have.end(),[&](const Event& event){return Fold(Trim(event.text))==Fold(from);}))out.push_back({from,to});
        }
        return out;
    }

    // The actors a preset takes. An OStim scene needs all of them, and OStim puts men first; the others follow the plain export, and one
    // that is about a single actor takes the one in the editor.
    inline std::vector<Role> Taken(const Choice& choice,const Sources& from){
        const bool one=choice.kind==Kind::Text&&choice.text&&!choice.text->everyone;
        if(one||(choice.kind!=Kind::OStim&&!from.everyone))
            return from.active<from.roles.size()?std::vector<Role>{from.roles[from.active]}:std::vector<Role>{};
        auto roles=from.roles;
        if(choice.kind==Kind::OStim&&!from.scene)
            std::stable_sort(roles.begin(),roles.end(),[](const Role& a,const Role& b){return !a.female&&b.female;});
        return roles;
    }
    // The animations an export would write, relative to Data and in the order of the roles. Empty when this preset cannot take these
    // actors; why says it.
    inline std::vector<fs::path> Targets(const Choice& choice,const std::vector<Role>& roles,std::string& why){
        std::vector<fs::path> out;
        why.clear();
        const auto refuse=[&](std::string text){why=std::move(text);out.clear();return out;};
        if(roles.empty())return refuse("Open an actor in the editor first.");
        const bool named=choice.kind==Kind::Oar||choice.kind==Kind::OStim||choice.kind==Kind::Text;
        if(named&&!choice.pack.empty()&&Token(choice.pack).empty())return refuse("The folder needs a name with plain letters for this preset.");
        for(const auto& role:roles)
            if(!role.known)return refuse("The animation of "+Tag(role)+" is not known yet. Cancel, click the card of "+Tag(role)+" once, then export again.");
        const auto who=[&](const Role& role){return roles.size()>1U?Tag(role)+" has":std::string("This pose has");};
        const auto replace=[&](const Role& role,const std::optional<fs::path>& path){
            if(!path)return false;
            const auto name=Fold(path->generic_string());
            for(const auto& other:out)if(Fold(other.generic_string())==name){
                why="Two actors play "+role.origin.substr(role.origin.find_last_of("\\/")+1U)+". Use OStim or HKX.";return false;
            }
            out.push_back(*path);
            return true;
        };
        switch(choice.kind){
        case Kind::Replace:
            for(const auto& role:roles){
                if(role.origin.empty())return refuse(who(role)+" no animation of the game to replace. Use OStim or HKX.");
                if(OwnRegistration(role.origin))return refuse("This animation came from the Library. Right-click it there, then Replace Original.");
                if(!replace(role,OriginPath(role.origin)))return refuse(why.empty()?"The file of this animation is not known. Use OStim or HKX.":why);
            }
            return out;
        case Kind::Oar:
            if(Token(choice.name).empty())return refuse("Enter a name for the replacer.");
            for(const auto& role:roles){
                if(role.origin.empty())return refuse(who(role)+" no animation of the game to replace. Use OStim or HKX.");
                // Of an animation that a replacer plays, the one it plays for is replaced: the new replacer goes before the other.
                auto path=OwnRegistration(role.origin)?std::nullopt:ReplacedPath(role.asked.empty()?role.origin:role.asked);
                if(path)path=ReplacerFolder(choice)/Token(choice.name)/ *path;
                if(!replace(role,path))return refuse(why.empty()?"This animation is in a replacer or in the Library already. Use Replace.":why);
            }
            return out;
        case Kind::OStim:
            if(Token(choice.name).empty())return refuse("Enter a name for the scene.");
            if(Fold(Token(choice.name)).starts_with("ostim"))return refuse("OStim keeps names that start with OStim for itself. Enter another name.");
            if(Fold(Token(choice.pack)).starts_with("ostim"))return refuse("OStim keeps names that start with OStim for itself. Choose another folder.");
            for(std::size_t i=0;i<roles.size();++i)out.push_back(AnimationFolder(choice)/(RoleEvent(choice,i)+".hkx"));
            return out;
        case Kind::Text:
            if(!choice.text)return refuse("This preset is not there any more.");
            if(Token(choice.name).empty())return refuse("Enter a name.");
            for(std::size_t i=0;i<roles.size();++i){
                auto path=ExpandPath(choice.text->hkx,{choice,roles},i);
                if(!Inside(path))return refuse("This preset writes outside Data.");
                for(const auto& other:out)if(Fold(other.generic_string())==Fold(path.generic_string()))
                    return refuse("This preset gives two actors the same file. Its hkx line needs {role} or {n}.");
                out.push_back(std::move(path));
            }
            return out;
        default:
            if(choice.name.empty())return refuse("Enter a name for the HKX.");
            for(const auto& role:roles)out.push_back(roles.size()>1U?choice.name+"_a"+std::to_string(role.index+1U)+".hkx":choice.name+".hkx");
            return out;
        }
    }
    // What the dialog says before the export. loose: the original is a file in Data itself, not in a mod of its own.
    inline std::string Preview(const Choice& choice,const Sources& from,bool loose){
        if(!from.human&&choice.kind!=Kind::Plain)return "The presets are for actors with the human skeleton. Use HKX.";
        const auto roles=Taken(choice,from);
        std::string why;
        const auto targets=Targets(choice,roles,why);
        if(targets.empty())return why;
        const bool named=choice.kind==Kind::OStim||choice.kind==Kind::Text;
        std::string names;
        for(std::size_t i=0;i<targets.size();++i){
            if(i)names+=!named&&i+1U==targets.size()?" and ":", ";
            const auto file=targets[i].filename().generic_string();
            if(roles.size()<2U||choice.kind==Kind::Plain)names+=file;
            else names+=named?Tag(roles[i])+" = "+file:file+" ("+Tag(roles[i])+")";
        }
        switch(choice.kind){
        case Kind::Replace:return "Replaces "+names+" in the game. The original "+
            (loose?"is kept next to it as .bak.":"stays in its own mod.")+" Restart the game to see it.";
        case Kind::Oar:return "Replaces "+names+" through Open Animation Replacer. The original stays as it is.";
        case Kind::OStim:return names+", the OStim scene and the files for Pandora."+
            (from.jumps?" The last frame is not like the first, so the loop will jump.":" After Pandora, the scene search of OStim finds it.");
        case Kind::Text:{
            auto said=names+(choice.text->weapon?" for "+std::string(WeaponOf(choice.weapon).many):"")+
                (choice.text->clip.empty()?choice.text->list.empty()?".":" and the list for Pandora.":" and the files for Pandora.");
            // The frames of the timeline are 60 in a second; only the number of events matters here.
            const auto added=MissingEvents(*choice.text,choice.slot,from.events,from.duration,1000U).size();
            if(added)said+=" Adds "+std::to_string(added)+(added==1U?" event":" events")+" that "+choice.text->name+
                " needs. Move them on the timeline and export again.";
            if(choice.text->motion)said+=from.travel>=1.0F?" The actor moves along with NPC Root.":" NPC Root stands still, so the actor stays on the spot.";
            return said;
        }
        default:break;
        }
        std::string others;
        if(!from.everyone)
            for(const auto& role:from.roles)if(role.index!=roles.front().index)others+=(others.empty()?"":" and ")+Tag(role);
        return "Makes "+names+(others.empty()?std::string(". An existing HKX is never overwritten."):
            " with "+Tag(roles.front())+" only. To add "+others+": Cancel, click that card once, then export again.");
    }

    // An FNIS list, which Pandora and Nemesis read too. Lines that are there stay as they are, unless they are the same line of Cinema
    // for another slot (old); known: the list has every line.
    struct ListLine {std::string line;std::vector<std::string> old;};
    inline std::string ListEvent(const std::string& line){
        std::vector<std::string> word;
        for(std::size_t i=0;i<line.size();){
            while(i<line.size()&&std::isspace(static_cast<unsigned char>(line[i])))++i;
            auto j=i;
            while(j<line.size()&&!std::isspace(static_cast<unsigned char>(line[j])))++j;
            if(j>i)word.push_back(line.substr(i,j-i));
            i=j;
        }
        const std::size_t name=word.size()>1U&&word[1].starts_with("-")?2U:1U;
        return word.size()>name+1U&&!word[0].starts_with("'")?Fold(word[name]):std::string{};
    }
    inline std::string MergedList(const std::string& before,const std::vector<ListLine>& wanted,bool& known){
        std::vector<bool> have(wanted.size());
        std::string out;
        known=true;
        for(std::size_t at=0;at<before.size();){
            auto end=before.find('\n',at);
            end=end==std::string::npos?before.size():end+1U;
            auto line=before.substr(at,end-at);
            at=end;
            if(const auto event=ListEvent(line);!event.empty())
                for(std::size_t i=0;i<wanted.size();++i)if(event==ListEvent(wanted[i].line)){
                    have[i]=true;
                    const auto text=Trim(line);
                    if(text!=Trim(wanted[i].line)&&std::any_of(wanted[i].old.begin(),wanted[i].old.end(),[&](const auto& old){return Trim(old)==text;})){
                        line=wanted[i].line+"\r\n";known=false;
                    }
                }
            out+=line;
        }
        for(std::size_t i=0;i<wanted.size();++i)if(!have[i]){
            if(!out.empty()&&out.back()!='\n')out+="\r\n";
            out+=wanted[i].line+"\r\n";known=false;
        }
        return out;
    }
    // meshes\actors\character\animations\Pack\X.hkx as the game names it in its lists.
    inline std::string GameName(const fs::path& path){
        std::string out="Animations";
        std::size_t i=0;
        for(const auto& part:path)if(i++>3U)out+="\\"+part.generic_string();
        return out;
    }
    // What the build before this one left behind: an FNIS list, which Pandora 5 passes by. Its animations come into the patch as well.
    inline std::vector<BehaviorPatch::Clip> Earlier(const Choice& choice,const ReadText& read){
        std::vector<BehaviorPatch::Clip> out;
        const auto pack=Token(choice.pack);
        const auto list=read(AnimationFolder(choice)/("FNIS_"+pack+"_List.txt"));
        BehaviorPatch::Lines(list.value_or(""),[&](std::string_view line){
            char event[256]{},file[256]{};
            const auto text=Trim(line);
            const bool loop=std::sscanf(text.c_str(),"b -Tn %255s %255s",event,file)==2;
            if(!loop&&std::sscanf(text.c_str(),"b -a,Tn %255s %255s",event,file)!=2)return;
            const std::string name=event;
            const auto cut=name.find_last_of('_');
            const bool scene=loop&&cut!=std::string::npos&&read(SceneFolder()/pack/(name.substr(0,cut)+".json"));
            out.push_back({scene?BehaviorPatch::Play::Scene:loop?BehaviorPatch::Play::Loop:BehaviorPatch::Play::Once,name,"Animations\\"+pack+"\\"+file});
        });
        return out;
    }
    // The scene of OStim itself that a new one is reached from. Without one the scene search of OStim still finds it.
    inline std::string Hub(const std::vector<Role>& roles){
        std::string sexes;
        for(const auto& role:roles)sexes+=role.female?'F':'M';
        if(!std::is_sorted(sexes.begin(),sexes.end(),std::greater<char>{}))return {};
        if(sexes=="FF")return "OStim2PStandingCloseFF";
        if(sexes.size()==2U)return "OStim2PStandingApart"+sexes;
        if(sexes.size()==3U)return "OStim3PStanding"+sexes;
        return {};
    }
    inline std::string SceneJson(const Choice& choice,const std::vector<Role>& roles,float duration){
        const auto hub=Hub(roles);
        std::string sexes;
        for(const auto& role:roles)sexes+=role.female?'f':'m';
        std::string out="{\r\n\t\"name\": "+Quoted(choice.name)+",\r\n\t\"modpack\": "+Quoted(choice.pack)+",\r\n\t\"length\": "+Seconds(duration)+
            ",\r\n\t\"speeds\":[\r\n\t\t{\r\n\t\t\t\"animation\": "+Quoted(Token(choice.name))+"\r\n\t\t}\r\n\t],\r\n\t\"navigations\":[";
        if(!hub.empty()){
            const auto row=[&](const char* way,const std::string& label,int priority){
                return std::string("\r\n\t\t{\r\n\t\t\t\"")+way+"\": "+Quoted(hub)+",\r\n\t\t\t\"description\": "+Quoted(label)+
                    ",\r\n\t\t\t\"icon\": \"OStim/symbols/gender_"+sexes+"\",\r\n\t\t\t\"priority\": "+std::to_string(priority)+"\r\n\t\t}";
            };
            out+=row("origin",choice.name,5000)+","+row("destination","Back",-1000)+"\r\n\t";
        }
        out+="],\r\n\t\"tags\":[],\r\n\t\"actors\":[";
        for(std::size_t i=0;i<roles.size();++i)
            out+=std::string(i?",":"")+"\r\n\t\t{\r\n\t\t\t\"intendedSex\": \""+(roles[i].female?"female":"male")+"\""+
                (roles[i].feetOnGround?",\r\n\t\t\t\"feetOnGround\": true":"")+"\r\n\t\t}";
        return out+"\r\n\t]\r\n}\r\n";
    }
    // A scene file that exists may hold navigations and actions by hand: only its length follows the animation.
    inline std::string SceneWithLength(std::string text,float duration){
        const std::string key="\"length\"";
        auto at=text.find(key);
        if(at==std::string::npos)return text;
        at=text.find(':',at+key.size());
        if(at==std::string::npos)return text;
        ++at;
        while(at<text.size()&&std::isspace(static_cast<unsigned char>(text[at])))++at;
        auto end=at;
        while(end<text.size()&&(std::isdigit(static_cast<unsigned char>(text[end]))||text[end]=='.'))++end;
        return end==at?text:text.replace(at,end-at,Seconds(duration));
    }
    inline std::string ReplacerSetJson(const Choice& choice){
        return "{\r\n    \"name\": "+Quoted(choice.pack)+",\r\n    \"author\": \"\",\r\n    \"description\": \"\"\r\n}\r\n";
    }
    // No conditions: for everyone. The priority can be changed in the menu of Open Animation Replacer.
    inline std::string ReplacerJson(const Choice& choice){
        return "{\r\n    \"name\": "+Quoted(choice.name)+",\r\n    \"description\": \"\",\r\n    \"priority\": 2000000000,\r\n    \"conditions\": []\r\n}\r\n";
    }

    // Everything an export writes. roles hold the finished HKX; read answers with a text file of Data that is there already. patches: the
    // names of the folders in Nemesis_Engine\mod. waiting: the ones that got something new since this game started.
    inline Plan MakePlan(const Choice& choice,std::vector<Role> roles,float duration,const ReadText& read,const std::vector<std::string>& patches={},
        const std::vector<std::string>& waiting={}){
        Plan plan;
        const auto targets=Targets(choice,roles,plan.error);
        if(targets.size()!=roles.size()||targets.empty()){
            if(plan.error.empty())plan.error="No file to write.";
            return plan;
        }
        for(std::size_t i=0;i<roles.size();++i){
            if(roles[i].hkx.empty()){plan.error="The animation of "+Tag(roles[i])+" is empty.";plan.files.clear();return plan;}
            plan.files.push_back({targets[i],std::move(roles[i].hkx)});
        }
        const auto name=Token(choice.name),pack=Token(choice.pack);
        const auto list=[&](const fs::path& path,const std::vector<ListLine>& lines){
            const auto before=read(path);
            bool known=false;
            const auto merged=MergedList(before.value_or(""),lines,known);
            if(!before||merged!=*before)plan.files.push_back({path,ToBytes(merged)});
            return known;
        };
        // The files that make Pandora put the animations into the behavior of the game. It holds all animations of the pack.
        const auto enlist=[&](std::vector<BehaviorPatch::Clip> clips){
            for(std::size_t i=0;i<clips.size();++i)clips[i].file=GameName(targets[i]);
            auto patch=BehaviorPatch::Make(pack,choice.pack,clips,Earlier(choice,read),read,patches);
            plan.error=patch.error;
            for(auto& file:patch.files)plan.files.push_back({std::move(file.path),ToBytes(file.text)});
            if(!patch.known)plan.news=patch.code;
            return patch.known&&std::find(waiting.begin(),waiting.end(),patch.code)==waiting.end();
        };
        if(choice.kind==Kind::Replace){
            plan.said="REPLACED IN THE GAME / RESTART THE GAME TO SEE IT";
            plan.note="Animation replaced. Restart the game to see it.";
        }
        if(choice.kind==Kind::Oar){
            plan.files.push_back({ReplacerFolder(choice)/"config.json",ToBytes(ReplacerSetJson(choice)),true});
            plan.files.push_back({ReplacerFolder(choice)/name/"config.json",ToBytes(ReplacerJson(choice)),true});
            plan.said="OAR REPLACER READY / "+pack+" / "+name+" / RESTART THE GAME TO SEE IT";
            plan.note="Replacer ready. Restart the game to see it.";
        }
        if(choice.kind==Kind::OStim){
            std::vector<BehaviorPatch::Clip> clips;
            for(std::size_t i=0;i<roles.size();++i)clips.push_back({BehaviorPatch::Play::Scene,RoleEvent(choice,i),{}});
            const bool known=enlist(std::move(clips));
            if(!plan.error.empty()){plan.files.clear();return plan;}
            const auto scene=read(ScenePath(choice));
            const auto text=scene?SceneWithLength(*scene,duration):SceneJson(choice,roles,duration);
            if(!scene||text!=*scene)plan.files.push_back({ScenePath(choice),ToBytes(text)});
            plan.said="OSTIM SCENE READY / "+pack+" / "+name+(known?" / RESTART THE GAME TO SEE IT":" / RUN PANDORA, THEN START THE GAME");
            plan.note=known?"OStim scene updated. Restart the game to see it.":"OStim scene ready. Run Pandora, then start the game.";
        }
        if(choice.kind==Kind::Text){
            const auto& preset=*choice.text;
            // The same text for the other slots and weapons: what an earlier export may have written, and nobody changed since.
            const auto variants=[&](const std::function<std::string(const Choice&)>& make){
                std::vector<std::string> out;
                for(std::size_t s=0;s<preset.slots.size();++s)for(const auto& weapon:kWeapons){
                    auto other=choice;other.slot=s;other.weapon=weapon.type;
                    auto text=make(other);
                    if(std::find(out.begin(),out.end(),text)==out.end())out.push_back(std::move(text));
                    if(!preset.weapon)break;
                }
                return out;
            };
            bool known=true;
            if(!preset.list.empty()){
                std::vector<ListLine> lines;
                for(std::size_t i=0;i<roles.size();++i)lines.push_back({Expand(preset.line,{choice,roles,duration},i),
                    variants([&](const Choice& other){return Expand(preset.line,{other,roles,duration},i);})});
                known=list(ExpandPath(preset.list,{choice,roles,duration},0),lines);
            }
            if(!preset.clip.empty()){
                std::vector<BehaviorPatch::Clip> clips;
                for(std::size_t i=0;i<roles.size();++i){
                    const auto clip=Trim(Expand(preset.clip,{choice,roles,duration},i));
                    const auto cut=std::min(clip.find(' '),clip.size());
                    clips.push_back({BehaviorPatch::PlayOf(clip.substr(0,cut)).value_or(BehaviorPatch::Play::Loop),Token(clip.substr(cut)),{}});
                }
                known=enlist(std::move(clips))&&known;
                if(!plan.error.empty()){plan.files.clear();return plan;}
            }
            for(const auto& extra:preset.files){
                const auto path=ExpandPath(extra.path,{choice,roles,duration},0);
                if(!Inside(path)){plan.error="This preset writes outside Data.";plan.files.clear();return plan;}
                const auto text=Expand(extra.text,{choice,roles,duration,true},0);
                const auto before=read(path);
                if(before&&*before!=text){
                    const auto own=variants([&](const Choice& other){return Expand(extra.text,{other,roles,duration,true},0);});
                    if(std::find(own.begin(),own.end(),*before)==own.end())continue; // somebody changed it by hand: it stays
                }
                if(!before||*before!=text)plan.files.push_back({path,ToBytes(text)});
            }
            const auto after=known&&!(preset.list.empty()&&preset.clip.empty())?std::string("Restart the game to see it."):
                preset.after.empty()?std::string("Restart the game to see it."):Expand(preset.after,{choice,roles,duration},0);
            plan.note=preset.name+" ready. "+after;
            plan.said=plan.note;
            for(auto& c:plan.said)c=static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        return plan;
    }

    inline std::optional<Bytes> ReadBytes(const fs::path& path){
        std::error_code ec;
        const auto size=fs::file_size(path,ec);
        if(ec||size>256U*1024U*1024U)return {};
        std::ifstream in(path,std::ios::binary);
        Bytes bytes(static_cast<std::size_t>(size));
        if(!in||(size&&!in.read(reinterpret_cast<char*>(bytes.data()),static_cast<std::streamsize>(size))))return {};
        return bytes;
    }
    inline bool WriteBytes(const fs::path& path,const Bytes& bytes){
        {
            std::ofstream out(path,std::ios::binary|std::ios::trunc);
            if(!out||!out.write(reinterpret_cast<const char*>(bytes.data()),static_cast<std::streamsize>(bytes.size()))||!out.flush())return false;
        }
        const auto back=ReadBytes(path);
        return back&&*back==bytes;
    }
    // All files or none. Every file is complete beside its place before the first one moves there, and what was there comes back when a
    // later one fails. there: a file of this name is in the game's Data already, also in another mod.
    inline bool Publish(const fs::path& root,const Plan& plan,const Choice& choice,const Exists& there,std::string& why){
        struct Row {fs::path target,temp,backup;const File* file{};std::optional<Bytes> before;bool placed{};};
        std::vector<Row> rows;
        std::vector<fs::path> folders;
        std::error_code ec;
        bool done=false;
        struct Leave {
            std::vector<Row>& rows;std::vector<fs::path>& folders;const bool& done;
            ~Leave(){
                std::error_code e;
                for(auto& row:rows){
                    if(!row.temp.empty())fs::remove(row.temp,e);
                    if(done)continue;
                    if(row.placed){
                        if(row.before)try{(void)WriteBytes(row.target,*row.before);}catch(...){}
                        else fs::remove(row.target,e);
                    }
                    if(!row.backup.empty())fs::remove(row.backup,e);
                }
                if(!done)for(auto it=folders.rbegin();it!=folders.rend();++it)fs::remove(*it,e); // only an empty folder goes
            }
        } leave{rows,folders,done};
        const auto refuse=[&](const char* text,const fs::path& path){why=std::string(text)+" / "+path.filename().generic_string();return false;};
        for(const auto& file:plan.files){
            if(!Inside(file.path))return refuse("PATH NOT ALLOWED",file.path);
            const auto target=root/file.path;
            const bool present=fs::exists(target,ec);
            if(file.keep&&(present||there(file.path)))continue;
            const bool animation=Fold(target.extension().generic_string())==".hkx";
            if(animation&&!choice.overwrite&&(present||(choice.kind!=Kind::Replace&&there(file.path))))
                return refuse("FILE EXISTS / EXPORT AGAIN TO OVERWRITE",target);
            Row row{target,{},{},&file,{},false};
            if(present&&!(row.before=ReadBytes(target)))return refuse("FILE CANNOT BE READ",target);
            for(auto folder=target.parent_path();!folder.empty()&&folder!=root&&!fs::exists(folder,ec);folder=folder.parent_path())folders.push_back(folder);
            std::sort(folders.begin(),folders.end());
            fs::create_directories(target.parent_path(),ec);
            if(ec)return refuse("FOLDER CANNOT BE MADE",target.parent_path());
            row.temp=target;row.temp+=".cinema_tmp";
            rows.push_back(std::move(row));
            if(!WriteBytes(rows.back().temp,file.bytes))return refuse("FILE CANNOT BE WRITTEN",target);
        }
        for(auto& row:rows){
            // The first version that Replace finds in its place may be the original. It is kept once, next to the new one.
            auto keep=row.target;keep+=".bak";
            if(choice.kind==Kind::Replace&&row.before&&!fs::exists(keep,ec)){
                row.backup=keep;
                if(!WriteBytes(keep,*row.before))return refuse("ORIGINAL CANNOT BE KEPT",keep);
            }
            fs::rename(row.temp,row.target,ec);
            if(ec)return refuse("FILE CANNOT BE PLACED",row.target);
            row.temp.clear();row.placed=true;
            const auto back=ReadBytes(row.target);
            if(!back||*back!=row.file->bytes)return refuse("FILE IS NOT WHAT WAS WRITTEN",row.target);
        }
        done=true;
        return true;
    }

    // The presets that are texts. Where the events stand is the middle of the 2,400 attacks made for MCO that were looked at for this.
    // MCO plays the animations by name, so a set of them goes through Open Animation Replacer, one folder for each weapon.
    inline constexpr const char* kReplacerFiles=R"(
[file meshes\actors\character\animations\OpenAnimationReplacer\{pack}\config.json]
{
    "name": "{packtitle}",
    "author": "",
    "description": ""
}
[file meshes\actors\character\animations\OpenAnimationReplacer\{pack}\{name}\config.json]
{
    "name": "{title}",
    "description": "",
    "priority": 2000000000,
    "conditions": [{weapon}]
}
)";
    inline constexpr const char* kAttackEvents=R"(
event = 0% PIE.@SGVF|MCO_AttackSpeed|1
event attack = 0% PIE.@SGVI|MCO_nextattack|{next}
event attack = 0% PIE.@SGVI|MCO_nextpowerattack|1
event power = 0% PIE.@SGVI|MCO_nextattack|1
event power = 0% PIE.@SGVI|MCO_nextpowerattack|{next}
event sprint = 0% PIE.@SGVI|MCO_nextattack|1
event sprint = 0% PIE.@SGVI|MCO_nextpowerattack|1
event attack = 22% preHitFrame
event attack = 26% weaponSwing
event attack = 30% HitFrame
event attack = 42% MCO_WinOpen
event attack = 42% MCO_PowerWinOpen
event attack = 72% MCO_WinClose
event attack = 72% MCO_PowerWinClose
event attack = 72% MCO_Recovery
event power = 28% preHitFrame
event power = 32% weaponSwing
event power = 36% HitFrame
event power = 52% MCO_WinOpen
event power = 52% MCO_PowerWinOpen
event power = 72% MCO_WinClose
event power = 72% MCO_PowerWinClose
event power = 72% MCO_Recovery
event sprint = 30% preHitFrame
event sprint = 34% weaponSwing
event sprint = 38% HitFrame
event sprint = 58% MCO_WinOpen
event sprint = 58% MCO_PowerWinOpen
event sprint = 79% MCO_WinClose
event sprint = 79% MCO_PowerWinClose
event sprint = 79% MCO_Recovery
)";
    inline std::vector<std::string> BuiltInTexts(){
        const std::string common="actors = one\nmotion = yes\nweapon = yes\nafter = Restart the game to see it.\n"
            "hkx = meshes\\actors\\character\\animations\\OpenAnimationReplacer\\{pack}\\{name}\\{slot}.hkx\n";
        return {
            "name = MCO\n"+common+"slot = Attack {1-10} | mco_attack{#} | attack\nslot = Power attack {1-10} | mco_powerattack{#} | power\n"
                "slot = Sprint attack | mco_sprintattack | sprint\nslot = Sprint power attack | mco_sprintpowerattack | sprint\n"
                "slot = Weapon art | mco_weaponart | power\n"+kAttackEvents+kReplacerFiles,
            "name = BFCO\n"+common+"slot = Attack {1-8} | BFCO_Attack{#} | attack\nslot = Power attack {1-8} | BFCO_PowerAttack{#} | power\n"
                "slot = Sprint attack | BFCO_SprintAttack | sprint\nslot = Sprint power attack | BFCO_SprintAttackPower | sprint\n"+
                kAttackEvents+kReplacerFiles,
            "name = Event\nactors = all\nslot = Loops | loop\nslot = Plays once | once\n"
                "hkx = meshes\\actors\\character\\animations\\{pack}\\{name}{role}.hkx\n"
                "clip = {slot} {name}{role}\n"
                "after = Run Pandora, then start the game. Its event is {name}{role}.\n"};
    }

    // The row of buttons in the dialog: the four above, the texts, and what the user put into the folder.
    struct Entry {std::string label;Kind kind{};std::shared_ptr<const TextPreset> text;};
    // files: name and content of every preset file. A file with the name of a built-in preset takes its place. problems: one line each.
    inline std::vector<Entry> MakeEntries(const std::vector<std::pair<std::string,std::string>>& files,std::vector<std::string>& problems){
        std::vector<Entry> out{{"HKX",Kind::Plain,{}},{"Replace",Kind::Replace,{}},{"OAR",Kind::Oar,{}},{"OStim",Kind::OStim,{}}};
        const auto add=[&](const std::string& text)->std::string{
            auto preset=std::make_shared<TextPreset>();
            if(auto wrong=ParsePreset(text,*preset);!wrong.empty())return wrong;
            for(auto& entry:out)if(Fold(entry.label)==Fold(preset->name)){
                if(entry.kind!=Kind::Text)return "the name "+preset->name+" is taken";
                entry={preset->name,Kind::Text,preset};return {};
            }
            out.push_back({preset->name,Kind::Text,preset});
            return {};
        };
        for(const auto& text:BuiltInTexts())if(const auto wrong=add(text);!wrong.empty())problems.push_back("built-in: "+wrong);
        for(const auto& [name,text]:files)if(const auto wrong=add(text);!wrong.empty())problems.push_back(name+": "+wrong);
        return out;
    }

    // The choice made in the dialog travels with the name of the staged write. The write itself starts later, on the game thread.
    struct Order {
        std::string staged;
        Choice choice;
        std::vector<Role> roles;
    };
    struct Placed {std::uint32_t actor{};std::uint64_t session{};std::vector<Event> events;std::vector<Renamed> renamed;};
    struct Exported {std::uint32_t actor{};std::uint64_t session{};std::vector<std::string> events;};
    inline Sources sources;            // the answer to ListExportRoles
    inline std::vector<Entry> entries;
    inline std::mutex orderMutex;
    inline std::optional<Order> order;
    inline std::optional<Placed> placed;
    inline std::optional<Exported> exported; // what the last export of a preset with events wrote
    inline std::string notice;
    inline std::string StagedName(const Choice& choice){
        auto name=choice.kind==Kind::Replace?std::string("Animation"):Token(choice.name),label=Token(choice.label);
        if(name.size()>30U)name.resize(30U);
        if(label.size()>10U)label.resize(10U);
        return name+" - "+label;
    }
    inline void Arm(const Choice& choice,std::vector<Role> roles){
        const std::scoped_lock lock(orderMutex);
        order=Order{StagedName(choice),choice,std::move(roles)};
    }
    inline void Disarm(){const std::scoped_lock lock(orderMutex);order.reset();}
    inline std::optional<Kind> Armed(const std::string& staged){
        const std::scoped_lock lock(orderMutex);
        return order&&order->staged==staged?std::optional(order->choice.kind):std::nullopt;
    }
    inline std::optional<Order> Take(const std::string& staged){
        const std::scoped_lock lock(orderMutex);
        if(!order||order->staged!=staged)return {};
        return std::exchange(order,std::nullopt);
    }
    // The events that were added to a file go on the timeline of the same edit, so they can be moved there.
    inline void Place(Placed events){const std::scoped_lock lock(orderMutex);placed=std::move(events);}
    inline std::optional<Placed> TakePlaced(std::uint32_t actor,std::uint64_t session){
        const std::scoped_lock lock(orderMutex);
        if(!placed)return {};
        auto out=std::exchange(placed,std::nullopt);
        return out->actor==actor&&out->session==session?std::move(out):std::nullopt;
    }
    inline void Remember(std::uint32_t actor,std::uint64_t session,const Choice& choice){
        auto events=SlotEvents(choice.text,choice.slot);
        if(events.empty())return;
        const std::scoped_lock lock(orderMutex);exported=Exported{actor,session,std::move(events)};
    }
    // The events of the slot this animation had: of its last export, or the slot its file is named after.
    inline std::vector<std::string> EventsBefore(const Choice& choice,const Sources& from){
        if(choice.kind!=Kind::Text||from.active>=from.roles.size())return {};
        const auto& role=from.roles[from.active];
        {
            const std::scoped_lock lock(orderMutex);
            if(exported&&exported->actor==role.actor&&exported->session==from.session)return exported->events;
        }
        auto file=Fold(role.asked.empty()?role.origin:role.asked);
        file=file.substr(file.find_last_of("\\/")+1U);
        for(const auto& entry:entries)if(entry.text)
            for(std::size_t i=0;i<entry.text->slots.size();++i)
                if(!entry.text->slots[i].value.empty()&&file==Fold(entry.text->slots[i].value)+".hkx")return SlotEvents(entry.text,i);
        return {};
    }
    // One sentence for the Library when the files are there.
    inline void Say(std::string text){const std::scoped_lock lock(orderMutex);notice=std::move(text);}
    inline std::string TakeNotice(){const std::scoped_lock lock(orderMutex);return std::exchange(notice,std::string{});}
}
