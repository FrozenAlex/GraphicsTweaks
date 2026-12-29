## Nov 4 — Promoted scene-depth resume A/B to every-CONTINUE fix (user acceptance)

After further headset testing of the alternating scene-depth-solid A/B,
the user confirmed **notes look correct** on experimental resumes
and that **minor wall artifacting persists but is acceptable in actual
play**. This is a user-observed pass for the current visual goal,
NOT proof of perfect alpha/depth registration.

Code commit `166dbef` removes odd/even alternation and applies the
successful scene-depth-solid suppression on **every**
`PauseController::Resume.exit` whenever all the validated gates hold:
- During the first 1200ms after the resume event, logical running phase.
- **Exactly one** pre-invalidation scene-depth snapshot since the last
  Hidden/MainEffect; two-copy frames always use normal depth-derived alpha.
- Valid, matching HD wall sidecar (Distorted), live scene depth, and
  compiled `uSceneDepthSolidEnabled` uniform.

The GLSL keeps sampling scene depth to distinguish HD wall occlusion;
only the depth -> full-opacity `solid` term is suppressed. Scene
alpha, UI coverage, wall sidecar alpha (HD core 0.50), ordinary wall
opacity (0.75), original scene rendering, and depth snapshot logic
are unchanged. No brightness-derived keying was introduced.

Logs changed from `SCENE_DEPTH_AB` to
`GT_PAUSE SCENE_DEPTH_FIX RESUME=N`,
`GT_PAUSE SCENE_DEPTH_FIX resume=N ageMs=... copies=1
useWall=1 useUI=1 active=1`; `active=0` on two-copy frames.

**Status:** code is a candidate fix, awaiting CI and an all-resumes
headset smoke test (especially early and repeated pauses and any notes
relying solely on depth for opacity). Small transient wall distortions
are a documented accepted limitation, not currently a release blocker.
PR #3 stays **DRAFT** and is not merged without user instruction.

Test:
```bat
adb logcat -c
adb logcat -v time -s GTPauseProbe:I GTDistortProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-scene-depth-final.log
```
Perform several CONTINUE cycles (odd and even) with notes and Distorted
walls visible; confirm the same cleaner alpha on **every** cycle.

## Nov 4 — Scene-depth-solid alpha A/B is promising (not yet a fix)

User supplied `gt-scene-depth-ab.log` and
`com.beatgames.beatsaber-20261104-041754-0.mp4`; they felt
CONTINUE attempts 2 and 4 may actually **pass visually**, unlike
attempts 1 and 3. Review of the recording is consistent with
cleaner wall/HUD silhouettes on the even trials, but exact poses,
wall placements, and moments are not matched, so the recording is
not a controlled frame-for-frame proof.

The shader's `uSceneDepthSolidEnabled` uniform **linked** at GL
location 2 and its gated A/B was verified from the log:

| Resume | Mode | Sampled frames with solid suppressed | First two-copy frame after Resume.exit |
| --- | --- | ---: | ---: |
| 1 | BASELINE | 0 | ~1047 ms |
| 2 | DEPTH_SOLID_OFF | **13** | ~1033 ms |
| 3 | BASELINE | 0 | ~1073 ms |
| 4 | DEPTH_SOLID_OFF | **13** | ~1032 ms |

Every suppressed sample retained `useWall=1`, `useUI=1`,
`copies=1`, the same scene FBO/color `100/458`, and an active uniform.
At the first `copies=2` frame, suppression is **0**, so the validated
normal shader path returns within about 1.03–1.07 seconds.

**Inference:** suppressing only the regular scene-depth-opaque term
(`solid`) may solve the moving black cutouts during pause/countdown;
this is much stronger evidence than the earlier failed
wall-mask-only A/B (which suppressed real wall sidecar without visibly
changing the fault). Scene depth still participates in the HD wall
occlusion test while `solid` is suppressed. **Do not merge or
generalize the change yet**: the test disables the scene-depth opacity
contribution for *all* non-HD-wall pixels in the gated frame, so some
notes, objects, or effects that rely on depth rather than `scene.a`
might temporarily become transparent. The video primarily exercises
a dense wall sequence; it cannot establish safety for all geometry.

Next: keep this A/B build for targeted tests with ordinary notes,
foreground HUD text and dense/distorted walls in the same one-copy
countdown. Make sure the score rank still has no keying halos; check
that all opacity returns at `copies=2`. If it holds, design a
per-pixel depth-vs-color registration or shader classification fix
rather than suppressing solid alpha indiscriminately.
PR #3 remains DRAFT.

## Nov 4 — Scene-depth-solid alpha A/B during wall-visible resume countdown

Code commit `44f1c44` adds shader uniform
`uSceneDepthSolidEnabled`. When enabled (default), the validated shader
computes `solid=(depth<0.999999 ? 1 : 0)` and
`alpha=max(solid,scene.a)`. In the experiment it computes `solid=0`
instead, but **does not disable `uHaveDepth` or depth texture sampling**;
the separate HD wall-depth comparison still uses the original scene
depth, preserving the usual **0.50** visible HD wall core. The regular
`uUI` sidecar and its original-position exception remain completely
unchanged. The original scene RGB, original wall draws and wall-sidecar
creation remain unchanged. **No brightness-based alpha keying was added.**

A/B is per game process (reset on game restart):
- Resume 1 / 3 / 5: `BASELINE` / no alpha change.
- Resume 2 / 4 / 6: `DEPTH_SOLID_OFF`, *only* when all are true:
  `PauseController::Resume.exit` happened <=1200 ms ago;
  the logical pause phase is running;
  exactly one pre-invalidation scene-depth snapshot since the previous
  MainEffect; valid matching **HD wall sidecar** and active Distorted
  quality, same target/source framebuffer; linked
  `uSceneDepthSolidEnabled` uniform exists.
- Any two-copy frame, non-wall scene, or time outside that countdown uses
  baseline alpha instantly.

Logs:
`GT_PAUSE SCENE_DEPTH_AB uniformLocation=N` (should be >=0);
`GT_PAUSE SCENE_DEPTH_AB RESUME=2 mode=DEPTH_SOLID_OFF`;
sampled
`GT_PAUSE SCENE_DEPTH_AB resume=2 mode=DEPTH_SOLID_OFF
ageMs=... copies=1 useWall=1 useUI=1 suppressed=1 uniform=N`.
If `suppressed=1` never appears on even resumes, do not treat a visual
no-change result as a completed A/B.

**Important:** With `solid=0`, any geometry that relied entirely on
depth-derived alpha rather than `scene.a` / the UI sidecar / the
HD wall core may become temporarily transparent during the test.
This can briefly affect notes or background objects in the first ~1s
of even resumes. The change is diagnostic, not intended as a final fix.
The HD core remains 0.50 only where its depth test identifies a visible
wall pixel.

Test four pause/CONTINUE cycles in one game session, aiming for similar
Distorted wall visibility/head motion in each cycle. Record headset video
and logcat:

```bat
adb logcat -c
adb logcat -v time -s GTPauseProbe:I GTDistortProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-scene-depth-ab.log
```

Compare displaced passthrough cutouts during baseline resumes 1 & 3 to
experimental resumes 2 & 4; also observe any unintended transparent
notes/background while the test is active. PR #3 remains DRAFT; never
merge this A/B without independent headset validation.

## Nov 4 — Wall-mask-only alternating A/B: activated, no visible improvement; reverted

Tester supplied `gt-wall-mask-ab(1).log` and
`com.beatgames.beatsaber-20261104-035354-0.mp4`. They observed no
meaningful change in the displaced passthrough cutouts across the four
CONTINUE attempts. Logs verify that the A/B DID activate, alternating
the normal wall sidecar alpha path with suppression:

