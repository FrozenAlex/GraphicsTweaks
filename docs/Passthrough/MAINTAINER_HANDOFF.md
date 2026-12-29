# GraphicsTweaks maintainer handoff — post-v0.2.0 passthrough work

**Prepared:** 2026-11-07. **Status:** handoff / no further changes promised.
**Code snapshot documented:** [AmeliaGL0w0/gt `main` at `06db75a81e1be83d08a98aeaa97869c1fca1a711`](https://github.com/AmeliaGL0w0/gt/commit/06db75a81e1be83d08a98aeaa97869c1fca1a711) (the merge of [PR #4](https://github.com/AmeliaGL0w0/gt/pull/4)).
**Latest public baseline:** [FrozenAlex/GraphicsTweaks v0.2.0](https://github.com/FrozenAlex/GraphicsTweaks/releases/tag/v0.2.0), published 2026-10-19, explicitly for Beat Saber **1.45.3**. This fork has no published GitHub release at the time of this handoff. **Do not confuse upstream release tag `v0.2.0` with the `qpm.json` `info.version`, which still reads `0.1.14` on both upstream and this fork.** Do not distribute this fork as a new published release without reviewing/bumping its metadata and release process.

This is the end-of-work state, written to let another contributor build, understand, debug, and port the code without depending on private chat history. Development between the public baseline and the snapshot involved many intermediate experiments and reversals. The **current source** is authoritative; linked chronological investigation documents describe evidence and abandoned approaches, not instructions to re-enable everything.

## 1. Short version: what changed, why it exists

Upstream v0.2.0 already had Quest graphics controls and its restored-bloom shader replacement system. This fork's post-release work makes that renderer cooperate with **SeeThrough** (native Quest passthrough, library `libtransparency.so`), especially when Unity's normal **color alpha** does not represent visible notes, sabers, HUD, and walls correctly.

The main new behavior:

1. **Bloom ON**: capture scene depth and separate UI/HD-wall coverage, reconstruct the missing output alpha, and—when a *verified, source-patched* MainEffect shader is available—**fuse that reconstruction into the game's existing full-screen MainEffect draw**. Preserve the game's original bloom/tonemap **RGB** calculation. When the shader is cached/unpatched or strict GLES checks fail, use the previously validated extra alpha-composite fallback.
2. **Bloom OFF**: there is **no MainEffect draw** to hook. Observe the real URP scene-depth invalidation, R32F CopyDepth, and final full-resolution stereo CoreBlit. Request the game's own R32 depth copy when necessary. Validate a matching frame/texture/FBO epoch and either fuse final CoreBlit RGB with reconstructed alpha or perform an independent post-blit, **alpha-only GL_MAX** repair. Do not substitute stale depth, write RGB in the overlay, or promote the XR occlusion mesh around the lenses.
3. **Walls/UI**: normal and textured obstacle cores get a fixed, tested alpha factor; HD/distorted obstacles use separately mirrored stereo wall geometry/depth so they can stay translucent without turning notes or UI into opaque shadows. UI coverage is separately captured for both bloom modes. Includes instanced multi-wall handling and pause/resume state corrections.
4. **Lifecycle/safety**: the renderer is gated by the **actual SeeThrough current-scene passthrough state**, not just a user config toggle. Scene reinitialization, Bloom transitions, passthrough transitions, resolution changes, and framebuffer/texture identity changes invalidate stale metadata. All Unity-facing settings/camera calls stay off the GLES render thread.
5. **Research infrastructure**: optional AA 2x/4x experiments, shader-cache fingerprints, diagnostic probes, and opt-in GPU timestamps remain in the tree, but **the AA-only experimental fixes are OFF by default**. They must not be mistaken for proven shipping behavior.

**Last user acceptance:** all **16/16** RC visual, transition, and stability/performance checklist items passed on the user's Quest 3. The exact prior regression—No Fail disabled, fail just before the end of a ~3-second level, automatic restart, game scene disappearing until relaunch—was also reported fixed. This is user-observed acceptance of the tested configuration, **not** an automated proof for every device, future game version, AA mode, or mod combination.

## 2. Exact public-release-to-main source scope

Source trees were compared by **Git blob SHA** for [upstream `v0.2.0`](https://github.com/FrozenAlex/GraphicsTweaks/tree/v0.2.0) and this fork's `main` snapshot. This is a **cross-repository file-content comparison**, not a claim that the two Git commit histories have a common merge base: the normal cross-repo commit comparison was unavailable.

- Upstream public release: **295 files**. Fork snapshot: **328 files**.
- **33 new files; 10 modified existing files; zero deleted files; 285 identical files.** The unchanged files include original shader bundles, much of the UI/Build machinery, and the ordinary graphics settings.
- A merge of this fork's [PR #4](https://github.com/AmeliaGL0w0/gt/pull/4) completed on 2026-11-07; its original experimental branch was fast-forwarded to the validated release-candidate head before merging. Historical notes may still say “draft” or “not tested” because they were written *during* experimentation.
- Do not infer from the giant experimental commit count that every prototype is still enabled. See the feature-state table below.

### Changed existing files (all ten)

| File | Difference from upstream public release |
| --- | --- |
| `.github/workflows/main.yml` | CI narrowed to manual `workflow_dispatch` and pushes to `main` / `release/bloom-fusion-rc`; per-ref cancellation; artifact uploads retained. Historical branch comments in this file predate the merge. |
| `CMakeLists.txt` | GLESv3/EGL integration already part of this graphics work; new optional `GRAPHICSTWEAKS_GPU_PROFILING` switch (OFF by default), alongside existing shader diagnostic options. |
| `assets/AdvancedSettingsView.bsml` | Advanced UI now exposes **Experimental Anti Aliasing-only fixes for passthrough**, with an explicit warning; restored-bloom shaders option remains. |
| `include/GraphicsTweaksConfig.hpp` | `ExperimentalAAOnlyFixes` default false; opt-in, exact-target shader-cache testing fields (`TestR...` and `TestU...`). Historical performance ablation controls were removed after final path validation. |
| `include/UI/AdvancedSettingsView.hpp` | BSML property for experimental AA-only toggle. |
| `src/RestoredBloom/ShaderReplacement.cpp` | Reapplies wall opacity after material/shader replacement; supports wall diagnostics. Existing 14 bundle replacements remain the base implementation, not all newly introduced by this fork. |
| `src/hooks/VRRenderingParamsSetup.cpp` | Reapply configured URP scale and invalidate UI / Bloom-OFF scene generation on every new scene, including same-settings Game→Game auto-restart. |
| `src/main.cpp` | Depth request policy, SeeThrough callback, current AA/displacement routing, GLES renderer hook initialization, pause diagnostics, and state refresh on settings changes. |
| `src/ui/AdvancedSettingsView.cpp` | Read/write AA-only opt-in and propagate it; communicate restart requirement for shader-cache variants. |
| `src/ui/SettingsView.cpp` | Update the active distorted-wall classification when Wall Quality changes. |

### All new implementation files (all 28)

| Path (under `src/RestoredBloom/` unless noted) | Role / operational status |
| --- | --- |
| `MainEffectAlpha.cpp` | Central GLES interception, Bloom-ON fallback alpha reconstruction, stereo UI and HD-wall capture, shader/cache hooks, per-frame metadata, and optional diagnostics. **Production-critical**. |
| `BloomOnMainEffectFusion.cpp` / `BloomOnMainEffectFusion.hpp` | Strict, source-only patch of a verified Unity MainEffect fragment shader; preserve original RGB and replace alpha inside the same draw. Fallback if unavailable. |
| `BloomOffDepthAudit.cpp` / `BloomOffDepthAudit.hpp` | Bloom-OFF depth/scene epoch matching, CopyDepth/CoreBlit recognition, final-output gates, and restart invalidation. **Production-critical despite “Audit” name**. |
| `BloomOffAlphaExperiment.cpp` / `BloomOffAlphaExperiment.hpp` | Validated Bloom-OFF alpha-only fallback, scene-depth/UI/HD decision; **automatic** under live eligibility, despite “Experiment” name. |
| `BloomOffFusedBlit.cpp` / `BloomOffFusedBlit.hpp` | Optimized Bloom-OFF replacement of eligible XR CoreBlit, combining original scene RGB with reconstructed alpha in one stereo presentation. Guarded fallback. |
| `BloomOffUICoverageBridge.hpp` | Safe interface for retrieving/consuming per-frame Bloom-OFF UI coverage from `MainEffectAlpha`. |
| `BloomOffHDWallBridge.hpp` | Safe interface for retrieving/consuming HD-wall depth sidecar and distinguishing no walls from failed capture. |
| `BloomOffOutputProbe.cpp` / `BloomOffOutputProbe.hpp` | Thin event bridge from existing GLES hooks to the functional Bloom-OFF depth audit; not an extra output-rendering pass. |
| `BloomOffMsaaFetch.cpp` / `BloomOffMsaaFetch.hpp` | AA-on direct-XR framebuffer/depth-fetch experiments and trace machinery. **Research, not proven production repair**; several test constants deliberately disable paths. |
| `BloomOffCopiedDepthProbe.cpp` | Experimental copied-depth probing for AA investigations. |
| `BloomOffDepthHistogram.cpp` | Experimental depth distribution/readback observations. |
| `BloomOffOriginalDrawAudit.cpp` | Diagnostics to identify real indexed geometry draws without modifying them by default. |
| `SeeThroughState.cpp`; `include/RestoredBloom/SeeThroughState.hpp` | Optional cross-mod state resolution via exported C function and notification; fail closed if missing. |
| `PerfAblation.cpp`; `include/RestoredBloom/PerfAblation.hpp` | Legacy experiment interface now returns true for validated Bloom-OFF components; actual mode/depth/safety gates still decide whether any GL draw happens. |
| `UIAlphaOpacity.cpp`; `include/RestoredBloom/UIAlphaOpacity.hpp` | Bloom-ON UI mask enable state and atomic render-scale/scene generation counter. Bloom-OFF queries the sidecar separately. |
| `WallCoreOpacity.cpp`; `include/RestoredBloom/WallCoreOpacity.hpp` | Fixed standard/textured wall translucency preserving baseline material values. |
| `DistortedWallProbe.cpp`; `include/RestoredBloom/DistortedWallProbe.hpp` | HD-wall material inventory/classification; includes currently applied HD tint-alpha tuning. |

### All five new documentation files

- `docs/passthrough-ui-bloom-alpha-test.md` — GT #14 UI coverage experiments; partial-family, stencil, render-size findings.
- `docs/wall-passthrough-investigation.md` — GT #15 ordinary wall material/opacity investigation.
- `docs/distorted-wall-passthrough.md` — GT #16 HD wall sidecar, multi-wall, pause/resume and scene-depth work.
- `docs/bloom-off-pipeline-probe.md` — GT #17 *chronological* Bloom-OFF, MSAA and shader/cache investigations. Many entries are historical failed tests. Read from the dated headings, then check the current code.
- `docs/bloom-fusion-rc-validation.md` — pre-merge test instructions and early failure report. **Historical:** its “release blocker” and “draft” status were superseded by the successful 16/16 RC acceptance and subsequent merge. Do not treat its unchecked boxes as the final outcome.

No files were removed relative to v0.2.0. Existing Quest controls (resolution, refresh, foveation, sharpening, mirrors, bloom, smoke, burnmarks, shockwaves, etc.) remain structurally present.

## 3. Rendering architecture and source-to-output flow

### GPU / thread boundaries

- Beat Saber 1.45.3 uses Unity URP + OpenGL ES on Quest. Many objects are stereo **GL_TEXTURE_2D_ARRAY** attachments (one view per eye); draw FBO, texture object identity, view count, dimensions, and sampled uniforms matter more than nominal scene names.
- Ordinary settings, material changes, camera-depth flags, SceneManager callbacks, and `VRRenderingParamsSetup::OnEnable` run in Unity-facing lifecycle paths. Avoid Unity Object or camera lookups inside GLES draw hooks.
- `MainEffectAlpha::InstallHooks()` hooks GLES draw/invalidate and related functions from `libGLESv2.so` (with GLESv3 fallbacks). `glDrawArrays` is the central presentation hook, but `glDrawElements`, base-vertex and instanced variants are also observed to capture UI and HD-wall geometry. Synthetic draws must avoid recursive re-hooking. Temporary GLES bindings, uniforms, render states and sampler assignments need complete restoration.
- Never assume a GL object ID survives a scene load or a driver context recreation. The code maintains **thread-local GPU state** and atomic cross-thread generation counters.

### Bloom ON: existing MainEffect with corrected alpha

1. The original public-release **RestoredBloom/ShaderReplacement** feature loads the 14 embedded replacement shader bundles and exchanges compatible Unity material shaders while preserving material keyword/render-queue state. It is controlled by `ExperimentalBloomShaders`; see `ShaderReplacement.cpp` for the full shader-name list.
2. When Bloom quality enables MainEffect, the renderer classifies its actual linked GLES program using uniforms and shader fingerprints. Per-eye scene depth is captured for alpha, while UI and HD-wall coverage have their own masks. An HD-wall geometry sidecar must be based on the wall draw, not inferred from raw depth alone.
3. **Preferred optimized route:** `BloomOnMainEffectFusion` patches **one** source-compiled MainEffect shader only after the Unity cache-loader path and source signature have been recognized. The original GLSL `main()` is renamed to `GT_BloomOriginalMain()`, then a wrapper invokes the original (all original RGB/bloom/lighting work) and replaces **`SV_Target0.w`** with stereo alpha built from original scene alpha, visible depth, HUD coverage and HD wall depth. This avoids an additional fullscreen repair draw.
4. The fusion has a strict second gate at draw time: patched/linked uniforms, original sampler type and assignments, free texture units, current program and draw FBO, stereo views=2, valid dimensions/depth textures, viewport, blend/depth/stencil/scissor/color masks, no feedback aliasing. Any failed check uses the **original MainEffect draw plus the independently validated alpha overlay**.
5. **Cached shader binaries are not rewritten or globally invalidated.** A cold start may use an unpatched cached program. Do **not** “fix” fusion unavailability by deleting arbitrary Unity caches or forcing unrelated shader variants. Compile/link failure restores the original source and retries its link. An absence of `DRAW_OK` does not by itself prove broken visuals if the fallback works.

Alpha logic in the fusion is **not a generic screen brightness key**. It uses scene depth/alpha plus explicit UI and wall masks. An HD core may be set to ~0.50 instead of fully opaque; the UI uses alpha-over only outside visible HD cores. Keep multiview eye indexing correct.

### Bloom OFF: real scene-depth copy → final XR output

1. With `Bloom=false` and `BloomQuality=0`, Unity doesn't draw `Hidden/MainEffect`. Earlier experiments confirmed that hooking only MainEffect cannot repair Bloom-OFF alpha.
2. `src/main.cpp` `RequiresCameraDepth` retains the pre-existing depth requirement (high smoke and/or screen displacement) and additionally requests the **URP camera depth texture** when SeeThrough is actually active with Bloom OFF. `DepthTextureController::Init` and `SettingsApplicatorSO::ApplyGraphicSettings` apply this on the Unity thread; the SeeThrough callback can refresh it without a level restart.
3. `BloomOffDepthAudit` observes depth invalidation, the R32F copy shader (`_CameraDepthAttachment`), and the final stereo fullscreen shader (`_BlitTexture`). The exact original scene-color texture, scene-depth source, R32 output, matching invalidation epoch, copied depth liveness, output color encoding (sRGB), stereo view count, dimensions, and identity `_BlitScaleBias` are validated.
4. The route differs with displacement: simple Low/Medium walls may produce **one CopyDepth + final CoreBlit**; HD walls or enabled shockwaves may take **two copies** because the first CoreBlit is an *intermediate* distortion stage. Use the **actually applied `screenDisplacementEffects` flag**, not merely “HD walls selected,” to choose the final boundary. Never run alpha correction on that intermediate blit.
5. **Optimized route:** `BloomOffFusedBlit::TryDraw` replaces a verified 3-vertex fullscreen CoreBlit with the equivalent scene RGB plus computed alpha, saving a second fullscreen overlay. It refuses mismatched textures, depth, state, output dimensions, and sampler bindings.
6. **Fallback:** original CoreBlit runs and `BloomOffAlphaExperiment::Apply` issues an alpha-only overlay: `GL_MAX` blending, RGB color writes disabled; empty pixels discarded. For missing solid alpha, depth < far plane promotes it; the near-zero XR occlusion-mesh depth is **excluded** so the hidden lens edge never becomes opaque. Visible HD cores are limited to ~0.50; UI coverage is alpha-over. This preserves already-established output alpha.
7. Both methods reuse GPU allocations but expire per-frame matching metadata. They are not allowed to read the destination texture they are simultaneously writing. A stale/current-epoch mismatch must **fail closed** rather than producing convincing-but-wrong alpha.

These are **two distinct bloom paths**. Do not assume the Bloom-ON MainEffect shaders, final output draw, or copied R32 depth even exist in Bloom OFF.

### UI coverage (GT #14 and later)

- `MainEffectAlpha::MirrorUIDraw` identifies recognized real UI shader/draw families and mirrors coverage into a private full-resolution stereo mask, rather than changing every UI material's blend mode. It includes an extended CustomUI-compatible path.
- Do not mirror draws whose original color mask disables **all RGBA writes**: those can be stencil-only writers and produced opaque artifacts when misread as visible UI.
- The mask is reusable GPU storage, but readiness/draw count, source FBO/color, dimensions, recent allocation failures, and mode-generation metadata are **per-frame/per-scene**. `QueryBloomOffUICoverage` checks this identity and may legitimately return unavailable; callers must not read stale contents. `FinishBloomOffUIFrame` resets readiness after final presentation.
- `UIAlphaOpacity::NotifyRenderScaleChanged` signals a lazy cache invalidation when resolution/scene changes. `VRRenderingParamsSetup::OnEnable` also issues invalidation for **Game→Game restarts with unchanged resolution and Bloom**, a real prior bug.
- HDR/other overlay cameras and the final scene's UI should not be conflated. Alpha-only repair cannot restore missing **RGB** from a scene that Unity failed to draw.

### Walls (GT #15/#16)

- Normal/transparent wall core materials (`ObstacleCoreLW`, multiplayer counterpart) and textured particles (`ObstacleTextured` and multiplayer counterpart) are matched by **exact material and shader names**. `WallCoreOpacity::Apply` remembers original property values and sets effective opacity to **0.75**. Textured walls prefer `_AlphaMultiplier`; ordinary cores use `_Color.a`. Do not alter wall outlines/frames, fake glow, or unrelated materials.
- HD/distorted obstacle cores use `Custom/ScreenDisplacementHD`, where simply changing a material alpha isn't enough: the compositor can reconstruct opaque alpha from scene depth. `DistortedWallProbe` currently applies an HD `_TintColor.a` of **0.50** for matched HD cores. The stereo HD-wall sidecar mirrors real core geometry (including instanced multi-wall draws), records depth/opacity separately, and lets nearer solid geometry win.
- The same wall/scene depth has to be fresh across multiple walls, pause/resume, continue countdown, and different quality modes. Previous pause tests led to a narrowly targeted scene-depth-solid fallback on resume rather than muting all depth globally.
- Wall tracking/capture failures are not equivalent to an empty frame. If known HD wall geometry was present but its sidecar capture failed, the Bloom-OFF repair should **skip rather than make it opaque**. Preserve the difference between `NoCoreDraw`, `Ready`, and `CaptureFailed` in the HD-wall bridge.
- See `docs/wall-passthrough-investigation.md` and `docs/distorted-wall-passthrough.md` for why competing methods (naive alpha tint, broad depth exclusion, alternate wall-mask behavior) were tested/rejected.

## 4. SeeThrough integration and scene lifecycle

**SeeThrough is a separate mod** (at handoff: [AmeliaGL0w0/transparencyupdate](https://github.com/AmeliaGL0w0/transparencyupdate), library `libtransparency.so`), not a hard build dependency of GraphicsTweaks.

- SeeThrough exports the C ABI **`extern "C" int SeeThrough_IsPassthroughEnabledForCurrentScene() noexcept`**. It reflects both the actual overlay visibility and SeeThrough's menu/gameplay/map-policy decision. GT's `SeeThroughState::IsActive` dynamically finds the symbol with `dlopen(..., RTLD_NOLOAD)` / `dlsym` and asks for a live state snapshot, avoiding Unity calls in render hooks. If missing, the feature fails closed; slow periodic lookup accommodates load-order differences.
- GT exports **`extern "C" void GraphicsTweaks_OnSeeThroughPassthroughChanged(int active) noexcept`**. SeeThrough can optionally notify GT when the effective passthrough state changes. This updates the atomic fallback state, invalidates output epoch matching, and reapplies the correct camera depth requirement on the Unity thread. It is optional; neither mod should crash simply because the other is missing.
- Never change the question from “is passthrough **on for this exact scene**?” to “is the SeeThrough option checked?” Protected maps or menu policies can deliberately disable passthrough; an unwanted alpha/depth repair there can corrupt the vanilla image.
- When starting/stopping a scene, `VRRenderingParamsSetup::OnEnable` invalidates UI coverage and Bloom-OFF depth/output epochs **even if scene type, scale and settings are identical**. Changes to Bloom quality/toggle, shockwave displacement, applied MSAA, and passthrough also update generation counters. GLES state is invalidated lazily on its own thread.
- **Important historical regression:** failing just before a 3-second song ended with No Fail OFF could leave only passthrough showing until Beat Saber restarted. In a prior captured failure Unity repeatedly threw `NullReferenceException` from `OVROverlay.TrySubmitLayer` / `HandleBeginCameraRendering`. The precise null dereference was not independently proven; do **not** assert that a particular lifecycle call was definitively the root cause. The final user explicitly confirmed that the same reproduction is fixed in the tested setup. Keep it as a mandatory port regression test because it can involve SeeThrough overlay lifecycle rather than a GT UI-shader bug.
- Even while passthrough remains visible, scene RGB can stop being submitted after an overlay exception. Debug the **first render exception** and the scene/overlay transition, not just final XR alpha. SeeThrough's own scene cleanup, `OVRPassthroughLayer` / `OVROverlay` lifetime, persistent objects, and callback ordering must be checked separately for future releases.

## 5. What is shipping versus research

| Component | Default / confidence | What a maintainer should do |
| --- | --- | --- |
| Restored bloom shader bundles | Existing upstream feature, controlled by `ExperimentalBloomShaders` (default true) | Revalidate variants and material matches when Unity shaders change. |
| Bloom-ON MainEffect fused alpha | Automatic **when exact source patch and GLES draw guards pass**; otherwise original draw + overlay | Preserve fallback and verify cold shader-cache behavior; `DRAW_OK` confirms fused route only. |
| Bloom-OFF forced URP R32 depth | Automatic **only with active SeeThrough + Bloom OFF** | Keep reversible on passthrough off; don't add a second unmanaged depth copy casually. |
| Bloom-OFF fused CoreBlit / alpha-overlay fallback | Automatic under strict matching and enabled passthrough | Prioritize correctness; never loosen texture/scene/output gates to chase performance. |
| UI and HD-wall sidecars | Automatic only when needed/recognized | Keep strict per-frame source and stereo matching. |
| Ordinary 0.75 / HD 0.50 wall tweaks | Current user-tested tuning | Verify against any new materials/shaders and original alpha in the new game version. |
| Experimental AA-only passthrough fixes | **OFF** (`ExperimentalAAOnlyFixes=false`) | **Not production-validated**, especially AA 2x/4x direct-to-XR. Requires cold restart for shader-cache hooks. |
| `BloomOffMsaaFetch`, Test E/G/H/I/J/K/D probes | Research/trace, several paths hard-disabled in code | Don't infer from source presence or advertised GL extensions that a working AA-on fix exists. |
| `TestR...` / `TestU...` cache hash config | Blank by default | Only exact, intentional source/cache experiments. Never use guessed signatures. |
| GPU timestamps | **OFF** (`GRAPHICSTWEAKS_GPU_PROFILING=OFF`) | Separate dedicated profiling build; not a normal shipping/benchmark default. |
| Shader diagnostics / offscreen GPU shader checks | Optional compile flags | Enable only for investigation; may add GL queries/logging and change performance measurements. |

### Why AA-on is a separate unsolved class of problem

In Quest's OVR multisampled multiview path, AA 2x/4x can render **directly to a stereo XR FBO**, rather than producing the same final R32 CopyDepth → CoreBlit route as AA OFF. `GL_SAMPLES` at late depth invalidation can already report zero after implicit resolve. Earlier experiments with `GL_EXT_shader_framebuffer_fetch` and `GL_ARM_shader_framebuffer_fetch_depth_stencil` showed that **advertised extensions and valid shader compilation do not prove correct presentation/depth sample behavior**. Some early opaque-alpha diagnostics were invisible at the actual display boundary, others showed frame/scene artifacts. The current AA-on research contains trace-only settings and deliberately disabled branches. Do not merge speculative AA repairs just because a GLES draw occurred. Use fresh RenderDoc, exact XR FBO event ordering, eye slices, attachment lifetime and on-headset verification.

## 6. Shader-cache and game-version hazards (read before porting)

**This is the highest-risk area for the next Beat Saber update.**

1. `qpm.json` depends on `bs-cordl ^4503.0.0` and targets Beat Saber **1.45.3** assemblies. A future Beat Saber update will likely need updated CORDL types, method signatures, generated fields and dependencies. Do not blindly swap the game version while keeping hooks unchanged.
2. `MainEffectAlpha.cpp` has a **version-bound libunity.so cache-loader hook** at base + **`0x133e818`**, identified via the module base and multiple exact ARM64 instruction checks (including known offset opcodes). It is **not** a universal Unity offset. On a new libunity, the signature must fail closed; find/reverse-verify the new function only if truly needed. Multiple copies of libunity can exist in an APK. Never patch by offset without checking which library is loaded and validating the exact instruction sequence.
3. Bloom-ON MainEffect fusion uses a one-shot exact cache payload/source fingerprint and requires the correct GLSL variant (`_MainEffectBloomTexture`, `_BloomIntensity`, `_BaseColorBoostThreshold`, `_BlitTexture`, stereo array, output, unique main). GLSL generation, uniforms, sampler units and binary cache keys can change across Unity/driver builds.
4. `BloomOnMainEffectFusion` inspects **linked GLES uniform types and actual sampler assignments**. A shader with a visually similar name but an unexpected sampler layout must keep its original draw and fall back safely.
5. GLES object IDs are context-local and recycled. Never use a logged FBO/program/texture ID as a hardcoded constant. Preserve feedback-loop guards, exact view count=2, output encoding/dimensions, identity UV, and successful original draw completion checks.
6. The original restored-bloom **14 shader bundles** are Unity asset bundles for specific shader variants. AssetBundle byte identity, material names/keywords (e.g., `Custom/SimpleLit`, `Custom/GlowingInstancedHD`, `Custom/ScreenDisplacementHD`), and the `MAIN_EFFECT_ENABLED` behavior may need regeneration. Do not assume an old bundle is safe simply because it loads.
7. Update/revalidate the optional SeeThrough state ABI and its `libtransparency.so` export independently of GT; if API is missing, GT should not force camera depth or GLES alpha writes.

### Suggested clean port sequence (do not skip the safety steps)

1. Archive a known-good **1.45.3 QMOD**, source commit, shader cache observations, and the acceptance checklist. Keep a way back.
2. Check the new game's actual Quest version/build and NDK/CORDL/BSML dependencies. Fix compile-time errors first **without enabling invasive shader hooks**.
3. Confirm original GT settings/UI, refresh rate/resolution, shader bundles, and vanilla gameplay in the new game **without SeeThrough**.
4. Test SeeThrough state transitions; verify its C ABI snapshot and optional callback return correct policy across menu, normal gameplay, protected maps, fail, restart and finish.
5. Test passthrough with **Bloom ON / AA OFF**, initially accepting the safe MainEffect alpha fallback. Re-identify or positively validate the new MainEffect source/cache signature before attempting fusion.
6. Test **Bloom OFF / AA OFF**, verify URP CopyDepth and the exact final stereo output route. Do **not** loosen the one/two-copy gates or guess FBO identity from old logs.
7. Validate ordinary/textured walls, HD/distorted walls, instanced multi-walls, UI, saber/notes/bombs, pause/continue, both eyes, alternate scale and 120 Hz.
8. Reproduce the **3-second near-end fail with No Fail OFF** and several Game→Game restarts, including a second cold launch. This is a hard release regression test.
9. Only after correctness, compare same-map frametimes at identical Hz, render scale, Bloom, wall quality, AA and SeeThrough state. Leave AA-only experiment disabled; investigate AA 2x/4x separately if desired.
10. Bump metadata, document compatibility and publish a **new** release only after CI and headset verification. The current fork's `qpm.json` version is not an accurate release indicator.

## 7. Build, CI, logs and debugging

### Reproducible project build

- Primary source: `AmeliaGL0w0/gt` `main`. Upstream baseline: `FrozenAlex/GraphicsTweaks` `v0.2.0`.
- Quest/Android ARM64; `qpm.json` requests NDK **`^29.0.14206865`**, QPM dependencies including beatsaber-hook, bs-cordl, BSML, config-utils, custom-types and Scotland2 ecosystem. Some dependency entries are marked `private` in QPM metadata; a new maintainer needs whatever access/restore mechanism their build environment requires.
- Repository README documents `qpm-rust s build` / `qpm-rust s qmod`; the CI uses QPM Action restore, `pwsh ./scripts/build.ps1`, `qpm qmod build`, and `scripts/createqmod.ps1`. Test the exact CLI installed in the new environment—do not assume every QPM front-end has identical commands.
- CI: [`.github/workflows/main.yml`](../.github/workflows/main.yml) triggers on manual dispatch or pushes to `main` / `release/bloom-fusion-rc`, with per-ref cancellation; uploads stripped .so, debug .so and `GraphicsTweaks.qmod` artifacts.
- The validated pre-merge RC build for `63345f9` succeeded in [NDK run 42329915599](https://github.com/AmeliaGL0w0/gt/actions/runs/42329915599). **Do not confuse it with a post-merge CI run**. Inspect Actions for the latest main commit's actual result before tagging.
- Compile flags: `GRAPHICSTWEAKS_GPU_PROFILING=ON` for optional sampled GLES timestamp profiling; `GRAPHICSTWEAKS_SHADER_DIAGNOSTICS=ON` for verbose shader coverage; `GRAPHICSTWEAKS_SHADER_GPU_CHECK=ON` for offscreen shader tests. All are off unless explicitly enabled.

### Useful continuous log capture

~~~sh
adb logcat -c
adb logcat -v time > gt-full-transition.log
~~~

For targeted rendering observations (separate capture if volume is excessive):

~~~sh
adb logcat -c
adb logcat -v time -s GraphicsTweaks:I GTAlphaHook:E GTBloomDepthAudit:I GTBloomOffAlpha:I GTBloomOffProbe:I GTBloomOffOutput:I GTUIMask:I Transparency:I Unity:E > gt-render-transition.log
~~~

Look for: `GT_BLOOM_MAIN_FUSE` (`source patched`, `program eligible`, `DRAW_OK`, `DRAW_GUARD_REJECT`); `GT_OFF_ALPHA DEPTH_POLICY`; `GT_DEPTH_AUDIT` (`COPY_DONE`, `GATE`, `ARM`, `POST_MATCH`, `POST_REJECT`); `GT_OFF_UI FRAME_QUERY` (`eligible`, source FBO/color/size); `GT_OFF_UI RESTART_SCENE`; `UI_MASK`; `GT_DISTORT`; and SeeThrough's overlay lifecycle. For a persistent invisible game, look **earlier** for Unity camera/`OVROverlay` exceptions rather than interpreting “passthrough still on” as successful scene rendering.

For a RenderDoc investigation, inspect the **actual original draw and XR output texture at the same EID**. Inspect RGB, alpha, depth/stencil, both array slices, color encoding, and before/after original/synthetic draw. Historical EID numbers and texture names are capture-specific.

### Performance expectations

The user observed a good, playable final build without newly observed continuous frametime growth or persistent visual artifacts; wall-heavy work still costs more than wall-free sections. Historic reports mention roughly **7–8 ms wall-free, 9–10 ms with walls, and occasional ~12 ms dense-wall peaks**, but these are **context-dependent observations**, not a universal GPU budget or proof of regression. Timestamp profiling does not directly measure every vanilla wall-rendering cost. Benchmark only with the same map, scene, Hz, scale and settings and compare prior build/RC over equal windows.

## 8. Known limitations and things not to “fix” casually

- **AA-only repair** is explicitly experimental and disabled by default. Do not advertise universal 2x/4x SeeThrough correctness. Existing code includes abandoned test fragments and trace-only branches.
- The source contains debug code, long historical docs, and version-specific binary fingerprints. They are for **maintainer investigation**, not all active production effects.
- **Fallback is a feature.** A MainEffect fusion rejection, missing copied depth, invalid sidecar, source mismatch, shader-cache hit or unknown state must not trigger broad GL state modification or use stale masks.
- The exact prior failure cause involving SeeThrough's `OVROverlay` callback was not fully proven. A later **successful user test** superseded the earlier failed RC checklist; future maintainers should keep the reproduction without claiming certainty about historical internals.
- The current game target is **1.45.3**, not the upcoming update; no forward compatibility is promised. The next game update's exact version, APIs, and shader signatures must be verified rather than predicted.
- Version strings/tags in the fork need maintenance. `qpm.json` and some historical comments still identify an older version or “experiment”; do not treat them as final release notes.
- Any future public distribution should preserve upstream credits/licenses, the experimental AA warning, and clear compatibility requirements.

## 9. Where to start reading

For a new maintainer, the fastest orientation is:

1. This handoff, then [merged PR #4](https://github.com/AmeliaGL0w0/gt/pull/4) and [RC acceptance checklist](./bloom-fusion-rc-validation.md) (the latter contains **outdated pre-fix status**).
2. `src/main.cpp` and `src/hooks/VRRenderingParamsSetup.cpp` for settings, scene resets, depth, lifecycle and SeeThrough ABI.
3. `src/RestoredBloom/MainEffectAlpha.cpp` for GLES hooks, shader-cache interception, MainEffect fallback, wall/UI capture.
4. `src/RestoredBloom/BloomOnMainEffectFusion.cpp` for the strict source-patched, same-draw Bloom-ON route.
5. `src/RestoredBloom/BloomOffDepthAudit.cpp`, `BloomOffFusedBlit.cpp` and `BloomOffAlphaExperiment.cpp` for Bloom-OFF epochs and strict final-output matching/fallback.
6. `WallCoreOpacity.cpp`, `DistortedWallProbe.cpp` and the `...Bridge.hpp` interfaces for what constitutes visible wall/UI coverage.
7. The historical investigations in `docs/` when an observed new-game render path contradicts the assumptions above.

### Release acceptance smoke checklist for a future port

- [ ] Quest native build loads without missing dependencies; exact game version and NDK/CORDL match.
- [ ] SeeThrough absent/off leaves vanilla scene, cameras, depth and alpha intact.
- [ ] SeeThrough on: Bloom ON and OFF are visually correct; switching modes works without relaunch.
- [ ] Normal/textured/HD walls, frame/glow, notes, bombs, sabers, controllers, trails and score/HUD are correct **in both eyes**.
- [ ] UI, pause/resume, multiple distorted walls, menu transitions and manual/automatic restart work repeatedly.
- [ ] **Near-end failure on ~3-second level with No Fail OFF** recovers the new game scene and HUD; nothing remains permanently invisible.
- [ ] Protected-map/score policy never gets bypassed by GT's passthrough depth/alpha path.
- [ ] Grid and rotational (90°/360°) environments, different render scale and 120 Hz are checked.
- [ ] Two cold launches, shader-cache hit and source fallback where applicable; no recurring Unity/OVR exception.
- [ ] Compare wall-free/with-walls frametimes under controlled settings; no large unexplained regression.
- [ ] Keep **ExperimentalAAOnlyFixes=false** unless that separate path has been explicitly re-validated.

---

**Maintainer message:** The existing code is in a user-accepted, good place for **Beat Saber 1.45.3**. There is no obligation to keep iterating for the sake of polishing experimental branches. If you take it over, prioritize **safe compatibility, reproducible tests, preserved fallbacks and honest limits** over one more optimization. Thank you to the original GraphicsTweaks and Beat Saber modding contributors, and to everyone who tested the passthrough renderer on-device.
