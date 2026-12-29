// Experimental fusion of final XR CoreBlit and Bloom-OFF alpha repair.
// Uses a SINGLE OVR multiview draw instead of Unity's blit + two layer draws.
// Opt-in only: preserve old CoreBlit/alpha overlay on any failed guard.
#include "Passthrough/BloomOffFusedBlit.hpp"
#include "Passthrough/BloomOffAlphaExperiment.hpp"
#include "Passthrough/BloomOffHDWallBridge.hpp"
#include "Passthrough/BloomOffUICoverageBridge.hpp"
#include <GLES3/gl32.h>
#include <android/log.h>
#include <array>

namespace {
constexpr const char* kVert = R"GLSL(#version 320 es
#extension GL_OVR_multiview2 : require
layout(num_views = 2) in;
void main() {
    vec2 p = gl_VertexID == 0 ? vec2(-1.0, -1.0) :
             gl_VertexID == 1 ? vec2( 3.0, -1.0) : vec2(-1.0, 3.0);
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

constexpr const char* kFrag = R"GLSL(#version 320 es
#extension GL_OVR_multiview2 : require
precision highp float;
precision highp sampler2DArray;
uniform sampler2DArray uScene;
uniform sampler2DArray uDepth;
uniform sampler2DArray uHDWallDepth;
uniform sampler2DArray uUI;
uniform int uHaveHDWall;
uniform int uHaveUI;
layout(location=0) out vec4 outColor;
void main() {
    ivec3 p = ivec3(ivec2(gl_FragCoord.xy), int(gl_ViewID_OVR));
    vec4 scene = texelFetch(uScene, p, 0);
    float depth = texelFetch(uDepth, p, 0).r;
    float promote = 0.0;
    bool hdCore = false;
    if (depth > 0.000001) { // Ignore invisible XR near-plane occlusion mesh
        if (depth < 0.999999 && scene.a < 0.015)
            promote = 1.0;
        if (uHaveHDWall != 0) {
            float wallDepth = texelFetch(uHDWallDepth, p, 0).r;
            hdCore = wallDepth < 0.999999 && depth >= wallDepth - 0.00001;
            if (hdCore && promote > 0.0) promote = 0.50;
        }
        if (uHaveUI != 0 && !hdCore) {
            float ui = clamp(texelFetch(uUI, p, 0).a, 0.0, 1.0);
            promote = 1.0 - (1.0 - promote) * (1.0 - ui);
        }
    }
    outColor = vec4(scene.rgb, max(scene.a, promote));
}
)GLSL";

struct Resources {
    GLuint program = 0;
    GLint scene = -1, depth = -1, wall = -1, ui = -1;
    GLint haveWall = -1, haveUI = -1;
    bool failed = false;
};
thread_local Resources resources;
GLuint Compile(GLenum type, const char* source) {
    GLuint shader = glCreateShader(type);
    if (!shader) return 0;
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) return shader;
    GLchar log[768] = {};
    glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
    __android_log_print(ANDROID_LOG_WARN, "GraphicsTweaks",
                        "GT fused XR GLSL compile failed: %s", log);
    glDeleteShader(shader);
    return 0;
}
bool EnsureProgram() {
    if (resources.program && glIsProgram(resources.program) == GL_TRUE)
        return true;
    if (resources.failed) return false;
    GLuint v = Compile(GL_VERTEX_SHADER, kVert);
    GLuint f = Compile(GL_FRAGMENT_SHADER, kFrag);
    if (!v || !f) {
        if (v) glDeleteShader(v);
        if (f) glDeleteShader(f);
        resources.failed = true;
        return false;
    }
    GLuint p = glCreateProgram();
    if (!p) {
        glDeleteShader(v);
        glDeleteShader(f);
        resources.failed = true;
        return false;
    }
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = GL_FALSE;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLchar log[768] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        __android_log_print(ANDROID_LOG_WARN, "GraphicsTweaks",
                            "GT fused XR GLSL link failed: %s", log);
        glDeleteProgram(p);
        resources.failed = true;
        return false;
    }
    resources.program = p;
    resources.scene = glGetUniformLocation(p, "uScene");
    resources.depth = glGetUniformLocation(p, "uDepth");
    resources.wall = glGetUniformLocation(p, "uHDWallDepth");
    resources.ui = glGetUniformLocation(p, "uUI");
    resources.haveWall = glGetUniformLocation(p, "uHaveHDWall");
    resources.haveUI = glGetUniformLocation(p, "uHaveUI");
    if (resources.scene < 0 || resources.depth < 0 ||
        resources.wall < 0 || resources.ui < 0 ||
        resources.haveWall < 0 || resources.haveUI < 0) {
        resources.failed = true;
        return false;
    }
    return true;
}
struct BoundUnit {
    GLint index = 0, texture = 0, sampler = 0;
};
} // namespace

