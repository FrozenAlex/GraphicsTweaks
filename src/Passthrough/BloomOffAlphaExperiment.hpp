#pragma once
#include <GLES3/gl32.h>

namespace GraphicsTweaks::Passthrough::BloomOffAlphaExperiment {
using OriginalDraw = void (*)(GLenum mode, GLint first, GLsizei count);

// Bloom-OFF always enables depth-based alpha repair; there is no A/B parity.
// MainEffect's Bloom-ON path remains unchanged. In HD wall mode a detected
// wall draw MUST have matching mirrored wall depth or the pass fails closed.
void NotifySettings(bool bloomToggle, int bloomQuality);
bool IsRepairSession(); // true for every Bloom-OFF frame
bool WantsHDWallSidecar(); // render thread; automatic Bloom-OFF + High walls
unsigned ActiveOffSession();

// The already-validated AA-OFF path uses URP's R32 CopyDepth. On the
// OVR multisampled-multiview route, Unity can omit CopyDepth, leaving the
// resolved scene's original stereo D24S8 depth texture as a candidate.
// The latter is experimental and has independent source-format guards.
enum class DepthSource {
    UrpR32Copy,
    ResolvedMsaaSceneD24
};

// Called only after a validated stereo final CoreBlit has finished its
// original draw. The caller uses the untouched GLES trampoline.
void Apply(GLint sceneFbo, GLuint sceneColor, GLuint sceneDepthTexture,
           GLuint outputColor, GLint width, GLint height,
           DepthSource depthSource, OriginalDraw originalDraw);
} // namespace GraphicsTweaks::Passthrough::BloomOffAlphaExperiment
