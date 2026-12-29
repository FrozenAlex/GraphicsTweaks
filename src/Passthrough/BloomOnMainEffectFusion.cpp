#include "Passthrough/BloomOnMainEffectFusion.hpp"

#include <EGL/egl.h>
#include <android/log.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#ifndef GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR 0x9630
#endif

namespace GraphicsTweaks::Passthrough::BloomOnMainEffectFusion {
namespace {

// This experiment is deliberately SOURCE-ONLY. Never invalidate Unity's
// cached vendor program binaries to force recompilation. Unpatched/cached
// programs keep the already proven MainEffect + stereo alpha overlay.
std::atomic<bool> sourceHooksAvailable{false};
std::atomic<bool> oneShotMainSourceArmed{false};
std::atomic<bool> oneShotMainSourcePatched{false};
std::atomic<unsigned> oneShotSourceCandidates{0};

struct ShaderKey {
    EGLContext context = EGL_NO_CONTEXT;
    GLuint shader = 0;
    bool operator==(const ShaderKey& rhs) const noexcept {
        return context == rhs.context && shader == rhs.shader;
    }
};
struct KeyHash {
    size_t operator()(ShaderKey k) const noexcept {
        auto h = reinterpret_cast<std::uintptr_t>(k.context);
        return static_cast<size_t>((h >> 4) ^ (h >> 17) ^
                                   (static_cast<std::uintptr_t>(k.shader) << 1));
    }
};
std::mutex sourceMutex;
std::unordered_map<ShaderKey, std::string, KeyHash> originalSources;
ShaderKey CurrentKey(GLuint shader) {
    return {eglGetCurrentContext(), shader};
}

constexpr std::string_view kMain = "void main()";
constexpr std::string_view kOriginalMarker = "u_GT_BloomFuseEnabled";
// Every pixel's MAIN-EFFECT RGB is still computed by the original Unity
// fragment main(). Only the destination alpha assignment is changed.
// Scene alpha/depth/UI/HD-wall equations match the working Bloom-ON overlay.
constexpr const char* kFusionAppend = R"GLSL(

uniform highp sampler2DArray u_GT_BloomFuseScene;
uniform highp sampler2DArray u_GT_BloomFuseDepth;
uniform highp sampler2DArray u_GT_BloomFuseUI;
uniform highp sampler2DArray u_GT_BloomFuseWallDepth;
uniform highp int u_GT_BloomFuseEnabled;
uniform highp int u_GT_BloomFuseHaveUI;
uniform highp int u_GT_BloomFuseHaveWall;
uniform highp int u_GT_BloomFuseSuppressSolid;

void main() {
    GT_BloomOriginalMain();
    if (u_GT_BloomFuseEnabled == 0) return;

    highp ivec3 pixel = ivec3(ivec2(gl_FragCoord.xy), int(gl_ViewID_OVR));
    highp vec4 scene = texelFetch(u_GT_BloomFuseScene, pixel, 0);
    highp float depth = texelFetch(u_GT_BloomFuseDepth, pixel, 0).r;
    highp float solid = u_GT_BloomFuseSuppressSolid == 0 &&
                        depth < 0.999999 ? 1.0 : 0.0;
    highp float alpha = max(solid, scene.a);
    bool visibleHDWallCore = false;
    if (u_GT_BloomFuseHaveWall != 0) {
        highp float wallDepth =
            texelFetch(u_GT_BloomFuseWallDepth, pixel, 0).r;
        if (wallDepth < 0.999999 && depth >= wallDepth - 0.00001) {
            alpha = 0.50;
            visibleHDWallCore = true;
        }
    }
    if (u_GT_BloomFuseHaveUI != 0 && !visibleHDWallCore) {
        highp float ui = clamp(texelFetch(u_GT_BloomFuseUI, pixel, 0).a, 0.0, 1.0);
        alpha = 1.0 - (1.0 - alpha) * (1.0 - ui);
    }
    SV_Target0.w = alpha;
}
)GLSL";

bool IsSampler(GLenum type) {
    switch (type) {
        case GL_SAMPLER_2D:
        case GL_SAMPLER_3D:
        case GL_SAMPLER_CUBE:
        case GL_SAMPLER_2D_SHADOW:
        case GL_SAMPLER_CUBE_SHADOW:
        case GL_SAMPLER_2D_ARRAY:
        case GL_SAMPLER_2D_ARRAY_SHADOW:
        case GL_INT_SAMPLER_2D:
        case GL_INT_SAMPLER_3D:
        case GL_INT_SAMPLER_CUBE:
        case GL_INT_SAMPLER_2D_ARRAY:
        case GL_UNSIGNED_INT_SAMPLER_2D:
        case GL_UNSIGNED_INT_SAMPLER_3D:
        case GL_UNSIGNED_INT_SAMPLER_CUBE:
        case GL_UNSIGNED_INT_SAMPLER_2D_ARRAY:
        case GL_SAMPLER_2D_MULTISAMPLE:
        case GL_SAMPLER_2D_MULTISAMPLE_ARRAY:
            return true;
        default:
            return false;
    }
}

struct ProgramInfo {
    bool examined = false;
    bool usable = false;
    GLint enable = -1, scene = -1, depth = -1, ui = -1, wall = -1;
    GLint haveUI = -1, haveWall = -1, suppress = -1;
    std::uint64_t originalUnits = 0;
    std::array<GLint, 32> originalSamplerLocations{};
    std::array<GLint, 32> originalSamplerUnits{};
    unsigned samplerCount = 0;
    bool blitArrayUniform = false;
    GLenum blitUniformType = 0;
};

thread_local EGLContext lastContext = EGL_NO_CONTEXT;
thread_local std::unordered_map<GLuint, ProgramInfo> programs;
thread_local bool reportedNoPatchedProgram = false;
thread_local bool reportedFusedDraw = false;
thread_local unsigned fusedDrawCount = 0;

ProgramInfo& InspectProgram(GLuint program) {
    const EGLContext ctx = eglGetCurrentContext();
    if (ctx != lastContext) {
        lastContext = ctx;
        programs.clear();
        reportedNoPatchedProgram = false;
        reportedFusedDraw = false;
        fusedDrawCount = 0;
    }
    auto& u = programs[program];
    if (u.examined) return u;
    u.examined = true;
    u.enable = glGetUniformLocation(program, "u_GT_BloomFuseEnabled");
    if (u.enable < 0) {
        if (!reportedNoPatchedProgram) {
            reportedNoPatchedProgram = true;
            __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
                "GT_BLOOM_MAIN_FUSE unavailable: MainEffect shader is cached/unpatched; "
                "preserving original post-draw alpha repair");
        }
        return u;
    }

