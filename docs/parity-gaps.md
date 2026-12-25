# Parity gaps and deferred items (Phase 6 state)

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
| G11 | **No UI** | **Implemented (Phase 6)** | Phase 6 | `clarit-ui` is a separate GTK4/libadwaita process talking to `clarit-engine` over the session bus (internal compatibility interface `org.lucid.Engine`, async GDBus). Panel mirrors upstream `ControlPanel` (enable switch, ENHANCING LIVE/READY/PAUSED badge, Clean/Subtle/Standard/Strong, hold-to-compare, Picture adjustments sliders with upstream ranges/defaults, developer stage toggles under `LUCID_DEBUG=1`, Reset/Quit) and `MenuBarController` menu semantics via a directly exported `org.kde.StatusNotifierItem` + `com.canonical.dbusmenu` (explicit **Open panel** item; window-only fallback when no watcher). Persisted keys unchanged (`strength`, `enabled`, `latencySeconds` in engine `settings.json`); sliders/stages remain non-persisted, upstream parity. Launch at login uses `systemd --user` for `clarit.service` + `clarit-ui.service` (macOS Login Items approval flow is macOS-specific, n/a). UI technology decision for Clarit: Option C (GTK4/libadwaita Linux integration) because upstream SwiftUI has no Linux runtime; layout, controls, ranges, defaults and persisted keys are preserved, deviations documented in `docs/limitations.md` (see below). 640×360 panel-open vs panel-closed: 30.96 vs 31.39 fps presented, 23.85 vs 23.62 ms processing, 0 drops both — negligible cost (`docs/phase6-report.md`). |
| G12 | **OpenVINO dev dependency from venv bundle** | **Addressed for release packaging** (1.0.2-1) | Clarit packaging | The Clarit Debian package bundles the OpenVINO runtime libraries in `/usr/lib/clarit` (engine install RPATH `$ORIGIN/../lib/clarit`); source builds still resolve a system OpenVINO or the user-space `.venv` bundle. |
| G13 | **`sourceRect` reset never fires** for browser frames | Port note | — | Pipeline passes `.zero` (upstream same). |
| G14 | **`stageSiting`** | **IMPLEMENTED for page-decoded frames (reference parity test 19/19)** | Phase 7 | Upstream `DecodedFrameSource.accept` calls `TiledVideoToolboxUpscaler.prepareSource`, which shifts interleaved NV12 chroma +0.25 chroma texel horizontally when `stageSiting <= 0.5`. Linux implements `shiftChromaToCenter()` in `engine/src/colour.cpp` and calls it in `Coordinator::routerLoop` for accepted decoded frames when `stageSiting <= 0.5`; default left-sited path unchanged. `tests/colour_siting_test.cpp` transcribes the upstream Swift algorithm and matches byte-for-byte across even/odd sizes, edge clamping, full 0..255 values and truncated input rejection (19/19). Screen-capture fallback is unaffected (upstream calls prepareSource only in DecodedFrameSource). |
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

At Phase 5/5.5 close, G1 was PARTIAL (X11/XWayland synthetic path verified
including decoded-source stale-overlay hide; native Wayland capture, cutouts,
pacing, and real-browser X11 capture E2E remain open); G2 and G14 were open
(historical status; G14 is implemented and reference-tested in Phase 7, see
table) (BT.709/bilinear
choices unverified against VideoToolbox; non-709 primaries / linear transfer
not implemented). G5 updated to
reflect calibrated 640×360 admission (22.74 ms ≤ 33.33 ms budget) without
weakening policy; 864×480+ remain declined. G3, G4, G6–G13, G15, G16 retain
their open/partial/deferred status; Phase 8 packaging has not started. See
`docs/phase5-report.md` for full evidence.

## Phase 6 disposition

G11 is implemented (see table). At Phase 6 close G1, G2 and G14 were still
open; G14 is now implemented for decoded frames with reference parity tests
(Phase 7). Phase 6 also fixed two latent screen-capture synchronisation races
exposed by the D-Bus service timing shift: `XShmGetImage` completion is now
synced before reading the segment (first frame was black / lagged one frame),
and the overlay is synced after its first map so clients cannot sample a
blank pixmap (`engine/src/capture.cpp`); `tests/phase5_capture.py` now polls
the enhanced-pixels check like its other overlay checks (same thresholds).
Phase 5 capture remains PARTIAL per G1 (native Wayland capture still open).

