#include "cl_engine.hpp"

#include "util.hpp"

#include <cstring>

namespace lucid {

ClBuffer::~ClBuffer() { reset(); }
void ClBuffer::reset() {
    if (mem) { clReleaseMemObject(mem); mem = nullptr; bytes = 0; }
}

namespace {
std::string deviceInfoString(cl_device_id dev, cl_uint param) {
    char buf[1024];
    size_t got = 0;
    if (clGetDeviceInfo(dev, param, sizeof(buf) - 1, buf, &got) != CL_SUCCESS) return "";
    buf[std::min(got, sizeof(buf) - 1)] = '\0';
    return buf;
}
}  // namespace

bool ClEngine::init(std::string &error) {
    cl_uint nplat = 0;
    if (clGetPlatformIDs(0, nullptr, &nplat) != CL_SUCCESS || nplat == 0) {
        error = "no OpenCL platform found";
        return false;
    }
    std::vector<cl_platform_id> platforms(nplat);
    clGetPlatformIDs(nplat, platforms.data(), nullptr);
    cl_device_id device = nullptr;
    for (auto plat : platforms) {
        cl_uint ndev = 0;
        if (clGetDeviceIDs(plat, CL_DEVICE_TYPE_GPU, 0, nullptr, &ndev) == CL_SUCCESS && ndev > 0) {
            std::vector<cl_device_id> devs(ndev);
            clGetDeviceIDs(plat, CL_DEVICE_TYPE_GPU, ndev, devs.data(), nullptr);
            device = devs[0];
            break;
        }
    }
    if (!device) { error = "no OpenCL GPU device found"; return false; }
    device_ = device;
    deviceName_ = deviceInfoString(device, CL_DEVICE_NAME);
    driverVersion_ = deviceInfoString(device, CL_DRIVER_VERSION);
    cl_ulong mem = 0;
    clGetDeviceInfo(device, CL_DEVICE_GLOBAL_MEM_SIZE, sizeof(mem), &mem, nullptr);
    globalMem_ = mem;

    cl_int err = CL_SUCCESS;
    context_ = clCreateContext(nullptr, 1, &device_, nullptr, nullptr, &err);
    if (!context_ || err != CL_SUCCESS) { error = "clCreateContext failed (" + std::to_string(err) + ")"; return false; }
    cl_command_queue_properties props[] = {0};
    queue_ = clCreateCommandQueueWithProperties(context_, device_, props, &err);
    if (!queue_ || err != CL_SUCCESS) { error = "clCreateCommandQueue failed (" + std::to_string(err) + ")"; return false; }
    logInfo("OpenCL device: " + deviceName_ + " driver " + driverVersion_);
    return true;
}

bool ClEngine::loadKernel(const std::string &name, const std::string &shaderSource, std::string &error) {
    const char *src = shaderSource.c_str();
    size_t len = shaderSource.size();
    cl_int err = CL_SUCCESS;
    cl_program prog = clCreateProgramWithSource(context_, 1, &src, &len, &err);
    if (!prog) { error = "clCreateProgramWithSource(" + name + ") rc=" + std::to_string(err); return false; }
    cl_int rc = clBuildProgram(prog, 1, &device_, nullptr, nullptr, nullptr);
    if (rc != CL_SUCCESS) {
        char buf[8192];
        size_t got = 0;
        clGetProgramBuildInfo(prog, device_, CL_PROGRAM_BUILD_LOG, sizeof(buf) - 1, buf, &got);
        buf[std::min(got, sizeof(buf) - 1)] = '\0';
        error = "clBuildProgram(" + name + ") rc=" + std::to_string(rc) + ": " + buf;
        clReleaseProgram(prog);
        return false;
    }
    cl_kernel kernel = clCreateKernel(prog, name.c_str(), &err);
    if (!kernel) {
        error = "clCreateKernel(" + name + ") rc=" + std::to_string(err);
        clReleaseProgram(prog);
        return false;
    }
    programs_.push_back(prog);
    kernels_[name] = kernel;
    return true;
}

ClBuffer ClEngine::makeBuffer(size_t bytes) {
    cl_int err = CL_SUCCESS;
    cl_mem m = clCreateBuffer(context_, CL_MEM_READ_WRITE, bytes, nullptr, &err);
    lastError_ = err;
    if (!m || err != CL_SUCCESS) return ClBuffer{};
    return ClBuffer(m, bytes);
}

ClBuffer ClEngine::makeBufferWithData(const void *data, size_t bytes) {
    cl_int err = CL_SUCCESS;
    cl_mem m = clCreateBuffer(context_, CL_MEM_READ_WRITE | CL_MEM_COPY_HOST_PTR, bytes,
                              const_cast<void *>(data), &err);
    lastError_ = err;
    if (!m || err != CL_SUCCESS) return ClBuffer{};
    return ClBuffer(m, bytes);
}

bool ClEngine::writeBuffer(const ClBuffer &buf, const void *data, size_t bytes) {
    lastError_ = clEnqueueWriteBuffer(queue_, buf.mem, CL_TRUE, 0, bytes, data, 0, nullptr, nullptr);
    return lastError_ == CL_SUCCESS;
}

bool ClEngine::readBuffer(const ClBuffer &buf, void *data, size_t bytes) {
    lastError_ = clEnqueueReadBuffer(queue_, buf.mem, CL_TRUE, 0, bytes, data, 0, nullptr, nullptr);
    return lastError_ == CL_SUCCESS;
}

bool ClEngine::copyBuffer(const ClBuffer &dst, const ClBuffer &src, size_t bytes) {
    lastError_ = clEnqueueCopyBuffer(queue_, src.mem, dst.mem, 0, 0, bytes, 0, nullptr, nullptr);
    return lastError_ == CL_SUCCESS;
}

bool ClEngine::run(const std::string &name, const std::vector<Arg> &args,
                   const std::vector<size_t> &globalSize, double *kernelMs) {
    auto it = kernels_.find(name);
    if (it == kernels_.end()) { lastError_ = -1; return false; }
    cl_kernel kernel = it->second;
    for (size_t i = 0; i < args.size(); ++i) {
        const Arg &a = args[i];
        cl_int rc = CL_SUCCESS;
        switch (a.kind) {
            case Arg::Kind::Buffer: rc = clSetKernelArg(kernel, static_cast<cl_uint>(i), sizeof(cl_mem), &a.mem); break;
            case Arg::Kind::Int: {
                cl_int v = static_cast<cl_int>(a.i);
                rc = clSetKernelArg(kernel, static_cast<cl_uint>(i), sizeof(v), &v);
                break;
            }
            case Arg::Kind::UInt: {
                cl_uint v = a.u;
                rc = clSetKernelArg(kernel, static_cast<cl_uint>(i), sizeof(v), &v);
                break;
            }
            case Arg::Kind::Float: {
                float v = a.f;
                rc = clSetKernelArg(kernel, static_cast<cl_uint>(i), sizeof(v), &v);
                break;
            }
        }
        if (rc != CL_SUCCESS) { lastError_ = rc; return false; }
    }
    cl_event ev = nullptr;
    lastError_ = clEnqueueNDRangeKernel(queue_, kernel, static_cast<cl_uint>(globalSize.size()),
                                        nullptr, globalSize.data(), nullptr, 0, nullptr, &ev);
    if (lastError_ != CL_SUCCESS) return false;
    lastError_ = clFinish(queue_);
    if (kernelMs && ev) {
        cl_ulong start = 0, end = 0;
        if (clGetEventProfilingInfo(ev, CL_PROFILING_COMMAND_START, sizeof(start), &start, nullptr) == CL_SUCCESS &&
            clGetEventProfilingInfo(ev, CL_PROFILING_COMMAND_END, sizeof(end), &end, nullptr) == CL_SUCCESS && end > start) {
            *kernelMs = static_cast<double>(end - start) / 1.0e6;
        }
    }
    if (ev) clReleaseEvent(ev);
    return lastError_ == CL_SUCCESS;
}

}  // namespace lucid
