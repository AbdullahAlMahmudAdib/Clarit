# Clarit release 1.0.2-1

Clarit is the Linux port of Lucid. This release preserves the Lucid control
panel layout, controls, quality presets, tuning ranges, defaults, and persisted
settings keys while shipping native Linux packaging and Clarit branding.

## Added since the Phase 5.5 baseline (`ba28412`)

- Native Linux control panel (`clarit-ui`, GTK4/libadwaita) with the upstream
  `ControlPanel` layout and controls, including enable switch, activity badge,
  Clean/Subtle/Standard/Strong presets, hold-to-compare, picture adjustment
  sliders with upstream ranges/defaults, developer stage controls under
  `LUCID_DEBUG=1`, Reset, Test Lab, and Quit.
- Tray integration via directly exported `org.kde.StatusNotifierItem` and
  `com.canonical.dbusmenu` over GDBus (no GTK3 appindicator dependency).
- Session D-Bus engine service (`org.lucid.Engine` at `/org/lucid/Engine`,
  retained as the internal compatibility interface) backing the panel and tray.
- `clarit-engine` startup/shutdown lifecycle fixes F-01/F-02, with targeted
  lifecycle regression tests (`tests/dbus_lifecycle_test.cpp`, opt-in
  `LUCID_BUILD_TESTS=ON`).
- Capture synchronisation fixes: XShm completion sync before reading the first
  frame, overlay map sync before presentation, and polled Phase 5 overlay check
  with unchanged thresholds.
- Desktop activation entry, Clarit icon set (SVG + 48/128/256 PNG), user
  systemd units `clarit.service` and `clarit-ui.service`, and `clarit` launcher.
- Clarit Companion extension package: branded copy of the upstream extension
  (`extension/clarit-companion`, manifest name/description/icons updated;
  protocol, frame handling and engine compatibility unchanged) packaged as
  `clarit-companion-1.0.2.zip` and installed to `/usr/share/clarit/extension`.
- Clarit-branded setup and test pages (`assets/CompanionSetup.html`,
  `assets/TestSite/`), installed under `/usr/share/clarit`.
- Debian package `clarit_1.0.2-1_amd64.deb` bundling the engine, UI, OpenVINO
  runtime libraries, OpenVINO models, OpenCL shaders, extension, icons,
  desktop entry, systemd user units, and documentation. Installs only under
  `/usr`; does not modify or delete user configuration or state.
- Documentation: install, uninstall, hardware, limitations, benchmark,
  parity-gaps, phase6-report, release-checklist, and attribution/license files
  (`LICENSE`, `NOTICE`, `THIRD-PARTY-NOTICES.txt`, OpenVINO license).

## Fixed

- UI titlebar: the Clarit header is installed as the window titlebar with
  `gtk_window_set_titlebar()` instead of being appended into the content box,
  removing the duplicate set of window controls shown on native Wayland while
  keeping the single Clarit header row.
- F-01: D-Bus connection lifetime across `StatusChanged` emission and teardown.
- F-02: stop-before-run race in the D-Bus service main loop.
- XShm first-frame read and overlay-map presentation races.
- Phase 6 regression: lifecycle test 3/3, 480×270 and calibrated 640×360 E2E,
  browser benchmark, Phase 4 pipeline, Phase 5 capture 37/37, conversion kernels.
- Tray dbusmenu `GetGroupProperties` no longer aborts `clarit-ui`: it now
  returns the spec type `a(ia{sv})`, supports id subsets, empty-id listing,
  unknown-id skipping and `propertyNames` filtering (previously the invalid
  `aia{sv}` type string triggered GLib criticals on the first call).
- Tray `GetLayout` child entries are now single-wrapped variants (`av` items
  containing `(ia{sv}av)`) as `com.canonical.dbusmenu` requires; previously
  each child was double-wrapped, which strict tray hosts cannot parse.
- Added `tests/tray_menu_test.py` (31 checks): StatusNotifierItem properties,
  menu layout nesting, GetGroupProperties variants, AboutToShow,
  Event("clicked"), Open panel, Quit and clean shutdown on a private session
  bus.
- Phase 7 review fixes:
  - F-03: D-Bus tuning parsing accepts all integer value widths (byte, int16,
    uint16, int32, uint32, int64, uint64) and unwraps variants; integer-typed
    `SetTuning` regression added to `tests/dbus_lifecycle_test.cpp`.
  - F-05: `EngineDbusService::start()` reports thread/bus/object-registration
    failures instead of always returning true; an unavailable bus is logged
    non-fatal and the engine continues headless.
  - F-06: overlay `XShmPutImage` is synced before the SHM buffer is reused or
    a new map is published, removing the async overwrite/tearing race; Phase 5
    capture remains 37/37.
- G14 implemented for browser page-decoded frames: `shiftChromaToCenter`
  in `engine/src/colour.cpp` ports upstream `TiledVideoToolboxUpscaler`
  centre chroma resampling and is applied in `Coordinator::routerLoop` when
  `stageSiting <= 0.5`; reference regression `clarit-colour-siting-test`
  (`tests/colour_siting_test.cpp`) passes 19/19 byte-exact checks. Default
  left-sited path is unchanged; X11 screen capture is unaffected (upstream
  applies prepareSource only in `DecodedFrameSource`).
- Final Phase 7 verification: lifecycle 3/3, colour siting 19/19, tray menu
  31/31, Phase 5 capture 37/37, packaged extension E2E 39/39 at 480×270 and
  calibrated 640×360 (zero unexpected drops), 480/640 calibrated browser
  benchmarks (0 drops), explicit CPU-inference / RemoteContext-disabled /
  GPU-colour-conversion-disabled fallback E2E runs (39/39 each, 0 drops),
  build-UI control/compare/tuning checks, extracted-package UI/tray runs, and
  a real-system `.deb` install/removal cycle (earlier 1.0.2-1 build) with user
  settings/state preserved. The final artifact was verified by extracted-tree
  execution and fake-root `dpkg` install/purge; its real reinstall was blocked
  by interactive polkit password authentication failure in the release session
  (documented in `docs/final-release-report.md`).

## Known limitations (unchanged or documented)

- G1: native Wayland capture/overlay is not supported; only the X11/XWayland
  fallback path is implemented and verified synthetically.
- G2: VideoToolbox colour/resize parity is unverified (no macOS reference);
  documented BT.709/bilinear choices are used.
- G14: `stageSiting=0` centre chroma resampling is implemented for browser
  page-decoded frames (reference parity test 19/19); X11 capture is unchanged
  per upstream scope.
- 864×480 and 1280×720 remain declined by calibrated admission policy; 640×360
  is admitted (~22.7 ms vs 33.3 ms budget).
- GTK4/libadwaita panel is the selected Linux UI implementation (Option C):
  upstream SwiftUI has no Linux runtime; behavior, layout, ranges, defaults,
  and persisted keys are preserved and deviations are documented in
  `docs/limitations.md` and `docs/parity-gaps.md`.
- A real-system `.deb` install and removal cycle was verified with `pkexec
  apt-get` for an earlier 1.0.2-1 build; settings, state and token were
  preserved. The final rebuilt artifact was validated by package structure,
  extracted-root execution and fake-root install/purge; its real reinstall was
  blocked by polkit password authentication failure (see
  `docs/final-release-report.md`).
- WitDiff was not used as a gate (wrong-stack scaffold; generation removed).
