#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "bridge.hpp"
#include "calibration.hpp"
#if LUCID_HAVE_DBUS
#include "dbus_service.hpp"
#endif
#include "capture.hpp"
#include "cl_engine.hpp"
#include "coordinator.hpp"
#include "json.hpp"
#include "ov_engine.hpp"
#include "pipeline.hpp"
#include "token_server.hpp"
#include "util.hpp"

namespace fs = std::filesystem;
using namespace lucid;

namespace {

std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }

std::string exeDir() {
    char buf[4096];
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return ".";
    buf[n] = '\0';
    return fs::path(buf).parent_path().string();
}

std::string findModelsDir(const std::string &arg) {
    std::vector<std::string> candidates;
    if (!arg.empty()) candidates.push_back(arg);
    if (auto e = envVar("LUCID_MODELS_DIR")) candidates.push_back(*e);
    const std::string exe = exeDir();
    candidates.push_back(exe + "/models/openvino");
    candidates.push_back(exe + "/../share/clarit/models/openvino");
    candidates.push_back(exe + "/share/clarit/models/openvino");
    candidates.push_back(exe + "/../share/lucid/models/openvino");
    candidates.push_back(exe + "/share/lucid/models/openvino");
    candidates.push_back("models/openvino");
    candidates.push_back(exe + "/../../models/openvino");
    candidates.push_back(exe + "/../../../models/openvino");
    for (const auto &c : candidates) {
        if (fs::exists(c + "/lucidnano_640x360_fp16.xml")) return c;
    }
    return candidates.empty() ? "models/openvino" : candidates[0];
}

std::string findShaderDir(const std::string &arg) {
    std::vector<std::string> candidates;
    if (!arg.empty()) candidates.push_back(arg);
    if (auto e = envVar("LUCID_SHADER_DIR")) candidates.push_back(*e);
    const std::string exe = exeDir();
    candidates.push_back(exe + "/../share/clarit/shaders");
    candidates.push_back(exe + "/../../share/clarit/shaders");
    candidates.push_back(exe + "/../share/lucid/shaders");
    candidates.push_back(exe + "/../../engine/shaders");
    candidates.push_back(exe + "/../../../engine/shaders");
    candidates.push_back("engine/shaders");
    candidates.push_back(exe + "/shaders");
    for (const auto &c : candidates) {
        if (fs::exists(c + "/deband_plane.cl")) return c;
    }
    return candidates.empty() ? "engine/shaders" : candidates[0];
}

}  // namespace

