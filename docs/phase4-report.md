# Phase 4 report — remaining eight kernels + original Lucid processing-pipeline parity

Scope (approved): implement the eight remaining Metal kernels in OpenCL C;
verify each against the original reference (MAE / max / exact match, edge
cases, buffer formats, boundaries, synchronisation); integrate them into
the pipeline with the original ordering, activation conditions, temporal
history/reset behaviour and default-preset behaviour; keep developer
toggles behind `LUCID_DEBUG=1`; keep GPU-remote / GPU-host / CPU fallback
paths; measure kernel and combined pipeline latency vs Phase 3; track
parity gaps explicitly; report and stop before Phase 5.

**Headline:** all 13 kernels are now implemented and executed on the Iris
Xe via NEO OpenCL; seven of the eight new kernels match the Metal-transcribed
reference **exactly**, `cdef_filter` is within 1 LSB (≥98 % exact), and the
remaining deltas are float32 accumulation rounding. The default (Standard)
path is **performance-neutral vs Phase 3** (480×270: 30.5 FPS presented,
26.7 ms processing, 0 drops; 640×360: 20.9 FPS, 45.4 ms). CDEF + loop filter
enabled adds ~0.7 ms/frame at 480×270 (`pre` 1.31 → 2.04 ms) and still
presents 30.4 FPS. No admission/latency policy was weakened.

---

## 1. The eight implemented kernels

| # | Kernel | File | Phase | Activation | Order in preprocess |
|---|---|---|---|---|---|
| 6 | `measure_frame` | `engine/shaders/measure_frame.cl` | pre | **always** when `adaptive=1` (default) | first, before any pass |
| 7 | `deblock_luma` | `engine/shaders/deblock_luma.cl` | pre, luma | `runsBilateral = sourceDeblock>0 ‖ presharpen>0 ‖ (temporal>0 && !stageTaa)` — off in all presets (Standard: sourceDeblock 0, presharpen 0, stageTaa 1) | after deband, before TAA |
| 8 | `loop_filter_luma` | `engine/shaders/loop_filter_luma.cl` | pre, luma | `stageLoopFilter` (default 0) | first pass(es): vertical=1 then vertical=0 |
| 9 | `cdef_direction` | `engine/shaders/cdef_direction.cl` | pre | `stageCdef` (default 0) | followed by `cdef_filter` (same src) |
| 10 | `cdef_filter` | `engine/shaders/cdef_filter.cl` | pre | `stageCdef` (default 0) | after `cdef_direction` |
| 11 | `grade_chroma` | `engine/shaders/grade_chroma.cl` | post, chroma | `|saturation−1|>0.001 && !stageOklab` | after grade_luma |
| 12 | `oklab_chroma` | `engine/shaders/oklab_chroma.cl` | post, chroma | `|saturation−1|>0.001 && stageOklab` (stageOklab=1 default; skipped at saturation 1 → Standard) | after grade_luma |
| 13 | `apply_luma_gain` | `engine/shaders/apply_luma_gain.cl` | post, luma | follows `oklab_chroma` | after oklab_chroma, before readback |

Upstream pass order preserved exactly: `measure_frame` → `loop_filter_luma`
(v,h) → `cdef_direction` + `cdef_filter` → `deband_plane` → `deblock_luma`
→ `motion_blocks` + `taa_luma`; post chain `detail_enhance_luma` →
`grade_luma` → chroma (`oklab_chroma` + `apply_luma_gain` | `grade_chroma`
| copy). Ping-pong: intermediate passes write `yPassA`/`yPassB`
alternating (`scratch[index % 2]`), the last pass writes `yClean`
(upstream `outLuma`). The TAA and deblock_luma passes share one history
pair (`hist[2]`), read `hist[historyIndex]`, write `hist[1−historyIndex]`,
flipped once per preprocess; `historyValid = stageTaa || runsBilateral`
(upstream line 1358). `frameIndex_` increments once per preprocess
(deband `frame`, grain phase). Added helpers in `plane.h`: `lx_sign`,
`lx_smoothstep`.

## 2. Reference correctness / parity results

No upstream Torch emulation exists for these eight stages; `tools/test_phase4_kernels.py`
transcribes the Metal shader text directly into numpy references (same
formulas, same constants, same float32 round-trip where thresholds matter).
Sizes: 128×96 and 80×60 (odd-ish and non-multiple-of-8 dimensions).
`results/phase4_kernels.json`.

