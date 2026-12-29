// GT #17 draft: direct-in-XR multiview MSAA alpha repair.
// This is deliberately isolated from the proven R32/CoreBlit AA-off path.
// EXT color framebuffer-fetch plus ARM depth fetch avoids sampling any
// texture currently attached to the draw framebuffer.
// Still a headset experiment: actual per-sample visuals/perf must be checked.

#include "Passthrough/BloomOffMsaaFetch.hpp"
#include "Passthrough/BloomOffDepthAudit.hpp"
#include "Passthrough/BloomOffAlphaExperiment.hpp"
#include "Passthrough/BloomOffUICoverageBridge.hpp"

#include <GLES3/gl32.h>
#include <android/log.h>
#include <array>
#include <string>

#ifndef GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR 0x9630
#endif

namespace GraphicsTweaks::Passthrough::BloomOffDepthHistogram { void Observe(GLuint vao); }
namespace GraphicsTweaks::Passthrough::BloomOffCopiedDepthProbe {
    void Observe(GLuint vao, GLuint depthCopy);
}

namespace {

#define MSAA_LOG(...) ((void)0)

constexpr const char* kVertex = R"GLSL(#version 320 es
#extension GL_OVR_multiview2 : require
precision highp float;
layout(num_views = 2) in;
flat out int vEye;
void main() {
    vEye = int(gl_ViewID_OVR);
    vec2 p = gl_VertexID == 0 ? vec2(-1.0, -1.0) :
             gl_VertexID == 1 ? vec2(3.0, -1.0) : vec2(-1.0, 3.0);
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

// TEST D ONLY: make the existing Bloom-OFF AA-on in-place draw write
// alpha=1 everywhere to determine whether alpha writes reach presentation.
// Flip this off to restore Test C's depth/UI framebuffer-fetch shader.
// This is NOT a visual fix: it intentionally hides passthrough, including
// the lens/occlusion-mesh region, wherever the draw survives.
constexpr bool kTestDForceOpaqueAlpha = true;

constexpr const char* kForceOpaqueFragment = R"GLSL(#version 320 es
precision highp float;
layout(location = 0) out highp vec4 outputColor;
void main() {
    // The GL_COLOR_WRITEMASK is (false,false,false,true), so the dummy
    // RGB components cannot overwrite the already-rendered scene.
    // No depth fetch, UI texture, or old-alpha fetch: isolate the
    // destination's ability to retain an alpha-only write.
    outputColor = vec4(0.0, 0.0, 0.0, 1.0);
}
)GLSL";

constexpr const char* kFragment = R"GLSL(#version 320 es
#extension GL_EXT_shader_framebuffer_fetch : require
#extension GL_ARM_shader_framebuffer_fetch_depth_stencil : require
precision highp float;
precision highp sampler2DArray;
flat in int vEye;
layout(location = 0) inout highp vec4 framebufferColor;
uniform sampler2DArray uUI;
uniform int uHaveUI;
void main() {
    // Both fetches read the *existing* framebuffer contents; there is
    // NO sampling from the attached color or D24S8 textures.
    highp float d = gl_LastFragDepthARM;
    highp float oldAlpha = framebufferColor.a;

    float promote = (d > 0.000001 && d < 0.999999 &&
                     oldAlpha < 0.015) ? 1.0 : 0.0;
    // The occlusion mesh writes near-plane depth without visible RGB.
    // Prevent opaque lens-hidden pixels, including under UI coverage.
    if (uHaveUI != 0 && d > 0.000001) {
        float ui = clamp(texelFetch(
            uUI, ivec3(ivec2(gl_FragCoord.xy), vEye), 0).a, 0.0, 1.0);
        promote = 1.0 - (1.0 - promote) * (1.0 - ui);
    }

    // The GL color mask also disables RGB writes as an extra safeguard.
    framebufferColor.a = max(oldAlpha, promote);
}
)GLSL";

// Accuracy-first AA repair. Unlike the discarded early Test C shader, this
// executes at Test G's *proven presentation-affecting* late XR-FBO boundary.
// Fetch the original per-sample alpha and framebuffer depth in place. The
// occlusion-mesh near plane and far/no-geometry depth must stay transparent.
// Existing alpha (including intentionally translucent obstacles) is preserved;
// only depth-covered fragments whose alpha is nearly missing are promoted.
// The separate Test B UI sidecar is deliberately NEVER re-enabled.
constexpr bool kUseLateDepthAwareRepair = true;

