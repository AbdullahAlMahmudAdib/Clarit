# Phase 5 / 5.5 report — parity audit, Linux screen-capture fallback, E2E and 640×360 optimisation

Date: 2026-12-23 / 2026-12-24. Upstream reference is
`braedonsaunders/lucid@3938a83cc79704b21451b451894c9883122ae27c`.
Phases 0–4 were approved and remain the baseline. This report closes Phase 5
and Phase 5.5 only; Phase 6 (GTK4 UI) has not started. The extension is
unmodified, there were no system installs or sudo, and only the approved
Phase 5 baseline commit (`ecd4834`) exists in the workspace repo.

## Outcome

Implemented and exercised the closest reliable fallback available here:
X11/XWayland window matching, XShm video-box capture, the existing OpenVINO +
OpenCL enhancement pipeline, and a click-through always-on-top X11 overlay.
The exact upstream 6-second zero-decoded-frame trigger is retained:
- For `frames=true, draws=true`, the session does not require a window match
  and ends with `"Browser cannot provide decoded frames"` if zero decoded
  frames arrive within 6 seconds.
- For `draws=false`, `Coordinator::startSession` matches the browser window at
  session start, prefers page-decoded frames for 6 seconds (presenting them
  in the overlay immediately if they arrive), and switches to XShm screen
  capture only after 6 seconds with zero decoded frames (`checkDecodeFallback`).
The unmodified extension's `draws` signal toggles presentation between page
LUCE and the overlay, and its existing `comparing` control hides the overlay.
`LUCID_SCREEN_CAPTURE=0` opts out.

This does **not** give overlay parity for Wayland-native windows. GNOME on this
host is Wayland; ordinary Chrome is Wayland-native and invisible to X11. The
screen-capture portal requires interactive selection and does not provide a
client positioning/stacking API for this overlay. We did not bypass permission
or install PipeWire development packages. The X11 backend works for X11 and
XWayland clients only, and cutouts, rounded corners, and overlay pacing
remain open gaps.

## Implementation

- `engine/src/capture.hpp` / `capture.cpp`: X11 window enumeration (including
  reparented client windows), Chrome/Chromium/Edge/Brave/Safari/Arc class
  matching, upstream exact-title/prefix/frame-distance selection, XShm capture,
  BGRA↔video-range BT.709 NV12, bilinear resize, override-redirect overlay,
  empty ShapeInput region, geometry follow, stale overlay hide after 400 ms,
  comparison hide, and X11 resource teardown.
- `engine/src/coordinator.cpp` / `.hpp`: preserve the upstream division between
  window-matched and page-decoded sessions; route decoded enhanced frames to
  LUCE when the page draws and to the overlay when it does not; keep capture
  fallback to the 6 s zero-decoded-frames trigger; maintain heartbeat/session
  teardown and window-loss handling. `evaluate()` now runs every 1 s so the
  existing 1.5 s missing-session grace expires without requiring a report.
- `engine/src/main.cpp`: add the optional X11 backend; send enhanced output to
  the overlay only while page rendering is false, otherwise preserve LUCE.
- `CMakeLists.txt`: optional pkg-config detection/link for the already present
  X11/Xext development files; build continues without X11.
- CPU conversion fallback fix: `LUCID_GPU_CONVERT=0` now uses a host-compiled
  OpenVINO request instead of trying host tensors on a RemoteContext-compiled
  model. `OvEngine::inferHost` selects a host compilation cache key while
  preserving the ordinary GPU-remote route. The option still does not claim a
  CPU inference device; use `LUCID_DEVICE=cpu` for that.
- Added `tests/x11_test_window.c` and `tests/phase5_capture.py`.

## G1–G16 status

