/* pre_unshuffle — split NV12->RGB float CHW into the model's pixel-unshuffle
 * (PixelUnshuffle(2)) input [1,12,h/2,w/2] while writing the original RGB CHW
 * [1,3,h,w] used by the baseline bilinear branch. Every value is the exact
 * nv12_to_rgb output moved to its PixelUnshuffle position: no arithmetic and
 * no resampling change.
 *
 * The ONNX unshuffle is reshape [N,C,H,W] -> [N,C,H/2,2,W/2,2] ->
 * transpose (0,1,3,5,2,4) -> [N,C,2,2,H/2,W/2] -> reshape [N,4C,H/2,W/2].
 * Therefore for output channel c' = ((c * 2 + dy) * 2 + dx) and spatial
 * (y/2, x/2), the value is source channel c at (y, x). */
#include "plane.h"

__kernel void pre_unshuffle(const __global uchar *ySrc, const __global uchar *uvSrc,
                            __global float *rgbDst, __global float *preDst,
                            int w, int h, int yStride, int uvStride) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;

    const float yl = (lx_read(ySrc, yStride, w, h, x, y) * 255.0f - 16.0f) / 219.0f;
    const int cx = x / 2, cy = y / 2;
    const float cb = ((float)uvSrc[cy * uvStride + cx * 2 + 0] - 128.0f) / 224.0f;
    const float cr = ((float)uvSrc[cy * uvStride + cx * 2 + 1] - 128.0f) / 224.0f;

    const float kr = 0.2126f, kb = 0.0722f, kg = 1.0f - kr - kb;
    const float b = yl + cb * 2.0f * (1.0f - kb);
    const float r = yl + cr * 2.0f * (1.0f - kr);
    const float g = (yl - kr * r - kb * b) / kg;

    const size_t plane = (size_t)w * h;
    const size_t idx = (size_t)y * w + x;
    const float rv = clamp(r, 0.0f, 1.0f);
    const float gv = clamp(g, 0.0f, 1.0f);
    const float bv = clamp(b, 0.0f, 1.0f);
    rgbDst[idx] = rv;
    rgbDst[plane + idx] = gv;
    rgbDst[2 * plane + idx] = bv;

    const int hw = (w + 1) / 2, hh = (h + 1) / 2;
    const size_t pp = (size_t)hw * hh;
    const size_t pi = (size_t)(y / 2) * hw + (x / 2);
    const int dy = y & 1, dx = x & 1;
    const size_t base = (size_t)(dy * 2 + dx) * pp + pi;
    preDst[0 * 4 * pp + base] = rv;
    preDst[1 * 4 * pp + base] = gv;
    preDst[2 * 4 * pp + base] = bv;
}
