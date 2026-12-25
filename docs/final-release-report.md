# Clarit 1.0.2-1 — Final Release Verification Report

Date: 2026-12-24 (follow-up G14 validation session)  
Machine: Ubuntu 26.04.1 x86_64, Intel Core i5-1235U (12 logical CPUs),
Intel UHD Graphics Alder Lake GT2, 7.6 GiB RAM, OpenVINO 2026.5.1,
OpenCL 26.05.037020, GNOME 50.1 Wayland (`DISPLAY=:0` XWayland),
Google Chrome 159.0.8154.112.

## A. Overall verdict

**READY WITH CAVEATS.**

The final G14-inclusive artifacts pass the tested release scope: build and
regression tests, package integrity, extracted-tree and fake-root package
cycles, packaged-extension E2E, calibrated browser benchmarks, fallback-path
E2E, reference parity tests, and documentation/version checks. The remaining
caveats are explicit: the final rebuilt `.deb` could not be installed into the
real system filesystem because interactive polkit password authentication
failed in this non-interactive session; G1 native Wayland capture/overlay
remains PARTIAL/unsupported; G2 VideoToolbox parity remains UNVERIFIED
(macOS-only reference); the GNOME top-bar tray visual after relogin and
broader hardware matrix remain unverified. G14 (`stageSiting=0`) is now
implemented and reference-tested for browser page-decoded frames.

No tests, thresholds, admission policies or model accuracy values were
weakened. No commit, stage, push, reset or stash was performed.

### Status distinction

| Status | Items |
|---|---|
| **Implemented and tested** | Clarit engine/UI/package/extension; F-01/F-02/F-03/F-04/F-05/F-06 fixes; **G14 decoded-frame centre chroma resampling**; UI controls/ranges/defaults/persistence/compare/launch-at-login; D-Bus/tray protocol; packaged extension auth/admission/E2E/compare/pause/seek; unchanged admission policy; CPU / RemoteContext-off / GPU-conversion-off fallbacks; fake-root package cycle; build and extracted binaries |
| **Partially tested / limited** | X11/XWayland synthetic capture/overlay (G1); GNOME top-bar tray rendering after relogin (direct SNI/dbusmenu verified); single-machine hardware validation; final real-system package install blocked by polkit auth |
| **Untested** | macOS/VideoToolbox reference parity (G2); other Linux distributions/GPUs/CPUs/Wayland compositors; real-browser X11 capture E2E; post-relogin top-bar visual; external publishing |
| **Unsupported** | Native Wayland screen capture and positioned click-through overlay; non-BT.709 gamut/linear-transfer conversion; `flipCycle` experiment; comparison shooter unless enabled; 864×480 / 1280×720 declined by calibrated admission policy; macOS Safari companion |

## B. Verified components

- **Engine/UI build:** `clarit-engine`, `clarit-ui`, `clarit-dbus-lifecycle-test`,
  `clarit-colour-siting-test`; versions `clarit-engine 1.0.2 (Linux)` and
  `clarit-ui 1.0.2 (Linux)` in build and extracted package binaries.
- **Lifecycle/D-Bus:** F-01/F-02 lifecycle and F-03 integer-typed tuning
  regression PASS 3/3 consecutive private-bus runs; F-05 nonexistent-bus
  headless path logs warning and reaches `clarit-engine ready`.
- **G14:** upstream `TiledVideoToolboxUpscaler.prepareSource` /
  `shiftChromaToCenter` ported as `shiftChromaToCenter()` in
  `engine/src/colour.cpp`; `Coordinator::routerLoop` applies it to accepted
  page-decoded frames when `stageSiting <= 0.5`; default `stageSiting=1` path
  unchanged; X11 capture unaffected because upstream calls `prepareSource`
  only in `DecodedFrameSource`. Reference regression
  `tests/colour_siting_test.cpp`: **19/19 PASS**, byte-exact over even/odd
  sizes, edge clamp, full 0..255 values and truncated-buffer rejection
  (`results/phase7/colour_siting_g14.log`).
- **UI/tray:** full build-UI control/compare/tuning checks in
  `results/phase7/ui_checks.json`; tray dbusmenu 31/31 on build UI and final
  extracted package UI.
