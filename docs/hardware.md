# Hardware and runtime requirements

## Validated environment

| Item | Value |
|---|---|
| OS | Ubuntu 26.04.1 LTS (resolute), x86_64 |
| Kernel | Linux 7.0.0-48-generic |
| CPU | 12th Gen Intel(R) Core(TM) i5-1235U (12 logical CPUs) |
| GPU / OpenCL | Intel UHD Graphics via `intel-opencl-icd` 26.05.37020.3-1 |
| Memory | 7.6 GiB RAM (release tests ran with ~2.2–2.4 GiB available) |
| OpenVINO runtime | 2026.5.1 bundled into `/usr/lib/clarit` |
| Compiler | GCC 15.2.0 (Ubuntu 15.2.0-16ubuntu1) |
| Browser (tests) | Chrome 159.0.8154.112; extension is Manifest V3 |
| Session | GNOME Wayland; X11/XWayland available for capture tests |

Only this environment was exercised for the 1.0.2-1 release. Other
distributions, GPUs, and Wayland compositors are untested.

## Required software (Debian package dependencies)

The package declares:

- `libc6`, `libstdc++6`, `libgcc-s1`
- `libglib2.0-0t64 | libglib2.0-0` (GIO/D-Bus)
- `libgtk-4-1`, `libadwaita-1-0` (panel/tray)
- `libx11-6`, `libxext6` (X11 screen-capture fallback)
- `ocl-icd-libopencl1 | libopencl1` (OpenCL loader)

Recommended/optional:

- `intel-opencl-icd` (validated Intel GPU OpenCL driver; other OpenCL 1.2+
  ICDs are untested).
- Chrome or Edge with Manifest V3 extensions for browser-drawn enhancement.

## Architecture and performance envelope on tested hardware

- 480×270: ~18 fps presented in the regression E2E; calibration admits it.
- 640×360: calibrated whole-call GPU estimate ~22.7 ms (33.33 ms admission
  budget), ~30–31 fps presented in 15 s benchmarks, ~24 ms engine processing.
- 864×480 and 1280×720: declined by the unchanged upstream calibrated
  admission policy on this GPU. 1280×720 is processed at low rate but the
  upstream extension surface drops frames above 150 ms latency.

See `docs/benchmark.md` for full measurements and `docs/parity-gaps.md` for
G5 and related admission notes.

## Disk and memory notes

- The Debian package bundles the OpenVINO runtime libraries and models; expect
  a larger package than the source build. Installed size is recorded in the
  package control metadata (`dpkg-deb --info`).
- No telemetry or network upload is performed by Clarit. The browser
  extension connects only to `http://127.0.0.1` for the local token and
  `ws://127.0.0.1` bridge.

## Screen capture

- Browser-drawn enhancement works without screen capture.
- The X11/XWayland capture fallback requires an X11-discoverable browser
  window and an X11 overlay. Native Wayland windows are not captured; see
  `limitations.md` and gap G1.


## Phase 7 follow-up hardware / fallback validation (final package engine)

All runs used the packaged extension ZIP, final package-extracted engine
(`/tmp/opencode/final-deb-extract/usr/bin/clarit-engine`, SHA-256
`33a02cfb4b477781855769c9fcfab17a9e42ca84552613c6965eb50155d8ea2f`),
isolated XDG config/state/cache and sequential execution (no concurrent
memory-heavy tests), with 480×270 and unchanged 39-check extended E2E:

| Path | Engine log evidence | Result | Presented FPS | Processing / stats | Delivery |
|---|---|---|---|---|---|
| Default GPU conversion + GPU RemoteContext pre-unshuffle | compiled `lucidnano_480x270` on GPU `[remote] [pre-unshuffle]` | 39/39 PASS | 13.865062823807895 | 20.1945 ms · `14 fps presented · 36 ms p95` | 25/25, 0 drops; pause/seek 31/31, 0 drops |
| CPU inference fallback (`LUCID_DEVICE=cpu`) | compiled all models on CPU; pipeline on `480x270 -> 960x540` | 39/39 PASS | 12.601622757491551 | 65.1692 ms · `13 fps presented · 97 ms p95` | 12/12, 0 drops |
| RemoteContext disabled (`LUCID_REMOTE_TENSOR=0`) | `RemoteContext sharing disabled`; compiled GPU host path | 39/39 PASS | 22.57248747065012 | 36.2735 ms · `23 fps presented · 66 ms p95` | 24/24, 0 drops |
| GPU colour conversion disabled (`LUCID_GPU_CONVERT=0`) | `GPU colour conversion disabled ... (Phase 2 CPU path)`; GPU inference | 39/39 PASS | 12.040717549927674 | 62.7278 ms · `12 fps presented · 52 ms p95` | 12/12, 0 drops |

Evidence: `results/phase7/e2e_480_cpu.json`, `e2e_480_remoteoff.json`,
`e2e_480_gpuconvoff.json` and `e2e_480_pkg.json` with engine/console logs.

UI-open versus UI-closed (calibrated 640×360, preserved Phase 6 runs):
panel open 30.959 FPS presented / 23.85 ms processing / 0 drops; panel closed
31.389 FPS / 23.62 ms / 0 drops. Application memory in final 15 s benchmark:
engine RSS ~121 MB (480×270) / ~129 MB (640×360), Chrome RSS ~1144 MB /
~2137 MB median including the test profile; no memory growth or swap-driven
failure observed. This remains a single-machine validation (Intel
i5-1235U/UHD Gen-12LP, 7.6 GiB RAM); other hardware is untested.
