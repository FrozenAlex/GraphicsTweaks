#pragma once

#include <span>
namespace UnityEngine { class Material; }

namespace GraphicsTweaks::Passthrough::WallCoreOpacity {
void Apply(std::span<UnityEngine::Material* const> materials);
void Restore();
}
