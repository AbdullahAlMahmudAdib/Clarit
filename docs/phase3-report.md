# Phase 3 report — GPU memory sharing, colour conversion kernels, copy reduction, complete browser-to-browser benchmarks

Scope (approved): investigate GPU memory-sharing options on this stack; move
colour conversion (NV12↔RGB, resize) to OpenCL kernels; reduce copies between
the OpenCL pipeline and OpenVINO; produce complete browser-to-browser
benchmarks at 480×270 / 640×360 / 1280×720 with a before/after baseline;
complete the WebGPU comparison; report and stop before Phase 4.

**Headline (measured, this machine, Intel Iris Xe / UHD Gen-12LP, Ubuntu
26.04, OpenVINO 2026.5.1, OpenCL driver 26.05.037020, unmodified upstream
extension, headed Chrome 159):**

| 480×270 complete loop | Phase 2 (CPU convert + host tensors) | Phase 3 (OpenCL convert + RemoteContext) |
|---|---|---|
| Presented FPS (median of 1 s engine windows) | 27.5 | **30.5** |
| Presentation P50 / P95 (capture→presented) | 51.8 / 68.0 ms | **50.8 / 62.9 ms** |
| Engine processing P50 (EMA) | 33.8 ms | **26.9 ms** |
| Frame delivery drops | 0 | 0 |
| Engine CPU (1-core %) | 104 | 94 |
| Engine RSS | 208 MB | 200 MB |

| 640×360 complete loop | Phase 2 | Phase 3 |
|---|---|---|
| Presented FPS | 16.3 | **20.9** |
| Presentation P50 / P95 | 85.0 / 106.5 ms | **84.4 / 101.9 ms** |
| Engine processing | 58.1 ms | **45.2 ms** |
| Surface canvas painted | 1280×720 | 1280×720 |

Copy reduction is real and measured: per-frame `convert_in` P50 fell from
**7.86 ms → 0.16 ms** at 480×270 (and 13.4 → 0.25 ms at 640×360),
`convert_out` from **1.57 → 0.40 ms** (2.68 → 0.64 ms at 640×360); the
remaining hot stage is inference (`infer` P50 23.85 ms at 480×270, 40.6 ms
at 640×360), unchanged in model — the GPU simply is not faster than ~40 ms
at 640×360 rung on this CPU/GPU package, which is why calibrated admission
still declines 640 sources (see §4 limitation L3).

---

## 1. GPU memory sharing — what works on this stack (verified)

### 1.1 OpenVINO RemoteContext over the same OpenCL context — **verified true buffer sharing**

Implemented in `engine/src/ov_engine.cpp` (`setRemoteContext(cl_context)`):
`ov::intel_gpu::ocl::ClContext(core_, ctx, 0)` wraps the *same* `cl_context`
the pipeline's OpenCL queue uses, and `ov::CompiledModel` is compiled with it.
`inferRemote(cl_mem in, cl_mem out)` feeds `ov::intel_gpu::ocl::ClBufferTensor`
directly to the compiled model — no host round trip.

Probe (`tools/remote_probe.cpp`, rebuilt and saved in
`results/phase3_remote_probe.json`):

```
device=Intel(R) UHD Graphics driver=26.05.037020
normal_gpu  p50=36.569 ms
remote_vs_normal MAE=0.000000 MAX=0.000000
remote_mutation_mean_abs_delta=69.4006 (must be > 1.0 for true sharing)
remote_gpu  p50=36.191 ms
usm_alloc UNAVAILABLE (loader ext lookup: alloc=(nil) free=(nil) rc=0)
REMOTE_PROBE_PASS
```

- **Bit-identical** output between the normal (host tensor) and
  RemoteContext-shared paths (MAE 0, max 0).
- **Mutation test**: writing a known pattern into the input `cl_mem` after
  the first inference changes the next inference's output by mean |Δ| 69.4 —
  proof the plugin reads the *same* device buffer (a shadow copy would have
  ignored the mutation).
- **This is device-buffer sharing, not zero-copy end-to-end**: the tensor
  data stays on the Intel GPU across OpenCL kernels and the OpenVINO GPU
  plugin; there is still one host readback at the end of the pipeline (the
  LUCE packet is sent over a WebSocket, so a readback is unavoidable unless
  the browser consumed GPU memory).