// TEST I: use the same late XR-FBO hook from Test G, but let the GPU's
// fixed-function depth comparison classify geometry at each covered sample.
// This avoids depending on gl_LastFragDepthARM values after implicit MSAA
// resolve. Test H's depth-fetch shader stays available for comparison.
// Two draws select the range 0.000001 <= depth < 1.0 without touching
// RGB, depth, stencil, or swapping to a second depth-sharing FBO.
constexpr bool kUseLateFixedDepthRangeRepair = false;
// Test K: sample an unattached depth copy, never ARM's late fetched depth.
constexpr bool kUseLateDepthSnapshotCopy = false;
constexpr const char* kLateSnapshotFragment = R"GLSL(#version 320 es
#extension GL_EXT_shader_framebuffer_fetch : require
precision highp float;
precision highp sampler2DArray;
flat in int vEye;
layout(location=0) inout highp vec4 framebufferColor;
uniform sampler2DArray uDepthSnapshot;
void main() {
    highp float d=texelFetch(uDepthSnapshot,
        ivec3(ivec2(gl_FragCoord.xy),vEye),0).r;
    if (d>0.000001 && d<0.999999 && framebufferColor.a<0.015)
        framebufferColor.a=1.0;
}
)GLSL";
constexpr const char* kLateFixedDepthFragment = R"GLSL(#version 320 es
#extension GL_EXT_shader_framebuffer_fetch : require
precision highp float;
layout(location = 0) inout highp vec4 framebufferColor;
uniform highp float uProbeDepth;
uniform int uNearPlaneRestore;
void main() {
    // REQUIRED: set the fragment's compared depth, never write depth
    // to the framebuffer (the host uses glDepthMask(GL_FALSE)).
    gl_FragDepth = uProbeDepth;

    if (uNearPlaneRestore != 0) {
        // Occlusion-mesh pixels have near-zero depth and must remain
        // passthrough, even though 1.0 > 0 also passes the first draw.
        framebufferColor.a = 0.0;
    } else if (framebufferColor.a < 0.015) {
        // Opaque geometry with missing alpha. Preserve UI, existing
        // translucency and per-sample fractional coverage.
        framebufferColor.a = 1.0;
    }
}
)GLSL";

constexpr const char* kLateDepthAwareFragment = R"GLSL(#version 320 es
#extension GL_EXT_shader_framebuffer_fetch : require
#extension GL_ARM_shader_framebuffer_fetch_depth_stencil : require
precision highp float;
layout(location = 0) inout highp vec4 framebufferColor;
void main() {
    // On hardware with sample buffers, EXT color fetch + ARM depth fetch
    // invokes the shader per covered sample. Otherwise these describe the
    // resolved framebuffer view. No attached texture is sampled.
    highp float depth = gl_LastFragDepthARM;
    highp float originalAlpha = framebufferColor.a;

    // XR occlusion mesh is at near depth 0; no geometry has depth 1.
    // A strict edge guard is intentional; do not accidentally occlude
    // passthrough around the headset lens boundary.
    if (depth > 0.000001 && depth < 0.999999 &&
        originalAlpha < 0.015) {
        framebufferColor.a = 1.0;
    }
    // Preserve all existing alpha, including partial coverage, wall
    // translucency, antialiased edges and previously rendered UI.
}
)GLSL";

struct Resources {
    GLuint program = 0, vao = 0;
    GLint uiSampler = -1, haveUI = -1;
    GLint probeDepth = -1, nearPlaneRestore = -1;
    GLint depthSnapshotSampler=-1;
    GLuint depthSnapshot=0;
    GLint snapshotWidth=0,snapshotHeight=0;
    unsigned copySucceeded=0,copyFailed=0;
    bool initFailed = false;
    unsigned applied = 0, failed = 0, rejected = 0;
};
thread_local Resources resources;
thread_local bool internalDraw = false;

// Test E keeps the old full-alpha test source available for comparison,
// but turns OFF all experimental AA draw injection. The additional hooks
// only inspect Unity's original invalidation and clear order.
constexpr bool kTestETraceOnly = true;
// TEST G: move Test D's simple alpha=1 draw to the END of the validated
// XR render pass, rather than before Unity invalidates COLOR0. Diagnostic
// only; a fully opaque viewport is expected if the alpha survives.
constexpr bool kTestGLateForceOpaque = false;
// Test H first usable AA-on opacity candidate. Test G's presentation-affecting
// late boundary is identical; use depth to promote only missing geometry alpha.
constexpr bool kEnableLateDepthAwareRepair = false;
struct MsaaSurface {
    GLint fbo = 0;
    GLint color = 0;
    unsigned candidateSerial = 0;
    GLint samples = 0;
};
thread_local std::array<MsaaSurface, 12> recentSurfaces{};
thread_local unsigned candidateSerial = 0;
thread_local unsigned invalidateTraceCount = 0;
thread_local unsigned clearTraceCount = 0;
thread_local unsigned surfaceReplace = 0;

