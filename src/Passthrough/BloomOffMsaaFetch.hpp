#pragma once

#include <GLES3/gl32.h>

namespace GraphicsTweaks::Passthrough::BloomOffMsaaFetch {

// True only while the injected fullscreen draw is calling the GLES hook.
// The caller's draw hook must immediately forward to the unhooked draw.
bool IsInternalDraw();

// Experimental, no-copy alpha repair for the direct-to-XR OVR multiview
// MSAA path. Called immediately before Unity invalidates its depth.
// Does nothing unless the exact two-view, sRGB + D24S8 MSAA draw FBO
// and current graphics settings match. Never runs with Bloom ON,
// AA disabled or displacement/HD walls.
void BeforeDepthInvalidate(GLenum target, bool includesDepth);
// Test G: optional late opaque-alpha proof on the already-bound XR
// multiview FBO, immediately before Unity binds FBO 0.
// The depth-audit tracker supplies exact target identity/draw count.
void BeforeTrackedXRLeave(GLint fbo, GLint color, GLint depth,
                          unsigned originalDrawCount);
// Test E query-only trace: observe the exact original GLES attachment
// invalidations and color clears on recently detected AA stereo FBOs.
// These functions only inspect GL state; caller executes original calls.
void ObserveInvalidate(GLenum target, GLsizei count, const GLenum* attachments);
void ObserveClear(GLbitfield mask);
void ObserveClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat* value);

} // namespace GraphicsTweaks::Passthrough::BloomOffMsaaFetch