- Resume 1 BASELINE: 14 sampled eligible wall frames, all `suppressed=0`,
  `useWall=1`.
- Resume 2 MASK_OFF: 15 sampled eligible wall frames; 13
  `suppressed=1`, `useWall=0` in the single-copy countdown; two
  two-copy frames reverted to the normal wall path.
- Resume 3 BASELINE: 14 sampled eligible wall frames; all
  `suppressed=0`, `useWall=1`.
- Resume 4 MASK_OFF: 14 sampled eligible wall frames; 12
  `suppressed=1`, `useWall=0`; two two-copy frames used normal path.

No observed improvement despite actual wall-mask suppression rules out
that *specific sidecar alpha application* as a sufficient explanation.
It does not rule out other wall draw/displacement effects: the original
scene RGB, depth and normal wall draws remain intact.

Important alternate mechanism in the fragment shader:
`alpha=max(depth < 0.999999 ? 1.0 : 0.0, scene.a)` is evaluated BEFORE
and independently of the `uHaveWall` sidecar branch.
Thus even with `uHaveWall=0`, regular scene depth can create a solid
cutout. ScreenDisplacementHD can warp scene RGB without warping this
depth-derived alpha at the same time, potentially making visible
unregistered alpha silhouettes. This is a **code-supported hypothesis**,
not yet demonstrated with corresponding per-pixel values or head pose.

The temporary A/B override was reverted in commit `c2bcf47`.
All the read-only phase, depth, wall, and source diagnostics remain,
as do the validated 0.75 ordinary wall / 0.50 HD core opacity,
instancing, UI masking and UI shadow correction. PR #3 remains DRAFT.

Recommended next experiment: separate contributions of `sceneDepth`,
`scene.a`, `uUI`, and HD wall mask in the final alpha shader during
the 1.2-second countdown, with a specifically controlled A/B that
preserves UI and wall opacities outside the window. Avoid the failed
global brightness fallback and use an explicit pause hook.

## Nov 4 — Alternating wall-mask A/B during Resume.exit countdown

In experimental code commit `6f5dcce`, the first / third / fifth
`PauseController::Resume.exit` in the process leave the **normal** HD
wall alpha mask enabled; second / fourth / sixth resumes suppress **only
the final alpha compositing shader's HD wall-mask input**, and only if
all these conditions hold: current graphics configuration is Distorted,
valid depth and HD sidecar from the same matching stereo scene source,
exactly one successful depth copy since the prior MainEffect, game
pause phase already exited to running, and time since `Resume.exit`
is <=1200 ms.

This is a **wall-specific experiment**, not a fix. It does *not*
disable the original wall draw, depth capture, UI-mask sidecar,
original scene color or original MainEffect. Mask-off frames will no
longer get the special 0.50 HD core alpha and wall-specific UI-shadow
suppression; opacity or cutouts may look different for about a second,
and that difference is the evidence being tested. Any two-copy frame
immediately re-enables the validated wall path. Normal gameplay after
the countdown remains unaffected.

Logs:
`GT_PAUSE WALL_AB RESUME=1 mode=BASELINE` versus
`GT_PAUSE WALL_AB RESUME=2 mode=MASK_OFF`;
sampled `GT_PAUSE WALL_AB resume=... mode=... useWall=... suppressed=...`.
If no `suppressed=1` appears in a test cycle, the eligible wall mask
never got suppressed, so that cycle is not an informative A/B test.

Test four CONTINUE cycles **without restarting the game**:
1. First baseline, with several Distorted walls visibly approaching.
2. Second MASK_OFF, repeat the same wall visibility and head motion.
3. Third baseline.
4. Fourth MASK_OFF.
If possible capture Quest recording as well as logcat so transient
cutout shifts can be compared.

```bat
adb logcat -c
adb logcat -v time -s GTPauseProbe:I GTDistortProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-wall-mask-ab.log
```

The original brightness-fallback A/B remains reverted; this new A/B
does **not** change the score-rank 'E' alpha/keying treatment. PR #3
remains DRAFT, do not merge until validated.

## Nov 4 — Resume-window ordering probe results (three CONTINUEs)

User supplied `gt-distorted-resume-window.log` from read-only build
`54120e9`. The three `PauseController::Resume.exit` events were at
03:33:19.501, 03:33:32.072, and 03:33:34.126. All 57 sampled
`GT_PAUSE VIEW` entries reported `available=0`: the queried
`unity_StereoMatrixVP[0/1]` uniforms are not readable from those HD wall
programs. **No per-eye pose or reprojection hypothesis was verified.**

Resume windows: first sampled wall-sidecar usage was about 1032 ms in
cycle 1, about 21 ms in cycle 2, and about 34 ms in cycle 3.
Two-copy depth compositing returned at ~1034 ms in each window.
In cycles 2 and 3, sampled composites consistently used
`copies=1 useWall=1` from ~21/34 ms to ~999/1023 ms.
E.g. cycle 2 at 03:33:32.102: depth copy 1 gen 3462 from scene
`100/520/519`; at 03:33:32.104 the HD wall mirrored
`program=67`, `instances=5`, `depthCopies=1`, same source
FBO/color `100/519`. Cycle 3 shows analogous 42-ms depth /
44-ms wall sequence with `instances=4`. At 03:33:35.157/158/160,
cycle 3 shows copy 1, then wall mirror, then copy 2 and final composite.

**Interpretation:** a HD wall sidecar can be generated after the first
depth snapshot even while the second snapshot is unavailable during
countdown; both share the correct source attachment IDs, so mismatched
FBO IDs and old GPU texture generations are not observed causes.
This is **correlation**, not direct proof that the mask and scene pixels
differ or that pose reprojection is wrong. The 1.2s probe samples
wall draws only every fourth composite; missing wall messages should
not be interpreted as an absent draw.

Next prudent experiment: use the now-grounded `Resume.exit` event to
build a strictly bounded, wall-only A/B comparison that does not change
UI, main depth validity, or non-wall brightness alpha. Consider
instrumenting actual wall-mask pixel/depth classifications with a tiny
GPU readback probe first (cautiously, because it can stall VR rendering)
or a shader-only diagnostic visualization. Do **not** restore the failed
brightness fallback, and don't merge PR #3 yet.

## Nov 4 — Phase-aligned first-1.2s depth/wall ordering probe

Read-only commit `54120e9` adds bounded `GTPauseProbe` records keyed to
`PauseController::Resume.exit`. Within the first 1,200 ms:
- `GT_PAUSE DEPTH`: completed GLES depth snapshot, its ordinal within
  the current MainEffect interval, framebuffer/color/depth IDs and generation.
- `GT_PAUSE WALL`: first eligible HD sidecar draw on selected frames,
  the source attachments, number of instances and copy count **at wall draw**.
- `GT_PAUSE WINDOW`: sampled final composite snapshot count, wall
  readiness, UI draw count, target and scene depth sources.
- `GT_PAUSE VIEW`: a small fingerprint of two GL
  `unity_StereoMatrixVP` uniform matrices from the wall shader when
  both elements exist; `available=0` when either is absent. These values
  are NOT the Quest compositor pose and cannot alone prove reprojection.
  Reading uniform values does not modify shader or GL draw state.

The probe is capped globally, samples wall first-draw on roughly every
fourth composite and logs depth copy 2 more often than copy 1. Missing
samples do not imply a pass was absent.

No changes to alpha decisions, depth copies, wall opacity, UI masks or
original renders. Use the last tested QMOD if the diagnostic changes frame
time noticeably. After CI success, test at least one pause/CONTINUE
without walls and two with overlapping HD walls:

```bat
adb logcat -c
adb logcat -v time -s GTPauseProbe:I GTDistortProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-distorted-resume-window.log
```

PR #3 remains DRAFT.

## Nov 4 — Real pause-hook trace, seven cycles (read-only test)

User confirmed the score-rank 'E' keying halo is gone after the brightness
A/B revert. They noticed a different pause feel with versus without walls.
Uploaded `gt-distorted-pause-phase.log` has **seven** Pause/Resume event
pairs in gameplay, with reliable `PauseController::Pause` and `Resume`
hook installation.

Events: first pause at 02:47:26.292, resumes 26.737; other resumes at
29.074, 31.009, 32.841, 45.553, 47.087, and 48.599.
`Resume.exit` occurs at the start of the countdown, **not** when
two-copy gameplay rendering returns.

Approximate sampled elapsed time from `Resume.exit` to first
`copies=2` composite:
1.045, 1.109, 1.045, 1.088, 1.166, 1.175, 1.096 seconds. The first
four cycles have no HD wall sidecar until the two-copy depth pass
returns. On the last three, `useWall=1` appears **before** the
two-copy return, at roughly 0.090, 0.088, and 0.023 seconds, with
`copies=1`. Thus **wall sidecar and one-copy pause/countdown depth do
coexist** during the last three cycles.

Across these captures the game source FBO/depth/color remains
100/494/493, compositor 114/493; `depthTargetMatch=1` throughout
the post-resume samples, and copied depth is usually 0–2 ms old. The
render thread continues at ~10–20ms frame intervals during pause.
Therefore the log favors **phase-specific depth content/occlusion or
view-space alignment** rather than a stale or mismatched attachment.
The exact root cause is not yet proven; the log measures no HMD pose
or actual depth pixel values.

Next safe probe: time-correlate *first wall sidecar mirror*, the depth
copy order, and per-eye scene/view matrices during the first ~1.2 sec
after Resume.exit. Identify whether the one-copy snapshot precedes
HUD/world geometry or uses frozen projection. Avoid brightness
fallback, preserve UI and wall logic, and keep PR #3 DRAFT.

## Nov 4 — PauseController phase marker probe (draft)

The failed early-depth/brightness A/B has been **reverted**. This build
introduces read-only `PauseController::Pause` and `Resume` hook markers:
`GT_PAUSE EVENT gen=... name=Pause.enter/Pause.exit/Resume.enter/Resume.exit`.
Whether `Resume` returns before the visual three-second countdown is
an open question: `Resume.exit state=0` means **the method returned**, not
that normal rendering has visually resumed. NDK compilation must first
validate these methods exist on Quest 1.45.3.

A cross-thread atomic event generation and monotonic timestamp are sampled
in the existing GLES `GTPauseProbe` frame trace, adding
`phase=`, `eventGen=`, `eventAgeMs=` and `depthTargetMatch=`.
All depth copies, alpha decisions, stereo walls and UI masks remain
**unchanged**. The trace logs new events even when the usual 1/8
composite sampling would otherwise omit the frame.

**Capture after NDK success:**

```bat
adb logcat -c
adb logcat -v time -s GTPauseProbe:I GTDistortProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-distorted-pause-phase.log
```

Record three pause/CONTINUE cycles with the same wall/HUD arrangement,
and note whether the moving cutouts begin while paused, during countdown,
or after resuming. This trace distinguishes logical pause events from
depth-copy changes, but **cannot directly measure head pose or GPU/Quest
compositor reprojection**. Do not promote PR #3 until headset validation.

## Nov 4 — Pause A/B headset result: reverted (UI rank edge and wall bypass)

The tester supplied `gt-distorted-pause-ab.log` and a 13-second Quest recording
(`com.beatgames.beatsaber-20261104-023120-0.mp4`). The brightness-fallback
A/B **did activate**: repeated `GT_PAUSE AB transition ... mode=FALLBACK`
logs and sampled `abFallback=1`. In the recording, a pause menu at the
beginning transitions into gameplay around 4 s; Distorted wall visuals appear
later. User reports keyed/artifacted outlining around the score-rank letter
'E' during CONTINUE, while the original displaced cutouts return after walls
enter view.

This fits two distinct limitations of the test:
- Brightness-derived alpha can misclassify antialiased HUD edges, making a
  visible halo/outline at rank 'E'. This is an inference from the observed
  image and algorithm, not direct per-pixel GL proof.
- The A/B deliberately required `!r.wallReady` to preserve HD wall depth
  occlusion, so **it is disabled when the HD sidecar is ready**. The log also
  shows `useWall=1` in wall-visible intervals. Consequently the experiment
  cannot repair the resume artifact while walls are active.

Do not keep the A/B heuristic: it was not an explicit pause-state detector,
may affect unrelated one-copy scenes, and cannot achieve the full goal.
Code reverted to the previous stable depth behavior in commit `828fb3b`;
`GTPauseProbe` read-only depth timing diagnostics remain. Preserve UI shadow
fix, instanced HD 0.50 walls, ordinary 0.75 walls. Next investigation should
identify actual pause/resume phases and the screen-space/projected depth
relationship in pause countdown, rather than globally substituting brightness
alpha. PR #3 remains DRAFT.

## GT #16 pause/CONTINUE A/B — early-depth fallback test (Nov 4)

Experimental commit `85ec4af` changes **only** the `uHaveDepth` uniform
used by the alpha reconstruction shader, for a narrowly detected sequence.
It does not modify GL scene depth, depth copies, wall shaders, wall masks,
UI masks, draw hooks, or material opacities.

**Trigger:** Distorted mode; valid size-matched depth snapshot from the
same scene color attachment as the MainEffect target; an observed >=2-copy
baseline for the same source; >=3 consecutive 1-copy MainEffect composites;
>=10 eligible UI mask draws this interval; and no pending HD wall sidecar.
When matched, set `uHaveDepth=0` for the final alpha-only pass, allowing
the existing brightness fallback while still retaining the UI sidecar.
Revert immediately when the condition ends. This is a heuristic chosen
from the submitted 3-reproduction log, **not** a reliable pause-state hook.
Menu or modcharts with similar draw counts may also trigger the test;
use the prior QMOD for rollback if visual regressions occur.

**Log:** `GTPauseProbe:I` shows `GT_PAUSE AB transition=... mode=FALLBACK`
and `mode=NORMAL`; sampled `GT_PAUSE frame` records `abFallback=0/1`.
If no `mode=FALLBACK` appears during CONTINUE, the test did not activate.
Record at least three pause/CONTINUE cycles, compare shadow movement to
the preceding build, verify UI clarity and notes, and send the log.
This only tests whether avoiding the *single early* depth snapshot helps;
it is not the final fix if the original countdown artifact is due to
headset reprojection or view-pose timing.

```bat
adb logcat -c
adb logcat -v time -s GTPauseProbe:I GTDistortProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-distorted-pause-ab.log
```

PR remains DRAFT; preserve the validated GT #14/15 behavior and GT #16
instanced wall + 0.50 HD opacity + UI-shadow correction.

## Nov 4 pause/CONTINUE trace — three reproducible one-copy windows

The user reproduced the shadow/cutout drift three times with the diagnostic-only
`GTPauseProbe` build (commit `daef387`) and supplied
`gt-distorted-pause-resume.log`.

During gameplay, three approximately one-second windows have **only one**
pre-invalidation scene-depth snapshot per MainEffect instead of the usual two:

- 02:02:16.154–17.043, sampled composite frames 1528–1608.
- 02:02:20.990–21.891, frames 1960–2040.
- 02:02:25.213–26.212, frames 2336–2424.

