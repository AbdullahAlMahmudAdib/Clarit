# Benchmark and regression evidence — Clarit 1.0.2-1

All numbers below are actual measurements from the working workspace on the
tested machine (Ubuntu 26.04.1, i5-1235U, Intel UHD Graphics, 7.6 GiB RAM).
The browser sessions used Chrome 159 via the documented headless PATH shim
(headed Chrome was occluded on the user's Wayland workspace, which throttles
the extension's visibility gate); the engine path and E2E assertions are
unchanged. RAM was checked before each expensive step and tests were run
sequentially; no test thresholds or admission limits were weakened.

## Final post-fix regression suite (F-01/F-02 included)

Run after the F-01/F-02 lifecycle fixes, before the binary rename
(`lucid-engine`/`lucid-ui` → `clarit-engine`/`clarit-ui`), which changed only
names/log strings, not engine logic:

| Test | Command | Result |
|---|---|---|
| Build | `cmake --build build -j2` | PASS |
| D-Bus lifecycle | `timeout 30s dbus-run-session -- ./build/lucid-dbus-lifecycle-test` ×3 | PASS 3/3 |
| E2E 480×270 | `PATH="/tmp/opencode/chrome-shim:$PATH" node tests/extension_test.mjs 480 35` | PASS (25 checks) |
| E2E 640×360 calibrated | `PATH="/tmp/opencode/chrome-shim:$PATH" node tests/extension_test.mjs 640 35` | PASS (25 checks) |
| Browser benchmark 640 calibrated | `python3 tests/bench_browser.py --res 640 --mode calibrated --seconds 15 --label phase6regression` | PASS, 0 drops |
| Branded E2E 640 calibrated | `CLARIT_EXTENSION_DIR=<unzipped release> CLARIT_EXPECTED_EXTENSION_ID=... node tests/extension_test.mjs 640 35` | PASS, 25/25 checks after branding |
| Phase 4 pipeline | `.venv/bin/python tests/phase4_pipeline.py` | PASS, all 10 configurations |
| Phase 5 capture | `.venv/bin/python tests/phase5_capture.py` | PASS 37/37 |
| Conversion kernels | `python3 tools/test_convert_kernels.py` | PASS, MAE 0 on 16-bit paths |

### E2E metrics

- **480×270** (`results/phase55_e2e.json` was later overwritten by the 640
  run; values recorded from the run output): presentedFPS
  **17.983466324763405**, processing **72.89007528903575 ms**, presentation
  p50 **33.099853515625 ms**, bridge offered/delivered **22/22**, dropped
  **0**, canvas **960×540** hash 474869, screenshot 495,481 bytes.
- **640×360 calibrated** (`results/phase55_e2e.json`): ok=true, presentedFPS
  **17.881815114147642**, processingMilliseconds **120.31440722911499**,
  stats `18 fps presented · 90 ms p95`, bridge offered/delivered **21/21**,
  dropped **0**, unmatched **0**, canvas **1280×720** hash 471262, screenshot
  496,709 bytes; compiled kernel
  `lucidnano_640x360 (fp16) on GPU [remote] [pre-unshuffle]`.
- Both runs: 25 checks passed, including delivery ≥10 fps, zero unexpected
  frame drops, changing canvas hash, `enhancing=true`.
- **Branded release validation (Clarit Companion ZIP unpacked to a temp dir,
  `clarit-engine`):** PASS, `ok=true`, 25/25 checks, extension ID
  `pcmmpaabcgobcdggljkgginfembiojnc` (path-derived for the unpacked release
  copy), presentedFPS **17.30045190222073**, processingMilliseconds
  **113.78742212961836**, stats `17 fps presented · 84 ms p95`, bridge
  offered/delivered **22/22**, dropped **0**, unmatched **0**, canvas
  **1280×720** hash 471102, screenshot 499,874 bytes; engine log shows
  `clarit-engine ready` and `compiled lucidnano_640x360 (fp16) on GPU
  [remote] [pre-unshuffle]`. (This run overwrote `results/phase55_e2e.json`
  and `results/phase2_extension.png`; the pre-branding regression JSON is
  preserved at `/tmp/opencode/phase55_e2e.regression.json` during release
  validation.)

### Browser benchmark (640×360 calibrated, 15 s, 0 drops all runs)

| Run | Panel | Presented fps (median) | Processing ms (median) | p50 / p95 ms | Infer EMA | Delivered fps | Dropped/s |
|---|---|---|---|---|---|---|---|
| `phase6closed` (pre-F-01/F-02) | closed | 31.388814795755042 | 23.622747350964094 | 52.40 / 63.70 | 19.33 ms | 30.7778 | 0.0 |
| `phase6open` (pre-F-01/F-02) | open | 30.95938578753494 | 23.84761429919838 | 49.80 / 62.90 | 22.84 ms | 30.0 | 0.0 |
| `phase6regression` (post-fix) | closed | 30.982222369821972 | 24.039627488208662 | 53.40 / 66.40 | 19.84 ms | 30.4444 | 0.0 |

Stage profile from the post-fix regression run (EMA ms): preprocess 2.2,
convert_in 0.44, infer 19.84, convert_out 0.87, post 1.68, send_pack 0.45.
Content stats: sent_fps_median 32, cb_median 31, inflight_median 1,
copy_ms_median 0.4. Panel-open cost versus closed was within noise (~1%).

### Pipeline, capture and kernel metrics

- **Phase 4 pipeline**: all 10 configurations (`standard`, `no_taa`, `cdef`,
  `loop`, `bilateral`, `presharpen`, `oklab`, `grade_chroma`, `clean`,
  `all_stages`) passed; frame checksums 64,017,900–64,739,719; full output in
  `results/phase4_pipeline.json`. Difference from standard (frame 1): no_taa
  y_mae 37.2484, cdef 1.8651, loop 2.4992, bilateral 1.3283, presharpen
  2.7860, clean 5.9741, all_stages 2.7929.
- **Phase 5 capture**: 37/37 checks passed; overlay 800×450 at (560,347),
  override-redirect, followed to (530,312); overlay pixels samples 1125,
  mean 127.1424, std 86.3184, colors 18; pipeline output 1280×720 at 24.96
  fps / 32.36 ms processing. Results `results/phase5_capture.json`.
- **Conversion kernels**: `nv12_to_rgb` MAE 4.7e-6/4.7e-6 (128×96 / 127×63),
  `pre_unshuffle` RGB MAE 4.7e-6, `resize_rgb` MAE 8.62e-4 (max 0.0090),
  `rgb_to_nv12` Y/UV MAE 0.0000 at both sizes. Bench timings:
  nv12_to_rgb 0.348 ms, pre_unshuffle 0.466 ms, resize 0.420 ms,
  rgb_to_nv12 0.545 ms. Results `results/phase3_convert.json`.

### Memory pressure during regression

Before expensive steps, `free -m`/PSI were checked: memory available was about
2.2–2.4 GiB with ~3.8–3.9 GiB of 4 GiB swap used and memory PSI average
0.00–0.02; all steps completed without OOM or memory-related failures.

## Phase 7 final release verification (Clarit 1.0.2-1)

Run after the Phase 7 F-03/F-05/F-06 fixes, with isolated XDG config/state,
`build/clarit-engine` (final source state) and the packaged extension ZIP
unpacked to `/tmp/opencode/phase7-ext/clarit-companion`. No thresholds or
assertions were changed.

### Branded packaged extension E2E (39 checks each, extended)

| Media | Checks | Engine presentedFPS | Processing | Stats line | Canvas | Canvas hash | Screenshot |
|---|---|---|---|---|---|---|---|
| 480×270 | **39/39 PASS** | 18.83633352786342 | 30.595414422169988 ms | `19 fps presented · 36 ms p95` | 960×540 | 474731 | `results/phase7/e2e_480_final.png` (512,075 B) |
| 640×360 calibrated | **39/39 PASS** | 16.584377877773687 | 69.1798463114459 ms | `17 fps presented · 68 ms p95` | 1280×720 | 470994 | `results/phase7/e2e_640_final.png` (488,411 B) |

Both runs verified: extension loaded from ZIP, valid-token handshake,
invalid-token rejection, session admission naming source size, frame format
matching source size, canvas output hash changing, hold-to-compare hiding
canvas+iframe and restoring enhancement, paused seek updating surface,
playback resuming with presented FPS >= 10, and zero unexpected frame drops
(tail counters offered/delivered 16/16 at 480; 11/10 with in-flight at 640,
dropped 0 in all checks; final compare/pause/seek delivery 17/17 and 30/30,
dropped 0). Raw results: `results/phase7/e2e_{480,640}_final.json` and console
logs `results/phase7/e2e_{480,640}_final_console.log`.

### Browser benchmark (calibrated, 15 s, final source state)

| Media | Presented FPS (median) | Processing ms (median) | Presentation p50/p95/p99 ms | Bridge offered/delivered fps | Dropped/s | Stage infer p50/p95 ms |
|---|---|---|---|---|---|---|
| 480×270 | 31.760193956804876 | 13.72803393318426 | 31.20 / 36.50 / 37.00 | 31.11 / 31.11 | 0.0 | 10.62 / 10.83 |
| 640×360 | 30.914346485793512 | 24.254726461973192 | 47.30 / 64.50 / 71.30 | 30.56 / 30.56 | 0.0 | 19.23 / 22.19 |

Resources (median): 480×270 engine CPU 56.7% of one core, Chrome 82.6%,
RSS 184.5 / 2361.7 MB; 640×360 engine CPU 98.2%, Chrome 101.2%, RSS 184.6 /
2313.0 MB. Content stats: sent_fps 32, copy median 0.3–0.4 ms, inflight 1.
Outputs: `results/phase3_browser_phase7final_{480,640}.json` and
`results/phase7/bench_{480,640}_final.log`.

### Phase 7 supporting regression evidence

- D-Bus lifecycle incl. integer tuning regression: PASS 3/3 consecutive runs
  (`dbus-run-session -- ./build/clarit-dbus-lifecycle-test`).
- Tray dbusmenu regression: PASS 31/31 (`python3 tests/tray_menu_test.py
  ./build/clarit-ui`, saved `results/phase7/tray_menu_final.log`).
- Phase 5 capture after overlay XSync fix: PASS 37/37
  (`results/phase7/capture_after_xsync.log`).
- Installed/build UI controls: AT-SPI structure, slider ranges/defaults,
  live slider tuning + persistence, Reset, developer stage toggle, compare
  hold, enable switch, launch-at-login enable/disable; summary
  `results/phase7/ui_checks.json`, screenshots `results/phase7/ui_panel.png`,
  `ui_paused.png`, `ui_debug.png`.
- Phase 4 pipeline (10/10 configurations) and conversion kernels passed in
  the prior regression suite (`docs/parity-gaps.md`); the final changes did
  not touch kernel/pipeline math.

### Final packaged artifact re-run (extracted final `.deb` tree)

After rebuilding the final package (including the F-03/F-05/F-06 fixes),
the extension E2E and browser benchmarks were repeated against the engine
extracted from `dist/clarit_1.0.2-1_amd64.deb` (`/tmp/opencode/final-deb-extract/usr/bin/clarit-engine`,
SHA-256 `f2c3a40f3cd0d2868211d50c1cf3058e68cf28d9208a978aee6c222fdc72b9c2`)
with the same packaged extension ZIP and unchanged tests. The earlier
build-engine E2E results are preserved as `e2e_*_final.json`; the packaged
run outputs are:

| Media | Checks | Engine presentedFPS | Processing / stats | Canvas hash | Bridge offered/delivered | Pause-seek delivery | Screenshot |
|---|---|---|---|---|---|---|---|
| 480×270 | **39/39 PASS** | 13.667338604773118 | 28.236875235456996 ms; `14 fps presented · 35 ms p95` | 960×540, 473588 | 21/21, dropped 0 | 31/31, dropped 0 | `results/phase7/e2e_480_pkg.png` (499,112 B) |
| 640×360 calibrated | **39/39 PASS** | 23.697908634680182 | 128.40800727 ms; `24 fps presented · 71 ms p95` | 1280×720, 471096 | 24/24, dropped 0 | 30/30, dropped 0 | `results/phase7/e2e_640_pkg.png` (492,767 B) |

Packaged-artifact browser benchmarks (calibrated, 15 s):

| Media | Presented FPS (median) | Processing ms (median) | Presentation p50/p95/p99 ms | Bridge offered/delivered fps | Dropped/s | Stage infer p50/p95 ms | Resources (engine/Chrome CPU %, RSS MB) |
|---|---|---|---|---|---|---|---|
| 480×270 | 31.99644948198678 | 13.57013791265657 | 34.20 / 36.90 / 38.10 | 31.44 / 31.44 | 0.0 | 10.55 / 10.96 | 58.2 / 77.6; 125.0 / 1920.4 |
| 640×360 | 30.989623124696696 | 24.09584179397372 | 54.20 / 72.10 / 75.50 | 30.00 / 30.00 | 0.0 | 23.11 / 23.84 | 104.1 / 118.7; 128.0 / 1708.3 |

Outputs: `results/phase7/e2e_{480,640}_pkg.json` (+ console/engine/chrome
logs and PNGs), `results/phase3_browser_phase7pkg_{480,640}.json`, and
`results/phase7/bench_{480,640}_pkg.log`.


### Final G14 implementation package re-run

After implementing G14 `stageSiting=0` centre chroma resampling for decoded
frames, the package was rebuilt and re-extracted. The engine binary changed to
`33a02cfb4b477781855769c9fcfab17a9e42ca84552613c6965eb50155d8ea2f`; the
unmodified-extended extension E2E and 15 s calibrated benchmarks were repeated
with the packaged extension ZIP. Pre-G14 package evidence is preserved under
`results/archive_phase7_pre_g14/`.

| Media | Checks | Engine presentedFPS | Processing / stats | Canvas hash | Bridge delivery | Pause-seek delivery | Screenshot |
|---|---|---|---|---|---|---|---|
| 480×270 | **39/39 PASS** | 13.865062823807895 | 20.194498568600583 ms; `14 fps presented · 36 ms p95` | 960×540, 475263 | 25/25, dropped 0 | 31/31, dropped 0 | `results/phase7/e2e_480_pkg.png` (500,362 B) |
| 640×360 calibrated | **39/39 PASS** | 15.955703759267816 | 74.04164502650883 ms; `16 fps presented · 74 ms p95` | 1280×720, 471166 | 22/22, dropped 0 | 23/23, dropped 0 | `results/phase7/e2e_640_pkg.png` (491,608 B) |

Final G14-package browser benchmarks (calibrated, 15 s):

| Media | Presented FPS median | Processing ms median | Presentation p50/p95/p99 ms | Bridge offered/delivered fps | Dropped/s | Stage infer p50/p95 ms | Resources (engine/Chrome CPU %, RSS MB) |
|---|---|---|---|---|---|---|---|
| 480×270 | 31.133140025915672 | 14.884803350730024 | 34.70 / 42.70 / 44.20 | 30.78 / 30.78 | 0.0 | 10.95 / 11.59 | 65.25 / 102.75; 121.13 / 1143.77 |
| 640×360 | 28.0354548388135 | 26.51611383628832 | 69.50 / 89.30 / 92.60 | 27.78 / 27.78 | 0.0 | 23.86 / 27.51 | 119.05 / 145.34; 128.90 / 2137.42 |

Outputs: `results/phase3_browser_phase7g14_{480,640}.json`,
`results/phase7/bench_{480,640}_g14.log`, and `results/phase7/e2e_*_pkg.*`.
Fallback-path E2E runs are summarized in `docs/hardware.md`
(`results/phase7/e2e_480_{cpu,remoteoff,gpuconvoff}.json`, all 39/39, 0 drops).
