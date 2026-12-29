#include "OverrideLayers.hpp"
#include "Passthrough/RenderPolicy.hpp"
#include "Passthrough/SeeThroughState.hpp"
#include "Passthrough/UnityShaderCache.hpp"
#include <array>
#include <cassert>
#include <dlfcn.h>
#include <fstream>

using namespace GraphicsTweaks::Passthrough;
using namespace GraphicsTweaks::API;

int main(int argc, char** argv) {
    // Missing companion, notification-only mode and a late-loaded companion.
    assert(!SeeThroughState::Discover() && !SeeThroughState::IsActive());
    SeeThroughState::Notify(true);
    assert(SeeThroughState::Discover() && SeeThroughState::IsActive());
    SeeThroughState::Notify(false);
    assert(!SeeThroughState::IsActive());
    auto companion = dlopen("libtransparency.so", RTLD_NOW | RTLD_LOCAL);
    assert(companion && SeeThroughState::Discover());
    auto publish = reinterpret_cast<void (*)(int)>(dlsym(companion, "publish"));
    assert(publish);
    SeeThroughState::Notify(true);
    assert(!SeeThroughState::IsActive()); // scene policy wins over a stale signal
    publish(1);
    assert(SeeThroughState::IsActive());

    for (bool restored : {false, true}) {
        Layers layers;
        Handle layer{};
        auto state = [&] {
            return BloomState{layers.get(Field::Bloom, false), layers.get(Field::BloomQuality, 0)};
        };
        assert(state().off() && state().needsDepth(false, SeeThroughState::IsActive()));
        for (int quality : {1, 2, 0, 1}) {
            Override patch[] = {{Field::BloomQuality, double(quality)},
                                {Field::ExperimentalBloomShaders, double(restored)}};
            assert(layers.set(layer, patch, {}) == Status::Ok);
            auto bloom = state();
            assert(bloom.on() == (quality > 0) && bloom.off() == (quality == 0));
            assert(bloom.needsDepth(false, true) == (quality == 0));
            assert(!bloom.needsDepth(false, false));
            // High smoke and gameplay shockwaves keep their depth request.
            assert(bloom.needsDepth(true, true) && bloom.needsDepth(true, false));
        }
        assert(layers.clear(layer) == Status::Ok);
        assert(state().off() && state().needsDepth(false, true));
    }
    publish(0);
    assert(!SeeThroughState::IsActive());
    for (auto state : {BloomState{true, 0}, BloomState{false, 1}}) {
        assert(!state.on() && !state.off() && !state.needsDepth(false, true));
    }

    std::array<std::byte, UnityShaderCache::signatureSize> code{};
    assert(!UnityShaderCache::Matches(code));
    // Optionally read the instruction window from a local 1.47 Unity binary.
    if (argc == 2) {
        std::ifstream input(argv[1], std::ios::binary);
        input.seekg(UnityShaderCache::loaderRva - 0x4000);
        assert(input.read(reinterpret_cast<char*>(code.data()), code.size()));
        assert(UnityShaderCache::Matches(code));
        assert(!UnityShaderCache::Matches(std::span(code).first(code.size() - 1)));
        for (auto offset : {0, 0x3c, 0x64, 0xfc, 0x278, 0x2a0}) {
            auto changed = code;
            changed[offset] ^= std::byte{1};
            assert(!UnityShaderCache::Matches(changed));
        }
    }
}
