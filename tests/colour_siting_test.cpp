// G14 reference regression: Linux centre chroma resampling must match
// upstream TiledVideoToolboxUpscaler.prepareSource / shiftChromaToCenter
// (Lucid/Metal/TiledVideoToolboxUpscaler.swift) byte-for-byte.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "colour.hpp"

using namespace lucid;

namespace {

int failures = 0;
int checks = 0;

void expect(bool ok, const std::string &label) {
    ++checks;
    if (!ok) {
        ++failures;
        std::cout << "FAIL " << label << "\n";
    } else {
        std::cout << "PASS " << label << "\n";
    }
}

// Transcription of upstream Swift shiftChromaToCenter (NV12 plane 1).
std::vector<uint8_t> upstreamShift(const std::vector<uint8_t> &src, int w, int h) {
    const int cw = (w + 1) / 2;
    const int chh = (h + 1) / 2;
    const int stride = cw * 2;
    const int bytesPerPixel = 2;
    std::vector<uint8_t> dst(static_cast<size_t>(stride) * chh, 0);
    for (int y = 0; y < chh; ++y) {
        const float fy = std::min(static_cast<float>(chh - 1), static_cast<float>(y));
        const int y0 = static_cast<int>(fy);
        const int y1 = std::min(chh - 1, y0 + 1);
        const float wy = fy - static_cast<float>(y0);
        for (int x = 0; x < cw; ++x) {
            const float fx = std::min(static_cast<float>(cw - 1), static_cast<float>(x) + 0.25f);
            const int x0 = static_cast<int>(fx);
            const int x1 = std::min(cw - 1, x0 + 1);
            const float wx = fx - static_cast<float>(x0);
            for (int c = 0; c < bytesPerPixel; ++c) {
                const float p00 = static_cast<float>(src[static_cast<size_t>(y0) * stride + x0 * bytesPerPixel + c]);
                const float p10 = static_cast<float>(src[static_cast<size_t>(y0) * stride + x1 * bytesPerPixel + c]);
                const float p01 = static_cast<float>(src[static_cast<size_t>(y1) * stride + x0 * bytesPerPixel + c]);
                const float p11 = static_cast<float>(src[static_cast<size_t>(y1) * stride + x1 * bytesPerPixel + c]);
                const float value = p00 * (1.0f - wx) * (1.0f - wy) + p10 * wx * (1.0f - wy) +
                                    p01 * (1.0f - wx) * wy + p11 * wx * wy;
                dst[static_cast<size_t>(y) * stride + x * bytesPerPixel + c] =
                    static_cast<uint8_t>(std::clamp<long>(std::lround(value), 0L, 255L));
            }
        }
    }
    return dst;
}

NV12Frame makeFrame(int w, int h) {
    NV12Frame f;
    f.w = w;
    f.h = h;
    const int cw = (w + 1) / 2;
    const int chh = (h + 1) / 2;
    f.y.assign(static_cast<size_t>(w) * h, 128);
    f.uv.resize(static_cast<size_t>(cw) * chh * 2);
    for (size_t i = 0; i < f.uv.size(); ++i)
        f.uv[i] = static_cast<uint8_t>((i * 73 + 19) % 256);
    return f;
}

void testMatchesReference(int w, int h, const std::string &label) {
    NV12Frame frame = makeFrame(w, h);
    const std::vector<uint8_t> expected = upstreamShift(frame.uv, w, h);
    const std::vector<uint8_t> original = frame.uv;
    const std::vector<uint8_t> yBefore = frame.y;
    shiftChromaToCenter(frame);
    expect(frame.uv == expected, label + " chroma bytes match upstream");
    expect(frame.y == yBefore, label + " luma untouched");
    expect(frame.w == w && frame.h == h, label + " dimensions preserved");
    if (w >= 4) {
        // Centre siting must physically change high-frequency chroma.
        expect(frame.uv != original, label + " resample changes chroma data");
    }
}

void testEdgeCases() {
    {
        // Last chroma column clamps (x + 0.25 clamps to width - 1).
        NV12Frame frame = makeFrame(8, 2);
        frame.uv = {10, 20, 40, 60, 80, 100, 200, 240};
        shiftChromaToCenter(frame);
        expect(frame.uv == std::vector<uint8_t>{18, 30, 50, 70, 110, 135, 200, 240},
               "8x2 explicit rounded interpolation and right-edge clamp");
    }
    {
        // 1x1 chroma: every sample maps to itself with no out-of-range read.
        NV12Frame frame = makeFrame(1, 1);
        frame.uv = {77, 199};
        const std::vector<uint8_t> original = frame.uv;
        shiftChromaToCenter(frame);
        expect(frame.uv == original, "1x1 single chroma sample unchanged");
    }
    {
        // Short/bogus UV buffer is rejected without mutation.
        NV12Frame frame = makeFrame(7, 5);
        frame.uv.resize(3);
        const std::vector<uint8_t> original = frame.uv;
        shiftChromaToCenter(frame);
        expect(frame.uv == original, "truncated chroma plane left untouched");
    }
    {
        // All intensity levels round-trip at right edge and interior.
        NV12Frame frame = makeFrame(16, 4);
        for (size_t i = 0; i < frame.uv.size(); ++i) frame.uv[i] = static_cast<uint8_t>(i % 256);
        const std::vector<uint8_t> expected = upstreamShift(frame.uv, 16, 4);
        shiftChromaToCenter(frame);
        expect(frame.uv == expected, "full 0..255 byte range matches upstream reference");
    }
}

}  // namespace

int main() {
    testMatchesReference(8, 4, "8x4");
    testMatchesReference(7, 5, "7x5 odd dimensions");
    testMatchesReference(9, 3, "9x3 odd width");
    testMatchesReference(2, 2, "2x2 minimum common");
    testEdgeCases();
    std::cout << "colour siting regression: " << (checks - failures) << "/" << checks << " checks PASS\n";
    return failures == 0 ? 0 : 1;
}
