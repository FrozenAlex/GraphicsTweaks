// Repair the stereo eye-buffer alpha after Unity's last color pass.
// MainEffect handles bloom, while URP CopyDepth and CoreBlit identify the
// bloom-off path. Both paths consume the same UI and obstacle masks.
#include "Passthrough/UnityShaderCache.hpp"
#include "beatsaber-hook/hooking.hpp"
#include "logging.hpp"
#include "Passthrough/UIAlphaOpacity.hpp"
#include "Passthrough/DistortedWallProbe.hpp"
#include "Passthrough/BloomOffOutputProbe.hpp"
#include "Passthrough/BloomOnMainEffectFusion.hpp"
#include "Passthrough/BloomOffDepthAudit.hpp"
#include "Passthrough/SeeThroughState.hpp"
#include "Passthrough/BloomOffMsaaFetch.hpp"
#include "Passthrough/BloomOffAlphaExperiment.hpp"
#include "Passthrough/BloomOffHDWallBridge.hpp"
#include "Passthrough/BloomOffUICoverageBridge.hpp"

#include <GLES3/gl32.h>
#include <EGL/egl.h>
#include <android/log.h>
#include <dlfcn.h>
#include <unordered_map>
#include <string>
#include <mutex>
#include <cstring>
#include <limits>
#include <algorithm>
#include <atomic>
#include <array>
#include <string_view>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

// Disable diagnostic logging entirely in benchmark builds.
#define ALPHA_LOG(...) ((void)0)
#define UI_LOG(...) ((void)0)
#define GT_RENDER_DIAG_LOG(...) ((void)0)

#ifndef GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR 0x9630
#endif
#ifndef GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_BASE_VIEW_INDEX_OVR
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_BASE_VIEW_INDEX_OVR 0x9632
#endif

void HandleBloomOnMainEffectLink(GLuint program);

namespace {

constexpr GLfloat kAlphaLow = 0.004f;
constexpr GLfloat kAlphaHigh = 0.020f;


// Safety switches: capture only after the game's actual final MainEffect has
// been observed, and avoid an enormous depth copy at excessive resolutions.
constexpr bool kEnableDepthSnapshots = true;
// 2.0x Quest-3 eye size is about 3360x3520 = 11.83M pixels.
// Snapshot allocation is still capped and checked: high resolutions may
// cost ~95 MB for the stereo D24S8 depth copy alone.
constexpr long long kMaxDepthPixelsPerEye = 12'000'000LL;
// HD wall sidecar uses two RGBA8 eyes plus a separate D24S8 depth array.
// The HD-wall sidecar uses TWO stereo arrays (RGBA8 + D24S8), which
// can approach ~190 MB combined at 2.0x. Restrict this diagnostic path
// to the actual supported scale range and report allocation failure.
constexpr long long kMaxWallPixelsPerEye = 12'000'000LL;
// UI alpha coverage uses RGBA8 x 2 eyes, not the depth-copy budget.
// At 12M pixels/eye its maximum sidecar is ~96 MB (decimal).
// 0.5x (~840px wide) and 2.0x (~3360px wide) can both pass on capable GPUs.
constexpr GLint kMinUIMaskDimension = 256;
constexpr long long kMaxUIMaskPixelsPerEye = 12'000'000LL;
// GT #12 captured the first eligible invalidation and then blocked the final
// scene-pass depth at EID 1341. Permit a bounded number of updates from that
// SAME scene FBO and its same depth/color attachments until MainEffect.
// In the tested frame, the first copy was EID 732, the required later copy
// precedes invalidation EID 1341. Limit copies to avoid another GPU stall.
constexpr unsigned kMaxDepthCopiesPerComposite = 2;

constexpr const char* kVertexSource = R"GLSL(#version 320 es
precision highp float;
out highp vec2 vUV;
void main() {
    vec2 p;
    if (gl_VertexID == 0) p = vec2(-1.0, -1.0);
    else if (gl_VertexID == 1) p = vec2(3.0, -1.0);
    else p = vec2(-1.0, 3.0);
    vUV = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

constexpr const char* kFragmentSource = R"GLSL(#version 320 es
precision highp float;
precision highp sampler2DArray;
in highp vec2 vUV;
uniform sampler2DArray uScene;
uniform highp sampler2DArray uDepth;
uniform highp sampler2DArray uUI;
uniform highp sampler2DArray uWall;
uniform highp sampler2DArray uWallDepth;
uniform int uLayer;
uniform int uHaveDepth;
uniform int uSceneDepthSolidEnabled;
uniform int uHaveUI;
uniform int uHaveWall;
uniform float uLow;
uniform float uHigh;
layout(location = 0) out vec4 fragColor;
void main() {
    ivec3 pixel = ivec3(ivec2(gl_FragCoord.xy), uLayer);
    vec4 scene = texelFetch(uScene, pixel, 0);
    float alpha;
    // GT #16 UI-shadow A/B: the displacement shader warps scene RGB,
    // while the independent UI sidecar remains in original screen UVs.
    // Limit the exception to a positively matched HD core depth pixel.
    bool visibleHDWallCore = false;
    if (uHaveDepth != 0) {
        highp float depth = texelFetch(uDepth, pixel, 0).r;
        // During the one-copy resume countdown, scene depth can classify
        // undisplaced opaque silhouettes while HD wall RGB is displaced.
        // Suppress only depth -> opaque alpha; retain depth for HD wall
        // occlusion and continue to preserve source alpha and UI coverage.
        float solid = (uSceneDepthSolidEnabled != 0 && depth < 0.999999)
            ? 1.0 : 0.0;
        // Keep existing alpha-driven bright cores and some UI, but don't
        // promote depth-free additive trails merely because they're bright.
        alpha = max(solid, scene.a);
        // GT #16 depth-only sidecar experiment: the original
        // ScreenDisplacementHD shader may output RGB with zero alpha. The
        // previous wallAlpha>0.001 test could therefore discard valid wall
        // coverage. The isolated wall DEPTH provides the coverage instead.
        // A nearer real-world scene note/frame depth still wins.
        // Neither the original scene depth nor original wall RGB is changed.
        if (uHaveWall != 0) {
            float wallDepth = texelFetch(uWallDepth, pixel, 0).r;
            if (wallDepth < 0.999999 && depth >= wallDepth - 0.00001) {
                // GT #16: HD/distorted core only. Ordinary wall cores remain 0.75.
                alpha = 0.50;
                visibleHDWallCore = true;
            }
        }
    } else {
        // Safe fallback for depth-unsupported scenes: old GT #6 behavior.
        float bright = max(scene.r, max(scene.g, scene.b));
        alpha = smoothstep(uLow, uHigh, bright);
    }
    // UI alpha sidecar stays in undisplaced screen coordinates even when
    // ScreenDisplacementHD moves the scene RGB behind its wall core.
    // Do not re-add the original-position UI silhouette *inside the visible
    // HD wall*: it becomes a stationary opaque shadow. Still preserve the
    // stock GT #14 UI coverage outside that core, for every other wall mode,
    // and where a nearer real-scene object occludes the wall.
    // This is a draft visual experiment: foreground HUD drawn on top of a
    // wall without depth writes may also lose its full-opacity cutout.
    if (uHaveUI != 0 && !visibleHDWallCore) {
        float ui = clamp(texelFetch(uUI, pixel, 0).a, 0.0, 1.0);
        alpha = 1.0 - (1.0 - alpha) * (1.0 - ui);
    }
    fragColor = vec4(0.0, 0.0, 0.0, alpha);
}
)GLSL";

struct MultiviewAlphaUniforms {
    GLint scene = -1;
    GLint depth = -1;
    GLint ui = -1;
    GLint wall = -1;
    GLint wallDepth = -1;
    GLint haveDepth = -1;
    GLint sceneDepthSolid = -1;
    GLint haveUI = -1;
    GLint haveWall = -1;
    GLint low = -1;
    GLint high = -1;
};

struct RenderResources {
    GLuint program = 0;
    // Optional single stereo alpha pass for Bloom ON; the existing per-eye
    // program stays available as a verified fallback if OVR multiview fails.
    GLuint multiviewAlphaProgram = 0;
    bool multiviewAlphaAttempted = false;
    GLuint multiviewRejectedColor = 0;
    MultiviewAlphaUniforms mv;
    GLuint framebuffer = 0;
    GLuint vao = 0;
    GLuint depthCopy = 0;
    GLuint uiMask = 0;
    GLuint uiFramebuffer = 0;
    // Independent HD core geometry/opacity plus wall-only stereo depth.
    // Never share with the UI sidecar or the game's D24S8 attachment.
    GLuint wallMask = 0;
    GLuint wallDepth = 0;
    GLuint wallFramebuffer = 0;
    GLint wallWidth = 0;
    GLint wallHeight = 0;
    GLint wallSourceFbo = 0;
    GLint wallSourceColor = 0;
    bool wallReady = false;
    unsigned wallDraws = 0;
    bool wallLogged = false;
    GLint wallFailedWidth = 0;
    GLint wallFailedHeight = 0;
    unsigned wallComposites = 0;
    unsigned wallCompositeTransitions = 0;
    // Counts draw calls, not individual wall instances (Unity may batch).
    unsigned wallPreviousDraws = 0;
    unsigned wallDrawTransitionLogs = 0;
    GLuint wallLastProgram = 0;
    unsigned wallPreviousReason = 0xffffffffu;
    GLint uiWidth = 0;
    GLint uiHeight = 0;
    GLint uiSourceFramebuffer = 0;
    GLint uiSourceColor = 0;
    bool uiReady = false;
    unsigned uiDraws = 0;
    bool uiSuccessLogged = false;
    bool uiFailureLogged = false;
    // Per-MainEffect diagnostic accounting. Do not change which UI is rendered:
    // this only tracks attempted, accepted and rejected sidecar draws.
    unsigned uiCandidateDraws = 0;
    unsigned uiRejectedDraws = 0;
    unsigned uiOtherSourceDraws = 0;
    GLint uiLastCandidateFbo = 0;
    GLint uiLastCandidateColor = 0;
    GLint uiLastCandidateWidth = 0;
    GLint uiLastCandidateHeight = 0;
    GLint uiLastRejectedFbo = 0;
    GLint uiLastRejectedColor = 0;
    GLint uiLastRejectedWidth = 0;
    GLint uiLastRejectedHeight = 0;
    GLuint uiLastMirroredProgram = 0;
    unsigned uiDiagnosticComposites = 0;
    unsigned uiReasonTransitionLogs = 0;
    unsigned uiLastReason = 0xffffffffu;
    std::uint32_t uiRenderScaleGeneration = 0;
    GLint uiCachedSourceFbo = 0;
    GLint uiCachedSourceColor = 0;
    GLint uiCachedSourceLevel = 0;
    GLint uiCachedWidth = 0;
    GLint uiCachedHeight = 0;
    GLint uiCachedLayers = 0;
    // Avoid retrying an unsupported allocation on every UI draw.
    GLint uiFailedAllocationWidth = 0;
    GLint uiFailedAllocationHeight = 0;
    GLint depthWidth = 0;
    GLint depthHeight = 0;
    GLint depthLayers = 0;
    // Avoid hammering the driver every frame after an over-budget texture
    // allocation failed at a specific requested resolution.
    GLint depthFailedWidth = 0;
    GLint depthFailedHeight = 0;
    bool depthReady = false;
    GLint depthSourceFbo = 0;
    GLint depthSourceTexture = 0;
    GLint depthSourceColor = 0;
    unsigned depthCopiesThisComposite = 0;
    bool depthReplacementLogged = false;
    bool depthLimitLogged = false;
    bool depthSourceMismatchLogged = false;
    unsigned frameSummaryLogs = 0;
    unsigned uiSummaryLogs = 0;
    GLint sceneLocation = -1;
    GLint layerLocation = -1;
    GLint depthLocation = -1;
    GLint uiLocation = -1;
    GLint haveUiLocation = -1;
    GLint haveDepthLocation = -1;
    GLint sceneDepthSolidLocation = -1;
    GLint wallLocation = -1;
    GLint wallDepthLocation = -1;
    GLint haveWallLocation = -1;
    GLint lowLocation = -1;
    GLint highLocation = -1;
    bool failureLogged = false;
    bool successLogged = false;
    bool depthSuccessLogged = false;
    bool copyLogged = false;
    bool fallbackLogged = false;
    bool oversizedLogged = false;
};

thread_local RenderResources resources;
// Not stored in RenderResources: EnsureResources() can zero that struct on
// initial GPU allocation or GLES context recreation. A recognized wall draw
// must remain observable even if its mask allocation fails.
thread_local unsigned bloomOffHDWallCoreCandidates = 0;

thread_local std::unordered_map<GLuint, bool> mainEffectPrograms;
// Do not touch Unity's depth attachments while the game is still starting up.
// On the first MainEffect draw, GT #6 alpha is used; depth becomes eligible
// for subsequent frames.
thread_local bool mainEffectSeen = false;

// Turn off capture metadata on the GLES thread when SeeThrough switches
// scenes/toggles. Existing textures are retained for subsequent reuse.
bool IsPassthroughRepairActive() {
    const bool active = GraphicsTweaks::Passthrough::SeeThroughState::IsActive();
    static thread_local bool lastActive = false;
    static thread_local std::uint32_t lastGeneration = 0;
    const auto generation = GraphicsTweaks::Passthrough::UIAlphaOpacity::GetRenderScaleGeneration();
    if (lastActive != active || lastGeneration != generation) {
        lastActive = active;
        lastGeneration = generation;
        mainEffectPrograms.clear();
        mainEffectSeen = false;
        resources.depthReady = false;
        resources.depthSourceFbo = 0;
        resources.depthSourceTexture = 0;
        resources.depthSourceColor = 0;
        resources.depthCopiesThisComposite = 0;
        resources.wallReady = false;
        resources.wallDraws = 0;
        resources.wallSourceFbo = 0;
        resources.wallSourceColor = 0;
        resources.uiReady = false;
        resources.uiDraws = 0;
        resources.uiSourceFramebuffer = 0;
        resources.uiSourceColor = 0;
        bloomOffHDWallCoreCandidates = 0;
    }
    return active;
}

// Bloom ON and OFF consume the same UI coverage sidecar, but at different
// compositor stages. A setting transition invalidates frame metadata on the
// GLES thread so a mask from the last bloom mode is never reused.
std::atomic<unsigned> uiCaptureModeGeneration{1};
thread_local unsigned uiCaptureModeObserved = 0;

bool WantsUICoverageCapture() {
    // Preserve Bloom ON's existing automatic UI capture predicate exactly.
    // Bloom OFF uses the same independent sidecar while its alpha pass is on.
    return GraphicsTweaks::Passthrough::UIAlphaOpacity::IsEnabled() ||
           GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::IsRepairSession();
}

void SyncUICaptureMode() {
    const unsigned generation =
        uiCaptureModeGeneration.load(std::memory_order_acquire);
    if (generation == uiCaptureModeObserved) return;
    uiCaptureModeObserved = generation;
    auto& r = resources;
    r.uiReady = false;
    r.uiDraws = 0;
    r.uiSourceFramebuffer = 0;
    r.uiSourceColor = 0;
    r.uiCachedSourceFbo = 0;
    r.uiCachedSourceColor = 0;
    r.uiCachedSourceLevel = 0;
    r.uiRenderScaleGeneration = 0;
    UI_LOG("UI_MASK bloom-stage transition generation=%u "
           "captureEnabled=%d; previous per-frame coverage discarded",
           generation, WantsUICoverageCapture() ? 1 : 0);
}

// A settings/scene change invalidates *cache metadata*, not GL objects.
// Allocate/reuse the right-sized texture lazily on the next recognized UI
// draw, after URP has actually created its new framebuffer attachments.
void RefreshUIMaskForRenderScale() {
    const auto generation = GraphicsTweaks::Passthrough::UIAlphaOpacity::GetRenderScaleGeneration();
    auto& r = resources;
    if (generation == r.uiRenderScaleGeneration) return;
    r.uiRenderScaleGeneration = generation;
    r.uiReady = false;
    r.uiDraws = 0;
    r.uiSourceFramebuffer = 0;
    r.uiSourceColor = 0;
    r.uiCandidateDraws = 0;
    r.uiRejectedDraws = 0;
    r.uiOtherSourceDraws = 0;
    r.uiLastCandidateFbo = 0;
    r.uiLastCandidateColor = 0;
    r.uiLastCandidateWidth = 0;
    r.uiLastCandidateHeight = 0;
    r.uiLastRejectedFbo = 0;
    r.uiLastRejectedColor = 0;
    r.uiLastRejectedWidth = 0;
    r.uiLastRejectedHeight = 0;
    r.uiLastMirroredProgram = 0;
    r.uiCachedSourceFbo = 0;
    r.uiCachedSourceColor = 0;
    r.uiFailedAllocationWidth = 0;
    r.uiFailedAllocationHeight = 0;
    UI_LOG("UI_MASK render-scale cache invalidated generation=%u; next UI draw will requery target dimensions",
           generation);
}

// Keep diagnostic counters independent of the GLES render thread. The hook may
// run on a different thread than the final MainEffect draw.
std::atomic<unsigned> invalidateCallCount{0};
std::atomic<unsigned> depthTextureCandidateCount{0};
std::atomic<unsigned> depthCopySuccessCount{0};
thread_local unsigned noDepthAttachmentLogs = 0;
thread_local unsigned depthCandidateLogs = 0;

// GT #17: read-only bloom ON/OFF pipeline audit. The settings callback
// updates atomics on Unity's main thread; all GL queries stay on the GLES
// draw thread. These counters never change the application's GL state.
std::atomic<int> bloomProbeSettings{-1};
std::atomic<unsigned> bloomProbeGeneration{0};
struct BloomProbeState {
    unsigned generation = 0;
    unsigned draws = 0;
    unsigned fullscreen = 0;
    unsigned mainEffectDraws = 0;
    unsigned invalidations = 0;
    unsigned depthInvalidations = 0;
    unsigned drawLogs = 0;
    unsigned invalidationLogs = 0;
    unsigned summaryLogs = 0;
    unsigned startCopies = 0;
    std::unordered_map<GLuint, unsigned> programSamples;
};
thread_local BloomProbeState bloomProbeState;

void BloomProbeSync() {
    const unsigned gen = bloomProbeGeneration.load(std::memory_order_acquire);
    if (gen == bloomProbeState.generation) return;
    if (bloomProbeState.generation != 0) {
        GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTBloomOffProbe",
            "GT_BLOOM SUMMARY gen=%u drawCalls=%u fullscreen=%u mainEffect=%u "
            "invalidate=%u invalidateDepth=%u depthCopies=%u",
            bloomProbeState.generation, bloomProbeState.draws,
            bloomProbeState.fullscreen, bloomProbeState.mainEffectDraws,
            bloomProbeState.invalidations, bloomProbeState.depthInvalidations,
            depthCopySuccessCount.load(std::memory_order_relaxed) -
                bloomProbeState.startCopies);
    }
    bloomProbeState = {};
    bloomProbeState.generation = gen;
    bloomProbeState.startCopies = depthCopySuccessCount.load(std::memory_order_relaxed);
}

void BloomProbeSummarySample() {
    auto& p = bloomProbeState;
    if (p.generation == 0 || p.summaryLogs >= 16) return;
    // No GPU queries in this high-frequency summary path.
    if (p.draws != 0 && p.draws % 4096 == 0) {
        ++p.summaryLogs;
        GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTBloomOffProbe",
            "GT_BLOOM SUMMARY gen=%u drawCalls=%u fullscreen=%u mainEffect=%u "
            "invalidate=%u invalidateDepth=%u depthCopies=%u armed=%d depthReady=%d",
            p.generation, p.draws, p.fullscreen, p.mainEffectDraws,
            p.invalidations, p.depthInvalidations,
            depthCopySuccessCount.load(std::memory_order_relaxed) - p.startCopies,
            mainEffectSeen ? 1 : 0, resources.depthReady ? 1 : 0);
    }
}

void BloomProbeFullscreen(GLenum mode, GLsizei count, GLint program) {
    BloomProbeSync();
    auto& p = bloomProbeState;
    if (p.generation == 0 || program <= 0) return;
    ++p.fullscreen;
    const GLuint id = static_cast<GLuint>(program);
    auto it = p.programSamples.find(id);
    unsigned previous = 0;
    if (it == p.programSamples.end()) {
        p.programSamples.emplace(id, 1);
    } else {
        previous = it->second++;
    }
    // Uniform fingerprint only for first encounter of each program.
    // Log first two occurrences, bounded across an entire settings mode.
    if (previous > 1 || p.drawLogs >= 96) return;
    const bool blit = glGetUniformLocation(id, "_BlitTexture") >= 0;
    const bool mainBloom = glGetUniformLocation(id, "_MainEffectBloomTexture") >= 0;
    const bool mainIntensity = glGetUniformLocation(id, "_BloomIntensity") >= 0;
    const bool cameraDepth = glGetUniformLocation(id, "_CameraDepthAttachment") >= 0;
    const bool mainTex = glGetUniformLocation(id, "_MainTex") >= 0;
    const bool bloomTex = glGetUniformLocation(id, "_BloomTex") >= 0;
    const bool isMain = blit && mainBloom && mainIntensity &&
        glGetUniformLocation(id, "_BaseColorBoostThreshold") >= 0;
    GLint drawFbo = 0, readFbo = 0, viewport[4] = {};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
    glGetIntegerv(GL_VIEWPORT, viewport);
    GLint colorType = GL_NONE, colorName = 0, depthType = GL_NONE, depthName = 0;
    if (drawFbo > 0) {
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
            GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &colorType);
        if (colorType != GL_NONE) {
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &colorName);
        }
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
            GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &depthType);
        if (depthType != GL_NONE) {
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &depthName);
        }
    }
    ++p.drawLogs;
    GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTBloomOffProbe",
        "GT_BLOOM DRAW gen=%u serial=%u prog=%d mode=0x%x count=%d "
        "main=%d blit=%d mainBloom=%d intensity=%d cameraDepth=%d mainTex=%d bloomTex=%d "
        "drawFBO=%d readFBO=%d colorType=%d color=%d depthType=%d depth=%d "
        "viewport=%d,%d,%d,%d armed=%d pending=%d",
        p.generation, p.fullscreen, program, mode, count, isMain ? 1 : 0,
        blit ? 1 : 0, mainBloom ? 1 : 0, mainIntensity ? 1 : 0,
        cameraDepth ? 1 : 0, mainTex ? 1 : 0, bloomTex ? 1 : 0,
        drawFbo, readFbo, colorType, colorName, depthType, depthName,
        viewport[0], viewport[1], viewport[2], viewport[3],
        mainEffectSeen ? 1 : 0, resources.depthReady ? 1 : 0);
}

void BloomProbeInvalidate(GLenum target, bool hasDepth) {
    BloomProbeSync();
    auto& p = bloomProbeState;
    if (p.generation == 0) return;
    ++p.invalidations;
    if (hasDepth) ++p.depthInvalidations;
    // Capture the initial non-depth calls as well to distinguish the
    // color-only postprocess route without flooding logcat.
    if (p.invalidationLogs >= 72 || (!hasDepth && p.invalidationLogs >= 8)) return;
    if (target != GL_FRAMEBUFFER && target != GL_DRAW_FRAMEBUFFER &&
        target != GL_READ_FRAMEBUFFER) return;
    const GLenum queryTarget = target == GL_READ_FRAMEBUFFER ?
        GL_READ_FRAMEBUFFER : GL_DRAW_FRAMEBUFFER;
    GLint fbo = 0;
    glGetIntegerv(queryTarget == GL_READ_FRAMEBUFFER ?
        GL_READ_FRAMEBUFFER_BINDING : GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (fbo <= 0) return;
    GLint colorType = GL_NONE, color = 0, depthType = GL_NONE, depth = 0;
    glGetFramebufferAttachmentParameteriv(queryTarget, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &colorType);
    if (colorType != GL_NONE) {
        glGetFramebufferAttachmentParameteriv(queryTarget, GL_COLOR_ATTACHMENT0,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &color);
    }
    glGetFramebufferAttachmentParameteriv(queryTarget, GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &depthType);
    if (depthType != GL_NONE) {
        glGetFramebufferAttachmentParameteriv(queryTarget, GL_DEPTH_ATTACHMENT,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &depth);
    }
    ++p.invalidationLogs;
    GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTBloomOffProbe",
        "GT_BLOOM INVALIDATE gen=%u serial=%u target=0x%x hasDepth=%d "
        "fbo=%d colorType=%d color=%d depthType=%d depth=%d "
        "mainSeen=%d pending=%d snapshotCopies=%u",
        p.generation, p.invalidations, target, hasDepth ? 1 : 0,
        fbo, colorType, color, depthType, depth,
        mainEffectSeen ? 1 : 0, resources.depthReady ? 1 : 0,
        resources.depthCopiesThisComposite);
}


// GT #16 pause/CONTINUE probe: timing and IDs only; no GL state changes.
using PauseProbeClock = std::chrono::steady_clock;
thread_local PauseProbeClock::time_point pauseProbeLastComposite{};
thread_local PauseProbeClock::time_point pauseProbeLastDepthCopy{};
thread_local std::uint64_t pauseProbeSnapshotSerial = 0;
thread_local unsigned pauseProbeCompositeSerial = 0;
thread_local unsigned pauseProbePrinted = 0;
thread_local GLint pauseProbePreviousDepthFbo = 0;
thread_local GLint pauseProbePreviousDepthColor = 0;
// Cross-thread read-only phase markers from Beat Saber's PauseController hooks.
std::atomic<int> pauseProbePhase{0};
std::atomic<unsigned> pauseProbeEventGeneration{0};
std::atomic<std::int64_t> pauseProbeEventNs{0};
std::atomic<std::int64_t> pauseProbeResumeNs{0};
// Count resume transitions for correlating bounded countdown fix logs.
std::atomic<unsigned> pauseProbeResumeSequence{0};
thread_local unsigned pauseProbeFixLogs = 0;
thread_local unsigned pauseProbeFixPreviousResume = 0;
thread_local bool pauseProbeFixPreviousActive = false;

thread_local unsigned pauseProbeWindowDepthLogs = 0;
thread_local unsigned pauseProbeWindowWallLogs = 0;
thread_local unsigned pauseProbeWindowFrameLogs = 0;

// Monotonic time since Resume.exit; negative when outside its 1.2 s window.
long long ResumeWindowAgeMs() {
    const auto last = pauseProbeResumeNs.load(std::memory_order_relaxed);
    if (!last) return -1;
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
        PauseProbeClock::now().time_since_epoch()).count();
    const auto delta = (now - last) / 1000000LL;
    return delta >= 0 && delta <= 1200 ? delta : -1;
}

// A read-only shader-uniform fingerprint; this is NOT a measured headset
// pose, and matrix values can be optimized out by the game's shader.
void TraceStereoViewFingerprint(GLint program, long long ageMs, const char* stage) {
    if (program <= 0) return;
    GLint eye0 = glGetUniformLocation(static_cast<GLuint>(program),
                                     "unity_StereoMatrixVP[0]");
    GLint eye1 = glGetUniformLocation(static_cast<GLuint>(program),
                                     "unity_StereoMatrixVP[1]");
    if (eye0 < 0 || eye1 < 0) {
        GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTPauseProbe",
            "GT_PAUSE VIEW stage=%s ageMs=%lld prog=%d available=0",
            stage, ageMs, program);
        return;
    }
    GLfloat m0[16] = {}, m1[16] = {};
    glGetUniformfv(static_cast<GLuint>(program), eye0, m0);
    glGetUniformfv(static_cast<GLuint>(program), eye1, m1);
    GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTPauseProbe",
        "GT_PAUSE VIEW stage=%s ageMs=%lld prog=%d available=1 "
        "eye0=%.5f,%.5f,%.5f,%.5f eye1=%.5f,%.5f,%.5f,%.5f",
        stage, ageMs, program, m0[0], m0[5], m0[10], m0[14],
        m1[0], m1[5], m1[10], m1[14]);
}
thread_local unsigned pauseProbeLastEventGeneration = 0;

void DrawOriginal(GLenum mode, GLint first, GLsizei count);

GLuint Compile(GLenum type, const char* source) {
    GLuint shader = glCreateShader(type);
    if (!shader) return 0;
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
        std::string message(len > 0 ? static_cast<size_t>(len) : 1, '\0');
        if (len > 0) glGetShaderInfoLog(shader, len, nullptr, message.data());
        ALPHA_LOG("Mask shader compile failed: %s", message.c_str());
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

bool EnsureResources() {
    auto& r = resources;
    if (r.program && glIsProgram(r.program) == GL_TRUE &&
        glIsFramebuffer(r.framebuffer) == GL_TRUE &&
        glIsVertexArray(r.vao) == GL_TRUE) {
        return true;
    }

    // A changed GLES context can invalidate per-thread GL object names.
    r = {};
    GLuint vert = Compile(GL_VERTEX_SHADER, kVertexSource);
    GLuint frag = Compile(GL_FRAGMENT_SHADER, kFragmentSource);
    if (!vert || !frag) {
        if (vert) glDeleteShader(vert);
        if (frag) glDeleteShader(frag);
        return false;
    }

    GLuint program = glCreateProgram();
    glAttachShader(program, vert);
    glAttachShader(program, frag);
    glLinkProgram(program);
    glDeleteShader(vert);
    glDeleteShader(frag);

    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        GLint len = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &len);
        std::string message(len > 0 ? static_cast<size_t>(len) : 1, '\0');
        if (len > 0) glGetProgramInfoLog(program, len, nullptr, message.data());
        ALPHA_LOG("Mask program link failed: %s", message.c_str());
        glDeleteProgram(program);
        return false;
    }

    r.program = program;
    r.sceneLocation = glGetUniformLocation(program, "uScene");
    r.layerLocation = glGetUniformLocation(program, "uLayer");
    r.depthLocation = glGetUniformLocation(program, "uDepth");
    r.uiLocation = glGetUniformLocation(program, "uUI");
    r.haveUiLocation = glGetUniformLocation(program, "uHaveUI");
    r.haveDepthLocation = glGetUniformLocation(program, "uHaveDepth");
    r.sceneDepthSolidLocation = glGetUniformLocation(program, "uSceneDepthSolidEnabled");
    GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTPauseProbe",
        "GT_PAUSE SCENE_DEPTH_FIX uniformLocation=%d", r.sceneDepthSolidLocation);
    r.wallLocation = glGetUniformLocation(program, "uWall");
    r.wallDepthLocation = glGetUniformLocation(program, "uWallDepth");
    r.haveWallLocation = glGetUniformLocation(program, "uHaveWall");
    r.lowLocation = glGetUniformLocation(program, "uLow");
    r.highLocation = glGetUniformLocation(program, "uHigh");
    glGenFramebuffers(1, &r.framebuffer);
    glGenVertexArrays(1, &r.vao);
    if (!r.framebuffer || !r.vao) {
        ALPHA_LOG("Failed to allocate mask FBO/VAO");
        if (r.framebuffer) glDeleteFramebuffers(1, &r.framebuffer);
        if (r.vao) glDeleteVertexArrays(1, &r.vao);
        glDeleteProgram(r.program);
        r = {};
        return false;
    }

    // glGen* only allocates names. They do NOT pass glIsFramebuffer /
    // glIsVertexArray until first bound. Restore all bindings immediately.
    GLint previousDrawFBO = 0, previousVAO = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previousDrawFBO);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVAO);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r.framebuffer);
    glBindVertexArray(r.vao);
    glBindVertexArray(static_cast<GLuint>(previousVAO));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(previousDrawFBO));

    if (glIsFramebuffer(r.framebuffer) != GL_TRUE ||
        glIsVertexArray(r.vao) != GL_TRUE) {
        ALPHA_LOG("Mask FBO/VAO initialization failed");
        glDeleteFramebuffers(1, &r.framebuffer);
        glDeleteVertexArrays(1, &r.vao);
        glDeleteProgram(r.program);
        r = {};
        return false;
    }
    ALPHA_LOG("Created alpha-reconstruction program=%u FBO=%u VAO=%u (reused)",
              r.program, r.framebuffer, r.vao);
    return true;
}

