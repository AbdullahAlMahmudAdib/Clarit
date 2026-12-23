/* taa_luma — translation of Metal kernel taa_luma
 * (upstream Lucid/Metal/DetailEnhancer.swift:782).
 *
 * Motion-reprojected temporal accumulation with neighbourhood clipping.
 * Metal samples history (r16Float) and rawHistory (r8Unorm) with a
 * pixel-centre linear sampler; here both are float buffers sampled with
 * the identical bilinear rule (pixel-centre coordinates, clamp-to-edge).
 * DEVIATION (recorded): history storage is FP32 instead of Metal FP16;
 * accumulation rounding therefore differs slightly from Metal. Shipping
 * defaults: feedbackMax = Tuning.taaFeedback (0.50), feedbackMin =
 * max(0, feedbackMax-0.05), gamma 1.25, valid = historyValid, motion =
 * stageMotion. History reset policy lives host-side (see inventory). */
#include "plane.h"

static inline float lx_bilinear(const __global float *p, int w, int h, float px, float py) {
    /* px,py in pixel-centre coordinates: texel centres at integer+0.5. */
    float fx = clamp(px - 0.5f, 0.0f, (float)(w - 1));
    float fy = clamp(py - 0.5f, 0.0f, (float)(h - 1));
    const int x0 = (int)floor(fx);
    const int y0 = (int)floor(fy);
    const int x1 = min(x0 + 1, w - 1);
    const int y1 = min(y0 + 1, h - 1);
    const float tx = fx - (float)x0;
    const float ty = fy - (float)y0;
    const float top = mix(p[y0 * w + x0], p[y0 * w + x1], tx);
    const float bot = mix(p[y1 * w + x0], p[y1 * w + x1], tx);
    return mix(top, bot, ty);
}

__kernel void taa_luma(const __global uchar *source,
                       const __global float *history,
                       __global uchar *destination,
                       __global float *historyOut,
                       const __global float4 *motionField,
                       const __global float *rawHistory,
                       const __global uchar *rawCurrent,
                       int w, int h, int stride, int fieldW,
                       float feedbackMin, float feedbackMax, float gamma,
                       float valid, float motion) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;

    const float centre = lx_read(source, stride, w, h, x, y);
    if (valid < 0.5f) {
        destination[y * stride + x] = lx_q8(centre);
        historyOut[y * w + x] = centre;
        return;
    }

    float m1 = 0.0f, m2 = 0.0f;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const float v = lx_read(source, stride, w, h, x + dx, y + dy);
            m1 += v;
            m2 += v * v;
        }
    }
    const float mean = m1 / 9.0f;
    const float sigma = sqrt(max(m2 / 9.0f - mean * mean, 0.0f));
    const float lo = mean - gamma * sigma;
    const float hi = mean + gamma * sigma;

    const float4 motionv = motionField[(y / 8) * fieldW + (x / 8)];
    const float2 at = (float2)((float)x + 0.5f, (float)y + 0.5f) +
                      ((motion > 0.5f) ? (float2)(motionv.x, motionv.y) : (float2)(0.0f, 0.0f));
    const float previous = lx_bilinear(history, w, h, at.x, at.y);
    const float rawDifference = fabs(lx_read(rawCurrent, stride, w, h, x, y) -
                                     lx_bilinear(rawHistory, w, h, at.x, at.y));
    const int inBounds = (at.x >= 0.5f && at.y >= 0.5f &&
                          at.x <= (float)w - 0.5f && at.y <= (float)h - 0.5f);
    const float confidence = (motion > 0.5f)
        ? (inBounds ? motionv.z * (1.0f - smoothstep(8.0f / 255.0f, 24.0f / 255.0f, rawDifference)) : 0.0f)
        : 1.0f;
    const float clipped = clamp(previous, min(lo, centre), max(hi, centre));

    const float difference = fabs(centre - clipped) / max(max(centre, clipped), 0.2f);
    const float keep = mix(feedbackMin, feedbackMax,
                           (1.0f - difference) * (1.0f - difference));
    const float result = mix(centre, clipped, keep * confidence);

    destination[y * stride + x] = lx_q8(result);
    historyOut[y * w + x] = result;
}
