# Limitations and known gaps

Clarit 1.0.2-1 is a Linux port of Lucid. Unsupported behaviour is not hidden
or presented as equivalent; the tracked gaps are in `docs/parity-gaps.md`.

## Open parity gaps

- **G1 — Screen capture / overlay fallback: PARTIAL.** The X11/XWayland
  synthetic path is implemented and verified by 37/37 Phase 5 capture checks.
  **Native Wayland capture/overlay is not implemented**, nor are page-control
  cutouts, rounded-corner masking, presentation pacing, real-browser X11
  capture E2E, or occlusion/non-1 DPR testing. Native Wayland browser windows
  are not captured. `LUCID_SCREEN_CAPTURE=0` disables the fallback.
  Feasibility review (2026-12-24): `xdg-desktop-portal` 1.21.1,
  `xdg-desktop-portal-gnome` 50.0 and the PipeWire 1.6.2 runtime are present,
  and the desktop portal exposes ScreenCast, but ScreenCast requires an
  interactive source-selection permission dialog and a PipeWire client
  (`libpipewire-0.3` dev headers are not installed in this build environment).
  More importantly, GNOME Wayland does not expose `zwlr_layer_shell_v1` and
  forbids client-positioned override-redirect top-level overlays, so a portal
  capture alone cannot reproduce the click-through overlay pinned to the
  video rectangle without a compositor-specific extension or permission
  bypass. No unreliable workaround was introduced; the X11/XWayland fallback
  remains the supported verified path.
- **G2 — VideoToolbox colour/resize parity: PARTIAL/UNVERIFIED (macOS-only
  parity target).** VideoToolbox is a macOS framework and is not a Linux
  runtime dependency; Linux uses documented BT.709/bilinear choices (see
  `colour-and-resize.md`). No macOS reference machine was available to probe
  VideoToolbox, so parity is not claimed; non-BT.709 gamut mapping and
  linear-to-709 transfer conversion remain unimplemented.
- **G14 — `stageSiting=0`: IMPLEMENTED for browser page-decoded frames.**
  `shiftChromaToCenter()` (`engine/src/colour.cpp`) reproduces upstream
  `TiledVideoToolboxUpscaler.prepareSource` / `shiftChromaToCenter` (horizontal
  bilinear shift of interleaved NV12 chroma by +0.25 chroma texel with edge
  clamp and round-to-nearest). `Coordinator::routerLoop` applies it to accepted
  decoded frames when `stageSiting <= 0.5`; the default left-sited path
  (`stageSiting=1`, all presets) is unchanged. Upstream calls
  `prepareSource` only from `DecodedFrameSource`, so the X11 screen-capture
  fallback is unaffected by parity. Reference regression
  `clarit-colour-siting-test` (`tests/colour_siting_test.cpp`) matches the
  transcribed upstream Swift algorithm byte-for-byte over even/odd dimensions,
  edge clamping, all 0..255 byte values and truncated-buffer rejection
  (19/19 PASS, `results/phase7/colour_siting_g14.log`).
- **Admission policy:** 864×480 and 1280×720 are declined on the validated
  Intel UHD GPU; 640×360 is admitted (~22.7 ms vs 33.33 ms budget). The policy
  was not weakened for this release.
- **Other gaps G3–G16** remain as recorded in `parity-gaps.md` (remote
  allocation requirements, host readback, WebGPU spike, FP32 history storage,
  `flipCycle`, `shoot`, browser-frame `sourceRect`, default-off filters, and
  kernel reference transcription).

## UI technology decision (explicit, not silent)

Upstream Lucid's UI is native SwiftUI/macOS (`ControlPanel.swift`,
`MenuBarController.swift`, `LucidApp.swift`). SwiftUI has no Linux runtime, so
option A (reuse the original frontend runtime directly) is not available.

For Clarit 1.0 Linux, **Option C was selected**: keep the GTK4/libadwaita
panel (`clarit-ui`) for Linux desktop integration, with the original Lucid
panel layout, controls, labels, quality presets, tuning slider ranges,
defaults, compare behaviour, tray menu order, and persisted keys preserved.
The panel was not quietly redesigned as a generic GTK app; it is a
parity-oriented implementation with the upstream behaviors listed below.

Option B (a lightweight webview shell reusing web components) was not chosen
for this release: it would add a WebKitGTK runtime dependency and a second UI
implementation while the existing GTK4 panel already matches the upstream
control surface and has live D-Bus/tray verification. This decision is
recorded here and in `docs/parity-gaps.md`; a future release may revisit it.

