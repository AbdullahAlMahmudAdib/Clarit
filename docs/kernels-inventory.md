# Image-pipeline kernel inventory — all 13 Metal kernels

Source of truth: `upstream/Lucid/Metal/DetailEnhancer.swift` (shader source
embedded lines 113–985; host dispatch in `preprocess`/`process`).
Pipeline order: **preprocess (source res) → learned upscale → detail process**.

Status: **all 13 implemented and executed on the Iris Xe via NEO OpenCL**
(Phase 1: five default-path kernels; Phase 4: the remaining eight).
Numeric references: `Tools/experiments/native_stages.py` +
`native_output_stages.py` for deband / motion / TAA / sharpen / grade; the
Phase 4 eight have no upstream Torch emulation, so
`tools/test_phase4_kernels.py` transcribes the Metal shader text directly
into numpy references. Upstream's Metal parity checker bounds stages at
1e-5 (TAA 2e-5) and its scope excludes NV12 conversion.

## Default-path five (implemented Phase 1, re-verified Phase 4)

| # | Kernel | Phase | Default (Standard preset) | OpenCL file |
|---|---|---|---|---|
| 1 | `deband_plane` | pre, luma then chroma planes | **on**: thr 0.008, radius 16, iter 2, guard 0.005; chroma thr×1.5/radius×0.5/guard×1.5. Guard: any immediate neighbour >guard ⇒ untouched. Hash constants identical to Metal. | `deband_plane.cl` |
| 2 | `motion_blocks` | pre setup for TAA | **on**: 8px blocks, centre+4, 5×5@step2 samples, pass1 radius8/step2 + pass2 radius1, regulariser 0.00015·d², stationary shortcut 6.5/255 (policy 2 also needs variation >16/255), policy default 2 (env `LUCID_TAA_MOTION_POLICY`) | `motion_blocks.cl` |
| 3 | `taa_luma` | pre, luma | **on**: feedback 0.50/0.45 (Tuning.taaFeedback), gamma 1.25, neighbourhood clip mean±γσ, motion-reprojected bilinear history, raw-difference confidence gate (smoothstep 8/255–24/255), keep=mix by (1−diff)². Resets: size change, ts gap ≤0 or >0.25s, stageTaa/stageMotion/temporal change, command failure. **Deviation:** history FP32 (Metal r16Float). | `taa_luma.cl` |
| 4 | `detail_enhance_luma` | post, luma | **on except Clean**: CAS lobe + fine/micro/mid bands, clamp to 3-scale neighbourhood range. Host scaling: radius 2 (learned), referenceRadius 4, gain ×1.5 on sharpness/fine/mid, lobe clamp [0.12,1]. Standard effective sharpness 1.125, fine/micro/mid/deblock 0, flat .004, edge .030 | `detail_enhance_luma.cl` |
| 5 | `grade_luma` | post, luma | **on except Clean**: 709 video-range black/white remap + smoothstep S-curve ×contrast; presets Clean 0/1/0, Subtle .02/.99/.10, Standard .02/.99/.20, Strong .03/.985/.30. Grain term implemented (shipping 0). Consumes `measure_frame` stats[1]/[3]/8192 when grain > 0 | `grade_luma.cl` |

Phase 4 re-run of `tools/test_kernels.py` (same references): deband luma
MAE 8.1e-5 (max 1), chroma exact, motion displacements exact, TAA exact,
detail MAE 1.6e-4 (max 1), grade exact — unchanged from Phase 1.

## Remaining eight (implemented Phase 4)

Parity results from `tools/test_phase4_kernels.py` (128×96 and 80×60;
`results/phase4_kernels.json`). All differences are float32 accumulation
rounding (the reference transcribes the Metal formulas in float64).

