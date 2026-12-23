# Lucid Linux — Phase 0 Audit (read-only)

Source of truth: upstream `https://github.com/braedonsaunders/lucid` at commit
`3938a83cc79704b21451b451894c9883122ae27c` (2026-09-12), cloned read-only into
`upstream/` in this workspace. Every claim below is labelled **verified**
(read in source at the pinned commit, or executed), **estimated** (derived,
not measured), or **unknown**.

## 1. Model (`upstream/Tools/architectures/nano_trunk.py`, `Tools/export_nano.py`)

- **Verified.** Production configuration is enforced by `export_nano.py:33-35`:
  checkpoint must declare `trunk=nano, channels=48, blocks=6, scale=2,
  trunk_norm='none'`, loaded as `NanoTrunk(channels=48, blocks=6, scale=2,
  frames=1, norm='none')`, then `switch_to_deploy()`.
- **Verified architecture (deploy graph):** PixelUnshuffle(2) → `feat_extract`
  RepBlock (single 3×3 conv 12→48 + LeakyReLU 0.1) → 6× RepBlock (3×3 conv
  48→48 + LeakyReLU 0.1) → 1×1 fusion conv 48→48 (no activation) → 3×3 conv
  48→48 (no activation) → PixelShuffle(4) (trunk runs at quarter area, so
  4-from-trunk = 2× overall) → add bilinear base (`mode='bilinear'`,
  `align_corners=False`, scale 2) computed from the pre-unshuffle RGB frame.
  Training-mode RepBlock has three branches (3×3, 1×1, identity parameter)
  folded to one 3×3 at deploy; production uses `norm='none'`, so no BatchNorm
  exists in the shipped graph.
- **Correction to brief §2 — no clamp in the trunk.** `NanoTrunk.forward`
  returns `base + residual` unclamped (executed with torch: output range
  −1.34…2.51 on random input). The ×255 and clamp are in the export wrapper
  `ImageRange` (`Tools/convert_span.py:91`):
  `clamp(inner(x) * 255, 0, 255)`. Input scaling by 1/255 is baked into the
  CoreML image input (`ct.ImageType(..., scale=1/255)`), so the bare trunk
  expects 0–1 RGB and the shipped graph expects a 0–255 RGB image.
  **Parity reference for the Linux port is `ImageRange(trunk)`.**
- **Verified — 153,072 parameters (deploy).** Analytic count (feat 5,232 +
  6×20,784 + fusion 2,352 + upsampler 20,784) and torch `fused_parameters()`
  agree exactly.
- **Verified shapes (7):** 256×144, 320×180, 432×240, 480×270, 640×360,
  864×480, 1280×720 — identical in `export_nano.py` `SIZES`,
  `Lucid/Resources/Models.json`, `LearnedUpscaler.variants`, and `Model/`.
- **Verified checkpoint identity:** SHA-256
  `5514d2739d662c6dc92258618dbe807ac2ce95ca402a32f76839b0084f5968ba`
  (`Models.json:5`, also embedded as `lucid.checkpoint_sha256` MIL metadata in
  every package). No `.pt/.pth/.ckpt` file is tracked in git; training
  checkpoints are separate artifacts (`Docs/TECHNICAL.md`).
- **Verified weights:** all seven `Model/*.mlpackage` are `mlprogram` format;
  all seven `weights/weight.bin` files are byte-identical (SHA-256
  `7c1d0f8ac16ab5bba37dc050d9279a5a5e86ae7eb16cdbe7e5b7b3b32ebd0b3a`,
  307,616 bytes each). Precision is **selective FP16**
  (`convert_span.selective_fp16`): FP16 for all ops except `mul`, which stays
  FP32 (the ×255 from `ImageRange`). Per-tensor layout/dtype is a Phase 1
  extraction task; byte identity alone does not prove recovery.
