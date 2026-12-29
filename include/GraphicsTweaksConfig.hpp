#pragma once

#include "config-utils/config-utils.hpp"

DECLARE_CONFIG(GraphicsTweaksConfig) {
    CONFIG_VALUE(DynamicResolution, bool, "Dynamic Resolution", false);
    CONFIG_VALUE(MenuResolution, float, "Menu Resolution", 1);
    CONFIG_VALUE(GameResolution, float, "Game Resolution", 1);
    CONFIG_VALUE(AntiAliasing, int, "Anti Aliasing", 0); // 0 = Off, 1 = 2x, 2 = 4x
    CONFIG_VALUE(ExperimentalAAOnlyFixes, bool, "Experimental AA-only fixes", false);
    CONFIG_VALUE(QuestSharpening, int, "Quest Sharpening", 0); // 0 = Off, 1 = Normal, 2 = Quality (Super Resolution)
    CONFIG_VALUE(MenuRefreshRate, float, "Menu Refresh Rate", -1); // We don't know the Refresh Rate, at this time.
    CONFIG_VALUE(GameRefreshRate, float, "Game Refresh Rate", -1); // We don't know the Refresh Rate, at this time.
    CONFIG_VALUE(Bloom, bool, "Bloom", false);
    CONFIG_VALUE(ExperimentalBloomShaders, bool, "Experimental Bloom Shaders", true);
    CONFIG_VALUE(NumShockwaves, int, "NumShockwaves", 0);
    CONFIG_VALUE(BloomQuality, int, "BloomQuality", 0); // 0 = Low Quality, 1 = High Quality
    CONFIG_VALUE(Mirror, int, "Mirror", 1); // 0 = Off, 1 = Low, 2 = Medium, 3 = High
    CONFIG_VALUE(SmokeQuality, int, "SmokeQuality", 1); // 0 = Off, 1 = Low, 2 = High
    CONFIG_VALUE(WallQuality, int, "WallQuality", 1); // 0 = Transparent, 1 = Textured, 2 = Distorted
    CONFIG_VALUE(FpsCounter, bool, "FpsCounter", true);
    CONFIG_VALUE(FpsCounterAdvanced, bool, "FpsCounterAdvanced", false);
    CONFIG_VALUE(MenuFoveatedRenderingLevel, int, "MenuFoveatedRenderingLevel", 0);
    CONFIG_VALUE(InGameFoveatedRenderingLevel, int, "InGameFoveatedRenderingLevel", 4);
    CONFIG_VALUE(ColorSpace, int, "ColorSpace", 6); // 0 = Unknown, 1 = Unmanaged, 2 = Rec_2020, 3 = Rec_709, 4 = Rift_CV1, 5 = Rift_S, 6 = Quest, 7 = P3, 8 = Adobe_RGB
    CONFIG_VALUE(CpuPerfLevel, int, "CpuPerfLevel", 1); // 0 = Low, 1 = SustainedLow, 2 = SustainedHigh
    CONFIG_VALUE(GpuPerfLevel, int, "GpuPerfLevel", 2); // 0 = Low, 1 = SustainedLow, 2 = SustainedHigh
    CONFIG_VALUE(Burnmarks, bool, "Burnmarks", true);
    CONFIG_VALUE(MenuShockwaves, bool, "MenuShockwaves", false);
    CONFIG_VALUE(GameShockwaves, bool, "GameShockwaves", false);
    CONFIG_VALUE(UsedGraphicsPresetBefore, bool, "UsedGraphicsPresetBefore", false);
};