| Gap | Phase 5.5 classification/status | Evidence / remaining work |
|---|---|---|
| G1 Screen-capture / overlay | **PARTIAL** — X11/XWayland synthetic path verified; native Wayland, cutouts, pacing, real-browser X11 capture E2E open | `results/phase5_capture.json`, 37/37 checks; decoded-source stale hide fixed and tested |
| G2 VideoToolbox colour/resize | **PARTIAL / Unverified vs VideoToolbox** (no macOS) | `docs/colour-and-resize.md`; non-709 primaries / linear transfer normalization not implemented |
| G3 USM shared allocations | **UNAVAILABLE** on this loader/driver | Phase 3 probe; RemoteContext sharing works; host-copy fallback retained |
| G4 Per-frame host readback | **PARTIAL** — Linux equivalent remains | WebSocket and X11 presentation require host-visible output |
| G5 33.3 ms calibrated admission | **VERIFIED** — 640×360 now admitted (22.74 ms); 864×480+ declined | No policy weakening; pre-unshuffle optimisation (`1.0.2+p5.5`) fits 640×360 under budget |
| G6 1280×720 page presentation | Existing extension 150 ms guard remains | 1280×720 whole-call 93.77 ms (still declined by 33.3 ms budget) |
| G7 WebGPU architecture | Naive spike remains non-competitive | f16 spike ~10× slower; no switch |
| G8 FP32 history | **PARTIAL** — recorded deviation retained | Metal history is r16Float |
| G9 `flipCycle` | **DEFERRED** — not implemented, default off | Existing warning remains |
| G10 comparison shooter | **DEFERRED** diagnostics tooling | Existing `LUCID_SHOOT` / debug gate remains |
| G11 UI | **DEFERRED** — Phase 6 not started | Engine remains headless; GTK4/libadwaita dev packages not installed |
| G12 OpenVINO venv dependency | **DEFERRED** — packaging Phase 8 | No packaging changes |
| G13 `sourceRect` reset | **PARTIAL** — browser path matches upstream; capture-follow rect reset not modeled | Browser frames pass `.zero` |
| G14 `stageSiting` | **PARTIAL** — `stageSiting=0` centre chroma resampling not implemented | Upstream `prepareSource` shifts chroma when `stageSiting=0`; default `1` unaffected |
| G15 default-off stages | **VERIFIED** for default paths and stage activation | Phase 4 conditional-path tests pass; `LUCID_TAA_MOTION_POLICY` implemented |
| G16 no Torch reference for Phase 4 kernels | **PARTIAL** — transcribed Metal reference retained | Exact/≤1 LSB results unchanged |

Full list and open gaps are tracked in `docs/parity-gaps.md`.

## Original-vs-Linux feature parity matrix

| Feature | Upstream behaviour | Linux Phase 5.5 result |
|---|---|---|
| Browser extension and bridge | Extension reports video/frames/draws; LUCF in, LUCE out | Unmodified extension + same protocol; E2E 480×270 and 640×360 real-browser runs pass |
| Page-decoded, page-drawn | Prefer decoded frames, return LUCE to page | Same for `frames=true, draws=true`; no window match needed |
| Page-decoded, not page-drawn | Overlay presents enhanced decoded frames | Same on X11 when browser window is matched; 400 ms stale-overlay hide now runs for decoded-source overlay via `monitorLoop`; hidden on `draws=true` |
| No decoded frames after 6 s | Wait 6 s then start capture on matched window | Matches upstream: matched `draws=false` sessions wait 6 s with zero decoded frames before starting XShm; unmatched page-decoded sessions end after 6 s |
| Capture pixels | ScreenCaptureKit window crop, NV12 | XShm client-window crop, BGRA conversion to NV12; ~30 Hz polling, no cursor/audio |
| Overlay | Borderless, follows window, controls/corner masking, paced presentation | Override-redirect, click-through, follows reported box, comparison hide, 400 ms stale hide; no native Wayland, cutout, rounded-corner masking, or presentation pacing |
| Permission | macOS Screen Recording permission | X11 access follows display permissions; no bypass. Wayland portal interactive path not implemented |
| Geometry | AppKit/CGWindow bounds and backing scale | X11 client/frame translation plus browser viewport geometry and dpr; tested at dpr=1; non-1 zoom/mixed-DPI geometry not proven |
| Colour/resize | VideoToolbox implementation | Documented deterministic BT.709 + bilinear equivalent; non-709 gamut, linear transfer, and `stageSiting=0` missing; VideoToolbox parity unverified |
| Tuning/status | Native UI and extension control/status | Engine control/status retained; no Phase 6 UI |

## Screen-capture investigation and evidence

