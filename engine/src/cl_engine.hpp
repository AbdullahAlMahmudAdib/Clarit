#pragma once
// Thin OpenCL host wrapper for lucid-engine: one context/queue, per-kernel
// programs (plane.h prepended at build), move-only buffer RAII.
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "cl_min.h"

namespace lucid {

struct ClBuffer {
    cl_mem mem = nullptr;
    size_t bytes = 0;
    ClBuffer() = default;
    explicit ClBuffer(cl_mem m, size_t b) : mem(m), bytes(b) {}
    ~ClBuffer();
    ClBuffer(const ClBuffer &) = delete;
    ClBuffer &operator=(const ClBuffer &) = delete;
    ClBuffer(ClBuffer &&o) noexcept : mem(o.mem), bytes(o.bytes) { o.mem = nullptr; o.bytes = 0; }
    ClBuffer &operator=(ClBuffer &&o) noexcept {
        if (this != &o) { reset(); mem = o.mem; bytes = o.bytes; o.mem = nullptr; o.bytes = 0; }
        return *this;
    }
    void reset();
    bool valid() const { return mem != nullptr; }
};

class ClEngine {
public:
    bool init(std::string &error);
    bool available() const { return context_ != nullptr; }
    const std::string &deviceName() const { return deviceName_; }
    const std::string &driverVersion() const { return driverVersion_; }
    uint64_t globalMemBytes() const { return globalMem_; }

    // shaderSource: full source for one kernel file (plane.h already
    // prepended by caller). Programs are stored by kernel name.
    bool loadKernel(const std::string &name, const std::string &shaderSource, std::string &error);
    bool hasKernel(const std::string &name) const { return kernels_.count(name) > 0; }

    ClBuffer makeBuffer(size_t bytes);
    ClBuffer makeBufferWithData(const void *data, size_t bytes);
    bool writeBuffer(const ClBuffer &buf, const void *data, size_t bytes);
    bool readBuffer(const ClBuffer &buf, void *data, size_t bytes);
    bool copyBuffer(const ClBuffer &dst, const ClBuffer &src, size_t bytes);

    struct Arg {
        enum class Kind { Buffer, Int, UInt, Float } kind;
        cl_mem mem = nullptr;
        int64_t i = 0;
        uint32_t u = 0;
        float f = 0.0f;
        static Arg buffer(cl_mem m) { Arg a; a.kind = Kind::Buffer; a.mem = m; return a; }
        static Arg buffer(const ClBuffer &b) { return buffer(b.mem); }
        static Arg integer(int v) { Arg a; a.kind = Kind::Int; a.i = v; return a; }
        static Arg uint_(uint32_t v) { Arg a; a.kind = Kind::UInt; a.u = v; return a; }
        static Arg floating(float v) { Arg a; a.kind = Kind::Float; a.f = v; return a; }
    };

    // Enqueue + finish (synchronous, latency-oriented like the frame loop).
    // Returns kernel time in ms from event profiling when available.
    bool run(const std::string &name, const std::vector<Arg> &args,
             const std::vector<size_t> &globalSize, double *kernelMs = nullptr);

    cl_command_queue queue() const { return queue_; }
    cl_context context() const { return context_; }
    cl_device_id device() const { return device_; }
    int lastError() const { return lastError_; }

private:
    cl_context context_ = nullptr;
    cl_command_queue queue_ = nullptr;
    cl_device_id device_ = nullptr;
    std::string deviceName_, driverVersion_;
    uint64_t globalMem_ = 0;
    int lastError_ = 0;
    std::unordered_map<std::string, cl_kernel> kernels_;
    std::vector<cl_program> programs_;
};

}  // namespace lucid