const MsaaSurface* FindCandidate(GLint fbo, GLint color = -1) {
    for (const auto& e : recentSurfaces)
        if (e.fbo == fbo && e.candidateSerial &&
            (color < 0 || e.color == color)) return &e;
    return nullptr;
}

void TrackMsaaSurface(GLint fbo, GLint color, GLint samples) {
    ++candidateSerial;
    MsaaSurface* slot = nullptr;
    for (auto& e : recentSurfaces)
        if (e.fbo == fbo) { slot = &e; break; }
    if (!slot) slot = &recentSurfaces[(surfaceReplace++) % recentSurfaces.size()];
    *slot = {fbo, color, candidateSerial, samples};
    if (candidateSerial <= 6 || candidateSerial % 500 == 0) {
        MSAA_LOG("GT_OFF_TEST_E_CANDIDATE serial=%u fbo=%d color=%d samples=%d traceOnly=1 noExtraDraw=1",
                 candidateSerial, fbo, color, samples);
    }
}

bool TraceEligible() {
    // Original color-clear audit has no rendering purpose.
    return false;
}

void TraceColorClear(const char* kind, const GLfloat* clearRGBA) {
    if (!TraceEligible()) return;
    GLint fbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (!FindCandidate(fbo)) return;
    GLint colorType = GL_NONE, color = 0;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &colorType);
    if (colorType != GL_TEXTURE) return;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &color);
    const MsaaSurface* surface = FindCandidate(fbo, color);
    if (!surface) return;
    GLboolean mask[4] = {};
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    const unsigned n = ++clearTraceCount;
    if (n <= 18 || n % 500 == 0)
        MSAA_LOG("GT_OFF_TEST_E_CLEAR n=%u kind=%s candidate=%u fbo=%d color=%d samples=%d "
                 "rgba=%.3f,%.3f,%.3f,%.3f colorMask=%d%d%d%d "
                 "sameRecordedColor=1 frameBoundaryUnknown=1",
                 n, kind, surface->candidateSerial, fbo, color, surface->samples,
                 clearRGBA[0], clearRGBA[1], clearRGBA[2], clearRGBA[3],
                 mask[0], mask[1], mask[2], mask[3]);
}

GLuint Compile(GLenum type, const char* source) {
    GLuint shader = glCreateShader(type);
    if (!shader) return 0;
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) return shader;
    GLint len = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
    std::string msg(len > 0 ? static_cast<size_t>(len) : 1, '\0');
    if (len > 0) glGetShaderInfoLog(shader, len, nullptr, msg.data());
    MSAA_LOG("GT_OFF_MSAA_FETCH COMPILE_FAILED type=0x%x log=%s", type, msg.c_str());
    glDeleteShader(shader);
    return 0;
}

