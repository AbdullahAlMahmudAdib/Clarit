#!/usr/bin/env python3
"""Phase 1 parity + latency: OpenVINO FP32/FP16 vs torch ImageRange reference.

Reference = ImageRange(NanoTrunk deploy) with recovered tensors widened
FP16->FP32, computed in PyTorch FP32 on CPU (upstream/Tools architecture).

Documented colour conversions (VideoToolbox cannot be probed without a Mac;
parity of *these choices* against VideoToolbox is UNVERIFIED):
  RGB8 -> NV12 : BT.709 limited-range matrix applied to gamma-encoded values,
                 chroma from 2x2 box-averaged RGB, round-to-nearest + clamp.
  NV12 -> RGB  : chroma nearest-neighbour (2x2 replicate, left-sited) upsample,
                 inverse BT.709 limited matrix, clamp, /255.
Matrices derived from Kr=0.2126, Kb=0.0722 (BT.709 / ITU-R BT.709-6):
  Y  = 16  + 219*(Kr*R + Kg*G + Kb*B)
  Cb = 128 + 224*(B - Ylin)/(2*(1-Kb))
  Cr = 128 + 224*(R - Ylin)/(2*(1-Kr))     with R,G,B,Ylin in [0,1]
"""
import json
import math
import sys
import time
from pathlib import Path

import numpy as np
import openvino as ov
import torch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "upstream" / "Tools"))
from architectures.nano_trunk import NanoTrunk  # noqa: E402

SHAPES = [(256, 144), (320, 180), (432, 240), (480, 270),
          (640, 360), (864, 480), (1280, 720)]
KR, KB = 0.2126, 0.0722
KG = 1.0 - KR - KB


class ImageRange(torch.nn.Module):
    def __init__(self, inner):
        super().__init__()
        self.inner = inner

    def forward(self, x):
        return torch.clamp(self.inner(x) * 255.0, 0.0, 255.0)


def load_reference():
    data = np.load(ROOT / "models/recovered/lucidnano_recovered.npz")
    model = NanoTrunk(channels=48, blocks=6, scale=2, frames=1,
                      norm="none", deploy=True).eval()
    model.load_state_dict({k: torch.from_numpy(np.asarray(data[k])) for k in data.files},
                          strict=True)
    return ImageRange(model).eval()


