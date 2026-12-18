#pragma once
#include "GraphicsTweaksConfig.hpp"
#include "OverrideLayers.hpp"

namespace GraphicsTweaks::Effective {
inline API::Layers layers;
inline float MenuResolution() { return layers.get(API::Field::MenuResolution, getGraphicsTweaksConfig().MenuResolution.GetValue()); }
inline float GameResolution() { return layers.get(API::Field::GameResolution, getGraphicsTweaksConfig().GameResolution.GetValue()); }
inline int AntiAliasing() { return layers.get(API::Field::AntiAliasing, getGraphicsTweaksConfig().AntiAliasing.GetValue()); }
inline int QuestSharpening() { return layers.get(API::Field::QuestSharpening, getGraphicsTweaksConfig().QuestSharpening.GetValue()); }
inline float MenuRefreshRate() { return layers.get(API::Field::MenuRefreshRate, getGraphicsTweaksConfig().MenuRefreshRate.GetValue()); }
inline float GameRefreshRate() { return layers.get(API::Field::GameRefreshRate, getGraphicsTweaksConfig().GameRefreshRate.GetValue()); }
inline bool Bloom() { return layers.get(API::Field::Bloom, getGraphicsTweaksConfig().Bloom.GetValue()); }
inline bool ExperimentalBloomShaders() { return layers.get(API::Field::ExperimentalBloomShaders, getGraphicsTweaksConfig().ExperimentalBloomShaders.GetValue()); }
inline int NumShockwaves() { return layers.get(API::Field::NumShockwaves, getGraphicsTweaksConfig().NumShockwaves.GetValue()); }
inline int BloomQuality() { return layers.get(API::Field::BloomQuality, getGraphicsTweaksConfig().BloomQuality.GetValue()); }
inline int Mirror() { return layers.get(API::Field::Mirror, getGraphicsTweaksConfig().Mirror.GetValue()); }
inline int SmokeQuality() { return layers.get(API::Field::SmokeQuality, getGraphicsTweaksConfig().SmokeQuality.GetValue()); }
inline int WallQuality() { return layers.get(API::Field::WallQuality, getGraphicsTweaksConfig().WallQuality.GetValue()); }
inline bool FpsCounter() { return layers.get(API::Field::FpsCounter, getGraphicsTweaksConfig().FpsCounter.GetValue()); }
inline bool FpsCounterAdvanced() { return layers.get(API::Field::FpsCounterAdvanced, getGraphicsTweaksConfig().FpsCounterAdvanced.GetValue()); }
inline int MenuFoveatedRenderingLevel() { return layers.get(API::Field::MenuFoveatedRenderingLevel, getGraphicsTweaksConfig().MenuFoveatedRenderingLevel.GetValue()); }
inline int InGameFoveatedRenderingLevel() { return layers.get(API::Field::InGameFoveatedRenderingLevel, getGraphicsTweaksConfig().InGameFoveatedRenderingLevel.GetValue()); }
inline int ColorSpace() { return layers.get(API::Field::ColorSpace, getGraphicsTweaksConfig().ColorSpace.GetValue()); }
inline int CpuPerfLevel() { return layers.get(API::Field::CpuPerfLevel, getGraphicsTweaksConfig().CpuPerfLevel.GetValue()); }
inline int GpuPerfLevel() { return layers.get(API::Field::GpuPerfLevel, getGraphicsTweaksConfig().GpuPerfLevel.GetValue()); }
inline bool Burnmarks() { return layers.get(API::Field::Burnmarks, getGraphicsTweaksConfig().Burnmarks.GetValue()); }
inline bool MenuShockwaves() { return layers.get(API::Field::MenuShockwaves, getGraphicsTweaksConfig().MenuShockwaves.GetValue()); }
inline bool GameShockwaves() { return layers.get(API::Field::GameShockwaves, getGraphicsTweaksConfig().GameShockwaves.GetValue()); }
}
