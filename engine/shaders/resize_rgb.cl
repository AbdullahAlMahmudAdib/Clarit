/* resize_rgb — separable bilinear resize of planar CHW float RGB.
 * align_corners=false geometry, edge clamp; identical to the CPU reference
 * resizeRgbBilinear in engine/src/colour.cpp. Used for source->rung resize
 * in GPU colour domain. */
__kernel void resize_rgb(const __global float *src, __global float *dst,
                         int sw, int sh, int dw, int dh, int channels) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    const int c = get_global_id(2);
    if (x >= dw || y >= dh || c >= channels) return;

    float fx = ((float)x + 0.5f) * ((float)sw / (float)dw) - 0.5f;
    float fy = ((float)y + 0.5f) * ((float)sh / (float)dh) - 0.5f;
    fx = clamp(fx, 0.0f, (float)(sw - 1));
    fy = clamp(fy, 0.0f, (float)(sh - 1));
    const int x0 = (int)floor(fx), y0 = (int)floor(fy);
    const int x1 = min(x0 + 1, sw - 1), y1 = min(y0 + 1, sh - 1);
    const float tx = fx - (float)x0, ty = fy - (float)y0;

    const __global float *s = src + (size_t)c * sw * sh;
    const float top = mix(s[y0 * sw + x0], s[y0 * sw + x1], tx);
    const float bot = mix(s[y1 * sw + x0], s[y1 * sw + x1], tx);
    dst[((size_t)c * dh + y) * dw + x] = mix(top, bot, ty);
}
