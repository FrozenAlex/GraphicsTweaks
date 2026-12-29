#pragma once

#include <GLES3/gl32.h>

namespace GraphicsTweaks::Passthrough::BloomOffOutputProbe {
// Read-only GT #17 probe. Does not modify scene color, alpha, shaders,
// framebuffer attachments, depth captures or MainEffect rendering.
void NotifySettings(bool bloomToggle, int bloomQuality);
void ObserveDraw(GLenum mode, GLsizei count, GLuint program);
// Called immediately after Unity's original glDrawArrays, before any sidecars.
// Records a completed CopyDepth output; never draws or changes GL bindings.
void ObserveDrawComplete(GLenum mode, GLsizei count, GLuint program,
                         void (*originalDraw)(GLenum, GLint, GLsizei));
void ObserveDepthInvalidation(GLenum target, bool hasDepth);
void InstallHooks();
} // namespace GraphicsTweaks::Passthrough::BloomOffOutputProbe