| Kernel | MAE (255) | Max | Exact | Notes |
|---|---|---|---|---|
| `measure_frame` | — | — | **true** | stats `[168864, 63566, 521, 192]` (128×96), `[61057, 22587, 196, 70]` (80×60) — bit-identical |
| `deblock_luma` | 0.0 | 0 | 100 % | adaptive + temporal + presharpen; history max diff 1.2e-7 |
| `loop_filter_luma` | 0.0 | 0 | 100 % | both passes (v then h), q=32 anchor (α32,β9,tc2); reference emulates Metal float32 `v/255*255` round-trip |
| `cdef_direction` | — | — | direction 100 % | variance max 0.05, MAE 0.004 (float32 on values up to ~1e6) |
| `cdef_filter` | 0.013–0.018 | 1 | 98.2–98.7 % | 100 % within 1 LSB |
| `grade_chroma` | 0.0 | 0 | 100 % | saturation 1.4 |
| `oklab_chroma` | 0.0 | 0 | 100 % | chroma exact; luma gain map max 1.0e-5, MAE 3.8e-7 |
| `apply_luma_gain` | 0.0 | 0 | 100 % | |

**Composed pass-order check**: `loop(v,h) → cdef → deband → bilateral → taa`
(TAA valid=0 first frame) vs the reference chain — MAE 0.0098/255, max 1,
99.0 % exact, 100 % within 1. Confirms ordering + ping-pong composition.

**Existing five (re-run, `tools/test_kernels.py`, unchanged):** deband luma
MAE 8.1e-5 (max 1), chroma exact, motion displacements 100 % exact, TAA
100 % exact, detail MAE 1.6e-4 (max 1), grade exact.

**Edge cases / boundaries / sync:** odd and non-8-multiple dimensions
(80×60, 128×96; chroma plane odd round-up); boundary clamps in the loop
filter (`b<3 || b+2>=limit` → copy), cdef (taps clamped), deband (guard).
Each kernel dispatch is synchronous (`clFinish`), so pass-to-pass ordering
is guaranteed; ping-pong buffer aliasing is safe because a scratch buffer is
only reused after its previous content is no longer read (upstream
`index % 2` scheme). `measure_frame` stats buffer is zeroed before dispatch
(atomic uint accumulation).

## 3. Full pipeline integration & regression results

- `engine/src/pipeline.cpp`: `initKernels` loads all **13** kernels (a
  missing one disables detail stages and logs, as before). `preprocess()`
  rewritten to the upstream ordered pass list with ping-pong; `process()`
  post block gained the chroma path (oklab + apply_luma_gain / grade_chroma)
  and the readback of the chroma scratch.
- The Phase 2/3 "not yet implemented (Phase 4 inventory)" and "grade_chroma/
  oklab stages land in Phase 4" warnings are **removed** — the stages now run.
- `LUCID_PROFILE` profiling is now gated behind `debugLogging()`
  (`LUCID_DEBUG=1`), developer toggles stay behind `LUCID_DEBUG`.
- GPU-remote / GPU-host / CPU fallback paths untouched (Phase 3); the
  preprocess fallback semantics unchanged: preprocess failure ⇒ uncleaned
  frame, post failure ⇒ reconstructed frame; neither drops the frame.
- `pipeline.hpp`: new `Stage` buffers (`yPassA`, `yPassB`, `directions`,
  `postUV1`, `postUV2`, `gainMap`, `gainOut`) allocated in `ensureStage`
  (output-sized; `gainMap` at output chroma resolution).
- `tests/phase4_pipeline.py`: through the real engine (synthetic WS client,
  480×270, blocky pattern, 2 frames per config): every config ran with no
  engine warning ("pipeline error"/"failed"), returned LUCE packets and
  differed from Standard exactly where the stage should act (see §4 table).

Regression suite re-run after Phase 4 changes:
- `tests/phase2_integration.py` — **OVERALL: PASS** (11/11).
- `tests/extension_test.mjs` — **PASS** (unmodified extension, surface iframe,
  frames sent; screenshot `results/phase2_extension.png`).
- `tools/test_kernels.py` — unchanged parity (above).
- `tools/test_convert_kernels.py` — unchanged (Phase 3 conversion kernels).
- `tools/test_phase4_kernels.py` — new parity harness (above).

## 4. Standard preset and conditional-path verification