| # | Kernel | Phase | Activation / parameters | Parity vs Metal-transcribed reference | OpenCL file |
|---|---|---|---|---|---|
| 6 | `measure_frame` | pre | **dispatched by default** (`adaptive=1`), before any pass; stats buffer zeroed first. 4×4 sampling, on-grid (x%8==0‖y%8==0) vs off-grid second differences, atomic uint ×8192. Consumed by `deblock_luma` (adaptive damage) and `grade_luma` (grain, shipping 0). | **exact** on both sizes: stats `[168864, 63566, 521, 192]` (128×96) / `[61057, 22587, 196, 70]` (80×60) | `measure_frame.cl` |
| 7 | `deblock_luma` | pre, luma | `runsBilateral = sourceDeblock>0 ‖ presharpen>0 ‖ (temporal>0 && !stageTaa)`; off in all presets for Standard. 5×5 bilateral (range=sourceDeblock·damage, spatial=1.6, radius=preprocessRadius 1), adaptive damage from stats[0..3], presharpen 3×3 + clamp, temporal blend smoothstep(0.02,0.08) scaled by temporal (0 when stageTaa or history invalid). History = shared TAA history pair (FP32; Metal r16Float). | **exact** (MAE 0, max 0, 100 % exact) with adaptive + temporal + presharpen at both sizes; history error 1e-7 | `deblock_luma.cl` |
| 8 | `loop_filter_luma` | pre, luma | `stageLoopFilter` (off default). Two passes V then H. Host interpolates (α,β,tc0) at quantiser q (default 32) between H.264 Table 8-16/17 anchors (25:13,4,1) (32:32,9,2) (40:80,13,5) (50:255,18,15); boundary strength fixed 2; blind (no bitstream). | **exact** (MAE 0, max 0, 100 % exact) after both passes, both sizes (reference emulates Metal's float32 `v/255*255` round-trip) | `loop_filter_luma.cl` |
| 9 | `cdef_direction` | pre | `stageCdef` (off default). One thread per 8×8 block: 8-direction line variance, dav1d divisor table (840/420/280/210/168/140/120, full-length ×105), direction + `variance = max(cost[best]−cost[best^4],0)/1024`. Output `float2` per block (`(w+7)/8 × (h+7)/8`). | direction **100 % exact**; variance max 0.05 / MAE 0.004 on values up to ~1e6 (float32 accumulation) | `cdef_direction.cl` |
| 10 | `cdef_filter` | pre | `stageCdef`. primary 4, secondary 2, damping 4. 12 taps in 5×5 (4 along direction + 8 at ±45°), tap-clamped, result clamped to tap range; primary modulated by variance `(4+min(log2(var/64),12))/16`, zero for flat. | MAE 0.013–0.018, max 1 (1 LSB), ≥98 % exact, 100 % within 1 | `cdef_filter.cl` |
| 11 | `grade_chroma` | post, chroma | `|saturation−1| > 0.001 && !stageOklab`. `0.5 + (c−0.5)·saturation`, clamp [0,1], interleaved UV. | **exact** (MAE 0, max 0, 100 % exact) | `grade_chroma.cl` |
| 12 | `oklab_chroma` | post, chroma | `|saturation−1| > 0.001 && stageOklab` (stageOklab=1 default; skipped at saturation 1 → Standard). Params saturation, skinProtect=1. Chroma plane + graded luma → graded chroma + float luma-gain map (chroma res). Ottosson sRGB↔linear↔Oklab matrices, skin hue-protect band (hue 45°, 0.35 damp). | **exact** chroma (MAE 0, max 0); gain map max 1e-5, MAE 4e-7 | `oklab_chroma.cl` |
| 13 | `apply_luma_gain` | post, luma | follows `oklab_chroma` (plane 1 only): bilinear gain upsample (pixel-centre rule), video-range 16..235. | **exact** (MAE 0, max 0, 100 % exact) | `apply_luma_gain.cl` |

Composed pass-order check (`chain_loop_cdef_deband_bilateral_taa`, TAA
valid=0 first frame) — SQL sequential kernels vs the reference chain:
MAE 0.0098, max 1, 99.0 % exact, 100 % within 1.

### Kernel latencies (event-timed on Iris Xe; 640×360 source unless noted)

| Kernel | Size | p50 ms |
|---|---|---|
| `measure_frame` | 640×360 | 0.34 |
| `deblock_luma` | 640×360 | 0.87 |
| `loop_filter_luma` (one pass) | 640×360 | 0.17 |
| `cdef_direction` | 640×360 | 0.24 |
| `cdef_filter` | 640×360 | 0.29 |
| `grade_chroma` | 640×360 chroma | 0.06 |
| `oklab_chroma` | 640×360 c | 0.31 |
| `apply_luma_gain` | 640×360 | 0.09 |
| `oklab_chroma` | 1280×720 | 1.01 |
| `apply_luma_gain` | 1280×720 | 0.20 |

## Host-side behaviours the kernels depend on (ported in pipeline.cpp)

- Pass ping-pong: stages write alternate scratch buffers
  (`yPassA`/`yPassB`); **last pass writes the output buffer** (`yClean`);
  chroma planes blit-copied in pre unless deband.
- Pass order (upstream `passes`): `stageLoopFilter` (vertical=1, then 0) →
  `stageCdef` (direction then filter, both read the same src) →
  `stageDeband` → `runsBilateral` (deblock_luma) → `stageTaa` (motion_blocks
  seam on raw source, then taa_luma). `measure_frame` runs first, before
  any pass.
- `frameIndex` increments once per preprocess; deband `frame` param and
  grade noise phase derive from it (grain phase = `(frameIndex mod 64) ×
  0.61803398875` when grainPhase > 0 — shipping 0).
- Settings-change reset: `stageTaa`/`stageMotion`/`temporal` changes clear
  `historyValid` (Swift `didSet`); size change reallocates history/motion/
  rawHistory/scratch; sourceRect change clears (never fires for browser
  frames — pipeline passes `.zero`).
- History: one pair (`hist[2]`) shared by TAA and deblock_luma; read from
  `historyIndex`, write to `1 − historyIndex`; flipped once per preprocess;
  `historyValid = stageTaa || runsBilateral`.
- Post-chain order: detail_enhance_luma → grade_luma → chroma (oklab+gain |
  grade_chroma | copy). Clean preset: post chain entirely identity
  (`doesDetail` false) while pre deband+TAA still run.
- Error semantics: preprocess failure ⇒ uncleaned frame; process failure ⇒
  reconstructed frame; both logged, neither drops the frame.

## Phase 4 conditional-path verification (through the real engine)

`tests/phase4_pipeline.py` (synthetic WebSocket client, 480×270, blocky
pattern; `results/phase4_pipeline.json`): every path below ran with no
engine warning ("pipeline error"/"failed"), returned LUCE packets, and
differed from Standard exactly where the stage should act:

| Config | How enabled | Frame 0 y/uv MAE vs Standard | Frame 1 y/uv MAE |
|---|---|---|---|
| `no_taa` | `LUCID_STAGETAA=0` | 0 / 0 | 37.25 / 0.62 (TAA absent) |
| `cdef` | `LUCID_STAGECDEF=1` | 2.35 / 0.24 | 1.87 / 0.21 |
| `loop` | `LUCID_STAGELOOPFILTER=1` | 2.94 / 0.25 | 2.50 / 0.23 |
| `bilateral` | `LUCID_STAGETAA=0` + tuning sourceDeblock 0.035, temporal 0 | 4.16 / 0.29 | 1.33 / 0.10 |
| `presharpen` | `LUCID_STAGETAA=0` + tuning presharpen 0.35 | 1.98 / 0.15 | 2.79 / 0.20 |
| `oklab` | tuning saturation 1.4 | 0 / 0.044 | 0 / 0.016 |
| `grade_chroma` | `LUCID_STAGEOKLAB=0` + tuning saturation 1.4 | 0 / 0.133 | 0 / 0.087 |
| `clean` | `LUCID_STRENGTH=off` | 6.65 / 0 | 5.97 / 0 |
| `all_stages` | cdef+loop env, tuning sourceDeblock 0.035 + saturation 1.4 | 4.79 / 0.36 | 2.79 / 0.25 |

Note: `Tuning.apply(strength)` (upstream) resets saturation/sourceDeblock/
micro after `Tuning.load()`, so slider-style overrides are applied via the
bridge `control` tuning dict (the ControlPanel path) — same as upstream.
