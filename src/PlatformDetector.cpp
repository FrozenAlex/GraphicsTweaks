#include "PlatformDetector.hpp"
#include "GlobalNamespace/OVRPlugin.hpp"
#include "UnityEngine/Screen.hpp"
#include "UnityEngine/XR/XRSettings.hpp"
#include <algorithm>
#include <cmath>
#include <set>
#include <sys/system_properties.h>
#include "logging.hpp"
#include <string>

static std::string Quest1Model = "Quest";

namespace GraphicsTweaks {
    bool isQuest = false;
    bool isQuest1 = false;
    bool checkedPlatform = false;
    std::string model = "Unknown";
    std::string brand = "Unknown";
    std::vector<float> predefinedRefreshRates;
    
    static bool IsPhone() {
        return !isQuest && !UnityEngine::XR::XRSettings::get_isDeviceActive();
    }

    std::vector<float> GetAvailableRefreshRates() {
        if (!predefinedRefreshRates.empty()) return predefinedRefreshRates;
        // Phones have no OVR frequencies. Unity reports each display mode separately.
        if (IsPhone()) {
            std::set<float> rates;
            auto add = [&](const UnityEngine::Resolution& mode) {
                const auto hz = mode.m_RefreshRate;
                if (hz.denominator && hz.numerator >= hz.denominator)
                    rates.insert(std::round(static_cast<float>(hz.numerator) / hz.denominator));
            };
            if (auto modes = UnityEngine::Screen::get_resolutions())
                for (const auto& mode : modes) add(mode);
            if (rates.empty()) add(UnityEngine::Screen::get_currentResolution());
            if (rates.empty()) return {60.0f};
            return {rates.begin(), rates.end()};
        }
        auto rates = GlobalNamespace::OVRPlugin::get_systemDisplayFrequenciesAvailable();
        if (!rates || !rates.size()) return {};
        return {rates.begin(), rates.end()};
    }

    float ResolveRefreshRate(float requested) {
        const auto rates = GetAvailableRefreshRates();
        const auto maximum = rates.empty() ? 60.0f : std::ranges::max(rates);
        if (requested != -1) return std::min(requested, maximum);
        if (IsPhone()) {
            if (std::ranges::contains(rates, 120.0f)) return 120.0f;
            if (std::ranges::contains(rates, 60.0f)) return 60.0f;
        }
        return model == "Quest 3" ? 120.0f : maximum;
    }

    void DetectPlatform() {
        if (checkedPlatform) {
            return;
        }

        {
            auto prop = __system_property_find("ro.product.model");
            if (prop) {
                __system_property_read_callback(prop, [](void* cookie, const char* name, const char* value, uint32_t serial) {
                    std::string parsedModel(value);
                    model = parsedModel;
                }, nullptr);

            } else {
                INFO("ro.product.model not found");
            }
        }

        {
            auto prop = __system_property_find("ro.product.brand");
            if (prop) {
                __system_property_read_callback(prop, [](void* cookie, const char* name, const char* value, uint32_t serial) {
                    std::string parsedBrand(value);
                    brand = parsedBrand;
                }, nullptr);
            } else {
                INFO("ro.product.brand not found");
            }
        } 

        // Detect if the device is a Quest 1 for special settings
        isQuest = model == "Quest" || model.rfind("Quest ", 0) == 0;
        isQuest1 = Quest1Model == model;

        // Use predefined refresh rates for known Quest models.
        if (model == "Quest") {
            predefinedRefreshRates = {60.0f, 72.0f};
        } else if (model == "Quest 2") {
            predefinedRefreshRates = {60.0f, 72.0f, 80.0f, 90.0f, 96.0f, 100.0f, 120.0f};
        } else if (model == "Quest Pro") {
            predefinedRefreshRates = {72.0f, 80.0f, 90.0f};
        } else if (model == "Quest 3") {
            predefinedRefreshRates = {72.0f, 80.0f, 90.0f, 96.0f, 100.0f, 120.0f, 144.0f, 207.0f};
        } else if (model == "Quest 3S") {
            predefinedRefreshRates = {72.0f, 80.0f, 90.0f, 96.0f, 100.0f, 120.0f};
        } else {
            predefinedRefreshRates.clear();
        }

        checkedPlatform = true;
    }
}
