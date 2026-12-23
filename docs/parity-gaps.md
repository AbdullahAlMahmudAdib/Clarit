# Parity gaps and deferred items (Phase 5 state)

Explicit tracking of all gaps G1–G16. Status distinguishes implemented and
experimentally verified Linux behaviour from unverified macOS parity and
platform-specific limitations. Nothing is silently removed or treated as
VideoToolbox-equivalent.

| # | Gap | State | Owner/phase | Notes |
|---|---|---|---|---|
| G1 | **Screen-capture / overlay fallback** | **Implemented + verified on X11/XWayland; Wayland-native limitation documented** | Phase 5 | `capture.cpp`: X11 title/class/frame window match; capture video box through XShm at ~30 Hz; BGRA→video-range BT.709 NV12; pipeline; override-redirect/input-transparent overlay; rect-follow, compare hide, 400 ms stale hide, window-loss. `tests/phase5_capture.py` passes 34 checks. For a matched `draws=false` window capture starts immediately, matching upstream's startSession selection of the window-capture path; decoded page sessions with no matched window end after 6 s. Unmodified extension/protocol unchanged. Wayland-native windows cannot be matched/overlaid by X11; portal ScreenCast requires user picker and no overlay stacking API. No permission bypass. |
| G2 | **VideoToolbox colour/resize parity** | **Unverified** (no macOS) | — | All colour/resize filters are the documented Linux choices (`docs/colour-and-resize.md`); no Mac to probe VideoToolbox. |
| G3 | **USM shared allocations** | **Unavailable** on this stack | — | `clUSMAlloc`/`clUSMFree` not exposed by the Intel loader/driver (Phase 3 probe). RemoteContext `ClBufferTensor` sharing works and is verified; host-copy fallback retained. |
| G4 | **One host readback per frame** | Remains | — | The LUCE packet goes over a WebSocket; Phase 3 values ~0.10–0.14 ms at 480×270 (P50 download), 0.2–0.3 ms at 640×360. Screen capture adds XShm→host conversion, and output still reads NV12 to host for X11 overlay/bridge. Cannot be zero-copy end-to-end without a browser-side GPU consumer. |
| G5 | **Calibrated admission declines 640×360+** on this GPU | Policy outcome (upstream behaviour) | — | Measured whole-call GPU path 36.5 ms at 640×360 vs 33.3 ms budget → `supportsSize(640×360)` false; coordinator says "360p source · choose 720p or lower to enhance". 640/1280 benchmarks use `LUCID_EPHEMERAL=1` (bootstrap admission). Not weakened. |
| G6 | **1280×720 not presented** | Upstream `surface.js` guard | — | Unmodified extension drops any frame with capture→draw latency > 150 ms; 1280×720 rung takes ~170 ms+ on this GPU. Engine processes it (4.9 FPS) but the surface never paints. |
| G7 | **WebGPU comparison is a naive spike** | Unoptimised prototype | — | 10× slower than the Engine; no architecture switch. A tiled workgroup-shared WGSL trunk was not built (out of approved scope). |
| G8 | **TAA / bilateral history storage FP32** | Recorded deviation | — | Metal uses r16Float; this port stores FP32 (Phase 1 inventory). Rounding differs slightly from Metal. |
| G9 | **`flipCycle` tuning** | Not implemented (experiment toggle, default off) | — | Warns if enabled (`coordinator.cpp`). |
| G10 | **Comparison shooter (`shoot`)** | Deferred diagnostics tooling | — | Warns/refuses unless `LUCID_SHOOT=1` or `LUCID_DEBUG=1`. |
| G11 | **No UI** | Phase 6 | — | Engine is headless; settings persist via XDG. |
| G12 | **OpenVINO dev dependency from venv bundle** | Packaging is Phase 8 | — | CMake resolves the user-space `.venv` bundle; system packaging deferred. |
| G13 | **`sourceRect` reset never fires** for browser frames | Port note | — | Pipeline passes `.zero` (upstream same). |
| G14 | **`stageSiting`** | Mapped in tuning but unused by the pipeline | — | Chroma siting is a VideoToolbox scaler concern; not applied to the learned path (upstream same on the Metal path). |
| G15 | **`stageLoopFilter` / `stageCdef` / bilateral** default **off** in all presets | Upstream parity | — | They are implemented and exercised through env / tuning dicts (`tests/phase4_pipeline.py`); the Standard preset leaves them off exactly as upstream. |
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
  Matched `draws=false` sessions immediately use the capture source, matching
  upstream's window-capture session path. The 6 s watchdog remains for
  page-decoded sessions; without a previously matched window, they stop after
  6 s rather than silently inventing a capture target.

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

## Phase 5 dispositions for all gaps

G1 is implemented with the X11 limits above. G2, G3, G4, G5, G6, G7, G8,
G9, G10, G11, G12, G13, G14, G15 and G16 retain their Phase 4 state; Phase 5
did not establish macOS/VideoToolbox parity, make USM available, alter
admission, or begin GTK UI/packaging. See `docs/phase5-report.md` for the
full audit matrix and evidence.
