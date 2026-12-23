/* detail_enhance_luma — translation of Metal kernel detail_enhance_luma
 * (upstream Lucid/Metal/DetailEnhancer.swift:141).
 *
 * Contrast-adaptive sharpening (CAS-style lobe) + fine/micro/mid band
 * rebalancing, clamped to the neighbourhood range (no ringing).
 * Host computes gain normalisation and lobe clamping exactly as upstream
 * process(): scale = gainNormalisation(radius, referenceRadius) clamped
 * [0.25, 2.0] applied to sharpness/fine/mid (not micro); lobe =
 * clamp(lobeScale*referenceRadius/radius, 0.12, 1.0) passed here as
 * lobeScale. Shipping (learned 2x, Standard): radius 2, referenceRadius 4,
 * scale 1.5, lobe 1.0, effective sharpness 1.125, fine/micro/mid/deblock 0,
 * flatThreshold 0.004, edgeThreshold 0.030. */
#include "plane.h"

__kernel void detail_enhance_luma(const __global uchar *source, __global uchar *destination,
                                  int w, int h, int stride,
                                  int radius, float sharpness, float fine, float micro,
                                  float lobeScale, float mid,
                                  float flatThreshold, float edgeThreshold, float deblock) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= w || y >= h) return;

    const int r = max(radius, 1);
    const int xm = max(x - r, 0), xp = min(x + r, w - 1);
    const int ym = max(y - r, 0), yp = min(y + r, h - 1);
    const int xm2 = max(x - 2 * r, 0), xp2 = min(x + 2 * r, w - 1);
    const int ym2 = max(y - 2 * r, 0), yp2 = min(y + 2 * r, h - 1);
    const int rl = clamp((int)round((float)r * lobeScale), 1, r);
    const int xml = max(x - rl, 0), xpl = min(x + rl, w - 1);
    const int yml = max(y - rl, 0), ypl = min(y + rl, h - 1);

    const float e = lx_read(source, stride, w, h, x, y);
    const float b = lx_read(source, stride, w, h, x, ym);
    const float d = lx_read(source, stride, w, h, xm, y);
    const float f = lx_read(source, stride, w, h, xp, y);
    const float hh = lx_read(source, stride, w, h, x, yp);
    const float a = lx_read(source, stride, w, h, xm, ym);
    const float c = lx_read(source, stride, w, h, xp, ym);
    const float g = lx_read(source, stride, w, h, xm, yp);
    const float i = lx_read(source, stride, w, h, xp, yp);

    const int x1m = max(x - 1, 0), x1p = min(x + 1, w - 1);
    const int y1m = max(y - 1, 0), y1p = min(y + 1, h - 1);
    const float a1 = lx_read(source, stride, w, h, x1m, y1m);
    const float b1 = lx_read(source, stride, w, h, x, y1m);
    const float c1 = lx_read(source, stride, w, h, x1p, y1m);
    const float d1 = lx_read(source, stride, w, h, x1m, y);
    const float f1 = lx_read(source, stride, w, h, x1p, y);
    const float g1 = lx_read(source, stride, w, h, x1m, y1p);
    const float h1 = lx_read(source, stride, w, h, x, y1p);
    const float i1 = lx_read(source, stride, w, h, x1p, y1p);

    const float a2 = lx_read(source, stride, w, h, xm2, ym2);
    const float b2 = lx_read(source, stride, w, h, x, ym2);
    const float c2 = lx_read(source, stride, w, h, xp2, ym2);
    const float d2 = lx_read(source, stride, w, h, xm2, y);
    const float f2 = lx_read(source, stride, w, h, xp2, y);
    const float g2 = lx_read(source, stride, w, h, xm2, yp2);
    const float h2 = lx_read(source, stride, w, h, x, yp2);
    const float i2 = lx_read(source, stride, w, h, xp2, yp2);

    const float mean = (a + b + c + d + e + f + g + hh + i) / 9.0f;
    const float meanSq = (a * a + b * b + c * c + d * d + e * e + f * f + g * g + hh * hh + i * i) / 9.0f;
    const float deviation = sqrt(max(meanSq - mean * mean, 0.0f));
    const float activation = smoothstep(flatThreshold, edgeThreshold, deviation);

    const float blur = (a + 2.0f * b + c + 2.0f * d + 4.0f * e + 2.0f * f + g + 2.0f * hh + i) / 16.0f;
    const float base = mix(mix(e, blur, deblock), e, activation);

    const float bl = lx_read(source, stride, w, h, x, yml);
    const float dl = lx_read(source, stride, w, h, xml, y);
    const float fl = lx_read(source, stride, w, h, xpl, y);
    const float hl = lx_read(source, stride, w, h, x, ypl);
    const float mn = min(min(min(bl, dl), min(fl, hl)), e);
    const float mx = max(max(max(bl, dl), max(fl, hl)), e);
    const float eps = 1.0e-4f;
    const float hitMin = mn / (4.0f * max(mx, eps));
    const float hitMax = (1.0f - mx) / max(4.0f * mn - 4.0f, -4.0f + eps);
    float lobe = max(-hitMin, hitMax);
    lobe = clamp(lobe, -0.1875f, 0.0f) * sharpness * activation;
    const float sharpened = (lobe * (bl + dl + fl + hl) + base) / (4.0f * lobe + 1.0f);

    const float blurWide = (a2 + 2.0f * b2 + c2 + 2.0f * d2 + 4.0f * e + 2.0f * f2 + g2 + 2.0f * h2 + i2) / 16.0f;
    const float blurTight = (a1 + 2.0f * b1 + c1 + 2.0f * d1 + 4.0f * e + 2.0f * f1 + g1 + 2.0f * h1 + i1) / 16.0f;
    const float fineBand = e - blur;
    const float midBand = blur - blurWide;
    const float microBand = e - blurTight;
    float enhanced = sharpened + activation * (fine * fineBand + micro * microBand + mid * midBand);

    const float lo1 = min(min(min(a1, b1), min(c1, d1)), min(min(f1, g1), min(h1, i1)));
    const float hi1 = max(max(max(a1, b1), max(c1, d1)), max(max(f1, g1), max(h1, i1)));
    const float lo = min(lo1,
                     min(min(min(min(min(a, b), min(c, d)), min(min(e, f), min(g, hh))), i),
                         min(min(min(a2, b2), min(c2, d2)), min(min(f2, g2), min(h2, i2)))));
    const float hi = max(hi1,
                     max(max(max(max(max(a, b), max(c, d)), max(max(e, f), max(g, hh))), i),
                         max(max(max(a2, b2), max(c2, d2)), max(max(f2, g2), max(h2, i2)))));
    enhanced = clamp(enhanced, lo, hi);

    destination[y * stride + x] = lx_q8(enhanced);
}