bool EnsureResources() {
    auto& r = resources;
    if (r.program && r.vao &&
        glIsProgram(r.program) == GL_TRUE &&
        glIsVertexArray(r.vao) == GL_TRUE) return true;
    if (r.initFailed) return false;

    GLuint vs = Compile(GL_VERTEX_SHADER, kVertex);
    GLuint fs = Compile(GL_FRAGMENT_SHADER,
        kUseLateDepthSnapshotCopy ? kLateSnapshotFragment :
        (kUseLateFixedDepthRangeRepair ? kLateFixedDepthFragment :
        (kUseLateDepthAwareRepair ? kLateDepthAwareFragment :
        (kTestDForceOpaqueAlpha ? kForceOpaqueFragment : kFragment))));
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        r.initFailed = true;
        return false;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glLinkProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        GLint len = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &len);
        std::string msg(len > 0 ? static_cast<size_t>(len) : 1, '\0');
        if (len > 0) glGetProgramInfoLog(program, len, nullptr, msg.data());
        MSAA_LOG("GT_OFF_MSAA_FETCH LINK_FAILED log=%s", msg.c_str());
        glDeleteProgram(program);
        r.initFailed = true;
        return false;
    }
    r.program = program;
    r.uiSampler = glGetUniformLocation(program, "uUI");
    r.haveUI = glGetUniformLocation(program, "uHaveUI");
    r.probeDepth = glGetUniformLocation(program, "uProbeDepth");
    r.nearPlaneRestore = glGetUniformLocation(program, "uNearPlaneRestore");
    r.depthSnapshotSampler=glGetUniformLocation(program,"uDepthSnapshot");
    GLint oldVAO = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &oldVAO);
    glGenVertexArrays(1, &r.vao);
    if (r.vao) glBindVertexArray(r.vao);
    glBindVertexArray(static_cast<GLuint>(oldVAO));
    // Test D intentionally declares no uUI/uHaveUI; GLES may optimize
    // these locations to -1. Only Test C requires both uniforms.
    if (!r.vao ||
        (kUseLateDepthSnapshotCopy && r.depthSnapshotSampler<0) ||
        (!kUseLateDepthSnapshotCopy && kUseLateFixedDepthRangeRepair &&
         (r.probeDepth < 0 || r.nearPlaneRestore < 0)) ||
        (!kUseLateDepthSnapshotCopy && !kUseLateFixedDepthRangeRepair &&
         !kUseLateDepthAwareRepair && !kTestDForceOpaqueAlpha &&
         (r.uiSampler < 0 || r.haveUI < 0))) {
        MSAA_LOG("GT_OFF_MSAA_FETCH INITIALIZE_FAILED program=%u vao=%u uniforms=%d/%d",
                 r.program, r.vao, r.uiSampler, r.haveUI);
        r.initFailed = true;
        return false;
    }
    MSAA_LOG("GT_OFF_MSAA_FETCH READY program=%u vao=%u twoViews=1 "
             "lateSnapshotCopy=%d lateFixedDepth=%d lateDepthAware=%d forceOpaque=%d coherentFetch=%d "
             "probeUniform=%d nearRestoreUniform=%d snapshotSampler=%d",
             r.program, r.vao,
             kUseLateDepthSnapshotCopy ? 1 : 0,
             (!kUseLateDepthSnapshotCopy && kUseLateFixedDepthRangeRepair) ? 1 : 0,
             (!kUseLateDepthSnapshotCopy && !kUseLateFixedDepthRangeRepair &&
              kUseLateDepthAwareRepair) ? 1 : 0,
             (!kUseLateDepthSnapshotCopy && !kUseLateFixedDepthRangeRepair &&
              !kUseLateDepthAwareRepair && kTestDForceOpaqueAlpha) ? 1 : 0,
             (kUseLateDepthSnapshotCopy || kUseLateFixedDepthRangeRepair ||
              kUseLateDepthAwareRepair || !kTestDForceOpaqueAlpha) ? 1 : 0,
             r.probeDepth, r.nearPlaneRestore, r.depthSnapshotSampler);
    return true;
}

struct SavedState {
    GLint program=0, vao=0, activeTexture=GL_TEXTURE0, viewport[4]={};
    GLint depthFunc=GL_LESS;
    GLboolean depthWrite=GL_TRUE;
    GLboolean polygonOffsetFill=GL_FALSE;
    GLboolean mask[4]={};
    GLboolean blend=GL_FALSE, depth=GL_FALSE, stencil=GL_FALSE;
    GLboolean scissor=GL_FALSE, cull=GL_FALSE, alphaToCoverage=GL_FALSE;
    GLboolean sampleMask=GL_FALSE, sampleCoverage=GL_FALSE;
    GLboolean rasterDiscard=GL_FALSE;
    void Save() {
        glGetIntegerv(GL_CURRENT_PROGRAM,&program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);
        glGetIntegerv(GL_ACTIVE_TEXTURE,&activeTexture);
        glGetIntegerv(GL_VIEWPORT,viewport);
        glGetBooleanv(GL_COLOR_WRITEMASK,mask);
        glGetIntegerv(GL_DEPTH_FUNC,&depthFunc);
        glGetBooleanv(GL_DEPTH_WRITEMASK,&depthWrite);
        polygonOffsetFill=glIsEnabled(GL_POLYGON_OFFSET_FILL);
        blend=glIsEnabled(GL_BLEND);
        depth=glIsEnabled(GL_DEPTH_TEST);
        stencil=glIsEnabled(GL_STENCIL_TEST);
        scissor=glIsEnabled(GL_SCISSOR_TEST);
        cull=glIsEnabled(GL_CULL_FACE);
        alphaToCoverage=glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
        sampleMask=glIsEnabled(GL_SAMPLE_MASK);
        sampleCoverage=glIsEnabled(GL_SAMPLE_COVERAGE);
        rasterDiscard=glIsEnabled(GL_RASTERIZER_DISCARD);
    }
    void Restore() const {
        glUseProgram(static_cast<GLuint>(program));
        glBindVertexArray(static_cast<GLuint>(vao));
        glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);
        glColorMask(mask[0],mask[1],mask[2],mask[3]);
        glDepthFunc(static_cast<GLenum>(depthFunc));
        glDepthMask(depthWrite);
        if(polygonOffsetFill)glEnable(GL_POLYGON_OFFSET_FILL);
        else glDisable(GL_POLYGON_OFFSET_FILL);
        if(blend)glEnable(GL_BLEND);else glDisable(GL_BLEND);
        if(depth)glEnable(GL_DEPTH_TEST);else glDisable(GL_DEPTH_TEST);
        if(stencil)glEnable(GL_STENCIL_TEST);else glDisable(GL_STENCIL_TEST);
        if(scissor)glEnable(GL_SCISSOR_TEST);else glDisable(GL_SCISSOR_TEST);
        if(cull)glEnable(GL_CULL_FACE);else glDisable(GL_CULL_FACE);
        if(alphaToCoverage)glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        if(sampleMask)glEnable(GL_SAMPLE_MASK);else glDisable(GL_SAMPLE_MASK);
        if(sampleCoverage)glEnable(GL_SAMPLE_COVERAGE);
        else glDisable(GL_SAMPLE_COVERAGE);
        if(rasterDiscard)glEnable(GL_RASTERIZER_DISCARD);
        else glDisable(GL_RASTERIZER_DISCARD);
        glActiveTexture(static_cast<GLenum>(activeTexture));
    }
};