void ReportBloomMainEffectRoute(GLuint program);
bool IsMainEffect(GLuint program) {
    const auto it = mainEffectPrograms.find(program);
    if (it != mainEffectPrograms.end()) return it->second;

    const bool isMain =
        glGetUniformLocation(program, "_MainEffectBloomTexture") >= 0 &&
        glGetUniformLocation(program, "_BloomIntensity") >= 0 &&
        glGetUniformLocation(program, "_BaseColorBoostThreshold") >= 0 &&
        glGetUniformLocation(program, "_BlitTexture") >= 0;

    mainEffectPrograms.emplace(program, isMain);
    if (isMain) {
        mainEffectSeen = true;
        // Print the cached shader loader identity *when this exact program
        // is first used for MainEffect*, not only during startup hooks.
        ReportBloomMainEffectRoute(program);
        static thread_local bool reported = false;
        if (!reported) {
            reported = true;
            __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
                "GT_BLOOM_MV_TRACE MainEffect recognized program=%u", program);
        }
    }
    return isMain;
}


using AttachMultiview = void (*)(GLenum, GLenum, GLuint, GLint, GLint, GLsizei);

AttachMultiview GetAttachMultiview() {
    static AttachMultiview fn = reinterpret_cast<AttachMultiview>(
        eglGetProcAddress("glFramebufferTextureMultiviewOVR"));
    return fn;
}


// GPU-side profiler for the Bloom performance experiment. Samples actual GPU
// timestamps, not CPU wall time. No glFinish or blocking GL_QUERY_RESULT reads.
// GL_EXT_disjoint_timer_query is optional; the original renderer runs unchanged
// when the Quest GLES driver does not expose it.
#ifndef GL_TIMESTAMP_EXT
#define GL_TIMESTAMP_EXT 0x8E28
#endif
#ifndef GL_QUERY_COUNTER_BITS_EXT
#define GL_QUERY_COUNTER_BITS_EXT 0x8864
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE_EXT
#define GL_QUERY_RESULT_AVAILABLE_EXT 0x8867
#endif
#ifndef GL_QUERY_RESULT_EXT
#define GL_QUERY_RESULT_EXT 0x8866
#endif
#ifndef GL_GPU_DISJOINT_EXT
#define GL_GPU_DISJOINT_EXT 0x8FBB
#endif
enum class GPUMeasure : unsigned {
    MainEffect, AlphaRepair, DepthCopy, Fullscreen, HDWall, UI, Count
};
struct GPUTicket { int slot = -1; GPUMeasure phase = GPUMeasure::MainEffect; };
struct GPUSlot {
    GLuint start = 0, end = 0;
    bool pending = false;
    GLuint program = 0;
    GLint width = 0, height = 0;
    unsigned uniformBits = 0;
};
struct GPUChannel {
    unsigned calls = 0, samples = 0;
    double totalMs = 0;
    std::array<GPUSlot, 4> slots{};
};
using GPUQueryCounter = void (*)(GLuint, GLenum);
using GPUGenerateQueries = void (*)(GLsizei, GLuint*);
using GPUQueryInfo = void (*)(GLenum, GLenum, GLint*);
using GPUQueryAvailable = void (*)(GLuint, GLenum, GLuint*);
using GPUQueryResult64 = void (*)(GLuint, GLenum, GLuint64*);
struct GPUProfiler {
    EGLContext context = EGL_NO_CONTEXT;
    bool initialized = false, supported = false;
    GPUQueryCounter counter = nullptr;
    GPUGenerateQueries generate = nullptr;
    GPUQueryInfo info = nullptr;
    GPUQueryAvailable available = nullptr;
    GPUQueryResult64 result = nullptr;
    std::array<GPUChannel, static_cast<unsigned>(GPUMeasure::Count)> channels{};
    std::unordered_map<GLuint, unsigned> fingerprints{};
};
thread_local GPUProfiler gpuProfiler;
constexpr const char* gpuPhaseNames[] = {
    "main-effect", "alpha-repair", "depth-copy",
    "fullscreen-other", "hd-wall-replay", "ui-replay"
};
constexpr unsigned gpuSampleEvery[] = {45, 45, 45, 487, 60, 200};

void GPUProfilerInitialize() {
    auto& p = gpuProfiler;
    p.initialized = true;
    if (!glGetString(GL_VERSION)) return;
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    bool found = false;
    for (GLint i = 0; i < count; ++i) {
        const char* name = reinterpret_cast<const char*>(
            glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
        if (name && std::strcmp(name, "GL_EXT_disjoint_timer_query") == 0) {
            found = true; break;
        }
    }
    if (!found) {
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_GPU_TIMER unsupported: GL_EXT_disjoint_timer_query absent");
        return;
    }
    p.counter = reinterpret_cast<GPUQueryCounter>(
        eglGetProcAddress("glQueryCounterEXT"));
    p.generate = reinterpret_cast<GPUGenerateQueries>(
        eglGetProcAddress("glGenQueriesEXT"));
    p.info = reinterpret_cast<GPUQueryInfo>(
        eglGetProcAddress("glGetQueryivEXT"));
    p.available = reinterpret_cast<GPUQueryAvailable>(
        eglGetProcAddress("glGetQueryObjectuivEXT"));
    p.result = reinterpret_cast<GPUQueryResult64>(
        eglGetProcAddress("glGetQueryObjectui64vEXT"));
    if (!p.counter || !p.generate || !p.info || !p.available || !p.result) {
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_GPU_TIMER unsupported: extension entrypoint missing");
        return;
    }
    GLint bits = 0;
    p.info(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, &bits);
    if (bits < 32) {
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_GPU_TIMER unsupported: timestamp bits=%d", bits);
        return;
    }
    p.supported = true;
    __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
        "GT_GPU_TIMER enabled: nonblocking GPU timestamps bits=%d", bits);
}

unsigned GPUProgramSignature(GLuint program) {
    if (!program) return 0;
    auto& cache = gpuProfiler.fingerprints;
    if (const auto it = cache.find(program); it != cache.end())
        return it->second;
    static constexpr const char* uniforms[] = {
        "_BlitTexture", "_BloomTex", "_MainTex", "_BloomIntensity",
        "_CameraDepthAttachment", "_MainEffectBloomTexture",
        "_BloomThreshold", "_BloomParams"
    };
    unsigned bits = 0;
    for (unsigned i = 0; i < 8; ++i)
        if (glGetUniformLocation(program, uniforms[i]) >= 0)
            bits |= 1u << i;
    if (cache.size() < 512) cache.emplace(program, bits);
    return bits;
}

void GPUCollect(GPUChannel& channel, GPUMeasure stage) {
    auto& p = gpuProfiler;
    for (auto& slot : channel.slots) {
        if (!slot.pending) continue;
        GLuint ready = 0;
        p.available(slot.end, GL_QUERY_RESULT_AVAILABLE_EXT, &ready);
        if (!ready) continue;
        GLint disjoint = GL_FALSE;
        glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
        GLuint64 startNs = 0, endNs = 0;
        if (disjoint != GL_TRUE) {
            p.result(slot.start, GL_QUERY_RESULT_EXT, &startNs);
            p.result(slot.end, GL_QUERY_RESULT_EXT, &endNs);
        }
        if (disjoint != GL_TRUE && endNs > startNs) {
            const double ms = (endNs - startNs) * 0.000001;
            if (ms > 0 && ms < 50) {
                channel.totalMs += ms;
                ++channel.samples;
                __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
                    "GT_GPU_TIMER stage=%s gpuMs=%.3f avgMs=%.3f samples=%u "
                    "program=%u viewport=%dx%d uniformSig=0x%02x",
                    gpuPhaseNames[static_cast<unsigned>(stage)], ms,
                    channel.totalMs / channel.samples, channel.samples,
                    slot.program, slot.width, slot.height, slot.uniformBits);
            }
        }
        slot.pending = false;
    }
}

GPUTicket GPUBegin(GPUMeasure stage, GLuint program = 0) {
#ifndef GRAPHICSTWEAKS_GPU_PROFILING
    // The release build keeps all rendering calls but never allocates,
    // polls, or submits GLES timestamp queries. Leave this as an opt-in
    // build switch for comparing wall-heavy workloads later.
    (void)stage;
    (void)program;
    return {};
#else
    const unsigned id = static_cast<unsigned>(stage);
    if (id >= static_cast<unsigned>(GPUMeasure::Count)) return {};
    const auto context = eglGetCurrentContext();
    if (context == EGL_NO_CONTEXT) return {};
    if (gpuProfiler.context != context) {
        // GL object IDs are context-local; don't delete old context objects.
        gpuProfiler = {};
        gpuProfiler.context = context;
    }
    GPUChannel& channel = gpuProfiler.channels[id];
    if (++channel.calls % gpuSampleEvery[id] != 0) return {};
    if (!gpuProfiler.initialized) GPUProfilerInitialize();
    if (!gpuProfiler.supported) return {};
    GPUCollect(channel, stage);
    for (int i = 0; i < static_cast<int>(channel.slots.size()); ++i) {
        auto& slot = channel.slots[i];
        if (slot.pending) continue;
        if (!slot.start || !slot.end) {
            GLuint ids[2] = {};
            gpuProfiler.generate(2, ids);
            if (!ids[0] || !ids[1]) return {};
            slot.start = ids[0];
            slot.end = ids[1];
        }
        slot.program = program;
        slot.width = slot.height = 0;
        slot.uniformBits = 0;
        if (stage == GPUMeasure::Fullscreen) {
            GLint viewport[4] = {};
            glGetIntegerv(GL_VIEWPORT, viewport);
            slot.width = viewport[2];
            slot.height = viewport[3];
            slot.uniformBits = GPUProgramSignature(program);
        }
        gpuProfiler.counter(slot.start, GL_TIMESTAMP_EXT);
        return {i, stage};
    }
    return {};
#endif
}

void GPUEnd(GPUTicket ticket) {
    if (ticket.slot < 0 || ticket.slot >= 4 || !gpuProfiler.supported) return;
    const unsigned id = static_cast<unsigned>(ticket.phase);
    if (id >= static_cast<unsigned>(GPUMeasure::Count)) return;
    auto& slot = gpuProfiler.channels[id].slots[ticket.slot];
    if (!slot.start || !slot.end || slot.pending) return;
    gpuProfiler.counter(slot.end, GL_TIMESTAMP_EXT);
    slot.pending = true;
}

// Bloom-ON alpha repair used to attach the two eyes and draw the same
// fullscreen triangle twice. This variant uses the SAME fragment shader and
// all its alpha/depth/UI/wall equations; only the layer source changes from
// a CPU uniform to the GLES multiview shader's per-eye view ID.
// This is optional: shader/FBO unsupported -> original two-eye draws.
bool EnsureMultiviewAlphaProgram() {
    auto& r = resources;
    if (r.multiviewAlphaAttempted) return r.multiviewAlphaProgram != 0;
    r.multiviewAlphaAttempted = true;
    if (!GetAttachMultiview()) return false;

    static constexpr const char* kMultiviewVertexSource = R"GLSL(#version 320 es
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
precision highp float;
out highp vec2 vUV;
flat out highp int vLayer;
void main() {
    vec2 p;
    if (gl_VertexID == 0) p = vec2(-1.0, -1.0);
    else if (gl_VertexID == 1) p = vec2(3.0, -1.0);
    else p = vec2(-1.0, 3.0);
    vUV = p * 0.5 + 0.5;
    vLayer = int(gl_ViewID_OVR);
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

    std::string fragment(kFragmentSource);
    constexpr const char* original = "uniform int uLayer;";
    const auto declaration = fragment.find(original);
    if (declaration == std::string::npos) return false;
    fragment.replace(declaration, std::strlen(original),
                     "flat in highp int vLayer;");
    const auto sampleLayer = fragment.find("uLayer");
    if (sampleLayer == std::string::npos) return false;
    fragment.replace(sampleLayer, std::strlen("uLayer"), "vLayer");
    // Both shader variants must share every other instruction, preserving
    // the previously validated alpha/compositing behavior pixel for pixel.
    if (fragment.find("uLayer") != std::string::npos) return false;

    GLuint vertex = Compile(GL_VERTEX_SHADER, kMultiviewVertexSource);
    GLuint pixel = Compile(GL_FRAGMENT_SHADER, fragment.c_str());
    if (!vertex || !pixel) {
        if (vertex) glDeleteShader(vertex);
        if (pixel) glDeleteShader(pixel);
        __android_log_print(ANDROID_LOG_WARN, "GraphicsTweaks",
            "GT_BLOOM_MV_ALPHA shader unavailable; using original per-eye alpha");
        return false;
    }
    GLuint program = glCreateProgram();
    if (!program) {
        glDeleteShader(vertex);
        glDeleteShader(pixel);
        return false;
    }
    glAttachShader(program, vertex);
    glAttachShader(program, pixel);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(pixel);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        glDeleteProgram(program);
        __android_log_print(ANDROID_LOG_WARN, "GraphicsTweaks",
            "GT_BLOOM_MV_ALPHA program link failed; using per-eye fallback");
        return false;
    }

    auto& u = r.mv;
    u.scene = glGetUniformLocation(program, "uScene");
    u.depth = glGetUniformLocation(program, "uDepth");
    u.ui = glGetUniformLocation(program, "uUI");
    u.wall = glGetUniformLocation(program, "uWall");
    u.wallDepth = glGetUniformLocation(program, "uWallDepth");
    u.haveDepth = glGetUniformLocation(program, "uHaveDepth");
    u.sceneDepthSolid = glGetUniformLocation(program, "uSceneDepthSolidEnabled");
    u.haveUI = glGetUniformLocation(program, "uHaveUI");
    u.haveWall = glGetUniformLocation(program, "uHaveWall");
    u.low = glGetUniformLocation(program, "uLow");
    u.high = glGetUniformLocation(program, "uHigh");
    // Some optional samplers are deliberately optimized out by the GLSL
    // compiler. Required uniforms must remain present or we fallback.
    if (u.scene < 0 || u.depth < 0 || u.haveDepth < 0 ||
        u.sceneDepthSolid < 0 || u.haveUI < 0 || u.haveWall < 0 ||
        u.low < 0 || u.high < 0) {
        glDeleteProgram(program);
        __android_log_print(ANDROID_LOG_WARN, "GraphicsTweaks",
            "GT_BLOOM_MV_ALPHA required uniform missing; using per-eye fallback");
        return false;
    }
    r.multiviewAlphaProgram = program;
    __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
        "GT_BLOOM_MV_ALPHA linked: single stereo alpha draw for Bloom ON");
    return true;
}

// Confirm that Unity's indexed GLES calls actually reach the installed hooks.
// These are bounded diagnostics; the renderer remains unchanged.
void AuditUIDrawHook(unsigned kind, const char* name) {
    if (!WantsUICoverageCapture()) return;
    static thread_local std::array<unsigned, 3> counts{};
    const unsigned n = ++counts[kind];
    if (n == 1 || n == 256 || n == 4096) {
        GLint program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        UI_LOG("UI_MASK draw hook reached kind=%s calls=%u currentProgram=%d",
               name, n, program);
    }
}

// Most Unity GLES programs have no GL_PROGRAM label. Classify program families
// using active uniforms, then constrain CustomUI-like candidates at DRAW TIME
// using the exact UI blend state observed at RenderDoc EID 960. GL numeric
// program IDs are not stable and are never used for shader identification.
enum class UIFamily : unsigned char {
    Other,
    TextMeshPro,
    UnityUI,
    CustomUICompatible
};

UIFamily IdentifyUIFamily(GLuint program) {
    static thread_local std::unordered_map<GLuint, UIFamily> cache;
    if (const auto it = cache.find(program); it != cache.end()) return it->second;
    auto has = [&](const char* uniform) {
        return glGetUniformLocation(program, uniform) >= 0;
    };
    const bool mainTexture = has("_MainTex");
    const bool clipRect = has("_ClipRect");
    // Verified from the Quest uniform-probe log.
    const bool textMeshPro = mainTexture && clipRect &&
        has("_FaceColor") && has("_GradientScale") &&
        has("_OutlineWidth") && has("_ScaleRatioA");
    const bool unityUI = mainTexture && clipRect &&
        has("_UIMaskSoftnessX") && has("_UIMaskSoftnessY") &&
        has("_TextureSampleAdd") && has("_UIVertexColorAlwaysGammaSpace");
    // RenderDoc and the 18:05 headset probe show additional clipped UI
    // variants with _MainTex + _ClipRect and the exact Zero/OneMinusSrcAlpha
    // alpha blend. They were wrongly excluded because _FaceColor,
    // _GradientScale, _UIMaskSoftnessX or _TextureSampleAdd may be present in
    // a variant without the FULL known TMP/UnityUI fingerprint.
    // Do not confuse "contains one of those uniforms" with "is that family".
    // The original blend state is checked separately on EVERY mirrored draw,
    // and the multiview source-FBO safeguards remain unchanged.
    const bool customUICompatible = mainTexture && clipRect &&
        !textMeshPro && !unityUI;
    const UIFamily family = textMeshPro ? UIFamily::TextMeshPro
        : unityUI ? UIFamily::UnityUI
        : customUICompatible ? UIFamily::CustomUICompatible : UIFamily::Other;
    cache.emplace(program, family);
    if (family == UIFamily::TextMeshPro || family == UIFamily::UnityUI) {
        UI_LOG("UI_MASK recognized GL program=%u family=%s (uniform fingerprint)",
               program, family == UIFamily::TextMeshPro ? "TextMeshPro" : "UnityUI");
    }
    return family;
}

bool HasOriginalCustomUIBlend() {
    if (!glIsEnabled(GL_BLEND)) return false;
    GLint srcRGB = 0, dstRGB = 0, srcAlpha = 0, dstAlpha = 0;
    GLint eqRGB = 0, eqAlpha = 0;
    glGetIntegerv(GL_BLEND_SRC_RGB, &srcRGB);
    glGetIntegerv(GL_BLEND_DST_RGB, &dstRGB);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &srcAlpha);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dstAlpha);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &eqRGB);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &eqAlpha);
    return srcRGB == GL_ONE && dstRGB == GL_ONE_MINUS_SRC_ALPHA &&
           srcAlpha == GL_ZERO && dstAlpha == GL_ONE_MINUS_SRC_ALPHA &&
           eqRGB == GL_FUNC_ADD && eqAlpha == GL_FUNC_ADD;
}

void LogCustomUICompatibleProgram(GLuint program) {
    // Logs only the first few eligible programs, not every draw.
    static thread_local unsigned count = 0;
    if (++count > 12) return;
    GLint uniformCount = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniformCount);
    std::string members;
    for (GLint i = 0; i < uniformCount && i < 256; ++i) {
        std::array<GLchar, 160> buffer{};
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = GL_NONE;
        glGetActiveUniform(program, static_cast<GLuint>(i),
                           static_cast<GLsizei>(buffer.size()),
                           &len, &size, &type, buffer.data());
        if (len <= 0) continue;
        const std::string_view name(buffer.data(), static_cast<size_t>(len));
        // Ignore engine-injected/unused uniform blocks in the fingerprint log.
        const auto starts = [&](std::string_view prefix) {
            return name.size() >= prefix.size() && name.substr(0, prefix.size()) == prefix;
        };
        if (starts("Xhlslcc_") || starts("hlslcc_") ||
            starts("unity_") || starts("PropsArray[")) continue;
        if (members.size() + name.size() + 2 > 1024) break;
        if (!members.empty()) members += ",";
        members.append(name);
    }
    const auto has = [&](const char* uniform) {
        return glGetUniformLocation(program, uniform) >= 0 ? 1 : 0;
    };
    UI_LOG("UI_MASK CustomUI-compatible draw program=%u uniforms=%d "
           "face=%d gradient=%d scaleRatio=%d outline=%d "
           "softX=%d texAdd=%d gamma=%d baseBoost=%d activeProps=[%s] "
           "(exact original UI blend state; shader identity not yet independently proven)",
           program, uniformCount, has("_FaceColor"), has("_GradientScale"),
           has("_ScaleRatioA"), has("_OutlineWidth"), has("_UIMaskSoftnessX"),
           has("_TextureSampleAdd"), has("_UIVertexColorAlwaysGammaSpace"),
           has("_BaseColorBoostThreshold"), members.c_str());
}

// GT #16: bounded read-only program inventory in Distorted wall mode only.
// Unlike UI matching, these data are NOT used to change any draw or alpha.
// We need to learn whether the HD shader samples scene-color, a distortion
// buffer, an alpha mask, or other input before selecting an overlay strategy.
void AuditDistortedWallProgram(GLuint program) {
    if (!mainEffectSeen || !GraphicsTweaks::Passthrough::DistortedWallProbe::IsDistortedMode()) return;
    static thread_local std::unordered_map<GLuint, bool> visited;
    if (visited.find(program) != visited.end()) return;

    GLint fbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (fbo <= 0) return;
    GLint stereoViews = 0;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                           GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR,
                                           &stereoViews);
    if (stereoViews != 2) return;
    visited.emplace(program, true);
    static thread_local unsigned emitted = 0;
    if (emitted >= 96) return;

    GLint uniformCount = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniformCount);
    // Direct location lookups cover all uniform indices, including shaders
    // with >1,000 compiler-generated uniforms. The original 256-entry
    // enumeration missed later properties on large GPU shader variants.
    const bool hasTint = glGetUniformLocation(program, "_TintColor") >= 0;
    const bool hasMain = glGetUniformLocation(program, "_MainTex") >= 0;
    const bool hasGrab = glGetUniformLocation(program, "_GrabTexture") >= 0;
    const bool hasScene = glGetUniformLocation(program, "_CameraOpaqueTexture") >= 0;
    const bool hasScreen = glGetUniformLocation(program, "_ScreenTex") >= 0;
    const bool hasDistortion = glGetUniformLocation(program, "_DistortionTex") >= 0;
    // Expand only for programs containing the HD material's confirmed tint,
    // not for all the unrelated note/FX programs.
    const GLint inspectLimit = hasTint ? 2048 : 256;
    std::string members;
    for (GLint i = 0; i < uniformCount && i < inspectLimit; ++i) {
        std::array<GLchar, 160> buf{};
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = GL_NONE;
        glGetActiveUniform(program, static_cast<GLuint>(i),
                           static_cast<GLsizei>(buf.size()),
                           &len, &size, &type, buf.data());
        if (len <= 0) continue;
        const std::string_view name(buf.data(), static_cast<size_t>(len));
        const auto starts = [&](std::string_view prefix) {
            return name.size() >= prefix.size() && name.substr(0, prefix.size()) == prefix;
        };
        if (starts("Xhlslcc_") || starts("hlslcc_") ||
            starts("unity_") || starts("PropsArray[") ||
            starts("_Light") || starts("_SH")) continue;
        if (members.size() + name.size() + 2 > 1100) break;
        if (!members.empty()) members += ",";
        members.append(name);
    }
    GLint rgbSrc = 0, rgbDst = 0, alphaSrc = 0, alphaDst = 0;
    GLint depthFunc = 0, colorAttachment = 0;
    GLboolean depthWrite = GL_FALSE, rgbaWrite[4] = {};
    glGetIntegerv(GL_BLEND_SRC_RGB, &rgbSrc);
    glGetIntegerv(GL_BLEND_DST_RGB, &rgbDst);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &alphaSrc);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &alphaDst);
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrite);
    glGetBooleanv(GL_COLOR_WRITEMASK, rgbaWrite);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                           GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                                           &colorAttachment);
    ++emitted;
    GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTDistortProbe",
        "GT_DISTORT program #%u prog=%u fbo=%d color=%d views=%d "
        "depthTest=%d depthWrite=%d depthFunc=%d blend=%d "
        "RGB=%d/%d A=%d/%d colorWrite=%d%d%d%d uniforms=%d "
        "sig=tint%d/main%d/grab%d/scene%d/screen%d/distortion%d props=[%s]",
        emitted, program, fbo, colorAttachment, stereoViews,
        glIsEnabled(GL_DEPTH_TEST) ? 1 : 0, depthWrite ? 1 : 0,
        depthFunc, glIsEnabled(GL_BLEND) ? 1 : 0,
        rgbSrc, rgbDst, alphaSrc, alphaDst,
        rgbaWrite[0] ? 1 : 0, rgbaWrite[1] ? 1 : 0,
        rgbaWrite[2] ? 1 : 0, rgbaWrite[3] ? 1 : 0,
        uniformCount, hasTint ? 1 : 0, hasMain ? 1 : 0,
        hasGrab ? 1 : 0, hasScene ? 1 : 0, hasScreen ? 1 : 0,
        hasDistortion ? 1 : 0, members.c_str());
}

// GT #16 proof-of-concept: leave the final alpha reconstruction untouched,
// but omit *only* the probable HD obstacle core color pass from scene depth.
// This tests whether the depth-to-opaque rule masks its 0.75 tint alpha.
// IMPORTANT: the game itself also uses this depth buffer for occlusion.
// Therefore this is a DRAFT experiment, not the final compositor-only mask.
bool IsInstancedHDWallCoreProgram(GLuint program) {
    if (!program) return false;
    // GLES IDs are local to the GL context. The cache is render-thread-local
    // and has the same lifetime assumptions as the existing UI program cache.
    static thread_local std::unordered_map<GLuint, bool> cache;
    auto it = cache.find(program);
    if (it != cache.end()) return it->second;

    GLint active = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &active);
    // The headset's HD core candidate had ~403 active uniforms. A normal
    // Unity UI or particle shader isn't an eligible instanced wall core.
    if (active < 128 || glGetUniformLocation(program, "_MainTex") < 0) {
        cache.emplace(program, false);
        return false;
    }
    // Instanced HD tint is stored as PropsArray[n]._TintColor, *not* the
    // standalone _TintColor checked by the first GT #16 diagnostic.
    // Uniform block members may have location -1, so enumerate NAMES.
    bool tint0 = false, tint1 = false;
    for (GLint i = 0; i < active && i < 1024; ++i) {
        std::array<GLchar, 128> name{};
        GLsizei len = 0;
        GLint arraySize = 0;
        GLenum type = 0;
        glGetActiveUniform(program, static_cast<GLuint>(i),
                           static_cast<GLsizei>(name.size()), &len,
                           &arraySize, &type, name.data());
        if (len <= 0) continue;
        const std::string_view uniform(name.data(), static_cast<size_t>(len));
        if (uniform == "PropsArray[0]._TintColor") tint0 = true;
        else if (uniform == "PropsArray[1]._TintColor") tint1 = true;
        if (tint0 && tint1) break;
    }
    const bool match = tint0 && tint1 &&
        glGetUniformLocation(program, "_ClipRect") < 0 &&
        glGetUniformLocation(program, "_AlphaMultiplier") < 0;
    cache.emplace(program, match);
    if (match) {
        GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTDistortProbe",
            "GT_DISTORT depth-exclusion candidate program=%u uniforms=%d "
            "fingerprint=instanced-TintColor[0,1]+MainTex (not a program-ID match)",
            program, active);
    }
    return match;
}

