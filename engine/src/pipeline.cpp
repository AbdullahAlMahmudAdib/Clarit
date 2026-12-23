#include "pipeline.hpp"

#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>

namespace lucid {
namespace {

std::string readFileText(const std::string &path, bool &ok) {
    std::ifstream in(path);
    if (!in) { ok = false; return ""; }
    std::stringstream ss; ss << in.rdbuf();
    ok = true;
    return ss.str();
}

void putBE32(std::vector<uint8_t> &out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 24));
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

int evenDownAtLeast2(int v) { return std::max(2, v & ~1); }

// Upstream DetailEnhancer.motionPolicy: LUCID_TAA_MOTION_POLICY=0..2,
// default 2 (full search). Read once; only a diagnostic env override.
int taaMotionPolicy() {
    static const int policy = [] {
        int v = 2;
        if (auto s = envVar("LUCID_TAA_MOTION_POLICY")) {
            try { v = std::stoi(*s); } catch (...) { v = 2; }
        }
        return std::clamp(v, 0, 2);
    }();
    return policy;
}

// Upstream EnhancedFrameSender.sendSize (sendWholeFactor 1.5).
std::pair<int, int> sendSize(int srcW, int srcH, int boxWidth) {
    const bool sendWhole = srcW <= boxWidth || static_cast<double>(srcW) <= std::max(boxWidth, 1) * 1.5;
    if (sendWhole) return {evenDownAtLeast2(srcW), evenDownAtLeast2(srcH)};
    const int width = std::max(2, boxWidth & ~1);
    const int height = std::max(2, static_cast<int>(std::lround(static_cast<double>(srcH) * width / srcW)) & ~1);
    return {width, height};
}

}  // namespace

FramePipeline::FramePipeline(OvEngine &ov, ClEngine &cl, const Calibration *calibration,
                             PacketHandler onPacket, StatsHandler onStats, FirstFrameHandler onFirstFrame)
    : ov_(ov), cl_(cl), calibration_(calibration),
      onPacket_(std::move(onPacket)), onStats_(std::move(onStats)), onFirstFrame_(std::move(onFirstFrame)) {
    previousSettings_ = settings_;
}

FramePipeline::~FramePipeline() { stop(); }

bool FramePipeline::initKernels(const std::string &shaderDir, std::string &error) {
    bool ok = true;
    std::string plane = readFileText(shaderDir + "/plane.h", ok);
    if (!ok) { error = "cannot read " + shaderDir + "/plane.h"; return false; }
    auto loadOne = [&](const char *name, std::string &errOut) -> bool {
        bool fok = true;
        std::string body = readFileText(shaderDir + "/" + name + ".cl", fok);
        if (!fok) { errOut = std::string("cannot read shader ") + name; return false; }
        std::string cleaned;
        std::stringstream ss(body);
        std::string line;
        while (std::getline(ss, line)) {
            if (line.find("#include \"plane.h\"") != std::string::npos) continue;
            cleaned += line + "\n";
        }
        if (!cl_.loadKernel(name, plane + "\n" + cleaned, errOut)) return false;
        logInfo(std::string("OpenCL kernel ready: ") + name);
        return true;
    };
    const char *names[] = {"deband_plane", "motion_blocks", "taa_luma", "detail_enhance_luma", "grade_luma",
                           "measure_frame", "deblock_luma", "loop_filter_luma", "cdef_direction",
                           "cdef_filter", "grade_chroma", "oklab_chroma", "apply_luma_gain"};
    for (const char *name : names) {
        if (!loadOne(name, error)) return false;
    }
    // Colour-conversion kernels (Phase 3): optional — failure falls back to
    // the CPU conversion path (host-copy fallback preserved).
    for (const char *name : {"nv12_to_rgb", "pre_unshuffle", "resize_rgb", "rgb_to_nv12"}) {
        std::string kerr;
        if (!loadOne(name, kerr)) {
            logWarn(std::string("conversion kernel unavailable (") + kerr + "); using CPU colour conversion");
            gpuConvert_ = false;
            break;
        }
    }
    return true;
}

void FramePipeline::start() {
    if (running_.exchange(true)) return;
    thread_ = std::thread([this] { loop(); });
}