- **Extension/package:** ZIP integrity, manifest/permissions/service worker/
  icons/pages, packaged-extension 39/39 E2E at 480×270 and calibrated 640×360,
  zero drops; package metadata/checksums/fake-root cycle; license and
  attribution files present.
- **Artifact rebuilt after UI titlebar fix (same release 1.0.2-1):** user
  reported duplicate window controls on native Wayland. `ui/clarit_ui.cpp`
  now installs the header with `gtk_window_set_titlebar()` instead of appending
  it to the content box. Verified by a native Wayland screenshot showing one
  header row and extracted-package `tests/tray_menu_test.py` 31/31. Engine and
  extension artifacts are unchanged; this rebuilt package is the current
  `dist/` artifact and still requires interactive `sudo`/polkit install on the
  target system.
- **Fallbacks/hardware:** CPU inference, RemoteContext-disabled and
  GPU-colour-conversion-disabled E2E runs all 39/39 with 0 drops; details in
  section I and `docs/hardware.md`.

## C. Actual real-system Debian installation evidence

- **Final artifact:** `dist/clarit_1.0.2-1_amd64.deb`, size 41,236,552 bytes,
  SHA-256 `85bd1ddb64a494b883e4dfd033fe9a56e37d8bec3526e6c52b9003c4f61cb413`
  (hardlink `dist/clarit.deb` same hash). `dpkg-deb --info` reports package
  `clarit`, version `1.0.2-1`, arch `amd64`, installed size 173028 KiB,
  expected GTK4/libadwaita/GIO/X11/OpenCL/OpenVINO-related dependencies;
  `dpkg-deb --contents` shows all entries under `/usr` (no `/home`, `/root`,
  `/etc`, `/var` or `/tmp` paths).
- **APT simulation:** `apt-get -s install "$PWD/dist/clarit_1.0.2-1_amd64.deb"`
  → `0 upgraded, 1 newly installed, 0 to remove`; no unrelated package is
  removed or upgraded (the `automatically installed and no longer required`
  list is informational only; no autoremove was invoked).
- **Extracted package validation:**
  - `dpkg-deb -x` extracted `clarit-engine` SHA-256
    `33a02cfb4b477781855769c9fcfab17a9e42ca84552613c6965eb50155d8ea2f`
    and `clarit-ui` SHA-256
    `cd4d86c46b28d5bfa7cb36bcd02aa6afb844fa40883705942472512918f911f1`;
    both print version 1.0.2 (Linux).
  - Engine RUNPATH `$ORIGIN/../lib/clarit`; `ldd` resolves bundled
    `libopenvino.so.2651` from `/usr/lib/clarit` with no missing libraries;
    models/shaders resolve from `/usr/share/clarit`.
  - Extracted engine with nonexistent session bus logs F-05 warning and
    reaches ready; extracted UI passes `tests/tray_menu_test.py` 31/31.
  - Package assets present: `/usr/share/applications/com.clarit.App.desktop`,
    icons SVG/48/128/256, `clarit.service`, `clarit-ui.service`,
    `/usr/share/clarit/CompanionSetup.html`, `/usr/share/clarit/TestSite/`,
    `/usr/share/clarit/extension/`, `/usr/share/doc/clarit/` docs/licenses.
- **Fake-root `dpkg` cycle on final package:** install rc 0 →
  `clarit 1.0.2-1 install ok installed` with extracted binary hashes above;
  purge rc 0 removed `/usr` package files; fake user settings/token preserved
  byte-for-byte. `--force-depends` only because the empty fake root has no
  dependency database.
