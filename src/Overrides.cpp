#include "ConditionalVisibility.hpp"
#include "Effective.hpp"
#include "FPSCounter.hpp"
#include "PlatformDetector.hpp"
#include "Utils.hpp"
#include "main.hpp"
#include "bsml/BSML/MainThreadScheduler.hpp"

namespace GraphicsTweaks::API {
namespace {
Status ready() {
    if (!BSML::MainThreadScheduler::CurrentThreadIsMainThread()) return Status::WrongThread;
    if (!PerformancePreset::customPreset || !PerformancePreset::settingsApplicatorSO) return Status::NotReady;
    return Status::Ok;
}

Status apply(auto update) {
    // Replacing or clearing a layer can reveal values absent from the new patch.
    const auto previous = ConditionalVisibility::Current();
    const auto status = update();
    if (status == Status::Ok) {
        VRRenderingParamsSetup::Reload();
        // The ApplyGraphicSettings hook also reapplies shader replacements.
        PerformancePreset::ApplySettings();
        previous.RefreshChanges();
        FPSCounter::UpdateCounter();
    }
    return status;
}
}

Status GT_GetStateV1(Snapshot* out) {
    if (!out) return Status::InvalidArgument;
    if (auto status = ready(); status != Status::Ok) return status;
    *out = Snapshot{{
        static_cast<double>(Effective::MenuResolution()),
        static_cast<double>(Effective::GameResolution()),
        static_cast<double>(Effective::AntiAliasing()),
        static_cast<double>(Effective::QuestSharpening()),
        static_cast<double>(Effective::MenuRefreshRate()),
        static_cast<double>(Effective::GameRefreshRate()),
        static_cast<double>(Effective::Bloom()),
        static_cast<double>(Effective::ExperimentalBloomShaders()),
        static_cast<double>(Effective::NumShockwaves()),
        static_cast<double>(Effective::BloomQuality()),
        static_cast<double>(Effective::Mirror()),
        static_cast<double>(Effective::SmokeQuality()),
        static_cast<double>(Effective::WallQuality()),
        static_cast<double>(Effective::FpsCounter()),
        static_cast<double>(Effective::FpsCounterAdvanced()),
        static_cast<double>(Effective::MenuFoveatedRenderingLevel()),
        static_cast<double>(Effective::InGameFoveatedRenderingLevel()),
        static_cast<double>(Effective::ColorSpace()),
        static_cast<double>(Effective::CpuPerfLevel()),
        static_cast<double>(Effective::GpuPerfLevel()),
        static_cast<double>(Effective::Burnmarks()),
        static_cast<double>(Effective::MenuShockwaves()),
        static_cast<double>(Effective::GameShockwaves()),
    }, VRRenderingParamsSetup::GetCurrentSceneType() == GlobalNamespace::SceneType::Game,
       IsInRender(), VRRenderingParamsSetup::UsesScreenDisplacement()};
    return Status::Ok;
}

Status GT_SetOverridesV1(Handle* handle, const Override* values, std::uint32_t size) {
    if (!handle || !values || !size || size > count) return Status::InvalidArgument;
    if (auto status = ready(); status != Status::Ok) return status;
    if (IsInRender()) return Status::Rendering;
    return apply([&] { return Effective::layers.set(*handle, {values, size}, GetAvailableRefreshRates()); });
}

Status GT_ClearOverridesV1(Handle handle) {
    if (auto status = ready(); status != Status::Ok) return status;
    if (IsInRender()) return Status::Rendering;
    return apply([&] { return Effective::layers.clear(handle); });
}
}