- Timing effect alone is small (36.57 → 36.19 ms p50 at 640×360), as expected
  for one rung 640×360 — the copy saving shows up on the conversion stages
  and in the host-tensor round trip that the Phase 3 pipeline now removes.

### 1.2 USM (`clUSMAlloc` / `clUSMFree`) — **unavailable on this stack**

`clGetExtensionFunctionAddress` returns null for `clUSMAlloc`/`clUSMFree`
with the installed Intel OpenCL loader/driver (see probe line above).
Tried and recorded; not used. Fallback is the host-copy path (kept, and the
default if RemoteContext creation or inference fails — see §1.3).

### 1.3 Fallback and kill switch (preserved)

- `LUCID_REMOTE_TENSOR=0` disables RemoteContext creation (`ov_engine.cpp`
  logs and keeps the host-tensor path).
- If `inferRemote` fails at runtime, the pipeline warns once
  (`RemoteContext inference failed ... host tensors retained`), calls
  `ov_.disableRemote()`, and that frame **and all later frames** use the
  host `ov::Tensor` path. No crash, no silent zero-output.
- If any conversion kernel fails to load or fails at run time, the pipeline
  logs and falls back to the Phase 2 CPU conversion for that frame (and the
  `gpuConvert` flag disables the device path).
- `LUCID_GPU_CONVERT=0` forces the full Phase 2 CPU path (used for the
  before-baseline runs in §3).

## 2. Colour-conversion kernels — parity vs CPU reference (verified)

Kernels added under `engine/shaders/`:

| kernel | source | parity vs CPU reference (`engine/src/colour.cpp`) |
|---|---|---|
| `nv12_to_rgb.cl` | NV12 (Y plane + interleaved UV) → planar RGB float, BT.709 limited range | **MAE 0.00000** (even 128×96 and odd 127×63; exact in the tested bit width) |
| `resize_rgb.cl` | planar RGB bilinear resize (426×240→640×360 case) | MAE 0.00086, max 0.0089 (255-scale) — matches the CPU bilinear path's own float rounding |
| `rgb_to_nv12.cl` | planar RGB float → NV12 BT.709 limited range | **Y bit-exact, UV bit-exact** (MAE 0.0) |

Harness: `tools/test_convert_kernels.py` (OpenCL ctypes; also fixed the ND
range `>2` truncation bug in `tools/test_kernels.py`). Results:
`results/phase3_convert.json`.

Measured kernel times on Iris Xe (same harness):

| kernel | size | ms |
|---|---|---|
| `nv12_to_rgb` | 640×360 | 0.348 |
| `resize_rgb` | 426×240→640×360 | 0.408–0.432 |
| `rgb_to_nv12` | 1280×720 | 0.544 |

These are the device-side costs; the pipeline runs them on its own
`cl_context`/queue with no host round trips between them except the final
readback.

## 3. Complete browser-to-browser benchmarks (before/after)

Harness: `tests/bench_browser.py` + `tests/bench_browser.mjs` (CDP):
spawns `build/lucid-engine`, a fixture HTTP server, headed Chrome 159, loads
the **unmodified** `upstream/BrowserExtension` via `Extensions.loadUnpacked`,
navigates the fixture (`tests/extension-fixture/index.html?v=<res>`), samples
content-script stats (`sent/fps/cb/inflight/copy`), engine status broadcasts
over a raw WebSocket (`presentedFPS`, `presentationP50/P95/P99`,
`processingMilliseconds`, source/output FPS, `enhancing`), engine stage
profile (`LUCID_PROFILE=1` → P50/P95 over a 120-sample rolling window),
engine/bridge delivery counters, `/proc` CPU and RSS for engine + Chrome,
and the surface iframe canvas content hash (proof of actual painting).

Mode: Phase 3 = default (`gpuconv=1 remote=1`); Phase 2 = `LUCID_GPU_CONVERT=0
LUCID_REMOTE_TENSOR=0` (the Phase 2 CPU conversion + host-tensor path) on
the same binary and same machine. 480×270 ran with the persisted calibration;
640×360 and 1280×720 ran with `LUCID_EPHEMERAL=1` (bootstrap table
admission) because the measured whole-call calibration on this GPU declines
them (see L3). All runs: 12–15 s, steady-state samples only (`t ≥ 4 s`).

### 3.1 480×270 (admitted by calibration)

