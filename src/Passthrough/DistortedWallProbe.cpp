#include "Passthrough/DistortedWallProbe.hpp"
#include <atomic>

namespace GraphicsTweaks::Passthrough::DistortedWallProbe {
namespace {
std::atomic<bool> distorted{false};
}

void SetWallQuality(int quality) {
    distorted.store(quality == 2, std::memory_order_release);
}

bool IsDistortedMode() {
    return distorted.load(std::memory_order_acquire);
}
}