    u.scene = glGetUniformLocation(program, "u_GT_BloomFuseScene");
    u.depth = glGetUniformLocation(program, "u_GT_BloomFuseDepth");
    u.ui = glGetUniformLocation(program, "u_GT_BloomFuseUI");
    u.wall = glGetUniformLocation(program, "u_GT_BloomFuseWallDepth");
    u.haveUI = glGetUniformLocation(program, "u_GT_BloomFuseHaveUI");
    u.haveWall = glGetUniformLocation(program, "u_GT_BloomFuseHaveWall");
    u.suppress = glGetUniformLocation(program, "u_GT_BloomFuseSuppressSolid");
    if (u.scene < 0 || u.depth < 0 || u.ui < 0 || u.wall < 0 ||
        u.haveUI < 0 || u.haveWall < 0 || u.suppress < 0) return u;

    // Never steal texture slots already used by ANY ORIGINAL MainEffect
    // sampler, including bloom/tonemap LUTs. Reject sampler arrays because
    // their individual texture assignments would need separate inspection.
    GLint active = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &active);
    if (active < 0 || active > 512) return u;
    for (GLint i = 0; i < active; ++i) {
        std::array<GLchar, 256> name{};
        GLsizei length = 0;
        GLint count = 0;
        GLenum type = 0;
        glGetActiveUniform(program, static_cast<GLuint>(i),
            static_cast<GLsizei>(name.size()), &length, &count,
            &type, name.data());
        if (!IsSampler(type) || length <= 0) continue;
        // Never guess an original texture assignment when a sampler name
        // is truncated by glGetActiveUniform.
        if (length >= 255) return u;
        const std::string_view key(name.data(), static_cast<size_t>(length));
        // The source patch can now tolerate different GLSL declaration
        // syntax, but a fused draw MUST still use the same stereo-array
        // source as the unmodified MainEffect. Verify the linked program
        // with authoritative GLES uniform reflection before drawing.
        if (key == "_BlitTexture") {
            u.blitUniformType = type;
            u.blitArrayUniform = type == GL_SAMPLER_2D_ARRAY;
        }
        if (key.starts_with("u_GT_BloomFuse")) continue;
        if (count != 1) return u;
        const GLint loc = glGetUniformLocation(program, name.data());
        if (loc < 0) continue;
        GLint unit = -1;
        glGetUniformiv(program, loc, &unit);
        if (unit < 0 || unit >= 64 ||
            u.samplerCount >= u.originalSamplerLocations.size()) return u;
        u.originalUnits |= (std::uint64_t{1} << unit);
        u.originalSamplerLocations[u.samplerCount] = loc;
        u.originalSamplerUnits[u.samplerCount] = unit;
        ++u.samplerCount;
    }
    if (!u.blitArrayUniform) {
        __android_log_print(ANDROID_LOG_WARN, "GraphicsTweaks",
            "GT_BLOOM_MAIN_FUSE PROGRAM_REJECT program=%u "
            "blitSamplerType=0x%x expectedArrayType=0x%x "
            "fallback=original-overlay",
            program, u.blitUniformType, GL_SAMPLER_2D_ARRAY);
        return u;
    }
    u.usable = true;
    __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
        "GT_BLOOM_MAIN_FUSE program eligible=%u originalSamplerMask=0x%llx "
        "blitSamplerType=0x%x",
        program, static_cast<unsigned long long>(u.originalUnits),
        u.blitUniformType);
    return u;
}

