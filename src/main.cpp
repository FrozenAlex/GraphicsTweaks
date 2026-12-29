#include "main.hpp"
#include "BeatSaber/Settings/QualitySettings.hpp"
#include "BeatSaber/Settings/QuestSettings.hpp"
#include "GlobalNamespace/ConditionalActivation.hpp"
#include "GlobalNamespace/ConditionalMaterialSwitcher.hpp"
#include "GlobalNamespace/DepthTextureController.hpp"
#include "GlobalNamespace/FPSCounterUIController.hpp"
#include "GlobalNamespace/FakeMirrorObjectsInstaller.hpp"
#include "GlobalNamespace/GameplayCoreInstaller.hpp"
#include "GlobalNamespace/MainCamera.hpp"
#include "GlobalNamespace/MainFlowCoordinator.hpp"
#include "GlobalNamespace/MainSystemInit.hpp"
#include "GlobalNamespace/MirrorRendererSO.hpp"
#include "GlobalNamespace/OVRManager.hpp"
#include "GlobalNamespace/OVROverlay.hpp"
#include "GlobalNamespace/OVRPassthroughLayer.hpp"
#include "GlobalNamespace/ObstacleMaterialSetter.hpp"
#include "GlobalNamespace/PerformanceVisualizer.hpp"
#include "GlobalNamespace/PyramidBloomMainEffectSO.hpp"
#include "GlobalNamespace/PyramidBloomRendererSO.hpp"
#include "GlobalNamespace/SaberBurnMarkArea.hpp"
#include "GlobalNamespace/SettingsApplicatorSO.hpp"
#include "GlobalNamespace/ShockwaveEffect.hpp"
#include "UI/GraphicsTweaksFlowCoordinator.hpp"
#include "UnityEngine/Camera.hpp"
#include "UnityEngine/DepthTextureMode.hpp"
#include "UnityEngine/Shader.hpp"
#include "UnityEngine/Rendering/Universal/CameraExtensions.hpp"
#include "UnityEngine/Rendering/Universal/UniversalAdditionalCameraData.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Object.hpp"
#include "UnityEngine/QualitySettings.hpp"
#include "UnityEngine/Renderer.hpp"
#include "UnityEngine/Rendering/CommandBuffer.hpp"
#include "UnityEngine/Resources.hpp"
#include "UnityEngine/Time.hpp"
#include "Zenject/DiContainer.hpp"
#include "_config.hpp"
#include "bsml/BSML.hpp"
#include "bsml/BSML/MainThreadScheduler.hpp"
#include "logging.hpp"
#include <algorithm>
#include <cstddef>
#include "beatsaber-hook/api.hpp"
#include "beatsaber-hook/hooking.hpp"
#include "GlobalNamespace/MainSystemInit.hpp"
#include "GlobalNamespace/SettingsManager.hpp"
#include "GlobalNamespace/MirrorRendererSO.hpp"

#include "GlobalNamespace/SettingsApplicatorSO.hpp"
#include "BeatSaber/Settings/QualitySettings.hpp"
#include "Effective.hpp"
#include "ConditionalVisibility.hpp"
#include "FPSCounter.hpp"
#include "RestoredBloom/ShaderReplacement.hpp"
#include "Passthrough/Passthrough.hpp"

#include "UnityEngine/Graphics.hpp"
#include "PlatformDetector.hpp"
#include "Utils.hpp"

inline modloader::ModInfo modInfo = {
    MOD_ID, VERSION, GIT_COMMIT}; // Stores the ID and version of our mod, and
                                  // is sent to the modloader upon startup

using namespace GraphicsTweaks;

// Called at the early stages of game loading
GT_EXPORT_FUNC void setup(CModInfo &info) {
  info.id = MOD_ID;
  info.version = VERSION;
  info.version_long = GIT_COMMIT;
  modInfo.assign(info);

  INFO("Setting up GraphicsTweaks  config...");
  getGraphicsTweaksConfig().Init(modInfo);

  INFO("Completed setup!");
}

