#pragma once
// Colour metadata contract + frame normalisation to video-range BT.709 NV12.
// Faithful port of upstream VideoColorInfo + DecodedFrameSource semantics;
// conversion math follows docs/colour-and-resize.md (VideoToolbox parity
// unverified — no Mac available to probe).
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "json.hpp"

namespace lucid {

struct VideoColorInfo {
    std::optional<std::string> primaries;
    std::optional<std::string> transfer;
    std::optional<std::string> matrix;
    std::optional<bool> fullRange;

    static VideoColorInfo rec709() { return {"bt709", "bt709", "bt709", false}; }
    std::string transferName() const;   // smpte170m->bt709, smpte2084->pq, arib-std-b67->hlg
    std::string matrixName() const;     // bt470bg->smpte170m, default bt709
    std::string primariesName() const;  // default bt709
    bool isHDR() const { return transferName() == "pq" || transferName() == "hlg"; }
    bool hasSupportedMetadata() const;
    bool supportsSDREnhancement() const { return hasSupportedMetadata() && !isHDR(); }
    Json toJson() const;
    static std::optional<VideoColorInfo> fromJson(const Json *j);
};

struct PlaneInfo {
    int64_t offset = 0;
    int64_t stride = 0;
};

struct DecodedFrameHeader {
    std::string session;
    int w = 0, h = 0;
    std::string format;
    std::vector<PlaneInfo> planes;
    int64_t seq = 0;
    double ts = 0.0;
    std::optional<double> captureTime;
    std::optional<VideoColorInfo> colorSpace;
};

std::optional<DecodedFrameHeader> parseFrameHeader(const Json &j);

// Upstream DecodedFrameSource.validLayout bounds (overflow-safe).
bool validLayout(const DecodedFrameHeader &hdr, size_t payloadCount);

struct NV12Frame {
    int w = 0, h = 0;
    std::vector<uint8_t> y;   // tight, w*h
    std::vector<uint8_t> uv;  // tight interleaved, w*h/2
    VideoColorInfo color;     // normalised tags
    double ts = 0.0;
    int64_t seq = 0;
    std::optional<double> captureTime;
    std::string session;
};

// Validate + convert a browser frame packet payload to normalised NV12.
// Returns nullopt for unsupported formats/metadata or malformed layouts
// (upstream drops such frames silently at this layer).
std::optional<NV12Frame> convertToNV12(const DecodedFrameHeader &hdr, const uint8_t *payload, size_t payloadLen);

// Upstream TiledVideoToolboxUpscaler.prepareSource centre-siting resample:
// shift interleaved NV12 chroma +0.25 chroma texels horizontally (half a luma
// pixel) with edge clamp and round-to-nearest. Applied to browser decoded
// frames when stageSiting <= 0.5 (left-sited default is a no-op).
void shiftChromaToCenter(NV12Frame &frame);

// Documented conversion helpers (docs/colour-and-resize.md), CHW-planar RGB:
// NV12 (video-range BT.709) -> RGB float [0,1], nearest chroma upsampling.
std::vector<float> nv12ToRgbFloat(const NV12Frame &frame);
// RGB float [0,255] CHW -> tight NV12 (BT.709 limited, 2x2 box chroma).
NV12Frame rgb255ToNv12(const float *rgbCHW, int w, int h, const VideoColorInfo &tags);
// Separable bilinear resize (align_corners=false, edge clamp), CHW float.
void resizeRgbBilinear(const float *src, int sw, int sh, float *dst, int dw, int dh);
// Bilinear resize of one 8-bit plane (sender downscale; gamma domain).
void resizePlaneBilinear(const uint8_t *src, int sw, int sh, uint8_t *dst, int dw, int dh);

}  // namespace lucid
