#include "Passthrough/PerfAblation.hpp"

namespace GraphicsTweaks::Passthrough::PerfAblation {
bool ForcedCopyDepth() noexcept { return true; }
bool FullscreenAlphaRepair() noexcept { return true; }
bool FusedCoreBlit() noexcept { return true; }
}
