// Phase 3 probe: OpenVINO RemoteContext (shared CL queue) + USM tensors.
// Verifies (1) buffer sharing correctness vs normal GPU compile,
// (2) no-shadow-copy behaviour by mutating the device buffer between
// infers with a fill kernel, (3) sync-infer latency remote vs normal.
// Exit 0 iff all checks pass.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <dlfcn.h>

#include <openvino/openvino.hpp>
#include <openvino/runtime/intel_gpu/ocl/ocl.hpp>

#include "../engine/src/cl_engine.hpp"

extern "C" {
typedef void *(*clGetExtensionFunctionAddress_fn)(const char *func_name);
// USM entry points are not exported by the NEO driver library; resolve
// them through the loader's extension lookup at runtime.
typedef void *(*clUSMAlloc_fn)(cl_context, cl_device_id, size_t, cl_uint, cl_uint, const void *, cl_int *);
typedef cl_int (*clUSMFree_fn)(cl_context, void *);
}
#define CL_MEM_TYPE_SHARED_INTEL 0x3022u
#define CL_QUEUE_DEVICE_PARAM 0x1094u

using namespace lucid;

static double medianMs(std::vector<double> ts) {
    std::sort(ts.begin(), ts.end());
    return ts[ts.size() / 2];
}

int main(int argc, char **argv) {
    const std::string modelPath = argc > 1 ? argv[1] : "models/openvino/lucidnano_640x360_fp16.xml";
    const int W = 640, H = 360;
    const size_t inNumel = static_cast<size_t>(3) * W * H;
    const size_t outNumel = static_cast<size_t>(3) * (2 * W) * (2 * H);

    ClEngine cl;
    std::string err;
    if (!cl.init(err)) { std::printf("CL_INIT_FAIL %s\n", err.c_str()); return 1; }
    std::printf("device=%s driver=%s\n", cl.deviceName().c_str(), cl.driverVersion().c_str());

    cl_context ctx = cl.context();
    cl_device_id dev = cl.device();

    ov::Core core;
    auto model = core.read_model(modelPath);
    ov::AnyMap cfg{{ov::hint::performance_mode.name(), ov::hint::PerformanceMode::LATENCY}};

    std::vector<float> input(inNumel);
    for (size_t i = 0; i < inNumel; ++i) input[i] = ((i * 37) % 251) / 255.0f;

    auto runSyncTimed = [&](ov::InferRequest &req, int reps) {
        std::vector<double> ts;
        for (int i = 0; i < reps; ++i) {
            auto t0 = std::chrono::steady_clock::now();
            req.infer();
            ts.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        return medianMs(ts);
    };

    // Normal GPU baseline
    auto compiledNormal = core.compile_model(model, "GPU", cfg);
    auto reqNormal = compiledNormal.create_infer_request();
    reqNormal.set_input_tensor(0, ov::Tensor(ov::element::f32, {1, 3, (size_t)H, (size_t)W}, input.data()));
    reqNormal.infer();
    std::vector<float> outNormal(outNumel);
    std::memcpy(outNormal.data(), reqNormal.get_output_tensor(0).data<const float>(), outNumel * sizeof(float));
    reqNormal.set_input_tensor(0, ov::Tensor(ov::element::f32, {1, 3, (size_t)H, (size_t)W}, input.data()));
    std::printf("normal_gpu p50=%.3f ms\n", runSyncTimed(reqNormal, 30));

    // Fill kernel (device-side mutation)
    const char *fillSrc =
        "__kernel void fillpat(__global float *p, uint n, uint seed) {"
        " uint i = get_global_id(0); if (i >= n) return;"
        " p[i] = (float)(((i + seed) * 37u) % 251u) / 255.0f; }";
    cl_int e = CL_SUCCESS;
    cl_program prog = clCreateProgramWithSource(ctx, 1, &fillSrc, nullptr, &e);
    if (!prog || e != CL_SUCCESS || clBuildProgram(prog, 1, &dev, nullptr, nullptr, nullptr) != CL_SUCCESS) {
        char buf[4096]; size_t got = 0;
        if (prog) clGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, sizeof(buf) - 1, buf, &got);
        std::printf("FILL_BUILD_FAIL create_rc=%d dev=%p log=%s\n", e, (void *)dev, buf);
        return 1;
    }
    cl_kernel kern = clCreateKernel(prog, "fillpat", &e);
    if (!kern) { std::printf("FILL_KERNEL_FAIL %d\n", e); return 1; }
    auto doFill = [&](cl_mem dst, uint seed) {
        cl_uint n = static_cast<cl_uint>(inNumel);
        clSetKernelArg(kern, 0, sizeof(cl_mem), &dst);
        clSetKernelArg(kern, 1, sizeof(cl_uint), &n);
        clSetKernelArg(kern, 2, sizeof(cl_uint), &seed);
        size_t gs = (inNumel + 255) / 256 * 256;
        clEnqueueNDRangeKernel(cl.queue(), kern, 1, nullptr, &gs, nullptr, 0, nullptr, nullptr);
        clFinish(cl.queue());
    };

    try {
        ov::intel_gpu::ocl::ClContext remoteCtx(core, ctx, 0);
        auto compiledRemote = core.compile_model(model, remoteCtx, cfg);
        auto reqRemote = compiledRemote.create_infer_request();

        ClBuffer inBuf = cl.makeBuffer(inNumel * sizeof(float));
        ClBuffer outBuf = cl.makeBuffer(outNumel * sizeof(float));
        doFill(inBuf.mem, 0);  // same pattern as host input
        auto inTensor = remoteCtx.create_tensor(ov::element::f32, {1, 3, (size_t)H, (size_t)W}, inBuf.mem);
        auto outTensor = remoteCtx.create_tensor(ov::element::f32, {1, 3, (size_t)(2 * H), (size_t)(2 * W)}, outBuf.mem);
        reqRemote.set_input_tensor(0, inTensor);
        reqRemote.set_output_tensor(0, outTensor);
        reqRemote.infer();
        std::vector<float> outRemote(outNumel);
        cl.readBuffer(outBuf, outRemote.data(), outNumel * sizeof(float));
        double mae = 0, mx = 0;
        for (size_t i = 0; i < outNumel; ++i) {
            double d = std::abs((double)outRemote[i] - (double)outNormal[i]);
            mae += d; mx = std::max(mx, d);
        }
        mae /= outNumel;
        std::printf("remote_vs_normal MAE=%.6f MAX=%.6f\n", mae, mx);

        doFill(inBuf.mem, 1000);  // mutate device buffer only
        reqRemote.infer();
        std::vector<float> outRemote2(outNumel);
        cl.readBuffer(outBuf, outRemote2.data(), outNumel * sizeof(float));
        double delta = 0;
        for (size_t i = 0; i < outNumel; ++i) delta += std::abs((double)outRemote2[i] - (double)outRemote[i]);
        delta /= outNumel;
        std::printf("remote_mutation_mean_abs_delta=%.4f (must be > 1.0 for true sharing)\n", delta);

        std::printf("remote_gpu p50=%.3f ms\n", runSyncTimed(reqRemote, 30));

        // USM probe (shared allocations), resolved dynamically
        cl_int e2 = CL_SUCCESS;
        void *dl = dlopen("libOpenCL.so.1", RTLD_NOW);
        auto extAddr = dl ? (clGetExtensionFunctionAddress_fn)dlsym(dl, "clGetExtensionFunctionAddress") : nullptr;
        auto pUSMAlloc = extAddr ? (clUSMAlloc_fn)extAddr("clUSMAlloc") : nullptr;
        auto pUSMFree = extAddr ? (clUSMFree_fn)extAddr("clUSMFree") : nullptr;
        void *usm = (pUSMAlloc && pUSMFree) ? pUSMAlloc(ctx, dev, inNumel * sizeof(float), 0, CL_MEM_TYPE_SHARED_INTEL, nullptr, &e2) : nullptr;
        if (!usm) {
            std::printf("usm_alloc UNAVAILABLE (loader ext lookup: alloc=%p free=%p rc=%d)\n",
                        (void *)pUSMAlloc, (void *)pUSMFree, e2);
        } else {
            std::memcpy(usm, input.data(), inNumel * sizeof(float));
            clFinish(cl.queue());  // host-fill fence before device reads it
            void *usmOut = pUSMAlloc(ctx, dev, outNumel * sizeof(float), 0, CL_MEM_TYPE_SHARED_INTEL, nullptr, &e2);
            auto usmTensor = remoteCtx.create_tensor(ov::element::f32, {1, 3, (size_t)H, (size_t)W}, usm);
            auto usmOutTensor = remoteCtx.create_tensor(ov::element::f32, {1, 3, (size_t)(2 * H), (size_t)(2 * W)}, usmOut);
            reqRemote.set_input_tensor(0, usmTensor);
            reqRemote.set_output_tensor(0, usmOutTensor);
            reqRemote.infer();
            clFinish(cl.queue());
            const float *op = static_cast<const float *>(usmOut);
            double mae2 = 0;
            for (size_t i = 0; i < outNumel; ++i) mae2 += std::abs((double)op[i] - (double)outNormal[i]);
            std::printf("usm_vs_normal MAE=%.6f\n", mae2 / outNumel);
            pUSMFree(ctx, usm);
            pUSMFree(ctx, usmOut);
        }
        bool ok = (mae < 1e-3) && (delta > 1.0);
        std::printf("REMOTE_PROBE_%s\n", ok ? "PASS" : "FAIL");
        return ok ? 0 : 2;
    } catch (const std::exception &ex) {
        std::printf("REMOTE_PROBE_FAIL exception: %s\n", ex.what());
        return 3;
    }
}
