# Clarit 1.0.2-1 release checklist

Status legend: **PASS** = executed and verified in this workspace;
**BLOCKED/NOT RUN** = explicitly not executed, with reason recorded.

## Deliverables

| Deliverable | Path | Status |
|---|---|---|
| Debian package | `dist/clarit_1.0.2-1_amd64.deb` (hardlink `dist/clarit.deb`) | PASS (built, `dpkg-deb` validated, extracted-tree executed, fake-root install/purge, packaged-engine E2E/benchmarks, G14 final build). Real install/removal PASS on an earlier 1.0.2-1 build; final rebuilt artifact real reinstall BLOCKED by polkit password auth failure in this session (see final report). |
| Companion extension ZIP | `dist/clarit-companion-1.0.2.zip` | PASS (built, unzip-tested, loaded by Chrome in E2E) |
| Clarit engine/UI binaries | `/usr/bin/clarit-engine`, `/usr/bin/clarit-ui`, `/usr/bin/clarit` in package | PASS in package/extracted tree (final real system install blocked as above) |
| Branding assets | desktop entry `com.clarit.App`, icons SVG/48/128/256, `clarit.service`, `clarit-ui.service` | PASS |
| Docs | `README.md`, `NOTICE`, `LICENSE`, `THIRD-PARTY-NOTICES.txt`, packaged `docs/{install,uninstall,hardware,limitations,benchmark,parity-gaps,phase6-report,changelog,release-checklist}.md`, plus repository report `docs/final-release-report.md` (written after the final package build, so not embedded to avoid a self-referential checksum) | PASS |
| Checksums | `dist/SHA256SUMS` | PASS (`sha256sum -c` after final build; values in `dist/SHA256SUMS` and `docs/final-release-report.md`) |
| Upstream untouched | `upstream/` unchanged at `3938a83cc79704b21451b451894c9883122ae27c` | PASS |
| No external publishing | no store publish, upload, commit, or push performed | PASS |

## Functional and regression verification

Executed sequentially on the validated machine (Ubuntu 26.04.1, Intel UHD
Graphics, 7.6 GiB RAM), with isolated XDG config/state for release tests:

- Build targets `clarit-engine`, `clarit-ui`, `clarit-dbus-lifecycle-test`,
  `clarit-colour-siting-test` **PASS**; `clarit-engine --version` prints
  `clarit-engine 1.0.2 (Linux)`; `clarit-ui --version` prints
  `clarit-ui 1.0.2 (Linux)`; extracted package binaries print the same.
- G14 centre-chroma reference regression (`./build/clarit-colour-siting-test`,
  `tests/colour_siting_test.cpp`, upstream Swift algorithm transcription):
  **PASS 19/19** (`results/phase7/colour_siting_g14.log`) across even/odd
  dimensions, edge clamping, 0..255 values and truncated-input rejection.
  `Coordinator::routerLoop` applies it to decoded frames when
  `stageSiting <= 0.5`; default left-sited path unchanged and X11 capture
  unaffected (upstream scope).
- D-Bus lifecycle regression incl. F-01/F-02 and F-03 integer-typed tuning:
  `timeout 45s dbus-run-session -- ./build/clarit-dbus-lifecycle-test`
  **PASS 3/3 consecutive runs**.
- F-05 headless bus-failure check: extracted final engine with nonexistent
  session bus logs a non-fatal warning, reaches `clarit-engine ready`, and
  shuts down cleanly.
- Tray dbusmenu regression (`tests/tray_menu_test.py`, 31 checks: SNI
  properties, GetLayout nesting, GetGroupProperties variants/filtering,
  AboutToShow, Event clicks, Open panel, Quit, no GLib criticals) **PASS
  31/31** on `./build/clarit-ui` (`results/phase7/tray_menu_final.log`) and
  **PASS 31/31** on the final extracted package UI
  (`results/phase7/tray_menu_extracted_final.log`).
