/* cdef_filter — translation of Metal kernel cdef_filter
 * (upstream Lucid/Metal/DetailEnhancer.swift:555).
 *
 * The constrained directional filter. Twelve taps inside a 5x5 window:
 * four along the detected direction, eight along the two directions 45
 * degrees off. Every tap is clamped by how far it already sits from the
 * centre, and the result is clamped to the range of the taps, so it cannot
 * ring. Reads the direction/variance produced by cdef_direction.
 * params: primary 4, secondary 2, damping 4 (shipping defaults). */
#include "plane.h"

__kernel void cdef_filter(const __global uchar *source, const __global float2 *directions,
                          __global uchar *destination,
                          int w, int h, int stride,
                          float primary, float secondary, float damping) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;
    const int bw = (w + 7) / 8;

    const float centre = lx_read(source, stride, w, h, x, y) * 255.0f;
    const float2 info = directions[(y / 8) * bw + (x / 8)];
    const int direction = (int)info.x;
    const float variance = info.y;

    float pri = primary;
    if (variance > 0.0f) {
        pri = primary * (4.0f + min(log2(max(variance / 64.0f, 1.0f)), 12.0f)) / 16.0f;
    } else {
        pri = 0.0f;
    }
    if (pri <= 0.0f && secondary <= 0.0f) {
        destination[y * stride + x] = lx_q8(centre / 255.0f);
        return;
    }

    /* Tap offsets per direction, as (dy, dx) at distance 1 and 2. */
    const int taps[8][4] = {
        {-1,  1, -2,  2},
        { 0,  1, -1,  2},
        { 0,  1,  0,  2},
        { 0,  1,  1,  2},
        { 1,  1,  2,  2},
        { 1,  0,  2,  1},
        { 1,  0,  2,  0},
        { 1,  0,  2, -1},
    };

    const float priShift = max(0.0f, damping - floor(log2(max(pri, 1.0f))));
    const float secShift = max(0.0f, damping - 1.0f - floor(log2(max(secondary, 1.0f))));

    float sum = 0.0f, lo = centre, hi = centre;
    const float priWeight[2] = { 4.0f, 2.0f };
    const float secWeight[2] = { 2.0f, 1.0f };

    for (int k = 0; k < 2; ++k) {
        for (int sign = -1; sign <= 1; sign += 2) {
            const int oy = taps[direction][k * 2 + 0] * sign;
            const int ox = taps[direction][k * 2 + 1] * sign;
            const int sx = lx_clampi(x + ox, 0, w - 1);
            const int sy = lx_clampi(y + oy, 0, h - 1);
            const float v = lx_read(source, stride, w, h, sx, sy) * 255.0f;
            const float d = v - centre;
            const float c = lx_sign(d) * max(0.0f, min(fabs(d), pri - floor(fabs(d) / exp2(priShift))));
            sum += priWeight[k] * c;
            lo = min(lo, v); hi = max(hi, v);
        }
    }
    for (int s = 0; s < 2; ++s) {
        const int dir = (s == 0) ? ((direction + 2) & 7) : ((direction + 6) & 7);
        for (int k = 0; k < 2; ++k) {
            for (int sign = -1; sign <= 1; sign += 2) {
                const int oy = taps[dir][k * 2 + 0] * sign;
                const int ox = taps[dir][k * 2 + 1] * sign;
                const int sx = lx_clampi(x + ox, 0, w - 1);
                const int sy = lx_clampi(y + oy, 0, h - 1);
                const float v = lx_read(source, stride, w, h, sx, sy) * 255.0f;
                const float d = v - centre;
                const float c = lx_sign(d) * max(0.0f, min(fabs(d), secondary - floor(fabs(d) / exp2(secShift))));
                sum += secWeight[k] * c;
                lo = min(lo, v); hi = max(hi, v);
            }
        }
    }

    const float result = clamp(centre + floor((sum - (sum < 0.0f ? 1.0f : 0.0f) + 8.0f) / 16.0f), lo, hi);
    destination[y * stride + x] = lx_q8(clamp(result / 255.0f, 0.0f, 1.0f));
}