| | Phase 2 | Phase 3 |
|---|---|---|
| Presented FPS (median) | 27.5 | **30.5** |
| Source / output FPS | 27.9 / 27.9 | 30.9 / 30.9 |
| Presentation P50 / P95 / P99 | 51.8 / 68.0 / 68.1 ms | 50.8 / 62.9 / 68.0 ms |
| Engine processing (EMA) | 33.8 ms | 26.9 ms |
| Content sent FPS / in-flight / copy | 28 / 1 / 5.0 ms | 31 / 1 / 4.0 ms |
| Bridge delivered FPS / drops/s | 24.9 / 0 | 30.4 / 0 |
| Surface canvas / painted | 960×540, changing every sample | 960×540, changing every sample |
| Engine CPU (1 core) / RSS | 104 % / 208 MB | 94 % / 200 MB |
| Chrome CPU (1 core) / RSS | 55 % / 2048 MB | 59 % / 2051 MB |

Per-stage P50 / P95 (ms, 120-sample rolling):

| stage | Phase 2 | Phase 3 |
|---|---|---|
| preprocess | 1.16 / 2.12 | 1.19 / 2.86 |
| convert in (NV12→RGB + resize) | 7.86 / 8.15 | **0.16 / 0.27** |
| inference | 22.01 / 22.82 | 23.85 / 24.35 |
| convert out (RGB→NV12) | 1.57 / 1.63 | **0.40 / 0.48** |
| post (detail) | 0.78 / 1.46 | 0.84 / 1.70 |
| send/pack | 0.16 / 0.21 | 0.21 / 0.30 |
| GPU upload / download | 0.02 / 0.04 | 0.03 / 0.10 |

### 3.2 640×360 (bootstrap admission, `LUCID_EPHEMERAL=1`)

| | Phase 2 | Phase 3 |
|---|---|---|
| Presented FPS | 16.3 | **20.9** |
| Source / output FPS | 16.3 / 16.3 | 20.6 / 20.6 |
| Presentation P50 / P95 | 85.0 / 106.5 ms | 84.4 / 101.9 ms |
| Engine processing | 58.1 ms | **45.2 ms** |
| Content sent FPS / in-flight / copy | 17 / 1 / 4.6 ms | 21 / 1 / 4.9 ms |
| Bridge delivered FPS / drops/s | 15.1 / 0 | 20.1 / 0 |
| Surface canvas | 1280×720, every sample | 1280×720, every sample |
| Engine CPU / RSS | 107 % / 216 MB | 109 % / 203 MB |

Per-stage P50 / P95 (ms):

| stage | Phase 2 | Phase 3 |
|---|---|---|
| preprocess | 1.83 / 2.77 | 1.85 / 2.81 |
| convert in | 13.39 / 14.41 | **0.25 / 0.34** |
| inference | 37.50 / 40.37 | 40.63 / 42.21 |
| convert out | 2.68 / 2.88 | **0.64 / 0.81** |
| post | 1.27 / 1.97 | 1.40 / 2.42 |
| send/pack | 0.29 / 0.36 | 0.33 / 0.50 |
| GPU upload / download | 0.04 / 0.07 | 0.05 / 0.20 |

### 3.3 1280×720 (bootstrap admission, `LUCID_EPHEMERAL=1`) — processing only, not presented

| | Phase 2 | Phase 3 |
|---|---|---|
| Engine processing (EMA) | 299 ms | **183 ms** |
| Source / output FPS | 3.0 | 4.9 |
| Presented FPS | **0** | **0** |
| Surface canvas | 300×150, never painted | 300×150, never painted |
| Status line | "Video processed · waiting for browser display" | same |
| convert in P50 / infer P50 / convert out P50 | 77.3 / 216.5 / 15.5 ms | **1.1 / 170.1 / 3.5 ms** |

At 1280×720 both configs are **not presented**: the unmodified
`surface.js` rejects any frame whose capture→draw latency exceeds 150 ms
(`if (latency > 150 || latency < 0) return;`), and the 1280×720 rung costs
~170–300 ms per frame on this GPU. Phase 3 is still ~1.6× faster in engine
terms (convert stages 77→1.1 ms and 15.5→3.5 ms) but that does not change the
presentation outcome — reported honestly as "processed, not presented".

### 3.4 Where the remaining time goes

- Inference dominates at every rung after Phase 3 (`infer` 23.9 ms at 480×270,
  40.6 ms at 640×360, 170 ms at 1280×720 P50).
