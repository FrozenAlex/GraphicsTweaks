# Maintaining Quest passthrough

GraphicsTweaks 0.2.3 handles eye-buffer alpha for Beat Saber `1.47.0_38915`.
SeeThrough owns the passthrough layer and decides when the room should be
visible. Keep the game’s RGB output intact in both bloom modes.

## Trace a visibility change

1. [SeeThroughState.cpp](SeeThroughState.cpp) discovers `libtransparency.so`
   at lifecycle boundaries. GT can start without it. Keep dynamic symbol
   lookup off the render thread.
2. SeeThrough calls the [visibility callback](../../shared/Passthrough.hpp).
   [Passthrough.cpp](Passthrough.cpp) schedules `RefreshVisibility` on the
   Unity main thread. Read the current scene policy there because the layer
   may have changed again while the callback was queued.
3. Refresh camera depth and UI coverage. When the layer hides, restore the
   original wall alpha in [WallCoreOpacity.cpp](WallCoreOpacity.cpp). After a
   [shader swap](../RestoredBloom/ShaderReplacement.cpp), call
   `OnMaterialsChanged` again so the new material gets the right opacity.

## Choose the render path

Use the effective bloom toggle and quality, including temporary overrides.
[RenderPolicy.hpp](RenderPolicy.hpp) treats inconsistent pairs as neither
mode. **Restored bloom shaders** changes RGB shading independently.

| Effective settings | Where to look |
| --- | --- |
| Bloom on, quality 1 or 2 | [MainEffectAlpha.cpp](MainEffectAlpha.cpp) repairs alpha after MainEffect. [BloomOnMainEffectFusion.cpp](BloomOnMainEffectFusion.cpp) can combine the draws when the shader and target match. |
| Bloom off, quality 0 | [BloomOffDepthAudit.cpp](BloomOffDepthAudit.cpp) pairs the scene’s copied depth with the final XR blit. With MSAA off, [BloomOffFusedBlit.cpp](BloomOffFusedBlit.cpp) can repair alpha during the blit. Otherwise keep the original draw and use [separate alpha repair](BloomOffAlphaExperiment.cpp) when the inputs match. |

Preserve the depth request from [high-quality smoke and gameplay shockwaves](../main.cpp).
Visible passthrough adds its own request only with bloom off. Discard stale
depth and UI coverage when the scene, render scale or bloom mode changes.
Keep direct MSAA repair opt-in. Restart after changing **Experimental
passthrough AA fixes** and test that path separately.

## Check a game update

Run these from the repository root with the matching Quest Unity library.
Omit the library argument to run just the visibility and render policy tests.
The stereo tests need NumPy, PyOpenGL and Mesa GLES 3.2 with `OVR_multiview2`.

```sh
bash tests/Passthrough/run.sh /path/to/libunity.so
python3 tests/Passthrough/render.py
```

If the loader signature in [UnityShaderCache.hpp](UnityShaderCache.hpp)
changes, keep the separate MainEffect pass until the new loader is verified.
In logcat, `GT_BLOOM_MAIN_MISS FORCED_ONCE` means GT requested a shader
recompile. Look for `GT_BLOOM_MAIN_FUSE DRAW_OK` to confirm that the fused
draw actually ran. Keep the path, payload and shader checks in place.

On Quest, first launch GT alone. Then enable SeeThrough for gameplay only
and play the same section at qualities 0, 1 and 2. Check both eyes for room
visibility, solid notes, readable UI and wall opacity. Pause, resume and
return to the menu each time. The room should disappear in the menu. Enable
menu passthrough separately and confirm that the room returns.

The [1.45.3 investigation notes](../../docs/Passthrough/) record earlier
experiments. Repeat the headset checks for each new game build.
