# GT #17 — Bloom OFF alpha repair + HD wall investigation

### Test P: strict active-draw gating

The Test P GLSL source patch is now **gated by a new private
uniform** \`u_GT_NoteP_Enable\`. Original alpha assignment
becomes \`mix(originalAlpha, materialAlpha * _FinalColorMul,
clamp(u_GT_NoteP_Enable,0,1))\`. The uniform defaults to
zero, so the compiled shader retains its original
calculation everywhere by default. The existing Test O
original \`glDrawElementsInstanced\` hook enables this
uniform only for the precise validated Bloom OFF/AA-on
NoteLW draw while the corrected alpha blend is active;
it restores uniform=0 and original blending immediately
after the draw. This avoids affecting any independent
use of the shader when Bloom ON or AA OFF. If the
compiled shader does not have the Test P uniform (e.g.
Unity cached it), \`glGetUniformLocation\` returns -1,
and Test O's verified behavior runs unchanged.
Look for \`GT_OFF_AA_NOTELW_O corrected ... testPEnableLoc=N\`;
N >= 0 means the P-gated branch is accessible.
A SOURCE_PATCHED and COMPILE_OK sequence still confirms
GLSL modification. No extra draw, framebuffer bind,
shader substitution during rendering, or RGB change.
A successful mod build / GL compile / headset test is
still pending.

## Nov 6 — Test O visually fixes most NoteLW body; Test P live GLES shader-source patch

User headset screenshot \`com.beatgames.beatsaber-20261106-061721.jpg\`
shows notes **mostly opaque**, with narrow/beveled side faces
still allowing passthrough. This is the first user-verified
geometry improvement. \`gt-msaa-test-o.log\` verifies
\`GT_OFF_AA_NOTELW_O PROGRAM matched=47 activeUniforms=543\`,
and ongoing \`corrected=500/1000/1500/2000/2500/3000\`
at real stereo XR framebuffers; AA2x, no distortion,
UI original-draw correction remains active. Do not revert O.

RenderDoc EID 806 \`Custom/NoteLW\` drawcall highlighting and
wireframe show the entire note's beveled silhouette belongs
to this same shader/draw (all 5 instances). The actual GLSL:
\`u_xlat16_5.x = (-vs_TEXCOORD3) * _RimDarkening + 1.0;\`
\`u_xlat16_5.x *= _FinalColorMul;\`
\`u_xlat16_2 = u_xlat16_5.xxxx *
 PropsArray[u_xlati12/2]._Color;\`
\`SV_Target0.w = u_xlat16_2.w;\`
Thus the Test O restored source alpha is itself potentially
reduced on beveled faces by \`vs_TEXCOORD3 * _RimDarkening\`.
This is a hypothesis, not established per-pixel.

**Test P live code implementation:** in \`MainEffectAlpha.cpp\`,
intercept GLES \`glShaderSource\` / \`glCompileShader\`
using existing Beatsaber-hook INSTALL_HOOK and the
same libGLESv2/libGLESv3 symbol lookup strategy as
other working drawcall hooks. The glShaderSource hook
reassembles all source segments, restricts to fragment
shaders with full NoteLW source fingerprint, then
replaces ONLY exact fragment alpha assignment
\`SV_Target0.w = u_xlat16_2.w;\` with
\`SV_Target0.w = clamp(
 PropsArray[u_xlati12 / 2]._Color.w * _FinalColorMul,
 0.0, 1.0);\`, additionally requiring the known
\`u_xlat16_2 = u_xlat16_5.xxxx *
 PropsArray[u_xlati12 / 2]._Color;\` input assignment.
No RGB math/shading, shader instancing or Test O
blend correction touched. No forced alpha=1.
The compile hook logs COMPILE_OK or restores the
original source and recompiles on error. Only matched
shaders get altered. This source patch affects shader
programs globally once compiled, but **the NoteLW
draw's normal ZERO/ZERO destination alpha suppresses
it when Test O's bloom-OFF AA-on blend correction
does not apply**. Do not assume zero risk if the
same shader variant is used by unrelated unusual
nonzero-alpha blend configurations.

**Important limitation:** Unity may have precompiled
and cached NoteLW variants before this mod hook installs,
or may load GLES program binaries without calling
\`glShaderSource\`. Then Test P's hook can install but
never report SOURCE_PATCHED/COMPILE_OK; no P fix
will occur. Never infer shader patching from Test O's
existing corrected logs alone. Expected logs:
\`GT_OFF_AA_NOTELW_P HOOKS_INSTALLED\`,
\`GT_OFF_AA_NOTELW_P SOURCE_PATCHED\`,
\`GT_OFF_AA_NOTELW_P COMPILE_OK\`;
alternately \`VARIANT_UNMATCHED\`,
\`COMPILE_FAILED/FALLBACK\` or \`HOOK_UNAVAILABLE\`.
If COMPILE_OK and NoteLW remains partially transparent,
the cause may involve material A/FinalColorMul, or a
different draw also contributing sides. Test on Quest
with Bloom OFF, AA2x, no distortions and compare
front and bevel transparency, as well as intended
note-fade effects. A new RenderDoc capture after the
patched Quest build is appropriate if appearance is
still incorrect.

Manual NDK build, runtime GLSL compile, and headset
result not yet verified. Keep PR #4 draft and existing
experiment/bloom-off-depth-probe branch.
Capture \`adb logcat -c\`; then
\`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GTUIMask:E GraphicsTweaks:I > gt-msaa-test-p.log\`.

## Nov 6 — RenderDoc directly identifies NoteLW shader; Test O

User's RenderDoc frame #2354 at EID 806 shows
\`glDrawElementsInstanced(2772,5)\`, shader \`Custom/NoteLW\`
directly writing into stereo \`XR Texture [18]\` RGBA8_sRGB
with depth D24S8. Fragment output blend: RGB ONE/ZERO,
alpha ZERO/ZERO, write RGBA; depth test LEQUAL and write,
stencil ALWAYS. Source GLSL supplied by user calculates
\`SV_Target0.w = u_xlat16_2.w\`, with
\`u_xlat16_2\` derived from
\`PropsArray[index]._Color.w * _FinalColorMul *
(1.0 - vs_TEXCOORD3 * _RimDarkening)\`.
The shader's output alpha is NOT hardcoded zero; actual
value still depends on material parameters. Zero/zero
blend necessarily destroys its fragment alpha.

Test N was a visual failure even though corrections ran.
Its fingerprint \`PropsArray[]._NominalDiffuseLevel\`
and \`PropsArray[]._RimLightColor\` is NOT in actual
NoteLW shader. It targeted a different material family.

**Test O** replaces N's enabled fingerprint with the
rendered NoteLW shader signature:
\`PropsArray[0]._Color\`,
\`_EnvironmentReflectionCube\`,
\`_BloomPrePassTexture\`, \`_FinalColorMul\`,
\`_RimDarkening\`, \`_Smoothness\`.
The blend correction now wraps ONLY the original
\`glDrawElementsInstanced\` hook, not glDrawArrays,
glDrawElements or glDrawElementsBaseVertex. Retains
previous exact-state gating (bloom OFF/AA-on stereo
sRGB8 XR FBO, blend+depth+stencil enabled, depth
LEQUAL/write, stencil ALWAYS, RGBA writes,
RGB ONE/ZERO, alpha ZERO/ZERO).
During that one draw, alpha blending switches to ONE/ZERO
while original RGB, depth, stencil, shader, materials
and draw counts stay unchanged. All state restored.
No blanket alpha=1, no new late pass, no extra FBO,
no modifications to original-draw UI alpha correction,
Test B flicker guard, AA OFF or Bloom ON.
Expected logs \`GT_OFF_AA_NOTELW_O PROGRAM matched\`
and \`GT_OFF_AA_NOTELW_O corrected\`.
Note body is the specific user-visible target;
this does NOT address every saber or wall shader.
An absent match or visually transparent note would
require further evidence, not declaring success.

Manual NDK build and Quest visual verification not yet done.
Keep PR #4 draft. Capture: \`adb logcat -c\`, then
\`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GTUIMask:E GraphicsTweaks:I > gt-msaa-test-o.log\`
(Bloom OFF, AA 2×, distortion off).

## Nov 6 — Test M original draw audit and Test N targeted note-shader alpha blend

User provided full \`gt-msaa-test-m.log\`, ~1063 lines,
covering 05:14:44–05:15:05. AA 2× and 4× settings were both
actually applied, with no distortion:
\`GT_MSAA CONFIG ... appliedSamples=2/4
disabledByDistortion=false\`.
Test M observed 302 original XR draws across seven bounded
pass samples, with 46 per-generation shader fingerprints.
No Test K/L or late-depth fullscreen draws remain active;
UI alpha corrections continue under AA ON.

**Observed crucial geometry candidate** in AA 2×/4×:
GL program 75, with ~792 active uniforms including
\`PropsArray[0]._Color\`,
\`PropsArray[0]._NominalDiffuseLevel\`,
\`PropsArray[0]._RimLightColor\`,
\`PropsArray[1]._RimLightColor\`, had original draw
\`count=84 path=1 glDrawElements\`, \`blend=1\`,
RGB factors \`GL_ONE/GL_ZERO\`, alpha factors
\`GL_ZERO/GL_ZERO\`, depth test/write enabled,
RGBA color writes enabled. The blending equation
**unconditionally discards source and destination alpha**
even if shader fragment alpha is nonzero, while RGB is
drawn normally. This shader is a strong instanced
note-body **candidate**, not positively proven as
a note without RenderDoc shader/mesh association.
Program IDs are only GL context local.

Other fingerprints:
- Program 74 (~404 active PropsArray color uniforms),
  blend disabled, depth write enabled: may also draw
  geometry but its shader alpha output is unknown.
- Programs 62/72 and 20: additive RGB,
  alpha factors \`GL_ZERO/GL_ONE\` (preserve existing
  zero alpha). They may intentionally be translucent
  glow/particle effects, so do NOT force opaque alpha
  based on these blend factors alone.
- Program 30 writes alpha via \`SRC_ALPHA/ONE\`
  with depth writes; known trail/glow nature unverified.
- UI programs 26/27 still show ZERO alpha source in
  Test M AFTER draw, because the Test H UI wrapper restores
  original blend factors before the after-draw audit.
  This does not refute the validated UI visual fix.

**Test N** is a narrowly scoped alpha-only blending
adjustment DURING the original, non-UI depth-writing
geometry draw:
\`glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO)\`
instead of original \`GL_ONE,GL_ZERO,GL_ZERO,GL_ZERO\`.
It requires bloom OFF/AA >=2/no displacement, real
two-view sRGB8+alpha8 XR FBO, original GL_BLEND and
GL_DEPTH_TEST enabled, depth writes enabled, stencil
test ENABLED with func ALWAYS (as captured by Test M), all RGBA writable, depth func LEQUAL,
blend eq FUNC_ADD, and a positive uniform fingerprint
containing multiple PropsArray nominal diffuse/rim light
members. No literal program-ID dependence, no shader
replacement, no color writes beyond original draw,
no extra draw/FBO switching, no change to AA OFF,
Bloom ON, UI family correction, or Test B flicker guard.
The source shader's fragment alpha remains unchanged:
if the fragment shader itself outputs 0, visual opacity
may remain broken even though this fixes the blend.
Expected \`GT_OFF_AA_GEOM_N PROGRAM matched\` and
\`GT_OFF_AA_GEOM_N corrected\`. Test K late repair
still disabled. Manual NDK build and Quest test required.
Inspect note bodies, sabers, walls, edges, UI; do
not extrapolate success to sabers without evidence.

Capture continuous:
\`adb logcat -c\` and
\`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GTUIMask:E GraphicsTweaks:I > gt-msaa-test-n.log\`.
Keep PR #4 draft and branch
\`experiment/bloom-off-depth-probe\`.

## Nov 6 — Test L confirms copied depth unusable; Test M original-draw audit

The attached \`gt-msaa-test-l.log\` has two valid
\`GT_OFF_TEST_L HIST\` samples using the **copied**
D24S8 stereo texture:
- **AA4x**, report #1: \`total=8448 near=8448 interior=0 far=0
  invalid=0 missingA=7940 partialA=448 opaqueA=60
  brightMissing=876 brightMissingNear=876
  brightMissingInterior=0 H_candidates=0\`.
- **AA2x**, report #2: \`total=4224 near=4224 interior=0 far=0
  invalid=0 missingA=3986 partialA=214 opaqueA=24
  brightMissing=516 brightMissingNear=516
  brightMissingInterior=0 H_candidates=0\`.

\`GT_OFF_TEST_K COPY_OK\` and
\`GT_OFF_TEST_K_LATE_SNAPSHOT APPLIED\` confirm copy accepted
and repair submitted. But zero interior depths at sampled
bright missing-alpha pixels means neither late-depth
approach yields useful geometry. It does **not** prove
actual draw-time depth was zero. Stop assuming valid
geometry coverage at late XR-FBO exit.

**Test M: prioritize accuracy, observe ORIGINAL draw state.**
Disable \`kUseLateDepthSnapshotCopy\` and
\`kEnableLateDepthAwareRepair\` (both false) so repeated
full-resolution depth copy and ineffectual late repair
are no longer executed. Do not touch Test B UI mirror
suppression, Test H **original-draw UI alpha correction**,
the AA OFF R32 path, or Bloom ON. Preserve Test K/J/L
source for comparison.

On validated Bloom OFF AA-on XR FBO, at most first two
passes and every 256th pass per settings generation,
log every original \`glDrawArrays\`,
\`glDrawElements\`, \`glDrawElementsBaseVertex\`,
\`glDrawElementsInstanced\` (up to 96 per pass),
**after** the original draw returns.
\`GT_AA_ORIG_DRAW\` shows draw path/count, program, RGB
and alpha blend factors/equations, depth/stencil
test/write and color mask, sample-to-coverage.
\`GT_AA_ORIG_PROGRAM\` shows a bounded first-occurrence
uniform fingerprint (up to 48 programs/settings epoch).
No render changes, no FBO bind, and no pixel shader replay.
These identify where note, saber, and wall programs
produce RGB but neglect destination alpha. Beware
that program IDs are GL-context local and signatures
require identification before any safe correction.
Targeted next implementation can change alpha blending
during **original geometry draws**, analogously to
working UI fix, only for verified programs/states.

No compile or headset check yet. Run with Bloom OFF,
AA2x, shockwaves/distortion OFF, test gameplay with
sabers, notes and walls visible:
\`adb logcat -c\`; then
\`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GTUIMask:E GraphicsTweaks:I > gt-msaa-test-m.log\`.
Expected \`GT_AA_ORIG_DRAW\` and
\`GT_AA_ORIG_PROGRAM\`. Visual state should resemble
Test H for the UI and current transparent geometry.
Draft PR #4 and experiment branch retained.

## Nov 6 — Test K depth copy succeeds but sabers still transparent; Test L read-only texture histogram

User reports saber bodies still transparent with Test K. The
`gt-msaa-test-k.log` confirms the selected AA-on shader
(`lateSnapshotCopy=1`) and stereo D24S8 texture copies with
`GT_OFF_TEST_K COPY_OK` (including serial 500). It also
confirms submitted `GT_OFF_TEST_K_LATE_SNAPSHOT APPLIED`
draws at the original XR framebuffer exit for AA2x and AA4x,
and active original-draw `GT_OFF_AA_UI_BLEND`. No
allocation/copy GL errors were recorded. However,
`glCopyImageSubData` success does **not** prove that the
copied attachment has useful scene depth, especially at the
end of an OVR multiview MSAA pass.

**Test L:** Add `BloomOffCopiedDepthProbe.cpp`, derived from
the working Test J sparse histogram. Every 256th validated
late XR pass (max 12 probes), after Test K's depth copy but
before its alpha-only repair, measure per-eye color fetch
RGB/alpha and *copied D24S8 depth* via
`texelFetch(uDepthCopy, ivec3(fragXY, eye), 0)`.
GPU SSBO, asynchronous fence/readback, same bin taxonomy as
Test J; **all color writes OFF**, depth/stencil writes OFF,
no separate draw FBO, and restore GL texture binding and
active texture. Logs `GT_OFF_TEST_L CAPTURE` and
`GT_OFF_TEST_L HIST`. Test K still operates unchanged and
Test J remains in source for toggling back to ARM fetch.
The existing Test B UI flicker suppression, Test H UI alpha
blend correction, and AA OFF working route are unchanged.

If `brightMissingInterior=0` and all copied depth near/far,
we should abandon **late depth** and design a coverage
capture from original scene draws, not guess an alpha key.
If there are positive interior-depth values under visible
missing-alpha pixels, investigate the Test K fragment
write/texture binding/presentation before discarding depth.
The histogram is sparse, not object-specific; aim at visible
notes/sabers while testing.

**Manual build pending.** Bloom OFF, AA2x, no displacement.
`adb logcat -c` then
`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GTUIMask:E GraphicsTweaks:I > gt-msaa-test-l.log`.
Keep draft PR #4 on `experiment/bloom-off-depth-probe`.

## Nov 6 — Test J result: late ARM depth fetch unusable; Test K copy-based trial

The user uploaded `gt-msaa-test-j.log` (04:23:19 to ~04:23:45).
Test J successfully captured two read-only GPU histograms, with no
compile/link/wait errors and **original-draw UI alpha correction active**.

- At AA 2× (sample count 4224), every fetched depth was **near**
  (4224/4224); **zero interior and far values**, and 334
  bright-RGB/missing-alpha samples were *also near*.
  `H_candidates=0`.
- At AA 4× (sample count 8448), every fetched depth was **near**
  (8448/8448); **zero interior and far values**, and 1100
  bright-RGB/missing-alpha samples were *also near*.
  `H_candidates=0`.

This confirms Test H's `gl_LastFragDepthARM` predicate has **no
eligible samples** in the sampled frames. It **does not prove** that
the underlying D24 depth texture itself has zero everywhere,
because the multiview MSAA framebuffer-fetch depth extension's
behavior at the late XR hook is not independently verified.
Test G previously proved the late alpha write affects headset
passthrough. Test I's fixed hardware depth-test route regressed,
so do not re-enable that route.

**Test K, commit 87a74bad58fe1755eb703bde81186d99dab89c4d:**
at the same validated late original stereo XR FBO, copy the
two-layer D24S8 depth attachment using `glCopyImageSubData`
to a new, **unattached** D24S8 texture of the same resolution.
No framebuffer rebind or depth-sharing alternate FBO. This is
the same GPU copy API GT already uses in the AA-OFF snapshot
path, but success on OVR multiview MSAA **is not assumed**.
Then run a late full-screen alpha-only framebuffer-color-fetch
shader; it samples the independent copied D24S8 via
`texelFetch(sampler2DArray, ivec3(fragXY, eye), 0)`,
promoting alpha only if `0.000001 < depth < 0.999999`
and old alpha is <0.015. Original alpha otherwise preserved.
No RGB/depth/stencil writes. Previous texture binding, active
texture, program/VAO, and raster state restored. If copy fails,
**skip only that late repair** and leave the original-draw UI
alpha correction in place. Memory/performance tradeoffs are
accepted for graphical accuracy tests.

Logs:
- `GT_OFF_MSAA_FETCH READY ... lateSnapshotCopy=1`
- `GT_OFF_TEST_K ALLOCATED` and `GT_OFF_TEST_K COPY_OK`,
  OR `GT_OFF_TEST_K ALLOC_FAILED` / `COPY_FAILED` with GL error
- `GT_OFF_TEST_K_LATE_SNAPSHOT APPLIED` for submitted draw

Test H and Test J sources remain present but are inactive while
K is selected, and Test B UI-mirroring suppression is retained.
This tests whether a **depth texture copy** provides meaningful
coverage when `gl_LastFragDepthARM` does not. If Test K
succeeds in copying but geometry remains transparent, the
original D24 source may already be invalid, or the copy/read
may be unusable. Next route would require original-geometry
coverage capture, not more late thresholds. If background
becomes incorrectly opaque or UI flickers, stop testing.
Manual NDK build and headset verification not yet done.

Continuous capture (Bloom OFF, AA2×, no distortions):
`adb logcat -c` then
`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GTUIMask:E GraphicsTweaks:I > gt-msaa-test-k.log`.
Keep existing draft PR #4 and branch
`experiment/bloom-off-depth-probe`.

## Nov 6 — Test I regressed; Test J depth/alpha input measurement

User says Test I (two depth-tested fullscreen probes at late XR exit)
was a **complete visual regression** relative to Test H and notes/walls/
sabers were still transparent. In \`gt-msaa-test-i.log\`, 04:02:43–04:03:12,
AA 2x was actually applied, \`GT_OFF_MSAA_FETCH READY ... lateFixedDepth=1\`
was logged, and \`GT_OFF_TEST_I_LATE_FIXED_DEPTH APPLIED\` submitted 2
fullscreen draws (up to serial 1500). The UI draw correction was
still invoked; \`APPLIED\` does not establish that any fragments passed
\`GL_GREATER\`. No shader compile/link failure is logged.
Test I was disabled by setting \`kUseLateFixedDepthRangeRepair=false\`;
Test H depth-fetch alpha and UI correction are restored as the branch
baseline. Do not infer the reason for the visual regression without
actual shader input/depth coverage evidence.

**Test J (read-only diagnostic):** before Test H's regular late alpha
draw, every 256th validated XR pass (at most 12 captures) execute one
stereo fullscreen shader with **all color writes OFF**, depth/stencil
tests OFF and no framebuffer binding changes. Sparse grid sampling
(1 sample per 64x64 pixel block) uses the same
\`gl_LastFragDepthARM\` and \`GL_EXT_shader_framebuffer_fetch\` as
Test H to measure existing RGB/alpha/depth into a 16-bin GPU SSBO.
Use an async GPU fence and a zero-timeout status poll to read back
without synchronously waiting for a GPU fence. Save and restore
the old SSBO indexed/global binding; caller's existing
\`SavedState\` restores all rasterization state. Runtime markers:
\`GT_OFF_TEST_J READY\`, \`GT_OFF_TEST_J CAPTURE\`,
\`GT_OFF_TEST_J HIST\` (or explicit compile/link/read failure).
The histogram distinguishes visible RGB+missing alpha with
near/interior/far depth from Test H promotion candidates.
No additional geometry alpha writes are made; Test H's existing
late alpha draw remains active. No UI mirroring, no sidecar, no
new framebuffer, no changes to AA OFF or Bloom ON. The
added GPU readback/atomics are deliberately temporary and
may affect performance.

**Decision:** If bright missing-alpha pixels cluster at far
depth (or invalid depth), further late-frame depth thresholds
will not solve the problem. Preserve the working H UI fix and
construct original-draw geometry coverage before depth is
discarded, instead of adding another late depth probe.
This is not yet a user-verified correction.

Capture continuously (Bloom OFF, AA2x, shockwaves OFF):
\`adb logcat -c\` then
\`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GTUIMask:E GraphicsTweaks:I > gt-msaa-test-j.log\`.
Test a note/saber visible while collecting HIST lines; no need to
wait for long run since up to 12 captures appear over ~35 seconds
at 90Hz. Keep draft PR #4 and current experiment branch.

## Nov 6 — Test H headset: UI fixed, geometry still transparent; Test I depth-test alternative

User-confirmed Test H headset observation: **UI now matches AA OFF**;
notes, saber bodies and walls remain transparent under AA ON.
Enabling distortion walls / menu shockwaves appears to restore
opacity. This is NOT evidence of a distortion alpha repair:
`src/main.cpp` explicitly sets `appliedSamples=0`
when `WallQuality==2 || MenuShockwaves || GameShockwaves`
(except on Quest 1), reverting to the working AA-OFF
route. The attached `gt-msaa-test-h.log` (03:38:18–03:39:16)
shows AA 2x and 4x, many
`GT_OFF_TEST_H_LATE_DEPTH APPLIED` draws (serial >=3500),
UI blend correction `GT_OFF_AA_UI_BLEND` (up to 40k),
and retains `UI_MASK TEST_B_SKIP`. No
`GT_MSAA CONFIG disabledByDistortion=true` event
was logged in this run, so the actual distortion toggle was
not directly verified. `APPLIED` means draw submission only;
the GPU fetched-depth value in shader was never measured.
Its near/far depth predicate can fail if MSAA depth fetch
after resolve is invalid or all-zero.

**Test I, accuracy-first exploratory route:** preserve
Test B UI sidecar suppression and Test H's original-draw
UI alpha-blend correction. Replace only the late Test H
geometry classifier. Instead of reading
`gl_LastFragDepthARM` in the fragment shader, render
**two fullscreen alpha-only draws on the same current XR
stereo FBO**, using GPU fixed-function, per-sample depth
comparison (`GL_GREATER`), with `glDepthMask(GL_FALSE)`:
- Pass 1: shader sets `gl_FragDepth=1.0`. Only pixels
  whose stored depth is <1.0 (scene geometry and the
  near occlusion mesh) pass. Promote alpha if previous
  alpha <0.015; retain any existing alpha/AA fraction.
- Pass 2: shader sets `gl_FragDepth=0.000001`. Only
  samples whose stored depth <0.000001 (near-plane
  occlusion mesh) pass. Set alpha back to zero there.
  This *may* correct the periphery that pass 1 would
  otherwise make opaque.
No FBO bind, no stencil/depth/RGB writes, and
state restoration now explicitly includes the previous
depth test function, depth write mask, and polygon offset
enable flag. The old Test H depth-fetch shader is still
present, selected instead by setting
`kUseLateFixedDepthRangeRepair=false`.
GL_EXT color framebuffer fetch is retained to preserve
existing source alpha. In the actual VR runtime, fixed
depth comparisons may ALSO be unreliable if Unity/OVR
has discarded the depth attachment at this boundary.
The diagnostic is not a verified fix; visual
quality for edges, near-periphery, translucent walls,
and UI must be checked carefully.

Expected logs: `GT_OFF_MSAA_FETCH READY ... lateFixedDepth=1`
and `GT_OFF_TEST_I_LATE_FIXED_DEPTH APPLIED ... draws=2`.
No `GT_OFF_TEST_H_LATE_DEPTH APPLIED` while Test I is selected.
Manual NDK build / headset testing required; no CI claim.
Try Bloom OFF / AA 2x / Low/Medium walls / shockwaves OFF
first, stop if passthrough becomes uniformly dark
or UI flickers. Compare depth edges on both eyes.
Preferred continuous logcat:
`adb logcat -c`, then
`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GTUIMask:E GraphicsTweaks:I > gt-msaa-test-i.log`.
Stop with Ctrl+C. Keep PR draft, branch
`experiment/bloom-off-depth-probe`.

## Nov 6 — Test H: accuracy-first real AA-on alpha reconstruction at Test G's proven late hook

**User preference:** prioritize graphical accuracy over frame time/optimization.
Test G user-reported **passthrough went black** with fullscreen alpha=1 at
the late direct-XR `AA_XR_LEAVE(nextFbo=0)` boundary. Continuous
`gt-msaa-test-g.log` independently recorded
`GT_OFF_MSAA_FETCH READY ... testDForceOpaque=1` and
`GT_OFF_TEST_G_LATE_ALPHA APPLIED` for the validated stereo XR FBO.
This is strong evidence that late alpha writes affect compositor output,
not evidence that Test H's depth classification has been verified.

**Test H has TWO separate code commits for isolation:**

1. **Late geometry alpha** in `BloomOffMsaaFetch.cpp`, commit
   `263b2f501620e452d66c4a5c4702f3d66c29b34c`:
   select `kLateDepthAwareFragment` rather than Test G's always-opaque
   shader. Same late XR FBO, per-eye multiview fullscreen triangle,
   same alpha-only color mask, depth/stencil/scissor/cull/blend and
   sample-mask tests disabled for the injected draw, existing
   state restoration. The new shader uses
   `GL_EXT_shader_framebuffer_fetch` to preserve the current per-sample
   XR color **alpha**, and
   `GL_ARM_shader_framebuffer_fetch_depth_stencil` for
   `gl_LastFragDepthARM` on the *currently attached* XR depth.
   It promotes alpha to 1 **only** where
   `0.000001 < depth < 0.999999` and `oldAlpha < 0.015`.
   Thus far/no-geometry and the XR near-depth occlusion mesh
   remain untouched; existing partially transparent alpha
   including wall opacity and antialiasing coverage remains
   untouched. NO attached texture sampling, no separate FBO,
   no RGB writes. The old **pre-invalidation** injection
   remains **trace only** (`kTestETraceOnly=true`).
   Log: `GT_OFF_TEST_H_LATE_DEPTH APPLIED` and
   `GT_OFF_MSAA_FETCH READY ... lateDepthAware=1`.
   **Pending proof:** framebuffer depth fetch may behave
   differently after OVR implicit MSAA resolves; color+depth
   extensions' presence alone does not prove correct sample
   semantics at this exact point.

2. **Original-draw UI alpha** in `MainEffectAlpha.cpp`, commit
   `5d64124de46760ec2f61583d650ad3b47ffa9ad8`:
   `DrawWithLateCompatibleUIAlpha` wraps original GLES draw calls
   for `DrawArrays`, `DrawElements`, `BaseVertex`, and
   `Instanced` **only if** Bloom OFF + AA-on + no displacement,
   stereo sRGB XR color target, shader classified as
   TextMeshPro/UnityUI/clipped CustomUI by existing uniform
   fingerprints, RGBA writes enabled, and the precise
   original blend factors are
   RGB `ONE / ONE_MINUS_SRC_ALPHA`;
   A `ZERO / ONE_MINUS_SRC_ALPHA` (ADD).
   For these original UI draws only, change A source
   factor `ZERO -> ONE` so the original shader's clipped
   anti-aliased alpha is composited properly; restore the exact
   original blend factors immediately. No geometry replay,
   no RGB blend changes, no FBO switch, and stencil-only
   masks are excluded. This is aimed at accurate UI coverage
   absent the old mask. Log: `GT_OFF_AA_UI_BLEND corrected=...`,
   Android log tag `GTUIMask:E`.
   Source-alpha coverage quality still needs headset/RenderDoc
   proof. No correction for nonmatching atypical UI programs.

**Safety and limitations:** Test B's AA-on `MirrorUIDraw` suppression
remains enabled (earlier flicker resolved), as do working AA-OFF,
Bloom-ON paths. Bloom OFF/AA-on normal compositor opacity should
be restored for depth-writing geometry if ARM depth fetch
reports valid values at the end-of-XR pass. Objects that
produce RGB while writing **neither depth nor alpha** cannot
be precisely reconstructed from the current two channels;
do not claim that particles/trails/depthless UI or HD walls
are 100% correct before captures. No luminance-key guess is
used because that would make passthrough background/glow
incorrectly opaque. HD walls and shockwaves normally disable
AA through GT's displacement policy; test first with
Low/Medium walls, shockwaves disabled. Original alpha takes
priority to preserve intended 0.5 transparency. Remaining
work, if needed: per-shader class coverage for depthless
effects and multisample edge validation; optimize after
graphical parity.

**Test H instructions:** run manual NDK build on
`experiment/bloom-off-depth-probe` (draft PR #4).
Record baseline AA-OFF, then Bloom OFF + AA 2x, test
menu/H&S, sabers, notes, walls, HUD, left/right eyes,
and passthrough in empty space. Try AA 4x only if stable.
Continuous logcat (preferred):
```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GTUIMask:E GraphicsTweaks:I > gt-msaa-test-h.log
```
Stop with Ctrl+C. Observe `GT_OFF_TEST_H_LATE_DEPTH APPLIED`,
`READY lateDepthAware=1`, and optional
`GT_OFF_AA_UI_BLEND corrected` lines. Prefer report which specific
objects/edges have insufficient or excessive alpha; no claim
of visual success without a headset run. If Test H
regresses visuals, Test G source baseline
`6b6f1e993ff8d9e7b2ceb2508dfa18a13370e8a4`
and the two feature commits above make rollback/isolation easy.

## Nov 6 — Test F results and Test G late opaque-alpha diagnostic

User's continuous `gt-msaa-test-f.log` covers
02:50:14.389 to 02:51:16.038 device time, with
AA **OFF until 02:50:33.287**, then AA **2x**
continuously for ~43 seconds (no 4x setting in file).
There are **27 rate-limited BEGIN logs**, **35 LEAVE logs**,
**152 sampled DRAW logs**, and **zero RESTART logs**.
The largest `AA_XR_BEGIN` serial is **3840** at
02:51:16.027, consistent with repeated ~90 Hz passes;
NOT 3840 individually printed complete sequences.

After initial viewport 1680×1760 FBO 76, passes
rotate consistently between three 2016×2112
stereo RGBA8_sRGB + D24S8 XR FBOs:

- FBO **77**, color **397**, depth **400**
- FBO **79**, color **398**, depth **401**
- FBO **80**, color **399**, depth **402**

Every sampled `AA_XR_LEAVE` has **nextFbo=0**,
**lastPath=1**, **lastCount=36**, and 31–34
logged original draws (mean ~32.46). This is
consistent with the EID1132 pointer draw at the
end of AA-on RenderDoc's XR scene pass.
All corresponding clears `AA_XR_BEGIN` are
transparent-black color + depth clears, and
Test E continues to trace immediately preceding
COLOR0 + depth + stencil invalidations. The data
does NOT yet establish `xrEndFrame`, nor whether
a different GL context submits a further overlay.

**Test G:** user requested focus on direct-to-XR.
The isolated `BloomOffMsaaFetch::BeforeTrackedXRLeave()`
callback runs *before* Unity's original
`glBindFramebuffer(GL_FRAMEBUFFER,0)` on a strictly
matched, already-cleared two-view XR FBO with >=16
original draws and AA>=2/Bloom OFF/no displacement.
It **does not rebind an FBO**. Verifies attachment
names/views/format/depth and writes fullscreen
**alpha=1** to the same current stereo FBO, with
RGB mask disabled and depth/stencil/scissor/cull/
blending/alpha-to-coverage/sample-mask disabled,
restoring saved GL state afterwards. Uses existing
Test D forced-alpha shader and `internalDraw`
hook-reentrance guard. It bypasses Test E's
pre-invalidation trace-only mode *only at this
late exit*. No depth/UI texture fetch is used.

`GT_OFF_TEST_G_LATE_ALPHA APPLIED` logs are
submission evidence, NOT evidence of final
compositor alpha. If passthrough becomes completely
opaque, the earlier Test D's timing/invalidation
is strongly implicated; then move to a real
per-object coverage mask with late writes. If
passthrough remains, investigate multiview
implicit resolve and final compositor surface
rather than changing thresholds. This is a
dangerous **visual diagnostic**: could hide the
real-world passthrough; perform stationary/seated.
Stop if broken UI/flicker or reduced frame rate.
Retain Test B UI mirror suppression, AA OFF
working path, and Bloom ON baseline; PR draft.
Manual NDK build not yet verified.

Preferred continuous capture:
`adb logcat -c` then
`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GraphicsTweaks:I > gt-msaa-test-g.log`.
Stop with Ctrl+C. Test AA 2x first.

## Nov 6 — Test F: recognize AA-on direct-to-XR pass and log its exit

**Confirmed in AA-on RenderDoc:** `aaON.rdc`, frame #2324,
FBO **5966** is stereo sRGB XR Texture [23] with D24S8.
At EID704 Unity clears its color to (0,0,0,0) and
depth to 1. EID719 is the depth-only XR occlusion
mesh. EID737 (`glDrawElementsInstanced(240,2)`)
uses GT's `GlowingInstancedHDBloom` shader with
**RGBA writes enabled to that same XR FBO**.
All visible subsequent color-pass events through
EID1132 are indexed draws; no final 3-vertex
CoreBlit is visible in that final XR pass.
The existing final CoreBlit-based AA repair matcher
cannot identify this direct-to-XR route in this
capture. Note: bloom replacement shader activation
is independent of master Bloom, so the shader's name
does not prove bloom is causing alpha loss.

**Test F source changes (read-only):** extend
`BloomOffDepthAudit`'s existing AA-on hooks, scoped
to Bloom OFF + applied AA>=2 + no displacement.
At a **glClear with BOTH COLOR and DEPTH bits**,
query current FBO. If it has 2-view RGBA8_sRGB
color + 2-view D24S8 depth and a positive full-size
viewport, start a direct XR pass:
`GT_DEPTH_AUDIT AA_XR_BEGIN`.
During original draw hooks, count draws and
sample program IDs and draw types:
`GT_DEPTH_AUDIT AA_XR_DRAW`.
A new transparent hook on `glBindFramebuffer`
logs transitions *away* from that tracked FBO:
`GT_DEPTH_AUDIT AA_XR_LEAVE`, with draw count
and final observed draw type/count. If no bind
occurred before the next qualifying clear, log
`GT_DEPTH_AUDIT AA_XR_RESTART`.
An FBO exit is **not** guaranteed to be
presentation; log flags explicitly say so.

**No RGB/alpha/depth writes, FBO switches,
shader compilation, framebuffer invalidation
suppression, or UI sidecar replays** are added.
Test E's pre-invalidate diagnostics continue.
The existing Test B flicker workaround remains.
No AA-OFF/Bloom-ON rendering changes.
The extra diagnostic GL query per AA-on draw may
cost time; remove after collecting evidence.

**User test:** Bloom OFF, AA 2x, no shockwaves/HD walls.
Preferred continuous capture:
`adb logcat -c`; then
`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GraphicsTweaks:I > gt-msaa-test-f.log`.
Inspect `AA_XR_BEGIN`, `AA_XR_DRAW`,
`AA_XR_LEAVE`, and `AA_XR_RESTART`.
A stable LEAVE after scene+UI is a candidate
for a later controlled alpha-only proof,
not a safe output boundary until presentation
is independently verified. Keep PR draft.

## Nov 6 — AA-ON EID737 uses restored bloom shader, draws RGBA directly into XR output

Additional RenderDoc screenshots for `aaON.rdc`, frame
#2324 **EID 737** (`glDrawElementsInstanced(240, 2)`),
show **fragment program**
`GraphicsTweaks/GlowingInstancedHDBloom`, sampling a
512×512 `_BloomPrePassTexture` (R11G11B10 float). The
output is the *same* **FBO 5966** with **XR Texture
[23]** as RGBA8_sRGB color and D24S8 depth/stencil
(2016×2112×2). This time **RGBA writes are enabled**,
blend is **disabled**, and depth is LEQUAL with depth
writes enabled. RenderDoc's XR RGB channel contains
small emissive segments after this event. This is
positive evidence that AA-ON renders some real
color directly into the XR swapchain, unlike EID719,
which was the depth-only occlusion mesh.

**But:** EID737 is a GT glow/bloom replacement, not
a representative non-glow note/body draw. It does
not alone prove every scene object is direct-to-XR
or that there is no later blit. There is still
no evidence that this glow shader is the cause of
missing note/saber alpha.

**Source cross-check:** `ShaderReplacement.cpp`
lists `Custom/GlowingInstancedHD` ->
`assets/shaders/glowing-instanced-hd-bloom.shader`,
and `ShaderReplacement::Apply` enables replacement
based on **ExperimentalBloomShaders** alone, not
the master Bloom setting. `GraphicsTweaksConfig.hpp`
defaults `Bloom=false` but
`ExperimentalBloomShaders=true`. The
`AdvancedSettingsView.bsml` UI labels the toggle
**Restored bloom shaders**, with a hint saying it
requires Bloom to be on; the replacement assignment
code itself does not check master Bloom.
Thus shader names containing Bloom may legitimately
appear even when the main bloom effect is OFF.

**Next cheap no-build A/B:** Keep **Bloom OFF,
AA 2x**, no HD walls/shockwaves, and toggle
**Advanced Settings -> Restored bloom shaders OFF**
while watching if note/saber transparency changes.
This restores original materials' shaders through
`ShaderReplacement::Apply()` and is independently
controllable. If transparency is unchanged, the
replacement is less likely to be the main cause;
if improved, inspect differences in alpha writes
from original vs replacement geometry shaders.
Preserve the UI-mirroring Test B fix. Do not
change code based on shader naming alone.

## Nov 6 — AA-ON EID719 is already on XR FBO, but is depth-only occlusion mesh

User shared two new RenderDoc pipeline screenshots from `aaON.rdc`,
frame #2324, **EID 719** (`glDrawElements(468)`). The
**Framebuffer Output** at this draw is **FBO 5966**,
color **XR Texture [23]** `R8G8B8A8_SRGB` at
2016×2112×2, and depth/stencil **XR Texture [23]**
`D24S8`, same two-eye resolution. RenderDoc may give
both attachment resources the same presentational label;
they are distinct formats. Depth test is **LEQUAL** and
depth writes are enabled, while **the entire RGBA
write mask is disabled (----)**, so this draw cannot
produce visible color or alpha.

The API inspector directly before this draw shows:
`glColorMask(GL_FALSE,GL_FALSE,GL_FALSE,GL_FALSE)`,
`glDepthFunc(GL_LEQUAL)`, and
`glUseProgram(Hidden/Universal Render Pipeline/XR/XROcclusionMesh)`.
Thus **EID719 is Unity's XR occlusion mesh**, setting
depth-only visibility/occlusion at the start of the
XR pass. The preceding **EID 704** is
`glClear(Color=(0,0,0,0), Depth=1, Stencil=0)`,
and the color image is black at EID719, as expected.

**Conclusion:** the AA-on XR framebuffer is already
bound at the very start of the color pass, strongly
supporting direct-to-XR rendering. However the mesh
does **not yet prove** that normal scene geometry is
also rendered straight to XR. The next proof point
is **EID737 `glDrawElementsInstanced(240,2)`** (or
a later representative visible geometry draw):
inspect Fragment Shader and Framebuffer Output,
checking **same FBO 5966 / XR Texture [23]** and
an **enabled RGB/A write mask**. If scene draws do
so and no later full-screen scene-to-XR CoreBlit
appears, the current `BloomOffDepthAudit`
`msaaDirectCandidate` matcher is structurally
incompatible with the AA-on path; it expects a
distinct final CoreBlit consuming the earlier
scene texture. The complete event browser can
be verified if necessary. Avoid declaring the
entire path from EID719 alone, and preserve
Test B's mirroring suppression.

## Nov 6 — AA-OFF EID1192 confirmed as actual GT alpha promotion (source + pipeline match)

User supplied two **Pipeline State** screenshots for `aaOFF.rdc`,
**frame #2040, EID 1192** (`glDrawArrays(3)`):

- **Fragment Shader:** `Program 604`, `Shader 603`.
  Bound **slot 0 `uScene`** is
  `_CameraTargetAttachment_2016x2112x2_R8G8B8A8_SRGB_Tex2DArray_Dyn...`,
  **slot 15 `uDepth`** is
  `_CameraDepthTexture_2016x2112x2_R32_SFloat_Tex2DArray_Dynamic`.
  Both are 2D arrays of 2016×2112 and 2 layers;
  `uScene` uses linear and `uDepth` nearest filtering.
- **Framebuffer Output:** draw **FBO 605** directly attaches
  **XR Texture [20]**, 2016×2112×2, `R8G8B8A8_SRGB`,
  **no bound depth/stencil attachment** in this pass.
  **Write mask is alpha ONLY** (`---A`).
  Blend enabled: RGB `ONE,ZERO,ADD`;
  alpha `ONE,ONE,MAXIMUM`, corresponding to
  `glBlendEquationSeparate(GL_FUNC_ADD, GL_MAX)`,
  `glBlendFuncSeparate(GL_ONE,GL_ZERO,GL_ONE,GL_ONE)`.
  **Depth test disabled.**

This **exactly matches**
`src/RestoredBloom/BloomOffAlphaExperiment.cpp::Apply()`:
the source binds `uScene`, `uDepth`; sets alpha-only
`glColorMask(false,false,false,true)`; uses the above
GL_MAX blend; binds a separate FBO per-eye to `outputColor`;
and replays the same fullscreen triangle for eye 0 then 1.
Thus the prior tentative claim that EID1192 *might* be
the repair is now high-confidence confirmation via state
and source, not merely event ordering. This is the
**working output-stage design**: only after the final
scene->XR CoreBlit, sample R32 depth to promote alpha,
without mutating the RGB or earlier multisample surface.

The code already includes a guarded parallel path:
`BloomOffDepthAudit.cpp` sets `msaaDirectCandidate`
for the **resolved MSAA D24S8** scene, and after the
identified final CoreBlit attempts to call the **same**
`BloomOffAlphaExperiment::Apply()` using
`DepthSource::ResolvedMsaaSceneD24`. However the
Test E headset log shows no `MSAA_DIRECT_CANDIDATE`
or `GT_OFF_ALPHA APPLIED ... MSAA_RESOLVED_D24`
line during AA 2x/4x. **Do not conclude why yet:**
the candidate requires the exact scene source texture,
same scene epoch, matching stereo sRGB target, the
invalidate+one-event order, no R32 copied, and a
valid resolved depth attachment. One of those may
not hold. Further, invalidated D24S8 contents may
be undefined, even when `glIsTexture` is true.

**Best next screenshot:** in `aaON.rdc`, inspect the
*final scene-to-XR fullscreen shader/draw* (potentially
before later indexed UI draws) and report its Fragment
Shader (`_BlitTexture` or other), FBO output texture,
input color texture, two-eye layout, viewport, and
event order vs previous `glInvalidateFramebuffer`.
Check whether an analog of EID1192 exists. The indexed
EID1132 is not itself evidence of a final fullscreen
blit. Focus on matching/repairing the **late output**
rather than replaying a pre-invalidation alpha draw,
and keep the Test B UI sidecar guard intact.

No rendering changes made based on these screenshots;
PR remains draft.

## Nov 6 — Paired normal-menu RenderDoc screenshots: AA OFF has broad saber alpha; AA ON loses it

User uploaded native Meta-fork RenderDoc `aaOFF.rdc` (17 MB)
and `aaON.rdc` (9.5 MB), plus four 2048×1054 screenshots
showing RGB/alpha for *slice 0* of each capture's final
XR output. These screenshots are source evidence; the RDCs
were **not** natively replayed or inspected at draw-level.

- **AA OFF** captured frame **#2040**, output **XR Texture [20]**,
  `R8G8B8A8_SRGB`, stereo **2016×2112×2**. At selected
  **EID 1192** (`glDrawArrays(3)`, late **Color Pass #3**),
  RGB contains Beat Saber logo, UI, and fully colored saber
  models. The A-only view is almost black except **substantial
  solid white saber-body regions and thin accents**, including
  visible opaque white coverage for both sabers.
- **AA ON** captured frame **#2324**, output **XR Texture [23]**,
  same XR dimensions/color format, also slice 0. At selected
  **EID 1132** (`glDrawElements(36)`, scene color pass),
  RGB still contains the logo, UI, and colored saber models.
  The A-only view shows **only the smaller tip/hilt/laser
  fragments**, not the large opaque saber bodies visible in
  AA OFF. The cropped/viewed headset positions are not identical
  across captures; the qualitative coverage loss remains
  evident at the scene's sabers.
- The final selected endpoints are architecturally different:
  AA-OFF screenshot displays a *later fullscreen draw in an
  additional color pass*, while AA-ON screenshot ends on an
  *indexed draw*. This is consistent with the established
  AA-OFF late CoreBlit/R32 alpha-reconstruction path being
  unavailable with MSAA, but **does NOT by itself identify
  EID1192 as the repair pass**. Shader/FBO/pipeline inspection
  is required for that.
- Neither screenshot shows the Test D constant-alpha draw
  at its source event. Therefore this pair **does not prove**
  whether Test D wrote alpha and was later cleared, or never
  affected real output samples. It does independently
  demonstrate an alpha coverage difference in the final
  visible XR-color resource while RGB stays broadly similar.
- The sampled output images show only XR slice 0. Both-eye
  verification remains necessary; capture-local resource
  numbers [20]/[23] are not stable OpenGL identity across files.
  Most UI remains black in the A-only view in *both* screenshots;
  do not claim the UI-alpha reconstruction is visibly complete
  from this pair alone.

**Next discriminating comparison without a build:** in
`aaOFF.rdc`, select **EID1192**, open Pipeline State, record
fragment program, COLOR0 FBO/texture, RGBA write mask and
sampled `_CameraDepthTexture` / R32 binding. For `aaON.rdc`,
inspect the last fullscreen draw before the EID704
`glClear(Color=0,0,0,0,Depth=1,Stencil=0)`, and the last
RGB scene draw before final EID1132; check both
color-target identities and alpha writes. These captures
cannot alone show Test D forced-alpha changes if they
were taken with Test E query-only build. To establish
early-write destruction, use **Test D build** and capture
the injected draw and same locked XR color texture
immediately after draw, after invalidate, after clear.
Do not enable the old alpha injection or shared-depth
UI sidecar for actual gameplay. Existing Test E branch
remains read-only for MSAA and UI-flicker guard stays on.

## Nov 6 — Test E headset log CONFIRMS COLOR0 invalidation and subsequent same-attachment clear

User provided continuous `gt-msaa-test-e.log` (~777 log lines,
01:41:40–01:42:06 on Nov 6, local device time). The query-only
build ran and no `GT_OFF_MSAA_FETCH READY` or `APPLIED` events
were present, consistent with `kTestETraceOnly=true`. The AA
preference was switched OFF → **2x** (01:41:55.999) → **4x**
(01:42:00.441) → 2x (01:42:01.050) → OFF
(01:42:01.430) → 2x (01:42:02.157). The initial
AA 2x 1680x1760 target was skipped for `samples=0`
as expected; at 2016x2112, genuine samples=2 was
confirmed by `GT_DEPTH_AUDIT AA_PRE_INVALIDATE`.
AA4 route also reported actual samples=4; Test E's
per-event logs are deliberately limited after first 16.

**Key verified AA2 event ordering**, original GLES code untouched:

```text
01:41:58.907 GT_OFF_TEST_E_CANDIDATE serial=1 fbo=77 color=397 samples=2
01:41:58.907 GT_OFF_TEST_E_INVALIDATE n=1 candidate=1 fbo=77 color=397 count=3 color0=1 depth=1 stencil=1
01:41:58.913 GT_OFF_TEST_E_CLEAR n=1 kind=glClear candidate=1 fbo=77 color=397 samples=2 rgba=0,0,0,0 colorMask=1111
01:41:58.950 GT_OFF_TEST_E_CANDIDATE serial=2 fbo=79 color=398 samples=2
01:41:58.950 GT_OFF_TEST_E_INVALIDATE n=2 candidate=2 fbo=79 color=398 count=3 color0=1 depth=1 stencil=1
01:41:58.956 GT_OFF_TEST_E_CLEAR n=2 kind=glClear candidate=2 fbo=79 color=398 samples=2 rgba=0,0,0,0 colorMask=1111
01:41:58.979 GT_OFF_TEST_E_CANDIDATE serial=3 fbo=80 color=399 samples=2
01:41:58.979 GT_OFF_TEST_E_INVALIDATE n=3 candidate=3 fbo=80 color=399 count=3 color0=1 depth=1 stencil=1
01:41:58.984 GT_OFF_TEST_E_CLEAR n=3 kind=glClear candidate=3 fbo=80 color=399 samples=2 rgba=0,0,0,0 colorMask=1111
```

Three separate rotating XR FBOs/color textures repeat the same
pattern. Candidate 500 was logged at 01:42:05.590 with
`GT_OFF_TEST_E_CLEAR n=500`; the corresponding
`INVALIDATE n=500` was logged at 01:42:05.557,
candidate 497. These counters reflect limited log sampling
and FBO reuse, not a continuous per-frame trace.

**Interpretation:** the alpha-only Test C/D injection preceded
the original call that *explicitly invalidates* COLOR0 along
with depth/stencil; GL invalidate makes subsequent attachment
contents undefined. A later `glClear(Color=0,0,0,0)` with
`colorMask=1111` on the exact same FBO/color texture would
also reset alpha. **BUT:** this trace does not establish whether
the later clear belongs to the same presented frame or to the
next use of that XR swapchain image. We therefore cannot yet
prove the cause of persistent transparency is specifically the
clear; RenderDoc fixed-texture inspection at a normal-menu
AA2 captured frame (both stereo slices) is the next highest
value check. Compare RGBA/alpha at injected Test D
`glDrawArrays(3)`, after the exact COLOR0 invalidate,
after the clear, and before final presentation; one may
need to replay the prior Test D QMOD rather than Test E
because Test E deliberately issues no new alpha draw.
Do not reenable COLOR0 invalidation suppression: prior
tests changed visible UI/timing and were not conclusive.

**Engineering direction:** stop tuning the old pre-invalidate
depth shader or RGB-keying. Locate a validated *later,
presentation-adjacent alpha write* or a correctly resolved
out-of-place alpha composition. No rendering code was
changed on review of this log. Test B sidecar-off UI flicker
fix remains in the branch, as does AA-OFF R32 path.

## Nov 6 — Test E: read-only MSAA color attachment lifetime trace

User-confirmed visual Test D result: **even a constant-1.0 alpha
fullscreen draw did NOT hide passthrough** at AA-on, although log
showed Test D shader READY and hundreds of APPLIED draws (2× and
4×). Therefore alpha threshold / near-depth filtering is not
sufficient to explain the failed AA-on result. APPLIED does not
prove a surviving pixel write.

**Concern:** the injection runs just BEFORE the original
`glInvalidateFramebuffer`. Prior AA logs documented original
attachments `GL_COLOR_ATTACHMENT0`, depth, and stencil, so
COLOR0 may immediately become undefined. The OVR multiview MSAA
extension also does not guarantee preserving implicit sample
storage through mid-frame resolves. The earlier RenderDoc loading
capture showed both a candidate post-injection clear and
conflicting texture-viewer persistence, so do NOT assert the
color-clear effect holds in every menu frame.

**Test E code:** retain Test D shader source but perform **no
shader compilation/draw, no alpha writes, no FBO reattachment
or changed invalidation**. `BloomOffMsaaFetch::BeforeDepthInvalidate`
identifies the same strict two-view sRGB/D24S8 MSAA targets, then
logs `GT_OFF_TEST_E_CANDIDATE` and returns before the write.
The existing `glInvalidateFramebuffer` hook logs the *original*
attachments as `GT_OFF_TEST_E_INVALIDATE`, including `color0`.
Two new read-only hooks on `glClear` and `glClearBufferfv`
pass unchanged to the native GL functions, and log color clears
of a remembered exact candidate FBO + COLOR0 texture as
`GT_OFF_TEST_E_CLEAR` with RGBA clear value and color write mask.
The probes are log-rate-limited, skip AA-OFF/Bloom-ON, and require
the exact previously detected color texture.

**Interpretation limitation:** a matching later clear might
occur when the *same XR swapchain image is reused in a future
frame*. `frameBoundaryUnknown=1` is explicitly logged; do not
conclude a same-frame erase from the chronological log alone.
A normal-menu RenderDoc capture of that exact COLOR0 target across
events is still the strongest evidence. If COLOR0 is invalidated
immediately, an early alpha write is intrinsically unsuitable
regardless of how the threshold is tuned; next repair should
occur after the last destructive pass/at final XR presentation
boundary. No attempt to suppress Unity invalidation again.

User preference: **continuous logcat**:
`adb logcat -c`, then
`adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GraphicsTweaks:I > gt-msaa-test-e.log`,
stop with Ctrl+C. Observe H&S stability and exact log events,
not opacity changes (Test E is query-only). Manual NDK workflow,
same experiment branch, draft PR unmerged.

## Nov 5 — Test D live log readout (visual verdict: still transparent)

User attached continuous `gt-msaa-test-d.log` (583 lines, approx
23:56:57–23:57:14 local device log time), produced by the Test D
forced-opaque-alpha build. **Shader initialized** at 23:57:05.742:

`GT_OFF_MSAA_FETCH READY program=92 vao=5 twoViews=1 testDForceOpaque=1 coherentFetch=0`

At 23:57:05.653 the applied samples switched from AA OFF to
**2x**; EIDs/GL logs show `GT_OFF_MSAA_FETCH APPLIED` beginning
at serial 1 on a two-view stereo 2x FBO. At 23:57:06.320 samples
switched to **4x**. The latest rate-limited visible application
line is serial **500** at 23:57:11.504:

`GT_OFF_MSAA_FETCH APPLIED serial=500 fbo=111 color=476 depth=479 samples=4 eyes=2 ui=0 alphaOnly=1 testDForceOpaque=1 nearDepthExcluded=0 noCopies=1`

No compile, link, or init failure is present. An initial `SKIP`
at 1680×1760/samples=0 was safely gated out; subsequent
2016×2112 two-view MSAA targets passed. Logging is intentionally
rate-limited; the 500 serial is an accumulated draw count, not
500 separate log lines. The file confirms the diagnostic source
flag was active and its draw submitted on AA 2x/4x; it does
**NOT** prove that alpha writes landed in pixels or survived
Unity's subsequent clear/composition.

**User-confirmed visual verdict:** passthrough remained visible,
with notes/sabers still transparent during Test D's forced alpha=1.
The applied GL draw and shader selection therefore do NOT prove a
surviving output alpha write. This points to draw target/resolve or
later invalidation/clear, not just the Test C depth predicate.
Test E observes these operations without adding another GPU write.
Keep Test B UI-flicker fix. For future user
tests, use their preferred **continuous** `adb logcat -c`,
then `adb logcat -v time -s GTBloomOffAlpha:I GTAlphaHook:E GTBloomDepthAudit:I GraphicsTweaks:I > file.log`
until Ctrl+C, not post-hoc `-d`.

## Nov 5 — Test D: constant alpha=1 diagnostic (MSAA only)

**Test C headset result:** AA 2x remained transparent despite repeatedly
logged `GT_OFF_MSAA_FETCH APPLIED`. Alpha read/write might be
ineffective or lost in a later Unity clear, or the earlier threshold
condition might be wrong. This diagnostic separates these possibilities.

**Test D source:** `BloomOffMsaaFetch.cpp` retains the original Test C
fragment shader but selects `kForceOpaqueFragment` while the
compile-time `kTestDForceOpaqueAlpha=true`. This writes
`vec4(0,0,0,1)` to the **original** stereo XR/MSAA framebuffer using
the existing full-screen triangle. RGB writes remain GL-masked off.
The diagnostic deliberately **does not fetch framebuffer color or depth,
does not sample UI**, and should not be interpreted as supporting correct
geometry classification. To keep the test robust to optimized-out
uniforms, the shader-init checks and uniform uploads are conditional
on the old shader being selected.

**Scope:** The prior `WantsMsaaDirectRepair()` checks, stereo view
count/format/sample/attachment checks and before-depth-invalidate hook
are unchanged. Bloom ON and AA OFF are untouched. Test B's
`MirrorUIDraw` AA-on suppression stays enabled: no new shared D24S8
FBO switches.

**Expected behavior:** if these alpha writes reach final composition,
passthrough should disappear across the viewport (even in areas that
should normally stay transparent). If geometry is still transparent,
the issue is not the original alpha threshold alone, and a later
color clear, target mismatch, or failed/per-sample write remains possible.
`APPLIED` alone proves only GL submission. Distinctive log fields:
`testDForceOpaque=1 nearDepthExcluded=0` on `APPLIED`, and
`testDForceOpaque=1` on `READY`. Test Bloom OFF/AA 2x first, then
4x only if stable; watch for UI flicker/regression. Revert this
commit to return to Test C, or `5a38511` for Test B-only baseline.
Do not merge the diagnostic.

## Nov 5 — Test C: reactivate same-FBO MSAA alpha after UI sidecar isolation

**User-confirmed outcome of Test B:** skipping the Bloom-OFF + AA-on
`MirrorUIDraw` replay fixed the H&S/menu UI flicker. Retain that guard.
This does **not** establish that AA-on passthrough transparency works.

**Test C, experimental only:** set
`BloomOffMsaaFetch.cpp::kAllowUnverifiedMsaaInjection=true` to
retry the previously compiled OVR multiview framebuffer-fetch
alpha shader in the original XR draw FBO. The strict Bloom-OFF,
AA>=2, two-view sRGB D24S8 and live MSAA depth-invalidation gates
remain unchanged. The shader only writes alpha via framebuffer fetch;
RGB color mask remains disabled. No UI mirror is re-enabled and the
unsafe alternate-FBO shared-D24S8 switch remains disabled.

**Crucial limitation:** a prior loading-scene RenderDoc capture showed
the early injected marker being overwritten by a subsequent Unity
color clear. Successful `GT_OFF_MSAA_FETCH APPLIED` therefore only
means the draw was submitted. If notes/UI are still transparent despite
APPLIED, we must identify a *later* output boundary rather than infer
that the depth-fetch shader failed. The skipped UI sidecar also means
this test does not establish restored UI opacity.

**Test at Bloom OFF, no HD walls/shockwaves, AA 2x first; then 4x.**
Check on-headset notes/sabers, transparent walls, XR eye boundary,
menu/UI stability, and actual passthrough. Look for
`GT_OFF_MSAA_FETCH READY/APPLIED/SKIP/COMPILE_FAILED/LINK_FAILED`
with `GTBloomDepthAudit` logs. If any regression is seen, restore
the Test B-only commit `5a38511`. No automatic CI on PR branches;
manually dispatch Actions/NDK build. Draft PR; do not merge.

**Current behavior (Nov 4, 2026, experimental draft PR #4):**
Bloom OFF automatically uses the R32F-depth-driven, alpha-only repair
on the **first and every subsequent OFF activation**. There is **no A/B
baseline/repair alternation and no need to toggle Bloom ON/OFF** to
activate the fix. Bloom ON's existing MainEffect composite is unchanged.

The user now visually confirms opaque **notes and sabers**, and
correct **Transparent, Textured, and High/distorted walls** in Bloom OFF.
The latest log (`gt-bloom-off-hd-auto-repair.log`) shows the
`variant=AUTO_REPAIR` mode with thousands of valid stereo
`GT_OFF_ALPHA APPLIED` passes, including HD wall-sidecar frames and
wall-free frames, with no `HD_SKIP` in that recording.
The user subsequently confirmed **UI coverage and the XR occlusion-mesh
near-depth exclusion also work** at AA OFF. The only remaining visual
correctness issue before the performance audit is the AA-on path.
The HD path still warrants wider testing/performance review before merge.

## Nov 5 — UI draw match established; duplicate is GT's alpha-only sidecar

The second screenshot batch establishes a tight GL draw match:
**good frame #3692 EID 890** vs **bad frame #3691 EID 992** are
both `glDrawElementsBaseVertex(90)` for the blue CONTINUE button
background. Both use VAO 25, vertex buffer 1098, vertex shader 1110,
fragment shader 1111, same `_MainTex` ASTC texture, nearly identical
post-VS clip coordinates, 2016x2112 viewport, no scissor or face
culling, RGBA color mask, alpha blend with RGB
`ONE / ONE_MINUS_SRC_ALPHA`, alpha `ZERO / ONE_MINUS_SRC_ALPHA`,
`GL_LEQUAL` depth test enabled, depth writes disabled, and
stencil test `ALWAYS` with Keep ops. These are source- and
screenshot-grounded matches: live pipeline state alone does NOT
establish that every fragment survives shader clip/discard or
depth testing. Good draw writes button RGB; bad equivalent does not.

Original destination:
- good 890: FBO 1089 -> stereo sRGB **XR Texture [9]** with
  attached D24S8 XR Texture [9];
- bad 992: FBO 1068 -> stereo sRGB **XR Texture [8]**
  with attached D24S8 XR Texture [8].
The different FBO/texture indices refer to different frame-local
XR image objects and are NOT a proven error.

**Bad EID 1001**, the second 90-index draw, uses the same mesh,
shader, UBO and input texture but instead binds **FBO 1037**,
color **Texture 1078** (`R8G8B8A8_UNORM`) with only **alpha writes**
enabled and **the same XR Texture [8] D24S8 depth/stencil
attachment**. The untouched scene target is not being drawn in RGB
there; its RGB viewer being black is *expected*.

This is directly explained by the actual source in
`src/RestoredBloom/MainEffectAlpha.cpp`:
`MainEffectAlpha_DrawElementsBaseVertex` first performs the
original draw and then invokes `MirrorUIDraw`.
`PrepareUIMask` (lines ~1507-1542) creates a separate stereo
RGBA8 UI mask FBO with the original scene depth/stencil texture
attached. `MirrorUIDraw` (lines ~1628-1666) rebinds the mask FBO,
sets depth/stencil **writes** off (but does NOT disable their tests),
sets `glColorMask(false,false,false,true)`, replays the original draw,
then attempts to restore its FBO, color mask, blend, depth mask, and
stencil write masks. This code-level mechanism exactly matches
bad EID 1001.

**High-value new suspicion:** The bad frame has sidecar UI replays
while the good frame's corresponding button draw appears only
on the original XR FBO. The code's repeated switching of FBOs
while sharing the same stereo D24S8 attachment is a credible
*unproven* cause of tile-memory/depth preservation problems on
the Quest GPU. The fact that the original button draw at bad EID
992 is already invisible means the mirrored draw at 1001 did not
directly paint it away, but earlier such switches may matter.
`GL_LEQUAL` is a leading discriminating test: an incoming
button depth near the far range (clip z/w ~0.946 good,
~0.949 bad; window depth approximately ~0.973–0.975
given -1..1 clip depth) could be rejected if the shared
D24S8 contains closer stale depth. Alternative possibilities:
UI shader clip/discard and per-draw uniform changes or
a driver replay issue. We have not measured the relevant
D24S8 value at the button pixel.

**Next no-rebuild check:** at good EID 890 and bad EID 992,
inspect the D24S8 XR attachment (both stereo slices) at
the *button's expected screen position*. Compare stored
depth to the incoming button depth and inspect Pixel History
only as supplementary evidence (Meta replay limitations).
If depth clearly differs and the bad pixel is closer than the
button, depth rejection is supported; if depth is similar and
~1.0 both times, inspect fragment shader clip/uniforms.

**Best subsequent controlled build:** temporarily disable only
the Bloom-OFF AA-on `MirrorUIDraw` sidecar while preserving
the original UI draws, Bloom ON and AA OFF paths. Compare
H&S flicker on the same settings. This A/B test can isolate
sidecar interference without further invasive RGB or
COLOR0 changes. It may temporarily remove the UI coverage
mask, so do not judge passthrough UI opacity from that probe.
No rendering code was changed during this investigation.

## Nov 5 — Paired H&S captures: RGB UI loss, NOT just alpha; already absent at EID 1046

The user supplied eight follow-up RenderDoc screenshots comparing the
consecutive AA-2x H&S captures. Critical observation: switching
Texture Viewer to **RGB-only** shows complete health/safety text
and the blue CONTINUE button in `not bugged.rdc` (frame #3692,
XR Texture [9], end EID 968), but in `bugged.rdc` (frame #3691,
XR Texture [8], end EID 1121) only the upper warning content
remains and CONTINUE/lower UI are absent **from RGB itself**.
This is not simply a scene UI which is rendered with RGB but
alpha=0.

The separate **alpha-only** screenshots show very similar,
mostly-black UI alpha in BOTH the visually complete and visually
incomplete frames; the controller ray and some tiny points remain
bright. Thus the low alpha displayed in the static RenderDoc
viewer is **not the factor distinguishing these two frames**.
It may represent a separate compositor-alpha issue or a Meta
RenderDoc multiview replay limitation; don't falsely infer
that all visible UI is correctly alpha-encoded in the final
submitted swapchain.

The user also inspected the bad frame at several checkpoints:
- **EID ~818 / beginning color pass #2:** visible background
  but no H&S warning yet. This is plausible before the UI draws.
- **EID 1046 (still in pass #2):** upper warning text is already
  present but the bottom/CONTINUE are **missing**.
- **EID 1055 / near boundary to pass #3:** an additional
  target `Texture 1078`, `R8G8B8A8_UNORM`, 2016x2112x2
  appears black. This is *not* in itself the XR sRGB output
  shown at EID 1046; it should not be assumed to erase UI.
- **EID 1121 / final bad output:** XR Texture [8] still has
  the same truncated UI. The extra third color pass did NOT
  visibly delete the lower UI, because it was missing already
  at EID 1046.

Leading *unproven* explanations: missing or clipped UI draw
batches, varying viewport/scissor/stencil/depth or UI geometry,
or scene/render ordering and stale rendering state. Do not
treat this as merely an alpha reconstruction threshold problem,
and do not blame the third pass solely because the bad frame
has more events. The paired screens do not yet establish the
specific first missing draw or why its state differs.

**Next prioritized no-code investigation:** in the GOOD capture,
scrub the warning-panel draw events between EIDs 712–968 to
identify the exact draw where CONTINUE (or the missing lower
text) first appears. Inspect its shader, vertex/index buffer,
scissor/viewport, blend, stencil, depth, and framebuffer output
state. Then find the equivalent shader/geometry batch in BAD
capture, around 827–1055 (or its later pass) and compare
whether it is absent, drawn with offscreen/scissored geometry,
or targeted to a different FBO. Use Pixel History only as
supplementary evidence: it previously omitted known diagnostic
draws in this Meta multiview-MSAA replay. Cross-check eye
slice 1 independently.

This is a source-evidence correction to the original
"alpha missing causes flicker" interpretation. The original
Bloom-OFF+AA transparency issue remains separate/unresolved;
the unverified in-place AA MSAA shader remains quarantined.
No RGB diagnostic injection or color invalidation override.

## Nov 5 — Paired consecutive H&S captures: lower UI absent vs complete

User has finally captured **two consecutive render frames** in
the same AA-2x H&S screen via delayed RenderDoc capture:

- `bugged.rdc`: RenderDoc **frame #3691**, approximately
  **40.7 MiB**, final recorded draw **EID 1121**,
  XR Texture **[8]**, 2016x2112x2,
  and **3 displayed color passes**. The warning title and
  upper text are present; lower warning content and the
  blue **CONTINUE** button are missing. The sky/background
  and controller pointer survive. This captures the user's
  transient, region-limited missing-UI symptom.
- `not bugged.rdc`: **frame #3692**, approximately **23.0 MiB**,
  final recorded draw **EID 968**, XR Texture **[9]**,
  2016x2112x2, and **2 displayed color passes**.
  Full warning text and the Continue button render.
  Texture indices are capture-local identifiers; [8] vs [9]
  is not automatically an XR swapchain-image mismatch.

Both files are valid `RDOC` containers. This is the first
captured side-by-side **actual defective and complete UI**
comparison, not just transient headset video. It establishes
that the visible output differs between consecutive frames
while environment remains. It does **not** establish whether
the missing portion's **RGB** was never drawn, whether output
alpha is zero, or whether a later pass overwrote/cropped it.
The RenderDoc screenshots show combined RGBA presentation;
we have not seen explicit RGB-only or alpha-only views yet.
The additional bugged color pass/event count is a meaningful
correlation, not proof of causation.

Next **no-rebuild** comparison in RenderDoc:
1. At EID **1121** (bugged) and EID **968** (good), view
   exact XR color outputs in **RGB-only with A disabled** and
   **A-only**, **both array slices**; fix zoom/pan and compare
   warning content and Continue-button region.
2. Bugged capture: inspect output at end of **color pass #2**
   (around EID 818) and just before/after start of **color
   pass #3** (around EID 1056), then final EID 1121.
   Compare good pass #2 ending at 968. Identify the
   FBOs, attachment IDs, first missing UI draw or later
   write, rather than assuming pass #3 is culprit.
3. If the RGB is absent too, investigate UI draw coverage,
   viewport/scissor/batch/geometry and pass ordering rather
   than alpha alone. If RGB exists but alpha is missing,
   focus on UI mask/alpha repair/final XR compositing.
   Compare RGBA attachment content (not just compositor
   presentation) because older Meta RenderDoc replay had
   inconsistent pixel-history on MSAA multiview.

Do not inject magenta or modify framebuffer invalidation again.
Keep the unverified `BloomOffMsaaFetch` disabled and PR #4 draft.

## Nov 5 — CRITICAL VIDEO CORRECTION: H&S warning UI flickers off on alternate frames

A later user follow-up specifically called out health-and-safety UI
**flickering** in the same 38-second headset video
(`com.oculus.vrshell-20261105-195922-0.mp4`); the previous
review had missed this due to sparse sampling. Frame-by-frame
inspection at approximately **19.64–21.27 seconds** shows a
sustained repeating pattern:
- One decoded frame: blue `HEALTH AND SAFETY WARNING` title,
  white warning text, and blue `CONTINUE` button visible;
- The adjacent decoded frame: **all of those UI elements gone**,
  while the blue/black environment and stars remain visible;
- The next frame: UI reappears.

The panel repeats this alternating presence/absence around **30 Hz**
in the approximately 60fps recorded stream. Similar missing-UI
frames recur after ~22.84 seconds before the warning transition.
This is **not merely a gradual fade or consistently black static
alpha**. It is temporal instability of the UI's visible contribution,
and should be analyzed independently from the EID 1006 static RGB
and alpha views. The footage does not establish whether the UI
geometry failed to render, the XR swapchain image differs on
alternating frames, or an alpha/compositor path intermittently
makes it invisible. In particular, don't assert that the frame
rate proves stereo eye alternation or that the alpha shader
is conclusively responsible.

**Next priority:** capture short sequences of *consecutive*
H&S UI frames (or time-adjacent GPU frames) at Bloom OFF + AA 2x,
including a UI-visible frame and an immediately UI-invisible frame.
Compare the exact stereo XR color/alpha attachment identities,
array slices, final blit/clear timing, and UI draw output/sidecar
availability. A single EID 1006 normal-menu RDC cannot show the
temporal failure alone. Keep the unsafe in-place MSAA injection
quarantined and preserve the working AA OFF and Bloom ON paths.

## Nov 5 — Normal-menu AA 2x capture `aaaaaaaa.rdc` + headset video

The user supplied a **new, populated normal-menu frame** recorded
with the safety-cleaned experiment branch, plus `com.oculus.vrshell-20261105-195922-0.mp4`
(~38 seconds) and two RenderDoc screenshots of **EID 1006**.
The headset recording runs through the RenderDoc startup scene,
Beat Saber intro, safety/health screen, then normal menus.
The Graphics Tweaks menu visible near 36 s shows **Bloom OFF,
AA 2x, Menu Resolution 1.2 (2016)** (not the initially requested
1.0x), and Transparent walls selected. The UI is actually visible
on headset by the end of this recording; no evidence of the
permanent UI blackout seen in the invasive magenta-clear build.

RenderDoc Meta fork v68.18, capture frame #2049:
**XR Texture [14]**, `R8G8B8A8_SRGB`, **2016×2112×2**,
shows a populated Beat Saber logo/main-menu scene in RGB near the
last recorded draw **EID 1006**, including song mode icons and
controller pointer. Switching to **alpha-only** at the same event
makes the image almost entirely black; only a thin bright pointer
remains. This is strong *viewer-level evidence* of a missing
or near-zero alpha channel in an AA 2x XR image despite visible
scene RGB. Do not equate viewer blackness with **final submitted**
XR alpha until the actual target identity, event timing, and
both array slices have been verified: the headset video shows
visible UI, and this older RenderDoc fork previously displayed
inconsistent OVR MSAA replay/pixel history.

Current **code-level** distinction: the invasive
`BloomOffMsaaFetch` injection remains **disabled** by
`kAllowUnverifiedMsaaInjection=false` in safety commit
`47cd6f8`. But `BloomOffDepthAudit` still contains an
independent `MSAA_RESOLVED_D24` post-CoreBlit alpha path,
which samples the 2-layer D24S8 texture after a depth
invalidation. Missing output alpha could reflect stale/undefined
depth or failed UI-source matching, but the RDC screenshot
alone does NOT prove whether that pass executed, what its
sampled D24 values were, or whether other later writes replaced it.

**Targeted next inspection:** using this existing normal-menu
RDC, locate the last `Hidden/Universal Render Pipeline/CoreBlit`
full-screen draw and its output texture, then examine the
same exact stereo XR texture before/after CoreBlit and at
EID 1006, RGB and A for **both slices**. Check D24 depth
texture validity/source at the repaired draw and compare
framebuffer Color0 identity. Confirm `GT_OFF_ALPHA APPLIED
depthKind=MSAA_RESOLVED_D24` via matching log if available,
or record branch trace in a read-only build; do not claim
success based on GPU command submission alone. No diagnostic
RGB writes, COLOR0 invalidation changes, or new full-screen
depth copies are justified yet.

## Nov 5 — RenderDoc CONFIRMS EID 527 clears the same draw framebuffer

User supplied **Pipeline State → Framebuffer Output** screenshots for
**EID 508** (direct magenta clear probe) and **EID 527** (Unity's
transparent-black `glClear`). Both show **Draw FBO Framebuffer 4794**
with the same Color0 **XR Texture [24]**, `R8G8B8A8_SRGB`,
`2016×2112`, **array size 2**, and D24S8 depth/stencil array.
At EID 508 the color texture displays the opaque magenta test square.
At EID 527 the *same FBO and Color0* are still bound, and the viewer
shows black. The intervening API sequence includes
`glClearColor(0,0,0,0)`, `glClearDepthf(1)`, `glClearStencil(0)`,
then `glClear(...)` at 527. Color write mask is RGBA, and earlier
`glDisable(GL_SCISSOR_TEST)` (EID 517) precedes the clear.
Thus this capture gives direct, strong evidence that the color clear
at EID 527 overwrites the earlier magenta pixels. The earlier D24S8
view at EID 522 was a different **attachment view**, not proof that
that invalidate itself erased the color.

This pinpoints a **render-pass ordering problem for the copy-free
injection**: a color/alpha repair inserted immediately before the
depth-invalidate at EID 522 cannot survive EID 527's new color clear
in this captured loading-void sequence. The conclusion does NOT
prove that the complete normal-menu/gameplay render path is
identical, nor fully explain temporary disappearance of the menu UI.

**Implications:** Do not restore COLOR0 invalidation suppression,
which did not protect against a subsequent `glClear`. Do not broaden
the original framebuffer-fetch draw or increase depth copying.
Instead locate the *last color clear / final XR CoreBlit* and determine
where valid resolved scene depth, color, and UI coverage coexist.
Capture a fully populated normal-menu or gameplay frame (AA 2x,
Bloom OFF) using safety-cleaned build; compare actual render target
lifetimes with the known-good AA OFF case. Only then consider a
new, narrowly guarded, alpha-only insertion after the last relevant
clear. The quarantined AA code and PR #4 remain unmerged.

## Nov 5 — Fresh controlled replay identifies EID 527 as likely subsequent color clear

The user reopened the existing `magenta.rdc` and provided a fresh
ordered Event Browser inspection, with the following observations:

- **EID 502:** XR color attachment, `R8G8B8A8_SRGB`, already
  displays the magenta square, despite earlier Pixel History
  claiming `RGBA (0,0,0,0)` at the central sample.
  The square's *origin* within this capture remains unproven.
- **EID 507:** magenta square remains in the XR color viewer.
- **EID 508:** magenta square remains following the explicit
  scissored `glClearBufferfv` diagnostic.
- **EID 522:** the viewer switches to a **D24S8 depth/stencil
  texture**, not the sRGB color image. The black image at this
  event is NOT evidence that invalidation removed magenta color.
- **EID 527:** viewer returns to an **R8G8B8A8_SRGB** XR color
  output, now entirely black. The API list shows Unity's
  `glClearColor(0,0,0,0)`, `glClearDepthf(1.0)`,
  `glClearStencil(0)`, and `glClear(...)`.
- **EID 539:** following the XR occlusion mesh draw (with color
  writes disabled), the viewed XR color output remains black.

This sequence is more repeatable than the earlier comparison
and strongly suggests Unity begins a new pass by clearing
the color attachment at EID 527, explaining why an earlier
MSAA in-place magenta write cannot be relied on to reach
the final image. Confirm the **actual GL framebuffer attachment
resource ID** at EIDs 508 and 527 in Pipeline State before
calling that specific clear the proven overwrite: `XR Texture
[24]` may be a viewer/output-slot label rather than a unique
underlying GL texture ID.

The captured frame is a **loading void**, not a normal menu,
so it cannot by itself identify what removes UI alpha during
normal rendering. Follow-up should inspect a fully rendered
menu's final `CoreBlit`, resolved XR output, and UI sidecar
source matching; do not re-enable the diagnostic writes or
change the working AA OFF/Bloom ON code.

This update **supersedes older suggestions** that EID 522
directly erased the marker. Safety quarantine remains in place
and PR #4 is still draft.

## Nov 5 — Pixel History omits EIDs 507/508 and replay output differs at 539

User supplied new screenshots for Event Browser EIDs **507**, **508**,
and **539**, with a locked **XR Texture [24]**, slice 0, and
Pixel History for **(1008,1063)**. They accidentally moved the
pixel-selection cursor while exploring the image, but selected
locations remain within the square; Pixel History's title still
reports (1008,1063) in all supplied screenshots.

At EID 507 the viewer shows the magenta square, but Pixel History
still shows only **EID 502**, with shader output and texture before/
after all **RGBA 0**. The same holds at **EID 508**, the
`glClearBufferfv` magenta write. At **EID 539**, the newly
displayed XR Texture is **black**, yet Pixel History remains
unchanged at EID 502. In an *earlier inspection of the same
capture at EID 539*, the XR Texture viewer displayed magenta.
Therefore both the history reconstruction and the apparent texture
contents depend on replay/inspection conditions, or the viewer
may show undefined contents; NO stable temporal overwrite has been
proven. Do not use this Pixel History to justify new shader/alpha
fixes. An upstream OpenGL RenderDoc issue (#3760, Jan 2026)
also reports missing history for a visibly rendered pixel, but
that issue does not establish the cause in Meta's older fork.

**Suggested next step:** close/reopen the capture, avoid Pixel History,
keep a locked XR Texture tab and fixed slice/pan/zoom, navigate
directly 502 -> 507 -> 508 -> 522 -> 527 -> 539 to check for
repeatable disappearance. If available, export the exact XR
texture slice per event and compare actual pixels. Inspect
Color0 framebuffer identity and post-invalidation resolve path
at 522 and 527, and compare against a *normal menu capture*
instead of a black loading-void frame.

Render code remains quarantined, no current test justifies
re-enabling the injection or COLOR0 preservation.

## Nov 5 — Locked XR texture vs EID 502 Pixel History contradiction

The user locked **XR Texture [24]** in a separate texture tab and
selected Event Browser **EID 3**; the viewer still displayed the
magenta square despite EID 3 being a VR-layer submission marker and
the current color output being Backbuffer Color. This does NOT
establish magenta was written during the captured frame before
EID 502; cached previous-frame or replay-state contents remain
possible.

More decisive screenshot: with Event Browser EID **502** selected,
Pixel History on XR Texture [24], **(1008,1063), slice 0**, shows
**one fragment touching that pixel**, with **Tex Before RGBA
(0,0,0,0)**, **Shader Out RGBA (0,0,0,0)** and **Tex After RGBA
(0,0,0,0)**. Yet the *locked texture viewer* shows an opaque
magenta square at that location. This discrepancy is not proof
that EID 502 wrote magenta, and does not prove the texture viewer
is chronologically accurate for OVR multiview MSAA.

RenderDoc pixel history intentionally includes modifications
**only up to the current selected event**. At EID 502 it does
NOT include the explicit marker shader draw at EID 507 or
direct-clear experiment at EID 508. EID 502 is the original
AA alpha-only repair and a zero shader output there can be
consistent with untouched/empty loading-void pixels.
Do NOT infer EID 507 or EID 508 failed from this screenshot.

Next user-side, NO code change: with the same locked XR texture
and same picked center pixel/slice, select **EID 507** then
reopen **History**; repeat at **EID 508**, and optionally EID
539. Compare which events appear and the *actual Tex After*
and *shader output* values, watching for mismatches with the
texture viewer. If Pixel History still omits 507/508 despite
the magenta display, treat older Meta RenderDoc OpenGL
multiview-MSAA replay/history as possibly unsupported for
these writes and avoid deriving a new alpha formula from it.
The safety rollback is still required.

## Nov 5 — RenderDoc event-selection clarification (EIDs 2/3 versus API Inspector EID 4)

User's later screenshots show EID **2** and the VR-layer marker EID **3**
selected in the **Event Browser** with the Texture Viewer displaying
**Backbuffer Color (4128x2208)**, which is black and NOT the stereo XR
render target. In the third screenshot **Event Browser selects draw EID
502**, while **API Inspector** highlights sub-event EID **4**
(`glDisable(GL_DEPTH_TEST)`). RenderDoc's API Inspector lists the API
calls leading up to its selected action; merely highlighting EID 4
there does **not** independently replay XR Texture [24] as it existed
after API call 4. Thus the third screenshot does NOT prove magenta
existed at the start of the captured frame.

RenderDoc's Texture Viewer normally follows the **currently bound
output slot**, which may switch between Backbuffer Color and
XR Texture [24] when navigating EIDs. The earlier EID-by-EID comparison
is valid only while watching the **same resource**. To compare, at
draw EID 502 open XR Texture [24] in a **new locked Texture Viewer
tab** (double-click or context menu); then select earlier actions
and observe both slices at fixed pan/zoom. If supported, use a
picked magenta pixel's **History** to identify modifying draws.
Capture-start texture contents may be restored from previous-frame
data or not retained in replay; do not assume a square shown before
the in-frame marker is new to the frame, or that black backbuffer means
the XR target is black.

No change to the quarantined AA-on code is justified by these screenshots.

## Nov 5 — RenderDoc FOLLOW-UP: persistent magenta and undefined slice-1 content

After uploading EID-by-EID RGB and alpha screenshots from
`magenta.rdc`, the user observed unstable-looking blue/black striped
regions in **slice 1** and an apparently moving magenta position when
changing events. Some of this apparent motion can result from the
Texture Viewer's pan/zoom/scroll position; the stripes themselves
should NOT be assumed to represent valid scene pixels.

**Important correction:** magenta is ALREADY present in the XR
Texture [24] at **EID 502**, which is the *alpha repair draw*
before **EID 507**, the explicit magenta shader-marker draw,
and before **EID 508**, the direct scissored magenta clear.
Therefore a screenshot of magenta at EID 507 cannot prove that
this frame's marker shader created those pixels. A square may
have persisted from a previous frame, or the replay/viewer may
expose stale or undefined contents. More specifically, RGB and
alpha-only views show a square (magenta and white respectively)
at both EIDs 502 and 507. This retracts the older assertion below
that EID 507 alone proves the shader's magenta branch.

The square remains visible in the *same selected XR Texture [24]*
through **EIDs 508, 522, 527, and 539**, so the screenshots
do NOT demonstrate a later erase at EID 527. At EID 546 the
Texture Viewer has switched to **Backbuffer Color (4128x2208)**,
not XR Texture [24]; the all-black backbuffer is NOT evidence
that the XR texture was cleared. The captured frame is a
loading/black-void frame with very few color-rendering events;
it does not contain enough normal-menu UI draws to diagnose
the eventual menu disappearance by itself.

Slice 1 shows thin blue/black (and in alpha, gray/black) bands,
especially at higher viewer zoom, with the square sometimes at
the texture-view edge. The OVR multiview MSAA extension inherits
implicit resolves and permits invalidated implicit multisample
data to become undefined. A RenderDoc fork/replay limitation is
also plausible. Do NOT classify the stripes as actual application
geometry, depth, or stable alpha without verifying with a
separate capture/texture export. The original unmodified game
and current safe rollback have not been shown to exhibit these
stripes.

**Best next validation:** at EID 0 or immediately before EID
502, inspect XR Texture [24], both slices, at a fixed zoom/pan
and note whether the magenta square is already present. Then
compare a **normal-menu AA 2x frame**, in which actual menu
UI draws are recorded, against AA OFF. In that capture inspect
the CoreBlit source and resolved output (RGB and alpha for each
eye). No more color writes or invalidation overrides until the
real missing-alpha stage is found. Retain the safety quarantine
commit `47cd6f8`; PR #4 remains draft.

## Nov 5 — RenderDoc FIRST SCREENSHOT: magenta in XR Texture [24] at EID 507



User uploaded `magenta.rdc` from Meta RenderDoc fork v68.18
(forked from v1.41) and its screenshot. In RenderDoc the selected
event EID **507** is `glDrawArrays(3)`. The Texture Viewer shows
a vivid magenta square in **Color Output 0 — XR Texture [24]**,
stereo **2016×2112×2**. Crucially, this marker is **already visible
at EID 507**, *before* EID **508**
`glClearBufferfv(0,{1.0,0.0,1.0,1.0})`, which first suggested a shader write, but **later screenshots show
magenta already at EID 502**. Therefore this is NOT standalone
proof that the EID 507 shader generated the square in this frame;
see the newer correction above.
Do NOT infer this proves the unmodified alpha-repair shader produces
correct alpha or that normal menu presentation uses the same pixels.

Nearby selected capture event list:
- 502 `glDrawArrays(3)` (repair pass)
- 507 `glDrawArrays(3)` (magenta shader marker)
- 508 `glClearBufferfv(0, magenta)` (separate direct clear probe)
- 522 `glInvalidateFramebuffer(...)`
- 527 `glClear(Color=(0,0,0,0), Depth=1, Stencil=0)`
- 539 `glDrawElements(468)`
- 540 `glInvalidateFramebuffer(...)`
- 546 End of Capture.

These later events could overwrite the marker IF they target the same
XR texture; that FBO/attachment identity must be verified before
claiming an overwrite. The user reports that after this loading
capture the game completed loading but the entire menu UI
disappeared, leaving only the magenta square over passthrough.
This is consistent with correct marker opacity plus missing alpha
elsewhere, but could also reflect camera/UI render failure or capture
timing; no root cause is proven.

**Best next action without rebuilding:** use this same capture in
RenderDoc. Select EIDs 507, 508, 522, 527, 539, 540, and final 546,
and inspect the *same* XR Texture [24], with RGB and alpha-only views
for both array slices. Especially compare FBO/attachments at 527 to
those at 507. Determine precisely when magenta and UI alpha vanish.
Contrast with a known-good AA-OFF capture before revising alpha
logic or injection point.

The branch remains **safety quarantined** since commit `47cd6f8`;
the magenta and clear writes and COLOR0 invalidation override were
removed. Keep that rollback in place. Use the older unsafe build
only if replaying this already-captured RDC, not on device.

## Nov 5 — User correction: magenta visible ONLY during loading voids

**Important later correction to the initial visual assessment:** the user
reports magenta WAS visible, specifically in the black voids during
loading, but not during normal menu rendering. Earlier statements
below saying "the marker was invisible" describe the normal menu
observations and must NOT be interpreted as proof of total
non-visibility throughout the entire test.

This materially changes diagnosis: at least one of the magenta
writes (framebuffer-fetch marker or direct GL clear; this test ran
both and does not distinguish them) can reach the displayed image
during some rendering phases. Thus the XR target cannot simply be
written off as permanently disconnected from presentation.
Prioritize a later draw overwrite, camera/composition differences
during load transitions, or implicit resolve/presentation timing.
Startup missing UI may share a timing/alpha-mismatch cause, but
the log/video do not prove a direct causal relationship.

The safety rollback at commit `47cd6f8` remains appropriate:
the in-place AA-on injection is gated off, COLOR0 invalidation
override and magenta RGB writes removed. Do not re-enable them
without a controlled capture identifying the actual downstream
consumer of the AA scene color. An AA 2x/4x RenderDoc capture at
a loading transition and in the normal menu is now a particularly
useful A/B comparison.

## Nov 5 — Clear probe invisible in NORMAL MENU, startup UI temporarily missing; quarantine writes

User's `gt-msaa-clear-test.log` and 20-second headset capture show that
while Bloom OFF + AA 2x was **already enabled at app startup**, both
the shader magenta marker and scissored `glClearBufferfv` marker were
not visible during normal menu rendering; the user later reported
magenta visible during the black loading voids (see correction above). At 2x and 4x the clear returned `GL_NO_ERROR`, the
framebuffer was complete, and `GT_OFF_MSAA_KEEP_COLOR` confirmed
COLOR0 invalidation was suppressed. The visible menu UI is absent for
several seconds at the start of the video although the Beat Saber logo,
passthrough, and other elements render. It later reappears while AA 2x
remains enabled; the log records AA OFF only at 18:18:42.667. This is a
**visual regression or startup/timing problem; causality is not proven**.

The UI sidecar is unavailable at startup (`GT_OFF_UI QUERY eligible=0,
draws=0, ready=0`) and is often *ready but ineligible* under MSAA due
to mismatched color source FBO/texture. A sidecar failure cannot alone
explain the whole disappearance, but it leaves alpha coverage
unprotected. The user-observed loading-only magenta strongly shifts focus
away from shader arithmetic and toward render target lifetime,
later overwrites, and multiview resolve/presentation. The individual
source of that magenta (shader or direct clear) is not isolated.

**Safety commit:** revert the magenta shader marker, scissored GL clear,
and COLOR0-invalidation override; restore original GLES invalidation
behavior. The initial framebuffer-fetch AA-on pass remains in source
but is explicitly disabled behind a false safety gate until the real
final XR target is verified in RenderDoc. Existing Bloom ON and
Bloom OFF + AA OFF code is unchanged. The current experimental
branch is not an AA fix. Do not use diagnostic builds for gameplay.

Next: inspect an AA 2x RenderDoc capture at the
`glInvalidateFramebuffer` event and the fullscreen
`CoreBlit` (`program=2`) after it, identifying the presented
attachment/texture and verifying its actual RGB and alpha. Compare
AA-OFF known-good frame. Avoid new blind GPU writes.

## Nov 5 — MSAA COLOR0 preserved but NO visible marker; direct GL clear probe

User's `gt-msaa-preserve-color-test.log` shows that at AA 2x
`GT_OFF_MSAA_KEEP_COLOR` ran repeatedly (strict exact-three-attachment
path, `originalCount=3 forwardedCount=2`) with complete FBOs,
shader and marker draws both `GL_NO_ERROR`. The AA 4x trace showed
the same valid framebuffer route and no errors, although KEEP_COLOR
is only logged for first eight runs and then every 500th. The user
reports no magenta square in either eye in a fresh scrcpy capture.
So COLOR0 invalidation **cannot by itself explain** the missing
marker. Importantly: we have not proven the framebuffer fetch shader
has written any pixels, or that the modified texture is presented.

New code commit `3aa491d`: on the same strictly gated AA 2x/4x
multiview draw path, AFTER the existing alpha fetch and magenta
shader marker, issue a scissored opaque-magenta
`glClearBufferfv(GL_COLOR, 0, ...)` into COLOR0 while the same
10%-viewport central scissor and full RGBA mask are active.
This bypasses the EXT/ARM fetch program. Log once per sample
`GT_OFF_MSAA_CLEAR_PROBE`, including the GL error. Continue
preserving COLOR0 at the exact draw+invalidate triple only if all
three operations are error-free.

Interpretation: visible magenta implies the MSAA attachment can
present pixels, and the shader draw / output may be the issue.
If still invisible with no errors, investigate a later overwrite,
an unpresented intermediate target, or OVR implicit resolve via
RenderDoc rather than changing alpha thresholds. OVR
multisampled-multiview spec does NOT promise sample preservation
across implicit mid-frame resolves.

**Diagnostic only:** this deliberately writes RGB; do not benchmark,
ship, or merge. Bloom ON and AA OFF remain independent.
Everything is on `experiment/bloom-off-depth-probe`.

## Nov 5 — Preserve MSAA COLOR0 at exact invalidation (diagnostic only)

The headset `gt-msaa-routing-test.log` demonstrates at AA 2x, 4x,
and 2x again that the injected stereo draw targets
`drawBuffer0=0x8ce0` (GL_COLOR_ATTACHMENT0) with original
`colorMask=1111`, sample masking off, coverage off,
and **Unity invalidates COLOR0 together with depth/stencil**:
`invFirst4=0x8ce0,0x8d00,0x8d20,0x0`,
`invalidateCount=3 invColor0=1 invDepth=1 invStencil=1`.
The last marker test showed no magenta in the headset/scrcpy
even though both draws returned GL_NO_ERROR and the FBO was complete.

OpenGL ES permits an invalidated color attachment's contents to be
discarded, making this a strong candidate for the invisible marker.
However **we have not yet established that this FBO is the presented
XR output**.

New temporary experiment (commit `d8e45cb`) on this same branch:
after the existing 2-view MSAA eligibility checks, ONLY when
both shader draw calls complete without GLES error AND the original
`glInvalidateFramebuffer` call lists **exactly**
COLOR_ATTACHMENT0 + DEPTH_ATTACHMENT + STENCIL_ATTACHMENT
(any order), forward the original two depth/stencil attachments
unchanged and omit COLOR0 from this single GLES invalidation.
Log `GT_OFF_MSAA_KEEP_COLOR`. All other invalidate calls go through
unmodified. This can change color resolve/storage cost, so
it must not be used for performance testing or merged.

The magenta marker remains present specifically to test the
hypothesis. If visible at 2x/4x, remove the marker and validate
actual alpha/UI/lens behavior separately. If invisible, inspect
OVR resolve and later swapchain writes via RenderDoc before
changing the render hook further.

## Nov 5 — MSAA shader accepted but marker INVISIBLE on headset (unresolved)

The first `gt-msaa-fetch-first-test.log` established that the combined
EXT color + ARM depth framebuffer-fetch shader **compiled and linked**
and the guarded 2-view in-place pass was submitted at AA 2x. The user
reported that **old transparency remained at AA 2x and AA 4x**.
`gt-msaa-visibility-test.log` from the follow-up diagnostic branch
recorded `GT_OFF_MSAA_VISIBILITY` at 2x, 4x, and again 2x: framebuffer
complete (`0x8cd5`), both repair and opaque-magenta marker draws with
`glGetError()==0`. Yet the user supplied a scrcpy screenshot showing
**no magenta center square in either eye**, and independently confirmed
the marker was not visible in the headset. The draw is therefore NOT
demonstrated to reach the presented XR color; neither shader compilation
nor GLES success codes imply the output alpha was repaired.

The visibility diagnostic was consolidated into
`experiment/bloom-off-depth-probe` (no separate experimental PR).
Next targeted instrumentation in `BloomOffMsaaFetch` logs
`GT_OFF_MSAA_ROUTE` once per observed sample count, capturing original
`GL_DRAW_BUFFER0`, `GL_COLOR_WRITEMASK`, sample coverage/mask, and
the **actual list of attachments passed to `glInvalidateFramebuffer`**.
Two specific untested hypotheses are: a `GL_NONE` fragment draw route;
or `GL_COLOR_ATTACHMENT0` invalidated immediately after our draw.
If neither occurs, use RenderDoc to identify a later overwrite, implicit
OVR resolve, or incorrect presentation target. Do not ship or benchmark
this marker build; it deliberately draws RGB. Existing Bloom ON/AA OFF
paths remain independent. PR #4 stays DRAFT and unmerged.

## Nov 5 — Quest capability confirmed; first in-place MSAA framebuffer-fetch repair

User supplied `gt-depth-fetch-capability.log` (405 lines). At 13:52:07.726
the device reports **GL_EXT_shader_framebuffer_fetch=1**,
**GL_ARM_shader_framebuffer_fetch_depth_stencil=1**,
**GL_OVR_multiview_multisampled_render_to_texture=1**;
ARM color fetch itself was 0, but EXT color fetch is present. The
depth-fetch built-in is `gl_LastFragDepthARM`; EXT color fetch uses
`layout(location=0) inout vec4`. Both Khronos specs address multisample
fragment behavior. This enables a **candidate no-copy repair**, not
proof that these extensions work together on the actual OVR XR target.

The previous read-only trace is corroborated: AA 2x/4x targets have
`colorViews=2 depthViews=2`, sRGB encoding `0x8c40`,
8 alpha bits, D24S8 precision, and `samples=2/4` immediately before
Unity invalidates depth. AA OFF resumes the existing R32 copy route.
The uploaded log does not contain `GT_OFF_ALPHA APPLIED` (that tag
was omitted from the capture filter) but its original R32
`COPY_DONE` and summary events are present.

**New highly guarded, headset-unverified experiment** implemented
in `BloomOffMsaaFetch.cpp/.hpp`:
- At the *existing* GLES `glInvalidateFramebuffer` hook, before
  calling the actual invalidation, run only if Bloom OFF, **applied
  AA >=2**, no displacement/HD walls, depth is being invalidated,
  and the currently-bound **DRAW** framebuffer has live COLOR0 and
  D24S8 depth TEXTURE attachments, 2 multiview layers each,
  sRGB/8-bit-alpha, `samples>=2`, sample buffers=1 and
  256..12M-pixel viewport. Reject single-view/thumbnail/depth-only.
- Compile a separate ESSL 320 shader using
  `GL_OVR_multiview2` (vertex, two views),
  `GL_EXT_shader_framebuffer_fetch` (inout destination color),
  `GL_ARM_shader_framebuffer_fetch_depth_stencil`
  (`gl_LastFragDepthARM`). The fullscreen triangle draws into the
  **existing XR framebuffer** and uses framebuffer fetch to read
  the *old per-sample* destination alpha and depth. No attached
  texture is read with a conventional sampler; no extra color or
  depth allocation, copy, or full-resolution FBO.
- Implement existing missing-alpha opaque mask
  `d>0.000001 && d<0.999999 && existingAlpha<0.015`, with
  `max(existingAlpha,promote)`. Preserve the proven near-depth
  XR occlusion exclusion and **disable RGB writes**. Sample the
  optional, strictly same-scene UI sidecar if available.
  High walls/displacement still use their previous no-AA path.
- Save/restore Unity's touched GL program/VAO/viewport, color mask,
  active texture, raster, blend/depth/stencil/scissor/cull and
  alpha-to-coverage states; keep source framebuffer bound.
  A thread-local guard sends our injected draw directly through
  the original GLES trampoline without recursive audit/UI mirroring.
- If shader compilation/linking fails, report
  `GT_OFF_MSAA_FETCH COMPILE_FAILED` /
  `LINK_FAILED`, disable the experiment for that GL context,
  and leave AA rendering untouched.
  Successful draw attempts emit `GT_OFF_MSAA_FETCH READY`
  and `APPLIED ... samples=2/4`. These logs prove execution,
  **not pixel correctness**. Any unexpected visual behavior
  should lead to immediate revert/use the prior QMOD.

**Important limitations:** this is still experimental. The time of
invalidation may not be *after* every relevant scene/UI draw. The
real GL driver may reject the shader combination or produce unexpected
depth/alpha coverage even though both extensions are advertised.
We have not compiled this code in CI or tested the output on Quest.
The framebuffer-fetch implementation may have different GPU costs
from the R32 path. The AA-OFF shader, Bloom ON MainEffect, HD sidecars,
and original scene color RGB remain unchanged by the candidate.

**One manual NDK build:** use `experiment/bloom-off-depth-probe`;
restart Beat Saber, Bloom OFF, Transparent walls, shockwaves OFF,
1.0x resolution. First AA OFF sanity check, then **AA 2x**,
then **AA 4x**. Watch opaque notes/sabers, translucent walls,
UI, XR eye periphery, and stereo matching; save an AA-on video/log.
With an AA-on visual regression, turn AA OFF or reinstall prior QMOD
before continuing.

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTBloomDepthAudit:I GraphicsTweaks:I > gt-msaa-fetch-first-test.log
```

