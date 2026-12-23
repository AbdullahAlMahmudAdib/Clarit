#!/usr/bin/env python3
"""Validate GPU colour-conversion kernels vs CPU reference formulas
(colour.cpp semantics, reimplemented in numpy here).

Kernels: nv12_to_rgb, resize_rgb, rgb_to_nv12.
Reports MAE (0-255 scale), max error, PSNR per kernel + wall timing at
production sizes. Results -> results/phase3_convert.json.
"""
import ctypes
import json
import math
import sys
import time
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from test_kernels import CLCtx, bp  # noqa: E402

KR, KB = 0.2126, 0.0722
KG = 1.0 - KR - KB


def ref_nv12_to_rgb(y, uv):
    h, w = y.shape
    yl = (y.astype(np.float64) - 16.0) / 219.0
    cb = np.repeat(np.repeat((uv[..., 0].astype(np.float64) - 128.0) / 224.0, 2, axis=0), 2, axis=1)[:h, :w]
    cr = np.repeat(np.repeat((uv[..., 1].astype(np.float64) - 128.0) / 224.0, 2, axis=0), 2, axis=1)[:h, :w]
    b = yl + cb * 2 * (1 - KB)
    r = yl + cr * 2 * (1 - KR)
    g = (yl - KR * r - KB * b) / KG
    return np.clip(np.stack([r, g, b], axis=-1), 0, 1).transpose(2, 0, 1)  # CHW


def ref_resize(src, dw, dh):
    # src CHW float; separable bilinear align_corners=False (per channel loops in numpy via sampling)
    _, sh, sw = src.shape
    xs = np.clip((np.arange(dw) + 0.5) * (sw / dw) - 0.5, 0, sw - 1)
    ys = np.clip((np.arange(dh) + 0.5) * (sh / dh) - 0.5, 0, sh - 1)
    x0 = np.floor(xs).astype(int); x1 = np.minimum(x0 + 1, sw - 1); fx = xs - x0
    y0 = np.floor(ys).astype(int); y1 = np.minimum(y0 + 1, sh - 1); fy = ys - y0
    out = np.empty((src.shape[0], dh, dw))
    for c in range(src.shape[0]):
        top = src[c][np.ix_(y0, x0)] * (1 - fx) + src[c][np.ix_(y0, x1)] * fx
        bot = src[c][np.ix_(y1, x0)] * (1 - fx) + src[c][np.ix_(y1, x1)] * fx
        out[c] = top * (1 - fy[:, None]) + bot * fy[:, None]
    return out


def ref_rgb_to_nv12(rgb255_chw, w, h):
    f = rgb255_chw / 255.0
    yl = KR * f[0] + KG * f[1] + KB * f[2]
    y = np.clip(np.rint(16.0 + 219.0 * yl), 0, 255).astype(np.uint8)
    cw, chh = (w + 1) // 2, (h + 1) // 2
    # box average with edge clamp (pad replicate to even extent)
    pad_r = np.pad(f[0], ((0, chh * 2 - h), (0, cw * 2 - w)), mode="edge")
    pad_g = np.pad(f[1], ((0, chh * 2 - h), (0, cw * 2 - w)), mode="edge")
    pad_b = np.pad(f[2], ((0, chh * 2 - h), (0, cw * 2 - w)), mode="edge")
    sr = pad_r.reshape(chh, 2, cw, 2).mean(axis=(1, 3))
    sg = pad_g.reshape(chh, 2, cw, 2).mean(axis=(1, 3))
    sb = pad_b.reshape(chh, 2, cw, 2).mean(axis=(1, 3))
    yl2 = KR * sr + KG * sg + KB * sb
    cb = (sb - yl2) / (2 * (1 - KB))
    cr = (sr - yl2) / (2 * (1 - KR))
    uv = np.empty((chh, cw, 2), dtype=np.uint8)
    uv[..., 0] = np.clip(np.rint(128.0 + 224.0 * cb), 0, 255)
    uv[..., 1] = np.clip(np.rint(128.0 + 224.0 * cr), 0, 255)
    return y, uv


def metrics_u8(got, ref):
    d = got.astype(np.float64) - ref.astype(np.float64)
    mse = float((d ** 2).mean())
    return {"mae_255": float(np.abs(d).mean()), "max_255": float(np.abs(d).max()),
            "psnr_db": float(10 * math.log10(255 ** 2 / mse)) if mse > 0 else float("inf")}


