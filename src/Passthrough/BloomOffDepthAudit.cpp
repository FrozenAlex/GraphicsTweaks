#include "Passthrough/RenderPolicy.hpp"
// GT #17: Observe Unity URP CopyDepth -> XR CoreBlit while Bloom is OFF.
//
// Existing depth auditing is query-only; the isolated Test G callback
// deliberately invokes a separate diagnostic alpha-only draw at the
// verified XR FBO exit (but does not modify framebuffer attachments).
// It never reuses MainEffect's pending depth copy.

#include "Passthrough/BloomOffDepthAudit.hpp"
#include "Passthrough/BloomOffAlphaExperiment.hpp"
#include "Passthrough/BloomOffHDWallBridge.hpp"
#include "Passthrough/BloomOffUICoverageBridge.hpp"
#include "Passthrough/BloomOffMsaaFetch.hpp"
#include "Passthrough/BloomOffFusedBlit.hpp"
#include "Passthrough/PerfAblation.hpp"

namespace GraphicsTweaks::Passthrough::BloomOffOriginalDrawAudit {
    void Observe(unsigned gen, unsigned serial, unsigned draw,
                 unsigned path, GLsizei count, GLint fbo);
}

#include <GLES3/gl32.h>
#include <android/log.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>

// Match the existing MainEffectAlpha.cpp local enum definition; GLES NDK
// headers do not expose OVR_multiview attachment query enums directly.
#ifndef GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR 0x9630
#endif

namespace {

#define AUDIT_LOG(...) ((void)0)

std::atomic<unsigned> settingsGeneration{0};
std::atomic<bool> enabled{false};
std::atomic<int> settingsSignature{-1};
std::atomic<bool> displacementPipeline{false};
// The AA count actually applied by GraphicsTweaks at settings time.
// GL_SAMPLES queried during glInvalidateFramebuffer can be zero because
// the OVR multisampled multiview attachment has already resolved.
std::atomic<int> appliedMsaaSamples{0};
std::atomic<bool> experimentalAAOnlyEnabled{false};

struct Program {
    GLint depthSampler = -1;
    GLint colorSampler = -1;
    GLint scaleBias = -1;
};

struct FramebufferColor {
    GLint fbo = 0;
    GLint texture = 0;
    GLint objectType = GL_NONE;
    GLint red = -1;
    GLint green = -1;
    GLint blue = -1;
    GLint alpha = -1;
    GLint componentType = -1;
    GLint colorEncoding = -1;
    GLint views = -1;
};

struct Scene {
    GLint fbo = 0;
    GLint color = 0;
    GLint depth = 0;
    unsigned epoch = 0;
    // Captured at scene depth invalidation while the actual MSAA scene
    // framebuffer is still bound; excludes unrelated XR output samples.
    unsigned invalidateEvent = 0;
    GLint samples = 0;
    GLint sampleBuffers = 0;
    GLint depthBits = 0;
    GLint stencilBits = 0;
    GLint depthViews = -1;
};

struct Copy {
    GLuint outputTexture = 0;
    GLuint program = 0;
    GLint outputFbo = 0;
    GLint inputDepth = -1; // -1 = sampler binding could not be observed
    GLint samplerUnit = -1;
    GLint activeUnit = -1;
    GLint views = -1;
    GLint width = 0;
    GLint height = 0;
    Scene scene;
    unsigned sequence = 0;
    unsigned event = 0;
};

struct PendingOutput {
    GLuint originalProgram = 0;
    GLint sceneFbo = 0;
    GLuint sourceColor = 0;
    GLuint outputColor = 0;
    GLuint r32Depth = 0;
    GLint width = 0;
    GLint height = 0;
    unsigned epoch = 0;
    unsigned requiredCopies = 0;
    bool resolvedMsaa = false;
};

struct State {
    unsigned generation = 0;
    unsigned event = 0;
    unsigned invalidateCalls = 0;
    unsigned completedCopies = 0;
    unsigned probableOutputDraws = 0;
    unsigned strictPairs = 0;
    unsigned copiesInEpoch = 0;
    unsigned loggedCopies = 0;
    unsigned loggedOutputs = 0;
    unsigned armedOutputs = 0;
    unsigned postCallSamples = 0;
    unsigned postMatchedOutputs = 0;
    unsigned oneCopyCandidates = 0;
    unsigned oneCopySrgbMatches = 0;
    unsigned twoCopyMatches = 0;
    unsigned unmatchedFullscreen = 0;
    unsigned unknownR32ShaderSamples = 0;
    unsigned rejectedCopyCandidates = 0;
    unsigned missingSceneColor = 0;
    unsigned missingDepthCopies = 0;
    unsigned msaaDirectCandidates = 0;
    unsigned msaaArmed = 0;
    unsigned msaaGateRejectLogs = 0;
    unsigned aaDrawCalls = 0;
    unsigned aaDrawLogs = 0;
    unsigned aaInvalidateLogs = 0;