- **Real-system cycle history and final attempt:**
  - An **earlier 1.0.2-1 build** (before Phase 7 G14/final fixes) completed
    real `pkexec apt-get install` and `pkexec apt-get remove`; removal
    preserved `~/.config/lucid/settings.json`,
    `~/.local/state/lucid/bridge.token`, and
    `~/.local/state/lucid/device-calibration.json` byte-for-byte against
    `/tmp/opencode/userdata_backup_phase7/` (hashes unchanged:
    settings `dcd99d3c…`, token `c1d66687…`, calibration `b270ccaf…`).
  - Earlier final-rebuild attempts at 13:42 and 13:43 failed polkit PAM
    authentication (`pam_unix(polkit-1:auth): auth could not identify password
    for [adib]`; `polkitd: FAILED to authenticate`).
  - Follow-up final attempt at 16:26–16:27 on this final package:
    `timeout 60s pkexec apt-get install -y "$PWD/dist/clarit_1.0.2-1_amd64.deb"`
    → rc 124; journal shows the same PAM failure (`conversation failed`,
    `auth could not identify password for [adib]`); `dpkg-query` confirms
    **no `clarit` package is installed** and `/usr/bin/clarit-engine`/`ui` are
    absent. No credential guessing or repeated dialog attempts were made.
  - **Therefore the final `.deb` was NOT installed on the real machine in
    this session.** The validated real-system install evidence is the earlier
    1.0.2-1 build cycle; final artifact evidence is extracted-tree, fake-root,
    packaged-engine E2E/benchmark and fallback tests. On a normal interactive
    desktop run `sudo apt install ./dist/clarit_1.0.2-1_amd64.deb`.

## D. Desktop UI verification

- Option C GTK4/libadwaita panel, not a silent redesign. Build UI
  (`build/clarit-ui` SHA-256 `811484e3…`) verified with isolated XDG,
  `LUCID_DEBUG=1`, `GDK_BACKEND=x11`, `DISPLAY=:0`; final package UI has the
  same source (binary hash `cd4d86c4…`) and passes tray/version checks.
- Window 571×700 titled **Clarit**; header title/tagline/enable switch;
  READY / ENHANCING LIVE / PAUSED badges; quality presets Clean / Subtle /
  Standard / Strong apply live and persist; header enable switch toggles and
  persists; footer Reset / Test Lab / Quit; browser help and expanders
  `Picture adjustments` / `Developer controls`.
- Six sliders verified with ranges/defaults: edge sharpness 0–1.6 (0.75),
  fine texture 0–2.0 (0.0), deblock 0–0.08 (0.0), black point 0–0.1 (0.02),
  S-curve contrast 0–0.5 (0.2), saturation 0.8–1.4 (1.0). Sharpness set live
  to 1.1 reached engine value `1.100000023841858`.
- Seven developer toggles verified: Chroma siting, Motion alignment, Temporal,
  Oklab colour, Deblocking filter, Dering, Debanding (defaults
  on/on/on/on/off/off/on); Oklab off reached engine `stageOklab 0.0`, Reset
  restored `1.0`. Reset restores `Tuning::load()` defaults (sharpness 0.2,
  fine 0.25, sourceDeblock 0, blackPoint 0.02, contrast 0.2, saturation 1.0,
  stageSiting/Deband/Oklab/Motion/Taa 1.0, stageLoopFilter/Cdef 0.0), matching
  upstream behavior rather than re-selecting a preset.
- Hold-to-compare verified with synthetic active session/presented acks:
  D-Bus `StatusChanged` transitions comparing `false→true→false`, enhancing
  `true→false→true`, status `Showing original video`; surface hidden and
  restored. Engine connect/disconnect and D-Bus lifecycle verified; startup
  ServiceUnknown warning before engine name acquisition resolved retry.
- Launch-at-login switch enables/disables `clarit.service` +
  `clarit-ui.service` systemd user symlinks and was restored disabled; only
  pre-existing snap/ydotool wants entries remain. Real user settings unchanged.
- Tray: direct `org.kde.StatusNotifierItem` + `com.canonical.dbusmenu`
  protocol verified 31/31 on build and final package UI (properties, GetLayout
  nesting, GetGroupProperties variants/filtering, AboutToShow, Event clicks,
  Open panel, Quit, clean shutdown, no GLib criticals). No
  StatusNotifierWatcher was registered on this machine, so **GNOME top-bar
  visual rendering after a fresh relogin was not visually verified**; direct
  D-Bus protocol is the verified evidence.
- Fresh screenshots: `results/phase7/ui_panel.png` (52,437 B),
  `ui_paused.png` (49,753 B), `ui_debug.png` (37,898 B). Final real-installed
  UI launch could not be repeated because final package install is blocked;
  desktop entry/icon/service files were verified in extracted/fake-root
  package and earlier real-install cycle.

