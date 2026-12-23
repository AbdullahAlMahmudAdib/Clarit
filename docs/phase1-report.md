# Phase 1 report — feasibility (weights, parity, benchmarks, WebGPU gate)

Date: 2026-12-23. Host: HP 250 G9, i5-1235U, Iris Xe (Alder Lake GT2),
Ubuntu 26.04, kernel 7.0. Upstream pinned at
`3938a83cc79704b21451b451894c9883122ae27c` (see `docs/phase0-audit.md`).
All Phase 1 conditions applied: no Mac (VT parity unverified), parity
reference = `ImageRange(trunk)`, no sudo/system installs.

## Toolchain actually used (no sudo, no system packages)

User-space venv (`.venv/`, CPython 3.14): `coremltools 9.0` (protobuf
classes only — its native `libcoremlpython` has no CPython 3.14 build, so
MIL parsing is done directly on the `.mlmodel` protobuf),
`openvino 2026.5.1`, `onnx 1.24.0`. Pre-existing system Python packages:
`torch 2.12.1+cpu`, `numpy 2.3.5`, `PIL 12.1.1`. Build/benchmark scripts run
with system python + venv site-packages on `PYTHONPATH` (same CPython 3.14).
**No sudo was run and no system package was installed in Phase 1.**

## 1. Weight recovery — exact, verified (not byte-identity hand-waving)

Method (`tools/extract_mlpackage.py`): parse each package's MIL protobuf
(`Model.mlProgram.functions.main.block_specializations.CoreML8`, 104 ops:
9 conv, 7 leaky_relu, 1 pixel_unshuffle, 1 pixel_shuffle,
1 upsample_bilinear, 2 mul, 4 cast, 1 add, 1 clip, 77 const). Every learned
tensor is a `const` op with `blobFileValue` into `weights/weight.bin`.
**Key format finding:** each blob entry is preceded by a 64-byte header
(`u32 magic 0xDEADBEEF, u32 = 1, u32 = data byte length`); the MIL offset
points at the header, tensor data follows at +64. The extractor validates
magic/version/length per tensor before reading.

Verified facts:

- 18 external tensors, **all stored FP32→FP16 (`FLOAT16`)**, shapes exactly
  the deploy trunk: `feat_extract [48,12,3,3]`, 6× `[48,48,3,3]`, fusion
  `[48,48,1,1]`, upsampler `[48,48,3,3]`, biases `[48]`; total **153,072**
  values = 306,144 stored bytes. Blob coverage is exact: 306,144 B data +
  64 B headers + alignment padding = 307,616 B file, tail fully consumed,
  no overlaps.
- Mapping MIL name → torch deploy key is 1:1 and complete (script fails on
  any unmapped tensor; none occurred). All seven packages verified to carry
  **identical tensor names, shapes, dtypes and raw bytes** (per-tensor
  SHA-256 compared across all 7 — layout/mapping identical, only the graph's
  input/output shapes differ).
- Recovered tensors widened FP16→FP32 (exact) load **strict** into deploy
  `NanoTrunk` (`tools/build_openvino.py` asserts strict load + 153,072
  params); sanity forward passes upstream's export gate (shape correct,
  std 56.8 ≥ 5). Tensor statistics are those of a trained net (weight
  σ 0.03–0.10, finite everywhere).
- Graph constants confirm the *255/clamp wrapper inside the shipped graph:
  mul by 0.00392156886 (1/255, FP32) → cast FP16 … mul by 255.0 → cast FP16
  → clip. Immediate scalars: LeakyReLU α=0.1, bilinear scale 2.0/2.0,
  align_corners=false, conv pads custom [1,1,1,1] (fusion valid).
- The original FP32 `.pt` checkpoint is **not** recovered and not needed:
  recovered values are the exact shipped FP16 numbers. Residual unknown:
  the FP32 originals' deviation from these FP16 values is bounded only by
  upstream's recorded export MAE ≈ 0.25/255.

Artifacts: `models/recovered/lucidnano_recovered.npz`,
`models/recovered/manifest.json` (per-tensor shape/dtype/offset/SHA-256),
`models/openvino/lucidnano_{7 shapes}_{fp32,fp16}.{xml,bin}` (built via
torch→ONNX opset 14→OpenVINO; FP32 IR saved with `compress_to_fp16=False`
— note `ov.save_model` defaults to FP16 compression and mutates the model;
the build converts twice to keep artifacts honest).

## 2. Numerical parity vs `ImageRange(trunk)` reference

Reference: torch FP32 `ImageRange(deploy trunk)` on recovered tensors.
Inputs: upstream's export vectors (`default_rng(120)` random uint8 per
shape). OpenVINO 2026.5.1, CPU plugin. Full data in
`results/phase1_openvino.json` (`tools/benchmark_openvino.py`).

