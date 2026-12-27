#include "main.hpp"
#include "Effective.hpp"

#include "GlobalNamespace/OVRManager.hpp"
#include "GlobalNamespace/OVRPlugin.hpp"
#include "GlobalNamespace/VRRenderingParamsSetup.hpp"
#include "GlobalNamespace/QuestSettingsApplicatorSO.hpp"
#include "GlobalNamespace/MenuShockwave.hpp"
#include "UnityEngine/Mathf.hpp"
#include "UnityEngine/Resources.hpp"
#include "GlobalNamespace/ShockwaveEffect.hpp"
#include "UnityEngine/Rendering/GraphicsSettings.hpp"
#include "UnityEngine/Rendering/Universal/UniversalRenderPipelineAsset.hpp"
#include "logging.hpp"
#include "bsml/BSML/MainThreadScheduler.hpp"
#include "UnityEngine/QualitySettings.hpp"
#include "beatsaber-hook/hooking.hpp"
#include "PlatformDetector.hpp"
#include "Utils.hpp"
using namespace GlobalNamespace;

safe_ptr<GlobalNamespace::VRRenderingParamsSetup*> vrRenderingParamsSetup;

namespace {
    GlobalNamespace::SceneType currentSceneType = GlobalNamespace::SceneType::Menu;

    void ApplySharpening() {
        if (!GraphicsTweaks::isQuest || GraphicsTweaks::IsInRender()) return;

        // Quality selects Meta's compositor Super Resolution without a URP pass.
        auto sharpenType = OVRPlugin_LayerSharpenType::None;
        switch (GraphicsTweaks::Effective::QuestSharpening()) {
            case 1: sharpenType = OVRPlugin_LayerSharpenType::Normal; break;
            case 2: sharpenType = OVRPlugin_LayerSharpenType::Quality; break;
        }
        if (!OVRPlugin::SetEyeBufferSharpenType(sharpenType)) {
            WARNING("Quest sharpening request was rejected by OVRPlugin.");
        }
    }

    void ApplyFoveation(GlobalNamespace::SceneType sceneType) {
        if (GraphicsTweaks::IsInRender()) return;
        if (sceneType != GlobalNamespace::SceneType::Undefined) currentSceneType = sceneType;
        if (!OVRManager::get_fixedFoveatedRenderingSupported()) return;

        auto level = currentSceneType == GlobalNamespace::SceneType::Game
            ? GraphicsTweaks::Effective::InGameFoveatedRenderingLevel()
            : GraphicsTweaks::Effective::MenuFoveatedRenderingLevel();

        // These APIs route to the active XR backend. The legacy fixed-level
        // setter bypasses the OpenXR feature; dynamic mode varies the selected level.
        OVRManager::set_useDynamicFoveatedRendering(false);
        OVRManager::set_foveatedRenderingLevel(level);
    }
}

GlobalNamespace::SceneType GraphicsTweaks::VRRenderingParamsSetup::GetCurrentSceneType() {
    return currentSceneType;
}

bool GraphicsTweaks::VRRenderingParamsSetup::UsesScreenDisplacement() {
    if (GraphicsTweaks::isQuest1) return false;
    if (currentSceneType == GlobalNamespace::SceneType::Game) {
        return GraphicsTweaks::Effective::WallQuality() == 2
            || (GraphicsTweaks::Effective::GameShockwaves() && GraphicsTweaks::Effective::NumShockwaves() > 0);
    }
    return currentSceneType == GlobalNamespace::SceneType::Menu && GraphicsTweaks::Effective::MenuShockwaves();
}

float GraphicsTweaks::VRRenderingParamsSetup::GetConfiguredRefreshRate(GlobalNamespace::SceneType sceneType) {
    if (sceneType != GlobalNamespace::SceneType::Undefined) currentSceneType = sceneType;
    // Check if our (default) refresh rate has been set.
    auto maxRefreshRate = GraphicsTweaks::predefinedRefreshRates.empty()
        ? UnityEngine::Mathf::Max(OVRPlugin::get_systemDisplayFrequenciesAvailable())
        : GraphicsTweaks::predefinedRefreshRates.back();
    auto defaultRefreshRate = GraphicsTweaks::model == "Quest 3" ? 120.0f : maxRefreshRate;

    float rate = currentSceneType == GlobalNamespace::SceneType::Game
        ? GraphicsTweaks::Effective::GameRefreshRate() : GraphicsTweaks::Effective::MenuRefreshRate();
    return rate == -1 ? defaultRefreshRate : std::min(rate, maxRefreshRate);
}


MAKE_HOOK_MATCH(
    QuestSettingsApplicatorSO_ApplyGraphicSettings,
    &GlobalNamespace::QuestSettingsApplicatorSO::ApplyGraphicSettings,
    void,
    GlobalNamespace::QuestSettingsApplicatorSO* self,
    by_ref<const BeatSaber::Settings::Settings> settings,
    GlobalNamespace::SceneType sceneType
) {
    QuestSettingsApplicatorSO_ApplyGraphicSettings(self, settings, sceneType);
    // Quest applies foveation after the base graphics-settings method returns.
    ApplyFoveation(sceneType);
    ApplySharpening();
}

MAKE_HOOK_MATCH(
    VRRenderingParamsSetup_OnEnable,
    &GlobalNamespace::VRRenderingParamsSetup::OnEnable,
    void,
    GlobalNamespace::VRRenderingParamsSetup* self
) {
    vrRenderingParamsSetup = self;

    GraphicsTweaks::VRRenderingParamsSetup::Reload();
    // Reload records the new scene before constructing its FPS preset.
    if (GraphicsTweaks::PerformancePreset::customPreset) {
        GraphicsTweaks::PerformancePreset::ApplySettings();
    }
}

