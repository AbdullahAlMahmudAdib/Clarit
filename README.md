<p align="center">
  <img src="ui/icons/hicolor/scalable/apps/com.clarit.App.svg" width="96" alt="Clarit icon">
</p>

<h1 align="center">Clarit</h1>
<p align="center"><strong>Real-time AI video enhancement for Linux browsers.</strong><br>
A clearer kind of watching — locally, on your own machine.</p>

<p align="center">
  <img alt="Version" src="https://img.shields.io/badge/version-1.0.2--1-2bbfa8">
  <img alt="License" src="https://img.shields.io/badge/license-MIT-blue">
  <img alt="Platform" src="https://img.shields.io/badge/platform-Linux%20x86__64-lightgrey">
  <img alt="Runtime" src="https://img.shields.io/badge/runtime-OpenVINO%20%2B%20OpenCL-0b6e99">
  <img alt="UI" src="https://img.shields.io/badge/UI-GTK4%20%2F%20libadwaita-6a4c93">
  <img alt="Extension" src="https://img.shields.io/badge/extension-Chrome%20%2F%20Edge%20MV3-4285f4">
</p>

---

Clarit is the Linux port of Lucid, preserving Lucid's
control panel layout, quality presets, tuning ranges, defaults and persisted
settings keys while shipping native Linux packaging and Clarit branding.

It enhances supported, unprotected **144p–480p SDR** video in Chrome or Edge,
drawing the enhanced result back into the page through the **Clarit Companion**
extension. An **X11/XWayland** screen-capture path is included as a fallback.
Everything runs locally: no video leaves your machine.

> **Release status:** `1.0.2-1` is verified with documented caveats. See
> [docs/final-release-report.md](docs/final-release-report.md) for the full
> evidence and [docs/limitations.md](docs/limitations.md) for known limits.

## Contents

