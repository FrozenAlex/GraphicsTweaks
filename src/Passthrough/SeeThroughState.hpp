#pragma once

// Optional lock-free native integration with SeeThrough (libtransparency.so).
// No dependency on its headers and no Unity calls from the GLES thread.
namespace GraphicsTweaks::Passthrough::SeeThroughState {
bool Discover() noexcept;
bool IsActive() noexcept;
// Called by SeeThrough on its Unity lifecycle thread when the layer changes.
void Notify(bool active) noexcept;
}