# ---------------- documented colour conversion ----------------
def rgb8_to_nv12(rgb: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """rgb: HxWx3 uint8 -> (Y HxW uint8, UV H/2xW/2x2 uint8 interleaved-ready)."""
    f = rgb.astype(np.float32) / 255.0
    ylin = KR * f[..., 0] + KG * f[..., 1] + KB * f[..., 2]
    y = 16.0 + 219.0 * ylin
    h, w = y.shape
    small = f.reshape(h // 2, 2, w // 2, 2, 3).mean(axis=(1, 3))  # 2x2 box
    slin = KR * small[..., 0] + KG * small[..., 1] + KB * small[..., 2]
    cb = 128.0 + 224.0 * (small[..., 2] - slin) / (2 * (1 - KB))
    cr = 128.0 + 224.0 * (small[..., 0] - slin) / (2 * (1 - KR))
    quant = lambda a: np.clip(np.rint(a), 0, 255).astype(np.uint8)
    return quant(y), np.stack([quant(cb), quant(cr)], axis=-1)


def nv12_to_rgb_f32(y: np.ndarray, uv: np.ndarray) -> np.ndarray:
    """Y HxW uint8, UV H/2xW/2x2 uint8 -> HxWx3 float32 in [0,1]."""
    ylin = (y.astype(np.float32) - 16.0) / 219.0
    cb = np.repeat(np.repeat((uv[..., 0].astype(np.float32) - 128.0) / 224.0, 2, axis=0), 2, axis=1)
    cr = np.repeat(np.repeat((uv[..., 1].astype(np.float32) - 128.0) / 224.0, 2, axis=0), 2, axis=1)
    b = ylin + cb * 2 * (1 - KB)
    r = ylin + cr * 2 * (1 - KR)
    g = (ylin - KR * r - KB * b) / KG
    return np.clip(np.stack([r, g, b], axis=-1), 0.0, 1.0)


# ---------------- metrics / timing ----------------
def metrics(ref: np.ndarray, got: np.ndarray):
    diff = got.astype(np.float64) - ref.astype(np.float64)
    mae = float(np.abs(diff).mean())
    mx = float(np.abs(diff).max())
    mse = float((diff ** 2).mean())
    psnr = float(10 * math.log10(255.0 ** 2 / mse)) if mse > 0 else float("inf")
    return {"mae_255": mae, "max_abs_255": mx, "psnr_db": psnr}


def time_fn(fn, warmup, samples):
    for _ in range(warmup):
        fn()
    ts = []
    for _ in range(samples):
        t0 = time.perf_counter()
        fn()
        ts.append((time.perf_counter() - t0) * 1000.0)
    ts.sort()
    return ts


def pct(ts, p):
    return ts[min(len(ts) - 1, max(0, math.ceil(p / 100 * len(ts)) - 1))]


def main():
    results = {"parity": {}, "timing_ms": {}, "devices": {}}
    core = ov.Core()
    results["devices"]["available"] = core.available_devices
    ref_model = load_reference()

    for (w, h) in SHAPES:
        # Upstream export verification input: default_rng(120) per shape.
        rng = np.random.default_rng(120)
        pixels = rng.integers(0, 256, (h, w, 3), dtype=np.uint8)
        x = torch.from_numpy(pixels.astype(np.float32) / 255.0).permute(2, 0, 1)[None]
        with torch.no_grad():
            ref = ref_model(x)[0].permute(1, 2, 0).numpy()
        key = f"{w}x{h}"
        results["parity"][key] = {}
        results["timing_ms"][key] = {}
        feed = x.numpy()
        for prec in ("fp32", "fp16"):
            xml = ROOT / f"models/openvino/lucidnano_{w}x{h}_{prec}.xml"
            m = ov.Core().read_model(str(xml))
            compiled = core.compile_model(m, "CPU")
            req = compiled.create_infer_request()
            out = req.infer([feed])[compiled.outputs[0]]
            got = out[0].transpose(1, 2, 0)
            results["parity"][key][prec] = metrics(ref, got)
            warm, samp = (2, 10) if w * h <= 640 * 360 else (1, 5)
            ts = time_fn(lambda: req.infer([feed]), warm, samp)
            results["timing_ms"][key][prec] = {
                "device": "CPU", "samples": samp,
                "p50": pct(ts, 50), "p95": pct(ts, 95), "min": ts[0]}
            print(f"{key} {prec}: MAE={results['parity'][key][prec]['mae_255']:.4f} "
                  f"max={results['parity'][key][prec]['max_abs_255']:.2f} "
                  f"PSNR={results['parity'][key][prec]['psnr_db']:.2f} dB  "
                  f"p50={pct(ts, 50):.1f} ms")

    # FP16-activation probing: CPU plugin executes FP16-weights models in
    # FP32 activations, so force a precision hint, and measure a torch
    # half-precision proxy (labelled estimate, not OpenVINO GPU behaviour).
    probe = {}
    try:
        m = core.read_model(str(ROOT / "models/openvino/lucidnano_640x360_fp16.xml"))
        hinted = core.compile_model(m, "CPU", {"INFERENCE_PRECISION_HINT": "f16"})
        rng = np.random.default_rng(120)
        px = rng.integers(0, 256, (360, 640, 3), dtype=np.uint8)
        feed = (px.astype(np.float32) / 255.0).transpose(2, 0, 1)[None]
        with torch.no_grad():
            ref = ref_model(torch.from_numpy(feed))[0].permute(1, 2, 0).numpy()
        got = hinted.create_infer_request().infer([feed])[hinted.outputs[0]][0].transpose(1, 2, 0)
        probe["ov_cpu_f16_hint_640"] = metrics(ref, got)
    except Exception as e:  # noqa: BLE001
        probe["ov_cpu_f16_hint_640_error"] = f"{type(e).__name__}: {e}"
    try:
        half = load_reference().half()
        torch.set_num_threads(4)
        for (w, h) in ((256, 144), (640, 360)):
            rng = np.random.default_rng(120)
            px = rng.integers(0, 256, (h, w, 3), dtype=np.uint8)
            xin = torch.from_numpy((px.astype(np.float32) / 255.0)).permute(2, 0, 1)[None]
            with torch.no_grad():
                ref = ref_model(xin)[0].permute(1, 2, 0).numpy()
                got = half(xin.half()).float()[0].permute(1, 2, 0).numpy()
            probe[f"torch_half_proxy_{w}x{h}"] = metrics(ref, got)
    except Exception as e:  # noqa: BLE001
        probe["torch_half_proxy_error"] = f"{type(e).__name__}: {e}"
    results["fp16_activation_probe"] = probe
    print("fp16 probe:", json.dumps(probe)[:600])

    # GPU attempt (recorded, not fatal).
    gpu_info = {"available_devices": core.available_devices}
    try:
        m = core.read_model(str(ROOT / "models/openvino/lucidnano_640x360_fp16.xml"))
        c = core.compile_model(m, "GPU")
        gpu_info["compile_640x360_fp16"] = "OK"
    except Exception as e:  # noqa: BLE001
        gpu_info["compile_640x360_fp16_error"] = f"{type(e).__name__}: {e}"
    results["devices"]["gpu_attempt"] = gpu_info
    print("GPU attempt:", json.dumps(gpu_info)[:300])

    # ---- 640x360 end-to-end native loop with documented conversions ----
    H, W = 360, 640
    yy, xx = np.mgrid[0:H, 0:W]
    rng = np.random.default_rng(7)
    frame = np.zeros((H, W, 3), dtype=np.float32)
    frame[..., 0] = xx / W
    frame[..., 1] = yy / H
    frame[..., 2] = 0.5 + 0.5 * np.sin(xx / 23.0) * np.cos(yy / 31.0)
    frame += (rng.random((H, W, 3), dtype=np.float32) - 0.5) * 0.08
    frame[80:180, 120:340] = [0.9, 0.2, 0.1]
    frame[200:300, 400:560] = [0.1, 0.3, 0.85]
    src_rgb8 = (np.clip(frame, 0, 1) * 255).astype(np.uint8)

    def conv_in(rgb8):
        yv, uv = rgb8_to_nv12(rgb8)
        return nv12_to_rgb_f32(yv, uv)

    t_in = time_fn(lambda: conv_in(src_rgb8), 2, 10)
    rgb_f = conv_in(src_rgb8)
    feed640 = rgb_f.transpose(2, 0, 1)[None].astype(np.float32)
    xml = ROOT / "models/openvino/lucidnano_640x360_fp16.xml"
    compiled = core.compile_model(core.read_model(str(xml)), "CPU")
    req = compiled.create_infer_request()
    out_req = req.infer([feed640])[compiled.outputs[0]]

    def conv_out(rgb255):
        rgb8 = np.clip(np.rint(rgb255), 0, 255).astype(np.uint8)
        return rgb8_to_nv12(rgb8.transpose(1, 2, 0) if rgb8.ndim == 3 and rgb8.shape[0] == 3 else rgb8)

    out_rgb255 = out_req[0]
    t_out = time_fn(lambda: conv_out(out_rgb255), 2, 10)
    t_inf = time_fn(lambda: req.infer([feed640]), 2, 10)

    # Conversion-induced delta: direct RGB float input vs NV12-roundtripped input.
    with torch.no_grad():
        direct_in = torch.from_numpy(src_rgb8.astype(np.float32) / 255.0).permute(2, 0, 1)[None]
        ref_direct = ref_model(direct_in)[0].permute(1, 2, 0).numpy()
    via_conv = out_rgb255.transpose(1, 2, 0)
    results["e2e_640x360"] = {
        "source": "synthetic RGB8 640x360 (deterministic, seed 7)",
        "rung": "640x360", "model_input": "640x360 RGB f32 [0,1] (via documented NV12 roundtrip)",
        "convert_in_ms": {"p50": pct(t_in, 50), "p95": pct(t_in, 95)},
        "inference_cpu_fp16_ms": {"p50": pct(t_inf, 50), "p95": pct(t_inf, 95)},
        "convert_out_ms": {"p50": pct(t_out, 50), "p95": pct(t_out, 95)},
        "native_loop_p50_ms": pct(t_in, 50) + pct(t_inf, 50) + pct(t_out, 50),
        "conversion_roundtrip_vs_direct": metrics(ref_direct, via_conv),
        "note": "numpy CPU conversions; final OpenCL kernels will differ. "
                "Browser transport/capture-to-canvas e2e requires Phase 2/3 engine.",
    }
    print("e2e 640:", json.dumps(results["e2e_640x360"], indent=1)[:800])

    outdir = ROOT / "results"
    outdir.mkdir(exist_ok=True)
    (outdir / "phase1_openvino.json").write_text(json.dumps(results, indent=2) + "\n")
    print(f"wrote {outdir/'phase1_openvino.json'}")


if __name__ == "__main__":
    main()
