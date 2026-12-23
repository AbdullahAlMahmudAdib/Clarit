/* grade_luma — translation of Metal kernel grade_luma
 * (upstream Lucid/Metal/DetailEnhancer.swift:349).
 *
 * Video-range tone grade: black/white point remap in normalised 709 luma,
 * smoothstep S-curve mixed by contrast, optional detail-scaled grain
 * (shipping grain = 0, so the grain branch is inert by default).
 * stats: uint4 frame statistics from measure_frame (stats[1]/stats[3]/8192
 * = mean off-grid second difference). hasStats=0 passes a zeroed buffer
 * equivalent. noisePhase: grainPhase>0 ? (frameIndex mod 64)*0.61803398875 : 0
 * (host-computed, as upstream). */
#include "plane.h"

__kernel void grade_luma(const __global uchar *source, __global uchar *destination,
                         int w, int h, int stride,
                         float blackPoint, float whitePoint, float contrast,
                         float grainStrength, float noisePhase,
                         const __global uint *stats, int hasStats) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;

    const float lo709 = 16.0f / 255.0f, range709 = 219.0f / 255.0f;
    float lum = (lx_read(source, stride, w, h, x, y) - lo709) / range709;
    const float span = max(whitePoint - blackPoint, 1e-3f);
    lum = clamp((lum - blackPoint) / span, 0.0f, 1.0f);
    const float sCurve = lum * lum * (3.0f - 2.0f * lum);
    lum = mix(lum, sCurve, clamp(contrast, 0.0f, 1.0f));

    float grain = max(grainStrength, 0.0f);
    if (grain > 0.0f && hasStats && stats[3] > 0u) {
        const float detail = (float)stats[1] / (float)stats[3] / 8192.0f;
        const float scale = clamp(detail / 0.02f, 0.25f, 1.0f);
        grain *= scale;
    }
    if (grain > 0.0f) {
        const float px = (float)x + noisePhase * 5.588238f;
        const float py = (float)y + noisePhase * 5.588238f;
        const float ign = lx_fract(52.9829189f * lx_fract(0.06711056f * px + 0.00583715f * py));
        lum = clamp(lum + (ign - 0.5f) * grain, 0.0f, 1.0f);
    }

    destination[y * stride + x] = lx_q8(clamp(lum * range709 + lo709, lo709, lo709 + range709));
}
