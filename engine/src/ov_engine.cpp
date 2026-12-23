#include "ov_engine.hpp"

#include "util.hpp"

#include <cstring>
#include <fstream>
#include <vector>

namespace lucid {

OvEngine::OvEngine(std::string modelsDir) : modelsDir_(std::move(modelsDir)) {
    if (auto p = envVar("LUCID_PRECISION")) precision_ = (*p == "fp32") ? "fp32" : "fp16";
    if (auto d = envVar("LUCID_DEVICE")) devicePref_ = (*d == "cpu" || *d == "gpu") ? *d : "auto";
}

std::vector<std::string> OvEngine::availableDevices() { return core_.get_available_devices(); }
void OvEngine::setDevicePreference(const std::string &pref) { devicePref_ = pref; }
void OvEngine::setPrecision(const std::string &prec) { precision_ = (prec == "fp32") ? "fp32" : "fp16"; }

void OvEngine::setRemoteContext(cl_context ctx) {
    if (!ctx) return;
    if (envVar("LUCID_REMOTE_TENSOR").value_or("1") == "0") {
        logInfo("RemoteContext sharing disabled by LUCID_REMOTE_TENSOR=0");
        return;
    }
    try {
        remoteCtx_ = ov::intel_gpu::ocl::ClContext(core_, ctx, 0);
        logInfo("OpenVINO RemoteContext created over shared OpenCL context");
    } catch (const std::exception &e) {
        logWarn(std::string("RemoteContext creation failed; host-copy path retained: ") + e.what());
        remoteCtx_.reset();
    }
}

void OvEngine::disableRemote(const std::string &reason) {
    logWarn("disabling RemoteContext sharing: " + reason);
    remoteCtx_.reset();
    std::lock_guard<std::mutex> lk(mutex_);
    cache_.clear();
}

std::shared_ptr<OvEngine::Compiled> OvEngine::compiledFor(int w, int h, std::string &error, bool hostOnly,
                                                           bool wantPre) {
    const bool wantRemote = !hostOnly && remoteCtx_.has_value() && devicePref_ != "cpu";
    const bool canPre = wantPre && wantRemote && precision_ == "fp16" &&
                        std::ifstream(modelsDir_ + "/lucidnano_" + std::to_string(w) + "x" +
                                      std::to_string(h) + "_fp16_pre.xml").good();
    const std::string key = std::to_string(w) + "x" + std::to_string(h) + "|" + precision_ + "|" +
                            devicePref_ + (wantRemote ? "|remote" : "|host") + (canPre ? "|pre" : "");
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (auto it = cache_.find(key); it != cache_.end()) return it->second;
    }
    const std::string xml = modelsDir_ + "/lucidnano_" + std::to_string(w) + "x" + std::to_string(h) +
                            "_" + precision_ + ".xml";
    // The two-input pre-unshuffle IR is an optional performance variant: it
    // has the same weights/ops/output; only the feat_extract convolution input
    // is fed from PixelUnshuffle(2) computed on the shared OpenCL queue.
    const std::string preXml = modelsDir_ + "/lucidnano_" + std::to_string(w) + "x" + std::to_string(h) +
                               "_fp16_pre.xml";
    auto compiled = std::make_shared<Compiled>();
    compiled->inputW = w;
    compiled->inputH = h;

    struct Attempt { std::string device; bool remote; };
    std::vector<Attempt> attempts;
    if (devicePref_ == "cpu") attempts = {{"CPU", false}};
    else if (devicePref_ == "gpu") {
        if (wantRemote) attempts.push_back({"GPU", true});
        attempts.push_back({"GPU", false});
    } else {
        if (wantRemote) attempts.push_back({"GPU", true});
        attempts.push_back({"GPU", false});
        attempts.push_back({"CPU", false});
    }

    std::string lastError;
    for (const auto &att : attempts) {
        try {
            // Prefer the pre-unshuffle variant only on remote GPU when the
            // file exists and precision is fp16 (it is a perf-only variant;
            // the original IR remains the fallback and the host/CPU path).
            bool usePre = att.remote && att.device == "GPU" && precision_ == "fp16" &&
                          !hostOnly && canPre;
            const std::string &useXml = usePre ? preXml : xml;
            auto model = core_.read_model(useXml);
            ov::AnyMap cfg;
            if (att.device == "GPU")
                cfg[ov::hint::performance_mode.name()] = ov::hint::PerformanceMode::LATENCY;
            compiled->model = att.remote ? core_.compile_model(model, *remoteCtx_, cfg)
                                         : core_.compile_model(model, att.device, cfg);
            compiled->request = compiled->model.create_infer_request();
            compiled->deviceUsed = att.device;
            compiled->remote = att.remote;
            compiled->preUnshuffle = usePre;
            logInfo("compiled lucidnano_" + std::to_string(w) + "x" + std::to_string(h) + " (" + precision_ +
                    ") on " + att.device + (att.remote ? " [remote]" : "") +
                    (usePre ? " [pre-unshuffle]" : ""));
            break;
        } catch (const std::exception &e) {
            lastError = e.what();
            logWarn("OpenVINO compile on " + att.device + (att.remote ? " (remote)" : "") + " failed for " + xml +
                    ": " + lastError);
        }
    }
    if (compiled->deviceUsed.empty()) { error = lastError; return nullptr; }

