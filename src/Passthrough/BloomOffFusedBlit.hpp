#pragma once
#include <GLES3/gl32.h>
namespace GraphicsTweaks::Passthrough::BloomOffFusedBlit {
// Experimental AA-OFF, identity UV XR multiview replacement; defaults OFF.
// Fails closed without drawing so the caller can run original CoreBlit.
bool TryDraw(GLint sceneFbo, GLuint sceneColor, GLuint copiedDepth,
             GLuint outputColor, GLint width, GLint height,
             void (*originalDraw)(GLenum, GLint, GLsizei));
}