    // Test F: capture the direct-to-XR pass at its COLOR0+depth clear,
    // track indexed scene/UI draws, then observe the eventual FBO exit.
    // No new render-target binds, draw calls, or attachment mutations.
    unsigned aaXrSerial = 0;
    unsigned aaXrBeginLogs = 0;
    unsigned aaXrLeaveLogs = 0;
    unsigned aaXrDraws = 0;
    unsigned aaXrLastCount = 0;
    unsigned aaXrLastPath = 0;
    unsigned aaXrLastSampledProgram = 0;
    unsigned aaXrLastProgramDraw = 0;
    GLint aaXrFbo = 0;
    GLint aaXrColor = 0;
    GLint aaXrDepth = 0;
    GLint aaLastSampledFbo = 0;
    GLint aaLastSampledColor = 0;
    GLint aaLastSampledDepth = 0;
    GLuint aaLastSampledProgram = 0;
    Scene scene;
    Copy staged;
    Copy completed;
    PendingOutput pendingOutput;
    GLuint pendingFinalProgram = 0; // after-draw sidecar cleanup even if no strict match
    GLuint fusedOutputProgram = 0; // original CoreBlit replaced for this draw
    std::unordered_map<GLuint, Program> programs;
};
thread_local State state;

void Sync() {
    const unsigned generation = settingsGeneration.load(std::memory_order_acquire);
    if (generation == 0 || generation == state.generation) return;
    if (state.generation) {
        AUDIT_LOG("GT_DEPTH_AUDIT SUMMARY gen=%u invalidations=%u "
                  "copyDepthCompleted=%u probableOutputs=%u strictPairs=%u "
                  "oneCopyCandidates=%u oneCopySrgbMatches=%u twoCopyMatches=%u",
                  state.generation, state.invalidateCalls,
                  state.completedCopies, state.probableOutputDraws, state.strictPairs,
                  state.oneCopyCandidates, state.oneCopySrgbMatches,
                  state.twoCopyMatches);
    }
    state = {};
    state.generation = generation;
}

Program Fingerprint(GLuint program) {
    auto found = state.programs.find(program);
    if (found != state.programs.end()) return found->second;
    const Program fp {
        glGetUniformLocation(program, "_CameraDepthAttachment"),
        glGetUniformLocation(program, "_BlitTexture"),
        glGetUniformLocation(program, "_BlitScaleBias")
    };
    state.programs.emplace(program, fp);
    return fp;
}

GLint BoundFramebuffer(GLenum target) {
    GLint fbo = 0;
    glGetIntegerv(target == GL_READ_FRAMEBUFFER ?
        GL_READ_FRAMEBUFFER_BINDING : GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    return fbo;
}

GLint AttachmentName(GLenum target, GLenum attachment, GLint framebuffer) {
    if (framebuffer <= 0) return 0;
    GLint kind = GL_NONE;
    glGetFramebufferAttachmentParameteriv(target, attachment,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind);
    if (kind != GL_TEXTURE) return 0;
    GLint name = 0;
    glGetFramebufferAttachmentParameteriv(target, attachment,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
    return name;
}

FramebufferColor TargetColor() {
    FramebufferColor out;
    out.fbo = BoundFramebuffer(GL_DRAW_FRAMEBUFFER);
    if (out.fbo <= 0) return out;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
        &out.objectType);
    if (out.objectType != GL_TEXTURE) return out;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
        &out.texture);
    if (out.texture <= 0) return out;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE, &out.red);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE, &out.green);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE, &out.blue);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &out.alpha);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE,
        &out.componentType);
    // The final XR array was R8G8B8A8_SRGB in RenderDoc; this is an
    // additional conservative discriminator for the direct CopyDepth
    // -> CoreBlit route. An unknown/linear output MUST NOT be promoted.
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING,
        &out.colorEncoding);
    // On Quest's OVR_multiview extension, 2 means a stereo multiview FBO.
    // 0 is inconclusive: an array texture might be bound one slice at a time.
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR,
        &out.views);
    return out;
}

// No glActiveTexture calls: inspecting arbitrary sampler units would change
// GL state, so report -1 when the relevant unit isn't already active.
GLint BoundSamplerArray(GLuint program, GLint location,
                        GLint& samplerUnit, GLint& activeUnit) {
    samplerUnit = -1;
    activeUnit = -1;
    if (location < 0) return -1;
    glGetUniformiv(program, location, &samplerUnit);
    GLint activeTexture = GL_TEXTURE0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
    activeUnit = activeTexture - GL_TEXTURE0;
    if (activeUnit != samplerUnit) return -1;
    GLint name = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &name);
    return name;
}

bool FullscreenCandidate(GLenum mode, GLsizei count) {
    return (mode == GL_TRIANGLES && (count == 3 || count == 6)) ||
           (mode == GL_TRIANGLE_STRIP && count == 4);
}

bool IsR32F(const FramebufferColor& out) {
    return out.texture > 0 && out.red == 32 && out.green == 0 &&
           out.blue == 0 && out.alpha == 0 &&
           out.componentType == GL_FLOAT;
}

bool IsRgba8(const FramebufferColor& out) {
    return out.texture > 0 && out.red == 8 && out.green == 8 &&
           out.blue == 8 && out.alpha == 8;
}

} // namespace

namespace GraphicsTweaks::Passthrough::BloomOffDepthAudit {

void NotifyPassthroughStateChanged() {
    // Discard any stale XR FBO and R32 CopyDepth associations after a
    // passthrough scene transition. Sync() consumes this on the GL thread.
    settingsGeneration.fetch_add(1, std::memory_order_acq_rel);
}

void SetExperimentalAAOnlyEnabled(bool value) {
    const bool previous = experimentalAAOnlyEnabled.exchange(
        value, std::memory_order_acq_rel);
    if (previous != value) {
        settingsGeneration.fetch_add(1, std::memory_order_acq_rel);
        AUDIT_LOG("GT_AA_EXPERIMENT toggle=%d previous=%d "
                  "shaderCacheRequiresRestart=1",
                  value ? 1 : 0, previous ? 1 : 0);
    }
}

bool IsExperimentalAAOnlyEnabled() {
    return experimentalAAOnlyEnabled.load(std::memory_order_acquire);
}

bool IsAppliedMsaaOn() {
    return appliedMsaaSamples.load(std::memory_order_acquire) >= 2;
}

bool WantsMsaaDirectRepair() {
    return IsExperimentalAAOnlyEnabled() &&
           enabled.load(std::memory_order_acquire) &&
           appliedMsaaSamples.load(std::memory_order_acquire) >= 2 &&
           !displacementPipeline.load(std::memory_order_acquire) &&
           GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::IsRepairSession();
}

// Test F: this only recognizes a draw framebuffer after Unity has
// cleared color AND depth on a validated stereo RGBA8_sRGB + D24S8 FBO.
// It does not assume that merely binding such an FBO means a frame began.
// No GL state is changed, so Test B's UI sidecar stays off.
void ObserveAADirectXRClear(GLbitfield mask) {
    if (!WantsMsaaDirectRepair() ||
        (mask & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)) !=
            (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)) return;
    Sync();
    const FramebufferColor target = TargetColor();
    if (!IsRgba8(target) || target.views != 2 ||
        target.colorEncoding != GL_SRGB) return;
    const GLint depth = AttachmentName(
        GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, target.fbo);
    if (depth <= 0) return;
    GLint depthBits = 0, stencilBits = 0, depthViews = 0;
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &depthBits);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE, &stencilBits);
    glGetFramebufferAttachmentParameteriv(
        GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &depthViews);
    if (depthBits != 24 || stencilBits != 8 || depthViews != 2) return;
    GLint viewport[4] = {};
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (viewport[0] != 0 || viewport[1] != 0 ||
        viewport[2] < 256 || viewport[3] < 256) return;

    // A subsequent clear may be a fresh frame or a re-entry; do not
    // label it a guaranteed present boundary.
    if (state.aaXrFbo != 0 && state.aaXrDraws > 0 &&
        state.aaXrLeaveLogs < 12) {
        ++state.aaXrLeaveLogs;
        AUDIT_LOG("GT_DEPTH_AUDIT AA_XR_RESTART oldSerial=%u fbo=%d "
                  "draws=%u lastPath=%u lastCount=%u "
                  "frameBoundaryUnverified=1",
                  state.aaXrSerial, state.aaXrFbo, state.aaXrDraws,
                  state.aaXrLastPath, state.aaXrLastCount);
    }
    state.aaXrFbo = target.fbo;
    state.aaXrColor = target.texture;
    state.aaXrDepth = depth;
    state.aaXrDraws = 0;
    state.aaXrLastPath = 0;
    state.aaXrLastCount = 0;
    state.aaXrLastSampledProgram = 0;
    state.aaXrLastProgramDraw = 0;
    ++state.aaXrSerial;
    if (++state.aaXrBeginLogs <= 12 ||
        state.aaXrSerial % 256 == 0) {
        AUDIT_LOG("GT_DEPTH_AUDIT AA_XR_BEGIN serial=%u fbo=%d "
                  "color=%d depth=%d views=2 d24s8=1 "
                  "viewport=%dx%d appliedAAOn=1 beforeOriginalClear=1",
                  state.aaXrSerial, target.fbo, target.texture, depth,
                  viewport[2], viewport[3]);
    }
}

