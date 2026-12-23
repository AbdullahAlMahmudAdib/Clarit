#!/usr/bin/env python3
"""Phase 4 kernel parity harness: the eight previously deferred kernels.

Each reference below is a direct numpy/torch translation of the Metal
source in upstream/Lucid/Metal/DetailEnhancer.swift (no Python emulation
exists upstream for these stages, so they are transcribed here from the
shader text). Compared against the OpenCL kernels on the Intel GPU:

  measure_frame     (atomic uint stats, 4x4 sample grid, grid split)
  deblock_luma      (5x5 bilateral, adaptive damage, presharpen, temporal)
  loop_filter_luma  (H.264 Tables 8-16/17 blind filter, vertical + horizontal)
  cdef_direction    (8-direction variance search, dav1d divisor table)
  cdef_filter       (12-tap constrained directional filter)
  grade_chroma      (interleaved UV saturation push)
  oklab_chroma      (Ottosson Oklab chroma + luma gain map)
  apply_luma_gain   (bilinear gain upsample in video range)

Reports MAE/max on the 0-255 scale (plus exact fraction / component errors
for float outputs), plus wall-clock timings at production sizes.
Results -> results/phase4_kernels.json.
"""
import ctypes
import json
import math
import sys
import time
from pathlib import Path

import numpy as np
import torch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from test_kernels import CLCtx, bp  # noqa: E402

SHADER_DIR = ROOT / "engine/shaders"


def q8f(x):
    return np.clip(np.rint(np.asarray(x, dtype=np.float64) * 255.0), 0, 255).astype(np.uint8)


