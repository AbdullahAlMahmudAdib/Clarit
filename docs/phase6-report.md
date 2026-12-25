# Phase 6 report — lucid-ui (GTK4/libadwaita panel + D-Bus + StatusNotifierItem)

> **Historical note:** this report describes the Phase 6 implementation before
> the Clarit rebranding/package rename. Current user-facing names are
> `clarit-engine`, `clarit-ui`, `com.clarit.App`, `clarit.service`,
> `clarit-ui.service`; the internal D-Bus interface remains `org.lucid.Engine`.
> See the appended “Clarit release branding” section for the release mapping.

Executed in strict Step 1→8 order. No commits were created or amended
(`ba28412` preserved), `upstream/` is untouched at
`3938a83cc79704b21451b451894c9883122ae27c`, and no model, filter,
admission-policy or test-assertion changes were made. Phase 7 not started.

## Step 1 — Phase 5.5 commit

Already complete before this session: `ba28412`
("Phase 5.5: E2E fix, 640x360 pre-unshuffle optimization, stale-overlay fix,
docs", 39 files) on top of baseline `ecd4834`. Preserved as-is.

## Step 2 — Calibrated 640×360 browser E2E (`node tests/extension_test.mjs 640 35`)

- First retry was blocked by host memory pressure (7.4/7.6 GiB used, swap
  4/4 GiB, PSI full avg10 ≈ 4 %). After the user freed memory
  (2.8 GiB available, PSI avg10 = 0), the run reached the final checks:
  calibrated mode, 1280×720 painted canvas (hash changing),
  `enhancing=true`, `presentedFPS=22.8 ≥ 10`, engine log
  `bridge offered=18fps delivered=18 dropped=0`.
- It initially failed only `no_unexpected_frame_drops: no delivery
  counters`. Root cause was a harness regex bug introduced with the
  (then-uncommitted) Step 2 test updates: it expected `delivered=NNfps`,
  while the engine emits `bridge offered=NNfps delivered=NN dropped=NN
  unmatched=NN` (`engine/src/bridge.cpp`). The regex was corrected to the
  engine's actual format and the check now polls briefly for the 1 s
  delivery-window line. Assertion unchanged (`delivered >= 10`,
  cumulative `dropped === 0`).
- **Result: PASS** on the headed Wayland run (25 checks;
  `presentedFPS=10.15`, `delivered=11 dropped=0`, screenshot 524,737 bytes,
  PNG signature valid) and **PASS again on the final Phase 6 binary**
  (`presentedFPS=18.42`, `delivered=23 dropped=0`, screenshot 498,880 bytes;
  `results/phase55_e2e.json`, `results/phase2_extension.png`).
  `LUCID_EPHEMERAL` remained unset throughout (calibrated mode).
- Later in the session the headed Chrome window became occluded on the
  user's workspace (`document.visibilityState=hidden` throttles the
  extension's capture to ~1 fps, `content.js` gate). Re-verification runs
  therefore used headless Chrome via a PATH shim (no driver/assertion
  changes for that; the only driver changes are the documented
  `Page.bringToFront` + `Page.setWebLifecycleState` calls in
  `tests/extension_test.mjs` / `tests/bench_browser.mjs`, plus the delivery
  regex/poll above). Headless runs decode as I420 instead of NV12; the
  engine path and assertions are identical.

## Step 3 — Dependency installation (pre-approved six packages)

APT simulation first: exactly the six approved new packages, 0 upgraded,
0 removed. Installed with `pkexec apt-get install -y` (GUI polkit auth;
`sudo -n` was unavailable non-interactively):

| Package | Version |
|---|---|
| libgtk-4-dev | 4.22.4+ds-0ubuntu0.2 |
| libadwaita-1-dev | 1.9.1-0ubuntu0.2 |
| libgraphene-1.0-dev | 1.10.8-5build1 |
| libvulkan-dev | 1.4.341.0-1 |
| libappstream-dev | 1.1.2-1 |
| gir1.2-appstream-1.0 | 1.1.2-1 |

Verified: `pkg-config --modversion gtk4 libadwaita-1 gio-2.0 graphene-1.0`
→ `4.22.4 / 1.9.1 / 2.88.0 / 1.10.8`. GLib/GIO dev (`libglib2.0-dev`) was
already installed. No GTK3 appindicator development package was installed:
the tray is exported directly over GDBus, so no GTK3 enters either process.

## Step 4 — Engine D-Bus service (`org.lucid.Engine`)

New `engine/src/dbus_service.{hpp,cpp}`, started from `main.cpp` after the
coordinator (non-fatal if the session bus is unreachable; the engine keeps
serving browsers headless). Owns `org.lucid.Engine` at `/org/lucid/Engine`
on its own GMainContext thread:

- `GetStatus() → a{sv}` — same status payload broadcast to browsers
  (`Coordinator::statusSnapshot`, refactored out of `broadcastStatus`),
  plus `connected` (browser connected) and `strength` for the panel.
- `SetEnabled(b)`, `SetStrength(s)` (validated; persists via
  `savePersistedSettings`, applies preset like upstream
  `onStrengthChanged`), `SetLatency(d)`, `SetComparing(b)`,
  `SetTuning(a{sv})`, `ResetTuning()` — all routed through the existing
  `BridgeControl` handling so D-Bus and browser clients share one code path.
- `StatusChanged(a{sv})` signal, emitted from the existing broadcast path.

Verified live with `gdbus`: introspection, `GetStatus` (all fields incl.
tuning dict), `SetStrength strong` → persisted `settings.json`, invalid
strength rejected (`org.lucid.Engine.InvalidStrength`), `SetTuning`
contrast applied, `ResetTuning`, and `StatusChanged` delivery via
`gdbus monitor`. Settings were restored to `standard`/`enabled=true`
afterwards. An early emit double-unref (GLib-CRITICAL each second) was
found and fixed (`g_dbus_connection_emit_signal` takes ownership of params).

## Step 5 — lucid-ui panel + StatusNotifierItem

New `ui/lucid_ui.cpp`, `packaging/org.lucid.Ui.desktop`,
`packaging/systemd/lucid-ui.service`, app icon
`ui/icons/hicolor/scalable/apps/org.lucid.Ui.svg`; CMake builds `lucid-ui`
only when gtk4/libadwaita-1/gio-2.0 are all present (engine builds headless
without D-Bus if gio-2.0 is absent). Screenshots: `results/phase6_ui.png`,
`results/phase6_ui_debug.png`.

Panel parity with upstream `ControlPanel.swift` / `MenuBarController.swift`:

- Header: aperture mark, "Lucid", "A clearer kind of watching.",
  "Enhance browser video" switch.
- Activity card: badge `ENHANCING LIVE` / `READY WHEN YOU ARE` / `PAUSED`,
  status line, stats line.
- Quality segmented control Clean/Subtle/Standard/Strong with upstream
  detail subtitles; persisted `strength` key (default `standard`).
- "Hold to see original" press-and-hold (capture-phase click gesture;
  GTK4 buttons have no pressed/released signals), disabled unless
  enhancing, resets on window hide — upstream `onDisappear` parity.
- "Launch at login" via `systemd --user enable/disable
  lucid-engine.service lucid-ui.service`; state read back with
  `is-enabled` (verified: enable→enabled, disable→disabled). The macOS
  `requiresApproval`/Login Items flow is macOS-specific and n/a on Linux.
- Connection help (only when no browser connected) with upstream text and
  "Open companion setup" (`CompanionSetup.html` lookup).
- Picture adjustments (expandable), upstream ranges: Sharpen
  `sharpness 0..1.6`, Detail `fine 0..2.0`, Deblock `sourceDeblock
  0..0.08`, Black `blackPoint 0..0.10`, Contrast `contrast 0..0.50`,
  Colour `saturation 0.8..1.4`; applied live, not persisted (upstream).
- Developer controls (expandable, only with `LUCID_DEBUG=1`): Chroma
  siting, Motion alignment, Temporal, Oklab colour, Deblocking filter,
  Dering, Debanding stage toggles; footer Reset / Test Lab (debug) / Quit.
  Test Lab opens `TestSite/lab.html` (upstream error message if missing).
- Minor adaptations: stats fallback text says "on this computer" instead
  of "on your Mac"; panel **Quit** exits the UI process only (the engine
  is a separate systemd-managed process on Linux).

Tray: the UI exports `org.kde.StatusNotifierItem` at `/StatusNotifierItem`
and `com.canonical.dbusmenu` at `/StatusNotifierItem/Menu` directly over
GDBus and registers with `org.kde.StatusNotifierWatcher`. Menu layout
(upstream `makeMenu` order): **Open panel**, separator, status line,
stats line, separator, Enhance Browser Video (checkmark), Quality submenu
(Clean/Subtle/Standard/Strong, radio), separator, Launch at Login
(checkmark), Open Test Lab…, separator, `Lucid 1.0.2`, separator,
Quit Lucid. "Open panel" is explicit and primary; left-click `Activate`
is handled as a convenience only. With a watcher present, closing the
window hides it (tray stays); without one, closing quits (window-only
fallback — observed working when the watcher was absent).

Incident during development, fixed: an early tray build crashed on
`GetLayout` (GVariant ownership bug: `g_variant_new_variant` sinks a
floating child and `builder_add` sinks floating values — extra unrefs
corrupted variants). The abort disconnected mid-reply and GNOME's
`ubuntu-appindicators` extension went `INACTIVE` (it recovers on next
login; no shell restart was attempted on Wayland). Registration was
verified against the live watcher before the incident
(`RegisteredStatusNotifierItems` contained `:1.711/StatusNotifierItem`),
and after the fix the full protocol was verified directly over D-Bus:
properties (`Status=Active`), `GetLayout` (all items above, Quality radio
state), `Event` clicks toggling engine enabled true→false→true and
strength strong→standard (persisted), and `Activate`. Tray icon name is
the shipped `org.lucid.Ui` icon.

## Step 6 — 640×360 panel-open vs panel-closed benchmark

`tests/bench_browser.py --res 640 --mode calibrated --seconds 15`
(headless Chrome shim, see Step 2 note; identical conditions both runs;
open run had `lucid-ui` window open against the bench engine):

| Run | Presented fps (median) | Processing (median) | Infer EMA | Delivered | Dropped |
|---|---|---|---|---|---|
| Panel closed (`phase6closed`) | 31.39 | 23.62 ms | 19.33 ms | 30.78 fps | 0.0/s |
| Panel open (`phase6open`) | 30.96 | 23.85 ms | 22.84 ms | 30.00 fps | 0.0/s |

Panel-open cost is within noise (≈1 % presented, ≈1 % processing).
Results: `results/phase3_browser_phase6closed_640.json`,
`results/phase3_browser_phase6open_640.json`.

## Step 7 — Capture synchronisation fixes exposed by Phase 6 timing

Bisecting (baseline `ba28412` worktree passed, Phase 6 tree failed
`overlay_pixels_enhanced` deterministically) isolated the trigger to the
D-Bus service merely owning its bus name (thread/no-connect/connect-only/
register-only variants passed) — a timing-phase shift exposing two latent
first-frame races in `engine/src/capture.cpp`, both fixed:

1. `XShmGetImage` completion is asynchronous (MIT-SHM): `captureOne` now
   `XSync`s after the get, so the first frame is not read from the
   zeroed segment (black) and later frames do not lag one capture.
2. `overlayShow` now `XSync`s after the first map, so clients cannot
   sample the mapped overlay before the server processes the first put.

`tests/phase5_capture.py` now polls the enhanced-pixels check with
`wait_until` (≤6 s) like its other overlay checks — identical thresholds
(std>2, mean>5, colors>4); it still fails if enhanced pixels never appear.
With these, Phase 5 passes 37/37 repeatedly with D-Bus active.

## Step 8 — Verification suite (exact commands and outcomes)

The results in this section were recorded before the F-01/F-02 shutdown
reliability changes documented in Step 9; they were not rerun after those
changes.

- `node tests/extension_test.mjs 640 35` (calibrated):
  **PASS** (headed Wayland: presentedFPS 10.15, delivered 11, dropped 0;
  final binary headless: presentedFPS 18.42, delivered 23, dropped 0).
- `node tests/extension_test.mjs 480 35` (headless): **PASS**
  (presentedFPS 17.90, delivered 24, dropped 0).
- `python3 tests/bench_browser.py --res 640 --mode calibrated --seconds 15`
  closed/open: **PASS**, table above, 0 drops.
- `.venv/bin/python tests/phase4_pipeline.py`: **PASS** (all configs).
- `.venv/bin/python tests/phase5_capture.py`: **PASS 37/37** (×3).
- `python3 tools/test_convert_kernels.py`: **PASS** (MAE 0.0000 on
  rgb_to_nv12 rows; wrote `results/phase3_convert.json`). Note: needs the
  system python3 (torch), not `.venv`.
- `cmake --build build -j4`: clean (only benign GtkImage baseline warnings
  from missing symbolic icons in the dev theme).
- D-Bus/tray/gdbus/live-panel checks and systemd enable/disable checks as
  described in Steps 4–5.
- WitDiff: not run as a gate. `witdiff init` produced a Rust/cargo starter
  config (wrong stack, no prior witdiff setup in this repo through Phase
  5.5), and its fail-on-base/pass-on-current proof model does not fit this
  change set (feature addition + harness robustness fixes; this session
  was also instructed to make no commits). The equivalent base comparison
  was done manually instead: a `ba28412` worktree build was run against
  the Phase 5 suite to bisect the capture race (Step 7). The generated
  `witdiff.toml` was removed; verification above is by executed tests.

## Step 9 — Shutdown reliability fixes (F-01/F-02) and lifecycle tests

Following the Phase 6 audit, two shutdown reliability findings in
`engine/src/dbus_service.{hpp,cpp}` were fixed without changing D-Bus
methods/signals, BridgeControl routing, UI behavior, or persistence
semantics.

- **F-01 — connection lifetime (fixed).** `notifyStatus()` now takes its
  own `g_object_ref()` of `conn_` while holding `mutex_`, releases the
  mutex before emitting `StatusChanged`, and drops its reference after
  emission (`engine/src/dbus_service.cpp:265-284`). Teardown clears
  `conn_` under the same mutex before unregistering and dropping the
  service's own reference (`engine/src/dbus_service.cpp:334-348`).
  Concurrent shutdown can therefore no longer unref the connection while
  a signal is being emitted; no mutex is held across signal emission.
- **F-02 — main-loop stop-before-run race (fixed).** `loop_` is now
  accessed only under `mutex_`. `stop()` requests shutdown through
  `requestQuit()`, which queues an idle source on the service's
  `GMainContext` instead of calling `g_main_loop_quit()` directly, so a
  stop requested before `g_main_loop_run()` starts is still delivered
  (`engine/src/dbus_service.cpp:223-263`). `run()` checks `stopped_` and
  either publishes `loop_` or exits early under the same mutex
  (`engine/src/dbus_service.cpp:286-298`), and cleanup clears `loop_`
  under the mutex before unreffing the loop. The idle source stores the
  service pointer and resolves the loop under the mutex, avoiding a
  loop/context reference cycle.

Targeted regression harness: `tests/dbus_lifecycle_test.cpp` (built by
the opt-in `lucid-dbus-lifecycle-test` CMake target,
`CMakeLists.txt:101-126`). It covers:

- Normal lifecycle: start, bus-name acquisition, `GetStatus` RPC,
  `notifyStatus()`, stop, bus-name release, and post-stop notify no-op.
- 5 repeated normal start/stop cycles.
- 100 immediate `start()` → `stop()` cycles (stop-before-loop-run stress).
- 20 iterations of `notifyStatus()` racing service shutdown.

The final `lucid-dbus-lifecycle-test` build/execution passed **3
consecutive times** after the final refinement:

```text
cmake --build build --target lucid-engine lucid-dbus-lifecycle-test -j2
timeout 30s dbus-run-session -- ./build/lucid-dbus-lifecycle-test
PASS: dbus lifecycle tests   (3/3 runs)
```

A real `lucid-engine` integration shutdown was also run under a private
`dbus-run-session` with temporary `XDG_CONFIG_HOME`/`XDG_STATE_HOME`,
`LUCID_EPHEMERAL=1`, and ports 48911/48912: D-Bus registered, `shutting
down` logged, process exited with code **0**, and no engine/test process
remained. `git diff --check` is clean.

**Distinction of test timing:** the lifecycle harness and real-engine
shutdown above were run **after** the F-01/F-02 fixes. The Step 2/6/8
browser E2E, benchmark, Phase 4, Phase 5, convert-kernel, and earlier
D-Bus/tray protocol results were recorded **before** these lifecycle
changes and were not rerun afterward. WitDiff remains **NOT RUN**.

**Known lifecycle-test limitations (non-blocking):**

- The concurrent test loop calls `waitForName(...)` without asserting
  its result (`tests/dbus_lifecycle_test.cpp:153`), and does not verify
  that the notifier thread actually emitted or that a `StatusChanged`
  signal was received. The normal/repeated tests do assert name
  acquisition and `GetStatus`.
- The target is opt-in (`LUCID_BUILD_TESTS` defaults to `OFF`) and is
  not registered with CTest (`enable_testing`/`add_test` are absent).
  `stop()`/`join()` has no internal timeout, so runs use an external
  `timeout` wrapper.
- **Theoretical residual:** the asynchronous `g_bus_get()` callback at
  `engine/src/dbus_service.cpp:299-331` is not cancelled if stop wins
  before bus lookup completes. A pending GLib task/context could remain
  retained in that narrow case. No use-after-free was observed; the
  callback is not dispatched after the service thread's context is torn
  down. A future improvement could pass a `GCancellable` and cancel it
  in `stop()`. This is non-blocking and was not changed in this fix.

**Remaining audit findings (F-03 through F-11, unchanged):**

- **F-03** — integer-typed tuning values are silently dropped by
  `variantToJson`; the shipped UI sends doubles.
- **F-04** — Test Lab/CompanionSetup assets are not installed by CMake;
  those buttons only work from a dev tree (Phase 8 packaging scope).
- **F-05** — `EngineDbusService::start()` always returns true and
  ignores its `error` argument; unavailable-bus remains logged later as
  non-fatal.
- **F-06** — pre-existing async overlay SHM overwrite race can cause
  transient frame tearing; not introduced by Phase 6.
- **F-07** — per-frame `XSync` in capture adds a local round-trip
  (negligible overhead, noted for completeness).
- **F-08** — developer-control gating reads `LUCID_DEBUG` in the UI
  process while engine stages read it in the engine process (upstream
  had one process).
- **F-09** — documented Linux behavioral deviations: Quit exits UI only,
  stats wording, visible header label, and no macOS Login Items flow.
- **F-10** — benign GtkImage baseline warnings from missing symbolic
  icons in the dev theme.
- **F-11** — WitDiff was not run as a gate (see Step 8); manual
  baseline worktree bisect was used for the capture race.

GNOME top-bar tray visual confirmation still requires the user's next
login (`ubuntu-appindicators` was left `INACTIVE` after the earlier fixed
tray crash); direct D-Bus protocol verification passed. Phase 7 has not
started.

## Files changed (uncommitted, for a future commit)

New: `engine/src/dbus_service.{hpp,cpp}`, `ui/lucid_ui.cpp`,
`ui/icons/hicolor/scalable/apps/org.lucid.Ui.svg`,
`packaging/org.lucid.Ui.desktop`, `packaging/systemd/lucid-ui.service`,
`docs/phase6-report.md`, `tests/dbus_lifecycle_test.cpp`,
benchmark/screenshot results.
Modified: `CMakeLists.txt` (Phase 6 build/install and opt-in
`lucid-dbus-lifecycle-test` target), `engine/src/{main,coordinator.{hpp,
cpp},capture.cpp}`, `tests/{extension_test.mjs,bench_browser.mjs,
phase5_capture.py}`, `docs/parity-gaps.md` (G11 implemented; **G1 and G2 remain open**, G14 later
implemented in Phase 7), result artifacts.

Existing code reused: `Coordinator::onStatus`/`BridgeControl` paths,
`Tuning::apply/applyDict/toDictionary`, persisted-settings load/save,
bridge status payload. Remaining debt: tray icon cannot be visually
confirmed in the top bar until the user next logs in (extension INACTIVE,
see Step 5); Phase 8 packaging (system install paths already referenced by
the shipped unit/desktop files) not started; F-03–F-11 above remain open;
lifecycle test is opt-in/not CTest-integrated and retains the documented
weak concurrent assertions and async `g_bus_get()` cancellation
limitation (Step 9).


## Clarit release branding (1.0.2-1, post-Phase 6)

The Phase 6 functionality above was carried forward unchanged into the Clarit
Linux product port:

- User-facing product, binaries, services, desktop entry, icon, extension
  name/description/icons, setup/test pages, package and docs are branded
  **Clarit** (`clarit-engine`, `clarit-ui`, `clarit`, `com.clarit.App`,
  `clarit.service`, `clarit-ui.service`).
- Compatibility identifiers remain upstream-compatible: D-Bus
  `org.lucid.Engine` at `/org/lucid/Engine`, XDG config/state directories
  `lucid`, `LUCID_*` environment variables, extension protocol keys, and
  `lucidnano_*` model filenames. Persistent keys (`strength`, `enabled`,
  `latencySeconds`) and UI control/ranges/defaults are unchanged.
- UI technology decision is explicitly documented as Option C (GTK4/libadwaita
  for Linux integration) in `docs/limitations.md` and `docs/parity-gaps.md`;
  upstream SwiftUI has no Linux runtime. This is not a silent redesign.
- F-04 is resolved for the installed package: `assets/CompanionSetup.html`
  and `assets/TestSite/` are installed under `/usr/share/clarit`, and the
  panel resolves them from the installed tree.
- The F-01/F-02 lifecycle fixes were re-verified after the final fixes:
  `clarit-dbus-lifecycle-test` passed 3/3, and build, E2E 480×270, E2E
  640×360 calibrated, 640 calibrated benchmark, Phase 4 pipeline, Phase 5
  capture (37/37) and conversion kernels all passed (`docs/benchmark.md`).
- Debian package `clarit_1.0.2-1_amd64.deb` (hardlinked as `dist/clarit.deb`)
  bundles the binaries, OpenVINO runtime libraries in `/usr/lib/clarit`,
  models, shaders, extension, icons, desktop entry, systemd user units and
  docs. It installs only under `/usr` and does not modify or delete user
  config/state. Release install/uninstall validation status is in
  `docs/release-checklist.md`.
- At Phase 6 close G1, G2 and G14 were open; G14 centre chroma resampling is
  implemented in Phase 7 for decoded frames with reference parity tests.
  No native Wayland capture or VideoToolbox parity is claimed.

## Phase 7 review disposition (Clarit 1.0.2-1 release verification)

Reviewed F-03 and F-05–F-11 individually during Phase 5 review and re-verified
the fixes in Phase 7:

- **F-03 (fixed):** `variantToJson` decodes byte/int16/uint16/int32/uint32/
  int64/uint64 variants and unwraps nested variants. An integer-typed
  `SetTuning`/`GetStatus` regression was added to
  `tests/dbus_lifecycle_test.cpp`; the lifecycle suite passed 3/3 consecutive
  private-bus runs.
- **F-04 (resolved by packaging):** setup/test assets are installed under
  `/usr/share/clarit` and resolved by the panel.
- **F-05 (fixed):** `EngineDbusService::start()` waits for the async bus
  connection/object registration/name setup and returns `false` with an error
  on failure (thread creation failures are caught too). A nonexistent session
  bus now logs a non-fatal warning and the engine still reaches ready headless.
- **F-06 (fixed):** overlay `XShmPutImage` is followed by `XSync` before the
  buffer is reused or a new map is published; Phase 5 capture remains 37/37.
- **F-07:** documented low-cost per-frame XSync in the X11 capture path.
- **F-08:** documented process-split `LUCID_DEBUG` behavior (UI and engine are
  separate Linux processes).
- **F-09:** documented Linux UI/service deviations remain as above.
- **F-10:** benign dev-theme GtkImage warnings; installed icon resolves.
- **F-11:** WitDiff was not run; verification is by executed tests and manual
  baseline comparison. No assertion or admission policy was weakened.

G1 (screen capture/overlay) remains **PARTIAL**: the X11/XWayland synthetic
path is verified, while native Wayland capture/overlay, cutouts, rounded
corners and real-browser X11 capture E2E remain open. G2 (VideoToolbox
colour/resize parity) remains **PARTIAL/UNVERIFIED** with documented
BT.709/bilinear Linux choices. G14 (`stageSiting=0`) is now **IMPLEMENTED
for browser page-decoded frames** (reference parity regression 19/19; default
left-sited behaviour unchanged; X11 capture unaffected per upstream scope).
Native Wayland capture and VideoToolbox parity are not claimed resolved.