void ObserveAADirectXRBindFramebuffer(GLenum target, GLuint framebuffer) {
    if (!WantsMsaaDirectRepair() ||
        (target != GL_FRAMEBUFFER && target != GL_DRAW_FRAMEBUFFER))
        return;
    if (state.aaXrFbo == 0 ||
        static_cast<GLint>(framebuffer) == state.aaXrFbo) return;

    GLint bound = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &bound);
    if (bound != state.aaXrFbo) return;
    const unsigned n = ++state.aaXrLeaveLogs;
    if (n <= 20 || n % 256 == 0) {
        AUDIT_LOG("GT_DEPTH_AUDIT AA_XR_LEAVE serial=%u "
                  "fbo=%d nextFbo=%u color=%d depth=%d draws=%u "
                  "lastPath=%u lastCount=%u sampledProgram=%u "
                  "programAtDraw=%u beforeOriginalBind=1 "
                  "presentationNotProven=1",
                  state.aaXrSerial, state.aaXrFbo, framebuffer,
                  state.aaXrColor, state.aaXrDepth,
                  state.aaXrDraws, state.aaXrLastPath,
                  state.aaXrLastCount, state.aaXrLastSampledProgram,
                  state.aaXrLastProgramDraw);
    }
    // Test G: only the switch to FBO 0 after enough original geometry
    // draws is a candidate for a late alpha-only proof. Log above captures
    // the scene draw sequence BEFORE this internal diagnostic draw.
    if (framebuffer == 0) {
        GraphicsTweaks::Passthrough::BloomOffMsaaFetch::BeforeTrackedXRLeave(
            state.aaXrFbo, state.aaXrColor, state.aaXrDepth, state.aaXrDraws);
    }
    state.aaXrFbo = 0;
    state.aaXrColor = 0;
    state.aaXrDepth = 0;
}

// Temporary, READ-ONLY route trace. AA may render directly into the XR
// multiview target and never emit the familiar final CoreBlit. Sample
// existing draw hooks without GL writes, FBO rebinds, or GPU readbacks.
// Keep the draw count required by the late-XR repair, not its tracing.
void ObserveAADrawTarget(unsigned /*drawPath*/, GLsizei /*count*/) {
    if (!IsExperimentalAAOnlyEnabled() ||
        !enabled.load(std::memory_order_relaxed) ||
        appliedMsaaSamples.load(std::memory_order_relaxed) < 2) return;
    Sync();
    if (state.aaXrFbo <= 0) return;
    GLint drawFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
    if (drawFbo == state.aaXrFbo)
        ++state.aaXrDraws;
}

void NotifyAppliedMsaaSamples(int samples) {
    const int normalized = (samples >= 2) ? samples : 0;
    const int previous = appliedMsaaSamples.exchange(
        normalized, std::memory_order_acq_rel);
    if (previous == normalized) return;
    // Also reset bounded route diagnostics after a live AA toggle.
    const unsigned gen = settingsGeneration.fetch_add(
        1, std::memory_order_acq_rel) + 1;
    AUDIT_LOG("GT_DEPTH_AUDIT MSAA_SETTING gen=%u appliedSamples=%d "
              "previousSamples=%d invalidateDrawSamplesMayBeZero=1",
              gen, normalized, previous);
}

void NotifyScreenDisplacement(bool enabledNow) {
    const bool wasEnabled = displacementPipeline.exchange(
        enabledNow, std::memory_order_acq_rel);
    if (wasEnabled != enabledNow) {
        // Also reset the bounded audit samples and prior depth epochs.
        // Otherwise toggling shockwaves mid-scene can silently reuse
        // the old route's per-generation debug limits and staging.
        const unsigned gen = settingsGeneration.fetch_add(
            1, std::memory_order_acq_rel) + 1;
        AUDIT_LOG("GT_DEPTH_AUDIT DISPLACEMENT_ROUTE gen=%u enabled=%d "
                  "finalCoreRequiresTwoCopies=%d wallSidecarPolicyUnchanged=1",
                  gen, enabledNow ? 1 : 0, enabledNow ? 1 : 0);
    }
}

void NotifySceneReinitialized() {
    // Settings signatures stay identical across many Game -> Game automatic
    // restarts, so NotifySettings() alone cannot reset the render thread's
    // prior epoch / staged blit. This only increments the scene generation;
    // Sync() clears cached FBO/program/epoch identities on the next GLES
    // event. Leave the active Bloom OFF policy and GPU objects unchanged.
    const unsigned gen = settingsGeneration.fetch_add(
        1, std::memory_order_acq_rel) + 1;
    __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
        "GT_OFF_UI RESTART_SCENE auditGeneration=%u stateInvalidated=1",
        gen);
}