## E. Chrome extension E2E results

- Packaged ZIP `dist/clarit-companion-1.0.2.zip` (53,325 bytes) passes
  `unzip -t`; unpacked to `/tmp/opencode/phase7-ext/clarit-companion` (same
  content as `extension/clarit-companion`). Manifest MV3: `Clarit Companion`,
  version `1.0.2`, permissions `alarms`, host `http://127.0.0.1/*`, service
  worker `background.js`, icons 16/32/48/128, content scripts
  `stream-policy.js`/`content.js`, web-accessible `surface.html`/`surface.js`/
  `bridge-auth.js`; extension ID
  `pbkaliphalhpigfpnbopaajlmkpnhaoc`. Installed setup/test pages present.
- Final packaged-extension E2E with final extracted package engine, 39 checks
  each:
  - **480×270: 39/39 PASS**; presented FPS `13.865062823807895`; processing
    `20.194498568600583` ms; stats `14 fps presented · 36 ms p95`; canvas
    960×540 hash 475263; screenshot `results/phase7/e2e_480_pkg.png`
    (500,362 B); bridge offered/delivered 25/25, dropped 0; pause/seek
    delivery 31/31, dropped 0.
  - **640×360 calibrated: 39/39 PASS**; presented FPS `15.955703759267816`;
    processing `74.04164502650883` ms; stats `16 fps presented · 74 ms p95`;
    canvas 1280×720 hash 471166; screenshot `results/phase7/e2e_640_pkg.png`
    (491,608 B); bridge offered/delivered 22/22, dropped 0; pause/seek
    delivery 23/23, dropped 0.
- Both runs verified valid-token auth, invalid-token rejection, session
  admission naming source size, frame format matching source size, changing
  enhanced canvas output, compare hide/restore, pause, seek-while-paused,
  playback resume with presented FPS ≥ 10, and zero unexpected frame drops.
  Presented FPS is not inferred from inference FPS or delivered FPS.
- Pre-G14 package evidence preserved under `results/archive_phase7_pre_g14/`;
  build-engine and earlier package E2E logs remain in `results/phase7/`.

## F. Browser performance results

Final G14-inclusive package-extracted engine + packaged extension, calibrated
15 s runs (unchanged tests/thresholds):

| Media | Presented FPS median | Processing ms median | Presentation p50/p95/p99 ms | Bridge offered/delivered fps | Dropped/s | Stage infer p50/p95 ms | Canvas |
|---|---|---|---|---|---|---|---|
| 480×270 | 31.133140025915672 | 14.884803350730024 | 34.70 / 42.70 / 44.20 | 30.78 / 30.78 | 0.0 | 10.95 / 11.59 | 960×540 |
| 640×360 | 28.0354548388135 | 26.51611383628832 | 69.50 / 89.30 / 92.60 | 27.78 / 27.78 | 0.0 | 23.86 / 27.51 | 1280×720 |

Resources (median): 480×270 engine CPU 65.25% of one core, Chrome 102.75%,
RSS 121.1 / 1143.8 MB; 640×360 engine CPU 119.05%, Chrome 145.34%, RSS 128.9 /
2137.4 MB. Content stats: sent_fps 33/32, copy 0.2/0.5 ms, inflight 1.
UI-open vs UI-closed (preserved calibrated 640×360 Phase 6 runs): 30.959 vs
31.389 FPS presented; 23.85 vs 23.62 ms processing; 0 drops both. Sustained
15 s playback ran sequentially with no concurrent memory-heavy tests; memory
remained bounded. Raw results: `results/phase3_browser_phase7g14_{480,640}.json`,
`results/phase7/bench_{480,640}_g14.log`; earlier runs preserved in
`results/archive_phase7_pre_g14/` and `phase3_browser_phase7final_*`.

## G. Remaining bugs and limitations

- **F-03 fixed:** `variantToJson` handles byte/int16/uint16/int32/uint32/int64/
  uint64 and unwraps variants; F-03 regression present in lifecycle suite.
- **F-04 resolved:** setup/test assets installed under `/usr/share/clarit`.
- **F-05 fixed/clarified:** `EngineDbusService::start()` waits for bus/object/
  name setup and reports failure; engine continues headless on bus failure.
