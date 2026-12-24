#include "main.hpp"
#include "Utils.hpp"
#include "logging.hpp"
#include "beatsaber-hook/hooking.hpp"
#include "GlobalNamespace/ScreenDisplacementEffectRendererFeature.hpp"
#include "GlobalNamespace/ScreenDisplacementEffectGrabPass.hpp"
#include "GlobalNamespace/ScreenDisplacementEffectCopyDepthPass.hpp"
#include "System/Collections/Generic/List_1.hpp"
#include "UnityEngine/Rendering/ContextContainer.hpp"
#include "UnityEngine/Rendering/RenderGraphModule/RenderGraph.hpp"
#include "UnityEngine/Rendering/Universal/RenderingData.hpp"
#include "UnityEngine/Rendering/Universal/ScriptableRenderer.hpp"
#include "UnityEngine/Rendering/Universal/ScriptableRenderPass.hpp"
#include "UnityEngine/Rendering/Universal/ScriptableRenderPassInput.hpp"
#include "UnityEngine/Rendering/Universal/UniversalCameraData.hpp"
#include "UnityEngine/Rendering/Universal/UniversalResourceData.hpp"

namespace {
bool NeedsDepthUpdate(UnityEngine::Rendering::Universal::UniversalCameraData* cameraData) {
    if (!cameraData) return false;
    if (cameraData->requiresDepthTexture
        || (cameraData->postProcessEnabled && cameraData->postProcessingRequiresDepthTexture)) {
        return true;
    }

    // Preserve depth consumers added by other renderer features as well.
    auto renderer = cameraData->renderer;
    if (!renderer) return false;
    auto passes = renderer->get_activeRenderPassQueue();
    if (!passes) return false;
    using Input = UnityEngine::Rendering::Universal::ScriptableRenderPassInput;
    const auto depthInputs = static_cast<int32_t>(Input::Depth)
        | static_cast<int32_t>(Input::Normal) | static_cast<int32_t>(Input::Motion);
    const auto count = passes->get_Count();
    for (int32_t i = 0; i < count; ++i) {
        auto pass = passes->get_Item(i);
        if (pass && (static_cast<int32_t>(pass->get_input()) & depthInputs) != 0) return true;
    }
    return false;
}
}

MAKE_HOOK_MATCH(
    ScreenDisplacementEffectRendererFeature_AddRenderPasses,
    &GlobalNamespace::ScreenDisplacementEffectRendererFeature::AddRenderPasses,
    void,
    GlobalNamespace::ScreenDisplacementEffectRendererFeature* self,
    UnityEngine::Rendering::Universal::ScriptableRenderer* renderer,
    by_ref<UnityEngine::Rendering::Universal::RenderingData> renderingData
) {
    const bool inRender = GraphicsTweaks::IsInRender();
    const bool distortionsUsed = !inRender && GraphicsTweaks::VRRenderingParamsSetup::UsesScreenDisplacement();
    if (self->_grabPass) {
        // Clear our request as well as setting it: an inactive scene's options
        // must not keep an intermediate target alive in this scene.
        self->_grabPass->set_requiresIntermediateTexture(distortionsUsed);
    }
    if (!inRender && !distortionsUsed) return;
    ScreenDisplacementEffectRendererFeature_AddRenderPasses(self, renderer, renderingData);
}

MAKE_HOOK_MATCH(
    ScreenDisplacementEffectCopyDepthPass_RecordRenderGraph,
    &GlobalNamespace::ScreenDisplacementEffectCopyDepthPass::RecordRenderGraph,
    void,
    GlobalNamespace::ScreenDisplacementEffectCopyDepthPass* self,
    UnityEngine::Rendering::RenderGraphModule::RenderGraph* renderGraph,
    UnityEngine::Rendering::ContextContainer* frameData
) {
    if (!GraphicsTweaks::IsInRender()) {
        auto cameraData = frameData->Get<UnityEngine::Rendering::Universal::UniversalCameraData*>();
        if (!NeedsDepthUpdate(cameraData)) return;
        auto resources = frameData->Get<UnityEngine::Rendering::Universal::UniversalResourceData*>();
        auto depthTexture = resources->get_cameraDepthTexture();
        if (!depthTexture.IsValid()) return;
    }
    ScreenDisplacementEffectCopyDepthPass_RecordRenderGraph(self, renderGraph, frameData);
}

void GraphicsTweaks::Hooks::ScreenDisplacement() {
    INSTALL_HOOK(Logger, ScreenDisplacementEffectRendererFeature_AddRenderPasses);
    INSTALL_HOOK(Logger, ScreenDisplacementEffectCopyDepthPass_RecordRenderGraph);
}