- Branded packaged extension E2E (release ZIP loaded by Chrome 159 as
  unpacked; final package-extracted engine; 39 checks each with extended
  auth/session/compare/pause/seek):
  - 480×270: **PASS 39/39**, presentedFPS 13.865062823807895, processing
    20.194498568600583 ms, stats `14 fps presented · 36 ms p95`, canvas
    960×540 hash 475263, screenshot 500,362 B, bridge offered/delivered 25/25
    (dropped 0), pause/seek delivery 31/31 (dropped 0).
  - 640×360 calibrated: **PASS 39/39**, presentedFPS 15.955703759267816,
    processing 74.04164502650883 ms, stats `16 fps presented · 74 ms p95`,
    canvas 1280×720 hash 471166, screenshot 491,608 B, bridge offered/delivered
    22/22 (dropped 0), pause/seek delivery 23/23 (dropped 0).
  - Raw: `results/phase7/e2e_{480,640}_pkg.json` and console/engine/chrome
    logs. Pre-G14 package evidence is preserved under
    `results/archive_phase7_pre_g14/`; earlier build-engine E2E results remain
    `results/phase7/e2e_{480,640}_final.json`.
- Fallback-path extended E2E (480×270, final package engine, 39/39 each, 0 drops):
  - CPU inference (`LUCID_DEVICE=cpu`): presented 12.601622757491551,
    65.1692 ms, stats `13 fps presented · 97 ms p95`, delivery 12/12;
    `results/phase7/e2e_480_cpu.json`.
  - RemoteContext disabled (`LUCID_REMOTE_TENSOR=0`): presented
    22.57248747065012, 36.2735 ms, stats `23 fps presented · 66 ms p95`,
    delivery 24/24; `results/phase7/e2e_480_remoteoff.json`.
  - GPU colour conversion disabled (`LUCID_GPU_CONVERT=0`): presented
    12.040717549927674, 62.7278 ms, stats `12 fps presented · 52 ms p95`,
    delivery 12/12; `results/phase7/e2e_480_gpuconvoff.json`.
- Browser benchmark (calibrated, 15 s, final G14 package-extracted engine):
  - 480×270: presented median **31.133140025915672 fps**, processing
    **14.884803350730024 ms**, p50/p95/p99 **34.70/42.70/44.20 ms**, delivered
    30.78 fps, **0 dropped/s**, stage infer p50/p95 10.95/11.59 ms.
  - 640×360: presented median **28.0354548388135 fps**, processing
    **26.51611383628832 ms**, p50/p95/p99 **69.50/89.30/92.60 ms**, delivered
    27.78 fps, **0 dropped/s**, stage infer p50/p95 23.86/27.51 ms.
  - Outputs `results/phase3_browser_phase7g14_{480,640}.json`,
    `results/phase7/bench_{480,640}_g14.log`; pre-G14 results preserved under
    `results/archive_phase7_pre_g14/` and earlier build-engine outputs as
    `results/phase3_browser_phase7final_{480,640}.json`.
- Phase 5 capture after F-06 overlay XSync and G14 final changes: **PASS 37/37**
  (`results/phase7/capture_after_g14.log`; earlier log preserved as
  `results/phase7/capture_after_xsync.log`).
- Phase 4 pipeline (10/10 configurations) and conversion kernels: **PASS**
  in the prior regression suite; final changes did not touch kernel math.