| Shape | OV FP32 MAE (/255) | FP32 max | FP32 PSNR | OV FP16 MAE | FP16 max | FP16 PSNR |
|---|---|---|---|---|---|---|
| 256×144 | 2.37e-05 | 2.6e-04 | 138.20 dB | same | same | same |
| 320×180 | 2.38e-05 | 2.6e-04 | 138.21 dB | same | same | same |
| 432×240 | 2.38e-05 | 2.6e-04 | 138.17 dB | same | same | same |
| 480×270 | 2.39e-05 | 2.6e-04 | 138.17 dB | same | same | same |
| 640×360 | 2.40e-05 | 2.7e-04 | 138.12 dB | same | same | same |
| 864×480 | 2.40e-05 | 3.4e-04 | 138.14 dB | same | same | same |
| 1280×720 | 2.40e-05 | 3.2e-04 | 138.13 dB | same | same | same |

Exact per-shape values are in the JSON (e.g. 480×270 FP32 MAE 2.385e-05,
max 2.594e-04; 1280×720 max 3.204e-04).
Interpretation, stated plainly:

- **FP32 parity is at float-reassociation level** (max error < 0.0004/255).
  Well under the ≤2 gate and the <1 aim. **Verified.**
- **FP16 IR on the CPU plugin is numerically identical to FP32 here** —
  weights are the same FP16-origin values and the CPU plugin executes
  FP32 activations (forcing `INFERENCE_PRECISION_HINT=f16` changed nothing:
  MAE 2.40e-05). This does **not** measure GPU FP16 activation error.
- **Estimated GPU FP16 activation error** via a torch half-precision proxy
  (weights+activations FP16, 4 threads): 640×360 MAE **0.042/255**, max
  0.33, PSNR 73.2 dB; 256×144 MAE 0.042. Labelled *estimated* — different
  accumulation hardware/order than the OpenVINO GPU plugin. Even so, two
  orders below the gate; FP16 inference is not a quality risk on current
  evidence.

## 3. Resize / colour-conversion differences (documented filters, VT unverified)

Choices are recorded in `docs/colour-and-resize.md` (BT.709 limited matrix
on gamma-encoded values, 2×2 box chroma subsampling, nearest 2×2 chroma
upsampling for left siting, rint quantisation, bilinear align_corners=false
resizes). Measured with that chain at 640×360 (`benchmark_openvino.py`):

