#pragma once

#include <GLES3/gl32.h>

// GT #17 experimental: expose the already-tested Bloom-ON UI-only stereo
// alpha coverage sidecar to the independent Bloom-OFF repair.
// GLES render thread only; never touches UI material blending or scene RGB.
namespace GraphicsTweaks::Passthrough::MainEffectAlpha {

// Returns only a live UI mask produced by this exact scene FBO/color at
// the current stereo output resolution, with at least one mirrored UI draw.
// Missing coverage is not an error: the normal notes/walls repair proceeds.
bool QueryBloomOffUICoverage(GLint sceneFbo, GLuint sceneColor,
                             GLsizei width, GLsizei height, GLuint& uiMask);

// Expire only per-frame UI mask metadata after the final Bloom-OFF CoreBlit.
// The mask allocation is reused. Bloom-ON MainEffect lifecycle is unchanged.
void FinishBloomOffUIFrame();

} // namespace GraphicsTweaks::Passthrough::MainEffectAlpha