- UI controls/compare/tuning/launch-at-login (build `clarit-ui` with isolated
  XDG, `LUCID_DEBUG=1`, AT-SPI + desktop pointer): structure/labels/quality
  presets/ranges/defaults verified; strength preset applies live and persists
  `strength`; header enable switch toggles live and persists `enabled`;
  sharpness slider set to 1.1 reaches engine and displays 1.10; Reset restores
  `Tuning::load` defaults (sharpness 0.2, fine 0.25, etc.); developer stage
  checkbox Oklab toggles `stageOklab` 0↔1 and Reset restores; hold-to-compare
  button sets engine comparing true/enhancing false with status `Showing
  original video` and hides surface, then restores; launch at login switch
  enables/disables `clarit.service` + `clarit-ui.service` via systemd user
  symlinks and is restored disabled. Summary: `results/phase7/ui_checks.json`;
  fresh Clarit-branded screenshots: `results/phase7/ui_panel.png`,
  `ui_paused.png`, `ui_debug.png`.
- UI-open vs UI-closed (preserved Phase 6 calibrated 640×360 runs): panel
  open 30.959 FPS / 23.85 ms / 0 drops; closed 31.389 FPS / 23.62 ms / 0 drops.
  Final benchmark median RSS: engine ~121 MB / ~129 MB and Chrome ~1144 MB /
  ~2137 MB at 480×270 / 640×360.
- Static checks: `sh -n packaging/clarit packaging/build-deb.sh` PASS;
  `desktop-file-validate packaging/com.clarit.App.desktop` PASS (only hint
  about multiple main categories); `unzip -t dist/clarit-companion-1.0.2.zip`
  PASS.

## Package validation performed

- `dpkg-deb --info`/`--contents`: control fields correct (`Package: clarit`,
  `Version: 1.0.2-1`, `Architecture: amd64`, dependencies and installed size
  populated); all entries are confined to `/usr`; no paths under `/home`,
  `/root`, `/etc`, `/var` or `/tmp`; binaries, units, desktop entry, icons,
  models, shaders, extension copy/ZIP, docs and licenses present.
- Extracted final package tree (`dpkg-deb -x`):
  - `clarit-engine` RUNPATH is `$ORIGIN/../lib/clarit`; `ldd` resolves
    `libopenvino.so.2651` from the bundled `/usr/lib/clarit` directory (no
    missing libraries); `clarit-ui` has no stale RPATH.
  - Final extracted `clarit-engine` reaches `clarit-engine ready` with
    isolated XDG and `LUCID_EPHEMERAL=1`; with a nonexistent session bus it
    logs the F-05 warning and continues headless.
  - Final extracted `clarit-ui` passes `tests/tray_menu_test.py` 31/31 on a
    private session bus; both extracted binaries print version 1.0.2.
- Fake-root `dpkg` cycle on the final package (`--root`, `--admindir`,
  `--log`, `--force-not-root --force-script-chrootless --force-depends`):
  install configured as `install ok installed clarit 1.0.2-1 amd64`; package
  files present and docs include the F-03 disposition; purge removed `/usr`
  package files; pre-existing fake user config/state preserved byte-for-byte.
  `--force-depends` was used only because the empty fake root has no
  dependency database.
- Real-system package cycle via polkit (`pkexec`):
  - For an earlier 1.0.2-1 build, `pkexec apt-get remove -y clarit` completed
    rc 0 and `pkexec apt-get install -y dist/clarit_1.0.2-1_amd64.deb`
    completed rc 0; removing preserved `~/.config/lucid/settings.json` and
    `~/.local/state/lucid/{bridge.token,device-calibration.json}`
    byte-for-byte against backup.
  - After the Phase 7 F-03/F-05/F-06 fixes and final rebuild, a real reinstall
    was attempted with `pkexec apt-get install -y
    "$PWD/dist/clarit_1.0.2-1_amd64.deb"`. The session was initially locked;
    after `loginctl unlock-session` the polkit dialog displayed the correct
    apt-get command, but PAM authentication failed (empty/invalid password:
    `pam_unix: auth could not identify password for [adib]`; polkitd logged
    `FAILED to authenticate` at 13:42:08 and 13:43:22) because the session is
    non-interactive for credential entry. The final package is therefore
    currently **not installed** system-wide; final artifact validation is by
    extracted-tree execution, fake-root dpkg, packaged-extension E2E and
    benchmark runs above. On a normal desktop run
    `sudo apt install ./dist/clarit_1.0.2-1_amd64.deb`.