- NV12 roundtrip (RGB8→NV12→RGB float→model→RGB) vs direct-RGB reference:
  **MAE 2.41/255, max 29.9, PSNR 37.5 dB**. This delta is mostly inherent
  4:2:0 subsampling + 8-bit quantisation (upstream incurs the same class of
  loss through VT + BGRA8), **not** a Linux defect. The part attributable to
  *filter choice* (vs VT's unknown internals) is **unverified** — no Mac.
- Recorded deviation: Linux feeds float RGB directly (skips upstream's
  BGRA8 quantisation step).
- Rung resize was not exercised at exact-rung 640×360; the documented
  bilinear choice applies when source ≠ rung (Phase 4/5 verification).

## 4. Benchmarks — OpenVINO CPU (GPU unavailable, see §6)

Latency = `InferRequest.infer` (sync), warmup ≥1, samples 5–10, p50/p95 ms.
Reference for scale: upstream M4 Pro whole-call table is 2.9–21.0 ms
(whole pipeline, GPU) — not comparable to inference-only CPU numbers.

| Input | CPU FP32 p50 (p95) | CPU FP16 p50 (p95) |
|---|---|---|
| 256×144 | 11.0 (15.5) | 11.2 (13.4) |
| 320×180 | 16.3 (21.6) | 17.1 (23.1) |
| 432×240 | 30.0 (33.0) | 30.2 (32.7) |
| 480×270 | 38.2 (41.9) | 38.1 (41.0) |
| 640×360 | 70.8 (79.8) | 67.6 (76.8) |
| 864×480 | 128.1 (151.1) | 130.8 (133.7) |
| 1280×720 | 297.5 (323.5) | 287.4 (291.1) |

CPU-only implication (**estimated** for the full loop): with the 33.3 ms
calibration budget, CPU inference alone fits only ≤432×240 rungs; the real
engine loop adds conversions + post stages. GPU measurement is required
before any rung claims — blocked on the driver package in §7.

### 640×360 end-to-end (native loop only; browser transport excluded)

- Source: synthetic RGB8 640×360 (deterministic seed 7, `benchmark_openvino.py`).
  Selected rung: **640×360**. Actual model input: **640×360 RGB f32 [0,1]**
  produced by the documented NV12 roundtrip (no rung resize at exact size).
- Convert-in (numpy CPU): p50 **7.9 ms**. Inference (OV CPU, FP16 IR):
  p50 **68.6 ms** (p95 77.8). Convert-out at 1280×720 (numpy): p50 **28.8 ms**.
- Native-loop p50 sum: **105.3 ms** — a CPU/numpy proxy, **not** the final
  OpenCL loop (conversions will be GPU kernels, §5) and **not**
  capture-to-canvas (needs the Phase 2/3 engine; the upstream browser loop
  is unbuilt on Linux). Inference latency and end-to-end latency are
  reported separately above, per instructions.

## 5. OpenCL kernels (5 of 13 implemented; execution unverified)

`engine/shaders/`: `deband_plane.cl`, `motion_blocks.cl`, `taa_luma.cl`,
`detail_enhance_luma.cl`, `grade_luma.cl` (+ `plane.h`), faithful
translations of the Metal kernels (identical hash/LCG, search ranges,
clipping rules). All pass `clang -x cl -cl-std=CL1.2 -fsyntax-only`
per-file and concatenated. **Execution is unverified** — no OpenCL ICD is
installed on this machine. Recorded deviation: TAA history is FP32 buffers
(Metal: r16Float). Full 13-kernel inventory with parameters and host-side
behaviours: `docs/kernels-inventory.md`. Remaining 8 are inventoried, not
dropped.

## 6. WebGPU spike and the §3.2 decision gate

Spike (`tools/webgpu-spike/`, generated weights + testsrc video): full
deploy trunk as WGSL compute (unshuffle → 8 convs → fusion → shuffle+
bilinear base+clamp), `importExternalTexture` input, canvas present.

- **Correctness (verified):** headed Chrome 159, adapter **Intel
  gen-12lp (Iris Xe)**, `shader-f16` available. Static-pattern check vs
  torch reference: sampled MAE **0.235/255**, max 0.56 (FP32 accumulation +
  RGBA8 store). Headless Chrome only offers SwiftShader here — recorded,
  not used for timing.
- **Naive-spike latency (verified measurement, unrepresentative design):**
  capture→submitted-done p50 **471 ms**, p95 529 ms; 16 frames processed,
  31 dropped, in 8 s at 640×360. This implementation is deliberately
  unoptimised (1D dispatch, per-thread div/mod, FP32 storage, no tiling,
  f32 instead of f16) — roughly 2% of peak. `isZeroCopy` was not exposed
  on this Chrome/Linux build (**unknown**).
- **Gate verdict: inconclusive at Phase 1.** Per your condition, no
  architecture replacement based on inference-only FPS. A fair
  browser-to-browser comparison needs (a) an optimised WGSL trunk,
  (b) OpenVINO GPU numbers (driver absent, §7), and (c) the Phase 2/3
  engine for the native browser loop. The §3.1 primary (OpenVINO+OpenCL)
  proceeds; the gate re-runs at Phase 3 with complete loops both sides.

## 7. System packages requested for approval (NOT installed)

Needed to unblock OpenVINO GPU benchmarking and OpenCL kernel execution.
Read-only `apt-cache` facts (Ubuntu 26.04):

| Package | Candidate | Why |
|---|---|---|
| `intel-opencl-icd` | 26.05.37020.3-1 | Intel Neo OpenCL driver for Iris Xe. Provides the OpenCL device OpenVINO's GPU plugin enumerates (currently `[GPU]` fails: *"no supported devices found"*) and runs our OpenCL kernels. Deps (auto): `libigdgmm12` 22.9.0, `libigc2`/`libigdfcl2` 2.28.4; `ocl-icd-libopencl1` already installed. |
| `clinfo` | 3.0.25.02.14 | OpenCL device/driver diagnostics for the record (§5 of brief). |

`intel-level-zero-gpu` has **no candidate** in Ubuntu 26.04 repos and is not
needed (Level Zero loader `libze1` already installed; OpenVINO GPU uses
OpenCL here). Later phases will separately request `libgtk-4-dev` /
`libadwaita-1-dev` (Phase 6 UI) — not Phase 1 scope.

**Ask:** approve `sudo apt-get install -y intel-opencl-icd clinfo`
(+ automatic deps) so Phase 2 can benchmark OpenVINO GPU vs CPU and execute
the OpenCL kernels. Until then GPU figures remain unmeasured (labelled).

## 8. Phase 1 exit criteria vs brief §10

| Criterion | Status |
|---|---|
| Weights recovered | **Done, verified** — exact FP16 tensors, layout/mapping/all-7 verified (§1) |
| Parity numbers | **Done** — FP32 ≈ exact (MAE 2.4e-05); FP16-on-CPU identical by execution mode; GPU FP16 estimated via proxy (§2) |
| Benchmark table | **Partial** — CPU complete; GPU blocked on §7 approval |
| WebGPU gate | **Inconclusive by design** — spike correct on Iris Xe; complete-loop comparison deferred to Phase 3 (§6) |
| Kernels | 5/13 implemented + syntax-verified; execution unverified (§5) |

**Limitations:** no Mac (all VT comparisons unverified); no OpenCL ICD
(GPU inference + kernel execution unmeasured); CPU timings are this
machine's with default thread settings; WebGPU spike is unoptimised by
design. **Next step:** your §7 approval, then Phase 2 (engine + bridge
with the unmodified extension). Pausing here per phase-gate rule.

---

## Addendum (2026-12-23, later same day) — GPU verification after approved install

Owner approved and personally ran
`sudo apt-get install -y --no-install-recommends intel-opencl-icd clinfo`
(intel-opencl-icd 26.05.37020.3-1, clinfo 3.0.25.02.14; required deps only,
no legacy package, no upgrades/removals — dry-run verified before, dpkg
verified after). No further packages installed; no architecture change.

1. **`clinfo` (verified):** platform Intel(R) OpenCL Graphics, OpenCL 3.0;
   device `Intel(R) UHD Graphics`, type GPU, **80 compute units @ 1200 MHz**
   (Alder Lake GT2 = Iris Xe class in the i5-1235U), NEO driver
   26.05.037020, 6.55 GiB global memory, USM + SVM(fine) + subgroups +
   fp16 extensions present. RAM channel configuration still **unknown**
   (dmidecode needs root; not requested/run).
2. **OpenVINO enumeration (verified):** `available_devices == ['CPU',
   'GPU']`, GPU = `Intel(R) UHD Graphics (iGPU)`, OpenVINO 2026.5.1.
3. **640×360 GPU vs CPU** (`tools/benchmark_gpu640.py`,
   `results/phase1_gpu640.json`; sync infer, warmup 5, 30 samples;
   input = upstream rng(120) vector, parity vs torch FP32 reference):

   | Config | MAE /255 | Max | PSNR | p50 | p95 | Infer FPS |
   |---|---|---|---|---|---|---|
   | CPU FP32 | 0.00002 | 0.000 | 138.1 dB | 70.1 ms | 78.8 ms | 14.3 |
   | CPU FP16 | 0.00002 | 0.000 | 138.1 dB | 71.9 ms | 79.3 ms | 13.9 |
   | GPU FP32 IR (LATENCY) | 0.15952 | 1.880 | 61.8 dB | 37.6 ms | 38.4 ms | 26.6 |
   | GPU FP16 IR (LATENCY / 1-stream / default) | 0.15952 | 1.880 | 61.8 dB | 37.6–37.8 ms | ~38.3 ms | 26.5 |
   | GPU FP32 forced `INFERENCE_PRECISION_HINT=f32` | 0.00002 | 0.000 | ~138 dB | 46.9 ms | — | 21.3 |

   Findings: the GPU plugin executes both IRs in FP16 by default (identical
   outputs); forced-F32 is exact but slower. GPU FP16 error (MAE 0.16,
   max 1.88) is well under the ≤2 gate / <1 aim. **Inference at 640×360
   alone (37.6 ms) exceeds the 33.3 ms 30 fps budget** before conversions
   or pre/post stages — on this evidence the calibration would not admit
   the 640 rung at 30 fps with stock plugin configuration. This is a
   measurement, not an architecture change (none made); Phase 3 must
   revisit with RemoteContext/shared buffers, stream/precision tuning,
   and the full loop before any rung claims.
4. **OpenCL kernels executed** (`tools/test_kernels.py`, ctypes harness
   against libOpenCL, one NEO-compiled program per kernel file;
   `results/phase1_kernels.json`). Correctness at 128×96 (deband chroma at
   64×48), references = upstream Torch emulations / direct Metal
   translations (see script docstring):
   - `deband_plane` luma: MAE 8.1e-05, max 1 (99.99% exact); chroma: **exact**.
   - `motion_blocks` (policy 2): displacements 100% exact; confidence MAE
     2.8e-08, error MAE 2.9e-09.
   - `taa_luma`: **100% exact** vs Torch `native_stages.taa` (same field).
   - `detail_enhance_luma`: MAE 1.6e-04, max 1 (99.98% exact; ±1 = rounding ties).
   - `grade_luma`: **100% exact**.
   Performance (wall sync, median of 20): deband 640×360 **0.36 ms**,
   motion 640×360 **0.22 ms**, TAA 640×360 **0.58 ms**, detail 1280×720
   **0.65 ms**, grade 1280×720 **0.16 ms**. Default-path filters together
   ≈2 ms/frame — inference dominates the budget, filters do not.
