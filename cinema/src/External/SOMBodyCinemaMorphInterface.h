#pragma once
#include <cstdint>

// Optional SOMBody companion ABI. Only Cinema's key is writable through it.
// Calling code runs on Skyrim's main thread; no STL object crosses the DLLs.
struct SOMBodyCinemaMorphInterfaceV1 final
{
    std::uint32_t version, size;
    bool (*prepare)(std::uint32_t actor);
    bool (*set)(std::uint32_t actor, const char* name, float value);
    bool (*clear)(std::uint32_t actor, const char* name);
    bool (*commit)(std::uint32_t actor, std::uint32_t endKind);
};
using GetSOMBodyCinemaMorphInterface = const SOMBodyCinemaMorphInterfaceV1* (*)();