void NotifySettings(bool bloomToggle, int bloomQuality) {
    const bool off = BloomState{bloomToggle, bloomQuality}.off();
    const int signature = (bloomQuality << 1) | (bloomToggle ? 1 : 0);
    if (settingsSignature.exchange(signature, std::memory_order_acq_rel) ==
        signature) return;
    enabled.store(off, std::memory_order_release);
    GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::NotifySettings(
        bloomToggle, bloomQuality);
    const auto generation = settingsGeneration.fetch_add(
        1, std::memory_order_acq_rel) + 1;
    AUDIT_LOG("GT_DEPTH_AUDIT MODE gen=%u bloom=%d quality=%d enabled=%d",
              generation, bloomToggle ? 1 : 0, bloomQuality, off ? 1 : 0);
}

void ObserveDepthInvalidation(GLenum target, bool includesDepth) {
    if (!enabled.load(std::memory_order_relaxed) || !includesDepth) return;
    if (target != GL_FRAMEBUFFER && target != GL_DRAW_FRAMEBUFFER &&
        target != GL_READ_FRAMEBUFFER) return;
    Sync();
    ++state.event;
    ++state.invalidateCalls;

    const GLenum bound = target == GL_READ_FRAMEBUFFER ?
        GL_READ_FRAMEBUFFER : GL_DRAW_FRAMEBUFFER;
    const GLint fbo = BoundFramebuffer(bound);
    const GLint sceneColor = AttachmentName(bound, GL_COLOR_ATTACHMENT0, fbo);
    const GLint sceneDepth = AttachmentName(bound, GL_DEPTH_ATTACHMENT, fbo);

    // Each depth invalidate starts a NEW scene epoch. Never allow a copy
    // from an older invalidate to validate a newer presentation.
    state.scene = { fbo, sceneColor, sceneDepth, state.invalidateCalls };
    state.scene.invalidateEvent = state.event;
    GLint sceneColorKind = GL_NONE, sceneDepthKind = GL_NONE;
    GLint sampleBuffers = -1, samples = -1;
    if (fbo > 0) {
        glGetFramebufferAttachmentParameteriv(bound, GL_COLOR_ATTACHMENT0,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &sceneColorKind);
        glGetFramebufferAttachmentParameteriv(bound, GL_DEPTH_ATTACHMENT,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &sceneDepthKind);
        // Reports current DRAW FBO samples; for READ invalidations these
        // are contextual, not necessarily the READ attachment's samples.
        glGetIntegerv(GL_SAMPLE_BUFFERS, &sampleBuffers);
        glGetIntegerv(GL_SAMPLES, &samples);
        state.scene.samples = samples;
        state.scene.sampleBuffers = sampleBuffers;
        if (sceneDepthKind == GL_TEXTURE && sceneDepth > 0) {
            glGetFramebufferAttachmentParameteriv(
                bound, GL_DEPTH_ATTACHMENT,
                GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &state.scene.depthBits);
            glGetFramebufferAttachmentParameteriv(
                bound, GL_DEPTH_ATTACHMENT,
                GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE, &state.scene.stencilBits);
            glGetFramebufferAttachmentParameteriv(
                bound, GL_DEPTH_ATTACHMENT,
                GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR,
                &state.scene.depthViews);
        }
    }
    if (appliedMsaaSamples.load(std::memory_order_relaxed) >= 2) {
        const unsigned n = ++state.aaInvalidateLogs;
        if (n <= 12 || n % 256 == 0) {
            GLint viewport[4] = {};
            GLint colorViews = -1, colorEncoding = -1, alphaBits = -1;
            glGetIntegerv(GL_VIEWPORT, viewport);
            if (sceneColor > 0) {
                glGetFramebufferAttachmentParameteriv(bound,
                    GL_COLOR_ATTACHMENT0,
                    GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR,
                    &colorViews);
                glGetFramebufferAttachmentParameteriv(bound,
                    GL_COLOR_ATTACHMENT0,
                    GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &colorEncoding);
                glGetFramebufferAttachmentParameteriv(bound,
                    GL_COLOR_ATTACHMENT0,
                    GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &alphaBits);
            }
            AUDIT_LOG("GT_DEPTH_AUDIT AA_PRE_INVALIDATE serial=%u "
                      "gen=%u target=0x%x sceneFbo=%d color=%d depth=%d "
                      "colorViews=%d colorEncoding=0x%x alphaBits=%d "
                      "depthViews=%d depthBits=%d stencilBits=%d "
                      "samples=%d sampleBuffers=%d "
                      "viewport=%d,%d,%d,%d "
                      "lastSampledDraw=%d/%d/%d prog=%u "
                      "beforeOriginalInvalidate=1",
                      n, state.generation, target, fbo, sceneColor, sceneDepth,
                      colorViews, colorEncoding, alphaBits,
                      state.scene.depthViews, state.scene.depthBits,
                      state.scene.stencilBits, state.scene.samples,
                      state.scene.sampleBuffers,
                      viewport[0], viewport[1], viewport[2], viewport[3],
                      state.aaLastSampledFbo, state.aaLastSampledColor,
                      state.aaLastSampledDepth, state.aaLastSampledProgram);
        }
    }
    state.copiesInEpoch = 0;
    state.completed = {};
    state.staged = {};
    state.pendingOutput = {};
    if (state.invalidateCalls <= 6 || state.invalidateCalls % 256 == 0) {
        AUDIT_LOG("GT_DEPTH_AUDIT SCENE gen=%u event=%u epoch=%u "
                  "fbo=%d color=%d depth=%d colorKind=0x%x depthKind=0x%x "
                  "drawSamples=%d sampleBuffers=%d depthBits=%d "
                  "stencilBits=%d depthViews=%d",
                  state.generation, state.event, state.scene.epoch,
                  fbo, sceneColor, sceneDepth, sceneColorKind, sceneDepthKind,
                  samples, sampleBuffers, state.scene.depthBits,
                  state.scene.stencilBits, state.scene.depthViews);
    }
}