- [Screenshots](#screenshots)
- [How Clarit works](#how-clarit-works)
- [Features](#features)
- [Performance](#performance)
- [Installation](#installation)
- [Usage](#usage)
- [Supported scope and limitations](#supported-scope-and-limitations)
- [Verification](#verification)
- [Repository layout](#repository-layout)
- [Documentation](#documentation)
- [License and attribution](#license-and-attribution)

## Screenshots

### Workflow

<p align="center">
  <img src="docs/assets/screenshots/workflow.png" alt="Clarit workflow: install, connect browser, play supported video, enhance live" width="100%">
</p>

<p align="center"><em>Install → load the companion extension → play a supported video → Clarit enhances in real time.</em></p>

### Software UI/UX

The native **GTK4/libadwaita** panel (`clarit-ui`) provides live status, quality
presets, hold-to-compare, tuning sliders, Reset/Test Lab/Quit and a tray menu.

<table>
  <tr>
    <td align="center" width="33%"><img src="docs/assets/screenshots/panel-ready.png" alt="Clarit panel ready state"><br><sub><b>Ready</b> — waiting for a supported browser video</sub></td>
    <td align="center" width="33%"><img src="docs/assets/screenshots/panel-paused.png" alt="Clarit panel paused state"><br><sub><b>Paused</b> — live presented-FPS status and Picture adjustments</sub></td>
    <td align="center" width="33%"><img src="docs/assets/screenshots/panel-developer.png" alt="Clarit panel developer controls"><br><sub><b>Developer controls</b> — stage toggles and colour/tuning sliders</sub></td>
  </tr>
</table>

### Extension UI/UX

The companion extension has no popup clutter: setup lives on a dedicated branded
page, and while a supported video plays, the enhanced result is drawn directly
in the page. Press **Hold to see original** in the panel to compare.

<table>
  <tr>
    <td align="center" width="36%"><img src="docs/assets/screenshots/extension-setup.png" alt="Clarit Companion setup page"><br><sub><b>Companion setup</b> — <code>chrome://extensions</code> → Developer mode → Load unpacked → <code>/usr/share/clarit/extension</code></sub></td>
    <td align="center" width="32%"><img src="docs/assets/screenshots/extension-before.jpg" alt="Video frame before Clarit"><br><sub><b>Before</b> — original browser video frame</sub></td>
    <td align="center" width="32%"><img src="docs/assets/screenshots/extension-after.jpg" alt="Video frame with Clarit enhancement"><br><sub><b>With Clarit</b> — real-time enhanced output</sub></td>
  </tr>
</table>

## How Clarit works

1. **Clarit Companion** (Manifest V3 for Chrome/Edge) sees the page's video
   element and reports its geometry and state to the local engine.
2. The engine runs **OpenVINO inference** (GPU with CPU fallback) and **OpenCL
   kernels** for colour conversion, resampling, detail, debanding and temporal
   work, using bundled models, shaders and runtime libraries.
3. The enhanced frames are authenticated over a loopback-only WebSocket bridge
   and drawn back over the video area by the extension.
4. When the video cannot be handled in-page, the optional **X11/XWayland
   capture/overlay fallback** can capture the matched video window instead.

```
Browser video ──► Clarit Companion extension ──► localhost WebSocket bridge
                                                           │
                                                           ▼
                              Clarit Engine (OpenVINO + OpenCL)
                                                           │
                                                           ▼
                                                 Enhanced canvas / overlay
```

The engine and the panel communicate over the session bus
(`org.lucid.Engine` at `/org/lucid/Engine`). Compatibility identifiers and XDG
paths (`~/.config/lucid`, `~/.local/state/lucid`) are retained intentionally so
upstream protocol keys and persisted settings continue to work.

## Features

- **Native Linux panel** — GTK4/libadwaita with the upstream `ControlPanel`
  layout: enable switch, READY / ENHANCING LIVE / PAUSED badge, **Clean /
  Subtle / Standard / Strong** presets, hold-to-compare, Picture adjustments,
  Reset, Test Lab and Quit.
- **Tray integration** — direct `org.kde.StatusNotifierItem` and
  `com.canonical.dbusmenu` over GDBus (no GTK3 appindicator dependency).
- **Browser-drawn enhancement** — Clarit Companion for Chrome/Edge (Manifest V3,
  minimal permissions: `alarms` and loopback host access only; no remote code).
- **Local-only architecture** — bridge and token issuer listen on
  `127.0.0.1`; package never modifies or deletes user settings/state.
- **Calibrated admission policy** — per-device calibration chooses admitted
  source sizes; policy is not weakened for the release.
- **G14 centre-chroma resampling** — `stageSiting=0` matches upstream
  `TiledVideoToolboxUpscaler.prepareSource` byte-for-byte (19/19 reference
  checks) for browser page-decoded frames.
- **Packaging** — Debian package bundles engine, UI, OpenVINO runtime, models,
  OpenCL shaders, extension, icons, desktop entry, systemd user units, docs and
  licenses. Installs only under `/usr`.
- **Resilient fallbacks** — CPU inference, RemoteContext-disabled and
  GPU-colour-conversion-disabled paths are exercised as release E2E runs.

## Performance

Validated machine: Ubuntu 26.04.1 x86_64, Intel Core i5-1235U (12 logical CPUs),
Intel UHD Graphics (Alder Lake GT2), 7.6 GiB RAM, OpenVINO 2026.5.1,
OpenCL 26.05.037020, GNOME 50.1 Wayland (`DISPLAY=:0` XWayland),
Google Chrome 159.0.8154.112.

Calibrated 15 s browser runs with the final package-extracted engine and
packaged extension:

| Output | Presented FPS (median) | Processing (median) | Presentation p50 / p95 / p99 | Delivered FPS | Dropped/s | Canvas |
|---|---:|---:|---|---:|---:|---|
| 480×270 | **31.13** | 14.88 ms | 34.70 / 42.70 / 44.20 ms | 30.78 | 0.0 | 960×540 |
| 640×360 | **28.04** | 26.52 ms | 69.50 / 89.30 / 92.60 ms | 27.78 | 0.0 | 1280×720 |

*Presented FPS is measured presented output frame rate, not inference FPS or
delivered FPS. Stage inference p50/p95 was 10.95/11.59 ms at 480×270 and
23.86/27.51 ms at 640×360. Raw evidence is under `results/` and
[docs/benchmark.md](docs/benchmark.md).*

## Installation

### Requirements

- Ubuntu 26.04 / Debian-based Linux **x86_64** (validated target).
- OpenCL-capable GPU with an installed ICD (validated with Intel OpenCL ICD;
  package recommends `intel-opencl-icd`).
- A GTK4/libadwaita desktop session for `clarit-ui`.
- Chrome or Microsoft Edge with Manifest V3 extension support.
- X11/XWayland only for the screen-capture fallback; browser-drawn enhancement
  through the extension works on Wayland sessions too.

### Debian package (recommended)

Release artifacts are in `dist/`:

```text
dist/clarit_1.0.2-1_amd64.deb      # package (hardlink alias: dist/clarit.deb)
dist/clarit-companion-1.0.2.zip    # companion extension archive
dist/SHA256SUMS                    # artifact checksums
```

Install in an **interactive terminal** — `sudo`/polkit authentication is
required and cannot complete in a non-interactive session:

```sh
sudo apt install ./dist/clarit_1.0.2-1_amd64.deb
```

or:

```sh
sudo dpkg -i ./dist/clarit_1.0.2-1_amd64.deb
sudo apt-get install -f
```

### Build from source

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DLUCID_BUILD_TESTS=ON
cmake --build build -j2
```

OpenVINO is resolved from a system installation or the development `.venv`
bundle; see [docs/install.md](docs/install.md) for details and packaging.

## Usage

1. **Install the Debian package** (above).
2. **Load the companion extension** in Chrome or Edge:
   - open `chrome://extensions` (or `edge://extensions`);
   - enable **Developer mode**;
   - choose **Load unpacked** and select `/usr/share/clarit/extension`
     (or unzip `dist/clarit-companion-1.0.2.zip` and select the extracted
     `clarit-companion` folder);
   - reload your video tab.
3. **Open Clarit** from the application menu or run `clarit` in a terminal.
   Ensure **Enhance browser video** is enabled.
4. **Play a supported video** and enlarge the player. On the validated
   hardware, **640×360** is admitted; `864×480` and `1280×720` are declined by
   the calibrated admission policy. Use **Hold to see original** to compare, or
   pick **Clean / Subtle / Standard / Strong**.

User data is preserved across upgrades/removal in the standard XDG locations:
`~/.config/lucid/settings.json` and `~/.local/state/lucid/` (bridge token and
device calibration). See [docs/uninstall.md](docs/uninstall.md).

## Supported scope and limitations

- **Supported content:** unprotected **144p–480p SDR** browser video in
  Chrome/Edge. Protected video, HDR and sources outside the supported range
  remain with the browser.
- **Admission policy:** calibrated per device and unchanged for this release.
  On the validated Intel UHD machine, 640×360 is admitted (~22.7 ms vs 33.3 ms
  budget); 864×480 and 1280×720 are declined.
- **G1 — native Wayland capture/overlay: unsupported / partial.** Browser-drawn
  enhancement through the extension works on Wayland; the X11/XWayland
  screen-capture fallback is the supported fallback path. Native Wayland
  capture and positioned click-through overlay are not implemented.
- **G2 — VideoToolbox parity: unverified (macOS-only target).** Linux uses
  documented BT.709/bilinear choices; no macOS reference was available.
- **Validation scope:** single hardware configuration (Ubuntu 26.04 x86_64 /
  Intel UHD); other distributions, GPUs, CPUs and Wayland compositors are
  untested.
- **Tray:** direct StatusNotifierItem/dbusmenu protocol verified 31/31; GNOME
  top-bar visual confirmation after a fresh relogin is pending.
- **Package install evidence:** the final rebuilt `.deb` was validated by
  package integrity checks, extracted-tree execution, fake-root install/purge
  and packaged-engine E2E/benchmarks; its system-wide reinstall was blocked in
  the release session by non-interactive polkit authentication. Run the `sudo`
  command above on an interactive desktop.
- **WitDiff** was not used as a release gate; verification is by executed tests
  and manual baseline comparison.

Full details: [docs/limitations.md](docs/limitations.md),
[docs/parity-gaps.md](docs/parity-gaps.md),
[docs/release-checklist.md](docs/release-checklist.md) and
[docs/final-release-report.md](docs/final-release-report.md).

## Verification

Release evidence includes:

| Check | Result |
|---|---|
| G14 centre-chroma reference parity (`tests/colour_siting_test.cpp`) | **19/19 PASS** |
| D-Bus lifecycle incl. F-01/F-02/F-03 integer tuning (3 consecutive runs) | **PASS** |
| Tray StatusNotifierItem/dbusmenu regression | **31/31 PASS** |
| X11/XWayland capture/overlay synthetic checks | **37/37 PASS** |
| Packaged extension E2E at 480×270 and calibrated 640×360 | **39/39 PASS** each, 0 drops |
| Fallback E2E (CPU, RemoteContext-off, GPU-convert-off) | **39/39 PASS** each, 0 drops |
| Fake-root Debian install + purge (user data preserved) | **PASS** |
| Package/extension integrity and `sha256sum -c` | **PASS** |

Exact commands, logs and raw results are kept in `results/` and documented in
[docs/final-release-report.md](docs/final-release-report.md).

## Repository layout

```text
engine/       C++ engine: OpenVINO inference, OpenCL kernels, capture/overlay, bridge, D-Bus
ui/           GTK4/libadwaita control panel and Clarit icons
extension/    Clarit Companion Manifest V3 extension
packaging/    Debian build script, launcher, desktop entry, systemd user units
assets/       Companion setup and Test Lab pages
tests/        Regression, E2E, capture, tray and benchmark tests
docs/         Release engineering docs, limitations, parity tracking and screenshots
results/      Raw benchmark/E2E evidence and screenshots from validation runs
dist/         Built release artifacts and checksums
```

## Documentation

- [Installation and extension setup](docs/install.md)
- [Uninstall and user data locations](docs/uninstall.md)
- [Hardware and dependencies](docs/hardware.md)
- [Limitations and UI technology decision](docs/limitations.md)
- [Benchmark and regression evidence](docs/benchmark.md)
- [Upstream parity gaps G1–G16](docs/parity-gaps.md)
- [Release checklist](docs/release-checklist.md)
- [Final release verification report](docs/final-release-report.md)
- [Changelog](docs/changelog.md)

## License and attribution

Clarit is released under the **MIT License**. See [LICENSE](LICENSE) for the
full text.

Clarit is a Linux port of **Lucid**, Copyright (c) 2026 Braedon Saunders, also
licensed under the MIT License. See [NOTICE](NOTICE),
[THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt) and
[licenses/OpenVINO-LICENSE.txt](licenses/OpenVINO-LICENSE.txt) for upstream and
third-party attribution.

Internal compatibility identifiers (`org.lucid.Engine`, `/org/lucid/Engine`,
XDG `lucid` directories, `LUCID_*` environment variables, upstream extension
protocol keys and `lucidnano_*` model names) are intentionally retained so the
upstream protocol and persisted settings remain compatible. All user-facing
branding is **Clarit**.
