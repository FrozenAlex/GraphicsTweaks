#include "Passthrough/WallCoreOpacity.hpp"
#include "Passthrough/DistortedWallProbe.hpp"
#include "UnityEngine/Color.hpp"
#include "UnityEngine/Material.hpp"
#include "UnityEngine/Shader.hpp"
#include "beatsaber-hook/safeptr.hpp"
#include <cmath>
#include <string>
#include <unordered_map>

namespace GraphicsTweaks::Passthrough::WallCoreOpacity {
namespace {
enum class Property { Color, Multiplier, Tint };
struct Original {
    safe_ptr<UnityEngine::Material*> material;
    Property property;
    float alpha;
};
std::unordered_map<int, Original> originals;

void Write(UnityEngine::Material* material, Property property, float alpha) {
    if (property == Property::Multiplier) {
        material->SetFloat("_AlphaMultiplier", alpha);
        return;
    }
    auto key = property == Property::Tint ? "_TintColor" : "_Color";
    auto color = material->GetColor(key);
    color.a = alpha;
    material->SetColor(key, color);
}

void Set(UnityEngine::Material* material, Property property, float target) {
    auto key = property == Property::Multiplier ? "_AlphaMultiplier" :
               property == Property::Tint ? "_TintColor" : "_Color";
    if (!material->HasProperty(key)) return;
    const auto current = property == Property::Multiplier
        ? material->GetFloat(key) : material->GetColor(key).a;
    if (std::abs(current - target) < 0.0001f) return;
    originals.try_emplace(material->GetInstanceID(), material, property, current);
    Write(material, property, target);
}
}

void Apply(std::span<UnityEngine::Material* const> materials) {
    // Unity can destroy pooled materials and reuse their instance IDs.
    std::erase_if(originals, [](const auto& entry) { return !entry.second.material; });
    for (auto material : materials) {
        if (!material) continue;
        std::string name(material->get_name());
        if (name.ends_with(" (Instance)")) name.resize(name.size() - 11);
        const bool low = name == "ObstacleCoreLW" || name == "MultiplayerObstacleCoreLW";
        const bool textured = name == "ObstacleTextured" || name == "MultiplayerObstacleCoreTextured";
        const bool hd = name == "ObstacleCoreHD" || name == "MultiplayerObstacleCoreHD";
        if (!low && !textured && !hd) continue;
        auto shader = material->get_shader();
        if (!shader) continue;
        const std::string shaderName(shader->get_name());
        if (low && shaderName == "Custom/ObstacleCoreLW") {
            Set(material, Property::Color, 0.75f);
        } else if (textured && (shaderName == "Custom/CustomParticles" ||
                               shaderName == "GraphicsTweaks/CustomParticlesBloom")) {
            Set(material, material->HasProperty("_AlphaMultiplier") ?
                Property::Multiplier : Property::Color, 0.75f);
        } else if (hd && DistortedWallProbe::IsDistortedMode() &&
                   shaderName == "Custom/ScreenDisplacementHD") {
            Set(material, Property::Tint, 0.50f);
        }
    }
}

void Restore() {
    for (const auto& [id, original] : originals) {
        if (!original.material) continue;
        Write(original.material.ptr(), original.property, original.alpha);
    }
    originals.clear();
}
}
