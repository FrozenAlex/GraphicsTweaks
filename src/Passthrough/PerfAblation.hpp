#pragma once
namespace GraphicsTweaks::Passthrough::PerfAblation {
// Validated automatic Bloom-OFF passthrough path. These stay enabled; the
// runtime's Bloom/AA/SeeThrough/depth/FBO safety guards select the actual draw.
bool ForcedCopyDepth() noexcept;
bool FullscreenAlphaRepair() noexcept;
bool FusedCoreBlit() noexcept;
}
