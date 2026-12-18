#include "OverrideLayers.hpp"
#include <cassert>
#include <limits>

using namespace GraphicsTweaks::API;
int main() {
    Layers layers;
    Handle a{}, b{};
    float rates[] = {72, 90, 120};
    auto set = [&](Handle& id, std::initializer_list<Override> values) {
        return layers.set(id, std::span(values.begin(), values.size()), rates);
    };
    int preference = 3;
    auto mirror = [&] { return layers.get(Field::Mirror, preference); };
    assert(set(a, {}) == Status::InvalidArgument && a == 0);
    assert(set(a, {{Field::Mirror, 1}, {Field::Bloom, 1}}) == Status::Ok);
    assert(mirror() == 1 && layers.get(Field::BloomQuality, 0) == 1);
    assert(set(b, {{Field::Mirror, 0}, {Field::GameRefreshRate, 90}}) == Status::Ok);
    assert(a != b && mirror() == 0);
    for (Override bad : {Override{Field::Mirror, 3}, {Field::Count, 0}, {Field::Bloom, .5},
                         {Field::AntiAliasing, 3}, {Field::MenuRefreshRate, 77}, {Field::WallQuality, -1},
                         {Field::MenuResolution, std::numeric_limits<double>::quiet_NaN()}}) {
        assert(set(a, {{Field::Mirror, 2}, bad}) == Status::InvalidArgument);
        assert(mirror() == 0 && layers.get(Field::Bloom, false));
    }
    assert(set(a, {{Field::Bloom, 1}, {Field::BloomQuality, 0}}) == Status::InvalidArgument);
    assert(set(a, {{Field::Mirror, 2}, {Field::GameRefreshRate, -1}}) == Status::Ok);
    assert(!layers.get(Field::Bloom, false) && mirror() == 2);
    preference = 1;
    assert(layers.clear(b) == Status::Ok && mirror() == 2);
    assert(layers.clear(b) == Status::UnknownHandle);
    assert(set(b, {{Field::Mirror, 0}}) == Status::UnknownHandle);
    assert(layers.clear(a) == Status::Ok && mirror() == preference);
}