- The CPU conversions the copy reduction was targeting are now < 0.7 ms
  combined (was 9.4 ms at 480×270, 16.2 ms at 640×360).
- Host↔device transfer (upload+download) is ~0.13 ms at 480×270; one readback
  remains at the end (unavoidable: the packet goes over WebSocket).

## 4. WebGPU comparison (complete-loop, same machine, same model)

The Phase 1 spike (`tools/webgpu-spike/`) is a full WGSL compute trunk
(unshuffle → 8 convs → fusion → 2× upsampling + clamp), `importExternalTexture`
input, canvas present, driven from a `<video>` in headed Chrome 159, same
Iris Xe adapter (gen-12lp, `shader-f16` available).

New in Phase 3: an f16-storage variant of the spike (`?f16=1`, `enable f16`,
f16 weight buffer, f16 activations) — a fairer precision match, although
still the same naive 1D dispatch/div-mod indexing.

| WebGPU spike (640×360 source, 8 s) | frames | dropped | capture→done p50 | p95 |
|---|---|---|---|---|
| f32 storage (Phase 1 design) | 16 | 31 | 470.7 ms | 529.4 ms |
| f16 storage (new) | 15 | 30 | 521.7 ms | 657.2 ms |

f16 did not help (slightly worse): the naive index/div-mod + 1D dispatch per
workgroup dominates on this GPU, not bandwidth. `isZeroCopy` remains
unexposed on this Chrome/Linux build.

**Comparison, same machine, full loop:**

| | Engine (OpenVINO GPU + OpenCL, Phase 3) | WebGPU spike (naive WGSL) |
|---|---|---|
| 640×360 capture→processed p50 | **~42 ms** (processing EMA 45 ms incl. pre/post) | ~471–522 ms |
| 640×360 presented FPS | **20.9** | ~2 (16 frames / 8 s) |
| 480×270 presented FPS | **30.5** | not measured (spike is 640×360) |

**Decision: no architecture change.** The spike is 10× slower and its data is
not a fair lower bound for WebGPU (unoptimised dispatch); the Phase 1 gate
said "no replacement based on an inference-only comparison", and a complete
loop comparison here confirms the OpenVINO GPU + OpenCL path is far ahead of
this spike. Switching would be based on an unoptimised prototype; the
WebGPU gate stays **closed on current evidence** (a properly tiled
workgroup-shared WGSL trunk was not built in Phase 3 — out of the approved
scope).

## 5. Files changed / added (Phase 3)

Engine:
- `engine/src/ov_engine.hpp` / `.cpp` — RemoteContext (`ClContext`),
  `inferRemote(cl_mem, cl_mem)`, `disableRemote`, `remoteAvailable`,
  per-key cache `|remote`/`|host`, compile order GPU-remote → GPU-host → CPU.
- `engine/src/cl_engine.hpp` — `context()` / `device()` accessors.
- `engine/src/pipeline.hpp` / `.cpp` — GPU conversion path: `nv12_to_rgb` →
  `resize_rgb` → `inferRemote` → `rgb_to_nv12` on device buffers, single
  readback at the end; host fallback kept; `setGpuConvert`/`gpuConvert`;
  stage timing EMAs + rolling P50/P95 profiling (`LUCID_PROFILE=1`),
  `lastUploadMs_`/`lastDownloadMs_`; `profileFrames_`; cleaned-buffer refs.
- `engine/src/main.cpp` — `ov.setRemoteContext(cl.context())` when OpenCL is
  up; `LUCID_GPU_CONVERT=0` disables the GPU path; calibration thread now
  measures the active path with its own `ClEngine` (GPU conversions +
  remote inference when enabled).
- `engine/src/calibration.cpp` — calibration signature bumped
  (`1.0.2+p3`) so stale Phase 2 records are re-measured.
- `engine/src/coordinator.cpp` — status broadcast gains
  `presentationP50Milliseconds` and `presentationP99Milliseconds`
  (P95 was already emitted).
- `CMakeLists.txt` — add `engine/include` for the minimal `<CL/cl2.hpp>`
  stub only when system headers are absent.
- `engine/shaders/nv12_to_rgb.cl`, `resize_rgb.cl`, `rgb_to_nv12.cl` — new
  conversion kernels.

Tools / tests / results:
- `tools/remote_probe.cpp` (rebuilt), `results/phase3_remote_probe.json`
- `tools/test_convert_kernels.py` (new), `results/phase3_convert.json`
- `tests/bench_browser.py` + `tests/bench_browser.mjs` (new),
  `results/phase3_browser_{phase2,phase3}_{480,640,1280}.json`
