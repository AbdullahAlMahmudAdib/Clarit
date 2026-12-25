#include "colour.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <string>

namespace lucid {
namespace {

const std::set<std::string> kPrimaries = {"bt709", "bt470bg", "smpte170m", "bt2020", "smpte432"};
const std::set<std::string> kTransfers = {"bt709", "iec61966-2-1", "linear", "pq", "hlg"};
const std::set<std::string> kMatrices = {"bt709", "smpte170m", "bt2020-ncl"};

std::string upperCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

struct KrKb { double kr, kb; };
bool matrixCoeffs(const std::string &matrixName, KrKb &out) {
    if (matrixName == "bt709") { out = {0.2126, 0.0722}; return true; }
    if (matrixName == "smpte170m") { out = {0.299, 0.114}; return true; }
    if (matrixName == "bt2020-ncl") { out = {0.2627, 0.0593}; return true; }
    return false;
}

uint8_t quantize8(double v255) {
    long q = std::lrint(std::clamp(v255, 0.0, 255.0));
    return static_cast<uint8_t>(std::clamp(q, 0L, 255L));
}

// gamma-encoded YCbCr <-> RGB with BT coefficients, in [0,1] floats.
void ycbcrToRgb(double y, double cb, double cr, KrKb c, double &r, double &g, double &b) {
    const double kg = 1.0 - c.kr - c.kb;
    b = y + cb * 2.0 * (1.0 - c.kb);
    r = y + cr * 2.0 * (1.0 - c.kr);
    g = (y - c.kr * r - c.kb * b) / kg;
}
void rgbToYcbcr709(double r, double g, double b, double &y, double &cb, double &cr) {
    const double kr = 0.2126, kb = 0.0722, kg = 1.0 - kr - kb;
    y = kr * r + kg * g + kb * b;
    cb = (b - y) / (2.0 * (1.0 - kb));
    cr = (r - y) / (2.0 * (1.0 - kr));
}

}  // namespace

std::string VideoColorInfo::transferName() const {
    const std::string t = transfer.value_or("bt709");
    if (t == "smpte170m") return "bt709";
    if (t == "smpte2084") return "pq";
    if (t == "arib-std-b67") return "hlg";
    return t;
}
std::string VideoColorInfo::matrixName() const {
    const std::string m = matrix.value_or("bt709");
    if (m == "bt470bg") return "smpte170m";
    return m;
}
std::string VideoColorInfo::primariesName() const { return primaries.value_or("bt709"); }

bool VideoColorInfo::hasSupportedMetadata() const {
    if (!kPrimaries.count(primariesName())) return false;
    if (!kTransfers.count(transferName())) return false;
    const std::string m = matrixName();
    return m == "rgb" || kMatrices.count(m) > 0;
}

Json VideoColorInfo::toJson() const {
    Json j = Json::makeObject();
    if (primaries) j.set("primaries", Json::makeString(*primaries));
    if (transfer) j.set("transfer", Json::makeString(*transfer));
    if (matrix) j.set("matrix", Json::makeString(*matrix));
    if (fullRange) j.set("fullRange", Json::makeBool(*fullRange));
    return j;
}

std::optional<VideoColorInfo> VideoColorInfo::fromJson(const Json *j) {
    if (!j || !j->isObject()) return std::nullopt;
    VideoColorInfo c;
    if (const Json *v = j->find("primaries")) if (auto s = v->asString()) c.primaries = *s;
    if (const Json *v = j->find("transfer")) if (auto s = v->asString()) c.transfer = *s;
    if (const Json *v = j->find("matrix")) if (auto s = v->asString()) c.matrix = *s;
    if (const Json *v = j->find("fullRange")) if (auto b = v->asBool()) c.fullRange = *b;
    return c;
}

std::optional<DecodedFrameHeader> parseFrameHeader(const Json &j) {
    DecodedFrameHeader h;
    auto getS = [&](const char *k, std::string &out) {
        const Json *v = j.find(k);
        if (!v || !v->asString()) return false;
        out = *v->asString();
        return true;
    };
    auto getI = [&](const char *k, int64_t &out) {
        const Json *v = j.find(k);
        if (!v || !v->asNumber()) return false;
        out = static_cast<int64_t>(*v->asNumber());
        return true;
    };
    if (!getS("session", h.session)) return std::nullopt;
    int64_t w = 0, hh = 0;
    if (!getI("w", w) || !getI("h", hh)) return std::nullopt;
    h.w = static_cast<int>(w);
    h.h = static_cast<int>(hh);
    if (!getS("format", h.format)) return std::nullopt;
    const Json *planes = j.find("planes");
    if (!planes || !planes->isArray()) return std::nullopt;
    for (const auto &p : planes->arr) {
        PlaneInfo pi;
        const Json *o = p.find("offset"), *s = p.find("stride");
        if (!o || !o->asNumber() || !s || !s->asNumber()) return std::nullopt;
        pi.offset = static_cast<int64_t>(*o->asNumber());
        pi.stride = static_cast<int64_t>(*s->asNumber());
        h.planes.push_back(pi);
    }
    getI("seq", h.seq);
    if (const Json *v = j.find("ts")) if (auto n = v->asNumber()) h.ts = *n;
    if (const Json *v = j.find("captureTime")) if (auto n = v->asNumber()) h.captureTime = *n;
    h.colorSpace = VideoColorInfo::fromJson(j.find("colorSpace"));
    return h;
}

bool validLayout(const DecodedFrameHeader &hdr, size_t payloadCount) {
    if (hdr.w < 16 || hdr.h < 16 || hdr.w > 4096 || hdr.h > 2304) return false;
    if (!std::isfinite(hdr.ts) || hdr.ts < 0) return false;
    const int64_t cw = (hdr.w + 1) / 2, ch = (hdr.h + 1) / 2;
    std::vector<std::pair<int64_t, int64_t>> dims;
    const std::string fmt = upperCopy(hdr.format);
    if (fmt == "NV12") dims = {{hdr.w, hdr.h}, {cw * 2, ch}};
    else if (fmt == "I420" || fmt == "I420A") dims = {{hdr.w, hdr.h}, {cw, ch}, {cw, ch}};
    else if (fmt == "RGBA" || fmt == "RGBX" || fmt == "BGRA" || fmt == "BGRX") dims = {{static_cast<int64_t>(hdr.w) * 4, hdr.h}};
    else return false;
    if (hdr.planes.size() < dims.size()) return false;
    for (size_t i = 0; i < dims.size(); ++i) {
        const auto &plane = hdr.planes[i];
        const int64_t bytes = dims[i].first, rows = dims[i].second;
        if (plane.offset < 0 || plane.stride < bytes) return false;
        __int128 end = static_cast<__int128>(plane.offset) + static_cast<__int128>(rows - 1) * plane.stride;
        if (end < 0 || end > static_cast<__int128>(payloadCount)) return false;
        if (bytes > static_cast<int64_t>(payloadCount) - static_cast<int64_t>(end)) return false;
    }
    return true;
}

std::optional<NV12Frame> convertToNV12(const DecodedFrameHeader &hdr, const uint8_t *payload, size_t payloadLen) {
    if (!validLayout(hdr, payloadLen)) return std::nullopt;
    const VideoColorInfo src = hdr.colorSpace.value_or(VideoColorInfo::rec709());
    if (!src.supportsSDREnhancement()) return std::nullopt;

    const std::string fmt = upperCopy(hdr.format);
    const bool isYCbCr = (fmt == "NV12" || fmt == "I420" || fmt == "I420A");
    const bool fullRange = src.fullRange.value_or(!isYCbCr);

    NV12Frame out;
    out.w = hdr.w; out.h = hdr.h;
    out.ts = hdr.ts; out.seq = hdr.seq; out.captureTime = hdr.captureTime; out.session = hdr.session;
    const bool keepSrgb = src.transferName() == "iec61966-2-1";
    out.color = {"bt709", keepSrgb ? "iec61966-2-1" : "bt709", "bt709", false};

    const int w = hdr.w, h = hdr.h;
    const int uvRowBytes = 2 * ((w + 1) / 2), uvRows = (h + 1) / 2;
    out.y.resize(static_cast<size_t>(w) * h);
    out.uv.resize(static_cast<size_t>(uvRowBytes) * uvRows);

    // Fast path: already video-range BT.709 NV12 (upstream returns source as-is).
    if (fmt == "NV12" && !fullRange && src.matrixName() == "bt709" &&
        src.primariesName() == "bt709" && src.transferName() == "bt709") {
        const auto &p0 = hdr.planes[0];
        const auto &p1 = hdr.planes[1];
        for (int y = 0; y < h; ++y)
            std::memcpy(out.y.data() + static_cast<size_t>(y) * w,
                        payload + p0.offset + static_cast<size_t>(y) * p0.stride,
                        std::min<int64_t>(w, p0.stride));
        const int uvw = uvRowBytes, uvh = uvRows;
        for (int y = 0; y < uvh; ++y)
            std::memcpy(out.uv.data() + static_cast<size_t>(y) * uvw,
                        payload + p1.offset + static_cast<size_t>(y) * p1.stride,
                        std::min<int64_t>(uvw, p1.stride));
        return out;
    }

    // General path: decode each pixel to gamma-encoded RGB, re-encode BT.709 limited.
    KrKb coeffs{0.2126, 0.0722};
    if (isYCbCr && !matrixCoeffs(src.matrixName(), coeffs)) return std::nullopt;

    auto yAt = [&](int x, int y) -> double {
        const auto &p = hdr.planes[0];
        const uint8_t v = payload[p.offset + static_cast<size_t>(y) * p.stride + x];
        return fullRange ? v / 255.0 : (v - 16.0) / 219.0;
    };
    auto chromaAt = [&](int cx, int cy, double &cb, double &cr) {
        // cx,cy in chroma-sample coordinates; nearest (left-sited) sampling.
        if (fmt == "NV12") {
            const auto &p = hdr.planes[1];
            const uint8_t cbv = payload[p.offset + static_cast<size_t>(cy) * p.stride + cx * 2];
            const uint8_t crv = payload[p.offset + static_cast<size_t>(cy) * p.stride + cx * 2 + 1];
            if (fullRange) { cb = cbv / 255.0 - 0.5; cr = crv / 255.0 - 0.5; }
            else { cb = (cbv - 128.0) / 224.0; cr = (crv - 128.0) / 224.0; }
        } else {  // I420 / I420A planar chroma
            const auto &pcb = hdr.planes[1];
            const auto &pcr = hdr.planes[2];
            const uint8_t cbv = payload[pcb.offset + static_cast<size_t>(cy) * pcb.stride + cx];
            const uint8_t crv = payload[pcr.offset + static_cast<size_t>(cy) * pcr.stride + cx];
            if (fullRange) { cb = cbv / 255.0 - 0.5; cr = crv / 255.0 - 0.5; }
            else { cb = (cbv - 128.0) / 224.0; cr = (crv - 128.0) / 224.0; }
        }
    };
    auto rgbAt = [&](int x, int y, double &r, double &g, double &b) {
        if (isYCbCr) {
            double cb, cr;
            chromaAt(x / 2, y / 2, cb, cr);
            ycbcrToRgb(yAt(x, y), cb, cr, coeffs, r, g, b);
        } else {
            const auto &p = hdr.planes[0];
            const uint8_t *px = payload + p.offset + static_cast<size_t>(y) * p.stride + static_cast<size_t>(x) * 4;
            const bool swapRB = (fmt == "BGRA" || fmt == "BGRX");
            r = (swapRB ? px[2] : px[0]) / 255.0;
            g = px[1] / 255.0;
            b = (swapRB ? px[0] : px[2]) / 255.0;
        }
    };

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            double r, g, b;
            rgbAt(x, y, r, g, b);
            double yl, cb, cr;
            rgbToYcbcr709(r, g, b, yl, cb, cr);
            out.y[static_cast<size_t>(y) * w + x] = quantize8(16.0 + 219.0 * yl);
        }
    }
    const int cw = (w + 1) / 2, chh = (h + 1) / 2;
    for (int y = 0; y < chh; ++y) {
        for (int x = 0; x < cw; ++x) {
            double sr = 0, sg = 0, sb = 0;
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    double r, g, b;
                    rgbAt(std::min(2 * x + dx, w - 1), std::min(2 * y + dy, h - 1), r, g, b);
                    sr += r; sg += g; sb += b;
                }
            double yl, cb, cr;
            rgbToYcbcr709(sr / 4, sg / 4, sb / 4, yl, cb, cr);
            uint8_t *dst = out.uv.data() + (static_cast<size_t>(y) * cw + x) * 2;
            dst[0] = quantize8(128.0 + 224.0 * cb);
            dst[1] = quantize8(128.0 + 224.0 * cr);
        }
    }
    return out;
}

