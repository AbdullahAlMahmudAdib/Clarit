# Phase 2 report — Native engine + browser bridge

Date: 2026-12-23. Exit criterion (brief §10): **unmodified extension connects
and echoes frames — met**, with real enhanced frames painted by the surface
(see §4). Primary architecture unchanged (OpenVINO GPU + OpenCL); no WebGPU
replacement considered. No sudo/system installs in this phase; nothing
committed/staged (workspace is not a git repo; `upstream/` clone untouched,
verified `git status` clean).

## 1. What was built

`lucid-engine` (C++20, CMake/Ninja, `build/lucid-engine`), single binary:

| Component | File(s) | Notes |
|---|---|---|
| JSON (parser/serializer) | `engine/src/json.{hpp,cpp}` | In-tree, no dependency; strict trailing-garbage rejection |
| WebSocket server | `engine/src/websocket.{hpp,cpp}` | RFC6455 handshake (own SHA-1/base64), masked frames, fragmentation, ping/pong/close, per-conn writer thread + ordered queue, 48 MiB max message |
| Token issuer | `engine/src/token_server.{hpp,cpp}` | Exact upstream Origin rules (extension/moz/safari/missing/loopback allowed; `null` + web origins 403 without CORS reflection); 0600 XDG state file; `LUCID_BRIDGE_TOKEN`/`LUCID_EPHEMERAL` overrides |
| Bridge protocol | `engine/src/bridge.{hpp,cpp}` | hello auth (2 s watchdog), attach routing (attached-first), LUCF parse + `accepted` ack, LUCE send with 1-frame-in-flight drop, status/control/presented (1 s presentation windows, monotonic seq), delivery counters |
| Colour | `engine/src/colour.{hpp,cpp}` | `VideoColorInfo` allowlists/normalisations, upstream `validLayout` bounds, normalisation to video-range BT.709 NV12 with transfer preserved; documented BT.709 matrix conversions (CPU in Phase 2) |
| Tuning/presets | `engine/src/tuning.{hpp,cpp}` | Upstream defaults, `LUCID_TUNING` file + all `LUCID_*` env overrides, Clean/Subtle/Standard/Strong `apply()`, BridgeControl dict (31 keys), persisted strength/enabled/latency in XDG config |
| Calibration | `engine/src/calibration.{hpp,cpp}` | Signature `gpu|mem|kernel|1.0.2|stem`, XDG state JSON, monotonicity plausibility, M4-Pro bootstrap table, background whole-call measurement (3 warmup + 10 samples/rung) |
| OpenCL host | `engine/src/cl_engine.{hpp,cpp}`, `cl_min.h` | Minimal in-tree OpenCL declarations (loader-linked `-l:libOpenCL.so.1`); one NEO program per kernel file (`plane.h` prepended) |
| OpenVINO host | `engine/src/ov_engine.{hpp,cpp}` | Per-rung compiled-model cache, **GPU primary → CPU fallback**, FP16 default IR with forced-FP32 option (`--precision`, `LUCID_PRECISION`), warmup at compile. Normal OV tensors in Phase 2; RemoteContext/USM sharing is Phase 3 |
| Frame pipeline | `engine/src/pipeline.{hpp,cpp}` | Newest-wins single pending slot; order **deband → motion+TAA (pre) → OpenVINO → detail → grade (post)**; upstream history-reset rules (size, ts gap ≤0/>0.25 s, stage-setting change); sender LUCE + upstream send-size rule (whole ≤1.5× box, else documented bilinear downscale); fail-open pre/post, fail-drop inference |
| Coordinator | `engine/src/coordinator.{hpp,cpp}` | Admission (`ineligibilityReason` incl. 1.15×/1.0×, ≥200×100, rung+budget via calibration), single-session preference, 1.5 s missing grace, 3 s stale sweep, 1 Hz status broadcast (`captureInterval = processingEMA×1.05`), control handling, frame router thread |
| Entry/service | `engine/src/main.cpp`, `packaging/systemd/lucid-engine.service`, `CMakeLists.txt` | XDG paths throughout; `LUCID_DEBUG=1` gates developer surface (stage-toggle warnings, verbose logs); unit file present (not installed — Phase 8) |

**Remaining 8 kernels:** inventoried in `docs/kernels-inventory.md`, not
dropped. In Phase 2, enabling loop-filter/CDEF/bilateral/measure/oklab/
grade-chroma/apply-gain paths via tuning logs a warning and skips the stage;
`saturation ≠ 1` passes chroma through with a warning; `flipCycle` warns as
unimplemented; `shoot` is gated as upstream (`LUCID_DEBUG`/`LUCID_SHOOT`)
but the comparison shooter itself is deferred diagnostics. All land in
Phase 4 per the migration plan.

## 2. Protocol fidelity (verified Phase 0 → preserved)

Same ports (47811/47812, env-overridable), same token format/rules, same
LUCF/LUCE layouts, same status schema, same credit/pacing duties on the
native side (1 Hz status with activeSession + captureInterval), same
single-pending + newest-wins + 1-in-flight policies, same admission texts.
Extension directory used **byte-for-byte unmodified** (`upstream/` clean).

