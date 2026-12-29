# Passthrough + bloom: separate UI coverage mask experiment (GT #14)

**Scope:** Bloom-ON UI opacity only. Wall shaders and bloom-OFF depth are out of scope.
The UI-coverage pass is now automatic when GT Bloom is active. Tested on Quest 3; additional performance and compatibility review is still appropriate.

## What RenderDoc established

With GraphicsTweaks' previous material override, a `Custom/CustomUI` draw
changed from alpha blend `Zero / OneMinusSrcAlpha` to
`One / OneMinusSrcAlpha`. The new coverage made the UI more visible through
passthrough, but the generated `_MainEffectBloomTexture` gained UI-shaped
glow. Bloom prefilter uses scene alpha as part of its glow control.
TextMeshPro also uses zero-alpha UI blend states and needs separate treatment.

## New experiment

There is **no separate passthrough UI-mask toggle**. Coverage is enabled automatically whenever GT's **Bloom** setting is enabled and `BloomQuality > 0` (the active MainEffect path). It stops when bloom is disabled. It does **not** change any UI material or
the real scene framebuffer's blending.

The GLES hooks mirror strictly fingerprinted **TextMeshPro distance-field text**
and **Unity UI default-family** draw calls, plus **CustomUI-compatible clipped
draws** with the original zero-alpha blend state, into a separate 2-layer
RGBA8 UI mask.
The Unity UI fingerprint requires `_ClipRect`, `_UIMaskSoftnessX`,
`_UIMaskSoftnessY`, `_TextureSampleAdd`, `_UIVertexColorAlwaysGammaSpace`,
and `_MainTex`. The TMP fingerprint requires `_FaceColor`, `_GradientScale`,
`_OutlineWidth`, `_ScaleRatioA`, `_ClipRect`, and `_MainTex`. It uses the original UI shader, vertex buffers,
textures, depth/stencil attachments, scissor and clipping, but writes only
coverage alpha using `One / OneMinusSrcAlpha`. The source scene remains
untouched for bloom extraction. GT's existing post-MainEffect alpha
reconstruction then unions this separate UI coverage with its normal alpha
mask in an **alpha-only** fullscreen pass.

The mask is cleared per composite and reused, not allocated on every draw.
It only runs for properly matched, full-size stereo OVR multiview render
targets, so unsupported rendering paths fall back rather than rewriting
the scene or the UI. Requires `GL_OVR_multiview2`.

**Performance cost:** UI geometry is replayed once, and one extra full-size
stereo texture is allocated. GPU load, driver compatibility, stencil
correctness and stereo consistency must be checked on the headset.

### Resolution changes (GT #14)

GT provides separate **Menu Resolution** and **Game Resolution** controls.
Both slider setters call `VRRenderingParamsSetup::Reload()`, which applies
the scene's URP `m_RenderScale`. The UI-mask path now observes
changes to the *applied* render scale or scene via a cheap atomic generation
counter, invalidates only its cached mask metadata, and lazily queries
the real framebuffer texture dimensions **on the next UI draw**. A matching
framebuffer + color attachment + mip level reuses cached dimensions across
frames; only a new target or generation change needs `glGetTexLevelParameteriv`.
It does not perform texture allocation or GL calls from the settings/UI thread.

This is distinct from a **within-frame framebuffer switch**. The logs show
both `1680x1760x2` and `2018x2114x2` targets in the same session;
that is not evidence of the user moving the resolution slider.
Multiple active FBOs can have different dimensions even when render scale
is constant. We still must match the actual source texture/size to each
MainEffect target before sampling; a single scale-change notification
cannot fix a mask captured for the wrong camera target.

### Resolution-extremes investigation — GT #14 (2026-11-03)

The user confirmed the separate post-bloom UI mask fixes menu opacity at
normal render scale, but observed the old transparency behavior again below
roughly 0.9× and above 1.5×. In their video the resolution slider is moved
through 0.5×, 0.6×, 0.7×, 1.0× and 1.5×. These are observations, not yet an
exact failure boundary for the driver or every camera target.

**Root-cause candidate verified in source:** `PrepareUIMask()` previously
reused the **depth-snapshot** eligibility limits: minimum width/height
1000 and maximum 6,000,000 pixels per eye. For a roughly 1680×1760
per-eye camera target this excludes 0.5× by the minimum dimension and
1.5× by its pixel budget.

The bounds experiment now has *independent* UI-mask limits:
`kMinUIMaskDimension = 256` and
`kMaxUIMaskPixelsPerEye = 12,000,000`, which is at most ~96 MB decimal
(or ~92 MiB) for the stereo RGBA8 UI mask. The **existing 6M-pixel depth
snapshot cap is unchanged**; if high scales exceed that, reconstruction may
use its fallback but the separate UI coverage can still apply. Actual
`GL_MAX_TEXTURE_SIZE` and `GL_MAX_ARRAY_TEXTURE_LAYERS` are checked
only when a new UI-mask allocation is necessary, and the resulting
allocated width/height/layer count is validated before marking it usable.
Failed allocations are not retried until a render-scale or scene change.
The allocation path also correctly restores `GL_ACTIVE_TEXTURE` even
when texture dimensions came from the cache.