void ObserveDrawBefore(GLenum mode, GLsizei count, GLuint program) {
    if (!enabled.load(std::memory_order_relaxed) || !program ||
        !FullscreenCandidate(mode, count)) return;
    Sync();
    const Program fp = Fingerprint(program);
    if (fp.depthSampler < 0 && fp.colorSampler < 0) {
        // With MSAA, URP may resolve scene depth with a different shader
        // variant or use an extra pass. Do not guess that it is CopyDepth:
        // report unmatched fullscreen programs with bounded overhead.
        const unsigned n = ++state.unmatchedFullscreen;
        const bool logPass = n <= 8 || n % 512 == 0;
        // A bounded first-64-event window plus sparse samples avoids
        // querying FBO attachment state on every unknown fullscreen draw.
        const FramebufferColor out = (logPass || n <= 64) ?
            TargetColor() : FramebufferColor{};
        if (logPass) {
            GLint samples = -1;
            glGetIntegerv(GL_SAMPLES, &samples);
            AUDIT_LOG("GT_DEPTH_AUDIT MSAA_UNKNOWN_FULLSCREEN count=%u "
                      "prog=%u scene=%d/%d/%d target=%d/%d rgba=%d/%d/%d/%d "
                      "views=%d samples=%d",
                      n, program, state.scene.fbo, state.scene.color,
                      state.scene.depth, out.fbo, out.texture,
                      out.red, out.green, out.blue, out.alpha, out.views,
                      samples);
        }
        // If MSAA swaps the known CopyDepth shader for a new R32F
        // resolve variant, print its active uniform names/types without
        // changing GL state or guessing an unsafe sampler binding.
        if (IsR32F(out) && out.views == 2 &&
            state.unknownR32ShaderSamples++ < 3) {
            GLint uniforms = 0;
            glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
            AUDIT_LOG("GT_DEPTH_AUDIT MSAA_UNKNOWN_R32_PROGRAM "
                      "prog=%u count=%d", program, uniforms);
            for (GLint u = 0; u < uniforms && u < 24; ++u) {
                GLchar name[128] = {};
                GLsizei nameLength = 0;
                GLint arrayLength = 0;
                GLenum type = GL_NONE;
                glGetActiveUniform(program, static_cast<GLuint>(u),
                    sizeof(name), &nameLength, &arrayLength, &type, name);
                if (nameLength > 0)
                    AUDIT_LOG("GT_DEPTH_AUDIT MSAA_UNKNOWN_R32_UNIFORM "
                              "prog=%u idx=%d name=%s type=0x%x size=%d",
                              program, u, name, type, arrayLength);
            }
        }
        return;
    }

    GLint viewport[4] = {};
    glGetIntegerv(GL_VIEWPORT, viewport);
    // A fixed 1024px minimum previously discarded every 0.6x frame
    // (Quest base width 1680 * .6 = 1008). Program fingerprints, the
    // same-scene R32 copy, stereo attachment and output format remain
    // mandatory, so we can use the same 256px minimum as the UI mask.
    if (viewport[2] < 256 || viewport[3] < 256) return;
    ++state.event;

    // URP CopyDepth-like event: shader reads _CameraDepthAttachment and
    // writes a single-channel floating-point R32 target. Record only a
    // STAGED candidate here, since the actual draw hasn't executed yet.
    if (fp.depthSampler >= 0 && fp.colorSampler < 0) {
        const FramebufferColor target = TargetColor();
        if (!IsR32F(target) || state.scene.color <= 0 ||
            state.scene.depth <= 0) {
            const unsigned n = ++state.rejectedCopyCandidates;
            if (n <= 12 || n % 256 == 0) {
                GLint samples = -1;
                glGetIntegerv(GL_SAMPLES, &samples);
                AUDIT_LOG("GT_DEPTH_AUDIT MSAA_COPY_REJECT count=%u prog=%u "
                          "scene=%d/%d/%d target=%d/%d R=%d G=%d B=%d A=%d "
                          "type=0x%x views=%d samples=%d reason=%s",
                          n, program, state.scene.fbo, state.scene.color,
                          state.scene.depth, target.fbo, target.texture,
                          target.red, target.green, target.blue, target.alpha,
                          target.componentType, target.views, samples,
                          !IsR32F(target) ? "not-R32F" :
                          state.scene.color <= 0 ? "scene-color-missing" :
                          "scene-depth-missing");
            }
            return;
        }
        GLint samplerUnit = -1, activeUnit = -1;
        const GLint sampledDepth = BoundSamplerArray(
            program, fp.depthSampler, samplerUnit, activeUnit);
        state.staged = {};
        state.staged.outputTexture = static_cast<GLuint>(target.texture);
        state.staged.program = program;
        state.staged.outputFbo = target.fbo;
        state.staged.inputDepth = sampledDepth;
        state.staged.samplerUnit = samplerUnit;
        state.staged.activeUnit = activeUnit;
        state.staged.views = target.views;
        state.staged.width = viewport[2];
        state.staged.height = viewport[3];
        state.staged.scene = state.scene;
        state.staged.event = state.event;
        if (state.loggedCopies < 16) {
            AUDIT_LOG("GT_DEPTH_AUDIT COPY_PRE gen=%u event=%u prog=%u "
                      "r32=%d fbo=%d size=%dx%d views=%d "
                      "scene=%d/%d/%d depthInput=%d samplerUnit=%d activeUnit=%d "
                      "inputMatches=%d",
                      state.generation, state.event, program,
                      target.texture, target.fbo,
                      viewport[2], viewport[3], target.views,
                      state.scene.fbo, state.scene.color, state.scene.depth,
                      sampledDepth, samplerUnit, activeUnit,
                      sampledDepth >= 0 &&
                      sampledDepth == state.scene.depth ? 1 : 0);
        }
        return;
    }

    // Find _BlitTexture draws that take the EXACT preceding scene color.
    // This includes an intermediate CoreBlit and the final XR output;
    // only completed R32 copies from the current epoch can match.
    if (fp.colorSampler < 0 || fp.depthSampler >= 0 ||
        state.scene.color <= 0) return;
    GLint samplerUnit = -1, activeUnit = -1;
    const GLint sourceColor = BoundSamplerArray(
        program, fp.colorSampler, samplerUnit, activeUnit);
    if (sourceColor <= 0 || sourceColor != state.scene.color) {
        const unsigned n = ++state.missingSceneColor;
        if (n <= 12 || n % 256 == 0) {
            AUDIT_LOG("GT_DEPTH_AUDIT MSAA_CORE_SOURCE_REJECT count=%u "
                      "prog=%u blitSource=%d sourceSampler=%d activeSampler=%d "
                      "sceneFbo=%d sceneColor=%d sceneDepth=%d",
                      n, program, sourceColor, samplerUnit, activeUnit,
                      state.scene.fbo, state.scene.color, state.scene.depth);
        }
        return;
    }

    const FramebufferColor target = TargetColor();
    if (!IsRgba8(target) || target.texture == sourceColor) return;

    const Copy& copy = state.completed;
    if (copy.outputTexture == 0) {
        const unsigned n = ++state.missingDepthCopies;
        if (n <= 12 || n % 256 == 0) {
            GLint samples = -1;
            glGetIntegerv(GL_SAMPLES, &samples);
            AUDIT_LOG("GT_DEPTH_AUDIT MSAA_CORE_NO_R32 count=%u "
                      "prog=%u scene=%d/%d/%d target=%d/%d "
                      "views=%d encoding=0x%x samples=%d",
                      n, program, state.scene.fbo, state.scene.color,
                      state.scene.depth, target.fbo, target.texture,
                      target.views, target.colorEncoding, samples);
        }
    }
    const bool sameEpoch = copy.outputTexture > 0 &&
        copy.scene.epoch == state.scene.epoch &&
        copy.scene.color == sourceColor &&
        copy.scene.depth == state.scene.depth;
    const bool copyRecent = sameEpoch && copy.event <= state.event &&
        state.event - copy.event <= 7;
    const bool sameSize = copy.width == viewport[2] &&
        copy.height == viewport[3];
    const bool depthSamplerMatches = copy.inputDepth > 0 &&
        copy.inputDepth == state.scene.depth;
    const bool depthTextureAlive = copy.outputTexture > 0 &&
        glIsTexture(copy.outputTexture) == GL_TRUE;
    // URP has two observed routes:
    //  - With HD/displacement: CopyDepth -> intermediate CoreBlit ->
    //    CopyDepth -> final XR CoreBlit (two completed copies).
    //  - With forced depth and transparent walls: CopyDepth -> final
    //    XR CoreBlit directly (one completed copy).
    //
    // For the direct route, require the final output's sRGB attachment
    // AND that the CoreBlit directly follows the completed depth copy.
    // This is more specific than accepting "one copy" alone, which
    // could otherwise promote an intermediate render texture.
    const bool stereoFullRes = sameSize && target.views == 2 &&
        copy.views == 2;
    const bool twoCopyRoute = state.copiesInEpoch == 2 &&
        copyRecent && stereoFullRes;
    const bool directAfterCopy = copy.event > 0 &&
        state.event == copy.event + 1;
    const bool oneCopyRoute = state.copiesInEpoch == 1 &&
        copyRecent && stereoFullRes && directAfterCopy &&
        target.colorEncoding == GL_SRGB;
    if (state.copiesInEpoch == 1 && sameEpoch) {
        ++state.oneCopyCandidates;
        if (oneCopyRoute) ++state.oneCopySrgbMatches;
        if (state.oneCopyCandidates <= 16) {
            AUDIT_LOG("GT_DEPTH_AUDIT DIRECT_ROUTE gen=%u event=%u "
                      "encoding=0x%x expectedSrgb=0x%x copyEvent=%u "
                      "copyAge=%u directAfter=%d stereo=%d eligible=%d",
                      state.generation, state.event,
                      target.colorEncoding, GL_SRGB, copy.event,
                      state.event - copy.event, directAfterCopy ? 1 : 0,
                      stereoFullRes ? 1 : 0, oneCopyRoute ? 1 : 0);
        }
    }
    if (twoCopyRoute) ++state.twoCopyMatches;
    const bool likelyFinal = twoCopyRoute || oneCopyRoute;
    const bool strictPair = likelyFinal && depthSamplerMatches &&
        depthTextureAlive;
    const bool hdRepair = GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::WantsHDWallSidecar();
    // Shockwaves also set screenDisplacementEffects even for Low/Medium
    // walls. In either displacement pipeline, CopyDepth #1 may lead to an
    // INTERMEDIATE CoreBlit, not XR presentation. Preserve HD wall sidecar
    // classification separately; only High walls need wall-only geometry.
    const bool requiresTwoCopyFinal =
        hdRepair || displacementPipeline.load(std::memory_order_acquire);
    const bool finalForRepair = !requiresTwoCopyFinal || twoCopyRoute;

    // OVR multisampled multiview can resolve its D24S8 scene attachment
    // directly into a GL_TEXTURE_2D_ARRAY while URP omits R32 CopyDepth.
    // Never infer this path from AA settings alone. Require the actual
    // 2+/sample stereo D24S8 framebuffer, no R32 draws this epoch,
    // a direct-after-invalidation stereo sRGB CoreBlit, and no
    // shockwave/HD displacement intermediate presentation.
    const bool msaaDirectCandidate =
        IsExperimentalAAOnlyEnabled() &&
        !strictPair && !requiresTwoCopyFinal &&
        state.scene.fbo > 0 && state.scene.color > 0 &&
        state.scene.depth > 0 &&
        // Invalidate is issued after an implicit OVR multiview resolve:
        // GL_SAMPLES and GL_SAMPLE_BUFFERS often report 0 even when the
        // applied AA setting is 2x or 4x (confirmed in headset log).
        // The applied setting alone is NOT sufficient: continue requiring
        // the same-scene stereo D24S8 attachment and direct final blit.
        appliedMsaaSamples.load(std::memory_order_acquire) >= 2 &&
        state.scene.depthBits == 24 && state.scene.stencilBits == 8 &&
        state.scene.depthViews == 2 &&
        state.copiesInEpoch == 0 && copy.outputTexture == 0 &&
        target.views == 2 && target.colorEncoding == GL_SRGB &&
        state.event == state.scene.invalidateEvent + 1 &&
        glIsTexture(static_cast<GLuint>(state.scene.depth)) == GL_TRUE;
    // A setting change resets State via Sync(); log a bounded set of
    // specific failed predicates rather than another all-zero MSAA run.
    if (appliedMsaaSamples.load(std::memory_order_relaxed) >= 2 &&
        copy.outputTexture == 0 && !msaaDirectCandidate) {
        const unsigned n = ++state.msaaGateRejectLogs;
        if (n <= 16 || n % 500 == 0) {
            AUDIT_LOG("GT_DEPTH_AUDIT MSAA_GATE_REJECT serial=%u "
                      "scene=%d/%d/%d depth=%d/%d/%d "
                      "copyCount=%u views=%d encoding=0x%x "
                      "invalidateEvent=%u drawEvent=%u "
                      "sourceMatches=%d displacement=%d "
                      "textureAlive=%d",
                      n, state.scene.fbo, state.scene.color,
                      state.scene.depth, state.scene.depthBits,
                      state.scene.stencilBits, state.scene.depthViews,
                      state.copiesInEpoch, target.views,
                      target.colorEncoding,
                      state.scene.invalidateEvent, state.event,
                      sourceColor == state.scene.color ? 1 : 0,
                      requiresTwoCopyFinal ? 1 : 0,
                      glIsTexture(static_cast<GLuint>(state.scene.depth))
                          == GL_TRUE ? 1 : 0);
        }
    }
    if (msaaDirectCandidate) {
        const unsigned n = ++state.msaaDirectCandidates;
        if (n <= 12 || n % 500 == 0)
            AUDIT_LOG("GT_DEPTH_AUDIT MSAA_DIRECT_CANDIDATE serial=%u "
                      "gen=%u scene=%d/%d/%d appliedAA=%d "
                      "invalidateSamples=%d depthViews=%d "
                      "out=%d/%d size=%dx%d",
                      n, state.generation,
                      state.scene.fbo, state.scene.color, state.scene.depth,
                      appliedMsaaSamples.load(std::memory_order_relaxed),
                      state.scene.samples, state.scene.depthViews,
                      target.fbo, target.texture, viewport[2], viewport[3]);
    }

    // A final CoreBlit consumes the UI/HD sidecars after Unity's draw.
    if (((likelyFinal && finalForRepair) || msaaDirectCandidate) &&
        GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::IsRepairSession())
        state.pendingFinalProgram = program;
    // The original fullscreen shader may flip or scale UVs. An alpha pass
    // using gl_FragCoord may only sample depth and scene color at the same
    // output pixel when the original blit has identity scale+bias.
    GLfloat scaleBias[4] = {1.0f, 1.0f, 0.0f, 0.0f};
    if (fp.scaleBias >= 0)
        glGetUniformfv(program, fp.scaleBias, scaleBias);
    const bool identityUv = fp.scaleBias >= 0 &&
        std::fabs(scaleBias[0] - 1.0f) < 0.0001f &&
        std::fabs(scaleBias[1] - 1.0f) < 0.0001f &&
        std::fabs(scaleBias[2]) < 0.0001f &&
        std::fabs(scaleBias[3]) < 0.0001f;
    if ((likelyFinal || msaaDirectCandidate) && state.loggedOutputs < 24) {
        AUDIT_LOG("GT_DEPTH_AUDIT BLIT_UV gen=%u event=%u scaleLoc=%d "
                  "scaleBias=%.3f,%.3f,%.3f,%.3f identity=%d",
                  state.generation, state.event, fp.scaleBias,
                  scaleBias[0], scaleBias[1], scaleBias[2], scaleBias[3],
                  identityUv ? 1 : 0);
    }

    if (likelyFinal || msaaDirectCandidate) ++state.probableOutputDraws;
    if (strictPair || msaaDirectCandidate) {
        if (strictPair) ++state.strictPairs;
        // Only arm for a validated current-epoch source+output pair,
        // then execute strictly AFTER Unity's original CoreBlit.
        const bool repairEnabled =
            GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::IsRepairSession();
        if (state.postCallSamples < 12 && state.generation != 0 &&
            (repairEnabled || state.postCallSamples < 3)) {
            ++state.postCallSamples;
            AUDIT_LOG("GT_DEPTH_AUDIT GATE gen=%u event=%u strictPair=%d "
                      "msaaDirect=%d identityUv=%d repairEnabled=%d "
                      "hdWallMask=%d requiresTwoCopyFinal=%d "
                      "copyCount=%u pendingWillArm=%d",
                      state.generation, state.event,
                      strictPair ? 1 : 0, msaaDirectCandidate ? 1 : 0,
                      identityUv ? 1 : 0, repairEnabled ? 1 : 0,
                      hdRepair ? 1 : 0, requiresTwoCopyFinal ? 1 : 0,
                      state.copiesInEpoch,
                      (identityUv && repairEnabled &&
                       (finalForRepair || msaaDirectCandidate)) ? 1 : 0);
        }
        if (identityUv && repairEnabled &&
            (finalForRepair || msaaDirectCandidate)) {
            ++state.armedOutputs;
            if (msaaDirectCandidate) ++state.msaaArmed;
            if (state.armedOutputs <= 8)
                AUDIT_LOG("GT_DEPTH_AUDIT ARM gen=%u event=%u prog=%u "
                          "depth=%u kind=%s sceneColor=%d output=%d epoch=%u",
                          state.generation, state.event, program,
                          msaaDirectCandidate ?
                              static_cast<GLuint>(state.scene.depth) :
                              copy.outputTexture,
                          msaaDirectCandidate ? "MSAA_RESOLVED_D24" : "URP_R32",
                          sourceColor, target.texture, state.scene.epoch);
            state.pendingOutput.originalProgram = program;
            state.pendingOutput.sceneFbo = state.scene.fbo;
            state.pendingOutput.sourceColor =
                static_cast<GLuint>(sourceColor);
            state.pendingOutput.outputColor =
                static_cast<GLuint>(target.texture);
            state.pendingOutput.r32Depth = msaaDirectCandidate ?
                static_cast<GLuint>(state.scene.depth) : copy.outputTexture;
            state.pendingOutput.resolvedMsaa = msaaDirectCandidate;
            state.pendingOutput.width = viewport[2];
            state.pendingOutput.height = viewport[3];
            state.pendingOutput.epoch = state.scene.epoch;
            state.pendingOutput.requiredCopies = state.copiesInEpoch;
        }
    }

    if (state.loggedOutputs < 48 &&
        (state.loggedOutputs < 24 || state.probableOutputDraws % 128 == 0)) {
        ++state.loggedOutputs;
        AUDIT_LOG("GT_DEPTH_AUDIT CORE gen=%u event=%u prog=%u "
                  "scene=%d/%d/%d output=%d/%d "
                  "outputViews=%d outputSize=%dx%d "
                  "r32=%u r32Fbo=%d r32Views=%d copyCount=%u "
                  "depthInput=%d inputMatch=%d alive=%d "
                  "epochMatch=%d recent=%d sizeMatch=%d "
                  "likelyFinal=%d strictPair=%d msaaDirect=%d",
                  state.generation, state.event, program,
                  state.scene.fbo, state.scene.color, state.scene.depth,
                  target.fbo, target.texture, target.views,
                  viewport[2], viewport[3], copy.outputTexture,
                  copy.outputFbo, copy.views, state.copiesInEpoch,
                  copy.inputDepth, depthSamplerMatches ? 1 : 0,
                  depthTextureAlive ? 1 : 0,
                  sameEpoch ? 1 : 0, copyRecent ? 1 : 0,
                  sameSize ? 1 : 0, likelyFinal ? 1 : 0,
                  strictPair ? 1 : 0, msaaDirectCandidate ? 1 : 0);
    }
}

