#pragma once
// F4c: what makes the behavior of the game know the animations of a pack. Every pack for OStim brings it as a small patch in
// Nemesis_Engine\mod\<code>, and Pandora and Nemesis both read it there. An FNIS list is not enough: Pandora 5 wants a behavior file
// next to it, and only the FNIS tool can make that one.
// A patch holds the untouched text of a few nodes of the game with the own lines between two marks. That text comes from the patch that
// OStim itself brings, so none of it stands in here. Like ExportPreset.h this uses nothing of the game (offline_preset.cpp).
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Cinema::Control::BehaviorPatch
{
    namespace fs=std::filesystem;
    using ReadText=std::function<std::optional<std::string>(const fs::path&)>;

    // Once: goes back to standing by itself. Scene: loops at the speed that OStim sets.
    enum class Play : unsigned char {Loop,Once,Scene};
    inline constexpr std::array<std::string_view,3> kPlay{"loop","once","scene"};
    struct Clip {
        Play play{};
        std::string event;     // what starts it
        std::string file;      // as the character of the game names it: Animations\Pack\X.hkx
    };
    struct File {fs::path path;std::string text;};
    struct Patch {
        std::vector<File> files;   // only what is not there yet in this form
        std::string error,code;
        bool known{};              // Pandora has nothing new to read
    };

    inline std::string Lower(std::string text){
        for(auto& c:text)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    }
    inline std::string_view Bare(std::string_view text){
        while(!text.empty()&&std::isspace(static_cast<unsigned char>(text.front())))text.remove_prefix(1);
        while(!text.empty()&&std::isspace(static_cast<unsigned char>(text.back())))text.remove_suffix(1);
        return text;
    }
    // Calls with every line, its end included.
    template<class Call> void Lines(std::string_view text,Call&& call){
        while(!text.empty()){
            const auto end=text.find('\n');
            const auto size=end==std::string_view::npos?text.size():end+1U;
            call(text.substr(0,size));
            text.remove_prefix(size);
        }
    }
    inline std::optional<Play> PlayOf(std::string_view word){
        for(std::size_t i=0;i<kPlay.size();++i)if(Lower(std::string(word))==kPlay[i])return static_cast<Play>(i);
        return {};
    }

    // The same number for a pack in every session, so its code and its state never change.
    inline std::uint64_t Number(std::string_view text){
        std::uint64_t out=14695981039346656037ULL;
        for(const char c:text){out^=static_cast<std::uint8_t>(std::tolower(static_cast<unsigned char>(c)));out*=1099511628211ULL;}
        return out^(out>>32U);
    }
    // Nemesis allows six letters for the name of a patch.
    inline std::string Code(const std::string& pack,unsigned turn){
        auto number=Number(turn?pack+"#"+std::to_string(turn):pack);
        std::string out="c";
        for(int i=0;i<5;++i){out+=static_cast<char>('a'+static_cast<int>(number%26U));number/=26U;}
        return out;
    }
    inline fs::path Folder(const std::string& code){return fs::path("Nemesis_Engine")/"mod"/code;}

    // The animations of the pack, for the next export. Pandora and Nemesis look into the folders of a patch only, so they pass this file by.
    inline constexpr const char* kList="cinema_pack.txt";
    inline std::string ListText(const std::string& pack,const std::vector<Clip>& clips){
        std::string out="; Cinema made this folder. Pandora reads from it which animations the pack has, and Cinema reads this list at the next export.\r\n"
            "pack = "+pack+"\r\n";
        for(const auto& clip:clips)out+=std::string(kPlay[static_cast<std::size_t>(clip.play)])+" = "+clip.event+" "+clip.file+"\r\n";
        return out;
    }
    // Nothing when the list belongs to another pack.
    inline std::optional<std::vector<Clip>> ReadList(const std::string& text,const std::string& pack){
        std::vector<Clip> out;
        bool own=false;
        Lines(text,[&](std::string_view line){
            line=Bare(line);
            const auto cut=line.find('=');
            if(line.empty()||line.front()==';'||cut==std::string_view::npos)return;
            const auto key=Bare(line.substr(0,cut)),value=Bare(line.substr(cut+1U));
            if(key=="pack")own=Lower(std::string(value))==Lower(pack);
            else if(const auto play=PlayOf(key)){
                const auto space=value.find(' ');
                if(space!=std::string_view::npos)out.push_back({*play,std::string(value.substr(0,space)),std::string(Bare(value.substr(space)))});
            }
        });
        if(!own)return {};
        return out;
    }

    // Every pack in Data that Cinema made this way.
    struct Pack {std::string name;std::vector<Clip> clips;};
    inline std::vector<Pack> Packs(const fs::path& data){
        std::vector<Pack> out;
        std::error_code none;
        for(fs::directory_iterator it(data/"Nemesis_Engine"/"mod",none),end;!none&&it!=end;it.increment(none)){
            std::ifstream in(it->path()/kList,std::ios::binary);
            if(!in)continue;
            const std::string text{std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>()};
            Pack pack;
            Lines(text,[&](std::string_view line){
                line=Bare(line);
                if(pack.name.empty()&&line.starts_with("pack = "))pack.name=std::string(Bare(line.substr(7U)));
            });
            if(pack.name.empty())continue;
            pack.clips=ReadList(text,pack.name).value_or(std::vector<Clip>{});
            if(!pack.clips.empty())out.push_back(std::move(pack));
        }
        std::sort(out.begin(),out.end(),[](const Pack& a,const Pack& b){return Lower(a.name)<Lower(b.name);});
        return out;
    }

    // The text of a node as the game has it: without the lines that a patch put between its marks, but with those it took out.
    inline std::optional<std::string> Vanilla(const std::string& text){
        enum class In {Node,Patch,Original} in=In::Node;
        std::string out;
        Lines(text,[&](std::string_view line){
            const auto word=Bare(line);
            if(word.starts_with("<!-- MOD_CODE")){in=In::Patch;return;}
            if(in!=In::Node&&word.starts_with("<!-- ORIGINAL")){in=In::Original;return;}
            if(in!=In::Node&&word.starts_with("<!-- CLOSE")){in=In::Node;return;}
            if(in!=In::Patch)out+=line;
        });
        if(in!=In::Node||out.find("</hkobject>")==std::string::npos)return {};
        return out;
    }
    // One list in a node: where it starts, where the line that closes it starts, and how many entries it has.
    struct List {std::size_t open{},close{},count{};};
    inline std::optional<List> FindList(const std::string& text,std::string_view name){
        List out;
        const auto open=text.find("<hkparam name=\""+std::string(name)+"\"");
        if(open==std::string::npos)return {};
        auto at=text.find('>',open);
        if(at==std::string::npos)return {};
        out.open=++at;
        const std::string_view all(text);
        for(unsigned depth=1;;){
            const auto next=all.find('<',at);
            if(next==std::string_view::npos)return {};
            // A list of nodes holds their names, #0393 #0381, without anything around them.
            if(depth==1U)out.count+=static_cast<std::size_t>(std::count(all.begin()+static_cast<std::ptrdiff_t>(at),all.begin()+static_cast<std::ptrdiff_t>(next),'#'));
            const auto here=all.substr(next);
            if(here.starts_with("<!--")){
                const auto end=all.find("-->",next);
                if(end==std::string_view::npos)return {};
                at=end+3U;continue;
            }
            if(here.starts_with("</hkparam>")){
                if(!--depth){
                    const auto line=all.rfind('\n',next);
                    if(line==std::string_view::npos||line<out.open||!Bare(all.substr(line,next-line)).empty())return {};
                    out.close=line+1U;
                    return out;
                }
            }else if(here.starts_with("<hkparam"))++depth;
            else if(depth==1U&&(here.starts_with("<hkcstring>")||here.starts_with("<hkobject>")))++out.count;
            at=next+1U;
            if(here.starts_with("<hkcstring>")){ // the text of an entry is no node
                at=all.find("</hkcstring>",next);
                if(at==std::string_view::npos)return {};
                at+=12U;
            }
        }
    }
    // The nodes a patch adds something to. count: what the list has in the game; a text with another number is not that of the game.
    struct Part {const char* folder;const char* node;const char* list;std::size_t count;};
    inline constexpr std::array<Part,5> kParts{{
        {"0_master","#0106","eventNames",1217},{"0_master","#0108","eventInfos",1217},{"0_master","#0340","states",34},
        {"defaultmale","#0029","animationNames",1656},{"defaultfemale","#0029","animationNames",1656}}};
    using Nodes=std::array<std::string,kParts.size()>;
    inline std::optional<Nodes> Template(const std::string& code,const ReadText& read){
        Nodes out;
        for(std::size_t i=0;i<kParts.size();++i){
            const auto text=read(Folder(code)/kParts[i].folder/(std::string(kParts[i].node)+".txt"));
            auto clean=text?Vanilla(*text):std::nullopt;
            const auto list=clean?FindList(*clean,kParts[i].list):std::nullopt;
            if(!list||list->count!=kParts[i].count)return {};
            out[i]=std::move(*clean);
        }
        return out;
    }

    inline std::string Safe(std::string_view text){
        std::string out;
        for(const char c:text)
            if(c=='&')out+="&amp;";
            else if(c=='<')out+="&lt;";
            else if(c=='>')out+="&gt;";
            else out+=c;
        return out;
    }
    inline std::string Row(int depth,const char* name,const std::string& value){
        return std::string(static_cast<std::size_t>(depth),'\t')+"<hkparam name=\""+name+"\">"+value+"</hkparam>\n";
    }
    inline std::string Rows(int depth,const char* name,std::size_t count,const std::string& body){
        const std::string tabs(static_cast<std::size_t>(depth),'\t');
        return tabs+"<hkparam name=\""+name+"\" numelements=\""+std::to_string(count)+"\">\n"+body+tabs+"</hkparam>\n";
    }
    inline std::string Inner(int depth,const std::string& body){
        const std::string tabs(static_cast<std::size_t>(depth),'\t');
        return tabs+"<hkobject>\n"+body+tabs+"</hkobject>\n";
    }
    inline std::string Node(const std::string& id,const char* type,const char* signature,const std::string& body){
        return "\t\t<hkobject name=\""+id+"\" class=\""+type+"\" signature=\""+signature+"\">\n"+body+"\t\t</hkobject>\n\n\n";
    }
    // The value of a member follows a variable of the behavior.
    inline std::string Binding(const std::string& id,const char* member,const std::string& variable){
        return Node(id,"hkbVariableBindingSet","0x338ad4ff",Rows(3,"bindings",1,Inner(4,Row(5,"memberPath",member)+Row(5,"variableIndex",variable)+
            Row(5,"bitIndex","-1")+Row(5,"bindingType","BINDING_TYPE_VARIABLE")))+Row(3,"indexOfBindingToEnable","-1"));
    }
    inline std::string State(const std::string& id,const std::string& name,std::uint64_t number,const std::string& generator,const std::string& transitions){
        return Node(id,"hkbStateMachineStateInfo","0xed7f9d0",Row(3,"variableBindingSet","null")+"\t\t\t<hkparam name=\"listeners\" numelements=\"0\"></hkparam>\n"+
            Row(3,"enterNotifyEvents","null")+Row(3,"exitNotifyEvents","null")+Row(3,"transitions",transitions)+Row(3,"generator",generator)+
            Row(3,"name",name)+Row(3,"stateId",std::to_string(number))+Row(3,"probability","1.000000")+Row(3,"enable","true"));
    }
    inline std::string Blend(const std::string& id,const std::string& name,const char* seconds){
        return Node(id,"hkbBlendingTransitionEffect","0xfd8584fe",Row(3,"variableBindingSet","null")+Row(3,"userData","0")+Row(3,"name",name)+
            Row(3,"selfTransitionMode","SELF_TRANSITION_MODE_CONTINUE")+Row(3,"eventMode","EVENT_MODE_PROCESS_ALL")+Row(3,"duration",seconds)+
            Row(3,"toGeneratorStartTimeFraction","0.000000")+Row(3,"flags","0")+Row(3,"endMode","END_MODE_NONE")+Row(3,"blendCurve","BLEND_CURVE_SMOOTH"));
    }
    inline std::string Transition(const std::string& event,std::uint64_t state,const std::string& effect,const char* flags){
        const auto always=Inner(6,Row(7,"enterEventId","-1")+Row(7,"exitEventId","-1")+Row(7,"enterTime","0.000000")+Row(7,"exitTime","0.000000"));
        const auto interval=[&](const char* name){return std::string("\t\t\t\t\t<hkparam name=\"")+name+"\">\n"+always+"\t\t\t\t\t</hkparam>\n";};
        return Inner(4,interval("triggerInterval")+interval("initiateInterval")+Row(5,"transition",effect)+Row(5,"condition","null")+
            Row(5,"eventId","$eventID["+event+"]$")+Row(5,"toStateId",std::to_string(state))+Row(5,"fromNestedStateId","0")+Row(5,"toNestedStateId","0")+
            Row(5,"priority","0")+Row(5,"flags",flags));
    }

    // All nodes of the patch, each a file of 0_master. The shape is the one of the packs for OStim: a state of the root holds a state
    // machine with one state for each animation, the event of an animation leads there from everywhere, and OST_ExitAnim leads out.
    // IdleForceDefaultState needs nothing here: the game takes it from every state.
    inline std::vector<std::pair<std::string,std::string>> MakeNodes(const std::string& code,const std::string& pack,const std::vector<Clip>& clips){
        constexpr std::size_t kFirst=5,kEach=8; // every animation has its own eight numbers, so a longer list leaves the others as they are
        const auto id=[&](std::size_t n){return "#"+code+"$"+std::to_string(n);};
        std::vector<std::pair<std::string,std::string>> out;
        const auto add=[&](std::size_t n,std::string text){out.emplace_back(id(n),std::move(text));};
        std::string states,ways;
        for(std::size_t i=0;i<clips.size();++i){
            states+="\t\t\t\t"+id(kFirst+i*kEach)+"\n";
            ways+=Transition(clips[i].event,i,id(kFirst+i*kEach+6U),"FLAG_IS_GLOBAL_WILDCARD|FLAG_IS_LOCAL_WILDCARD|FLAG_DISABLE_CONDITION");
        }
        add(0,State(id(0),pack+"_State",1000000U+Number(pack)%2000000000U,id(1),id(3)));
        add(1,Node(id(1),"hkbStateMachine","0x816c1dcb",Row(3,"variableBindingSet","null")+Row(3,"userData","0")+Row(3,"name",pack+"_Root")+
            "\t\t\t<hkparam name=\"eventToSendWhenStateOrTransitionChanges\">\n"+Inner(4,Row(5,"id","-1")+Row(5,"payload","null"))+"\t\t\t</hkparam>\n"+
            Row(3,"startStateChooser","null")+Row(3,"startStateId","0")+Row(3,"returnToPreviousStateEventId","-1")+Row(3,"randomTransitionEventId","-1")+
            Row(3,"transitionToNextHigherStateEventId","-1")+Row(3,"transitionToNextLowerStateEventId","-1")+Row(3,"syncVariableIndex","-1")+
            Row(3,"wrapAroundStateId","false")+Row(3,"maxSimultaneousTransitions","32")+Row(3,"startStateMode","START_STATE_MODE_DEFAULT")+
            Row(3,"selfTransitionMode","SELF_TRANSITION_MODE_NO_TRANSITION")+Rows(3,"states",clips.size(),states)+Row(3,"wildcardTransitions",id(2))));
        add(2,Node(id(2),"hkbStateMachineTransitionInfoArray","0xe397b11e",Rows(3,"transitions",clips.size(),ways)));
        add(3,Node(id(3),"hkbStateMachineTransitionInfoArray","0xe397b11e",Rows(3,"transitions",1,
            Transition("OST_ExitAnim",14U,id(4),"FLAG_IS_LOCAL_WILDCARD|FLAG_DISABLE_CONDITION"))));
        add(4,Blend(id(4),pack+"_Exit","0.200000"));
        for(std::size_t i=0;i<clips.size();++i){
            const auto& clip=clips[i];
            const auto n=kFirst+i*kEach;
            const bool scene=clip.play==Play::Scene,once=clip.play==Play::Once;
            add(n,State(id(n),clip.event,i,id(n+1U),"null"));
            add(n+1U,Node(id(n+1U),"hkbModifierGenerator","0x1f81fae6",Row(3,"variableBindingSet","null")+Row(3,"userData","1")+
                Row(3,"name",clip.event+"_Modifier")+Row(3,"modifier",id(n+4U))+Row(3,"generator",id(n+2U))));
            add(n+2U,Node(id(n+2U),"hkbClipGenerator","0x333b85b9",Row(3,"variableBindingSet",scene?id(n+3U):"null")+Row(3,"userData","0")+
                Row(3,"name",clip.event+"_Clip")+Row(3,"animationName",Safe(clip.file))+Row(3,"triggers",once?id(n+7U):"null")+
                Row(3,"cropStartAmountLocalTime","0.000000")+Row(3,"cropEndAmountLocalTime","0.000000")+Row(3,"startTime","0.000000")+
                Row(3,"playbackSpeed","1.000000")+Row(3,"enforcedDuration","0.000000")+Row(3,"userControlledTimeFraction","0.000000")+
                Row(3,"animationBindingIndex","-1")+Row(3,"mode",once?"MODE_SINGLE_PLAY":"MODE_LOOPING")+Row(3,"flags","0")));
            if(scene)add(n+3U,Binding(id(n+3U),"playbackSpeed","$variableID[OStimSpeed]$"));
            // The animation moves the actor while this state is on, not the keys or the path of the actor. 81 is bAnimationDriven.
            std::string active;
            for(int k=0;k<5;++k)active+=Row(3,("bIsActive"+std::to_string(k)).c_str(),"false")+Row(3,("bInvertActive"+std::to_string(k)).c_str(),"false");
            add(n+4U,Node(id(n+4U),"BSIsActiveModifier","0xb0fde45a",Row(3,"variableBindingSet",id(n+5U))+Row(3,"userData","2")+
                Row(3,"name",clip.event+"_Active")+Row(3,"enable","true")+active));
            add(n+5U,Binding(id(n+5U),"bIsActive0","81"));
            add(n+6U,Blend(id(n+6U),clip.event+"_Start",scene?"0.600000":"0.300000"));
            if(once)add(n+7U,Node(id(n+7U),"hkbClipTriggerArray","0x59c23a0f",Rows(3,"triggers",1,Inner(4,Row(5,"localTime","-0.050000")+
                "\t\t\t\t\t<hkparam name=\"event\">\n"+Inner(6,Row(7,"id","$eventID[IdleForceDefaultState]$")+Row(7,"payload","null"))+"\t\t\t\t\t</hkparam>\n"+
                Row(5,"relativeToEndOfClip","true")+Row(5,"acyclic","false")+Row(5,"isAnnotation","false")))));
        }
        return out;
    }

    // The patch of a pack with these animations in it. An event that the pack has already gets the new animation. earlier: what the pack
    // holds without a patch. folders: every patch that is there.
    inline Patch Make(const std::string& pack,const std::string& title,const std::vector<Clip>& clips,const std::vector<Clip>& earlier,
        const ReadText& read,const std::vector<std::string>& folders={}){
        Patch out;
        for(const auto& clip:clips)
            for(const char c:clip.event+clip.file)if(static_cast<unsigned char>(c)<0x20U||static_cast<unsigned char>(c)>=0x7FU){
                out.error="Pandora only takes plain letters in the name of an animation.";return out;
            }
        std::vector<Clip> all=earlier;
        std::string info="name="+title;
        info.erase(std::remove_if(info.begin()+5,info.end(),[](char c){return c=='='||static_cast<unsigned char>(c)<0x20U;}),info.end());
        info+="\r\nauthor=Cinema\r\nsite=-\r\nauto=null\r\nhidden=true\r\n";
        for(unsigned turn=0;out.code.empty();++turn){
            const auto code=Code(pack,turn);
            const auto there=read(Folder(code)/"info.ini");
            const auto list=read(Folder(code)/kList);
            if(there||list){
                auto own=list?ReadList(*list,pack):std::nullopt;
                if(!own&&(list||*there!=info)){
                    if(turn>50U){out.error="No free name for the files of Pandora.";return out;}
                    continue; // the folder of somebody else
                }
                if(own)all=std::move(*own);
            }
            out.code=code;
        }
        // An event is one for the whole game: the same name in two packs would play either animation.
        for(const auto& folder:folders){
            const auto text=folder.size()==6U&&folder!=out.code?read(Folder(folder)/kList):std::nullopt;
            if(!text)continue;
            std::string other;
            Lines(*text,[&](std::string_view line){if(Bare(line).starts_with("pack = "))other=std::string(Bare(Bare(line).substr(7U)));});
            for(const auto& row:ReadList(*text,other).value_or(std::vector<Clip>{}))for(const auto& clip:clips)
                if(Lower(row.event)==Lower(clip.event)){out.error=clip.event+" is in "+other+" already. Enter another name.";return out;}
        }
        for(const auto& clip:clips){
            const auto it=std::find_if(all.begin(),all.end(),[&](const Clip& row){return Lower(row.event)==Lower(clip.event);});
            if(it==all.end())all.push_back(clip);else *it=clip;
        }
        std::optional<Nodes> nodes=Template("oanims",read);
        if(!nodes)nodes=Template(out.code,read);
        for(std::size_t i=0;i<folders.size()&&!nodes;++i)nodes=Template(folders[i],read);
        if(!nodes){out.error="The files for Pandora of OStim Standalone are not there (Nemesis_Engine\\mod\\oanims).";return out;}

        const auto place=[&](const fs::path& path,const std::string& text){
            const auto before=read(path);
            if(!before||*before!=text)out.files.push_back({path,text});
        };
        std::array<std::string,kParts.size()> added;
        added[0]="\t\t\t\t<hkcstring>OST_ExitAnim</hkcstring>\n";
        added[2]="\t\t\t\t#"+out.code+"$0\n";
        for(const auto& clip:all){
            added[0]+="\t\t\t\t<hkcstring>"+Safe(clip.event)+"</hkcstring>\n";
            added[3]+="\t\t\t\t<hkcstring>"+Safe(clip.file)+"</hkcstring>\n";
        }
        for(std::size_t i=0;i<=all.size();++i)added[1]+=Inner(4,Row(5,"flags","0"));
        added[4]=added[3];
        const auto home=Folder(out.code);
        for(std::size_t i=0;i<kParts.size();++i){
            auto text=std::move((*nodes)[i]);
            const auto list=FindList(text,kParts[i].list);
            text.insert(list->close,"<!-- MOD_CODE ~"+out.code+"~ OPEN -->\n"+added[i]+"<!-- CLOSE -->\n");
            if(i>2U){ // the packs for OStim count their own animations here, and only here
                const std::string key="numelements=\"";
                const auto from=text.rfind(key,list->open)+key.size();
                text.replace(from,text.find('"',from)-from,std::to_string(list->count+all.size()));
            }
            place(home/kParts[i].folder/(std::string(kParts[i].node)+".txt"),text);
        }
        for(auto& [name,text]:MakeNodes(out.code,pack,all))place(home/"0_master"/(name+".txt"),text);
        place(home/"info.ini",info);
        out.known=out.files.empty();
        place(home/kList,ListText(pack,all));
        return out;
    }
}