Look for `GT_OFF_MSAA_FETCH READY`,
`GT_OFF_MSAA_FETCH APPLIED` or compile/link failure. If the
pass compiles but visuals remain old, inspect the resulting
stereo XR alpha per sample in RenderDoc before broadening masks.
Do not merge PR #4 until AA-on visuals are explicitly confirmed;
perform FPS/memory audit *after* correctness.

## Nov 5 — AA-on render target confirmed; before-invalidate handoff identified

User supplied `gt-msaa-direct-frame-probe(1).log`, 193 lines.
**The new read-only diagnostics confirm direct stereo multiview
rendering with 2x and 4x MSAA, not a hidden final CoreBlit.**

Specific observations:
- AA OFF, initial generation: normal `URP_R32` alpha repair,
  `GT_OFF_ALPHA APPLIED serial=1500` and
  `SUMMARY ... copyDepthCompleted=1748 strictPairs=1748`.
- 03:06:39.842, AA 2x: `MSAA_SETTING appliedSamples=2`;
  `AA_DRAW_ROUTE` entries on framebuffer **53/55/56**, color
  **392/393/394**, depth **395/396/397**, `views=2`,
  `colorEncoding=0x8c40` (sRGB), `alphaBits=8`,
  `samples=2`, viewport **2016x2112**.
