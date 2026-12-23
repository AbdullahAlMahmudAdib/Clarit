#pragma once
// Frame pipeline: newest-frame-wins queue -> preprocess (OpenCL) ->
// learned upscale (OpenVINO) -> detail process (OpenCL) -> LUCE packet.
// Port of upstream EnhancementPipeline stage order and error semantics:
// preprocess failure falls through uncleaned, post failure uses the
// reconstructed frame, upscale failure drops the frame with an error.
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "calibration.hpp"
#include "cl_engine.hpp"
#include "colour.hpp"
#include "ov_engine.hpp"
#include "tuning.hpp"

namespace lucid {

struct PipelineStats {
    double sourceFPS = 0;
    double outputFPS = 0;
    double processingMilliseconds = 0;
    int tileCount = 0;
    int outputWidth = 0;
    int outputHeight = 0;
    std::optional<std::string> lastError;
};

class FramePipeline {
public:
    using PacketHandler = std::function<void(const std::string &session, std::vector<uint8_t> packet)>;
    using StatsHandler = std::function<void(const PipelineStats &)>;
    using FirstFrameHandler = std::function<void()>;

    FramePipeline(OvEngine &ov, ClEngine &cl, const Calibration *calibration,
                  PacketHandler onPacket, StatsHandler onStats, FirstFrameHandler onFirstFrame);
    ~FramePipeline();

    bool initKernels(const std::string &shaderDir, std::string &error);
    void start();
    void stop();

    void enqueue(NV12Frame frame);
    void setSession(const std::string &session);
    void clearSession();
    std::string session() const;
    void updateSettings(const DetailSettings &settings);
    void setDetailEnabled(bool enabled) { detailEnabled_ = enabled; }
    void setGpuConvert(bool enabled) { gpuConvert_ = enabled; }
    // Host conversion requires a host-compiled inference request; recompile on
    // the next frame when toggling away from the remote GPU tensor path.
    void setHostInference(bool enabled) { hostInference_ = enabled; }
    bool gpuConvert() const { return gpuConvert_.load() && detailEnabled_.load(); }
    void setDeliveryBoxWidth(int width);
    PipelineStats stats() const { std::lock_guard<std::mutex> lk(statsMutex_); return stats_; }

private:
    struct Stage {
        int srcW = 0, srcH = 0, rungW = 0, rungH = 0, outW = 0, outH = 0;
        ClBuffer ySrc, uvSrc, yScratch, yClean, uvScratch, uvClean;
        ClBuffer hist[2];         // TAA + deblock_luma history pair (shared, upstream)
        ClBuffer rawHistFloat, prevRawUchar, field;
        ClBuffer reconY, postY1, postY2, stats;
        ClBuffer rgbSrc, rgbRung, rgbOut, reconUV;
        ClBuffer rgbPre;         // pre-unshuffle input [1,12,h/2,w/2] float CHW
        // Phase 4: loop filter / CDEF / chroma-grade scratch
        ClBuffer yPassA, yPassB;  // ping-pong for multi-pass luma (loop filter, CDEF)
        ClBuffer directions;      // cdef_direction float2 per 8x8 block
        ClBuffer postUV1, postUV2; // chroma scratch (interleaved UV)
        ClBuffer gainMap;         // oklab_chroma luma gain (float, chroma res)
        ClBuffer gainOut;         // apply_luma_gain destination (uchar, full res)
        bool allocOk = false;
    };

    void loop();
    void process(const NV12Frame &frame);
    bool ensureStage(const NV12Frame &frame, std::string &error);
    bool preprocess(const NV12Frame &frame, Stage &st, NV12Frame &cleaned, std::string &error);
    void publishStatsIfDue();
    void recordError(const std::string &error);
    ClBuffer &historyCurrent(Stage &st) { return st.hist[historyIndex_]; }
    ClBuffer &historyNext(Stage &st) { return st.hist[1 - historyIndex_]; }

    OvEngine &ov_;
    ClEngine &cl_;
    const Calibration *calibration_;
    PacketHandler onPacket_;
    StatsHandler onStats_;
    FirstFrameHandler onFirstFrame_;

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::optional<NV12Frame> pending_;
    bool queueClosed_ = false;

    mutable std::mutex sessionMutex_;
    std::string activeSession_;
    std::mutex settingsMutex_;
    DetailSettings settings_;
    std::atomic<bool> settingsResetHistory_{false};
    DetailSettings previousSettings_;
    std::atomic<int> deliveryBoxWidth_{1280};

    // Pipeline-thread-owned state:
    Stage stage_;
    bool producedFrame_ = false;
    uint32_t sourceFrames_ = 0, outputFrames_ = 0;
    double processingEMA_ = 0.0;
    std::chrono::steady_clock::time_point windowStart_ = std::chrono::steady_clock::now();
    std::string lastError_;
    int historyIndex_ = 0;
    bool historyValid_ = false;
    std::optional<double> historyTimestampSec_;
    uint32_t frameIndex_ = 0;

    mutable std::mutex statsMutex_;
    PipelineStats stats_;
    std::atomic<bool> detailEnabled_{true};
    std::atomic<bool> gpuConvert_{true};
    std::atomic<bool> hostInference_{false};
    // Pipeline-thread-owned cleaned-buffer refs set by preprocess().
    const ClBuffer *cleanYBuf_ = nullptr;
    const ClBuffer *cleanUvBuf_ = nullptr;
    // Stage timing EMAs + rolling P50/P95 samples (ms), pipeline thread only.
    double emaPre_ = 0, emaConvIn_ = 0, emaInfer_ = 0, emaConvOut_ = 0, emaPost_ = 0, emaSend_ = 0;
    double lastUploadMs_ = 0, lastDownloadMs_ = 0;
    std::vector<double> profPre_, profConvIn_, profInfer_, profConvOut_, profPost_, profSend_;
    std::vector<double> profUpload_, profDownload_;
    uint64_t profileFrames_ = 0;
    bool remoteWarned_ = false;
};

}  // namespace lucid