New log messages:
- `UI_MASK size rejected reason=minimum-or-layer-count`
- `UI_MASK size rejected reason=ui-memory-budget`
- `UI_MASK size rejected reason=driver-texture-limit`
- `UI_MASK storage failed`
- `UI_MASK allocated stereo RGBA8 ...`

**Validation:** use the same popup/GT settings with Bloom + SeeThrough
passthrough + UI mask ON. Check at e.g. 0.5×, 0.7×, 1.0×, 1.5× and 1.7×,
returning to 1.0× between extremes. Observe both eyes, aliasing,
performance, UI opacity, and `UI_MASK composite ... apply=1`. A
`mask-size-mismatch` in the transition frame may be due to the still
single-source FBO routing; separate it from the size/budget rejection.
Do not assume values outside the mask's stated budget or hardware
limits are supported without additional testing.

## Quest testing

1. Install this branch's QMOD with SeeThrough 0.4.0. Leave GT's restored-bloom shader setting unchanged for a controlled comparison.
2. Enable menu passthrough in SeeThrough, and enable Bloom with an active MainEffect quality setting in GT. UI coverage now starts **automatically**.
3. Compare black popup text, buttons, and panels for opacity, fractional alpha, stencil/clipping, and unwanted bloom.
4. Observe both eyes. Rotate/move the head: watch for offset/duplicate UI, ghosting, occlusion failures or frame-rate regressions.
5. Disable GT Bloom to confirm the extra UI coverage pass turns off; re-enable Bloom to restore it.
6. Repeat gameplay with a pause menu open (and later with UI/HUD in-game). GridEnvironment can be a useful reference, but universal backing panels are **SeeThrough's** responsibility and are not included here.

## Diagnostic log

`GTUIMask` is the logcat tag for GLES-side events:

- `UI_MASK glDrawElementsBaseVertex hook installed` (critical for most UI)
- `UI_MASK recognized GL program=... family=TextMeshPro/UnityUI` — uniform fingerprint matched
- `UI_MASK CustomUI-compatible draw program=... activeProps=[...]` — a candidate with
  `_MainTex`, `_ClipRect`, and precisely the original
  `RGB: One/OneMinusSrcAlpha; Alpha: Zero/OneMinusSrcAlpha` blend state
  was mirrored. This is a **compatibility signature**, not proof that a
  specific program is exclusively Beat Saber's `Custom/CustomUI`.
- `UI_MASK captured first draw: ...` — a UI draw was replayed into the mask
- `UI_MASK post-MainEffect coverage combined: N draws ...` — alpha consumed
- `UI_MASK skip reason=...` — a candidate UI draw failed full-size stereo-FBO validation
- `sidecar framebuffer incomplete` or `entrypoint missing` — fallback path

The standard GT logging stream also contains `UI_MASK ... ON/OFF` when the active GT Bloom settings change.

Windows CMD:
```bat
adb logcat -d -v time | findstr /C:"GTUIMask" /C:"UI_MASK" /C:"GTAlphaHook" > gt-ui-mask.log
```

We established via actual Quest logs that **GL program object labels are
empty**; recognition no longer relies on them. Numeric program IDs such as
21/72/78 were observed only as diagnostics and are *not* hard-coded.
The first headset validation of the updated fingerprint path is pending.

If recognition occurs but UI is still absent, check the alpha actually
emitted by the TextMeshPro shader: the second pass cannot restore coverage
if the shader itself outputs zero alpha, and would need a separate glyph
coverage shader or a more specialized draw replay.

### MainEffect routing diagnostics (after the two RenderDoc captures)

The main UI-alpha shader draws in `abc.rdc` and `cbaaa.rdc` have
`uHaveUI = 0`, despite other frames reporting successful masked composites.
We need to distinguish a missing UI draw from a captured UI mask that belongs
to a different camera/target. The code still uses **one pending UI mask**
and **does not rescale or reroute** between camera framebuffers.

The `GTUIMask` tag now prints a bounded
`UI_MASK composite #... reason=... apply=... ` diagnostic:

- First 12 composites, up to 20 reason changes, and once per 240 composites
  while the experiment is enabled (avoids unbounded per-frame logs)
- `no-eligible-ui-draws`: none of the recognized UnityUI/TextMeshPro
  programs executed since the previous MainEffect
- `all-candidates-rejected`: recognized programs did execute, but no
  source could be captured into a complete suitable sidecar
- `mask-size-mismatch`: a mask was captured but its resolution differs
  from the final MainEffect target
- `used-same-color-attachment`: a mask is sampled from a framebuffer whose
  color texture name matches the MainEffect target color texture
- `used-other-color-attachment`: a mask is sampled, but its color texture
  identifier differs; **not proof of a bug**, since camera copies may use
  different textures. This distinction is diagnostic only.

Field names: `targetFBO` / `targetColor` / `targetSize` identify the
MainEffect output; `blitSource` identifies its copy-color input;
`maskFBO` / `maskColor` / `maskSize` identify the pending mask's
original camera framebuffer; `eligible` / `rejected` /
`otherSource` count matches, rejected capture attempts, and attempts
on incompatible framebuffers; `lastCandidate` and `lastRejected`
show the last observed FBO, color texture, and dimensions; `scaleGen`
identifies the most recently applied resolution cache generation.