- `AA_PRE_INVALIDATE` confirms those same **color+depth**
  stereo framebuffers exist immediately **before** the original
  `glInvalidateFramebuffer`, with `depthBits=24`,
  `stencilBits=8`. Separate depth-only FBOs with
  `color=0` must not be mistaken for final XR output.
- 03:06:42.248, AA 4x: same structure on framebuffer
  **54/56/57**, color **403/404/405**, depth
  **406/407/408**, `samples=4`. This corroborates the
  three rotating XR frame resources.
- `SUMMARY gen=2 ... copyDepthCompleted=0 probableOutputs=0
  strictPairs=0`. The only `MSAA_CORE_SOURCE_REJECT` draws are
  unrelated small blits, not the presentation stage.
- Once-per-render-thread extension inventory:
  `extFramebufferFetch=1`,
  `armFramebufferFetch=0`,
  `noncoherentFramebufferFetch=0`,
  `ovrMultiviewMsaa=1`.

**The next architectural change** is not another final-blit
matcher. It must intercept a **matched color+depth stereo
FBO with actual samples>=2 before depth invalidation**, after
the scene has rendered. Preserve current RGB and the
already-present alpha for transparent/textured walls and UI;
apply the depth-only alpha repair only to truly missing-alpha
opaque geometry and exclude the XR occlusion mesh near-depth.
Do not operate on `color=0` depth-only invalidations or
unrelated 1-view downsample targets.

