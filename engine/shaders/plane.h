/* Shared plane helpers for Lucid OpenCL kernels.
 * Faithful translations of the Metal helpers in upstream
 * Lucid/Metal/DetailEnhancer.swift. Planes are tight-stride uchar buffers
 * (NV12 Y, or interleaved UV) unless a stride is passed explicitly.
 * Values are normalised to [0,1] by /255 exactly as r8Unorm Metal textures
 * present them. Naming prefix `lx_` avoids collisions when the engine
 * concatenates shader files into one OpenCL program. */
#ifndef LUCID_PLANE_H
#define LUCID_PLANE_H

static inline int lx_clampi(int v, int lo, int hi) {
    return clamp(v, lo, hi);
}

static inline float lx_read(const __global uchar *p, int stride, int w, int h, int x, int y) {
    x = lx_clampi(x, 0, w - 1);
    y = lx_clampi(y, 0, h - 1);
    return (float)p[y * stride + x] * (1.0f / 255.0f);
}

static inline uchar lx_q8(float v) {
    return (uchar)clamp(rint(v * 255.0f), 0.0f, 255.0f);
}

static inline float lx_fract(float x) {
    return x - floor(x);
}

static inline float lx_sign(float v) {
    return (v > 0.0f) ? 1.0f : ((v < 0.0f) ? -1.0f : 0.0f);
}

static inline float lx_smoothstep(float lo, float hi, float x) {
    float t = clamp((x - lo) / (hi - lo), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

#endif