- **F-06 fixed:** overlay `XShmPutImage` syncs with `XSync` before SHM buffer
  reuse/publication; capture 37/37 after G14.
- **F-07:** per-frame `XSync` remains (negligible measured cost; also needed
  for overlay buffer safety).
- **F-08:** `LUCID_DEBUG` read separately by UI/engine processes.
- **F-09:** documented Linux deviations remain (panel/tray Quit exits UI only;
  stats wording, visible header label, systemd login enablement).
- **F-10:** benign dev-theme GtkImage warnings when symbolic icon missing;
  packaged icon resolves.
- **F-11:** WitDiff not run as a formal gate (wrong-stack scaffold removed);
  verification by executed tests and manual baseline comparison.
- Final rebuilt `.deb` real-system reinstall blocked by polkit password auth
  (section C); current system has no `clarit` installed.
- **G1** native Wayland capture/overlay limitation; **G2** VideoToolbox parity
  unverified (macOS-only, not Linux functional blocker); **G14** implemented
  for decoded frames, capture unchanged per upstream scope.
- 864×480 and 1280×720 declined by unchanged calibrated admission policy;
  640×360 admitted (~22.7 ms vs 33 ms budget).
- No external store/repository publishing; no official Lucid affiliation
  claimed; compatibility identifiers retained (`org.lucid.Engine`,
  `/org/lucid/Engine`, XDG `lucid`, `LUCID_*`, upstream protocol keys,
  `lucidnano_*`).

## H. G1 / G2 / G14 status

- **G1 — PARTIAL / native Wayland unsupported.** X11/XWayland synthetic path
  implemented and verified 37/37. Feasibility review: `xdg-desktop-portal`
  1.21.1, `xdg-desktop-portal-gnome` 50.0 and PipeWire 1.6.2 runtime are
  present and portal ScreenCast exists, but ScreenCast requires interactive
  source-selection permission and a PipeWire client (`libpipewire-0.3` dev
  headers absent); GNOME Wayland does not expose `zwlr_layer_shell_v1` and
  cannot position click-through override-redirect overlays over a video
  rectangle. No unreliable workaround/permission bypass was introduced.
  Cutouts, rounded corners, pacing, real-browser X11 E2E and occlusion/DPR
  remain open.
- **G2 — PARTIAL / UNVERIFIED vs VideoToolbox.** VideoToolbox is macOS-only;
  Linux uses documented BT.709/bilinear choices (`colour-and-resize.md`); no
  macOS reference available to test, so parity is not claimed. Non-BT.709
  gamut mapping and linear-to-709 transfer remain unimplemented.
- **G14 — IMPLEMENTED for page-decoded frames.** `shiftChromaToCenter`
  matches upstream Swift byte-for-byte in 19/19 reference checks; wiring in
  `Coordinator::routerLoop` under `stageSiting <= 0.5`; default path unchanged.
  X11 capture is unaffected per upstream `DecodedFrameSource` scope.

## I. Hardware compatibility

- Validated hardware: Ubuntu 26.04.1 x86_64, Intel Core i5-1235U (12 logical
  CPUs), Intel UHD Graphics Alder Lake GT2 via `intel-opencl-icd` 26.05.37020.3,
  7.6 GiB RAM, OpenVINO 2026.5.1 bundled in `/usr/lib/clarit`, Chrome
  159.0.8154.112, GNOME 50.1 Wayland with XWayland.
- Fallback E2E with final package engine at 480×270 (all 39/39, 0 drops):
  - CPU inference (`LUCID_DEVICE=cpu`): presented 12.6016, processing
    65.1692 ms, stats `13 fps presented · 97 ms p95`, delivery 12/12.
  - RemoteContext disabled (`LUCID_REMOTE_TENSOR=0`): presented 22.5725,
    processing 36.2735 ms, stats `23 fps presented · 66 ms p95`, delivery 24/24.
  - GPU colour conversion disabled (`LUCID_GPU_CONVERT=0`): presented 12.0407,
    processing 62.7278 ms, stats `12 fps presented · 52 ms p95`, delivery 12/12.
