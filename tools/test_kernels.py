#!/usr/bin/env python3
"""Execute the five default-path OpenCL kernels on the Intel GPU and compare
against Torch/numpy references translated from the same Metal sources.

- deband_plane   vs upstream native_stages.deband (Torch, parity-checked vs Metal upstream)
- motion_blocks  vs torch translation of Metal policy=2 semantics (in this file)
- taa_luma       vs upstream native_stages.taa (Torch), same field fed to both
- detail_enhance_luma vs numpy translation of the Metal kernel (in this file)
- grade_luma     vs upstream native_output_stages.grade_luma (grain=0)

Report: per-kernel MAE/max on the 0-255 scale (field: component errors),
correctness sizes 128x96 / 64x48, plus event-timed performance at
640x360 (pre) and 1280x720 (post). Results -> results/phase1_kernels.json.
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
sys.path.insert(0, str(ROOT / "upstream/Tools/experiments"))
import native_stages  # noqa: E402
import native_output_stages  # noqa: E402

SHADER_DIR = ROOT / "engine/shaders"
CL = ctypes.CDLL("libOpenCL.so.1")
CL_ERR = {0: "CL_SUCCESS", -1: "CL_DEVICE_NOT_FOUND", -2: "CL_DEVICE_NOT_AVAILABLE",
          -3: "CL_COMPILER_NOT_AVAILABLE", -4: "CL_MEM_OBJECT_ALLOCATION_FAILURE",
          -5: "CL_OUT_OF_RESOURCES", -6: "CL_OUT_OF_HOST_MEMORY", -11: "CL_BUILD_PROGRAM_FAILURE",
          -30: "CL_INVALID_VALUE", -31: "CL_INVALID_DEVICE_TYPE", -32: "CL_INVALID_PLATFORM",
          -33: "CL_INVALID_DEVICE", -34: "CL_INVALID_CONTEXT", -35: "CL_INVALID_QUEUE_PROPERTIES",
          -36: "CL_INVALID_COMMAND_QUEUE", -37: "CL_INVALID_HOST_PTR", -38: "CL_INVALID_MEM_OBJECT",
          -39: "CL_INVALIDprogram", -40: "CL_INVALID_PROGRAM_EXECUTABLE", -43: "CL_INVALID_KERNEL",
          -44: "CL_INVALID_KERNEL_ARGUMENTS", -48: "CL_INVALID_ARG_INDEX", -49: "CL_INVALID_ARG_VALUE",
          -50: "CL_INVALID_KERNEL_ARGS", -52: "CL_INVALID_WORK_DIMENSION", -59: "CL_INVALID_EVENT"}


def chk(rc, what):
    if rc != 0:
        raise RuntimeError(f"{what} failed: {rc} {CL_ERR.get(rc, '')}")


class CLCtx:
    def __init__(self):
        cl = CL
        cl.clGetPlatformIDs.argtypes = [ctypes.c_uint, ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint)]
        cl.clGetDeviceIDs.argtypes = [ctypes.c_void_p, ctypes.c_ulonglong, ctypes.c_uint,
                                      ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint)]
        for fn in ("clCreateContext", "clCreateCommandQueueWithProperties", "clCreateProgramWithSource",
                   "clCreateKernel", "clCreateBuffer"):
            getattr(cl, fn).restype = ctypes.c_void_p
        cl.clCreateContext.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_void_p,
                                       ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(ctypes.c_int)]
        cl.clCreateCommandQueueWithProperties.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                                          ctypes.POINTER(ctypes.c_longlong), ctypes.POINTER(ctypes.c_int)]
        cl.clCreateProgramWithSource.argtypes = [ctypes.c_void_p, ctypes.c_uint,
                                                 ctypes.POINTER(ctypes.c_char_p), ctypes.POINTER(ctypes.c_size_t),
                                                 ctypes.POINTER(ctypes.c_int)]
        cl.clBuildProgram.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_void_p,
                                      ctypes.c_char_p, ctypes.c_void_p, ctypes.c_void_p]
        cl.clGetProgramBuildInfo.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                             ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t)]
        cl.clCreateKernel.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int)]
        cl.clSetKernelArg.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t, ctypes.c_void_p]
        cl.clCreateBuffer.argtypes = [ctypes.c_void_p, ctypes.c_ulonglong, ctypes.c_size_t,
                                      ctypes.c_void_p, ctypes.POINTER(ctypes.c_int)]
        cl.clEnqueueNDRangeKernel.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint,
                                              ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t),
                                              ctypes.POINTER(ctypes.c_size_t), ctypes.c_uint,
                                              ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
        cl.clEnqueueReadBuffer.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int,
                                           ctypes.c_size_t, ctypes.c_size_t, ctypes.c_void_p,
                                           ctypes.c_uint, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
        cl.clEnqueueWriteBuffer.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int,
                                            ctypes.c_size_t, ctypes.c_size_t, ctypes.c_void_p,
                                            ctypes.c_uint, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
        cl.clFinish.argtypes = [ctypes.c_void_p]
        cl.clGetEventProfilingInfo.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t,
                                            ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t)]
        cl.clGetDeviceInfo.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t,
                                       ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t)]
        cl.clGetPlatformInfo.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t,
                                         ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t)]
        nplat = ctypes.c_uint(0)
        chk(cl.clGetPlatformIDs(0, None, ctypes.byref(nplat)), "clGetPlatformIDs(count)")
        plats = (ctypes.c_void_p * nplat.value)()
        chk(cl.clGetPlatformIDs(nplat.value, plats, None), "clGetPlatformIDs")
        self.platform = plats[0]
        ndev = ctypes.c_uint(0)
        rc = cl.clGetDeviceIDs(self.platform, 0x4, 0, None, ctypes.byref(ndev))  # CL_DEVICE_TYPE_GPU
        dev_type = 0x4
        if rc != 0 or ndev.value == 0:
            dev_type = 0xFFFFFFFF  # CL_DEVICE_TYPE_ALL
            chk(cl.clGetDeviceIDs(self.platform, dev_type, 0, None, ctypes.byref(ndev)), "clGetDeviceIDs(count)")
        devs = (ctypes.c_void_p * ndev.value)()
        chk(cl.clGetDeviceIDs(self.platform, dev_type, ndev.value, devs, None), "clGetDeviceIDs")
        self._devs = devs
        self.device = ctypes.c_void_p(devs[0])
        err = ctypes.c_int(0)
        self.ctx = cl.clCreateContext(None, 1, devs, None, None, ctypes.byref(err))
        chk(err.value, "clCreateContext")
        props = (ctypes.c_longlong * 1)(0)
        self.queue = cl.clCreateCommandQueueWithProperties(self.ctx, self.device, props, ctypes.byref(err))
        chk(err.value, "clCreateCommandQueueWithProperties")
        self.device_name = self._info(self.device, 0x102B, True)
        self.driver = self._info(self.device, 0x102D, True)  # CL_DRIVER_VERSION
        self.program = None
        self.kernels = {}

    def _info(self, handle, param, is_device):
        buf = ctypes.create_string_buffer(1024)
        got = ctypes.c_size_t(0)
        fn = CL.clGetDeviceInfo if is_device else CL.clGetPlatformInfo
        fn(handle, param, 1024, buf, ctypes.byref(got))
        return buf.raw[:got.value].rstrip(b"\x00").decode(errors="replace")

    def build(self, files):
        # One program per kernel file (plane.h prepended). Building all five
        # as one concatenated source tripped a truncation in the NEO
        # compiler on this driver; per-file programs are also a valid
        # engine configuration.
        header = (SHADER_DIR / "plane.h").read_text()
        for f in files:
            text = (SHADER_DIR / f).read_text()
            text = "\n".join(l for l in text.splitlines() if '#include "plane.h"' not in l)
            src = header + "\n" + text
            data = src.encode()
            csrc = ctypes.c_char_p(data)
            lens = ctypes.c_size_t(len(data))
            err = ctypes.c_int(0)
            prog = CL.clCreateProgramWithSource(self.ctx, 1, ctypes.byref(csrc), ctypes.byref(lens), ctypes.byref(err))
            chk(err.value, f"clCreateProgramWithSource({f})")
            rc = CL.clBuildProgram(prog, 1, ctypes.byref(self.device), None, None, None)
            if rc != 0:
                CL.clGetProgramBuildInfo.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint,
                                                     ctypes.c_size_t, ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t)]
                buf = ctypes.create_string_buffer(16384)
                got = ctypes.c_size_t(0)
                CL.clGetProgramBuildInfo(prog, self.device, 0x1183, 16384, buf, ctypes.byref(got))
                raise RuntimeError(f"clBuildProgram({f}) failed rc={rc}\n{buf.raw[:got.value].decode(errors='replace')[:4000]}")
            kname = Path(f).stem
            err = ctypes.c_int(0)
            k = CL.clCreateKernel(prog, kname.encode(), ctypes.byref(err))
            chk(err.value, f"clCreateKernel({kname})")
            self.kernels[kname] = k

    def buffer(self, data_bytes):
        err = ctypes.c_int(0)
        b = CL.clCreateBuffer(self.ctx, 1, len(data_bytes), None, ctypes.byref(err))  # CL_MEM_READ_WRITE
        chk(err.value, "clCreateBuffer")
        if data_bytes:
            arr = ctypes.create_string_buffer(bytes(data_bytes), len(data_bytes))
            chk(CL.clEnqueueWriteBuffer(self.queue, b, 1, 0, len(data_bytes), arr, 0, None, None), "clEnqueueWriteBuffer")
        return b

    def read(self, buf, nbytes):
        out = ctypes.create_string_buffer(nbytes)
        chk(CL.clEnqueueReadBuffer(self.queue, buf, 1, 0, nbytes, out, 0, None, None), "clEnqueueReadBuffer")
        return out.raw

    def set_arg(self, kernel, idx, value):
        if isinstance(value, int) and value > 0xFFFF and False:
            pass
        # buffer handles are ints (c_void_p values); scalars passed as typed values
        if isinstance(value, ctypes.c_void_p):
            chk(CL.clSetKernelArg(kernel, idx, ctypes.sizeof(ctypes.c_void_p), ctypes.byref(value)), "clSetKernelArg(ptr)")
        elif isinstance(value, ctypes.c_float):
            chk(CL.clSetKernelArg(kernel, idx, ctypes.sizeof(ctypes.c_float), ctypes.byref(value)), "clSetKernelArg(f32)")
        elif isinstance(value, ctypes.c_uint):
            chk(CL.clSetKernelArg(kernel, idx, ctypes.sizeof(ctypes.c_uint), ctypes.byref(value)), "clSetKernelArg(u32)")
        else:
            v = ctypes.c_int(int(value))
            chk(CL.clSetKernelArg(kernel, idx, ctypes.sizeof(ctypes.c_int), ctypes.byref(v)), "clSetKernelArg(i32)")

    def run(self, name, args, global_size):
        k = self.kernels[name]
        for i, a in enumerate(args):
            self.set_arg(k, i, a)
        ev = ctypes.c_void_p(0)
        g = (ctypes.c_size_t * len(global_size))(*global_size)
        rc = CL.clEnqueueNDRangeKernel(self.queue, k, len(global_size), None, g, None, 0, None, ctypes.byref(ev))
        chk(rc, f"clEnqueueNDRangeKernel({name})")
        chk(CL.clFinish(self.queue), "clFinish")
        start = ctypes.c_ulonglong(0)
        end = ctypes.c_ulonglong(0)
        CL.clGetEventProfilingInfo(ev, 0x1282, 8, ctypes.byref(start), None)
        CL.clGetEventProfilingInfo(ev, 0x1283, 8, ctypes.byref(end), None)
        # NOTE: timing read after clFinish still valid (event retained by us)
        return (end.value - start.value) / 1e6  # ms


def bp(handle):
    return ctypes.c_void_p(handle)


def q8f(x):
    return np.clip(np.rint(np.asarray(x, dtype=np.float64) * 255.0), 0, 255).astype(np.uint8)


def make_frame(rng, h, w, shift=(0, 0)):
    yy, xx = np.mgrid[0:h, 0:w]
    f = 0.25 + 0.35 * (xx / w) + 0.25 * (yy / h)
    f[10:40, 20:70] = 0.52  # plateau (deband guard territory)
    f[50:80, 80:110] = 0.2 + 0.3 * np.sin(xx[50:80, 80:110] / 5.0)
    f = f + rng.normal(0, 0.01, (h, w))
    if shift != (0, 0):
        f = np.roll(f, shift, axis=(0, 1))
        f += rng.normal(0, 0.005, (h, w))
    return np.clip(np.rint(f * 255), 0, 255).astype(np.uint8)


def metal_motion_field(cur_f, prev_f, policy=2):
    """Torch translation of Metal motion_blocks (policy 2 semantics)."""
    h, w = cur_f.shape
    fw, fh = (w + 7) // 8, (h + 7) // 8
    field = np.zeros((fh, fw, 4), dtype=np.float32)
    cur = cur_f[None, None]
    prev = prev_f[None, None]
    for by in range(fh):
        for bx in range(fw):
            cx, cy = min(bx * 8 + 4, w - 1), min(by * 8 + 4, h - 1)
            pts = []
            for py in range(-4, 5, 2):
                for px in range(-4, 5, 2):
                    pts.append((min(max(cx + px, 0), w - 1), min(max(cy + py, 0), h - 1)))
            sv = np.array([cur_f[y, x] for x, y in pts])
            pv = np.array([prev_f[y, x] for x, y in pts])
            stat_err = float(np.abs(sv - pv).mean())
            var = 0.0
            for (x, y), v in zip(pts, sv):
                var += abs(float(v) - float(cur_f[y, min(x + 1, w - 1)]))
                var += abs(float(v) - float(cur_f[min(y + 1, h - 1), x]))
            var /= 50.0
            if stat_err <= 6.5 / 255 and (policy == 0 or (policy == 2 and var > 16 / 255)):
                field[by, bx] = (0, 0, 1, stat_err)
                continue
            best, err, disp = 1e6, 1.0, (0, 0)
            for pas, (rad, step) in enumerate(((8, 2), (1, 1))):
                origin = (0, 0) if pas == 0 else disp
                for dy in range(-rad, rad + 1, step):
                    for dx in range(-rad, rad + 1, step):
                        d = (origin[0] + dx, origin[1] + dy)
                        vals = []
                        for (x, y), v in zip(pts, sv):
                            bx2 = min(max(x + d[0], 0), w - 1)
                            by2 = min(max(y + d[1], 0), h - 1)
                            vals.append(abs(float(v) - float(prev_f[by2, bx2])))
                        cost = float(np.mean(vals))
                        reg = cost + 0.00015 * (d[0] * d[0] + d[1] * d[1])
                        if reg < best:
                            best, err, disp = reg, cost, d
            if policy != 2 and stat_err - err < 2 / 255:
                disp, err = (0, 0), stat_err
            def sstep(a, b, x):
                t = min(max((x - a) / (b - a), 0.0), 1.0)
                return t * t * (3 - 2 * t)
            conf = 1.0 if (policy != 2 and stat_err <= 6.5 / 255) else 1.0 - sstep(6 / 255, 16 / 255, err)
            field[by, bx] = (disp[0], disp[1], conf, err)
    return field


def metal_detail_ref(src_u8, radius, sharpness, fine, micro, lobe, mid, flat_t, edge_t, deblock):
    """Numpy translation of Metal detail_enhance_luma (independent of OpenCL text)."""
    f = src_u8.astype(np.float64) / 255.0
    h, w = f.shape
    def rd(dx, dy):
        xs = np.clip(np.arange(w) + dx, 0, w - 1)
        ys = np.clip(np.arange(h) + dy, 0, h - 1)
        return f[np.ix_(ys, xs)]
    r = radius
    rl = int(np.clip(np.floor(r * lobe + 0.5) if False else round(r * lobe), 1, r))
    a, b, c = rd(-r, -r), rd(0, -r), rd(r, -r)
    d, e, ff = rd(-r, 0), rd(0, 0), rd(r, 0)
    g, hh, i = rd(-r, r), rd(0, r), rd(r, r)
    a1, b1, c1 = rd(-1, -1), rd(0, -1), rd(1, -1)
    d1, f1 = rd(-1, 0), rd(1, 0)
    g1, h1, i1 = rd(-1, 1), rd(0, 1), rd(1, 1)
    a2, b2, c2 = rd(-2 * r, -2 * r), rd(0, -2 * r), rd(2 * r, -2 * r)
    d2, f2 = rd(-2 * r, 0), rd(2 * r, 0)
    g2, h2, i2 = rd(-2 * r, 2 * r), rd(0, 2 * r), rd(2 * r, 2 * r)
    mean = (a + b + c + d + e + ff + g + hh + i) / 9
    var = np.maximum((a*a + b*b + c*c + d*d + e*e + ff*ff + g*g + hh*hh + i*i) / 9 - mean**2, 0)
    dev = np.sqrt(var)
    t = np.clip((dev - flat_t) / (edge_t - flat_t), 0, 1)
    act = t * t * (3 - 2 * t)
    blur = (a + 2*b + c + 2*d + 4*e + 2*ff + g + 2*hh + i) / 16
    base = (1 - act) * ((1 - deblock) * e + deblock * blur) + act * e
    bl, dl, fl, hl = rd(0, -rl), rd(-rl, 0), rd(rl, 0), rd(0, rl)
    mn = np.minimum(np.minimum(np.minimum(bl, dl), np.minimum(fl, hl)), e)
    mx = np.maximum(np.maximum(np.maximum(bl, dl), np.maximum(fl, hl)), e)
    hit_min = mn / (4 * np.maximum(mx, 1e-4))
    hit_max = (1 - mx) / np.maximum(4 * mn - 4, -4 + 1e-4)
    lobe_v = np.clip(np.maximum(-hit_min, hit_max), -0.1875, 0) * sharpness * act
    sharpened = (lobe_v * (bl + dl + fl + hl) + base) / (4 * lobe_v + 1)
    blur_w = (a2 + 2*b2 + c2 + 2*d2 + 4*e + 2*f2 + g2 + 2*h2 + i2) / 16
    blur_t = (a1 + 2*b1 + c1 + 2*d1 + 4*e + 2*f1 + g1 + 2*h1 + i1) / 16
    enh = sharpened + act * (fine * (e - blur) + micro * (e - blur_t) + mid * (blur - blur_w))
    lo = np.minimum(np.minimum(np.minimum(np.minimum(a1, b1), np.minimum(c1, d1)),
                               np.minimum(np.minimum(f1, g1), np.minimum(h1, i1))),
                    np.minimum(np.minimum(np.minimum(np.minimum(np.minimum(a, b), np.minimum(c, d)),
                                                     np.minimum(np.minimum(e, ff), np.minimum(g, hh))), i),
                               np.minimum(np.minimum(np.minimum(a2, b2), np.minimum(c2, d2)),
                                          np.minimum(np.minimum(f2, g2), np.minimum(h2, i2)))))
    hi = np.maximum(np.maximum(np.maximum(np.maximum(a1, b1), np.maximum(c1, d1)),
                               np.maximum(np.maximum(f1, g1), np.maximum(h1, i1))),
                    np.maximum(np.maximum(np.maximum(np.maximum(np.maximum(a, b), np.maximum(c, d)),
                                                     np.maximum(np.maximum(e, ff), np.maximum(g, hh))), i),
                               np.maximum(np.maximum(np.maximum(a2, b2), np.maximum(c2, d2)),
                                          np.maximum(np.maximum(f2, g2), np.maximum(h2, i2)))))
    return np.clip(enh, lo, hi)


def compare(name, got_u8, ref_f01):
    ref8 = q8f(ref_f01)
    diff = np.abs(got_u8.astype(np.float64) - ref8.astype(np.float64))
    return {"kernel": name, "mae_255": float(diff.mean()), "max_255": float(diff.max()),
            "exact_frac": float((diff == 0).mean()), "within1_frac": float((diff <= 1).mean())}


def main():
    ctx = CLCtx()
    print(f"device: {ctx.device_name} driver: {ctx.driver}")
    files = ["deband_plane.cl", "motion_blocks.cl", "taa_luma.cl", "detail_enhance_luma.cl", "grade_luma.cl"]
    ctx.build(files)
    print("program built OK; kernels:", sorted(ctx.kernels))
    results = {"device": ctx.device_name, "driver": ctx.driver, "correctness": {}, "bench_ms": {}}
    rng = np.random.default_rng(42)
    H, W = 96, 128

    # --- deband (luma + chroma) ---
    src = make_frame(rng, H, W)
    dstb = ctx.buffer(b"\x00" * (W * H))
    srcb = ctx.buffer(src.tobytes())
    ctx.run("deband_plane", [bp(srcb), bp(dstb), W, H, W, 1, ctypes.c_float(0.008),
                             ctypes.c_float(16.0), 2, ctypes.c_uint(3), ctypes.c_float(0.005)], [W, H])
    got = np.frombuffer(ctx.read(dstb, W * H), dtype=np.uint8).reshape(H, W)
    with torch.no_grad():
        ref = native_stages.deband(torch.from_numpy(src.astype(np.float32) / 255)[None, None], frame=3)
    results["correctness"]["deband_luma"] = compare("deband_plane(luma)", got, ref[0, 0].numpy())
    # chroma interleaved
    uv = rng.integers(90, 170, (H // 2, W // 2, 2), dtype=np.uint8)
    uvb = ctx.buffer(uv.tobytes()); uvd = ctx.buffer(b"\x00" * uv.size)
    ctx.run("deband_plane", [bp(uvb), bp(uvd), W // 2, H // 2, W, 2, ctypes.c_float(0.012),
                             ctypes.c_float(8.0), 2, ctypes.c_uint(3), ctypes.c_float(0.0075)], [W // 2, H // 2])
    got_uv = np.frombuffer(ctx.read(uvd, uv.size), dtype=np.uint8).reshape(H // 2, W // 2, 2)
    with torch.no_grad():
        ref_uv = native_stages.deband(torch.from_numpy(uv.astype(np.float32) / 255).permute(2, 0, 1)[None],
                                      frame=3, settings=native_stages.StageSettings(threshold=0.012, guard=0.0075, radius=8.0))
    exp_uv = np.stack([q8f(ref_uv[0, 0].numpy()), q8f(ref_uv[0, 1].numpy())], axis=-1)
    d = np.abs(got_uv.astype(float) - exp_uv.astype(float))
    results["correctness"]["deband_chroma"] = {"kernel": "deband_plane(chroma)", "mae_255": float(d.mean()),
                                                "max_255": float(d.max()), "exact_frac": float((d == 0).mean())}

    # --- motion_blocks ---
    prev = make_frame(rng, H, W)
    curr = make_frame(rng, H, W, shift=(2, 3))
    sb, pb = ctx.buffer(curr.tobytes()), ctx.buffer(prev.tobytes())
    fw, fh = (W + 7) // 8, (H + 7) // 8
    fb = ctx.buffer(b"\x00" * (fw * fh * 16))
    ctx.run("motion_blocks", [bp(sb), bp(pb), bp(fb), W, H, W, ctypes.c_float(1.0), ctypes.c_uint(2)], [fw, fh])
    got_field = np.frombuffer(ctx.read(fb, fw * fh * 16), dtype=np.float32).reshape(fh, fw, 4)
    ref_field = metal_motion_field(curr.astype(np.float32) / 255, prev.astype(np.float32) / 255, policy=2)
    fd = np.abs(got_field - ref_field)
    results["correctness"]["motion_blocks"] = {
        "kernel": "motion_blocks(policy2)", "disp_exact_frac": float((fd[..., :2] == 0).all(-1).mean()),
        "conf_mae": float(fd[..., 2].mean()), "err_mae": float(fd[..., 3].mean()),
        "conf_max": float(fd[..., 2].max()), "err_max": float(fd[..., 3].max())}

    # --- taa_luma (field from Metal-policy reference, fed to both) ---
    clean = src
    hist = np.clip(prev.astype(np.float32) / 255 + rng.normal(0, 0.01, (H, W)), 0, 1).astype(np.float32)
    rawhist = (prev.astype(np.float32) / 255).astype(np.float32)
    hsb, hb, mfb, rhb, rcb = (ctx.buffer(clean.tobytes()), ctx.buffer(hist.tobytes()),
                              ctx.buffer(ref_field.astype(np.float32).tobytes()),
                              ctx.buffer(rawhist.tobytes()), ctx.buffer(curr.tobytes()))
    odb, hob = ctx.buffer(b"\x00" * (W * H)), ctx.buffer(b"\x00" * (W * H * 4))
    ctx.run("taa_luma", [bp(hsb), bp(hb), bp(odb), bp(hob), bp(mfb), bp(rhb), bp(rcb),
                         W, H, W, fw, ctypes.c_float(0.45), ctypes.c_float(0.5),
                         ctypes.c_float(1.25), ctypes.c_float(1.0), ctypes.c_float(1.0)], [W, H])
    got_taa = np.frombuffer(ctx.read(odb, W * H), dtype=np.uint8).reshape(H, W)
    field_t = torch.from_numpy(ref_field.transpose(2, 0, 1))[None]
    with torch.no_grad():
        ref_taa = native_stages.taa(torch.from_numpy(clean.astype(np.float32) / 255)[None, None],
                                    torch.from_numpy(hist)[None, None],
                                    torch.from_numpy(curr.astype(np.float32) / 255)[None, None],
                                    torch.from_numpy(rawhist)[None, None], field_t)
    results["correctness"]["taa_luma"] = compare("taa_luma", got_taa, ref_taa[0, 0].numpy())

    # --- detail_enhance_luma (Standard-shipping effective params) ---
    src2 = make_frame(rng, H, W)
    db, ob = ctx.buffer(src2.tobytes()), ctx.buffer(b"\x00" * (W * H))
    EARGS = dict(radius=2, sharpness=0.75 * 1.5, fine=0.0, micro=0.0, lobe=1.0, mid=0.0,
                 flat_t=0.004, edge_t=0.030, deblock=0.0)
    ctx.run("detail_enhance_luma", [bp(db), bp(ob), W, H, W, EARGS["radius"],
                                    ctypes.c_float(EARGS["sharpness"]), ctypes.c_float(0.0),
                                    ctypes.c_float(0.0), ctypes.c_float(1.0), ctypes.c_float(0.0),
                                    ctypes.c_float(0.004), ctypes.c_float(0.030), ctypes.c_float(0.0)], [W, H])
    got_det = np.frombuffer(ctx.read(ob, W * H), dtype=np.uint8).reshape(H, W)
    ref_det = metal_detail_ref(src2, **EARGS)
    results["correctness"]["detail_enhance_luma"] = compare("detail_enhance_luma", got_det, ref_det)

    # --- grade_luma (grain 0, Standard points) ---
    gb, gob = ctx.buffer(src2.tobytes()), ctx.buffer(b"\x00" * (W * H))
    statsb = ctx.buffer(np.zeros(4, dtype=np.uint32).tobytes())
    ctx.run("grade_luma", [bp(gb), bp(gob), W, H, W, ctypes.c_float(0.02), ctypes.c_float(0.99),
                           ctypes.c_float(0.20), ctypes.c_float(0.0), ctypes.c_float(0.0),
                           bp(statsb), 0], [W, H])
    got_gr = np.frombuffer(ctx.read(gob, W * H), dtype=np.uint8).reshape(H, W)
    with torch.no_grad():
        ref_gr = native_output_stages.grade_luma(torch.from_numpy(src2.astype(np.float32) / 255), 0.0, grain=0.0)
    results["correctness"]["grade_luma"] = compare("grade_luma", got_gr, ref_gr.numpy())

    for k, v in results["correctness"].items():
        print(k, json.dumps(v))

    # --- performance (event-timed, sync per rep) ---
    def bench(name, setup, reps=20):
        # Wall-clock sync timing (enqueue + finish per rep). Event profiling
        # returned zeros through this ctypes path on NEO; kernel-only event
        # times remain available via ctx.run's return if needed.
        for _ in range(3):
            setup()
        ts = []
        for _ in range(reps):
            t0 = time.perf_counter()
            setup()
            ts.append((time.perf_counter() - t0) * 1000.0)
        ts.sort()
        return {"p50_ms": ts[len(ts) // 2], "p95_ms": ts[min(reps - 1, math.ceil(0.95 * reps) - 1)],
                "min_ms": ts[0], "fps_at_p50": 1000.0 / ts[len(ts) // 2]}

    rng2 = np.random.default_rng(1)
    BW, BH = 640, 360
    big = rng2.integers(0, 256, (BH, BW), dtype=np.uint8)
    bb, bbo = ctx.buffer(big.tobytes()), ctx.buffer(b"\x00" * big.size)
    results["bench_ms"]["deband_640x360"] = bench("deband", lambda: ctx.run(
        "deband_plane", [bp(bb), bp(bbo), BW, BH, BW, 1, ctypes.c_float(0.008), ctypes.c_float(16.0),
                         2, ctypes.c_uint(7), ctypes.c_float(0.005)], [BW, BH]))
    bfw, bfh = (BW + 7) // 8, (BH + 7) // 8
    bfb = ctx.buffer(b"\x00" * (bfw * bfh * 16))
    results["bench_ms"]["motion_640x360"] = bench("motion", lambda: ctx.run(
        "motion_blocks", [bp(bb), bp(bb), bp(bfb), BW, BH, BW, ctypes.c_float(1.0), ctypes.c_uint(2)], [bfw, bfh]))
    histb = ctx.buffer(rng2.random(BW * BH, dtype=np.float32).tobytes())
    hob2 = ctx.buffer(b"\x00" * (BW * BH * 4))
    results["bench_ms"]["taa_640x360"] = bench("taa", lambda: ctx.run(
        "taa_luma", [bp(bb), bp(histb), bp(bbo), bp(hob2), bp(bfb), bp(histb), bp(bb),
                     BW, BH, BW, bfw, ctypes.c_float(0.45), ctypes.c_float(0.5),
                     ctypes.c_float(1.25), ctypes.c_float(1.0), ctypes.c_float(1.0)], [BW, BH]))
    OW, OH = 1280, 720
    big2 = rng2.integers(0, 256, (OH, OW), dtype=np.uint8)
    b2, b2o = ctx.buffer(big2.tobytes()), ctx.buffer(b"\x00" * big2.size)
    results["bench_ms"]["detail_1280x720"] = bench("detail", lambda: ctx.run(
        "detail_enhance_luma", [bp(b2), bp(b2o), OW, OH, OW, 2, ctypes.c_float(1.125),
                                ctypes.c_float(0.0), ctypes.c_float(0.0), ctypes.c_float(1.0),
                                ctypes.c_float(0.0), ctypes.c_float(0.004), ctypes.c_float(0.030),
                                ctypes.c_float(0.0)], [OW, OH]))
    results["bench_ms"]["grade_1280x720"] = bench("grade", lambda: ctx.run(
        "grade_luma", [bp(b2), bp(b2o), OW, OH, OW, ctypes.c_float(0.02), ctypes.c_float(0.99),
                       ctypes.c_float(0.20), ctypes.c_float(0.0), ctypes.c_float(0.0),
                       bp(statsb), 0], [OW, OH]))
    for k, v in results["bench_ms"].items():
        print(k, json.dumps(v))

    (ROOT / "results/phase1_kernels.json").write_text(json.dumps(results, indent=2) + "\n")
    print("wrote results/phase1_kernels.json")


if __name__ == "__main__":
    main()