**Safety concern:** `GL_EXT_shader_framebuffer_fetch` is
available for reading existing destination *color*, but
**does not itself provide the depth buffer**. Sampling the
attached D24S8 as `sampler2DArray` while it is attached
to the active draw framebuffer risks an undefined texture
feedback loop. Investigate whether
`GL_ARM_shader_framebuffer_fetch_depth_stencil` exists
(the initial inventory did **not** query this), then whether
a depth+color fetch shader actually works with OVR multiview
MSAA. Otherwise plan a strictly staged depth-only copy or a
separate verified resolve; only benchmark the additional
bandwidth when a correct route exists.

The diagnostic itself adds GL state queries; do NOT use this
build for GPU performance comparisons. No shader, UI,
Bloom-ON or AA-OFF behavior is changed by this finding.
Keep draft PR #4 unmerged, no new QMOD needed just to
document the trace.

## Nov 5 — Read-only AA-on final-render-target identification (current head)

The user asks to proceed after `gt-msaa-gate-fix.log` revealed no AA-on
final CoreBlit and no R32 CopyDepth. Source-level study confirms our
existing hooks already intercept `glDrawArrays`,
`glDrawElements`, `glDrawElementsBaseVertex`,
`glDrawElementsInstanced`, and `glInvalidateFramebuffer`.
This permits a **diagnostic-only** test without adding a hook or changing
a shader, a texture, framebuffer state, or Unity's AA option.

