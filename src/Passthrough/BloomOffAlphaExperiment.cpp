#include "Passthrough/RenderPolicy.hpp"
// GT #17: automatic Bloom-OFF alpha-only R32-depth repair.
//
// GT #17 HD trial: reuse the GT #16 wall-only stereo depth sidecar during
// Bloom OFF, without modifying MainEffect or making any new scene depth copy.
// The alpha-only GL_MAX overlay uses 0.50 for visible HD cores and 1.00 for
// missing-alpha solid geometry, while preserving original scene RGB.
// HD repair distinguishes wall-free frames from invalid wall captures.

#include "Passthrough/BloomOffAlphaExperiment.hpp"
#include "Passthrough/BloomOffDepthAudit.hpp"
#include "Passthrough/SeeThroughState.hpp"
#include "Passthrough/PerfAblation.hpp"
#include "Passthrough/DistortedWallProbe.hpp"
#include "Passthrough/BloomOffHDWallBridge.hpp"
#include "Passthrough/BloomOffUICoverageBridge.hpp"

#include <GLES3/gl32.h>
#include <android/log.h>
#include <atomic>
#include <string>

#ifndef GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR 0x9630
#endif

namespace {

#define ALPHA_OFF_LOG(...) ((void)0)

std::atomic<unsigned> offActivation{0};
std::atomic<bool> repairEnabled{false};
std::atomic<int> settingsSignature{-1};

constexpr const char* kVertex = R"GLSL(#version 320 es
precision highp float;
void main() {
    vec2 position;
    if (gl_VertexID == 0) position = vec2(-1.0, -1.0);
    else if (gl_VertexID == 1) position = vec2(3.0, -1.0);
    else position = vec2(-1.0, 3.0);
    gl_Position = vec4(position, 0.0, 1.0);
}
)GLSL";

constexpr const char* kFragment = R"GLSL(#version 320 es
precision highp float;
precision highp sampler2DArray;
uniform sampler2DArray uScene;
uniform sampler2DArray uDepth;
uniform highp sampler2DArray uHDWallDepth;
uniform sampler2DArray uUI;
uniform int uHaveHDWall;
uniform int uHaveUI;
uniform int uEye;
layout(location = 0) out vec4 outColor;
void main() {
    ivec3 texel = ivec3(ivec2(gl_FragCoord.xy), uEye);
    // Avoid an unconditional full-resolution stereo RGBA fetch.
    float depth = texelFetch(uDepth, texel, 0).r;

    // GT #17: URP's XR occlusion mesh renders into scene depth at the
    // near-plane extreme, but does not draw scene RGB. This invisible,
    // lens-hidden polygon used to satisfy "depth < 1", turning the
    // periphery of the XR swapchain opaque during alpha reconstruction.
    //
    // Conservative diagnostic: do not promote any alpha where depth is
    // at the near-plane limit. This also gates the UI overlay below;
    // ColorMask/GL_MAX and both eyes' original RGB remain unchanged.
    // If a real object is exactly at the near clip, preserve its source
    // alpha instead of guessing at missing coverage.
    if (depth <= 0.000001)
        discard; // GL_MAX(0, existing alpha) was a no-op.

    // Keep the already visually validated Bloom-OFF solid note mask.
    float promote = 0.0;
    if (depth < 0.999999) {
        float sceneAlpha = texelFetch(uScene, texel, 0).a;
        if (sceneAlpha < 0.015)
            promote = 1.0;
    }

    // HD obstacle depth is captured by mirroring the real wall shader into
    // its separate stereo depth buffer. A closer note wins on scene depth.
    // Never promote a visible HD core to 1.0; it has target alpha 0.50.
    bool visibleHDWallCore = false;
    if (uHaveHDWall != 0) {
        highp float wallDepth = texelFetch(uHDWallDepth, texel, 0).r;
        visibleHDWallCore =
            wallDepth < 0.999999 && depth >= wallDepth - 0.00001;
        if (visibleHDWallCore && promote > 0.0)
            promote = 0.50;
    }

    // Same UI-only alpha coverage formula as the working Bloom-ON mask:
    // alpha OVER the existing reconstructed scene, without touching RGB.
    // HD's distorted RGB moves relative to the undisplaced UI mask.
    // Exclude visible HD cores to avoid a stationary opaque UI shadow.
    if (uHaveUI != 0 && !visibleHDWallCore) {
        float ui = clamp(texelFetch(uUI, texel, 0).a, 0.0, 1.0);
        promote = 1.0 - (1.0 - promote) * (1.0 - ui);
    }

    // GL_MAX alpha blending leaves output unchanged for source alpha 0.
    // Skip those fragments so empty pixels don't perform blending/writes.
    if (promote <= 0.0)
        discard;
    outColor = vec4(0.0, 0.0, 0.0, promote);
}
)GLSL";