int main(int argc, char **argv) {
    std::string deviceOpt, modelsArg, shadersArg, precisionOpt;
    bool showVersion = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto starts = [&](const char *p) { return a.rfind(p, 0) == 0; };
        if (starts("--device=")) deviceOpt = a.substr(9);
        else if (starts("--models=")) modelsArg = a.substr(9);
        else if (starts("--shaders=")) shadersArg = a.substr(10);
        else if (starts("--precision=")) precisionOpt = a.substr(12);
        else if (a == "--version" || a == "-V") showVersion = true;
        else if (a == "--help" || a == "-h") {
            std::printf("clarit-engine 1.0.2 (Linux)\n"
                        "  --device=auto|gpu|cpu\n"
                        "  --precision=fp16|fp32\n"
                        "  --models=DIR    OpenVINO IR directory\n"
                        "  --shaders=DIR   OpenCL shader directory\n"
                        "Env: LUCID_BRIDGE_PORT, LUCID_TOKEN_PORT, LUCID_BRIDGE_TOKEN,\n"
                        "  LUCID_EPHEMERAL, LUCID_DEBUG, LUCID_PRECISION, LUCID_DEVICE,\n"
                        "  LUCID_MODELS_DIR, LUCID_SHADER_DIR, LUCID_TUNING, LUCID_STRENGTH\n");
            return 0;
        }
    }
    if (showVersion) { std::printf("clarit-engine 1.0.2 (Linux)\n"); return 0; }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    const std::string modelsDir = findModelsDir(modelsArg);
    const std::string shaderDir = findShaderDir(shadersArg);
    logInfo("models: " + modelsDir);
    logInfo("shaders: " + shaderDir);

    ClEngine cl;
    std::string clError;
    const bool clOk = cl.init(clError);
    if (!clOk) logWarn("OpenCL unavailable (" + clError + "); detail stages disabled");

    const std::string signature =
        calibrationSignature("lucidnano_", clOk ? cl.deviceName() : "unknown-gpu", clOk ? cl.globalMemBytes() : 0);
    std::optional<Calibration> calibrationValue = storedCalibration(signature);
    if (calibrationValue) logInfo("device calibration loaded (" + std::to_string(calibrationValue->measurements.size()) + " rungs)");
    const Calibration *calibrationPtr = calibrationValue ? &*calibrationValue : nullptr;

    OvEngine ov(modelsDir);
    if (clOk) ov.setRemoteContext(cl.context());
    if (!deviceOpt.empty()) ov.setDevicePreference(deviceOpt == "gpu" || deviceOpt == "cpu" ? deviceOpt : "auto");
    if (!precisionOpt.empty()) ov.setPrecision(precisionOpt);
    {
        auto devs = ov.availableDevices();
        std::string list;
        for (const auto &d : devs) { if (!list.empty()) list += ","; list += d; }
        logInfo("OpenVINO devices: [" + list + "] precision=" + ov.precision() + " preference=" + ov.devicePreference());
    }

    const uint16_t bridgePort = portFromEnv("LUCID_BRIDGE_PORT", 47811);
    const uint16_t tokenPort = portFromEnv("LUCID_TOKEN_PORT", 47812);
    const std::string token = issueToken();

    std::unique_ptr<Coordinator> coord;
    ScreenCapture capture;
    BridgeServer bridge(bridgePort, token,
        [&coord](BrowserVideoReport r) { if (coord) coord->onReport(std::move(r)); },
        [&coord](const std::set<std::string> &s) { if (coord) coord->onDisconnect(s); },
        [&coord](BridgeControl c) { if (coord) coord->onControl(std::move(c)); },
        [&coord](DecodedFrameMsg m) { if (coord) coord->onFrame(std::move(m)); },
        [&coord](PresentationMetrics m) { if (coord) coord->onPresentation(m); });

    FramePipeline pipeline(ov, cl, calibrationPtr,
        [&bridge, &coord, &capture](const std::string &session, std::vector<uint8_t> packet) {
            // Screen-capture fallback: the page cannot draw decoded frames, so
            // present the enhanced frame directly in the overlay instead of
            // sending LUCE to the page (upstream FramePresenter path).
            if (coord && coord->overlaySession(session) && packet.size() >= 8) {
                const uint32_t magic = (static_cast<uint32_t>(packet[0]) << 24) |
                                       (static_cast<uint32_t>(packet[1]) << 16) |
                                       (static_cast<uint32_t>(packet[2]) << 8) |
                                       static_cast<uint32_t>(packet[3]);
                const uint32_t hdrLen = (static_cast<uint32_t>(packet[4]) << 24) |
                                        (static_cast<uint32_t>(packet[5]) << 16) |
                                        (static_cast<uint32_t>(packet[6]) << 8) |
                                        static_cast<uint32_t>(packet[7]);
                if (magic == 0x4C554345 && 8 + static_cast<size_t>(hdrLen) <= packet.size()) {
                    const std::string hdrText(packet.begin() + 8, packet.begin() + 8 + hdrLen);
                    if (auto j = parseJson(hdrText)) {
                        const Json *jw = j->find("w"), *jh = j->find("h");
                        if (jw && jh && jw->isNumber() && jh->isNumber()) {
                            const int w = static_cast<int>(jw->number);
                            const int h = static_cast<int>(jh->number);
                            const size_t ysz = static_cast<size_t>(std::max(0, w)) * std::max(0, h);
                            const size_t uvsz = ysz / 2;
                            if (w >= 2 && h >= 2 && 8 + hdrLen + ysz + uvsz <= packet.size()) {
                                NV12Frame f;
                                f.w = w; f.h = h;
                                f.y.assign(packet.begin() + 8 + hdrLen, packet.begin() + 8 + hdrLen + ysz);
                                f.uv.assign(packet.begin() + 8 + hdrLen + ysz, packet.begin() + 8 + hdrLen + ysz + uvsz);
                                capture.presentEnhanced(f);
                                return;
                            }
                        }
                    }
                }
            }
            bridge.sendBinaryToSession(packet.data(), packet.size(), session);
        },
        [&coord](const PipelineStats &s) { if (coord) coord->onPipelineStats(s); },
        [&coord]() { if (coord) coord->onFirstFrame(); });

    bool detailOk = false;
    if (clOk) {
        std::string kerr;
        detailOk = pipeline.initKernels(shaderDir, kerr);
        if (!detailOk) logWarn("OpenCL kernels unavailable (" + kerr + "); detail stages disabled");
    }
    pipeline.setDetailEnabled(detailOk);
    if (envVar("LUCID_GPU_CONVERT").value_or("1") == "0") {
        pipeline.setGpuConvert(false);
        pipeline.setHostInference(true);
        logInfo("GPU colour conversion disabled by LUCID_GPU_CONVERT=0 (Phase 2 CPU path)");
    }

    {
        std::string berr;
        if (!bridge.start(berr)) {
            logWarn("Bridge failed to start: " + berr);
            g_stop = true;
        }
    }
    coord = std::make_unique<Coordinator>(bridge, pipeline, calibrationPtr, &capture);
    coord->start();
    pipeline.start();