`tests/phase4_pipeline.py` (delta vs Standard, frame 0 / frame 1, y/uv MAE):

| Config | How enabled | Frame 0 y / uv | Frame 1 y / uv |
|---|---|---|---|
| `no_taa` | `LUCID_STAGETAA=0` | 0 / 0 | 37.25 / 0.62 |
| `cdef` | `LUCID_STAGECDEF=1` | 2.35 / 0.24 | 1.87 / 0.21 |
| `loop` | `LUCID_STAGELOOPFILTER=1` | 2.94 / 0.25 | 2.50 / 0.23 |
| `bilateral` | `LUCID_STAGETAA=0` + tuning `sourceDeblock=0.035, temporal=0` | 4.16 / 0.29 | 1.33 / 0.10 |
| `presharpen` | `LUCID_STAGETAA=0` + tuning `presharpen=0.35` | 1.98 / 0.15 | 2.79 / 0.20 |
| `oklab` | tuning `saturation=1.4` | 0 / 0.044 | 0 / 0.016 |
| `grade_chroma` | `LUCID_STAGEOKLAB=0` + tuning `saturation=1.4` | 0 / 0.133 | 0 / 0.087 |
| `clean` | `LUCID_STRENGTH=off` | 6.65 / 0 | 5.97 / 0 |
| `all_stages` | cdef+loop env, tuning `sourceDeblock=0.035, saturation=1.4` | 4.79 / 0.36 | 2.79 / 0.25 |

Notes:
- `no_taa` frame 0 is identical to Standard (TAA `valid=0` first frame →
  passes centre, upstream behaviour); frame 1 differs strongly (TAA
  accumulation). Same for `bilateral`/`presharpen` where history only
  becomes valid on frame 1.
- `Tuning.apply(strength)` (upstream) resets saturation/sourceDeblock/micro
  after `Tuning.load()`, so slider values are applied post-startup via the
  bridge `control` tuning dict (the ControlPanel path) — same as upstream.
  Stage switches (stageCdef/stageLoopFilter/stageTaa) survive `apply()` and
  can be set via env or tuning.
- `adaptive` deblock: a smooth gradient frame has negative on-grid excess →
  `damage=0` → `deblock_luma` correctly a no-op (tested); the blocky frame
  has excess ≈ 9 → damage clamps to 2 → active.
- Standard preset on a fresh engine with a static gradient gives
  `deblock_luma` no-op; on moving frames TAA is the only active temporal
  stage (as upstream).

## 5. Performance (before → after, same machine)

Kernel-level (event/wall, Iris Xe; `results/phase4_kernels.json`):

| Kernel | Size | p50 ms |
|---|---|---|
| `measure_frame` | 640×360 | 0.34 |
| `deblock_luma` | 640×360 | 0.86 |
| `loop_filter_luma` | 640×360 (one pass) | 0.17 |
| `cdef_direction` | 640×360 | 0.24 |
| `cdef_filter` | 640×360 | 0.29 |
| `grade_chroma` | 640×360 chroma | 0.07 |
| `oklab_chroma` | 640×360 c | 0.30 |
| `apply_luma_gain` | 640×360 | 0.09 |
| `oklab_chroma` | 1280×720 | 1.01 |
| `apply_luma_gain` | 1280×720 | 0.19 |
| `grade_chroma` | 1280×720 | 0.08 |

Complete browser-to-browser loop (same harness as Phase 3, unmodified
extension, headed Chrome 159):

| 480×270 (calibrated) | Phase 3 | Phase 4 (Standard) |
|---|---|---|
| Presented FPS | 30.5 | 30.5 |
| Presentation P50 / P95 | 50.8 / 62.9 ms | 50.6 / 56.9 ms |
| Engine processing | 26.9 ms | 26.7 ms |
| `pre` P50 | 1.19 ms | 1.31 ms (+ `measure_frame` 0.34) |
| Drops/s | 0 | 0 |
| Engine CPU / RSS | 94 % / 200 MB | 93 % / 200 MB |

| 640×360 (bootstrap admission, `LUCID_EPHEMERAL=1`) | Phase 3 | Phase 4 (Standard) |
|---|---|---|
| Presented FPS | 20.9 | 20.9 |
| Presentation P50 / P95 | 84.4 / 101.9 ms | 80.5 / 101.7 ms |
| Engine processing | 45.2 ms | 45.4 ms |
| Drops/s | 0 | 0 |

