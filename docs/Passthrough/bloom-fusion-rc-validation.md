# Bloom-ON MainEffect fusion — release-candidate validation

**Scope:** Native Quest Beat Saber 1.45.3 with SeeThrough passthrough and GraphicsTweaks Bloom enabled. This branch is **not merged** and the existing draft PR is unchanged.

## Current regression status (user-tested)

Visual checks **1–4 and 6 passed** in the initial RC test. **Check 5 failed**: Bloom OFF + level automatic restart caused the gameplay UI to disappear. This blocks release. A scene-cache invalidation fix is under test; treat item 5 as unverified until a new reproduction passes.

## Setup / log capture

- [ ] Keep a copy of the previous known-good GraphicsTweaks QMOD for rollback.
- [ ] Install the RC QMOD, confirm GraphicsTweaks and SeeThrough load.
- [ ] Start a continuous filtered log before a **cold launch**:
  ```sh
  adb logcat -c
  adb logcat -v time -s GraphicsTweaks:I > gt-bloom-rc.log
  ```
- [ ] Test first at **1× render resolution, 90 Hz, AA OFF, Bloom ON**; leave experimental AA-only fixes OFF.
- [ ] Confirm `GT_BLOOM_MAIN_FUSE program eligible` and `DRAW_OK`. A startup `depth-not-ready` fallback is acceptable; no recurring `alpha-repair` draws after fusion starts.
- [ ] Test **two cold launches**: one with the already-patched cached shader, and one with an original cache entry if available. Do not delete shared caches solely to force this test.
- [ ] Confirm no GLSL compile/link failure, new GL error, or black/frozen frame.

## Visuals / interaction

- [ ] Bloom ON: passthrough alpha correct; bloom, colors, brightness and environment lighting preserved.
- [ ] Bloom OFF: previous independent passthrough path still works; re-enable Bloom without relaunch.
- [ ] Toggle SeeThrough OFF then ON while in menus and during a song.
- [ ] Low/standard walls and textured walls: opacity approximately matches prior working build, no opaque rectangle or ghost silhouettes.
- [ ] HD/distorted walls (**WallQuality 2**): wall core alpha, screen displacement, frame and glow, notes in front/behind walls, and no stationary UI shadow.
- [ ] Many simultaneous walls and dense maps: inspect both eyes, compare to baseline, note performance spikes.
- [ ] UI/HUD: pause panels, fail/end-of-song UI, score and combo, progress bar, and menu overlays.
- [ ] Saber, controllers, notes, bombs, arcs/chains, debris and trails: no unwanted transparency or disappearance.
- [ ] **Critical:** Bloom OFF + automatic level restart with SeeThrough active: score/combo/HUD persist after restart, then pause/resume and restart again; no UI disappearing.
- [ ] Repeated pause/resume, manual restart, fail, finish, menu transitions; no missing frames or stale sidecar.
- [ ] Different environments including Grid / 90° / 360° where relevant; confirm SeeThrough-specific exclusions still work.
- [ ] SeeThrough's protected-map/score-safety policy remains unchanged when passthrough is enabled.

## Performance and stability

- [ ] Compare the **same map, same point in song**, with the same render scale, Hz, Bloom, wall quality and AA on the prior build and RC.
- [ ] Record no-walls, one-wall and wall-heavy windows separately; note approximate median frametime and worst visible peaks.
- [ ] Record GPU/CPU frame timing if available; do not infer GPU bottlenecks solely from overall frametime.
- [ ] Play multiple full songs and do repeated scene transitions without crashing, hanging or steadily increasing memory.
- [ ] Test at an alternate render scale / 120 Hz only after the standard 90 Hz baseline passes.
- [ ] If a wall-heavy regression remains, make a separate diagnostic build with `-DGRAPHICSTWEAKS_GPU_PROFILING=ON` (off by default in RC) and inspect `hd-wall-replay`, `main-effect`, and `depth-copy`. The profiler does **not** directly time vanilla wall rendering.
- [ ] If any item fails: save the continuous log, exact map/environment, wall quality, Bloom/AA/scale/Hz, screenshot/video and reproduction steps.

## Ship / hold criteria

- **Ship candidate:** fusion reports `DRAW_OK`, visuals match baseline in both eyes, key transitions and wall modes pass, and no significant reproducible frametime regression.
- **Hold:** black passthrough, broken notes/walls/UI, repeated unexpected fallback, instability, stale cache or shader-compile errors, or inconsistent scene-safety behavior.
- Wall-heavy 9–12 ms spikes **alone** are not proven to be a fusion regression; compare against the old build with identical wall coverage before claiming an optimization opportunity.
- Keep rollback QMOD and draft PR untouched until this checklist passes.
