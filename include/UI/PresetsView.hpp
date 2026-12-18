#pragma once

#include "bsml/macros.hpp"
#include "bsml/BSML.hpp"
#include "bsml/BSML/Components/Settings/DropdownListSetting.hpp"
#include "bsml/BSML/Components/Settings/ListSetting.hpp"
#include "bsml/BSML/Components/Settings/StringSetting.hpp"
#include "bsml/BSML/ViewControllers/HotReloadViewController.hpp"
#include "bsml/BSML/Components/ClickableText.hpp"
#include "UnityEngine/UI/HorizontalLayoutGroup.hpp"
#include "HMUI/ViewController.hpp"
#include "custom-types/coroutine.hpp"
#include "custom-types/macros.hpp"

#ifdef HotReload
DECLARE_CLASS_CUSTOM(GraphicsTweaks::UI, PresetsView, BSML::HotReloadViewController) {
#else
DECLARE_CLASS_CODEGEN(GraphicsTweaks::UI, PresetsView, HMUI::ViewController) {
#endif

    DECLARE_SIMPLE_DTOR();
    BSML_OPTIONS_LIST_OBJECT(questSharpeningOptions, "Off", "Normal", "Quality");
    DECLARE_BSML_PROPERTY(StringW, questSharpeningValue);
    DECLARE_OVERRIDE_METHOD_MATCH(void, DidActivate, &HMUI::ViewController::DidActivate, bool firstActivation, bool addedToHeirarchy, bool screenSystemDisabling);

};