New temporary `BloomOffDepthAudit::ObserveAADrawTarget`:
- Enabled **only when Bloom OFF and applied AA >= 2**; reads source
  draw framebuffer/color/depth, stereo views, color encoding, alpha
  bits, viewport, current program, and sample count, using the
  existing GLES hooks after the original draw and BEFORE any mirrored
  UI/HD passes. First four plus every 128th draw, capped to 24
  samples per AA generation.
- Reports `GT_DEPTH_AUDIT AA_DRAW_ROUTE` with draw path identifiers
  0=DrawArrays, 1=DrawElements, 2=BaseVertex, 3=Instanced.
- Reports `GT_DEPTH_AUDIT AA_PRE_INVALIDATE` for the first 12,
  then every 256th, **before** Unity's original depth invalidation,
  including source color/depth identity, stereoscopy, encoding,
  viewport, and latest sampled draw target. That helps distinguish
  an actual last scene/XR framebuffer from intermediate render targets.
- Reports once per render thread `GT_DEPTH_AUDIT AA_EXTENSIONS`:
  `GL_EXT_shader_framebuffer_fetch`,
  `GL_ARM_shader_framebuffer_fetch`, noncoherent fetch variant,
  and `GL_OVR_multiview_multisampled_render_to_texture`.
  Extension presence is a capability clue, **not** proof an
  in-place shader will work with the current multisampled multiview
  attachment.
- Uses no `glReadPixels`, copies, `glBindFramebuffer`, added
  textures or fragment draws. It adds a small diagnostic CPU/driver
  cost, so **do not use this QMOD for performance benchmarking**.

**Test after ONE manually dispatched build:** Bloom OFF, Walls =
Transparent/Low, 1.0x, shockwaves OFF. Open GraphicsTweaks menu,
leave AA OFF for a few seconds, switch to AA 2x for a few seconds,
then AA 4x, optionally back OFF. Capture:

```bat
adb logcat -c
adb logcat -v time -s GTBloomDepthAudit:I GTBloomOffAlpha:I GraphicsTweaks:I > gt-msaa-direct-frame-probe.log
```

Expected: `MSAA_SETTING`, `AA_EXTENSIONS`,
`AA_DRAW_ROUTE`, `AA_PRE_INVALIDATE`, and the existing
`MSAA_CORE_SOURCE_REJECT`. Compare `drawFbo/color/depth` and
`sceneFbo/color/depth` with the previously saved AA-on RenderDoc
XR texture/FBO. If the final AA path writes directly into the same
stereo color target, the next patch must choose a **validated final
render boundary**, preserve or inspect depth before invalidation,
and avoid reading/writing the same color attachment by ordinary
`sampler2DArray`. Possible solutions include a supported
framebuffer-fetch mode or carefully staged explicit color/depth
copies; decide only after inspecting the trace and extension
availability. Do NOT disable AA or relax scene source-identity guards.

No user-visible alpha/visual behavior is changed by this commit.
The successful AA-off R32 path, XR near-depth exclusion, Bloom-ON
compositor, walls/UI and opaque notes remain intact. Keep PR #4
draft/unmerged. Optimize only after a validated AA path exists.

## Nov 5 — AA gate retest: the final CoreBlit itself is missing

User supplied `gt-msaa-gate-fix.log` (351 lines). The corrected
applied-AA sample-count callback works:
- 02:17:05.848 `MSAA_SETTING gen=2 appliedSamples=2`.
- 02:17:07.084 `MSAA_SETTING gen=3 appliedSamples=4`.
- During 2x and 4x, scene depth invalidation reports live
  stereo D24S8 attachments, and later events **do** show actual
  `drawSamples=2` / `4`, `sampleBuffers=1`.
- AA-OFF summary: `strictPairs=609`, `copyDepthCompleted=609`;
  `GT_OFF_ALPHA APPLIED ... depthKind=URP_R32` resumes normally.
- Both AA-on intervals: **zero** `COPY_DONE`,
  `MSAA_DIRECT_CANDIDATE`, `MSAA_GATE_REJECT`,
  `MSAA_D24_ACCEPT`, or `APPLIED ... MSAA_RESOLVED_D24`.
  The generation-2 summary has `copyDepthCompleted=0`,
  `probableOutputs=0`, `strictPairs=0`.

**The new root cause is upstream of the D24 gate.** In
`BloomOffDepthAudit::ObserveDrawBefore`, any shader with
`_BlitTexture` immediately returns when its current sampler
binding does not equal the **scene's** color attachment. With
AA on, the only observed candidate draws are programs 9 and 11
sampling texture 356, whereas the scene color cycles through
311/312/313. The log records `MSAA_CORE_SOURCE_REJECT`
and no `CORE gen=2/3` afterward. Therefore none reaches
the fallback predicate or emits `MSAA_GATE_REJECT`.

Cross-check against the **previously uploaded**
`gt-scale-msaa-regression.log`: programs 9 and 11 are
observed at **256x256 and 512x512** intermediate blits,
rather than the final 1680x1760 stereo XR presentation.
Cross-check the earlier `aa_on.rdc` RenderDoc screenshot:
the final XR texture's RGB is generated by a
**color pass with an attached depth buffer**, and the AA-on
capture does **not** show the AA-off direct
`CopyDepth -> CoreBlit` presentation route at that stage.
This strongly suggests URP switches to a **direct-to-XR
multisampled render target** with MSAA on in the menu;
a final scene-color fullscreen copy may not exist.

**Consequence:** Replacing `GL_SAMPLES` with configured AA
was necessary to fix one overly narrow guard, but **not
sufficient**: the existing patch is architected to run after
a specific *fullscreen final CoreBlit*, absent in the AA-on
scene. Loosening `sourceColor == state.scene.color` will
incorrectly treat small unrelated blits as XR presentation.
The direct-D24 experiment is still unproven, not a
demonstrated failure of actual resolved depth sampling.

**Next implementation must use a verified final AA-on
render/presentation boundary, probably the XR scene-color
FBO itself**, with strict stereo target and source-depth
checks. It must also solve source-color **read/write
feedback** and the possibility that scene depth is
invalidated immediately after render; simply drawing the
current shader against the source FBO is unsafe. Prefer a
single measured on-device diagnostic to establish final
AA framebuffer/attachment identity and available GLES
framebuffer-fetch/resolve features before choosing an
extra color/depth copy. No rendering or alpha code is
changed by this finding. Existing UI, opaque notes,
walls and the successful XR near-depth mask at AA OFF
must remain untouched. Keep PR draft and do not run
performance comparisons until this alternate route works.

## Nov 5 — MSAA test failed before shader: late GL_SAMPLE_BUFFERS=0

User's `gt-msaa-resolved-d24-test.log` and 7.6s headset video
show the existing no-AA transparency repair resumes as soon as AA is
turned OFF, but AA 2x and 4x still appear unrepaired. The entire log
contains **zero** `MSAA_DIRECT_CANDIDATE`, **zero**
`MSAA_D24_ACCEPT`, and **zero** D24-type `APPLIED` events.
AA-OFF `URP_R32` reconstruction continues to operate normally.

**Confirmed source-level blocker:** `ObserveDepthInvalidation` logs
`depthBits=24 stencilBits=8 depthViews=2`, but reports
`drawSamples=0 sampleBuffers=0` even after the user selects
`GT_MSAA CONFIG ... appliedSamples=2` or `4`.
The prior `msaaDirectCandidate` mistakenly required both
`state.scene.samples >= 2` and `state.scene.sampleBuffers >= 1`.
Those values describe the framebuffer at **late depth invalidation**,
potentially after the OVR multisample attachment has resolved; they
do not establish the sample count that GT configured for the scene.
The D24 texture fallback **was never actually tested** in this run.

**New narrow correction, headset test still pending:**
- `GraphicsTweaks::BloomOffDepthAudit::NotifyAppliedMsaaSamples()`
  receives the exact AA sample count this mod passed into
  `QualitySettings::set_antiAliasing`. Changes bump the audit
  generation and reset bounded diagnostic counters, so live toggling
  reveals each AA mode rather than retaining stale first-12 logs.
- Use that **applied AA value** to choose the experimental fallback
  rather than late `GL_SAMPLES`/ `GL_SAMPLE_BUFFERS`.
  The value alone is **NOT proof** that D24 sampling is safe:
  same-scene FBO/color identity, actual D24/S8 attachment
  precision, 2 views, no CopyDepth, non-displacement one-copy
  sRGB output, direct-after-invalidation event identity,
  live depth texture, identity blit UV and final D24
  texture-format/resolution/compare mode preflight are all
  retained. AA-OFF's strict R32 route is unchanged.
- `GT_DEPTH_AUDIT MSAA_SETTING` records configured AA with
  a new generation; `MSAA_DIRECT_CANDIDATE` now includes
  `appliedAA=N invalidateSamples=0`; `MSAA_GATE_REJECT`
  logs failed source/FBO/format/epoch predicates if AA is
  selected but the candidate still fails.
- Still **no new depth copy or GPU texture allocation** in this
  experiment. However, the D24 source may already have
  undefined contents after Unity invalidates depth. A successful
  GLES draw would be only a first checkpoint, not proof of
  correct graphics. If that happens, investigate preserving/copying
  depth *before* invalidation or use a verified resolve stage.

Test AA OFF, then 2x then 4x at 1.0x and Low/Transparent walls;
review log for `MSAA_SETTING`, `MSAA_DIRECT_CANDIDATE`,
`MSAA_D24_ACCEPT`, and `APPLIED ... MSAA_RESOLVED_D24`
and visually verify notes, saber edges, UI, walls and XR hidden area.
If `MSAA_GATE_REJECT` occurs, the log contains the actual failed
predicates to guide a narrower follow-up instead of bypassing guards.
Keep PR #4 **draft/unmerged**, manually dispatch NDK once on final head.

## Nov 4 — First MSAA transparency experiment: use resolved multiview D24S8 directly

The user confirmed the **XR occlusion-mesh near-depth guard fixed the
large opaque eye-periphery** at AA OFF. The only visual correctness
blocker remaining before the GPU/CPU performance audit is the **AA 2x/4x
route**.

Existing AA captures and logs establish:
- The source scene is a multisampled **stereo D24S8 texture attachment**,
  with GL_SAMPLE_BUFFERS=1 / GL_SAMPLES=2 or 4, and the final CoreBlit
  reads the scene's color and writes to a stereo sRGB XR texture.
- Unlike AA OFF, URP does **not** produce a separate stereo R32F
  `_CameraDepthTexture` after the scene. Our exact-paired-R32 path
  correctly skips, leaving notes/sabers/UI with the old alpha.
- `GL_OVR_multiview_multisampled_render_to_texture` allows multisampled
  multiview drawing into **non-multisampled** 2D-array texture
  attachments with an implicit resolve. Thus the original *resolved*
  depth attachment is a candidate input, potentially saving an extra
  depth-copy pass and its bandwidth.

**This branch now contains a guarded, unverified test of that route:**

1. At `ObserveDepthInvalidation`, record the actual *source FBO*
   sample buffers, sample count, D24/S8 attachment precision, and two
   multiview layers. This is not inferred from GT's AA preference.