void shiftChromaToCenter(NV12Frame &frame) {
    const int w = frame.w, h = frame.h;
    if (w <= 0 || h <= 0) return;
    const int cw = (w + 1) / 2, chh = (h + 1) / 2;
    const size_t rowBytes = static_cast<size_t>(cw) * 2;
    if (frame.uv.size() < rowBytes * static_cast<size_t>(chh)) return;
    std::vector<uint8_t> dst(rowBytes * static_cast<size_t>(chh));
    for (int y = 0; y < chh; ++y) {
        const uint8_t *src = frame.uv.data() + static_cast<size_t>(y) * rowBytes;
        uint8_t *out = dst.data() + static_cast<size_t>(y) * rowBytes;
        for (int x = 0; x < cw; ++x) {
            // Upstream Swift shiftChromaToCenter: fy == y so wy == 0.
            const float fx = std::min(static_cast<float>(cw - 1), static_cast<float>(x) + 0.25f);
            const int x0 = static_cast<int>(fx);
            const int x1 = std::min(cw - 1, x0 + 1);
            const float wx = fx - static_cast<float>(x0);
            for (int c = 0; c < 2; ++c) {
                const float p0 = static_cast<float>(src[static_cast<size_t>(x0) * 2 + c]);
                const float p1 = static_cast<float>(src[static_cast<size_t>(x1) * 2 + c]);
                const float value = p0 * (1.0f - wx) + p1 * wx;
                out[static_cast<size_t>(x) * 2 + c] = static_cast<uint8_t>(
                    std::clamp<long>(std::lround(value), 0L, 255L));
            }
        }
    }
    frame.uv.swap(dst);
}