bool TryDrawFused(GLenum mode, GLint first, GLsizei count, GLuint program,
                  void (*originalDraw)(GLenum, GLint, GLsizei)) {
    if (mode != GL_TRIANGLES || first != 0 || count != 3 ||
        !GraphicsTweaks::Passthrough::PerfAblation::FusedCoreBlit() ||
        !GraphicsTweaks::Passthrough::PerfAblation::FullscreenAlphaRepair() ||
        !GraphicsTweaks::Passthrough::PerfAblation::ForcedCopyDepth() ||
        !GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::IsRepairSession() ||
        IsAppliedMsaaOn() || !originalDraw) return false;
    const PendingOutput& p = state.pendingOutput;
    if (p.originalProgram != program || p.resolvedMsaa || p.epoch == 0 ||
        p.epoch != state.scene.epoch || p.requiredCopies < 1 ||
        p.requiredCopies > 2 || state.copiesInEpoch != p.requiredCopies ||
        state.completed.scene.epoch != p.epoch ||
        state.completed.outputTexture != p.r32Depth) return false;
    if (GraphicsTweaks::Passthrough::BloomOffFusedBlit::TryDraw(
            p.sceneFbo, p.sourceColor, p.r32Depth, p.outputColor,
            p.width, p.height, originalDraw)) {
        state.fusedOutputProgram = program;
        return true;
    }
    return false;
}

