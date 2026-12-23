/* cdef_direction — translation of Metal kernel cdef_direction
 * (upstream Lucid/Metal/DetailEnhancer.swift:491).
 *
 * CDEF direction search, one thread per 8x8 block. Maximises the sum of
 * squared per-line averages over eight directions; the runner-up gap
 * doubles as a variance estimate, which is what lets the filter pick its
 * own strength with nothing from the bitstream.
 *
 * Output directions: float2 per block (direction index 0..7, variance),
 * buffer width = ceil(w/8) blocks. Directions are stored as float2 so the
 * filter can read them as an rgba/rg32 texture in Metal terms (info.x,
 * info.y). Divisor table per dav1d (see NOTICE). */
#include "plane.h"

__kernel void cdef_direction(const __global uchar *source, __global float2 *directions,
                             int w, int h, int stride) {
    const int gx = get_global_id(0);
    const int gy = get_global_id(1);
    const int bw = (w + 7) / 8, bh = (h + 7) / 8;
    if (gx >= bw || gy >= bh) return;
    const int bx = gx * 8, by = gy * 8;
    if (bx >= w || by >= h) return;

    float partial[8][15];
    for (int d = 0; d < 8; ++d)
        for (int k = 0; k < 15; ++k) partial[d][k] = 0.0f;

    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const float px = lx_read(source, stride, w, h, min(bx + x, w - 1), min(by + y, h - 1)) * 255.0f - 128.0f;
            partial[0][y + x]            += px;   /* 45 degrees */
            partial[1][y + (x >> 1)]     += px;
            partial[2][y]                += px;   /* horizontal */
            partial[3][3 + y - (x >> 1)] += px;
            partial[4][7 + y - x]        += px;   /* 135 degrees */
            partial[5][3 - (y >> 1) + x] += px;
            partial[6][x]                += px;   /* vertical */
            partial[7][(y >> 1) + x]     += px;
        }
    }

    /* dav1d's divisor table: lines through an 8x8 block have unequal length. */
    const float divTable[7] = { 840.0f, 420.0f, 280.0f, 210.0f, 168.0f, 140.0f, 120.0f };
    float cost[8];
    for (int d = 0; d < 8; ++d) {
        float total = 0.0f;
        if (d == 2 || d == 6) {
            for (int k = 0; k < 8; ++k) total += partial[d][k] * partial[d][k];
            total *= 105.0f;
        } else {
            for (int k = 0; k < 15; ++k) {
                const int length = 8 - abs(k - 7);
                if (length <= 0) continue;
                total += partial[d][k] * partial[d][k] * ((length >= 8) ? 105.0f : divTable[length - 1]);
            }
        }
        cost[d] = total;
    }

    int best = 0;
    for (int d = 1; d < 8; ++d) if (cost[d] > cost[best]) best = d;
    const float variance = max(cost[best] - cost[best ^ 4], 0.0f) / 1024.0f;
    directions[gy * bw + gx] = (float2)((float)best, variance);
}
