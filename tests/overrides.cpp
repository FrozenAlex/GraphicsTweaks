#include "ConditionalVisibility.hpp"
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

    // Without an advertised rate list only automatic selection is valid.
    Handle display{};
    const Override explicitRates[] = {{Field::MenuRefreshRate, 72}, {Field::GameRefreshRate, 90}};
    const Override automatic[] = {{Field::MenuRefreshRate, -1}, {Field::GameRefreshRate, -1}};
    assert(layers.set(display, explicitRates, {}) == Status::InvalidArgument && display == 0);
    assert(layers.set(display, automatic, {}) == Status::Ok);
    assert(layers.set(display, explicitRates, rates) == Status::Ok);
    assert(layers.set(display, explicitRates, {rates, 1}) == Status::InvalidArgument);
    assert(layers.get(Field::MenuRefreshRate, -1) == 72 && layers.get(Field::GameRefreshRate, -1) == 90);
    assert(layers.clear(display) == Status::Ok);

    // Exercise replacement and clear with a lower layer still present.
    a = b = 0;
    auto visibility = [&] {
        return GraphicsTweaks::ConditionalVisibility{
            !layers.get(Field::Bloom, false), layers.get(Field::SmokeQuality, 1) > 0,
            layers.get(Field::Burnmarks, true)};
    };
    const auto initial = visibility();
    assert(!initial.ForObject("Other"));
    assert(set(a, {{Field::BloomQuality, 2}, {Field::SmokeQuality, 0},
                   {Field::Burnmarks, 0}, {Field::ExperimentalBloomShaders, 0}}) == Status::Ok);
    const auto hidden = visibility();
    for (auto name : {"FakeGlow0", "FakeGlow1", "ObstacleFakeGlow", "BigSmokePS", "SaberBurnMarksArea"}) {
        assert(initial.ForObject(name) == true);
        assert(hidden.ForObject(name) == false);
    }
    assert(set(b, {{Field::Bloom, 0}, {Field::SmokeQuality, 2},
                   {Field::ExperimentalBloomShaders, 1}}) == Status::Ok);
    assert(visibility().ForObject("FakeGlow0") == true);
    assert(visibility().ForObject("BigSmokePS") == true);
    assert(visibility().ForObject("SaberBurnMarksArea") == false);
    assert(layers.get(Field::ExperimentalBloomShaders, false));
    assert(layers.clear(b) == Status::Ok && visibility() == hidden);
    assert(!layers.get(Field::ExperimentalBloomShaders, true));
    assert(set(a, {{Field::Mirror, 0}}) == Status::Ok);
    assert(visibility() == initial && layers.get(Field::ExperimentalBloomShaders, true));
    assert(layers.clear(a) == Status::Ok && visibility() == initial);
}