- `tests/extension-fixture/index.html` + `v480.mp4` / `v640.mp4` /
  `v1280.mp4` (fixture now selects resolution by `?v=`, 1280 video shown
  larger so the "already fits display" admission rule doesn't decline it)
- `tools/webgpu-spike/index.html` — f16-storage variant (`?f16=1`),
  `results/webgpu_bench_f16.json`.
- `docs/phase3-report.md` (this file).

Unchanged (verified): `upstream/BrowserExtension/` (untouched), all Phase 1
and Phase 2 tests/results, the 13-kernel inventory and the deferred
screen-capture gap.

## 6. Regression checks re-run after Phase 3 changes

- `tests/phase2_integration.py` — **OVERALL: PASS** (all 11 checks,
  including `enhanced_luce_returned`, `second_frame_enhanced`,
  `engine_alive_after_garbage`, `engine_alive_after_disconnect`).
- `tests/extension_test.mjs` — PASS: unmodified extension loads, surface
  iframe exists, frames sent (480×270, screenshot `results/phase2_extension.png`).
- `tools/test_convert_kernels.py` — parity numbers as §2.
- Upstream JS tests unchanged (8/8 from Phase 2, no JS changes).
- WebGPU check: not re-run in Phase 3 (spike `?mode=check` unchanged);
  f16 path was a bench-only addition.

## 7. Remaining limitations (unchanged or newly recorded)

- **L1 — no Mac**: VideoToolbox parity remains unverified; nothing here
  touches it.
- **L2 — USM unavailable**: `clUSMAlloc`/`clUSMFree` not exposed by the
  installed Intel driver/loader; RemoteContext ClBuffer sharing is the
  working mechanism, host-copy fallback retained.
- **L3 — calibrated admission declines 640×360+ sources on this GPU**:
  the measured whole-call GPU conversion path costs 36.5 ms at 640×360
  (budget 33.3 ms), so `supportsSize(640×360)` is false with a persisted
  calibration and the coordinator reports "360p source · choose 720p or
  lower to enhance" (verified live: status line, `enhancing: false`,
  `outputWidth: 0`). 640×360 and 1280×720 benchmarks above were run with
  `LUCID_EPHEMERAL=1` (bootstrap table admission) — this is an admission
  policy outcome (upstream behaviour) recorded, not bypassed silently.
- **L4 — 1280×720 is not presented**: the unmodified `surface.js` rejects
  frames with capture→draw latency > 150 ms; 1280×720 rung takes ~170 ms+
  per frame on this GPU, so the surface never paints (canvas stays 300×150).
  Engine FPS (4.9) is processing rate only, not presented rate.
- **L5 — WebGPU comparison is against a naive spike** (1D dispatch, f32/f16
  storage, no tiling) — the 10× gap is an upper bound on the Engine's
  advantage; a fair optimised WGSL implementation was not built (out of
  scope). The gate stays closed on current evidence; no architecture switch.
- **L6 — readback remains** at the end of every frame (LUCE packet over
  WebSocket) — GPU→host transfer is ~0.1 ms at 480×270 (P50 download).
- **L7 — remaining 8 kernels** are still deferred/unimplemented (warned, not
  silently skipped) — unchanged from Phase 2.
- **L8 — screen-capture fallback** remains a documented deferred gap.

## 8. Exit criteria

| Criterion | Status |
|---|---|
| RemoteContext / USM compatibility + copy verification | **Done, verified** — RemoteContext true device sharing (MAE 0, mutation test 69.4), USM unavailable, fallbacks preserved (§1) |
| CPU vs GPU conversion parity | **Done** — `nv12_to_rgb` MAE 0, `resize_rgb` MAE 0.00086, `rgb_to_nv12` bit-exact (§2) |
| Before/after pipeline benchmarks incl. real 640×360 browser-to-browser FPS + P50/P95 | **Done** — 480/640/1280 tables with FPS, P50/P95/P99, stage breakdown, drops, queue depth, CPU/RSS (§3) |
| WebGPU complete-loop comparison | **Done (honest limits)** — spike measured both f32/f16; 10× slower; no switch (§4) |
| Files changed, remaining limitations | §5, §7 |

**Stopping at Phase 3 exit for approval — not starting Phase 4.**