std::vector<float> nv12ToRgbFloat(const NV12Frame &frame) {
    const int w = frame.w, h = frame.h;
    std::vector<float> rgb(static_cast<size_t>(3) * w * h);
    const double kr = 0.2126, kb = 0.0722, kg = 1.0 - kr - kb;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double yl = (frame.y[static_cast<size_t>(y) * w + x] - 16.0) / 219.0;
            const uint8_t *uvp = frame.uv.data() + (static_cast<size_t>(y / 2) * ((w + 1) / 2) + (x / 2)) * 2;
            const double cb = (uvp[0] - 128.0) / 224.0;
            const double cr = (uvp[1] - 128.0) / 224.0;
            double r, g, b;
            b = yl + cb * 2.0 * (1.0 - kb);
            r = yl + cr * 2.0 * (1.0 - kr);
            g = (yl - kr * r - kb * b) / kg;
            rgb[static_cast<size_t>(y) * w + x] = static_cast<float>(std::clamp(r, 0.0, 1.0));
            rgb[static_cast<size_t>(w * h) + static_cast<size_t>(y) * w + x] = static_cast<float>(std::clamp(g, 0.0, 1.0));
            rgb[static_cast<size_t>(2 * w * h) + static_cast<size_t>(y) * w + x] = static_cast<float>(std::clamp(b, 0.0, 1.0));
        }
    }
    return rgb;
}

