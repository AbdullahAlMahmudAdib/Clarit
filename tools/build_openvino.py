#!/usr/bin/env python3
"""Build OpenVINO IR (FP32 and FP16) for all seven ladder shapes.

Source model: deploy-mode NanoTrunk(48,6,2x,frames=1,norm='none') loaded
strictly from the exactly-recovered FP16 tensors (models/recovered/), wrapped
in ImageRange (x255 + clamp) exactly as upstream's export does. Export path:
torch -> ONNX (opset 14, static per-shape input) -> openvino.convert_model.
FP16 IR via ov.save_model(compress_to_fp16=True).

Artifacts: models/openvino/lucidnano_{shape}_{fp32,fp16}/{model.xml,model.bin} removed? no:
models/openvino/lucidnano_{W}x{H}_fp32.xml/.bin and _fp16.xml/.bin
"""
import sys
from pathlib import Path

import numpy as np
import openvino as ov
import torch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "upstream" / "Tools"))
from architectures.nano_trunk import NanoTrunk  # noqa: E402

SHAPES = [(256, 144), (320, 180), (432, 240), (480, 270),
          (640, 360), (864, 480), (1280, 720)]


class ImageRange(torch.nn.Module):
    """Mirror of upstream Tools/convert_span.py ImageRange."""

    def __init__(self, inner):
        super().__init__()
        self.inner = inner

    def forward(self, x):
        return torch.clamp(self.inner(x) * 255.0, 0.0, 255.0)


def load_recovered():
    data = np.load(ROOT / "models/recovered/lucidnano_recovered.npz")
    model = NanoTrunk(channels=48, blocks=6, scale=2, frames=1,
                      norm="none", deploy=True).eval()
    state = {k: torch.from_numpy(np.asarray(data[k])) for k in data.files}
    missing_unexpected = model.load_state_dict(state, strict=True)
    assert not missing_unexpected.missing_keys and not missing_unexpected.unexpected_keys
    n = sum(p.numel() for p in model.parameters())
    print(f"recovered trunk strict-load OK; params={n}")
    assert n == 153072
    return ImageRange(model).eval()


def main():
    out = ROOT / "models/openvino"
    out.mkdir(parents=True, exist_ok=True)
    model = load_recovered()
    # Sanity mimicking upstream export checks (geometry, output level).
    with torch.no_grad():
        y = model(torch.rand(1, 3, 144, 256))
    assert y.shape == (1, 3, 288, 512) and float(y.std()) > 5, (y.shape, float(y.std()))
    print(f"sanity 256x144 -> {tuple(y.shape)} std={float(y.std()):.2f} (upstream gate: std>=5)")

    for (w, h) in SHAPES:
        name = f"lucidnano_{w}x{h}"
        example = torch.zeros(1, 3, h, w)
        onnx_path = out / f"{name}.onnx"
        with torch.no_grad():
            torch.onnx.export(model, example, str(onnx_path),
                              input_names=["input"], output_names=["output"],
                              opset_version=14, dynamo=False)
        # NOTE: ov.save_model defaults compress_to_fp16=True and mutates the
        # model; convert twice so the FP32 artifact is genuinely FP32.
        ov_model = ov.convert_model(str(onnx_path))
        fp32_xml = out / f"{name}_fp32.xml"
        ov.save_model(ov_model, str(fp32_xml), compress_to_fp16=False)
        ov_model16 = ov.convert_model(str(onnx_path))
        fp16_xml = out / f"{name}_fp16.xml"
        ov.save_model(ov_model16, str(fp16_xml), compress_to_fp16=True)
        print(f"{name}: wrote {fp32_xml.name}, {fp16_xml.name}")


if __name__ == "__main__":
    main()
