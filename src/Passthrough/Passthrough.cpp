#include "Passthrough/Passthrough.hpp"
#include "Passthrough/BloomOffDepthAudit.hpp"
#include "Passthrough/BloomOffOutputProbe.hpp"
#include "Passthrough/DistortedWallProbe.hpp"
#include "Passthrough/RenderPolicy.hpp"
#include "Passthrough/SeeThroughState.hpp"
#include "Passthrough/UIAlphaOpacity.hpp"
#include "Passthrough/WallCoreOpacity.hpp"

#include "Effective.hpp"
#include "GlobalNamespace/PauseController.hpp"
#include "PlatformDetector.hpp"
#include "UnityEngine/Material.hpp"
#include "UnityEngine/Resources.hpp"
#include "Utils.hpp"
#include "shared/Passthrough.hpp"
#include "beatsaber-hook/hooking.hpp"
#include "bsml/BSML/MainThreadScheduler.hpp"
#include "logging.hpp"
#include <optional>

namespace GraphicsTweaks::Passthrough {
namespace MainEffectAlpha {
void InstallHooks();
void NotifyBloomProbeSettings(bool bloom, int quality);
void NotifyPausePhase(const char* event, int state);
}

namespace {
void (*refreshCameraDepth)(bool) = nullptr;
std::optional<bool> normalDepth;
bool installed = false;

BloomState CurrentBloom() {
    return {Effective::Bloom(), Effective::BloomQuality()};
}

MAKE_HOOK_MATCH(GT_PauseController_Pause, &GlobalNamespace::PauseController::Pause,
                void, GlobalNamespace::PauseController* self) {
    MainEffectAlpha::NotifyPausePhase("Pause.enter", 1);
    GT_PauseController_Pause(self);
    MainEffectAlpha::NotifyPausePhase("Pause.exit", 1);
}

MAKE_HOOK_MATCH(GT_PauseController_Resume, &GlobalNamespace::PauseController::Resume,
                void, GlobalNamespace::PauseController* self) {
    MainEffectAlpha::NotifyPausePhase("Resume.enter", 2);
    GT_PauseController_Resume(self);
    MainEffectAlpha::NotifyPausePhase("Resume.exit", 0);
}

void InstallIfAvailable() {
    if (installed || !refreshCameraDepth || !SeeThroughState::Discover()) return;
    SetExperimentalAAOnlyEnabled(getGraphicsTweaksConfig().ExperimentalAAOnlyFixes.GetValue());
    INSTALL_HOOK(Logger, GT_PauseController_Pause);
    INSTALL_HOOK(Logger, GT_PauseController_Resume);
    MainEffectAlpha::InstallHooks();
    installed = true;
}

void RefreshVisibility() {
    InstallIfAvailable();
    if (!installed || IsInRender()) return;
    UIAlphaOpacity::NotifyRenderScaleChanged();
    BloomOffDepthAudit::NotifyPassthroughStateChanged();
    if (normalDepth) refreshCameraDepth(CameraDepthRequired(*normalDepth));
    if (!SeeThroughState::IsActive()) {
        WallCoreOpacity::Restore();
        return;
    }
    auto materials = UnityEngine::Resources::FindObjectsOfTypeAll<UnityEngine::Material*>();
    if (materials) OnMaterialsChanged(materials);
}
}

void Initialize(void (*refreshDepth)(bool)) {
    if (!isQuest) return;
    refreshCameraDepth = refreshDepth;
    InstallIfAvailable();
}

bool CameraDepthRequired(bool sceneNeedsDepth) {
    normalDepth = sceneNeedsDepth;
    InstallIfAvailable();
    return CurrentBloom().needsDepth(sceneNeedsDepth, installed && SeeThroughState::IsActive());
}

void OnSceneReinitialized() {
    InstallIfAvailable();
    if (!installed) return;
    UIAlphaOpacity::NotifyRenderScaleChanged();
    BloomOffDepthAudit::NotifySceneReinitialized();
}

void OnRenderScale(float scale) {
    static float previous = 0;
    if (!installed || previous == scale) return;
    previous = scale;
    UIAlphaOpacity::NotifyRenderScaleChanged();
    BloomOffDepthAudit::NotifySceneReinitialized();
}

void OnRenderSettings(int samples, bool displacement) {
    // Keep a current snapshot even if SeeThrough loads after the first scene.
    const auto bloom = CurrentBloom();
    DistortedWallProbe::SetWallQuality(displacement ? Effective::WallQuality() : 0);
    BloomOffDepthAudit::NotifyAppliedMsaaSamples(samples);
    BloomOffDepthAudit::NotifyScreenDisplacement(displacement);
    MainEffectAlpha::NotifyBloomProbeSettings(bloom.enabled, bloom.quality);
    BloomOffOutputProbe::NotifySettings(bloom.enabled, bloom.quality);
    UIAlphaOpacity::Apply(bloom.on());
}

void OnMaterialsChanged(std::span<UnityEngine::Material* const> materials) {
    if (!installed) return;
    if (SeeThroughState::IsActive() && !IsInRender()) WallCoreOpacity::Apply(materials);
    else WallCoreOpacity::Restore();
}

void SetExperimentalAAOnlyEnabled(bool enabled) {
    BloomOffDepthAudit::SetExperimentalAAOnlyEnabled(enabled);
}

// SeeThrough can signal a menu, map-policy or overlay transition without a
// graphics setting change. Re-read current state if the callback was queued.
void GraphicsTweaks_OnSeeThroughPassthroughChanged(int active) noexcept {
    SeeThroughState::Notify(active != 0);
    BSML::MainThreadScheduler::Schedule(RefreshVisibility);
}
}
