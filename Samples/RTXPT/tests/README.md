# RR input and resource contract GPU regression

NRD time units and previous-frame confidence coordinates are documented in
[NRD_INPUT_CONTRACTS.md](NRD_INPUT_CONTRACTS.md), including the conservative footprint
policy and the regression commands.

Per-layer NRD distance collection, Prepare GPU regression and debug views are
documented in [NRD_HIT_DISTANCE.md](NRD_HIT_DISTANCE.md).

## DX compiler

The GPU tests ask Diligent for DXC, as the path tracer does. When the DX compiler
cannot be loaded, Diligent compiles with FXC (D3D12) or GLSLang (Vulkan) instead and
only warns `... Using default shader compiler`. The message callbacks of the tests
count that warning as an error (`DXCompilerFallback.hpp`), so a test fails instead of
passing on another compiler. D3D12 loads `dxcompiler.dll` and Vulkan
`spv_dxcompiler.dll` from the DLL search path, unless the test takes a compiler DLL
argument; for Vulkan that DLL must be SPIR-V-capable.

## Shared pipeline instance resource regression

On Windows, build the opt-in `RTXPTInstanceResourceBindingTest` target in a Debug
Sample build. Build `RTXPT` as well to stage the engine/archiver DLLs and shaders:

```powershell
cmake --build <sample-build> --config Debug --target RTXPT RTXPTInstanceResourceBindingTest
$bin = "<sample-build>/DiligentSamples/Samples/RTXPT/Debug"
& "$bin/RTXPTInstanceResourceBindingTest.exe" "$bin/GraphicsEngineD3D12_64d.dll" "$bin/shaders;$bin/shaders/NRD"
& "$bin/RTXPTInstanceResourceBindingTest.exe" "$bin/GraphicsEngineVk_64d.dll" "$bin/shaders;$bin/shaders/NRD"
```

The test creates two actual pass instances sharing one render state cache and
compares GPU readbacks byte-for-byte with instances using independent caches.
It alternates distinct inputs/constants over four frames for Accumulation,
Compute, DenoisingGuidesBaker, PostProcess, SuperResolutionInput, TemporalAA and
ToneMapping. EmissiveTriangle and Skinning additionally cover delayed first Bind
and rebuilding each SRB after another instance has initialized, with different
dispatch counts and replacement output buffers. The pre-fix implementation fails
all four EmissiveTriangle/Skinning cases on both APIs. Assertion/validation errors
are counted and cause a nonzero exit without a modal assertion dialog.

An optional final argument selects `skinning`, `emissive`, `bindless`, `accumulation`,
`compute`, `guides`, `postprocess`, `srinputs`, `taa` or `tonemapping`.

The `bindless` cases reject zero-capacity pass creation, missing texture tables and
binding counts different from the compiled capacity. GPU readbacks compare materials
without textures and textured emitters at the last slot of 256/1024/4096-entry tables,
including rebinding placeholder tables after textured dispatches. Both path-tracing
and emissive passes require a nonempty table; materials without textures retain their
factor values through material flags rather than a separate shader variant.

## Vulkan RGB10A2 UAV status

hzqst/DiligentCore#8 (`2fab46b3`, 2026-10-29) maps the RGB10A2 formats to Vulkan's
A2B10G10R10, so `DenoiserNormalRoughness` (RGB10A2_UNORM) is a supported UAV on the
tested RTX 5060 and the non-RR (NRD/TAA/SR) realtime targets allocate on Vulkan.
Entries below that call this an existing RGB10A2 limitation, skip the Vulkan NRD/TAA/SR
stages or report Vulkan NRD as unvalidated were recorded before that fix and are kept
as historical results. `RRSceneValidation.hpp` and `RRResourceContractTest.hpp` skip
those stages only when the device reports no RGB10A2 UAV support.

Before the NRD pool and denoiser textures were created zeroed
(`RTXPTCreateZeroedTexture2D`), the first denoised Vulkan frame was mostly black. New
allocations are not zero on Vulkan, NRD reads texels that have not been written yet (its
pool even in a `CLEAR_AND_RESTART` frame, and the inputs of pixels without a surface in
the denoised layer), and the final merge's `max(0, ...)` turned the resulting NaNs into
zero. D3D12 allocations happened to be zero, which hid the problem there.

Re-validation on RTX 5060 / Windows, Debug (2026-11-01):

| Check | Result |
| --- | --- |
| `--subsampling_validation true`, `--nrd_method reblur` / `relax` | Vulkan and D3D12: all four runs report failures=0. |
| `--rr_validation true` | Vulkan Native/E: failures=0, RR executions=448, creates=6, history resets=13; the NRD/TAA/SR stages ran. D3D12 Quality/F: the same counts in two runs; one earlier run, which compiled 36 new state-cache entries, reported one failed frame when stage 16 switched the NEE permutation. |
| `RRPrepareInputsTest` | D3D12 and Vulkan: resource contracts, RR -> NRD -> RR (no longer skipped on Vulkan), prepare wrapper and 15 readback cases pass. |
| `capture_realtime_baseline.py`, convergence-test, 320x240, Power+ NEE, RELAX, 3 runs per API | RMSE vs the undenoised mean, first frame: Vulkan 0.200 / 0.206 / 0.203, D3D12 0.206 / 0.204 / 0.203 (Vulkan was 0.46-0.49 before); frames 65-128: Vulkan 0.1258 / 0.1274 / 0.1259, D3D12 0.1258 / 0.1279 / 0.1275. No black pixels in any first frame. |

## RealtimeNative evidence

The shared Native pipeline (`--realtime_native true`, `RTXPTViewMode::RealtimeNative`)
was measured with `capture_realtime_baseline.py --preset native --repeats 3` on
convergence-test, 320x240, Power+ NEE (RTX 5060 / Windows, Debug, 2026-11-01). RMSE is
against the mean of 4096 undenoised frames; "tail" is frames 65-128.

| Check | D3D12 | Vulkan |
| --- | --- | --- |
| Tail mean RMSE | 0.1269 / 0.1269 / 0.1262 | 0.1261 / 0.1263 / 0.1255 |
| Tail adjacent-frame luminance MAE | 0.003842 / 0.003860 / 0.003833 | 0.003829 / 0.003842 / 0.003854 |
| Frame 32 RMSE / tail mean | 1.009 / 1.019 / 1.009 | 1.017 / 1.014 / 1.005 |
| First frame RMSE | 0.2032 / 0.2055 / 0.2015 | 0.2031 / 0.2009 / 0.2008 |

The Sample's own NRD route (`--preset sample`) measured 0.1262 / 0.1262 / 0.1267,
0.003862 / 0.003847 / 0.003836, 1.007 / 1.012 / 1.000 and 0.2018 / 0.2044 / 0.2031 on
D3D12 in the same session. Before unchanged unsupported paths kept their layer history
(see Prepared surface history), Native with the history confidence input measured a
tail RMSE of 0.142-0.144 and an adjacent MAE of 0.0121: the curved mirror, glass and thin
transmission pixels of this scene never accumulated. Without the confidence input it
matched the Sample route (0.1265 / 0.00381).

An embedding host's GPU tests cover the per-pixel history rules: an instance replaced in
place (with a light color change of equal luminance, because prepare demodulates the
albedo) contains no color of the old one on its first frame while a run without the
confidence input does; a host cut restarts every layer; rigid, skinned and camera motion
continue the history without trails; reflected layers keep their history only where the
path has a valid correspondence or nothing along it changed; failures, revocation, mode
changes, resize and a view that misses frames restart only the affected view.

## Embedded realtime evidence

`RTXPTDebugCapture::Capture` exports the latest successful Embedded Raw or Native view to a
new directory. Enable `EnableProfiling` on the scene/view create info to collect
asynchronous GPU timestamps. Ordinary rendering never waits for query results;
an occupied query ring drops a measurement. The explicit capture waits for GPU
readback and must not be used as a throughput benchmark.

