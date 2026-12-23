#!/usr/bin/env python3
"""Pack recovered tensors for the WebGPU spike: FP32 LE in mapping order."""
import json
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tools/webgpu-spike"
ORDER = (["feat_extract.rbr_reparam.weight", "feat_extract.rbr_reparam.bias"]
         + [f"forward_net.{i}.rbr_reparam.{p}" for i in range(6) for p in ("weight", "bias")]
         + ["fusion.weight", "fusion.bias", "upsampler.0.weight", "upsampler.0.bias"])


def main():
    data = np.load(ROOT / "models/recovered/lucidnano_recovered.npz")
    OUT.mkdir(parents=True, exist_ok=True)
    buf = bytearray()
    manifest = []
    for k in ORDER:
        arr = np.asarray(data[k], dtype="<f4")
        manifest.append({"key": k, "shape": list(arr.shape),
                         "offset": len(buf), "numel": int(arr.size)})
        buf += arr.tobytes()
    (OUT / "weights.bin").write_bytes(bytes(buf))
    (OUT / "weights.json").write_text(json.dumps(manifest, indent=1))
    print(f"wrote {OUT/'weights.bin'} ({len(buf)} B, {len(manifest)} tensors)")

    # Deterministic static pattern for ?mode=check (mirrors benchmark e2e frame).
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
    rgb8 = (np.clip(frame, 0, 1) * 255).astype(np.uint8)
    (OUT / "pattern.rgb").write_bytes(rgb8.tobytes())
    print(f"wrote {OUT/'pattern.rgb'} ({rgb8.size} B)")


if __name__ == "__main__":
    main()