void GraphicsTweaks::PerformancePreset::ApplySettings() {
  bool isMainThread = BSML::MainThreadScheduler::CurrentThreadIsMainThread();
  if (!isMainThread) {
    INFO("Not on main thread, skipping PerformancePreset::ApplySettings");
    return;
  }

  if (GraphicsTweaks::IsInRender()) {
    INFO("Skipping ApplySettings because we are in render state.");
    return;
  }

  auto preset = GraphicsTweaks::PerformancePreset::GetCustomPreset();
  if (!GraphicsTweaks::PerformancePreset::settingsApplicatorSO) {
    return ERROR("Failed to get settingsApplicatorSO!");
  }

  auto settings = BeatSaber::Settings::Settings();
  settings.quality = preset->quality;
  settings.quest = preset->quest;

  GraphicsTweaks::PerformancePreset::settingsApplicatorSO->ApplyGraphicSettings(
      settings, GlobalNamespace::SceneType::Undefined);
}

BeatSaber::Settings::Settings *
GraphicsTweaks::PerformancePreset::GetCustomPreset() {
  // Update the preset with the current settings
  auto preset = GraphicsTweaks::PerformancePreset::customPreset;

  preset->quality.targetFramerate = static_cast<int>(
      GraphicsTweaks::VRRenderingParamsSetup::GetConfiguredRefreshRate());

  // Set the foveated rendering level based on the current settings
  preset->quest.foveatedRenderingGameplay =
      GraphicsTweaks::Effective::InGameFoveatedRenderingLevel();
  preset->quest.foveatedRenderingMenu =
      GraphicsTweaks::Effective::MenuFoveatedRenderingLevel();

  preset->quality.smokeGraphics =
      GraphicsTweaks::Effective::SmokeQuality() > 0;
  preset->quality.maxShockwaveParticles =
      GraphicsTweaks::Effective::NumShockwaves();

  // Burn marks are broken in Quest, so disable them
  preset->quality.burnMarkTrails =
      GraphicsTweaks::Effective::Burnmarks();

  // Handle bloom quality
  int bloomQuality = GraphicsTweaks::Effective::BloomQuality();
  switch (bloomQuality) {
  case 0:
    preset->quality.mainEffect =
        BeatSaber::Settings::QualitySettings::MainEffectOption::Off;
    break;
  case 1:
    preset->quality.mainEffect =
        BeatSaber::Settings::QualitySettings::MainEffectOption::Game;
    break;
  case 2:
    preset->quality.mainEffect =
        BeatSaber::Settings::QualitySettings::MainEffectOption::Game;
    break;
  default:
    preset->quality.mainEffect =
        BeatSaber::Settings::QualitySettings::MainEffectOption::Off;
  }

  auto mirrorQuality = GraphicsTweaks::Effective::Mirror();
  switch (mirrorQuality) {
  case 0:
    preset->quality.mirror =
        BeatSaber::Settings::QualitySettings::MirrorQuality::Off;
    break;
  case 1:
    preset->quality.mirror =
        BeatSaber::Settings::QualitySettings::MirrorQuality::Low;
    break;
  case 2:
    preset->quality.mirror =
        BeatSaber::Settings::QualitySettings::MirrorQuality::Medium;
    break;
  case 3:
    preset->quality.mirror =
        BeatSaber::Settings::QualitySettings::MirrorQuality::High;
    break;
  default:
    preset->quality.mirror =
        BeatSaber::Settings::QualitySettings::MirrorQuality::Off;
  }

  auto wallQuality = GraphicsTweaks::Effective::WallQuality();
  switch (wallQuality) {
  case 0:
    preset->quality.obstacles =
        BeatSaber::Settings::QualitySettings::ObstacleQuality::Low;
    break;
  case 1:
    preset->quality.obstacles =
        BeatSaber::Settings::QualitySettings::ObstacleQuality::Medium;
    break;
  case 2:
    preset->quality.obstacles =
        BeatSaber::Settings::QualitySettings::ObstacleQuality::High;
    break;
  default:
    preset->quality.obstacles =
        BeatSaber::Settings::QualitySettings::ObstacleQuality::Low;
  }

  const bool distortionsUsed = GraphicsTweaks::VRRenderingParamsSetup::UsesScreenDisplacement();

  // Wall pools select their material and layer before gameplay becomes active.
  // Keep this shared capability enabled for all configured effects; the renderer
  // feature gates actual passes and intermediate color by the current scene.
  preset->quality.screenDisplacementEffects = !GraphicsTweaks::isQuest1
      && (wallQuality == 2 || GraphicsTweaks::Effective::MenuShockwaves()
          || (GraphicsTweaks::Effective::GameShockwaves()
              && GraphicsTweaks::Effective::NumShockwaves() > 0));
  
  // URP uses one sample for Off; the mod stores 1/2/4 for 2x/4x/8x.
  const int samples = distortionsUsed ? 0 : GraphicsTweaks::Effective::AntiAliasing() * 2;
  preset->quality.antiAliasingLevel = samples == 0 ? 1 : samples;

  return GraphicsTweaks::PerformancePreset::customPreset;
}

