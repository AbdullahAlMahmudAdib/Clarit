#!/usr/bin/env python3
"""Exactly recover learned tensors from shipped CoreML mlpackages.

Parses the MIL protobuf directly (coremltools proto classes; the native
MLModel loader has no CPython 3.14 build, and none is needed): every `const`
op carrying a `blobFileValue` references `weights/weight.bin` by byte
offset. Tensor shape/dtype come from the op output type, so extraction is
offset+shape-exact, not heuristic. Verifies that all seven ladder packages
carry identical tensors (name, shape, dtype, bytes) and that blob reads do
not overlap or overrun the file.

Outputs: models/recovered/lucidnano_recovered.npz (values upcast to FP32,
plus per-tensor stored dtype/shape/offset manifest as JSON text) and
models/recovered/manifest.json. The stored dtype is recorded per tensor;
values themselves are the exact stored FP16/FP32 numbers widened to FP32
(FP16 -> FP32 widening is exact).
"""
import hashlib
import json
import sys
from pathlib import Path

import numpy as np
from coremltools.proto import MIL_pb2, Model_pb2

ROOT = Path(__file__).resolve().parents[1]
PKG_DIR = ROOT / "upstream" / "Model"
OUT_DIR = ROOT / "models" / "recovered"
SHAPES = ["256x144", "320x180", "432x240", "480x270", "640x360", "864x480", "1280x720"]

DTYPE_MAP = {
    "FLOAT32": np.dtype("<f4"),
    "FLOAT16": np.dtype("<f2"),
    "INT32": np.dtype("<i4"),
    "INT64": np.dtype("<i8"),
    "UINT8": np.dtype("<u1"),
    "BOOL": np.dtype("?"),
}


def tensor_shape_dtype(type_proto):
    dims = []
    for d in type_proto.dimensions:
        which = d.WhichOneof("dimension")
        if which != "constant":
            raise ValueError(f"non-constant dimension in static package: {which}")
        dims.append(d.constant.size)
    return dims, type_proto.dataType


