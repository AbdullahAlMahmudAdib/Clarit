# Parity gaps and deferred items (Phase 5.5 state)

Explicit tracking of all gaps G1–G16. Status distinguishes implemented and
experimentally verified Linux behaviour from unverified macOS parity and
platform-specific limitations. Nothing is silently removed or treated as
VideoToolbox-equivalent.

| # | Gap | State | Owner/phase | Notes |
|---|---|---|---|---|
| G1 | **Screen-capture / overlay fallback** | **PARTIAL** — X11/XWayland synthetic path implemented; native Wayland, cutouts, pacing, and real-browser X11 capture E2E remain open | Phase 5 / 5.5 | `capture.cpp`: X11 title/class/frame window match; XShm video-box capture at ~30 Hz; BGRA↔NV12 BT.709; pipeline; override-redirect click-through overlay; rect-follow, compare hide, 400 ms stale hide (both capture and decoded-source overlay via `monitorLoop`), window-loss. Matches upstream trigger: matched `draws=false` sessions still prefer page-decoded frames for 6 s before starting XShm capture; decoded-only sessions with no matched window end after 6 s. `tests/phase5_capture.py` passes 37/37 synthetic checks. **Open gaps:** native Wayland capture/overlay, page-control cutouts, rounded-corner masking, presentation pacing, real-browser X11 capture E2E, occlusion/non-1 dpr testing. |
| G2 | **VideoToolbox colour/resize parity** | **PARTIAL / Unverified vs VideoToolbox** (no macOS) | — | Colour/resize filters use documented Linux BT.709/bilinear choices (`docs/colour-and-resize.md`); no Mac to probe VideoToolbox. Gamut mapping for allowed non-BT.709 primaries (`bt2020`/`smpte432`) and linear-to-709 transfer conversion are not implemented. |
| G3 | **USM shared allocations** | **Unavailable** on this stack | — | `clUSMAlloc`/`clUSMFree` not exposed by the Intel loader/driver (Phase 3 probe). RemoteContext `ClBufferTensor` sharing works and is verified; host-copy fallback retained. |
| G4 | **One host readback per frame** | Remains | — | The LUCE packet goes over a WebSocket; Phase 3 values ~0.10–0.14 ms at 480×270 (P50 download), 0.2–0.3 ms at 640×360. Screen capture adds XShm→host conversion, and output still reads NV12 to host for X11 overlay/bridge. Cannot be zero-copy end-to-end without a browser-side GPU consumer. |
| G5 | **Calibrated admission budget (33.3 ms)** | **640×360 now admitted (22.74 ms); 864×480+ declined** | Phase 5.5 | Upstream policy unchanged (33.33 ms budget). After Phase 5.5 layout-only pre-unshuffle optimization (`1.0.2+p5.5`), measured whole-call GPU calibration is 15.45 ms @480×270, **22.74 ms @640×360**, 41.79 ms @864×480, 93.77 ms @1280×720. 640×360 is now admitted in calibrated mode and presents **30.52 FPS** (`results/phase3_browser_phase55cal_640.json`); 864×480 and 1280×720 remain declined ("choose 720p or lower to enhance"). |
| G6 | **1280×720 not presented** | Upstream `surface.js` guard | — | Unmodified extension drops any frame with capture→draw latency > 150 ms; 1280×720 rung takes ~170 ms+ on this GPU. Engine processes it (4.9 FPS) but the surface never paints. |
| G7 | **WebGPU comparison is a naive spike** | Unoptimised prototype | — | 10× slower than the Engine; no architecture switch. A tiled workgroup-shared WGSL trunk was not built (out of approved scope). |
| G8 | **TAA / bilateral history storage FP32** | Recorded deviation | — | Metal uses r16Float; this port stores FP32 (Phase 1 inventory). Rounding differs slightly from Metal. |
| G9 | **`flipCycle` tuning** | Not implemented (experiment toggle, default off) | — | Warns if enabled (`coordinator.cpp`). |
| G10 | **Comparison shooter (`shoot`)** | Deferred diagnostics tooling | — | Warns/refuses unless `LUCID_SHOOT=1` or `LUCID_DEBUG=1`. |
| G11 | **No UI** | Phase 6 | — | Engine is headless; settings persist via XDG. |
| G12 | **OpenVINO dev dependency from venv bundle** | Packaging is Phase 8 | — | CMake resolves the user-space `.venv` bundle; system packaging deferred. |
| G13 | **`sourceRect` reset never fires** for browser frames | Port note | — | Pipeline passes `.zero` (upstream same). |
| G14 | **`stageSiting`** | **PARTIAL / Unimplemented non-default** (`stageSiting=0`) | — | Mapped in `Tuning`, unused by pipeline/conversion kernels (left-sited nearest only; default `1` unaffected). Correction to earlier note: upstream `DecodedFrameSource.accept` calls `TiledVideoToolboxUpscaler.prepareSource`, which shifts chroma when `stageSiting=0`; Linux does not implement centre chroma resampling yet. |
| G15 | **`stageLoopFilter` / `stageCdef` / bilateral** default **off** in all presets | Upstream parity (verified default) | — | Implemented and exercised via env / tuning dicts (`tests/phase4_pipeline.py`); Standard preset leaves them off as upstream. `LUCID_TAA_MOTION_POLICY` (0..2, default 2) wired in `pipeline.cpp`. |
| G16 | **Phase 4 kernels have no upstream Torch emulation** | Reference transcribed from Metal shader text | — | `tools/test_phase4_kernels.py` transcribes the Metal formulas directly; tolerances reported per kernel (exact or ≤1 LSB / float32 rounding). |

