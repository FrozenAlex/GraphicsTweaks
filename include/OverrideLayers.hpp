#pragma once
#include "Overrides.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

namespace GraphicsTweaks::API {
class Layers {
    using Values = std::array<std::optional<double>, count>;
    struct Layer { Handle id; Values values; };
    std::vector<Layer> layers;
    Handle next = 1;

    auto find(Handle id) {
        return std::find_if(layers.begin(), layers.end(), [id](const Layer& l) { return l.id == id; });
    }

public:
    Status set(Handle& id, std::span<const Override> patch, std::span<const float> rates) {
        if (patch.empty() || patch.size() > count) return Status::InvalidArgument;
        Values values{};
        for (auto [field, value] : patch) {
            auto i = static_cast<std::uint32_t>(field);
            if (i >= count || values[i] || !std::isfinite(value)) return Status::InvalidArgument;
            auto& spec = fields[i];
            if (value < spec.minimum || value > spec.maximum ||
                (spec.kind != Kind::Number && std::trunc(value) != value)) return Status::InvalidArgument;
            if (field == Field::AntiAliasing && value == 3) return Status::InvalidArgument;
            if ((field == Field::MenuRefreshRate || field == Field::GameRefreshRate) && value != -1 &&
                std::find(rates.begin(), rates.end(), value) == rates.end()) return Status::InvalidArgument;
            values[i] = value;
        }

        // Fake glow and the game's main effect must agree across layers.
        auto& bloom = values[static_cast<unsigned>(Field::Bloom)];
        auto& quality = values[static_cast<unsigned>(Field::BloomQuality)];
        if (quality) {
            if (bloom && (*bloom != 0) != (*quality != 0)) return Status::InvalidArgument;
            bloom = *quality != 0;
        } else if (bloom) quality = *bloom;

        if (id) {
            auto layer = find(id);
            if (layer == layers.end()) return Status::UnknownHandle;
            layers.erase(layer);
        } else id = next++;
        layers.push_back({id, values});
        return Status::Ok;
    }

    Status clear(Handle id) {
        auto layer = find(id);
        if (layer == layers.end()) return Status::UnknownHandle;
        layers.erase(layer);
        return Status::Ok;
    }

    template<class T> T get(Field field, T preference) const {
        for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
            if (auto v = it->values[static_cast<unsigned>(field)]) return static_cast<T>(*v);
        }
        return preference;
    }
};
}