struct BoundUnit {
    GLint slot = -1;
    GLint texture = 0;
    GLint sampler = 0;
};
} // namespace

void SetSourceHooksAvailable(bool installed) noexcept {
    sourceHooksAvailable.store(installed, std::memory_order_release);
    __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
        "GT_BLOOM_MAIN_FUSE shader hooks=%d (cached binaries remain untouched)",
        installed ? 1 : 0);
}

bool SourceHooksReady() noexcept {
    return sourceHooksAvailable.load(std::memory_order_acquire);
}

void ArmOneShotSourceFusion() noexcept {
    oneShotMainSourcePatched.store(false, std::memory_order_release);
    oneShotSourceCandidates.store(0, std::memory_order_release);
    oneShotMainSourceArmed.store(true, std::memory_order_release);
    __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
        "GT_BLOOM_MAIN_MISS source-fusion armed after exact cache payload match");
}

bool TryPatchSource(GLuint shader, GLsizei count, const GLchar* const* strings,
                    const GLint* lengths, std::string& output) {
    if (!sourceHooksAvailable.load(std::memory_order_acquire) ||
        !oneShotMainSourceArmed.load(std::memory_order_acquire) ||
        oneShotMainSourcePatched.load(std::memory_order_acquire) ||
        !strings || count <= 0 || count > 128 ||
        eglGetCurrentContext() == EGL_NO_CONTEXT) return false;
    GLint type = 0;
    glGetShaderiv(shader, GL_SHADER_TYPE, &type);
    if (type != GL_FRAGMENT_SHADER) return false;

    std::string original;
    for (GLsizei i = 0; i < count; ++i) {
        if (!strings[i]) return false;
        const size_t n = lengths && lengths[i] >= 0
            ? static_cast<size_t>(lengths[i]) : std::strlen(strings[i]);
        if (n > 1024 * 1024 - original.size()) return false;
        original.append(strings[i], n);
    }
    // Restrict source modifications to the single precisely fingerprinted
    // cache miss. Log a compact source signature to distinguish Unity's
    // fallback shader variant without dumping proprietary shader contents.
    const unsigned n = oneShotSourceCandidates.fetch_add(
        1, std::memory_order_relaxed) + 1;
    const bool bloomTexture =
        original.find("_MainEffectBloomTexture") != std::string::npos;
    const bool intensity =
        original.find("_BloomIntensity") != std::string::npos;
    const bool boost =
        original.find("_BaseColorBoostThreshold") != std::string::npos;
    const bool blit = original.find("_BlitTexture") != std::string::npos;
    const bool outputName = original.find("SV_Target0") != std::string::npos;
    const bool stereo = original.find("sampler2DArray") != std::string::npos;
    const bool alreadyPatched =
        original.find(kOriginalMarker) != std::string::npos;
    if (n <= 12 || n % 128 == 0)
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_BLOOM_MAIN_MISS GLSL_CANDIDATE n=%u shader=%u bytes=%zu "
            "bloomTex=%d intensity=%d boost=%d blit=%d target=%d array=%d "
            "alreadyPatched=%d", n, shader, original.size(),
            bloomTexture ? 1 : 0, intensity ? 1 : 0, boost ? 1 : 0,
            blit ? 1 : 0, outputName ? 1 : 0, stereo ? 1 : 0,
            alreadyPatched ? 1 : 0);
    if (!bloomTexture || !intensity || !boost || !blit ||
        !outputName || !stereo || alreadyPatched) return false;

    // Unity's generated GLSL may declare texture objects through a
    // precision-qualified alias or a macro, making rfind("uniform") before
    // the first _BlitTexture occurrence unreliable. The shader already
    // passed a complete MainEffect fingerprint. Defer the array-sampler
    // guarantee to GLES program reflection after linking, which also
    // accounts for macros and compiler preprocessing.
    const bool sourceHasArraySampler =
        original.find("sampler2DArray") != std::string::npos;

    const size_t main = original.find(kMain);
    const bool exactlyOneMain =
        main != std::string::npos &&
        original.find(kMain, main + kMain.size()) == std::string::npos;
    const bool previouslyRenamed =
        original.find("GT_BloomOriginalMain") != std::string::npos;
    const size_t version = original.find("#version");
    const bool versionAtHeader = version != std::string::npos && version <= 16;
    const bool supportedVersion =
        original.find("#version 310 es") != std::string::npos ||
        original.find("#version 320 es") != std::string::npos;
    const bool hasReturn = original.find("return;") != std::string::npos;
    if (!sourceHasArraySampler || !exactlyOneMain || previouslyRenamed ||
        !versionAtHeader || !supportedVersion) {
        // The previous build silently rejected a complete MainEffect
        // signature. Print the precise source-shape guards without logging
        // or redistributing Unity's GLSL source.
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_BLOOM_MAIN_MISS PATCH_GUARD_REJECT shader=%u "
            "sourceHasArraySampler=%d mainExact=%d mainFound=%d "
            "alreadyRenamed=%d versionAtHeader=%d version310or320=%d "
            "hasReturn=%d mainOffset=%lld versionOffset=%lld",
            shader, sourceHasArraySampler ? 1 : 0, exactlyOneMain ? 1 : 0,
            main != std::string::npos ? 1 : 0,
            previouslyRenamed ? 1 : 0, versionAtHeader ? 1 : 0,
            supportedVersion ? 1 : 0, hasReturn ? 1 : 0,
            main == std::string::npos ? -1 : static_cast<long long>(main),
            version == std::string::npos ? -1 : static_cast<long long>(version));
        return false;
    }
    // A 'return;' anywhere in the original GLSL is NOT grounds for
    // rejection: main() is renamed into an ordinary void helper, where
    // early returns correctly resume the wrapper's alpha calculation.
    // Retain every actual program/sampler/version safety check above.

    output = original;
    output.replace(main, kMain.size(), "void GT_BloomOriginalMain()");
    // gl_ViewID_OVR is a fragment-stage built-in only when multiview2 is
    // enabled. Never alter the original source's #version directive.
    if (output.find("GL_OVR_multiview2") == std::string::npos) {
        const size_t eol = output.find('\n', version);
        if (eol == std::string::npos) return false;
        output.insert(eol + 1, "#extension GL_OVR_multiview2 : require\n");
    }
    output.append(kFusionAppend);

    // No other shader in this launch is eligible, even if it has a similar
    // signature. Subsequent original source variants remain completely
    // untouched; successful compilation/linking still has its own fallback.
    bool expected = false;
    if (!oneShotMainSourcePatched.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel)) return false;
    oneShotMainSourceArmed.store(false, std::memory_order_release);
    {
        std::lock_guard lock(sourceMutex);
        originalSources[CurrentKey(shader)] = std::move(original);
    }
    __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
        "GT_BLOOM_MAIN_FUSE source patched shader=%u bytes=%zu (RGB untouched)",
        shader, output.size());
    return true;
}