// The HD wall mask lives in its OWN stereo color+depth attachments, never
// the game's scene depth. It records the HD core's actual fragment alpha and
// nearest depth; the final MainEffect compares that wall depth with the
// separately snapshotted real scene depth before overriding compositor alpha.
bool PrepareHDWallMask(GLint sourceFbo, GLint sourceColor, GLint colorLevel) {
    auto& r = resources;
    if (r.wallReady) {
        return r.wallSourceFbo == sourceFbo &&
               r.wallSourceColor == sourceColor &&
               r.wallFramebuffer != 0 &&
               glIsFramebuffer(r.wallFramebuffer) == GL_TRUE;
    }
    if (!GetAttachMultiview() || sourceColor <= 0 || colorLevel != 0) return false;
    GLint active = 0, binding = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &binding);
    glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(sourceColor));
    GLint width = 0, height = 0, layers = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_HEIGHT, &height);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_DEPTH, &layers);
    glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(binding));
    glActiveTexture(active);

    if (layers != 2 || width < 256 || height < 256 ||
        static_cast<long long>(width) * height > kMaxWallPixelsPerEye) return false;
    if (r.wallFailedWidth == width && r.wallFailedHeight == height) return false;
    if (!EnsureResources()) return false;

    const bool resize = !r.wallMask || !r.wallDepth ||
        glIsTexture(r.wallMask) != GL_TRUE ||
        glIsTexture(r.wallDepth) != GL_TRUE ||
        r.wallWidth != width || r.wallHeight != height;
    if (resize) {
        GLint maxSize = 0, maxLayers = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
        glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &maxLayers);
        if (width > maxSize || height > maxSize || maxLayers < 2) return false;

        GLint previousActive = 0, previousBinding = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &previousActive);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &previousBinding);
        if (r.wallMask && glIsTexture(r.wallMask)) glDeleteTextures(1, &r.wallMask);
        if (r.wallDepth && glIsTexture(r.wallDepth)) glDeleteTextures(1, &r.wallDepth);
        r.wallMask = 0;
        r.wallDepth = 0;
        glGenTextures(1, &r.wallMask);
        glGenTextures(1, &r.wallDepth);
        if (r.wallMask && r.wallDepth) {
            glBindTexture(GL_TEXTURE_2D_ARRAY, r.wallMask);
            glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, width, height, 2);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D_ARRAY, r.wallDepth);
            glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_DEPTH24_STENCIL8, width, height, 2);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_NONE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_COMPONENT);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        GLint realWidth = 0, realDepthWidth = 0;
        if (r.wallMask && r.wallDepth) {
            glBindTexture(GL_TEXTURE_2D_ARRAY, r.wallMask);
            glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_WIDTH, &realWidth);
            glBindTexture(GL_TEXTURE_2D_ARRAY, r.wallDepth);
            glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_WIDTH, &realDepthWidth);
        }
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(previousBinding));
        glActiveTexture(previousActive);
        if (realWidth != width || realDepthWidth != width) {
            if (r.wallMask && glIsTexture(r.wallMask)) glDeleteTextures(1, &r.wallMask);
            if (r.wallDepth && glIsTexture(r.wallDepth)) glDeleteTextures(1, &r.wallDepth);
            r.wallMask = r.wallDepth = 0;
            r.wallFailedWidth = width;
            r.wallFailedHeight = height;
            GT_RENDER_DIAG_LOG(ANDROID_LOG_ERROR, "GTDistortProbe",
                "GT_DISTORT wall mask allocation failed at %dx%d", width, height);
            return false;
        }
        r.wallWidth = width;
        r.wallHeight = height;
        r.wallFailedWidth = r.wallFailedHeight = 0;
        if (!r.wallFramebuffer) glGenFramebuffers(1, &r.wallFramebuffer);
        GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTDistortProbe",
            "GT_DISTORT stereo wall sidecar allocated %dx%dx2 RGBA8+D24S8 (~%lld MiB)",
            width, height, (static_cast<long long>(width) * height * 16 +
                            1048575) / 1048576);
    }
    if (!r.wallFramebuffer) return false;

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r.wallFramebuffer);
    auto attach = GetAttachMultiview();
    attach(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, r.wallMask, 0, 0, 2);
    attach(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, r.wallDepth, 0, 0, 2);
    const bool complete =
        glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        // First matched wall draw since last MainEffect starts a fresh stereo
        // mask/depth image. Clear ALL views even if original scissor is on.
        GLboolean previousColorMask[4] = {}, previousDepthMask = GL_FALSE;
        GLint frontStencil = 0, backStencil = 0;
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        glGetBooleanv(GL_COLOR_WRITEMASK, previousColorMask);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &previousDepthMask);
        glGetIntegerv(GL_STENCIL_WRITEMASK, &frontStencil);
        glGetIntegerv(GL_STENCIL_BACK_WRITEMASK, &backStencil);
        if (scissor) glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glStencilMaskSeparate(GL_FRONT, 0xFF);
        glStencilMaskSeparate(GL_BACK, 0xFF);
        const GLfloat zero[4] = {};
        glClearBufferfv(GL_COLOR, 0, zero);
        glClearBufferfi(GL_DEPTH_STENCIL, 0, 1.0f, 0);
        glStencilMaskSeparate(GL_FRONT, static_cast<GLuint>(frontStencil));
        glStencilMaskSeparate(GL_BACK, static_cast<GLuint>(backStencil));
        glDepthMask(previousDepthMask);
        glColorMask(previousColorMask[0], previousColorMask[1],
                    previousColorMask[2], previousColorMask[3]);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        r.wallSourceFbo = sourceFbo;
        r.wallSourceColor = sourceColor;
        r.wallDraws = 0;
        r.wallReady = true;
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(sourceFbo));
    return complete;
}

template <typename Draw>
void MirrorHDWallDraw(Draw&& draw, GLsizei instanceCount = 0) {
    // The original draw already ran with all original depth/color/stencil
    // state. This second draw only writes the separate core mask.
    // Preserve the original working Bloom-ON capture condition exactly.
    // GT #17: during the selected Bloom-OFF repair interval, allow the
    // same wall-only capture without enabling MainEffect or the UI sidecar.
    const bool bloomOnCapture =
        mainEffectSeen && GraphicsTweaks::Passthrough::UIAlphaOpacity::IsEnabled();
    const bool bloomOffTrial =
        GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::WantsHDWallSidecar();
    if (!GraphicsTweaks::Passthrough::DistortedWallProbe::IsDistortedMode() ||
        !(bloomOnCapture || bloomOffTrial)) return;
    if (bloomOffTrial && !bloomOnCapture) {
        // Reusing private textures is safe, but do not consume sidecar frame
        // metadata from an earlier Bloom-ON scene / A-B activation.
        static thread_local unsigned lastOffSession = 0;
        const unsigned session =
            GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::ActiveOffSession();
        if (lastOffSession != session) {
            lastOffSession = session;
            resources.wallReady = false;
            resources.wallDraws = 0;
            bloomOffHDWallCoreCandidates = 0;
            resources.wallSourceFbo = 0;
            resources.wallSourceColor = 0;
            GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTBloomOffAlpha",
                "GT_OFF_ALPHA WALL_SIDECAR offActivation=%u capture=ON "
                "reason=HD_REPAIR_ONLY", session);
        }
    }
    GLint program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if (program <= 0 || !IsInstancedHDWallCoreProgram(static_cast<GLuint>(program)))
        return;
    if (bloomOffTrial)
        ++bloomOffHDWallCoreCandidates;
    if (!glIsEnabled(GL_DEPTH_TEST) || glIsEnabled(GL_BLEND)) return;
    GLboolean originalDepthMask = GL_FALSE, originalColorMask[4] = {};
    glGetBooleanv(GL_DEPTH_WRITEMASK, &originalDepthMask);
    glGetBooleanv(GL_COLOR_WRITEMASK, originalColorMask);
    if (!originalDepthMask || !originalColorMask[0] || !originalColorMask[1] ||
        !originalColorMask[2] || !originalColorMask[3]) return;

    GLint sourceFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &sourceFbo);
    if (!sourceFbo) return;
    GLint colorType = 0, colorName = 0, colorLevel = 0, depthType = 0, views = 0, baseView = 0;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &colorType);
    if (colorType != GL_TEXTURE) return;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &colorName);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &colorLevel);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &views);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_BASE_VIEW_INDEX_OVR, &baseView);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &depthType);
    if (depthType != GL_TEXTURE || views != 2 || baseView != 0) return;
    if (resources.wallReady &&
        (resources.wallSourceFbo != sourceFbo ||
         resources.wallSourceColor != colorName)) {
        // Different stereo camera in the same MainEffect interval. The
        // sidecar never mixes geometry from unrelated source attachments.
        return;
    }
    if (!PrepareHDWallMask(sourceFbo, colorName, colorLevel)) return;
    const GLboolean stencilEnabled = glIsEnabled(GL_STENCIL_TEST);
    const GLboolean blending = glIsEnabled(GL_BLEND);
    GLint frontStencil = 0, backStencil = 0;
    glGetIntegerv(GL_STENCIL_WRITEMASK, &frontStencil);
    glGetIntegerv(GL_STENCIL_BACK_WRITEMASK, &backStencil);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resources.wallFramebuffer);
    // Retain depth testing/culling/scissor and the same original shader.
    // The private depth image records the wall's nearest fragments, so
    // later notes can be compared against the game's TRUE final depth.
    glDepthMask(GL_TRUE);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    const auto gpuWall = GraphicsTweaks::Passthrough::UIAlphaOpacity::IsEnabled()
        ? GPUBegin(GPUMeasure::HDWall, static_cast<GLuint>(program))
        : GPUTicket{};
    draw();
    GPUEnd(gpuWall);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(sourceFbo));
    glColorMask(originalColorMask[0], originalColorMask[1],
                originalColorMask[2], originalColorMask[3]);
    glDepthMask(originalDepthMask);
    glStencilMaskSeparate(GL_FRONT, static_cast<GLuint>(frontStencil));
    glStencilMaskSeparate(GL_BACK, static_cast<GLuint>(backStencil));
    if (stencilEnabled) glEnable(GL_STENCIL_TEST);
    if (blending) glEnable(GL_BLEND);
    ++resources.wallDraws;
    resources.wallLastProgram = static_cast<GLuint>(program);
    if (instanceCount > 0) {
        // Log only successful HD sidecar replays, not unrelated instanced
        // draws. Demonstrates that the wall's actual multi-instance GPU
        // call was intercepted and retained its complete instance count.
        static thread_local unsigned instancedMirrors = 0;
        const unsigned n = ++instancedMirrors;
        if (n <= 8 || n % 1024 == 0)
            GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTDistortProbe",
                "GT_DISTORT instanced wall mirrored total=%u instances=%d "
                "program=%d sceneFBO=%d maskDraws=%u",
                n, instanceCount, program, sourceFbo, resources.wallDraws);
    }
    // Count across composites, not per-frame; a valid one-draw-per-frame
    // scene previously produced 1,500+ identical log lines.
    static thread_local unsigned totalMirrored = 0;
    const unsigned n = ++totalMirrored;
    if (n <= 8 || n % 1024 == 0) {
        GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTDistortProbe",
            "GT_DISTORT sidecar mirrored total=%u thisComposite=%u program=%d sourceFBO=%d color=%d",
            n, resources.wallDraws, program, sourceFbo, colorName);
    }
}

// Inspect each otherwise-unknown program only once. The previous Quest log
// showed no CustomUI-compatible matches at all. We need to know whether
// _ClipRect/_MainTex were optimized out, or the actual draw uses different
// blend factors. This audit does not modify GPU state or capture eligibility.
void AuditUnmatchedUIProgram(GLuint program, UIFamily family) {
    static thread_local std::unordered_map<GLuint, unsigned> seen;
    auto [it, inserted] = seen.emplace(program, 0u);
    const unsigned sample = ++it->second;
    if (family == UIFamily::Other) {
        if (!inserted) return;
    } else if (family == UIFamily::CustomUICompatible) {
        // Recheck once after the program has been used by multiple UI draws:
        // Unity can use the same program with different material blend state.
        if (sample != 1 && sample != 128) return;
    } else return;
    const bool mainTex = glGetUniformLocation(program, "_MainTex") >= 0;
    const bool clip = glGetUniformLocation(program, "_ClipRect") >= 0;
    const bool stencil = glGetUniformLocation(program, "_StencilComp") >= 0;
    const bool baseBoost = glGetUniformLocation(program, "_BaseColorBoostThreshold") >= 0;
    const bool blendSrcA = glGetUniformLocation(program, "_BlendSrcFactorA") >= 0;
    if (!(mainTex || clip || stencil || blendSrcA)) return;
    static thread_local unsigned logged = 0;
    if (logged >= 60) return;
    ++logged;
    GLint srcRGB = 0, dstRGB = 0, srcA = 0, dstA = 0, eqRGB = 0, eqA = 0;
    glGetIntegerv(GL_BLEND_SRC_RGB, &srcRGB);
    glGetIntegerv(GL_BLEND_DST_RGB, &dstRGB);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &srcA);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dstA);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &eqRGB);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &eqA);
    GLint fbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    GLint uniforms = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
    std::string names;
    for (GLint i = 0; i < uniforms && i < 96; ++i) {
        std::array<GLchar, 120> buf{};
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = GL_NONE;
        glGetActiveUniform(program, static_cast<GLuint>(i), static_cast<GLsizei>(buf.size()),
                           &len, &size, &type, buf.data());
        if (len <= 0 || names.size() + static_cast<size_t>(len) + 2 > 750) break;
        if (!names.empty()) names += ",";
        names.append(buf.data(), static_cast<size_t>(len));
    }
    const bool exactBlend = glIsEnabled(GL_BLEND) &&
        srcRGB == GL_ONE && dstRGB == GL_ONE_MINUS_SRC_ALPHA &&
        srcA == GL_ZERO && dstA == GL_ONE_MINUS_SRC_ALPHA &&
        eqRGB == GL_FUNC_ADD && eqA == GL_FUNC_ADD;
    UI_LOG("UI_MASK excluded program probe=%u sample=%u prog=%u family=%s fbo=%d "
           "mainTex=%d clip=%d stencil=%d blendSrcA=%d baseBoost=%d "
           "blendOn=%d RGB=%d/%d A=%d/%d eq=%d/%d exactBlend=%d uniforms=%d names=[%s]",
           logged, sample, program, family == UIFamily::Other ? "Other" : "CustomUICompatible",
           fbo, mainTex, clip, stencil, blendSrcA, baseBoost,
           glIsEnabled(GL_BLEND) ? 1 : 0, srcRGB, dstRGB, srcA, dstA,
           eqRGB, eqA, exactBlend ? 1 : 0, uniforms, names.c_str());
}

void LogUIMaskReject(unsigned reason, const char* description,
                     GLint fbo, GLint detailA = 0, GLint detailB = 0) {
    // A menu may be rendered after dozens of startup/transition FBOs.
    // Record bounded samples for each failure mode.
    static thread_local std::array<unsigned, 8> counts{};
    const unsigned n = ++counts[reason];
    if (n <= 4 || n == 256 || n == 4096) {
        UI_LOG("UI_MASK skip reason=%s occurrence=%u fbo=%d detailA=%d detailB=%d",
               description, n, fbo, detailA, detailB);
    }
}

// Give the scale-range test a precise, bounded diagnostic instead of
// lumping every rejected UI target under the depth-copy limit.
void LogUIMaskDimensionReject(unsigned reason, const char* label,
                              GLint fbo, GLint width, GLint height, GLint layers) {
    static thread_local std::array<unsigned, 3> counts{};
    const unsigned n = ++counts[reason];
    if (n <= 4 || n % 256 == 0) {
        UI_LOG("UI_MASK size rejected reason=%s #%u fbo=%d size=%dx%dx%d "
               "minDimension=%d maxPixelsPerEye=%lld depthCapUnchanged=%lld",
               label, n, fbo, width, height, layers, kMinUIMaskDimension,
               kMaxUIMaskPixelsPerEye, kMaxDepthPixelsPerEye);
    }
}

bool PrepareUIMask() {
    if (!WantsUICoverageCapture()) return false;
    SyncUICaptureMode();
    RefreshUIMaskForRenderScale();
    if (!GetAttachMultiview()) {
        static bool warned = false;
        if (!warned) { UI_LOG("UI_MASK unavailable: GL_OVR_multiview2 entrypoint missing"); warned = true; }
        return false;
    }

    GLint originalFbo = 0, colorType = 0, colorName = 0, colorLevel = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &originalFbo);
    if (!originalFbo) {
        LogUIMaskReject(0, "default-fbo", originalFbo);
        return false;
    }
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &colorType);
    if (colorType != GL_TEXTURE) {
        LogUIMaskReject(1, "color-not-texture", originalFbo, colorType);
        return false;
    }
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &colorName);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &colorLevel);
    resources.uiLastCandidateFbo = originalFbo;
    resources.uiLastCandidateColor = colorName;
    if (!colorName || colorLevel != 0) {
        LogUIMaskReject(2, "invalid-color-attachment", originalFbo, colorName, colorLevel);
        return false;
    }
    // UI can involve many draw calls per frame. Once the matching scene FBO
    // has a complete sidecar, avoid repeated depth queries/FBO reattachments.
    if (resources.uiReady &&
        resources.uiSourceFramebuffer == originalFbo &&
        resources.uiSourceColor == colorName &&
        glIsFramebuffer(resources.uiFramebuffer) == GL_TRUE) {
        resources.uiLastCandidateWidth = resources.uiWidth;
        resources.uiLastCandidateHeight = resources.uiHeight;
        return true;
    }

    GLint views = 0, baseView = 0;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &views);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_BASE_VIEW_INDEX_OVR, &baseView);
    if (views != 2 || baseView != 0) {
        LogUIMaskReject(3, "not-stereo-multiview", originalFbo, views, baseView);
        return false;
    }

    // Never query GL texture dimensions on every frame for an unchanged
    // framebuffer/attachment. A scene/render-scale change invalidates this
    // metadata via the settings-side generation; different camera targets
    // remain separate even when they coexist in the same frame.
    auto& r = resources;
    const bool cachedDimensions =
        r.uiCachedSourceFbo == originalFbo &&
        r.uiCachedSourceColor == colorName &&
        r.uiCachedSourceLevel == colorLevel;
    GLint width = 0, height = 0, layers = 0;
    GLint active = 0, originalBinding = 0;
    if (cachedDimensions) {
        width = r.uiCachedWidth;
        height = r.uiCachedHeight;
        layers = r.uiCachedLayers;
    } else {
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &originalBinding);
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(colorName));
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, colorLevel, GL_TEXTURE_WIDTH, &width);
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, colorLevel, GL_TEXTURE_HEIGHT, &height);
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, colorLevel, GL_TEXTURE_DEPTH, &layers);
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(originalBinding));
        glActiveTexture(active);
        if (width > 0 && height > 0 && layers == 2) {
            r.uiCachedSourceFbo = originalFbo;
            r.uiCachedSourceColor = colorName;
            r.uiCachedSourceLevel = colorLevel;
            r.uiCachedWidth = width;
            r.uiCachedHeight = height;
            r.uiCachedLayers = layers;
        }
    }
    r.uiLastCandidateWidth = width;
    r.uiLastCandidateHeight = height;
    if (layers != 2 || width < kMinUIMaskDimension ||
        height < kMinUIMaskDimension) {
        LogUIMaskDimensionReject(0, "minimum-or-layer-count", originalFbo,
                                 width, height, layers);
        return false;
    }
    if (static_cast<long long>(width) * height > kMaxUIMaskPixelsPerEye) {
        LogUIMaskDimensionReject(1, "ui-memory-budget", originalFbo,
                                 width, height, layers);
        return false;
    }

    if (r.uiReady && (r.uiSourceFramebuffer != originalFbo || r.uiSourceColor != colorName ||
                      r.uiWidth != width || r.uiHeight != height)) {
        ++r.uiOtherSourceDraws;
        r.uiLastRejectedFbo = originalFbo;
        r.uiLastRejectedColor = colorName;
        r.uiLastRejectedWidth = width;
        r.uiLastRejectedHeight = height;
        LogUIMaskReject(5, "source-fbo-mismatch", originalFbo,
                        r.uiSourceFramebuffer, r.uiSourceColor);
        return false;
    }
    if (!EnsureResources()) {
        LogUIMaskReject(6, "resource-initialization", originalFbo);
        return false;
    }

    bool resize = !r.uiMask || glIsTexture(r.uiMask) != GL_TRUE ||
                  r.uiWidth != width || r.uiHeight != height;
    if (resize && r.uiFailedAllocationWidth == width &&
        r.uiFailedAllocationHeight == height) {
        // Retry only after a resolution or scene change, not every draw.
        return false;
    }
    if (resize) {
        // Only query driver limits on allocation/resize, not on every UI draw.
        GLint maxTextureSize = 0, maxArrayLayers = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
        glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &maxArrayLayers);
        if (width > maxTextureSize || height > maxTextureSize || maxArrayLayers < 2) {
            LogUIMaskDimensionReject(2, "driver-texture-limit", originalFbo,
                                     width, height, layers);
            UI_LOG("UI_MASK driver limits: maxTextureSize=%d maxArrayLayers=%d",
                   maxTextureSize, maxArrayLayers);
            r.uiFailedAllocationWidth = width;
            r.uiFailedAllocationHeight = height;
            return false;
        }
        // Even on a cached-dimensions hit, GL_ACTIVE_TEXTURE must be saved
        // here. The previous code restored the uninitialized 'active' (=0)
        // in this branch, which is not a valid texture unit.
        GLint resizeActive = 0, resizeBinding = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &resizeActive);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &resizeBinding);
        if (r.uiMask && glIsTexture(r.uiMask)) glDeleteTextures(1, &r.uiMask);
        r.uiMask = 0;
        glGenTextures(1, &r.uiMask);
        if (!r.uiMask) {
            glActiveTexture(resizeActive);
            r.uiFailedAllocationWidth = width;
            r.uiFailedAllocationHeight = height;
            return false;
        }
        glBindTexture(GL_TEXTURE_2D_ARRAY, r.uiMask);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, width, height, 2);
        // Validate the actual allocation; a failed glTexStorage3D must not
        // leave uiWidth/uiHeight claiming a usable mask.
        GLint allocatedWidth = 0, allocatedHeight = 0, allocatedLayers = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_WIDTH, &allocatedWidth);
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_HEIGHT, &allocatedHeight);
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_DEPTH, &allocatedLayers);
        const bool storageOK = allocatedWidth == width &&
                               allocatedHeight == height && allocatedLayers == 2;
        if (storageOK) {
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(resizeBinding));
        glActiveTexture(resizeActive);
        if (!storageOK) {
            static thread_local unsigned failedAllocations = 0;
            if (++failedAllocations <= 4 || failedAllocations % 256 == 0)
                UI_LOG("UI_MASK storage failed #%u: requested=%dx%dx2 actual=%dx%dx%d",
                       failedAllocations, width, height,
                       allocatedWidth, allocatedHeight, allocatedLayers);
            glDeleteTextures(1, &r.uiMask);
            r.uiMask = 0;
            r.uiReady = false;
            r.uiFailedAllocationWidth = width;
            r.uiFailedAllocationHeight = height;
            return false;
        }
        r.uiFailedAllocationWidth = 0;
        r.uiFailedAllocationHeight = 0;
        r.uiWidth = width;
        r.uiHeight = height;
        UI_LOG("UI_MASK allocated stereo RGBA8 %dx%dx2 (~%lld MiB) "
               "limits: %dpx max texture, %d layers",
               width, height, (static_cast<long long>(width) * height * 8 +
                               1024 * 1024 - 1) / (1024 * 1024),
               maxTextureSize, maxArrayLayers);
        if (!r.uiFramebuffer) glGenFramebuffers(1, &r.uiFramebuffer);
        r.uiReady = false;
    }
    if (!r.uiFramebuffer) return false;

    // Attach the ORIGINAL depth/stencil texture, so the UI draw observes the
    // same depth and stencil tests, while depth/stencil writes are disabled.
    GLint depthType = 0, depthName = 0, depthLevel = 0;
    GLint stencilType = 0, stencilName = 0, stencilLevel = 0;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                                          GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &depthType);
    if (depthType == GL_TEXTURE) {
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                                              GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &depthName);
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                                              GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &depthLevel);
    }
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_STENCIL_ATTACHMENT,
                                          GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &stencilType);
    if (stencilType == GL_TEXTURE) {
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_STENCIL_ATTACHMENT,
                                              GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &stencilName);
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_STENCIL_ATTACHMENT,
                                              GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &stencilLevel);
    }

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r.uiFramebuffer);
    auto attach = GetAttachMultiview();
    attach(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, r.uiMask, 0, 0, 2);
    if (depthType == GL_TEXTURE && depthName && stencilType == GL_TEXTURE &&
        stencilName == depthName && stencilLevel == depthLevel) {
        attach(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
               static_cast<GLuint>(depthName), depthLevel, 0, 2);
    } else {
        attach(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
               depthType == GL_TEXTURE ? static_cast<GLuint>(depthName) : 0,
               depthType == GL_TEXTURE ? depthLevel : 0, 0, 2);
        attach(GL_DRAW_FRAMEBUFFER, GL_STENCIL_ATTACHMENT,
               stencilType == GL_TEXTURE ? static_cast<GLuint>(stencilName) : 0,
               stencilType == GL_TEXTURE ? stencilLevel : 0, 0, 2);
    }

    bool good = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (good && !r.uiReady) {
        // Clear both multiview slices, even when UI rendering uses scissor.
        GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        GLboolean mask[4] = {};
        glGetBooleanv(GL_COLOR_WRITEMASK, mask);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        const GLfloat zeros[4] = {};
        glClearBufferfv(GL_COLOR, 0, zeros);
        glColorMask(mask[0], mask[1], mask[2], mask[3]);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        r.uiSourceFramebuffer = originalFbo;
        r.uiSourceColor = colorName;
        r.uiReady = true;
        r.uiDraws = 0;
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(originalFbo));
    if (!good && !r.uiFailureLogged) {
        UI_LOG("UI_MASK sidecar framebuffer incomplete; leaving original UI untouched");
        r.uiFailureLogged = true;
    }
    return good;
}

template <typename Draw>
void MirrorUIDraw(Draw&& draw) {
    if (!WantsUICoverageCapture()) return;

    // TEST B ONLY: isolate AA-on H&S flicker by disabling the optional
    // alpha-only UI replay into an FBO sharing Unity's D24S8 attachment.
    // Original UI draw has already executed and remains untouched.
    // Bloom ON and Bloom OFF + AA OFF continue their original paths.
    // Remove this diagnostic guard after completing the A/B comparison.
    constexpr bool kTestBSkipBloomOffMsaaUIMirror = true;
    if (kTestBSkipBloomOffMsaaUIMirror &&
        GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::IsRepairSession() &&
        GraphicsTweaks::Passthrough::BloomOffDepthAudit::IsAppliedMsaaOn()) {
        static thread_local unsigned skipped = 0;
        if (++skipped <= 2)
            UI_LOG("UI_MASK TEST_B_SKIP bloomOff=1 appliedMsaaOn=1 "
                   "originalUIUntouched=1 sidecarMirroring=0");
        return;
    }

    SyncUICaptureMode();
    GLint program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if (program <= 0) return;
    const UIFamily family = IdentifyUIFamily(static_cast<GLuint>(program));
    if (family == UIFamily::Other) return;
    // Unity UI Mask/RectMask2D can issue stencil-only writer draws with
    // ColorMask 0. Those must update the ORIGINAL D24S8 stencil buffer,
    // but must NOT contribute visible alpha to our private UI coverage
    // sidecar. Otherwise the invisible mask rectangle appears as a
    // large opaque shape in passthrough.
    //
    // MirrorUIDraw executes after the original draw, so its stencil
    // write has already happened. Skipping only the secondary color
    // replay preserves the existing clipping for all real UI elements.
    GLboolean originalColorWrites[4] = {};
    glGetBooleanv(GL_COLOR_WRITEMASK, originalColorWrites);
    if (!originalColorWrites[0] && !originalColorWrites[1] &&
        !originalColorWrites[2] && !originalColorWrites[3]) return;
    // The CustomUI-compatible signature alone is insufficient: preserve
    // the exact original UI blend predicate before mirroring any pixels.
    if (family == UIFamily::CustomUICompatible &&
        !HasOriginalCustomUIBlend()) return;
    RefreshUIMaskForRenderScale();
    auto& r = resources;
    ++r.uiCandidateDraws;
    if (!PrepareUIMask()) {
        ++r.uiRejectedDraws;
        return;
    }
    r.uiLastMirroredProgram = static_cast<GLuint>(program);

    const GLuint sourceFbo = static_cast<GLuint>(resources.uiSourceFramebuffer);
    GLboolean colorMask[4] = {};
    GLint srcRgb = 0, dstRgb = 0, srcAlpha = 0, dstAlpha = 0;
    GLint eqRgb = 0, eqAlpha = 0, frontMask = 0, backMask = 0;
    GLboolean depthWrite = GL_FALSE;
    const GLboolean blending = glIsEnabled(GL_BLEND);
    glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrite);
    glGetIntegerv(GL_STENCIL_WRITEMASK, &frontMask);
    glGetIntegerv(GL_STENCIL_BACK_WRITEMASK, &backMask);
    glGetIntegerv(GL_BLEND_SRC_RGB, &srcRgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &dstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &srcAlpha);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dstAlpha);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &eqRgb);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &eqAlpha);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resources.uiFramebuffer);
    glDepthMask(GL_FALSE);
    glStencilMaskSeparate(GL_FRONT, 0);
    glStencilMaskSeparate(GL_BACK, 0);
    glEnable(GL_BLEND);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA,
                        GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);

    // Replay EXACT same geometry, program, uniform buffer, textures, clipping
    // and scissor, but contribute alpha ONLY to the separate coverage texture.
    const auto gpuUI = GraphicsTweaks::Passthrough::UIAlphaOpacity::IsEnabled()
        ? GPUBegin(GPUMeasure::UI, static_cast<GLuint>(program))
        : GPUTicket{};
    draw();
    GPUEnd(gpuUI);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, sourceFbo);
    glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
    glBlendEquationSeparate(eqRgb, eqAlpha);
    glBlendFuncSeparate(srcRgb, dstRgb, srcAlpha, dstAlpha);
    if (blending) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    glDepthMask(depthWrite);
    glStencilMaskSeparate(GL_FRONT, static_cast<GLuint>(frontMask));
    glStencilMaskSeparate(GL_BACK, static_cast<GLuint>(backMask));
    if (++resources.uiDraws == 1 && !resources.uiSuccessLogged) {
        UI_LOG("UI_MASK captured first draw: %dx%dx2 FBO=%u (original bloom/UI blending preserved)",
               resources.uiWidth, resources.uiHeight, sourceFbo);
        resources.uiSuccessLogged = true;
    }
}