- Evidence: `results/phase7/e2e_480_{cpu,remoteoff,gpuconvoff}.json` (+ engine/
  console logs). Memory bounded (benchmark engine RSS ~121–129 MB); no
  concurrent memory-heavy tests. Other distributions/GPUs/CPUs are untested.

## J. Security and package integrity

- `dist/clarit_1.0.2-1_amd64.deb`: all entries confined to `/usr`, no
  maintainer scripts touch user config/token; fake-root install/purge preserves
  fake user settings/token; earlier real install/removal preserved real user
  config/state/token byte-for-byte. Package docs include MIT `LICENSE`,
  `NOTICE`, `THIRD-PARTY-NOTICES.txt` and OpenVINO license; bundled runtime and
  model/shaders paths verified.
- Extension ZIP `unzip -t` PASS; MV3 permissions are minimal (`alarms`,
  loopback host permission only); no remote code.
- `dist/SHA256SUMS` (`sha256sum -c` PASS) and final artifact checksums:
  - deb (and hardlink `clarit.deb`):
    `85bd1ddb64a494b883e4dfd033fe9a56e37d8bec3526e6c52b9003c4f61cb413`
  - ZIP: `ce08b2e98bd2eb4f93f008073dd4dd080cc150f58ce4666a55a4285cb4a7f04d`
  - `dist/SHA256SUMS`:
    `43426e15defb55882dc1753657bab743cf3f83aa04757301e7f418afc81ded12`
  - Package binaries: engine
    `33a02cfb4b477781855769c9fcfab17a9e42ca84552613c6965eb50155d8ea2f`,
    UI `cd4d86c46b28d5bfa7cb36bcd02aa6afb844fa40883705942472512918f911f1`.
  - Build binaries: engine
    `c2615041e006a5bb0591f988702fb2ebbbddaee76c8e673d966d6759a463ed84`,
    UI `811484e3b7b3ff90c1a3c7f99f2d5378b88f349992de9f6469f6609b8ef6d0f9`.
- Version consistency checked: package `1.0.2-1`, binaries `1.0.2`, extension
  manifest `1.0.2`, docs title/release `1.0.2-1`; README install path
  corrected to `dist/clarit_1.0.2-1_amd64.deb`.
- Secrets/tokens not committed or logged; user data backups under
  `/tmp/opencode/userdata_backup_phase7/`.

## K. Exact commands and test evidence

```sh
# Inspect / preserve
git rev-parse HEAD                       # ba28412484ceaeccd4b0acaac5594cb1d174aae1
git -C upstream rev-parse HEAD           # 3938a83cc79704b21451b451894c9883122ae27c
git diff --cached --stat                 # empty (no staged changes)
sha256sum -c dist/SHA256SUMS
./build/clarit-engine --version && ./build/clarit-ui --version

# G14 build / tests
cmake -S . -B build -DLUCID_BUILD_TESTS=ON
cmake --build build --target clarit-engine clarit-ui clarit-dbus-lifecycle-test clarit-colour-siting-test -j2
./build/clarit-colour-siting-test > results/phase7/colour_siting_g14.log
for i in 1 2 3; do timeout 45s dbus-run-session -- ./build/clarit-dbus-lifecycle-test; done
timeout 90s python3 tests/tray_menu_test.py /tmp/opencode/final-deb-extract/usr/bin/clarit-ui > results/phase7/tray_menu_extracted_g14.log
timeout 180s python3 tests/phase5_capture.py > results/phase7/capture_after_g14.log

# Final package build / validation
./packaging/build-deb.sh
dpkg-deb --info dist/clarit_1.0.2-1_amd64.deb
dpkg-deb --contents dist/clarit_1.0.2-1_amd64.deb
unzip -t dist/clarit-companion-1.0.2.zip
dpkg-deb -x dist/clarit_1.0.2-1_amd64.deb /tmp/opencode/final-deb-extract
/tmp/opencode/final-deb-extract/usr/bin/clarit-engine --version
/tmp/opencode/final-deb-extract/usr/bin/clarit-ui --version
sha256sum -c dist/SHA256SUMS
# Fake root: dpkg --root/R --admindir/R/var/lib/dpkg --log/R/var/log/dpkg.log \
#   --force-not-root --force-script-chrootless --force-depends -i/-P dist/clarit_1.0.2-1_amd64.deb
apt-get -s install "$PWD/dist/clarit_1.0.2-1_amd64.deb"
timeout 60s pkexec apt-get install -y "$PWD/dist/clarit_1.0.2-1_amd64.deb"   # rc 124; PAM auth failed, see C
dpkg-query -W -f='${Package} ${Version} ${Status}\n' clarit                 # no package found

# Final package E2E (480 and 640; env: isolated XDG, CLARIT_ENGINE_BIN=extracted engine,
# CLARIT_EXTENSION_DIR=unpacked packaged ZIP, CLARIT_EXPECTED_EXTENSION_ID=pbkaliphalhpigfpnbopaajlmkpnhaoc,
# CLARIT_PHASE4_EXTENDED=1, result/screenshot/log/profile paths in results/phase7/)
timeout 180s node tests/extension_test.mjs 480 45
timeout 180s node tests/extension_test.mjs 640 45
# Benchmarks:
timeout 160s python3 tests/bench_browser.py --res 480 --mode calibrated --label phase7g14 --seconds 15 \
  --engine /tmp/opencode/final-deb-extract/usr/bin/clarit-engine --extension /tmp/opencode/phase7-ext/clarit-companion
timeout 160s python3 tests/bench_browser.py --res 640 --mode calibrated --label phase7g14 --seconds 15 \
  --engine /tmp/opencode/final-deb-extract/usr/bin/clarit-engine --extension /tmp/opencode/phase7-ext/clarit-companion
# Fallback E2E: same 480 command with LUCID_DEVICE=cpu / LUCID_REMOTE_TENSOR=0 / LUCID_GPU_CONVERT=0
# and isolated XDG/result paths e2e_480_{cpu,remoteoff,gpuconvoff}.json
```