def smoothstep(lo, hi, x):
    t = np.clip((x - lo) / (hi - lo), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def frac_metric(got_u8, ref_u8):
    d = np.abs(got_u8.astype(np.int32) - ref_u8.astype(np.int32))
    return {"mae_255": float(d.mean()), "max_255": int(d.max()),
            "exact_frac": float((d == 0).mean()), "within1_frac": float((d <= 1).mean())}


# ---------------------------------------------------------------- references

def ref_measure_frame(src_u8):
    """Metal measure_frame (DetailEnhancer.swift:963). Returns [s0,s1,s2,s3]."""
    h, w = src_u8.shape
    f = src_u8.astype(np.float64) / 255.0
    stats = np.zeros(4, dtype=np.int64)
    ys = np.arange(0, h, 4)
    xs = np.arange(0, w, 4)
    for y in ys:
        for x in xs:
            if x < 2 or y < 2 or x >= w - 2 or y >= h - 2:
                continue
            step = abs(2.0 * f[y, x] - f[y, x - 1] - f[y, x + 1])
            on_grid = (x % 8) == 0 or (y % 8) == 0
            idx = 0 if on_grid else 1
            stats[idx] += int(np.float32(step) * np.float32(8192.0))  # uint(step*8192)
            stats[idx + 2] += 1
    return stats


def ref_deblock_luma(src_u8, history, presharpen, adaptive, radius, rng, spatial,
                     temporal, motion_low, motion_high, stats):
    """Metal deblock_luma (DetailEnhancer.swift:276). history float (or None)."""
    h, w = src_u8.shape
    f = src_u8.astype(np.float64) / 255.0

    damage = 1.0
    if adaptive > 0.0 and stats[2] > 0 and stats[3] > 0:
        on = stats[0] / stats[2]
        off = stats[1] / stats[3]
        excess = (on - off) / max(off, 1.0)
        damage = (1.0 - adaptive) + adaptive * float(np.clip(excess * 6.0, 0.0, 2.0))

    yy, xx = np.mgrid[0:h, 0:w]
    step = max(radius, 1)
    rng_eff = rng * damage
    spatial_result = f.copy()
    if rng_eff > 0.0:
        range_k = -0.5 / max(rng_eff * rng_eff, 1e-6)
        spatial_k = -0.5 / max(spatial * spatial, 1e-6)
        total = np.zeros((h, w))
        wsum = np.zeros((h, w))
        for dy in range(-2, 3):
            for dx in range(-2, 3):
                cx = np.clip(xx + dx * step, 0, w - 1)
                cy = np.clip(yy + dy * step, 0, h - 1)
                v = f[cy, cx]
                d = v - f
                wgt = np.exp(d * d * range_k + (dx * dx + dy * dy) * spatial_k)
                total += v * wgt
                wsum += wgt
        spatial_result = total / wsum

    if presharpen > 0.0:
        def at(dx, dy):
            return f[np.clip(yy + dy, 0, h - 1), np.clip(xx + dx, 0, w - 1)]
        n0, n1, n2 = at(-1, -1), at(0, -1), at(1, -1)
        n3, n5 = at(-1, 0), at(1, 0)
        n6, n7, n8 = at(-1, 1), at(0, 1), at(1, 1)
        blur = (n0 + 2 * n1 + n2 + 2 * n3 + 4 * spatial_result + 2 * n5 + n6 + 2 * n7 + n8) / 16.0
        lo = np.minimum.reduce([n0, n1, n2, n3, n5, n6, n7, n8])
        hi = np.maximum.reduce([n0, n1, n2, n3, n5, n6, n7, n8])
        spatial_result = np.clip(spatial_result + presharpen * (spatial_result - blur), lo, hi)

    result = spatial_result
    if temporal > 0.0 and history is not None:
        motion = smoothstep(motion_low, motion_high, np.abs(spatial_result - history))
        result = spatial_result + (history - spatial_result) * (temporal * (1.0 - motion))
    return q8f(result), result


def ref_loop_filter_luma(src_u8, alpha, beta, tc0, vertical):
    """Metal loop_filter_luma (DetailEnhancer.swift:438).

    Metal reads an r8Unorm texture (value/255 in float32) and scales by 255:
    the round-trip is not exact in float32 (e.g. 61 -> 61.000004), which
    matters at strict threshold comparisons. Emulate the same float32
    round-trip so the reference sees the same values as the shader."""
    h, w = src_u8.shape
    f = (src_u8.astype(np.float32) * np.float32(1.0 / 255.0)).astype(np.float32) * np.float32(255.0)
    f = f.astype(np.float64)
    out = f.copy()
    ys = np.arange(h)
    xs = np.arange(w)
    # iterate over every pixel; for each derive role relative to boundary q0 at b
    for y in range(h):
        for x in range(w):
            along = x if vertical else y
            limit = w if vertical else h
            m = along & 3
            b = (along - m) if m < 2 else (along + 4 - m)
            if b < 3 or b + 2 >= limit:
                continue
            def at(c):
                if vertical:
                    return f[y, min(max(c, 0), w - 1)]
                return f[min(max(c, 0), h - 1), x]
            p2, p1, p0, q0, q1, q2 = (at(b - 3 + k) for k in range(6))
            if abs(p0 - q0) < alpha and abs(p1 - p0) < beta and abs(q1 - q0) < beta:
                midpoint = math.floor((p0 + q0 + 1.0) * 0.5)
                tc = tc0
                p1n, q1n = p1, q1
                if abs(p2 - p0) < beta:
                    p1n = p1 + min(max(math.floor((p2 + midpoint - 2.0 * p1) * 0.5), -tc0), tc0)
                    tc += 1.0
                if abs(q2 - q0) < beta:
                    q1n = q1 + min(max(math.floor((q2 + midpoint - 2.0 * q1) * 0.5), -tc0), tc0)
                    tc += 1.0
                delta = min(max(math.floor(((q0 - p0) * 4.0 + (p1 - q1) + 4.0) / 8.0), -tc), tc)
                if along == b:
                    val = q0 - delta
                elif along == b - 1:
                    val = p0 + delta
                elif along == b + 1:
                    val = q1n
                elif along == b - 2:
                    val = p1n
                else:
                    val = None
                if val is not None:
                    if vertical:
                        out[y, x] = val
                    else:
                        out[y, x] = val
    return q8f(np.clip(out / 255.0, 0.0, 1.0))


def ref_cdef_direction(src_u8):
    """Metal cdef_direction (DetailEnhancer.swift:491). Returns (bh, bw, 2)."""
    h, w = src_u8.shape
    bw, bh = (w + 7) // 8, (h + 7) // 8
    f = src_u8.astype(np.float64)
    div = np.array([840.0, 420.0, 280.0, 210.0, 168.0, 140.0, 120.0])
    out = np.zeros((bh, bw, 2), dtype=np.float64)
    for gy in range(bh):
        for gx in range(bw):
            bx, by = gx * 8, gy * 8
            if bx >= w or by >= h:
                continue
            partial = np.zeros((8, 15))
            for y in range(8):
                for x in range(8):
                    px = f[min(by + y, h - 1), min(bx + x, w - 1)] - 128.0
                    partial[0, y + x] += px
                    partial[1, y + (x >> 1)] += px
                    partial[2, y] += px
                    partial[3, 3 + y - (x >> 1)] += px
                    partial[4, 7 + y - x] += px
                    partial[5, 3 - (y >> 1) + x] += px
                    partial[6, x] += px
                    partial[7, (y >> 1) + x] += px
            cost = np.zeros(8)
            for d in range(8):
                total = 0.0
                if d == 2 or d == 6:
                    total = float((partial[d, :8] ** 2).sum()) * 105.0
                else:
                    for k in range(15):
                        length = 8 - abs(k - 7)
                        if length <= 0:
                            continue
                        total += partial[d, k] ** 2 * (105.0 if length >= 8 else div[length - 1])
                cost[d] = total
            best = int(np.argmax(cost))
            variance = max(cost[best] - cost[best ^ 4], 0.0) / 1024.0
            out[gy, gx] = (best, variance)
    return out


def ref_cdef_filter(src_u8, directions, primary, secondary, damping):
    """Metal cdef_filter (DetailEnhancer.swift:555)."""
    h, w = src_u8.shape
    f = src_u8.astype(np.float64)
    bw = (w + 7) // 8
    taps = np.array([[-1, 1, -2, 2], [0, 1, -1, 2], [0, 1, 0, 2], [0, 1, 1, 2],
                     [1, 1, 2, 2], [1, 0, 2, 1], [1, 0, 2, 0], [1, 0, 2, -1]], dtype=int)
    pri_w = [4.0, 2.0]
    sec_w = [2.0, 1.0]
    out = np.zeros_like(f)
    for y in range(h):
        for x in range(w):
            centre = f[y, x]
            info = directions[y // 8, x // 8]
            direction = int(info[0])
            variance = info[1]
            if variance > 0.0:
                pri = primary * (4.0 + min(math.log2(max(variance / 64.0, 1.0)), 12.0)) / 16.0
            else:
                pri = 0.0
            if pri <= 0.0 and secondary <= 0.0:
                out[y, x] = centre
                continue
            pri_shift = max(0.0, damping - math.floor(math.log2(max(pri, 1.0))))
            sec_shift = max(0.0, damping - 1.0 - math.floor(math.log2(max(secondary, 1.0))))
            s = 0.0
            lo = hi = centre
            def tap(dir_, k, sign):
                oy = taps[dir_, k * 2 + 0] * sign
                ox = taps[dir_, k * 2 + 1] * sign
                return f[min(max(y + oy, 0), h - 1), min(max(x + ox, 0), w - 1)]
            for k in range(2):
                for sign in (-1, 1):
                    v = tap(direction, k, sign)
                    d = v - centre
                    c = (1.0 if d > 0 else (-1.0 if d < 0 else 0.0)) * max(0.0, min(abs(d), pri - math.floor(abs(d) / (2.0 ** pri_shift))))
                    s += pri_w[k] * c
                    lo = min(lo, v); hi = max(hi, v)
            for sdir, off in ((0, 2), (1, 6)):
                dir2 = (direction + off) & 7
                for k in range(2):
                    for sign in (-1, 1):
                        v = tap(dir2, k, sign)
                        d = v - centre
                        c = (1.0 if d > 0 else (-1.0 if d < 0 else 0.0)) * max(0.0, min(abs(d), secondary - math.floor(abs(d) / (2.0 ** sec_shift))))
                        s += sec_w[k] * c
                        lo = min(lo, v); hi = max(hi, v)
            result = centre + math.floor((s - (1.0 if s < 0 else 0.0) + 8.0) / 16.0)
            out[y, x] = min(max(result, lo), hi)
    return q8f(out / 255.0)


def ref_grade_chroma(uv_u8, saturation):
    c = uv_u8.astype(np.float64) / 255.0
    g = np.clip(0.5 + (c - 0.5) * saturation, 0.0, 1.0)
    return q8f(g)


def _srgb_to_lin(c):
    return np.where(c > 0.04045, np.maximum((c + 0.055) / 1.055, 0.0) ** 2.4, c / 12.92)


def _lin_to_srgb(c):
    return np.where(c > 0.0031308, 1.055 * np.maximum(c, 0.0) ** (1.0 / 2.4) - 0.055, c * 12.92)


def ref_oklab_chroma(chroma_u8, luma_u8, saturation, skin_protect):
    """Metal oklab_chroma (DetailEnhancer.swift:877)."""
    ch, cw = chroma_u8.shape[:2]
    lh, lw = luma_u8.shape
    cb = chroma_u8[..., 0].astype(np.float64) / 255.0
    cr = chroma_u8[..., 1].astype(np.float64) / 255.0
    # 2x2 luma average per chroma sample
    ly_idx = np.minimum(np.arange(ch) * 2, lh - 1)
    lx_idx = np.minimum(np.arange(cw) * 2, lw - 1)
    yy = (luma_u8[np.ix_(np.minimum(ly_idx, lh - 1), np.minimum(lx_idx, lw - 1))].astype(np.float64)
          + luma_u8[np.ix_(np.minimum(ly_idx, lh - 1), np.minimum(lx_idx + 1, lw - 1))]
          + luma_u8[np.ix_(np.minimum(ly_idx + 1, lh - 1), np.minimum(lx_idx, lw - 1))]
          + luma_u8[np.ix_(np.minimum(ly_idx + 1, lh - 1), np.minimum(lx_idx + 1, lw - 1))])
    yy = yy * (1.0 / 255.0) * 0.25
    Y = np.clip((yy * 255.0 - 16.0) / 219.0, 0.0, 1.0)
    Cb = (cb * 255.0 - 128.0) / 224.0
    Cr = (cr * 255.0 - 128.0) / 224.0
    R = np.clip(Y + 1.5748 * Cr, 0, 1)
    G = np.clip(Y - 0.1873 * Cb - 0.4681 * Cr, 0, 1)
    B = np.clip(Y + 1.8556 * Cb, 0, 1)
    lin = _srgb_to_lin(np.stack([R, G, B], -1))
    l = 0.4122214708 * lin[..., 0] + 0.5363325363 * lin[..., 1] + 0.0514459929 * lin[..., 2]
    m = 0.2119034982 * lin[..., 0] + 0.6806995451 * lin[..., 1] + 0.1073969566 * lin[..., 2]
    s = 0.0883024619 * lin[..., 0] + 0.2817188376 * lin[..., 1] + 0.6299787005 * lin[..., 2]
    l_, m_, s_ = np.maximum(l, 0) ** (1 / 3), np.maximum(m, 0) ** (1 / 3), np.maximum(s, 0) ** (1 / 3)
    L = 0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_
    a = 1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_
    b = 0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_
    k = saturation
    if skin_protect > 0.0:
        mag = np.sqrt(a * a + b * b)
        hue = np.arctan2(b, a) * 57.29578
        d = np.abs(hue - 45.0)
        d = np.where(d > 180.0, 360.0 - d, d)
        protect = smoothstep(40.0, 15.0, d)
        protect *= smoothstep(0.14, 0.06, mag)
        protect *= smoothstep(0.25, 0.40, L) * smoothstep(0.98, 0.85, L)
        protect *= skin_protect
        k = k + (k * 0.35 + 0.65 - k) * protect if False else (1 - protect) * k + protect * (1.0 + (k - 1.0) * 0.35)
    a = a * k; b = b * k
    la = L + 0.3963377774 * a + 0.2158037573 * b
    ma = L - 0.1055613458 * a - 0.0638541728 * b
    sa = L - 0.0894841775 * a - 1.2914855480 * b
    l3, m3, s3 = la ** 3, ma ** 3, sa ** 3
    lr = 4.0767416621 * l3 - 3.3077115913 * m3 + 0.2309699292 * s3
    lg = -1.2684380046 * l3 + 2.6097574011 * m3 - 0.3413193965 * s3
    lb = -0.0041960863 * l3 - 0.7034186147 * m3 + 1.7076147010 * s3
    lin_out = np.clip(np.stack([lr, lg, lb], -1), 0.0, 1.0)
    og = np.clip(_lin_to_srgb(lin_out), 0.0, 1.0)
    Yn = 0.2126 * og[..., 0] + 0.7152 * og[..., 1] + 0.0722 * og[..., 2]
    Cbn = (og[..., 2] - Yn) / 1.8556
    Crn = (og[..., 0] - Yn) / 1.5748
    out = np.stack([np.clip(Cbn * 224.0 / 255.0 + 128.0 / 255.0, 0, 1),
                    np.clip(Crn * 224.0 / 255.0 + 128.0 / 255.0, 0, 1)], -1)
    gain = np.where(Y > 1e-3, np.clip(Yn / np.maximum(Y, 1e-9), 0.5, 2.0), 1.0)
    return q8f(out), gain.astype(np.float32)


def ref_apply_luma_gain(src_u8, gain, ):
    """Metal apply_luma_gain (DetailEnhancer.swift:934)."""
    h, w = src_u8.shape
    gh, gw = gain.shape
    yy, xx = np.mgrid[0:h, 0:w]
    fx = (xx + 0.5) * 0.5 - 0.5
    fy = (yy + 0.5) * 0.5 - 0.5
    x0 = np.clip(np.floor(fx).astype(int), 0, gw - 1)
    y0 = np.clip(np.floor(fy).astype(int), 0, gh - 1)
    x1 = np.minimum(x0 + 1, gw - 1)
    y1 = np.minimum(y0 + 1, gh - 1)
    tx = np.clip(fx - x0, 0, 1)
    ty = np.clip(fy - y0, 0, 1)
    g = ((1 - ty) * ((1 - tx) * gain[y0, x0] + tx * gain[y0, x1])
         + ty * ((1 - tx) * gain[y1, x0] + tx * gain[y1, x1]))
    lo = 16.0 / 255.0
    rng = 219.0 / 255.0
    y = (src_u8.astype(np.float64) / 255.0 - lo) / rng
    out = np.clip(y * g * rng + lo, lo, lo + rng)
    return q8f(out)


# ---------------------------------------------------------------- helpers

def make_plane(rng, h, w):
    """Deterministic texture with plateaus (deband/bilateral) and edges."""
    yy, xx = np.mgrid[0:h, 0:w]
    f = 0.25 + 0.35 * (xx / w) + 0.25 * (yy / h)
    f[10:min(40, h), 20:min(70, w)] = 0.52
    f = f + rng.normal(0, 0.02, (h, w))
    return np.clip(np.rint(f * 255), 0, 255).astype(np.uint8)


def main():
    ctx = CLCtx()
    print(f"device: {ctx.device_name} driver: {ctx.driver}")
    files = ["measure_frame.cl", "deblock_luma.cl", "loop_filter_luma.cl", "cdef_direction.cl",
             "cdef_filter.cl", "grade_chroma.cl", "oklab_chroma.cl", "apply_luma_gain.cl",
             "deband_plane.cl", "motion_blocks.cl", "taa_luma.cl"]  # last three for chain_check
    ctx.build(files)
    print("program built OK; kernels:", sorted(ctx.kernels))
    results = {"device": ctx.device_name, "driver": ctx.driver, "correctness": {}, "bench_ms": {}}
    rng = np.random.default_rng(7)

    for (H, W) in ((96, 128), (60, 80)):
        tag = f"{W}x{H}"
        src = make_plane(rng, H, W)

        # ---- measure_frame ----
        st = ctx.buffer(b"\x00" * 16)
        sb = ctx.buffer(src.tobytes())
        gw, gh = (W + 3) // 4, (H + 3) // 4
        ctx.run("measure_frame", [bp(sb), bp(st), W, H, W], [gw, gh])
        got = np.frombuffer(ctx.read(st, 16), dtype=np.uint32).astype(np.int64)
        ref = ref_measure_frame(src)
        results["correctness"][f"measure_frame_{tag}"] = {
            "kernel": "measure_frame", "got": got.tolist(), "ref": ref.tolist(),
            "exact": bool(np.array_equal(got, ref))}

        # ---- deblock_luma (adaptive, temporal, presharpen) ----
        hist = np.clip(src.astype(np.float32) / 255.0 + rng.normal(0, 0.01, (H, W)), 0, 1).astype(np.float32)
        hb = ctx.buffer(hist.tobytes())
        db = ctx.buffer(b"\x00" * (W * H))
        hob = ctx.buffer(b"\x00" * (W * H * 4))
        stv = ctx.buffer(ref.astype(np.uint32).tobytes())
        ctx.run("deblock_luma", [bp(sb), bp(hb), bp(db), bp(hob), W, H, W,
                                 ctypes.c_float(0.35), ctypes.c_float(1.0), 1,
                                 ctypes.c_float(0.035), ctypes.c_float(1.6), ctypes.c_float(0.5),
                                 ctypes.c_float(0.02), ctypes.c_float(0.08), bp(stv)], [W, H])
        got = np.frombuffer(ctx.read(db, W * H), dtype=np.uint8).reshape(H, W)
        got_hist = np.frombuffer(ctx.read(hob, W * H * 4), dtype=np.float32).reshape(H, W)
        ref_out, ref_hist = ref_deblock_luma(src, hist, 0.35, 1.0, 1, 0.035, 1.6, 0.5, 0.02, 0.08, ref)
        m = frac_metric(got, ref_out)
        m["hist_max"] = float(np.abs(got_hist - ref_hist).max())
        m["kernel"] = "deblock_luma"
        results["correctness"][f"deblock_luma_{tag}"] = m

        # ---- loop_filter_luma (two passes, anchor q=32) ----
        lf_src = ctx.buffer(src.tobytes()); lf_mid = ctx.buffer(b"\x00" * (W * H)); lf_out = ctx.buffer(b"\x00" * (W * H))
        ctx.run("loop_filter_luma", [bp(lf_src), bp(lf_mid), W, H, W, ctypes.c_float(32.0),
                                     ctypes.c_float(9.0), ctypes.c_float(2.0), 1], [W, H])
        ctx.run("loop_filter_luma", [bp(lf_mid), bp(lf_out), W, H, W, ctypes.c_float(32.0),
                                     ctypes.c_float(9.0), ctypes.c_float(2.0), 0], [W, H])
        got = np.frombuffer(ctx.read(lf_out, W * H), dtype=np.uint8).reshape(H, W)
        r1 = ref_loop_filter_luma(src, 32.0, 9.0, 2.0, 1)
        r2 = ref_loop_filter_luma(r1, 32.0, 9.0, 2.0, 0)
        m = frac_metric(got, r2); m["kernel"] = "loop_filter_luma"; results["correctness"][f"loop_filter_luma_{tag}"] = m

        # ---- cdef_direction + cdef_filter ----
        bw, bh = (W + 7) // 8, (H + 7) // 8
        dirb = ctx.buffer(b"\x00" * (bw * bh * 8))
        ctx.run("cdef_direction", [bp(sb), bp(dirb), W, H, W], [bw, bh])
        got_dir = np.frombuffer(ctx.read(dirb, bw * bh *8 ), dtype=np.float32).reshape(bh, bw, 2)
        ref_dir = ref_cdef_direction(src)
        de = np.abs(got_dir - ref_dir)
        results["correctness"][f"cdef_direction_{tag}"] = {
            "kernel": "cdef_direction", "dir_exact_frac": float((de[..., 0] == 0).mean()),
            "var_max": float(de[..., 1].max()), "var_mae": float(de[..., 1].mean())}
        cdb = ctx.buffer(b"\x00" * (W * H))
        ctx.run("cdef_filter", [bp(sb), bp(dirb), bp(cdb), W, H, W, ctypes.c_float(4.0),
                                ctypes.c_float(2.0), ctypes.c_float(4.0)], [W, H])
        got = np.frombuffer(ctx.read(cdb, W * H), dtype=np.uint8).reshape(H, W)
        m = frac_metric(got, ref_cdef_filter(src, ref_dir, 4.0, 2.0, 4.0)); m["kernel"] = "cdef_filter"
        results["correctness"][f"cdef_filter_{tag}"] = m

        # ---- grade_chroma ----
        cw, chh = (W + 1) // 2, (H + 1) // 2
        uv = rng.integers(60, 200, (chh, cw, 2), dtype=np.uint8)
        uvb = ctx.buffer(uv.tobytes()); uvo = ctx.buffer(b"\x00" * uv.size)
        ctx.run("grade_chroma", [bp(uvb), bp(uvo), cw, chh, 2 * cw, ctypes.c_float(1.4)], [cw, chh])
        got = np.frombuffer(ctx.read(uvo, uv.size), dtype=np.uint8).reshape(chh, cw, 2)
        m = frac_metric(got, ref_grade_chroma(uv, 1.4)); m["kernel"] = "grade_chroma"
        results["correctness"][f"grade_chroma_{tag}"] = m

        # ---- oklab_chroma + apply_luma_gain ----
        luma = make_plane(rng, H, W)
        lb = ctx.buffer(luma.tobytes())
        ocb = ctx.buffer(b"\x00" * uv.size)
        gmb = ctx.buffer(b"\x00" * (cw * chh * 4))
        ctx.run("oklab_chroma", [bp(uvb), bp(lb), bp(ocb), bp(gmb), cw, chh, 2 * cw, W, H,
                                 ctypes.c_float(1.4), ctypes.c_float(1.0)], [cw, chh])
        got_uv = np.frombuffer(ctx.read(ocb, uv.size), dtype=np.uint8).reshape(chh, cw, 2)
        got_gain = np.frombuffer(ctx.read(gmb, cw * chh * 4), dtype=np.float32).reshape(chh, cw)
        ref_uv, ref_gain = ref_oklab_chroma(uv, luma, 1.4, 1.0)
        m = frac_metric(got_uv, ref_uv)
        m["kernel"] = "oklab_chroma"; m["gain_max"] = float(np.abs(got_gain - ref_gain).max())
        m["gain_mae"] = float(np.abs(got_gain - ref_gain).mean())
        results["correctness"][f"oklab_chroma_{tag}"] = m

        agb = ctx.buffer(b"\x00" * (W * H))
        ctx.run("apply_luma_gain", [bp(lb), bp(gmb), bp(agb), W, H, W, cw, chh], [W, H])
        got = np.frombuffer(ctx.read(agb, W * H), dtype=np.uint8).reshape(H, W)
        m = frac_metric(got, ref_apply_luma_gain(luma, ref_gain)); m["kernel"] = "apply_luma_gain"
        results["correctness"][f"apply_luma_gain_{tag}"] = m

    for k, v in results["correctness"].items():
        print(k, json.dumps(v))

    # ---------------- performance (wall, sync per rep) ----------------
    def bench(setup, reps=20):
        for _ in range(3):
            setup()
        ts = []
        for _ in range(reps):
            t0 = time.perf_counter(); setup(); ts.append((time.perf_counter() - t0) * 1000.0)
        ts.sort()
        return {"p50_ms": ts[len(ts) // 2], "p95_ms": ts[min(reps - 1, math.ceil(0.95 * reps) - 1)]}

    W, H = 640, 360
    big = rng.integers(0, 256, (H, W), dtype=np.uint8)
    bb = ctx.buffer(big.tobytes()); bo = ctx.buffer(b"\x00" * big.size)
    bw, bh = (W + 7) // 8, (H + 7) // 8
    fld = ctx.buffer(b"\x00" * (bw * bh * 16)); dirb = ctx.buffer(b"\x00" * (bw * bh * 8))
    stv = ctx.buffer(np.zeros(4, dtype=np.uint32).tobytes())
    histb = ctx.buffer(np.zeros(W * H, dtype=np.float32).tobytes())
    hob = ctx.buffer(b"\x00" * (W * H * 4))
    cw, ch = W // 2, H // 2
    uvb = ctx.buffer(rng.integers(0, 256, (ch, cw, 2), dtype=np.uint8).tobytes())
    uvo = ctx.buffer(b"\x00" * (cw * ch * 2))
    gmb = ctx.buffer(b"\x00" * (cw * ch * 4))
    ctx.run("cdef_direction", [bp(bb), bp(dirb), W, H, W], [bw, bh])

    b = {}
    b["measure_640x360"] = bench(lambda: ctx.run("measure_frame", [bp(bb), bp(stv), W, H, W], [(W + 3) // 4, (H + 3) // 4]))
    b["deblock_640x360"] = bench(lambda: ctx.run("deblock_luma", [bp(bb), bp(histb), bp(bo), bp(hob), W, H, W,
        ctypes.c_float(0.35), ctypes.c_float(1.0), 1, ctypes.c_float(0.035), ctypes.c_float(1.6),
        ctypes.c_float(0.5), ctypes.c_float(0.02), ctypes.c_float(0.08), bp(stv)], [W, H]))
    b["loop_filter_v_640x360"] = bench(lambda: ctx.run("loop_filter_luma", [bp(bb), bp(bo), W, H, W,
        ctypes.c_float(32.0), ctypes.c_float(9.0), ctypes.c_float(2.0), 1], [W, H]))
    b["cdef_direction_640x360"] = bench(lambda: ctx.run("cdef_direction", [bp(bb), bp(dirb), W, H, W], [bw, bh]))
    b["cdef_filter_640x360"] = bench(lambda: ctx.run("cdef_filter", [bp(bb), bp(dirb), bp(bo), W, H, W,
        ctypes.c_float(4.0), ctypes.c_float(2.0), ctypes.c_float(4.0)], [W, H]))
    b["grade_chroma_640x360"] = bench(lambda: ctx.run("grade_chroma", [bp(uvb), bp(uvo), cw, ch, 2 * cw, ctypes.c_float(1.4)], [cw, ch]))
    b["oklab_chroma_640x360"] = bench(lambda: ctx.run("oklab_chroma", [bp(uvb), bp(bb), bp(uvo), bp(gmb), cw, ch, 2 * cw, W, H,
        ctypes.c_float(1.4), ctypes.c_float(1.0)], [cw, ch]))
    b["apply_luma_gain_640x360"] = bench(lambda: ctx.run("apply_luma_gain", [bp(bb), bp(gmb), bp(bo), W, H, W, cw, ch], [W, H]))
    OW, OH = 1280, 720
    big2 = rng.integers(0, 256, (OH, OW), dtype=np.uint8)
    b2 = ctx.buffer(big2.tobytes()); b2o = ctx.buffer(b"\x00" * big2.size)
    cw2, ch2 = OW // 2, OH // 2
    uv2 = ctx.buffer(rng.integers(0, 256, (ch2, cw2, 2), dtype=np.uint8).tobytes())
    uvo2 = ctx.buffer(b"\x00" * (cw2 * ch2 * 2)); gm2 = ctx.buffer(b"\x00" * (cw2 * ch2 * 4))
    b["oklab_chroma_1280x720"] = bench(lambda: ctx.run("oklab_chroma", [bp(uv2), bp(b2), bp(uvo2), bp(gm2), cw2, ch2, 2 * cw2, OW, OH,
        ctypes.c_float(1.4), ctypes.c_float(1.0)], [cw2, ch2]))
    b["apply_luma_gain_1280x720"] = bench(lambda: ctx.run("apply_luma_gain", [bp(b2), bp(gm2), bp(b2o), OW, OH, OW, cw2, ch2], [OW, OH]))
    b["grade_chroma_1280x720"] = bench(lambda: ctx.run("grade_chroma", [bp(uv2), bp(uvo2), cw2, ch2, 2 * cw2, ctypes.c_float(1.4)], [cw2, ch2]))
    results["bench_ms"] = b
    for k, v in b.items():
        print(k, json.dumps(v))

    results["chain"] = chain_check(ctx)
    print("chain", json.dumps(results["chain"]))
    (ROOT / "results/phase4_kernels.json").write_text(json.dumps(results, indent=2) + "\n")
    print("wrote results/phase4_kernels.json")




def chain_check(ctx):
    """Composed pass-order check: loop(v,h) -> cdef -> deband -> bilateral -> taa
    (TAA valid=0 first frame -> passes centre). Confirms the ordering and the
    ping-pong composition against the reference chain."""
    sys.path.insert(0, str(ROOT / "upstream/Tools/experiments"))
    import native_stages
    rng = np.random.default_rng(11)
    H, W = 64, 96
    src0 = make_plane(rng, H, W)
    stats = ref_measure_frame(src0)
    hist = np.zeros((H, W), dtype=np.float32)
    raw = src0.astype(np.float32) / 255.0

    def cl_chain(frame):
        w, h = W, H
        a = ctx.buffer(frame.tobytes()); b = ctx.buffer(b"\x00" * (w * h)); c = ctx.buffer(b"\x00" * (w * h))
        ctx.run("loop_filter_luma", [bp(a), bp(b), w, h, w, ctypes.c_float(32.0), ctypes.c_float(9.0),
                                     ctypes.c_float(2.0), 1], [w, h])
        ctx.run("loop_filter_luma", [bp(b), bp(c), w, h, w, ctypes.c_float(32.0), ctypes.c_float(9.0),
                                     ctypes.c_float(2.0), 0], [w, h])
        dirb = ctx.buffer(b"\x00" * (((w + 7) // 8) * ((h + 7) // 8) * 8))
        ctx.run("cdef_direction", [bp(c), bp(dirb), w, h, w], [(w + 7) // 8, (h + 7) // 8])
        ctx.run("cdef_filter", [bp(c), bp(dirb), bp(b), w, h, w, ctypes.c_float(4.0), ctypes.c_float(2.0),
                                ctypes.c_float(4.0)], [w, h])
        ctx.run("deband_plane", [bp(b), bp(c), w, h, w, 1, ctypes.c_float(0.008), ctypes.c_float(16.0),
                                 2, ctypes.c_uint(3), ctypes.c_float(0.005)], [w, h])
        stb = ctx.buffer(stats.astype(np.uint32).tobytes())
        hb = ctx.buffer(hist.tobytes()); hob = ctx.buffer(b"\x00" * (w * h * 4))
        ctx.run("deblock_luma", [bp(c), bp(hb), bp(b), bp(hob), w, h, w, ctypes.c_float(0.0),
                                 ctypes.c_float(1.0), 1, ctypes.c_float(0.035), ctypes.c_float(1.6),
                                 ctypes.c_float(0.0), ctypes.c_float(0.02), ctypes.c_float(0.08), bp(stb)],
                [w, h])
        fw, fh = (w + 7) // 8, (h + 7) // 8
        fb = ctx.buffer(b"\x00" * (fw * fh * 16))
        prevb = ctx.buffer(frame.tobytes())
        ctx.run("motion_blocks", [bp(c), bp(prevb), bp(fb), w, h, w, ctypes.c_float(0.0), ctypes.c_uint(2)],
                [fw, fh])
        histb = ctx.buffer(hist.tobytes()); hnext = ctx.buffer(b"\x00" * (w * h * 4))
        rawh = ctx.buffer(raw.tobytes())
        ctx.run("taa_luma", [bp(b), bp(histb), bp(c), bp(hnext), bp(fb), bp(rawh), bp(c), w, h, w, fw,
                             ctypes.c_float(0.45), ctypes.c_float(0.5), ctypes.c_float(1.25),
                             ctypes.c_float(0.0), ctypes.c_float(1.0)], [w, h])
        return np.frombuffer(ctx.read(c, w * h), dtype=np.uint8).reshape(h, w)

    def ref_chain(frame):
        r = ref_loop_filter_luma(frame, 32.0, 9.0, 2.0, 1)
        r = ref_loop_filter_luma(r, 32.0, 9.0, 2.0, 0)
        d = ref_cdef_direction(r)
        r = ref_cdef_filter(r, d, 4.0, 2.0, 4.0)
        with torch.no_grad():
            r2 = native_stages.deband(torch.from_numpy(r.astype(np.float32) / 255)[None, None], frame=3)
        r = q8f(r2[0, 0].numpy())
        ro, _ = ref_deblock_luma(r, hist, 0.0, 1.0, 1, 0.035, 1.6, 0.0, 0.02, 0.08, stats)
        return ro

    cl = cl_chain(src0)
    rf = ref_chain(src0)
    d = np.abs(cl.astype(int) - rf.astype(int))
    return {"chain_loop_cdef_deband_bilateral_taa": {
        "mae_255": float(d.mean()), "max_255": int(d.max()),
        "exact_frac": float((d == 0).mean()), "within1_frac": float((d <= 1).mean())}}


if __name__ == "__main__":
    main()