Host was GNOME Wayland (`XDG_SESSION_TYPE=wayland`, `DISPLAY=:0`). Portal
ScreenCast v5 exists; non-interactive `CreateSession`/`SelectSources` succeed,
but `Start` waits for its picker and reports failure to associate the portal
parent. `/usr/include/pipewire-0.3` is absent. X11/Xext headers and libraries
are available. A real XWayland test window was enumerated, captured through
XShm, and overlaid; an X11 overlay does not sit above Wayland-native Chrome.
The test exercised input transparency, live nonuniform pixel output, exact
video-box placement, following, compare/uncompare, fallback timing, decoded
overlay mode, page-drawing transitions, no-match status, and teardown.

The X11 implementation currently captures pixels rendered inside the target
X client window. It does not capture occlusion-composited desktop pixels,
non-client browser chrome, native Wayland windows, or protected/secure
surfaces. It does not preserve page control cutouts or corner radius. These
are explicit platform/implementation differences, not hidden claims of
ScreenCaptureKit equivalence.

## Phase 5.5 additions and corrections

1. **Real-browser E2E repaired (`tests/extension_test.mjs`):** starts its own
   fixture HTTP server, `lucid-engine`, and headed Chrome; loads the
   unmodified extension via CDP `Extensions.loadUnpacked`; asserts each
   readiness step, surface canvas sizing/painting, and bridge presentation
   acks; cleans up owned processes; and updates `results/phase2_extension.png`
   only after every check passes (`results/phase55_e2e.json`).
2. **640×360 optimisation (fitting 33.3 ms without changing policy, model
   output, or filters):**
   - **Hardware findings:** Intel i5-1235U / UHD Graphics (80 EUs, 12.3.0),
     AC online, `powerprofilesctl` = `balanced`, CPU governor `powersave`,
     GPU clock ramps to `1200 MHz` under load (`gt_act_freq_mhz`),
     **single-channel memory** confirmed via `/sys/devices/system/edac/mc/`:
     `mc0/dimm0 = 8192 MiB Unbuffered-DDR4`, `mc1/size_mb = 0`.
   - **Per-layer profiling (`PERF_COUNT` on `lucidnano_640x360_fp16.xml`):**
     `/inner/feat_extract/rbr_reparam/Conv/WithoutBiases` took
     **18.3–22.2 ms** out of **36.2–37.6 ms** total inference (~50–58 %)
     because OpenVINO's in-graph `PixelUnshuffle(2)` (`Reshape`→`Transpose`→
     `Reshape`) fed the 12-channel first convolution in an unfavourable layout.
   - **OpenVINO properties tested:** `queue_throttle`, `queue_priority`,
     `host_task_priority`, `model_priority`, `execution_mode`,
     `enable_kernels_reuse`, `disable_winograd_convolution`, `cpu_pinning`,
     and `inference_precision=f16` stayed 35.7–39.8 ms; `execution_accuracy`
     and `inference_precision=f32` slowed inference to 44.8–48.3 ms.
   - **Fix (`pre_unshuffle.cl` + `tools/build_preunshuffle_ir.py` +
     `OvEngine::inferRemotePre`):** `pre_unshuffle.cl` computes the exact
     `nv12_to_rgb` values in `[1,3,H,W]` (feeding the in-graph bilinear
     baseline) and `[1,12,H/2,W/2]` (`PixelUnshuffle(2)` feeding `feat_extract`)
     in one pass on the shared OpenCL queue. Weights, ops, and outputs are
     unchanged: `mae=0.000000000, max=0.000000000` across all 7 shapes vs the
     standard FP16 IRs on GPU. Calibration signature bumped to `1.0.2+p5.5`.
   - **Before → after (`640×360`):**
     - Calibrated whole-call cost: **36.50 ms → 22.74 ms** (now ≤ 33.33 ms
       budget; 480×270: 20.99 → 15.45 ms; 864×480: 70.24 → 41.79 ms;
       1280×720: 154.23 → 93.77 ms).
     - Real-browser 640×360 (calibrated mode, `results/phase3_browser_phase55cal_640.json`):
       **30.52 FPS presented**, **27.27 ms** processing, **52.6 / 71.1 ms**
       presentation P50/P95, **21.38 ms** infer EMA, **0 drops/s** (vs Phase 4
       ephemeral 20.89 FPS / 45.41 ms processing / 80.5 ms P50, and previously
       declined under calibrated admission).
     - Real-browser 480×270 (`results/phase3_browser_phase55_480.json`):
       **31.70 FPS presented**, **13.67 ms** processing, **34.2 / 35.2 ms**
       presentation P50/P95, **10.87 ms** infer EMA, **0 drops/s**.
