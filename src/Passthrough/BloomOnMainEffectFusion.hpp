#pragma once

#include <GLES3/gl32.h>
#include <string>

namespace GraphicsTweaks::Passthrough::BloomOnMainEffectFusion {

// Experimental Bloom-ON path: run the game's ORIGINAL MainEffect shader
// unchanged for RGB, then compute its passthrough alpha before the SAME draw
// writes the stereo target. Fall back to the proven post-draw alpha pass unless
// an exact source variant was patched, compiled, linked, and passes draw guards.
struct Frame {
    GLuint mainProgram = 0;
    GLuint colorOutput = 0;
    GLuint sceneDepth = 0;
    GLuint uiMask = 0;
    GLuint wallDepth = 0;
    GLint expectedSceneFbo = 0;
    GLint width = 0, height = 0;
    bool haveUI = false;
    bool haveWall = false;
    bool suppressSolidDepth = false;
};
using OriginalDraw = void (*)(GLenum, GLint, GLsizei);
using ShaderSourceFn = void (*)(GLuint, GLsizei, const GLchar* const*, const GLint*);
using CompileShaderFn = void (*)(GLuint);
using LinkProgramFn = void (*)(GLuint);

void SetSourceHooksAvailable(bool installed) noexcept;
bool SourceHooksReady() noexcept;
// Only the version-verified Unity cache loader may arm the shader patch.
// Patch at most one matching source shader after one verified cache miss.
void ArmOneShotSourceFusion() noexcept;
bool TryPatchSource(GLuint shader, GLsizei count, const GLchar* const* strings,
                    const GLint* lengths, std::string& output);
void AfterCompile(GLuint shader, ShaderSourceFn source, CompileShaderFn compile);
void AfterLink(GLuint program, ShaderSourceFn source,
               CompileShaderFn compile, LinkProgramFn link);
// Cheap cached program check. Avoid any per-frame FBO/depth queries when
// Unity is using the original cached MainEffect program.
bool HasPatchedProgram(GLuint program) noexcept;
bool TryDraw(const Frame& frame, OriginalDraw originalDraw) noexcept;

} // namespace GraphicsTweaks::Passthrough::BloomOnMainEffectFusion