bool CopyLateDepth(GLuint source,GLint width,GLint height) {
    auto& r=resources;
    if (source==0 || width<256 || height<256 ||
        static_cast<long long>(width)*height>12'000'000LL) return false;
    GLint active=GL_TEXTURE0,binding=0;
    glGetIntegerv(GL_ACTIVE_TEXTURE,&active);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY,&binding);
    if (!r.depthSnapshot || glIsTexture(r.depthSnapshot)!=GL_TRUE ||
        r.snapshotWidth!=width || r.snapshotHeight!=height) {
        if(r.depthSnapshot && glIsTexture(r.depthSnapshot)==GL_TRUE)
            glDeleteTextures(1,&r.depthSnapshot);
        r.depthSnapshot=0;r.snapshotWidth=r.snapshotHeight=0;
        glGenTextures(1,&r.depthSnapshot);
        if(!r.depthSnapshot)return false;
        glBindTexture(GL_TEXTURE_2D_ARRAY,r.depthSnapshot);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY,1,GL_DEPTH24_STENCIL8,
                       width,height,2);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_COMPARE_MODE,GL_NONE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY,
                        GL_DEPTH_STENCIL_TEXTURE_MODE,GL_DEPTH_COMPONENT);
        GLenum err=glGetError();
        glBindTexture(GL_TEXTURE_2D_ARRAY,static_cast<GLuint>(binding));
        glActiveTexture(static_cast<GLenum>(active));
        if(err!=GL_NO_ERROR) {
            if (++r.copyFailed<=8)
                MSAA_LOG("GT_OFF_TEST_K ALLOC_FAILED err=0x%x",err);
            glDeleteTextures(1,&r.depthSnapshot);r.depthSnapshot=0;
            return false;
        }
        r.snapshotWidth=width;r.snapshotHeight=height;
        MSAA_LOG("GT_OFF_TEST_K ALLOCATED tex=%u size=%dx%dx2",
                 r.depthSnapshot,width,height);
    }
    // No FBO binds, no reading from any currently bound sampler.
    // Identical copy API to GT's AA-OFF SnapshotDepth method.
    glCopyImageSubData(source,GL_TEXTURE_2D_ARRAY,0,0,0,0,
        r.depthSnapshot,GL_TEXTURE_2D_ARRAY,0,0,0,0,width,height,2);
    GLenum err=glGetError();
    if(err!=GL_NO_ERROR) {
        if(++r.copyFailed<=8 || r.copyFailed%256==0)
            MSAA_LOG("GT_OFF_TEST_K COPY_FAILED err=0x%x source=%u dest=%u",
                     err,source,r.depthSnapshot);
        return false;
    }
    if(++r.copySucceeded<=8 || r.copySucceeded%500==0)
        MSAA_LOG("GT_OFF_TEST_K COPY_OK serial=%u source=%u dest=%u",
                 r.copySucceeded,source,r.depthSnapshot);
    return true;
}

} // namespace

