#pragma once
#include <cstdint>

namespace GraphicsTweaks::API {
using Handle = std::uint64_t;
enum class Status : std::uint32_t { Ok, InvalidArgument, UnknownHandle, WrongThread, NotReady, Rendering };
enum class Field : std::uint32_t {
    MenuResolution = 0,
    GameResolution = 1,
    AntiAliasing = 2,
    QuestSharpening = 3,
    MenuRefreshRate = 4,
    GameRefreshRate = 5,
    Bloom = 6,
    ExperimentalBloomShaders = 7,
    NumShockwaves = 8,
    BloomQuality = 9,
    Mirror = 10,
    SmokeQuality = 11,
    WallQuality = 12,
    FpsCounter = 13,
    FpsCounterAdvanced = 14,
    MenuFoveatedRenderingLevel = 15,
    InGameFoveatedRenderingLevel = 16,
    ColorSpace = 17,
    CpuPerfLevel = 18,
    GpuPerfLevel = 19,
    Burnmarks = 20,
    MenuShockwaves = 21,
    GameShockwaves = 22,
    Count
};

enum class Kind { Boolean, Integer, Number };
struct Descriptor {
    const char* name;
    const char* configName;
    Kind kind;
    double minimum, maximum;
};
inline constexpr Descriptor fields[] = {
    {"MenuResolution", "Menu Resolution", Kind::Number, .1, 2},
    {"GameResolution", "Game Resolution", Kind::Number, .1, 2},
    {"AntiAliasing", "Anti Aliasing", Kind::Integer, 0, 4},
    {"QuestSharpening", "Quest Sharpening", Kind::Integer, 0, 2},
    {"MenuRefreshRate", "Menu Refresh Rate", Kind::Number, -1, 240},
    {"GameRefreshRate", "Game Refresh Rate", Kind::Number, -1, 240},
    {"Bloom", "Bloom", Kind::Boolean, 0, 1},
    {"ExperimentalBloomShaders", "Experimental Bloom Shaders", Kind::Boolean, 0, 1},
    {"NumShockwaves", "NumShockwaves", Kind::Integer, 0, 1024},
    {"BloomQuality", "BloomQuality", Kind::Integer, 0, 2},
    {"Mirror", "Mirror", Kind::Integer, 0, 3},
    {"SmokeQuality", "SmokeQuality", Kind::Integer, 0, 2},
    {"WallQuality", "WallQuality", Kind::Integer, 0, 2},
    {"FpsCounter", "FpsCounter", Kind::Boolean, 0, 1},
    {"FpsCounterAdvanced", "FpsCounterAdvanced", Kind::Boolean, 0, 1},
    {"MenuFoveatedRenderingLevel", "MenuFoveatedRenderingLevel", Kind::Integer, 0, 4},
    {"InGameFoveatedRenderingLevel", "InGameFoveatedRenderingLevel", Kind::Integer, 0, 4},
    {"ColorSpace", "ColorSpace", Kind::Integer, 0, 8},
    {"CpuPerfLevel", "CpuPerfLevel", Kind::Integer, 0, 2},
    {"GpuPerfLevel", "GpuPerfLevel", Kind::Integer, 0, 2},
    {"Burnmarks", "Burnmarks", Kind::Boolean, 0, 1},
    {"MenuShockwaves", "MenuShockwaves", Kind::Boolean, 0, 1},
    {"GameShockwaves", "GameShockwaves", Kind::Boolean, 0, 1},
};
inline constexpr auto count = static_cast<std::uint32_t>(Field::Count);
static_assert(sizeof(fields) / sizeof(*fields) == count);

struct Override { Field field; double value; };
struct Snapshot {
    double values[count];
    std::uint32_t inGame, rendering, distortion;
    double operator[](Field field) const { return values[static_cast<std::uint32_t>(field)]; }
};

// Unity main thread only. A zero handle creates a layer. Reusing the handle
// replaces the entire layer and makes it newest. Inputs are copied on success.
// Clear your own handle when finished. Errors leave handles and layers intact.
extern "C" {
__attribute__((visibility("default"))) Status GT_GetStateV1(Snapshot* out);
__attribute__((visibility("default"))) Status GT_SetOverridesV1(Handle* handle, const Override* values, std::uint32_t size);
__attribute__((visibility("default"))) Status GT_ClearOverridesV1(Handle handle);
}
}