struct Resources {
    GLuint program = 0;
    GLuint framebuffer = 0;
    GLuint vao = 0;
    GLint sceneUniform = -1;
    GLint depthUniform = -1;
    GLint wallDepthUniform = -1;
    GLint haveWallUniform = -1;
    GLint uiUniform = -1;
    GLint haveUiUniform = -1;
    GLint eyeUniform = -1;
    unsigned attempted = 0;
    unsigned applied = 0;
    unsigned failed = 0;
    bool loggedFirst = false;
    bool initFailed = false;
};
thread_local Resources resources;

GLuint Compile(GLenum stage, const char* source) {
    GLuint shader = glCreateShader(stage);
    if (!shader) return 0;
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled) return shader;
    GLint len = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
    std::string info(len > 0 ? static_cast<size_t>(len) : 1, '\0');
    if (len > 0) glGetShaderInfoLog(shader, len, nullptr, info.data());
    ALPHA_OFF_LOG("GT_OFF_ALPHA shader compile FAILED: %s", info.c_str());
    glDeleteShader(shader);
    return 0;
}

bool EnsureResources() {
    auto& r = resources;
    if (r.program && r.framebuffer && r.vao &&
        glIsProgram(r.program) == GL_TRUE &&
        glIsFramebuffer(r.framebuffer) == GL_TRUE &&
        glIsVertexArray(r.vao) == GL_TRUE) return true;
    if (r.initFailed) return false;

    // Initialization may occur with Unity's own FBO/VAO bound. Every
    // temporary binding is restored before an alpha draw is attempted.
    GLint oldFbo = 0, oldVao = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &oldFbo);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &oldVao);
    const GLuint vert = Compile(GL_VERTEX_SHADER, kVertex);
    const GLuint frag = Compile(GL_FRAGMENT_SHADER, kFragment);
    if (!vert || !frag) {
        if (vert) glDeleteShader(vert);
        if (frag) glDeleteShader(frag);
        r.initFailed = true;
        return false;
    }

    const GLuint program = glCreateProgram();
    if (!program) {
        glDeleteShader(vert);
        glDeleteShader(frag);
        r.initFailed = true;
        return false;
    }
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
        std::string info(len > 0 ? static_cast<size_t>(len) : 1, '\0');
        if (len > 0) glGetProgramInfoLog(program, len, nullptr, info.data());
        ALPHA_OFF_LOG("GT_OFF_ALPHA link FAILED: %s", info.c_str());
        glDeleteProgram(program);
        r.initFailed = true;
        return false;
    }

    r.program = program;
    r.sceneUniform = glGetUniformLocation(program, "uScene");
    r.depthUniform = glGetUniformLocation(program, "uDepth");
    r.wallDepthUniform = glGetUniformLocation(program, "uHDWallDepth");
    r.haveWallUniform = glGetUniformLocation(program, "uHaveHDWall");
    r.uiUniform = glGetUniformLocation(program, "uUI");
    r.haveUiUniform = glGetUniformLocation(program, "uHaveUI");
    r.eyeUniform = glGetUniformLocation(program, "uEye");
    glGenFramebuffers(1, &r.framebuffer);
    glGenVertexArrays(1, &r.vao);
    if (!r.framebuffer || !r.vao ||
        r.sceneUniform < 0 || r.depthUniform < 0 ||
        r.wallDepthUniform < 0 || r.haveWallUniform < 0 ||
        r.uiUniform < 0 || r.haveUiUniform < 0 || r.eyeUniform < 0) {
        ALPHA_OFF_LOG("GT_OFF_ALPHA initialization FAILED program=%u fbo=%u vao=%u "
                      "uniforms=%d,%d,%d,%d,%d,%d,%d",
                      r.program, r.framebuffer, r.vao,
                      r.sceneUniform, r.depthUniform, r.wallDepthUniform,
                      r.haveWallUniform, r.uiUniform, r.haveUiUniform, r.eyeUniform);
        r.initFailed = true;
        return false;
    }

    // glGen* returns names, not initialized objects. Bind them once.
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r.framebuffer);
    glBindVertexArray(r.vao);
    glBindVertexArray(static_cast<GLuint>(oldVao));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(oldFbo));
    ALPHA_OFF_LOG("GT_OFF_ALPHA initialized shader=%u fbo=%u vao=%u",
                  r.program, r.framebuffer, r.vao);
    return true;
}