namespace GraphicsTweaks::Passthrough::BloomOffMsaaFetch {

bool IsInternalDraw() { return internalDraw; }

// Test G is deliberately independent of the old pre-invalidation path.
// It relies on Test F observing a full stereo XR pass, and DOES NOT bind
// another FBO or sample an attached color/depth texture.
void BeforeTrackedXRLeave(GLint expectedFbo, GLint expectedColor,
                          GLint expectedDepth, unsigned originalDrawCount) {
    if ((!kTestGLateForceOpaque && !kEnableLateDepthAwareRepair &&
         !kUseLateFixedDepthRangeRepair && !kUseLateDepthSnapshotCopy) ||
        !GraphicsTweaks::Passthrough::BloomOffDepthAudit::WantsMsaaDirectRepair() ||
        internalDraw || originalDrawCount < 16 ||
        (kTestGLateForceOpaque && !kTestDForceOpaqueAlpha) ||
        expectedFbo <= 0 ||
        expectedColor <= 0 || expectedDepth <= 0) return;

    GLint fbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (fbo != expectedFbo) return;
    GLint colorType=GL_NONE, depthType=GL_NONE;
    GLint color=0, depth=0, views=0, depthViews=0;
    GLint colorEncoding=0, alphaBits=0, depthBits=0, stencilBits=0;
    GLint viewport[4]={};
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &colorType);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &depthType);
    if (colorType != GL_TEXTURE || depthType != GL_TEXTURE) return;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &color);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &depth);
    if (color != expectedColor || depth != expectedDepth ||
        color == depth) return;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &views);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &depthViews);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING,
        &colorEncoding);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &alphaBits);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &depthBits);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE,
        &stencilBits);
    glGetIntegerv(GL_VIEWPORT, viewport);

    if (views != 2 || depthViews != 2 ||
        colorEncoding != GL_SRGB || alphaBits != 8 ||
        depthBits != 24 || stencilBits != 8 ||
        viewport[0] != 0 || viewport[1] != 0 ||
        viewport[2] < 256 || viewport[3] < 256 ||
        static_cast<long long>(viewport[2]) * viewport[3] > 12'000'000LL ||
        glIsTexture(static_cast<GLuint>(color)) != GL_TRUE ||
        glIsTexture(static_cast<GLuint>(depth)) != GL_TRUE) return;
    // Do not require GL_SAMPLES here. On OVR MSAA render-to-texture it
    // may be 0 once the multisample attachment has been resolved.
    if (!EnsureResources()) return;
    SavedState saved;
    saved.Save();
    if (kUseLateDepthSnapshotCopy &&
        !CopyLateDepth(static_cast<GLuint>(depth),
                       viewport[2],viewport[3])) {
        saved.Restore();
        return;
    }

    // Test J/L diagnostic GPU histograms and readbacks omitted.
    glUseProgram(resources.program);
    glBindVertexArray(resources.vao);
    GLint previousUnit=GL_TEXTURE0,previousArray=0,snapshotUnit=-1;
    if(kUseLateDepthSnapshotCopy) {
        GLint maxUnits=0;
        glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS,&maxUnits);
        if(maxUnits<1){saved.Restore();return;}
        snapshotUnit=maxUnits-1;
        glGetIntegerv(GL_ACTIVE_TEXTURE,&previousUnit);
        glActiveTexture(GL_TEXTURE0+snapshotUnit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY,&previousArray);
        glBindTexture(GL_TEXTURE_2D_ARRAY,resources.depthSnapshot);
        glUniform1i(resources.depthSnapshotSampler,snapshotUnit);
    }
    glDisable(GL_BLEND);
    if (kUseLateFixedDepthRangeRepair) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_GREATER);
        glDepthMask(GL_FALSE);
        glDisable(GL_POLYGON_OFFSET_FILL);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_SAMPLE_COVERAGE);
    glDisable(GL_SAMPLE_MASK);
    glDisable(GL_RASTERIZER_DISCARD);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);

    // Both Test I depth probes operate on Unity's *already-bound* XR FBO.
    // First: incoming depth 1.0 with GREATER passes where stored depth <1.
    // Second: incoming near 0.000001 with GREATER passes where stored depth
    // is <0.000001. Clear those lens-occlusion pixels to alpha 0.
    // In both draws depth/stencil/RGB writes remain disabled.
    internalDraw = true;
    if (kUseLateFixedDepthRangeRepair) {
        glUniform1f(resources.probeDepth, 1.0f);
        glUniform1i(resources.nearPlaneRestore, 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glUniform1f(resources.probeDepth, 0.000001f);
        glUniform1i(resources.nearPlaneRestore, 1);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    } else {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    internalDraw = false;
    if(kUseLateDepthSnapshotCopy) {
        glActiveTexture(GL_TEXTURE0+snapshotUnit);
        glBindTexture(GL_TEXTURE_2D_ARRAY,
                      static_cast<GLuint>(previousArray));
        glActiveTexture(static_cast<GLenum>(previousUnit));
    }
    saved.Restore();

    const unsigned serial = ++resources.applied;
    if (serial <= 8 || serial % 500 == 0) {
        if (kUseLateDepthSnapshotCopy)
            MSAA_LOG("GT_OFF_TEST_K_LATE_SNAPSHOT APPLIED serial=%u "
                     "fbo=%d color=%d depth=%d copiedTex=%u "
                     "viewport=%dx%d drawsBefore=%u alphaOnly=1 "
                     "ARMDepthFetch=0 noFboBind=1",
                     serial,fbo,color,depth,resources.depthSnapshot,
                     viewport[2],viewport[3],originalDrawCount);
        else if (kUseLateFixedDepthRangeRepair)
            MSAA_LOG("GT_OFF_TEST_I_LATE_FIXED_DEPTH APPLIED serial=%u "
                     "fbo=%d color=%d depth=%d viewport=%dx%d drawsBefore=%u "
                     "depthFunc=GREATER probes=1.0,0.000001 draws=2 "
                     "colorMask=ALPHA_ONLY depthWrites=0 nearClear=1 "
                     "sameFbo=1 originalUIBlendPreserved=1",
                     serial, fbo, color, depth, viewport[2], viewport[3],
                     originalDrawCount);
        else
            MSAA_LOG("GT_OFF_TEST_H_LATE_DEPTH APPLIED serial=%u "
                     "fbo=%d color=%d depth=%d viewport=%dx%d drawsBefore=%u "
                     "geometryDepth=1 nearOcclusionExcluded=1 "
                     "preserveExistingAlpha=1 threshold=0.015 "
                     "alphaOnly=1 sameFbo=1 beforeOriginalBind0=1",
                     serial, fbo, color, depth, viewport[2], viewport[3],
                     originalDrawCount);
    }
}

void ObserveInvalidate(GLenum target, GLsizei count, const GLenum* attachments) {
    if (!TraceEligible() || !attachments || count <= 0 ||
        (target != GL_FRAMEBUFFER && target != GL_DRAW_FRAMEBUFFER)) return;
    GLint fbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    const MsaaSurface* surface = FindCandidate(fbo);
    if (!surface) return;
    bool color0 = false, depth = false, stencil = false;
    for (GLsizei i=0;i<count;++i) {
        color0 |= attachments[i] == GL_COLOR_ATTACHMENT0;
        depth |= attachments[i] == GL_DEPTH_ATTACHMENT ||
                 attachments[i] == GL_DEPTH_STENCIL_ATTACHMENT;
        stencil |= attachments[i] == GL_STENCIL_ATTACHMENT ||
                   attachments[i] == GL_DEPTH_STENCIL_ATTACHMENT;
    }
    const unsigned n = ++invalidateTraceCount;
    if (n <= 16 || n % 500 == 0)
        MSAA_LOG("GT_OFF_TEST_E_INVALIDATE n=%u candidate=%u fbo=%d color=%d "
                 "count=%d color0=%d depth=%d stencil=%d "
                 "originalCallUnmodified=1 beforeOriginal=1",
                 n, surface->candidateSerial, fbo, surface->color, count,
                 color0?1:0, depth?1:0, stencil?1:0);
}

void ObserveClear(GLbitfield mask) {
    if (!(mask & GL_COLOR_BUFFER_BIT) || !TraceEligible()) return;
    GLfloat rgba[4] = {};
    glGetFloatv(GL_COLOR_CLEAR_VALUE, rgba);
    TraceColorClear("glClear", rgba);
}

void ObserveClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat* value) {
    if (buffer != GL_COLOR || drawbuffer != 0 || !value) return;
    TraceColorClear("glClearBufferfv", value);
}

