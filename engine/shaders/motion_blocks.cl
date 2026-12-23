/* motion_blocks — translation of Metal kernel motion_blocks
 * (upstream Lucid/Metal/DetailEnhancer.swift:702).
 *
 * Bounded 8px-block correspondence between current source luma and previous
 * raw luma. Two-pass search (radius 8 step 2, then radius 1 step 1 around
 * the winner) with a displacement regulariser; stationary shortcut and
 * confidence rules replicate Metal exactly for policy in {0,1,2}
 * (shipping default 2 = full search, env LUCID_TAA_MOTION_POLICY upstream).
 * Output field: float4 (dx, dy, confidence, error) per 8x8 block,
 * fieldW = ceil(w/8), fieldH = ceil(h/8). */
#include "plane.h"

__kernel void motion_blocks(const __global uchar *source, const __global uchar *previous,
                            __global float4 *field,
                            int w, int h, int stride,
                            float valid, uint policy) {
    const int gx = get_global_id(0);
    const int gy = get_global_id(1);
    const int fw = (w + 7) / 8;
    if (gx >= fw || gy >= (h + 7) / 8) return;

    float4 outv;
    if (valid < 0.5f) {
        field[gy * fw + gx] = (float4)(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const int limx = w - 1, limy = h - 1;
    const int cx = min(gx * 8 + 4, limx);
    const int cy = min(gy * 8 + 4, limy);

    float stationaryError = 0.0f;
    float spatialVariation = 0.0f;
    for (int py = -4; py <= 4; py += 2) {
        for (int px = -4; px <= 4; px += 2) {
            const int ax = lx_clampi(cx + px, 0, limx);
            const int ay = lx_clampi(cy + py, 0, limy);
            const float sv = lx_read(source, stride, w, h, ax, ay);
            const float pv = lx_read(previous, stride, w, h, ax, ay);
            stationaryError += fabs(sv - pv);
            spatialVariation += fabs(sv - lx_read(source, stride, w, h, min(ax + 1, limx), ay));
            spatialVariation += fabs(sv - lx_read(source, stride, w, h, ax, min(ay + 1, limy)));
        }
    }
    stationaryError /= 25.0f;
    spatialVariation /= 50.0f;

    if (stationaryError <= 6.5f / 255.0f &&
        (policy == 0u || (policy == 2u && spatialVariation > 16.0f / 255.0f))) {
        field[gy * fw + gx] = (float4)(0.0f, 0.0f, 1.0f, stationaryError);
        return;
    }

    float best = 1.0e6f, error = 1.0f;
    int2 displacement = (int2)(0, 0);
    for (int pass = 0; pass < 2; ++pass) {
        const int2 origin = (pass == 0) ? (int2)(0, 0) : displacement;
        const int radius = (pass == 0) ? 8 : 1;
        const int step = (pass == 0) ? 2 : 1;
        for (int yy = -radius; yy <= radius; yy += step) {
            for (int xx = -radius; xx <= radius; xx += step) {
                const int2 delta = origin + (int2)(xx, yy);
                float cost = 0.0f;
                for (int py = -4; py <= 4; py += 2) {
                    for (int px = -4; px <= 4; px += 2) {
                        const int ax = lx_clampi(cx + px, 0, limx);
                        const int ay = lx_clampi(cy + py, 0, limy);
                        const int bx = lx_clampi(ax + delta.x, 0, limx);
                        const int by = lx_clampi(ay + delta.y, 0, limy);
                        cost += fabs(lx_read(source, stride, w, h, ax, ay) -
                                     lx_read(previous, stride, w, h, bx, by));
                    }
                }
                cost /= 25.0f;
                const float regularized = cost + 0.00015f * (float)(delta.x * delta.x + delta.y * delta.y);
                if (regularized < best) {
                    best = regularized;
                    error = cost;
                    displacement = delta;
                }
            }
        }
    }
    if (policy != 2u && stationaryError - error < 2.0f / 255.0f) {
        displacement = (int2)(0, 0);
        error = stationaryError;
    }
    const float confidence = (policy != 2u && stationaryError <= 6.5f / 255.0f)
        ? 1.0f
        : 1.0f - smoothstep(6.0f / 255.0f, 16.0f / 255.0f, error);
    outv = (float4)((float)displacement.x, (float)displacement.y, confidence, error);
    field[gy * fw + gx] = outv;
}
