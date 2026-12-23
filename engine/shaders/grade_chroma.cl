/* grade_chroma — translation of Metal kernel grade_chroma
 * (upstream Lucid/Metal/DetailEnhancer.swift:408).
 *
 * Colour lives in the second plane as two channels centred on neutral; a
 * straight saturation push away from centre. Only used when the Oklab
 * perceptual stage is off (stageOklab=0) and saturation != 1; otherwise
 * oklab_chroma + apply_luma_gain handle saturation.
 *
 * Interleaved NV12 chroma plane: channels=2 (Cb,Cr pairs), stride bytes per
 * row. Saturation = 1.0 leaves the plane unchanged (host skips the pass). */
#include "plane.h"

__kernel void grade_chroma(const __global uchar *source, __global uchar *destination,
                           int w, int h, int stride, float saturation) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;

    const float c0 = (float)source[y * stride + x * 2 + 0] * (1.0f / 255.0f);
    const float c1 = (float)source[y * stride + x * 2 + 1] * (1.0f / 255.0f);
    const float g0 = clamp(0.5f + (c0 - 0.5f) * saturation, 0.0f, 1.0f);
    const float g1 = clamp(0.5f + (c1 - 0.5f) * saturation, 0.0f, 1.0f);
    destination[y * stride + x * 2 + 0] = lx_q8(g0);
    destination[y * stride + x * 2 + 1] = lx_q8(g1);
}