::GlobalNamespace::OVRPlugin_ProcessorPerformanceLevel getPerfLevel(int level) {
    switch (level) {
        case 0:
            return ::GlobalNamespace::OVRPlugin_ProcessorPerformanceLevel::PowerSavings;
        case 1:
            return ::GlobalNamespace::OVRPlugin_ProcessorPerformanceLevel::SustainedLow;
        case 2:
            return ::GlobalNamespace::OVRPlugin_ProcessorPerformanceLevel::SustainedHigh;
        case 3:
            return ::GlobalNamespace::OVRPlugin_ProcessorPerformanceLevel::Boost;
        default:
            return ::GlobalNamespace::OVRPlugin_ProcessorPerformanceLevel::SustainedHigh;
    }
}

void GraphicsTweaks::VRRenderingParamsSetup::ApplyResolutionScale(GlobalNamespace::SceneType sceneType) {
    if (GraphicsTweaks::IsInRender()) return;

    // Undefined is used when changing settings without changing scenes.
    if (sceneType != GlobalNamespace::SceneType::Undefined) currentSceneType = sceneType;
    float scale = currentSceneType == GlobalNamespace::SceneType::Game
        ? GraphicsTweaks::Effective::GameResolution()
        : GraphicsTweaks::Effective::MenuResolution();
    if (scale == 0) scale = 1;

    // URP reapplies this field to XR render targets when it prepares each camera.
    auto pipeline = UnityEngine::Rendering::GraphicsSettings::get_currentRenderPipeline()
        .try_cast<UnityEngine::Rendering::Universal::UniversalRenderPipelineAsset>();
    if (pipeline) pipeline->m_RenderScale = scale;
}

void GraphicsTweaks::VRRenderingParamsSetup::Reload(std::optional<float> vrResolutionScale) {
    using namespace GlobalNamespace;
    using namespace UnityEngine;

    if (GraphicsTweaks::IsInRender()) {
        INFO("Skipping VRRenderingParamsSetup::Reload because we are in render state.");
        return;
    }

    if (!vrRenderingParamsSetup) return;
    GlobalNamespace::SceneType sceneType = vrRenderingParamsSetup->____sceneType;

    ApplyResolutionScale(sceneType);

    const bool distortionsUsed = UsesScreenDisplacement();

    auto aaValue = distortionsUsed ? 0 : GraphicsTweaks::Effective::AntiAliasing()*2;
    if (QualitySettings::get_antiAliasing() != aaValue) {
        UnityEngine::QualitySettings::set_antiAliasing(aaValue);
    }

    // Apply device performance settings after scene initialization.
    BSML::MainThreadScheduler::ScheduleNextFrame([]() {
        if (!vrRenderingParamsSetup) return;
        GlobalNamespace::SceneType sceneType = vrRenderingParamsSetup->____sceneType;

        ApplyFoveation(sceneType);
        ApplySharpening();

        OVRPlugin::SetClientColorDesc(GraphicsTweaks::Effective::ColorSpace());

        // Set our CPU/GPU levels. (we subtract 1 because the game uses 0-indexed values)
        OVRPlugin::set_suggestedCpuPerfLevel(getPerfLevel(GraphicsTweaks::Effective::CpuPerfLevel()));
        OVRPlugin::set_suggestedGpuPerfLevel(getPerfLevel(GraphicsTweaks::Effective::GpuPerfLevel()));

        // The game validates against its advertised list; keep this request for
        // the additional refresh rates offered by GraphicsTweaks.
        OVRPlugin::set_systemDisplayFrequency(GetConfiguredRefreshRate(sceneType));

        // Handle shockwaves.
        auto shockwaveValue = sceneType == GlobalNamespace::SceneType::Game ? GraphicsTweaks::Effective::GameShockwaves() : GraphicsTweaks::Effective::MenuShockwaves();
        auto shockwaveEffectElements = UnityEngine::Resources::FindObjectsOfTypeAll<GlobalNamespace::ShockwaveEffect*>();
        for (UnityW<GlobalNamespace::ShockwaveEffect> shockwaveElement : shockwaveEffectElements) {
            if (shockwaveElement) shockwaveElement->set_enabled(shockwaveValue);
        }

        if (!isQuest1) {
            // Game specific shockwaves.
            if (sceneType == GlobalNamespace::SceneType::Game) {
                auto shockwaveEffectElements = UnityEngine::Resources::FindObjectsOfTypeAll<GlobalNamespace::ShockwaveEffect*>();
                for (UnityW<GlobalNamespace::ShockwaveEffect> shockwaveElement : shockwaveEffectElements) {
                    if (shockwaveElement) {
                        shockwaveElement->set_enabled(shockwaveValue);
                    }
                }
            }

            // Menu specific shockwaves.
            if (sceneType == GlobalNamespace::SceneType::Menu) {
                auto shockwaveEffectElements = UnityEngine::Resources::FindObjectsOfTypeAll<GlobalNamespace::MenuShockwave*>();
                for (UnityW<GlobalNamespace::MenuShockwave> shockwaveElement : shockwaveEffectElements) {
                    if (shockwaveElement) {
                        shockwaveElement->set_enabled(shockwaveValue);
                    }
                }
            }    
        }
        
    });
}

void GraphicsTweaks::Hooks::VRRenderingParamsSetup() {
    INSTALL_HOOK(Logger, VRRenderingParamsSetup_OnEnable);
    INSTALL_HOOK(Logger, QuestSettingsApplicatorSO_ApplyGraphicSettings);
}