- `sha256sum -c dist/SHA256SUMS` PASS after the final build; exact final hashes
  are in `dist/SHA256SUMS` and `docs/final-release-report.md`.

## Branding and parity checks

- User-facing branding is Clarit everywhere checked: desktop entry, icon,
  window title/header/tray text, about/version menu, service units, launcher,
  package metadata, extension manifest name/description/icons, CompanionSetup
  and TestSite pages, docs and README.
- Preserved upstream UI behavior: layout, control labels, Clean/Subtle/
  Standard/Strong quality presets, slider ranges/defaults, hold-to-compare,
  tray menu items/order, Reset/Quit, and persisted keys (`strength`, `enabled`,
  `latencySeconds` in `~/.config/lucid/settings.json`).
- Internal compatibility identifiers intentionally retained:
  `org.lucid.Engine` at `/org/lucid/Engine`, XDG `lucid` dirs, `LUCID_*` env
  vars, upstream extension protocol keys, and `lucidnano_*` model filenames.
- UI technology decision explicitly documented in `docs/limitations.md` and
  `docs/parity-gaps.md` (Option C: GTK4/libadwaita for Linux integration,
  preserving upstream behavior; SwiftUI unavailable on Linux).
- **G1 and G2 remain open** as documented; native Wayland capture and
  VideoToolbox parity are not claimed. **G14 is implemented** for decoded
  frames with the 19/19 reference parity test and unchanged left-sited default.
  G1 feasibility review found portal ScreenCast/PipeWire available only with
  interactive selection, and GNOME Wayland cannot position click-through
  overlays (no `zwlr_layer_shell_v1`); no unreliable workaround was added.
- Findings: F-01/F-02 fixed earlier; **F-03, F-05, F-06 fixed** and
  regression-tested; F-04 resolved by installed branding pages; F-07–F-11
  remain documented limitations/deviations (per-frame X11 `XSync`,
  process-split `LUCID_DEBUG`, Linux Quit/wording/header/login deviations,
  benign dev-theme icon warnings, WitDiff not used as a gate).

## NOT RUN / remaining limitations

- **Final rebuilt `.deb` real-system install/removal** via `pkexec` (blocked
  by polkit password authentication failure in this session; see above).
  Earlier-build real install/removal and final extracted/fake-root validation
  completed.
- Native Wayland screen capture/overlay and real-browser X11 capture E2E
  (G1 partial; only synthetic X11/XWayland Phase 5 path verified).
- GNOME top-bar tray visual confirmation after a fresh relogin
  (`ubuntu-appindicators@ubuntu.com` extension was inactive after an earlier
  fixed crash); direct D-Bus StatusNotifierItem/dbusmenu protocol verification
  passed 31/31.
- VideoToolbox parity comparison (G2 unverified; no macOS reference; macOS
  only, not a Linux functional blocker). G14 decoded-frame centre chroma
  resampling is implemented and reference-tested; X11 capture remains
  unaffected per upstream scope.
- Real macOS hardware/OS and other GPU/CPU distributions; single-machine
  validation only.
- Hardware matrix beyond this validated Ubuntu 26.04 x86_64 / Intel UHD
  machine; 864×480 and 1280×720 remain declined by the unchanged calibrated
  admission policy.
- External extension store/deb repository publishing (not requested).
- WitDiff as a formal gate: not run; verification is by executed tests and
  manual baseline comparison.

## Git / workspace

- No commits, staging, resets, stashes, or pushes were performed.
- `upstream/` remains untouched; release work is in the working tree and
  `dist/` artifacts as listed above.
- User config/state/token were not modified by package install/removal;
  tests used isolated XDG directories. Backup evidence:
  `/tmp/opencode/userdata_backup_phase7/`.