3. **Decoded-source stale-overlay fix (`engine/src/capture.cpp`):** moved the
   400 ms `lastPresented` watchdog into `ScreenCapture::Impl::monitorLoop` so
   overlay sessions receiving page-decoded frames (without a running capture
   thread) also hide after 400 ms of stream stall and restore on the next frame
   (3 new checks in `tests/phase5_capture.py`).
4. **`LUCID_TAA_MOTION_POLICY`:** wired in `engine/src/pipeline.cpp` (`0..2`,
   default `2`).

## Regression and performance results (Phase 5.5 final build)

Commands run after final code/IR edits:

- `cmake --build build` — passed.
- `node tests/extension_test.mjs 480 35` — **PASS, 23/23**; surface
  `960×540` painted, `presentedFPS=32.7`, `p50=33.9 ms`, valid screenshot
  saved to `results/phase2_extension.png` (`results/phase55_e2e.json`).
- `python3 tests/bench_browser.py --res 640 --mode calibrated --label phase55cal --seconds 12` — **PASS**;
  640×360 admitted by calibration (`22.74 ms`), **30.52 FPS** presented,
  `27.27 ms` processing, `0` drops (`results/phase3_browser_phase55cal_640.json`).
- `python3 tests/bench_browser.py --res 480 --mode ephemeral --label phase55 --seconds 10` — **PASS**;
  **31.70 FPS** presented, `13.67 ms` processing (`results/phase3_browser_phase55_480.json`).
- `python3 tests/phase5_capture.py` — **PASS, 37/37** (includes 3 decoded-source
  stale-overlay checks; `results/phase5_capture.json`; ~23.8 FPS in capture test).
- `python3 tests/phase2_integration.py` — **PASS, 11/11** (`181.8 ms` first-frame
  with compile).
- `LUCID_DEVICE=cpu python3 tests/phase2_integration.py` — **PASS, 11/11**.
- `LUCID_GPU_CONVERT=0 python3 tests/phase2_integration.py` — **PASS, 11/11**.
- `LUCID_REMOTE_TENSOR=0 python3 tests/phase2_integration.py` — **PASS, 11/11**.
- `python3 tests/phase4_pipeline.py` — **PASS, 10/10** configs.
- `python3 tools/test_kernels.py` — passed (5 default kernels unchanged).
- `python3 tools/test_phase4_kernels.py` — passed (8 Phase 4 kernels + chain).
- `python3 tools/test_convert_kernels.py` — passed (includes `pre_unshuffle`
  exact `MAE=0.00000` check).
- GPU `*_fp16_pre.xml` vs `*_fp16.xml` across all 7 shapes (`256×144`..`1280×720`) —
  **`mae=0.000000000, max=0.000000000`**.
- `node --test upstream/Tools/stream-policy.test.js` — **PASS, 8/8** (verified during audit; `upstream/` unchanged).

## Reuse, changes, and remaining technical debt

Reused the existing `NV12Frame`, colour metadata, `FramePipeline`, OpenVINO
and OpenCL conversion/pipeline, bridge packet format, admission rules,
session/status machinery, and unmodified extension. New production surface is
`ScreenCapture` plus its X11 implementation and the explicit host-compiled
inference selection used when CPU conversion is forced. New test components
are the X11 moving-pattern test window and the Phase 5 integration harness.
No existing duplicate blocks were removed and no unrelated refactor was made.

Remaining debt: native Wayland portal/PipeWire capture and compositor-level
overlay are not available in this build; mixed-DPI/non-1-dpr geometry,
occlusion capture, cutouts, rounded corners, and macOS filter parity remain
unverified or unsupported. G2–G16 remain tracked as above.

**Stopping at Phase 5 exit. Phase 6 has not started; awaiting approval.**
