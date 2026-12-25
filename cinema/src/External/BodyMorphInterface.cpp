#include "External/BodyMorphInterface.h"
#include "Control/BodyMorphPolicy.h"
#include <Windows.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <limits>

namespace Cinema::External::SKEE
{
    namespace
    {
        struct Image final
        {
            std::uintptr_t base{};std::size_t size{};const std::uint8_t* text{};std::size_t textSize{};
            bool Inside(std::uintptr_t p,std::size_t n=1) const noexcept
            { return p>=base && n<=size && p-base<=size-n; }
            bool Code(std::uintptr_t p) const noexcept
            { const auto b=reinterpret_cast<std::uintptr_t>(text);return p>=b && p-b<textSize; }
        };
        bool ReadImage(HMODULE module,Image& image)
        {
            if(!module)return false;
            image.base=reinterpret_cast<std::uintptr_t>(module);
            const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
            if(dos->e_magic!=IMAGE_DOS_SIGNATURE || dos->e_lfanew<=0 || dos->e_lfanew>0x100000)return false;
            const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.base+dos->e_lfanew);
            if(nt->Signature!=IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC)return false;
            image.size=nt->OptionalHeader.SizeOfImage;
            const auto* section=IMAGE_FIRST_SECTION(nt);
            for(unsigned i=0;i<nt->FileHeader.NumberOfSections;++i,++section)if(std::memcmp(section->Name,".text",5)==0) {
                if(!image.Inside(image.base+section->VirtualAddress,section->Misc.VirtualSize))return false;
                image.text=reinterpret_cast<const std::uint8_t*>(image.base+section->VirtualAddress);image.textSize=section->Misc.VirtualSize;return true;
            }
            return false;
        }
        bool ValidMap(const Image& image,IInterfaceMap* map)
        {
            const auto p=reinterpret_cast<std::uintptr_t>(map);if(!image.Inside(p,sizeof(void*)))return false;
            std::uintptr_t vtable=0;std::memcpy(&vtable,map,sizeof(vtable));
            if(!image.Inside(vtable,sizeof(void*)*3))return false;
            for(unsigned i=0;i<3;++i) {
                std::uintptr_t function=0;std::memcpy(&function,reinterpret_cast<void*>(vtable+i*sizeof(void*)),sizeof(function));
                if(!image.Code(function))return false;
            }
            return true;
        }
        IInterfaceMap* PinnedMap(const Image& image)
        {
            // Existing SOMBody 0.4.16 resolver: validated read-only exchange handler.
            constexpr std::uint8_t prefix[]{0x81,0x79,0x08,0xB9,0x79,0x37,0x9E,0x75,0x0E,0x48,0x8B,0x41,0x10,0x48,0x8D,0x0D};
            constexpr std::uint8_t suffix[]{0x48,0x89,0x08,0xC3};
            if(image.textSize<24)return nullptr;
            IInterfaceMap* selected=nullptr;unsigned matches=0,valid=0;
            for(std::size_t i=0;i<=image.textSize-24;++i) {
                const auto* p=image.text+i;
                if(std::memcmp(p,prefix,sizeof(prefix)) || std::memcmp(p+20,suffix,sizeof(suffix)))continue;
                ++matches;std::int32_t relative=0;std::memcpy(&relative,p+16,sizeof(relative));
                auto* map=reinterpret_cast<IInterfaceMap*>(reinterpret_cast<std::intptr_t>(p+20)+relative);
                if(ValidMap(image,map)){selected=map;++valid;}
            }
            return matches==1 && valid==1 ? selected : nullptr;
        }
    }
    bool Backend::Acquire()
    {
        if(morph)return Ready();
        const auto module=::GetModuleHandleW(L"skee64.dll");Image image;
        if(!ReadImage(module,image)){status="RACEMENU BODY MORPH REQUIRED";return false;}
        struct Exchange { IInterfaceMap* map{}; } exchange;
        if(auto* messaging=SKSE::GetMessagingInterface())messaging->Dispatch(0x9E3779B9U,&exchange,sizeof(exchange),"skee");
        auto* map=ValidMap(image,exchange.map)?exchange.map:PinnedMap(image);
        if(!map){status="RACEMENU MORPH INTERFACE UNAVAILABLE";return false;}
        auto* plugin=map->QueryInterface("BodyMorph");
        if(!plugin){status="RACEMENU MORPH INTERFACE UNAVAILABLE";return false;}
        version=plugin->GetVersion();
        if(version<4 || version>5){status="UNSUPPORTED RACEMENU MORPH VERSION";return false;}
        morph=static_cast<IBodyMorphInterface*>(plugin);
        wchar_t executable[32768]{};::GetModuleFileNameW(nullptr,executable,static_cast<DWORD>(std::size(executable)));
        const auto config=std::filesystem::path(executable).parent_path()/L"Data"/L"SKSE"/L"Plugins"/L"skee64.ini";
        mode=::GetPrivateProfileIntW(L"General",L"iBodyMorphMode",0,config.c_str());
        enabled=::GetPrivateProfileIntW(L"General",L"bEnableBodyMorph",1,config.c_str())!=0;
        if(auto loaded=::GetModuleHandleW(L"SOMBodyEngine.dll")) {
            somLoaded=true;
            if(auto get=reinterpret_cast<GetSOMBodyCinemaMorphInterface>(::GetProcAddress(loaded,"SOMBody_GetCinemaMorphInterface"))) {
                auto* api=get();
                if(api && api->version==1 && api->size==sizeof(SOMBodyCinemaMorphInterfaceV1) && api->prepare && api->set && api->clear && api->commit)som=api;
            }
        }
        status=!enabled?"BODY MORPH DISABLED IN RACEMENU":mode>1?"RACEMENU COMBINATION MODE UNSUPPORTED":somLoaded && !som?"SOMBODY MORPH COMPANION REQUIRED":"READY";
        spdlog::info("M1_BODY_MORPH backend=READY interfaceVersion={} mode={} enabled={} somLoaded={} somOwner={} acquisition={}",version,mode,enabled,somLoaded,som!=nullptr,exchange.map?"MESSAGE":"PINNED_SE_EXCHANGE");
        return Ready();
    }
    bool Backend::Ready() const noexcept { return morph && enabled && mode<=1 && (!somLoaded || som); }
    bool Backend::Prepare(RE::Actor* actor) const
    { return Ready() && actor && (!som || som->prepare(actor->GetFormID())); }
    bool Backend::Set(RE::Actor* actor,const char* name,float value) const
    {
        if(!Ready() || !actor || !name)return false;
        if(som)return som->set(actor->GetFormID(),name,value);
        morph->SetMorph(actor,name,Control::BodyMorphPolicy::kPreviewKey.data(),value);return true;
    }
    bool Backend::Clear(RE::Actor* actor,const char* name) const
    {
        if(!morph || !actor || !name || (somLoaded && !som))return false;
        if(som)return som->clear(actor->GetFormID(),name);
        morph->ClearMorph(actor,name,Control::BodyMorphPolicy::kPreviewKey.data());return true;
    }
    bool Backend::Commit(RE::Actor* actor,std::uint32_t endKind) const
    {
        if(!Ready() || !actor || !actor->Is3DLoaded())return false;
        if(som)return som->commit(actor->GetFormID(),endKind);
        if(endKind==3)return true;
        morph->ApplyBodyMorphs(actor,false);return true;
    }
}