// Called for depth invalidations immediately BEFORE glInvalidateFramebuffer. The source depth is
// still defined at this point; after the real invalidation it may not be.
// We cannot know that an invalidation is the FINAL scene invalidation in
// advance, so we capture the first eligible one and then replace it whenever
// the SAME camera FBO invalidates depth again before MainEffect.
void SnapshotDepth(GLenum target) {
    // Bloom-OFF alpha repair uses URP's matched R32 CopyDepth instead of
    // this separate D24S8 snapshot. Never copy full stereo depth after
    // switching OFF from a previous Bloom-ON MainEffect session.
    if (!kEnableDepthSnapshots || !mainEffectSeen ||
        GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::IsRepairSession()) return;
    // Do NOT return just because a snapshot is already pending. GT #12 did
    // exactly that, locking in pre-scene depth instead of the finished pass.
    if (target != GL_FRAMEBUFFER && target != GL_DRAW_FRAMEBUFFER &&
        target != GL_READ_FRAMEBUFFER) return;

    GLint framebuffer = 0;
    glGetIntegerv(target == GL_READ_FRAMEBUFFER ? GL_READ_FRAMEBUFFER_BINDING
                                               : GL_DRAW_FRAMEBUFFER_BINDING,
                  &framebuffer);
    if (!framebuffer) return;

    // Ensure we are looking at the scene FBO rather than a depth-only shadow
    // map or an unrelated post-processing attachment. The documented final
    // scene FBO has a texture-backed color attachment and D24S8 depth.
    GLint colorType = GL_NONE, colorName = 0;
    glGetFramebufferAttachmentParameteriv(target, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &colorType);
    if (colorType != GL_TEXTURE) return;
    glGetFramebufferAttachmentParameteriv(target, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &colorName);
    if (!colorName) return;

    GLint depthType = GL_NONE, depthName = 0, level = 0;
    glGetFramebufferAttachmentParameteriv(target, GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &depthType);
    if (depthType != GL_TEXTURE) {
        const unsigned n = ++noDepthAttachmentLogs;
        if (n <= 8 || n % 512 == 0) {
            GLint samples = -1;
            glGetIntegerv(GL_SAMPLES, &samples);
            ALPHA_LOG("GT_DEPTH BLOOM_ON_MISSING_TEXTURE count=%u "
                      "fbo=%d target=0x%x depthKind=0x%x drawSamples=%d "
                      "(MSAA may use a renderbuffer or different depth route)",
                      n, framebuffer, target, depthType, samples);
        }
        return;
    }
    depthTextureCandidateCount.fetch_add(1, std::memory_order_relaxed);
    glGetFramebufferAttachmentParameteriv(target, GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &depthName);
    glGetFramebufferAttachmentParameteriv(target, GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &level);
    if (!depthName || level != 0) return;

    GLint oldActive = GL_TEXTURE0, oldBinding = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &oldActive);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &oldBinding);
    glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(depthName));

    GLint width = 0, height = 0, layers = 0, format = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_HEIGHT, &height);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_DEPTH, &layers);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
    glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(oldBinding));
    glActiveTexture(oldActive);

    // Log the first few depth texture candidates, including candidates which
    // fail the size/format test. Do NOT assume a hook-install log means it fired.
    static thread_local GLint previousCandidateWidth = -1;
    static thread_local GLint previousCandidateHeight = -1;
    static thread_local GLint previousCandidateFormat = -1;
    const bool dimensionsChanged =
        width != previousCandidateWidth ||
        height != previousCandidateHeight ||
        format != previousCandidateFormat;
    previousCandidateWidth = width;
    previousCandidateHeight = height;
    previousCandidateFormat = format;
    if (depthCandidateLogs++ < 8 || dimensionsChanged) {
        ALPHA_LOG("GT_DEPTH BLOOM_ON_CANDIDATE FBO=%d tex=%d level=%d "
                  "size=%dx%dx%d format=0x%x changed=%d",
                  framebuffer, depthName, level, width, height, layers,
                  format, dimensionsChanged ? 1 : 0);
    }

    // Only our stereo D24S8 scene attachment, not bloom/downsample FBOs.
    // Previous 1500px minimum silently disabled depth reconstruction near
    // <=0.9x, allowing the old RGB brightness-key fallback to return.
    // Use the same modest minimum as the independently validated UI sidecar;
    // retain stereo D24S8, source identity and maximum-memory guards.
    if (layers != 2 || width < kMinUIMaskDimension ||
        height < kMinUIMaskDimension ||
        format != GL_DEPTH24_STENCIL8) {
        static thread_local unsigned candidateRejectLogs = 0;
        if (++candidateRejectLogs <= 8 || candidateRejectLogs % 512 == 0)
            ALPHA_LOG("GT_DEPTH SNAPSHOT_SKIP size=%dx%dx%d format=0x%x "
                      "requiredStereo=2 minSize=%d requiredD24S8=0x%x",
                      width, height, layers, format,
                      kMinUIMaskDimension, GL_DEPTH24_STENCIL8);
        return;
    }
    if (static_cast<long long>(width) * height > kMaxDepthPixelsPerEye) {
        if (!resources.oversizedLogged) {
            ALPHA_LOG("Skipping costly depth capture at %dx%dx2 (cap %lld pixels/eye)",
                      width, height, kMaxDepthPixelsPerEye);
            resources.oversizedLogged = true;
        }
        return;
    }

    // Do not let a different camera/eye target replace the first candidate.
    // The observed early and late copies both originate from the same camera
    // framebuffer. Changing source attachments mid-frame would reintroduce
    // the very mismatch we are fixing.
    auto& pending = resources;
    if (pending.depthReady &&
        (pending.depthSourceFbo != framebuffer ||
         pending.depthSourceTexture != depthName ||
         pending.depthSourceColor != colorName)) {
        if (!pending.depthSourceMismatchLogged) {
            ALPHA_LOG("Skipping other depth source while pending: FBO=%d depth=%d color=%d; expected FBO=%d depth=%d color=%d",
                      framebuffer, depthName, colorName,
                      pending.depthSourceFbo, pending.depthSourceTexture,
                      pending.depthSourceColor);
            pending.depthSourceMismatchLogged = true;
        }
        return;
    }
    if (pending.depthCopiesThisComposite >= kMaxDepthCopiesPerComposite) {
        if (!pending.depthLimitLogged) {
            ALPHA_LOG("GT13 depth copy limit reached (%u) before MainEffect; keeping newest snapshot",
                      kMaxDepthCopiesPerComposite);
            pending.depthLimitLogged = true;
        }
        return;
    }

    if (!EnsureResources()) return;
    auto& r = resources;
    if (r.depthFailedWidth == width && r.depthFailedHeight == height)
        return;

    if (!r.depthCopy || r.depthWidth != width || r.depthHeight != height ||
        r.depthLayers != layers || glIsTexture(r.depthCopy) != GL_TRUE) {
        if (r.depthCopy && glIsTexture(r.depthCopy)) glDeleteTextures(1, &r.depthCopy);
        r.depthCopy = 0;
        glGenTextures(1, &r.depthCopy);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &oldBinding);
        glBindTexture(GL_TEXTURE_2D_ARRAY, r.depthCopy);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_DEPTH24_STENCIL8, width, height, layers);
        GLint actualWidth = 0, actualHeight = 0, actualLayers = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_WIDTH, &actualWidth);
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_HEIGHT, &actualHeight);
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_DEPTH, &actualLayers);
        if (actualWidth != width || actualHeight != height || actualLayers != layers) {
            glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(oldBinding));
            glActiveTexture(oldActive);
            glDeleteTextures(1, &r.depthCopy);
            r.depthCopy = 0;
            r.depthReady = false;
            r.depthWidth = r.depthHeight = r.depthLayers = 0;
            r.depthFailedWidth = width;
            r.depthFailedHeight = height;
            ALPHA_LOG("GT_DEPTH BLOOM_ON_ALLOCATION_FAILED "
                      "requested=%dx%dx%d actual=%dx%dx%d",
                      width, height, layers,
                      actualWidth, actualHeight, actualLayers);
            return;
        }
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_COMPONENT);
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(oldBinding));
        glActiveTexture(oldActive);
        r.depthWidth = width;
        r.depthHeight = height;
        r.depthLayers = layers;
        r.depthReady = false;
        r.depthFailedWidth = r.depthFailedHeight = 0;
    }

    if (!r.depthCopy) return;
    // ES 3.2: GPU-side depth+stencil copy. No shader, no GL framebuffer
    // modifications, and (crucially) no changes to the original alpha.
    const auto gpuDepth = GraphicsTweaks::Passthrough::UIAlphaOpacity::IsEnabled()
        ? GPUBegin(GPUMeasure::DepthCopy) : GPUTicket{};
    glCopyImageSubData(static_cast<GLuint>(depthName), GL_TEXTURE_2D_ARRAY, 0,
        0, 0, 0, r.depthCopy, GL_TEXTURE_2D_ARRAY, 0,
        0, 0, 0, width, height, 2);
    GPUEnd(gpuDepth);
    const GLenum error = glGetError();
    if (error == GL_NO_ERROR) {
        const bool replaced = r.depthReady;
        r.depthReady = true;
        r.depthSourceFbo = framebuffer;
        r.depthSourceTexture = depthName;
        r.depthSourceColor = colorName;
        ++r.depthCopiesThisComposite;
        depthCopySuccessCount.fetch_add(1, std::memory_order_relaxed);
        pauseProbeLastDepthCopy = PauseProbeClock::now();
        ++pauseProbeSnapshotSerial;
        const long long resumeAge = ResumeWindowAgeMs();
        if (resumeAge >= 0 && pauseProbeWindowDepthLogs < 480 &&
            (r.depthCopiesThisComposite == 2 ||
             pauseProbeCompositeSerial % 4 == 0)) {
            ++pauseProbeWindowDepthLogs;
            GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTPauseProbe",
                "GT_PAUSE DEPTH resumeMs=%lld afterComposite=%u copy=%u "
                "gen=%llu source=%d/%d/%d size=%dx%d",
                resumeAge, pauseProbeCompositeSerial, r.depthCopiesThisComposite,
                static_cast<unsigned long long>(pauseProbeSnapshotSerial),
                framebuffer, depthName, colorName, width, height);
        }
        if (!r.copyLogged) {
            ALPHA_LOG("Captured pre-invalidation stereo scene depth: %dx%dx2 FBO=%d texture=%d color=%d",
                      width, height, framebuffer, depthName, colorName);
            r.copyLogged = true;
        }
        if (replaced && !r.depthReplacementLogged) {
            ALPHA_LOG("GT13 REPLACED early depth snapshot with later scene depth (FBO=%d depth=%d copy=%u)",
                      framebuffer, depthName, r.depthCopiesThisComposite);
            r.depthReplacementLogged = true;
        }
    } else {
        // A failed replacement must not mark the old successful copy as valid
        // for this framebuffer; prefer the brightness fallback to bad depth.
        r.depthReady = false;
        if (!r.failureLogged) {
            ALPHA_LOG("Depth snapshot GL error 0x%x (will fall back)", error);
            r.failureLogged = true;
        }
    }
}

// Called on the GLES render thread, with the main-effect draw just completed.
// The working post-pass and fused MainEffect must consume identical
// per-frame sidecar/depth metadata. Retain allocated GPU textures/programs.
void FinishBloomOnCompositeMetadata() {
    auto& r = resources;
    // Each MainEffect consumes only captures made since the preceding one.
    // Next HD draw begins with a fully cleared independent stereo sidecar.
    // Do not reuse wall opacity/depth across pause/restart frames.
    r.wallReady = false;
    r.wallDraws = 0;
    r.wallLastProgram = 0;
    r.wallSourceFbo = 0;
    r.wallSourceColor = 0;
    // Reset both UI readiness and the source/copy budget for the next scene.
    r.uiReady = false;
    r.uiDraws = 0;
    r.uiSourceFramebuffer = 0;
    r.uiSourceColor = 0;
    r.uiCandidateDraws = 0;
    r.uiRejectedDraws = 0;
    r.uiOtherSourceDraws = 0;
    r.uiLastCandidateFbo = 0;
    r.uiLastCandidateColor = 0;
    r.uiLastCandidateWidth = 0;
    r.uiLastCandidateHeight = 0;
    r.uiLastRejectedFbo = 0;
    r.uiLastRejectedColor = 0;
    r.uiLastRejectedWidth = 0;
    r.uiLastRejectedHeight = 0;
    r.uiLastMirroredProgram = 0;
    r.depthReady = false;
    r.depthSourceFbo = 0;
    r.depthSourceTexture = 0;
    r.depthSourceColor = 0;
    r.depthCopiesThisComposite = 0;
    r.depthLimitLogged = false;
    r.depthSourceMismatchLogged = false;
}

void ReconstructAlpha(GLuint mainProgram) {
    static thread_local unsigned skipReasons = 0;
    auto skipOnce = [&](unsigned id, const char* reason) {
        const unsigned mask = 1u << id;
        if ((skipReasons & mask) == 0) {
            skipReasons |= mask;
            __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
                "GT_BLOOM_MV_TRACE alpha skip=%s", reason);
        }
    };
    static thread_local bool entered = false;
    if (!entered) {
        entered = true;
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_BLOOM_MV_TRACE alpha entered; evaluating stereo output");
    }
    GLint drawFramebuffer = 0;
    GLint colorType = GL_NONE;
    GLint colorTexture = 0;
    GLint colorLevel = 0;
    GLint activeTexture = GL_TEXTURE0;
    GLint sourceUnit = 0;
    GLint originalSourceBinding = 0;

    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebuffer);
    if (drawFramebuffer == 0) { skipOnce(0, "default-draw-framebuffer"); return; }

    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &colorType);
    if (colorType != GL_TEXTURE) { skipOnce(1, "target-not-texture"); return; }

    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &colorTexture);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &colorLevel);
    if (colorTexture <= 0) { skipOnce(2, "no-color-attachment"); return; }

    GLint sceneLoc = glGetUniformLocation(mainProgram, "_BlitTexture");
    if (sceneLoc < 0) { skipOnce(3, "blit-source-uniform-missing"); return; }
    glGetUniformiv(mainProgram, sceneLoc, &sourceUnit);
    if (sourceUnit < 0 || sourceUnit >= 32) { skipOnce(4, "invalid-blit-unit"); return; }

    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
    glActiveTexture(GL_TEXTURE0 + sourceUnit);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &originalSourceBinding);
    glActiveTexture(activeTexture);
    if (originalSourceBinding == 0 || originalSourceBinding == colorTexture) {
        // Avoid a texture feedback loop if Unity uses the same texture for
        // source and destination. A separate copy step would be required.
        if (!resources.failureLogged) {
            ALPHA_LOG("Alpha patch skipped: no separate source texture (src=%d dst=%d)",
                originalSourceBinding, colorTexture);
            resources.failureLogged = true;
        }
        skipOnce(5, "blit-source-binding-invalid-or-feedback");
        return;
    }

    if (!EnsureResources()) { skipOnce(6, "resources-init-failed"); return; }
    auto& r = resources;

    GLint viewport[4] = {};
    GLint previousProgram = 0;
    GLint previousVAO = 0;
    GLint unit0Binding = 0;
    GLboolean writeMask[4] = {};
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_CURRENT_PROGRAM, &previousProgram);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previousVAO);
    glGetBooleanv(GL_COLOR_WRITEMASK, writeMask);

    const GLboolean depthEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean stencilEnabled = glIsEnabled(GL_STENCIL_TEST);
    const GLboolean blendEnabled = glIsEnabled(GL_BLEND);
    const GLboolean cullEnabled = glIsEnabled(GL_CULL_FACE);
    const GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean alphaToCoverageEnabled = glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
    const GLboolean rasterDiscardEnabled = glIsEnabled(GL_RASTERIZER_DISCARD);

    // Query the depth/eye count of the XR texture array. Temporarily bind
    // the texture on unit 0 and restore the old binding afterward.
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &unit0Binding);
    glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(colorTexture));
    GLint layers = 0, width = 0, height = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, colorLevel, GL_TEXTURE_DEPTH, &layers);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, colorLevel, GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, colorLevel, GL_TEXTURE_HEIGHT, &height);
    glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(unit0Binding));

    const bool hasDepth = r.depthReady && glIsTexture(r.depthCopy) == GL_TRUE &&
                          r.depthWidth == width && r.depthHeight == height &&
                          r.depthLayers == layers;
    const bool uiEnabled = GraphicsTweaks::Passthrough::UIAlphaOpacity::IsEnabled();
    if (uiEnabled) RefreshUIMaskForRenderScale();
    const bool uiTextureValid = uiEnabled && r.uiReady && r.uiDraws > 0 &&
                                r.uiMask != 0 && glIsTexture(r.uiMask) == GL_TRUE;
    const bool hasUI = uiEnabled && r.uiReady && r.uiDraws > 0 &&
                       uiTextureValid && r.uiWidth == width && r.uiHeight == height;
    GLint maxUnits = 0;
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &maxUnits);
    GLint nextUnit = maxUnits - 1;
    const auto reserveUnit = [&]() {
        while (nextUnit == sourceUnit) --nextUnit;
        return nextUnit--;
    };
    const GLint scratchUnit = reserveUnit();
    const GLint uiUnit = reserveUnit();
    const GLint wallUnit = reserveUnit();
    const GLint wallDepthUnit = reserveUnit();
    const bool useUI = hasUI && uiUnit >= 0;
    const bool wallTextureValid = r.wallMask && r.wallDepth &&
        glIsTexture(r.wallMask) == GL_TRUE &&
        glIsTexture(r.wallDepth) == GL_TRUE;
    const bool useWall = GraphicsTweaks::Passthrough::DistortedWallProbe::IsDistortedMode() &&
        uiEnabled && hasDepth && r.wallReady && r.wallDraws > 0 &&
        wallTextureValid && r.wallWidth == width && r.wallHeight == height &&
        r.wallSourceColor == r.depthSourceColor &&
        r.wallSourceFbo == r.depthSourceFbo &&
        r.wallSourceColor == colorTexture &&
        wallUnit >= 0 && wallDepthUnit >= 0;
    // Validated GT #16 countdown fix: apply on EVERY Resume.exit,
    // only when a matching HD wall is active and Unity has supplied
    // a single scene-depth snapshot. Resume normal depth-solid alpha
    // immediately when a second depth capture becomes available.
    const unsigned resumeSequence = pauseProbeResumeSequence.load(std::memory_order_relaxed);
    const long long resumeAgeMs = ResumeWindowAgeMs();
    const bool suppressSceneDepthSolid = resumeSequence > 0 &&
        resumeAgeMs >= 0 &&
        pauseProbePhase.load(std::memory_order_relaxed) == 0 &&
        r.depthCopiesThisComposite == 1 &&
        useWall && r.sceneDepthSolidLocation >= 0;
    if (resumeAgeMs >= 0 && useWall && pauseProbeFixLogs < 180 &&
        (resumeSequence != pauseProbeFixPreviousResume ||
         suppressSceneDepthSolid != pauseProbeFixPreviousActive ||
         pauseProbeCompositeSerial % 8 == 0)) {
        ++pauseProbeFixLogs;
        pauseProbeFixPreviousResume = resumeSequence;
        pauseProbeFixPreviousActive = suppressSceneDepthSolid;
        GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTPauseProbe",
            "GT_PAUSE SCENE_DEPTH_FIX resume=%u ageMs=%lld copies=%u "
            "useWall=%d useUI=%d active=%d uniform=%d "
            "sourceFBO=%d sourceColor=%d",
            resumeSequence, resumeAgeMs, r.depthCopiesThisComposite,
            useWall ? 1 : 0, useUI ? 1 : 0, suppressSceneDepthSolid ? 1 : 0,
            r.sceneDepthSolidLocation, r.depthSourceFbo, r.depthSourceColor);
    }
    if (useWall && useUI) {
        static thread_local bool shadowProbeLogged = false;
        if (!shadowProbeLogged) {
            GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTDistortProbe",
                "GT_DISTORT UI shadow experiment ACTIVE: skip original UI coverage "
                "only at depth-confirmed HD wall core pixels");
            shadowProbeLogged = true;
        }
    }
    if (GraphicsTweaks::Passthrough::DistortedWallProbe::IsDistortedMode()) {
        const unsigned serial = ++r.wallComposites;
        if (r.wallDraws != r.wallPreviousDraws) {
            if (r.wallDrawTransitionLogs < 80) {
                GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTDistortProbe",
                    "GT_DISTORT wall draw-count transition #%u composite=%u "
                    "mirroredDraws=%u->%u lastProgram=%u useWall=%d "
                    "wallSource=%d/%d depthSource=%d/%d",
                    ++r.wallDrawTransitionLogs, serial, r.wallPreviousDraws,
                    r.wallDraws, r.wallLastProgram, useWall ? 1 : 0,
                    r.wallSourceFbo, r.wallSourceColor,
                    r.depthSourceFbo, r.depthSourceColor);
            }
            r.wallPreviousDraws = r.wallDraws;
        }
        const unsigned reason =
            !r.wallReady ? 1u : r.wallDraws == 0 ? 2u :
            !hasDepth ? 3u : !wallTextureValid ? 4u :
            (r.wallWidth != width || r.wallHeight != height) ? 5u :
            (r.wallSourceFbo != r.depthSourceFbo ||
             r.wallSourceColor != r.depthSourceColor) ? 6u :
            r.wallSourceColor != colorTexture ? 7u :
            wallUnit < 0 || wallDepthUnit < 0 ? 8u : 0u;
        const bool changed = reason != r.wallPreviousReason;
        if (serial <= 14 || serial % 240 == 0 ||
            (changed && r.wallCompositeTransitions++ < 24)) {
            GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTDistortProbe",
                "GT_DISTORT alpha composite #%u useWall=%d reason=%u "
                "wallFBO=%d wallColor=%d wallSize=%dx%d wallDraws=%u "
                "depthFBO=%d depthColor=%d depthReady=%d targetColor=%d",
                serial, useWall ? 1 : 0, reason,
                r.wallSourceFbo, r.wallSourceColor, r.wallWidth, r.wallHeight,
                r.wallDraws, r.depthSourceFbo, r.depthSourceColor,
                hasDepth ? 1 : 0, colorTexture);
        }
        r.wallPreviousReason = reason;
    }

    // One summary refers to the draw calls between the previous MainEffect
    // and this one. The sidecar currently holds only ONE source FBO; knowing
    // which source won is essential before attempting any routing changes.
    if (uiEnabled) {
        enum UIReason : unsigned {
            Used = 0, UsedOtherColor, NoCandidates, RejectedCandidates, NoPendingMask,
            NoMaskDraws, InvalidTexture, SizeMismatch, NoTextureUnit
        };
        const UIReason reason =
            r.uiCandidateDraws == 0 ? NoCandidates :
            (!r.uiReady && r.uiRejectedDraws > 0) ? RejectedCandidates :
            !r.uiReady ? NoPendingMask :
            r.uiDraws == 0 ? NoMaskDraws :
            !uiTextureValid ? InvalidTexture :
            (r.uiWidth != width || r.uiHeight != height) ? SizeMismatch :
            uiUnit < 0 ? NoTextureUnit :
            r.uiSourceColor != colorTexture ? UsedOtherColor : Used;
        constexpr const char* reasons[] = {
            "used-same-color-attachment", "used-other-color-attachment",
            "no-eligible-ui-draws", "all-candidates-rejected",
            "no-pending-mask", "mask-has-no-draws", "mask-texture-invalid",
            "mask-size-mismatch", "no-texture-unit"
        };
        const unsigned serial = ++r.uiDiagnosticComposites;
        const bool changed = static_cast<unsigned>(reason) != r.uiLastReason;
        const bool first = serial <= 12;
        const bool periodic = serial % 240 == 0;
        const bool transition = changed && r.uiReasonTransitionLogs < 20;
        if (first || periodic || transition) {
            UI_LOG("UI_MASK composite #%u reason=%s apply=%d targetFBO=%d targetColor=%d blitSource=%d targetSize=%dx%dx%d maskFBO=%d maskColor=%d maskSize=%dx%d ready=%d texValid=%d maskDraws=%u eligible=%u rejected=%u otherSource=%u lastCandidate=%d/%d/%dx%d lastRejected=%d/%d/%dx%d lastProgram=%u scaleGen=%u",
                   serial, reasons[reason], useUI ? 1 : 0,
                   drawFramebuffer, colorTexture, originalSourceBinding, width, height, layers,
                   r.uiSourceFramebuffer, r.uiSourceColor, r.uiWidth, r.uiHeight,
                   r.uiReady ? 1 : 0, uiTextureValid ? 1 : 0, r.uiDraws,
                   r.uiCandidateDraws, r.uiRejectedDraws, r.uiOtherSourceDraws,
                   r.uiLastCandidateFbo, r.uiLastCandidateColor,
                   r.uiLastCandidateWidth, r.uiLastCandidateHeight,
                   r.uiLastRejectedFbo, r.uiLastRejectedColor,
                   r.uiLastRejectedWidth, r.uiLastRejectedHeight,
                   r.uiLastMirroredProgram, r.uiRenderScaleGeneration);
            if (transition) ++r.uiReasonTransitionLogs;
        }
        r.uiLastReason = reason;
    }

    if (layers != 2 || width <= 0 || height <= 0 || scratchUnit < 0) {
        if (!r.failureLogged) {
            ALPHA_LOG("Alpha patch skipped: unsupported target %dx%dx%d", width, height, layers);
            r.failureLogged = true;
        }
        glActiveTexture(activeTexture);
        return;
    }

    GLint scratchBinding = 0, scratchSampler = 0;
    GLint uiBinding = 0, uiSampler = 0;
    GLint wallBinding = 0, wallSampler = 0;
    GLint wallDepthBinding = 0, wallDepthSampler = 0;
    if (useWall) {
        glActiveTexture(GL_TEXTURE0 + wallUnit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &wallBinding);
        glGetIntegerv(GL_SAMPLER_BINDING, &wallSampler);
        glBindTexture(GL_TEXTURE_2D_ARRAY, r.wallMask);
        glBindSampler(wallUnit, 0);
        glActiveTexture(GL_TEXTURE0 + wallDepthUnit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &wallDepthBinding);
        glGetIntegerv(GL_SAMPLER_BINDING, &wallDepthSampler);
        glBindTexture(GL_TEXTURE_2D_ARRAY, r.wallDepth);
        glBindSampler(wallDepthUnit, 0);
    }
    if (useUI) {
        glActiveTexture(GL_TEXTURE0 + uiUnit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &uiBinding);
        glGetIntegerv(GL_SAMPLER_BINDING, &uiSampler);
        glBindTexture(GL_TEXTURE_2D_ARRAY, r.uiMask);
        glBindSampler(uiUnit, 0);
    }
    if (hasDepth) {
        glActiveTexture(GL_TEXTURE0 + scratchUnit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &scratchBinding);
        glGetIntegerv(GL_SAMPLER_BINDING, &scratchSampler);
        glBindTexture(GL_TEXTURE_2D_ARRAY, r.depthCopy);
        glBindSampler(scratchUnit, 0);
    }
    glActiveTexture(activeTexture);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r.framebuffer);
    glBindVertexArray(r.vao);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_RASTERIZER_DISCARD);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    glViewport(0, 0, width, height);

    // A multiview color attachment lets one draw cover both eye layers.
    // Never assume support based only on an extension string: shader link
    // and framebuffer completeness are checked before replacing the draws.
    bool multiview = false;
    if (static_cast<GLuint>(colorTexture) != r.multiviewRejectedColor &&
        EnsureMultiviewAlphaProgram()) {
        GetAttachMultiview()(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            static_cast<GLuint>(colorTexture), colorLevel, 0, 2);
        multiview =
            glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (!multiview) {
            r.multiviewRejectedColor = static_cast<GLuint>(colorTexture);
            __android_log_print(ANDROID_LOG_WARN, "GraphicsTweaks",
                "GT_BLOOM_MV_ALPHA framebuffer incomplete; using per-eye fallback");
        }
    }
    glUseProgram(multiview ? r.multiviewAlphaProgram : r.program);

    // Use the same source texture unit/sampler as Unity's _BlitTexture.
    // Both program variants run exactly the same fragment equations.
    glUniform1i(multiview ? r.mv.scene : r.sceneLocation, sourceUnit);
    glUniform1i(multiview ? r.mv.depth : r.depthLocation, scratchUnit);
    glUniform1i(multiview ? r.mv.haveDepth : r.haveDepthLocation,
                hasDepth ? 1 : 0);
    glUniform1i(multiview ? r.mv.sceneDepthSolid : r.sceneDepthSolidLocation,
                suppressSceneDepthSolid ? 0 : 1);
    glUniform1i(multiview ? r.mv.wall : r.wallLocation, useWall ? wallUnit : 0);
    glUniform1i(multiview ? r.mv.wallDepth : r.wallDepthLocation,
                useWall ? wallDepthUnit : 0);
    glUniform1i(multiview ? r.mv.haveWall : r.haveWallLocation, useWall ? 1 : 0);
    glUniform1i(multiview ? r.mv.ui : r.uiLocation, useUI ? uiUnit : 0);
    glUniform1i(multiview ? r.mv.haveUI : r.haveUiLocation, useUI ? 1 : 0);
    glUniform1f(multiview ? r.mv.low : r.lowLocation, kAlphaLow);
    glUniform1f(multiview ? r.mv.high : r.highLocation, kAlphaHigh);

    bool patched = true;
    if (multiview) {
        DrawOriginal(GL_TRIANGLES, 0, 3);
        static thread_local bool logged = false;
        if (!logged) {
            logged = true;
            __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
                "GT_BLOOM_MV_ALPHA draw: 2 eyes in one draw (%dx%d)",
                width, height);
        }
    } else {
        for (GLint eye = 0; eye < 2; ++eye) {
            glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                static_cast<GLuint>(colorTexture), colorLevel, eye);
            GLenum status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
            if (status != GL_FRAMEBUFFER_COMPLETE) {
                if (!r.failureLogged) {
                    ALPHA_LOG("Per-eye target incomplete: eye=%d GL status=0x%x",
                              eye, status);
                    r.failureLogged = true;
                }
                patched = false;
                break;
            }
            glUniform1i(r.layerLocation, eye);
            // Verified fallback: exactly the original two per-eye draws.
            DrawOriginal(GL_TRIANGLES, 0, 3);
        }
    }

    // Restore all GL state that we changed.
    if (useWall) {
        glActiveTexture(GL_TEXTURE0 + wallDepthUnit);
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(wallDepthBinding));
        glBindSampler(wallDepthUnit, static_cast<GLuint>(wallDepthSampler));
        glActiveTexture(GL_TEXTURE0 + wallUnit);
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(wallBinding));
        glBindSampler(wallUnit, static_cast<GLuint>(wallSampler));
    }
    if (useUI) {
        glActiveTexture(GL_TEXTURE0 + uiUnit);
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(uiBinding));
        glBindSampler(uiUnit, static_cast<GLuint>(uiSampler));
    }
    if (hasDepth) {
        glActiveTexture(GL_TEXTURE0 + scratchUnit);
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(scratchBinding));
        glBindSampler(scratchUnit, static_cast<GLuint>(scratchSampler));
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(unit0Binding));
    glActiveTexture(activeTexture);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(drawFramebuffer));
    glUseProgram(static_cast<GLuint>(previousProgram));
    glBindVertexArray(static_cast<GLuint>(previousVAO));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glColorMask(writeMask[0], writeMask[1], writeMask[2], writeMask[3]);
    if (depthEnabled) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (stencilEnabled) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
    if (blendEnabled) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (cullEnabled) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if (scissorEnabled) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
    if (alphaToCoverageEnabled) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE); else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    if (rasterDiscardEnabled) glEnable(GL_RASTERIZER_DISCARD); else glDisable(GL_RASTERIZER_DISCARD);

    // The first composited frame is intentionally allowed to use fallback.
    // Report the first successful depth-assisted frame even if we already
    // reported a fallback frame during startup.
    if (patched && (!r.successLogged || (hasDepth && !r.depthSuccessLogged))) {
        ALPHA_LOG("Applied per-eye alpha reconstruction (depth=%s, copiesSinceComposite=%u)",
                  hasDepth ? "YES" : "NO/FALLBACK", r.depthCopiesThisComposite);
        r.successLogged = true;
        if (hasDepth) r.depthSuccessLogged = true;
    }
    if (!hasDepth && !r.fallbackLogged) {
        ALPHA_LOG("No matching pre-invalidation depth snapshot; using GT #6 brightness fallback");
        ALPHA_LOG("Depth diagnostic totals: invalidateCalls=%u depthCandidates=%u successfulCopies=%u",
                  invalidateCallCount.load(std::memory_order_relaxed),
                  depthTextureCandidateCount.load(std::memory_order_relaxed),
                  depthCopySuccessCount.load(std::memory_order_relaxed));
        r.fallbackLogged = true;
    }
    if (r.frameSummaryLogs < 8) {
        ALPHA_LOG("GT13 composite snapshot summary: depth=%s captures=%u sourceFBO=%d sourceDepth=%d sourceColor=%d",
                  hasDepth ? "YES" : "NO", r.depthCopiesThisComposite,
                  r.depthSourceFbo, r.depthSourceTexture, r.depthSourceColor);
        ++r.frameSummaryLogs;
    }
    // Separate bounded counter: frameSummaryLogs saturates at 8, so using
    // its '< 9' check logged every frame and flooded logcat.
    if (useUI && r.uiSummaryLogs < 12) {
        UI_LOG("UI_MASK post-MainEffect coverage combined: %u draws, %dx%dx2 (depth=%s)",
               r.uiDraws, r.uiWidth, r.uiHeight, hasDepth ? "YES" : "FALLBACK");
        ++r.uiSummaryLogs;
    }
    // A bounded render-thread trace for the 1-second pause/CONTINUE countdown.
    // This measures compositor timing, not headset pose or explicit pause state.
    if (GraphicsTweaks::Passthrough::DistortedWallProbe::IsDistortedMode()) {
        const auto now = PauseProbeClock::now();
        const auto elapsedMs = [](PauseProbeClock::time_point from,
                                  PauseProbeClock::time_point to) -> long long {
            return from.time_since_epoch().count() == 0 ? -1LL :
                std::chrono::duration_cast<std::chrono::milliseconds>(to - from).count();
        };
        const long long deltaMs = elapsedMs(pauseProbeLastComposite, now);
        const long long depthAgeMs = elapsedMs(pauseProbeLastDepthCopy, now);
        ++pauseProbeCompositeSerial;
        const long long resumeWindowMs = ResumeWindowAgeMs();
        if (resumeWindowMs >= 0 && pauseProbeWindowFrameLogs < 420 &&
            (pauseProbeCompositeSerial % 4 == 0 ||
             r.depthCopiesThisComposite != 1)) {
            ++pauseProbeWindowFrameLogs;
            GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTPauseProbe",
                "GT_PAUSE WINDOW resumeMs=%lld frame=%u copies=%u "
                "depthAgeMs=%lld depthSrc=%d/%d/%d target=%d/%d "
                "wallDraws=%u wallSource=%d/%d useWall=%d uiDraws=%u",
                resumeWindowMs, pauseProbeCompositeSerial,
                r.depthCopiesThisComposite, depthAgeMs,
                r.depthSourceFbo, r.depthSourceTexture, r.depthSourceColor,
                drawFramebuffer, colorTexture, r.wallDraws,
                r.wallSourceFbo, r.wallSourceColor, useWall ? 1 : 0, r.uiDraws);
        }
        const unsigned eventGen = pauseProbeEventGeneration.load(std::memory_order_relaxed);
        const bool eventChanged = eventGen != pauseProbeLastEventGeneration;
        pauseProbeLastEventGeneration = eventGen;
        const bool sourceChanged = pauseProbePreviousDepthFbo != r.depthSourceFbo ||
                                   pauseProbePreviousDepthColor != r.depthSourceColor;
        if (pauseProbePrinted < 2400 &&
            (pauseProbeCompositeSerial <= 8 ||
             pauseProbeCompositeSerial % 8 == 0 ||
             deltaMs > 80 || sourceChanged || eventChanged)) {
            GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTPauseProbe",
                "GT_PAUSE frame=%u deltaMs=%lld depthAgeMs=%lld depthGen=%llu "
                "depth=%d copies=%u depthSrc=%d/%d/%d target=%d/%d "
                "wallReady=%d wallDraws=%u useWall=%d uiReady=%d uiDraws=%u useUI=%d "
                "sourceChanged=%d phase=%d eventGen=%u eventAgeMs=%lld depthTargetMatch=%d",
                pauseProbeCompositeSerial, deltaMs, depthAgeMs,
                static_cast<unsigned long long>(pauseProbeSnapshotSerial),
                hasDepth ? 1 : 0, r.depthCopiesThisComposite,
                r.depthSourceFbo, r.depthSourceTexture, r.depthSourceColor,
                drawFramebuffer, colorTexture,
                r.wallReady ? 1 : 0, r.wallDraws, useWall ? 1 : 0,
                r.uiReady ? 1 : 0, r.uiDraws, useUI ? 1 : 0,
                sourceChanged ? 1 : 0,
                pauseProbePhase.load(std::memory_order_relaxed),
                eventGen,
                pauseProbeEventNs.load(std::memory_order_relaxed) == 0 ? -1LL :
                    (std::chrono::duration_cast<std::chrono::nanoseconds>(
                        now.time_since_epoch()).count() -
                     pauseProbeEventNs.load(std::memory_order_relaxed)) / 1000000LL,
                r.depthSourceColor == colorTexture ? 1 : 0);
            ++pauseProbePrinted;
        }
        pauseProbeLastComposite = now;
        pauseProbePreviousDepthFbo = r.depthSourceFbo;
        pauseProbePreviousDepthColor = r.depthSourceColor;
    }

    FinishBloomOnCompositeMetadata();
}


