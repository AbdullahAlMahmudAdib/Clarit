/* oklab_chroma — translation of Metal kernel oklab_chroma
 * (upstream Lucid/Metal/DetailEnhancer.swift:877).
 *
 * Perceptual saturation: scale CbCr's chroma in Oklab (lightness and hue
 * stay put) instead of at fixed Y'. Runs on the chroma plane (a quarter of
 * pixels) and emits the implied luma correction separately so the
 * full-resolution plane only has to be multiplied (apply_luma_gain).
 *
 * Inputs: chroma plane (interleaved UV, chroma resolution), graded luma
 * plane (uchar, full resolution), outputs: graded chroma plane (interleaved)
 * and a luma gain map (float, chroma resolution).
 * Params: saturation, skinProtect (0 disables, 1 fully damps the boost on
 * skin hues). Matrices are Ottosson's sRGB<->linear<->Oklab constants.
 * Host passes saturation != 1 && stageOklab; at saturation == 1 the plane
 * is copied unchanged. */
#include "plane.h"

static inline float lx_srgb_to_lin(float c) {
    return (c > 0.04045f) ? pow(max((c + 0.055f) / 1.055f, 0.0f), 2.4f) : c / 12.92f;
}
static inline float lx_lin_to_srgb(float c) {
    return (c > 0.0031308f) ? 1.055f * pow(max(c, 0.0f), 1.0f / 2.4f) - 0.055f : c * 12.92f;
}

__kernel void oklab_chroma(const __global uchar *chroma,
                           const __global uchar *luma,
                           __global uchar *destination,
                           __global float *lumaGain,
                           int cw, int ch, int cstride,
                           int lumaW, int lumaH,
                           float saturation, float skinProtect) {
    const int x = get_global_id(0);
    const int y = get_global_id(1);
    if (x >= cw || y >= ch) return;

    const float cb0 = (float)chroma[y * cstride + x * 2 + 0] * (1.0f / 255.0f);
    const float cr0 = (float)chroma[y * cstride + x * 2 + 1] * (1.0f / 255.0f);

    /* One chroma sample covers a 2x2 luma block. */
    float yy = 0.0f;
    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            const int lx = min(x * 2 + dx, lumaW - 1);
            const int ly = min(y * 2 + dy, lumaH - 1);
            yy += (float)luma[ly * lumaW + lx] * (1.0f / 255.0f);
        }
    }
    yy *= 0.25f;

    const float Y = clamp((yy * 255.0f - 16.0f) / 219.0f, 0.0f, 1.0f);
    const float Cb = (cb0 * 255.0f - 128.0f) / 224.0f;
    const float Cr = (cr0 * 255.0f - 128.0f) / 224.0f;

    const float3 gamma = clamp((float3)(Y + 1.5748f * Cr,
                                        Y - 0.1873f * Cb - 0.4681f * Cr,
                                        Y + 1.8556f * Cb), 0.0f, 1.0f);

    /* sRGB -> linear -> Oklab (Ottosson) */
    const float3 lin = (float3)(lx_srgb_to_lin(gamma.x), lx_srgb_to_lin(gamma.y), lx_srgb_to_lin(gamma.z));
    const float l = 0.4122214708f * lin.x + 0.5363325363f * lin.y + 0.0514459929f * lin.z;
    const float m = 0.2119034982f * lin.x + 0.6806995451f * lin.y + 0.1073969566f * lin.z;
    const float s = 0.0883024619f * lin.x + 0.2817188376f * lin.y + 0.6299787005f * lin.z;
    const float third = 1.0f / 3.0f;
    const float l_ = pow(max(l, 0.0f), third);
    const float m_ = pow(max(m, 0.0f), third);
    const float s_ = pow(max(s, 0.0f), third);
    float3 lab = (float3)(0.2104542553f * l_ + 0.7936177850f * m_ - 0.0040720468f * s_,
                          1.9779984951f * l_ - 2.4285922050f * m_ + 0.4505937099f * s_,
                          0.0259040371f * l_ + 0.7827717662f * m_ - 0.8086757660f * s_);

    float k = saturation;
    if (skinProtect > 0.0f) {
        /* Skin sits on a narrow hue band and should not take the full boost,
         * or faces go orange before anything else has visibly gained. */
        const float chromaMag = sqrt(lab.y * lab.y + lab.z * lab.z);
        const float hue = atan2(lab.z, lab.y) * 57.29578f;
        float d = fabs(hue - 45.0f);
        if (d > 180.0f) d = 360.0f - d;
        float protect = lx_smoothstep(40.0f, 15.0f, d);
        protect *= lx_smoothstep(0.14f, 0.06f, chromaMag);
        protect *= lx_smoothstep(0.25f, 0.40f, lab.x) * lx_smoothstep(0.98f, 0.85f, lab.x);
        protect *= skinProtect;
        k = mix(k, 1.0f + (k - 1.0f) * 0.35f, protect);
    }
    lab.y *= k;
    lab.z *= k;

    /* Oklab -> linear -> sRGB */
    const float la = lab.x + 0.3963377774f * lab.y + 0.2158037573f * lab.z;
    const float ma = lab.x - 0.1055613458f * lab.y - 0.0638541728f * lab.z;
    const float sa = lab.x - 0.0894841775f * lab.y - 1.2914855480f * lab.z;
    const float l3 = la * la * la, m3 = ma * ma * ma, s3 = sa * sa * sa;
    const float3 linOut = (float3)(+4.0767416621f * l3 - 3.3077115913f * m3 + 0.2309699292f * s3,
                                   -1.2684380046f * l3 + 2.6097574011f * m3 - 0.3413193965f * s3,
                                   -0.0041960863f * l3 - 0.7034186147f * m3 + 1.7076147010f * s3);
    const float3 linClamped = clamp(linOut, 0.0f, 1.0f);
    const float3 outGamma = clamp((float3)(lx_lin_to_srgb(linClamped.x),
                                           lx_lin_to_srgb(linClamped.y),
                                           lx_lin_to_srgb(linClamped.z)), 0.0f, 1.0f);
    const float Yn = 0.2126f * outGamma.x + 0.7152f * outGamma.y + 0.0722f * outGamma.z;
    const float Cbn = (outGamma.z - Yn) / 1.8556f;
    const float Crn = (outGamma.x - Yn) / 1.5748f;

    destination[y * cstride + x * 2 + 0] = lx_q8(clamp(Cbn * 224.0f / 255.0f + 128.0f / 255.0f, 0.0f, 1.0f));
    destination[y * cstride + x * 2 + 1] = lx_q8(clamp(Crn * 224.0f / 255.0f + 128.0f / 255.0f, 0.0f, 1.0f));
    /* The luma the perceptual move implies, relative to what is already there. */
    lumaGain[y * cw + x] = (Y > 1e-3f) ? clamp(Yn / Y, 0.5f, 2.0f) : 1.0f;
}
