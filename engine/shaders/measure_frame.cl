/* measure_frame — translation of Metal kernel measure_frame
 * (upstream Lucid/Metal/DetailEnhancer.swift:963).
 *
 * Frame analysis consumed by adaptive deblocking (deblock_luma) and the
 * grain scaler (grade_luma). One sample per 4x4 tile; a second-difference
 * across the sample column/row measures a step on the transform grid
 * (x%8==0 or y%8==0) against the same measurement off the grid.
 *
 * stats[0] = sum of on-grid  second differences (uint(step * 8192))
 * stats[1] = sum of off-grid second differences
 * stats[2] = number of on-grid samples
 * stats[3] = number of off-grid samples
 * The host zeroes the 4-word buffer before each dispatch (upstream blit
 * fill). The kernel is dispatched over ((w+3)/4, (h+3)/4) threads. */
#include "plane.h"

__kernel void measure_frame(const __global uchar *source, __global uint *stats,
                            int w, int h, int stride) {
    const int x = get_global_id(0) * 4;
    const int y = get_global_id(1) * 4;
    if (x < 2 || y < 2 || x >= w - 2 || y >= h - 2) return;

    const float left = lx_read(source, stride, w, h, x - 1, y);
    const float here = lx_read(source, stride, w, h, x, y);
    const float right = lx_read(source, stride, w, h, x + 1, y);
    const float step = fabs(2.0f * here - left - right);

    const int onGrid = ((x % 8) == 0) || ((y % 8) == 0);
    atomic_add(&stats[onGrid ? 0 : 1], (uint)(step * 8192.0f));
    atomic_add(&stats[onGrid ? 2 : 3], 1u);
}
