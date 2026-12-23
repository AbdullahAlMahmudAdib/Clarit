/* deblock_luma — translation of Metal kernel deblock_luma
 * (upstream Lucid/Metal/DetailEnhancer.swift:276).
 *
 * Source-resolution bilateral deblocker + optional presharpen + gated
 * temporal blend. Adaptive strength scales `range` by the on-grid vs
 * off-grid second-difference excess measured by measure_frame
 * (stats[0..3], uint accumulators). Radius is the source pixel span
 * (preprocessRadius, 1 for the learned 2x stage).
 *
 * History buffers are FP32 in this port (Metal: r16Float); recorded
 * deviation. historyIn is read only when temporal > 0 (host passes 0 on
 * the first frame / after a reset), historyOut is always written so the
 * next frame can use it. */
#include "plane.h"

__kernel void deblock_luma(const __global uchar *source,
                           const __global float *history,
                           __global uchar *destination,
                           __global float *historyOut,
                           int w, int h, int stride,
                           float presharpen, float adaptive, int radius,
                           float range, float spatial, float temporal,
                           float motionLow, float motionHigh,
                           const __global uint *stats) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;

    float damage = 1.0f;
    if (adaptive > 0.0f && stats[2] > 0u && stats[3] > 0u) {
        const float onGrid = (float)stats[0] / (float)stats[2];
        const float offGrid = (float)stats[1] / (float)stats[3];
        const float excess = (onGrid - offGrid) / max(offGrid, 1.0f);
        damage = mix(1.0f, clamp(excess * 6.0f, 0.0f, 2.0f), adaptive);
    }

    const float center = lx_read(source, stride, w, h, x, y);
    const int step = max(radius, 1);
    float spatialResult = center;
    const float rng = range * damage;
    if (rng > 0.0f) {
        const float rangeK = -0.5f / max(rng * rng, 1e-6f);
        const float spatialK = -0.5f / max(spatial * spatial, 1e-6f);
        float sum = 0.0f, weight = 0.0f;
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                const int cx = lx_clampi(x + dx * step, 0, w - 1);
                const int cy = lx_clampi(y + dy * step, 0, h - 1);
                const float v = lx_read(source, stride, w, h, cx, cy);
                const float d = v - center;
                const float wt = exp(d * d * rangeK + (float)(dx * dx + dy * dy) * spatialK);
                sum += v * wt;
                weight += wt;
            }
        }
        spatialResult = sum / weight;
    }

    if (presharpen > 0.0f) {
        const int xm = max(x - 1, 0), xp = min(x + 1, w - 1);
        const int ym = max(y - 1, 0), yp = min(y + 1, h - 1);
        const float n0 = lx_read(source, stride, w, h, xm, ym);
        const float n1 = lx_read(source, stride, w, h, x, ym);
        const float n2 = lx_read(source, stride, w, h, xp, ym);
        const float n3 = lx_read(source, stride, w, h, xm, y);
        const float n5 = lx_read(source, stride, w, h, xp, y);
        const float n6 = lx_read(source, stride, w, h, xm, yp);
        const float n7 = lx_read(source, stride, w, h, x, yp);
        const float n8 = lx_read(source, stride, w, h, xp, yp);
        const float blur = (n0 + 2.0f * n1 + n2 + 2.0f * n3 + 4.0f * spatialResult +
                            2.0f * n5 + n6 + 2.0f * n7 + n8) / 16.0f;
        const float lo = min(min(min(n0, n1), min(n2, n3)), min(min(n5, n6), min(n7, n8)));
        const float hi = max(max(max(n0, n1), max(n2, n3)), max(max(n5, n6), max(n7, n8)));
        spatialResult = clamp(spatialResult + presharpen * (spatialResult - blur), lo, hi);
    }

    float result = spatialResult;
    if (temporal > 0.0f) {
        const float previous = history[y * w + x];
        const float motion = smoothstep(motionLow, motionHigh, fabs(spatialResult - previous));
        result = mix(spatialResult, previous, temporal * (1.0f - motion));
    }
    destination[y * stride + x] = lx_q8(result);
    historyOut[y * w + x] = result;
}
