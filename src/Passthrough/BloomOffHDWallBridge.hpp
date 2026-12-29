#pragma once

#include <GLES3/gl32.h>

// GT #17 draft: guarded read-only bridge from GT #16's proven HD wall
// mirror to the automatic Bloom-OFF alpha repair. GLES render thread only.
namespace GraphicsTweaks::Passthrough::MainEffectAlpha {

enum class HDWallSidecarState : unsigned {
    NoCoreDraw = 0,    // No recognized ScreenDisplacementHD wall core drawn.
    Ready = 1,         // Depth sidecar belongs to this exact scene and size.
    CaptureFailed = 2, // A wall core drew, but its valid mask is unavailable.
};

// NoCoreDraw allows the already-proven note/saber-only repair. A failed
// capture must NOT turn a visible HD wall opaque.
HDWallSidecarState QueryBloomOffHDWallDepth(
    GLint sceneFbo, GLuint sceneColor,
    GLsizei width, GLsizei height, GLuint& wallDepth);

// Consume per-frame metadata only AFTER the final stereo CoreBlit.
// The working Bloom-ON compositor retains its existing lifecycle.
void FinishBloomOffHDWallFrame();

} // namespace GraphicsTweaks::Passthrough::MainEffectAlpha