#if LUCID_HAVE_DBUS
    // Phase 6: session-bus service for the separate lucid-ui process.
    // Non-fatal if the session bus is unavailable (headless engine).
    std::unique_ptr<EngineDbusService> dbusService = std::make_unique<EngineDbusService>(*coord);
    coord->setStatusListener(
        [&dbusService](const Json &s) { if (dbusService) dbusService->notifyStatus(s); });
    {
        std::string derr;
        if (!dbusService->start(derr)) logWarn("D-Bus UI service unavailable: " + derr);
    }
#endif

    TokenServer tokenServer(tokenPort, token);
    {
        std::string terr;
        if (!tokenServer.start(terr)) logWarn("token issuer failed: " + terr);
        else logInfo("Bridge token issuer on http://127.0.0.1:" + std::to_string(tokenPort) + "/token");
    }

    std::thread calibrationThread;
    const bool wantsCalibration = !calibrationValue && !ephemeralMode() && !envVar("LUCID_MODEL_STEM");
    if (wantsCalibration) {
        calibrationThread = std::thread([&, signature, modelsDir, shaderDir, precisionOpt, deviceOpt] {
            OvEngine mover(modelsDir);
            if (!deviceOpt.empty()) mover.setDevicePreference(deviceOpt == "gpu" || deviceOpt == "cpu" ? deviceOpt : "auto");
            if (!precisionOpt.empty()) mover.setPrecision(precisionOpt);
            // Measure the active pipeline path: GPU conversions when enabled
            // (own CL context/queue so the pipeline thread is undisturbed).
            ClEngine ccl;
            std::string cerr;
            bool useGpu = envVar("LUCID_GPU_CONVERT").value_or("1") != "0" && ccl.init(cerr);
            if (useGpu) {
                mover.setRemoteContext(ccl.context());
                auto loadConv = [&](const char *name) {
                    std::ifstream pin(shaderDir + "/plane.h");
                    std::ifstream in(shaderDir + "/" + name + ".cl");
                    if (!pin || !in) return false;
                    std::stringstream ss; ss << pin.rdbuf();
                    std::string src = ss.str();
                    std::stringstream sb; sb << in.rdbuf();
                    std::stringstream body(sb.str());
                    std::string line;
                    while (std::getline(body, line)) {
                        if (line.find("#include \"plane.h\"") != std::string::npos) continue;
                        src += line + "\n";
                    }
                    std::string kerr;
                    return ccl.loadKernel(name, src, kerr);
                };
                useGpu = loadConv("nv12_to_rgb") && loadConv("pre_unshuffle") &&
                         loadConv("resize_rgb") && loadConv("rgb_to_nv12");
                if (!useGpu) logWarn("calibration: conversion kernels unavailable; measuring CPU path");
            }
            auto timeWhole = [&mover, &ccl, useGpu](int w, int h) -> double {
                if (useGpu) {
                    const size_t yBytes = static_cast<size_t>(w) * h;
                    const size_t uvBytes = static_cast<size_t>(2 * ((w + 1) / 2)) * ((h + 1) / 2);
                    ClBuffer yB = ccl.makeBuffer(yBytes);
                    ClBuffer uvB = ccl.makeBuffer(uvBytes);
                    ClBuffer rgbB = ccl.makeBuffer(static_cast<size_t>(3) * w * h * sizeof(float));
                    ClBuffer preB = ccl.makeBuffer(static_cast<size_t>(12) * (w / 2) * (h / 2) * sizeof(float));
                    ClBuffer outB = ccl.makeBuffer(static_cast<size_t>(3) * (2 * w) * (2 * h) * sizeof(float));
                    ClBuffer recY = ccl.makeBuffer(static_cast<size_t>(2 * w) * (2 * h));
                    ClBuffer recUV = ccl.makeBuffer(static_cast<size_t>(2 * w) * h);
                    std::vector<uint8_t> fillY(yBytes, 128), fillUV(uvBytes, 128);
                    ccl.writeBuffer(yB, fillY.data(), fillY.size());
                    ccl.writeBuffer(uvB, fillUV.data(), fillUV.size());
                    auto runOnce = [&]() {
                        std::string err;
                        int preW = 0, preH = 0;
                        bool inferred = false;
                        if (mover.remoteAvailable() && mover.preUnshuffleAvailable(w, h, preW, preH)) {
                            if (!ccl.run("pre_unshuffle",
                                         {ClEngine::Arg::buffer(yB), ClEngine::Arg::buffer(uvB),
                                          ClEngine::Arg::buffer(rgbB), ClEngine::Arg::buffer(preB),
                                          ClEngine::Arg::integer(w), ClEngine::Arg::integer(h),
                                          ClEngine::Arg::integer(w), ClEngine::Arg::integer(2 * ((w + 1) / 2))},
                                         {static_cast<size_t>(w), static_cast<size_t>(h)}))
                                throw std::runtime_error("calibration pre_unshuffle failed");
                            if (mover.inferRemotePre(w, h, rgbB.mem, preB.mem, outB.mem, err)) inferred = true;
                        }
                        if (!inferred) {
                            if (!ccl.run("nv12_to_rgb",
                                         {ClEngine::Arg::buffer(yB), ClEngine::Arg::buffer(uvB), ClEngine::Arg::buffer(rgbB),
                                          ClEngine::Arg::integer(w), ClEngine::Arg::integer(h), ClEngine::Arg::integer(w),
                                          ClEngine::Arg::integer(2 * ((w + 1) / 2))},
                                         {static_cast<size_t>(w), static_cast<size_t>(h)}))
                                throw std::runtime_error("calibration nv12_to_rgb failed");
                            if (mover.remoteAvailable() && mover.inferRemote(w, h, rgbB.mem, outB.mem, err)) {
                                inferred = true;
                            } else {
                                std::vector<float> rgb(static_cast<size_t>(3) * w * h);
                                ccl.readBuffer(rgbB, rgb.data(), rgb.size() * sizeof(float));
                                std::vector<float> out(static_cast<size_t>(3) * (2 * w) * (2 * h));
                                if (!mover.infer(w, h, rgb.data(), out.data(), err)) throw std::runtime_error(err);
                                ccl.writeBuffer(outB, out.data(), out.size() * sizeof(float));
                                inferred = true;
                            }
                        }
                        if (!inferred) throw std::runtime_error("calibration infer failed");
                        if (!ccl.run("rgb_to_nv12",
                                     {ClEngine::Arg::buffer(outB), ClEngine::Arg::buffer(recY), ClEngine::Arg::buffer(recUV),
                                      ClEngine::Arg::integer(2 * w), ClEngine::Arg::integer(2 * h)},
                                     {static_cast<size_t>(2 * w), static_cast<size_t>(2 * h)}))
                            throw std::runtime_error("calibration rgb_to_nv12 failed");
                    };
                    runOnce(); runOnce(); runOnce();
                    auto t0 = std::chrono::steady_clock::now();
                    for (int i = 0; i < 10; ++i) runOnce();
                    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                    return ms / 10.0;
                }
                NV12Frame src;
                src.w = w; src.h = h;
                src.y.assign(static_cast<size_t>(w) * h, 128);
                src.uv.assign(static_cast<size_t>(2 * ((w + 1) / 2)) * ((h + 1) / 2), 128);
                src.color = VideoColorInfo::rec709();
                auto runOnce = [&]() {
                    std::vector<float> rgb = nv12ToRgbFloat(src);
                    std::vector<float> out(static_cast<size_t>(3) * (2 * w) * (2 * h));
                    std::string err;
                    if (!mover.infer(w, h, rgb.data(), out.data(), err))
                        throw std::runtime_error(err);
                    (void)rgb255ToNv12(out.data(), 2 * w, 2 * h, src.color);
                };
                runOnce(); runOnce(); runOnce();
                auto t0 = std::chrono::steady_clock::now();
                for (int i = 0; i < 10; ++i) runOnce();
                double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                return ms / 10.0;
            };
            std::vector<std::pair<int, int>> sizes;
            for (const auto &v : kBootstrapVariants) sizes.emplace_back(v.width, v.height);
            if (auto measured = measureCalibration(sizes, signature, timeWhole)) {
                saveCalibration(*measured);
                logInfo("device calibration measured and saved (" +
                        std::to_string(measured->measurements.size()) + " rungs)");
            } else {
                logWarn("device calibration measurement rejected; keeping bootstrap table");
            }
        });
    }

    logInfo("clarit-engine ready (bridge=" + std::to_string(bridgePort) + ", token=" + std::to_string(tokenPort) + ")");
    while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(200));

    logInfo("shutting down");
    if (calibrationThread.joinable()) calibrationThread.detach();
#if LUCID_HAVE_DBUS
    if (dbusService) dbusService->stop();
#endif
    coord->stop();
    pipeline.stop();
    bridge.stop();
    tokenServer.stop();
    return 0;
}
