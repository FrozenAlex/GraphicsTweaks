#include "UI/AdvancedSettingsView.hpp"
#include "assets.hpp"
#include "logging.hpp"
#include "GraphicsTweaksConfig.hpp"
#include "RestoredBloom/ShaderReplacement.hpp"
#include "Passthrough/Passthrough.hpp"

DEFINE_TYPE(GraphicsTweaks::UI, AdvancedSettingsView);

bool GraphicsTweaks::UI::AdvancedSettingsView::get_simpleLitBloom() {
    return getGraphicsTweaksConfig().ExperimentalBloomShaders.GetValue();
}

void GraphicsTweaks::UI::AdvancedSettingsView::set_simpleLitBloom(bool value) {
    getGraphicsTweaksConfig().ExperimentalBloomShaders.SetValue(value);
    GraphicsTweaks::ShaderReplacement::Apply();
}

bool GraphicsTweaks::UI::AdvancedSettingsView::get_experimentalAaOnly() {
    return getGraphicsTweaksConfig().ExperimentalAAOnlyFixes.GetValue();
}

void GraphicsTweaks::UI::AdvancedSettingsView::set_experimentalAaOnly(bool value) {
    getGraphicsTweaksConfig().ExperimentalAAOnlyFixes.SetValue(value, true);
    Passthrough::SetExperimentalAAOnlyEnabled(value);
    INFO("GT experimental AA-only fixes {} (restart game for shader-cache fallback)",
         value ? "enabled" : "disabled");
}

void GraphicsTweaks::UI::AdvancedSettingsView::DidActivate(bool firstActivation, bool addedToHeirarchy, bool screenSystemDisabling)
{
    if (!firstActivation)
        return;

    INFO("AdvancedSettingsView activated");

    BSML::parse_and_construct(Assets::AdvancedSettingsView_bsml, this->get_transform(), this);
    #ifdef HotReload
        fileWatcher->filePath = "/sdcard/bsml/GraphicsTweaks/AdvancedSettingsView.bsml";
    #endif
};