The completed `manifest.json` identifies the successful view frame, seed/sample
index, local sizes, resource formats, byte order, array slices and tightly packed
row sizes. Binary outputs include current noisy HDR (Native: denoised HDR and each
layer's R8 history confidence), encoded display, ray distance
(not ViewZ), primary motion, specular hit distance, average layer radiance, all
header planes and the actual packed surface buffer. The latter follows
`PathTracer/DenoisingLayers.hlsli`; inactive records and padding are undefined.
Native manifests also state `denoiser` (`NRD_RELAX`), whether the frame restarted the
history, whether the confidence input is enabled, the NRD instance count and pool bytes.
The raw guides are not a set of validated standalone NRD/RR input textures. Direct rigid/skinned
surface motion and single planar reflection motion have host GPU numerical tests
(see Prepared surface history below); the
manifest's `dynamic_motion_validated` copies `RTXPTRealtimeStats` and does not
mean that a denoiser or reconstructor consumed the inputs.

```text
python tests/validate_realtime_capture.py <capture-directory>
```

The validator checks byte counts, finite texture signals and timing frame identity,
writes SHA-256 hashes to `validation.json`, and converts noisy RGB to a scene-linear
PFM. HDR is not exposure-scaled. PFM rows are bottom-up; raw binary rows are top-down.
A failed capture has no completed manifest; an existing directory is never reused.

`gpu_timing.source_frame` is local to the profiler owner, not a global scene ID.
Embedded view timing uses the successful view index; scene timing uses PrepareCount.
Null timings mean unmeasured/unavailable. ScenePrepare includes resource uploads
and rigid BLAS work. SkinAndBLAS is the combined interleaved skin/skinned-BLAS work,
and TLAS is separate. Nested intervals must not be summed with Total/ScenePrepare.
NRD, TAA, SR and RR are not active in Raw. A frame of any mode that applied Bloom
(`RTXPTViewDisplaySettings::Bloom`) also exports display-size RGBA16F `bloom_radiance`,
its HDR after Bloom and before tone mapping, times it in the `Bloom` stage and omits
Bloom from `unavailable_stages`; the HDR of the mode stays the one Bloom read. A frame
with auto exposure (`RTXPTViewDisplaySettings::AutoExposure`) records `exposure_mode`
`Auto` and exports the 1x1 R32F `auto_exposure_used` it applied and the 2x1 RGBA32F
`auto_exposure_next` its meter wrote (`RTXPTAutoExposureShared.h`); DLSSRR then reports
its RR exposure as null with `exposure_source` `auto_exposure_used`, and
`validate_realtime_capture.py` requires `rr_exposure` to equal the used exposure and the
state's used exposure to be that of the frame. Total GPU
allocation is unavailable; the manifest does not pass readback byte counts off as VRAM
residency.

Schema 2 also supports `RealtimeDLSSSR`: render-size denoised HDR, `sr_depth` (R32F,
forward projected [0,1], far=1), `sr_motion` (RG16F, current-to-previous render pixels,
without jitter), `sr_ignore_history` (R8 UNORM), display-size `upscaled_radiance` and
tone-mapped display. It records each resource's successful frame index, actual extents,
jitter and SR provider/quality/counters. `validate_realtime_capture.py` accepts legacy
schema 1 and validates schema 2 SR extents/formats/depth range, then exports upscaled HDR
to PFM. Run `python -m unittest discover -s tests -p test_validate_realtime_capture.py`
for independent malformed-input/dual-resolution fixtures. Readback is still synchronous;
the embedding host schedules captures and owns wall-clock/host-frame metadata.

`RTXPTGpuProfiler::SetOutputFile` lets embedded hosts enable per-frame CSV output without
readback; the host also enables profiling when creating scenes/views. Each row records
Frame (attempt), SourceFrame (owner's logical frame), Status and cumulative Dropped before
the stage columns. `complete` rows can still contain unmeasured stages (-1). Full rings
and an exhausted `RTXPTTimestampBudget` emit `dropped`, a query that cannot be created or an abandoned
frame emits `failed`, disabled timestamp support emits `unavailable`, and retirement polls once
without a GPU wait and emits unresolved tails as `pending`. Rows can arrive out of order.
The host must join separate scene/view/composite streams, reject failed frames and missing
required stages, discard warmup and retain at least 300 completed samples for a performance
report. The existing 120-frame console mean is not a median/P95 report.

## Prepared surface history

`SceneRuntimeTest.cpp` exercises the production `RTXPTSceneHistory` with stable
slot/generation handles, compact-row removal, reset/untracked transitions,
cancelled updates, opaque versus coverage-changing material changes, geometry
replacement, disabled/restored instances, slot reuse and residency reset. Run
`build_scene_runtime_test.bat` from a VS x64 Native Tools prompt. The existing
`test_scene_frame_retry.py` additionally checks resource allocation/pose retries.

For externally deformed meshes, set `RTXPTGeometryDesc::ExternalVertices` and register topology only.
Supply `RTXPTInstanceVertices` on creation and call `SetInstanceVertices` inside each update. The host
keeps the buffer contents valid through preparation on the ordered queue. Set a new nonzero revision when
the data changes, even when reusing a buffer. Pass the last corresponding revision or zero for a discontinuity.
The BLAS reads the host buffer directly. A changed revision also copies the vertex range to the shader arena.
The retry test injects a BLAS failure after this copy and checks that the published range survives.

An external instance may also provide one `RTXPTVertexDirections` per vertex at the same revision.
The current tangent and bitangent are interpolated for normal mapping. A stationary instance can add
this stream without changing the position revision. The scene copies it once and retains the BLAS.
Materials have independent affine rows for base color, metallic/roughness, normal and emission.
All rows default to identity. The same global sampler applies to every slot.

Each successful scene Prepare publishes an epoch/execution/previous-execution
token. It identifies ordered GPU command recording, not completion or a CPU
snapshot ID. A failed Prepare invalidates its public frame without advancing the
last successful baseline. Preparing the same snapshot twice advances execution;
rendering the same prepared execution twice conservatively invalidates that
view's camera correspondence. A view missing preparations must also restart.

The shader reconstructs the same immutable triangle and barycentrics through the
previous instance transform. It retains the existing path-space motion transform.
Primary motion xyz remains current-to-previous render-local pixels with clip-w
depth change in z. Its w is now one only for a direct rigid or skinned surface with valid
surface and camera correspondence. It does not establish visibility/disocclusion
validity. Reflected paths are covered by the reflection paragraph below.
Hosts must explicitly use
Untracked when they cannot promise continuity. Reset is a discontinuity event;
a subsequent Continuous frame can use the reset frame as its new baseline.

Capture metadata includes scene/view tokens, rigid/skinned valid and invalid instance counts,
light-feedback reset, allocated previous-transform matrix bytes, occupied second
skinned ranges and total skinned arena storage. The previous-surface byte total
includes matrices and second ranges, excluding unused skinned arena capacity. Instance
counts are not pixel correspondence counts or total GPU memory. Realtime views
keep light feedback when individual instances lose correspondence. A camera cut
or a missed scene frame still restarts it. Raw radiance never
uses Reference accumulation. Normal continuous rigid/skinned/camera motion need not reset.

Host GPU regression uses an independent planar projection oracle for translation,
combined camera/object translation, rotation and nonuniform scale, with a fixed
0.25-pixel tolerance for FP16 output. It also checks interrupted views, repeated
snapshots, explicit resets, failed Prepare/retry, and multiple recorded frames
without intervening readback waits. Moving mirrors, semantic camera identity,
teleport detection and reconstruction remain outside these tests.

Skinned instances allocate two ranges in the existing packed vertex arena. On a
changed pose, `RTXPTSkinnedVertexHistory` selects the range that does not contain
the last successful scene's vertices. Skin/BLAS cache success and whole-scene
publication are separate: a failed BLAS or later Prepare stage may dirty only the
working range. Identical-pose retries reuse successful work when possible, and
unchanged poses share current/previous positions without an extra skin dispatch.
Successful absence invalidates history; failed attempts cannot evict a published
range just by advancing the retention counter. Arena growth copies both ranges.

Closest-hit reads `PreviousVertexOffset` through the existing skinned SRV, uses
the same primitive/barycentrics, and applies the previous entity transform once.
It does not skin current vertices again or confuse normal influences with position
influences. The shared sub-instance layout is 112 bytes, including explicit scalar
padding after the new offset. Current shading, visibility and emissive consumers
continue to read `VertexOffset`.

The GPU skin oracle uses two bones, blended position weights and distinct normal
influences with a fixed entity transform, then combines skinning with entity
scale/translation. It covers indexed and non-indexed triangles with nonzero first
vertex, unchanged poses, arena growth during queued frames, interrupted views,
reset/recovery, and 120 consecutive animated frames without per-frame history reset.
Commands use normal Flush/FinishFrame and fence-based resource retirement; explicit
readback waits occur outside the queued sequence. These frame boundaries are
required to retire dynamic descriptors in a headless test, just as in the host.
The CPU history test and existing retry harness also verify that a skin write
followed by BLAS failure, or later scene failure, cannot overwrite published data.

A single reflection off a rigid planar mirror carries the previous mirror plane in
the Build payload and stores the previous virtual position in each layer record;
its w marks path history validity. The plane is used only when the hit triangle has
a previous correspondence and an unchanged material, and the plane, vertex and
shading normals agree. Refraction, multiple delta bounces, deforming or non-planar
mirrors, missed rays and unknown correspondence are invalid while the camera or any
surface along the path moves or changes material. A path along which nothing changed
since the previous frame (every hit sub-instance has `kSubInstanceFlag_UnchangedSurface`
and its previous material, and the previous view equals the current one) reprojects
onto itself with zero motion, so it keeps valid history; missed rays and untracked or
reset instances never do. `SpecularMotion` is a
separate render-size RGBA16F output with the primary motion convention; its w is
one only for a single reflected path with valid history. Primary w aggregates the validity of all
retained paths, and light-feedback reprojection and the guide radiance history read
it. Host GPU regression projects moving objects in a static mirror and static
objects in a moving or rotating mirror through independent previous/current plane
oracles with the same 0.25-pixel tolerance, and checks a diffuse-to-mirror material
switch, reset/untracked recovery and the invalid cases above.

With these tests `RTXPTRealtimeStats::DynamicMotionValidated` is true. It states
that the motion and validity inputs above are correct for the supported paths; it
does not cover denoiser, super-resolution or ray reconstruction consumption.

## Host failure notification

`RTXPTEmbeddedView::InvalidateOutput()` lets an embedding host revoke output after observing a
post-submit failure. It clears output/guide validity, consumed-scene history and Reference samples,
without waiting for the GPU or releasing submitted resources. The next successful render starts a
fresh temporal baseline; later valid executions can establish continuity. This cannot undo an image
already presented, and a device-lost host must follow its own session/device recreation contract.
Host GPU tests inject this notification on a healthy device and check all affected output provenance
and feedback reset. CPU tests also pair a replaced/recovered instance with an unchanged instance to
verify that invalid correspondence does not discard unrelated valid surface history.

## Frozen Reference baseline

`capture_reference_baseline.py` runs the Sample reference path at a fixed scene
camera and animation time. It captures the current dispatch, the GPU progressive
mean and the pre-blit display texture from the same sample. The opt-in readback
stalls are validation-only; normal rendering does not use them.

```text
python tests/capture_reference_baseline.py --exe <absolute RTXPT.exe> --output <new absolute evidence directory>
python tests/capture_reference_baseline.py --exe <absolute RTXPT.exe> --output <another new directory> --scene ../tests/sharc-dynamic.scene.json --time 0 --second-time 0.5
python tests/test_reference_baseline.py
```

Use `--api vk` for Vulkan. Defaults are 320x240, 256 accumulated 1-spp reference
dispatches, Uniform NEE, fixed manual exposure from the scene camera, sample seed
offset zero, single queue and no SHARC. The script first checks that accumulation
at sample 1 equals noisy input, then compares two independently launched runs at
the requested sample count. The default repeat tolerance is exactly zero for this
controlled baseline; `--repeat-tolerance` must be selected before a run, not relaxed
to hide input drift. `--nee-type 2` selects the normal adaptive sampling policy;
fixed ray sample indices alone do not guarantee bitwise-identical adaptive light
sampling tables. Use its measurements as a separate statistical baseline.

The Windows host enforces a minimum outer window size of 320x240. A request such
as 320x180 may therefore produce a different client size; the runner intentionally
rejects a size mismatch. Choose a sufficiently large client size.

Files are `<label>.noisy.pfm` (RGBA16F source, linear RGB),
`<label>.accumulated.pfm` (RGBA32F progressive mean, linear RGB), and
`<label>.display.pfm` (stored RGBA8 UNORM RGB after bloom/tone mapping, before blit).
The latter is not an HDR image or a swap-chain screenshot. PFM files contain RGB
float32, little endian, bottom row first. `<label>.json` identifies the executed
camera, projection, time, frame/sample indices and exposure. `manifest.json`
records commands, executable/runtime and asset hashes, modified source hashes,
numerical differences and success/failure. The strict JSON scene fixtures used
here must have their existing glTF/environment assets installed. Evidence is
local output, not a new set of committed generated assets.

The underlying Sample options are `--reference_capture_prefix`,
`--reference_capture_samples`, `--reference_time`, and `--reference_seed_offset`.
They require `--realtime false` and the Sample path, freeze animation once after
scene load, disable camera/UI updates and auto exposure, and never average the
already accumulated texture again. They do not yet expose Embedded HDR or prove
dynamic motion/denoising correctness. The runner also requests existing GPU CSV
profiling; uninstrumented stages remain unavailable, not zero-cost measurements.

## Async prefix validation (issue #27, in progress)

Build `tests/build_async_prefix_test.bat` in a VS 2022 x64 Native Tools prompt.
Run `%TEMP%/AsyncPrefixTest/AsyncPrefixTest.exe D3D12|Vk <engine-DLL>`.
The production scheduler transports 128 independently predicted values per
path through the RR late wait, the SR wait before BUILD and SR with a
deferred graphics consumer. The SR consumer reads a graphics snapshot after
signaling release. The test checks readback, twelve drain/re-entry cycles
and validation errors. Vulkan uses two queues from the same family.
Before that it keeps the new context 1 idle and releases a buffer used by both
queues; on D3D12 the native resource must be destroyed after the per-frame
`AsyncPrefix::FinishFrame` without any context `WaitForIdle` or `IdleGPU`
(#284). On Vulkan the same sequence must log no error: a new context holds the
query resets recorded at its creation, so `FinishFrame` flushes them first.

Run the sample with `--asyncPrefix true --async_validation true --aa rr
--realtime true --exit_after_frames 352 --validation 2`. The lifecycle sequence
covers serial/async toggles, motion, 641x361 resize, forced scene reload,
Reference/realtime switching, animation fallback, quarter-rate compaction and a
camera cut. A real animated scene is also required; toggling the animation flag
in the static convergence scene does not validate skinning.

Use `--aa sr --nrd true --async_nrd true --nrd_method reblur` or substitute `--nrd_method relax` in
place of `--aa rr` to run the same sequence with SR. Check the final failure
count, engine errors, async frames and NRD releases. Repeat with
`--async_queue false` for the single-queue fallback (both counts must be zero).

For steady-state SR, use `--realtime true --aa sr --async_queue true --vsync false`.
Keep the scene, render settings and NRD method fixed across these runs.

| Flags | Graphics release |
| --- | --- |
| `--asyncPrefix false` | Serial control |
| `--asyncPrefix true --nrd false` | After current-frame merge, without NRD |
| `--asyncPrefix true --nrd true --async_nrd false` | After NRD merge 0 |
| `--asyncPrefix true --nrd true --async_nrd true` | After NRD prepare 0 and confidence resolve |

For both `--hybrid_layers` settings compare HDR captures before and after
SR (`--hdr_capture_processed false|true`) against the corresponding serial
control. The SR lifecycle validation fixes the scene clock and frame delta
at 60 Hz so that the history weights match across runs. Compare frame 20
(static) or 82 (moving) with `--async_validation true`, using `--async_queue false`
for the serial capture because the validation sequence toggles AsyncPrefix.
Measure separately without capture or validation. With
`--gpu_profile true --gpu_profile_csv <path>`, sort complete rows by frame,
discard warm-up and use successive `Total_end_s` differences for throughput.
Check `PrefixEarly_queue` is 1 and `NRDDispatch0_queue` and `SR_queue` are 0.
Intersect the next frame's `PrefixEarly` time interval with the current
frame's `NRDDispatch0`, `NRDMerge0` and `SR`. The next prefix must start
after `SRInputs` and `NRDPrepare0`. Allow for timestamp calibration error.

**SR scheduling measurements (2026-12-30)**

Release, RTX 5060 (621.47), convergence-test, 1920x1080 display, 1114x626
render, hybrid layers, 1 spp, three layers, `--subsampling 0 --nee_type 0
--sharc false --show_ui false --validation 0 --exit_after_frames 401`.
Medians in ms over 321 consecutive intervals after warm-up. All timing
runs used two contexts, including the serial control.

| Backend and NRD | Serial | After merge | After prepare | Next PT overlap with dispatch 0 after prepare |
| --- | ---: | ---: | ---: | ---: |
| D3D12 REBLUR | 9.634 | 9.598 | 10.389 | 1.750 |
| D3D12 REBLUR repeat | 9.789 | 9.595 | 10.415 | 1.746 |
| D3D12 RELAX | 10.152 | 10.120 | 10.279 | 2.558 |
| Vulkan REBLUR | 16.832 | 16.921 | 17.044 | 0.000 |

On the first D3D12 REBLUR run, moving release to prepare increased
the median LightsBaker span from 0.364 to 2.088 ms and SR from 1.376
to 2.054 ms. The longer concurrent passes outweighed the additional overlap.
One frame in the repeat had inverted calibrated timestamps even for
consecutive graphics passes. Treat individual cross-queue gaps with care.
Vulkan used two queues in one graphics family and showed no overlap here.
Early NRD release remains experimental and off by default.

Both backends completed the 352-frame SR REBLUR lifecycle at validation
level 2 with zero reported failures and engine errors, and 252 early
releases including the trailing frames. D3D12 also exercised RELAX, SR
without NRD, release after merge, RR, single-queue and animated BrainStem
fallback at level 1. The fixed-step serial and early-release pre-SR HDR
captures matched exactly for D3D12 hybrid REBLUR (static and moving),
D3D12 legacy RELAX (odd size) and Vulkan hybrid RELAX. For D3D12 REBLUR,
post-SR RGB RMSE reached 0.000405 with camera motion. Two serial captures
also differed (RMSE 0.000399). Repeat the serial control for DLSS image tests.

**Experimental NRD start times (2026-12-30)**

For standalone SR + NRD with `--asyncPrefix true --async_nrd true`, compare
`--async_nrd_start immediate` (default P4) with `build`, `lights` and `fill`.
The latter three defer layer 0 dispatch, merge, SR and presentation by one
frame. Entry repeats the previous image. Draining drops the pending result,
including at shutdown. Allow an extra frame after the requested HDR capture.
For these three runs add `--async_nrd_only true` to keep SR and presentation
behind the prefix completion wait. Check the deferred evaluation count.

Use the settings above and `--gpu_profile true --gpu_profile_csv <path>`.
For PT frame N, intersect BUILD, LightsBaker and FILL with NRDDispatch0 and
SR in **row N** for the delayed schedules, **row N-1** for immediate and
the controls. The delayed tail in row N belongs to source N-1. Use the
individual layer timings since the aggregate NRD stage spans two invocations.
Use consecutive rows only, with N from 81 to 401. Compute each intersection
as the positive part of the earlier end minus the later start before taking
the median. Frame intervals use the same Total_end_s differences as above.

D3D12 REBLUR, same setup as above, medians in ms. NRD0 denotes NRDDispatch0.

| Schedule | Interval | LightsBaker | FILL | LightsBaker ∩ NRD0 | LightsBaker ∩ SR | FILL ∩ NRD0 | FILL ∩ SR |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Serial | 9.700 | 0.363 | 5.022 | 0 | 0 | 0 | 0 |
| Release after merge (P2) | 9.614 | 0.362 | 5.040 | 0 | 0 | 0 | 0 |
| Immediate (P4) | 10.358 | 2.082 | 5.007 | 0 | 1.923 | 0 | 0 |
| BUILD | 9.942 | 0.887 | 5.866 | 0.119 | 0.648 | 0 | 0.831 |
| LightsBaker | 9.937 | 0.741 | 7.080 | 0.689 | 0 | 1.020 | 1.872 |
| FILL | 10.201 | 0.362 | 7.741 | 0 | 0 | 1.895 | 1.875 |
| BUILD, NRD only | 9.755 | 0.480 | 5.049 | 0.116 | 0 | 0 | 0 |
| LightsBaker, NRD only | 9.790 | 0.746 | 5.870 | 0.695 | 0 | 0.987 | 0 |
| FILL, NRD only | 10.044 | 0.362 | 6.514 | 0 | 0 | 1.900 | 0 |

At FILL start all 321 intervals showed NRD0 overlap with FILL and none with
LightsBaker (10 µs threshold). FILL itself got longer, even when SR waited.
The earlier REBLUR sweep measured 9.577 / 10.415 / 10.200 ms for P2 / P4 /
FILL. D3D12 RELAX measured 10.086 / 10.299 / 10.712 ms respectively. With
RELAX, immediate P4 overlapped LightsBaker with NRD0 for 0.517 ms.
With adaptive NEE (`--nee_type 2`), D3D12 REBLUR took 10.349 / 11.152 /
10.925 ms for P2 / P4 / FILL. The P4 LightsBaker overlap with SR was
1.960 ms and the FILL start increased FILL from 5.776 to 8.424 ms.
Vulkan REBLUR executed 399 deferred evaluations in the FILL run, but NRD0
started after Guides on all 321 measured frames. Timestamps alone cannot
identify which hardware resource caused the slowdown. Keep the delayed
schedules opt-in.

Both backends completed the 352-frame FILL lifecycle at validation levels
1 and 2 with zero reported failures or engine errors, 252 early releases
and 245 deferred evaluations. Pre-SR HDR matched serial for the four cases
above and for transparent-machines-proc-sky on D3D12 at all three delayed
start times and FILL with NRD only. Against a fixed serial frame 20 on
D3D12 REBLUR, repeated post-SR RGB RMSE reached 0.000573 for serial and
0.000732 for FILL. Some runs in each group matched the control exactly.

Current evidence (2026-10-26; **not final acceptance**):

- After restarting the host, the latest Debug build passed. GPU-assisted
  validation restricted to the emissive shader completed all ten lifecycle
  stages with zero failures both with and without GPUAV safe mode (252 async
  frames each), while ordinary Vulkan execution reproduced the reload failure.
  GPU-AV keeps out-of-bounds descriptor loads in bounds, which hid the root
  cause described below.
- WinDbg captured arguments at the actual DXC compile entry: emissive build and
  raygen/miss/closest-hit/any-hit use `-O3` for Vulkan SPIR-V and D3D12 DXIL,
  including Debug builds (`-Zi -Qembed_debug -O3` for DXIL). EnvCube VS/PS had
  omitted the explicit optimization level and therefore used the Debug default
  `-Od`; they now explicitly request O3. Vulkan runtime capture confirms this
  correction. Logs: `async-dxc-runtime.txt`, `async-dxc-dxil-runtime.txt`.
- Release build and `git diff --check` passed after removing diagnostic code and
  formatting changed C++ ranges with clang-format 10, before the EnvCube O3 fix.
  Repeat final Release verification after that fix. The earlier Debug executable
  lock caused by a test process stuck in the Vulkan driver cleared after reboot.
- The scheduler protocol test passed D3D12 and Vulkan (128 values, no validation
  errors). It must be repeated after the final lifecycle edits.
- An earlier Debug D3D12 revision completed the ten lifecycle stages with zero
  reported failed frames. The latest source still needs that regression repeated.
- Vulkan steady serial RR passed 128 frames after remapping dynamic transforms
  on the consuming context each frame.
- Vulkan scene reload (stage 4) device loss is fixed. Root cause: with a Vulkan
  1.4 instance (Diligent's default) and no `robustBufferAccess`, the NVIDIA
  driver (RTX 5060, 621.01) executes the dependent
  `t_SubInstanceData -> t_PTMaterialData` loads in `EmissiveTriangleBuild.hlsl`
  for lanes rejected by the `SubInstanceCount` guard. After reload, memory past
  the sub-instance buffer holds other sub-allocations, and the garbage MaterialID
  faults the device. This is not caused by overlap (the single-queue control
  failed the same way) and not by Diligent resource creation (reproduced in a
  pure native Vulkan program; API 1.2/1.3 or `robustBufferAccess` hide it).
  The shader now clamps the index after the guard; the same idiom was applied to
  `SkinnedVertexBuild.csh` and `LightProxyBuild.hlsl`.
- Release Vulkan lifecycle after the fix (`--validation 2`, 352 frames):
  async `failures=0, engine errors=0, async frames=220`, no ERROR lines; the
  single-queue control (`--async_queue false`) also passed. Negative control with
  the clamp removed: `failures=192, engine errors=2583`, first failure at frame
  128 (stage 4). Logs: `async-vk-lifecycle-counted.log`,
  `async-vk-lifecycle-counted-noclamp.log`, `async-vk-lifecycle-fix-single.log`.
- Final HDR comparison, actual animated geometry, GPU overlap timeline,
  end-to-end throughput and extra GPU memory remain **unverified**. Earlier image
  captures are diagnostic only. No performance improvement is claimed.

Local artifacts are in `build/rtxpt-v190/`: `async-unit-*.log`,
`async-transitions-debug.log`, `async-vk-remap-control.log`,
`async-vk-reload-invalidate.log`, `async-vk-reload-single.log`,
`async-vk-reload-mutable.log` and `async-vk-reload-data.log`.
The sample returns zero even after device loss. `--async_validation true` therefore
also counts engine-side ERROR messages (Vulkan validation, failed submissions):
any frame that logs one is a failure, and the summary reports `engine errors=`.
`build/rtxpt-v190/run-async-case.ps1` additionally fails on any `ERROR:` log line
and, with `-Sequence`, unless the summary reports `failures=0`. Launch from a
directory without `vk_layer_settings.txt` (the one in `build/rtxpt-v190/` enables
GPU-AV) because the Vulkan instance reads it from the initial working directory.
Keep shader optimization at O3 (the previously identified DXC O0 issue applies).

CSV profiling adds `<stage>_queue`, `<stage>_begin_s`, `<stage>_end_s`.
Compare frame N's `PrefixEarly` interval with frame N-1's RR/postprocess interval
to establish overlap; compare successive graphics completion times for throughput.
The graphics-only `Total_ms` is not an end-to-end async measurement. Disable HDR
readbacks for timing. `--async_queue false` provides a one-queue control.

## Sub-sampling validation (issue #26)

Run `tests/build_subsampling_test.bat` from a VS 2022 x64 Native Tools prompt.
Then run `%TEMP%/SubSamplingTest/SubSamplingTest.exe D3D12|Vk <engine-DLL>
<absolute-shader-root>`. The production mapping and compaction shaders are
tested on the GPU, with independent bounds, duplicate-pixel, exact block-rate,
full-rate identity and Sobol cycle/energy assertions. A scalar coin-flip oracle
checks every compacted pixel and guards detect list overruns. The 100 cases span
1x1, 3x2, 13x9 and 32x32, all four rates/patterns and block sizes 4/8/16. CPU
checks cover invalid settings and Reference/multi-spp fallback.

`--subsampling_validation true --exit_after_frames 672` exercises ten stages
each for NRD and native RR: continuous camera motion, a revealing camera cut,
history reset, rate/pattern changes, 641x361 / 639x359 resize and return to 1 spp.
The full sequence also runs on Vulkan since hzqst/DiligentCore#8; the results below
were recorded on D3D12 before that fix.

`--hdr_capture_processed true` selects reconstructed linear HDR before bloom
and tone mapping; default captures OutputColor (NRD merge output or RR input).
`--hdr_capture_sequence true` writes individual frames as `<path>.<frame>.pfm`
instead of averaging, for motion/reset inspection. These synchronous readbacks
must not be included in GPU performance runs. The profiler has a separate
`SubSampling_ms` column; FILL excludes compaction and measures the entire SPP loop.

Results on RTX 5060 / Windows (2026-10-26), under ignored
`build/rtxpt-v190/subsampling-*`:

| Check | Result / evidence |
| --- | --- |
| Debug / Release | Both builds exit 0 (`subsampling-build-{debug,release}-final.log`). |
| Shader variants | 72 Reference/BUILD/FILL, FP16/FP32, inline/TraceRay visibility DXIL/SPIR-V variants compile with O3 (`subsampling-shaders.log`). |
| GPU mapping / compaction | D3D12 and Vulkan Debug engines each pass all 100 cases without graphics errors (`subsampling-gpu-{d3d12,vk}.log`). |
| Debug scene | 641x361, quarter-rate stochastic compaction, 32-frame finite HDR; exit 0 and no graphics errors (`subsampling-debug-final.log`, `.pfm`). |
| Other patterns | Block jitter, compaction and stratification each render 3/4 rate at 641x361, with finite HDR and no graphics errors (`subsampling-pattern-{0,1,2}.log`, `.pfm`). Sobol is used in the paired comparisons below. |
| NRD/RR transitions | Four 20-stage runs all report failures=0 (`subsampling-motion-{nrd,rr}-{0,3}.log`). These include continuous motion, disocclusion/cut, history reset, all fractional rates, pattern changes, odd resize and full-rate restoration. |
| Existing integration | The 19-stage RR sequence reports failures=0, 448 RR executions, 6 creates and 13 history resets (`subsampling-transitions.log`). It additionally exercises Reference and TAA/SR switching. |
| Vulkan RR | Quarter-rate compacted sampling at 641x361 exits 0; 128 actual RR executions, no graphics errors (`subsampling-vulkan.log`). Vulkan standalone NRD remains unvalidated due to the existing RGB10A2 allocation limitation; it is not counted as passing (recorded before hzqst/DiligentCore#8; see [Vulkan RGB10A2 UAV status](#vulkan-rgb10a2-uav-status)). |
| Other paths | SHaRC + HitObject/SER and the multi-spp fallback with FP32/TraceRay shadows each exit 0 without graphics errors (`subsampling-sharc.log`, `subsampling-spp-fallback.log`). |
| Formatting | clang-format 10 reports no replacements in changed C++ files; whitespace checks pass. |

The first Debug scene exposed a repeated-initialization bug in the new adapter:
creating its constant buffer twice overwrote a live smart-pointer reference.
It now reuses that buffer. The failing diagnostic is retained in
`subsampling-release-quarter.log`; the final Debug and scene runs above are the
post-fix evidence. Exiting successfully alone is not sufficient: logs were also
checked for graphics errors.

Fixed scene: `convergence-test.scene.json`, 640x360, TraceRay scatter, no NRD/AA,
Sobol 8x8, 1 base spp. HDR averages frames 256..319. Separate timing runs use
2048 frames, exclude frames <=240, and contain 1805 or 1806 valid timing samples.

| Rate | FILL pixel paths/frame | Mean linear luminance | Total GPU ms | FILL GPU ms |
| --- | ---: | ---: | ---: | ---: |
| 1 | 230,400 | 0.447093 | 3.573 | 3.061 |
| 3/4 | 172,800 | 0.447307 | 3.435 | 2.910 |
| 1/2 | 115,200 | 0.447306 | 2.312 | 1.804 |
| 1/4 | 57,600 | 0.447553 | 1.492 | 0.981 |

These full-block path counts follow the GPU-tested mapping and exact launch
dimensions; they are not total BVH ray/bounce counts. BUILD remains full screen
(about 0.142 ms). Quarter rate reduces total GPU time by about 58% in this scene,
while raw mean luminance differs by +0.103%. Raw RGB RMSE against the stochastic
1-spp average is 0.0954 / 0.1168 / 0.1683 for 3/4, 1/2 and 1/4. These comparisons
are not a converged ground-truth bias bound. Timing/quality data are recorded in
`subsampling-metrics.json` and the paired PFM/CSV files.

Reconstruction has measurable quality costs. At quarter rate, REBLUR's averaged
linear luminance changes from 0.423062 to 0.415482 (-1.79%), with RGB RMSE 0.04544;
native RR preset E changes from 0.446014 to 0.431499 (-3.25%), with RGB RMSE 0.08147.
The sparse estimator's energy preservation does not imply an unbiased denoiser.

Temporal validation captures 64 individual processed-HDR frames for each NRD/RR
and 1/quarter-rate pair (256 finite images total), covering motion and the cut.
In the stationary recovery tail, adjacent-frame luminance MAE is 0.001220 vs
0.001873 for NRD and 0.001820 vs 0.001766 for RR. These are descriptive temporal
variation measurements, not a proof of zero flicker or ghosting. Contact sheets
and paired GIFs (`subsampling-motion-{nrd,rr}-contact.png`, `.gif`) show increased
NRD residual noise/patterning and softer RR details at quarter rate. Both recover
after the explicit cut; no stale whole-frame image or uninitialized region was
observed in these runs. Long trajectories, other scenes and Vulkan NRD remain
unvalidated. Full sampling is the default and remains the quality fallback.

## SHaRC validation (issue #23)

All path-tracing and SHaRC shaders explicitly request DXC O3, including Debug.
Do not use O0/Od for path tracing: that DXC path has a previously diagnosed
correctness bug. Engine DEFAULT maps to Od in Debug, so it is not suitable here.

Build `RTXPT` Debug/Release, then run `tests/build_sharc_test.bat` from a VS 2022
x64 Native Tools prompt. Run `%TEMP%/RTXPTSharcTest/SharcCacheTest.exe` with the
D3D12 engine DLL and the deployed `shaders` directory as arguments.
The test uses the production SHaRC bindings, clear and resolve shaders. Its
independent expectation is `(2,3,4) + (.5,.25,.125)*(4,8,16) = (4,5,6)`.
It also checks production RT training/query resource reflection, empty-cache
misses, stale eviction, explicit invalidation and the last entry of a second
dispatch row. `sharc-cache-test-final.log` and `sharc-cache-test-debug.log`
record passes with no graphics validation errors.

Scene-linear captures: `--hdr_capture_path <absolute.pfm>` averages 64 raw
RGBA16F output frames starting at frame 256, before display tone mapping.
`--hdr_capture_start` and `--hdr_capture_count` override that window. The PFM
contains bottom-up, little-endian RGB float32. Capture intentionally waits for
GPU readback; do not use these runs as timing evidence. For timings use separate
`--gpu_profile true --gpu_profile_csv <absolute.csv>` runs; SHaRC update and
resolve have separate asynchronous timestamp columns.

Fixed comparison: `--scene convergence-test.scene.json --width 640 --height 360
--realtime true --aa off --nrd false`, once with `--sharc false`, once with
`--sharc true`. Keep camera, resolution, sample window and all other settings
fixed. Compare linear HDR energy and spatial error, not UI-containing PNGs.
`--rr_validation true --sharc true` exercises the existing camera, resize,
mode/history/reload sequence. Dynamic skinning uses
`--scene ../tests/sharc-dynamic.scene.json --scene_animations true --sharc true`.

Vulkan SHaRC runtime is explicitly unsupported: the engine does not enable
64-bit shader integers/atomics. `--sharc true` must log that limitation and render
without cache. Before hzqst/DiligentCore#8 this check used the RR route to avoid the
RGB10A2 non-RR limitation. Offline SHaRC resolve SPIR-V compilation
passes, but is not evidence that Vulkan can execute it.

Workstation results (RTX 5060, 2026-10-26):

| Check | Result / local evidence |
| --- | --- |
| Debug / Release builds | Exit 0, `sharc-build-{debug,release}-final.log`. Both include the Vulkan backend; Vulkan SHaRC execution remains unsupported as described above. |
| Shader compilation | 24 train/query, FP16/FP32, raygen/hit/miss DXIL/SPIR-V variants pass (`sharc-shader-matrix.log`); Clear/Resolve pass both targets (`sharc-resolve-matrix.log`). All use O3. |
| GPU contracts | Both Debug and Release pass the independent radiance and lifetime expectations above. Production training must expose actual cache writes; compiling an unused SHaRC include alone is insufficient. |
| Capacity and switches | Capacity log2 16/downscale 2 and log2 24/downscale 5 exit 0 without graphics errors; disabled update/resolve also exits 0 (`sharc-capacity-{min,max}.log`, `sharc-frozen.log`). |
| Scene transitions | 19-stage D3D12 sequence reports failures=0, RR executions=448, creates=6, history resets=13 (`sharc-transitions.log`). Covers camera, resize, Reference/realtime, NRD/TAA/SR/RR, reload and lighting changes. |
| Animated geometry | BrainStem skinning/BLAS path executes and produces finite HDR (`sharc-dynamic.log`, `.pfm`). Cache invalidation is conservative every animated frame. |
| Specializations / debug | HitObject/SER, main FP32 with TraceRay shadows, and cache-radiance debug runs exit 0 without graphics errors (`sharc-hitobject.log`, `sharc-fp32.log`, `sharc-cache-debug.log`). |
| Vulkan fallback | Requested SHaRC reports unsupported and the uncached Vulkan RR route exits 0 (`sharc-vulkan.log`). This is not a SHaRC GPU pass. |
| Linear HDR | Matched TraceRay runs average frames 256..319 at 640x360. All values finite; mean luminance off/on = 0.447110 / 0.447287 (+0.0395%); RGB MAE 0.044012, RMSE 0.079965 (`sharc-hdr-metrics.json`, paired PFM/PNG). These stochastic-image differences are not a ground-truth bias bound. |
| Frame averaging | Against the uncached 64-frame estimate, RGB RMSE for 1 vs 8 frames falls from 0.6710 to 0.2389 without cache and from 0.6610 to 0.2467 with cache. All four runs exit 0 and produce finite HDR (`sharc-convergence-metrics.json`). This checks noise reduction from averaging, not asymptotic convergence against ground truth. |
| GPU time | Separate 2048-frame runs, excluding frames <=240: 1805 valid samples each. Off/on total = 4.134 / 4.330 ms (+4.75%); update 0.126 ms, resolve 0.030 ms. This scene is slower with SHaRC; no speedup is claimed (`sharc-profile-metrics.json`, paired CSV). |
| Formatting | clang-format 10 reports no replacements for the changed integration C++ files; `git diff --check` passes. |

The room, mirror/transmission paths and populated cache debug output were also
visually inspected. These tests do not establish absence of light leaks or
temporal artifacts across arbitrary scenes; long camera trajectories and a
converged ground-truth image-quality study remain unvalidated. Evidence is under
the ignored superproject `build/rtxpt-v190/sharc-*` files, not checked-in fixtures.

## v1.9.0 synchronization validation (2026-10-26)

Source target `RTXPT-fork/9503910`, local starting point `DiligentSamples/50774cdc`.
Current mapping and intentional feature gaps are in [RTXPT_FORK_MAPPING.md](../RTXPT_FORK_MAPPING.md).
Evidence from this workstation is under the superproject's ignored
`build/rtxpt-v190/` directory; these paths are local artifacts, not checked-in fixtures.

| Check | Result / evidence |
| --- | --- |
| RTXPT Debug and Release | Both builds exit 0; `build-final-debug.log`, `build-final-release.log`. |
| Formatting | Repository clang-format 10.0.0 reports no replacements for changed C++ files; `git diff --check` passes. |
| BSDF/layer/lighting contracts | D3D12 and Vulkan exit 0: `local-final-*.log`. New independent expectations cover A8 roughness, the delta threshold, sRGB8, signed world motion, position-error offset and index 2,097,151. The pre-port shader failed the new A8 expectation (`lighting-red.log`). |
| Cluster proposals | Both backends pass active/inactive LOD local+global leaf PDF tests, including a local table that contains both cluster and leaf entries. |
| Cluster production / feedback | Both backends pass far/near LOD, stale flag clearing, trimmed dark ends, all-black and small-cluster cases through production `ProcessClustersCS`; proxy counts and histograms are read back. Existing feedback/history tests also pass. |
| 2M capacity | `feedback-final-*.log`: both backends allocate 2,097,152 light descriptors and produce/read back the uniform proxy table; every light count agrees with its histogram, including the last index. |
| Environment hierarchy | Both backends pass the independent CPU oracle with 2,812 nodes and its GPU sampling/normalization checks. |
| RR / vertex ABI | `rr-final-D3D12.log`, `rr-final-Vk.log`: resource lifetime/resize/alias checks, 32-byte vertex skinning, and 15 numerical input cases pass. The production guide-baker entry reads back seven outputs, including distinct specular motion and invalid-roughness fallback. |
| Visibility | `visibility-{D3D12,Vk}-{uint32,uint16}.log`: all four runs exit 0, 48 expected rays per configuration. |
| Real-scene sequence | `integration-d3d12.log`, `integration-vk.log`: both report 19 stages, failures=0, RR executions=448, creates=6, history resets=13. Stages exercise camera motion, resize, Reference, mode/history changes and NEE/visibility specializations. |
| Vulkan skipped stages | NRD/TAA/SR are still skipped by the harness due to the existing RGB10A2 UAV limitation. A zero sequence-failure count does not make these stages passing (recorded before hzqst/DiligentCore#8; see [Vulkan RGB10A2 UAV status](#vulkan-rgb10a2-uav-status)). |
| Vulkan Reference startup | Retested with `--realtime false --aa off --vk_rr false`; `reference-vk.log` contains no graphics error and `reference-vk001.png` shows accumulated scene output. The previously recorded device loss did not reproduce in this run; this does not establish a root-cause fix. |
| FP32 and TraceRay visibility | D3D12 Debug without denoising produces scene captures (`fp32-d3d12*`). Vulkan Release with RR Native/E produces scene captures (`fp32-rr-vk*`). Both use `--fp16 false --inline_shadows false`; Vulkan also uses TraceRay scatter. |
| Vulkan realtime without denoising | `fp32-release-vk.log` reports unsupported RGB10A2 UAV and incomplete targets; capture shows the failure background. The non-RR allocation branch requires NRD resources even with `--nrd false`; this condition also exists in baseline `50774cdc`. This configuration is a known failure, not a passing FP32 render test (recorded before hzqst/DiligentCore#8; see [Vulkan RGB10A2 UAV status](#vulkan-rgb10a2-uav-status)). |
| Vulkan Debug FP32 | The standalone launch did not reach a captured frame within 90 seconds; initialization was stopped by the test driver. Release subsequently compiled/rendered FP32 with RR. Debug runtime for this combination remains unverified. |

RR tests now use `DenoisingGuidesBaker.hlsl::PrepareDLSSRRGuides`, rather than
the legacy mode-9 entry. The new smooth-reflector case has world displacement
1 on X, producing specular motion -0.5 pixels while ordinary motion is -0.75.
The NaN-roughness case first exposed an incorrect specular branch after albedo
sanitization; the branch now checks the original layer data before use.

Performance comparison: RTX 5060, Release/D3D12, convergence-test, 640x360,
RR Quality/F, same default camera, 1 spp, same validation/profiling settings.
The CSV means exclude frames 1-240; no scene-validation mode switches occur in
these two runs. This small-scene test is not a 2M-light scalability benchmark.

| GPU milliseconds | Before (16,800 frames) | After (15,720 frames) |
| --- | ---: | ---: |
| Total | 1.9153 | 1.9554 |
| BUILD | 0.0817 | 0.0878 |
| LightsBaker | 0.1275 | 0.1098 |
| FILL | 0.9823 | 1.0339 |
| Guides | 0.0421 | 0.0406 |
| RR prepare | 0.0188 | 0.0213 |
| RR | 0.6083 | 0.6125 |
| Post-process | 0.0272 | 0.0248 |

Inputs: `baseline-d3d12.csv` and `final-d3d12.csv`. Total increased about 2.1%;
there is no measured speedup claim. Baseline/final first-frame PNGs have mean
absolute RGB differences 4.55/4.77/5.15 on an 8-bit scale, including the UI.
Later D3D12 and Vulkan captures show the room, transmission and reflections;
this is a visual smoke check, not an HDR energy or temporal-artifact metric.
The initial baseline Vulkan capture was nearly black and is unsuitable for an
image-equivalence comparison.

Remaining acceptance limits: no matched before/after scene-linear HDR capture,
no automated temporal ghosting/leak/firefly metric, no full 2M-light scene
render/performance run, and no dedicated animated emissive scene capture.
Skinning ABI and cluster rebuild paths have GPU coverage, but that does not
replace the animated-scene test. These items remain unverified, not passed.
No source/dependency changes were made outside the RTXPT sample.

For native scatter HitObject / reordering, the pinned SM 6.9 runtime, numerical
ray tests and three-mode timings, see [HitObject performance](HITOBJECT_PERFORMANCE.md).

For same-boundary upstream GPU timings and the measured NEE/FILL investigation,
see [GPU performance comparison](GPU_PERFORMANCE_COMPARISON.md).

`RRPrepareInputsTest.cpp` exercises the production resource owner, frame adapter,
C++ prepare wrapper and guide-baker RR shader on D3D12 or Vulkan. It reads all seven outputs.
It requires an NGX-capable device for real Native/Quality source-size queries,
but does not evaluate RR or require a swapchain or external scene assets.

Build RTXPT and the NGX-enabled `DiligentCoreAPITest` target first. The latter's
Debug directory contains the engine, RR/NGX, DXC and `nvngx_dlssd` runtime DLLs.
From an x64 VS 2022 Developer Command Prompt, at the superproject root:

```bat
cl /nologo /std:c++17 /EHsc /MDd /D_DEBUG /DDEVELOPMENT /DPLATFORM_WIN32=1 /DNOMINMAX /DRTXPT_HAS_NRD=0 /DRTXPT_SHARC_SHADER_DIR=\"unused\" ^
 /IDiligentCore\Platforms\Basic\interface /IDiligentCore\Primitives\interface /IDiligentCore\Common\interface ^
 /IDiligentCore\Graphics\GraphicsEngine\interface /IDiligentCore\Graphics\RayReconstruction\interface /IDiligentCore\Graphics\GraphicsTools\interface /IDiligentCore\Graphics\GraphicsAccessories\interface ^
 /IDiligentCore\Platforms\interface /IDiligentTools\AssetLoader\interface /IDiligentTools\TextureLoader\interface /IDiligentTools\ThirdParty\json\single_include /IDiligentTools\ThirdParty\json\single_include\nlohmann ^
 DiligentSamples\Samples\RTXPT\tests\RRPrepareInputsTest.cpp DiligentSamples\Samples\RTXPT\src\RTXPTRenderTargets.cpp DiligentSamples\Samples\RTXPT\src\RTXPTPostProcessPass.cpp ^
 DiligentSamples\Samples\RTXPT\src\RTXPTRayTracingPass.cpp ^
 /Fo"%TEMP%\\" /Fe"%TEMP%\RRPrepareInputsTest.exe" /link user32.lib ^
 build\x64\Debug\DiligentCore\Graphics\GraphicsAccessories\Debug\Diligent-GraphicsAccessories.lib ^
 build\x64\Debug\DiligentCore\Common\Debug\Diligent-Common.lib ^
 build\x64\Debug\DiligentCore\Platforms\Basic\Debug\Diligent-BasicPlatform.lib ^
 build\x64\Debug\DiligentCore\Platforms\Win32\Debug\Diligent-Win32Platform.lib
if errorlevel 1 exit /b 1

set RTXPT_TEST_ROOT=%CD%
pushd build\x64\Debug\DiligentCore\Tests\DiligentCoreAPITest\Debug
"%TEMP%\RRPrepareInputsTest.exe" "%CD%\GraphicsEngineD3D12_64d.dll" "%RTXPT_TEST_ROOT%\DiligentSamples\Samples\RTXPT\shaders" "%CD%\RayReconstruction_64d.dll"
"%TEMP%\RRPrepareInputsTest.exe" "%CD%\GraphicsEngineVk_64d.dll" "%RTXPT_TEST_ROOT%\DiligentSamples\Samples\RTXPT\shaders" "%CD%\RayReconstruction_64d.dll"
popd
```

Check each run's exit code. The harness enables graphics validation, explicitly
enables RR extensions before Vulkan device creation, and fails on graphics error
callbacks. It compiles the direct RR shader before changing directories for the
production wrapper, so the backend loads DXC from the runtime directory first.
No persistent shader cache is used; the optional cache parameter uses direct
device PSO/shader creation in this test.

The first ten shader cases cover:

- no valid planes / black background and minimum albedo;
- emissive sky with the user brightness clamp disabled;
- a surface with known diffuse/specular albedo and roughness;
- enabled max-channel brightness clamp;
- NaN, infinity, negative radiance and NaN roughness;
- mixed roughness and summed noisy radiance across two planes;
- opposite normals with equal guide weights;
- missing primary plane and out-of-range dominant index;
- zero active planes;
- a valid branch with the sky scene-length marker.

Four additional analytic planar-scene cases exercise the same camera ray and
motion helpers used by BUILD. They verify world-space plane Z=3 after ray-distance
conversion, object motion, camera motion, rejection of previous points behind the
camera, temporal jitter, micro-jitter, aperture sampling and near-plane offset.
Expected motion is checked in render pixels with positive X right/positive Y down.

Five perspective cases (issue #288) replace the former smooth-reflector case,
whose layer did not match its exported depth. They use a real 1280x720 render
view: a 1 rad horizontal FOV (`float4x4::Projection` takes the vertical FOV),
clip matrices that are the product of the view and projection, and a jitter
that puts the one test pixel's sample on the optical axis. The camera moved
from x = -0.05. Each layer is written as BUILD stores it: last physical ray,
length accumulated from the near plane, virtual motion. Depth equals the
dominant layer's distance, and the surface motion is consistent with it. The
cases are:

- a direct surface (vertex 1);
- the issue's primary surface replacement behind a mirror (vertex 2), whose
  specular motion is 13.27 render pixels (the previous shader produced 0);
- a dominant layer 1 whose layer 0 deliberately differs;
- a depth that stops at an earlier motion-blocking surface;
- a specular image behind the previous camera.

The first three expect the image hitT beyond the depth's virtual point, against
an analytic pinhole oracle that does not use the matrices. The last two must
keep the surface motion bit for bit. RG16F outputs are compared within one
half-precision ULP: the tested D3D12 and Vulkan devices round the 13.2698
result down to 13.2656.

Validation of #288 on RTX 5060: D3D12 and Vulkan both exit 0, with the RR resource
contracts, the wrapper and 38 readback cases. Each of these shader mutations
makes the D3D12 run fail at the case named:

- the previous shader: the primary surface replacement case (0 instead of 13.27);
- reading layer 0 instead of the dominant layer: the dominant-layer case;
- checking only that the layer distance is finite, not equal to the depth: the
  blocked-anchor case;
- dropping the projection check: the failed-projection case (0 instead of -293).

Dropping the depth comparison altogether already fails the earlier sky-marker case.

Three perspective cases (HLND2T/HLND2T-DiligentGraphics#2712) have a layer whose path lost a surface
(`kLayerHistoryLostSurface`): the direct surface, a layer that is not dominant, and a glass pane before the sky. The
surface motion and the specular motion must both end outside the previous image. In every other perspective case the
history is unsupported, which must leave both motions as they are.

All 22 cases run twice: with the Sample's left-handed view (forward = +Z) and
with the game's right-handed view (forward = -Z). The second run expresses the
same world, rays and clip space as `View * FlipZ` and `FlipZ * Projection`, so
both runs share the same expectations. RR depth must be the forward view distance
within 1e-5 relative error; a right-handed foreground must never become the sky
marker. The production post-process wrapper uses `RTXPTRayTracingPass` UAV
barriers, so the build also compiles that file with an unused SHaRC shader directory.

Every case checks finite outputs, unit normal length within 2e-3,
bounded albedo and linear roughness. One-pixel inputs use an 8x8 dispatch to
exercise the production bounds guard. The fixtures use the existing 80-byte
DenoisingLayer packing; they do not reimplement the RR preparation algorithm.

`RRResourceContractTest.hpp` additionally checks:

- Native 640x360, queried Quality 427x240 -> 640x360, resized Quality
  512x288 -> 768x432, and return to Native on the tested RTX 5060;
- complete 2D SRV/UAV format/extents, one mip/sample, distinct inputs/output;
- reuse on unchanged requests, recreation on resize, RR/NRD mode switching and reset;
- packed roughness, linear depth, motion/jitter flags, exposure values, untransposed
  row-major matrices, optional-guide clearing and stale-frame rejection;
- a right-handed view (`V * FlipZ`, `FlipZ * P`) reaches RR as `V` and `P`, whose
  world-to-clip product matches the frame's within 1e-5 * max(1, |m|), and
  orthographic and affine view-to-clip transforms are rejected;
- explicit exposure: a 1x1 R16F SRV is bound with PreExposure and ExposureScale 1;
  a missing, 2x1 or RGBA16F texture, or a texture with an auto-exposure desc, is rejected;
- two calls through `RunDLSSRRDenoiserPrepareInputs`, GPU readback, output SRV
  transitions, rebinding after cleanup, and rejection of aliased outputs.

Validation on RTX 5060: both backends pass the resource, view-convention and
explicit-exposure checks, the production wrapper and 30 readback cases (15 per
view convention). D3D12 also checks RR -> NRD -> RR allocation with NRD's
RGB10A2 encoding preserved. The tested Vulkan backend does not support the existing
RGB10A2 UAV, so it reports that NRD switch as skipped and tests RR -> reference -> RR
instead. This existing NRD limit does not block RR resources (recorded before hzqst/DiligentCore#8; see [Vulkan RGB10A2 UAV status](#vulkan-rgb10a2-uav-status)). The existing DXC
`rgb10_a2` annotation warning in NRD shader declarations is not a new validation
error; the test does not dispatch the NRD fallback shader variants.

The one-pixel wrapper fixtures upload eight-byte texels before four-byte texels
to keep Vulkan upload-buffer offsets aligned. They do not test arbitrary mixed
format upload ordering in Core.

These resource tests do not replace the real-scene validation below.

`GeometryVertexLayoutTest.hpp` also runs the production skinning shader on two
distinct CPU vertices with the default 32-byte position/normal/UV layout. GPU
readback checks every component after a known joint translation. The old Vulkan
shader fails this test; the packed storage layout passes on both backends. This
covers vertex array stride as well as member offsets, without testing generated
SPIR-V text.

## Real-scene execution (#20 / #21)

Build `RTXPT` with RR enabled (the Core default). The target deploys the shared
NGX runtime and `nvngx_dlssd.dll` alongside SR's existing runtime. To exercise the
shared RR loader, configure `RTXPT_RAY_RECONSTRUCTION_SHARED=ON`. To check the
unavailable build, configure `DILIGENT_NO_RAY_RECONSTRUCTION=ON` and rebuild.

Run from the sample directory or its deployed runtime directory, for example:

```bat
RTXPT.exe --mode d3d12 --width 640 --height 360 --realtime true --aa rr --rr_quality quality --rr_preset F
RTXPT.exe --mode vk --width 640 --height 360 --realtime true --aa rr --rr_quality native --rr_preset E
```

`--scene convergence-test.scene.json` selects the reflection/transmission test
scene explicitly. `--aa off|taa|sr|rr`, `--realtime true|false` and `--nrd true|false`
provide reproducible baseline runs. Vulkan requests RR extensions before device
creation; `--vk_rr false` launches without that request and must leave RR
unavailable. F is the default on both backends: selecting Vulkan E is explicit.
The known Vulkan F SDK layout failure is not a passing configuration.

`--rr_validation true` opts into `RRSceneValidation.hpp`, which drives the real
sample for nineteen 32-frame stages: Quality, smooth camera motion, explicit history
reset, Native, native-window resize to 768x432, reference accumulation, TAA,
ordinary SR, standalone NRD, return to Quality RR, lighting/preset/environment
changes, and NEE/MIS/visibility permutations before restoring defaults.
D3D12 starts at F and explicitly changes to E during the sequence. Vulkan should
be launched with E. The three NRD/TAA/SR stages are reported as skipped, and remain
reference-mode stages, only on a device without RGB10A2 UAV support; on the tested
RTX 5060 they run since hzqst/DiligentCore#8.
Automatic window resize is implemented for Windows; other platforms require a
manual resize check. Windows resizing goes through the actual window's WM_SIZE
path, preserving the framework's window/ImGui/swap-chain dimension contract.

After the smooth camera motion it reads the RR motion vectors back: no pixel may
have lost its history (motion that ends outside the previous image).

The sequence reports failed production frames, RR create/execute/reset counts,
and stage wall time per frame (including stage setup/compilation). It keeps the
window running afterwards for inspection; close normally to exercise shutdown.
Inspect graphics validation logs as well as the sequence counters. For captures,
use SampleBase's `--capture_path`, `--capture_name`, `--capture_frames`,
`--capture_fps` and `--capture_format png` options. Capture comparison must still
assess temporal artifacts and exposure; successful API returns alone do not
establish image-quality equivalence.

### Integration validation record (2026-09-13/14, RTX 5060)

- Debug RR enabled, Debug RR disabled, and Release builds succeeded. The disabled
  build rendered the D3D12 reference scene. Static and shared factory evaluation
  with queued barriers is covered by the Core regression.
- D3D12 F ran 14,983 consecutive real-scene RR evaluations with one history reset.
  The final 352-frame mode sequence reported zero failed frames, 224 RR
  evaluations, five objects and six history resets, including TAA/SR/NRD round trips.
- Vulkan E completed the final sequence with zero failed frames, 224 RR evaluations,
  four objects and six resets. NRD/TAA/SR stages were explicitly skipped for the
  existing RGB10A2 UAV limitation (recorded before hzqst/DiligentCore#8; see [Vulkan RGB10A2 UAV status](#vulkan-rgb10a2-uav-status)). No SDK F layout errors are suppressed; Vulkan F
  remains an unpassed configuration.
- A new queued-barrier test reproduced `0xc0000005` before the Core Vulkan
  provider fix. After the fix, all five Core RR tests passed on Vulkan E.
- Removing the deployed `nvngx_dlssd.dll` made RR unavailable without crashing;
  D3D12 NRD+TAA continued to render. The DLL was restored after the test.
- D3D12 captures show substantial RR noise reduction and some small-highlight
  smoothing. Mean 8-bit RGB intensity stabilized at about 163 for RR F and 161
  for NRD+TAA, versus 139 for reference accumulation. These are rendered-image
  observations, not a linear-radiance equivalence metric or an image-quality pass.
- Final Debug sequence wall times were 14.4 ms/frame during D3D12 camera
  motion and 16.8 ms/frame after returning to Quality RR; Vulkan E measured 17.3
  and 22.8 ms/frame respectively. These include capture, whole-frame work and stage setup,
  and are not isolated RR GPU timings. Resize/first-use shader compilation costs
  are included in their respective stage logs and should not be compared as steady
  rendering performance.

The initial Vulkan black triangles were traced to a separate vertex-buffer ABI
bug before NGX: the original no-denoiser merge and prepared noisy radiance both
already contained the artifacts. CPU offsets 0/12/24 and stride 32 did not match
DXC SPIR-V offsets 0/16/32 and stride 48. `PackedGeometryVertexData` now fixes the
storage layout to two float4 values, shared by hit, emissive and skinning shaders.
The old shader failed GPU readback; the fixed shader passes on both backends, and
Vulkan Native E / Quality E captures no longer show those black triangles.

**Remaining validation blocker:** directly starting Vulkan reference rendering in
the room still triggers `VK_ERROR_DEVICE_LOST` while capturing output, including
a post-layout-fix run with `--realtime false --aa off --vk_rr false`.
An isolated baseline built from
the #19 `c1124d68` Sample and post-process scheduler (with only reference mode
selected at startup) reproduces the same failure. Its first errors occur in
`FenceVkImpl::Wait`, followed by invalid-fence/command-buffer reports after device
loss. The underlying startup/reference failure is not diagnosed by those
follow-on errors. In contrast, the final RR -> reference -> RR sequence succeeds
with the camera kept inside the room. Full Vulkan image-quality comparison from
an independently started reference capture therefore remains open.
Per the execution-scope decision on 2026-09-14, this pre-existing failure is
tracked separately and remains an unpassed #20 acceptance item for this delivery.

The initial resize test changed only the swap chain and triggered an ImGui/window
size assertion. The harness now resizes the actual Win32 window; reruns above use
that corrected path. Final sequences also use the reduced 0.0025-unit camera step
to keep the camera inside the room rather than crossing a wall.

## Local light sampling regression and GPU profiling

`LocalLightSamplingTest.cpp` dispatches the production `FillLocalSamplingCS`,
then the production `SampleLocalLightIndex`, `SampleLocalPDF`, and
`GetLightSelectionPdf`. An independent CPU histogram verifies the 128-entry
multiset, sorted order, packed multiplicity, selected entries and PDFs. Cases
include one light repeated 128 times, 128 unique lights, duplicates, absent
lights, global-only/local-only/mixed PDFs, partial edge tiles, equal-weight
feedback, invalid feedback and zero proxies.

Build from an x64 VS 2022 Developer Command Prompt at the superproject root:

```bat
cl /nologo /std:c++17 /EHsc /MD /O2 /DPLATFORM_WIN32=1 /DNOMINMAX ^
 /IDiligentCore\Platforms\Basic\interface /IDiligentCore\Primitives\interface /IDiligentCore\Common\interface ^
 /IDiligentCore\Graphics\GraphicsEngine\interface /IDiligentCore\Graphics\GraphicsTools\interface /IDiligentCore\Graphics\GraphicsAccessories\interface ^
 DiligentSamples\Samples\RTXPT\tests\LocalLightSamplingTest.cpp ^
 /Fo"%TEMP%\LocalLightSamplingTest.obj" /Fe"%TEMP%\LocalLightSamplingTest.exe" /link user32.lib ^
 build\x64\Release\DiligentCore\Common\Release\Diligent-Common.lib ^
 build\x64\Release\DiligentCore\Platforms\Basic\Release\Diligent-BasicPlatform.lib ^
 build\x64\Release\DiligentCore\Platforms\Win32\Release\Diligent-Win32Platform.lib
set RTXPT_TEST_ROOT=%CD%
pushd build\x64\Release\DiligentSamples\Samples\RTXPT\Release
"%TEMP%\LocalLightSamplingTest.exe" "%CD%\GraphicsEngineD3D12_64r.dll" "%RTXPT_TEST_ROOT%\DiligentSamples\Samples\RTXPT\shaders"
"%TEMP%\LocalLightSamplingTest.exe" "%CD%\GraphicsEngineVk_64r.dll" "%RTXPT_TEST_ROOT%\DiligentSamples\Samples\RTXPT\shaders"
popd
```

Opt-in GPU timing (use an absolute CSV path; omit it for console output only):

```bat
RTXPT.exe --mode d3d12 --realtime true --aa rr --rr_quality balanced --rr_preset F --width 1920 --height 1080 --vsync false --validation 0 --gpu_profile true --gpu_profile_csv "%TEMP%\rtxpt-gpu.csv"
```

Separate timestamp pairs measure total sample rendering, BUILD, LightsBaker,
FILL (all sub-samples), shared guides, RR preparation, native RR and
bloom/tone mapping/blit. Total excludes SampleBase ImGui, Present and work
scheduled by Update. Native RR includes its transitions and command submission.
No duration query is held open across NGX. An eight-frame ring reads completed
queries without GPU waits; if full, it drops a profiling sample instead of
stalling rendering. Console means are reported every 120 collected frames; the
CSV contains every collected frame (`-1` means absent/unavailable). Exclude
startup and scene/config changes when measuring steady state.

Shader edits require a fresh cache because the sample hashes file names rather
than contents. The local-table change advances the runtime cache to
`RTXPTCache_002.bin`, preventing reuse of the incompatible old producer/consumer.
The subsequent inline/upstream-alpha change advances it to `RTXPTCache_005.bin`.

Validation on 2026-09-14: the test first failed on the old producer's incorrect
multiplicity. All five producer/consumer cases passed on D3D12 and Vulkan after
the fix, with graphics validation enabled.

### Performance investigation record (RTX 5060, 2026-09-14)

Release/D3D12, convergence-test, 1920x1080 output, RR Balanced/F (1114x626
render), validation and VSync disabled: the original whole-frame measurement was
about 71 ms. After the local-table fix, 612 GPU samples after frame 240 averaged:

| Stage | GPU ms |
|---|---:|
| Total sample rendering | 28.212 |
| BUILD | 0.317 |
| LightsBaker | 0.498 |
| FILL | 23.969 |
| Guides | 0.28 |
| RR preparation | 0.21 |
| RR evaluation | 2.807 |
| Post-process / blit | 0.10 |

Independent temporary shader ablations localized the remaining FILL cost:

| Diagnostic variant | Total GPU ms | FILL GPU ms |
|---|---:|---:|
| All NEE disabled | 5.942 | 1.699 |
| Environment NEE disabled | 17.347 | 12.957 |
| One direct-light candidate instead of five | 21.451 | 16.990 |
| Inline RayQuery shadows with translated alpha handling | 18.145 | 13.768 |
| Early rejection of delta-only NEE | 29.152 | 24.819 |

These ablations are not production changes or additive pass costs: they also
change shader register allocation/scheduling, and disabling NEE changes the
estimator. This temporary inline prototype retained the port's old alpha filter;
the production implementation and its regression coverage are described below. SER and
material-specialized shading differences are not yet quantitatively attributed.
The user-provided upstream frame time (~7.8 ms) was not remeasured in this run.

Final validation-enabled runs also exercised timestamp collection across native
RR on D3D12/F at 1080p and Vulkan/E at 640x360, with no reported graphics errors
or dropped profiling samples. The existing Vulkan NRD `rgb10_a2` shader warnings
and D3D12 missing-PIX-runtime warning remain. D3D12 PNG capture was inspected for
the expected scene and RR output; this is not a full temporal image-quality test.
Validation-enabled D3D12 measured about 31 ms, so compare performance with the
same validation setting. No extra GPU flush/wait is introduced by the profiler.

A subsequent run of the final executable with validation disabled collected 676
steady frames: Total 30.08 ms, BUILD 0.32, LightsBaker 0.50, FILL 25.67,
Guides 0.29, RR preparation 0.22, RR 2.95 and post-process 0.10. With profiling
also disabled, window-title samples were 30.3–31.1 ms. Report the observed
28–31 ms range (~32–35 FPS), rather than attributing the entire between-run
variation to validation or profiling. The remaining dominant cost is still FILL.

### Inline visibility / upstream alpha regression

`VisibilityRayTest.cpp` links production CPU material classification and executes
production `PathTracerVisibility.hlsli` plus both `PathTracerAnyHit.rahit` entry
points against a real BLAS/TLAS. It compares 48 rays against explicit expected
visibility, not just against the other rendering path. Coverage includes:

- Opaque hits/misses, TMin/TMax clipping, and continued traversal after alpha rejection.
- Texture alpha versus material opacity, the UNORM8 cutoff midpoint, glTF MASK,
  loaded material overrides, missing textures, and BLEND without stochastic filtering.
- Explicit runtime coverage flags for transformed UVs, factor-only cutouts, zero and full
  stochastic opacity, and front and back faces within a single BLAS.
- `ExcludeFromNEE` ignores shadow hits while retaining primary hits, including
  CPU non-opaque classification when no texture exists.
- Custom instance IDs distinct from instance indices, nonzero geometry/primitive
  indices and buffer offsets, indexed/non-indexed geometry, and skinned UVs.
- Both 16- and 32-bit index views. Vulkan's texel-buffer format must match the
  view; undefined-value validation diagnostics fail the test.

Build RTXPT Release first with the normal Windows D3D12/Vulkan/OpenGL backends.
Then, from a VS 2022 x64 Native Tools prompt at the repository root:

```bat
call DiligentSamples\Samples\RTXPT\tests\build_visibility_test.bat
set RTXPT_TEST_ROOT=%CD%
pushd build\x64\Release\DiligentSamples\Samples\RTXPT\Release
"%TEMP%\RTXPTVisibilityTest\VisibilityRayTest.exe" "%CD%\GraphicsEngineD3D12_64r.dll" "%RTXPT_TEST_ROOT%\DiligentSamples\Samples\RTXPT\shaders"
"%TEMP%\RTXPTVisibilityTest\VisibilityRayTest.exe" "%CD%\GraphicsEngineD3D12_64r.dll" "%RTXPT_TEST_ROOT%\DiligentSamples\Samples\RTXPT\shaders" uint16
"%TEMP%\RTXPTVisibilityTest\VisibilityRayTest.exe" "%CD%\GraphicsEngineVk_64r.dll" "%RTXPT_TEST_ROOT%\DiligentSamples\Samples\RTXPT\shaders"
"%TEMP%\RTXPTVisibilityTest\VisibilityRayTest.exe" "%CD%\GraphicsEngineVk_64r.dll" "%RTXPT_TEST_ROOT%\DiligentSamples\Samples\RTXPT\shaders" uint16
popd
```

On 2026-09-14 all four configurations passed with validation enabled. Replacing
only MaterialBridge with the pre-change version in a temporary shader copy made
ray 2 fail (`expected 0, got 1`): multiplying opacity incorrectly rejected a
texture-alpha hit. This is a defect-reproduction check, not a claim that the full
GPU test preceded implementation. The sample also retains an explicit fallback:
append `--inline_shadows false` to the GPU timing command above. Without that
switch, adapters supporting inline ray tracing use RayQuery by default.

RTX 5060, D3D12 Release, convergence-test, 1920x1080, RR Balanced/F, 1114x626
render, default 1 spp and 5 light candidates, validation/VSync disabled:
after excluding frames 1–240, the first comparison measured:

| Stage | TraceRay fallback (634 frames), ms | Inline (1256 frames), ms |
|---|---:|---:|
| Total sample rendering | 30.784 | 18.272 |
| BUILD | 0.317 | 0.326 |
| LightsBaker | 0.501 | 0.506 |
| FILL | 26.403 | 13.918 |
| Guides | 0.289 | 0.282 |
| RR preparation | 0.221 | 0.212 |
| RR | 2.917 | 2.894 |
| Post-process | 0.097 | 0.097 |

Both paths use the same upstream alpha semantics. Window-title frame time was
approximately 31 ms versus 18–19 ms (about 32 versus 53 FPS). This confirms a
large FILL saving, but does not yet match the user-provided upstream ~7.8 ms.
SER and material specialization remain unmeasured hypotheses for the remaining
gap. The test covers ray filtering; it is not a full temporal RR or transmission
image-quality regression.

The final Release executable was rebuilt after the index-format correction and
all four GPU test configurations passed again using the checked-in build script.
A validation-enabled D3D12/F 1080p run collected 1267 steady frames: Total
18.111 ms, BUILD 0.318, LightsBaker 0.503, FILL 13.764, RR 2.889. The final
Vulkan/E TraceRay fallback also ran with validation at 640x360; its PNG capture
was inspected for scene/RR output. No new graphics errors were reported; the
pre-existing `rgb10_a2` shader and missing-PIX warnings remain.

### Further FILL upstream-parity audit (2026-09-14)

The production baseline is Samples commit `bb9f98c8` (inline shadows and
upstream alpha filtering). This audit changes only isolated shader copies under
`%TEMP%/rtxpt-perf-diagnosis/fill-audit-*`, with separate working directories and
fresh caches. It does not change the production renderer. Settings are D3D12
Release, convergence-test, RR Balanced/F, 1920x1080 output / 1114x626 render,
1 spp, 5 candidates, VSync/validation off. GPU runs are sequential; CSV means
exclude frames 1–240. Measurements are GPU sample-rendering times, not Present
or upstream per-stage measurements.

| Isolated experiment | Frames | Total GPU ms | FILL GPU ms | RR GPU ms |
|---|---:|---:|---:|---:|
| Production baseline | 1240 | 18.236 | 13.876 | 2.902 |
| Full BSDF evaluation only for the selected visible light | 1310 | 16.130 | 11.752 | 2.913 |
| Defer mixed-PDF lookup/correction until selected light is visible | 1202 | 17.381 | 13.025 | 2.901 |
| Both preceding changes | 1354 | 15.572 | 11.204 | 2.906 |
| Disable independent environment NEE (diagnostic, biased) | 1593 | 13.945 | 9.568 | 2.915 |
| Surface bounce limit 18 instead of 20 | 1124 | 18.124 | 13.768 | 2.897 |
| Unmodified baseline repeated after experiments | 1238 | 18.175 | 13.833 | 2.884 |

Confirmed source differences and interpretation:

1. **Full BSDF work inside the candidate loop.** Upstream
   `D:/RTXPT-fork/Rtxpt/Shaders/PathTracer/PathTracerNEE.hlsli::EvalSampleWeight`
   uses radiance times BSDF PDF; `ProcessLightSample` evaluates full BSDF only
   after visibility. The port's `Lighting/LightSampler.hlsli::GenerateDirectLightCandidate`
   calls `EvalBSDF` and saves `bsdfF` for every candidate. Its reservoir weight
   uses only `bsdfPdf`. The prototype stops storing candidate `bsdfF`, allowing
   DXC to eliminate the unused full evaluation, and evaluates it once after the
   chosen shadow ray succeeds. This preserves candidate PDFs and RNG order and
   saves approximately 2.1 ms here. Production implementation should expose an
   explicit PDF-only helper and verify numerical output equivalence.

2. **Other-proposal PDF queried too early.** Upstream `GenerateLightSample`
   uses local/global candidate counts, conditional proposal PDFs and
   `LATE_WRS_MIS`; cross-proposal density queries happen in `ProcessLightSample`
   after visibility. The port randomly selects a proposal component, immediately
   calculates the mixed density for each candidate, then runs the reservoir.
   The diagnostic retains that random component selection, stores its selection
   PDF, weights candidates with the conditional density, and corrects the chosen
   visible sample by `conditionalPdf / mixedPdf` before outer MIS. It saves
   approximately 0.85 ms alone. This is not a full upstream stratified-sampling
   port and changes reservoir selection/variance; boundary, estimator and image
   regressions are required before merging. Combined with item 1 it saves
   2.66 ms, not the sum of the individual savings.

3. **Environment lighting follows a separate NEE path.** Upstream's
   `Lighting/PolymorphicLight.hlsli::EnvironmentQuadLight` participates in the
   unified light sampler and its environment-direction reverse lookup/MIS.
   The port calls `SampleDirectLightNEE` plus `SampleEnvironmentNEE` from
   `PathTracer.hlsli::HandleNEE`: potentially two visibility rays per eligible
   vertex instead of one selected unified-light sample when FullSamples=1.
   Disabling the independent environment path removes about 4.3 ms, but leaves
   its BSDF-miss MIS in place and is deliberately biased. This measures a cost
   opportunity, not a valid optimization or an additive predicted saving.
   Alignment requires environment proxy generation, unified candidate sampling,
   direction-to-light PDF lookup and both MIS directions together.

4. **Local sampling coherence is not aligned.** Upstream
   `LightSampler::IsScreenSpaceCoherentHeuristic` uses ray-cone width / total
   travel to select screen-local versus global-only candidates, and passes the
   same classification into temporal feedback. The port's candidate routine
   enables local sampling whenever the local table exists and its feedback
   path passes `true`; `HandleNEE` nevertheless records LightSamplingIsSSC=false.
   This is a further sampler/feedback contract difference, not yet isolated
   quantitatively in this audit. Address it with the complete sampler port.

5. **Defaults and shared path mechanics.** Upstream `SampleUI.cpp` applies the
   Balanced performance preset at startup: 18 surface bounces, 2 diffuse
   bounces, 5 candidates, 1 full sample and 3 stable planes. The port has 20
   surface bounces; the measured difference is only ~0.11 ms here. Both main
   payloads are 80 bytes. Both FILL raygens resume plane 0 via FirstHitFromVBuffer
   and narrow the first ray's interval to 0.99–1.01 of its stored distance;
   there is no extra full traversal of all three planes in the port's FILL loop.

6. **SER and material specialization remain unmeasured.** The original Release
   executable was run directly with `--d3d12 --nonInteractive --scene
   convergence-test.scene.json --width 1920 --height 1080
   --overrideToRealtimeMode --realtimeAA 3 --stopAnimations`. Six window-title
   measurements were 7.910–7.971 ms (125.4–126.4 FPS), confirming the user's
   result and the same 1114x626 internal resolution. Upstream
   `PathTracerSample.hlsl::nextHit` uses inline scatter traversal, HitObject,
   reordering and hit invocation; `SampleCommon/PTPipelineBaker.cpp` builds
   material-specialized hit shaders. The port uses TraceRay for scatter and a
   general hit shader. **Do not treat `--noSER` as an off measurement in this
   build:** `build/CMakeCache.txt` selects Agility SDK 619, and
   `SampleUI.cpp:145–151` enables DXHitObjectExtension independently of the
   NVAPI capability flag masked by `disableSER`. A genuine off test must disable
   the DX path/reorder setting and confirm the resulting macros. No valid SER
   off experiment or separate material-specialization timing was obtained.

Recommended implementation order: PDF-only candidate evaluation, then a tested
upstream sampler/MIS/coherence port, then unified environment lighting. Obtain a
valid DX SER/material-specialization comparison before attributing the rest of
the gap to them. These experiments establish FILL costs; they do not establish
full image-quality equivalence or promise upstream frame rates after combining
all changes. Raw CSVs/logs and experimental shader copies remain in the temporary
diagnostic directory; aggregate evidence and source entry points are retained here.

### Production sampler / MIS / environment alignment (2026-09-14)

The preceding audit's first two optimizations are now implemented with explicit
PDF-only and value-only BSDF evaluation. Global/local candidates are stratified;
cross-proposal PDF queries and late balance MIS run only for a visible selected
sample. Full and approximate MIS are shader specializations. Reverse emissive and
environment MIS now applies to FILL as well as Reference. The previous FILL route
omitted reverse emission MIS, so image brightness is not expected to be identical
to that incorrect baseline.

Environment quads now share the same candidate reservoir, replacing the independent
environment NEE ray. The production baker also processes temporal/global feedback,
coherence, reprojection, blended reservoirs, local windows/top-up, R2 jitter and
history decay. Proxy jobs scatter in parallel through an indirect dispatch.
See `RTXPT_FORK_MAPPING.md` for the explicit remaining broader baker differences.

Build all lighting regressions from an x64 VS 2022 Native Tools prompt after the
RTXPT Release build:

```bat
DiligentSamples\Samples\RTXPT\tests\build_lighting_tests.bat
set RTXPT_TEST_ROOT=%CD%
set RTXPT_ENGINE_DIR=%CD%\build\x64\Release\DiligentSamples\Samples\RTXPT\Release
cd DiligentSamples\Samples\RTXPT
"%TEMP%\RTXPTLightingTests\LocalLightSamplingTest.exe" "%RTXPT_ENGINE_DIR%\GraphicsEngineD3D12_64r.dll" "%CD%\shaders"
"%TEMP%\RTXPTLightingTests\EnvironmentLightSamplingTest.exe" "%RTXPT_ENGINE_DIR%\GraphicsEngineD3D12_64r.dll"
"%TEMP%\RTXPTLightingTests\LightFeedbackTest.exe" "%RTXPT_ENGINE_DIR%\GraphicsEngineD3D12_64r.dll"
rem Repeat the three commands with GraphicsEngineVk_64r.dll.
```

All three executables passed on both D3D12 and Vulkan with graphics validation:

- `LocalLightSamplingTest`: deterministic sorted-table fixtures validate conditional
  local/global PDFs; 128 BSDF cases compare PDF-only/value-only evaluation to the
  combined evaluator. Candidate counts cover 0–63. Exhaustive enumeration of all
  32 candidate tuples and reservoir outcomes checks a known two-light integral,
  including zero local support and complementary forward/reverse Full MIS.
  Approximate MIS complement, zero-density boundaries and spotlight smoothstep
  are checked separately. The legacy maximum-feedback shader is a table fixture,
  not the production temporal producer. Packed directional lights include the
  hard-light disk, whose solid angle is an FP16 subnormal: their sample must carry
  radiance times the packed solid angle, and only directions inside the disk may
  see them.
- `EnvironmentLightSamplingTest`: production base/boost/lookup passes compared with
  an independent CPU subdivision oracle for uniform, concentrated-HDR and black
  maps. Checks all 5368 leaves, radiance/importance, exact coverage, area/PDF
  normalization and disabled-environment resource behavior.
- `LightFeedbackTest`: production preprocessing/reprojection/table/history passes
  cover SSC, WSC, depth disocclusion, offscreen motion and zero proxies on partial
  tiles. Global counts include WSC; local samples reject it. Production proxy jobs
  cover black maps, uniform/skewed power, feedback mixing, sphere/point/spot power,
  capacity limits and 70,000 jobs exercising the second indirect-dispatch dimension.
  The proxy histogram must exactly match the counters used by the shader PDFs.

Cache version **007** is required. New reproducibility options are `--nee_mis 0|1|2`
(Full / ApproxInRealtime / Approximate), `--nee_type 0|1|2`, `--nee true|false`,
`--nee_env true|false` and `--nee_emissive true|false`. Keep all other defaults for
the comparison. Full MIS can also be selected through the now-enabled UI control.

During validation, explicit null binding of the unused visibility SBT slot fixed
the inline-RayQuery path's validation error with the shared two-ray TLAS stride.
The feedback wrapper explicitly barriers retained reservoirs before FILL and
scratch reads before the next frame overwrites them.

Final cache-007 Release validation also completed:

- D3D12 Full MIS scene validation: zero failures, 224 RR executions, six feature
  creates and six history resets.
- Vulkan ApproxInRealtime scene validation: zero failures, 224 RR executions,
  five feature creates and six history resets. NRD/TAA/SR mode checks were skipped
  because of the existing RGB10A2 UAV support limitation; these modes are not
  covered by this Vulkan result (recorded before hzqst/DiligentCore#8; see [Vulkan RGB10A2 UAV status](#vulkan-rgb10a2-uav-status)).
- D3D12 Reference / Full MIS / AA disabled rendered successfully without logged
  errors. This is a functional smoke test, not a converged image-quality comparison.

Final performance used the RTX 5060, D3D12 Release, convergence-test, 1920x1080
output / 1114x626 input, RR Balanced/F, default realtime settings, VSync and
graphics validation disabled. The mean below covers 1832 GPU timestamp records
after frame 240 (`verified-1080.csv` in the temporary diagnostic directory).

| GPU stage | Final mean (ms) |
| --- | ---: |
| Total | 12.439642 |
| BUILD | 0.320709 |
| LightsBaker | 0.424334 |
| FILL | 8.198489 |
| Guides | 0.283214 |
| RRPrepare | 0.215677 |
| RR | 2.866800 |
| PostProcess | 0.096876 |

Against the preceding audit baseline (Total 18.236 ms, FILL 13.876 ms), GPU total
time fell about 32% and FILL about 41%. Observed window frame rate was roughly
76-80 FPS. RR remains close to its previous 2.902 ms, so the measured improvement
comes primarily from path tracing. The upstream 7.910-7.971 ms result remains
faster. General scatter tracing/material dispatch and the documented broader
LightsBaker differences remain candidates for investigation; the existing SER-off
experiment does not isolate HitObject/SER and cannot establish its contribution.

### LightsBaker importance and source history (2026-09-14)

Cache **011** adds frustum and intensity-delta importance boosts and bidirectional
source history maps. The new regression coverage includes:

- Known per-light weights across three frames, including the frustum boundary,
  distant half boost, intensity changes, reordered IDs and a newly appearing light.
- CPU source-range reorder, removal/reappearance and changed triangle count;
  GPU environment lookup remapping and return to identity on unchanged frames.
- Production 5368-node environment trees changing from uniform to a concentrated
  HDR source and then black, exercising actual split/merge maps in both directions;
  disabling the environment invalidates its old IDs.
- Feedback selected-ID remapping before global counts, invalid/removed IDs and
  historical local-table fallback. Mixed-light tables verify sorted IDs and
  per-entry multiplicities against their histograms.

GPU-assisted Vulkan validation exposed a shared-memory sorting race. The bitonic
step now has each lane read both inputs, synchronize, write its own output and
synchronize again. The GPU-assisted regression completes without validation errors.

Release build, `LightFeedbackTest` and `EnvironmentLightSamplingTest` passed on
D3D12 and Vulkan; Vulkan GPU-assisted `LightFeedbackTest` also exited zero.
The production RR sequence now has 14 stages, adding environment intensity,
disable and re-enable changes and assertions that camera/environment changes retain
light-feedback history. D3D12 Full MIS and Vulkan ApproxInRealtime both completed
with zero failures and 320 RR executions (six/five creates respectively, nine image
history resets). Vulkan still skips the three NRD/TAA/SR mode checks due to the
existing RGB10A2 UAV limitation (recorded before hzqst/DiligentCore#8; see [Vulkan RGB10A2 UAV status](#vulkan-rgb10a2-uav-status)).

The final Vulkan 1920x1080 Balanced/E startup smoke also rendered 1256 RR frames
with no logged errors (one feature create and one history reset).

During integration, allocating the previous-environment buffer in initialization
reproducibly caused Vulkan device loss, including with all history dispatches
disabled. The preceding commit passed the same scene; isolated SRB and constants
allocations also passed. The final implementation allocates the snapshot on first
use from the live buffer description, and the full history-enabled regression
passes without extra waits. GPU-assisted instrumentation changed the reproduction
and reported no corresponding buffer error. The underlying allocation-order
interaction is still unresolved; the experiment does not establish a driver or
backend root cause. No speculative AS/emissive implementation changes are retained.

Final D3D12 performance uses the same RTX 5060, convergence-test, 1920x1080 /
1114x626, RR Balanced/F, defaults and disabled VSync/validation as the preceding
measurement. Mean of 1931 timestamp records after frame 240 (`final-history-1080.csv`):

| GPU stage | Mean (ms) |
| --- | ---: |
| Total | 12.521099 |
| BUILD | 0.325100 |
| LightsBaker | 0.451288 |
| FILL | 8.248081 |
| Guides | 0.283243 |
| RRPrepare | 0.215227 |
| RR | 2.863749 |
| PostProcess | 0.096304 |

Observed window rates were 77.9-79.2 FPS. The preceding total/FILL means were
12.439642/8.198489 ms, so this run establishes no performance improvement; remaining
FILL work is still the dominant gap. This change corrects temporal light selection
behavior rather than closing the original upstream performance gap.

### NEE sample-count specialization (2026-09-15)

Cache **012** specializes the full and total candidate sample counts in all RT
variants. Changing either count rebuilds before dispatch; the outgoing MIS state
uses the same counts. The scene regression now has 19 stages, including full=0,
candidates=1/full=2, candidates=8/full=2, Reference 1/1, and realtime default 5/1
restoration. Each added stage checks the compiled counts and successful rendering.

Release build passed. D3D12 Full MIS and Vulkan ApproxInRealtime, both with API
validation enabled, completed all 19 stages with **failures=0**, 448 RR executions
and 13 history resets (7 D3D12 / 6 Vulkan creates). Vulkan retains the documented
NRD/TAA/SR skips. The first D3D12 run ended before all cold permutations compiled;
the final run allowed 95 seconds and completed. No errors were logged in the final
regressions or performance runs.

Sequential performance comparison: RTX 5060, D3D12 Release, convergence-test,
1920x1080 output / 1114x626 input, RR Balanced/F, default 5/1 NEE, VSync and
validation disabled. The same executable used an isolated copy of the preceding
shader tree for the before run and the production shader tree for the after run.
Distinct shader hashes confirm the changed code was compiled. Means exclude the
first 240 frames: 2778 before / 2954 after records.

| GPU stage | Before (ms) | After (ms) |
| --- | ---: | ---: |
| Total | 12.478870 | 11.762980 |
| BUILD | 0.319502 | 0.319070 |
| LightsBaker | 0.439976 | 0.444980 |
| FILL | 8.261499 | 7.555130 |
| Guides | 0.280712 | 0.277228 |
| RRPrepare | 0.213611 | 0.212247 |
| RR | 2.833419 | 2.825355 |
| PostProcess | 0.098721 | 0.098032 |

FILL decreased by 0.706 ms (8.6%); total GPU time decreased by 0.716 ms (5.7%).
Window rates were 77.1-79.7 FPS before and 82.5-84.5 FPS after. This closes only
part of the upstream performance gap. First use of a new sample-count permutation
can pause rendering for shader compilation; restoring it reuses the state cache.

Local artifacts are in `%TEMP%/rtxpt-perf-diagnosis/`: `nee-specialization-build.log`,
`nee-specialization-d3d12-regression.*`, `nee-specialization-vk-regression.*`,
and `nee-specialization-before/after.csv` plus their runner logs.

### Native FP16 BSDF validation (2026-09-15)

Cache **013** enables upstream's native `lpfloat`/`lpuint` types for the RT
permutations by default, using DXC `-enable-16bit-types`. Use `--fp16 false` for
the FP32 control. Startup logs report both requested and effective precision.
Material storage, getters, stable-plane roughness and albedo estimation follow
upstream's precision boundaries; lobe evaluation and PDFs remain FP32. Device
feature checks fall back to FP32 when native 16-bit support is unavailable.

Verification:

- Release `RTXPT` and `DiligentCoreAPITest` builds passed. One intermediate relink
  encountered LNK1104 while the task's test application held RTXPT.exe open;
  the final build succeeded after that application exited.
- `DXCompilerTest.Native16BitTypes` compiles native float16/uint16 arithmetic via
  the public compile flag for both DXIL and SPIR-V. It and `IncludeResolution`
  passed (2 tests), covering the opt-in path and existing default compilation.
- Final D3D12 Full MIS / RR F and Vulkan ApproxInRealtime / RR E scene regressions
  completed all 19 stages with **failures=0**, 448 RR executions and 13 resets
  each (7 D3D12 / 6 Vulkan creates). Vulkan retains the previously documented
  three NRD/TAA/SR skips. Both logs confirm native FP16 enabled. New narrowing
  conversions are explicit; no BSDF compilation or API validation errors appeared.
- clang-format 10 changed-line checks and `git diff --check` passed. These scene
  regressions check execution/resource/history behavior, not pixel equivalence
  between FP16 and FP32.

Sequential RTX 5060 / D3D12 measurements used convergence-test, 1920x1080 output,
1114x626 internal resolution, Balanced/F, default NEE 5/1, VSync off and validation
off. Each run warmed up for 30 seconds and sampled the title eight times; the
table averages the final 1000 GPU timestamp rows. All runs used the same final
Release executable. The pre-change control restored the four modified shader
files from Samples commit `90f69ead` into an isolated temporary shader tree.

| Stage (ms) | Pre-change shaders | New shaders, FP32 | Default FP16 |
|---|---:|---:|---:|
| BUILD | 0.3183 | 0.3180 | 0.3260 |
| LightsBaker | 0.4390 | 0.4349 | 0.4438 |
| FILL | 8.0521 | 8.1129 | 8.1044 |
| Guides | 0.2963 | 0.2929 | 0.2957 |
| RR prepare | 0.2290 | 0.2260 | 0.2277 |
| RR | 3.0487 | 3.0539 | 3.0425 |
| Post-process | 0.1032 | 0.1039 | 0.1052 |
| Total | 12.5204 | 12.5768 | 12.5799 |

The title stayed around 77-79 FPS in all three runs. There is **no discernible
performance gain** from native FP16 in this scene: versus the new FP32 control,
FILL changes by -0.0085 ms and total by +0.0030 ms. Versus pre-change shaders,
total changes by +0.0595 ms (under 0.5%). This session's pre-change control is also
slower than the earlier NEE benchmark, so the earlier 83-84 FPS is not a valid
same-session baseline for this change. The remaining upstream gap is unresolved.

Artifacts: `%TEMP%/rtxpt-perf-diagnosis/fp16-final-build.log`,
`fp16-compiler-final.log`, `fp16-d3d12-final.*`, `fp16-vk-final.*`, and
`fp16-original/before/after.csv` with corresponding runner logs. Initial
`fp16-*-regression.*` runs preceded the final explicit casts / roughness-view
alignment; the `*-final.*` logs validate the delivered shaders.

## GPU TLAS validation (issue #28)

Since the runtime scene refactor (2026-10-30) the sample builds its TLAS from CPU instance records and the
`--gpu_tlas` argument no longer exists; the results below describe the earlier sample. `VisibilityRayTest.cpp`
still covers `GPUTLAS`. Drop `--gpu_tlas` from the reproduction arguments below.

`VisibilityRayTest.cpp` now exercises the production `GPUTLAS` descriptor pass
and Core prebuilt-buffer API on D3D12 and Vulkan. Build using the existing
`build_visibility_test.bat` after rebuilding the engine and sample; all binaries
must use API 256022. Vulkan additionally needs `DiligentNGX_64r.dll` and
`spv_dxcompiler.dll` from the sample runtime on the DLL search path.

The original 48-ray visibility expectations remain. Seven differential scenarios
cover baseline, rotation/nonuniform scale/translation, masked instances, all-zero
masks, removal to one instance, zero instances, and addition/reload with a BLAS
refit. Each ray compares custom ID, geometry, material, hit distance and visibility
through inline and TraceRay paths; D3D12 also runs HitObject plus reorder.
Both GPU refits and GPU rebuilds are compared to CPU results. CPU transforms and
masks are intentionally wrong during GPU builds to detect accidental overwrites.
Topology changes recreate the SBT so removed records do not retain stale mappings.
Native descriptor bytes are also compared, including non-default instance flags,
BLAS addresses and SBT contributions. A live mask change updates the existing GPU
instance table and must change the rays before matching the CPU reference again.

Timing output reports CPU submission microseconds and GPU duration queries for
matching CPU/GPU refit modes. GPU duration includes descriptor compute plus TLAS
refit; template bootstrap, transform uploads, tracing and readback are excluded.
These are tiny, validation-enabled single-shot measurements, not a throughput
benchmark. Additional explicit buffers are 240 bytes for three instances or 80
bytes for one. DXGI `QueryVideoMemoryInfo` also records process-local video-memory
usage for the matching adapter; allocator pages, deferred release and driver
granularity affect these numbers, so their difference is not the buffer size.

### Results (2026-10-26)

Windows, NVIDIA GeForce RTX 5060, Release, API 256022, validation enabled.

- `cmake --build build/x64/Release --config Release --target RTXPT --parallel 8`:
  passed, including both backend libraries. Standalone test build passed.
- D3D12 uint32 and uint16 + HitObject/reorder: all seven differential scenarios
  and original 48-ray assertions passed, zero engine/AS validation errors.
- Vulkan uint32 and uint16: the same scenarios passed, zero engine/AS validation
  errors. The installed validation layer 1.4.350 warns that headers are 1.4.363.
- Dynamic sample scene `../tests/sharc-dynamic.scene.json`, animations enabled:
  D3D12/Vulkan explicit CPU fallback (`--gpu_tlas false`) ran 16 frames and exited
  0 with no engine errors. Vulkan GPU Reference ran 32 frames and exited 0 with
  no engine errors.
- D3D12 GPU path reused the 336-frame `--async_validation true --async_queue false`
  lifecycle sequence: reload at frame 128, odd resize, animation, Reference/RR
  switching. Result: `failures=0, engine errors=0, async frames=0`. This is serial
  lifecycle coverage, not an async-overlap performance claim.
- **Vulkan RR lifecycle sequence did not pass:** `failures=2, engine errors=4`.
  At frames 0 and 96, NGX images named `nv.ngx.dlssd.resource` trigger
  `VUID-vkCmdDraw-None-09600` (expected GENERAL, observed UNDEFINED). Repeating
  the identical sequence with `--gpu_tlas false` produces the same four errors.
  The problem is independent of GPU TLAS; it remains unresolved here. Exit 0
  from the sample alone is not considered validation success.

Representative three-instance nonuniform-transform refit (scenario 1), in us:

| Backend | CPU path submission | GPU path submission | CPU path GPU duration | GPU prepare + refit duration |
| --- | ---: | ---: | ---: | ---: |
| D3D12 | 12.0 | 63.0 | 10.912 | 18.688 |
| Vulkan | 17.8 | 86.0 | 10.240 | 13.184 |

This tiny workload is slower with GPU preparation. No large-scene speedup or
steady-state throughput improvement is claimed. First-use shader/descriptor
costs are higher still. In the same scenario, DXGI local usage was
55,558,144 -> 55,566,336 bytes on D3D12 and 122,142,720 -> 122,142,720 bytes on
Vulkan. Later Vulkan samples fell to 95,600,640 bytes due to deferred releases;
this is not a negative allocation cost. Explicit added storage remains 80 bytes
per instance. Large-scene scaling, other GPUs and image-quality benchmarking
remain unmeasured.

Empty-scene scope: the engine test traces an actual zero-instance TLAS. The sample
AS owner clears previous resources and remains unbuilt for an empty graph; this
does not add support for loading/rendering model-free scene JSON in the UI.

Reproduction: run `VisibilityRayTest.exe <rebuilt engine DLL> <RTXPT/shaders>
uint32`, then `uint16` (append `hitobject` on D3D12 SM 6.9). Sample lifecycle
arguments: `--mode d3d12|vk --scene ../tests/sharc-dynamic.scene.json
--scene_animations true --gpu_tlas true|false --realtime false --width 320
--height 180 --validation 2 --vsync false --async_queue false
--async_validation true --exit_after_frames 336`.

Session artifacts in `%TEMP%`: `rtxpt-issue28-verified-build.log`,
`rtxpt-issue28-testbuild.log`, `rtxpt-issue28-{d3d12,hitobject,vulkan,vulkan16}-final.log`,
and `rtxpt28-final-*.out/.err` (including `vk-cpu-reload` and `vk-gpu-reference`).

## Material texture file source (2026-10-28)

`RTXPTMaterials::Upload` reads the external textures of `.material.json` files
through `RTXPTFileSource`: the `.dds` beside an authored `.png` is looked for with
`Exists`, and the texture is read with `ReadBytes` and decoded from memory. A
source without callbacks reads the disk, so the sample is unchanged.

Build `tests/build_material_file_source_test.bat <DiligentEngine install> Debug|Release`
in a VS 2022 x64 Native Tools prompt, then run
`%TEMP%/MaterialFileSourceTest/MaterialFileSourceTest.exe D3D12|Vk <engine DLL>`
(D3D12 needs `WinPixEventRuntime.dll` on `PATH`). The test checks `ReadBytes` on
the disk and through a callback, then loads a triangle scene whose files exist
only in a file source (a root that is not on disk): a material without a
`.material.json`, a `.dds` preferred to its `.png`, a `.png` without a `.dds`, a
missing texture that keeps the glTF binding and a corrupt texture that leaves the
slot to the factors. The same files written to disk and read by the default
source must give byte-identical `MaterialPTData` and the same bindless table.

Results (2026-10-28, Debug install, RTX 5060): D3D12 and Vulkan pass. With the
`.dds` probe reverted to `FileSystem::FileExists`, the test fails on the bindless
table.

## glTF material color space (2026-10-29)

`RTXPTMaterials::Upload` now takes the device context used to prepare the scene's
textures. Base color and emission use sRGB SRVs; data slots use linear SRVs.
When the source mip chain has the other transfer function, uncompressed textures
get a separate resource copied from mip 0 and regenerated through the appropriate
view. This leaves the original model texture and its data mips untouched.
Compressed textures retain their offline-authored mip chains; those mips must
already be appropriate for their material usage. Unsupported color formats fail
the upload instead of silently sampling encoded values as linear light.

The existing `MaterialFileSourceTest` also runs `MaterialColorSpaceTest.hpp`.
It creates gray and black/white PNG fixtures, reuses each glTF image for color and
metallic-roughness, and reads back compute samples from the production
`MaterialBridge.hlsli` and `EmissiveTriangleBuild.hlsl` functions. It checks RGB
factors, linear alpha, linear data, bilinear filtering, mip 1 and triangle emission
with a minifying footprint, plus external `.material.json` sRGB and linear textures.

Run from the DiligentEngine root, after building with the command above:

```bat
%TEMP%\MaterialFileSourceTest\MaterialFileSourceTest.exe D3D12 <engine DLL> <dxcompiler.dll>
%TEMP%\MaterialFileSourceTest\MaterialFileSourceTest.exe Vk <engine DLL> <SPIR-V-capable dxcompiler.dll>
```

The compiler argument is optional when the default compiler DLL is available
(`dxcompiler.dll` for D3D12, `spv_dxcompiler.dll` for Vulkan). The test explicitly
enables descriptor indexing and GPU validation. Debug D3D12 and Vulkan passed
on 2026-10-29. Before the fix, the gray base-color assertion failed: expected
0.107930 (linear gray times factor 0.5), actual 0.250980. The corrupt/missing-file
diagnostics belong to the existing negative tests. Vulkan also reported that the
installed validation layer (1.4.350) is older than the headers (1.4.363).

## Realtime super resolution inputs (M4.2)

`RTXPTSuperResolutionInputPass` converts the realtime guides of a view into the
render-size inputs of a temporal upscaler, and `RTXPTSuperResolutionInputs.hpp` is
the stateless adapter that turns a source-settings query and a prepared frame into a
`SuperResolutionDesc` and `ExecuteSuperResolutionAttribs`. Neither executes an
upscaler yet; the view that owns the factory, the feature and its jitter sequence
comes with the RealtimeDLSSSR mode.

- Depth (R32F): the dominant layer's ray distance along the frame's camera ray,
  projected with `MatWorldToClipNoOffset` to forward [0, 1] depth (near < far).
  It is the distance the motion vectors used, so a replaced primary surface yields
  its virtual point. Sky, misses and non-finite or non-positive distances are far (1).
- Motion (RG16F): primary motion xy, current-to-previous render pixels without
  jitter, scale 1. Non-finite motion is 0.
- Ignore-history mask (R8 UNORM): 1 on a surface whose primary motion w is not
  positive or whose motion is non-finite. Build clears w when any retained layer
  lacks history, so the mask is conservative rather than exact primary validity.
  Sky keeps its camera motion and its history. DLSS receives it as its
  current-color bias mask; Diligent documents R8_UINT, which no provider checks.
- Exposure (1x1 R16F): 1, with `PreExposure` and `ExposureScale` 1 and neither auto
  exposure nor sharpening, so display exposure stays with tone mapping.
- Jitter: `ApplyJitter` stores the upscaler's render-pixel jitter in
  `view.PixelOffset` and, with Y negated, in `camera.Jitter`, the convention of the
  RR path. The camera samples at the pixel center minus the jitter, as a jittered
  projection does; the matrices and the field of view are unchanged.

`MakeDesc` rejects auto exposure, sharpening, non-HDR outputs and query results
outside the provider's own minimum/maximum, since NGX itself accepts any size.
`MakeExecuteAttribs` rejects a frame that was not traced at the input size with this
jitter alone (display-size image, camera, viewport or motion scale, a jitter applied
twice or with the other sign, micro-jitter, jitter beyond half a pixel), an inverted
depth range, an output aliasing the color input and inputs prepared at another size.

`SRPrepareInputsTest.cpp` runs the production pass and adapter on D3D12 or Vulkan
with graphics validation. A synthetic BUILD shader writes the ray distance and
motion of a plane with the production camera ray and motion helpers at an odd
7x5 render size of an 11x8 display, so one 8x8 group exercises the bounds guard.
An independent CPU pinhole oracle intersects the same plane through the jittered
sample position and projects the point. Fifteen cases cover a front and a tilted
plane (center and edge pixels), jitter only (motion 0), planes near the near and
far planes and beyond the far plane, object motion, camera motion with jitter, a
surface without correspondence, the sky under camera rotation, infinite, NaN and
negative distances and NaN/infinite motion. Depth tolerance is 1e-5 and motion
tolerance 0.25 pixel (FP16). The fixtures assert that the tilted corner pixel
separates projected depth from a ray distance taken for view Z, and that the
jitter changes the expected depth by more than ten times the tolerance.

Replacing the jittered BUILD ray with the unjittered pinhole ray, writing a scaled
ray distance as depth or masking the sky each make the test fail.

From an x64 VS 2022 Developer Command Prompt at the DiligentEngine root, with a
Debug DiligentCore build in `<core-build>`:

```bat
cl /nologo /std:c++17 /EHsc /MDd /D_DEBUG /DDEVELOPMENT /DPLATFORM_WIN32=1 /DNOMINMAX ^
 /IDiligentCore\Platforms\Basic\interface /IDiligentCore\Primitives\interface /IDiligentCore\Common\interface ^
 /IDiligentCore\Graphics\SuperResolution\interface /IDiligentCore\Graphics\GraphicsEngine\interface /IDiligentCore\Graphics\GraphicsTools\interface /IDiligentCore\Graphics\GraphicsAccessories\interface ^
 DiligentSamples\Samples\RTXPT\tests\SRPrepareInputsTest.cpp DiligentSamples\Samples\RTXPT\src\RTXPTSuperResolutionInputPass.cpp ^
 /Fo"%TEMP%\\" /Fe"%TEMP%\SRPrepareInputsTest.exe" /link user32.lib ^
 <core-build>\Graphics\GraphicsAccessories\Debug\Diligent-GraphicsAccessories.lib ^
 <core-build>\Common\Debug\Diligent-Common.lib ^
 <core-build>\Platforms\Basic\Debug\Diligent-BasicPlatform.lib ^
 <core-build>\Platforms\Win32\Debug\Diligent-Win32Platform.lib
```

Run it from a directory with the engine and DXC runtime DLLs, for example
`<core-build>\Tests\DiligentCoreAPITest\Debug`:

```bat
"%TEMP%\SRPrepareInputsTest.exe" "%CD%\GraphicsEngineD3D12_64d.dll" <DiligentEngine>\DiligentSamples\Samples\RTXPT\shaders
"%TEMP%\SRPrepareInputsTest.exe" "%CD%\GraphicsEngineVk_64d.dll" <DiligentEngine>\DiligentSamples\Samples\RTXPT\shaders
```

Both passed on RTX 5060 / Windows, Debug, 2026-11-02. Not covered here: alpha-masked
surfaces and surface replacement through a real BUILD dispatch, the host
viewport/guard pixels of final composition, and the jitter sign against an actual
DLSS evaluation; they need the RealtimeDLSSSR view.

## Realtime DLSS super resolution views (M4.3)

`RTXPTViewMode::RealtimeDLSSSR` renders RealtimeNative's RELAX layers at the input
size DLSS reports for the display size and quality (`RTXPTUpscaleQuality`), prepares
the upscaler's depth, motion and ignore-history mask (`RTXPTSuperResolutionInputPass`),
executes the view's own DLSS feature and tone maps at the display size. The host
passes the device's `ISuperResolutionFactory`, leaves `RenderSize` empty, reads the
render size from `GetRenderSize` and describes the camera at that size without
jitter; the view injects the jitter of its successful frame count. Every failure
invalidates the output and the next frame restarts NRD and DLSS history.

`--sr_validation true` runs S05-S08 once on the Sample's scene and exits with 1 on
any failure. A test double of the factory forwards to the real DLSS provider,
records every Execute and injects failures:

- S05: Quality, Balanced and Performance at 1280x720, Quality at 1281x721 and Native
  (DLAA, `SUPER_RESOLUTION_OPTIMIZATION_TYPE_NATIVE`) at 1280x720 render at exactly the
  size of an independent query, which is the display size for Native, and create one
  DLSS feature for it with the queried optimization type; one
  accepted Execute per frame, only the first restarts history, the jitter follows the
  successful frame count, inputs are at render size and the output at display size.
  At display exposures 1, 0.5 and 2 the upscaled HDR keeps the mean luminance of its
  input within 10%. A missing factory or DLSS variant, a failed or out-of-range query,
  an unknown quality, a failed creation, a host render size and host jitter are
  rejected without creating a feature for an unsupported query.
- S06: static and moving cameras keep history; a cut and a missed host frame restart
  it; a new size, quality or mode starts a new feature at jitter index 0.
- S07: two DLSS views and a Native view share one scene preparation per frame; a view
  that misses a frame restarts alone, and changing the render order changes nothing.
- S08: a failed first Execute reports SuperResolutionCreateFailed, a later one
  SuperResolutionExecuteFailed; neither publishes output or advances the frame count,
  the next frame restarts history with the failed frame's jitter index, and the
  neighbouring view keeps its history.

```bat
cd <DiligentEngine>\DiligentSamples\Samples\RTXPT
RTXPT.exe --mode d3d12 --width 640 --height 360 --sr_validation true
RTXPT.exe --mode d3d12 --embedded_mode dlss_sr --sr_quality quality --exit_after_frames 300
```

The producer-independent `RTXPTViewUpscaler` owns variant selection, the exact
quality query, feature creation, execution counters and the committed-frame jitter
sequence. An unsuccessful producer/display frame invalidates its pending execution
and requires reset without advancing that sequence. `RTXPTSuperResolutionInputs`
remains the path-tracing camera and guide adapter.

`RTXPTEmbeddedViewCreateInfo::SuperResolutionProvider` selects DLSS, DirectSR,
spatial FSR 1, or Auto (DLSS, then DirectSR, then FSR, testing the requested query).
Its default remains DLSS for existing embedded callers; the shared upscaler itself
defaults to Auto. Explicit providers never substitute another provider, and neither
Auto nor explicit choices substitute another quality. DirectSR selects its first
enumerated temporal variant. Selection uses Core's public provider identity, so a
DirectSR variant wrapping DLSS remains DirectSR. Creation/execute failures do not
trigger another provider selection.

The Sample accepts `--sr_provider auto|dlss|directsr|fsr` with `--embedded_mode
dlss_sr`; the historical view-mode name is retained. Spatial FSR uses an RTV,
zero jitter, and no temporal SR input pass, depth, motion or masks. Its output is
linear HDR before shared display processing; FSR 1 provides upscaling without
temporal anti-aliasing, and does not support Native quality. Temporal variants
receive the ignore-history mask only if their capability flags allow it.

The validation also tests Auto preference, Auto with only FSR available, explicit
provider isolation, unsupported Native queries and spatial execution. DirectSR
executes when present and otherwise checks its specific unavailable error. Every
run writes `sr-validation.log` with the variants exercised, render/display sizes,
failures and whether DirectSR took the positive or unavailable path. A zero exit
with an unavailable DirectSR does not validate its execution on another runtime.

Both exited 0 on RTX 5060 / Windows, Debug, 2026-11-02; the Vulkan run of
`--sr_validation` passed as well but reported `VUID-vkCmdDraw-None-09600` for NGX's
internal `nv.ngx.dlss.resource` images. Not covered: a failure after an accepted
Execute (tone mapping has no injection point; it shares the failure path above), a
failed input preparation, image quality against Native and Reference, and the
host's viewport composition.

## Realtime DLSS ray reconstruction views (M5.1)

`RTXPTViewMode::RealtimeDLSSRR` traces the current frame's noisy layers at the input
size DLSS RR reports for the display size and quality (`RTXPTRayReconstructionQuality`),
prepares RR's noisy radiance and guides (`RTXPTPostProcessPassSet::RealtimeRR`) and
executes the view's own DLSS RR feature, which replaces NRD, the merge and super
resolution; tone mapping then runs at the display size. The guides are still baked:
the RR prepare reads the specular hit distance they denoise. The view creates the
feature with explicit exposure: every Execute reads a 1x1 R32F texture holding the
display exposure tone mapping applies, with PreExposure and ExposureScale 1, so the
reconstructed HDR keeps the scale of its scene-linear input and tone mapping alone
applies the display exposure. The rays carry RR's camera jitter alone; the pipeline
calls `MakeExecuteAttribsWithoutMicroJitter`, which rejects per-pixel micro-jitter.
The host passes the device's `IRayReconstructionFactory`, leaves `RenderSize` empty
and describes an unjittered camera at `GetRenderSize`, as for RealtimeDLSSSR.

The library compiles the mode where Core's `Diligent-RayReconstructionInterface`
target exists or the host passes `RAY_RECONSTRUCTION` to `add_rtxpt_library`
(its dependencies then cover the interface headers); otherwise the view reports
`RayReconstructionUnavailable`.

`--rr_embedded_validation true` runs RR01-RR05 once on the Sample's scene and exits
with 1 on any failure. Like the realtime modes, it creates no async queue: embedded
hosts render on one graphics queue, and Core frees GPU descriptors only once every
queue has passed them, so an idle second queue would hold the descriptors of each
destroyed view until an `IdleGPU`. A test double of the factory forwards to the real
provider, records every Execute and injects failures:

- RR01: RR Native at 1280x720 and 1281x721 renders at exactly the size of an
  independent query (the display size) with one feature of explicit exposure and
  preset F; one accepted Execute per frame with the exposure texture bound and
  PreExposure/ExposureScale 1; only the first frame restarts history; the jitter
  follows the successful frame count; no NRD instance, denoise, merge or super
  resolution runs; the inputs are at render size and the reconstructed HDR at
  display size.
- RR02: at display exposures 0.15, 0.5, 1 and 2, after 16 static frames, RR receives
  the exposure its scheme sets and the texture holds it, and the reconstructed mean
  luminance stays within 10% of the noisy input's (R06). The D4 A/B renders each
  exposure with the display exposure and with exposure 1, and measures the mean
  adjacent display difference over 8 still frames, with RealtimeNative as reference.
  The display exposure is kept unless it fails R06 or its still difference exceeds
  the exposure-1 one by more than x1.25 + 0.5/255; the rule was fixed before the run.
- RR03: a right-handed view (`View * FlipZ`, `FlipZ * Projection`) of the same world
  hands RR the same matrices and jitter as the left-handed one, and its RR depth and
  motion match after a camera move.
- RR04: static and moving cameras keep history; a cut and a missed host frame restart it.
- RR05: a missing factory or DLSS RR variant, a failed or out-of-range query, an
  unknown quality, a failed creation, a host render size and host jitter are rejected
  without creating a feature for an unsupported query. An orthographic projection
  fails the inputs before Execute (RayReconstructionInputsFailed). A failed first
  Execute reports RayReconstructionCreateFailed, a later one
  RayReconstructionExecuteFailed; none publishes output or advances the frame count,
  the next frame restarts history with the failed frame's jitter index, and the
  neighbouring view keeps its history.

```bat
cd <DiligentEngine>\DiligentSamples\Samples\RTXPT
RTXPT.exe --mode d3d12 --width 640 --height 360 --rr_embedded_validation true
RTXPT.exe --mode d3d12 --embedded_mode dlss_rr --embedded_rr_quality native --exit_after_frames 300
```

Both exited 0 on RTX 5060 / Windows, Debug, 2026-11-04; the validation failed, as it
should, against each of five source changes: a view that reports DLSS RR as
unsupported, RR exposure 1 whatever the display exposure, the Sample's 0.1
micro-jitter on the RR branch, an RR history that never restarts, and a failed first
Execute reported as an evaluation failure. The D4 A/B kept the display exposure: both
schemes kept the noisy input's mean luminance within 1.5% (ratios 0.985-0.989) and
their still display differences agreed within noise (0.08-0.15/255, against
0.17-0.31/255 for RealtimeNative). The Vulkan run passed as well but reported
`VUID-vkCmdDraw-None-09600` for NGX's internal `nv.ngx.dlssd.resource` images; it
also passed with `--vk_rr false`, so on this driver DLSS RR does not depend on the
device's ray reconstruction setup. Not covered: Quality, Balanced and Performance
beyond one 300-frame Balanced run, a render size below the display size in the
validation, resize and mode or quality switches, more views than RR05's pair, a
failure after an accepted Execute, initialization without NRD, and image quality
against Native and Reference.

## Realtime DLSS ray reconstruction qualities and lifecycle (M5.2)

`--rr_embedded_validation true` also covers every RR quality, render sizes below the
display size, reinitialization, several views and failures after an accepted Execute.
These checks need no change to the view, the realtime pipeline or the adapter of
M5.1; the test double additionally records the motion vector scale of each Execute,
can let an Execute reach the real reconstruction and still fail, and reports which
features a view still holds:

- RR01 runs RR Native, Quality, Balanced and Performance at 1280x720 and 1281x721.
  Each view creates its feature for the Core quality it was asked for and renders at
  exactly the optimal size of an independent query, within the query's range (RR
  Native at the display size); RR receives its motion in render pixels (scale 1). The
  reconstruction keeps the mean luminance of its render-size input within 10% (R06),
  and tone mapping, which runs after Execute flushed and invalidated the context,
  wrote every display pixel within one 8-bit step of a CPU evaluation of the view's
  Reinhard tone mapping and sRGB encoding of the reconstructed HDR.
- RR06: RR Native and RR Performance (640x360) views of a 1280x720 display. A static
  frame changes only the jitter, which the motion excludes, so the motion is zero;
  after a move by Step along the camera's right axis, the RR motion of every
  foreground pixel equals Step * P00 * RenderWidth / (2 z) render pixels within 0.25
  pixels, where z is its RR depth.
- RR07: one view is reinitialized in 20 cycles through RR Quality, RR Quality at
  1281x721, RR Performance, RealtimeNative and RR Balanced, three frames each.
  Reinitialization revokes the previous output and the view drops the previous
  feature; a reconstruction creates exactly one feature and the other modes none.
  Each configuration starts its own history: one restart at jitter index 0, kept
  while the camera moves. A failed reinitialization releases the feature as well, and
  the view reports NotInitialized until the next one.
- RR08: an RR Quality view, an RR Performance view and a half-size RealtimeNative view
  share one scene preparation and TLAS build per host frame; the view that misses a
  frame restarts alone, and another render order or a moving camera restarts nothing.
- RR09: a frame whose reconstruction ran but which still fails publishes no output
  and counts no success; the next frame restarts the history RR advanced, with the
  failed frame's jitter index. After the host revokes a successful frame with
  `InvalidateOutput`, the next frame restarts history at the following jitter index.
  The neighbouring view keeps its history. A failure of tone mapping itself has no
  injection point; it returns through the same failure path.
- RR10: 300 frames of RR Balanced create no other feature, execute once each and
  restart history only at the first frame; tone mapping after the last Execute still
  matches its CPU evaluation.

The validation exited 0 on RTX 5060 / Windows, Debug, 2026-11-04 (D3D12 in 457 s), and
failed, as it should, against each of four source changes: tone mapping of the RR
branch reading the noisy render-size input instead of the reconstruction (9 checks),
a reinitialization that keeps the previous configuration and its feature alive (2),
Balanced requesting Core's Performance quality (8), and an RR prepare that doubles the
render-pixel motion (2). The device supports every quality at both sizes: Quality,
Balanced and Performance render at 853x480, 742x418 and 640x360 for 1280x720, and at
854x481, 743x418 and 641x361 for 1281x721. Tone mapping after Execute matched its CPU
evaluation within 0.60/255; RR06's motion was within 0.25 pixels at every foreground
pixel (median error 0.002 pixels). The Vulkan run passed as well, with the
`VUID-vkCmdDraw-None-09600` messages for `nv.ngx.dlssd.resource` reported in M5.1. Not
covered: device memory across reinitializations (the Debug Sample enables GPU-based
validation, which grows memory by itself), initialization without NRD (Initialize's
RR path does not reach NRD; the RR prepare pass alone runs in RRPrepareInputsTest,
which is built without it), a fault of tone mapping itself, a scene change, and image
quality against Native and Reference.

## Realtime DLSS ray reconstruction debug capture (M5.4)

`RTXPTDebugCapture` describes RealtimeDLSSRR views: it exports the render-size inputs
RR received (`rr_color`, `rr_depth`, `rr_motion`, `rr_specular_motion`,
`rr_normal_roughness`, `rr_diffuse_albedo`, `rr_specular_albedo`), the 1x1
`rr_exposure` texture it read and the display-size `reconstructed_radiance`, next to
the tone-mapped display, the realtime guides and the layers every realtime capture has.
It exports no denoised, upscaled or noisy radiance and no history confidence, and
reports NRD and SR, not RR, as unavailable. The `ray_reconstruction` object records the
provider, quality, preset, Execute/reset/failure counts, the exposure RR received, the
forward sign of the view basis (1 left-handed, -1 right-handed), micro-jitter 0, and the
depth, motion and exposure conventions. `RTXPTViewRayReconstructionInfo` gains the
preset and forward sign this needs; the Backend's diagnostics print them as well.

`validate_realtime_capture.py` checks the RR formats and extents (render size, display
size for the reconstruction and the display, one texel for the exposure), the frame and
jitter index, and the value ranges of the inputs, the frozen D6 input checks a capture can
carry: depth positive and at most the sky's 5,000,000, normals of unit length within
2e-3, roughness and albedos in [0,1], and the exposure texture equal to the reported
exposure. Its unit tests cover each rejection with independent fixtures.

- RR01 also checks that every feature reports preset F.
- RR03 also checks that the left- and right-handed views report forward signs 1 and -1.
- RR11 captures an RR Balanced view at 1280x720 after four frames at c1a0's display
  exposure 0.15 into a new temporary directory, which it keeps and logs for
  `validate_realtime_capture.py`. The manifest must describe the view's mode, sizes,
  jitter, feature, exposure and handedness, export every RR input and output at the size,
  format and frame of the view's output, hold the received exposure in `rr_exposure`, and
  contain no NRD or SR result.

The validation exited 0 on RTX 5060 / Windows, Debug, 2026-11-04 (D3D12 in 499 s). RR11's
capture of the 742x418 to 1280x720 view passed `validate_realtime_capture.py`: preset F,
exposure 0.15000002 (0.15 in float32) in the metadata and the texture, forward sign 1,
depth from 6.02 to the sky's 5,000,000, unit normals, and roughness and albedos within
[0,1]. The Sample does not profile its embedded views, so the capture carries no GPU
timing; the Backend's captures do. Not covered: a Vulkan run of RR11.

## Directional lights in the environment (2026-11-07)

`EnvironmentLightSamplingTest` also dispatches the production `EnvCubeBakeCS`
entry point and reads back its FP16 output before proxy selection, path tracing,
firefly filtering or tone mapping. It integrates the outgoing radiance against
the cube-face solid angle and receiver cosine for a 14-lux, 0.53-degree disk.
The cases cover doubled energy with reciprocal storage scaling, disabled and
opposite-facing disks, and an environment rotation that keeps the world-space sun
fixed. Vulkan explicitly loads `dxcompiler.dll` beside the requested engine DLL.

On RTX 5060, Debug, D3D12 and Vulkan both give 11.2474 lux, 22.5085 lux, zero,
zero and 11.2518 lux respectively. The roughly 20% edge loss comes from the
upstream four-corner coverage approximation and its fourth-power AA curve; the
test allows that approximation while requiring linear scaling and correct
directions. It does not claim exact disk-energy conservation.

Hosts should additionally test lighting updates through `RTXPTEmbeddedScene`:
the same receiver with only a sun and with strong local lights behind its front
face; normal, off, doubled and restored light intensity; sky-only and sun-only
scenes; and Reference, Raw and Native output. The receiver's rough diffuse BRDF
must be included in its physical reference, and HDR checks must precede display
tone mapping. Sky intensity changes must not rescale the sun, and no directional
record may remain in the analytic sampling domain after it enters the cube.

## Sun shadow denoising (#325)

Since #325 the brightest directional light is the scene's sun: it is not baked into
the cube above, every NEE vertex of every mode samples its disk with a sample
generator of its own, and miss rays see the disk only where no NEE accounted for
it. RealtimeNative and RealtimeDLSSSR leave the direct sunlight of the layer 0
surface out of the layer radiance and denoise its shadow with `SIGMA_SHADOW` in
the NRD instance of layer 0; the inputs are described in
[NRD_INPUT_CONTRACTS.md](NRD_INPUT_CONTRACTS.md#sun-shadow-inputs-325). RELAX stays
the radiance denoiser; REBLUR is selectable but not the default (see the host
evidence below). Measured on RTX 5060 / Windows, 2026-11-12, against Samples
`d857a43d` as the base; evidence is in the local `build/issue325/` directory.

`NrdSunShadowTest.hpp`, part of `NrdHitDistanceTest`, runs the production prepare
and merge entry points on two pixels: the penumbra of an occluded and an
unoccluded sun ray, the merge of layer 0 with a denoised shadow, sky pixels and
the disabled state. Debug, D3D12 and Vulkan pass. The other GPU and CPU tests
touched by the change also pass on Release, D3D12 and Vulkan:
`LocalLightSamplingTest`, `EnvironmentLightSamplingTest`, `LightFeedbackTest`,
`SubSamplingTest`, `AsyncPrefixTest`, `VisibilityRayTest` (uint32, uint16; the
HitObject case needs D3D12) and `SharcCacheTest` (D3D12). Two of them no longer
built before this change and are fixed with it: `build_visibility_test.bat` now
compiles `RTXPTSceneJson.cpp`, which implements the `RTXPTFileSource` that
`RTXPTMaterials.cpp` reads external textures through, and `SharcCacheTest.cpp`
defines the `MATERIAL_TEXTURE_COUNT` of the bindless material table.

Reference equivalence: convergence-test (a 2.86-degree sun), 320x240, 4096
Reference samples, two seeds per build. The whole image of the new estimator is
0.41% brighter than the base; 40x40 blocks differ by a median of +0.30% and a 95th
percentile of +1.44%, while the whole image of either build changes by less than
0.01% between seeds.
The difference is the energy the cube bake loses at the disk edge, which a
numerical model of the `EnvCubeBakeCS` disk coverage puts at 3.2% of a
2.86-degree sun on a 2048 cube (2 degrees: 4.4-4.8%; 0.53 degrees: 16-19%, as
measured on the GPU in [Directional lights in the environment](#directional-lights-in-the-environment-2026-11-07)). The cube is 2048 texels
whenever it bakes a directional light, so direct sunlight grows by about 5% for a
2-degree sun and by 19-24% for a 0.53-degree one. In an embedding host's
de_dust2 package (a 2-degree sun) the sunlit ground of a converged Reference got
3% brighter after ACES tone mapping.

`capture_realtime_baseline.py --repeats 3`, convergence-test, 320x240, Power+ NEE,
Release (base: Debug). RMSE is against the mean of 4096 undenoised frames and "tail"
is frames 65-128, as in [RealtimeNative evidence](#realtimenative-evidence):

| Configuration | Tail mean RMSE | Adjacent luminance MAE | Frame 32 / tail | First frame RMSE |
| --- | --- | --- | --- | --- |
| Native default (RELAX + SIGMA), D3D12 | 0.0854 / 0.0850 / 0.0859 | 0.002506 / 0.002502 / 0.002515 | 1.026 / 1.031 / 1.029 | 0.1814 / 0.1835 / 0.1836 |
| Native default (RELAX + SIGMA), Vulkan | 0.0855 / 0.0858 / 0.0855 | 0.002518 / 0.002512 / 0.002517 | 1.040 / 1.027 / 1.019 | 0.1814 / 0.1810 / 0.1803 |
| Native, `--sun-shadow false`, D3D12 | 0.1089 / 0.1087 / 0.1093 | 0.002727 / 0.002724 / 0.002719 | 1.031 / 1.035 / 1.033 | 0.2853 / 0.2850 / 0.2849 |
| Native, `--denoiser reblur`, D3D12 | 0.1032 / 0.1030 / 0.1032 | 0.000429 / 0.000426 / 0.000425 | 1.123 / 1.118 / 1.114 | 0.1886 / 0.1891 / 0.1884 |
| Sample route (`--preset sample`), D3D12 | 0.1093 / 0.1096 / 0.1091 | 0.002724 / 0.002724 / 0.002725 | 1.030 / 1.035 / 1.024 | 0.2842 / 0.2856 / 0.2852 |
| Sample route (`--preset sample`), Vulkan | 0.1092 / 0.1094 / 0.1095 | 0.002733 / 0.002735 / 0.002731 | 1.035 / 1.032 / 1.035 | 0.2847 / 0.2843 / 0.2847 |
| Base Native, D3D12 | 0.1067 / 0.1038 / 0.1050 | 0.002935 / 0.002940 / 0.002942 | 1.050 / 1.001 / 1.068 | 0.2184 / 0.2138 / 0.2152 |

The tail RMSE of the undenoised frames drops from 0.712 (base) to 0.646-0.654.
The 128th denoised frame keeps 0.948 of the mean luminance with SIGMA, 0.946
without it and 0.943 in the base, so the lower RMSE is not a smaller energy
difference of prepare. Without SIGMA the first frame is worse than the base: the
sun's highlight on a glossy surface of the scene, which the cube bake blurred, now
has a 4096-frame mean of 48.4 instead of 20.8 at its peak pixel, and the spatial
filter of a first RELAX frame flattens it to 2.4. All of the increase lies in that
one 40x40 block. With SIGMA the noise-free sunlight gives 48.7 there from the
first frame on.

An embedding host's GPU tests (`goldsrc_render_package_pt_{d3d12,vulkan}`,
RelWithDebInfo) cover the shadow and the defaults:

- A sun-only scene with an occluder in front of a receiver, 0.53 degrees: over 252
  shadow-edge pixels, the mean absolute luminance difference between the 32nd
  Native frame and a 512-frame mean of Raw frames, relative to the lit level, is
  0.0014 (D3D12) and 0.0016 (Vulkan) with SIGMA and 0.1545 without it; the limit
  is 0.015.
- Without a sun no frame denoises with SIGMA, and the output equals that of a view
  with `NativeSunShadowDenoising = false`.
- The replaced-instance case of RealtimeNative (an instance whose history
  confidence is zero): with RELAX its first frame has a red ratio of 0.0339, equal
  to restarted controls (0.0339, limit 0.0508). With REBLUR it is 0.248, and still
  0.163, 0.126 and 0.106 in the next three frames, because REBLUR only scales the
  accumulation speed by the confidence (`accumSpeed *= lerp(c, 1, 1/(1+a))`) and
  its stabilized history ignores it, while RELAX limits the accumulated frames to
  the confidence. REBLUR therefore is not the default.

Sample smoke runs (Debug, D3D12 and Vulkan, `--realtime_native true`, 135 frames)
report `nrdMethod=RELAX sunShadowDenoises=135` by default, `REBLUR` with
`--nrd_method reblur` and `sunShadowDenoises=0` with `--nrd_sun_shadow false`,
without graphics errors.

## Frame constants layout (HLND2T#2451)

The host writes `SampleConstants` (`RTXPTFrameConstants.hpp`) and the path tracer
reads it as `ConstantBuffer<SampleConstants>` (`PathTracer/PathTracerShared.h`). The
host's `static_assert`s only check the host side, and HLSL packs a constant buffer
by its own rules: a `uint` array starts every element on a 16-byte boundary in DXIL
and SPIR-V alike. The per-view initial medium was first declared as
`uint initialMediumSlots[2]` in the shader against a packed `Uint32[2]` on the host,
which put the shader's `initialMediumCount` at 1636 (DXIL) or 1648 (SPIR-V), past the
1632 bytes the host writes; the shader now declares the slots as a `uint2`.

`FrameConstantsLayoutTest.cpp` compiles the shader header as the path tracer does
(DXC, HLSL 6.5, row-major matrices, with and without 16-bit types) and compares the
reflected offset of every `SampleConstants` member, and the buffer size, with the
host's `offsetof` and `sizeof`. It also requires the shader to declare
`initialMediumSlots` as a `uint2` and `initialMediumCount` as a `uint`, which a type
change of the same size would otherwise slip past. Build it with
`tests/build_frame_constants_layout_test.bat <DiligentEngine install> <configuration>`
in a VS 2022 x64 Native Tools prompt, then run, with `WinPixEventRuntime.dll` on
`PATH` for D3D12:

```bat
%TEMP%\FrameConstantsLayoutTest\FrameConstantsLayoutTest.exe D3D12 <engine DLL> <RTXPT shaders> [dxcompiler.dll]
%TEMP%\FrameConstantsLayoutTest\FrameConstantsLayoutTest.exe Vk <engine DLL> <RTXPT shaders> [SPIR-V-capable dxcompiler.dll]
```

The compiler argument is optional when the default compiler DLL is available
(`dxcompiler.dll` for D3D12, `spv_dxcompiler.dll` for Vulkan). When Diligent cannot
load it, it compiles with FXC or GLSLang instead; the test then fails, since it
checks DXC's packing.

Results (2026-12-16, RelWithDebInfo install): D3D12 and Vulkan pass. With the
`uint initialMediumSlots[2]` header the test fails on both, reporting
`initialMediumCount is at 1636 in the shader and at 1624 on the host` (D3D12) and
`at 1648` (Vulkan). With `float2 initialMediumSlots` it fails on both with
`initialMediumSlots is not a uint with 2 component(s) in the shader`, and with no
loadable DX compiler with `the probe compiles with DXC, not a fallback compiler`.