// Sabers burn marks
MAKE_HOOK_MATCH(MainSystemInit_Init, &GlobalNamespace::MainSystemInit::Init,
                void, GlobalNamespace::MainSystemInit *self,
                ::GlobalNamespace::SettingsApplicatorSO *settingsApplicator) {
  INFO("MainSystemInit_Init hook called!");
  MainSystemInit_Init(self, settingsApplicator);

  // Save the settings applicator
  GraphicsTweaks::PerformancePreset::settingsApplicatorSO = settingsApplicator;
  auto preset = BeatSaber::Settings::Settings();
  preset.quality = self->_settingsManager->settings.quality;
  preset.quest = self->_settingsManager->settings.quest;

  GraphicsTweaks::PerformancePreset::customPreset =
      &self->_settingsManager->settings;

  GraphicsTweaks::PerformancePreset::ApplySettings();
}

namespace {
// Walls and menu shockwaves only sample screen color. Gameplay shockwaves
// use depth-aware distortion; high-quality smoke uses soft-particle depth.
bool RequiresCameraDepth(const BeatSaber::Settings::Settings& settings) {
  const bool highQualitySmoke = settings.quality.smokeGraphics
      && GraphicsTweaks::Effective::SmokeQuality() > 1;
  const bool gameplayShockwaves = settings.quality.screenDisplacementEffects
      && GraphicsTweaks::Effective::GameShockwaves()
      && GraphicsTweaks::Effective::NumShockwaves() > 0
      && GraphicsTweaks::VRRenderingParamsSetup::GetCurrentSceneType() == GlobalNamespace::SceneType::Game;
  return Passthrough::CameraDepthRequired(highQualitySmoke || gameplayShockwaves);
}

void ApplyCameraDepth(GlobalNamespace::DepthTextureController* controller, bool needsDepth) {
  if (!controller) return;
  auto camera = controller->GetComponent<UnityEngine::Camera*>();
  if (!camera) return;
  camera->set_depthTextureMode(needsDepth ? UnityEngine::DepthTextureMode::Depth : UnityEngine::DepthTextureMode::None);
  auto cameraData = UnityEngine::Rendering::Universal::CameraExtensions::GetUniversalAdditionalCameraData(camera);
  if (cameraData) cameraData->set_requiresDepthTexture(needsDepth);
  if (needsDepth) UnityEngine::Shader::EnableKeyword("DEPTH_TEXTURE_ENABLED");
  else UnityEngine::Shader::DisableKeyword("DEPTH_TEXTURE_ENABLED");
}

void RefreshCameraDepth(bool needsDepth) {
  for (auto controller : UnityEngine::Object::FindObjectsOfType<GlobalNamespace::DepthTextureController*>(true)) {
    ApplyCameraDepth(controller, needsDepth);
  }
}
}

