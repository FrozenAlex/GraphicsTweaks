#pragma once

#include "bsml/macros.hpp"
#include "bsml/BSML.hpp"
#include "bsml/BSML/Components/Settings/SliderSetting.hpp"
#include "bsml/BSML/Components/Settings/DropdownListSetting.hpp"
#include "bsml/BSML/Components/Settings/ListSetting.hpp"
#include "bsml/BSML/Components/Settings/StringSetting.hpp"
#include "bsml/BSML/ViewControllers/HotReloadViewController.hpp"
#include "bsml/BSML/Components/ClickableText.hpp"
#include "UnityEngine/UI/HorizontalLayoutGroup.hpp"
#include "HMUI/ViewController.hpp"
#include "custom-types/coroutine.hpp"

#ifdef HotReload
DECLARE_CLASS_CUSTOM(GraphicsTweaks::UI, AdvancedSettingsView, BSML::HotReloadViewController) {
#else
DECLARE_CLASS_CODEGEN(GraphicsTweaks::UI, AdvancedSettingsView, HMUI::ViewController) {
#endif

    DECLARE_SIMPLE_DTOR();
    DECLARE_BSML_PROPERTY(bool, simpleLitBloom);
    DECLARE_BSML_PROPERTY(bool, experimentalAaOnly);
    DECLARE_OVERRIDE_METHOD_MATCH(void, DidActivate, &HMUI::ViewController::DidActivate, bool firstActivation, bool addedToHeirarchy, bool screenSystemDisabling);

};