These are closely consistent with three pause/CONTINUE countdowns, but the
probe does **not** log the gameplay pause state directly, so exact lifecycle
boundaries remain unproven. All three windows retain the **same** source
depth FBO/texture/color (100/477/476) and MainEffect target (114/476).
Snapshot ages within those intervals stay in the low milliseconds (typically
1–2 ms, occasionally roughly 10–21 ms); the evidence does **not** establish
stale frame reuse.

Separate large gaps at 02:02:05.404, 02:02:13.627 and 02:02:28.976 coincide
with framebuffer/scene-source transitions. One transition temporarily treats
an older but dimension-matched depth snapshot as `hasDepth=1` even while
source color and target color differ. This is a separate source-validation
hazard, not demonstrated to explain the three in-game countdown shadows.

**Working hypothesis:** pause/CONTINUE changes the timing/number of Unity
depth invalidations and GT has only the earlier capture during the countdown;
a fresh early snapshot might not represent the final depth/alpha relationship
seen on screen. The three one-copy windows are correlation, not proof of
which draw or pose changes. Next: narrow A/B isolation of the single-copy
depth path during confirmed gameplay countdown, or add explicit pause-state
markers and the depth-copy pass stage. Preserve the validated instanced wall,
UI-shadow suppression, HD 0.50 and ordinary 0.75 behavior. Do not globally
disable depth or merge PR #3 yet.

# GT #16 — Distorted walls and compositor passthrough

**Stage:** independent HD-only stereo alpha/depth mask experiment after
three headset probes. The original fragment shader/color and scene depth
writes remain intact. GT #14's UI mask and GT #15's fixed ordinary-wall
opacity remain unchanged. The post-bloom alpha reconstruction now reads an
extra, isolated HD wall-core mask when the wall and scene depth match.

## Goal

Make `Walls: Distorted` (Beat Saber `ObstacleQuality::High`) usable with
SeeThrough on Quest 3: keep the wall's framed shape and a
translucent/filter-like distorted core, ideally with visible passthrough
beneath it instead of a black cutout. A physically correct refraction of
the *real camera image* is an aspirational, separately gated goal.

## Rendering constraint

The current `Custom/ScreenDisplacementHD` obstacle core shader performs
screen-space displacement against the *game's rendered scene*. Quest
passthrough is provided by a compositor layer after Unity finishes its
scene. Shader sampling of the Unity scene therefore cannot automatically
sample the live passthrough image. Fading the displaced black scene to
lower alpha might reveal the real room but does not actually refract its
pixels. A visual approximation could use a transparent coloured/noise/
normal-pattern **overlay** as a filter above passthrough, but that needs
an actual on-headset rendering experiment.

The existing **OVRPassthroughLayer API does not expose its composited
passthrough image as a shader texture**. However, Meta also provides a
**separate Passthrough Camera API** (Camera2, on Quest 3/3S, supported on
recent Horizon OS) that can return front-facing RGB camera frames *with
explicit camera permission*. This is not the compositor's reconstructed
eye-space passthrough image; accurate stereoscopic reprojection,
latency and alignment would be a separate advanced integration. The
current GT/SeeThrough implementation does not grant that permission
or establish such an image path. Do not request camera access in this
initial probe; pursue the lightweight compositor-safe filter first.

Meta docs: https://developers.meta.com/vr/documentation/unity/unity-passthrough/
and https://github.com/meta-quest/agentic-tools/blob/main/skills/hz-unity-passthrough-camera-access/SKILL.md

## Verified shader/material identities (previous GT #15 log)

- `ObstacleCoreHD` and `MultiplayerObstacleCoreHD` use
  `Custom/ScreenDisplacementHD`, material render queue **3003**.
- Frame shaders are `Custom/ParametricBoxFrameHD` / GT bloom equivalents.
- These **HD core** materials were explicitly excluded from the low/medium
  wall-core `0.75` treatment. Their GLES program uniform fingerprint,
  per-draw blending/alpha, and actual texture inputs have not yet been
  established in quality mode 2.

## Current diagnostic build

The code in this stacked draft branch:

1. Samples only the **named HD core Unity materials** when wall mode is
   `Distorted`; logs their shader, alpha-property availability, and
   candidate texture/distortion properties. No properties are edited.
2. Samples stereo scene GLES program signatures only in Distorted quality.
   One entry per program, maximum 96 per session. Logs active uniforms,
   depth test/write, blend factors, RGBA write mask and framebuffer target.
   Session-specific program/FBO IDs are *never* assumed stable.
3. Stops all additional GLES probing in Transparent and Textured modes,
   so the previous 0.75 ordinary-wall treatment is unaffected.

### Headset test

From GitHub Actions artifacts, install the diagnostic GT #16 QMOD. Enable
SeeThrough passthrough, GT bloom, and **Walls → Distorted**; run a map
containing ordinary high-quality walls with several seconds of wall visibility.
Collect the log from game startup through entering the level:

```bat
adb logcat -c
adb logcat -v time -s GTDistortProbe:I GraphicsTweaks:I GTAlphaHook:E GTUIMask:E > gt-distorted-wall-probe.log
```

Please also capture a short video of the walls (camera motion makes their
refraction effect more obvious). Avoid changing render resolution during
the first pass. Existing transparent/textured wall videos do **not**
substitute for a distorted-wall baseline.

Useful log markers:
- `GT_DISTORT material` — which HD Unity shader properties truly exist
- `GT_DISTORT program` — which linked GLES uniforms occur during
  the distortion pass, and whether those draws write depth or alpha
- `GTAlphaHook` — whether the depth reconstruction sees the frame

## First Quest probe result and bounded alpha experiment (2026-11-03)

The user tested the read-only GT #16 diagnostic build. The distorted walls
looked unchanged, as expected (that build did not modify the HD shader).
The captured `gt-distorted-wall-probe.log` confirms:

- `ObstacleCoreHD` and `MultiplayerObstacleCoreHD` both use
  `Custom/ScreenDisplacementHD` at queue 3003.
- **Their only detected shader material properties are `_TintColor` and
  `_MainTex`**; no `_Color` or `_AlphaMultiplier` was present.
- The ordinary UI mask still applies at normal resolution, and stereo depth
  reconstruction reports `depth=YES` after an initial fallback.
- The GPU inventory exposed large shaders with 400–1,050 active uniforms,
  but the original audit enumerated only the first 256 and did not
  definitively attribute a GLES program to the HD core. It does **not**
  establish whether the core ultimately writes alpha, or whether depth
  reconstruction forces it opaque.
- Unexpected side observation: `ObstacleCoreLW` and multiplayer LW
  report `_Color=false` and `_AlphaMultiplier=false`, so the existing
  ordinary-wall `0.75` material setter may not affect the LW core.
  Confirm this separately before treating LW and Textured alpha behavior
  as identical; do not change GT #15 in this experiment.

### Second headset experiment: HD `_TintColor.a = 0.75`

The current branch sets alpha to **0.75 on precisely the two
`Custom/ScreenDisplacementHD` core material names**, leaving their tint
RGB, `_MainTex`, HD frames, notes, and every other material unchanged.
The `GT_DISTORT HD alpha experiment` diagnostic logs original and new
`_TintColor.a` values. This tests whether the shader and compositor use
the advertised material alpha. It is **not** a confirmed fix, does not
sample passthrough, and may leave the black void unchanged.

The GLES probe additionally queries `glGetUniformLocation` for
`_TintColor`, `_MainTex`, `_GrabTexture`,
`_CameraOpaqueTexture`, `_ScreenTex` and `_DistortionTex`
for every one-shot stereo shader-program record. It does not rely on
the initial 256-entry uniform enumeration, and expands enumeration only
for programs that actually expose `_TintColor`. This should identify
the draw and its blend/depth state without huge per-program overhead.