MAKE_HOOK_MATCH(DepthTextureController_Init,
                &GlobalNamespace::DepthTextureController::Init, void,
                GlobalNamespace::DepthTextureController* self,
                GlobalNamespace::SettingsManager* settingsManager) {
  DepthTextureController_Init(self, settingsManager);
  if (GraphicsTweaks::IsInRender()) return;
  ApplyCameraDepth(self, RequiresCameraDepth(settingsManager->settings));
}

MAKE_HOOK_MATCH(SettingsApplicatorSO_ApplyGraphicSettings,
                &GlobalNamespace::SettingsApplicatorSO::ApplyGraphicSettings,
                void, GlobalNamespace::SettingsApplicatorSO *self,
                by_ref<const BeatSaber::Settings::Settings> settings,
                GlobalNamespace::SceneType sceneType) {
  INFO("SettingsApplicatorSO_ApplyGraphicSettings hook called!");
  SettingsApplicatorSO_ApplyGraphicSettings(self, settings, sceneType);

  if (GraphicsTweaks::IsInRender()) {
    INFO("Skipping SettingsApplicatorSO_ApplyGraphicSettings because we are in render state.");
    return;
  }

  // The game writes its own URP scale above; restore the configured scene scale
  // before rendering can use it, including settings reapplied without a scene change.
  GraphicsTweaks::VRRenderingParamsSetup::ApplyResolutionScale(sceneType);

  // DepthTextureController sets a per-camera override only during injection.
  // Keep it in sync when settings change, otherwise URP keeps copying depth
  // through intermediate targets even after smoke and distortion are disabled.
  const bool needsDepth = RequiresCameraDepth(*settings);
  RefreshCameraDepth(needsDepth);

  const bool distortionsUsed = GraphicsTweaks::VRRenderingParamsSetup::UsesScreenDisplacement();

  const int samples = distortionsUsed ? 0 : Effective::AntiAliasing() * 2;
  UnityEngine::QualitySettings::set_antiAliasing(samples);
  Passthrough::OnRenderSettings(samples, distortionsUsed);
  GraphicsTweaks::ShaderReplacement::Apply();
}

ConditionalVisibility ConditionalVisibility::Current() {
  return {!Effective::Bloom(), Effective::SmokeQuality() > 0, Effective::Burnmarks()};
}

void ConditionalVisibility::RefreshChanges() const {
  const auto current = Current();
  if (current == *this || GraphicsTweaks::IsInRender()) return;

  // Include disabled scene objects so a later override can turn them back on.
  using GlobalNamespace::ConditionalActivation;
  for (UnityW<ConditionalActivation> activation : UnityEngine::Object::FindObjectsOfType<ConditionalActivation*>(true)) {
    if (!activation) continue;
    auto object = activation->get_gameObject();
    std::string name = object->get_name();
    auto active = current.ForObject(name);
    if (active && active != ForObject(name)) object->SetActive(*active);
  }
}

MAKE_HOOK_MATCH(ConditionalActivation_Awake,
                &GlobalNamespace::ConditionalActivation::Awake, void,
                GlobalNamespace::ConditionalActivation *self) {
  auto object = self->get_gameObject();
  std::string name = object->get_name();
  if (name != "SaberBurnMarksArea" && GraphicsTweaks::IsInRender()) return;
  if (auto active = ConditionalVisibility::Current().ForObject(name)) object->SetActive(*active);
}

// BURNMARK STUFF ////
MAKE_HOOK_MATCH(SaberBurnmarkArea_LateUpdate,
                &GlobalNamespace::SaberBurnMarkArea::LateUpdate, void,
                GlobalNamespace::SaberBurnMarkArea *self) {
                  
  if (!self->_sabers || self->_sabers.size() == 0) {
    return;
  }

  //   DEBUG("SaberBurnmarkArea_LateUpdate");
  SaberBurnmarkArea_LateUpdate(self);

  // Prevent processing if burnmarks are disabled
  bool isEnabled = GraphicsTweaks::Effective::Burnmarks();
  if (!isEnabled) {return;}

  // The game's LateUpdate performs the fade/blit and updates the render material.
};

//////////////////////

