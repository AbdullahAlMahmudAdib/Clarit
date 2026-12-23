#!/usr/bin/env python3
"""640x360 OpenVINO CPU vs GPU: parity vs ImageRange(trunk) + latency.

Configs: CPU/GPU x FP32/FP16 IR, GPU with PERFORMANCE_HINT=LATENCY and
NUM_STREAMS=1 attempt. Synchronous infer timing (warmup 5, samples 30).
Results -> results/phase1_gpu640.json. Inference-only FPS = 1000/p50 ms
(not end-to-end presented FPS).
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


class ImageRange(torch.nn.Module):
    def __init__(self, inner):
        super().__init__()
        self.inner = inner

    def forward(self, x):
        return torch.clamp(self.inner(x) * 255.0, 0.0, 255.0)


def metrics(ref, got):
    diff = got.astype(np.float64) - ref.astype(np.float64)
    mae = float(np.abs(diff).mean())
    mx = float(np.abs(diff).max())
    mse = float((diff ** 2).mean())
    psnr = float(10 * math.log10(255.0**2 / mse)) if mse > 0 else float("inf")
    return {"mae_255": mae, "max_abs_255": mx, "psnr_db": psnr}


def pct(ts, p):
    ts = sorted(ts)
    return ts[min(len(ts) - 1, max(0, math.ceil(p / 100 * len(ts)) - 1))]


def main():
    core = ov.Core()
    print("devices:", core.available_devices)
    data = np.load(ROOT / "models/recovered/lucidnano_recovered.npz")
    trunk = NanoTrunk(channels=48, blocks=6, scale=2, frames=1,
                      norm="none", deploy=True).eval()
    trunk.load_state_dict({k: torch.from_numpy(np.asarray(data[k])) for k in data.files}, strict=True)
    ref_model = ImageRange(trunk).eval()

    rng = np.random.default_rng(120)
    px = rng.integers(0, 256, (360, 640, 3), dtype=np.uint8)  # same vector as Phase 1 CPU parity
    feed = (px.astype(np.float32) / 255.0).transpose(2, 0, 1)[None]
    with torch.no_grad():
        ref = ref_model(torch.from_numpy(feed))[0].permute(1, 2, 0).numpy()

    configs = [
        ("cpu_fp32", "CPU", "fp32", {}),
        ("cpu_fp16", "CPU", "fp16", {}),
        ("gpu_fp32_latency", "GPU", "fp32", {"PERFORMANCE_HINT": "LATENCY"}),
        ("gpu_fp16_latency", "GPU", "fp16", {"PERFORMANCE_HINT": "LATENCY"}),
        ("gpu_fp16_latency_1stream", "GPU", "fp16",
         {"PERFORMANCE_HINT": "LATENCY", "NUM_STREAMS": "1"}),
        ("gpu_fp16_default", "GPU", "fp16", {}),
    ]
    results = {"shape": "640x360", "devices": core.available_devices, "configs": {}}
    for name, device, prec, cfg in configs:
        xml = ROOT / f"models/openvino/lucidnano_640x360_{prec}.xml"
        entry = {"device": device, "ir": prec, "config": cfg}
        try:
            model = core.read_model(str(xml))
            compiled = core.compile_model(model, device, cfg) if cfg else core.compile_model(model, device)
            req = compiled.create_infer_request()
            out = req.infer([feed])[compiled.outputs[0]][0].transpose(1, 2, 0)
            entry["parity_vs_torch_fp32ref"] = metrics(ref, out)
            for _ in range(5):
                req.infer([feed])
            ts = []
            for _ in range(30):
                t0 = time.perf_counter()
                req.infer([feed])
                ts.append((time.perf_counter() - t0) * 1000.0)
            entry["latency_ms"] = {"p50": pct(ts, 50), "p95": pct(ts, 95),
                                   "min": min(ts), "samples": len(ts)}
            entry["inference_fps_at_p50"] = 1000.0 / pct(ts, 50)
        except Exception as e:  # noqa: BLE001
            entry["error"] = f"{type(e).__name__}: {e}"
        results["configs"][name] = entry
        if "error" in entry:
            print(f"{name}: ERROR {entry['error'][:200]}")
        else:
            m = entry["parity_vs_torch_fp32ref"]
            t = entry["latency_ms"]
            print(f"{name}: MAE={m['mae_255']:.5f} max={m['max_abs_255']:.3f} "
                  f"PSNR={m['psnr_db']:.1f}dB p50={t['p50']:.2f}ms p95={t['p95']:.2f}ms "
                  f"inferFPS={entry['inference_fps_at_p50']:.1f}")

    outdir = ROOT / "results"
    outdir.mkdir(exist_ok=True)
    (outdir / "phase1_gpu640.json").write_text(json.dumps(results, indent=2) + "\n")
    print(f"wrote {outdir/'phase1_gpu640.json'}")


if __name__ == "__main__":
    main()