**Headset retest:** see if `Walls → Distorted` has any alpha change;
capture both the original black cutout and a few seconds of movement
with the build containing this experiment. Reuse:

```bat
adb logcat -c
adb logcat -v time -s GTDistortProbe:I GraphicsTweaks:I GTAlphaHook:E GTUIMask:E > gt-distorted-wall-alpha-test.log
```

Interpretation:
- If `tintA=...->0.750` **and** the real room appears through the core,
  test both eyes and note occlusion; we may be able to preserve HD appearance.
- If `tintA` updates but the black core stays, an alpha-only material
  change cannot fix the shader or the post-bloom depth reconstruction.
  Analyze program `sig=tint1` with its blend/alpha/depth states.
- If no `sig=tint1` GPU program appears, the property may be optimized out,
  compiled as a uniform block, or drawn in another pass. Use RenderDoc
  to tie the HD material draw to a fragment shader before replacing it.

Keep this PR draft and do not change the user-approved low/medium wall
treatment based on this isolated HD experiment.

## Second Quest probe: material alpha updated; instanced HD shader discovered (2026-11-03)

The user uploaded `gt-distorted-wall-alpha-test.log` after testing the build
that writes `_TintColor.a = 0.75` on only the two HD core materials:

- `MultiplayerObstacleCoreHD`: `tintA=1.000->0.750`
- `ObstacleCoreHD`: `tintA=1.000->0.750`

This confirms a **Unity material-property update**, not its appearance on
screen or the actual shader output. The log alone does not establish whether
the wall became translucent.

The upgraded stereo program audit logged **72 distinct programs and no
`sig=tint1`**. This is because it queries the standalone name
`_TintColor`. A separate existing UI-family audit identifies an important
candidate, **program 85 in this particular run**, with uniforms named
`PropsArray[0]._TintColor`, `PropsArray[1]._TintColor`, etc. That is an
**instanced uniform array**, not a standalone uniform. Program IDs must not
be hardcoded for future sessions.

The corresponding `GT_DISTORT program #69` observation for that candidate:

- framebuffer **106**, stereo views **2**, `uniforms=403`
- `depthTest=1`, **`depthWrite=1`**
- **`blend=0`**; RGB and alpha both use `ONE/ZERO` (replacement
  rather than blending)
- `colorWrite=1111`
- `sig=tint0/main1/grab0/scene0/screen0/distortion0`

Taken together, this is a **strong candidate** for the HD wall-core pass,
but not a definitive material-to-program identity: RenderDoc's texture and
mesh inspection is needed. If it is the wall core, the draw writes both
depth and color without GPU blending. Even if its fragment output alpha
is 0.75, GT's final depth-snapshot reconstruction currently converts
non-far depth into **fully opaque alpha**; this could override the
intended compositor translucency.

**Next validation:** establish whether the user's actual HD wall look changed
with the second build; compare the above candidate draw in RenderDoc with
and without visible HD walls, inspecting its fragment shader, bound
`_MainTex`/screen-source samplers, color output alpha and depth writes.
Do not hardcode program 85 or disable depth tests globally. A targeted HD
core coverage/depth exception or replacement filter shader may be needed.
The main GT #14 UI coverage and the accepted GT #15 ordinary-wall handling
must stay untouched.

## Pause-to-resume visual clue (2026-11-03, 20:56 recording)

The user supplied a ~12.4-second Quest 3 recording of high-quality distorted
walls during paused gameplay and the short unpaused-before-song-resumes state.
The wall continues to display its red, bright-edged core, but portions near
its apparent silhouette show the real passthrough room instead of consistently
opaque wall color. The user reports that this corresponds to a depth image
that appears not to track the visible wall during the one-second resume delay.

**Strong hypothesis, not yet proven:** GT's existing alpha-reconstruction
shader computes `solid = depth < 0.999999 ? 1.0 : 0.0` and
`alpha = max(solid, scene.a)`. Thus, if the HD core outputs fractional
alpha (possibly affected by the successfully assigned `_TintColor.a=0.75`),
depth inside the wall forces the final alpha to **1.0**. When scene-depth
coverage is absent or visually displaced relative to the wall, the lower
`scene.a` could reveal passthrough. This could also explain why adjusting
`_TintColor.a` alone does not visibly fix the normal wall.

**Important lifecycle caveat:** `ReconstructAlpha()` resets
`resources.depthReady = false` after every MainEffect composite. The code
therefore does **not intentionally reuse** a previous snapshot across distinct
composites. A pause-time apparent freeze could instead mean the **source
scene/depth rendering is frozen**, that the compositor is reprojecting cached
content, or that the visible wall/color and depth snapshot are temporally
misaligned. The video is not a direct depth-buffer capture, and no
frame-aligned `GTAlphaHook` trace for the 20:56 recording was supplied.

**Next safe test:** correlate the pause/resume frames with depth-copy and
MainEffect counts. If the hypothesis holds, investigate a **wall-only
alpha/depth exclusion** matched by the verified HD shader/material draw,
rather than globally weakening depth-based opacity (which would regress
notes and opaque wall frames). A compositor-friendly HD core filter could
then keep its RGB/distortion pattern over live passthrough without claiming
physical camera refraction. Use RenderDoc to verify actual HD wall draw
identity, depth writes, color alpha, and any `PropsArray[]` instancing.
Do not modify scene depth globally or hardcode run-local GL program IDs.

## Third headset test — wall-only depth write exclusion (2026-11-03)

This is a **reversible proof of concept**, not the final game-rendering path.

### Why try it?

The 20:56 pause/resume video suggests the HD wall's coverage in the
post-MainEffect depth-to-alpha rule may be responsible for its black cutout:

```glsl
float solid = depth < 0.999999 ? 1.0 : 0.0;
alpha = max(solid, scene.a);
```

When the depth image no longer overlaps the visible wall, passthrough shows
through portions of the distortion. The prior log also confirmed both HD
materials accept `_TintColor.a=0.75`. It did **not** prove the actual HD
fragment output contains fractional alpha.

### Current implementation

On `Walls: Distorted` **with bloom alpha reconstruction enabled**, use the
existing GLES draw interceptors to identify a likely HD core **by shader
uniform names**, not by the run-local `program=85` ID. Specifically:

- active stereo shader program with `_MainTex` and BOTH
  `PropsArray[0]._TintColor` and `PropsArray[1]._TintColor`; no standalone
  `_AlphaMultiplier` or UI `_ClipRect`
- the headset-observed scene draw state: depth test + depth write enabled,
  blending **disabled**, full RGBA color-write mask
- stereo `GL_COLOR_ATTACHMENT0` with two views and texture-backed depth

Then wrap **only the original matched draw** with
`glDepthMask(GL_FALSE)`, restore its original depth-write state
immediately afterward, and leave the other GL state, source color output,
shader, texture, wall frames, UI, and note draws alone. Disabled when bloom
is off or wall quality is not Distorted. This means that the **wall-core
fragment shader still executes and still depth-tests**.

The log marker is:

```text
GTDistortProbe: GT_DISTORT HD core depth write OFF draw=... program=... fbo=...
```

The first few matches and every 1024th are logged. A first-time shader
fingerprint match is separately logged as `GT_DISTORT depth-exclusion
candidate`.

**Caveats:** this removes the core's write from the **original scene depth**,
not just the alpha-reconstruction mask. It may affect draw ordering and
occlusion of notes or other geometry, even though it does not modify their
own depth writes. A separate prepass might already write core depth and
make this test ineffective. Furthermore, if the core's shader outputs
`alpha=1`, removing core depth will NOT make it transparent, because
`alpha=max(solid,scene.a)` still keeps opaque source alpha.

