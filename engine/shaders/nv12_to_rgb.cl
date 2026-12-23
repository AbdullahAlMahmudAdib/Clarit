/* nv12_to_rgb — NV12 (video-range BT.709, normalised) -> RGB float CHW.
 * Documented conversion (docs/colour-and-resize.md), identical formulas to
 * the CPU reference in engine/src/colour.cpp nv12ToRgbFloat():
 *   Ylin = (Y-16)/219, Cb=(Cb-128)/224, Cr=(Cr-128)/224 (nearest chroma,
 *   left-sited), BT.709 inverse matrix, clamp [0,1]. Output is planar CHW
 *   float (the OpenVINO input layout), NOT quantised to 8-bit.
 * Buffers: ySrc (uchar, stride), uvSrc (uchar interleaved, stride=2*ceil(w/2)),
 * rgbDst (float, 3*w*h). */
#include "plane.h"

__kernel void nv12_to_rgb(const __global uchar *ySrc, const __global uchar *uvSrc,
                          __global float *rgbDst,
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
    rgbDst[idx] = clamp(r, 0.0f, 1.0f);
    rgbDst[plane + idx] = clamp(g, 0.0f, 1.0f);
    rgbDst[2 * plane + idx] = clamp(b, 0.0f, 1.0f);
}
