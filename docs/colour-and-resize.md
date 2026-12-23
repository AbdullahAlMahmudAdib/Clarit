# Colour conversion and resize choices (Linux replacements for VideoToolbox)

**Parity status: UNVERIFIED against VideoToolbox.** There is no Mac in this
project, so upstream's VT pixel-transfer behaviour (filters, chroma-siting
handling, transfer-function handling, dithering) cannot be probed. The
choices below are documented, deterministic replacements that match
upstream's *declared* colour contract (metadata in/out, ranges, tags
preserved). Phase 4/5 must treat any VT-specific deviation as a known
parity gap, not a silent difference.

## Colour contract being preserved (verified from upstream source)

- Browser frames accepted: BGRA/BGRX/RGBA/RGBX/I420/I420A/NV12 with WebCodecs
  colour metadata. PQ/HLG and unknown explicit metadata are declined
  (JS allowlists in `stream-policy.js`; native `VideoColorInfo`).
- Normalisation target: **video-range NV12, primaries BT.709, matrix BT.709,
  transfer preserved** (sRGB sources stay sRGB-tagged, others BT.709).
  Missing metadata defaults to Rec.709; unknown metadata is *not* defaulted.
- Model input: RGB image (CoreML graph multiplies by 1/255 in FP32, casts to
  FP16). Upstream reaches it via VT NV12→BGRA8 — i.e. upstream quantises to
  8-bit RGB before the 1/255 scale.
- Model output: RGB 0–255 (clamped in-graph), tagged with the *source*
  frame's transfer encoding (matrix forced `rgb`, full range), converted
  back to the pipeline format (420v) by VT.
- Sender: tight NV12, `format=NV12`, colourSpace read back from the output
  buffer and carried in the LUCE header; the page paints it as BT.709
  video-range unless meta says otherwise.

## Documented Linux choices

Matrix/range (gamma-encoded domain, no transfer-curve conversion in either
direction — the same semantic upstream's `normalize()` asks VT for):
Kr=0.2126, Kb=0.0722, Kg=0.7152.
`Y = 16 + 219·(Kr·R+Kg·G+Kb·B)`, `Cb = 128 + 224·(B−Ylin)/(2(1−Kb))`,
`Cr = 128 + 224·(R−Ylin)/(2(1−Kr))` (R,G,B ∈ [0,1]); inverse solves the
same system and clamps to [0,1]. Reference implementation:
`tools/benchmark_openvino.py` (`rgb8_to_nv12` / `nv12_to_rgb_f32`), to be
reimplemented as OpenCL kernels in Phase 4 with identical formulas.

- **Chroma subsampling (RGB→NV12):** 2×2 box average of gamma-encoded RGB,
  then matrix. (VT's exact chroma filtering is unknown.)
- **Chroma upsampling (NV12→RGB), left siting (default, `stageSiting=1`):**
  nearest-neighbour 2×2 replication — the chroma sample serves the 2×2 luma
  block it sits in.
- **Centre siting (`stageSiting=0`):** bilinear chroma resample offset by
  half a luma pixel (0.25 chroma texel), matching upstream's documented
  half-pixel shift semantics. Not yet implemented (Phase 4 conversion
  kernels); Phase 1 measurements used nearest only.
- **Quantisation:** round-to-nearest-even (`rint`) + clamp at every 8-bit
  boundary. **Deviation recorded:** Linux model input is float RGB taken
  directly from NV12, skipping upstream's intermediate BGRA8 quantisation.
  Measured effect at 640×360 (documented chain vs direct RGB input):
  MAE 2.41/255, PSNR 37.5 dB — dominated by 4:2:0 subsampling and 8-bit
  NV12 quantisation that upstream also incurs. Revisit if parity worktools
  later show the BGRA8 step matters.
- **Rung resize (source → model input size):** separable bilinear
  (triangle) kernel, `align_corners=False` geometry, gamma-encoded domain,
  edge clamp. Upstream uses VT with default scaling mode/filter (unknown).
- **Sender downscale (reconstructed > 1.5× box width):** same documented
  bilinear choice. Upstream sets VT scaling mode Trim with default filter
  (unknown).
- **Browser-side final stretch** is not our code: unchanged extension uses
  canvas bilinear or its WebGL2 Lanczos-3 path.

## Phase 5 screen-capture conversion

The X11 fallback in `engine/src/capture.cpp` reads the selected video-box
rectangle as X server pixels, bilinearly resamples to the report's decoded
dimensions, converts BGRA to tight video-range BT.709 NV12 with the same
matrix coefficients and 2×2 box chroma average above, then uses the existing
normal pipeline. The overlay reverses that mapping (NV12→BGRA), bilinearly
scales to the physical video box, and presents via XShm. This is a Linux
equivalent, not a measurement of ScreenCaptureKit/VideoToolbox output. The
capture path has an additional display-resampling and 8-bit BGRA conversion
stage; its chroma, transfer and filter parity with macOS remains unverified.

## What this does not claim

Any equivalence with VT's internal resampling, chroma-siting honoring
(upstream notes VT does *not* honour the chroma-location attachment — its
`prepareSource` pre-shifts chroma when centre siting is selected), gamut
mapping, or transfer-function conversions. All such comparisons are
**unverified** until/unless a Mac becomes available for probe vectors.