// Optional Bloom-ON fusion. The shader must be patched from the original
// Unity GLES source AND its link proven before these guards can replace the
// established MainEffect draw + separate full-resolution alpha pass.
// Missing/stale UI or wall capture -> preserve the original fallback.
bool TryDrawBloomOnMainEffectFused(GLuint program,
                                 void (*originalDraw)(GLenum, GLint, GLsizei)) {
    if (!originalDraw || !GraphicsTweaks::Passthrough::UIAlphaOpacity::IsEnabled() ||
        GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::IsRepairSession() ||
        !GraphicsTweaks::Passthrough::BloomOnMainEffectFusion::HasPatchedProgram(program))
        return false;
    // Report each rejected fused-draw stage once per render thread. This
    // is only reached if the patched GLSL linked with usable fusion uniforms.
    auto skip = [](unsigned reason, const char* name) -> bool {
        static thread_local unsigned reported = 0;
        const unsigned bit = 1u << reason;
        if (!(reported & bit)) {
            reported |= bit;
            __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
                "GT_BLOOM_MAIN_FUSE DRAW_GUARD_REJECT stage=%s", name);
        }
        return false;
    };
    auto& r = resources;
    if (!r.depthReady || !r.depthCopy ||
        glIsTexture(r.depthCopy) != GL_TRUE ||
        r.depthWidth < 256 || r.depthHeight < 256 ||
        r.depthLayers != 2 || r.depthCopiesThisComposite == 0)
        return skip(0, "depth-not-ready");

    GLint fbo = 0, kind = GL_NONE, target = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (fbo <= 0) return skip(1, "framebuffer-not-ready");
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind);
    if (kind != GL_TEXTURE) return skip(2, "framebuffer-not-texture");
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &target);
    if (target <= 0) return skip(3, "framebuffer-color-missing");

    RefreshUIMaskForRenderScale();
    const bool uiExpected = r.uiReady && r.uiDraws > 0;
    const bool uiValid = !uiExpected ||
        (r.uiMask && glIsTexture(r.uiMask) == GL_TRUE &&
         r.uiWidth == r.depthWidth && r.uiHeight == r.depthHeight);
    if (!uiValid) return skip(4, "ui-sidecar-mismatch");
    const bool useUI = uiExpected;

    const bool distorted = GraphicsTweaks::Passthrough::DistortedWallProbe::IsDistortedMode();
    const bool wallExpected = distorted && r.wallReady && r.wallDraws > 0;
    const bool wallValid = !wallExpected ||
        (r.wallMask && r.wallDepth &&
         glIsTexture(r.wallMask) == GL_TRUE &&
         glIsTexture(r.wallDepth) == GL_TRUE &&
         r.wallWidth == r.depthWidth && r.wallHeight == r.depthHeight &&
         r.wallSourceColor == r.depthSourceColor &&
         r.wallSourceFbo == r.depthSourceFbo &&
         r.wallSourceColor == target);
    if (!wallValid) return skip(5, "wall-sidecar-mismatch");
    const bool useWall = wallExpected;
    // When a known HD-wall candidate could not be captured, the original
    // compositor's conservative alpha policy is the only safe fallback.
    if (distorted && !useWall && r.wallDraws > 0)
        return skip(6, "wall-sidecar-absent");

    const unsigned resumeSequence =
        pauseProbeResumeSequence.load(std::memory_order_relaxed);
    const long long resumeAgeMs = ResumeWindowAgeMs();
    const bool suppressSolid = resumeSequence > 0 &&
        resumeAgeMs >= 0 &&
        pauseProbePhase.load(std::memory_order_relaxed) == 0 &&
        r.depthCopiesThisComposite == 1 && useWall &&
        r.sceneDepthSolidLocation >= 0;

    GraphicsTweaks::Passthrough::BloomOnMainEffectFusion::Frame frame{};
    frame.mainProgram = program;
    frame.colorOutput = static_cast<GLuint>(target);
    frame.sceneDepth = r.depthCopy;
    frame.uiMask = useUI ? r.uiMask : 0;
    frame.wallDepth = useWall ? r.wallDepth : 0;
    frame.expectedSceneFbo = r.depthSourceFbo;
    frame.width = r.depthWidth;
    frame.height = r.depthHeight;
    frame.haveUI = useUI;
    frame.haveWall = useWall;
    frame.suppressSolidDepth = suppressSolid;
    if (!GraphicsTweaks::Passthrough::BloomOnMainEffectFusion::TryDraw(
            frame, originalDraw))
        return skip(7, "gl-draw-state-or-texture-guard");

    if (distorted) ++pauseProbeCompositeSerial;
    FinishBloomOnCompositeMetadata();
    return true;
}

// Read-only GLES shader route audit. Count only calls observed AFTER hooks
// are installed (programs loaded earlier cannot be inferred from zeroes).
struct GTShaderRouteAudit {
    std::atomic<unsigned> sources{0};
    std::atomic<unsigned> fragmentSources{0};
    std::atomic<unsigned> compiles{0};
    std::atomic<unsigned> shaderBinary{0};
    std::atomic<unsigned> programBinary{0};
    std::atomic<unsigned> getProgramBinary{0};
    std::atomic<unsigned> links{0};
    std::atomic<unsigned> directProgram{0};
    std::atomic<unsigned> sourceCandidates{0};
};
GTShaderRouteAudit gtShaderRoute;
bool ShaderRouteLogSample(unsigned n) {
    return n <= 8 || (n != 0 && (n & (n - 1)) == 0);
}
void ShaderRouteSnapshot(const char* reason, GLuint program) {
    UI_LOG("GT_SHADER_ROUTE SNAPSHOT reason=%s program=%u "
           "source=%u fragmentSource=%u compile=%u shaderBinary=%u "
           "programBinary=%u getProgramBinary=%u link=%u "
           "directProgram=%u sourceCandidates=%u",
           reason, program,
           gtShaderRoute.sources.load(std::memory_order_relaxed),
           gtShaderRoute.fragmentSources.load(std::memory_order_relaxed),
           gtShaderRoute.compiles.load(std::memory_order_relaxed),
           gtShaderRoute.shaderBinary.load(std::memory_order_relaxed),
           gtShaderRoute.programBinary.load(std::memory_order_relaxed),
           gtShaderRoute.getProgramBinary.load(std::memory_order_relaxed),
           gtShaderRoute.links.load(std::memory_order_relaxed),
           gtShaderRoute.directProgram.load(std::memory_order_relaxed),
           gtShaderRoute.sourceCandidates.load(std::memory_order_relaxed));
}

// Caller address is captured at the hook boundary so it can identify the
// native module that submitted this binary (not an assumed cache path).
void ShaderRouteLogCaller(const char* route, GLuint program,
                          const void* returnAddress) {
    Dl_info info{};
    if (!returnAddress || !dladdr(returnAddress, &info) ||
        !info.dli_fname || !info.dli_fbase) {
        UI_LOG("GT_SHADER_ORIGIN %s program=%u callerUnknown=1", route, program);
        return;
    }
    const char* basename = std::strrchr(info.dli_fname, '/');
    basename = basename ? basename + 1 : info.dli_fname;
    const auto offset = reinterpret_cast<std::uintptr_t>(returnAddress) -
                        reinterpret_cast<std::uintptr_t>(info.dli_fbase);
    UI_LOG("GT_SHADER_ORIGIN %s program=%u callerModule=%s "
           "callerOffset=0x%llx",
           route, program, basename, static_cast<unsigned long long>(offset));
}
// Check only programs after a successful binary load. Uniform queries are
// read-only, do not bind programs, and don't change any GL state.
void ShaderRouteClassifyLoadedProgram(GLuint program, unsigned n,
                                      GLenum binaryformat, GLsizei length,
                                      const void* caller) {
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        UI_LOG("GT_SHADER_ROUTE PROGRAM_BINARY_RESULT call=%u program=%u "
               "linkOK=0 binaryFormat=0x%x bytes=%d",
               n, program, binaryformat, length);
        ShaderRouteLogCaller("BINARY_FAILED", program, caller);
        return;
    }
    const bool blade =
        glGetUniformLocation(program, "_MainTexSpeed") >= 0 &&
        glGetUniformLocation(program, "_Brightness") >= 0 &&
        glGetUniformLocation(program, "_TimeHelperOffset") >= 0;
    const bool wall =
        glGetUniformLocation(program, "_CutoutTexScale") >= 0 &&
        glGetUniformLocation(program, "_CustomFogHeightFogHeight") >= 0 &&
        glGetUniformLocation(program, "_BloomPrePassTexture") >= 0;
    const bool note =
        glGetUniformLocation(program, "_RimDarkening") >= 0 &&
        glGetUniformLocation(program, "_FinalColorMul") >= 0 &&
        glGetUniformLocation(program, "_EnvironmentReflectionCube") >= 0;
    if (ShaderRouteLogSample(n) || blade || wall || note) {
        GLint uniforms = 0;
        glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
        UI_LOG("GT_SHADER_ROUTE PROGRAM_BINARY_RESULT call=%u program=%u "
               "linkOK=1 uniforms=%d bladeCandidate=%d wallCandidate=%d "
               "noteCandidate=%d binaryFormat=0x%x bytes=%d",
               n, program, uniforms, blade ? 1 : 0, wall ? 1 : 0,
               note ? 1 : 0, binaryformat, length);
        ShaderRouteLogCaller(note ? "NOTE_BINARY" :
                             blade ? "BLADE_BINARY" :
                             wall ? "WALL_BINARY" : "OTHER_BINARY",
                             program, caller);
    }
}
// Distinguish Unity generating a binary in this process from Unity loading
// a previously saved one. This is an observer and preserves output values.
MAKE_HOOK(MainEffectAlpha_AuditGetProgramBinary, (static_cast<void*>(nullptr)),
          void, GLuint program, GLsizei bufSize, GLsizei* length,
          GLenum* binaryFormat, void* binary) {
    const void* caller =
        __builtin_extract_return_addr(__builtin_return_address(0));
    const unsigned n = gtShaderRoute.getProgramBinary.fetch_add(
        1, std::memory_order_relaxed) + 1;
    MainEffectAlpha_AuditGetProgramBinary(program, bufSize, length,
                                         binaryFormat, binary);
    if (!GraphicsTweaks::Passthrough::BloomOffDepthAudit::IsExperimentalAAOnlyEnabled())
        return;
    if (ShaderRouteLogSample(n)) {
        UI_LOG("GT_SHADER_ROUTE GET_PROGRAM_BINARY call=%u program=%u "
               "bufferSize=%d bytes=%d format=0x%x forwarded=1",
               n, program, bufSize, length ? *length : -1,
               binaryFormat ? *binaryFormat : 0);
        ShaderRouteLogCaller("EXPORT_BINARY", program, caller);
    }
}

// Test R: file-backed Unity shader-program cache audit and opt-in miss.
// The 1.47 loader in UnityShaderCache.cpp is strictly verified by instruction
// signatures before installing the hook. It takes its filename in ARM64 x3
// and returns a success bit in w0. Returning zero makes its caller take the
// existing fallback path, without changing any GLES objects or cache files.
constexpr std::uint64_t kTestRFNVOffset = 14695981039346656037ULL;
constexpr std::uint64_t kTestRFNVPrime = 1099511628211ULL;
struct TestRCacheContext {
    const char* path = nullptr;
    std::uint64_t pathHash = 0;
    bool active = false;
};
thread_local TestRCacheContext testRCacheContext{};
// Persist MainEffect program-binary data until the actual MainEffect draw.
// Startup logcat can drop a burst of hook-install/shader-load messages, so
// the render-side report repeats the identity without new per-frame GL calls.
struct BloomBinaryIdentity {
    GLuint program = 0;
    GLenum format = 0;
    GLsizei bytes = 0;
    std::uint64_t pathHash = 0;
    std::uint64_t payloadHash = 0;
    bool fromVerifiedLoader = false;
};
std::mutex bloomIdentityMutex;
BloomBinaryIdentity bloomLastMainBinary{};
std::atomic<GLuint> bloomLastMainLink{0};
std::atomic<int> bloomCacheLoaderSignature{-1};
std::atomic<int> bloomBinaryHookFound{-1};
std::atomic<unsigned> bloomMainBinaryLoads{0};
std::atomic<unsigned> bloomMainSourceLinks{0};
// This experiment applies to exactly the captured Quest 1.45.3 MainEffect
// cache entry, NOT all bloom or all shader binaries.
constexpr std::uint64_t kBloomExactPath = 0xb15ea00f1da17c4eULL;
constexpr std::uint64_t kBloomExactPayload = 0xcbaf508ca239bcddULL;
constexpr GLsizei kBloomExactPayloadBytes = 3171;
// The same GLES driver has also written this verified fused-source cache
// variant. The runtime still validates fusion uniforms and draw state; this
// identity only avoids labelling a known good cache hit as an error.
constexpr std::uint64_t kBloomKnownPatchedPayload = 0xafa78c2953d45ae9ULL;
constexpr GLsizei kBloomKnownPatchedBytes = 3965;
constexpr const char* kBloomExactBasename =
    "89cba217191068b475d0af03c19fce58";
std::atomic<bool> bloomExactMissConsumed{false};
std::atomic<bool> bloomExactMissVerificationFailed{false};

void ReportBloomMainEffectRoute(GLuint program) {
    BloomBinaryIdentity binary{};
    {
        std::lock_guard guard(bloomIdentityMutex);
        binary = bloomLastMainBinary;
    }
    const bool matching = binary.program == program;
    __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
        "GT_BLOOM_MAIN_ACTIVE program=%u matchedBinary=%d "
        "binaryProgram=%u bytes=%d format=0x%x "
        "cacheLoaderSignature=%d binaryHookFound=%d "
        "mainBinaryLoads=%u mainSourceLinks=%u lastLinkedProgram=%u "
        "pathHash=%016llx binaryHash=%016llx fromVerifiedLoader=%d "
        "exactMissConsumed=%d",
        program, matching ? 1 : 0, binary.program,
        matching ? binary.bytes : 0, matching ? binary.format : 0,
        bloomCacheLoaderSignature.load(std::memory_order_relaxed),
        bloomBinaryHookFound.load(std::memory_order_relaxed),
        bloomMainBinaryLoads.load(std::memory_order_relaxed),
        bloomMainSourceLinks.load(std::memory_order_relaxed),
        bloomLastMainLink.load(std::memory_order_relaxed),
        static_cast<unsigned long long>(matching ? binary.pathHash : 0),
        static_cast<unsigned long long>(matching ? binary.payloadHash : 0),
        matching && binary.fromVerifiedLoader ? 1 : 0,
        bloomExactMissConsumed.load(std::memory_order_relaxed) ? 1 : 0);
}
std::uint64_t TestRHashBytes(const void* buffer, size_t length) {
    if (!buffer || length == 0 || length > 1024 * 1024) return 0;
    auto* bytes = static_cast<const unsigned char*>(buffer);
    std::uint64_t h = kTestRFNVOffset;
    for (size_t i = 0; i < length; ++i)
        h = (h ^ bytes[i]) * kTestRFNVPrime;
    return h;
}
std::uint64_t TestRHashPath(const char* path) {
    if (!path) return 0;
    std::uint64_t h = kTestRFNVOffset;
    for (size_t i = 0; i < 2048; ++i) {
        const unsigned char c = static_cast<unsigned char>(path[i]);
        if (!c) return i == 0 ? 0 : h;
        h = (h ^ c) * kTestRFNVPrime;
    }
    return 0; // an unterminated/oversized path is never eligible
}
const char* TestRBasename(const char* path) {
    if (!path) return "(null)";
    const char* lastSlash = std::strrchr(path, '/');
    return lastSlash ? lastSlash + 1 : path;
}
// Read only the payload after Unity's 12-byte cache header. The original
// loader uses the same 12-byte offset for glProgramBinary. This verification
// only happens if the opted-in path fingerprint matches; any I/O failure
// passes the original loader through untouched.
bool TestRVerifyCachePayload(const char* path,
                             std::uint64_t expectedPayloadHash,
                             GLsizei* payloadBytes = nullptr,
                             std::uint64_t* actualPayloadHash = nullptr) {
    if (!path || !expectedPayloadHash) return false;
    FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file); return false;
    }
    const long length = std::ftell(file);
    if (length <= 12 || length > 1024 * 1024 ||
        std::fseek(file, 12, SEEK_SET) != 0) {
        std::fclose(file); return false;
    }
    const size_t payloadSize = static_cast<size_t>(length - 12);
    std::vector<unsigned char> payload(payloadSize);
    const size_t read = std::fread(payload.data(), 1, payloadSize, file);
    const bool error = std::ferror(file) != 0;
    std::fclose(file);
    if (error || read != payloadSize) return false;
    if (payloadBytes) *payloadBytes = static_cast<GLsizei>(payloadSize);
    const auto actual = TestRHashBytes(payload.data(), payload.size());
    if (actualPayloadHash) *actualPayloadHash = actual;
    return actual == expectedPayloadHash;
}
// Six integer/pointer arguments preserve AAPCS64 x0-x5. x3 is the filename.
// No attempt is made to identify loader variants by Unity version strings.
MAKE_HOOK(MainEffectAlpha_TestRUnityCacheLoad, (static_cast<void*>(nullptr)),
          std::uintptr_t, std::uintptr_t arg0, std::uintptr_t arg1,
          std::uintptr_t arg2, const char* path,
          std::uintptr_t arg4, std::uintptr_t arg5) {
    // Exactly ONE opt-in MainEffect cache miss for this experimental
    // branch. No cache deletion or binary mutation. Use the original
    // Unity fallback when the verified path + on-disk payload both match.
    // All mismatches go through Unity's original loader unchanged.
    if (!GraphicsTweaks::Passthrough::BloomOffDepthAudit::IsExperimentalAAOnlyEnabled()) {
        const std::uint64_t pathHash = TestRHashPath(path);
        if (!bloomExactMissConsumed.load(std::memory_order_acquire) &&
            GraphicsTweaks::Passthrough::BloomOnMainEffectFusion::SourceHooksReady() &&
            path && pathHash == kBloomExactPath &&
            std::strcmp(TestRBasename(path), kBloomExactBasename) == 0) {
            GLsizei bytes = 0;
            std::uint64_t actualHash = 0;
            const bool verified = TestRVerifyCachePayload(
                path, kBloomExactPayload, &bytes, &actualHash) &&
                bytes == kBloomExactPayloadBytes;
            if (verified) {
                bool expected = false;
                if (bloomExactMissConsumed.compare_exchange_strong(
                        expected, true, std::memory_order_acq_rel)) {
                    GraphicsTweaks::Passthrough::BloomOnMainEffectFusion::ArmOneShotSourceFusion();
                    __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
                        "GT_BLOOM_MAIN_MISS FORCED_ONCE pathHash=%016llx "
                        "binaryHash=%016llx bytes=%d basename=%.96s "
                        "loaderReturn=0 fileUnchanged=1",
                        static_cast<unsigned long long>(pathHash),
                        static_cast<unsigned long long>(kBloomExactPayload),
                        bytes, TestRBasename(path));
                    return 0;
                }
            } else {
                if (!bloomExactMissVerificationFailed.exchange(true)) {
                    // Unity may cache the patched shader after its first
                    // successful source compile. That known cached variant
                    // must load normally; never force another source miss.
                    const bool knownPatched =
                        actualHash == kBloomKnownPatchedPayload &&
                        bytes == kBloomKnownPatchedBytes;
                    __android_log_print(
                        knownPatched ? ANDROID_LOG_INFO : ANDROID_LOG_WARN,
                        "GraphicsTweaks",
                        knownPatched
                            ? "GT_BLOOM_MAIN_CACHE PATCHED_BINARY_PRESENT "
                              "hash=%016llx bytes=%d loaderUnchanged=1"
                            : "GT_BLOOM_MAIN_MISS VERIFICATION_REJECTED "
                              "actualHash=%016llx bytes=%d loaderUnchanged=1",
                        static_cast<unsigned long long>(actualHash), bytes);
                }
            }
        }
        // Read-only identity scope for all non-target shaders, preserving
        // the exact reference fallback used in the previous build.
        const TestRCacheContext previous = testRCacheContext;
        testRCacheContext = TestRCacheContext{path, pathHash, true};
        const std::uintptr_t result = MainEffectAlpha_TestRUnityCacheLoad(
            arg0, arg1, arg2, path, arg4, arg5);
        testRCacheContext = previous;
        return result;
    }
    return MainEffectAlpha_TestRUnityCacheLoad(arg0, arg1, arg2, path, arg4, arg5);
}