void AfterCompile(GLuint shader, ShaderSourceFn source, CompileShaderFn compile) {
    const auto key = CurrentKey(shader);
    std::string original;
    {
        std::lock_guard lock(sourceMutex);
        const auto it = originalSources.find(key);
        if (it == originalSources.end()) return;
        original = it->second;
    }
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled == GL_TRUE) {
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_BLOOM_MAIN_FUSE shader compile OK shader=%u", shader);
        return; // Keep original until program link is verified.
    }

    const GLchar* p = original.c_str();
    const GLint bytes = static_cast<GLint>(original.size());
    source(shader, 1, &p, &bytes);
    compile(shader);
    {
        std::lock_guard lock(sourceMutex);
        originalSources.erase(key);
    }
    __android_log_print(ANDROID_LOG_WARN, "GraphicsTweaks",
        "GT_BLOOM_MAIN_FUSE shader compile FAILED; restored original shader=%u",
        shader);
}

void AfterLink(GLuint program, ShaderSourceFn source,
               CompileShaderFn compile, LinkProgramFn link) {
    GLuint shaders[16] = {};
    GLsizei count = 0;
    glGetAttachedShaders(program, 16, &count, shaders);
    if (count <= 0) return;
    std::array<std::string, 16> originals{};
    bool patched = false;
    for (GLsizei i = 0; i < count; ++i) {
        std::lock_guard lock(sourceMutex);
        const auto it = originalSources.find(CurrentKey(shaders[i]));
        if (it != originalSources.end()) {
            originals[i] = it->second;
            originalSources.erase(it);
            patched = true;
        }
    }
    if (!patched) return;

    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked == GL_TRUE) {
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_BLOOM_MAIN_FUSE shader program linked=%u", program);
        return;
    }
    // Restore *every* patched fragment and retry the game's original link
    // before Unity observes the result. No binary invalidation or fallback
    // path sabotage.
    for (GLsizei i = 0; i < count; ++i) {
        if (originals[i].empty()) continue;
        const GLchar* p = originals[i].c_str();
        const GLint n = static_cast<GLint>(originals[i].size());
        source(shaders[i], 1, &p, &n);
        compile(shaders[i]);
    }
    link(program);
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    __android_log_print(ANDROID_LOG_WARN, "GraphicsTweaks",
        "GT_BLOOM_MAIN_FUSE link failed; original program relink=%s",
        linked == GL_TRUE ? "OK" : "FAILED");
}

