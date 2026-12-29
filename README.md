# GraphicsTweaks

Beat Saber `1.47.0_38915` on Quest. With QPM2 and NDK 30 installed,
run `qpm2 restore` and `qpm2 s qmod` to build `GraphicsTweaks.qmod`.
Use `qpm2 qpkg --no-build graphicstweaks.qpkg --offline` to package the
public headers and matching ARM64 library.

## Passthrough

[SeeThrough](https://github.com/AmeliaGL0w0/transparencyupdate) 1.0.1 requires
GraphicsTweaks 0.2.3. Install the local GraphicsTweaks QMOD first while this
version is unpublished. GraphicsTweaks can run by itself. It installs the
passthrough render hooks only when it detects SeeThrough.

Enable gameplay or menu passthrough in SeeThrough. GraphicsTweaks follows
the visible layer and the effective bloom settings, including temporary
overrides. The **Restored bloom shaders** toggle stays independent.

* With bloom on, the MainEffect path preserves bloom RGB and repairs output
  alpha. It can combine both operations when the cached shader matches.
* With bloom off, the final blit uses copied depth to separate the scene from
  the background. The direct MSAA path without a depth copy is experimental.
  Enable **Experimental passthrough AA fixes** and restart the game to try it.
  It defaults to off.

The [rendering code](src/Passthrough) also handles UI coverage and wall
opacity. SeeThrough publishes visibility changes through the
[native callback](shared/Passthrough.hpp). The [passthrough maintenance guide](src/Passthrough/MAINTENANCE.md)
covers render paths, version checks and Quest testing.

Run `bash tests/Passthrough/run.sh` for the companion and bloom policy tests.
An optional path to 1.47.0_38915's `libunity.so` checks the loader signature.
Run `python3 tests/Passthrough/render.py` with NumPy, PyOpenGL and Mesa
GLES 3.2 with OVR_multiview2 to check both eyes against synthetic inputs.

## Temporary graphics overrides

Add a direct dependency to your `qpm2.json` and run `qpm2 restore`.
Before the registry release, install the matching QPKG in the consumer's cache
with `qpm2 install --path /path/to/graphicstweaks.qpkg`.

```json
{
  "dependencies": {
    "graphicstweaks": { "versionRange": "^0.2.1", "qmod": "required" }
  }
}
```

Use the generated toolchain to link `libgraphicstweaks.so` and include
[the public header](shared/Overrides.hpp).
Call on the Unity main thread after settings initialization. Check the returned
status before using the output or releasing a handle.

```cpp
#include <graphicstweaks/Overrides.hpp>
namespace GT = GraphicsTweaks::API;
GT::Handle handle = 0;
GT::Override patch[] = {{GT::Field::GameResolution, 0.85}, {GT::Field::Bloom, 1}};
if (GT::GT_SetOverridesV1(&handle, patch, 2) == GT::Status::Ok) {
    GT::Snapshot current{};
    GT::GT_GetStateV1(&current);
    // Keep handle for as long as these overrides are needed.
    if (GT::GT_ClearOverridesV1(handle) == GT::Status::Ok) handle = 0;
}
```

A zero handle creates a layer. Reusing a handle replaces that layer in full.
The latest successful layer wins per setting. Clearing it reveals previous
layers or the current player preference, including edits made while overridden.
Layers last until cleared or process exit. The menu edits saved preferences.
Changes are rejected during replay rendering. Retry a failed clear when ready.

`fields` lists all keys, types and ranges. Booleans use 0 or 1. Anti-aliasing
uses 0, 1, 2 or 4 (off, 2x, 4x or 8x). Distortion disables MSAA while active.
Refresh rates use the same list as the settings menu. Unrecognized headsets
use the rates reported by the runtime. Use -1 for automatic selection.
Bloom and BloomQuality are linked. Quality 0 disables bloom and 1 or 2 enables
the game effect. Changes to bloom, smoke and burn marks update existing
conditional objects. Experimental bloom shader overrides update loaded
materials immediately once the shader bundles are available. Set walls and
the basic FPS counter before starting a level. `GT_GetStateV1` returns requested
values, which may differ from hardware readback.

## Package verification

Run `python tests/consumer.py graphicstweaks.qpkg` after packaging. This uses an
isolated cache to install the archive, restore its dependencies, compile a
separate ARM64 library, and verify the required dependency in its QMOD.

## Publishing

Set the repository Actions secret `QPM_KEY` and enable immutable releases.
Update the version and `qmod.downloadUrl` in `qpm2.json`, refresh
`qpm2.shared.json`, and push the matching `v<version>` tag after CI passes.
Branch builds, pull requests and manual runs never publish.

After the tests pass, QPM Action creates or resumes a draft, uploads
`GraphicsTweaks.qmod`, `libgraphicstweaks.so` and `graphicstweaks.qpkg`,
publishes the GitHub release, then registers the public QPKG URL with QPM2.
The debug library is available in the GraphicsTweaks Actions artifact.

On a release, CI verifies GitHub's signed release, downloads the three public
assets, verifies each against the release attestation and compares it byte
for byte with the corresponding CI file. Only then does CI attest the build.
On pushes and manual builds, CI checks the provenance of all four files
against this workflow, the triggering commit and the exact branch or tag.
After both checks pass, the tag workflow runs
`python tests/consumer.py graphicstweaks.qpkg --registry` with an empty cache.

If an upload fails while the release is a draft, rerun the failed job.
If only registry publication fails after GitHub publishes, retry
`qpm2 publish <public-qpkg-url> --backend qpackages` from the matching checkout
with QPM credentials. Changed assets require a new version and tag.

## Rendering and FPS

The advanced FPS overlay has an editable Unity project in
[`GraphyBundle/`](GraphyBundle/). Open it in Unity
6000.3.19f1 with Android Build Support, edit `Assets/[Graphy] VR.prefab`, and
use **GraphicsTweaks > Build Android FPS bundle**. The output is
`GraphyBundle/Build/Android/fpscounter.bund`; copy it to `assets/fpscounter.bund`
before building the mod. The bundle uses the game's existing Graphy runtime.
Beat Saber's bloom treats framebuffer alpha as glow, so the overlay's text and
panels use `Graphy/Shaders/UINoGlow.shader` and the graph shaders blend alpha
like the game's `UINoGlow` UI. The build applies these materials and rejects
any overlay graphic with a glowing shader.
Assets are compiled with `#embed` using `cmake/assets.cmake`, copied from BSS.
The FPS bundle loads directly from those bytes when Unity exposes
`LoadFromMemoryAsync_Internal_Injected`. If that function is unavailable, GraphicsTweaks
writes the embedded bundle atomically to the app cache and loads it with
`AssetBundle.LoadFromFileAsync`.

GraphicsTweaks uses the game's current burn-mark renderer. Camera depth is
updated when smoke or distortion settings change. High-quality smoke requests a
depth texture, as do depth-aware gameplay shockwaves while in a game scene.
Low smoke, distorted walls, and menu shockwaves do not request a depth texture.
Distortion separately requests an intermediate color target for the URP screen
grab only while distortion is enabled in the active scene: Menu Shockwaves in
menus, or distorted walls/gameplay shockwaves in gameplay. Gameplay shockwaves
with zero particles do not request color or depth. Disabling the active effects
clears the intermediate-color request and skips their render passes. The shared
screen-displacement setting stays enabled for configured effects so wall pools
can initialize the correct material and render layer before gameplay starts.
Its depth-update pass only runs when the camera or another render pass needs
sampled depth. The offscreen color target and screen copy still have a
performance cost.

Restored bloom shader code lives in `src/RestoredBloom/` and
`include/RestoredBloom/`, with its 14 bundles in `assets/`. The advanced settings
toggle enables the replacements; Bloom must also be on. Bundles are embedded
and loaded asynchronously using the same loader as the FPS overlay.
Normal builds only log failures. Configure
with `-DGRAPHICSTWEAKS_SHADER_DIAGNOSTICS=ON` to log shader loads, every replaced
material and keyword coverage (`include/RestoredBloom/GlowWallShaderCoverage.hpp`,
compiled only in that mode). Optional GPU diagnostics remain off unless
`GRAPHICSTWEAKS_SHADER_GPU_CHECK` is enabled at build time.
The sibling `ShaderDecomp/` pipeline regenerates the bundles and
`include/RestoredBloom/GlowWallShaderCoverage.hpp`. The 1.47 bundles update SimpleLit,
CustomParticles, ParametricSprite and SaberBlade. Variants without a proven
PC reference retain their original programs.

## Credits

* [AmeliaGL0w0](https://github.com/AmeliaGL0w0/gt) for the passthrough rendering paths and SeeThrough integration
* [zoller27osu](https://github.com/zoller27osu), [Sc2ad](https://github.com/Sc2ad) and [jakibaki](https://github.com/jakibaki) - [beatsaber-hook](https://github.com/sc2ad/beatsaber-hook)
* [raftario](https://github.com/raftario)
* [Lauriethefish](https://github.com/Lauriethefish), [danrouse](https://github.com/danrouse) and [Bobby Shmurner](https://github.com/BobbyShmurner) for [this template](https://github.com/Lauriethefish/quest-mod-template)
