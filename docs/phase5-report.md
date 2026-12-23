# Phase 5 report — parity audit and Linux screen-capture fallback

Date: 2026-12-23. Upstream reference is
`braedonsaunders/lucid@3938a83cc79704b21451b451894c9883122ae27c`.
Phases 0–4 were approved and remain the baseline. This report closes Phase 5
only; Phase 6 (GTK4 UI) has not started. The extension is unmodified, there
were no system installs or sudo, and no commits/staging were performed.

## Outcome

Implemented and exercised the closest reliable fallback available here:
X11/XWayland window matching, XShm video-box capture, the existing OpenVINO +
OpenCL enhancement pipeline, and a click-through always-on-top X11 overlay.
The upstream 6-second zero-decoded-frame condition is retained. For
`frames=true, draws=true`, the session does not require a window match and
ends with the existing decoded-frames status if no frames arrive. For
`draws=false`, upstream selects a matched window at session start; this port
starts XShm capture immediately (the Linux equivalent source), rather than
waiting 6 seconds to start a capture stream that is already the selected
source. The
unmodified extension's `draws` signal controls overlay visibility, and its
existing `comparing` control hides the overlay. `LUCID_SCREEN_CAPTURE=0`
opts out.

This does **not** give overlay parity for Wayland-native windows. GNOME on this
host is Wayland; ordinary Chrome is Wayland-native and invisible to X11. The
screen-capture portal requires interactive selection and does not provide a
client positioning/stacking API for this overlay. We did not bypass permission
or install PipeWire development packages. The X11 backend works for X11 and
XWayland clients only.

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

| Gap | Phase 5 classification/status | Evidence / remaining work |
|---|---|---|
| G1 Screen-capture / overlay | Implemented + verified for X11/XWayland; native Wayland platform limitation | `results/phase5_capture.json`, 34/34 checks; details above |
| G2 VideoToolbox colour/resize | Requires macOS reference; still unverified | `docs/colour-and-resize.md`; do not claim equivalence |
| G3 USM shared allocations | Unavailable on this loader/driver | Phase 3 probe; host-copy fallback retained |
| G4 Per-frame host readback | Linux equivalent remains; no end-to-end zero-copy | WebSocket and X11 presentation require host-visible output |
| G5 640×360+ calibrated admission | Existing policy outcome retained | No admission threshold changes; 36.5 ms vs 33.3 ms budget |
| G6 1280×720 page presentation | Existing extension 150 ms guard remains | Processed output is not guaranteed to paint |
| G7 WebGPU architecture | Naive spike remains non-competitive | f16 spike ~10× slower; no switch |
| G8 FP32 history | Recorded deviation retained | Metal history is r16Float |
| G9 `flipCycle` | Not implemented, default off | Existing warning remains |
| G10 comparison shooter | Deferred diagnostics tooling | Existing `LUCID_SHOOT` / debug gate remains |
| G11 UI | Phase 6, not started | Engine remains headless |
| G12 OpenVINO venv dependency | Packaging Phase 8 | No packaging changes |
| G13 `sourceRect` reset | Existing port note | Browser-frame path still has zero source rect |
| G14 `stageSiting` | Existing unused learned-path setting | Upstream learned path likewise does not apply it |
| G15 default-off stages | Upstream parity retained | Phase 4 conditional-path tests still pass |
| G16 no Torch reference for Phase 4 kernels | Transcribed Metal reference retained | Exact/≤1 LSB results unchanged |

No gap other than G1 and the explicitly corrected host-inference selection
was closed or reclassified. Full list is also in `docs/parity-gaps.md`.

## Original-vs-Linux feature parity matrix

| Feature | Upstream behaviour | Linux Phase 5 result |
|---|---|---|
| Browser extension and bridge | Extension reports video/frames/draws; LUCF in, LUCE out | Unmodified extension + same protocol; regression tests pass |
| Page-decoded, page-drawn | Prefer decoded frames, return LUCE to page | Same for `frames=true, draws=true`; no window match needed |
| Page-decoded, not page-drawn | Overlay presents enhanced decoded frames | Same on X11 when the browser window is matched; overlay hidden on `draws=true` |
| No decoded frames after 6 s | Start capture on matched-window sessions | For `draws=false`, XShm starts immediately after matching; for page-decoded sessions, zero frames after 6 s ends with existing status because no window was selected |
| Capture pixels | ScreenCaptureKit window crop, NV12 | XShm client-window crop, BGRA conversion to NV12; ~30 Hz polling, no cursor/audio |
| Overlay | Borderless, follows window, controls/corner masking, paced presentation | Override-redirect, click-through, follows reported box, comparison hide, 400 ms stale hide; no native Wayland, cutout or rounded-corner masking |
| Permission | macOS Screen Recording permission | X11 access follows display permissions; no bypass. Wayland portal interactive path not implemented |
| Geometry | AppKit/CGWindow bounds and backing scale | X11 client/frame translation plus browser viewport geometry and dpr; tested at dpr=1; non-1 zoom/mixed-DPI geometry not proven |
| Colour/resize | VideoToolbox implementation | Documented deterministic BT.709 + bilinear equivalent; VideoToolbox parity unverified |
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

## Regression and performance results

Commands run:

- `cmake --build build` — passed after the Phase 5 changes.
- `python3 tests/phase5_capture.py` — **PASS, 34/34**. Reported X11 capture
  output at about 19.9 FPS in the latest run, ~59.2 ms processing, output
  1280×720. This is a test-window run and is not a browser benchmark.
- `python3 tests/phase2_integration.py` — **PASS, 11/11** after the host
  inference fix.
- `LUCID_DEVICE=cpu python3 tests/phase2_integration.py` — **PASS, 11/11**;
  synthetic test latency about 370 ms on the 640×360 case.
- `LUCID_GPU_CONVERT=0 python3 tests/phase2_integration.py` — **PASS, 11/11**
  after the fix; synthetic response about 243 ms. Before the fix it failed
  with `internal: host infer on remote-compiled model`.
- `LUCID_REMOTE_TENSOR=0 python3 tests/phase2_integration.py` — **PASS, 11/11**.
- `python3 tests/phase4_pipeline.py` — **PASS**, all ten configurations.
- `python3 tools/test_kernels.py` — passed; original five-kernel parity
  unchanged.
- `python3 tools/test_phase4_kernels.py` — passed; eight-kernel parity
  unchanged (CDEF filter ≤1 LSB, composed chain max 1 LSB).
- `python3 tools/test_convert_kernels.py` — passed; NV12/RGB conversion
  parity unchanged.
- `node tests/extension_test.mjs "http://127.0.0.1:8799/?v=480" 25` —
  **not verified**: driver reported `finalProbe=null`, `polls=0`. Although a
  headed Chrome DevTools endpoint was reachable, fixture HTTP requests to the
  long-lived test server received empty replies in this environment. The
  result is not reported as a pass.
- No new Phase 5 full browser benchmark was completed; historical 480/640
  Phase 3/4 benchmarks remain the valid GPU/CPU baseline. The fallback uses
  `XShmGetImage` + CPU BGRA/NV12 and adds display capture overhead, so its
  ~20 FPS test result must not be compared directly to decoded-frame results.

No new assertion was weakened. The ordinary Phase 2 suite's exact second
frame assertion is preserved. The X11 harness uses the real test window as a
moving pattern source; it does not claim an unmodified browser E2E run.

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