bool HasPatchedProgram(GLuint program) noexcept {
    return program != 0 &&
        sourceHooksAvailable.load(std::memory_order_acquire) &&
        InspectProgram(program).usable;
}

bool TryDraw(const Frame& f, OriginalDraw originalDraw) noexcept {
    if (!originalDraw || !f.mainProgram || !f.colorOutput || !f.sceneDepth ||
        f.width < 256 || f.height < 256 ||
        static_cast<long long>(f.width) * f.height > 12'000'000LL ||
        f.sceneDepth == f.colorOutput ||
        (f.haveUI && (!f.uiMask || f.uiMask == f.colorOutput)) ||
        (f.haveWall && (!f.wallDepth || f.wallDepth == f.colorOutput)))
        return false;

    auto& u = InspectProgram(f.mainProgram);
    if (!u.usable) return false;
    // Unity may reassign original MainEffect samplers between materials or
    // render-scale changes. Never borrow a unit if its meaning moved.
    for (unsigned i = 0; i < u.samplerCount; ++i) {
        GLint current = -1;
        glGetUniformiv(f.mainProgram, u.originalSamplerLocations[i], &current);
        if (current != u.originalSamplerUnits[i]) return false;
    }

    GLint program = 0, fbo = 0, viewport[4] = {};
    GLint activeTexture = GL_TEXTURE0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
    if (program != static_cast<GLint>(f.mainProgram) || fbo <= 0 ||
        viewport[0] != 0 || viewport[1] != 0 ||
        viewport[2] != f.width || viewport[3] != f.height ||
        glIsEnabled(GL_BLEND) || glIsEnabled(GL_STENCIL_TEST) ||
        glIsEnabled(GL_SCISSOR_TEST) || glIsEnabled(GL_RASTERIZER_DISCARD))
        return false;

    if (glIsEnabled(GL_DEPTH_TEST)) {
        GLint depthFunc = GL_NEVER;
        GLboolean depthWrite = GL_TRUE;
        glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrite);
        if (depthFunc != GL_ALWAYS || depthWrite != GL_FALSE) return false;
    }
    GLboolean mask[4] = {};
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    if (!mask[0] || !mask[1] || !mask[2] || !mask[3]) return false;

    GLint colorType = GL_NONE, colorName = 0, colorLevel = 0, views = 0;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &colorType);
    if (colorType != GL_TEXTURE) return false;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &colorName);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &colorLevel);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
        GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_NUM_VIEWS_OVR, &views);
    if (colorName != static_cast<GLint>(f.colorOutput) ||
        colorLevel != 0 || views != 2) return false;

    GLint sourceLoc = glGetUniformLocation(f.mainProgram, "_BlitTexture");
    if (sourceLoc < 0) return false;
    GLint sourceUnit = -1;
    glGetUniformiv(f.mainProgram, sourceLoc, &sourceUnit);
    GLint fragUnits = 0, combinedUnits = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &fragUnits);
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &combinedUnits);
    if (fragUnits < combinedUnits) combinedUnits = fragUnits;
    if (combinedUnits < 4 || combinedUnits > 64 ||
        sourceUnit < 0 || sourceUnit >= combinedUnits) return false;
    const auto used = u.originalUnits | (std::uint64_t{1} << sourceUnit);

    // The output is temporarily bound only to check its dimensions. It is
    // unbound before the draw, so no framebuffer/sampler feedback occurs.
    glActiveTexture(GL_TEXTURE0 + sourceUnit);
    GLint sourceName = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &sourceName);
    if (!sourceName || sourceName == colorName) {
        glActiveTexture(activeTexture);
        return false;
    }
    glBindTexture(GL_TEXTURE_2D_ARRAY, f.colorOutput);
    GLint width = 0, height = 0, layers = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_HEIGHT, &height);
    glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_DEPTH, &layers);
    glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(sourceName));
    glActiveTexture(activeTexture);
    if (width != f.width || height != f.height || layers != 2 ||
        glIsTexture(f.sceneDepth) != GL_TRUE ||
        (f.haveUI && glIsTexture(f.uiMask) != GL_TRUE) ||
        (f.haveWall && glIsTexture(f.wallDepth) != GL_TRUE))
        return false;

    // Assign scratch samplers only to units NOT referenced by any of the
    // original MainEffect uniforms. Restore the exact bindings afterwards.
    const int needed = 1 + (f.haveUI ? 1 : 0) + (f.haveWall ? 1 : 0);
    std::array<int, 3> units = {-1, -1, -1};
    for (GLint i = combinedUnits - 1, n = 0; i >= 0 && n < needed; --i)
        if ((used & (std::uint64_t{1} << i)) == 0) units[n++] = i;
    if (units[needed - 1] < 0) return false;

    std::array<BoundUnit, 3> saved{};
    int count = 0;
    auto bind = [&](GLuint texture) -> GLint {
        const int index = count++;
        auto& previous = saved[index];
        previous.slot = units[index];
        glActiveTexture(GL_TEXTURE0 + previous.slot);
        glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &previous.texture);
        glGetIntegerv(GL_SAMPLER_BINDING, &previous.sampler);
        glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
        glBindSampler(previous.slot, 0);
        return previous.slot;
    };
    const GLint depthUnit = bind(f.sceneDepth);
    const GLint uiUnit = f.haveUI ? bind(f.uiMask) : depthUnit;
    const GLint wallUnit = f.haveWall ? bind(f.wallDepth) : depthUnit;
    glActiveTexture(activeTexture);

    glUniform1i(u.scene, sourceUnit);
    glUniform1i(u.depth, depthUnit);
    glUniform1i(u.ui, uiUnit);
    glUniform1i(u.wall, wallUnit);
    glUniform1i(u.haveUI, f.haveUI ? 1 : 0);
    glUniform1i(u.haveWall, f.haveWall ? 1 : 0);
    glUniform1i(u.suppress, f.suppressSolidDepth ? 1 : 0);
    glUniform1i(u.enable, 1);

    // ONE original MainEffect draw, using its unmodified RGB shader math.
    originalDraw(GL_TRIANGLES, 0, 3);
    glUniform1i(u.enable, 0);

    for (int i = count - 1; i >= 0; --i) {
        auto& b = saved[i];
        glActiveTexture(GL_TEXTURE0 + b.slot);
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(b.texture));
        glBindSampler(b.slot, static_cast<GLuint>(b.sampler));
    }
    glActiveTexture(activeTexture);
    const unsigned completedFusions = ++fusedDrawCount;
    if (!reportedFusedDraw || completedFusions % 4096 == 0) {
        reportedFusedDraw = true;
        __android_log_print(ANDROID_LOG_INFO, "GraphicsTweaks",
            "GT_BLOOM_MAIN_FUSE DRAW_OK count=%u stereo=2 sameDraw=1 "
            "depth=1 ui=%d wall=%d source=%d size=%dx%d",
            fusedDrawCount, f.haveUI ? 1 : 0, f.haveWall ? 1 : 0,
            sourceName, f.width, f.height);
    }
    return true;
}
} // namespace GraphicsTweaks::Passthrough::BloomOnMainEffectFusion