namespace GraphicsTweaks::Passthrough::BloomOffFusedBlit {
bool TryDraw(GLint sceneFbo, GLuint sceneColor, GLuint copiedDepth,
             GLuint outputColor, GLint width, GLint height,
             void (*originalDraw)(GLenum, GLint, GLsizei)) {
    if (!originalDraw || sceneFbo <= 0 || !sceneColor || !copiedDepth ||
        !outputColor || sceneColor == copiedDepth ||
        sceneColor == outputColor || copiedDepth == outputColor ||
        width < 256 || height < 256 ||
        static_cast<long long>(width) * height > 12000000LL)
        return false;

    GLint viewport[4] = {};
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (viewport[0] || viewport[1] || viewport[2] != width ||
        viewport[3] != height) return false;
    GLint fbo = 0, oldProgram = 0, activeTex = 0, source = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &oldProgram);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTex);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &source);
    if (fbo <= 0 || oldProgram <= 0 ||
        source != static_cast<GLint>(sceneColor) ||
        glIsTexture(copiedDepth) != GL_TRUE) return false;

    GLint boundOutput = 0;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
        &boundOutput);
    if (boundOutput != static_cast<GLint>(outputColor)) return false;

    GLboolean mask[4] = {};
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    if (!mask[0] || !mask[1] || !mask[2] || !mask[3] ||
        glIsEnabled(GL_BLEND) || glIsEnabled(GL_STENCIL_TEST) ||
        glIsEnabled(GL_SCISSOR_TEST))
        return false;

    // Preserve Unity's fullscreen GL_ALWAYS state without changing GL.
    // Only allow active depth testing when it can't reject fragments
    // and the blit cannot write into the existing depth buffer.
    if (glIsEnabled(GL_DEPTH_TEST)) {
        GLint depthFunc = 0;
        GLboolean depthWriteMask = GL_TRUE;
        glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
        if (depthFunc != GL_ALWAYS) return false;
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWriteMask);
        if (depthWriteMask != GL_FALSE) return false;
    }
    GLint sw = 0, sh = 0, layers = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_WIDTH, &sw);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_HEIGHT, &sh);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_DEPTH, &layers);
    if (sw != width || sh != height || layers < 2) return false;

    GLuint wallDepth = 0, uiTexture = 0;
    bool useWall = false;
    if (GraphicsTweaks::Passthrough::BloomOffAlphaExperiment::WantsHDWallSidecar()) {
        const auto status = GraphicsTweaks::Passthrough::MainEffectAlpha::QueryBloomOffHDWallDepth(
            sceneFbo, sceneColor, width, height, wallDepth);
        if (status == GraphicsTweaks::Passthrough::MainEffectAlpha::HDWallSidecarState::CaptureFailed)
            return false;
        useWall = status == GraphicsTweaks::Passthrough::MainEffectAlpha::HDWallSidecarState::Ready;
    }
    bool useUI = GraphicsTweaks::Passthrough::MainEffectAlpha::QueryBloomOffUICoverage(
        sceneFbo, sceneColor, width, height, uiTexture);
    if (useUI && (uiTexture == outputColor || uiTexture == sceneColor ||
                  uiTexture == copiedDepth)) useUI = false;
    if (useWall && (!wallDepth || wallDepth == outputColor ||
                    wallDepth == sceneColor || wallDepth == copiedDepth))
        return false;
    if (!EnsureProgram()) return false;

    GLint maxUnits = 0, fragUnits = 0;
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &maxUnits);
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &fragUnits);
    if (fragUnits < maxUnits) maxUnits = fragUnits;
    const GLint originalUnit = activeTex - GL_TEXTURE0;
    const int required = 1 + (useWall ? 1 : 0) + (useUI ? 1 : 0);
    std::array<GLint, 3> units = {-1, -1, -1};
    for (int u = maxUnits - 1, i = 0; u >= 0 && i < required; --u)
        if (u != originalUnit) units[i++] = u;
    if (units[required - 1] < 0) return false;

    std::array<BoundUnit, 3> saved{};
    int count = 0;
    auto bind = [&](GLuint texture) -> GLint {
        const GLint slot = count;
        saved[slot].index = units[slot];
        glActiveTexture(GL_TEXTURE0 + units[slot]);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &saved[slot].texture);
        glGetIntegerv(GL_SAMPLER_BINDING, &saved[slot].sampler);
        glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
        glBindSampler(units[slot], 0);
        ++count;
        return units[slot];
    };
    const GLint depthUnit = bind(copiedDepth);
    const GLint wallUnit = useWall ? bind(wallDepth) : depthUnit;
    const GLint uiUnit = useUI ? bind(uiTexture) : depthUnit;
    glActiveTexture(activeTex);
    glUseProgram(resources.program);
    glUniform1i(resources.scene, originalUnit);
    glUniform1i(resources.depth, depthUnit);
    glUniform1i(resources.wall, wallUnit);
    glUniform1i(resources.ui, uiUnit);
    glUniform1i(resources.haveWall, useWall ? 1 : 0);
    glUniform1i(resources.haveUI, useUI ? 1 : 0);
    originalDraw(GL_TRIANGLES, 0, 3); // OVR_multiview2 writes both eyes
    glUseProgram(static_cast<GLuint>(oldProgram));
    for (int i = count - 1; i >= 0; --i) {
        glActiveTexture(GL_TEXTURE0 + saved[i].index);
        glBindTexture(GL_TEXTURE_2D_ARRAY,
                      static_cast<GLuint>(saved[i].texture));
        glBindSampler(saved[i].index,
                      static_cast<GLuint>(saved[i].sampler));
    }
    glActiveTexture(activeTex);
    return true;
}
} // namespace GraphicsTweaks::Passthrough::BloomOffFusedBlit
