/* deband_plane — translation of Metal kernel deband_plane
 * (upstream Lucid/Metal/DetailEnhancer.swift:645).
 *
 * Stochastic debanding: plateau guard on immediate neighbours, then
 * `iterations` rounds of 4-point rotated-square sampling at growing radius;
 * a sample average replaces the pixel (per channel) only when within
 * threshold/i of the current result. Hash/LCG constants are identical to
 * Metal (uint overflow arithmetic), so patterns match bit-for-bit given the
 * same frame counter, coordinates and inputs.
 *
 * channels: 1 = luma plane, 2 = interleaved chroma (UV pairs).
 * Shipping defaults: threshold 0.008, radius 16, iterations 2, guard 0.005
 * (luma); chroma uses threshold*1.5, radius*0.5, guard*1.5 (host-side). */
#include "plane.h"

__kernel void deband_plane(const __global uchar *src, __global uchar *dst,
                           int w, int h, int stride, int channels,
                           float threshold, float radius, int iterations,
                           uint frame, float guard) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;

    const int pair = channels; /* bytes per sample: 1 or 2 */
    float centre0, centre1;
    if (channels == 1) {
        centre0 = lx_read(src, stride, w, h, x, y);
        centre1 = 0.0f;
    } else {
        centre0 = (float)src[y * stride + x * 2 + 0] * (1.0f / 255.0f);
        centre1 = (float)src[y * stride + x * 2 + 1] * (1.0f / 255.0f);
    }
    float result0 = centre0, result1 = centre1;

    if (guard > 0.0f) {
        float largest = 0.0f;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                float v0 = lx_read(src, stride, w, h, x + dx, y + dy);
                /* For interleaved chroma the neighbour sample must come from
                 * the same plane layout; lx_read with stride in bytes and
                 * x in samples is only correct for channels==1. Chroma
                 * neighbours are read explicitly below via offset math. */
                if (channels == 2) {
                    const int nx = lx_clampi(x + dx, 0, w - 1);
                    const int ny = lx_clampi(y + dy, 0, h - 1);
                    v0 = (float)src[ny * stride + nx * 2 + 0] * (1.0f / 255.0f);
                    const float v1 = (float)src[ny * stride + nx * 2 + 1] * (1.0f / 255.0f);
                    largest = max(largest, max(fabs(v0 - centre0), fabs(v1 - centre1)));
                } else {
                    largest = max(largest, fabs(v0 - centre0));
                }
            }
        }
        (void)pair;
        if (largest > guard) {
            if (channels == 1) {
                dst[y * stride + x] = lx_q8(result0);
            } else {
                dst[y * stride + x * 2 + 0] = lx_q8(result0);
                dst[y * stride + x * 2 + 1] = lx_q8(result1);
            }
            return;
        }
    }

    uint hh = ((uint)x * 73856093u) ^ ((uint)y * 19349663u) ^ (frame * 83492791u);
    const int iters = max(1, iterations);
    for (int i = 1; i <= iters; ++i) {
        hh = hh * 1664525u + 1013904223u;
        const float distance = (float)(hh & 0xFFFFu) / 65535.0f;
        hh = hh * 1664525u + 1013904223u;
        const float angle = (float)(hh & 0xFFFFu) / 65535.0f * 6.2831853f;
        const float2 o = distance * (float)i * radius * (float2)(cos(angle), sin(angle));
        const float2 offs[4] = {o, (float2)(-o.y, o.x), (float2)(-o.x, -o.y), (float2)(o.y, -o.x)};
        float avg0 = 0.0f, avg1 = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const int sx = lx_clampi(x + (int)round(offs[k].x), 0, w - 1);
            const int sy = lx_clampi(y + (int)round(offs[k].y), 0, h - 1);
            if (channels == 1) {
                avg0 += lx_read(src, stride, w, h, sx, sy);
            } else {
                avg0 += (float)src[sy * stride + sx * 2 + 0] * (1.0f / 255.0f);
                avg1 += (float)src[sy * stride + sx * 2 + 1] * (1.0f / 255.0f);
            }
        }
        avg0 *= 0.25f;
        avg1 *= 0.25f;
        const float bound = threshold / (float)i;
        result0 = (fabs(result0 - avg0) > bound) ? result0 : avg0;
        if (channels == 2) {
            result1 = (fabs(result1 - avg1) > bound) ? result1 : avg1;
        }
    }

    if (channels == 1) {
        dst[y * stride + x] = lx_q8(result0);
    } else {
        dst[y * stride + x * 2 + 0] = lx_q8(result0);
        dst[y * stride + x * 2 + 1] = lx_q8(result1);
    }
}