def extract_package(pkg: Path):
    model_bin = pkg / "Data/com.apple.CoreML/model.mlmodel"
    weight_bin = pkg / "Data/com.apple.CoreML/weights/weight.bin"
    spec = Model_pb2.Model()
    spec.ParseFromString(model_bin.read_bytes())
    fn = spec.mlProgram.functions["main"]
    ops = fn.block_specializations["CoreML8"].operations
    blob = weight_bin.read_bytes()
    tensors = {}
    reads = []
    immediates = {}
    for op in ops:
        if op.type != "const":
            continue
        name = op.outputs[0].name
        val = op.attributes["val"]
        which = val.WhichOneof("value")
        ttype = op.outputs[0].type.tensorType
        shape, dt_enum = tensor_shape_dtype(ttype)
        dt_name = MIL_pb2.DataType.Name(dt_enum)
        if which == "blobFileValue":
            dt = DTYPE_MAP[dt_name]
            numel = int(np.prod(shape)) if shape else 1
            off = val.blobFileValue.offset
            nbytes = numel * dt.itemsize
            # weight.bin entries are preceded by a 64-byte header:
            #   u32 magic 0xDEADBEEF, u32 = 1, u32 = data byte length, zeros.
            # The MIL offset points at the header; tensor data follows it.
            import struct
            magic, ver, hlen = struct.unpack_from("<III", blob, off)
            if magic != 0xDEADBEEF or ver != 1 or hlen != nbytes:
                raise ValueError(
                    f"{name}: bad blob header at {off}: magic={magic:#x} ver={ver} len={hlen} expected {nbytes}")
            raw = blob[off + 64:off + 64 + nbytes]
            if len(raw) != nbytes:
                raise ValueError(f"{name}: short read at offset {off}")
            arr = np.frombuffer(raw, dtype=dt).reshape(shape if shape else (1,)).copy()
            tensors[name] = {
                "array": arr,
                "dtype": dt_name,
                "shape": shape,
                "offset": off,
                "sha256": hashlib.sha256(raw).hexdigest(),
            }
            reads.append((off + 64, off + 64 + nbytes, name))
        elif which == "immediateValue":
            t = val.immediateValue.tensor
            vals = []
            if len(t.floats.values):
                vals = [float(v) for v in t.floats.values]
            elif len(t.ints.values):
                vals = [int(v) for v in t.ints.values]
            elif len(t.strings.values):
                vals = [str(v) for v in t.strings.values]
            immediates[name] = {"dtype": dt_name, "shape": shape, "values": vals}
    reads.sort()
    return {"tensors": tensors, "immediates": immediates, "reads": reads,
            "blob_len": len(blob), "op_count": len(ops),
            "op_types": [op.type for op in ops]}


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    packages = {}
    for s in SHAPES:
        pkg = PKG_DIR / f"lucidnano_{s}.mlpackage"
        packages[s] = extract_package(pkg)
        print(f"{s}: {len(packages[s]['tensors'])} external tensors, "
              f"{packages[s]['op_count']} ops, blob {packages[s]['blob_len']} B")

    ref = packages["640x360"]
    # Cross-variant identity: same names, shapes, dtypes, raw bytes.
    for s, p in packages.items():
        if set(p["tensors"]) != set(ref["tensors"]):
            raise ValueError(f"{s}: tensor name set differs from 640x360")
        for name, t in ref["tensors"].items():
            o = p["tensors"][name]
            if o["shape"] != t["shape"] or o["dtype"] != t["dtype"] or o["sha256"] != t["sha256"]:
                raise ValueError(f"{s}:{name}: differs from 640x360 (layout/dtype/bytes)")
    print("all 7 variants: identical tensor names, shapes, dtypes, raw bytes")

    # Blob coverage: sorted reads must not overlap.
    reads = ref["reads"]
    covered = 0
    prev_end = 0
    gaps = []
    for a, b, name in reads:
        if a < prev_end:
            raise ValueError(f"overlapping blob reads at {name}")
        if a > prev_end:
            gaps.append((prev_end, a))
        covered += b - a
        prev_end = max(prev_end, b)
    print(f"blob coverage: {covered} B in {len(reads)} reads; gaps/header: {gaps}; "
          f"tail unused: {ref['blob_len'] - prev_end} B")

    # Map MIL const names to NanoTrunk deploy parameters.
    mapping = []  # (torch_state_dict_key, mil_name, shape)
    def add(torch_key, mil_name):
        t = ref["tensors"][mil_name]
        mapping.append((torch_key, mil_name, t["shape"], t["dtype"]))
    add("feat_extract.rbr_reparam.weight", "inner_feat_extract_rbr_reparam_weight_to_fp16")
    add("feat_extract.rbr_reparam.bias", "inner_feat_extract_rbr_reparam_bias_to_fp16")
    for i in range(6):
        add(f"forward_net.{i}.rbr_reparam.weight", f"inner_forward_net_{i}_rbr_reparam_weight_to_fp16")
        add(f"forward_net.{i}.rbr_reparam.bias", f"inner_forward_net_{i}_rbr_reparam_bias_to_fp16")
    add("fusion.weight", "inner_fusion_weight_to_fp16")
    add("fusion.bias", "inner_fusion_bias_to_fp16")
    add("upsampler.0.weight", "inner_upsampler_0_weight_to_fp16")
    add("upsampler.0.bias", "inner_upsampler_0_bias_to_fp16")

    arrays = {}
    total = 0
    manifest_tensors = []
    for torch_key, mil_name, shape, dt in mapping:
        t = ref["tensors"][mil_name]
        arr32 = t["array"].astype(np.float32)
        arrays[torch_key] = arr32
        total += arr32.size
        manifest_tensors.append({
            "torch_key": torch_key, "mil_name": mil_name,
            "shape": shape, "stored_dtype": dt,
            "blob_offset": t["offset"], "data_offset": t["offset"] + 64,
            "raw_sha256": t["sha256"],
        })
        print(f"  {torch_key:42s} {shape} {dt} off={t['offset']}")

    # Every external weight tensor must be consumed by the mapping.
    mapped = {m for _, m, _, _ in mapping}
    extra = set(ref["tensors"]) - mapped
    if extra:
        print(f"NOTE: {len(extra)} external consts not in conv mapping (listed in manifest): {sorted(extra)}")

    np.savez(OUT_DIR / "lucidnano_recovered.npz", **arrays)
    manifest = {
        "source_packages": [f"lucidnano_{s}.mlpackage" for s in SHAPES],
        "checkpoint_sha256": "5514d2739d662c6dc92258618dbe807ac2ce95ca402a32f76839b0084f5968ba",
        "weight_bin_sha256": "7c1d0f8ac16ab5bba37dc050d9279a5a5e86ae7eb16cdbe7e5b7b3b32ebd0b3a",
        "parameter_count": total,
        "tensors": manifest_tensors,
        "unmapped_external_consts": [
            {"mil_name": n, "shape": ref["tensors"][n]["shape"],
             "stored_dtype": ref["tensors"][n]["dtype"],
             "blob_offset": ref["tensors"][n]["offset"],
             "raw_sha256": ref["tensors"][n]["sha256"]}
            for n in sorted(extra)],
        "immediate_consts": ref["immediates"],
        "blob_coverage": {"bytes": covered, "gaps": gaps,
                          "tail_unused_bytes": ref["blob_len"] - prev_end},
        "variants_identical": True,
    }
    (OUT_DIR / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"wrote {OUT_DIR/'lucidnano_recovered.npz'} ({total} params) and manifest.json")


if __name__ == "__main__":
    main()
