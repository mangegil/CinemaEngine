#include "Control/BodyMorphPolicy.h"
#include "Control/BodyTriCatalog.h"
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <vector>

namespace
{
    void Check(bool value) {if(!value){std::cerr<<"Body Morph contract failed\n";std::exit(1);}}
    struct Reader final
    {
        const std::vector<char>& bytes;std::size_t offset{};
        bool Read(void* data,std::size_t count)
        {if(count>bytes.size()-offset)return false;std::memcpy(data,bytes.data()+offset,count);offset+=count;return true;}
        bool Skip(std::uint32_t count)
        {if(count>bytes.size()-offset)return false;offset+=count;return true;}
    };
    template<class T> void Add(std::vector<char>& bytes,T value)
    {const auto* data=reinterpret_cast<const char*>(&value);bytes.insert(bytes.end(),data,data+sizeof(value));}
    void Name(std::vector<char>& bytes,const char* value)
    {Add(bytes,static_cast<std::uint8_t>(std::strlen(value)));bytes.insert(bytes.end(),value,value+std::strlen(value));}
    std::vector<char> Tri(bool packed)
    {
        std::vector<char> bytes;Add(bytes,packed?0x54524950U:0x54524900U);
        if(packed)Add(bytes,std::uint16_t{1});else Add(bytes,std::uint32_t{1});
        Name(bytes,"Body");
        if(packed)Add(bytes,std::uint16_t{2});else{Add(bytes,std::uint32_t{0});Add(bytes,std::uint32_t{2});}
        for(unsigned i=0;i<2;++i) {
            Name(bytes,i?"ZeroDelta":"BreastSize");
            if(packed){Add(bytes,1.0F);Add(bytes,static_cast<std::uint16_t>(i?0:1));}
            else{Add(bytes,std::uint32_t{0});Add(bytes,static_cast<std::uint32_t>(i?0:1));}
            if(!i)bytes.resize(bytes.size()+(packed?8U:16U),0);
        }
        return bytes;
    }
}
int main(int argc,char** argv)
{
    using namespace Cinema::Control::BodyMorphPolicy;
    const auto shown=Identity(0x14,17);
    Check(Current(shown,0x14,17));Check(!Current(shown,0x15,17));Check(!Current(shown,0x14,18));Check(!Current(0,0,0));
    Check(Near(FromSlider(0),-1));Check(Near(FromSlider(1000),2));Check(ToSlider(2)==1000);
    Check(Near(Contribution(0.6F,0.2F,2,0),0.4F));
    Check(Near((0.2F+Contribution(0.6F,0.2F,2,1))/3.0F,0.6F));
    Check(Near(Contribution(-0.1F,0.5F,1,0),-0.6F));
    Check(NameID("BreastSize")!=NameID("Waist"));
    Check(!Near(std::numeric_limits<float>::quiet_NaN(),0.0F));
    for(bool packed:{false,true}) {
        auto data=Tri(packed);Reader reader{data};std::vector<Cinema::Control::BodyTriCatalog::Morph> names;
        Check(Cinema::Control::BodyTriCatalog::Read(reader,names));Check(names.size()==1);Check(names[0].shape=="Body" && names[0].name=="BreastSize");
        // Truncation must reject the whole catalog, rather than advertise a fake slider.
        for(std::size_t size=0;size<data.size();++size) {
            auto truncated=data;truncated.resize(size);Reader broken{truncated};std::vector<Cinema::Control::BodyTriCatalog::Morph> invalid;
            Check(!Cinema::Control::BodyTriCatalog::Read(broken,invalid));Check(invalid.empty());
        }
    }
    if(argc>1) {
        std::ifstream file(argv[1],std::ios::binary);Check(file.good());
        std::vector<char> data{std::istreambuf_iterator<char>(file),std::istreambuf_iterator<char>()};Reader reader{data};std::vector<Cinema::Control::BodyTriCatalog::Morph> names;
        Check(Cinema::Control::BodyTriCatalog::Read(reader,names));
        std::cout<<"Authored TRI morphs="<<names.size()<<" bytes="<<data.size()<<" parsed="<<reader.offset<<"\n";
    }
    std::cout<<"Body Morph policy and TRI contracts passed\n";
}