def time_wall(fn, reps=20):
    for _ in range(3):
        fn()
    ts = []
    for _ in range(reps):
        t0 = time.perf_counter()
        fn()
        ts.append((time.perf_counter() - t0) * 1000)
    ts.sort()
    return ts[len(ts) // 2]


def main():
    ctx = CLCtx()
    ctx.build(["nv12_to_rgb.cl", "pre_unshuffle.cl", "resize_rgb.cl", "rgb_to_nv12.cl"])
    print(f"device={ctx.device_name} kernels={sorted(ctx.kernels)}")
    results = {}
    rng = np.random.default_rng(3)

    for (w, h) in ((128, 96), (127, 63)):
        y = rng.integers(16, 236, (h, w), dtype=np.uint8)
        uv = rng.integers(16, 240, ((h + 1) // 2, (w + 1) // 2, 2), dtype=np.uint8)
        yb = ctx.buffer(y.tobytes())
        uvb = ctx.buffer(uv.tobytes())
        outb = ctx.buffer(b"\x00" * (3 * w * h * 4))
        uv_row = 2 * ((w + 1) // 2)
        ctx.run("nv12_to_rgb", [bp(yb), bp(uvb), bp(outb), w, h, w, uv_row], [w, h])
        got = np.frombuffer(ctx.read(outb, 3 * w * h * 4), dtype=np.float32).reshape(3, h, w)
        ref = ref_nv12_to_rgb(y, uv)
        d = np.abs(got.astype(np.float64) - ref) * 255
        results[f"nv12_to_rgb_{w}x{h}"] = {
            "mae_255": float(d.mean()), "max_255": float(d.max()),
            "psnr_db": float(10 * math.log10(255 ** 2 / float((d ** 2).mean())))}
        print(f"nv12_to_rgb {w}x{h}: MAE={d.mean():.5f} max={d.max():.4f}")

    # pre_unshuffle: exact layout-only companion of nv12_to_rgb for the
    # two-input pre-unshuffle model variant (even production dimensions).
    for (w, h) in ((128, 96),):
        y = rng.integers(16, 236, (h, w), dtype=np.uint8)
        uv = rng.integers(16, 240, ((h + 1) // 2, (w + 1) // 2, 2), dtype=np.uint8)
        yb = ctx.buffer(y.tobytes()); uvb = ctx.buffer(uv.tobytes())
        rgb_ob = ctx.buffer(b"\x00" * (3 * w * h * 4))
        pre_ob = ctx.buffer(b"\x00" * (12 * (w // 2) * (h // 2) * 4))
        uv_row = 2 * ((w + 1) // 2)
        ctx.run("pre_unshuffle", [bp(yb), bp(uvb), bp(rgb_ob), bp(pre_ob), w, h, w, uv_row], [w, h])
        got_rgb = np.frombuffer(ctx.read(rgb_ob, 3 * w * h * 4), dtype=np.float32).reshape(3, h, w)
        got_pre = np.frombuffer(ctx.read(pre_ob, 12 * (w // 2) * (h // 2) * 4), dtype=np.float32).reshape(12, h // 2, w // 2)
        ref_rgb = ref_nv12_to_rgb(y, uv)
        ref_pre = np.empty((12, h // 2, w // 2), dtype=np.float32)
        for c in range(3):
            for dy in range(2):
                for dx in range(2):
                    ref_pre[c * 4 + dy * 2 + dx] = ref_rgb[c, dy::2, dx::2]
        dr = np.abs(got_rgb.astype(np.float64) - ref_rgb) * 255
        dp = np.abs(got_pre.astype(np.float64) - ref_pre) * 255
        results[f"pre_unshuffle_{w}x{h}"] = {
            "rgb_mae_255": float(dr.mean()), "rgb_max_255": float(dr.max()),
            "pre_mae_255": float(dp.mean()), "pre_max_255": float(dp.max())}
        print(f"pre_unshuffle {w}x{h}: RGB MAE={dr.mean():.5f} max={dr.max():.4f} | PRE MAE={dp.mean():.5f} max={dp.max():.4f}")

    # resize
    src = rng.random((3, 240, 426), dtype=np.float32)
    sb = ctx.buffer(src.tobytes())
    db = ctx.buffer(b"\x00" * (3 * 360 * 640 * 4))
    ctx.run("resize_rgb", [bp(sb), bp(db), 426, 240, 640, 360, 3], [640, 360, 3])
    got = np.frombuffer(ctx.read(db, 3 * 360 * 640 * 4), dtype=np.float32).reshape(3, 360, 640)
    ref = ref_resize(src.astype(np.float64), 640, 360)
    d = np.abs(got.astype(np.float64) - ref) * 255
    results["resize_rgb_426x240_to_640x360"] = {"mae_255": float(d.mean()), "max_255": float(d.max())}
    print(f"resize_rgb: MAE={d.mean():.5f} max={d.max():.4f}")

    # rgb -> nv12 (even + odd)
    for (w, h) in ((128, 96), (127, 63)):
        rgb = (rng.random((3, h, w)) * 255).astype(np.float32)
        rb = ctx.buffer(rgb.tobytes())
        yb = ctx.buffer(b"\x00" * (w * h))
        uvb = ctx.buffer(b"\x00" * (2 * ((w + 1) // 2) * ((h + 1) // 2)))
        ctx.run("rgb_to_nv12", [bp(rb), bp(yb), bp(uvb), w, h], [w, h])
        got_y = np.frombuffer(ctx.read(yb, w * h), dtype=np.uint8).reshape(h, w)
        got_uv = np.frombuffer(ctx.read(uvb, 2 * ((w + 1) // 2) * ((h + 1) // 2)), dtype=np.uint8).reshape((h + 1) // 2, (w + 1) // 2, 2)
        ref_y, ref_uv = ref_rgb_to_nv12(rgb.astype(np.float64), w, h)
        my = metrics_u8(got_y, ref_y)
        mu = metrics_u8(got_uv, ref_uv)
        results[f"rgb_to_nv12_{w}x{h}"] = {"y": my, "uv": mu}
        print(f"rgb_to_nv12 {w}x{h}: Y MAE={my['mae_255']:.4f} max={my['max_255']:.0f} | UV MAE={mu['mae_255']:.4f} max={mu['max_255']:.0f}")

    # benches
    W, H = 640, 360
    yb = ctx.buffer(rng.integers(0, 256, W * H, dtype=np.uint8).tobytes())
    uvb = ctx.buffer(rng.integers(0, 256, W * (H // 2), dtype=np.uint8).tobytes())
    rgb_big = ctx.buffer(b"\x00" * (3 * W * H * 4))
    results["bench_nv12_to_rgb_640x360_ms"] = time_wall(lambda: ctx.run(
        "nv12_to_rgb", [bp(yb), bp(uvb), bp(rgb_big), W, H, W, W], [W, H]))
    pre_big = ctx.buffer(b"\x00" * (12 * (W // 2) * (H // 2) * 4))
    results["bench_pre_unshuffle_640x360_ms"] = time_wall(lambda: ctx.run(
        "pre_unshuffle", [bp(yb), bp(uvb), bp(rgb_big), bp(pre_big), W, H, W, W], [W, H]))
    rgb_src = ctx.buffer(rng.random(3 * 240 * 426, dtype=np.float32).tobytes())
    results["bench_resize_426x240_to_640x360_ms"] = time_wall(lambda: ctx.run(
        "resize_rgb", [bp(rgb_src), bp(rgb_big), 426, 240, 640, 360, 3], [640, 360, 3]))
    OW, OH = 1280, 720
    rgb_out = ctx.buffer(rng.random(3 * OW * OH, dtype=np.float32).tobytes())
    yb2 = ctx.buffer(b"\x00" * (OW * OH))
    uvb2 = ctx.buffer(b"\x00" * (OW * (OH // 2)))
    results["bench_rgb_to_nv12_1280x720_ms"] = time_wall(lambda: ctx.run(
        "rgb_to_nv12", [bp(rgb_out), bp(yb2), bp(uvb2), OW, OH], [OW, OH]))
    for k, v in results.items():
        if k.startswith("bench"):
            print(k, round(v, 3))
    (ROOT / "results/phase3_convert.json").write_text(json.dumps(results, indent=2) + "\n")
    print("wrote results/phase3_convert.json")


if __name__ == "__main__":
    main()
