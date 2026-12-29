# GT #15 — Passthrough wall-core alpha and outline preservation

## Outcome: ordinary walls

Quest 3 / Beat Saber 1.45.3 / SeeThrough + GraphicsTweaks bloom.

The user confirmed the **Transparent** and **Textured** wall core rendering visually
works and that the textured core retains its texture. After A/B testing the
temporary `Wall Core Opacity` slider, the user selected **0.75** as the preferred
appearance (November 3, 2026).

The tuning UI and config entry have been removed. **0.75 is now a fixed value**
applied whenever the known wall-core materials are found/reloaded:

| Core | Unity material | Shader identity | Property set |
|---|---|---|---|
| Transparent | `ObstacleCoreLW`, `MultiplayerObstacleCoreLW` | `Custom/ObstacleCoreLW` | `_Color.a = 0.75` |
| Textured | `ObstacleTextured`, `MultiplayerObstacleCoreTextured` | `Custom/CustomParticles` / `GraphicsTweaks/CustomParticlesBloom` | `_AlphaMultiplier = 0.75` (fallback `_Color.a`) |

Matching is **material name AND shader family**; session-specific GLES program
IDs are never hardcoded. `ObstacleFrameLW`, `ObstacleFrameHD`, fake glow,
shadow casters, and the high-quality displacement cores are left unchanged.
No depth-buffer or framebuffer updates are needed for these ordinary walls,
and the merged GT #14 UI-mask code is untouched.

The first read-only probe build logged candidate wall materials and stereo
program uniforms/blend/depth state. That probe was removed from this branch
after the wall components were identified, to avoid GL queries on every draw.

## Configuration

GT's **Walls** quality selector is unchanged:

- `Transparent` → `ObstacleQuality::Low`
- `Textured` → `ObstacleQuality::Medium`
- `Distorted` → `ObstacleQuality::High`

There is no separate opacity slider in the finalized ordinary-wall path.
Future adjustments require changing the internal **0.75** constant in
`src/RestoredBloom/WallCoreOpacity.cpp`.

## Why distorted walls are different (next investigation)

The Quest material probe also found `ObstacleCoreHD` and
`MultiplayerObstacleCoreHD`, both with shader
`Custom/ScreenDisplacementHD` and render queue 3003.

A true displacement shader refracts a sampled input image. On Quest the
passthrough feed is composited *after* the Unity/game scene, so sampling
the game-world color only refracts whatever the game rendered. If the scene
behind a wall is black/empty, the effect can show a black void instead of
a distorted real-world view. Simply setting Unity material alpha does not
give the shader access to the passthrough camera image.

A feasible staged plan is:
1. Obtain **Distorted**-wall video + targeted shader/program diagnostics
   in the actual headset scene.
2. Determine whether preserving the outline plus blending an animated
   displacement-derived *tint/coverage pattern* over live passthrough can
   give a useful glass/filter illusion **without claiming true camera refraction**.
3. If real passthrough refraction is needed, investigate a suitable
   compositor/layer API or permitted camera texture input. Do not assume
   one exists or is available to a regular mod.
4. Keep distortion code isolated from the verified 0.75 ordinary wall treatment.

## Source test log (Nov 3)

- Unity material `ObstacleCoreLW`, shader `Custom/ObstacleCoreLW`, queue 3500
- `ObstacleTextured`, shader `Custom/CustomParticles`, queue 3600
- `ObstacleFrame*`, shader `Custom/ParametricBoxFrame*`, queue ~2003
- `ObstacleFakeGlow*`, shader `Custom/ParametricBoxFakeGlow`, queue 3501
- `ObstacleCoreHD`, shader `Custom/ScreenDisplacementHD`, queue 3003
- GLES stereo probe identified several alpha-blending programs; the numeric
  IDs and GL attachments were run-local, not durable fingerprints

The initial clips/logs verify visual appearance, not every material pass or
per-pixel compositor effect. Keep the PR draft until the hardcoded build is
verified, then consider the ordinary-wall changes for merge independently
of the distortion investigation.