// Both binary entry points are forwarded unchanged. No payload is inspected.
MAKE_HOOK(MainEffectAlpha_AuditShaderBinary, (static_cast<void*>(nullptr)),
          void, GLsizei count, const GLuint* shaders, GLenum format,
          const void* binary, GLsizei length) {
    unsigned n = gtShaderRoute.shaderBinary.fetch_add(1, std::memory_order_relaxed) + 1;
    if (ShaderRouteLogSample(n))
        UI_LOG("GT_SHADER_ROUTE SHADER_BINARY call=%u count=%d "
               "format=0x%x bytes=%d forwarded=1", n, count, format, length);
    MainEffectAlpha_AuditShaderBinary(count, shaders, format, binary, length);
}
MAKE_HOOK(MainEffectAlpha_AuditProgramBinary, (static_cast<void*>(nullptr)),
          void, GLuint program, GLenum format, const void* binary, GLsizei length) {
    // Level 0 return address is the native caller of glProgramBinary.
    const void* caller =
        __builtin_extract_return_addr(__builtin_return_address(0));
    const unsigned n = gtShaderRoute.programBinary.fetch_add(
        1, std::memory_order_relaxed) + 1;
    if (ShaderRouteLogSample(n))
        UI_LOG("GT_SHADER_ROUTE PROGRAM_BINARY call=%u program=%u "
               "format=0x%x bytes=%d forwarded=1", n, program, format, length);
    MainEffectAlpha_AuditProgramBinary(program, format, binary, length);
    // Read-only route classification for the Bloom-ON fusion experiment.
    // This does not touch the payload or force Unity's cache to miss.
    GLint bloomBinaryLinked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &bloomBinaryLinked);
    if (bloomBinaryLinked == GL_TRUE &&
        glGetUniformLocation(program, "_MainEffectBloomTexture") >= 0 &&
        glGetUniformLocation(program, "_BloomIntensity") >= 0 &&
        glGetUniformLocation(program, "_BaseColorBoostThreshold") >= 0 &&
        glGetUniformLocation(program, "_BlitTexture") >= 0) {
        const std::uint64_t binaryHash =
            length > 0 ? TestRHashBytes(binary, static_cast<size_t>(length)) : 0;
        {
            std::lock_guard guard(bloomIdentityMutex);
            bloomLastMainBinary = BloomBinaryIdentity{
                program, format, length, testRCacheContext.pathHash,
                binaryHash, testRCacheContext.active
            };
        }
        bloomMainBinaryLoads.fetch_add(1, std::memory_order_relaxed);
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_BLOOM_MAIN_ROUTE confirmed=PROGRAM_BINARY program=%u "
            "format=0x%x bytes=%d (original binary unchanged)",
            program, format, length);
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_BLOOM_MAIN_CACHE verifiedLoader=%d pathHash=%016llx "
            "binaryHash=%016llx bytes=%d basename=%.96s",
            testRCacheContext.active ? 1 : 0,
            static_cast<unsigned long long>(testRCacheContext.pathHash),
            static_cast<unsigned long long>(binaryHash), length,
            TestRBasename(testRCacheContext.path));
    }
    if (!GraphicsTweaks::Passthrough::BloomOffDepthAudit::IsExperimentalAAOnlyEnabled())
        return; // The standard path incurs no post-load GL diagnostics.
    ShaderRouteClassifyLoadedProgram(program, n, format, length, caller);
    // Test U follow-up: trace the RenderDoc-verified bomb fragment program
    // even when it was NOT loaded inside the file-backed Unity loader.
    // Program 48 in the last capture had 411 active uniforms, standalone
    // _SimpleColor/_FinalColorMul and reflection cube, plus a cutout UBO.
    // This records the binary fingerprint and route WITHOUT modifying it.
    {
        GLint active = 0;
        glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &active);
        // Program 48 exposes the 411-uniform instanced cutout array even
        // though its fragment shader uses standalone SimpleColor / FinalMul.
        // Those standalone values can live in uniform blocks and therefore
        // must NOT be identified with glGetUniformLocation alone.
        bool bombCutout = false, simpleColor = false, finalColor = false;
        bool reflection = false;
        if (active >= 390 && active <= 470) {
            for (GLint i = 0; i < active; ++i) {
                std::array<GLchar, 160> name{};
                GLsizei chars = 0, n = 0; GLenum type = 0;
                glGetActiveUniform(program, static_cast<GLuint>(i),
                    static_cast<GLsizei>(name.size()), &chars, &n, &type,
                    name.data());
                if (chars <= 0) continue;
                const std::string_view uniform(name.data(),
                    static_cast<size_t>(chars));
                if (uniform == "PropsArray[0]._Cutout") bombCutout = true;
                else if (uniform == "_SimpleColor") simpleColor = true;
                else if (uniform == "_FinalColorMul") finalColor = true;
                else if (uniform == "_EnvironmentReflectionCube")
                    reflection = true;
            }
        }
        if (bombCutout && (simpleColor || finalColor || reflection)) {
            const std::uint64_t blobHash =
                length > 0 ? TestRHashBytes(binary, static_cast<size_t>(length)) : 0;
            UI_LOG("GT_AA_U BOMB_BINARY_ROUTE call=%u program=%u "
                   "uniforms=%d bytes=%d format=0x%x "
                   "binaryHash=%016llx pathHash=%016llx "
                   "fileLoaderActive=%d simpleColor=%d finalColor=%d "
                   "reflection=%d basename=%.96s binaryUnchanged=1",
                   n, program, active, length, format,
                   static_cast<unsigned long long>(blobHash),
                   static_cast<unsigned long long>(testRCacheContext.pathHash),
                   testRCacheContext.active ? 1 : 0,
                   simpleColor ? 1 : 0, finalColor ? 1 : 0,
                   reflection ? 1 : 0,
                   TestRBasename(testRCacheContext.path));
            ShaderRouteLogCaller("BOMB_BINARY_ROUTE", program, caller);
        }
    }
    // Program binaries are opaque. Use the already-loaded program's *active*
    // uniforms to classify these two RenderDoc-verified material families.
    // This audit determines exact cache path/payload hashes on first launch;
    // a matching opt-in selector on the NEXT launch reaches glShaderSource.
    if (testRCacheContext.active) {
        GLint uniforms = 0;
        glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
        if (uniforms >= 390 && uniforms <= 850) {
            bool bombCutout = false, handleColor = false, handleRim = false;
            const GLint inspect = std::min<GLint>(uniforms, 16);
            for (GLint i = 0; i < inspect; ++i) {
                std::array<GLchar, 160> name{};
                GLsizei written = 0; GLint arraySize = 0; GLenum uniformType = 0;
                glGetActiveUniform(program, static_cast<GLuint>(i),
                    static_cast<GLsizei>(name.size()), &written,
                    &arraySize, &uniformType, name.data());
                if (written <= 0) continue;
                const std::string_view n(name.data(), static_cast<size_t>(written));
                if (n == "PropsArray[0]._Cutout") bombCutout = true;
                if (n == "PropsArray[0]._Color") handleColor = true;
                if (n == "PropsArray[0]._RimLightColor") handleRim = true;
            }
            const bool handle = uniforms >= 760 && uniforms <= 850 &&
                handleColor && handleRim;
            const bool bomb = uniforms >= 390 && uniforms <= 470 && bombCutout;
            if (handle || bomb) {
                const auto blobHash = length > 0 ?
                    TestRHashBytes(binary, static_cast<size_t>(length)) : 0;
                UI_LOG("GT_AA_U CACHE_CANDIDATE family=%s program=%u "
                       "uniforms=%d bytes=%d pathHash=%016llx "
                       "binaryHash=%016llx verifiedLoader=1 "
                       "configFormat=pathHash:binaryHash basename=%.96s",
                       handle ? "HANDLE" : "BOMB", program, uniforms, length,
                       static_cast<unsigned long long>(testRCacheContext.pathHash),
                       static_cast<unsigned long long>(blobHash),
                       TestRBasename(testRCacheContext.path));
            }
        }
    }
    // Read-only fingerprint for NoteLW candidates. We also capture the exact
    // cache-path fingerprint through the verified nested Unity cache hook.
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked == GL_TRUE &&
        glGetUniformLocation(program, "_RimDarkening") >= 0 &&
        glGetUniformLocation(program, "_FinalColorMul") >= 0 &&
        glGetUniformLocation(program, "_EnvironmentReflectionCube") >= 0) {
        GLint uniforms = 0;
        glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
        const auto blobHash = length > 0 ?
            TestRHashBytes(binary, static_cast<size_t>(length)) : 0;
        UI_LOG("GT_NOTE_CACHE NOTE_MATCH program=%u activeUniforms=%d "
               "format=0x%x bytes=%d pathHash=0x%016llx "
               "binaryHash=0x%016llx fromVerifiedCacheLoader=%d "
               "basename=%.96s",
               program, uniforms, format, length,
               static_cast<unsigned long long>(testRCacheContext.pathHash),
               static_cast<unsigned long long>(blobHash),
               testRCacheContext.active ? 1 : 0,
               TestRBasename(testRCacheContext.path));
    }
}
MAKE_HOOK(MainEffectAlpha_AuditLinkProgram, (static_cast<void*>(nullptr)),
          void, GLuint program) {
    unsigned n = gtShaderRoute.links.fetch_add(1, std::memory_order_relaxed) + 1;
    if (ShaderRouteLogSample(n))
        UI_LOG("GT_SHADER_ROUTE LINK_PROGRAM call=%u program=%u forwarded=1", n, program);
    MainEffectAlpha_AuditLinkProgram(program);
    HandleBloomOnMainEffectLink(program);
    // Separate a normal glLinkProgram route from binary-loaded shaders.
    // Sample only at program creation/link, never on rendering hot paths.
    GLint bloomLinkLinked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &bloomLinkLinked);
    if (bloomLinkLinked == GL_TRUE &&
        glGetUniformLocation(program, "_MainEffectBloomTexture") >= 0 &&
        glGetUniformLocation(program, "_BloomIntensity") >= 0 &&
        glGetUniformLocation(program, "_BaseColorBoostThreshold") >= 0 &&
        glGetUniformLocation(program, "_BlitTexture") >= 0) {
        bloomMainSourceLinks.fetch_add(1, std::memory_order_relaxed);
        bloomLastMainLink.store(program, std::memory_order_relaxed);
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_BLOOM_MAIN_ROUTE confirmed=GL_LINK program=%u "
            "(shader source may still be unpatchable)", program);
    }
}
// GLES3.1 direct GLSL program creation bypasses glShaderSource as well.
MAKE_HOOK(MainEffectAlpha_AuditDirectProgram, (static_cast<void*>(nullptr)),
          GLuint, GLenum type, GLsizei count, const GLchar* const* strings) {
    unsigned n = gtShaderRoute.directProgram.fetch_add(1, std::memory_order_relaxed) + 1;
    if (ShaderRouteLogSample(n))
        UI_LOG("GT_SHADER_ROUTE DIRECT_PROGRAM call=%u type=0x%x count=%d "
               "forwarded=1", n, type, count);
    return MainEffectAlpha_AuditDirectProgram(type, count, strings);
}

// Final two AA-only geometry families: read-only original draw probe.
// Do NOT change alpha here until the relevant bomb/handle program is proven
// against a RenderDoc draw. Both fragment alpha and GL blend state matter.
// Restrict to original potentially opaque draw state on a stereo sRGB8 XR
// framebuffer; log a short uniform signature only ONCE per program and cap
// total diagnostic allocations per render thread.
void AuditAAUnresolvedOpaqueDraw(const char* route, GLsizei elementCount) {
    if (!GraphicsTweaks::Passthrough::BloomOffDepthAudit::WantsMsaaDirectRepair() ||
        !glIsEnabled(GL_DEPTH_TEST))
        return;
    const bool blendEnabled = glIsEnabled(GL_BLEND) == GL_TRUE;
    GLint rgbSrc = 0, rgbDst = 0, alphaSrc = 0, alphaDst = 0;
    glGetIntegerv(GL_BLEND_SRC_RGB, &rgbSrc);
    glGetIntegerv(GL_BLEND_DST_RGB, &rgbDst);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &alphaSrc);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &alphaDst);
    // Some bomb/handle shaders may have blending disabled entirely.
    // Observe them as well; only the zero/zero-alpha case is a confirmed
    // blend-state issue. No alpha changes are made for either category.
    if (blendEnabled &&
        (rgbSrc != GL_ONE || rgbDst != GL_ZERO ||
         alphaSrc != GL_ZERO || alphaDst != GL_ZERO)) return;
    GLboolean depthWrite = GL_FALSE, mask[4] = {};
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrite);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    if (depthWrite != GL_TRUE || !mask[0] || !mask[1] ||
        !mask[2] || !mask[3]) return;
    GLint program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if (program <= 0) return;
    static thread_local std::unordered_map<GLuint, bool> seen;
    if (seen.size() >= 96 ||
        seen.find(static_cast<GLuint>(program)) != seen.end()) return;
    GLint fbo = 0, objectType = GL_NONE, views = -1, encoding = 0, alphaBits = -1;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (fbo <= 0) return;
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &objectType);
    if (objectType != GL_TEXTURE) return;
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &views);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &alphaBits);
    if (views != 2 || encoding != GL_SRGB || alphaBits != 8) return;
    // Mark only after a validated XR draw; a menu/offscreen draw must
    // not hide this program's later gameplay appearance.
    seen.emplace(static_cast<GLuint>(program), true);
    GLint total = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &total);
    std::string fingerprint;
    if (total >= 0 && total <= 2048) {
        for (GLint i = 0; i < total; ++i) {
            std::array<GLchar, 120> name{};
            GLsizei chars = 0; GLint arraySize = 0; GLenum uniformType = 0;
            glGetActiveUniform(program, static_cast<GLuint>(i),
                static_cast<GLsizei>(name.size()), &chars, &arraySize,
                &uniformType, name.data());
            if (chars <= 0) continue;
            std::string_view n(name.data(), static_cast<size_t>(chars));
            if (n.starts_with("unity_") || n.starts_with("Xhlslcc_") ||
                n.starts_with("_Light") || n.starts_with("_SH") ||
                n.starts_with("hlslcc_")) continue;
            if (fingerprint.size() + n.size() + 1 > 700) break;
            if (!fingerprint.empty()) fingerprint += ",";
            fingerprint.append(n.data(), n.size());
        }
    }
    UI_LOG("GT_AA_LAST_TWO OPAQUE_CANDIDATE program=%d fbo=%d route=%s "
           "elements=%d blend=%d srcA=0x%x dstA=0x%x "
           "activeUniforms=%d fingerprint=[%s] "
           "bombOrHandleUnproven=1 blendUnchanged=1 drawUnchanged=1",
           program, fbo, route, elementCount, blendEnabled ? 1 : 0,
           alphaSrc, alphaDst, total, fingerprint.c_str());
}

// TEST Q: permanent alpha-only corrections for exact fragment programs.
// Each private GLSL uniform defaults to 0; only the original draw inside
// Bloom OFF + MSAA ON direct-to-XR gets uniform=1. Restore to 0 after
// the original draw. No extra geometry, GL blend or RGB modifications.
template<typename Draw>
void DrawWithTestQAlpha(Draw&& originalDraw) {
    if (!GraphicsTweaks::Passthrough::BloomOffDepthAudit::WantsMsaaDirectRepair() ||
        glIsEnabled(GL_BLEND) == GL_TRUE) {
        originalDraw();
        return;
    }
    GLint program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if (program <= 0) { originalDraw(); return; }

    const GLint bladeLoc = glGetUniformLocation(
        static_cast<GLuint>(program), "u_GT_Q_Blade_Enable");
    const GLint wallLoc = glGetUniformLocation(
        static_cast<GLuint>(program), "u_GT_Q_Wall_Enable");
    if (bladeLoc < 0 && wallLoc < 0) {
        // Read-only diagnostic: did a blade/wall program get compiled before
        // glShaderSource interception, or use a different GLSL variant?
        // Log only once per program; do not modify such draws.
        static thread_local std::unordered_map<GLuint, bool> reportedPrograms;
        if (reportedPrograms.emplace(static_cast<GLuint>(program), true).second) {
            const bool bladeCandidate =
                glGetUniformLocation(program, "_MainTexSpeed") >= 0 &&
                glGetUniformLocation(program, "_Brightness") >= 0 &&
                glGetUniformLocation(program, "_TimeHelperOffset") >= 0;
            const bool wallCandidate =
                glGetUniformLocation(program, "_CutoutTexScale") >= 0 &&
                glGetUniformLocation(program, "_CustomFogHeightFogHeight") >= 0 &&
                glGetUniformLocation(program, "_BloomPrePassTexture") >= 0;
            if (bladeCandidate || wallCandidate)
                UI_LOG("GT_OFF_AA_TEST_Q UNPATCHED_PROGRAM program=%d "
                       "bladeCandidate=%d wallCandidate=%d "
                       "noQUniform=1 originalDrawUnchanged=1",
                       program, bladeCandidate ? 1 : 0,
                       wallCandidate ? 1 : 0);
            if (bladeCandidate || wallCandidate)
                ShaderRouteSnapshot(bladeCandidate ? "Q1_MISSING" : "Q2_MISSING",
                                    static_cast<GLuint>(program));
        }
        originalDraw();
        return;
    }

    GLboolean mask[4] = {};
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    if (!mask[0] || !mask[1] || !mask[2] || !mask[3]) {
        originalDraw(); return;
    }
    GLint fbo = 0, kind = GL_NONE, views = 0, alphaBits = 0, encoding = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (fbo <= 0) { originalDraw(); return; }
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind);
    if (kind != GL_TEXTURE) { originalDraw(); return; }
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &views);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &alphaBits);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    if (views != 2 || alphaBits != 8 || encoding != GL_SRGB) {
        originalDraw(); return;
    }

    const bool blade = bladeLoc >= 0;
    const bool wall = wallLoc >= 0;
    if (blade) glUniform1f(bladeLoc, 1.0f);
    if (wall) glUniform1f(wallLoc, 1.0f);
    originalDraw();
    if (blade) glUniform1f(bladeLoc, 0.0f);
    if (wall) glUniform1f(wallLoc, 0.0f);

    static thread_local unsigned bladeCount = 0, wallCount = 0;
    unsigned n = blade ? ++bladeCount : ++wallCount;
    if (n <= 8 || n % 500 == 0) {
        UI_LOG("GT_OFF_AA_TEST_Q %s corrected=%u program=%d fbo=%d "
               "alphaUniformLoc=%d RGBUnchanged=1 depthUnchanged=1 "
               "blendUnchanged=1 noExtraDraw=1 alphaToCoverage=%d",
               blade ? "Q1_BLADE" : "Q2_WALL", n, program, fbo,
               blade ? bladeLoc : wallLoc,
               glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE) == GL_TRUE ? 1 : 0);
    }
}

// TEST O: precise original-draw alpha blend for the Custom/NoteLW shader
// identified in RenderDoc EID 806. Test N matched a DIFFERENT material.
// NoteLW computes source alpha from PropsArray[]._Color and rim factors,
// but its original alpha blend is ZERO/ZERO. Change ONLY alpha blending
// to ONE/ZERO, retaining the original RGB, shader, depth and stencil.
bool IsTestONoteLWMaterial(GLuint program) {
    static thread_local std::unordered_map<GLuint,bool> checked;
    auto it=checked.find(program);
    if(it!=checked.end())return it->second;
    bool found=false;
    GLint count=0;
    glGetProgramiv(program,GL_ACTIVE_UNIFORMS,&count);
    if(count>=8 && count<=2048) {
        bool color0=false,reflection=false,bloom=false,finalMul=false;
        bool rim=false,smooth=false;
        for(GLint i=0;i<count && i<1024;++i) {
            std::array<GLchar,160> buf{};
            GLsizei length=0;
            GLint size=0;
            GLenum type=0;
            glGetActiveUniform(program,static_cast<GLuint>(i),
                               static_cast<GLsizei>(buf.size()),
                               &length,&size,&type,buf.data());
            if(length<=0)continue;
            std::string_view name(buf.data(),static_cast<size_t>(length));
            if(name=="PropsArray[0]._Color") color0=true;
            else if(name=="_EnvironmentReflectionCube") reflection=true;
            else if(name=="_BloomPrePassTexture") bloom=true;
            else if(name=="_FinalColorMul") finalMul=true;
            else if(name=="_RimDarkening") rim=true;
            else if(name=="_Smoothness") smooth=true;
            if(color0&&reflection&&bloom&&finalMul&&rim&&smooth) {
                found=true;
                break;
            }
        }
    }
    checked.emplace(program,found);
    if(found) UI_LOG("GT_OFF_AA_NOTELW_O PROGRAM matched=%u activeUniforms=%d "
                    "signature=PropsColor+ReflectionCube+BloomPrePass+"
                    "FinalColorMul+RimDarkening+Smoothness",program,count);
    return found;
}

template<typename Draw>
void DrawWithTestONoteLWAlpha(Draw&& originalDraw) {
    if(!GraphicsTweaks::Passthrough::BloomOffDepthAudit::WantsMsaaDirectRepair() ||
       glIsEnabled(GL_BLEND)!=GL_TRUE ||
       glIsEnabled(GL_DEPTH_TEST)!=GL_TRUE ||
       glIsEnabled(GL_STENCIL_TEST)!=GL_TRUE) {
        originalDraw();return;
    }
    GLboolean depthWrite=GL_FALSE, mask[4]={};
    glGetBooleanv(GL_DEPTH_WRITEMASK,&depthWrite);
    if(!depthWrite){originalDraw();return;}
    GLint rgbSrc=0,rgbDst=0,aSrc=0,aDst=0;
    GLint eqRGB=0,eqA=0,depthFunc=0,stencilFunc=0;
    glGetIntegerv(GL_BLEND_SRC_RGB,&rgbSrc);
    glGetIntegerv(GL_BLEND_DST_RGB,&rgbDst);
    glGetIntegerv(GL_BLEND_SRC_ALPHA,&aSrc);
    glGetIntegerv(GL_BLEND_DST_ALPHA,&aDst);
    glGetIntegerv(GL_BLEND_EQUATION_RGB,&eqRGB);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA,&eqA);
    glGetIntegerv(GL_DEPTH_FUNC,&depthFunc);
    glGetIntegerv(GL_STENCIL_FUNC,&stencilFunc);
    if(rgbSrc!=GL_ONE || rgbDst!=GL_ZERO ||
       aSrc!=GL_ZERO || aDst!=GL_ZERO ||
       eqRGB!=GL_FUNC_ADD || eqA!=GL_FUNC_ADD ||
       depthFunc!=GL_LEQUAL || stencilFunc!=GL_ALWAYS) {
        originalDraw();return;
    }
    glGetBooleanv(GL_COLOR_WRITEMASK,mask);
    if(!mask[0] || !mask[1] || !mask[2] || !mask[3]) {
        originalDraw();return;
    }
    GLint program=0,fbo=0,kind=GL_NONE,views=0,alphaBits=0,encoding=0;
    glGetIntegerv(GL_CURRENT_PROGRAM,&program);
    if(program<=0 || !IsTestONoteLWMaterial(static_cast<GLuint>(program))){
        originalDraw();return;
    }
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);
    if(fbo<=0){originalDraw();return;}
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,&kind);
    if(kind!=GL_TEXTURE){originalDraw();return;}
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR,&views);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING,&encoding);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE,&alphaBits);
    if(views!=2 || encoding!=GL_SRGB || alphaBits!=8){
        originalDraw();return;
    }

    // The source shader still controls alpha: no forced-1 opaque mask.
    // This preserves fragment coverage and any intended partial source A.
    // Newly compiled Test P shaders expose this private uniform.
    // If Unity loaded a cached program or a non-P variant, it is -1
    // and Test O's known-good alpha correction still runs unchanged.
    const GLint testPEnable = glGetUniformLocation(
        static_cast<GLuint>(program), "u_GT_NoteP_Enable");
    if (testPEnable < 0) {
        static thread_local std::unordered_map<GLuint, bool> reportedMissingP;
        if (reportedMissingP.emplace(static_cast<GLuint>(program), true).second) {
            // The absence of P means Test O still works, but note rim/bevel
            // alpha is not corrected. Investigate missing GLSL interception
            // without silently altering the working blend correction.
            GLint attachedCount = 0;
            glGetProgramiv(program, GL_ATTACHED_SHADERS, &attachedCount);
            UI_LOG("GT_OFF_AA_NOTELW_P UNAVAILABLE program=%d "
                   "matchedNoteLW=1 attachedShaders=%d "
                   "reason=uniformMissing originalNoteShaderUnchanged=1",
                   program, attachedCount);
            ShaderRouteSnapshot("P_MISSING", static_cast<GLuint>(program));
            if (attachedCount > 0) {
                std::array<GLuint, 16> shaders{};
                GLsizei num = 0;
                glGetAttachedShaders(program,
                    static_cast<GLsizei>(shaders.size()), &num, shaders.data());
                for (GLsizei i = 0; i < num; ++i) {
                    GLint type = 0, bytes = 0;
                    glGetShaderiv(shaders[i], GL_SHADER_TYPE, &type);
                    if (type != GL_FRAGMENT_SHADER) continue;
                    glGetShaderiv(shaders[i], GL_SHADER_SOURCE_LENGTH, &bytes);
                    if (bytes <= 0 || bytes > 4 * 1024 * 1024) {
                        UI_LOG("GT_OFF_AA_NOTELW_P FRAGMENT_SOURCE "
                               "program=%d bytes=%d available=0", program, bytes);
                        continue;
                    }
                    std::string text(static_cast<size_t>(bytes), '\0');
                    GLsizei written = 0;
                    glGetShaderSource(shaders[i], bytes, &written, text.data());
                    text.resize(static_cast<size_t>(std::max<GLsizei>(written, 0)));
                    UI_LOG("GT_OFF_AA_NOTELW_P FRAGMENT_SOURCE program=%d "
                           "bytes=%d rim=%d finalMul=%d expectedAlphaLine=%d",
                           program, written,
                           text.find("_RimDarkening") != std::string::npos,
                           text.find("_FinalColorMul") != std::string::npos,
                           text.find("SV_Target0.w = u_xlat16_2.w;") != std::string::npos);
                }
            }
        }
    }
    if(testPEnable>=0)glUniform1f(testPEnable,1.0f);
    glBlendFuncSeparate(GL_ONE,GL_ZERO,GL_ONE,GL_ZERO);
    originalDraw();
    glBlendFuncSeparate(static_cast<GLenum>(rgbSrc),
                        static_cast<GLenum>(rgbDst),
                        static_cast<GLenum>(aSrc),
                        static_cast<GLenum>(aDst));
    // The new shader uniform normally defaults to 0. Restore it to
    // keep the shader's exact ORIGINAL alpha formula in all other
    // draws, including Bloom ON or AA OFF.
    if(testPEnable>=0)glUniform1f(testPEnable,0.0f);
    static thread_local unsigned corrected=0;
    unsigned n=++corrected;
    if(n<=8 || n%500==0)
        UI_LOG("GT_OFF_AA_NOTELW_O corrected=%u fbo=%d program=%d "
               "srcRGB=ONE dstRGB=ZERO sourceAlpha=ZERO_TO_ONE "
               "destAlpha=ZERO testPEnableLoc=%d "
               "depthAndStereoUnchanged=1 noExtraDraw=1",
               n,fbo,program,testPEnable);
}

// Test S (handle): RenderDoc frame #2489 EID 744 shows an original
// glDrawElementsInstanced(192,2) of GraphicsTweaks/SimpleLitBloomVerified.
// Original RGB is ONE/ZERO while alpha is ZERO/ZERO. This experimental
// correction preserves source shader alpha ONLY for that draw signature
// and a matching SimpleLit uniform family on a verified stereo XR FBO.
// It does NOT replace output alpha with one or replay geometry.
bool IsTestSSimpleLitProgram(GLuint program) {
    static thread_local std::unordered_map<GLuint, bool> matched;
    if (auto it = matched.find(program); it != matched.end())
        return it->second;
    GLint total = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &total);
    // RenderDoc EID 744 is an INSTANCED SimpleLit variant. Test S's
    // previous matcher mistakenly expected the non-instanced variant:
    // activeUniforms=792, PropsArray[0]._Color/_TimeOffset/
    // _NominalDiffuseLevel/_RimLightColor, not _Metallic.
    // Query active names; those array members often live in Unity UBOs.
    bool color = false, timeOffset = false, nominal = false, rim = false;
    if (total >= 760 && total <= 850) {
        for (GLint i = 0; i < total; ++i) {
            std::array<GLchar, 160> name{};
            GLsizei chars = 0; GLint size = 0; GLenum type = 0;
            glGetActiveUniform(program, static_cast<GLuint>(i),
                static_cast<GLsizei>(name.size()), &chars, &size,
                &type, name.data());
            if (chars <= 0) continue;
            const std::string_view n(name.data(), static_cast<size_t>(chars));
            if (n == "PropsArray[0]._Color") color = true;
            else if (n == "PropsArray[0]._TimeOffset") timeOffset = true;
            else if (n == "PropsArray[0]._NominalDiffuseLevel") nominal = true;
            else if (n == "PropsArray[0]._RimLightColor") rim = true;
            if (color && timeOffset && nominal && rim) break;
        }
    }
    const bool ok = color && timeOffset && nominal && rim;
    matched.emplace(program, ok);
    if (ok)
        UI_LOG("GT_AA_HANDLE_S PROGRAM_MATCH program=%u activeUniforms=%d "
               "signature=InstancedSimpleLitColor+TimeOffset+Nominal+Rim",
               program, total);
    return ok;
}

template<typename Draw>
void DrawWithTestSHandleAlpha(GLsizei indices, GLsizei instances, Draw&& draw) {
    if (indices != 192 || instances != 2 ||
        !GraphicsTweaks::Passthrough::BloomOffDepthAudit::WantsMsaaDirectRepair()) {
        draw(); return;
    }

    GLint program = 0, srcRGB = 0, dstRGB = 0;
    GLint srcA = 0, dstA = 0, eqRGB = 0, eqA = 0, depthFunc = 0;
    GLboolean depthWrite = GL_FALSE, mask[4] = {};
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if (program <= 0) { draw(); return; }
    const bool blend = glIsEnabled(GL_BLEND) == GL_TRUE;
    const bool depth = glIsEnabled(GL_DEPTH_TEST) == GL_TRUE;
    const bool stencil = glIsEnabled(GL_STENCIL_TEST) == GL_TRUE;
    glGetIntegerv(GL_BLEND_SRC_RGB, &srcRGB);
    glGetIntegerv(GL_BLEND_DST_RGB, &dstRGB);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &srcA);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dstA);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &eqRGB);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &eqA);
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrite);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);

    const bool state = blend && depth && depthWrite == GL_TRUE &&
        srcRGB == GL_ONE && dstRGB == GL_ZERO &&
        srcA == GL_ZERO && dstA == GL_ZERO &&
        eqRGB == GL_FUNC_ADD && eqA == GL_FUNC_ADD &&
        depthFunc == GL_LEQUAL &&
        mask[0] && mask[1] && mask[2] && mask[3];
    if (!state) {
        static thread_local std::unordered_map<GLuint, bool> rejected;
        if (rejected.emplace(static_cast<GLuint>(program), true).second)
            UI_LOG("GT_AA_HANDLE_S STATE_REJECT program=%d "
                   "blend=%d depth=%d stencil=%d depthWrite=%d "
                   "rgb=%x/%x alpha=%x/%x depthFunc=%x",
                   program, blend ? 1 : 0, depth ? 1 : 0,
                   stencil ? 1 : 0, depthWrite ? 1 : 0,
                   srcRGB, dstRGB, srcA, dstA, depthFunc);
        draw(); return;
    }
    if (!IsTestSSimpleLitProgram(static_cast<GLuint>(program))) {
        static thread_local std::unordered_map<GLuint, bool> unmatched;
        if (unmatched.emplace(static_cast<GLuint>(program), true).second)
            UI_LOG("GT_AA_HANDLE_S SHADER_UNMATCHED program=%d "
                   "activeUniforms=%d originalDrawUnchanged=1",
                   program, [&]() {
                       GLint uniforms = 0;
                       glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
                       return uniforms;
                   }());
        draw(); return;
    }
    GLint fbo = 0, kind = GL_NONE, views = 0, bitsA = 0, encoding = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (fbo <= 0) { draw(); return; }
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind);
    if (kind != GL_TEXTURE) { draw(); return; }
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &views);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &bitsA);
    if (views != 2 || encoding != GL_SRGB || bitsA != 8) {
        draw(); return;
    }

    // Restore the EXACT original separate blend factors after the draw;
    // RGB source/destination and equations never change.
    const GLint handleULoc = glGetUniformLocation(
        program, "u_GT_U_Handle_Enable");
    if (handleULoc >= 0) glUniform1f(handleULoc, 1.0f);
    glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
    draw();
    glBlendFuncSeparate(static_cast<GLenum>(srcRGB),
                        static_cast<GLenum>(dstRGB),
                        static_cast<GLenum>(srcA),
                        static_cast<GLenum>(dstA));
    if (handleULoc >= 0) glUniform1f(handleULoc, 0.0f);
    static thread_local unsigned corrected = 0;
    const unsigned n = ++corrected;
    if (n <= 8 || n % 500 == 0)
        UI_LOG("GT_AA_HANDLE_S CORRECTED count=%u program=%d fbo=%d "
               "indices=192 instances=2 sourceAlpha=ZERO_TO_ONE "
               "handleUAlphaLoc=%d sourceShaderPatched=%d "
               "rgbUnchanged=1 depthUnchanged=1 noExtraDraw=1",
               n, program, fbo, handleULoc, handleULoc >= 0 ? 1 : 0);
}

// Test T: RenderDoc frame #2489 EID 789 identifies bombs as
// Custom/NoteLW, glDrawElementsInstanced(300,4). Runtime log confirms the
// bomb variant (program 48) has 411 uniforms, including instanced _Cutout,
// and uses RGB ONE/ZERO with alpha ZERO/ZERO. Unlike normal notes it does
// not match the reflection/rim/final-color NoteLW Test O signature.
//
// This correction is a separate, exact-state original-draw alpha blend
// change. It preserves RGB, depth/stencil, shader, and instance count.
// If the bomb fragment shader itself outputs zero alpha, the draw will
// remain transparent; do NOT silently force alpha=1.
bool IsTestTBombNoteProgram(GLuint program) {
    static thread_local std::unordered_map<GLuint, bool> matched;
    if (auto it = matched.find(program); it != matched.end()) return it->second;
    GLint count = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
    bool cutout0 = false, cutout1 = false, color0 = false;
    if (count >= 390 && count <= 470) {
        for (GLint i = 0; i < count; ++i) {
            std::array<GLchar, 160> name{};
            GLsizei chars = 0; GLint size = 0; GLenum type = 0;
            glGetActiveUniform(program, static_cast<GLuint>(i),
                static_cast<GLsizei>(name.size()), &chars, &size,
                &type, name.data());
            if (chars <= 0) continue;
            const std::string_view n(name.data(), static_cast<size_t>(chars));
            if (n == "PropsArray[0]._Cutout") cutout0 = true;
            else if (n == "PropsArray[1]._Cutout") cutout1 = true;
            else if (n == "PropsArray[0]._Color") color0 = true;
        }
    }
    // _Color may be an inactive or non-instanced uniform in this variant.
    // The unique 300x4 draw and stereo/depth/blend gates further narrow it.
    const bool ok = cutout0 && cutout1 &&
        !IsTestONoteLWMaterial(program);
    matched.emplace(program, ok);
    if (ok)
        UI_LOG("GT_AA_BOMB_T PROGRAM_MATCH program=%u uniforms=%d "
               "cutout0=%d cutout1=%d color0=%d "
               "excludedRegularNoteLW=1", program, count,
               cutout0 ? 1 : 0, cutout1 ? 1 : 0, color0 ? 1 : 0);
    return ok;
}

