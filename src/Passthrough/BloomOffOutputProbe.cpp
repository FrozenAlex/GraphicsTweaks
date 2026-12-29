// Performance baseline: replace the read-only GT output probe with a
// minimal bridge to the functional depth-repair lifecycle callbacks.
#include "Passthrough/BloomOffOutputProbe.hpp"
#include "Passthrough/BloomOffDepthAudit.hpp"

namespace GraphicsTweaks::Passthrough::BloomOffOutputProbe {
void NotifySettings(bool bloomToggle, int bloomQuality) {
    GraphicsTweaks::Passthrough::BloomOffDepthAudit::NotifySettings(bloomToggle, bloomQuality);
}
void ObserveDraw(GLenum mode, GLsizei count, GLuint program) {
    GraphicsTweaks::Passthrough::BloomOffDepthAudit::ObserveDrawBefore(mode, count, program);
}
void ObserveDrawComplete(GLenum mode, GLsizei count, GLuint program,
                         void (*originalDraw)(GLenum, GLint, GLsizei)) {
    GraphicsTweaks::Passthrough::BloomOffDepthAudit::ObserveDrawAfter(
        mode, count, program, originalDraw);
}
void ObserveDepthInvalidation(GLenum target, bool hasDepth) {
    if (hasDepth)
        GraphicsTweaks::Passthrough::BloomOffDepthAudit::ObserveDepthInvalidation(target, hasDepth);
}
void InstallHooks() {
    // No glBlitFramebuffer tracing hook.
}
} // namespace GraphicsTweaks::Passthrough::BloomOffOutputProbe