void FramePipeline::stop() {
    if (!running_.exchange(false)) return;
    {
        std::lock_guard<std::mutex> lk(queueMutex_);
        queueClosed_ = true;
    }
    queueCv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void FramePipeline::enqueue(NV12Frame frame) {
    {
        std::lock_guard<std::mutex> lk(sessionMutex_);
        if (activeSession_.empty() || frame.session != activeSession_) return;
    }
    {
        std::lock_guard<std::mutex> lk(queueMutex_);
        if (queueClosed_) return;
        pending_ = std::move(frame);  // newest wins (single pending slot)
    }
    queueCv_.notify_one();
}

void FramePipeline::setSession(const std::string &session) {
    std::lock_guard<std::mutex> lk(sessionMutex_);
    activeSession_ = session;
}

void FramePipeline::clearSession() {
    std::lock_guard<std::mutex> lk(sessionMutex_);
    activeSession_.clear();
    std::lock_guard<std::mutex> qlk(queueMutex_);
    pending_.reset();
}

std::string FramePipeline::session() const {
    std::lock_guard<std::mutex> lk(sessionMutex_);
    return activeSession_;
}

void FramePipeline::updateSettings(const DetailSettings &settings) {
    std::lock_guard<std::mutex> lk(settingsMutex_);
    if (settings.stageTaa != settings_.stageTaa || settings.stageMotion != settings_.stageMotion ||
        settings.temporal != settings_.temporal) {
        settingsResetHistory_ = true;
    }
    settings_ = settings;
}

void FramePipeline::setDeliveryBoxWidth(int width) { deliveryBoxWidth_ = width; }

void FramePipeline::loop() {
    while (true) {
        std::optional<NV12Frame> frame;
        {
            std::unique_lock<std::mutex> lk(queueMutex_);
            queueCv_.wait(lk, [this] { return queueClosed_ || pending_.has_value(); });
            if (queueClosed_) return;
            frame = std::move(pending_);
            pending_.reset();
        }
        if (frame) {
            // drop stale-session frames at processing time too
            if (frame->session != session()) continue;
            process(*frame);
        }
    }
}

bool FramePipeline::ensureStage(const NV12Frame &frame, std::string &error) {
    if (stage_.allocOk && stage_.srcW == frame.w && stage_.srcH == frame.h) return true;
    auto variant = selectVariant30(frame.w, frame.h, calibration_);
    if (!variant) {
        error = "no model rung fits " + std::to_string(frame.w) + "x" + std::to_string(frame.h) +
                " within frame budget";
        return false;
    }
    Stage st;
    st.srcW = frame.w; st.srcH = frame.h;
    st.rungW = variant->width; st.rungH = variant->height;
    st.outW = st.rungW * 2; st.outH = st.rungH * 2;
    const size_t yBytes = static_cast<size_t>(frame.w) * frame.h;
    const size_t uvBytes = static_cast<size_t>(2 * ((frame.w + 1) / 2)) * ((frame.h + 1) / 2);
    const size_t histBytes = yBytes * sizeof(float);
    const int fw = (frame.w + 7) / 8, fh = (frame.h + 7) / 8;
    auto alloc = [&](ClBuffer &b, size_t n) { b = cl_.makeBuffer(n); return b.valid(); };
    bool ok = true;
    if (!detailEnabled_) {  // model-only fallback (no OpenCL): dims only
        stage_ = std::move(st);
        stage_.allocOk = true;
        historyIndex_ = 0;
        historyValid_ = false;
        historyTimestampSec_.reset();
        return true;
    }
    ok = alloc(st.ySrc, yBytes) && ok;
    ok = alloc(st.uvSrc, uvBytes) && ok;
    ok = alloc(st.yScratch, yBytes) && ok;
    ok = alloc(st.yClean, yBytes) && ok;
    ok = alloc(st.uvScratch, uvBytes) && ok;
    ok = alloc(st.uvClean, uvBytes) && ok;
    ok = alloc(st.hist[0], histBytes) && ok;
    ok = alloc(st.hist[1], histBytes) && ok;
    ok = alloc(st.rawHistFloat, histBytes) && ok;
    ok = alloc(st.prevRawUchar, yBytes) && ok;
    ok = alloc(st.field, static_cast<size_t>(fw) * fh * 16) && ok;
    ok = alloc(st.yPassA, yBytes) && ok;
    ok = alloc(st.yPassB, yBytes) && ok;
    ok = alloc(st.directions, static_cast<size_t>(fw) * fh * 8) && ok;  // float2 per 8x8 block
    const size_t outY0 = static_cast<size_t>(st.outW) * st.outH;
    const size_t outUvBytes = outY0 / 2;  // interleaved UV at output chroma res
    const int owc = (st.outW + 1) / 2, ohc = (st.outH + 1) / 2;
    ok = alloc(st.postUV1, outUvBytes) && ok;
    ok = alloc(st.postUV2, outUvBytes) && ok;
    ok = alloc(st.gainMap, static_cast<size_t>(owc) * ohc * sizeof(float)) && ok;
    ok = alloc(st.gainOut, outY0) && ok;
    const size_t outY = static_cast<size_t>(st.outW) * st.outH;
    ok = alloc(st.reconY, outY) && ok;
    ok = alloc(st.postY1, outY) && ok;
    ok = alloc(st.postY2, outY) && ok;
    ok = alloc(st.stats, 16) && ok;
    ok = alloc(st.rgbSrc, static_cast<size_t>(3) * frame.w * frame.h * sizeof(float)) && ok;
    ok = alloc(st.rgbRung, static_cast<size_t>(3) * st.rungW * st.rungH * sizeof(float)) && ok;
    ok = alloc(st.rgbPre, static_cast<size_t>(12) * (st.rungW / 2) * (st.rungH / 2) * sizeof(float)) && ok;
    ok = alloc(st.rgbOut, static_cast<size_t>(3) * st.outW * st.outH * sizeof(float)) && ok;
    ok = alloc(st.reconUV, static_cast<size_t>(st.outW) * (st.outH / 2)) && ok;
    if (!ok) { error = "OpenCL buffer allocation failed (rc=" + std::to_string(cl_.lastError()) + ")"; return false; }
    std::vector<uint8_t> zeros(16, 0);
    cl_.writeBuffer(st.stats, zeros.data(), 16);
    stage_ = std::move(st);
    stage_.allocOk = true;
    historyIndex_ = 0;
    historyValid_ = false;
    historyTimestampSec_.reset();
    logInfo("pipeline stages: " + std::to_string(frame.w) + "x" + std::to_string(frame.h) + " -> rung " +
            std::to_string(stage_.rungW) + "x" + std::to_string(stage_.rungH) + " -> " +
            std::to_string(stage_.outW) + "x" + std::to_string(stage_.outH));
    return true;
}

bool FramePipeline::preprocess(const NV12Frame &frame, Stage &st, NV12Frame &cleaned, std::string &error) {
    DetailSettings s;
    {
        std::lock_guard<std::mutex> lk(settingsMutex_);
        s = settings_;
    }
    const bool runsBilateral = s.sourceDeblock > 0 || s.presharpen > 0 || (s.temporal > 0 && !s.stageTaa);
    const bool anyPass = runsBilateral || s.stageLoopFilter || s.stageCdef || s.stageDeband || s.stageTaa;
    cleaned = frame;  // host fallback (also the no-passes result)

    const int w = frame.w, h = frame.h;
    const size_t yBytes = static_cast<size_t>(w) * h;
    const size_t uvBytes = static_cast<size_t>(2 * ((w + 1) / 2)) * ((h + 1) / 2);
    const auto upT0 = std::chrono::steady_clock::now();
    if (!cl_.writeBuffer(st.ySrc, frame.y.data(), yBytes) ||
        !cl_.writeBuffer(st.uvSrc, frame.uv.data(), uvBytes)) {
        error = "preprocess upload failed";
        return false;
    }
    lastUploadMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - upT0).count();
    cleanYBuf_ = &st.ySrc;
    cleanUvBuf_ = &st.uvSrc;
    if (!anyPass) return true;

    // History resets (upstream): settings change, size change handled in
    // ensureStage, timestamp gap <= 0 or > 0.25 s.
    if (settingsResetHistory_.exchange(false)) historyValid_ = false;
    const double tsSec = frame.ts / 1.0e6;
    if (historyTimestampSec_) {
        double gap = tsSec - *historyTimestampSec_;
        if (gap <= 0.0 || gap > 0.25) historyValid_ = false;
    }
    historyTimestampSec_ = tsSec;
    frameIndex_ += 1;

    // ---- measure_frame (adaptive = 1 by default) --------------------------
    // Upstream: zero the 4-word stats buffer then dispatch over ((w+3)/4,
    // (h+3)/4). Consumed by deblock_luma (adaptive damage) and grade_luma
    // (grain scaler, shipping grain = 0).
    if (s.adaptive > 0) {
        const uint32_t zeros[4] = {0, 0, 0, 0};
        cl_.writeBuffer(st.stats, zeros, 16);
        if (!cl_.run("measure_frame",
                     {ClEngine::Arg::buffer(st.ySrc), ClEngine::Arg::buffer(st.stats),
                      ClEngine::Arg::integer(w), ClEngine::Arg::integer(h), ClEngine::Arg::integer(w)},
                     {static_cast<size_t>((w + 3) / 4), static_cast<size_t>((h + 3) / 4)})) {
            error = "measure_frame failed (rc=" + std::to_string(cl_.lastError()) + ")";
            return false;
        }
    }

    // ---- ordered pass list (upstream `passes`) -----------------------------
    // Each pass is (src, dst) over luma; metal ping-pongs scratch[0/1] and the
    // last pass writes the output plane. Passes, in upstream order:
    //   stageLoopFilter: loop_filter_luma vertical=1, then vertical=0
    //   stageCdef:       cdef_direction then cdef_filter (both read src)
    //   stageDeband:     deband_plane (luma, full params)
    //   runsBilateral:   deblock_luma (reads/writes history pair)
    //   stageTaa:        seed motion field already computed, then taa_luma
    // Here the source is st.ySrc and the single scratch pair is st.yPassA/B.
    const int passCount = (s.stageLoopFilter ? 2 : 0) + (s.stageCdef ? 1 : 0) + (s.stageDeband ? 1 : 0) +
                          (runsBilateral ? 1 : 0) + (s.stageTaa ? 1 : 0);
    int passIndex = 0;
    auto scratchSlot = [&](int index) -> ClBuffer * {
        return (index % 2 == 0) ? &st.yPassA : &st.yPassB;
    };
    auto destFor = [&](int index) -> ClBuffer * {
        return (index == passCount - 1) ? &st.yClean : scratchSlot(index);
    };
    const ClBuffer *currentY = &st.ySrc;

    // Loop filter (two passes: vertical then horizontal), quantiser -> anchors.
    if (s.stageLoopFilter) {
        const float q = std::clamp(s.loopFilterQuant, 25.0f, 50.0f);
        struct Anchor { float q, a, b, t; };
        const Anchor anchors[4] = {{25, 13, 4, 1}, {32, 32, 9, 2}, {40, 80, 13, 5}, {50, 255, 18, 15}};
        Anchor lower = anchors[0], upper = anchors[3];
        for (int i = 0; i < 3; ++i) {
            if (q >= anchors[i].q && q <= anchors[i + 1].q) { lower = anchors[i]; upper = anchors[i + 1]; }
        }
        const float t = upper.q > lower.q ? (q - lower.q) / (upper.q - lower.q) : 0.0f;
        const float alpha = lower.a + (upper.a - lower.a) * t;
        const float beta = lower.b + (upper.b - lower.b) * t;
        const float tc0 = lower.t + (upper.t - lower.t) * t;
        for (int vertical : {1, 0}) {
            ClBuffer *dst = destFor(passIndex);
            if (!cl_.run("loop_filter_luma",
                         {ClEngine::Arg::buffer(*currentY), ClEngine::Arg::buffer(*dst),
                          ClEngine::Arg::integer(w), ClEngine::Arg::integer(h), ClEngine::Arg::integer(w),
                          ClEngine::Arg::floating(alpha), ClEngine::Arg::floating(beta),
                          ClEngine::Arg::floating(tc0), ClEngine::Arg::integer(vertical)},
                         {static_cast<size_t>(w), static_cast<size_t>(h)})) {
                error = "loop_filter_luma failed (rc=" + std::to_string(cl_.lastError()) + ")";
                return false;
            }
            currentY = dst;
            ++passIndex;
        }
    }

    // CDEF: direction search then filter, both reading the same src.
    if (s.stageCdef) {
        const int bw = (w + 7) / 8, bh = (h + 7) / 8;
        ClBuffer *dst = destFor(passIndex);
        if (!cl_.run("cdef_direction",
                     {ClEngine::Arg::buffer(*currentY), ClEngine::Arg::buffer(st.directions),
                      ClEngine::Arg::integer(w), ClEngine::Arg::integer(h), ClEngine::Arg::integer(w)},
                     {static_cast<size_t>(bw), static_cast<size_t>(bh)})) {
            error = "cdef_direction failed (rc=" + std::to_string(cl_.lastError()) + ")";
            return false;
        }
        if (!cl_.run("cdef_filter",
                     {ClEngine::Arg::buffer(*currentY), ClEngine::Arg::buffer(st.directions),
                      ClEngine::Arg::buffer(*dst), ClEngine::Arg::integer(w), ClEngine::Arg::integer(h),
                      ClEngine::Arg::integer(w), ClEngine::Arg::floating(s.cdefPrimary),
                      ClEngine::Arg::floating(s.cdefSecondary), ClEngine::Arg::floating(4.0f)},
                     {static_cast<size_t>(w), static_cast<size_t>(h)})) {
            error = "cdef_filter failed (rc=" + std::to_string(cl_.lastError()) + ")";
            return false;
        }
        currentY = dst;
        ++passIndex;
    }

    // Deband (luma, full parameters).
    if (s.stageDeband) {
        ClBuffer *dst = destFor(passIndex);
        if (!cl_.run("deband_plane",
                     {ClEngine::Arg::buffer(*currentY), ClEngine::Arg::buffer(*dst),
                      ClEngine::Arg::integer(w), ClEngine::Arg::integer(h), ClEngine::Arg::integer(w),
                      ClEngine::Arg::integer(1), ClEngine::Arg::floating(s.debandThreshold),
                      ClEngine::Arg::floating(s.debandRadius), ClEngine::Arg::integer(static_cast<int>(s.debandIterations)),
                      ClEngine::Arg::uint_(frameIndex_), ClEngine::Arg::floating(s.debandGuard)},
                     {static_cast<size_t>(w), static_cast<size_t>(h)})) {
            error = "deband_plane failed (rc=" + std::to_string(cl_.lastError()) + ")";
            return false;
        }
        currentY = dst;
        ++passIndex;
    }

    // Bilateral deblocker (+ presharpen, gated temporal blend).
    if (runsBilateral) {
        ClBuffer *dst = destFor(passIndex);
        const float temporal = (historyValid_ && !s.stageTaa) ? s.temporal : 0.0f;
        if (!cl_.run("deblock_luma",
                     {ClEngine::Arg::buffer(*currentY), ClEngine::Arg::buffer(st.hist[historyIndex_]),
                      ClEngine::Arg::buffer(*dst), ClEngine::Arg::buffer(st.hist[1 - historyIndex_]),
                      ClEngine::Arg::integer(w), ClEngine::Arg::integer(h), ClEngine::Arg::integer(w),
                      ClEngine::Arg::floating(s.presharpen), ClEngine::Arg::floating(s.adaptive),
                      ClEngine::Arg::integer(1 /*preprocessRadius*/), ClEngine::Arg::floating(s.sourceDeblock),
                      ClEngine::Arg::floating(s.sourceDeblockRadius), ClEngine::Arg::floating(temporal),
                      ClEngine::Arg::floating(s.motionLow), ClEngine::Arg::floating(s.motionHigh),
                      ClEngine::Arg::buffer(st.stats)},
                     {static_cast<size_t>(w), static_cast<size_t>(h)})) {
            error = "deblock_luma failed (rc=" + std::to_string(cl_.lastError()) + ")";
            return false;
        }
        currentY = dst;
        ++passIndex;
    }

    // TAA: seed the motion field first (reads raw source), then taa_luma.
    if (s.stageTaa) {
        const int fw = (w + 7) / 8, fh = (h + 7) / 8;
        const float motionValid = (historyValid_ && s.stageMotion) ? 1.0f : 0.0f;
        if (!cl_.run("motion_blocks",
                     {ClEngine::Arg::buffer(st.ySrc), ClEngine::Arg::buffer(st.prevRawUchar),
                      ClEngine::Arg::buffer(st.field), ClEngine::Arg::integer(w),
                      ClEngine::Arg::integer(h), ClEngine::Arg::integer(w),
                      ClEngine::Arg::floating(motionValid), ClEngine::Arg::uint_(static_cast<uint32_t>(taaMotionPolicy()))},
                     {static_cast<size_t>(fw), static_cast<size_t>(fh)})) {
            error = "motion_blocks failed (rc=" + std::to_string(cl_.lastError()) + ")";
            return false;
        }
        const float validF = historyValid_ ? 1.0f : 0.0f;
        const float fbMax = s.taaFeedback;
        const float fbMin = std::max(0.0f, fbMax - 0.05f);
        ClBuffer *dst = destFor(passIndex);
        if (!cl_.run("taa_luma",
                     {ClEngine::Arg::buffer(*currentY), ClEngine::Arg::buffer(historyCurrent(st)),
                      ClEngine::Arg::buffer(*dst), ClEngine::Arg::buffer(historyNext(st)),
                      ClEngine::Arg::buffer(st.field), ClEngine::Arg::buffer(st.rawHistFloat),
                      ClEngine::Arg::buffer(st.ySrc),
                      ClEngine::Arg::integer(w), ClEngine::Arg::integer(h), ClEngine::Arg::integer(w),
                      ClEngine::Arg::integer(fw), ClEngine::Arg::floating(fbMin),
                      ClEngine::Arg::floating(fbMax), ClEngine::Arg::floating(s.taaGamma),
                      ClEngine::Arg::floating(validF), ClEngine::Arg::floating(s.stageMotion ? 1.0f : 0.0f)},
                     {static_cast<size_t>(w), static_cast<size_t>(h)})) {
            error = "taa_luma failed (rc=" + std::to_string(cl_.lastError()) + ")";
            return false;
        }
        currentY = dst;
        ++passIndex;
    }

    cleanYBuf_ = currentY;

    // Chroma: deband at reduced parameters, else keep source UV (upstream).
    if (s.stageDeband) {
        if (!cl_.run("deband_plane",
                     {ClEngine::Arg::buffer(st.uvSrc), ClEngine::Arg::buffer(st.uvClean),
                      ClEngine::Arg::integer((w + 1) / 2), ClEngine::Arg::integer((h + 1) / 2),
                      ClEngine::Arg::integer(2 * ((w + 1) / 2)), ClEngine::Arg::integer(2),
                      ClEngine::Arg::floating(s.debandThreshold * 1.5f),
                      ClEngine::Arg::floating(s.debandRadius * 0.5f),
                      ClEngine::Arg::integer(static_cast<int>(s.debandIterations)),
                      ClEngine::Arg::uint_(frameIndex_),
                      ClEngine::Arg::floating(s.debandGuard * 1.5f)},
                     {static_cast<size_t>((w + 1) / 2), static_cast<size_t>((h + 1) / 2)})) {
            error = "deband_plane(chroma) failed (rc=" + std::to_string(cl_.lastError()) + ")";
            return false;
        }
        cleanUvBuf_ = &st.uvClean;
    }

    // Read back cleaned planes only for the CPU-conversion path (GPU path
    // consumes the device buffers directly).
    if (!gpuConvert()) {
        if (currentY != &st.ySrc) {
            if (!cl_.readBuffer(*currentY, cleaned.y.data(), yBytes)) { error = "preprocess readback failed"; return false; }
        }
        if (s.stageDeband) {
            if (!cl_.readBuffer(st.uvClean, cleaned.uv.data(), uvBytes)) { error = "preprocess uv readback failed"; return false; }
        }
    }

    // History bookkeeping (upstream): raw copy of incoming luma + flip.
    std::vector<float> rawF(static_cast<size_t>(w) * h);
    for (size_t i = 0; i < yBytes; ++i) rawF[i] = frame.y[i] * (1.0f / 255.0f);
    cl_.writeBuffer(st.rawHistFloat, rawF.data(), rawF.size() * sizeof(float));
    cl_.copyBuffer(st.prevRawUchar, st.ySrc, yBytes);
    historyIndex_ = 1 - historyIndex_;
    historyValid_ = s.stageTaa || runsBilateral;
    return true;
}