// Save/restore every GL state the isolated pass modifies.
struct SavedState {
    GLint drawFbo = 0;
    GLint program = 0;
    GLint vao = 0;
    GLint activeTexture = GL_TEXTURE0;
    GLint viewport[4] = {};
    GLboolean colorMask[4] = {};
    GLboolean blend = GL_FALSE, depth = GL_FALSE, stencil = GL_FALSE;
    GLboolean cull = GL_FALSE, scissor = GL_FALSE, alphaToCoverage = GL_FALSE;
    GLboolean rasterDiscard = GL_FALSE;
    GLint blendEquationRgb = GL_FUNC_ADD, blendEquationAlpha = GL_FUNC_ADD;
    GLint srcRgb = GL_ONE, dstRgb = GL_ZERO;
    GLint srcAlpha = GL_ONE, dstAlpha = GL_ZERO;

    void Save() {
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
        blend = glIsEnabled(GL_BLEND);
        depth = glIsEnabled(GL_DEPTH_TEST);
        stencil = glIsEnabled(GL_STENCIL_TEST);
        cull = glIsEnabled(GL_CULL_FACE);
        scissor = glIsEnabled(GL_SCISSOR_TEST);
        alphaToCoverage = glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
        rasterDiscard = glIsEnabled(GL_RASTERIZER_DISCARD);
        glGetIntegerv(GL_BLEND_EQUATION_RGB, &blendEquationRgb);
        glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &blendEquationAlpha);
        glGetIntegerv(GL_BLEND_SRC_RGB, &srcRgb);
        glGetIntegerv(GL_BLEND_DST_RGB, &dstRgb);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &srcAlpha);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &dstAlpha);
    }
    void Restore() const {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(drawFbo));
        glUseProgram(static_cast<GLuint>(program));
        glBindVertexArray(static_cast<GLuint>(vao));
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
        glBlendEquationSeparate(static_cast<GLenum>(blendEquationRgb),
                                static_cast<GLenum>(blendEquationAlpha));
        glBlendFuncSeparate(static_cast<GLenum>(srcRgb),
                            static_cast<GLenum>(dstRgb),
                            static_cast<GLenum>(srcAlpha),
                            static_cast<GLenum>(dstAlpha));
        if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
        if (depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if (stencil) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
        if (cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
        if (scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        if (alphaToCoverage) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        if (rasterDiscard) glEnable(GL_RASTERIZER_DISCARD);
        else glDisable(GL_RASTERIZER_DISCARD);
        glActiveTexture(static_cast<GLenum>(activeTexture));
    }
};

} // namespace

