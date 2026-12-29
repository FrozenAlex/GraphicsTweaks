#pragma once

namespace GraphicsTweaks::Passthrough::DistortedWallProbe {
    // Main-thread settings signal, sampled atomically by the GLES draw probe.
    void SetWallQuality(int quality);
    bool IsDistortedMode();

}
