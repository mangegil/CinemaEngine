#pragma once
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace Cinema::Control::BodyTriCatalog
{
    struct Morph final { std::string shape, name; };
    // RaceMenu's position TRI formats: PIRT (packed) and NUL-IRT (full).
    // Reader supplies exact Read and bounded Skip; no vertex buffer is edited.
    template<class Reader> bool Read(Reader& input, std::vector<Morph>& output)
    {
        std::uint32_t magic=0;
        if(!input.Read(&magic,sizeof(magic)) || (magic!=0x54524950U && magic!=0x54524900U))return false;
        const bool packed=magic==0x54524950U;
        auto count=[&](std::uint32_t& value) {
            if(!packed)return input.Read(&value,sizeof(value));
            std::uint16_t small=0;if(!input.Read(&small,sizeof(small)))return false;value=small;return true;
        };
        auto text=[&](std::string& value) {
            std::uint8_t size=0;if(!input.Read(&size,sizeof(size)) || !size)return false;
            value.resize(size);return input.Read(value.data(),size) && value.find('\0')==std::string::npos;
        };
        std::uint32_t shapes=0;if(!count(shapes) || !shapes || shapes>512U)return false;
        std::vector<Morph> parsed;
        for(std::uint32_t s=0;s<shapes;++s) {
            std::string shape;if(!text(shape))return false;
            std::uint32_t unused=0;if(!packed && !input.Read(&unused,sizeof(unused)))return false;
            std::uint32_t morphs=0;if(!count(morphs) || morphs>8192U)return false;
            for(std::uint32_t m=0;m<morphs;++m) {
                std::string name;if(!text(name))return false;
                std::uint32_t vertices=0;float multiplier=1.0F;
                if(packed) {
                    std::uint16_t small=0;
                    if(!input.Read(&multiplier,sizeof(multiplier)) || !input.Read(&small,sizeof(small)))return false;
                    vertices=small;
                } else if(!input.Read(&unused,sizeof(unused)) || !input.Read(&vertices,sizeof(vertices)))return false;
                if(vertices>65535U || !std::isfinite(multiplier) || !input.Skip(vertices*(packed?8U:16U)))return false;
                if(vertices && multiplier!=0.0F) {
                    if(parsed.size()>=32768U)return false;
                    parsed.push_back({shape,name});
                }
            }
        }
        output=std::move(parsed);return true;
    }
}