template<typename Draw>
void DrawWithTestTBombAlpha(GLsizei indices, GLsizei instances, Draw&& draw) {
    if (indices != 300 || instances != 4 ||
        !GraphicsTweaks::Passthrough::BloomOffDepthAudit::WantsMsaaDirectRepair() ||
        glIsEnabled(GL_BLEND) != GL_TRUE ||
        glIsEnabled(GL_DEPTH_TEST) != GL_TRUE ||
        glIsEnabled(GL_STENCIL_TEST) != GL_TRUE) {
        draw(); return;
    }
    GLint program = 0, rgbSrc = 0, rgbDst = 0, aSrc = 0, aDst = 0;
    GLint eqRGB = 0, eqA = 0, depthFunc = 0, stencilFunc = 0;
    GLboolean depthWrite = GL_FALSE, mask[4] = {};
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if (program <= 0 ||
        !IsTestTBombNoteProgram(static_cast<GLuint>(program))) {
        draw(); return;
    }
    glGetIntegerv(GL_BLEND_SRC_RGB, &rgbSrc);
    glGetIntegerv(GL_BLEND_DST_RGB, &rgbDst);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &aSrc);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &aDst);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &eqRGB);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &eqA);
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    glGetIntegerv(GL_STENCIL_FUNC, &stencilFunc);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrite);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    if (rgbSrc != GL_ONE || rgbDst != GL_ZERO ||
        aSrc != GL_ZERO || aDst != GL_ZERO ||
        eqRGB != GL_FUNC_ADD || eqA != GL_FUNC_ADD ||
        depthFunc != GL_LEQUAL || stencilFunc != GL_ALWAYS ||
        depthWrite != GL_TRUE ||
        !mask[0] || !mask[1] || !mask[2] || !mask[3]) {
        draw(); return;
    }
    GLint fbo = 0, kind = GL_NONE, views = 0, bitsA = 0, encoding = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (fbo <= 0) { draw(); return; }
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind);
    if (kind != GL_TEXTURE) { draw(); return; }
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &views);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &bitsA);
    if (views != 2 || encoding != GL_SRGB || bitsA != 8) {
        draw(); return;
    }
    const GLint bombULoc = glGetUniformLocation(
        program, "u_GT_U_Bomb_Enable");
    if (bombULoc >= 0) glUniform1f(bombULoc, 1.0f);
    glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
    draw();
    glBlendFuncSeparate(static_cast<GLenum>(rgbSrc),
                        static_cast<GLenum>(rgbDst),
                        static_cast<GLenum>(aSrc),
                        static_cast<GLenum>(aDst));
    if (bombULoc >= 0) glUniform1f(bombULoc, 0.0f);
    static thread_local unsigned corrected = 0;
    const unsigned n = ++corrected;
    if (n <= 8 || n % 500 == 0)
        UI_LOG("GT_AA_BOMB_T CORRECTED count=%u program=%d fbo=%d "
               "indices=300 instances=4 sourceAlpha=ZERO_TO_ONE "
               "bombUAlphaLoc=%d sourceShaderPatched=%d "
               "rgbUnchanged=1 depthUnchanged=1 noExtraDraw=1",
               n, program, fbo, bombULoc, bombULoc >= 0 ? 1 : 0);
}

// Bomb trace, read-only until exact EID 789 blend state and shader/material
// alpha are confirmed. The bomb meshes use Custom/NoteLW (300 indices,
// four instances), so Test O may already handle them if its GL state gate
// matches. Diagnostic fingerprint avoids assuming the same program variant.
void AuditTestSBomb(GLsizei indices, GLsizei instances) {
    if (indices != 300 || instances != 4 ||
        !GraphicsTweaks::Passthrough::BloomOffDepthAudit::WantsMsaaDirectRepair()) return;
    GLint program = 0, fbo = 0, rgbSrc = 0, rgbDst = 0;
    GLint alphaSrc = 0, alphaDst = 0, depthFunc = 0, stencilFunc = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if (program <= 0) return;
    static thread_local std::unordered_map<GLuint, bool> reported;
    if (!reported.emplace(static_cast<GLuint>(program), true).second)
        return;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_BLEND_SRC_RGB, &rgbSrc);
    glGetIntegerv(GL_BLEND_DST_RGB, &rgbDst);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &alphaSrc);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &alphaDst);
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    glGetIntegerv(GL_STENCIL_FUNC, &stencilFunc);
    const GLint noteP = glGetUniformLocation(program, "u_GT_NoteP_Enable");
    UI_LOG("GT_AA_BOMB_S CANDIDATE program=%d fbo=%d indices=300 instances=4 "
           "noteLWSignature=%d testPUniformLoc=%d "
           "blend=%d depth=%d stencil=%d depthFunc=%x stencilFunc=%x "
           "rgb=%x/%x alpha=%x/%x readOnly=1",
           program, fbo,
           IsTestONoteLWMaterial(static_cast<GLuint>(program)) ? 1 : 0,
           noteP, glIsEnabled(GL_BLEND) == GL_TRUE ? 1 : 0,
           glIsEnabled(GL_DEPTH_TEST) == GL_TRUE ? 1 : 0,
           glIsEnabled(GL_STENCIL_TEST) == GL_TRUE ? 1 : 0,
           depthFunc, stencilFunc, rgbSrc, rgbDst, alphaSrc, alphaDst);
}

// Test H, accuracy-first: certain legitimate TextMeshPro/UnityUI draws use
// RGB (ONE, ONE_MINUS_SRC_ALPHA) but ALPHA (ZERO, ONE_MINUS_SRC_ALPHA).
// This renders the visible text/panels without retaining their own alpha,
// which is exactly why the old UI sidecar had to replay them.
// During Bloom-OFF AA-on direct-to-XR ONLY, preserve the source shader's
// clipped/anti-aliased coverage in the *original* draw by changing ONLY
// the alpha source factor ZERO -> ONE. The original RGB blend factors,
// shader, stencil, geometry, depth, framebuffer, and draw count are unchanged.
// No extra FBO switching or replay (Test B sidecar suppression remains).
template <typename Draw>
void DrawWithLateCompatibleUIAlpha(Draw&& originalDraw) {
    if (!GraphicsTweaks::Passthrough::BloomOffDepthAudit::WantsMsaaDirectRepair() ||
        !glIsEnabled(GL_BLEND)) {
        originalDraw();
        return;
    }
    GLint program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if (program <= 0 ||
        IdentifyUIFamily(static_cast<GLuint>(program)) == UIFamily::Other ||
        !HasOriginalCustomUIBlend()) {
        originalDraw();
        return;
    }
    GLboolean colorMask[4] = {};
    glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
    // Stencil-only mask writers must remain invisible in passthrough.
    if (!colorMask[0] || !colorMask[1] ||
        !colorMask[2] || !colorMask[3]) {
        originalDraw();
        return;
    }

    GLint fbo = 0, objectType = GL_NONE, views = 0;
    GLint encoding = 0, alphaBits = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (fbo <= 0) {
        originalDraw();
        return;
    }
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &objectType);
    if (objectType != GL_TEXTURE) {
        originalDraw();
        return;
    }
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &views);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &alphaBits);
    if (views != 2 || encoding != GL_SRGB || alphaBits != 8) {
        originalDraw();
        return;
    }

    // Original alpha: 0 * sourceA + (1-sourceA) * destinationA.
    // Revised alpha: sourceA + (1-sourceA) * destinationA.
    // RGB still uses exactly the shader's premultiplied-alpha blend.
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA,
                        GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    originalDraw();
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA,
                        GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);

    static thread_local unsigned correctedUI = 0;
    const unsigned n = ++correctedUI;
    if (n <= 8 || n % 1000 == 0)
        UI_LOG("GT_OFF_AA_UI_BLEND corrected=%u fbo=%d program=%d "
               "sourceAlphaFactor=ZERO_TO_ONE rgbUnchanged=1 "
               "drawReplay=0 sameFbo=1", n, fbo, program);
}

} // anonymous namespace

// Test P: LIVE Unity GLES fragment-shader source interception.
//
// RenderDoc EID 806 positively identified Custom/NoteLW's output:
//   SV_Target0.w = u_xlat16_2.w;
//   u_xlat16_2 = (1 - vs_TEXCOORD3 * _RimDarkening)
//                * _FinalColorMul * PropsArray[instance]._Color;
// Test O fixed its ZERO/ZERO destination alpha blend, restoring most of
// the note, but the beveled/less-lit faces remain partially transparent.
// Here we keep ALL RGB math and the original note draw unchanged, while
// excluding rim-darkening from just the computed fragment output alpha.
//
// Unlike a RenderDoc replay edit, glShaderSource patches live programs
// during Unity shader compilation. It is restricted to the full NoteLW
// source fingerprint plus an exact, known output assignment; all others
// pass through verbatim. A compile failure restores original GLSL.
// Since Unity can cache/precompile shaders, success requires BOTH
// SOURCE_PATCHED and COMPILE_OK logs and a headset visual test.
// Test P's private u_GT_NoteP_Enable uniform defaults to zero, so the
// patched program retains the original fragment alpha everywhere except
// the exact original draw wrapped by Test O (bloom OFF + AA ON).
// This is safer than globally replacing the note shader's output alpha.
namespace {
struct NotePShaderKey {
    std::uintptr_t context = 0;
    GLuint shader = 0;
    bool operator==(const NotePShaderKey&) const = default;
};
struct NotePShaderKeyHash {
    size_t operator()(const NotePShaderKey& x) const {
        return std::hash<std::uintptr_t>{}(x.context) ^
               (std::hash<GLuint>{}(x.shader) << 1);
    }
};
std::mutex notePShaderMutex;
std::unordered_map<NotePShaderKey, std::string, NotePShaderKeyHash>
    notePOriginalShaderSource;
std::atomic<unsigned> notePSourcePatched{0};
std::atomic<unsigned> notePCompiled{0};
std::atomic<unsigned> notePCompileFallback{0};
std::atomic<unsigned> notePVariantUnmatched{0};

// Q shaders share the already-installed source/compile hooks, but use
// distinct fallback records and diagnostics so Test P remains unchanged.
struct QOriginalShader {
    std::string source;
    bool blade;
};
std::unordered_map<NotePShaderKey, QOriginalShader, NotePShaderKeyHash>
    qOriginalShaderSource;
std::atomic<unsigned> qSourcePatched{0};
std::atomic<unsigned> qCompiled{0};
std::atomic<unsigned> qCompileFallback{0};
std::atomic<unsigned> qVariantUnmatched{0};
// Test U: shader-exact alpha fixes, separately recorded for compile rollback.
struct TestUOriginal {
    std::string source;
    bool handle = false;
};
std::unordered_map<NotePShaderKey, TestUOriginal, NotePShaderKeyHash>
    testUOriginalShaderSources;
std::atomic<unsigned> testUSourcePatched{0};
std::atomic<unsigned> testUCompiled{0};
std::atomic<unsigned> testUCompileFallback{0};
NotePShaderKey NotePKey(GLuint shader) {
    return {reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()), shader};
}
bool IsTestQBladeSource(const std::string& src) {
    constexpr std::string_view parts[] = {
        "#version 320 es", "_MainTexSpeed", "_TimeHelperOffset",
        "_Brightness", "PropsArray[u_xlati6]._TintColor.w",
        "u_xlat0 = vec4(u_xlat3) * u_xlat2 + u_xlat16_1;",
        "SV_Target0 = u_xlat0;"
    };
    for (auto part : parts)
        if (src.find(part) == std::string::npos) return false;
    return src.find("_BloomPrePassTexture") == std::string::npos;
}
bool IsTestQWallSource(const std::string& src) {
    constexpr std::string_view parts[] = {
        "#version 320 es", "_CutoutTexScale",
        "_CustomFogHeightFogHeight", "_BaseColorBoostThreshold",
        "_BloomPrePassTexture", "_Color.w",
        "texture(_CutoutTex, u_xlat3.xyz).w",
        "SV_Target0.w = u_xlat16_1;",
        "SV_Target0.xyz = vec3(u_xlat16_1) + u_xlat16_4.xyz;"
    };
    for (auto part : parts)
        if (src.find(part) == std::string::npos) return false;
    return true;
}
bool IsTestUHandleSource(const std::string& src) {
    // RenderDoc EID 744, instanced SimpleLit handle, exact alpha formula.
    constexpr std::string_view expected[] = {
        "#version 320 es",
        "UnityInstancing_Props", "PropsArray[u_xlati0 / 4]._Color.xyz",
        "_NominalDiffuseLevel", "_RimLightBloomIntensity",
        "_BloomPrePassTexture", "vs_TEXCOORD3.xyz",
        "u_xlat0.w = u_xlat16_2 * (-u_xlat16_7) + u_xlat16_7;",
        "SV_Target0 = u_xlat0;"
    };
    for (auto token : expected)
        if (src.find(token) == std::string::npos) return false;
    return src.find("_EnvironmentReflectionCube") == std::string::npos;
}
bool IsTestUBombSource(const std::string& src) {
    // RenderDoc EID 789, non-instanced NoteLW fragment variant.
    constexpr std::string_view expected[] = {
        "#version 320 es", "_SimpleColor", "_FinalColorMul",
        "_EnvironmentReflectionCube", "_BloomPrePassTexture",
        "_CustomFogHeightFogHeight", "_Smoothness",
        "u_xlat16_2 = vec4(vec4(_FinalColorMul,",
        "SV_Target0.w = u_xlat16_2.w;",
        "SV_Target0.xyz = vec3(u_xlat16_1) * u_xlat16_5.xyz + u_xlat0.xyz;"
    };
    for (auto token : expected)
        if (src.find(token) == std::string::npos) return false;
    return src.find("_RimDarkening") == std::string::npos &&
           src.find("PropsArray[") == std::string::npos;
}
bool IsNotePSource(const std::string& src) {
    // Distinguishes the NoteLW fragment shader from Test N's
    // unrelated NominalDiffuseLevel / RimLightColor instanced shader.
    constexpr std::string_view parts[] = {
        "#version 320 es", "_EnvironmentReflectionCube",
        "_BloomPrePassTexture", "_FinalColorMul", "_RimDarkening",
        "_Smoothness", "PropsArray[", "vs_TEXCOORD3",
        "SV_Target0.w"
    };
    for (auto part : parts)
        if (src.find(part) == std::string::npos) return false;
    return true;
}
} // anonymous namespace

MAKE_HOOK(MainEffectAlpha_ShaderSource, (static_cast<void*>(nullptr)),
          void, GLuint shader, GLsizei count, const GLchar* const* strings,
          const GLint* lengths) {
    // Attempt source-only Bloom-ON fusion even when AA experiments are OFF.
    // Never interfere with cached vendor binaries or unrelated GLSL.
    std::string fused;
    if (GraphicsTweaks::Passthrough::BloomOnMainEffectFusion::TryPatchSource(
            shader, count, strings, lengths, fused)) {
        const GLchar* p = fused.c_str();
        const GLint n = static_cast<GLint>(fused.size());
        MainEffectAlpha_ShaderSource(shader, 1, &p, &n);
        return;
    }
    // AA-only source changes are still separately opt-in.
    if (!GraphicsTweaks::Passthrough::BloomOffDepthAudit::IsExperimentalAAOnlyEnabled()) {
        MainEffectAlpha_ShaderSource(shader, count, strings, lengths);
        return;
    }
    unsigned sourceN = gtShaderRoute.sources.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!strings || count <= 0 || count > 128) {
        if (ShaderRouteLogSample(sourceN))
            UI_LOG("GT_SHADER_ROUTE SOURCE call=%u shader=%u invalidInput=1",
                   sourceN, shader);
        MainEffectAlpha_ShaderSource(shader, count, strings, lengths);
        return;
    }
    GLint type = 0;
    glGetShaderiv(shader, GL_SHADER_TYPE, &type);
    if (type == GL_FRAGMENT_SHADER)
        gtShaderRoute.fragmentSources.fetch_add(1, std::memory_order_relaxed);
    if (type != GL_FRAGMENT_SHADER) {
        if (ShaderRouteLogSample(sourceN))
            UI_LOG("GT_SHADER_ROUTE SOURCE call=%u shader=%u "
                   "type=0x%x fragment=0", sourceN, shader, type);
        MainEffectAlpha_ShaderSource(shader, count, strings, lengths);
        return;
    }

    constexpr size_t kMaxSourceSize = 4 * 1024 * 1024;
    std::string text;
    for (GLsizei i = 0; i < count; ++i) {
        if (!strings[i]) {
            MainEffectAlpha_ShaderSource(shader, count, strings, lengths);
            return;
        }
        size_t n = lengths && lengths[i] >= 0
            ? static_cast<size_t>(lengths[i])
            : std::strlen(strings[i]);
        if (n > kMaxSourceSize - text.size()) {
            MainEffectAlpha_ShaderSource(shader, count, strings, lengths);
            return;
        }
        text.append(strings[i], n);
    }

    // Report potential variants even when the strict Q/P replacement
    // patterns do not match. No source is modified by this audit.
    bool possibleNote = text.find("_RimDarkening") != std::string::npos &&
                        text.find("_FinalColorMul") != std::string::npos;
    bool possibleBlade = text.find("_MainTexSpeed") != std::string::npos &&
                         text.find("_TintColor") != std::string::npos;
    bool possibleWall = text.find("_CutoutTexScale") != std::string::npos &&
                        text.find("_BloomPrePassTexture") != std::string::npos;
    bool interesting = possibleNote || possibleBlade || possibleWall;
    unsigned candidateN = interesting
        ? gtShaderRoute.sourceCandidates.fetch_add(1, std::memory_order_relaxed) + 1
        : 0;
    if (ShaderRouteLogSample(sourceN) ||
        (interesting && ShaderRouteLogSample(candidateN))) {
        UI_LOG("GT_SHADER_ROUTE SOURCE call=%u shader=%u type=FRAGMENT "
               "bytes=%zu noteCandidate=%d bladeCandidate=%d wallCandidate=%d "
               "exactP=%d exactQ1=%d exactQ2=%d",
               sourceN, shader, text.size(), possibleNote ? 1 : 0,
               possibleBlade ? 1 : 0, possibleWall ? 1 : 0,
               IsNotePSource(text) ? 1 : 0,
               IsTestQBladeSource(text) ? 1 : 0,
               IsTestQWallSource(text) ? 1 : 0);
    }
    const bool isUHandle = IsTestUHandleSource(text);
    const bool isUBomb = !isUHandle && IsTestUBombSource(text);
    if (isUHandle || isUBomb) {
        constexpr std::string_view kMain = "void main()";
        constexpr std::string_view kHandleAlpha =
            "u_xlat0.w = u_xlat16_2 * (-u_xlat16_7) + u_xlat16_7;";
        constexpr std::string_view kBombAlpha =
            "SV_Target0.w = u_xlat16_2.w;";
        const auto originalAlpha = isUHandle ? kHandleAlpha : kBombAlpha;
        const auto alphaAt = text.find(originalAlpha);
        const auto mainAt = text.find(kMain);
        if (alphaAt == std::string::npos ||
            text.find(originalAlpha, alphaAt + originalAlpha.size()) !=
                std::string::npos ||
            mainAt == std::string::npos ||
            text.find(kMain, mainAt + kMain.size()) != std::string::npos ||
            text.find("u_GT_U_") != std::string::npos) {
            UI_LOG("GT_AA_U %s SOURCE_REJECT shader=%u "
                   "exactAlphaOnce=0 or duplicatePatch=1",
                   isUHandle ? "HANDLE" : "BOMB", shader);
            MainEffectAlpha_ShaderSource(shader, count, strings, lengths);
            return;
        }
        // Preserve RGB, fog, bloom sampling, depth, and every other shader
        // instruction. Only the shader's output alpha is conditionally changed.
        const std::string_view newAlpha = isUHandle ?
            std::string_view(
                "u_xlat0.w = mix(u_xlat16_2 * (-u_xlat16_7) + u_xlat16_7, "
                "1.0, "
                "clamp(u_GT_U_Handle_Enable, 0.0, 1.0));") :
            std::string_view(
                "SV_Target0.w = mix(u_xlat16_2.w, 1.0, "
                "clamp(u_GT_U_Bomb_Enable, 0.0, 1.0));");
        const std::string_view uniform = isUHandle ?
            std::string_view("uniform mediump float u_GT_U_Handle_Enable;\n") :
            std::string_view("uniform mediump float u_GT_U_Bomb_Enable;\n");
        std::string patched = text;
        patched.replace(alphaAt, originalAlpha.size(),
                        newAlpha.data(), newAlpha.size());
        patched.insert(patched.find(kMain), uniform.data(), uniform.size());
        {
            std::lock_guard<std::mutex> lock(notePShaderMutex);
            testUOriginalShaderSources[NotePKey(shader)] =
                TestUOriginal{std::move(text), isUHandle};
        }
        const GLchar* ptr = patched.c_str();
        const GLint size = static_cast<GLint>(patched.size());
        MainEffectAlpha_ShaderSource(shader, 1, &ptr, &size);
        const unsigned serial = ++testUSourcePatched;
        UI_LOG("GT_AA_U %s SOURCE_PATCHED shader=%u serial=%u "
               "originalRGBUnchanged=1 privateUniformGate=1 "
               "compilationPending=1",
               isUHandle ? "HANDLE" : "BOMB", shader, serial);
        return;
    }
    const bool isBlade = IsTestQBladeSource(text);
    const bool isWall = !isBlade && IsTestQWallSource(text);
    if (isBlade || isWall) {
        constexpr std::string_view kMain = "void main()";
        constexpr std::string_view kBladeOutput = "SV_Target0 = u_xlat0;";
        constexpr std::string_view kWallOutput = "SV_Target0.w = u_xlat16_1;";
        const auto output = isBlade ? kBladeOutput : kWallOutput;
        const auto at = text.find(output);
        const auto mainAt = text.find(kMain);
        if (at == std::string::npos ||
            text.find(output, at + output.size()) != std::string::npos ||
            mainAt == std::string::npos ||
            text.find(kMain, mainAt + kMain.size()) != std::string::npos ||
            text.find("u_GT_Q_") != std::string::npos) {
            const unsigned n = ++qVariantUnmatched;
            if (n <= 8 || n % 256 == 0)
                UI_LOG("GT_OFF_AA_TEST_Q %s VARIANT_UNMATCHED shader=%u "
                       "serial=%u originalUnchanged=1",
                       isBlade ? "Q1_BLADE" : "Q2_WALL", shader, n);
            MainEffectAlpha_ShaderSource(shader, count, strings, lengths);
            return;
        }
        const std::string_view replacement = isBlade
            ? std::string_view("SV_Target0 = u_xlat0; "
                  "if (u_GT_Q_Blade_Enable > 0.5) SV_Target0.w = 1.0;")
            : std::string_view("SV_Target0.w = u_xlat16_1; "
                  "if (u_GT_Q_Wall_Enable > 0.5) SV_Target0.w = 1.0;");
        const std::string_view declaration = isBlade
            ? std::string_view("uniform mediump float u_GT_Q_Blade_Enable;\n")
            : std::string_view("uniform mediump float u_GT_Q_Wall_Enable;\n");
        std::string patched = text;
        patched.replace(at, output.size(), replacement.data(), replacement.size());
        patched.insert(patched.find(kMain), declaration.data(), declaration.size());
        {
            std::lock_guard<std::mutex> lock(notePShaderMutex);
            qOriginalShaderSource[NotePKey(shader)] = QOriginalShader{std::move(text), isBlade};
        }
        const GLchar* ptr = patched.c_str();
        const GLint size = static_cast<GLint>(patched.size());
        MainEffectAlpha_ShaderSource(shader, 1, &ptr, &size);
        const unsigned n = ++qSourcePatched;
        if (n <= 8 || n % 64 == 0)
            UI_LOG("GT_OFF_AA_TEST_Q %s SOURCE_PATCHED shader=%u serial=%u "
                   "privateUniformGate=1 RGBUnchanged=1 compilationPending=1",
                   isBlade ? "Q1_BLADE" : "Q2_WALL", shader, n);
        return;
    }
    if (!IsNotePSource(text)) {
        // A likely variant is logged, but never patched without the full
        // exact source fingerprint.
        if ((text.find("_MainTexSpeed") != std::string::npos &&
             text.find("_TintColor") != std::string::npos) ||
            (text.find("_CutoutTexScale") != std::string::npos &&
             text.find("_BaseColorBoostThreshold") != std::string::npos)) {
            const unsigned n = ++qVariantUnmatched;
            if (n <= 8 || n % 256 == 0)
                UI_LOG("GT_OFF_AA_TEST_Q CANDIDATE_SKIPPED shader=%u "
                       "serial=%u exactFingerprint=0 originalUnchanged=1",
                       shader, n);
        }
        MainEffectAlpha_ShaderSource(shader, count, strings, lengths);
        return;
    }
    constexpr std::string_view kOriginalAlpha =
        "SV_Target0.w = u_xlat16_2.w;";
    constexpr std::string_view kOriginalColor =
        "u_xlat16_2 = u_xlat16_5.xxxx * PropsArray[u_xlati12 / 2]._Color;";
    constexpr std::string_view kRevisedAlpha =
        "SV_Target0.w = mix(u_xlat16_2.w, "
        "clamp(PropsArray[u_xlati12 / 2]._Color.w * "
        "_FinalColorMul, 0.0, 1.0), "
        "clamp(u_GT_NoteP_Enable, 0.0, 1.0));";
    constexpr std::string_view kMain = "void main()";
    const auto at = text.find(kOriginalAlpha);
    const auto mainAt=text.find(kMain);
    if (at == std::string::npos ||
        text.find(kOriginalAlpha, at + kOriginalAlpha.size()) !=
            std::string::npos ||
        text.find(kOriginalColor) == std::string::npos ||
        mainAt==std::string::npos ||
        text.find(kMain,mainAt+kMain.size())!=std::string::npos) {
        const unsigned n = ++notePVariantUnmatched;
        if (n <= 8 || n % 256 == 0)
            UI_LOG("GT_OFF_AA_NOTELW_P VARIANT_UNMATCHED shader=%u "
                   "candidate=%u sourceBytes=%zu outputPattern=%d "
                   "colorPattern=%d originalUnchanged=1",
                   shader,n,text.size(),at!=std::string::npos,
                   text.find(kOriginalColor)!=std::string::npos);
        MainEffectAlpha_ShaderSource(shader, count, strings, lengths);
        return;
    }

    std::string patched = text;
    patched.replace(at,kOriginalAlpha.size(),kRevisedAlpha.data(),kRevisedAlpha.size());
    const auto patchMain=patched.find(kMain);
    constexpr std::string_view kUniform =
        "uniform mediump float u_GT_NoteP_Enable;\n";
    patched.insert(patchMain,kUniform.data(),kUniform.size());
    // Keep the original source for a compile-time fail-safe.
    // Context+shader pair prevents collisions between unrelated GLES contexts.
    {
        std::lock_guard<std::mutex> lock(notePShaderMutex);
        notePOriginalShaderSource[NotePKey(shader)] = std::move(text);
    }
    const GLchar* patchedPtr = patched.c_str();
    const GLint patchedSize = static_cast<GLint>(patched.size());
    MainEffectAlpha_ShaderSource(shader, 1, &patchedPtr, &patchedSize);
    const unsigned n = ++notePSourcePatched;
    if (n <= 8 || n % 64 == 0)
        UI_LOG("GT_OFF_AA_NOTELW_P SOURCE_PATCHED shader=%u serial=%u "
               "alpha=materialColorA_times_FinalColorMul "
               "rimFactorRemovedFromAlphaWhenEnabled=1 "
               "privateUniformGate=1 RGBUnchanged=1 compilationPending=1",
               shader,n);
}