NV12Frame rgb255ToNv12(const float *rgbCHW, int w, int h, const VideoColorInfo &tags) {
    NV12Frame out;
    out.w = w; out.h = h; out.color = tags;
    const int cw = (w + 1) / 2;
    out.y.resize(static_cast<size_t>(w) * h);
    out.uv.resize(static_cast<size_t>(cw) * 2 * ((h + 1) / 2));
    const double kr = 0.2126, kb = 0.0722, kg = 1.0 - kr - kb;
    auto px = [&](int c, int x, int y) {
        return static_cast<double>(rgbCHW[(static_cast<size_t>(c) * h + y) * w + x]) / 255.0;
    };
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double yl = kr * px(0, x, y) + kg * px(1, x, y) + kb * px(2, x, y);
            out.y[static_cast<size_t>(y) * w + x] = quantize8(16.0 + 219.0 * yl);
        }
    }
    for (int y = 0; y < (h + 1) / 2; ++y) {
        for (int x = 0; x < cw; ++x) {
            double sr = 0, sg = 0, sb = 0;
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const int sx = std::min(2 * x + dx, w - 1), sy = std::min(2 * y + dy, h - 1);
                    sr += px(0, sx, sy);
                    sg += px(1, sx, sy);
                    sb += px(2, sx, sy);
                }
            sr /= 4; sg /= 4; sb /= 4;
            const double yl = kr * sr + kg * sg + kb * sb;
            const double cb = (sb - yl) / (2.0 * (1.0 - kb));
            const double cr = (sr - yl) / (2.0 * (1.0 - kr));
            uint8_t *dst = out.uv.data() + (static_cast<size_t>(y) * cw + x) * 2;
            dst[0] = quantize8(128.0 + 224.0 * cb);
            dst[1] = quantize8(128.0 + 224.0 * cr);
        }
    }
    return out;
}

