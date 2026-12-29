#include <atomic>

static std::atomic<int> visible{};
extern "C" void publish(int active) { visible.store(active); }
extern "C" int SeeThrough_IsPassthroughEnabledForCurrentScene() noexcept {
    return visible.load();
}