namespace GraphicsTweaks::Passthrough::BloomOffAlphaExperiment {

void NotifySettings(bool bloomToggle, int bloomQuality) {
    const int signature = (bloomQuality << 1) | (bloomToggle ? 1 : 0);
    if (settingsSignature.exchange(signature, std::memory_order_acq_rel) ==
        signature) return;
    const bool off = BloomState{bloomToggle, bloomQuality}.off();
    const unsigned session = off ?
        offActivation.fetch_add(1, std::memory_order_acq_rel) + 1 :
        offActivation.load(std::memory_order_acquire);
    // Default-on repair: every Bloom-OFF activation, including the first,
    // uses the same validated alpha pass. The activation counter only
    // identifies settings transitions for HD wall sidecar invalidation.
    repairEnabled.store(off, std::memory_order_release);
    ALPHA_OFF_LOG("GT_OFF_ALPHA MODE bloom=%d quality=%d offActivation=%u "
                  "variant=%s repairMask=DEPTH_AND_MISSING_ALPHA_NO_RGB_KEY "
                  "hdWallModeNow=%d hdWallSidecarRequired=%d",
                  bloomToggle ? 1 : 0, bloomQuality, session,
                  off ? "AUTO_REPAIR" : "BLOOM_ON",
                  GraphicsTweaks::Passthrough::DistortedWallProbe::IsDistortedMode() ? 1 : 0,
                  (off && GraphicsTweaks::Passthrough::DistortedWallProbe::IsDistortedMode()) ? 1 : 0);
}

bool IsRepairSession() {
    return repairEnabled.load(std::memory_order_acquire) &&
           GraphicsTweaks::Passthrough::SeeThroughState::IsActive();
}

bool WantsHDWallSidecar() {
    return IsRepairSession() &&
        GraphicsTweaks::Passthrough::DistortedWallProbe::IsDistortedMode();
}

unsigned ActiveOffSession() {
    return offActivation.load(std::memory_order_acquire);
}

void Apply(GLint sceneFbo, GLuint sceneColor, GLuint sceneDepthTexture,
           GLuint outputColor, GLint width, GLint height,
           DepthSource depthSource, OriginalDraw originalDraw) {
    const bool resolvedMsaa =
        depthSource == DepthSource::ResolvedMsaaSceneD24;
    const bool useHD = WantsHDWallSidecar();
    // Consume per-frame sidecar metadata on EVERY exit. The validated
    // final-output observer handles early rejects that never call Apply().
    // Keep all allocated GPU textures for reuse; Bloom ON is untouched.
    struct FinishBloomOffFrame {
        bool hd;
        ~FinishBloomOffFrame() {
            if (hd)
                GraphicsTweaks::Passthrough::MainEffectAlpha::FinishBloomOffHDWallFrame();
            GraphicsTweaks::Passthrough::MainEffectAlpha::FinishBloomOffUIFrame();
        }
    } finishFrame{useHD};
    // Live alpha-only ablation: keep CopyDepth and sidecar work intact,
    // but omit the two fullscreen stereo repair draws.
    if (!GraphicsTweaks::Passthrough::PerfAblation::FullscreenAlphaRepair()) return;
    if ((resolvedMsaa && !GraphicsTweaks::Passthrough::BloomOffDepthAudit::IsExperimentalAAOnlyEnabled()) ||
        !IsRepairSession() || !originalDraw ||
        !sceneColor || !sceneDepthTexture || !outputColor ||
        sceneColor == sceneDepthTexture ||
        outputColor == sceneColor || outputColor == sceneDepthTexture ||
        // Support GT's full 0.5x–2.0x stereo render-scale range.
        // Strict matched depth/FBO/viewport guards remain mandatory.
        // Unlike Bloom ON, this path does NOT allocate another depth image.
        width < 256 || height < 256 ||
        static_cast<long long>(width) * height > 12'000'000LL) {
        static thread_local unsigned dimensionRejects = 0;
        if (++dimensionRejects <= 12 || dimensionRejects % 500 == 0)
            ALPHA_OFF_LOG("GT_OFF_ALPHA SIZE_SKIP count=%u size=%dx%d "
                          "minDimension=256 maxPixelsPerEye=12000000",
                          dimensionRejects, width, height);
        return;
    }

    GLuint hdWallDepth = 0;
    bool haveWallDepth = false;
    if (useHD) {
        const auto status = GraphicsTweaks::Passthrough::MainEffectAlpha::QueryBloomOffHDWallDepth(
            sceneFbo, sceneColor, width, height, hdWallDepth);
        haveWallDepth = status == GraphicsTweaks::Passthrough::MainEffectAlpha::HDWallSidecarState::Ready;
        if (status == GraphicsTweaks::Passthrough::MainEffectAlpha::HDWallSidecarState::CaptureFailed) {
            // A recognized wall was drawn but the sidecar is invalid.
            // Fail closed so no visible distorted core is made opaque.
            static thread_local unsigned misses = 0;
            if (++misses <= 8 || misses % 500 == 0)
                ALPHA_OFF_LOG("GT_OFF_ALPHA HD_SKIP recognized-wall-capture-failed "
                              "count=%u sceneFBO=%d sceneColor=%u size=%dx%d",
                              misses, sceneFbo, sceneColor, width, height);
            return;
        }
        if (!haveWallDepth) {
            static thread_local unsigned wallFreeFrames = 0;
            if (++wallFreeFrames <= 8 || wallFreeFrames % 500 == 0)
                ALPHA_OFF_LOG("GT_OFF_ALPHA HD_NO_WALL count=%u "
                              "repairNotesWithoutSidecar=1",
                              wallFreeFrames);
        }
    }

    GLuint uiMask = 0;
    bool haveUI = GraphicsTweaks::Passthrough::MainEffectAlpha::QueryBloomOffUICoverage(
        sceneFbo, sceneColor, width, height, uiMask);
    // Never read the render target we're writing, and never reinterpret the
    // R32 depth or source color as UI coverage, even if GL names were reused.
    if (haveUI && (uiMask == outputColor ||
                   uiMask == sceneColor || uiMask == sceneDepthTexture)) {
        ALPHA_OFF_LOG("GT_OFF_UI SKIP feedback-or-alias texture=%u "
                      "source=%u r32=%u output=%u",
                      uiMask, sceneColor, sceneDepthTexture, outputColor);
        haveUI = false;
        uiMask = 0;
    }

    auto& r = resources;
    ++r.attempted;
    if (r.attempted <= 8) {
        ALPHA_OFF_LOG("GT_OFF_ALPHA ENTER attempted=%u depth=%u "
                      "source=%u output=%u size=%dx%d hdMode=%d haveWall=%d "
                      "hdDepth=%u haveUI=%d uiMask=%u depthKind=%s",
                      r.attempted, sceneDepthTexture, sceneColor, outputColor,
                      width, height, useHD ? 1 : 0, haveWallDepth ? 1 : 0,
                      hdWallDepth, haveUI ? 1 : 0, uiMask,
                      resolvedMsaa ? "MSAA_RESOLVED_D24" : "URP_R32");
    }

    // No feedback: the output color is never sampled. Confirm Unity's
    // original source array is still bound on the active sampler unit.
    SavedState saved;
    saved.Save();
    GLint currentSceneBinding = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &currentSceneBinding);
    if (currentSceneBinding != static_cast<GLint>(sceneColor)) {
        if (r.failed++ < 8)
            ALPHA_OFF_LOG("GT_OFF_ALPHA SKIP scene sampler binding changed expected=%u actual=%d",
                          sceneColor, currentSceneBinding);
        return;
    }
    GLint attachmentKind = GL_NONE, attachmentTexture = 0;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
        &attachmentKind);
    if (attachmentKind != GL_TEXTURE) return;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
        &attachmentTexture);
    if (attachmentTexture != static_cast<GLint>(outputColor) ||
        glIsTexture(sceneDepthTexture) != GL_TRUE ||
        glIsTexture(outputColor) != GL_TRUE) {
        if (r.failed++ < 8)
            ALPHA_OFF_LOG("GT_OFF_ALPHA SKIP invalid-output-or-depth tex=%d "
                          "expected=%u r32=%u", attachmentTexture,
                          outputColor, sceneDepthTexture);
        return;
    }
    if (saved.viewport[0] != 0 || saved.viewport[1] != 0 ||
        saved.viewport[2] != width || saved.viewport[3] != height) {
        if (r.failed++ < 8)
            ALPHA_OFF_LOG("GT_OFF_ALPHA SKIP viewport=%d,%d,%d,%d expected=0,0,%d,%d",
                          saved.viewport[0], saved.viewport[1],
                          saved.viewport[2], saved.viewport[3], width, height);
        return;
    }

    if (!EnsureResources()) {
        if (r.failed++ < 8)
            ALPHA_OFF_LOG("GT_OFF_ALPHA SKIP init-failed");
        return;
    }

    // Bind the R32 depth to one spare texture unit, and restore both the
    // texture and any Unity sampler object when our pass finishes.
    GLint maxTextureUnits = 0, maxFragmentUnits = 0;
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &maxTextureUnits);
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &maxFragmentUnits);
    if (maxFragmentUnits < maxTextureUnits) maxTextureUnits = maxFragmentUnits;
    const GLint originalSceneUnit = saved.activeTexture - GL_TEXTURE0;
    GLint spareUnit = maxTextureUnits - 1;
    while (spareUnit == originalSceneUnit) --spareUnit;
    if (spareUnit < 0 || spareUnit >= maxTextureUnits) {
        if (r.failed++ < 8)
            ALPHA_OFF_LOG("GT_OFF_ALPHA SKIP no-spare-unit fragmentUnits=%d sourceUnit=%d",
                          maxTextureUnits, originalSceneUnit);
        return;
    }

    GLint wallUnit = spareUnit - 1;
    while (wallUnit == originalSceneUnit) --wallUnit;
    if (haveWallDepth && wallUnit < 0) {
        if (r.failed++ < 8)
            ALPHA_OFF_LOG("GT_OFF_ALPHA HD_SKIP no wall sampler unit");
        return;
    }

    // Reserve another distinct unit for the UI mask if coverage was captured.
    // If units are exhausted, preserve the working notes/walls pass and
    // simply omit the optional UI promotion this frame.
    GLint uiUnit = (haveWallDepth ? wallUnit : spareUnit) - 1;
    while (uiUnit == originalSceneUnit) --uiUnit;
    const bool useUI = haveUI && uiUnit >= 0;
    if (haveUI && !useUI && r.failed++ < 8)
        ALPHA_OFF_LOG("GT_OFF_UI SKIP no spare UI sampler unit");

    glActiveTexture(GL_TEXTURE0 + spareUnit);
    GLint spareTexture = 0, spareSampler = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &spareTexture);
    glGetIntegerv(GL_SAMPLER_BINDING, &spareSampler);
    glBindTexture(GL_TEXTURE_2D_ARRAY, sceneDepthTexture);
    if (resolvedMsaa) {
        // Validate the actual texture behind OVR's multisampled multiview
        // attachment. The extension renders to a non-multisampled array
        // and resolves it automatically. Never assume a generic MSAA
        // renderbuffer or sampler2DMS is safe to sample as sampler2DArray.
        GLint internalFormat = 0, texW = 0, texH = 0, texLayers = 0;
        GLint compareMode = GL_NONE;
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0,
            GL_TEXTURE_INTERNAL_FORMAT, &internalFormat);
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0,
            GL_TEXTURE_WIDTH, &texW);
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0,
            GL_TEXTURE_HEIGHT, &texH);
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0,
            GL_TEXTURE_DEPTH, &texLayers);
        glGetTexParameteriv(GL_TEXTURE_2D_ARRAY,
            GL_TEXTURE_COMPARE_MODE, &compareMode);
        const bool validResolvedDepth =
            internalFormat == GL_DEPTH24_STENCIL8 &&
            texW == width && texH == height &&
            texLayers == 2 && compareMode == GL_NONE;
        if (!validResolvedDepth) {
            static thread_local unsigned rejects = 0;
            const unsigned n = ++rejects;
            if (n <= 10 || n % 500 == 0)
                ALPHA_OFF_LOG("GT_OFF_ALPHA MSAA_D24_SKIP serial=%u "
                              "depth=%u fmt=0x%x size=%dx%dx%d "
                              "compare=0x%x expected=0x%x %dx%dx2",
                              n, sceneDepthTexture, internalFormat,
                              texW, texH, texLayers, compareMode,
                              GL_DEPTH24_STENCIL8, width, height);
            glBindTexture(GL_TEXTURE_2D_ARRAY,
                          static_cast<GLuint>(spareTexture));
            glActiveTexture(static_cast<GLenum>(saved.activeTexture));
            return;
        }
        static thread_local unsigned accepted = 0;
        const unsigned n = ++accepted;
        if (n <= 6 || n % 500 == 0)
            ALPHA_OFF_LOG("GT_OFF_ALPHA MSAA_D24_ACCEPT serial=%u "
                          "depth=%u fmt=0x%x size=%dx%dx%d",
                          n, sceneDepthTexture, internalFormat,
                          texW, texH, texLayers);
    }
    glBindSampler(spareUnit, 0);
    GLint wallPreviousTexture = 0, wallPreviousSampler = 0;
    if (haveWallDepth) {
        glActiveTexture(GL_TEXTURE0 + wallUnit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &wallPreviousTexture);
        glGetIntegerv(GL_SAMPLER_BINDING, &wallPreviousSampler);
        glBindTexture(GL_TEXTURE_2D_ARRAY, hdWallDepth);
        glBindSampler(wallUnit, 0);
    }
    GLint uiPreviousTexture = 0, uiPreviousSampler = 0;
    if (useUI) {
        glActiveTexture(GL_TEXTURE0 + uiUnit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &uiPreviousTexture);
        glGetIntegerv(GL_SAMPLER_BINDING, &uiPreviousSampler);
        glBindTexture(GL_TEXTURE_2D_ARRAY, uiMask);
        glBindSampler(uiUnit, 0);
    }
    glActiveTexture(static_cast<GLenum>(saved.activeTexture));

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r.framebuffer);
    glUseProgram(r.program);
    glBindVertexArray(r.vao);
    glViewport(0, 0, width, height);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_RASTERIZER_DISCARD);
    // CRITICAL: Preserve RGB and the exact previously-composited XR alpha.
    // This pass may only PROMOTE alpha at selected depth-covered pixels.
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_MAX);
    glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ONE);
    glUniform1i(r.sceneUniform, originalSceneUnit);
    glUniform1i(r.depthUniform, spareUnit);
    glUniform1i(r.wallDepthUniform, haveWallDepth ? wallUnit : spareUnit);
    glUniform1i(r.haveWallUniform, haveWallDepth ? 1 : 0);
    glUniform1i(r.uiUniform, useUI ? uiUnit : spareUnit);
    glUniform1i(r.haveUiUniform, useUI ? 1 : 0);

    // Preflight BOTH eye attachments, so an unsupported second eye cannot
    // leave a partially repaired stereo pair.
    bool completed = true;
    for (GLint eye = 0; eye < 2; ++eye) {
        glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                  outputColor, 0, eye);
        const GLenum status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            if (r.failed++ < 8)
                ALPHA_OFF_LOG("GT_OFF_ALPHA FBO incomplete eye=%d status=0x%x", eye, status);
            completed = false;
            break;
        }
    }
    if (completed) {
        for (GLint eye = 0; eye < 2; ++eye) {
            glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER,
                                      GL_COLOR_ATTACHMENT0, outputColor, 0, eye);
            glUniform1i(r.eyeUniform, eye);
            // The GLES trampoline bypasses MainEffect's hook and sidecars.
            originalDraw(GL_TRIANGLES, 0, 3);
        }
    }

    if (useUI) {
        glActiveTexture(GL_TEXTURE0 + uiUnit);
        glBindTexture(GL_TEXTURE_2D_ARRAY,
                      static_cast<GLuint>(uiPreviousTexture));
        glBindSampler(uiUnit, static_cast<GLuint>(uiPreviousSampler));
    }
    if (haveWallDepth) {
        glActiveTexture(GL_TEXTURE0 + wallUnit);
        glBindTexture(GL_TEXTURE_2D_ARRAY,
                      static_cast<GLuint>(wallPreviousTexture));
        glBindSampler(wallUnit, static_cast<GLuint>(wallPreviousSampler));
    }
    glActiveTexture(GL_TEXTURE0 + spareUnit);
    glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(spareTexture));
    glBindSampler(spareUnit, static_cast<GLuint>(spareSampler));
    saved.Restore();

    if (completed) {
        ++r.applied;
        if (!r.loggedFirst || r.applied % 500 == 0) {
            ALPHA_OFF_LOG("GT_OFF_ALPHA APPLIED serial=%u depth=%u source=%u "
                          "output=%u size=%dx%d eyes=2 mode=GL_MAX_ALPHA "
                          "noRGBwrites=1 hdMode=%d hdWallSidecar=%d "
                          "hdWallAlpha=0.50 uiSidecar=%d "
                          "mask=DEPTH_MISSING_ALPHA_PLUS_UI_COVERAGE "
                          "xrOcclusionNearDepthExcluded=1 depthKind=%s",
                          r.applied, sceneDepthTexture, sceneColor, outputColor,
                          width, height, useHD ? 1 : 0, haveWallDepth ? 1 : 0,
                          useUI ? 1 : 0,
                          resolvedMsaa ? "MSAA_RESOLVED_D24" : "URP_R32");
            r.loggedFirst = true;
        }
    }
}

} // namespace GraphicsTweaks::Passthrough::BloomOffAlphaExperiment