### Retest

Install the latest successful GT #16 QMOD, keep SeeThrough passthrough and
GT Bloom enabled, choose `Walls: Distorted` and compare gameplay and the
pause/resume one-second state. Capture:

```bat
adb logcat -c
adb logcat -v time -s GTDistortProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-distorted-wall-depth-exclusion.log
```

Check that HD wall cores show room passthrough, that their outlines
are still opaque, that notes still occlude correctly (including notes
passing through/behind the wall), and that each eye matches. If the
rendered scene turns incorrect, roll back to the last diagnostic build.
If **no** `HD core depth write OFF` line appears, the shader or pass
fingerprint didn't match, and the experiment did not actually take effect.
Do not infer failure of the depth hypothesis from a no-match run.

Keep PR #3 DRAFT; do not merge this version without review and headset A/B.

## Eighth headset report and UI-shadow A/B experiment (2026-11-04)

The user installed the **successful instanced-hook** QMOD
(CI run 41743372257) and confirmed on-headset that **Distorted walls
now work properly even when several walls are visible**. The
`gt-distorted-instanced-hook.log` independently confirms:

- the `glDrawElementsInstanced` hook was installed successfully;
- stereo HD wall draws were actually mirrored with `instances=2`,
  `instances=3`, and later a sampled `instances=9`;
- the alpha compositor repeatedly reports `useWall=1 reason=0`
  for the active game stereo FBO, with **both one and two mirrored calls**.
- Desired HD wall opacity is **0.50**. The previously merged
  Transparent/Textured opacity is still **0.75**.

The user also supplied a roughly **12-second Quest recording** showing
live passthrough, a gameplay pause, CONTINUE, and resumed gameplay.
Two separate artifacts remain:

1. **Distorted UI "shadow":** a UI element behind the HD wall moves in
   distorted scene RGB, while its independent UI alpha/coverage sidecar
   remains at the *original* pixel. In the source shader, the final UI
   alpha union is performed **after** the wall-only `alpha=0.50`
   override, so it can turn the displaced-from original location opaque.
2. **Pause/CONTINUE cutouts:** the user observes that the residual
   depth/UI cutouts can **return to the direction they look toward**,
   and appear normal when head motion stops. This is consistent with a
   stale scene/depth/color frame being reprojected or differentially
   updated during pause/resume, but **not enough to diagnose which
   source or compositor is stale**. The recording does not directly
   expose depth texture contents; the code clears `depthReady` after
   each MainEffect, so it does not intentionally reuse an old mask
   across completed composites.

### Experimental UI shadow mitigation (only inside HD cores)

The final alpha GLSL now tracks `visibleHDWallCore`, set true **only**
when the independent HD wall depth passes the same test used for its
`0.50` opacity and isn't occluded by nearer real scene depth. The
`uUI` union is skipped **only in those pixels**. It remains unchanged
for all other scene pixels, opaque notes, ordinary Transparent/Textured
walls and menus.

This removes the *stationary original UI alpha silhouette* inside
HD walls without modifying the actual displaced scene RGB or globally
disabling GT #14's UI mask. This is **not** a physically correct
reprojection of the UI coverage field: some UI actually in front of
the wall might lose its full-opacity cutout if it doesn't write depth.
Therefore it is a **draft-only A/B headset experiment** and the user
must verify front/behind UI, both eyes, notes, and the original GT #14
menu/UI cases before acceptance.

Probe marker when both masks are active:

```text
GT_DISTORT UI shadow experiment ACTIVE: skip original UI coverage only at depth-confirmed HD wall core pixels
```

The pause/restart problem is **unchanged in this experiment** and
remains a separate follow-up. Do not weaken global depth handling
or GT #14 UI coverage for that problem without a frame-matched
diagnostic.

```bat
adb logcat -c
adb logcat -v time -s GTDistortProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-distorted-ui-shadow-test.log
```

Keep PR #3 DRAFT until the A/B is visually verified; the already
confirmed multi-wall instancing fix must be preserved.

## Seventh experiment — intercept the missing instanced HD wall draw (2026-11-04)

The user's RenderDoc capture of `two_wall.rdc` confirmed that the real
`Custom/ScreenDisplacementHD` core draw at **EID 1142** calls
`glDrawElementsInstanced(36, 2)`, with the original stereo scene
color/depth attachments bound and depth writes enabled. The existing GT #16
sidecar hooked only `glDrawArrays`, `glDrawElements`, and
`glDrawElementsBaseVertex`: **it did not intercept
`glDrawElementsInstanced`**. The earlier `useWall=1` logs therefore
could have reflected other instanced-tint-matching draws, not the actual
two-wall core pass. This is a concrete missing render path.

The new draft hooks `glDrawElementsInstanced` (resolving GLESv2 first,
falling back to GLESv3) and:

1. Calls the original with **unaltered count, index type, indices and
   instance count**.
2. Invokes the existing `MirrorHDWallDraw` for candidate HD shader/state
   draws, replaying the *same* `glDrawElementsInstanced` parameters into
   the separate stereo RGBA8+D24S8 mask.
3. Logs a bounded **`GT_DISTORT instanced wall mirrored total=...
   instances=... program=... sceneFBO=... maskDraws=...`** only after
   a successful mask replay. This disambiguates the new hook from
   noninstanced/other-shader candidate draws.
4. Leaves GT #16's wall-depth-vs-scene-depth alpha condition unchanged,
   with **Distorted `0.50` opacity**, while preserving GT #15
   Transparent/Textured `0.75`, GT #14 UI coverage, and original scene depth.

**Headset A/B:** using the same map as the one-wall and two-wall RenderDoc
captures, verify that the new marker appears with `instances=2` during
multi-wall rendering and that **all visible walls remain consistently
0.50 opaque**. Check notes/frames and both eyes. The user-reported
stationary UI-alpha "shadow" under distorted scene RGB is separate
and is **not** fixed by the instanced hook. Pause/resume cutouts are
also a separate follow-up.

```bat
adb logcat -c
adb logcat -v time -s GTDistortProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-distorted-instanced-hook.log
```

**Status:** not verified on the headset until a CI QMOD is installed.
The source draw is proven instanced, but the hook's actual impact on the
sidecar, alpha output, and performance still require headset validation.
Keep PR #3 DRAFT.

## Sixth headset result — 00:33 multi-wall variant and distorted-UI shadow (2026-11-04)

The user tested the **0.50 HD core** draft and supplied
`gt-distorted-multiwall.log`. Two independently observed problems remain:

1. Once **multiple Distorted walls** are simultaneously visible, they
   become **fully opaque** despite the desired 0.50 compositor opacity.
   A lone wall is more consistently translucent.
2. UI/combos *behind* a Distorted wall are displaced in RGB as expected,
   **but a stationary "shadow" or alpha silhouette remains** at their
   original screen-space coordinates.

### What the log proves — and what it does not

The draw-count transitions in the actual run are unusually clear:

| Time (11-04) | Composite | Matched wall draw calls | Last matched GL program | Sidecar accepted |
| --- | ---: | ---: | --- | --- |
| 00:33:10.449 | 2157 | 1 | 66 | Yes |
| 00:33:11.027 | 2208 | 2 | 66 | Yes |
| 00:33:11.681 | 2265 | 1 | 81 | Yes |
| 00:33:12.403 | 2328 | 2 | 66 | Yes |
| 00:33:12.682 | 2352 | 1 | 66 | Yes |