2. If there are **no R32 copies** and **no HD/shockwave displacement**
   intermediates, accept only the scene-color-matched, directly
   following stereo `GL_SRGB` CoreBlit to the XR output. The
   original `_BlitScaleBias` must still be **identity**.
3. Before drawing, bind the attached scene depth as a 2D-array input
   and verify `GL_DEPTH24_STENCIL8`, matching width and height,
   exactly two layers, and `GL_TEXTURE_COMPARE_MODE=GL_NONE`.
   Reject unknown/mismatched textures; never guess a sampler2DMS or
   reinterpret a color buffer as depth.
4. The shader still samples `uDepth` and performs the SAME alpha-only
   `GL_MAX` logic, including the **XR near-plane occlusion exclusion**,
   UI alpha, and wall masks. The AA-OFF R32 depth-copy path and Bloom
   ON's MainEffect rendering are unchanged.

**Runtime checkpoints:** `GT_DEPTH_AUDIT SCENE ...
drawSamples=2/4 depthBits=24 stencilBits=8 depthViews=2`,
`MSAA_DIRECT_CANDIDATE`, `GATE ... msaaDirect=1 ...
pendingWillArm=1`, `MSAA_D24_ACCEPT`, and
`GT_OFF_ALPHA APPLIED ... depthKind=MSAA_RESOLVED_D24`.
`MSAA_D24_SKIP` instead reports unsupported texture
format/layers/compare mode. Neither a shader compile nor a successful
`APPLIED` log proves that resolved pixels are correct: the user must
inspect note/saber opacity, UI, transparent/textured walls, the
hidden-area edge and actual MSAA quality. If the D24 contents are
undefined at this stage, the fallback could produce artifacts and
needs a different, explicitly resolved depth source.

The goal is to **avoid unnecessary GPU copies**, but this is NOT yet
performance-validated. Keep draft PR #4 unmerged. Since the workflow
runs **only on manual dispatch for this branch**, perform one build
after source review, then test AA OFF/2x/4x at fixed 1.0x resolution
and normal walls first. High/distorted walls deliberately disable
MSAA in GT's existing policy and are not part of this fallback.

Recommended capture:

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTBloomDepthAudit:I GTUIMask:E GTAlphaHook:E GraphicsTweaks:I > gt-msaa-resolved-d24-test.log
```

## Nov 4 — RenderDoc capture: XR occlusion mesh near-plane depth falsely promoted

User supplied *native RenderDoc capture pairs* `aa_off.rdc` (~12 MB)
and `aa_on.rdc` (~8 MB), plus four RenderDoc screenshots showing
the final `XR Texture`'s RGB and A channels at the relevant events.
The AA-OFF screenshot targets EID 1149 (`glDrawArrays(3)` from
our independent Bloom-OFF alpha overlay); the AA-ON capture targets
EID 1068 (no matching alpha reconstruction).

**New direct visual evidence**:
- AA OFF: the final stereo XR alpha is **white/opaque across most
  of the eye texture's perimeter**, but black across a large central
  polygon of visible scene. The RGB view still shows scene/UI only
  inside the useful viewport. This precisely matches an unwanted
  lens-hidden-area coverage region rather than a conventional UI
  stencil rectangle.
- AA ON: the final XR A channel is **nearly black everywhere**
  (unrepaired scene), consistent with the earlier log's missing
  R32 CopyDepth in the MSAA route.
- Both `.rdc` files contain shader name
  `Hidden/Universal Render Pipeline/XR/XROcclusionMesh`. Unity URP
  documents `XROcclusionMeshPass` as drawing the occlusion mesh into
  the **scene depth buffer** before opaque rendering. Unlike a
  normal opaque object, that geometry can mark lens-hidden pixels
  without creating visible scene RGB.

**Leading root-cause hypothesis (not a proven pixel trace)**:
`BloomOffAlphaExperiment` currently treats
`depth < 0.999999 && scene.a < 0.015` as opaque geometry. In the
XR occlusion mesh's lens-hidden perimeter, its near-plane depth
can satisfy that test, resulting in an incorrect opaque fringe.
Our fullscreen overlay FBO has **no stencil attachment** and
explicitly disables `GL_STENCIL_TEST`. The large white alpha region
in the AA-OFF capture is consistent with this mechanism.
The exact depth values at an opaque-fringe texel have **not yet**
been read directly from the capture; use RenderDoc's texture
viewer before claiming definitive diagnosis.

**Minimal gated experiment, Bloom OFF only**:
At the top of the alpha fragment shader, after fetching the matched
R32 depth, write a zero-alpha proposal and return when
`depth <= 0.000001`. On GLES that is a near-plane-extreme value,
normally occupied by the XR occlusion mesh rather than solid note,
saber, or wall geometry. GL_MAX ensures this proposal cannot
subtract existing alpha. All other note/saber/0.75 transparent
wall/0.50 HD wall and UI logic remains unchanged. The log
identifies `xrOcclusionNearDepthExcluded=1` when the repair
actually executes.

This is a **narrow diagnostic, not a proven universal hidden-area
mask**: if the occlusion mesh writes nonzero depth or a reversed-Z
near plane in this build, it may not remove the fringe. If it
doesn't work, revert this threshold and sample `_CameraDepthTexture`
at the white outer area and dark central area in `aa_off.rdc`
immediately before/after EID 1149. Inspect the original scene
`_CameraDepthAttachment` / XROcclusionMesh draw's actual depth
value; choose a mask from confirmed GPU data, not RGB brightness
(which made note edges disappear).

**Do not conflate this with MSAA**: AA-on still lacks a matching
R32 input, and this shader won't run. That route requires its own
proper depth resolve or alternate guarded source.

After one manually triggered NDK build, compare Bloom OFF/AA OFF
at 1x, both eye edges, menus and gameplay, and confirm that notes,
sabers, UI, regular walls and HD walls remain correct. Do not
merge PR #4 or claim a full fix until headset confirmation.

## Nov 4 — Follow-up screenshots + shockwave-switch log overturn earlier assumption

User supplied `com.beatgames.beatsaber-20261104-225534.jpg` (AA OFF),
`com.beatgames.beatsaber-20261104-225727.jpg` (AA 2x), and
`gt-shockwave-pipeline.log` (23:16:28–23:17:07). **Visual correction:**
the user confirms shockwave toggles do NOT visibly reintroduce
the old behavior after the last patch. The two screenshots have
different head poses but show a broad dark/opaque region versus more
visible real-world background around the menu; the shape is not
established to be a UI stencil-only writer.

Log validation:
- The menu repeatedly toggles
  `DISPLACEMENT_ROUTE enabled=0/1`. With **OFF**, strict one-copy
  candidates show `copyCount=1 pendingWillArm=1` (e.g. gen 3/5/11).
- With **ON**, the *menu* shows first/intermediate
  `copyCount=1 pendingWillArm=0` then final
  `copyCount=2 pendingWillArm=1` (e.g. gen 4/6/8/10).
  This confirms the corrected displacement-aware final-blit
  selection is functioning in the user-observed scene. Do not revert it.
- During initial app/loading-camera setup (gen 2), displacement=1
  briefly used a one-copy route and was rejected; afterward the
  scene was found using the two-copy route. Do not generalize the
  loading-camera case to the gameplay/menu case.
- `GT_OFF_ALPHA APPLIED` reaches serial 2000;
  `GT_OFF_UI QUERY eligible=1` with same-scene mask is observed.
  The log contains **zero**
  `UI_MASK STENCIL_ONLY_EXCLUDED` events. The prior skip-invisible-UI
  fix is **not evidence of a visible stencil-patch cure**.
- AA 2x is briefly requested in this run. The previous independent
  AA-on log already established the missing R32 CopyDepth pipeline;
  do not conflate the AA-on scene appearance with the working
  Bloom-OFF alpha route.

**Recommended root-cause check for the visible region:** user
specifically identifies the region in the **AA 2x screenshot**, where
the previous trace showed the repair inactive because the R32 copy
was missing. Therefore the fullscreen alpha pass **cannot be the
sole origin** of an artifact present in that AA-on frame.

Capture one **AA 2x** frame with the artifact present and one
**AA OFF** frame at a similar viewpoint. Inspect final XR alpha
and available scene stencil/depth in *both*. In the AA-OFF frame,
also inspect final XR output alpha before/after the two
`GT_OFF_ALPHA` alpha-only fullscreen draws; sample inside vs
outside the shape alongside scene alpha and R32 depth. If the
AA-OFF draw promotes a previously transparent masked region,
that is a **secondary depth-only over-promotion**; if the patch
exists with AA 2x and no repair, its primary cause is elsewhere
in scene/XR compositor alpha, hidden-area coverage, or stencil.
The overlay has only a color attachment and disables
`GL_STENCIL_TEST`, but it is **not yet known** which stencil
or mask, if any, defines this visual region. Do not introduce
a made-up elliptical visibility mask or restore RGB brightness
keying, which previously created note artifacts.

No further GL code changes were made from this follow-up alone.
Keep PR draft; AA-on remains unresolved and performance audit waits.

## Nov 4 — Shockwaves trigger Bloom-OFF old behavior; reclassify stencil symptom

User reports two screenshots compared at the same viewpoint with **AA OFF vs
AA ON**: the stencil-shaped area is visible in the **AA ON / failed-repair**
screenshot. The images were not available as attached files in this
turn, so this is a user observation, not a pixel comparison by us.
This directly weakens the previous hypothesis that the *successful*
Bloom-OFF UI sidecar creates the patch. With AA ON the preceding log
already showed `MSAA_CORE_NO_R32` and **zero successful alpha overlays**.
The visible patch may instead be an existing scene/hidden-area/stencil
alpha discrepancy which the successful repair masks. Do not strip
stencil functionality or infer that `STENCIL_ONLY_EXCLUDED` fixed it.

**New trigger:** enabling *MenuShockwaves* or *GameShockwaves* also
returns Bloom OFF to old transparency behavior, **even with non-HD
walls**, apparently independent of enabling AA. Source:
`src/main.cpp::ApplySettings` sets
`screenDisplacementEffects = (WallQuality==2 || MenuShockwaves ||
GameShockwaves)`, and the graphics-settings hook disables MSAA
when distortions are enabled. This creates a second, separately
testable pipeline change: depth-copy/intermediate presentation
instead of the multisample case.

Source-level defect: `BloomOffDepthAudit` waits for CopyDepth #2
and final stereo CoreBlit only when `WantsHDWallSidecar()`, which
is tied to *WallQuality==High*. With shockwaves ON but Low/Medium
walls, the audit previously treated the first single-copy sRGB
CoreBlit as a final presentation even though displacement may insert
an intermediate pass. The new diagnostic-guarded modification:
- Export `BloomOffDepthAudit::NotifyScreenDisplacement(bool)`.
  `SettingsApplicatorSO_ApplyGraphicSettings` supplies the *actually
  applied* `settings->quality.screenDisplacementEffects`, rather
  than inferring from the HD-wall mode.
- Use `requiresTwoCopyFinal = hdRepair || displacementPipeline`
  for the **presentation stage only**. The HD wall geometry sidecar
  remains active **only for High walls**. Bloom ON, depth shaders,
  RGB, stencil, and original render state are not modified.
- A displacement change creates a new audit generation, so
  `GT_DEPTH_AUDIT DISPLACEMENT_ROUTE`, `COPY_DONE`,
  `DIRECT_ROUTE`, `GATE ... requiresTwoCopyFinal` and
  `SUMMARY` samples can be correlated after an in-game toggle.
- This deliberately **fails closed** for one-copy outputs when
  displacement is enabled. It is a tentative route correction
  based on known HD pipeline behavior, **NOT headset-verified**.
  If shockwaves use only one *actual final* CopyDepth, the gate
  requires further adjustment using verified output identity.
  If there is no R32, diagnosing that input comes first.

Next manual build / runtime checks:
1. Bloom OFF, AA OFF, Low wall quality, both shockwaves OFF,
   1.0x resolution: ensure alpha repair and UI still work.
2. Toggle MenuShockwaves ON (keep AA OFF, same resolution);
   record `GT_MSAA CONFIG ... disabledByDistortion=true`,
   `GT_DEPTH_AUDIT DISPLACEMENT_ROUTE enabled=1`,
   `COPY_DONE`, and `GATE`/ `APPLIED`.
3. Toggle shockwaves back OFF, verify recovery.
4. Separately test AA 2x with shockwaves OFF: **known unresolved
   `MSAA_CORE_NO_R32`**; do not confuse with displacement fix.
5. Attach the two comparison screenshots for a close visual
   assessment of the stencil-shaped region, since they are not
   currently present as native image attachments.

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTBloomDepthAudit:I GTBloomOffOutput:I GTUIMask:I GTDistortProbe:I GraphicsTweaks:I > gt-shockwave-pipeline.log
```

PR #4 remains draft/unmerged; no automatic branch CI builds are
triggered by these commits. The Bloom-OFF FPS audit remains after
visual correctness, and should include diagnostic-hook overhead.

## Nov 4 — AA/resolution mixed log + visible stencil-shaped passthrough patch

User supplied `gt-scale-msaa-regression.log` (1,878 lines) after
changing AA and scale during gameplay. The mixed session matters:
do NOT treat `GT_OFF_ALPHA APPLIED` across the whole log as evidence
that AA 2x/4x is repaired.

**Confirmed by timestamped AA settings vs GLES activity:**
- 19:58:51.716: **AA 4x** (`requestedSamples=4`).
  Scene FBO reports `drawSamples=4 sampleBuffers=1`; final
  CoreBlits produce `MSAA_CORE_NO_R32`; there are no completed
  R32 depth-copy events or alpha reconstruction draws.
- 19:59:19.313: **AA OFF**. R32 depth copies and
  `GT_OFF_ALPHA APPLIED` resume; first completed OFF interval
  has **2,458/2,458 strict matches**. Later matched outputs
  show 1010×1056 (~0.6x), 2522×2642 (~1.5x), and
  3360×3520 (~2.0x) alpha repairs, so the expanded resolution
  guards are functionally working, at least at the GLES level.
- 19:59:52.950, 20:00:00.668, and 20:01:00.934:
  **AA 2x** toggles likewise show no matching R32 copies in
  the observed intervals. The AA-on mode emits
  `MSAA_CORE_SOURCE_REJECT` from unrelated blits.
  The final output's shader is still recognized, but the
  old *one-copy* direct route cannot execute without R32.
- There are 131 UI stereo RGBA8 *allocation log lines* over
  34 distinct dimensions (range ~1–91 MiB) while resolution
  changes rapidly. These are not proof of a memory leak:
  the code deletes prior UI textures before resizing.
  Nevertheless, frequent reallocations and larger targets
  are likely sources of transition stalls and GPU pressure.
  No isolated steady-state FPS comparison was supplied.

**Separate artifact observed by the user:** a large
stencil-mask-shaped visible patch in passthrough when the alpha
repair is active. A concrete potential cause in
`MainEffectAlpha::MirrorUIDraw` was found: the mirror replayed
known UnityUI/TMP family draws into the UI alpha sidecar even
when the *original* draw used `glColorMask(false,false,false,false)`.
That is how stencil-only GUI mask rectangles can become
visible alpha coverage despite being invisible in RGB.

A narrow shared UI-sidecar fix now checks
`GL_COLOR_WRITEMASK` before replay and **skips only draws
with ALL FOUR color channels disabled**, logging
`UI_MASK STENCIL_ONLY_EXCLUDED` along with the stencil
enabled/write mask state. The original draw and its stencil
writes are left unchanged; visible UI draws, their stencil
tests and alpha coverage continue as before. This is a
strong code-level candidate but is **not visually verified**:
the patch may instead originate from a hidden-area stencil
or depth-only primitive. If the patch persists, use a
RenderDoc frame to inspect the original depth/stencil
attachment and the UI sidecar's alpha.

**AA recovery remains unresolved**. User's log establishes
missing URP R32 CopyDepth with multisample scene FBOs, not
the correct replacement resolve/copy. Do not add a
source-mismatched depth texture or bypass the validated
R32 identity gate just to make the overlay draw.

Next headset pass after the one manual build:
- First test Bloom OFF at 1.0x and AA OFF to see whether the
  stencil-shaped visible region disappears, while text and
  HUD remain properly opaque.
- Test AA 2x at 1.0x separately, with logcat: this is
  expected to reproduce **missing R32**, not yet fixed.
- Check Bloom ON UI in the same test because it reuses the
  shared UI capture path.
- Then perform controlled FPS audit only after correctness,
  with fixed scale, AA, wall mode, scene and measuring time,
  measuring GPU time vs CPU time where available.

## Nov 4 — Render-scale boundary regression and MSAA-on repro

User verified **all graphics look correct at the normal working scale**:
Bloom ON/OFF, both sabers, opaque notes, UI, and all three wall-quality
settings. Before the separate Bloom-OFF performance audit, two further
regressions were observed by eye:

- **Bloom OFF:** repair disappears at resolution scale <=0.6x and >=1.5x.
- **Bloom ON:** depth reconstruction falls back to old behavior at
  <=0.9x and >=1.5x (half-transparent geometry incorrectly opaque,
  note-keying artifact).
- **New detail:** enabling antialiasing (MSAA) causes the same
  *pre-repair* Bloom-OFF look **at any resolution**.
  There is no accompanying MSAA-on log yet. Don't misdiagnose that as
  the fixed resolution cutoff.

Concrete code-level resolution blockers found:

1. `BloomOffDepthAudit::ObserveDrawBefore` and the read-only
   `BloomOffOutputProbe` had **1024x1024** viewport minima. The
   ordinary Quest eye width 1680 * 0.6 = 1008px is smaller.
2. `BloomOffAlphaExperiment::Apply` independently rejected
   `width<1024 || height<1024 || pixels>6,000,000`.
   At 1.5x the reference 1680x1760 becomes **2520x2640**
   (6,652,800 pixels/eye), exceeding the cap.
3. `MainEffectAlpha::SnapshotDepth` (Bloom ON) **required
   width >= 1500 and height >= 1500** (independent of stereo,
   GL_DEPTH24_STENCIL8 and source-FBO checks), explaining the
   return of brightness fallback near the small-scale boundary.
   The SAME Bloom-ON code capped stereo snapshots at 6M/eye and
   HD wall sidecar captures at 6M/eye.

New experimental resolution fix: minimum **256px** (same as
the existing validated UI mask) while preserving two views,
D24S8/R32 formats, matching same-frame FBO/color/depth
attachments and same-size output. Max **12M pixels/eye**
(supports up to 2x 3360x3520 = 11,827,200). This 12M
budget applies to Bloom-ON depth snapshot and HD wall
depth/opacity sidecar as well. The UI mask already had a
12M/eye maximum and 256px minimum. Added explicit
`GT_OFF_ALPHA SIZE_SKIP`, `GT_DEPTH SNAPSHOT_SKIP`,
and stereo-depth allocation validation and warnings.
The Bloom-ON depth copy can now consume ~95 MB at 2x,
the independent HD wall RGBA8+D24S8 sidecars ~190 MB,
and the stereo UI mask ~95 MB; the resulting memory
and GPU impact **must** be measured before release.
This code change is NOT yet headset-tested.

**MSAA remains a separate, unverified route issue.**
Unity URP may use a shader-based resolve for multisampled
depth, plus a different scene color/depth FBO or sampler
target. The existing exact `_CameraDepthAttachment` ->
R32F `CopyDepth` -> `_BlitTexture` gate can therefore
find no strict match with AA enabled. DO NOT remove those
identity guards or silently disable the user's AA preference.
Instrumented bounded diagnostics:
`GT_MSAA CONFIG` (actual GT AA setting),
`GT_DEPTH_AUDIT SCENE ... depthKind / colorKind / drawSamples`,
`MSAA_UNKNOWN_FULLSCREEN`, `MSAA_COPY_REJECT`,
`MSAA_CORE_SOURCE_REJECT`, and `MSAA_CORE_NO_R32`.
Bloom ON also reports `BLOOM_ON_MISSING_TEXTURE` and
depth candidate size transitions. The next AA-on headset
log will tell us whether the failure comes from multiview
renderbuffer attachment, an alternate multisample copy
shader, or a post-AA resolve/color path.

**Retest after manually building new head** (no PR-push CI):
- Bloom OFF, AA OFF: at 0.5x, 0.6x, 1.0x, 1.5x, 2.0x.
- Bloom ON, AA OFF: at 0.8x, 0.9x, 1.0x, 1.5x, 2.0x.
- Bloom OFF with AA 2x at 1.0x, and AA 4x if 2x fails.
  Use transparent walls first; HD walls disable AA by policy.
- Compare scenes, notes/sabers, UI, and HD walls; note high-scale
  framerate and memory usage but do not conflate with the later
  controlled FPS audit.

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTBloomDepthAudit:I GTBloomOffOutput:I GTUIMask:E GTAlphaHook:E GraphicsTweaks:I GTDistortProbe:I > gt-scale-msaa-regression.log
```

Keep this PR **DRAFT** until both scale limits and AA-on
behavior are visually confirmed and the performance costs
are assessed. Exact cutoff values should be revisited if the
device cannot allocate the larger sidecars reliably.

## Nov 4 — UI opacity: reuse Bloom-ON's coverage capture in Bloom OFF

**Implementation committed on the draft branch; headset visual validation
pending.** The original Bloom-ON UI implementation already duplicates
recognized TextMeshPro, UnityUI, and compatible clipped UI draw calls
into a separate stereo RGBA8 **alpha-only** sidecar using their
original textures/geometry, depth/stencil testing, scissor, and
blend factors. Bloom OFF previously disabled that sidecar entirely
(`UI_MASK ... OFF` in the user's latest log), so its independent
R32F-depth alpha repair could not restore foreground UI coverage.

The new branch extends the same **existing** sidecar (no new UI
material edits, no extra mask texture per compositor) to Bloom OFF
without changing Bloom ON's `UIAlphaOpacity::IsEnabled()` policy.
The capture hooks use `WantsUICoverageCapture()` = the original
Bloom-ON flag **OR** the automatic Bloom-OFF repair flag. The
original MainEffect UI reconstruction remains unchanged.

- A read-only `BloomOffUICoverageBridge.hpp` exposes the mask
  only when its frame is ready, the stereo texture and framebuffer are
  live, at least one UI draw was mirrored, and the **source scene FBO,
  source color attachment, width and height** all match the audited
  final XR CoreBlit source.
- The **existing Bloom-OFF alpha-only** shader now samples the
  UI sidecar and applies the same Bloom-ON union/OVER alpha formula
  `alpha = 1 - (1 - alpha) * (1 - clamp(uiMask.a,0,1))`.
  GLES `GL_MAX` and RGB write masking remain in force, so the
  pass can **only increase final alpha**, never change RGB or reduce
  the intended 0.50/0.75 wall opacity.
- As in Bloom ON, skip UI alpha reconstruction at pixels belonging
  to a **visible HD wall core** to avoid a stationary opaque UI
  silhouette inside displaced wall RGB. Normal foreground HUD
  coverage elsewhere is preserved.
- End-of-frame UI metadata is reset **only after the final matched
  stereo CoreBlit** (after CopyDepth #2 in High mode, after the
  direct CoreBlit in non-HD modes). A Bloom-mode transition invalidates
  cached frame metadata via a render-thread-observed generation.
  GPU allocations are retained. A missing/mismatched UI sidecar is
  nonfatal: notes, sabers, and walls continue their working repair.
- The only extra cost in Bloom OFF is the same stereo UI mask
  rasterization and RGBA8 attachment already used in Bloom ON.
  Check GPU frame time, memory and dropped frames before merge.

**Recommended test:** install the manually built updated QMOD,
restart the game, set Bloom OFF and first test menu/UI visibility
and text sharpness against Bloom ON. Then verify gameplay HUD,
scores, pause/resume, transparent/textured/HD walls including
the known HD-displacement UI-shadow edge case, and performance.
No A/B switching is required.

Expected logs:
`GTUIMask UI_MASK captured first draw`,
`GTBloomOffAlpha GT_OFF_UI QUERY ... eligible=1`, and
`GT_OFF_ALPHA APPLIED ... uiSidecar=1`. If `eligible=0`,
inspect `source`, `maskSource`, `size`, `maskSize` and
`draws` before changing the shader; those logs establish
whether coverage was actually captured and attached.

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTBloomDepthAudit:I GTUIMask:I GTDistortProbe:I GTBloomOffOutput:I GTAlphaHook:E GraphicsTweaks:I > gt-bloom-off-ui-coverage.log
```