## 3. Tests run (real output)

- **Synthetic protocol integration** (`tests/phase2_integration.py`,
  raw-socket WS client, ephemeral ports 47911/47912): **11/11 PASS** —
  token ×4 (extension/​https 403/null 403/missing allowed), bad-token drop,
  status admission, LUCE returned (1280×720 NV12, correct size), accepted
  ack, second frame, garbage tolerance, disconnect resilience →
  `results/phase2_integration.json`. First-frame LUCE latency 253 ms
  (includes GPU model compile + warmup; steady-state is Phase 3 profiling).
- **Real extension** (headed Chrome 159 + unmodified
  `upstream/BrowserExtension` + fixture page, 480×270 testsrc displayed at
  1280×720): `--load-extension` is ignored by this Chrome build, so the
  extension was loaded via CDP `Extensions.loadUnpacked` (files untouched).
  Content stats: `sent=`/`cb=` flowing, surface iframe present; engine log:
  `offered=27–28fps delivered=27–28 dropped=0 unmatched=0`;
  **surface canvas verified painted** via CDP target attach to the
  surface iframe: canvas **960×540** (=2× of 480×270) with live pixels,
  WebGL stretch active (`results/phase2_extension.png` screenshot).
- **Calibration behaviour observed (important):** run 1 measured whole-call
  costs on this machine and persisted them — 640×360 = **45.6 ms** > 33.3 ms
  budget, so 640 sources are thereafter **declined** (upstream rule: no rung
  in budget ⇒ no enhancement; 480×270 measured 25.9 ms and is admitted).
  The first (bootstrap) run admitted 640 at ~15 fps paced. This is faithful
  upstream policy, and it means the 640 rung needs Phase 3 optimisation
  (GPU inference alone is 37.6 ms) before it can be admitted at 30 fps here.
- **Regressions:** upstream `stream-policy.test.js` 8/8 pass; Python
  experiment suite (`test_nano_trunk`, `test_native_stages`,
  `test_taa_motion`, `test_native_output_stages`) 29 OK; OpenCL kernel suite
  and OV GPU benchmarks from the Phase 1 addendum unchanged.
- `systemd-analyze verify` on the unit: parses; only warning is the expected
  "binary not installed at /usr/lib/lucid/lucid-engine" (Phase 8 install).

## 4. Measurements carried into Phase 2 (from Phase 1 addendum)

GPU FP16 inference 640×360 p50 37.6 ms (26.6 infer-fps), CPU 70.1 ms;
forced-FP32 GPU exact at 46.9 ms; GPU FP16 parity MAE 0.160/max 1.88 vs
`ImageRange(trunk)`; default-path OpenCL filters ≈2 ms/frame total.
Phase 2 adds: host colour conversions + readbacks (CPU, documented filters)
— the dominant non-inference cost; itemised profiling is Phase 3.

## 5. Limitations / deviations (explicit)

1. **Deferred parity gap:** screen-capture/overlay fallback not built
   (owner-approved deferral; sessions require frames+draws; status string
   "Browser cannot provide decoded frames" otherwise).
2. **Unverified vs VideoToolbox:** all resize/colour filters are the
   documented Linux choices in `docs/colour-and-resize.md`.
3. **Copies:** Phase 2 uses host vectors + normal OV tensors (upload +
   readback per frame). RemoteContext/RemoteTensor + USM sharing, and
   copy-vs-zero-copy verification, are Phase 3 — **not** claimed here.
4. **Unimplemented stages** when toggled on (warn+skip): loop filter, CDEF,
   bilateral deblock, measure_frame (stats zeroed ⇒ grain unscaled if
   grain > 0), grade_chroma, Oklab chain; `flipCycle`; comparison shooter.
5. **No UI yet** (Phase 6): engine is headless; strength/enabled/latency
   persist via XDG settings (seeded by env/defaults in Phase 2).
6. OpenVINO dev dependency resolves to the user-space venv bundle
   (documented in CMake); system packaging is Phase 8. `NUM_STREAMS=1` is
   rejected by the OV 2026 GPU plugin and was removed (LATENCY hint only,
   measured identical in Python probes).

## 6. Files changed

New: `CMakeLists.txt`, `packaging/systemd/lucid-engine.service`,
`engine/src/{main,json,websocket,token_server,util,colour,tuning,calibration,cl_engine,cl_min.h,ov_engine,bridge,pipeline,coordinator}.{cpp,hpp}`,
`tests/{phase2_integration.py,extension_test.mjs,extension-fixture/{index.html,testsrc.mp4}}`,
`docs/phase2-report.md`, `results/{phase2_integration.json,phase2_extension.png}`,
`build/` (ignored). Previously existing Phase 1 files untouched except
`docs/phase1-report.md`/`docs/kernels-inventory.md` addenda from GPU verify.

**Next step:** Phase 3 (GPU path: RemoteContext/USM copy profiling,
complete browser-to-browser latency/P50/P95/drops at 640×360, conversion
kernels to OpenCL) — awaiting approval.
