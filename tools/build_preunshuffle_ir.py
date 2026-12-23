#!/usr/bin/env python3
"""Generate the optional two-input pre-unshuffle OpenVINO IR variants.

For every rung 256x144..1280x720 this copies the FP16 IR and adds one extra
Parameter `pre` shaped [1,12,h/2,w/2]; the feat_extract convolution reads
that parameter instead of the in-graph PixelUnshuffle(2). The original
`input` still feeds the in-graph bilinear resize branch. Weights, all other
layers and model output are unchanged; at runtime pre_unshuffle.cl produces
the exact same PixelUnshuffle values on the shared OpenCL queue.

Usage: python3 tools/build_preunshuffle_ir.py
"""
from pathlib import Path
import copy
import shutil
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
MODELS = ROOT / "models/openvino"
SHAPES = [(256, 144), (320, 180), (432, 240), (480, 270),
          (640, 360), (864, 480), (1280, 720)]


def main():
    for w, h in SHAPES:
        src = MODELS / f"lucidnano_{w}x{h}_fp16.xml"
        tree = ET.parse(src)
        root = tree.getroot()
        layers = root.find("layers")
        param0 = [l for l in layers if l.get("type") == "Parameter"][0]
        conv = [l for l in layers
                if l.get("type") == "Convolution" and "feat_extract" in l.get("name", "")][0]
        edge = [e for e in root.find("edges")
                if e.get("to-layer") == conv.get("id") and e.get("to-port") == "0"][0]
        new_id = str(max(int(l.get("id")) for l in layers) + 1)
        new = copy.deepcopy(param0)
        new.set("id", new_id)
        new.set("name", "pre")
        port = new.find("output/port")
        port.set("names", "pre")
        new.find("data").set("shape", f"1,12,{h // 2},{w // 2}")
        for d, v in zip(port.findall("dim"), ["1", "12", str(h // 2), str(w // 2)]):
            d.text = v
        layers.append(new)
        edge.set("from-layer", new_id)
        edge.set("from-port", "0")
        out = MODELS / f"lucidnano_{w}x{h}_fp16_pre.xml"
        tree.write(out, encoding="utf-8", xml_declaration=True)
        shutil.copy(src.with_suffix(".bin"), out.with_suffix(".bin"))
        print("wrote", out.relative_to(ROOT))


if __name__ == "__main__":
    main()