void FramePipeline::recordError(const std::string &error) {
    lastError_ = error;
    std::lock_guard<std::mutex> lk(statsMutex_);
    stats_.lastError = error;
}

void FramePipeline::publishStatsIfDue() {
    double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - windowStart_).count();
    if (elapsed < 1.0) return;
    PipelineStats snap;
    snap.sourceFPS = sourceFrames_ / elapsed;
    snap.outputFPS = outputFrames_ / elapsed;
    snap.processingMilliseconds = processingEMA_;
    snap.outputWidth = stage_.allocOk ? stage_.outW : 0;
    snap.outputHeight = stage_.allocOk ? stage_.outH : 0;
    if (!lastError_.empty()) snap.lastError = lastError_;
    {
        std::lock_guard<std::mutex> lk(statsMutex_);
        stats_ = snap;
    }
    sourceFrames_ = 0;
    outputFrames_ = 0;
    windowStart_ = std::chrono::steady_clock::now();
    if (onStats_) onStats_(snap);
}

void FramePipeline::process(const NV12Frame &frame) {
    auto started = std::chrono::steady_clock::now();
    sourceFrames_++;
    std::string error;
    try {
        if (!ensureStage(frame, error)) throw std::runtime_error(error);
        Stage &st = stage_;

        lastUploadMs_ = 0.0;
        lastDownloadMs_ = 0.0;
        NV12Frame cleaned;
        if (!detailEnabled_) {
            cleaned = frame;
        } else if (!preprocess(frame, st, cleaned, error)) {
            logWarn("preprocess failed: " + error + " (continuing with source frame)");
            cleaned = frame;
            historyValid_ = false;
        }

        // Upscale: conversion + inference. GPU path (Phase 3) converts on
        // device and may infer via RemoteContext-shared CL buffers; any
        // failure falls back to the CPU conversion + host-tensor path.
        auto segT0 = std::chrono::steady_clock::now();
        const auto tAfterPre = segT0;
        NV12Frame recon;
        bool reconOnDevice = false;
        const bool useGpuConvert = gpuConvert();
        if (useGpuConvert && cleanYBuf_ && cleanUvBuf_) {
            bool gpuOk = true;
            const ClBuffer *rgbInBuf = &st.rgbSrc;
            // Pre-unshuffle path (remote GPU + fp16 IR): compute RGB and the
            // PixelUnshuffle(2) tensor together from NV12. If the rung differs
            // from the source, resize both planes into the rung buffers. Every
            // value is still produced by the same NV12->RGB formula.
            int preInW = 0, preInH = 0;
            bool usePre = (st.rungW == cleaned.w && st.rungH == cleaned.h &&
                           (cleaned.w & 1) == 0 && (cleaned.h & 1) == 0);
            if (usePre) usePre = ov_.preUnshuffleAvailable(st.rungW, st.rungH, preInW, preInH);
            if (usePre) {
                // Exact-size rung: pre_unshuffle computes RGB + PixelUnshuffle(2)
                // from NV12 in one pass (same nv12_to_rgb arithmetic/values).
                gpuOk = cl_.run("pre_unshuffle",
                                {ClEngine::Arg::buffer(*cleanYBuf_), ClEngine::Arg::buffer(*cleanUvBuf_),
                                 ClEngine::Arg::buffer(st.rgbSrc), ClEngine::Arg::buffer(st.rgbPre),
                                 ClEngine::Arg::integer(cleaned.w), ClEngine::Arg::integer(cleaned.h),
                                 ClEngine::Arg::integer(cleaned.w), ClEngine::Arg::integer(2 * ((cleaned.w + 1) / 2))},
                                {static_cast<size_t>(cleaned.w), static_cast<size_t>(cleaned.h)});
                if (!gpuOk) logWarn("pre_unshuffle failed (rc=" + std::to_string(cl_.lastError()) + "); GPU conversion fallback");
            } else if (!cl_.run("nv12_to_rgb",
                         {ClEngine::Arg::buffer(*cleanYBuf_), ClEngine::Arg::buffer(*cleanUvBuf_),
                          ClEngine::Arg::buffer(st.rgbSrc), ClEngine::Arg::integer(cleaned.w),
                          ClEngine::Arg::integer(cleaned.h), ClEngine::Arg::integer(cleaned.w),
                          ClEngine::Arg::integer(2 * ((cleaned.w + 1) / 2))},
                         {static_cast<size_t>(cleaned.w), static_cast<size_t>(cleaned.h)})) {
                gpuOk = false;
                logWarn("nv12_to_rgb failed (rc=" + std::to_string(cl_.lastError()) + "); CPU conversion fallback");
            }
            if (gpuOk && (st.rungW != cleaned.w || st.rungH != cleaned.h)) {
                gpuOk = cl_.run("resize_rgb",
                                {ClEngine::Arg::buffer(st.rgbSrc), ClEngine::Arg::buffer(st.rgbRung),
                                 ClEngine::Arg::integer(cleaned.w), ClEngine::Arg::integer(cleaned.h),
                                 ClEngine::Arg::integer(st.rungW), ClEngine::Arg::integer(st.rungH),
                                 ClEngine::Arg::integer(3)},
                                {static_cast<size_t>(st.rungW), static_cast<size_t>(st.rungH), 3});
                rgbInBuf = &st.rgbRung;
                if (!gpuOk) logWarn("resize_rgb failed (rc=" + std::to_string(cl_.lastError()) + "); CPU conversion fallback");
            }
            const bool preReady = usePre;
            auto tConvIn = std::chrono::steady_clock::now();
            if (gpuOk) {
                bool inferred = false;
                std::string rerr;
                if (ov_.remoteAvailable() && !hostInference_.load()) {
                    const bool did = preReady
                        ? ov_.inferRemotePre(st.rungW, st.rungH, rgbInBuf->mem, st.rgbPre.mem, st.rgbOut.mem, rerr)
                        : ov_.inferRemote(st.rungW, st.rungH, rgbInBuf->mem, st.rgbOut.mem, rerr);
                    if (did) {
                        inferred = true;
                    } else {
                        if (!remoteWarned_) {
                            logWarn("RemoteContext inference failed (" + rerr + "); disabling remote sharing, host tensors retained");
                            remoteWarned_ = true;
                        }
                        ov_.disableRemote(rerr);
                    }
                }
                if (!inferred) {
                    const size_t nIn = static_cast<size_t>(3) * st.rungW * st.rungH;
                    std::vector<float> rungRgb(nIn);
                    if (!cl_.readBuffer(*rgbInBuf, rungRgb.data(), nIn * sizeof(float))) {
                        gpuOk = false;
                    } else {
                        std::vector<float> outRgb(static_cast<size_t>(3) * st.outW * st.outH);
                        if (!ov_.infer(st.rungW, st.rungH, rungRgb.data(), outRgb.data(), error)) {
                            throw std::runtime_error("learned upscale failed: " + error);
                        }
                        if (!cl_.writeBuffer(st.rgbOut, outRgb.data(), outRgb.size() * sizeof(float))) gpuOk = false;
                        else inferred = true;
                    }
                }
                auto tInfer = std::chrono::steady_clock::now();
                if (inferred) {
                    gpuOk = cl_.run("rgb_to_nv12",
                                    {ClEngine::Arg::buffer(st.rgbOut), ClEngine::Arg::buffer(st.reconY),
                                     ClEngine::Arg::buffer(st.reconUV), ClEngine::Arg::integer(st.outW),
                                     ClEngine::Arg::integer(st.outH)},
                                    {static_cast<size_t>(st.outW), static_cast<size_t>(st.outH)});
                    if (!gpuOk) logWarn("rgb_to_nv12 failed (rc=" + std::to_string(cl_.lastError()) + "); CPU conversion fallback");
                }
                auto tConvOut = std::chrono::steady_clock::now();
                auto updEma = [](double &ema, double v) { ema = ema == 0.0 ? v : ema * 0.9 + v * 0.1; };
                updEma(emaConvIn_, std::chrono::duration<double, std::milli>(tConvIn - segT0).count());
                updEma(emaInfer_, std::chrono::duration<double, std::milli>(tInfer - tConvIn).count());
                updEma(emaConvOut_, std::chrono::duration<double, std::milli>(tConvOut - tInfer).count());
                segT0 = tConvOut;
            }
            if (gpuOk) {
                recon.w = st.outW; recon.h = st.outH;
                recon.color = cleaned.color;
                recon.ts = cleaned.ts; recon.seq = cleaned.seq;
                recon.captureTime = cleaned.captureTime; recon.session = cleaned.session;
                recon.y.resize(static_cast<size_t>(st.outW) * st.outH);
                recon.uv.resize(static_cast<size_t>(st.outW) * (st.outH / 2));
                const auto downT0 = std::chrono::steady_clock::now();
                if (cl_.readBuffer(st.reconY, recon.y.data(), recon.y.size()) &&
                    cl_.readBuffer(st.reconUV, recon.uv.data(), recon.uv.size())) {
                    reconOnDevice = true;
                    lastDownloadMs_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - downT0).count();
                } else {
                    logWarn("reconstructed readback failed; CPU conversion fallback");
                    gpuOk = false;
                }
            }
            if (!gpuOk) {
                cleaned = frame;  // uncleaned source for the CPU fallback
                historyValid_ = false;
            }
        }
        if (!reconOnDevice) {
            std::vector<float> rgb = nv12ToRgbFloat(cleaned);
            std::vector<float> rungRgb(static_cast<size_t>(3) * st.rungW * st.rungH);
            if (st.rungW == cleaned.w && st.rungH == cleaned.h) {
                rungRgb = rgb;
            } else {
                resizeRgbBilinear(rgb.data(), cleaned.w, cleaned.h, rungRgb.data(), st.rungW, st.rungH);
            }
            std::vector<float> outRgb(static_cast<size_t>(3) * st.outW * st.outH);
            if (!ov_.infer(st.rungW, st.rungH, rungRgb.data(), outRgb.data(), error)) {
                throw std::runtime_error("learned upscale failed: " + error);
            }
            recon = rgb255ToNv12(outRgb.data(), st.outW, st.outH, cleaned.color);
            recon.ts = cleaned.ts; recon.seq = cleaned.seq;
            recon.captureTime = cleaned.captureTime; recon.session = cleaned.session;
            auto tCpuDone = std::chrono::steady_clock::now();
            auto updEma = [](double &ema, double v) { ema = ema == 0.0 ? v : ema * 0.9 + v * 0.1; };
            if (!useGpuConvert) {
                updEma(emaConvIn_, std::chrono::duration<double, std::milli>(tCpuDone - segT0).count() * 0.25);
                updEma(emaInfer_, std::chrono::duration<double, std::milli>(tCpuDone - segT0).count() * 0.7);
                updEma(emaConvOut_, std::chrono::duration<double, std::milli>(tCpuDone - segT0).count() * 0.05);
            }
            segT0 = tCpuDone;
        }

        // Post: detail + grade on reconstructed luma (OpenCL).
        NV12Frame output = recon;
        {
            DetailSettings s;
            {
                std::lock_guard<std::mutex> lk(settingsMutex_);
                s = settings_;
            }
            s.radius = 2;  // learned scale fixed by stage build (upstream preserves radius on reload)
            s.referenceRadius = 4;
            const bool doesGrade = s.blackPoint > 0 || s.whitePoint < 1 || s.contrast > 0 ||
                                   (s.stageDeband && s.grain > 0) || s.saturation != 1.0f;
            const bool doesDetail = s.sharpness > 0 || s.fine != 0 || s.micro != 0 || s.mid != 0 ||
                                    s.deblock > 0 || doesGrade;
            bool chromaGraded = false;
            bool chromaOnDevice = false;
            if (doesDetail && detailEnabled_) {
                const size_t outY = static_cast<size_t>(st.outW) * st.outH;
                bool postOk = reconOnDevice ? true : cl_.writeBuffer(st.reconY, recon.y.data(), outY);
                const ClBuffer *curY = &st.reconY;
                if (postOk) {
                    // gain normalisation + lobe clamp (upstream process())
                    auto curve = [](double r) { return 2.0 - std::log2(std::max(r, 1.0)) / 2.0; };
                    double scale = curve(s.radius) / std::max(curve(s.referenceRadius), 0.0001);
                    scale = std::clamp(scale, 0.25, 2.0);
                    const double lobeSpacing = static_cast<double>(s.lobeScale) * s.referenceRadius;
                    const float lobe = static_cast<float>(std::clamp(lobeSpacing / std::max(s.radius, 1), 0.12, 1.0));
                    postOk = cl_.run("detail_enhance_luma",
                                     {ClEngine::Arg::buffer(*curY), ClEngine::Arg::buffer(st.postY1),
                                      ClEngine::Arg::integer(st.outW), ClEngine::Arg::integer(st.outH),
                                      ClEngine::Arg::integer(st.outW), ClEngine::Arg::integer(s.radius),
                                      ClEngine::Arg::floating(s.sharpness * static_cast<float>(scale)),
                                      ClEngine::Arg::floating(s.fine * static_cast<float>(scale)),
                                      ClEngine::Arg::floating(s.micro), ClEngine::Arg::floating(lobe),
                                      ClEngine::Arg::floating(s.mid * static_cast<float>(scale)),
                                      ClEngine::Arg::floating(s.flatThreshold),
                                      ClEngine::Arg::floating(s.edgeThreshold),
                                      ClEngine::Arg::floating(s.deblock)},
                                     {static_cast<size_t>(st.outW), static_cast<size_t>(st.outH)});
                    if (postOk) curY = &st.postY1;
                }
                if (postOk && doesGrade) {
                    const float grainTerm = s.stageDeband ? std::max(0.0f, s.grain) : 0.0f;
                    const float phase = s.grainPhase > 0
                        ? std::fmod(static_cast<float>(frameIndex_), 64.0f) * 0.61803398875f : 0.0f;
                    postOk = cl_.run("grade_luma",
                                     {ClEngine::Arg::buffer(*curY), ClEngine::Arg::buffer(st.postY2),
                                      ClEngine::Arg::integer(st.outW), ClEngine::Arg::integer(st.outH),
                                      ClEngine::Arg::integer(st.outW),
                                      ClEngine::Arg::floating(s.blackPoint), ClEngine::Arg::floating(s.whitePoint),
                                      ClEngine::Arg::floating(s.contrast), ClEngine::Arg::floating(grainTerm),
                                      ClEngine::Arg::floating(phase), ClEngine::Arg::buffer(st.stats),
                                      ClEngine::Arg::integer(1)},
                                     {static_cast<size_t>(st.outW), static_cast<size_t>(st.outH)});
                    if (postOk) curY = &st.postY2;
                }
                // Chroma (upstream process()): perceptual Oklab saturation +
                // luma gain when stageOklab, else straight grade_chroma, else
                // copy through. Only reached when the detail/grade chain ran.
                const int ow = st.outW, oh = st.outH;
                const int cw = (ow + 1) / 2, chh = (oh + 1) / 2;
                const bool satActive = std::abs(s.saturation - 1.0f) > 0.001f;
                if (postOk && satActive && s.stageOklab) {
                    postOk = cl_.run("oklab_chroma",
                                     {ClEngine::Arg::buffer(st.reconUV), ClEngine::Arg::buffer(*curY),
                                      ClEngine::Arg::buffer(st.postUV1), ClEngine::Arg::buffer(st.gainMap),
                                      ClEngine::Arg::integer(cw), ClEngine::Arg::integer(chh),
                                      ClEngine::Arg::integer(2 * cw), ClEngine::Arg::integer(ow),
                                      ClEngine::Arg::integer(oh),
                                      ClEngine::Arg::floating(s.saturation),
                                      ClEngine::Arg::floating(s.skinProtect)},
                                     {static_cast<size_t>(cw), static_cast<size_t>(chh)});
                    if (postOk) {
                        postOk = cl_.run("apply_luma_gain",
                                         {ClEngine::Arg::buffer(*curY), ClEngine::Arg::buffer(st.gainMap),
                                          ClEngine::Arg::buffer(st.gainOut), ClEngine::Arg::integer(ow),
                                          ClEngine::Arg::integer(oh), ClEngine::Arg::integer(ow),
                                          ClEngine::Arg::integer(cw), ClEngine::Arg::integer(chh)},
                                         {static_cast<size_t>(ow), static_cast<size_t>(oh)});
                        if (postOk) { curY = &st.gainOut; chromaGraded = true; chromaOnDevice = true; }
                    }
                } else if (postOk && satActive) {
                    postOk = cl_.run("grade_chroma",
                                     {ClEngine::Arg::buffer(st.reconUV), ClEngine::Arg::buffer(st.postUV1),
                                      ClEngine::Arg::integer(cw), ClEngine::Arg::integer(chh),
                                      ClEngine::Arg::integer(2 * cw),
                                      ClEngine::Arg::floating(s.saturation)},
                                     {static_cast<size_t>(cw), static_cast<size_t>(chh)});
                    if (postOk) { chromaGraded = true; chromaOnDevice = true; }
                }
                if (postOk && curY != &st.reconY) {
                    const auto postDownT0 = std::chrono::steady_clock::now();
                    if (!cl_.readBuffer(*curY, output.y.data(), output.y.size())) postOk = false;
                    else lastDownloadMs_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - postDownT0).count();
                }
                if (postOk && chromaOnDevice) {
                    const ClBuffer &uvSrc = chromaGraded ? st.postUV1 : st.reconUV;
                    if (!cl_.readBuffer(uvSrc, output.uv.data(), output.uv.size())) postOk = false;
                    else {
                        chromaGraded = true;
                        if (curY == &st.gainOut) chromaGraded = true;
                    }
                }
                if (!postOk) {
                    logWarn("detail process failed (rc=" + std::to_string(cl_.lastError()) + "); using reconstructed frame");
                    output = recon;
                }
            }
        }

        const double preMs = std::chrono::duration<double, std::milli>(tAfterPre - started).count();
        {
            auto updEma = [](double &ema, double v) { ema = ema == 0.0 ? v : ema * 0.9 + v * 0.1; };
            auto tPostEnd = std::chrono::steady_clock::now();
            const double postMs = std::chrono::duration<double, std::milli>(tPostEnd - segT0).count();
            updEma(emaPre_, preMs);
            updEma(emaPost_, postMs);
            auto pushWin = [](std::vector<double> &v, double x) {
                v.push_back(x);
                if (v.size() > 120) v.erase(v.begin());
            };
            pushWin(profPre_, preMs);
            pushWin(profConvIn_, emaConvIn_);
            pushWin(profInfer_, emaInfer_);
            pushWin(profConvOut_, emaConvOut_);
            pushWin(profPost_, postMs);
            pushWin(profUpload_, lastUploadMs_);
            pushWin(profDownload_, lastDownloadMs_);
            if (debugLogging() && envFlag("LUCID_PROFILE") && (++profileFrames_ % 30) == 0) {
                auto pq = [](const std::vector<double> &v, double p) {
                    if (v.empty()) return 0.0;
                    std::vector<double> t = v;
                    std::sort(t.begin(), t.end());
                    size_t i = static_cast<size_t>(std::ceil(p / 100.0 * static_cast<double>(t.size()))) - 1;
                    if (i >= t.size()) i = t.size() - 1;
                    return t[i];
                };
                auto pv = [&](const char *name, const std::vector<double> &v) {
                    return std::string(name) + "=" + std::to_string(pq(v, 50.0)).substr(0, 5) + "/" +
                           std::to_string(pq(v, 95.0)).substr(0, 5);
                };
                std::string line = "profile p50/p95 ms: " + pv("pre", profPre_) + " " + pv("convIn", profConvIn_) +
                                   " " + pv("infer", profInfer_) + " " + pv("convOut", profConvOut_) + " " +
                                   pv("post", profPost_) + " " + pv("send", profSend_) + " " +
                                   pv("upload", profUpload_) + " " + pv("download", profDownload_) +
                                   " (remote=" + (ov_.remoteAvailable() ? "1" : "0") +
                                   " gpuconv=" + (gpuConvert() ? "1" : "0") +
                                   " n=" + std::to_string(profPre_.size()) + ")";
                logInfo(line);
                char ebuf[256];
                std::snprintf(ebuf, sizeof(ebuf),
                              "profile ema ms: pre=%.2f convIn=%.2f infer=%.2f convOut=%.2f post=%.2f send/pack=%.2f (remote=%d gpuconv=%d)",
                              emaPre_, emaConvIn_, emaInfer_, emaConvOut_, emaPost_, emaSend_,
                              ov_.remoteAvailable() ? 1 : 0, gpuConvert() ? 1 : 0);
                logInfo(ebuf);
            }
        }
        double elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        processingEMA_ = processingEMA_ == 0.0 ? elapsedMs : processingEMA_ * 0.9 + elapsedMs * 0.1;

        // Sender: LUCE packet with upstream send-size rule.
        const auto tSendStart = std::chrono::steady_clock::now();
        if (frame.session != session()) { publishStatsIfDue(); return; }
        NV12Frame sendFrame = output;
        auto [sw, sh] = sendSize(output.w, output.h, deliveryBoxWidth_.load());
        if (sw != output.w || sh != output.h) {
            NV12Frame scaled;
            scaled.w = sw; scaled.h = sh;
            scaled.y.resize(static_cast<size_t>(sw) * sh);
            resizePlaneBilinear(output.y.data(), output.w, output.h, scaled.y.data(), sw, sh);
            // UV: deinterleave, resize each plane, reinterleave.
            const int ow2 = output.w / 2, oh2 = output.h / 2, sw2 = sw / 2, sh2 = sh / 2;
            scaled.uv.resize(static_cast<size_t>(sw) * (sh / 2));
            std::vector<uint8_t> cb(static_cast<size_t>(ow2) * oh2), cr(static_cast<size_t>(ow2) * oh2);
            for (size_t i = 0; i < static_cast<size_t>(ow2) * oh2; ++i) {
                cb[i] = output.uv[i * 2];
                cr[i] = output.uv[i * 2 + 1];
            }
            std::vector<uint8_t> cb2(static_cast<size_t>(sw2) * sh2), cr2(static_cast<size_t>(sw2) * sh2);
            resizePlaneBilinear(cb.data(), ow2, oh2, cb2.data(), sw2, sh2);
            resizePlaneBilinear(cr.data(), ow2, oh2, cr2.data(), sw2, sh2);
            for (size_t i = 0; i < static_cast<size_t>(sw2) * sh2; ++i) {
                scaled.uv[i * 2] = cb2[i];
                scaled.uv[i * 2 + 1] = cr2[i];
            }
            scaled.color = output.color;
            scaled.ts = output.ts; scaled.seq = output.seq;
            scaled.captureTime = output.captureTime; scaled.session = output.session;
            sendFrame = std::move(scaled);
        }

        Json hdr = Json::makeObject();
        hdr.set("session", Json::makeString(sendFrame.session));
        hdr.set("w", Json::makeNumber(sendFrame.w));
        hdr.set("h", Json::makeNumber(sendFrame.h));
        hdr.set("seq", Json::makeNumber(static_cast<double>(sendFrame.seq)));
        hdr.set("ts", Json::makeNumber(sendFrame.ts));
        if (sendFrame.captureTime) hdr.set("captureTime", Json::makeNumber(*sendFrame.captureTime));
        hdr.set("format", Json::makeString("NV12"));
        hdr.set("colorSpace", sendFrame.color.toJson());
        std::string hdrText = stringifyJson(hdr);

        std::vector<uint8_t> packet;
        packet.reserve(8 + hdrText.size() + sendFrame.y.size() + sendFrame.uv.size());
        putBE32(packet, 0x4C554345);  // LUCE
        putBE32(packet, static_cast<uint32_t>(hdrText.size()));
        packet.insert(packet.end(), hdrText.begin(), hdrText.end());
        packet.insert(packet.end(), sendFrame.y.begin(), sendFrame.y.end());
        packet.insert(packet.end(), sendFrame.uv.begin(), sendFrame.uv.end());
        {
            double sendMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tSendStart).count();
            emaSend_ = emaSend_ == 0.0 ? sendMs : emaSend_ * 0.9 + sendMs * 0.1;
            profSend_.push_back(sendMs);
            if (profSend_.size() > 120) profSend_.erase(profSend_.begin());
        }

        if (onPacket_) onPacket_(sendFrame.session, std::move(packet));
        outputFrames_++;
        lastError_.clear();
        {
            std::lock_guard<std::mutex> lk(statsMutex_);
            stats_.lastError.reset();
            stats_.outputWidth = sendFrame.w;
            stats_.outputHeight = sendFrame.h;
        }
        if (!producedFrame_) {
            producedFrame_ = true;
            if (onFirstFrame_) onFirstFrame_();
        }
    } catch (const std::exception &e) {
        recordError(e.what());
        logWarn(std::string("pipeline error: ") + e.what());
    }
    publishStatsIfDue();
}

}  // namespace lucid