    // Warm up before first frame (approved perf plan item 2).
    try {
        if (compiled->remote) {
            // Remote warmup needs device buffers; pipeline allocates its own
            // per-frame buffers. Warm up by compiling only — first real
            // remote infer absorbs any lazy allocation (documented).
        } else {
            const size_t nIn = static_cast<size_t>(3) * w * h;
            std::vector<float> zeros(nIn, 0.0f);
            auto inTensor = ov::Tensor(ov::element::f32, {1, 3, static_cast<size_t>(h), static_cast<size_t>(w)}, zeros.data());
            compiled->request.set_input_tensor(0, inTensor);
            compiled->request.infer();
        }
    } catch (const std::exception &e) {
        logWarn(std::string("warmup failed: ") + e.what());
    }

    std::lock_guard<std::mutex> lk(mutex_);
    cache_[key] = compiled;
    return compiled;
}

bool OvEngine::infer(int rungW, int rungH, const float *rgbInput, float *rgbOutput255, std::string &error) {
    return inferHost(rungW, rungH, rgbInput, rgbOutput255, error);
}

bool OvEngine::inferHost(int rungW, int rungH, const float *rgbInput, float *rgbOutput255, std::string &error) {
    auto compiled = compiledFor(rungW, rungH, error, true);
    if (!compiled) return false;
    if (compiled->remote) { error = "internal: host infer on remote-compiled model"; return false; }
    try {
        auto inTensor = ov::Tensor(ov::element::f32,
                                   {1, 3, static_cast<size_t>(rungH), static_cast<size_t>(rungW)},
                                   const_cast<float *>(rgbInput));
        compiled->request.set_input_tensor(0, inTensor);
        compiled->request.infer();
        ov::Tensor out = compiled->request.get_output_tensor(0);
        const float *src = out.data<const float>();
        const size_t nOut = static_cast<size_t>(3) * (2 * rungW) * (2 * rungH);
        std::memcpy(rgbOutput255, src, nOut * sizeof(float));
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}

bool OvEngine::inferRemote(int rungW, int rungH, cl_mem rgbInputBuf, cl_mem rgbOutputBuf, std::string &error) {
    if (!remoteCtx_) { error = "RemoteContext not available"; return false; }
    auto compiled = compiledFor(rungW, rungH, error, false, false);
    if (!compiled) return false;
    if (!compiled->remote) { error = "model not compiled with RemoteContext"; return false; }
    if (compiled->preUnshuffle) { error = "internal: standard infer on pre-unshuffled model"; return false; }
    try {
        auto inTensor = remoteCtx_->create_tensor(ov::element::f32,
                                                  {1, 3, static_cast<size_t>(rungH), static_cast<size_t>(rungW)},
                                                  rgbInputBuf);
        auto outTensor = remoteCtx_->create_tensor(ov::element::f32,
                                                   {1, 3, static_cast<size_t>(2 * rungH), static_cast<size_t>(2 * rungW)},
                                                   rgbOutputBuf);
        compiled->request.set_input_tensor(0, inTensor);
        compiled->request.set_output_tensor(0, outTensor);
        compiled->request.infer();  // synchronous: host waits for completion
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}

bool OvEngine::preUnshuffleAvailable(int rungW, int rungH, int &inW, int &inH) {
    std::string err;
    if (precision_ != "fp16" || devicePref_ == "cpu" || !remoteCtx_.has_value()) return false;
    auto compiled = compiledFor(rungW, rungH, err, false, true);
    if (!compiled || !compiled->remote || !compiled->preUnshuffle) return false;
    inW = rungW; inH = rungH;
    return true;
}

bool OvEngine::inferRemotePre(int rungW, int rungH, cl_mem rgbInputBuf, cl_mem preInputBuf,
                              cl_mem rgbOutputBuf, std::string &error) {
    if (!remoteCtx_) { error = "RemoteContext not available"; return false; }
    auto compiled = compiledFor(rungW, rungH, error, false, true);
    if (!compiled) return false;
    if (!compiled->remote || !compiled->preUnshuffle) { error = "model not compiled with pre-unshuffle RemoteContext"; return false; }
    try {
        auto rgbIn = remoteCtx_->create_tensor(ov::element::f32,
                                               {1, 3, static_cast<size_t>(rungH), static_cast<size_t>(rungW)},
                                               rgbInputBuf);
        auto preIn = remoteCtx_->create_tensor(ov::element::f32,
                                               {1, 12, static_cast<size_t>(rungH / 2), static_cast<size_t>(rungW / 2)},
                                               preInputBuf);
        auto outTensor = remoteCtx_->create_tensor(ov::element::f32,
                                                   {1, 3, static_cast<size_t>(2 * rungH), static_cast<size_t>(2 * rungW)},
                                                   rgbOutputBuf);
        compiled->request.set_input_tensor(0, rgbIn);
        compiled->request.set_input_tensor(1, preIn);
        compiled->request.set_output_tensor(0, outTensor);
        compiled->request.infer();
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}

bool OvEngine::isRemoteCompiled(int rungW, int rungH) {
    std::string err;
    auto c = compiledFor(rungW, rungH, err);
    return c && c->remote;
}

}  // namespace lucid