| 480×270, CDEF + loop filter enabled (`LUCID_TUNING` file) | Standard | +cdef+loop |
|---|---|---|
| Presented FPS | 30.5 | 30.4 |
| Engine processing | 26.7 ms | 28.0 ms |
| `pre` P50 | 1.31 ms | 2.04 ms |

(With a `LUCID_TUNING` file the preset `apply(Standard)` resets
`sourceDeblock`/`saturation` to 0/1 — upstream behaviour — so this row
exercises measure_frame + deband + TAA + CDEF + loop filter; the bilateral
and Oklab paths are exercised via the bridge tuning dict in §4.)

**Not claimed:** 640×360 does not reach 30 FPS; the persisted calibration
still declines 640×360 (measured 36.5 ms > 33.3 ms budget) — unchanged
policy, not weakened. 1280×720 is still not presented (surface.js 150 ms
guard). No latency or admission policy was changed in Phase 4.

## 6. Updated kernel inventory and parity-gap list

- `docs/kernels-inventory.md` — all 13 implemented, per-kernel parity,
  latencies, pass order, host behaviours, Phase 4 conditional-path table.
- `docs/parity-gaps.md` — new: explicit gaps G1–G16 (screen-capture
  fallback deferred, VideoToolbox parity unverified, USM unavailable,
  readback remains, 640×360 admission declined, 1280×720 not presented,
  naive WebGPU comparison, FP32 history deviation, flipCycle, shooter, no
  UI, venv bundle, sourceRect, stageSiting, default-off stages, no
  upstream Torch ref for the eight).

Nothing unverified is marked complete.

## 7. Files changed (Phase 4)

New:
- `engine/shaders/measure_frame.cl`
- `engine/shaders/deblock_luma.cl`
- `engine/shaders/loop_filter_luma.cl`
- `engine/shaders/cdef_direction.cl`
- `engine/shaders/cdef_filter.cl`
- `engine/shaders/grade_chroma.cl`
- `engine/shaders/oklab_chroma.cl`
- `engine/shaders/apply_luma_gain.cl`
- `tools/test_phase4_kernels.py`
- `tests/phase4_pipeline.py`
- `docs/parity-gaps.md`
- `results/phase4_kernels.json`, `results/phase4_pipeline.json`

Modified:
- `engine/shaders/plane.h` — `lx_sign`, `lx_smoothstep` helpers.
- `engine/src/pipeline.hpp` — `Stage` buffers for the new stages.
- `engine/src/pipeline.cpp` — load 13 kernels; ordered pass list with
  ping-pong, measure_frame, loop filter anchors, cdef, bilateral, TAA;
  history bookkeeping; post chroma path (oklab + apply_luma_gain /
  grade_chroma); removed the Phase 4 placeholder warnings; `LUCID_PROFILE`
  gated behind `LUCID_DEBUG`.
- `docs/kernels-inventory.md` — full rewrite to Phase 4 state.
- `results/phase1_kernels.json` — re-generated by the Phase 1 harness re-run
  (values unchanged).
- `results/phase2_integration.json`, `results/phase2_extension.png` — re-run.
- `results/phase3_browser_phase4_480.json`, `results/phase3_browser_phase4_640.json`,
  `results/phase3_browser_phase4all_480.json` — Phase 4 browser benchmarks.

Unchanged: `upstream/` (git clean at pinned commit), Phase 1/2/3 results,
the colour/resize kernels, admission and latency policies.

## 8. Exit criteria

| Criterion | Status |
|---|---|
| All 8 kernels implemented in OpenCL C, exact algorithms, no simplification | **Done** (§1, §2) |
| Correctness/parity per kernel (MAE/max/exact), edge cases, boundaries, sync | **Done** (§2; 7 exact, cdef_filter ≤1 LSB; chain check) |
| Full pipeline integration: ordering, conditions, history/reset, Standard preset | **Done** (§3, §4, results) |
| Developer toggles behind `LUCID_DEBUG=1`; fallbacks intact | **Done** (§3) |
| Performance: kernel + combined latency, vs Phase 3, P50/P95/FPS/drops/CPU/mem | **Done** (§5) |
| Parity gaps tracked explicitly | **Done** (§6, `docs/parity-gaps.md`) |
| Safety/scope: no sudo, no unrelated refactor, upstream clean, no commits | **Done** |

**Stopping at Phase 4 exit for approval — not starting Phase 5 or 6.**