Phase 6 also fixed two D-Bus service shutdown reliability findings:
F-01 keeps a `g_object_ref()` on the D-Bus connection across
`StatusChanged` emission while teardown clears/unrefs its own reference
under the same mutex; F-02 synchronizes `loop_` access and queues stop via
the loop's `GMainContext` so stop-before-run cannot lose the quit request
or hang `join()`. The targeted
`clarit-dbus-lifecycle-test` (`tests/dbus_lifecycle_test.cpp`, opt-in
`LUCID_BUILD_TESTS=OFF`, not CTest-registered) passed 3 consecutive runs
after the final refinement, and a real engine shutdown integration exited
with code 0. The async `g_bus_get()` cancellation residual is theoretical
and non-blocking; remaining findings F-03–F-11 and the GNOME re-login tray
visual check remain open as documented in `docs/phase6-report.md`.
See `docs/phase6-report.md`.

## Clarit 1.0.2-1 release disposition

The Phase 6 tree was branded and packaged as **Clarit** (LSB product port):
user-facing names are `Clarit`, `clarit-engine`, `clarit-ui`,
`com.clarit.App`, `clarit.service`, `clarit-ui.service`, and the Clarit icon;
the companion extension is packaged as Clarit Companion with Clarit manifest
name/description/icons. Internal compatibility identifiers remain
`org.lucid.Engine` / `/org/lucid/Engine`, `~/.config/lucid`,
`~/.local/state/lucid`, `LUCID_*` environment variables, extension protocol
keys, and model filenames `lucidnano_*`.

- G11 remains implemented; the UI technology decision is explicitly Option C
  (GTK4/libadwaita for Linux integration, preserving upstream layout,
  controls, ranges, defaults and persisted keys; see `docs/limitations.md`).
- F-04 is resolved for release packaging: Clarit-branded setup and TestSite
  pages are installed under `/usr/share/clarit` and resolved by the panel.
- G12 is addressed for the release package by bundling OpenVINO runtime
  libraries in `/usr/lib/clarit`.
- **G1 and G2 remain open exactly as above** (native Wayland
  capture/overlay and VideoToolbox parity); G14 is implemented for decoded
  frames with a reference parity regression (`clarit-colour-siting-test`).
- F-01/F-02 regression suite passed: build, lifecycle ×3, E2E 480×270 and
  calibrated 640×360, 15 s 640 calibrated benchmark (0 drops), Phase 4
  pipeline, Phase 5 capture 37/37, conversion kernels (`docs/benchmark.md`).
- Release package/extension validation and remaining NOT RUN items are
  recorded in `docs/release-checklist.md`.

## Phase 7 final review disposition (1.0.2-1)

- **G1 remains PARTIAL**, **G2 remains PARTIAL/UNVERIFIED vs VideoToolbox**;
  neither is resolved by this release. Native Wayland screen capture and
  overlay are not supported; the verified fallback is the X11/XWayland
  synthetic path (`tests/phase5_capture.py` 37/37). Feasibility review found
  the XDG portal ScreenCast/PipeWire runtime present but interactive
  source-selection required and GNOME Wayland lacks positioned/click-through
  overlay capability (`zwlr_layer_shell_v1` unavailable), so no unreliable
  workaround was added.
- **G14 is implemented for page-decoded frames** (Phase 7): upstream
  `prepareSource` centre-chroma shift is ported in `shiftChromaToCenter()`
  and applied when `stageSiting <= 0.5`; `clarit-colour-siting-test` passes
  19/19 byte-exact reference checks. The X11 capture path is unchanged per
  upstream scope; macOS VideoToolbox parity remains G2.
- Phase 6 findings: F-01/F-02 fixed earlier; **F-03, F-05 and F-06 fixed**
  and regression-checked in Phase 7 (`dbus_lifecycle_test` 3/3, nonexistent-bus
  headless check, Phase 5 capture 37/37); F-04 resolved by packaging;
  F-07–F-11 remain documented limitations/deviations (X11 per-frame XSync,
  process-split `LUCID_DEBUG`, documented Quit/wording/header/login
  deviations, benign dev-theme icon warnings, WitDiff not run as a gate).
- Clarit release validation evidence: real `.deb` install and removal via
  `pkexec apt-get` for an earlier 1.0.2-1 build, final-artifact fake-root
  `dpkg` install/purge and extracted-tree execution (its real reinstall was
  blocked by polkit password authentication failure in the release session),
  packaged extension E2E 39/39 checks at 480×270 and calibrated 640×360, final
  browser benchmarks (0 drops), tray menu regression 31/31, and build-UI
  control/compare/tuning checks. See `docs/release-checklist.md` and
  `docs/final-release-report.md`.
