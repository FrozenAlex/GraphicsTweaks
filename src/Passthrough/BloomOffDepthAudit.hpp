#pragma once

#include <GLES3/gl32.h>

namespace GraphicsTweaks::Passthrough::BloomOffDepthAudit {
// Independent, read-only GT #17 observer. Never alters GL state or renders.
void NotifySettings(bool bloomToggle, int bloomQuality);
// Scene reloads can be Game -> Game at the same settings (auto-restart).
// Invalidate render-thread epoch/output matching without touching GLES here.
void NotifySceneReinitialized();
// Screen displacement can be enabled by shockwaves with non-HD walls.
// Unlike the separate HD wall *geometry* mask, this influences only
// which CoreBlit is considered the last scene presentation.
void NotifyScreenDisplacement(bool enabled);
// Record the AA sample count actually applied by GraphicsTweaks.
// glGetIntegerv(GL_SAMPLES) at depth invalidation can describe the
// resolved single-sample framebuffer rather than the earlier MSAA pass.
void NotifyAppliedMsaaSamples(int samples);
// Opt-in master switch for experimental AA-only repairs; defaults OFF.
void NotifyPassthroughStateChanged();
void SetExperimentalAAOnlyEnabled(bool enabled);
bool IsExperimentalAAOnlyEnabled();
bool WantsMsaaDirectRepair(); // Bloom OFF, AA>=2, no displacement
// Read-only diagnostic: applied AA setting (not post-resolve GL_SAMPLES).
bool IsAppliedMsaaOn();
// Read-only, rate-limited probe of the actual AA-on draw framebuffer.
// drawPath: 0=DrawArrays, 1=DrawElements, 2=BaseVertex, 3=Instanced.
void ObserveAADrawTarget(unsigned drawPath, GLsizei count);
// Test F: passive AA direct-to-XR pass lifecycle, no GPU writes.
// Called BEFORE the corresponding original GL operation.
void ObserveAADirectXRClear(GLbitfield mask);
void ObserveAADirectXRBindFramebuffer(GLenum target, GLuint framebuffer);
void ObserveDepthInvalidation(GLenum target, bool includesDepth);
void ObserveDrawBefore(GLenum mode, GLsizei count, GLuint program);
// Experimental replacement, only after strict original CoreBlit validation.
// Return false BEFORE a draw on any unsupported setup.
bool TryDrawFused(GLenum mode, GLint first, GLsizei count, GLuint program,
                  void (*originalDraw)(GLenum, GLint, GLsizei));
// OriginalDraw is the existing GLES trampoline: no hook recursion.
void ObserveDrawAfter(GLenum mode, GLsizei count, GLuint program,
                      void (*originalDraw)(GLenum, GLint, GLsizei));
} // namespace GraphicsTweaks::Passthrough::BloomOffDepthAudit