All five composites report `useWall=1 reason=0` and the **same**
scene source `FBO=100`, `color=457`, and wall/depth identities.
Those are per-run GL object IDs. They cannot be used to recognize
HD wall geometry in later sessions. A new instanced shader candidate,
`program=81` with **403 active uniforms**, was first observed at
00:33:11.023 (program 66 has 929). Both expose
`PropsArray[0]._TintColor`, `PropsArray[1]._TintColor`, and
`_MainTex`, but the fingerprint alone does NOT uniquely identify a
`ScreenDisplacementHD` wall material, nor does a "draw" mean one wall.

**Therefore the entire sidecar is not being rejected when the second
draw appears.** No per-pixel data shows if the wall-only depth is valid,
if it matches the snapshot scene depth or if variant 81 is contaminating
or masking the actual HD core coverage. Changing `alpha=0.50` or
the depth epsilon without measuring those values would be speculative.

### Why the UI shadow is a different rendering-order problem

The existing post-bloom alpha path unions UI coverage from its separate
screen-space UI sidecar at the **original UI location**. The
`ScreenDisplacementHD` wall shader displaces the **already rendered
scene RGB**, including UI/combos when they lie behind a wall. The UI
alpha/scene-depth silhouettes are not warped by the same displacement.
This explains the user's *distorted color plus undisplaced shadow*
observation as a plausible compositor-mask/scene-color mismatch.
A proper fix likely needs UI coverage to be warped with the same
distortion UV, or a draw-order separation that excludes UI from
displacement and draws it afterward. Global UI mask removal or depth
loosening could regress GT #14 and should not be used blindly.

### Proposed next validation (no rendering change in this result)

Capture a **one-wall and two-wall RenderDoc frame** on the same test map,
ideally while a HUD/combo element is seen behind the wall. Inspect:

- the exact fragment shader, input textures and depth/write states for
  the two matched instanced programs (run-local 66 and 81 here);
- the private two-eye `wallDepth` before `MainEffect`, and the copied
  real scene depth for the *same* eye and screen coordinate;
- whether private `wallDepth < 0.999999` and
  `sceneDepth >= wallDepth - 0.00001` hold on an opaque-looking region;
- where the UI sidecar alpha lives versus where the original displacement
  shader samples/moves UI RGB.

Keep HD opacity at **0.50**, ordinary wall opacity at **0.75**,
GT #14 UI mask behavior unchanged, and PR #3 **DRAFT**. No code
changes are justified by the present log alone.

## Fifth headset result — multi-wall opacity regression; HD-only 0.50 tuning