// MAKE_HOOK_MATCH(PyramidBloom_PreRender,
// &GlobalNamespace::PyramidBloomMainEffectSO::PreRender, void,
// GlobalNamespace::PyramidBloomMainEffectSO* self) {
//     // self->____bloomIntensity = 0.1f;
//     // self->____baseColorBoost = 1.0f;
//     // self->____baseColorBoostThreshold = 0.0f;
//     PyramidBloom_PreRender(self);
// };

// MAKE_HOOK_MATCH(
//     PyramidBloomRendererSO_RenderBloom,
//     static_cast<void (GlobalNamespace::PyramidBloomRendererSO::*)(
//         ::UnityEngine::RenderTexture*, ::UnityEngine::RenderTexture*,
//         float_t, float_t, float_t, float_t, bool , bool, float_t, float_t,
//         float_t, float_t , ::GlobalNamespace::__PyramidBloomRendererSO__Pass
//         ,
//         ::GlobalNamespace::__PyramidBloomRendererSO__Pass ,
//         ::GlobalNamespace::__PyramidBloomRendererSO__Pass ,
//         ::GlobalNamespace::__PyramidBloomRendererSO__Pass , bool , bool

//     )>(&GlobalNamespace::PyramidBloomRendererSO::RenderBloom),
//     void,
//     GlobalNamespace::PyramidBloomRendererSO* self,
//     ::UnityEngine::RenderTexture* src, ::UnityEngine::RenderTexture* dest,
//     float_t radius, float_t intensity, float_t autoExposureLimit, float_t
//     downIntensityOffset, bool uniformPyramidWeights, bool
//     downsampleOnFirstPass, float_t pyramidWeightsParam, float_t alphaWeights,
//     float_t firstUpsampleBrightness, float_t finalUpsampleBrightness,
//     ::GlobalNamespace::__PyramidBloomRendererSO__Pass preFilterPass,
//     ::GlobalNamespace::__PyramidBloomRendererSO__Pass downsamplePass,
//     ::GlobalNamespace::__PyramidBloomRendererSO__Pass upsamplePass,
//     ::GlobalNamespace::__PyramidBloomRendererSO__Pass finalUpsamplePass, bool
//     legacyAutoExposure, bool isScreenspaceEffect
// ) {
//     // DEBUG("PyramidBloomRendererSO_RenderBloom hook called!");
//     // DEBUG("radius: {}", radius);
//     // DEBUG("intensity: {}", intensity);
//     // DEBUG("autoExposureLimit: {}", autoExposureLimit);
//     // DEBUG("downIntensityOffset: {}", downIntensityOffset);
//     // DEBUG("uniformPyramidWeights: {}", uniformPyramidWeights);
//     // DEBUG("downsampleOnFirstPass: {}", downsampleOnFirstPass);
//     // DEBUG("pyramidWeightsParam: {}", pyramidWeightsParam);
//     // DEBUG("alphaWeights: {}", alphaWeights);
//     // DEBUG("firstUpsampleBrightness: {}", firstUpsampleBrightness);
//     // DEBUG("finalUpsampleBrightness: {}", finalUpsampleBrightness);
//     // DEBUG("legacyAutoExposure: {}", legacyAutoExposure);
//     // DEBUG("isScreenspaceEffect: {}", isScreenspaceEffect);

//     if (isScreenspaceEffect) {
//         // firstUpsampleBrightness = 1.0f;
//         // finalUpsampleBrightness = 1.0f;
//         intensity = 0.00001f;
//     }
//     // ;
//     self->____material->SetFloat(self->getStaticF__combineSrcID(),
//     intensity); PyramidBloomRendererSO_RenderBloom(self, src, dest, radius,
//     intensity, autoExposureLimit, downIntensityOffset, uniformPyramidWeights,
//     downsampleOnFirstPass, pyramidWeightsParam, alphaWeights,
//     firstUpsampleBrightness, finalUpsampleBrightness, preFilterPass,
//     downsamplePass, upsamplePass, finalUpsamplePass, legacyAutoExposure,
//     isScreenspaceEffect);
// };

