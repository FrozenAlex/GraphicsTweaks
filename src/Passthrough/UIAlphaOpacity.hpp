#pragma once

#include <cstdint>

namespace GraphicsTweaks::Passthrough::UIAlphaOpacity {
    // Automatic bloom-time GPU sidecar UI coverage. Never touches UI material blending.
    void Apply(bool requested);
    bool IsEnabled();

    // Settings/scene side: signal that URP's active render scale has changed.
    // No GLES calls here; the render thread lazily revalidates the real target.
    void NotifyRenderScaleChanged();
    std::uint32_t GetRenderScaleGeneration();
}