The user tested the **depth-only sidecar** (the previous fragment shader
changed the wall coverage test to use isolated wall depth rather than the
original displacement shader's framebuffer alpha) and reported a repeatable
pattern: **an existing Distorted wall turns opaque when a new wall spawns**.
The user requested **Distorted wall cores at 0.50 opacity**, while
Transparent and Textured cores must remain unchanged at 0.75.

The uploaded `gt-distorted-wall-depth-only.log` confirms:
- `GT_DISTORT alpha composite ... useWall=1 reason=0` occurs with
  **both 1 and 2 mirrored draws** in a composite. Of 60 bounded
  logged composites, 20 had `useWall=1` (14 one-draw, six two-draw).
- The same stereo game source FBO/color (run-local 100/457) was recorded
  while the wall sidecar was used; therefore the *whole* sidecar was not
  rejected on every multi-draw frame.
- Other samples report `useWall=0 reason=1` (no matched wall draw),
  plus isolated transitions with no ready depth or mismatched dimensions.
  These are bounded samples and cannot be tied to specific wall spawn
  frames without video timing / explicit frame diagnostic markers.
- `mirroredDraws` counts **GPU draw calls**, not wall objects. Instancing
  can draw several walls in one call. More mirrors do NOT prove which
  objects were submitted.
- We still have not validated pixel-level **wallDepth vs sceneDepth**
  when the second wall enters, nor proven that the matched instanced
  programs exclusively draw HD wall cores. Do not conclude the depth
  comparison is responsible without stronger evidence.

Current draft changes:
1. Fixed **HD/Distorted** fragment-alpha cap: `alpha = 0.50`.
2. Fixed only HD material `_TintColor.a = 0.50`.
   **GT #15 Transparent/Textured remain at 0.75**.
3. Added up to 80 bounded `GT_DISTORT wall draw-count transition`
   markers with previous/new mirrored draws, last matched shader program,
   mask eligibility, and both scene FBO/color identities. These avoid
   GPU `glReadPixels` and can correlate wall-submit changes to visuals.
4. Did **not** remove depth-aware note occlusion, force alpha globally,
   or change the normal scene depth buffer.

**Headset retest:** capture an overlap sequence with a wall already visible
and a second HD wall spawning; watch whether the original wall turns
opaque; log `GT_DISTORT wall draw-count transition` and
`GT_DISTORT alpha composite ... useWall`. The mask remains a draft
experiment; pause/restart cutouts are still tracked separately.

## Fourth headset result and fifth experiment — depth-only sidecar coverage

The 22:52 Quest 3 test of the first private wall sidecar **returned to the
original mostly opaque/red HD wall core**; unlike the earlier
`glDepthMask(GL_FALSE)` trial, it did *not* deliver stable passthrough
translucency. The pause/restart artifact remains a separate issue.

The log (`gt-distorted-wall-sidecar.log`) proves the routing got farther
than the appearance suggests:

- Private **RGBA8+D24S8 stereo wall mask allocated** at 1680×1760×2
  (~46 MiB, actual resolution in this run).
- The instanced HD shader candidates matched and draws were mirrored,
  including draws against the active stereo scene camera.
- The compositor logged **`useWall=1 reason=0` 19 times** (bounded
  sampling, not 19 total wall frames), with the same wall and depth scene
  source FBO and attachment as the final target.
- It also logged `useWall=0 reason=1` when no wall draw was present,
  which is expected outside wall-visible intervals. There were isolated
  no-depth and size-mismatch reasons during transitions.

**Suspected mistake in the first sidecar shader**: it required
`wallAlpha > 0.001`, and used `min(0.75, wallAlpha)`. The stock HD
displacement pass might write a zero (or unusable) framebuffer alpha while
rendering the wall's RGB. The private depth could correctly record wall
geometry, yet the fragment alpha check would skip all the pixels.

The follow-up changes **only the final sidecar condition**:

```glsl
float wallDepth = texelFetch(uWallDepth, pixel, 0).r;
if (wallDepth < 0.999999 && depth >= wallDepth - 0.00001)
    alpha = 0.75;
```

Thus **private wall depth itself**, not original HD fragment alpha, is
the coverage. Nearer real-scene geometry (note/frame) remains opaque,
and real gameplay depth and all color RGB remain intact. This is a
diagnostic A/B, not proof that original alpha was zero. If the wall
still stays opaque while the log says `useWall=1`, we need to inspect
**actual wall sidecar depth pixel values**, not keep guessing at shader
alpha.

This commit also rate-limits the `sidecar mirrored` log across all
frames rather than restarting its counter per MainEffect draw (which
previously emitted ~1500 repetitive lines).

**Keep DRAFT:** pause/restart sync, depth-vs-distorted-HUD alignment,
potential false-positive shader variants and GPU overhead remain.
Do not merge either sidecar version yet.

## Fourth experiment — independent stereo HD wall alpha/depth sidecar (2026-11-03)

This replaces the previous **scene-depth-write suppression** proof of concept.
The goal is to keep the original game depth/occlusion completely unchanged
while allowing a translucent HD wall core to remain visible over compositor
passthrough. The existing animated distortion RGB and HD frame are left alone.

### Rendering design

1. Always run the **original** HD draw with original Unity GL state.
2. For draws matching the previously validated instanced `_TintColor` shader
   fingerprint and stereo, depth-writing, blend-disabled scene state, **replay**
   the draw into a private `GL_RGBA8` two-eye alpha mask plus its **own**
   two-eye `GL_DEPTH24_STENCIL8` texture. The private depth is cleared to
   far each MainEffect interval and records the nearest rendered HD core.
   The original scene depth/stencil are never attached to this sidecar.
3. Preserve original vertex/fragment shader, uniforms and textures, culling,
   scissor and depth testing during the replay. Only write mask alpha, disable
   blending and stencil testing for isolation, and restore original GL state.
   This is an **extra full HD shader draw**, so it has a performance cost.
4. During the alpha-only post-MainEffect reconstruction, compare the isolated
   wall depth with the final real scene depth at each eye/pixel.
   When both a wall fragment and a depth match indicate the HD core is
   visible, use `min(0.75, wallFragmentAlpha)` in place of the normal
   depth-forced opacity. When a note/frame is nearer, preserve the genuine
   depth's fully opaque alpha. The existing UI-mask union still runs later.
5. Mask validity requires matching **source stereo FBO, color texture,
   dimensions and final depth-snapshot source**, so unrelated camera passes
   cannot contaminate each other. Clear wall readiness and source identity
   at every completed MainEffect, including pause/resume; never reuse an old
   core mask across composited scenes.
6. Failed or oversized allocation is rejected safely. Limit to
   **6,000,000 pixels per eye**; wall mask+depth storage costs about
   8 bytes/pixel/eye, roughly 65 MiB at 2016×2112×2. The UI sidecar
   remains a separate allocation.

### Log interpretation

- `GT_DISTORT stereo wall sidecar allocated`: mask + private depth allocated
- `GT_DISTORT sidecar mirrored=...`: at least one HD draw replayed
- `GT_DISTORT alpha composite ... useWall=1 reason=0`: the final compositor
  **actually used** the private wall alpha/depth mask
- `useWall=0 reason=1`: no eligible wall draw since last composite
- `reason=3`: no valid scene depth; cannot compare wall to notes
- `reason=6`: different wall scene camera/depth capture sources
- `reason=7`: wall color attachment differs from the MainEffect target

When `useWall=0`, the old depth-assisted alpha behavior is retained.
No global fallback tries to make depth opaque geometry translucent.

### Required Quest validation

With SeeThrough, GT Bloom and `Walls: Distorted`, compare wall appearance
at spawn, near end duration, as the wall passes the player, and during
pause/restart countdown. In particular: note occlusion, combo/HUD through
warped RGB, full outlines, left/right eye, frame time, and any GL errors.

```bat
adb logcat -c
adb logcat -v time -s GTDistortProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-distorted-wall-sidecar.log
```

**Known limitation:** the game shader still displaces its sampled scene
RGB, not live passthrough. The alpha mask is based on wall geometry/depth,
not a warped passthrough texture. Combo/HUD RGB/depth mismatch is likely
to require a separate shader or rendering-order change. The pause/restart
depth-freeze could originate in Unity's scene rendering and is not claimed
fixed by this sidecar.

**Status: DRAFT** pending first working on-headset capture. Never merge on
CI success alone; validate visuals and GPU cost.

## Third headset result — 22:10 recording, selective depth exclusion (2026-11-03)

The user tested the depth-write exclusion build (CI run 41716895964)
and supplied `gt-distorted-wall-depth-exclusion.log` plus a ~16.8-second
Quest passthrough recording.

### Verified in the log

- `GT_DISTORT depth-exclusion candidate` matched **three** GLES programs,
  **65** (1185 uniforms), **66** (929), and **81** (403); these IDs are
  *session-local* and must never be used as permanent shader identities.
- The suppression branch **did execute**. It logged draws 1 through 8,
  then its 1024th and 2048th suppressed draw. This does **not** prove
  all affected draws are exclusively the HD wall core.
- The suppressed shader passes occurred on stereo **FBO 62**, then after
  a scene/render-target transition on **FBO 99**. An intermediate
  **FBO 84** also appeared in the inventory.
- The depth-copy hook separately logged **other-depth-source rejection**
  (e.g. FBO 62 while FBO 10 was pending; FBO 99 while FBO 84 was pending).
  These demonstrate multiple active stereo render targets but **do not**
  prove a wrong depth copy was used for the final MainEffect. Both source
  attribution and frame alignment require inspection.
- Both `Custom/ScreenDisplacementHD` core materials again accepted the
  fixed `_TintColor.a=0.75`; alpha output at the final compositor is
  still not directly measured.

### Visible behavior and user observations

- HD wall interiors sometimes show the Quest room and animated red
  distortion/filter texture together; the existing wall outlines
  remain visually distinct.
- The wall switches between opaque and translucent when reaching its
  end duration and/or shortly before passing the player, rather than
  maintaining stable translucency.
- A game-world/HUD combo graphic can be spatially mismatched against
  its depth-derived cutout when seen through the distortion texture.
  Screen-space displacement can move *sampled RGB* without moving the
  original scene depth/alpha silhouette, so the mismatch is plausible.
  It is **not yet proven** which draw/pass causes the specific offset.
- The pause/restart one-second countdown still causes apparent stale
  depth coverage/cutouts. The video is not a direct depth readback.
  The snapshot code clears `depthReady` after each MainEffect draw;
  whether Unity freezes source rendering, the scene target changes or
  something is genuinely temporally mismatched still needs verification.
- The actual passthrough feed is **not physically refracted**, only a
  graphical distortion/filter appearance is visible. The user finds
  this acceptable if actual camera refraction is impractical.

### Decision for the next implementation

Do **not** promote the current depth-write suppression to production.
Although the wall can look interesting, disabling *game-scene* depth
writes risks losing proper occlusion and creates interactions with
other draws. The instanced-uniform fingerprint and depth/blend guards
are evidence, not a unique shader/material identification.

The more robust target is to **preserve normal scene depth** and
construct a separate per-eye HD wall-core coverage/alpha signal for
the post-MainEffect compositor, akin to the already-merged UI mask,
but separate from it. The compositor could preserve opaque depth for
notes/frames and use the HD wall's fractional alpha only at verified
visible wall-core pixels. Wall-vs-note overlap needs depth-aware
classification, not a global depth exception. The main obstacle is
identifying the HD source draw, obtaining the correct mask/occlusion
semantics, and keeping GPU overhead acceptable. A cheap, read-only
frame-alignment probe may be needed first.

After this is stable, separately investigate pause/restart snapshot
synchronization and mask/FBO attribution. If a clean live-passthrough
filter can be preserved, drop the goal of actual refraction of camera
frames rather than using the high-latency Passthrough Camera API.

Keep PR #3 DRAFT. This recording validates an experimental hypothesis,
not the final effect or a fix for pause/resume.

## Implementation decision after the first capture

- If the existing HD shader already writes useful varying alpha and a
  modifiable tint/noise pattern, try a tightly scoped alpha/material
  experiment on **only** the HD core while preserving original outlines.
- If it writes solid alpha or only displaced scene RGB, build a dedicated
  transparent filter pass or shader replacement rather than weakening
  the global GT #14 depth/alpha path.
- Confirm in both eyes, compare scene-black vs live-passthrough
  background, and test note occlusion and GPU overhead.
- True live-camera refraction would need an explicit Passthrough Camera
  API input with user camera permission and reprojection/alignment. It is
  **not** available from the current passthrough compositor-layer sample.

## Branch/PR relationship

GT #15 was merged into `main` in PR #2. GitHub's current three-dot
comparison for PR #3 contains **only GT #16 changes** (seven files), so
there is no need to rebase or rewrite the working experimental branch.
PR #3 must remain DRAFT until a distortion filter/alpha fix is implemented
and visually verified.