**Build policy:** the NDK workflow is manually dispatched on the
experimental branch; it will not start on each PR commit, but the
merged `main` build remains automatic. Run the workflow **once**
after the remaining code review; the current source is not a
verified headset or CI build yet.

## Nov 4 — Remove A/B parity; make Bloom-OFF repair the default

- `BloomOffAlphaExperiment::NotifySettings` now sets
  `repairEnabled = (!bloomToggle && bloomQuality == 0)`, without
  checking odd/even activation number. The OFF activation count remains
  only as a generation token to clear stale HD sidecar metadata on an
  OFF re-entry. Log is now `GT_OFF_ALPHA MODE variant=AUTO_REPAIR`.
- The already working depth + missing-alpha mask, unchanged:
  `(depth < 0.999999 && scene.a < 0.015)`, with RGB completely
  masked and alpha composited via `GL_MAX`.
- In HD mode, draw-tracked wall-core candidates are counted independently
  of `RenderResources`, since `EnsureResources()` can reset that struct
  on first allocation/context recreation. A **failed wall capture cannot
  masquerade as `NoCoreDraw`** due to this reset.
- HD wall sidecar behavior: **NoCoreDraw** permits the opaque
  note/saber repair without wall texture; **Ready** uses its
  wall-only stereo depth at target alpha 0.50; **CaptureFailed**
  fails closed to avoid falsely solid HD obstacles.
- In High mode the alpha overlay and wall-sidecar metadata are consumed
  only at the **second CopyDepth / final CoreBlit**, not the intermediate.
  In non-HD modes the validated one-copy direct route still works.
  MainEffect/Bloom ON's existing shader, depth snapshot, and UI sidecar
  have not been altered.

**Test immediately with Bloom OFF and Wall Quality High, after
restarting the game; no menu toggling is required.** Check whether
sabers remain consistently opaque across periods with no HD wall,
and check multi-wall scenes, wall alpha near 0.50, occluding notes,
pause/resume, UI and FPS. The `NoCoreDraw` status relies on the
known HD program fingerprint and could miss an unrecognized shader
variant. This is not yet production-validated.

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTBloomDepthAudit:I GTDistortProbe:I GTBloomOffOutput:I GTAlphaHook:E GraphicsTweaks:I > gt-bloom-off-hd-auto-repair.log
```

Historical sections below document the preceding A/B experiments and
are **not instructions for the current build**.

## Nov 4 — HD-wall test: saber opacity flickers with wall-sidecar availability

User's `gt-bloom-off-hd-wall.log` and a 13-second passthrough recording
reveal that sabers alternate between transparent (unrepaired) and opaque
(repaired) within the same Bloom-OFF REPAIR session, **without any
Bloom setting changes**. The log identifies a software gate:
`GT_OFF_ALPHA APPLIED serial=9500` and
`GT_OFF_ALPHA HD_SKIP missing-current-wall-sidecar count=6000` are
both reached during session 2. These are accumulated pass counters,
not 9,500 vs 6,000 literal video frames. The `WALL_QUERY` readings
toggle between `ready=1 draws=1` and `ready=0 draws=0`, even with
the same scene FBO/color (72/549, resolution 1680x1760). For example,
a successful alpha pass is logged at 18:32:11.640; by 18:32:12.264,
a query shows no wall draw, followed by further HD_SKIP events.
The video visually confirms the alternating saber opacity.

**Two code-level causes identified:**
1. The initial HD integration failed the **entire alpha pass** whenever
   a wall-only sidecar was absent, even when **no HD wall was drawn at
   all**. Thus the saber/note repair was unnecessarily contingent on
   wall presence.
2. URP's HD pipeline produces an intermediate stereo/sRGB
   CoreBlit after CopyDepth #1, and a final output after CopyDepth #2.
   The first version could run the HD alpha pass on *both* and
   invalidate the wall sidecar after the intermediate blit, leaving
   the final one without matching wall coverage.

**Follow-up experimental remedy (still draft/unmerged):**
- Track `wallCoreCandidates` whenever the known instanced-HD-wall
  shader fingerprint is observed, **before** attachment/state
  verification. The read-only bridge returns three statuses:
  `NoCoreDraw`, `Ready`, or `CaptureFailed`.
- With `NoCoreDraw`, apply the previously user-validated
  depth+missing-alpha repair **without the wall sampler**, so
  notes/sabers remain opaque in wall-free frames.
- With `Ready`, apply the original HD-wall comparison (0.50 alpha).
  With `CaptureFailed`, **fail closed** and skip the entire pass
  rather than accidentally making a real HD wall opaque.
- In HD mode, arm/consume the alpha pass/sidecar ONLY after the
  **second** completed R32 CopyDepth, never at the first intermediate
  CoreBlit. Transparent/Textured walls retain their proven one-copy
  handling.
- Reset candidate/mirror/frame metadata only after the final output.
  The existing Bloom-ON compositor, its UI capture, MainEffect and
  depth snapshots remain untouched.

**Important caveat:** `NoCoreDraw` means no draw matched the known
HD wall fingerprint; it does not *prove* there is no unrecognized wall
variant. This remains a controlled A/B test, not a production-safe
universal wall detector. If any HD core appears fully opaque, revert
to baseline and inspect `GT_OFF_ALPHA WALL_QUERY status=0` with
the actual GPU wall program. Also inspect saber opacity consistency,
wall alpha, note occlusion, pause/resume, UI, and performance.

New logs in `GTBloomOffAlpha`:
`GT_OFF_ALPHA WALL_QUERY status=0/1/2 coreCandidates=N mirrored=N`,
`GT_OFF_ALPHA HD_NO_WALL ... repairNotesWithoutSidecar=1`,
`GT_OFF_ALPHA HD_SKIP recognized-wall-capture-failed`, and
`GT_OFF_ALPHA APPLIED ... hdMode=1 hdWallSidecar=0/1`.
Depth audit `GT_DEPTH_AUDIT GATE` now prints
`hdFinalOnly=1 copyCount=1/2 pendingWillArm=0/1`.

Recommended log capture (after restarting game, Wall Quality=High,
OFF #1 BASELINE, then ON→OFF #2 REPAIR):

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTBloomDepthAudit:I GTDistortProbe:I GTBloomOffOutput:I GTAlphaHook:E GraphicsTweaks:I > gt-bloom-off-hd-wall-no-flicker.log
```

## Nov 4 — HD/distorted-wall Bloom-OFF alpha trial (unverified on headset)

The user has now visually confirmed that the Bloom-OFF
`DEPTH_AND_MISSING_ALPHA_NO_RGB_KEY` repair makes notes opaque **without
breaking Transparent or Textured walls**. This is user visual evidence,
not a pixel-level RenderDoc confirmation.

New GT #17 draft experiment extends that same repair to Wall Quality
**High (2)** by reusing GT #16's already-tested, independent HD
obstacle core stereo wall-depth sidecar. The **working Bloom-ON
MainEffect, its shader, its depth-copy path and its UI sidecar behavior
are unchanged**. No new D24S8 scene-depth snapshot is added; the normal
URP R32F CopyDepth route already exists in High wall mode.

- The HD-core draw hook (`glDrawElementsInstanced`, and compatible
  non-instanced paths) mirrors only the recognized instanced
  `ScreenDisplacementHD` wall program into the existing
  `RGBA8 + D24S8` stereo wall sidecar **only during the selected
  Bloom-OFF REPAIR activation**; Bloom-ON's original predicate remains
  intact.
- The Bloom-OFF alpha pass receives its **actual audited scene FBO**
  plus scene-color attachment, checks source FBO/color identity,
  stereo dimensions, `wallReady`, `wallDraws>0`, and live wall
  color/depth attachments. If any check fails, the **whole HD pass is
  skipped** (`GT_OFF_ALPHA HD_SKIP`) to avoid making a wall opaque.
- In the fragment shader, pixels with missing scene alpha and live
  scene depth default to alpha **1.00** (the tested note behavior).
  If the *wall-only depth* is live at the pixel and the real scene
  depth is not closer than that wall, the proposed alpha becomes
  **0.50**. This is the same depth visibility comparison as GT #16's
  working Bloom-ON HD core. RGB is never written. Alpha is combined
  with existing output using `GL_MAX`, which **cannot lower an alpha
  value that is already above 0.50**; inspect such cases visually.
- The existing A/B remains OFF #1=BASELINE, OFF #2=REPAIR.
  New `GT_OFF_ALPHA WALL_SIDECAR` and `WALL_QUERY ready=...` logs
  trace sidecar capture/eligibility, `HD_SKIP` explains fail-closed
  frames, and `APPLIED hdWallSidecar=1 hdWallAlpha=0.50` indicates
  an attempted complete stereo overlay.
- The HD sidecar's *per-frame metadata* is reset after its final
  scene output candidate (including rejected alpha passes), while
  the GPU allocations are reused. There is no extra mirroring
  during Bloom-OFF baseline or the existing Bloom-ON sessions.

This is a **controlled visual experiment**, not a proven final HD-wall
fix. It adds the same separate stereo wall depth target known from GT
#16 and therefore may incur significant memory/bandwidth cost.
Check note opacity, HD wall alpha (~0.50), multiple walls/instancing,
occlusion, edges, sabers, HUD, pause/resume and performance. Keep
PR #4 **draft and unmerged** pending test evidence.

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTBloomDepthAudit:I GTBloomOffOutput:I GTBloomOffProbe:I GTDistortProbe:I GTAlphaHook:E GraphicsTweaks:I > gt-bloom-off-hd-wall.log
```

## Nov 4 — Diagnostic A/B #2: remove RGB brightness key from Bloom-OFF alpha mask

The previous direct-route headset test, `gt-bloom-off-direct-route.log`,
confirmed **actual dual-eye alpha reconstruction renders** after the
R32 CopyDepth → direct stereo CoreBlit sequence. In Bloom-OFF session 2
(`REPAIR`), `DIRECT_ROUTE eligible=1`, `strictPair=1`, shader
initialization and `GT_OFF_ALPHA APPLIED` were observed. The user's
**visual observation** was that some objects became opaque, but notes
had a *keying-like* transparency artifact. The log cannot identify
which note pixels were modified.

The first alpha-repair shader used:

```glsl
float brightest = max(scene.r, max(scene.g, scene.b));
float promote = (depth < 0.999999 &&
                 scene.a < 0.015 &&
                 brightest > 0.025) ? 1.0 : 0.0;
```

This RGB threshold may discard dark note faces and black details
(luminance keying). **Diagnostic A/B #2** removes ONLY that condition:

```glsl
float promote = (depth < 0.999999 &&
                 scene.a < 0.015) ? 1.0 : 0.0;
```

The on/off A/B remains OFF #1=BASELINE, OFF #2=REPAIR,
OFF #3=BASELINE, OFF #4=REPAIR. The fragment's source-scene alpha and
stereo depth inputs remain unchanged. GL_MAX alpha blending,
`glColorMask(false,false,false,true)`, existing GLES state saves,
R32 resource/epoch/UV/stereo checks, direct one-copy and two-copy
routing, and HD-wall exclusion also remain unchanged. New
`GT_OFF_ALPHA MODE` and `APPLIED` logs include
`mask=DEPTH_AND_MISSING_ALPHA_NO_RGB_KEY` (MODE uses
`repairMask=`).

**What to inspect:** whether dark note faces and edges become fully
opaque, whether note silhouettes are still offset/holey, and whether
ordinary transparent walls become incorrectly opaque. A fix to
luminance holes would not prove pixel-perfect depth registration;
a wall turning solid would show that a depth-only mask is too broad.
This is **not production-ready**, remains in unmerged draft PR #4,
and does not modify Bloom-ON MainEffect.

Capture:

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTBloomDepthAudit:I GTBloomOffOutput:I GTBloomOffProbe:I GTAlphaHook:E GraphicsTweaks:I > gt-bloom-off-no-rgb-key.log
```

## Nov 4 — Forced URP depth succeeds, transparent-wall route has ONE copy per scene

The user's `gt-bloom-off-depth-forced.log` confirms the changed
`RequiresCameraDepth()` policy is working: `GT_OFF_ALPHA DEPTH_POLICY
enabled=true forcedForOff=true wallQuality=0 smokeQuality=0`; relevant
camera updates report `controllers=1` or `3`. The A/B sessions were
OFF #1 BASELINE → ON → OFF #2 REPAIR → ON → OFF #3 BASELINE, with
`hdWallModeNow=0`, no HD exclusion.

| Completed OFF interval | R32 CopyDepth completed | Strict matches with previous two-copy-only gate |
| --- | ---: | ---: |
| gen 1 BASELINE | **3,721** | **0** |
| gen 3 REPAIR | **1,353** | **0** |

**Root cause of zero alpha draws this time:** With forced URP depth
but transparent walls, each depth epoch produces a single R32F
CopyDepth, followed immediately by the stereo scene-to-output
CoreBlit. Diagnostic examples have `copyCount=1`,
`inputMatch=1 alive=1 epochMatch=1 recent=1 sizeMatch=1`,
`outputViews=2 r32Views=2`. The old `copiesInEpoch==2` final
output gate was appropriate only for the HD/displacement route,
which includes an intermediate blit and second depth copy.
There are no `GT_DEPTH_AUDIT ARM`, `POST_MATCH`, `GT_OFF_ALPHA
ENTER`, or `APPLIED` events in the forced-depth log; the shader
still hasn't run.

**Follow-up isolated matcher adjustment**: keep the existing
two-copy route untouched, but accept a one-copy **direct-to-sRGB
output** ONLY if:
- R32F copy finished successfully in the same scene epoch;
- current source scene color and original D24S8 depth match,
  depth texture alive, and full-resolution two-eye attachments;
- the CoreBlit occurs **immediately after** the recorded copy,
  with no tracked intermediate stage;
- the output framebuffer's `GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING`
  is `GL_SRGB`, which matches the RenderDoc XR output. Any
  unknown/linear encoding is conservatively rejected;
- the previously required identity UV transform, post-original-draw
  verification, frame-resource checks, and HD-wall exclusion all
  remain enforced.

The `GT_DEPTH_AUDIT DIRECT_ROUTE` log reports the actual output
encoding and gate result. `GT_DEPTH_AUDIT SUMMARY` now includes
`oneCopyCandidates`, `oneCopySrgbMatches`, and
`twoCopyMatches`. If `DIRECT_ROUTE eligible=0`, do NOT loosen the
gate without checking actual output format. The first actual visual
A/B is still pending; wall pixels whose original alpha is zero
might be promoted incorrectly and require further material-specific
masking. This is a **draft-branch experiment**, not a validated fix.

## Nov 4 — Transparent walls remove URP's R32 CopyDepth entirely

User supplied `gt-bloom-off-ab(1).log` with walls set to Transparent and
confirmed no perceptible visual change. The intended settings cycle was
OFF #1 BASELINE → ON → OFF #2 REPAIR → ON → OFF #3 BASELINE.

**This test is different from the prior High/HD wall test:** the repair
isn't merely hidden behind the HD wall safety exclusion. **There are no
R32F CopyDepth draws at all** in the Bloom-OFF gameplay pipeline.
Complete `GT_DEPTH_AUDIT SUMMARY` for gen 1:

```text
GT_DEPTH_AUDIT SUMMARY gen=1 invalidations=2274
  copyDepthCompleted=0 probableOutputs=0 strictPairs=0
```

Gen 3 (the REPAIR session) likewise:

```text
GT_DEPTH_AUDIT SUMMARY gen=3 invalidations=1501
  copyDepthCompleted=0 probableOutputs=0 strictPairs=0
```

Despite depth attachments existing on the scene FBO, the fullscreen
program never performs the R32 `_CameraDepthAttachment` CopyDepth,
so the alpha reconstruction's correctly conservative two-copy gate
rejects every frame. **There are no `GT_OFF_ALPHA APPLIED` lines.**
One `GT_BLOOM depthCopies=1` sample during gen 3 belongs to the
separate old MainEffect depth-snapshot mechanism, not URP CopyDepth.
Do not conflate those independent counters.

Root cause in GT's camera policy:
`RequiresCameraDepth()` previously requested depth only for SmokeQuality
>1 or screen-displacement effects. With low/transparent walls and low
smoke, it disabled URP's `requiresDepthTexture`, so the R32 target
was no longer produced.

**New A/B-specific experiment** (draft branch only):
`RequireBloomOffDepthForExperiment()` requests a depth texture whenever
Bloom toggle=OFF and BloomQuality=0, in *both* BASELINE and REPAIR
sessions. It retains the existing policy during Bloom ON. Both
`DepthTextureController_Init` and
`SettingsApplicatorSO_ApplyGraphicSettings` use the same centralized
`RequiresCameraDepth` policy, so a new gameplay camera and settings
toggles should agree. Logging:
`GraphicsTweaks: GT_OFF_ALPHA DEPTH_POLICY enabled=1
forcedForOff=1 ... controllers=N`.

**Expected follow-up:** restart with Transparent wall quality, compare
baseline OFF #1 versus repair OFF #2 after ON→OFF. The new log should
first show `GT_DEPTH_AUDIT COPY_DONE` (hopefully two writes per
epoch), then `CORE strictPair=1`, followed by
`GT_DEPTH_AUDIT ARM`/`POST_MATCH` and `GT_OFF_ALPHA ENTER` or
`APPLIED`. If there are still zero R32 copies, this requests depth
but URP/Quest has another gate; inspect camera setting lifecycle before
changing the alpha shader. The extra depth rendering/copy can have a
nontrivial GPU cost: **do not ship this experiment as a production
default** without perf comparison.

The log used the older `distortedModeMaySkip=1` MODE string, rather
than the new diagnostic build's `hdWallModeNow` and `BLOCKED`
strings. Do not claim that this upload independently verified the
new diagnostics.

## Nov 4 — A/B headset run: zero visible change because no alpha passes executed

User's `gt-bloom-off-ab.log` has the intended settings transitions and
two completed OFF intervals:

| OFF session | Probe gen | Variant | Depth match in completed interval | Alpha draws |
| --- | ---: | --- | ---: | ---: |
| 1 | 2 | BASELINE | 1,606 / 1,606 | 0, expected |
| 2 | 4 | REPAIR | 1,801 / 1,801 | **0, unexpected** |
| 3 | 6 | BASELINE | ongoing | 0, expected |

`GT_DEPTH_AUDIT BLIT_UV` samples in the REPAIR interval all report
`identity=1`. There is **no `GT_OFF_ALPHA ENTER`,
`initialized`, `APPLIED`, `SKIP`, or compile error**—so the test
did not execute the proposed alpha draw. A/B session counting is
correct, and the strictly matched R32 depth route remains functional.

Likely cause: the original A/B implementation hard-skips
`DistortedWallProbe::IsDistortedMode()`, which can be true if the
configured `WallQuality` is High (value 2), and its previous MODE log
only contained a generic `distortedModeMaySkip=1` constant, not the
actual value. **The uploaded log does not include the wall-quality
setting**, so the cause is not proven. Alternatively, an arming,
after-draw, or preflight guard may have rejected the pass without an
existing diagnostic.

Follow-up audit has **no GPU rendering behavior changes**:
`GT_OFF_ALPHA MODE` now logs `hdWallModeNow` and
`hdWallExclusionActive`; blocked repairs log
`GT_OFF_ALPHA BLOCKED reason=HD_WALL_QUALITY_2`, before/after route
shows `GT_DEPTH_AUDIT GATE`, `ARM`, `POST_MATCH`,
`POST_REJECT`, and the alpha renderer logs `ENTER` or a bounded
`SKIP` reason. This will distinguish a deliberate safety exclusion
from a hook dispatch or framebuffer gate bug.

A simple controlled test with the already-built A/B binary, if the
user actually has High wall quality selected: change Wall Quality to
**Medium** (or Low), **restart the game** so
`DistortedWallProbe::SetWallQuality` refreshes its cached value, and
repeat OFF → ON → OFF. Do not interpret this as a production HD wall fix;
the existing exclusion remains in place.

## Nov 4 — Bloom OFF alpha-only GL_MAX A/B experiment

**This branch now includes an opt-in-by-toggle headset visual experiment.**
`BloomOffAlphaExperiment.cpp/.hpp` is independent of
`MainEffectAlpha` and does **not** allocate/copy depth textures. It
reads the existing scene-color array plus the latest completed R32F
`CopyDepth` array and writes alpha alone into the existing XR output,
one eye at a time, only after Unity's original `CoreBlit` returns.

**A/B procedure (automatic by Bloom-OFF activation):**

- **OFF session 1** → **BASELINE** (no alpha rendering);
- toggle Bloom **ON**, then **OFF session 2** → **REPAIR**;
- toggle Bloom **ON**, then **OFF session 3** → **BASELINE**;
- optionally repeat for OFF session 4 → **REPAIR**.

The first OFF activation can occur at startup. `GT_OFF_ALPHA MODE`
records the true session index and chosen variant. A `REPAIR` variant
only performs GL writes when the independent depth audit reports an
exact source-color match, **two** completed R32F copies in the current
scene epoch, valid stereo multiview output, matched D24S8 input, and
the required resolution and texture lifetime. A mismatched frame
automatically remains stock. The actual completed pass emits
`GT_OFF_ALPHA APPLIED ... eyes=2`. To avoid misaligned per-pixel
depth/color coordinates when CoreBlit flips or offsets UVs, patching
additionally requires **identity `_BlitScaleBias = (1,1,0,0)`**;
`GT_DEPTH_AUDIT BLIT_UV` logs the sampled uniform and whether that
extra gate passed. `strictPair=1` alone does not permit drawing if
the UV transform is nonidentity.

**Pixel logic / risk:** At a depth-covered location
(`R32 depth < 0.999999`) where the **source** scene alpha is near zero
(`< 0.015`) but RGB is visible (`maxRGB > 0.025`), the shader
proposes alpha=1, otherwise zero. Alpha-only **GL_MAX blending**
retains the greater of the original XR alpha and the proposed alpha.
This leaves RGB **untouched**, and preserves existing partially
transparent alpha wherever the source alpha was nonzero. It is **not**
a semantic obstacle classifier: an obstacle core with zero source
alpha and its own depth/color could also be promoted; observe ordinary
wall opacity closely. The entire experiment **skips HD/distorted wall
quality=2**, because its sidecar is not available in Bloom OFF.
There is no visual fix claimed for that wall mode.

**GLES safety:** Before any draw, validate the same scene source binding,
live R32/output texture, output attachment, render dimensions and
both stereo eye FBO configurations. The pass uses the existing
`glDrawArrays` trampoline without retriggering the hook; saves/restores
draw framebuffer, program, VAO, viewport, color write mask, blend
factors/equations, relevant raster state, and scratch texture unit's
texture+sampler binding. No readback, no extra depth copy, and no
persistent edits to MainEffect shaders/alpha path.