namespace {
inline void bilinearCoords(int dstPos, int srcSize, int dstSize, int &i0, int &i1, double &frac) {
    double src = (static_cast<double>(dstPos) + 0.5) * (static_cast<double>(srcSize) / dstSize) - 0.5;
    src = std::clamp(src, 0.0, static_cast<double>(srcSize - 1));
    i0 = static_cast<int>(std::floor(src));
    i1 = std::min(i0 + 1, srcSize - 1);
    frac = src - i0;
}
}  // namespace

void resizeRgbBilinear(const float *src, int sw, int sh, float *dst, int dw, int dh) {
    if (sw == dw && sh == dh) {
        std::memcpy(dst, src, static_cast<size_t>(3) * sw * sh * sizeof(float));
        return;
    }
    for (int c = 0; c < 3; ++c) {
        const float *s = src + static_cast<size_t>(c) * sw * sh;
        float *d = dst + static_cast<size_t>(c) * dw * dh;
        for (int y = 0; y < dh; ++y) {
            int y0, y1; double fy;
            bilinearCoords(y, sh, dh, y0, y1, fy);
            for (int x = 0; x < dw; ++x) {
                int x0, x1; double fx;
                bilinearCoords(x, sw, dw, x0, x1, fx);
                const double top = s[static_cast<size_t>(y0) * sw + x0] * (1 - fx) + s[static_cast<size_t>(y0) * sw + x1] * fx;
                const double bot = s[static_cast<size_t>(y1) * sw + x0] * (1 - fx) + s[static_cast<size_t>(y1) * sw + x1] * fx;
                d[static_cast<size_t>(y) * dw + x] = static_cast<float>(top * (1 - fy) + bot * fy);
            }
        }
    }
}

void resizePlaneBilinear(const uint8_t *src, int sw, int sh, uint8_t *dst, int dw, int dh) {
    for (int y = 0; y < dh; ++y) {
        int y0, y1; double fy;
        bilinearCoords(y, sh, dh, y0, y1, fy);
        for (int x = 0; x < dw; ++x) {
            int x0, x1; double fx;
            bilinearCoords(x, sw, dw, x0, x1, fx);
            const double top = src[static_cast<size_t>(y0) * sw + x0] * (1 - fx) + src[static_cast<size_t>(y0) * sw + x1] * fx;
            const double bot = src[static_cast<size_t>(y1) * sw + x0] * (1 - fx) + src[static_cast<size_t>(y1) * sw + x1] * fx;
            dst[static_cast<size_t>(y) * dw + x] = quantize8(top * (1 - fy) + bot * fy);
        }
    }
}

}  // namespace lucid
