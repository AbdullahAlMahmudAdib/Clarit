/* loop_filter_luma — translation of Metal kernel loop_filter_luma
 * (upstream Lucid/Metal/DetailEnhancer.swift:438).
 *
 * Normative H.264 deblocking filter run blind: no bitstream, so boundary
 * strength is fixed at 2 and the quantiser is a tuning knob. The host
 * interpolates (alpha, beta, tc0) from spec Tables 8-16 / 8-17 anchors at
 * the quantiser q (25:13,4,1 32:32,9,2 40:80,13,5 50:255,18,15) and runs
 * the kernel twice: vertical edges first (vertical=1), then horizontal
 * (vertical=0), ping-ponging buffers as in upstream.
 *
 * Each thread owns one pixel and derives its own role (p1, p0, q0, q1)
 * relative to the nearest 4-pixel transform boundary so no two threads
 * write the same pixel and only the input plane is read. */
#include "plane.h"

__kernel void loop_filter_luma(const __global uchar *source, __global uchar *destination,
                               int w, int h, int stride,
                               float alpha, float beta, float tc0, int vertical) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;

    const int along = vertical ? x : y;
    const int limit = vertical ? w : h;
    const int m = along & 3;
    /* The boundary this pixel belongs to, expressed as the position of q0. */
    const int b = (m < 2) ? (along - m) : (along + 4 - m);

    const float centre = lx_read(source, stride, w, h, x, y);
    if (b < 3 || b + 2 >= limit) {
        destination[y * stride + x] = lx_q8(centre);
        return;
    }

    /* Six samples straddling the boundary, scaled to the 0-255 the tables use. */
    float v[6];
    for (int k = 0; k < 6; ++k) {
        const int c = b - 3 + k;
        v[k] = vertical ? lx_read(source, stride, w, h, c, y) * 255.0f
                        : lx_read(source, stride, w, h, x, c) * 255.0f;
    }
    const float p2 = v[0], p1 = v[1], p0 = v[2], q0 = v[3], q1 = v[4], q2 = v[5];

    float out = centre * 255.0f;
    if (fabs(p0 - q0) < alpha && fabs(p1 - p0) < beta && fabs(q1 - q0) < beta) {
        const float midpoint = floor((p0 + q0 + 1.0f) * 0.5f);
        float tc = tc0;
        float p1n = p1, q1n = q1;
        if (fabs(p2 - p0) < beta) {
            p1n = p1 + clamp(floor((p2 + midpoint - 2.0f * p1) * 0.5f), -tc0, tc0);
            tc += 1.0f;
        }
        if (fabs(q2 - q0) < beta) {
            q1n = q1 + clamp(floor((q2 + midpoint - 2.0f * q1) * 0.5f), -tc0, tc0);
            tc += 1.0f;
        }
        const float delta = clamp(floor(((q0 - p0) * 4.0f + (p1 - q1) + 4.0f) / 8.0f), -tc, tc);
        if (along == b)          { out = q0 - delta; }
        else if (along == b - 1) { out = p0 + delta; }
        else if (along == b + 1) { out = q1n; }
        else if (along == b - 2) { out = p1n; }
    }
    destination[y * stride + x] = lx_q8(clamp(out / 255.0f, 0.0f, 1.0f));
}
