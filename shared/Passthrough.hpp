#pragma once

namespace GraphicsTweaks::Passthrough {
// SeeThrough calls this on the Unity lifecycle thread after publishing the
// actual layer visibility and current scene policy. Available since 0.2.3.
extern "C" __attribute__((visibility("default")))
void GraphicsTweaks_OnSeeThroughPassthroughChanged(int active) noexcept;
}
