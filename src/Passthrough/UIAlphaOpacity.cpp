#include "Passthrough/UIAlphaOpacity.hpp"
#include "Passthrough/SeeThroughState.hpp"

#include "logging.hpp"

#include <atomic>

namespace GraphicsTweaks::Passthrough::UIAlphaOpacity {
namespace {
std::atomic<bool> enabled{false};
std::atomic<std::uint32_t> renderScaleGeneration{1};
}

void Apply(bool requested) {
    // This flag preserves the original, proven Bloom-ON MainEffect UI coverage
    // policy. The Bloom-OFF alpha pass requests the same separate coverage
    // sidecar independently through MainEffectAlpha::WantsUICoverageCapture().
    // Neither path changes the original UI material blend state.
    const bool previous = enabled.exchange(requested, std::memory_order_relaxed);
    if (previous != requested) {
        INFO("UI_MASK Bloom-ON MainEffect coverage {} (Bloom-OFF coverage is independent)",
             requested ? "ON" : "OFF");
    }
}

bool IsEnabled() {
    return enabled.load(std::memory_order_relaxed) &&
           GraphicsTweaks::Passthrough::SeeThroughState::IsActive();
}

void NotifyRenderScaleChanged() {
    renderScaleGeneration.fetch_add(1, std::memory_order_release);
}

std::uint32_t GetRenderScaleGeneration() {
    return renderScaleGeneration.load(std::memory_order_acquire);
}

} // namespace GraphicsTweaks::Passthrough::UIAlphaOpacity
