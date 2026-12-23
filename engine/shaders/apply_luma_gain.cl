/* apply_luma_gain — translation of Metal kernel apply_luma_gain
 * (upstream Lucid/Metal/DetailEnhancer.swift:934).
 *
 * Applies the half-resolution luma correction from oklab_chroma,
 * bilinearly interpolated (pixel-centre rule) so the perceptual saturation
 * keeps lightness where it was. Input: graded luma (uchar full res),
 * gainMap (float, chroma res, gw x gh). Output: destination (uchar full
 * res). Operates in video range 16..235 like grade_luma.
 *
 * Metal writes to a scratch texture then blit-copies back to currentLuma
 * because a kernel cannot read and write one texture; OpenCL runs one pass
 * reading `source` and writing `destination` (host uses two buffers). */
#include "plane.h"

__kernel void apply_luma_gain(const __global uchar *source,
                              const __global float *gainMap,
                              __global uchar *destination,
                              int w, int h, int stride,
                              int gw, int gh) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;

    const float fx = ((float)x + 0.5f) * 0.5f - 0.5f;
    const float fy = ((float)y + 0.5f) * 0.5f - 0.5f;
    const int x0 = clamp((int)floor(fx), 0, gw - 1);
    const int y0 = clamp((int)floor(fy), 0, gh - 1);
    const int x1 = min(x0 + 1, gw - 1);
    const int y1 = min(y0 + 1, gh - 1);
    const float tx = clamp(fx - (float)x0, 0.0f, 1.0f);
    const float ty = clamp(fy - (float)y0, 0.0f, 1.0f);
    const float g00 = gainMap[y0 * gw + x0], g10 = gainMap[y0 * gw + x1];
    const float g01 = gainMap[y1 * gw + x0], g11 = gainMap[y1 * gw + x1];
    const float g = mix(mix(g00, g10, tx), mix(g01, g11, tx), ty);

    const float lo = 16.0f / 255.0f, range = 219.0f / 255.0f;
    const float yv = (lx_read(source, stride, w, h, x, y) - lo) / range;
    destination[y * stride + x] = lx_q8(clamp(yv * g * range + lo, lo, lo + range));
}