void ObserveDrawAfter(GLenum mode, GLsizei count, GLuint program,
                      void (*originalDraw)(GLenum, GLint, GLsizei)) {
    if (!enabled.load(std::memory_order_relaxed) || !program ||
        !FullscreenCandidate(mode, count)) return;

    const bool fusedThisDraw = state.fusedOutputProgram == program;
    state.fusedOutputProgram = 0;
    // This branch is only for a completed, strictly matched XR CoreBlit.
    // It never calls MainEffect, captures D24S8, or mutates scene RGB.
    if (state.pendingOutput.originalProgram == program) {
        ++state.postMatchedOutputs;
        if (state.postMatchedOutputs <= 5) {
            AUDIT_LOG("GT_DEPTH_AUDIT POST_MATCH gen=%u event=%u "
                      "prog=%u pendingR32=%u currentR32=%u epoch=%u",
                      state.generation, state.event, program,
                      state.pendingOutput.r32Depth,
                      state.completed.outputTexture, state.scene.epoch);
        }
        const PendingOutput candidate = state.pendingOutput;
        state.pendingOutput = {};
        // The original R32 depth-copy route is unchanged. The MSAA
        // experiment requires the same live D24 attachment, matching epoch
        // and no CopyDepth in that epoch; it never substitutes stale R32.
        const bool validMsaaDepth = candidate.resolvedMsaa &&
            candidate.requiredCopies == 0 &&
            state.copiesInEpoch == 0 &&
            state.scene.fbo == candidate.sceneFbo &&
            state.scene.depth > 0 &&
            static_cast<GLuint>(state.scene.depth) == candidate.r32Depth &&
            appliedMsaaSamples.load(std::memory_order_acquire) >= 2 &&
            state.scene.depthBits == 24 && state.scene.stencilBits == 8 &&
            state.scene.depthViews == 2;
        const bool validR32Depth = !candidate.resolvedMsaa &&
            state.completed.scene.epoch == candidate.epoch &&
            state.completed.outputTexture == candidate.r32Depth &&
            candidate.requiredCopies >= 1 && candidate.requiredCopies <= 2 &&
            state.copiesInEpoch == candidate.requiredCopies;
        if (candidate.epoch != 0 &&
            candidate.epoch == state.scene.epoch &&
            (validMsaaDepth || validR32Depth)) {
            if (!fusedThisDraw) GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::Apply(
                candidate.sceneFbo, candidate.sourceColor, candidate.r32Depth,
                candidate.outputColor, candidate.width, candidate.height,
                candidate.resolvedMsaa ?
                    GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::DepthSource::ResolvedMsaaSceneD24 :
                    GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::DepthSource::UrpR32Copy,
                originalDraw);
        } else if (state.postMatchedOutputs <= 5) {
            AUDIT_LOG("GT_DEPTH_AUDIT POST_REJECT gen=%u event=%u "
                      "pendingEpoch=%u liveEpoch=%u copyEpoch=%u "
                      "pendingR32=%u liveR32=%u epochCopies=%u "
                      "requiredCopies=%u",
                      state.generation, state.event, candidate.epoch,
                      state.scene.epoch, state.completed.scene.epoch,
                      candidate.r32Depth, state.completed.outputTexture,
                      state.copiesInEpoch, candidate.requiredCopies);
        }
    }
    if (state.pendingFinalProgram == program) {
        state.pendingFinalProgram = 0;
        GraphicsTweaks::Passthrough::MainEffectAlpha::FinishBloomOffHDWallFrame();
        GraphicsTweaks::Passthrough::MainEffectAlpha::FinishBloomOffUIFrame();
    }
    if (state.staged.program != program) return;

    // Called ONLY after the original glDrawArrays returns, not after a
    // synthetic draw. Completion does not assert pixel correctness.
    const Copy staged = state.staged;
    state.staged = {};
    if (!staged.outputTexture ||
        staged.scene.epoch != state.scene.epoch) return;

    state.completed = staged;
    ++state.copiesInEpoch;
    ++state.completedCopies;
    state.completed.sequence = state.copiesInEpoch;
    state.completed.event = state.event;
    if (state.loggedCopies < 48 || state.completedCopies % 256 == 0) {
        ++state.loggedCopies;
        AUDIT_LOG("GT_DEPTH_AUDIT COPY_DONE gen=%u event=%u "
                  "copySerial=%u epochCopy=%u r32=%u "
                  "inputDepth=%d sceneDepth=%d inputMatch=%d alive=%d "
                  "size=%dx%d views=%d",
                  state.generation, state.event, state.completedCopies,
                  state.copiesInEpoch, state.completed.outputTexture,
                  state.completed.inputDepth, state.scene.depth,
                  state.completed.inputDepth > 0 &&
                  state.completed.inputDepth == state.scene.depth ? 1 : 0,
                  glIsTexture(state.completed.outputTexture) == GL_TRUE ? 1 : 0,
                  state.completed.width, state.completed.height,
                  state.completed.views);
    }
}

} // namespace GraphicsTweaks::Passthrough::BloomOffDepthAudit
