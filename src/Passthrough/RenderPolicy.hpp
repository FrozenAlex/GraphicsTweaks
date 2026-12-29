#pragma once

namespace GraphicsTweaks::Passthrough {
// The restored shader toggle controls RGB shading independently. Only the
// game's MainEffect setting determines which pass can repair output alpha.
struct BloomState {
    bool enabled;
    int quality;

    constexpr bool on() const { return enabled && quality > 0; }
    constexpr bool off() const { return !enabled && quality == 0; }
    constexpr bool needsDepth(bool sceneNeedsDepth, bool visible) const {
        return sceneNeedsDepth || (visible && off());
    }
};
}
