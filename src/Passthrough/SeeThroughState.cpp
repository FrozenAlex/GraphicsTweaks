#include "Passthrough/SeeThroughState.hpp"
#include <atomic>
#include <dlfcn.h>

namespace GraphicsTweaks::Passthrough::SeeThroughState {
namespace {
using StateFn = int (*)() noexcept;
std::atomic<StateFn> query{nullptr};
std::atomic<int> notified{-1};
}

// Retry at lifecycle boundaries for either Scotland2 load order. Avoid taking
// the dynamic loader lock on the render thread, especially with no companion.
bool Discover() noexcept {
    if (query.load(std::memory_order_acquire)) return true;
    constexpr auto symbol = "SeeThrough_IsPassthroughEnabledForCurrentScene";
    void* handle = dlopen("libtransparency.so", RTLD_NOW | RTLD_NOLOAD);
    auto fn = reinterpret_cast<StateFn>(dlsym(handle ? handle : RTLD_DEFAULT, symbol));
    if (handle) dlclose(handle);
    if (fn) query.store(fn, std::memory_order_release);
    return fn || notified.load(std::memory_order_acquire) >= 0;
}

bool IsActive() noexcept {
    // The query includes protected-map policy and actual overlay visibility.
    if (auto fn = query.load(std::memory_order_acquire)) return fn() != 0;
    return notified.load(std::memory_order_acquire) == 1;
}

void Notify(bool active) noexcept {
    notified.store(active ? 1 : 0, std::memory_order_release);
}
}
