/* rgb_to_nv12 — RGB float CHW [0,255] -> NV12 (video-range BT.709).
 * Identical formulas to CPU reference rgb255ToNv12 in colour.cpp:
 * Y per pixel (BT.709 limited), chroma from 2x2 box-averaged RGB
 * (edge-clamped taps for odd dimensions; engine outputs are even).
 * Dispatch grid: (w, h) writes Y; chroma is computed when (x,y) is even
 * by the same kernel invocation pattern guarded below — the host launches
 * one kernel over (w,h) and chroma threads are the even-indexed ones. */
#include "plane.h"

__kernel void rgb_to_nv12(const __global float *rgbSrc,
                          __global uchar *yDst, __global uchar *uvDst,
                          int w, int h) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;

    const float kr = 0.2126f, kb = 0.0722f, kg = 1.0f - kr - kb;
    const size_t plane = (size_t)w * h;
    const size_t idx = (size_t)y * w + x;
    /* values are in [0,255] */
    const float r = rgbSrc[idx] / 255.0f;
    const float g = rgbSrc[plane + idx] / 255.0f;
    const float b = rgbSrc[2 * plane + idx] / 255.0f;
    const float yl = kr * r + kg * g + kb * b;
    yDst[idx] = lx_q8((16.0f + 219.0f * yl) / 255.0f);

    if ((x & 1) == 0 && (y & 1) == 0) {
        float sr = 0.0f, sg = 0.0f, sb = 0.0f;
        for (int dy = 0; dy < 2; ++dy) {
            for (int dx = 0; dx < 2; ++dx) {
                const int sx = min(x + dx, w - 1);
                const int sy = min(y + dy, h - 1);
                const size_t si = (size_t)sy * w + sx;
                sr += rgbSrc[si] / 255.0f;
                sg += rgbSrc[plane + si] / 255.0f;
                sb += rgbSrc[2 * plane + si] / 255.0f;
            }
        }
        sr *= 0.25f; sg *= 0.25f; sb *= 0.25f;
        const float yl2 = kr * sr + kg * sg + kb * sb;
        const float cb = (sb - yl2) / (2.0f * (1.0f - kb));
        const float cr = (sr - yl2) / (2.0f * (1.0f - kr));
        const int cw = (w + 1) / 2;
        __global uchar *dst = uvDst + ((size_t)(y / 2) * cw + (x / 2)) * 2;
        dst[0] = lx_q8((128.0f + 224.0f * cb) / 255.0f);
        dst[1] = lx_q8((128.0f + 224.0f * cr) / 255.0f);
    }
}