MAKE_HOOK(MainEffectAlpha_CompileShader, (static_cast<void*>(nullptr)),
          void, GLuint shader) {
    unsigned n = gtShaderRoute.compiles.fetch_add(1, std::memory_order_relaxed) + 1;
    if (ShaderRouteLogSample(n))
        UI_LOG("GT_SHADER_ROUTE COMPILE call=%u shader=%u forwarded=1", n, shader);
    MainEffectAlpha_CompileShader(shader);
    GraphicsTweaks::Passthrough::BloomOnMainEffectFusion::AfterCompile(
        shader,
        ::hook_MainEffectAlpha_ShaderSource::MainEffectAlpha_ShaderSource,
        ::hook_MainEffectAlpha_CompileShader::MainEffectAlpha_CompileShader);
    if (!GraphicsTweaks::Passthrough::BloomOffDepthAudit::IsExperimentalAAOnlyEnabled())
        return;
    QOriginalShader qOriginal{};
    {
        std::lock_guard<std::mutex> lock(notePShaderMutex);
        const auto it = qOriginalShaderSource.find(NotePKey(shader));
        if (it != qOriginalShaderSource.end()) {
            qOriginal = std::move(it->second);
            qOriginalShaderSource.erase(it);
        }
    }
    if (!qOriginal.source.empty()) {
        GLint success = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
        const char* family = qOriginal.blade ? "Q1_BLADE" : "Q2_WALL";
        if (success == GL_TRUE) {
            const unsigned n = ++qCompiled;
            if (n <= 8 || n % 64 == 0)
                UI_LOG("GT_OFF_AA_TEST_Q %s COMPILE_OK shader=%u serial=%u "
                       "liveSourcePatched=1", family, shader, n);
            return;
        }
        GLint logLen = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &logLen);
        std::string error(static_cast<size_t>(
            logLen > 0 && logLen < 4096 ? logLen : 1), '\0');
        if (logLen > 0 && logLen < 4096)
            glGetShaderInfoLog(shader, logLen, nullptr, error.data());
        UI_LOG("GT_OFF_AA_TEST_Q %s COMPILE_FAILED shader=%u error=%s "
               "restoringOriginalShader=1", family, shader, error.c_str());
        const GLchar* ptr = qOriginal.source.c_str();
        const GLint size = static_cast<GLint>(qOriginal.source.size());
        ::hook_MainEffectAlpha_ShaderSource::MainEffectAlpha_ShaderSource(
            shader, 1, &ptr, &size);
        MainEffectAlpha_CompileShader(shader);
        GLint restored = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &restored);
        ++qCompileFallback;
        UI_LOG("GT_OFF_AA_TEST_Q %s FALLBACK shader=%u originalCompileOK=%d",
               family, shader, restored == GL_TRUE ? 1 : 0);
        return;
    }
    TestUOriginal uOriginal{};
    {
        std::lock_guard<std::mutex> lock(notePShaderMutex);
        const auto it = testUOriginalShaderSources.find(NotePKey(shader));
        if (it != testUOriginalShaderSources.end()) {
            uOriginal = std::move(it->second);
            testUOriginalShaderSources.erase(it);
        }
    }
    if (!uOriginal.source.empty()) {
        GLint success = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
        const char* family = uOriginal.handle ? "HANDLE" : "BOMB";
        if (success == GL_TRUE) {
            const unsigned serial = ++testUCompiled;
            UI_LOG("GT_AA_U %s COMPILE_OK shader=%u serial=%u "
                   "RGBUnchanged=1", family, shader, serial);
            return;
        }
        GLint logLen = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &logLen);
        std::string error(static_cast<size_t>(
            logLen > 0 && logLen < 4096 ? logLen : 1), '\0');
        if (logLen > 0 && logLen < 4096)
            glGetShaderInfoLog(shader, logLen, nullptr, error.data());
        UI_LOG("GT_AA_U %s COMPILE_FAILED shader=%u error=%s "
               "restoringOriginalShader=1", family, shader, error.c_str());
        const GLchar* ptr = uOriginal.source.c_str();
        const GLint size = static_cast<GLint>(uOriginal.source.size());
        ::hook_MainEffectAlpha_ShaderSource::MainEffectAlpha_ShaderSource(
            shader, 1, &ptr, &size);
        MainEffectAlpha_CompileShader(shader);
        GLint restored = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &restored);
        ++testUCompileFallback;
        UI_LOG("GT_AA_U %s FALLBACK shader=%u originalCompileOK=%d",
               family, shader, restored == GL_TRUE ? 1 : 0);
        return;
    }
    std::string original;
    {
        std::lock_guard<std::mutex> lock(notePShaderMutex);
        const auto it = notePOriginalShaderSource.find(NotePKey(shader));
        if (it != notePOriginalShaderSource.end()) {
            original = std::move(it->second);
            notePOriginalShaderSource.erase(it);
        }
    }
    if (original.empty()) return;

    GLint success = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
    if (success == GL_TRUE) {
        const auto n = ++notePCompiled;
        if (n <= 8 || n % 64 == 0)
            UI_LOG("GT_OFF_AA_NOTELW_P COMPILE_OK shader=%u serial=%u "
                   "liveSourcePatched=1",shader,n);
        return;
    }

    GLint logLen = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &logLen);
    std::string error(static_cast<size_t>(
        logLen > 0 && logLen < 4096 ? logLen : 1), '\0');
    if (logLen > 0 && logLen < 4096)
        glGetShaderInfoLog(shader,logLen,nullptr,error.data());
    UI_LOG("GT_OFF_AA_NOTELW_P COMPILE_FAILED shader=%u error=%s "
           "restoringOriginalShader=1",shader,error.c_str());

    // Call the unhooked GLES trampolines: the original shader's behavior
    // is restored if this experimental GLSL fails to compile.
    const GLchar* originalPtr = original.c_str();
    const GLint originalSize = static_cast<GLint>(original.size());
    ::hook_MainEffectAlpha_ShaderSource::MainEffectAlpha_ShaderSource(
        shader,1,&originalPtr,&originalSize);
    MainEffectAlpha_CompileShader(shader);
    GLint restored = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &restored);
    ++notePCompileFallback;
    UI_LOG("GT_OFF_AA_NOTELW_P FALLBACK shader=%u originalCompileOK=%d",
           shader,restored==GL_TRUE?1:0);
}

// Defined after the source/compile hook trampoline classes so the original
// shader can be restored if an intercepted MainEffect GLSL program fails link.
void HandleBloomOnMainEffectLink(GLuint program) {
    GraphicsTweaks::Passthrough::BloomOnMainEffectFusion::AfterLink(
        program,
        ::hook_MainEffectAlpha_ShaderSource::MainEffectAlpha_ShaderSource,
        ::hook_MainEffectAlpha_CompileShader::MainEffectAlpha_CompileShader,
        ::hook_MainEffectAlpha_AuditLinkProgram::MainEffectAlpha_AuditLinkProgram);
}

MAKE_HOOK(MainEffectAlpha_Invalidate, (static_cast<void*>(nullptr)),
          void, GLenum target, GLsizei count, const GLenum* attachments) {
    if (!IsPassthroughRepairActive()) {
        MainEffectAlpha_Invalidate(target, count, attachments);
        return;
    }
    // Hook the ES3 invalidation before Unity destroys scene depth.
    const unsigned call = invalidateCallCount.fetch_add(1, std::memory_order_relaxed) + 1;
    if (call <= 8) {
        ALPHA_LOG("Intercepted glInvalidateFramebuffer #%u target=0x%x count=%d",
                  call, target, count);
    }
    // Unity invalidates colour-only and stencil-only attachments too. Neither
    // is a reason to resolve/copy the full scene depth texture.
    bool invalidatesDepth = false;
    if (attachments && count > 0) {
        for (GLsizei i = 0; i < count; ++i) {
            invalidatesDepth |= (attachments[i] == GL_DEPTH_ATTACHMENT ||
                                 attachments[i] == GL_DEPTH_STENCIL_ATTACHMENT);
        }
    }
    if (call <= 8) {
        ALPHA_LOG("Invalidate #%u includesDepth=%d (depth armed=%d pending=%d)",
                  call, invalidatesDepth ? 1 : 0,
                  mainEffectSeen ? 1 : 0, resources.depthReady ? 1 : 0);
    }
    // Before Unity invalidates scene depth, the AA-on route can repair
    // its own stereo XR framebuffer using COLOR+DEPTH framebuffer fetch.
    // Never runs for AA OFF or Bloom ON, and never samples attached
    // textures with a conventional sampler2DArray.
    GraphicsTweaks::Passthrough::BloomOffMsaaFetch::BeforeDepthInvalidate(
        target, invalidatesDepth);
    GraphicsTweaks::Passthrough::BloomOffMsaaFetch::ObserveInvalidate(
        target, count, attachments);
    // Observe FBO/depth lifetime even when Hidden/MainEffect never exists.
    GraphicsTweaks::Passthrough::BloomOffOutputProbe::ObserveDepthInvalidation(
        target, invalidatesDepth);
    if (invalidatesDepth) SnapshotDepth(target);
    MainEffectAlpha_Invalidate(target, count, attachments);
}

// Test E: passive original color-clear observers. No GL calls are
// suppressed, delayed, or rewritten. The MSAA module itself rate-limits
// logging and ignores Bloom ON / AA OFF.
MAKE_HOOK(MainEffectAlpha_Clear, (static_cast<void*>(nullptr)),
          void, GLbitfield mask) {
    if (!IsPassthroughRepairActive()) {
        MainEffectAlpha_Clear(mask);
        return;
    }
    GraphicsTweaks::Passthrough::BloomOffDepthAudit::ObserveAADirectXRClear(mask);
    GraphicsTweaks::Passthrough::BloomOffMsaaFetch::ObserveClear(mask);
    MainEffectAlpha_Clear(mask);
}
MAKE_HOOK(MainEffectAlpha_ClearBufferfv, (static_cast<void*>(nullptr)),
          void, GLenum buffer, GLint drawbuffer, const GLfloat* value) {
    if (!IsPassthroughRepairActive()) {
        MainEffectAlpha_ClearBufferfv(buffer, drawbuffer, value);
        return;
    }
    GraphicsTweaks::Passthrough::BloomOffMsaaFetch::ObserveClearBufferfv(
        buffer, drawbuffer, value);
    MainEffectAlpha_ClearBufferfv(buffer, drawbuffer, value);
}

// Test F: log the moment a validated direct-to-XR pass leaves its
// stereo draw FBO. This hook has no rendering behavior and forwards the
// original call unmodified; the event is NOT assumed to be xrEndFrame.
MAKE_HOOK(MainEffectAlpha_BindFramebuffer, (static_cast<void*>(nullptr)),
          void, GLenum target, GLuint framebuffer) {
    if (!IsPassthroughRepairActive()) {
        MainEffectAlpha_BindFramebuffer(target, framebuffer);
        return;
    }
    GraphicsTweaks::Passthrough::BloomOffDepthAudit::ObserveAADirectXRBindFramebuffer(
        target, framebuffer);
    MainEffectAlpha_BindFramebuffer(target, framebuffer);
}

MAKE_HOOK(MainEffectAlpha_Draw, (static_cast<void*>(nullptr)),
          void, GLenum mode, GLint first, GLsizei count) {
    const bool repairActive = IsPassthroughRepairActive();
    static thread_local int lastRepairActive = -1;
    if (lastRepairActive != static_cast<int>(repairActive)) {
        lastRepairActive = repairActive ? 1 : 0;
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_BLOOM_MV_TRACE draw-hook passthrough-active=%d",
            lastRepairActive);
    }
    if (!repairActive) {
        MainEffectAlpha_Draw(mode, first, count);
        return;
    }
    // Internal coherent framebuffer-fetch fullscreen pass must go straight
    // to GLES: no recursive depth audit, UI mirroring, or bloom probe.
    if (GraphicsTweaks::Passthrough::BloomOffMsaaFetch::IsInternalDraw()) {
        MainEffectAlpha_Draw(mode, first, count);
        return;
    }
    const bool fullscreenCandidate =
        (mode == GL_TRIANGLES && (count == 3 || count == 6)) ||
        (mode == GL_TRIANGLE_STRIP && count == 4);
    GLint program = 0;
    if (fullscreenCandidate) {
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        // Independent, query-only GT #17 bloom-off output route probe.
        // MainEffect recognition, original draw and alpha repair stay intact.
        GraphicsTweaks::Passthrough::BloomOffOutputProbe::ObserveDraw(
            mode, count, static_cast<GLuint>(program));
    }
    if (mode == GL_TRIANGLES && count == 3) {
        if (program > 0 && GraphicsTweaks::Passthrough::UIAlphaOpacity::IsEnabled() &&
            IsMainEffect(static_cast<GLuint>(program))) {
            // The original Bloom compositing draw and post-pass alpha
            // reconstruction are timed independently, sampled at low rate.
            const bool gpuTiming = GraphicsTweaks::Passthrough::UIAlphaOpacity::IsEnabled();
            const auto mainTimer = gpuTiming
                ? GPUBegin(GPUMeasure::MainEffect, static_cast<GLuint>(program))
                : GPUTicket{};
            // Fusion must happen BEFORE the original draw. A successful
            // fused draw includes its own complete alpha; no overlay follows.
            if (first == 0 && TryDrawBloomOnMainEffectFused(
                    static_cast<GLuint>(program), &DrawOriginal)) {
                GPUEnd(mainTimer);
                return;
            }
            MainEffectAlpha_Draw(mode, first, count);
            GPUEnd(mainTimer);
            const auto alphaTimer = gpuTiming
                ? GPUBegin(GPUMeasure::AlphaRepair) : GPUTicket{};
            ReconstructAlpha(static_cast<GLuint>(program));
            GPUEnd(alphaTimer);
            return;
        }
        static thread_local bool reportedNonMain = false;
        if (program > 0 && !reportedNonMain) {
            reportedNonMain = true;
            __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
                "GT_BLOOM_MV_TRACE fullscreen-draw seen, MainEffect not yet matched");
        }
    }

    // Experimental single multiview CoreBlit: if it cannot safely replace
    // this exact final draw, run the unchanged original plus alpha overlay.
    const bool fusedCoreBlit = fullscreenCandidate && program > 0 &&
        GraphicsTweaks::Passthrough::BloomOffDepthAudit::TryDrawFused(
            mode, first, count, static_cast<GLuint>(program), &DrawOriginal);
    if (!fusedCoreBlit) {
        DrawWithLateCompatibleUIAlpha([&]() {
            DrawWithTestQAlpha([&]() {
                const bool gpuTiming = fullscreenCandidate && program > 0 &&
                    GraphicsTweaks::Passthrough::UIAlphaOpacity::IsEnabled();
                const auto timer = gpuTiming
                    ? GPUBegin(GPUMeasure::Fullscreen,
                               static_cast<GLuint>(program)) : GPUTicket{};
                MainEffectAlpha_Draw(mode, first, count);
                GPUEnd(timer);
            });
        });
    }
    GraphicsTweaks::Passthrough::BloomOffDepthAudit::ObserveAADrawTarget(0, count);
    // GT #17 read-only after-draw observation, only for the non-MainEffect
    // path. Never changes the merged Bloom ON compositing or depth rules.
    if (fullscreenCandidate) {
        GraphicsTweaks::Passthrough::BloomOffOutputProbe::ObserveDrawComplete(
            mode, count, static_cast<GLuint>(program), &DrawOriginal);
    }
    if (!fusedCoreBlit) {
        MirrorHDWallDraw([&]() { MainEffectAlpha_Draw(mode, first, count); });
        MirrorUIDraw([&]() { MainEffectAlpha_Draw(mode, first, count); });
    }
}

MAKE_HOOK(MainEffectAlpha_DrawElements, (static_cast<void*>(nullptr)),
          void, GLenum mode, GLsizei count, GLenum type, const void* indices) {
    if (!IsPassthroughRepairActive()) {
        MainEffectAlpha_DrawElements(mode, count, type, indices);
        return;
    }
    DrawWithLateCompatibleUIAlpha([&]() {
        DrawWithTestQAlpha([&]() {
            MainEffectAlpha_DrawElements(mode, count, type, indices);
        });
    });
    GraphicsTweaks::Passthrough::BloomOffDepthAudit::ObserveAADrawTarget(1, count);
    MirrorHDWallDraw([&]() {
        MainEffectAlpha_DrawElements(mode, count, type, indices);
    });
    MirrorUIDraw([&]() { MainEffectAlpha_DrawElements(mode, count, type, indices); });
}

MAKE_HOOK(MainEffectAlpha_DrawElementsBaseVertex, (static_cast<void*>(nullptr)),
          void, GLenum mode, GLsizei count, GLenum type, const void* indices, GLint basevertex) {
    if (!IsPassthroughRepairActive()) {
        MainEffectAlpha_DrawElementsBaseVertex(mode, count, type, indices, basevertex);
        return;
    }
    DrawWithLateCompatibleUIAlpha([&]() {
        DrawWithTestQAlpha([&]() {
            MainEffectAlpha_DrawElementsBaseVertex(mode, count, type, indices, basevertex);
        });
    });
    GraphicsTweaks::Passthrough::BloomOffDepthAudit::ObserveAADrawTarget(2, count);
    MirrorHDWallDraw([&]() {
        MainEffectAlpha_DrawElementsBaseVertex(mode, count, type, indices, basevertex);
    });
    MirrorUIDraw([&]() {
        MainEffectAlpha_DrawElementsBaseVertex(mode, count, type, indices, basevertex);
    });
}

// Quest's ScreenDisplacementHD renders multiple walls using instancing.
// The previous three hooks never intercepted glDrawElementsInstanced, so
// its scene-depth writes made the walls opaque without any sidecar coverage.
MAKE_HOOK(MainEffectAlpha_DrawElementsInstanced, (static_cast<void*>(nullptr)),
          void, GLenum mode, GLsizei count, GLenum type,
          const void* indices, GLsizei instancecount) {
    if (!IsPassthroughRepairActive()) {
        MainEffectAlpha_DrawElementsInstanced(mode, count, type, indices, instancecount);
        return;
    }
    // Preserve the original draw and its scene depth. Test S changes only
    // zero/zero to one/zero alpha on the verified handle candidate.
    DrawWithLateCompatibleUIAlpha([&]() {
        DrawWithTestQAlpha([&]() {
            DrawWithTestSHandleAlpha(count, instancecount, [&]() {
                DrawWithTestTBombAlpha(count, instancecount, [&]() {
                    DrawWithTestONoteLWAlpha([&]() {
                        MainEffectAlpha_DrawElementsInstanced(
                            mode, count, type, indices, instancecount);
                    });
                });
            });
        });
    });
    GraphicsTweaks::Passthrough::BloomOffDepthAudit::ObserveAADrawTarget(3, count);
    if (instancecount > 0) {
        MirrorHDWallDraw([&]() {
            MainEffectAlpha_DrawElementsInstanced(mode, count, type, indices, instancecount);
        }, instancecount);
    }
}

namespace {
void DrawOriginal(GLenum mode, GLint first, GLsizei count) {
    // MAKE_HOOK generates this original-function trampoline inside its namespace.
    ::hook_MainEffectAlpha_Draw::MainEffectAlpha_Draw(mode, first, count);
}
} // anonymous namespace

namespace GraphicsTweaks::Passthrough::MainEffectAlpha {

HDWallSidecarState QueryBloomOffHDWallDepth(
    GLint sceneFbo, GLuint sceneColor,
    GLsizei width, GLsizei height, GLuint& wallDepth) {
    wallDepth = 0;
    if (!GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::WantsHDWallSidecar())
        return HDWallSidecarState::CaptureFailed;
    auto& r = resources;
    const bool ready = r.wallReady && r.wallDraws > 0 &&
        r.wallSourceFbo == sceneFbo &&
        r.wallSourceColor == static_cast<GLint>(sceneColor) &&
        r.wallWidth == width && r.wallHeight == height &&
        r.wallDepth && glIsTexture(r.wallDepth) == GL_TRUE &&
        r.wallMask && glIsTexture(r.wallMask) == GL_TRUE;
    if (ready) wallDepth = r.wallDepth;
    const HDWallSidecarState status = ready ? HDWallSidecarState::Ready :
        bloomOffHDWallCoreCandidates == 0 ? HDWallSidecarState::NoCoreDraw :
        HDWallSidecarState::CaptureFailed;
    static thread_local unsigned queryCount = 0;
    const unsigned count = ++queryCount;
    if (count <= 12 || count % 600 == 0) {
        GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTBloomOffAlpha",
            "GT_OFF_ALPHA WALL_QUERY count=%u status=%u ready=%d "
            "coreCandidates=%u mirrored=%u "
            "frameSource=%d/%u wallSource=%d/%d "
            "size=%dx%d wallSize=%dx%d depth=%u",
            count, static_cast<unsigned>(status), ready ? 1 : 0,
            bloomOffHDWallCoreCandidates, r.wallDraws, sceneFbo, sceneColor,
            r.wallSourceFbo, r.wallSourceColor, width, height,
            r.wallWidth, r.wallHeight, r.wallDepth);
    }
    return status;
}

bool QueryBloomOffUICoverage(GLint sceneFbo, GLuint sceneColor,
                             GLsizei width, GLsizei height, GLuint& uiMask) {
    uiMask = 0;
    if (!GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::IsRepairSession())
        return false;
    SyncUICaptureMode();
    auto& r = resources;
    const bool eligible =
        sceneFbo > 0 && sceneColor != 0 &&
        r.uiReady && r.uiDraws > 0 && r.uiMask != 0 &&
        r.uiSourceFramebuffer == sceneFbo &&
        r.uiSourceColor == static_cast<GLint>(sceneColor) &&
        r.uiWidth == width && r.uiHeight == height &&
        glIsTexture(r.uiMask) == GL_TRUE &&
        r.uiFramebuffer && glIsFramebuffer(r.uiFramebuffer) == GL_TRUE;
    if (eligible) uiMask = r.uiMask;
    // Give a level-auto-restart reproduction a bounded, readable UI
    // sidecar status. Log after each render-scale/scene generation change
    // as well as occasional long-run samples. Never alter the color/alpha
    // path or issue additional GLES state changes.
    static thread_local unsigned lastGen = 0;
    static thread_local unsigned samplesInGen = 0;
    const unsigned gen =
        GraphicsTweaks::Passthrough::UIAlphaOpacity::GetRenderScaleGeneration();
    if (gen != lastGen) {
        lastGen = gen;
        samplesInGen = 0;
    }
    const unsigned count = ++samplesInGen;
    if (count <= 6 || count % 600 == 0) {
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_OFF_UI FRAME_QUERY gen=%u sample=%u eligible=%d "
            "draws=%u ready=%d source=%d/%u maskSource=%d/%d "
            "size=%dx%d maskSize=%dx%d mask=%u",
            gen, count, eligible ? 1 : 0, r.uiDraws,
            r.uiReady ? 1 : 0, sceneFbo, sceneColor,
            r.uiSourceFramebuffer, r.uiSourceColor,
            width, height, r.uiWidth, r.uiHeight, r.uiMask);
    }
    return eligible;
}

void FinishBloomOffUIFrame() {
    if (!GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::IsRepairSession())
        return;
    auto& r = resources;
    // Bloom ON's existing MainEffect reset stays unchanged. Reuse the
    // allocated stereo texture, but never reuse its previous-frame pixels.
    r.uiReady = false;
    r.uiDraws = 0;
    r.uiSourceFramebuffer = 0;
    r.uiSourceColor = 0;
    r.uiCandidateDraws = 0;
    r.uiRejectedDraws = 0;
    r.uiOtherSourceDraws = 0;
    r.uiLastMirroredProgram = 0;
}

void FinishBloomOffHDWallFrame() {
    if (!GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::WantsHDWallSidecar())
        return;
    auto& r = resources;
    // Only frame metadata is reset. Existing GPU allocations remain reusable.
    // The Bloom-ON ReconstructAlpha path keeps its own unchanged reset.
    r.wallReady = false;
    r.wallDraws = 0;
    bloomOffHDWallCoreCandidates = 0;
    r.wallLastProgram = 0;
    r.wallSourceFbo = 0;
    r.wallSourceColor = 0;
}
// The mod's settings have TWO bloom controls: the Bloom toggle and
// BloomQuality (0 = MainEffectOption::Off). Do not infer one from the other.
void NotifyBloomProbeSettings(bool bloomToggle, int bloomQuality) {
    const int signature = (bloomQuality << 1) | (bloomToggle ? 1 : 0);
    const int previous = bloomProbeSettings.exchange(signature, std::memory_order_acq_rel);
    if (previous == signature) return;
    const unsigned gen = bloomProbeGeneration.fetch_add(
        1, std::memory_order_release) + 1;
    uiCaptureModeGeneration.fetch_add(1, std::memory_order_release);
    UIAlphaOpacity::NotifyRenderScaleChanged();
    GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTBloomOffProbe",
        "GT_BLOOM MODE gen=%u bloomToggle=%d quality=%d mainEffectExpected=%s "
        "uiSidecarExpected=%d (MainEffect ON or alpha-repair OFF; verify GPU capture)",
        gen, bloomToggle ? 1 : 0, bloomQuality,
        bloomQuality == 0 ? "OFF" : "GAME",
        ((bloomToggle && bloomQuality > 0) ||
         (!bloomToggle && bloomQuality == 0)) ? 1 : 0);
}

void NotifyPausePhase(const char* event, int state) {
    const auto now = PauseProbeClock::now();
    pauseProbeEventNs.store(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            now.time_since_epoch()).count(), std::memory_order_relaxed);
    pauseProbePhase.store(state, std::memory_order_relaxed);
    // The call to Resume() can return before the visual countdown ends.
    // Anchor the diagnostic window to its actual exit event.
    if (state == 0) {
        pauseProbeResumeNs.store(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                now.time_since_epoch()).count(), std::memory_order_relaxed);
        const unsigned seq = pauseProbeResumeSequence.fetch_add(
            1, std::memory_order_relaxed) + 1;
        GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTPauseProbe",
            "GT_PAUSE SCENE_DEPTH_FIX RESUME=%u "
            "(enabled when valid HD wall, copies=1, first 1200ms)",
            seq);
    }
    const unsigned gen = pauseProbeEventGeneration.fetch_add(
        1, std::memory_order_relaxed) + 1;
    GT_RENDER_DIAG_LOG(ANDROID_LOG_INFO, "GTPauseProbe",
        "GT_PAUSE EVENT gen=%u name=%s state=%d", gen, event, state);
}
}


namespace GraphicsTweaks::Passthrough::MainEffectAlpha {

void InstallHooks() {
    ALPHA_LOG("Installing MainEffect post-composite alpha hook");
    void* gles = dlopen("libGLESv2.so", RTLD_NOW);
    if (!gles) {
        ALPHA_LOG("dlopen libGLESv2.so failed: %s", dlerror());
        return;
    }
    void* target = dlsym(gles, "glDrawArrays");
    if (!target) {
        ALPHA_LOG("dlsym glDrawArrays failed: %s", dlerror());
        return;
    }
    INSTALL_HOOK(Logger, MainEffectAlpha_Draw, target);
    ALPHA_LOG("glDrawArrays hook installation returned");
    void* elements = dlsym(gles, "glDrawElements");
    if (elements) {
        INSTALL_HOOK(Logger, MainEffectAlpha_DrawElements, elements);
        UI_LOG("UI_MASK glDrawElements hook installed");
    } else {
        UI_LOG("UI_MASK glDrawElements not found");
    }

    // The working glDrawArrays hook uses libGLESv2.so. Prefer the same
    // library's entry point for glInvalidateFramebuffer; fall back to v3.
    void* gles3 = dlopen("libGLESv3.so", RTLD_NOW);
    auto shaderSymbol = [&](const char* symbol) {
        void* p = dlsym(gles, symbol);
        if (!p && gles3) p = dlsym(gles3, symbol);
        return p;
    };
    if (BloomOffDepthAudit::IsExperimentalAAOnlyEnabled()) {
        if (auto address = shaderSymbol("glShaderBinary"))
            INSTALL_HOOK(Logger, MainEffectAlpha_AuditShaderBinary, address);
        if (auto address = shaderSymbol("glGetProgramBinary"))
            INSTALL_HOOK(Logger, MainEffectAlpha_AuditGetProgramBinary, address);
        if (auto address = shaderSymbol("glCreateShaderProgramv"))
            INSTALL_HOOK(Logger, MainEffectAlpha_AuditDirectProgram, address);
    }
    auto binary = shaderSymbol("glProgramBinary");
    bloomBinaryHookFound.store(binary != nullptr, std::memory_order_relaxed);
    if (binary) INSTALL_HOOK(Logger, MainEffectAlpha_AuditProgramBinary, binary);

    auto source = shaderSymbol("glShaderSource");
    auto compile = shaderSymbol("glCompileShader");
    auto link = shaderSymbol("glLinkProgram");
    if (source && compile && link) {
        // Install both rollback hooks before making any source changes.
        INSTALL_HOOK(Logger, MainEffectAlpha_AuditLinkProgram, link);
        INSTALL_HOOK(Logger, MainEffectAlpha_CompileShader, compile);
        INSTALL_HOOK(Logger, MainEffectAlpha_ShaderSource, source);
        BloomOnMainEffectFusion::SetSourceHooksAvailable(true);
        void* loader = UnityShaderCache::FindLoader();
        if (loader) INSTALL_HOOK(Logger, MainEffectAlpha_TestRUnityCacheLoad, loader);
        bloomCacheLoaderSignature.store(loader != nullptr, std::memory_order_relaxed);
        INFO("Passthrough MainEffect cache loader verified={}", loader != nullptr);
    }

    void* baseVertex = dlsym(gles, "glDrawElementsBaseVertex");
    if (!baseVertex && gles3) baseVertex = dlsym(gles3, "glDrawElementsBaseVertex");
    if (baseVertex) {
        INSTALL_HOOK(Logger, MainEffectAlpha_DrawElementsBaseVertex, baseVertex);
        UI_LOG("UI_MASK glDrawElementsBaseVertex hook installed");
    } else {
        UI_LOG("UI_MASK glDrawElementsBaseVertex unavailable; indexed UI may be missed");
    }
    // Instanced GLES3 draw path is used for two or more HD walls, and was
    // missing from the previous capture hooks. Resolve from either GLES
    // library, matching the existing base-vertex hook approach.
    void* instanced = dlsym(gles, "glDrawElementsInstanced");
    if (!instanced && gles3) instanced = dlsym(gles3, "glDrawElementsInstanced");
    if (instanced) {
        INSTALL_HOOK(Logger, MainEffectAlpha_DrawElementsInstanced, instanced);
        ALPHA_LOG("GT_DISTORT glDrawElementsInstanced hook installed");
    } else {
        ALPHA_LOG("GT_DISTORT glDrawElementsInstanced unavailable; multi-wall capture incomplete");
    }
    void* invalidateV2 = dlsym(gles, "glInvalidateFramebuffer");
    void* invalidateV3 = gles3 ? dlsym(gles3, "glInvalidateFramebuffer") : nullptr;
    void* invalidate = invalidateV2 ? invalidateV2 : invalidateV3;
    ALPHA_LOG("Invalidate symbol addresses: GLESv2=%p GLESv3=%p chosen=%p",
              invalidateV2, invalidateV3, invalidate);
    if (invalidate) {
        INSTALL_HOOK(Logger, MainEffectAlpha_Invalidate, invalidate);
        ALPHA_LOG("glInvalidateFramebuffer hook installation returned");
    } else {
        ALPHA_LOG("Could not hook glInvalidateFramebuffer; depth path unavailable, brightness fallback only");
    }
    void* clear = dlsym(gles, "glClear");
    if (!clear && gles3) clear = dlsym(gles3, "glClear");
    if (clear) {
        INSTALL_HOOK(Logger, MainEffectAlpha_Clear, clear);
        ALPHA_LOG("GT_OFF_TEST_E glClear hook installed (read-only)");
    }
    void* clearBufferfv = dlsym(gles, "glClearBufferfv");
    if (!clearBufferfv && gles3) clearBufferfv = dlsym(gles3, "glClearBufferfv");
    if (clearBufferfv) {
        INSTALL_HOOK(Logger, MainEffectAlpha_ClearBufferfv, clearBufferfv);
        ALPHA_LOG("GT_OFF_TEST_E glClearBufferfv hook installed (read-only)");
    }
    void* bindFramebuffer = dlsym(gles, "glBindFramebuffer");
    if (!bindFramebuffer && gles3)
        bindFramebuffer = dlsym(gles3, "glBindFramebuffer");
    if (bindFramebuffer) {
        INSTALL_HOOK(Logger, MainEffectAlpha_BindFramebuffer, bindFramebuffer);
        ALPHA_LOG("GT_AA_XR glBindFramebuffer lifecycle hook installed (read-only)");
    } else {
        ALPHA_LOG("GT_AA_XR glBindFramebuffer hook unavailable; leave event not observable");
    }
}

} // namespace GraphicsTweaks::Passthrough::MainEffectAlpha