UI verification evidence is in `results/phase7/ui_checks.json` and fresh
screenshots `ui_panel.png`, `ui_paused.png`, `ui_debug.png`; controls were
driven via the GTK4 AT-SPI tree and desktop pointer/keyboard/computer-use MCP.
Raw E2E and benchmark logs/JSONs/PNGs remain under `results/phase7/` and
`results/phase3_browser_phase7g14_*.json`; pre-G14 evidence under
`results/archive_phase7_pre_g14/`.

## L. Unverified items and reasons

1. **Final rebuilt `.deb` real-system installation/removal:** polkit password
   authentication failed in this non-interactive session (three attempts;
   latest 16:27 `pam_unix` could not identify password for `adib`);
   final package currently not installed. Earlier 1.0.2-1 build real cycle and
   final fake-root/extracted cycle passed.
2. **GNOME top-bar tray visual after relogin:** `ubuntu-appindicators@ubuntu.com`
   inactive after earlier crash; direct SNI/dbusmenu 31/31 verified but no
   visual top-bar render.
3. **Native Wayland capture/overlay (G1):** unsupported/not implemented due
   portal permission requirement and lack of positioned click-through overlay
   capability in GNOME Wayland; no unreliable workaround added.
4. **G2 VideoToolbox parity:** no macOS/VideoToolbox reference hardware/data;
   macOS-only parity target, not a Linux functional blocker.
5. **Real-browser X11 capture E2E, cutouts, rounded corners, pacing, occlusion
   /DPR:** remain open G1 partial items; only synthetic X11/XWayland 37/37.
6. **Other hardware/OS distributions/compositors:** single Ubuntu 26.04
   i5-1235U/UHD machine validated; CPU fallback measured but no other CPUs.
7. **WitDiff formal gate:** not run (wrong-stack Rust scaffold removed);
   verification by executed tests and manual baseline comparison.
8. **External publishing / store / deb repository / macOS Safari companion:**
   not requested/in scope.

## Final Git status

No commits, staging, pushes, resets or stashes were performed. `upstream/`
remains clean at `3938a83cc79704b21451b451894c9883122ae27c`; HEAD remains
`ba28412484ceaeccd4b0acaac5594cb1d174aae1`. Release work (including new G14
code/tests and updated docs) remains uncommitted in the working tree; artifacts
are in `dist/`. User config/state/token remain unchanged relative to backups.
