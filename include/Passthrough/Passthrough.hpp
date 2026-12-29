#pragma once

#include <span>

namespace UnityEngine { class Material; }

namespace GraphicsTweaks::Passthrough {
// All calls from GraphicsTweaks run on the Unity thread. The render hooks use
// only native snapshots and the companion's thread-safe visibility query.
void Initialize(void (*refreshDepth)(bool));
bool CameraDepthRequired(bool sceneNeedsDepth);
void OnSceneReinitialized();
void OnRenderScale(float scale);
void OnRenderSettings(int samples, bool displacement);
void OnMaterialsChanged(std::span<UnityEngine::Material* const> materials);
void SetExperimentalAAOnlyEnabled(bool enabled);
}
