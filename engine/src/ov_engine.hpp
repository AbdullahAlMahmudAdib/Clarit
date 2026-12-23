#pragma once
// OpenVINO inference wrapper: per-rung compiled models, GPU primary with
// CPU fallback, FP16 IR by default (forced FP32 available for comparison).
// Normal OV tensors in Phase 2; RemoteContext/RemoteTensor shared-buffer
// investigation is Phase 3 (see docs/phase1-report.md addendum).
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include <openvino/openvino.hpp>
#include <openvino/runtime/intel_gpu/ocl/ocl.hpp>

#include "cl_min.h"

namespace lucid {

class OvEngine {
public:
    struct Compiled {
        ov::CompiledModel model;
        ov::InferRequest request;
        std::string deviceUsed;
        bool remote = false;
        bool preUnshuffle = false;
        int inputW = 0, inputH = 0;
    };

    explicit OvEngine(std::string modelsDir);
    std::vector<std::string> availableDevices();
    void setDevicePreference(const std::string &pref);  // "auto"|"gpu"|"cpu"
    void setPrecision(const std::string &prec);          // "fp16"|"fp32"
    const std::string &devicePreference() const { return devicePref_; }
    const std::string &precision() const { return precision_; }

    // Attach a user OpenCL context for RemoteContext sharing (GPU only).
    // Enabled by default when a context is supplied; LUCID_REMOTE_TENSOR=0
    // disables. Failures fall back to normal GPU/CPU compilation.
    void setRemoteContext(cl_context ctx);
    bool remoteAvailable() const { return remoteCtx_.has_value(); }
    void disableRemote(const std::string &reason);

    // Synchronous inference. rgbInput: 1x3xHxW float32 [0,1];
    // rgbOutput255: 1x3x2Hx2W float32 [0,255] (ImageRange clamp in-graph).
    bool infer(int rungW, int rungH, const float *rgbInput, float *rgbOutput255, std::string &error);
    bool inferHost(int rungW, int rungH, const float *rgbInput, float *rgbOutput255, std::string &error);

    // Remote-tensor inference: wrap caller-owned cl_mem buffers (float
    // CHW, same shapes as infer()). Caller must ensure prior device work
    // producing the input is complete (our pipeline clFinish()es its
    // queue after each kernel); infer() itself is synchronous.
    bool inferRemote(int rungW, int rungH, cl_mem rgbInputBuf, cl_mem rgbOutputBuf, std::string &error);
    // Two-input pre-unshuffled model path: same network/output as inferRemote,
    // but the first convolution reads PixelUnshuffle(2) of the RGB input
    // (produced on the same OpenCL queue by pre_unshuffle.cl). The original
    // RGB input still feeds the in-graph bilinear baseline branch.
    bool preUnshuffleAvailable(int rungW, int rungH, int &inW, int &inH);
    bool inferRemotePre(int rungW, int rungH, cl_mem rgbInputBuf, cl_mem preInputBuf,
                        cl_mem rgbOutputBuf, std::string &error);
    bool isRemoteCompiled(int rungW, int rungH);

private:
    std::shared_ptr<Compiled> compiledFor(int w, int h, std::string &error, bool hostOnly = false,
                                          bool wantPre = false);
    std::string modelsDir_;
    std::string devicePref_ = "auto";
    std::string precision_ = "fp16";
    ov::Core core_;
    std::mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<Compiled>> cache_;
    std::optional<ov::intel_gpu::ocl::ClContext> remoteCtx_;
    bool remoteTried_ = false;
};

}  // namespace lucid