void BeforeDepthInvalidate(GLenum target, bool includesDepth) {
    // TEST C (experimental, AA-on ONLY): enable the existing in-place
    // framebuffer-fetch alpha path after Test B stopped the UI flicker
    // by skipping mirrored UI draws. Unlike the old sidecar, this draw
    // never binds another FBO sharing the multiview depth attachment.
    // Rendering is still unverified and may be erased by later clears;
    // keep this single flag reversible and the PR unmerged.
    // AA-OFF and Bloom-ON remain excluded by WantsMsaaDirectRepair().
    constexpr bool kAllowUnverifiedMsaaInjection = true;
    if (!kAllowUnverifiedMsaaInjection) return;

    if (!includesDepth ||
        (target != GL_FRAMEBUFFER && target != GL_DRAW_FRAMEBUFFER) ||
        !GraphicsTweaks::Passthrough::BloomOffDepthAudit::WantsMsaaDirectRepair())
        return;

    GLint fbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    if (fbo <= 0) return;

    GLint colorType=0, depthType=0, color=0, depth=0;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &colorType);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &depthType);
    if (colorType != GL_TEXTURE || depthType != GL_TEXTURE) return;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &color);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &depth);
    if (color <= 0 || depth <= 0 || color == depth) return;

    GLint colorViews=0, depthViews=0, encoding=0, alphaBits=0;
    GLint depthBits=0, stencilBits=0, samples=0, sampleBuffers=0;
    GLint viewport[4]={};
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &colorViews);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT,
        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &depthViews);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &alphaBits);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &depthBits);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE, &stencilBits);
    glGetIntegerv(GL_SAMPLES,&samples);
    glGetIntegerv(GL_SAMPLE_BUFFERS,&sampleBuffers);
    glGetIntegerv(GL_VIEWPORT,viewport);

    const bool valid =
        colorViews==2 && depthViews==2 &&
        encoding==GL_SRGB && alphaBits==8 &&
        depthBits==24 && stencilBits==8 &&
        sampleBuffers==1 && samples>=2 &&
        viewport[0]==0 && viewport[1]==0 &&
        viewport[2]>=256 && viewport[3]>=256 &&
        static_cast<long long>(viewport[2])*viewport[3]<=12'000'000LL &&
        glIsTexture(static_cast<GLuint>(color))==GL_TRUE &&
        glIsTexture(static_cast<GLuint>(depth))==GL_TRUE;
    if (!valid) {
        auto& r=resources;
        if (++r.rejected<=8 || r.rejected%500==0)
            MSAA_LOG("GT_OFF_MSAA_FETCH SKIP serial=%u fbo=%d color=%d "
                     "depth=%d views=%d/%d encoding=0x%x alpha=%d "
                     "D/S=%d/%d samples=%d buffers=%d viewport=%dx%d",
                     r.rejected,fbo,color,depth,colorViews,depthViews,
                     encoding,alphaBits,depthBits,stencilBits,
                     samples,sampleBuffers,viewport[2],viewport[3]);
        return;
    }
    if (kTestETraceOnly) {
        // In Test E we never compile shaders, draw triangles, allocate
        // framebuffers, or write alpha. We only register the existing
        // stereo MSAA surface for the read-only GL lifecycle hooks.
        TrackMsaaSurface(fbo, color, samples);
        return;
    }
    if (!EnsureResources()) return;

    // No direct texture fetch from color/depth, so no attached-texture
    // feedback loop. A separate UI mask is optional and must not alias
    // either attached texture. It is available only for this exact scene.
    GLuint uiMask=0;
    bool haveUI = !kTestDForceOpaqueAlpha &&
        GraphicsTweaks::Passthrough::MainEffectAlpha::QueryBloomOffUICoverage(
            fbo,static_cast<GLuint>(color),viewport[2],viewport[3],uiMask);
    if (uiMask == static_cast<GLuint>(color) ||
        uiMask == static_cast<GLuint>(depth)) {
        haveUI=false;
        uiMask=0;
    }

    SavedState saved;
    saved.Save();
    GLint uiUnit=0,previousUITexture=0,previousUISampler=0;
    if (haveUI) {
        GLint maxUnits=0;
        glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS,&maxUnits);
        uiUnit=maxUnits-1;
        if (uiUnit<0) haveUI=false;
        else {
            glActiveTexture(GL_TEXTURE0+uiUnit);
            glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY,&previousUITexture);
            glGetIntegerv(GL_SAMPLER_BINDING,&previousUISampler);
            glBindTexture(GL_TEXTURE_2D_ARRAY,uiMask);
            glBindSampler(uiUnit,0);
        }
    }

    glUseProgram(resources.program);
    glBindVertexArray(resources.vao);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_RASTERIZER_DISCARD);
    glColorMask(GL_FALSE,GL_FALSE,GL_FALSE,GL_TRUE);
    if (!kTestDForceOpaqueAlpha) {
        glUniform1i(resources.uiSampler,haveUI?uiUnit:0);
        glUniform1i(resources.haveUI,haveUI?1:0);
    }

    // Rendering remains in Unity's original 2-view MSAA draw framebuffer.
    // Color and depth are read through coherent framebuffer fetch only.
    internalDraw=true;
    glDrawArrays(GL_TRIANGLES,0,3);
    internalDraw=false;

    if (haveUI) {
        glActiveTexture(GL_TEXTURE0+uiUnit);
        glBindTexture(GL_TEXTURE_2D_ARRAY,
                      static_cast<GLuint>(previousUITexture));
        glBindSampler(uiUnit,static_cast<GLuint>(previousUISampler));
    }
    saved.Restore();
    GraphicsTweaks::Passthrough::MainEffectAlpha::FinishBloomOffUIFrame();

    const unsigned n=++resources.applied;
    if(n<=8 || n%500==0)
        MSAA_LOG("GT_OFF_MSAA_FETCH APPLIED serial=%u fbo=%d color=%d "
                 "depth=%d samples=%d eyes=2 ui=%d "
                 "alphaOnly=1 testDForceOpaque=%d nearDepthExcluded=%d noCopies=1",
                 n,fbo,color,depth,samples,haveUI?1:0,
                 kTestDForceOpaqueAlpha ? 1 : 0,
                 kTestDForceOpaqueAlpha ? 0 : 1);
}

} // namespace GraphicsTweaks::Passthrough::BloomOffMsaaFetch