These are **event/source identity diagnostics**, not GPU readback of
actual mask alpha. A log reading `apply=1` means the shader samples the
sidecar, not that its pixels provide useful UI coverage.


### Follow-up: why was CustomUI not detected?

The first headset log from the guarded CustomUI compatibility build
(`gt-custom-ui.log`, 2026-11-03) contains **no**
`CustomUI-compatible draw` entries. The existing UnityUI program 19
and TMP 25/72/78 work, including a 15-draw, `2018x2114x2`
`used-same-color-attachment` composite in GT Advanced Settings.
The additional shader family is **not yet confirmed** to contribute.

The next *diagnostic-only* build logs bounded
`UI_MASK excluded program probe=...` records for distinct programs
whose active uniforms include `_MainTex`, `_ClipRect`,
`_StencilComp`, or `_BlendSrcFactorA`, and up to two samples of
`CustomUICompatible` programs. Each record includes the actual
per-draw GL blend factors/equations, a limited active uniform list,
and source FBO. There is **no change** to which programs enter the
UI mask: this is to distinguish an optimized-out uniform from a blend
state mismatch or an unrelated program.

### 18:05 Quest probe — partial-family exclusions (2026-11-03)

The uploaded `gt-custom-ui-probe.log` finally isolated the first CustomUI
compatibility matcher failure. The following **per-run only** program IDs
have `_MainTex=1`, `_ClipRect=1`, and the exact observed per-draw
RGB `ONE/ONE_MINUS_SRC_ALPHA` + alpha `ZERO/ONE_MINUS_SRC_ALPHA`
blend state, yet were previously classified as `Other`:

- Program 24 (48 active uniforms), 26 (54), and 27 (52), FBO 10
- A later program 76 at FBO 84 has the clip/texture anchors but uses
  `RGB=ONE/ONE`, so it **fails** the stricter blend check and remains
  excluded by the mask even though its alpha blend matches.

The specific shader identity for 24/26/27 is **not proven**; they may be
partial TextMeshPro/UI variants. The previous candidate predicate
mistakenly excluded *all* shaders containing certain TMP/UI uniform
names, even if they lacked the complete known TMP/UI signature.

Follow-up commit `3682620` removes only those partial-family uniform
exclusions. A draw is now a `CustomUICompatible` candidate when its
active linked program exposes `_MainTex` and `_ClipRect` but is not
already identified by the *full* TMP or UnityUI signature. It must
still pass the exact blend-state check **on the draw** and stereo-FBO
validation before mirroring. The log prints useful marker flags
(`face`, `gradient`, `scaleRatio`, `outline`, `softX`,
`texAdd`, `gamma`, `baseBoost`) to help disambiguate which variant
matched. No hardcoded numeric IDs, changes to original blending,
or multi-framebuffer routing changes.

This is an experimental compatibility expansion, not finished
`Custom/CustomUI` identification. Headset visual and log verification
is still required.

### GT #14 CustomUI-compatible activation test

The older `menu_ui_on.rdc` EID 960 shows the `Custom/CustomUI` draw
with `_MainTex`, a `_ClipRect` uniform, and the original UI alpha blend
factors. Unlike the non-glowing TMP and stock UI families, these two
uniforms alone are too broad, so the new fallback requires the exact
**per-draw** blend state too. It excludes already recognized TMP/stock
UI families. It **never modifies** the original UI material's RGB/alpha
blend factors or the pre-bloom scene. The sidecar is automatically active when GT Bloom's MainEffect is enabled.

Suggested A/B: open GT Advanced Settings and a UI tooltip with bloom and
SeeThrough passthrough ON; compare the rendered UI with bloom enabled and disabled, and verify black text/panels, both-eye alignment and lack of new glow. Capture logcat with
`GTUIMask` to check `CustomUI-compatible draw` and the periodic
`UI_MASK composite` reason. Inspect `_MainEffectBloomTexture` only if
UI-shaped bloom returns.

## Known limitations

- **`Custom/CustomUI` matching remains a guarded compatibility heuristic**. RenderDoc confirms its
  `_MainTex`, `_ClipRect`, and zero-alpha blend state, but these are not a
  unique shader identifier. The compatibility path *only* activates when
  all of these match on a draw and the stereo FBO validation succeeds.
  Check `CustomUI-compatible draw` logs against an actual RenderDoc UI
  draw before broadening the fingerprint further. Some legitimate variants
  may use different blend states and remain uncaptured.
- Does not capture every UI shader family. Some clipping/masking UI may
  require additional support.
- Does not fix wall transparency or the bloom-OFF depth branch.
- Framebuffer multiview and depth/stencil attachment compatibility can vary.
  Incompatible targets are deliberately skipped.
- This is GPU rendering interception; test for GPU stalls/crashes before
  merging into `main`.
- No need to debug RenderDoc Slice 1's apparent garbage for this first
  mask experiment; first verify real stereo output on-device.