Documented Linux deviations from macOS:

- **Quit** in the panel/tray exits the UI process only; the engine is a
  separate systemd-managed process (macOS quits the app bundle).
- Stats fallback wording uses “on this computer” instead of “on your Mac”.
- The panel uses a visible header label; the macOS status item is a menu-bar
  icon only.
- Launch at login uses `systemd --user` enable/disable for
  `clarit.service` + `clarit-ui.service`; the macOS Login Items approval flow
  is not applicable.
- Tray uses direct `org.kde.StatusNotifierItem` + `com.canonical.dbusmenu`
  over GDBus (no GTK3 appindicator). Top-bar visual confirmation in GNOME is
  still pending the user’s next login (`ubuntu-appindicators@ubuntu.com` session
  extension was left INACTIVE after an earlier fixed development crash);
  the D-Bus protocol was verified directly, including `GetLayout`, property
  reads and `Event` clicks.
- Safari companion is macOS-only and not included; Clarit ships the
  Chrome/Edge Manifest V3 companion.
- Internal compatibility identifiers stay upstream-compatible:
  `org.lucid.Engine`, `/org/lucid/Engine`, XDG dirs `~/.config/lucid` and
  `~/.local/state/lucid`, `LUCID_*` env vars, upstream extension protocol
  keys, and model filenames `lucidnano_*`. User-facing product, package,
  binaries, services, icon, desktop entry, extension name and documentation
  are branded **Clarit**.

## Phase 6 audit findings disposition (Phase 7 review)

- **F-03 — fixed (1.0.2-1).** `variantToJson` now accepts integer-typed
  D-Bus values (byte, int16, uint16, int32, uint32, int64, uint64) and
  unwraps variants, so integer tuning values are no longer dropped. Covered
  by an integer-typed `SetTuning` regression in `tests/dbus_lifecycle_test.cpp`
  (passed 3/3 consecutive runs).
- **F-04 — resolved for release packaging.** Clarit-branded CompanionSetup
  and TestSite pages are installed under `/usr/share/clarit`, and the panel
  resolves them from the installed tree.
- **F-05 — fixed/clarified (1.0.2-1).** `EngineDbusService::start()` now waits
  for session-bus connection, object registration and bus-name setup, returns
  `false` with an error on bus/thread/registration failure, and still lets the
  engine continue headless (logged non-fatal in `main.cpp`). Verified with a
  nonexistent bus socket: `start()` reported the failure and `clarit-engine`
  reached `clarit-engine ready`.
- **F-06 — fixed (1.0.2-1).** The X11 overlay path now syncs after each
  `XShmPutImage` so the server finishes reading the SHM segment before the
  next frame overwrites it, and before newly mapped output is published.
  `tests/phase5_capture.py` passed 37/37 after the change.
- **F-07 — documented limitation.** The X11 capture path keeps a per-frame
  `XSync`; its local round-trip is negligible in the measured capture run.
- **F-08 — documented Linux deviation.** `LUCID_DEBUG` is read independently
  by the UI and engine processes; upstream had a single macOS process.
- **F-09 — documented Linux deviations.** Panel/tray Quit exits the UI only;
  stats wording, visible header label, and systemd login enablement differ
  from macOS as listed above.
- **F-10 — benign dev-theme note.** GtkImage symbolic-icon baseline warnings
  can appear in the development theme when an icon is missing; the installed
  Clarit icon resolves the mark.
- **F-11 — not run as a release gate.** WitDiff was not used (the generated
  config was a wrong-stack Rust scaffold and was removed); verification was
  by executed tests and manual baseline comparison.

## Package and distribution limitations

- A real-system `.deb` install and removal cycle was verified with
  `pkexec apt-get install`/`pkexec apt-get remove` for an earlier 1.0.2-1
  build on the validated machine; user `~/.config/lucid` and
  `~/.local/state/lucid` files (settings, token, calibration) were preserved
  byte-for-byte. The final rebuilt artifact was then validated by package
  structure, extracted-tree execution and fake-root `dpkg` install/purge;
  its real-system reinstall was blocked by interactive polkit password
  authentication failure in the release session (see
  `docs/final-release-report.md`). Run `sudo apt install ./dist/clarit_1.0.2-1_amd64.deb`
  on the target system for a normal real install.
- No extension store publication is performed; install via **Load unpacked**
  from `/usr/share/clarit/extension` or the release ZIP.
- Native Wayland screen capture is not claimed or supported.