MAKE_HOOK_MATCH(GameplayCoreInstaller_InstallBindings,
                &GlobalNamespace::GameplayCoreInstaller::InstallBindings, void,
                GlobalNamespace::GameplayCoreInstaller *self) {
  DEBUG("GameplayCoreInstaller_InstallBindings hook called!");
  using namespace GlobalNamespace;
  using namespace UnityEngine;

  GameplayCoreInstaller_InstallBindings(self);

  bool isInRender = GraphicsTweaks::IsInRender();

  if (isInRender) {
    DEBUG("In render, skipping FPS counter installation");

    // Disable the Advanced FPS counter if it's enabled
    auto counter =  GraphicsTweaks::FPSCounter::counter;
    if (counter) {
      counter->SetActive(false);
    }
    return;
  }

  if (GraphicsTweaks::Effective::FpsCounter()) {
    auto controllers = Resources::FindObjectsOfTypeAll<FPSCounterUIController *>();
    if (!controllers || !controllers.size() || !controllers[0]) return;
    // Start waits on the injected GameScenesManager before enabling the counter.
    auto controller = Object::Instantiate(controllers[0]);
    self->get_Container()->QueueForInject(controller);
  }
}

MAKE_HOOK_MATCH(MainFlowCoordinator_DidActivate,
                &GlobalNamespace::MainFlowCoordinator::DidActivate, void,
                GlobalNamespace::MainFlowCoordinator *self,
                bool firstActivation, bool addedToHierarchy,
                bool screenSystemEnabling) {
  MainFlowCoordinator_DidActivate(self, firstActivation, addedToHierarchy,
                                  screenSystemEnabling);
  DEBUG("MainFlowCoordinator_DidActivate");
  GraphicsTweaks::ShaderReplacement::Apply();

  GraphicsTweaks::FPSCounter::UpdateCounter();
}

// Called later on in the game loading - a good time to install function hooks
GT_EXPORT_FUNC void load() {
  INFO("Loading GraphicsTweaks...");
  i2c::functions::initialize();
  custom_types::Register::AutoRegister();
  BSML::Init();

  DEBUG("Checking platform...");
  GraphicsTweaks::DetectPlatform();

  // Force Quest 1 for testing
  // GraphicsTweaks::isQuest1 = true;

  if (GraphicsTweaks::isQuest1) {
    INFO("Detected Quest 1! Hi!!");
  }

  DEBUG("Model: {}", GraphicsTweaks::model);
  DEBUG("Brand: {}", GraphicsTweaks::brand);

  INFO("Installing hooks...");
  INSTALL_HOOK(Logger, MainSystemInit_Init);
  INSTALL_HOOK(Logger, ConditionalActivation_Awake);
  INSTALL_HOOK(Logger, DepthTextureController_Init);
  // INSTALL_HOOK(Logger,
  // GraphicsSettingsHandler_TryGetCurrentPerformancePreset);
  INSTALL_HOOK(Logger, SettingsApplicatorSO_ApplyGraphicSettings);
  INSTALL_HOOK(Logger, GameplayCoreInstaller_InstallBindings);
  INSTALL_HOOK(Logger, MainFlowCoordinator_DidActivate);

  // Debugging hooks
  // INSTALL_HOOK(Logger, PyramidBloom_PreRender);
  // INSTALL_HOOK(Logger, PyramidBloomRendererSO_RenderBloom);

  // Burnmark hooks
  INSTALL_HOOK(Logger, SaberBurnmarkArea_LateUpdate);

  GraphicsTweaks::Hooks::VRRenderingParamsSetup();
  GraphicsTweaks::Hooks::ScreenDisplacement();
  GraphicsTweaks::Hooks::GraphyFps();
  Passthrough::Initialize(RefreshCameraDepth);
  GraphicsTweaks::ShaderReplacement::InstallHooks();

  INFO("Installed all hooks!");
  BSML::Register::RegisterMainMenu<
      GraphicsTweaks::UI::GraphicsTweaksFlowCoordinator *>(
      "<color=#D1ACFF>Graphics Tweaks", "Tweak your graphics");
  INFO("GraphicsTweaks loaded!");
}