- **Verified export gate:** CoreML vs PyTorch MAE ≤ 2 on the 0–255 scale
  (`export_nano.py:61`, plus geometry and output-std checks); recorded
  `torchMeanAbsoluteError` ≈ 0.25/255 for all seven shapes in `Models.json`.
  `referenceMilliseconds` in `Models.json` (CoreML predict on the export Mac)
  and `LearnedUpscaler.variants[].milliseconds` (whole-call on an M4 Pro,
  2.9–21.0 ms) are different measurements and must not be conflated.
- **Not in brief:** sources are resized to the exact rung size before
  inference (`LearnedUpscaler` converts to the model's input dimensions);
  rung selection = cheapest rung ≥ source in both dimensions, area ≤1.5×
  source, cost ≤ budget (see §4).

## 2. Transport (`BrowserExtension/`, `Lucid/Bridge/`, `Lucid/Capture/`)

- **Verified endpoints:** WebSocket `ws://127.0.0.1:47811`, token issuer
  `http://127.0.0.1:47812/token`, both env-overridable
  (`LUCID_BRIDGE_PORT`, `LUCID_TOKEN_PORT`). Token: 32 random bytes as 64 hex
  chars (`LUCID_BRIDGE_TOKEN` override for tests), constant-time compare,
  `{"type":"hello","token":…}` required as first message within 2 s or the
  connection is dropped; max WS message 48 MiB. Token also written 0600 to
  `…/com.braedonsaunders.lucid/bridge.token` unless `LUCID_EPHEMERAL=1`.
- **Verified Origin rule (broader than brief):** token issued when Origin is
  missing/empty, `chrome-extension://*`, `moz-extension://*`,
  `safari-web-extension://*`, or http loopback host
  (`127.0.0.1`/`localhost`/`::1`). Origin `"null"` and all other origins get
  403 with no CORS reflection (`BridgeAuth.allowsOrigin`).
- **Verified input formats:** `BGRA, BGRX, RGBA, RGBX, I420, I420A, NV12`
  (WebCodecs names; RGBA swizzled to BGRA on CPU). Plane layouts validated
  (`validLayout`: 16…4096 × 16…2304, finite non-negative timestamp,
  overflow-checked offset/stride); max 4096×2304 pixels.
- **Correction to brief — normalisation:** normalised to *video-range BT.709
  NV12* with primaries and YCbCr matrix forced to BT.709, but **transfer is
  preserved**: sRGB stays sRGB, otherwise BT.709 (`DecodedFrameSource.normalize`).
  Already-normalised video-range NV12 (709/709/bt709) bypasses conversion.
  Missing `colorSpace` defaults to Rec.709; explicit unknown metadata fails.
- **Verified HDR decline, both layers:** JS blocks `pq/hlg/smpte2084/
  arib-std-b67` transfers and non-allowlisted primaries/transfer/matrix;
  native `supportsSDREnhancement = hasSupportedMetadata && !isHDR` with the
  same name normalisations. Chroma siting defaults to Left; `stageSiting=0`
  resamples chroma to centre (0.25 chroma texel shift).
- **Verified two capture credits, with pacing §2 omits:**
  `BrowserExtension/stream-policy.js` `CaptureGate`: pending < 2 (pending
  entries expire after 1000 ms), status lease expires 2500 ms after the last
  native status broadcast, pacing interval from native
  `captureIntervalMilliseconds = processingEMA × 1.05`, at most one interval
  of idle credit debt. **Linux engine duty:** broadcast status at least every
  2.5 s while a session is active (upstream: 1 s timer + on-change).
- **Verified one pending native frame, at three layers:**
  `DecodedFrameRouter` single slot (newest replaces), `DecodedFrameSource`
  stream bufferingNewest(1) (screen-capture stream likewise), bridge sends
  max 1 binary frame in flight per connection (excess dropped and counted).
  Browser-side: `framesInFlight > 2` or socket `bufferedAmount > 6 MiB` drops
  in content.js; surface forwards drop at >2 MiB and return the credit.
- **Verified not zero-copy:** `VideoFrame.copyTo` into a fresh packet
  (1024-byte reserved header), MessagePort transfer to the surface iframe
  then `socket.send`, or structured-clone/base64 via the service worker to
  the background socket (worker drops at >2 MiB buffered or inactive
  session). Native copies: WS payload → plane memcpy → colour normalisation
  → preprocess pool → VT RGB conversion → CoreML → VT 420 conversion →
  detail pools → tight-NV12 scratch → WS.
- **Verified enhanced path is NV12:** `EnhancedFrameSender` packs tight NV12
  in a `LUCE` packet. If reconstructed width > 1.5× box width
  (`deliveryWidth = clamp(ceil(rect.w×dpr), 640, 3840)`, `LUCID_MAXW`
  override), it VideoToolbox-downscales to box width; otherwise sent whole.
  Page drops frames with format ≠ NV12, latency > 150 ms, non-monotonic seq,
  or >16.7 Mpx.

## 3. Image pipeline (`Lucid/Metal/DetailEnhancer.swift`) — shipping order

13 Metal kernels exist in one shader source: `detail_enhance_luma`,
`deblock_luma`, `grade_luma`, `grade_chroma`, `loop_filter_luma`,
`cdef_direction`, `cdef_filter`, `deband_plane`, `motion_blocks`,
`taa_luma`, `oklab_chroma`, `apply_luma_gain`, `measure_frame`.

Pipeline order (`EnhancementPipeline.process`):
**preprocess (source res) → learned upscale → detail process (reconstructed res)**.

Default-path audit (factory-default `Tuning` + default preset **Standard**,
no env overrides; preset application in `AppCoordinator.Tuning.apply`):

| Stage | Runs by default? | Parameters / notes |
|---|---|---|
| `measure_frame` | dispatched, pixel-dead | adaptive=1; output consumed only by bilateral deblock (off) and grade grain (0) |
| `loop_filter_luma` (V then H) | **off** | `stageLoopFilter=0`; anchors q∈{25,32,40,50} interpolated |
| `cdef_direction` + `cdef_filter` | **off** | `stageCdef=0`; primary 4, secondary 2, damping 4 |
| `deband_plane` (luma, then chroma planes) | **on** | threshold 0.008, radius 16, iterations 2, guard 0.005 (≈1.3 8-bit levels); chroma: threshold×1.5, radius×0.5, guard×1.5; per-frame stochastic hash from frame counter |
| `deblock_luma` (source bilateral) | **off in every preset** | `runsBilateral = sourceDeblock>0 ‖ presharpen>0 ‖ (temporal>0 && !stageTaa)`; presets keep sourceDeblock=0, presharpen=0, stageTaa=1. Reachable via the Deblock slider |
| `motion_blocks` | **on** (via TAA setup) | 8 px blocks; policy 2 = full search (env `LUCID_TAA_MOTION_POLICY` 0–2); valid = historyValid && stageMotion |
| `taa_luma` | **on** | feedback 0.50 (min 0.45), gamma 1.25; ping-pong history River16Float textures |
| `detail_enhance_luma` | on except Clean | radius 2 (learned 2×), referenceRadius 4 → gainNormalisation 1.5; effective sharpness: Clean 0, Subtle 0.60, Standard 1.125, Strong 1.5; fine 0 in all presets (×1.5); micro 0 (not normalised); mid 0; lobe: spacing 0.7×4/2 → clamped 1.0; flat 0.004, edge 0.030, deblock 0 |
| `grade_luma` | on except Clean | black/white/contrast: Clean 0/1/0, Subtle .02/.99/.10, Standard .02/.99/.20, Strong .03/.985/.30; grain 0 |
| `oklab_chroma` + `apply_luma_gain` | **off** | saturation = 1.0 in all presets (abs(sat−1) ≤ 0.001 skips) despite `stageOklab=1` |
| `grade_chroma` | **off** | same saturation gate |

- **Clean still runs pre-stage deband + motion/TAA**; only the post stages
  become identity. Presets never touch stage toggles.
- History resets: frame-size change, timestamp gap ≤ 0 or > 0.25 s, change
  of `stageTaa`/`stageMotion`/`temporal`, command failure. Browser frames
  pass `sourceRect=.zero`, so rect-change reset never fires on that path.
  Small forward seeks (<0.25 s) do **not** reset history — upstream behaviour.
- Error semantics: preprocess failure → frame passes through uncleaned;
  detail-process failure → reconstructed frame used; learned-upscale
  failure → frame dropped, error recorded, **no fallback scaler**.
- Metal plane formats: NV12 → r8Unorm/rg8Unorm; history r16Float; motion
  field rgba16Float; CDEF directions rg32Float; Oklab gain r16Float.
  Threadgroups 16×16 throughout.

## 4. Admission and fallback

- **Verified admission** (`AppCoordinator.ineligibilityReason` +
  `LearnedUpscaler.variant`): visible video report; not ended; not
  picture-in-picture; intrinsic ≥128×72; player rect ≥200×100 CSS px;
  `rect.w × dpr > iw × (1.15 new session | 1.0 keeping same session)`
  (width only, strict); a model rung ≥ source in both dimensions with area
  ≤1.5× source and cost ≤ 33.33 ms (calibrated measurement if present,
  else M4 Pro bootstrap table). Budget in `variant()` is always the 30 fps
  interval; `budget(forFrameRate:)` exists but shipping callers use the
  default. Single global session; preference: playing > paused, focused >
  unfocused, keep current, larger area, session-id tiebreak. Reports stale
  after 3 s (1 s sweep); a session missing <1.5 s is tolerated before teardown.
- **"Unprotected" is emergent, not an explicit check:** protected content
  fails `VideoFrame`/canvas readback; after >5 errors streaming stops.
- **Verified ScreenCaptureKit overlay fallback:** only after 6 s
  (24×250 ms) with zero decoded frames; requires a matched real browser
  window (CGWindowList matching) and Screen Recording permission; captures
  the window crop at decoded resolution (420v, 60 fps cap, queueDepth 4, no
  cursor/audio); presents through a borderless overlay window that follows
  the browser window, with cutouts for page controls and corner-radius
  masking, paced at capture PTS + latency (default 40 ms, persisted).
  If the page draws frames itself the overlay is forced hidden and unneeded.

## 5. Feature inventory (verified, beyond brief §2)

Extension (unchanged on Linux): video discovery via MutationObserver live
set (shadow DOM, same-origin iframes), largest-visible-area picker (paused
×0.25), per-frame surface positioning after `object-fit`, fullscreen/PiP
reporting, cutout computation (12×7 grid, merged, cap 16 — overlay path
only), controls-gap clearing, paused-video 250 ms re-send pump (same media
timestamp ⇒ TAA history reset each resend), play/playing/seeked/ended/
loadeddata/timeupdate pump restarts, bfcache pagehide/pageshow handling,
surface stale-clear after 400 ms, newest-only rAF presentation with 150 ms
latency reject, WebGL2 separable Lanczos-3 final stretch for magnification
only (`?gl=0` disables; context-loss falls back to 2D/CSS), presented-ack
latency reporting.

Native: `BridgeControl` from page/lab (comparing, enabled, latency,
tuning dict of 31 keys, resetTuning, shoot gated by `LUCID_DEBUG`/
`LUCID_SHOOT`; `engine` field ignored), status broadcast schema
(20 fields, 1 Hz + on change), presentation metrics window (1 s, monotonic
seq, latency 0–2000 ms accepted), delivery counters, device calibration
persisted as JSON keyed `gpu|memory|OS|build|modelStem` with monotonicity
plausibility check (cost must not fall >10% as pixels rise).

UI: menu-bar-only accessory app (no Dock icon, no windows at launch);
popover panel 360 pt with enable switch, status/stats, Clean/Subtle/
Standard/Strong segmented picker, hold-to-compare drag, Launch-at-login
toggle, companion-setup help, Picture adjustments sliders (Sharpen 0–1.6,
Detail 0–2, Deblock 0–0.08, Black 0–0.10, Contrast 0–0.5, Colour 0.8–1.4),
Reset (reloads tuning defaults; does not re-apply preset), Quit;
developer stage toggles only under `LUCID_DEBUG`; right-click menu mirrors
panel (enable, Quality submenu, Launch at Login, Open Login Items, Open
Test Lab ⌘T, version item, Quit). Persisted: `strength` (default Standard),
`enhancementEnabled` (default true), `latencySeconds` (default 0.040).
Slider/tuning changes are **not** persisted across relaunches.

Diagnostics (non-shipping entry points): `--bench`, `--pipeline-ms`,
`--delivery-ms`, `--color-probe`, `--panel-snapshot`. Sparkle 2.9 is pinned
in `Package.resolved` but referenced nowhere in code — there is no in-app
updater to port; Mac updates are manual DMG replacement.

## 6. Architecture (upstream, verified) and migration map

Upstream: single-process Swift app. Video reports and control over the
loopback WS; decoded frames (LUCF packets) routed single-slot to
`DecodedFrameSource` → `EnhancementPipeline` actor (preprocess → CoreML
learned upscale via `LearnedUpscaler`, CPU+GPU default → detail process)
→ `EnhancedFrameSender` (tight NV12 LUCE) → attached surface connection.
Screen-capture fallback shares the same pipeline actor. Non-shipping
engines (`EngineKind.apple/.lucid`, `TiledVideoToolboxUpscaler`,
`SuperResolutionSession`) are reachable only via bench/comparison-shooter
paths (`comparisonPathEnabled` false by default).

| Upstream component | Linux destination |
|---|---|
| `BrowserExtension/**` | verbatim copy (unchanged); Safari companion excluded |
| `BridgeAuth.swift` / token issuer | engine token-issuer thread, same ports/Origin rules |
| `BrowserBridgeServer.swift` | engine WebSocket server (hello auth, attach routing, 1-in-flight drop, status/presented/control) |
| `DecodedFrameSource.swift`, `VideoColorInfo.swift` | ingest + explicit colour conversion (documented filters; VT parity unverified — no Mac) |
| `DecodedFrameRouter.swift` | single-slot pending in ingest |
| `LearnedUpscaler.swift` | OpenVINO per-rung sessions (Phase 1 conversion) |
| `DetailEnhancer.swift` (13 kernels) | OpenCL C kernels in `engine/shaders/` (see `phase1-report.md` inventory) |
| `DeviceCalibration.swift` | engine calibration, XDG state, same signature/plausibility rules |
| `EnhancementPipeline.swift` | engine GPU-thread frame loop, same order/error semantics |
| `AppCoordinator.swift` (policy, presets, Tuning) | engine-owned session policy; UI talks D-Bus |
| `MenuBarController` / `ControlPanel` / `AppState` | `lucid-ui` GTK4 window + StatusNotifierItem |
| `LoginItemController.swift` | systemd user service enable/disable ("Launch at login") |
| `CaptureSession`, `WindowTracker`, `ShadowLayer*`, `FramePresenter` | screen-capture fallback — **deferred parity gap** (below) |
| `Diagnostics/*`, `--bench` etc. | engine probe/benchmark modes |
| `TestSite/lab.html` | dev harness, kept; its built-in preset table is stale vs `Tuning.apply` (lab drift noted, not truth) |

## 7. Licence audit (verified)

- Root: MIT, © 2026 Braedon Saunders (`LICENSE`).
- NanoVSR adaptation: MIT, © 2026 Filip Pawlicki, Marcel Kańduła, Marcin
  Pucek, Kamil Dobies (`NOTICE`, `Lucid/Resources/ThirdPartyNotices.txt`).
  No pretrained NanoVSR weights are used.
- SPAN: Apache-2.0 — historical models/dev tools only; not in the shipping
  binary. Retain `Tools/architectures/LICENSE.txt` text if redistributed.
- Kernel algorithms implemented from published descriptions (AV1 CDEF
  divisor table per dav1d, Karis TAA, libplacebo/mpv stochastic debanding,
  FidelityFX CAS lobe, Ottosson Oklab, H.264 deblocking Tables 8-16/8-17);
  no code copied from those projects (`NOTICE`).
- Test material not distributed (Big Buck Bunny/Sintel CC-BY 3.0, Chimera
  CC-BY); Sparkle MIT but unused. **Linux build must ship MIT + NanoVSR
  notices; audit OpenVINO/OpenCL/GTK third-party licences at packaging.**

## 8. Target hardware (recorded 2026-12-23, verified on this machine)

HP 250 G9; Intel Core i5-1235U (10 cores/12 threads, AVX2 + AVX-VNNI, no
AVX-512/AMX); Intel Alder Lake-UP3 GT2 integrated graphics (Iris Xe class),
kernel driver **i915** bound to card1, Mesa 26.2; 8 GB RAM (7.4 GiB) —
**channel/single-vs-dual unknown** (dmidecode requires root; not run).
Installed: Google Chrome 159, PipeWire, VA-API libs, torch 2.12.1+cpu,
cmake/ninja/g++ 15, clang 21. Absent: Intel OpenCL ICD (OpenCL ICD loader only),
OpenVINO, coremltools, clinfo, GTK4 headers. Ubuntu 26.04, kernel 7.0.
Convolution cost estimates (brief §7) verified arithmetically from the
graph: 640×360 ≈ 17.6 GFLOP/frame, 864×480 ≈ 31.7, 1280×720 ≈ 70.3
(derived, **estimated** until benchmarked).

## 9. Tests present upstream (inventory)

- Swift `LucidTests`: 68 tests (DeviceCalibration 14, FrameIntegrity 29,
  LoginItem 6, LucidTests 19) incl. real Metal/CoreML frame-integrity and
  model-prediction tests; `LucidUITests`: 2 launch tests. Not runnable here
  (no macOS/Xcode) — labelled unverified, not passing.
- JS: `Tools/stream-policy.test.js` (8 tests, re-run Phase 0: passing) and
  `Tools/frontier_eval/test_surface_capture.cjs`; Python experiments:
  `test_nano_trunk.py`, `test_native_stages.py` (Torch emulation of
  deband/motion/TAA), `test_taa_motion.py`, `test_native_output_stages.py`
  (sharpen/grade emulation) — re-run Phase 0: 29 tests OK. Parity checker
  `check_native_stage_parity.py` compares emulation vs Metal (tol 1e-5,
  TAA 2e-5) and explicitly excludes NV12 conversion and non-default stages.

## 10. Phase 1 conditions and decisions (owner, 2026-12-23)

1. **Tray:** StatusNotifierItem, but do not rely on left-click (GNOME
   AppIndicator opens the menu on click) — the tray menu must contain an
   **"Open panel"** item.
2. **Screen-capture fallback: DEFERRED, not removed.** Tracked as an open
   parity gap; revisit at the Phase 5 gate.
3. **Developer toggles:** included, behind `LUCID_DEBUG=1` (as upstream).
4. **XDG paths:** settings `~/.config/lucid/`, state/token
   `~/.local/state/lucid/`, calibration alongside state.
5. No Mac: VideoToolbox resize/colour behaviour cannot be probed. Linux
   replacements use **documented filters, recorded in `docs/phase1-report.md`**,
   with parity labelled **unverified against VideoToolbox**.
6. Parity reference is `ImageRange(trunk)` including clamp and ×255.
7. All 13 kernels stay in the implementation inventory; the 5 default-path
   pixel kernels (`deband_plane`, `motion_blocks`, `taa_luma`,
   `detail_enhance_luma`, `grade_luma`) are implemented first.
8. No sudo / system-package installs without explicit owner approval;
   package lists presented first. User-space venv packages used for Phase 1
   tooling are listed in `docs/phase1-report.md`.