**Capture log** from one game session (start with Bloom OFF, then ON,
OFF, ON, OFF):

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffAlpha:I GTBloomDepthAudit:I GTBloomOffOutput:I GTBloomOffProbe:I GTAlphaHook:E GraphicsTweaks:I > gt-bloom-off-ab.log
```

Interpretation: compare headset passthrough note opacity, saber opacity,
UI, ordinary walls, and performance across BASELINE versus REPAIR.
Keep graphics mode and wall quality constant. If shader compilation,
FBO completeness, or depth matching fails, this run is evidence of a
missed gate and must not be treated as a successful visual fix.
PR #4 remains draft/unmerged; Bloom ON `Hidden/MainEffect` and
existing wall/UI sidecars remain completely unchanged.

## Nov 4 — Headset R32 audit: strict same-frame depth/output metadata matches

User supplied `gt-bloom-r32-audit.log`, with actual mode sequence
**OFF → ON → OFF → ON → OFF** (generations 1–5). This run began
directly in Bloom OFF (`mainEffectSeen=0`), then exercised mode
switching. Two completed OFF intervals have final `GT_DEPTH_AUDIT
SUMMARY` records:

| OFF interval | Depth invalidations | Completed R32 CopyDepth draws | Likely final output candidates | Strict metadata pairs |
| --- | ---: | ---: | ---: | ---: |
| Gen 1 (startup → gameplay) | 827 | 1,233 | **554** | **554** |
| Gen 3 (after ON→OFF) | 1,269 | 2,538 | **1,269** | **1,269** |

Gen 5 (final OFF interval) was still active when logging stopped, so
no closing `SUMMARY` exists for it. Sampled gen 5 `CORE` entries
also included repeated `likelyFinal=1 strictPair=1` with
`copyCount=2`.

**Confirmed metadata:** When the probe recognizes a final candidate,
the R32 output is alive (`glIsTexture=TRUE`), its two-layer multiview
FBO attachment (`r32Views=2`) was drawn twice during this same scene
depth epoch, its bound depth input matches the D24S8 scene depth
attachment, and the final CoreBlit input color and output dimensions
match that exact scene. The final FBO also reports
`outputViews=2`. Sample gen 3, 1680×1760:

```text
GT_DEPTH_AUDIT COPY_DONE gen=3 event=4 epochCopy=2 r32=459
  inputDepth=458 sceneDepth=458 inputMatch=1 alive=1
  size=1680x1760 views=2
GT_DEPTH_AUDIT CORE gen=3 event=5 prog=2 scene=89/457/458
  output=92/453 outputViews=2 outputSize=1680x1760 r32=459
  r32Fbo=90 r32Views=2 copyCount=2 depthInput=458
  inputMatch=1 alive=1 epochMatch=1 recent=1 sizeMatch=1
  likelyFinal=1 strictPair=1
```

The **first startup frames** do produce just one CopyDepth per epoch.
The strict gate rejects those frames rather than consuming the first
copy as if it were final. This is expected and desirable for a future
alpha experiment. All visible `COPY_DONE` diagnostic samples report
`inputMatch=1 alive=1 views=2`; these logs are rate-limited, not
an exhaustive per-draw trace.

**What this proves:** Unity's existing sampled R32 stereo depth copy
is a *strong* candidate for Bloom-OFF post-CoreBlit alpha
reconstruction. We can associate the latest completed copy to the
current scene color/output draw without ever using MainEffect's
stale `resources.depthCopy`, and the relationship survives config
transitions.

**What this does NOT prove:** Pixel-level depth/color registration,
the depth data's meaning for transparent/distorted walls, correctness
of second-eye pixel contents, or that a particular source texture
would remain safe if an additional draw/write were inserted. A
future Bloom-OFF alpha-only A/B should be independent and disabled
by default, preserve RGB and all original compositing, require every
matching gate, and initially target notes/basic opaque geometry
rather than HD distortion without a dedicated wall exclusion.
MainEffect shader/snapshots/GL behavior remain untouched.

**Status:** audit success, not a completed bloom-off visual fix.
PR #4 stays DRAFT and unmerged.

## Nov 4 — Read-only R32 CopyDepth → CoreBlit lifetime experiment

**Implementation:** `src/RestoredBloom/BloomOffDepthAudit.cpp/.hpp` is
an independent, observation-only module, connected by small forwarding
callbacks from `BloomOffOutputProbe` and one *post-original-draw*
notification in the existing GLES hook. The merged
`Hidden/MainEffect` shader, GLSL, snapshot lifecycle, wall/UI
sidecars, color/alpha output, and Bloom ON draw branch are untouched.

The experiment tracks, **only while Bloom toggle=OFF and quality=0**:

1. **Scene depth epoch:** identify the live framebuffer's texture-backed
   color and depth at each `glInvalidateFramebuffer` depth event; a new
   event immediately invalidates old CopyDepth matches.
2. **URP CopyDepth:** identify a fullscreen draw with active
   `_CameraDepthAttachment` sampler, no `_BlitTexture` sampler, and
   texture-backed **single-channel R32F framebuffer output** (queried
   from attachment component sizes and `GL_FLOAT`, not a fixed GL ID).
   Capture sampled D24S8 input texture *only if its sampler unit is
   already active*; `-1` means **unknown**, not absent.
3. **Completed draw:** record the R32F output only **after** the
   original `glDrawArrays` returns. Require at least two such writes in
   the same scene-depth epoch (matching the two CopyDepth draws in
   the November 4 RenderDoc capture).
4. **CoreBlit candidate:** match the current `_BlitTexture` texture
   array exactly against the recorded source scene-color texture;
   check a separate RGBA8 output, matching dimensions, R32F
   `glIsTexture` liveness, depth-sampler input identity, recent
   same-epoch copy, and output FBO's OVR multiview count.
   `strictPair=1` means all *instrumented* conditions passed,
   **not** that both eyes' pixels or final transparency are proven
   correct.

Logging tag: `GTBloomDepthAudit`; events:

- `GT_DEPTH_AUDIT MODE`, `SCENE`
- `GT_DEPTH_AUDIT COPY_PRE`, `COPY_DONE`
- `GT_DEPTH_AUDIT CORE` — `likelyFinal` and `strictPair`
- `GT_DEPTH_AUDIT SUMMARY` — copy/output counts on setting change

**Test procedure:** Install the QMOD from the build containing this
commit, launch a gameplay map with visible notes and walls, and toggle
**Bloom ON → OFF → ON → OFF** as before. No separate BloomQuality
control is needed. Capture one combined log:

```bat
adb logcat -c
adb logcat -v time -s GTBloomDepthAudit:I GTBloomOffOutput:I GTBloomOffProbe:I GTAlphaHook:E GraphicsTweaks:I > gt-bloom-r32-audit.log
```

**Interpretation:** If `COPY_DONE` shows `inputMatch=1` on both
copies and `CORE` reports `strictPair=1`, we have a strong basis
for a subsequent **separate** Bloom-OFF alpha A/B using Unity's R32F
texture. If `views`, sampler binding, alignment, or depth epoch
fails, retain the log and refine the probe—**do not** silently treat
a partial match as proof. A screenshot of the second eye (slice 1)
would still help validate geometric alignment.

**Safety:** No shaders, textures, framebuffer contents, or GL texture
bindings are changed by this experiment. It does not introduce alpha
writes or new `glCopyImageSubData` calls. The one extra
`ObserveDrawComplete` callback executes after Unity's original
non-MainEffect draw; the Bloom ON `Hidden/MainEffect` branch is
unchanged. Draft PR #4 remains unmerged.

## Nov 4 — Bloom OFF RenderDoc capture validates stereo output and broken note alpha

The user supplied `bloom_off.rdc` (RenderDoc Meta fork 1.41-based,
one Quest 3 gameplay frame) and three Texture Viewer screenshots taken
at **EID 1289**, `glDrawArrays(3)`, near end-of-capture.
The selected output is **XR Texture [21]**, **1680×1760×2**,
**R8G8B8A8_SRGB** (slice 0 shown).

**Visual proof:** With the Texture Viewer set to RGB, red and blue
note blocks are plainly present. In **A only**, walls and saber
silhouettes are white but the red/blue note blocks are absent/black.
With RGBA composited on the checkerboard, those note blocks disappear
despite existing RGB. Thus the current Bloom OFF XR output contains
rendered note color but **does not have usable opaque alpha coverage
for those notes**. This is specifically why blindly preserving the
existing output's alpha will not fix note visibility in passthrough.

The RDC binary's embedded resource labels independently confirm:
- `_CameraTargetAttachment_1680x1760x2_R8G8B8A8_SRGB_Tex2DArray_Dynamic`
- `_CameraDepthAttachment_1680x1760x2_D24_UNorm_S8_UInt_Tex2DArray_Dynamic`

The API Inspector immediately before the final selected draw
shows `glBindTexture(GL_TEXTURE_2D_ARRAY, _CameraTargetAttachment...)`
at EID 1285 and a subsequent output FBO bind at EID 1286.
Together with the previous repeatable ON/OFF GL trace and
three-rotating-target behavior, this is strong support for the
`_BlitTexture` **scene-color → XR output** candidate.

**Caveats:** The provided views document slice **0**; stereo
resource allocation is confirmed, but per-eye correctness and the
exact depth contents at the last pre-invalidation event are not yet
visually inspected. Also, the screenshot does not conclusively
identify whether the exact scene depth attachment contents line up
with final color in that specific frame. Avoid assuming that
resource-name similarity proves depth registration.

**Additional source-code constraint:** The merged HD wall sidecar is
**not currently active with Bloom OFF**:
`MirrorHDWallDraw` returns if
`!mainEffectSeen || !IsDistortedMode() || !UIAlphaOpacity::IsEnabled()`;
`UIAlphaOpacity::Apply()` disables its sidecar when
`Bloom==false || BloomQuality==0`.
Therefore it would be wrong to assume the HD wall mask is available to
exclude distorted wall pixels from `depth < 1` opaque promotion in
Bloom OFF. This is a required design item for the later fix.
A note-only/depth-only A/B must be tested with non-distorted walls
initially, or provide a separate bloom-off wall exclusion mask
before enabling depth-derived opacity for distorted mode.

**Safe next step:** Build a **separate** Bloom-OFF-only experimental
depth-capture/alpha path, never using the Bloom-ON
`MainEffectAlpha::resources.depthCopy`. Prefer a *read-only*
first pass that verifies 2 layers, D24S8, matching source texture,
presentation target dimensions and same-frame capture/consume pairing,
then a strictly gated reversible alpha-only A/B. Preserve source
RGB, note occlusion and wall opacity 0.75 (ordinary) /
0.50 (HD); do not modify the merged Hidden/MainEffect shader or
its draw-hook behavior. PR #4 remains draft.

## Nov 4 — Second headset trace: probable final XR color blit identified

The second user trace `gt-bloom-output-route.log` contains
**ON → OFF → ON → OFF**, with effective toggle/quality 0/0 in generations
**2** and **4**. The new `glBlitFramebuffer` hook installed
successfully, but **no `GT_OUTPUT BLIT` call** appeared in either OFF
interval. Generation 2 summarized `blits=0` after 36,240 traced
events, 34,428 fullscreen candidates, and 1,812 depth invalidations.
Generation 4 also had no BLIT log before capture ended.

In both OFF intervals, a reproducible **20-event cycle** was visible
after one scene-depth invalidation:

| Stage | GPU program (run-local) | Gen 2 example | Gen 4 example | Interpretation |
| --- | --- | --- | --- | --- |
| Scene depth invalidated | n/a | FBO 117 color 496 depth 497 | FBO 160 color 616 depth 617 | Source stereo scene framebuffer; depth about to be discarded |
| First shader draw | 5 | FBO 118 color 498 | FBO 161 color 618 | `_CameraDepthAttachment` shader; depth-related output |
| Second draw | 4 | FBO 119 color 499, `_BlitTexture` = 496 | FBO 162 color 619, `_BlitTexture` = 616 | Intermediate shader blit; source is scene color |
| Third draw | 5 | Same depth-related intermediate | Same depth-related intermediate | Additional depth-related draw |
| Fourth draw | **3** | FBOs 128/129/130, colors 514/515/516 | FBOs 171/172/173, colors 634/635/636 | **Probable XR presentation blit**; `_BlitTexture` matches scene color |

For each program 3 sample, the input sampler unit was `0`, the
already-active unit was `0`, and the `GL_TEXTURE_BINDING_2D_ARRAY`
on that unit matched the last recorded scene color texture.
**All 25 logged program-3 draws in generation 2 and all 25 in
generation 4 matched source color**. All **50** had
`sinceDepthEvents=4`. This relationship repeats across alternating
full-resolution scene sizes of 1680×1760 and 2184×2288.

A program-3 destination **rotated across three FBOs** at steady
resolution (e.g. 128→129→130→128 with textures 514→515→516).
This strongly suggests an XR swapchain/presentation stage, but does
**not** prove that it is the final headset presentation without an
external GPU capture or a safe diagnostic test.

**Actionable implications:**

1. Implement any experimental Bloom-OFF repair in the *separate*
   `BloomOffOutputProbe` / future `BloomOffAlpha` module. The
   `Hidden/MainEffect` shader, draw ordering, snapshot policy, UI
   mask, wall sidecars, and Bloom-ON code must remain unchanged.
2. Gate on **Bloom OFF**, program fingerprints (not hardcoded program
   ID 3), a 2-layer fullscreen color attachment, dimensions, and
   the equality of the live `_BlitTexture` input texture to the
   scene color attached during a **recent** pre-invalidation depth
   event. Do not use only a time window or a numeric FBO ID.
3. Design a **new per-presentation scene-depth lifetime**, tied to
   that exact scene color/source FBO and reset after each accepted
   output draw. The existing `MainEffectAlpha` snapshot is stale
   across OFF intervals and must never be used as-is.
4. First conduct a strictly gated A/B on Bloom OFF output alpha:
   make it reversible on every other resume/test cycle, verify
   note opacity and passthrough, and retain original RGB. Preserve
   transparent walls/overlays rather than automatically promoting
   all scene-depth pixels to opaque.
5. A separate read-only confirmation of source texture identity and
   2-layer output target geometry is preferable before enabling
   any output-alpha writes. A Shader program number remains valid
   only in its current GLES context.

**Status:** high-confidence output-stage candidate. No rendering fix
has been made; PR remains DRAFT.

## Nov 4 — Separate high-resolution Bloom OFF output-stage probe

After the first ON/OFF results established `Hidden/MainEffect` was
missing, we added a **separate** `BloomOffOutputProbe.cpp/.hpp` module.
It does **not** modify the merged MainEffect reconstruction code,
shader, draw order, depth capture policy or sidecars. The existing GLES
draw/invalidation hooks only call two query-only observation functions,
and `main.cpp` forwards effective settings/installs a dedicated
`glBlitFramebuffer` observation hook.

This probes only when `Bloom=false && BloomQuality=0`; ON mode has
negligible branch-only overhead and keeps the original MainEffect
reconstruction behavior.

- `GTBloomOffOutput: GT_OUTPUT MODE gen=... traceEnabled=1` marks
  actual OFF config (ON logs `traceEnabled=0`).
- `GT_OUTPUT DEPTH` samples texture-backed scene FBO color/depth at
  invalidation, with event ordering and change detection.
- `GT_OUTPUT DRAW` samples **only high-resolution** candidate draws
  (viewport at least 1024×1024, shader exposes `_BlitTexture` or
  `_CameraDepthAttachment`), including target FBO/color/depth,
  shader fingerprint, viewport, and the most recent depth attachment.
  It reads `_BlitTexture`'s sampler **unit**, and reports current
  texture bindings *only if the already-active texture unit matches*.
  No GL state is changed to inspect textures; a `-1` binding means
  unknown, **not** no source texture.
- `GT_OUTPUT BLIT` samples the existing GLES
  `glBlitFramebuffer` calls (if available), with actual GL READ/DRAW
  FBO attachment IDs and source/destination rectangles, then invokes
  the original call unchanged.
- `GT_OUTPUT SUMMARY` prints a bounded summary at a settings-mode
  transition observed on the GLES render thread.

This is another **read-only diagnostic**, not a working bloom-off alpha
repair. Program/FBO/texture names are run-local and can be recycled.
A `DRAW` with a known `_BlitTexture` signature is only a plausible
presentation target, not proof that it is the headset's final swapchain
surface. If the evidence remains ambiguous, the next step will be a
targeted RenderDoc capture of one such draw or the XR submission route.

### Next headset test

Use the new diagnostic QMOD. No need to change BloomQuality directly.

1. Enable **Bloom ON** and start gameplay (same environment as before).
2. Toggle **Bloom OFF** in game and continue gameplay for ~10–20 seconds.
3. If feasible, toggle ON then OFF a second time, to test whether
   source/target FBO identity is stable across settings updates.

Start logcat **before toggling OFF**, and save the whole combined log:

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffOutput:I GTBloomOffProbe:I GTAlphaHook:E GraphicsTweaks:I > gt-bloom-output-route.log
```

We need `GT_OUTPUT DRAW` and `GT_OUTPUT DEPTH` plus any `GT_OUTPUT
BLIT`. If no `BLIT` appears, that itself suggests rendering uses
fullscreen shaders instead of `glBlitFramebuffer` for final output.

The resulting table of matching output target/viewport, depth
source, and ordered draw/blit events will inform a **new guarded
Bloom-OFF-only** alpha repair trigger. The merged Bloom ON path is
explicitly excluded from modifications. PR #4 stays DRAFT.

## Nov 4 — First combined ON/OFF log: definitive pass-trigger gap

The tester supplied a **single combined log** `gt-bloom-on.log` with
**ON → OFF → ON → OFF** transitions in the same process. A and C are the
only practical in-game settings; there is no separate in-game
`BloomQuality` selector. The resulting mode fingerprints confirm
the Bloom toggle itself switches the effective quality:

| Mode generation | Config observed | MainEffect draws | Depth invalidations | Successful depth copies |
| --- | --- | ---: | ---: | ---: |
| 1 | toggle=1, quality=1 | 389 | 1028 | 730 |
| 2 | toggle=0, quality=0 | **0** | 1036 | **1** |
| 3 | toggle=1, quality=1 | 1677 | 3349 | 3301 |
| 4 | toggle=0, quality=0 | **0** | 1719 | **1** |

These are **unequal-duration totals**, not frame- or time-normalized rates.
However the zero MainEffect draw count across two sizeable OFF windows,
and the corresponding nonzero ON counts, directly establishes that the
existing `Hidden/MainEffect` alpha reconstruction trigger disappears
in the tested Bloom OFF configuration.

Depth invalidation still occurs regularly with a texture-backed scene
color/depth attachment even while OFF. Examples, *run-local IDs*:
- OFF gen 2 scene invalidation: FBO=85 color=369 depth=370.
- OFF gen 4 scene invalidation: FBO=115 color=546 depth=547.
- The shader fingerprint `_CameraDepthAttachment` still appears on
  fullscreen GLES draw variants. Several other blits continue to appear,
  including shaders with `_BloomTex` uniforms; this is **not** proof
  that the main bloom composite still executes.

**Important state-lifetime finding:** Because the tester switched
modes in one process, `mainEffectSeen` was already latched from an
earlier ON phase and stayed `armed=1` during OFF. The first OFF
invalidation captured a depth snapshot from a *different* framebuffer
(FBO 100/color 405/depth 406 in gen 2; FBO 123/color 559/depth 560 in
gen 4), and subsequent relevant scene-depth invalidations failed to
replace it: logged
`Skipping other depth source while pending`, with expected
FBO 100 vs encountered 85 (gen 2) and expected FBO 123 vs encountered
115 (gen 4). Subsequent OFF summaries kept `depthCopies=1` and
`depthReady=1` despite hundreds of depth invalidations. Without
MainEffect to consume/reset the snapshot, the pending state persists.
It currently has no observed alpha-reconstruction consumer in OFF mode,
but should **never be reused unconditionally** at a new bloom-off
composite trigger; it could be wrong/stale.

**Next:** Locate a deterministic *final color output* event with
matching attachment dimensions/source texture (likely an existing
blit or another URP pass) and pair it with a depth capture lifecycle
scoped to that event. Do NOT simply run the current final repair at
any three-vertex draw. A focused read-only target-blit and depth
attachment trace is the highest-value next experiment.

## Why it exists

GT's existing `Hidden/MainEffect` draw hook runs the alpha-repair pass.
The existing `SnapshotDepth` guard also waits until `mainEffectSeen`
is true. When the game's main effect is disabled, that particular shader
may not execute, leaving the existing capture/repair path unreachable.

There are *two separate config controls*:
- `BloomQuality == 0` selects `MainEffectOption::Off`, regardless of
  the `Bloom` toggle.
- `Bloom` separately gates the fake-glow behavior and, together with
  `BloomQuality > 0`, the UI sidecar.

The probe records **both**. A config label is not proof the GPU executed
a particular pass; the GLES logs are the evidence.

## Instrumentation

- `GTBloomOffProbe: GT_BLOOM MODE`: effective config change on main
  thread; reports `bloomToggle`, `quality`, expected MainEffect and UI sidecar.
- `GT_BLOOM DRAW`: bounded `glDrawArrays` fullscreen candidates
  (`GL_TRIANGLES` counts 3/6 or `GL_TRIANGLE_STRIP` count 4). Reports
  program ID (run-local), uniform-based shader fingerprints, current
  draw/read framebuffer, attachment IDs/types, viewport and whether
  MainEffect has *ever* been observed on this render thread.
  Samples the first two occurrences per program and caps at 96 logs
  per config generation.
- `GT_BLOOM INVALIDATE`: bounded pre-invalidation readout of the
  attached color and depth resources, including before MainEffect
  has ever been observed. Caps at 72 per config generation; the first
  eight can include color-only invalidations.
- `GT_BLOOM SUMMARY`: periodic counts of intercepted drawArrays,
  fullscreen candidates, **actual recognized** MainEffect invocations,
  invalidations, invalidations including depth, and successful snapshots.
  The snapshot count is a delta of the existing global counter; no
  new depth capture is performed.

**No actual GL draw/copy, attachment, shader, or uniform behavior is
modified by the probe.** Query-only GL calls are limited to sampled
events; there is no per-frame GPU readback or pixel inspection. It adds
some diagnostic overhead to eligible calls, so use only for testing.

## Test matrix (corrected for in-game settings)

Only **A (Bloom ON)** and **C (Bloom OFF)** can be selected directly
in the tested UI. In-game toggle changes produce quality=1 when ON,
quality=0 when OFF, as confirmed by the probe's own config markers.
Do not require the user to manipulate BloomQuality separately.

A single **ON → OFF → ON → OFF** log already captured both modes, so
no need to repeat this comparison. A clean-process OFF launch is still
useful *only* if we specifically want to prove the `mainEffectSeen`
latch stays false from startup. It is not necessary to establish the
current pass-trigger gap.

If repeating for a follow-up focused probe, keep map, resolution scale,
walls, camera and gameplay scene similar:

```bat
adb logcat -c
adb logcat -v time -s GTBloomOffProbe:I GTAlphaHook:E GTUIMask:E GraphicsTweaks:I > gt-bloom-combined.log
```

## How we interpret results

- If **no `main=1` DRAW and `mainEffect=0` in SUMMARY**
  under `BloomQuality=0`, the repair target is absent.
- If matching scene FBO depth invalidations **do** remain present,
  a future fix might use them as a capture source—but this probe does
  not prove their suitability or modify capture.
- If depth invalidations disappear/shift to another FBO, a future
  implementation needs another source or trigger.
- If fullscreen blits continue in bloom-off, examine stable **shader
  uniform signatures** and framebuffer identities, *not* numeric
  program names across runs.
- Only after comparing ON/OFF traces should we select a non-bloom
  final-alpha hook. Do not re-enable global brightness alpha as a
  shortcut; preserve note and UI coverage.

## Invariant

Keep GT #14–#16 behavior unchanged and protect the merged branch.
This diagnostic branch should stay **DRAFT** until logs show a safe
bloom-off hook and a subsequent targeted implementation is headset-tested.