### G1 evidence and boundaries

- Window enumeration and exact-title/prefix/relative-frame matching mirrors
  `WindowTracker`; tests use a real X11 window with browser WM_CLASS, not a
  mocked capture backend.
- `XShmGetImage` was previously verified to return non-zero live pixels for
  an XWayland test window; Phase 5 integration verifies captured-video
  enhancement, output pixels, overlay position, input shape, comparison hide,
  follow updates, page-drawing transitions and teardown.
- Current GNOME session is Wayland (`XDG_SESSION_TYPE=wayland`) with XWayland
  available. Chrome’s normal window is Wayland-native and not visible to
  X11; an XWayland test window is visible/capturable and its X11 overlay is
  above XWayland clients only. This backend therefore does not claim support
  for this machine’s native Chrome window.
- `org.freedesktop.portal.Desktop` ScreenCast v5 advertises source/cursor
  types; `CreateSession` and `SelectSources` returned success, but `Start`
  waits for the interactive picker and logs a failed portal-parent
  association. PipeWire runtime exists but development headers are absent;
  no packages were installed and no permission prompt was bypassed.
- Capture is explicitly opt-out with `LUCID_SCREEN_CAPTURE=0`. The overlay
  is forced hidden while comparing or while the extension reports `draws`.
  Matched `draws=false` sessions still prefer page-decoded frames for 6 s and
  start XShm capture only after 6 s with zero decoded frames (matching
  upstream's 6 s fallback). Page-decoded sessions without a matched window
  stop after 6 s rather than silently inventing a capture target.
  Native Wayland capture/overlay, page-control cutouts, rounded corners, and
  overlay presentation pacing remain open gaps.

## Resolved in Phase 4

- All eight remaining kernels (`measure_frame`, `deblock_luma`,
  `loop_filter_luma`, `cdef_direction`, `cdef_filter`, `grade_chroma`,
  `oklab_chroma`, `apply_luma_gain`) are implemented in OpenCL, wired into
  the pipeline in upstream pass order, and parity-checked
  (`docs/kernels-inventory.md`, `results/phase4_kernels.json`).
- The Phase 2/3 "not yet implemented (Phase 4 inventory)" and "grade_chroma/
  oklab stages land in Phase 4" warnings are removed; the stages now run.
- `measure_frame` is dispatched by default (`adaptive=1`) exactly as
  upstream and its stats feed `deblock_luma` (adaptive) and `grade_luma`
  (grain, shipping 0).

## Phase 5 / 5.5 dispositions for all gaps

G1 is PARTIAL (X11/XWayland synthetic path verified including decoded-source
stale-overlay hide; native Wayland capture, cutouts, pacing, and real-browser
X11 capture E2E remain open). G2 and G14 remain open gaps (BT.709/bilinear
choices unverified against VideoToolbox; non-709 primaries / linear transfer
and `stageSiting=0` centre chroma resampling not implemented). G5 updated to
reflect calibrated 640×360 admission (22.74 ms ≤ 33.33 ms budget) without
weakening policy; 864×480+ remain declined. G3, G4, G6–G13, G15, G16 retain
their open/partial/deferred status; Phase 6 UI and Phase 8 packaging have not
started. See `docs/phase5-report.md` for full evidence.
