// Minimal CL/cl2.hpp stub for environments without the `opencl-headers`
// package. OpenVINO's intel_gpu/ocl header includes <CL/cl2.hpp> but only
// uses cl::Buffer / cl::Context / cl::Image2D conversion operators (plus a
// getImageInfo template in the NV12-image helper we do not call). This stub
// provides exactly those types over the raw C handles from cl_min.h.
// CMake only puts this directory on the include path when the system
// header is absent; with opencl-headers installed the real header wins
// in a system package build (Phase 8 decides the packaging dependency).
#pragma once

#include "cl_min.h"

#ifndef CL_IMAGE_WIDTH
#define CL_IMAGE_WIDTH 0x1013
#endif
#ifndef CL_IMAGE_HEIGHT
#define CL_IMAGE_HEIGHT 0x1014
#endif

namespace cl {

class Buffer {
public:
    Buffer() = default;
    Buffer(cl_mem m, bool) : handle_(m) {}
    cl_mem get() const { return handle_; }
    operator cl_mem() const { return handle_; }
private:
    cl_mem handle_ = nullptr;
};

class Context {
public:
    Context() = default;
    Context(cl_context c, bool) : handle_(c) {}
    cl_context get() const { return handle_; }
    operator cl_context() const { return handle_; }
private:
    cl_context handle_ = nullptr;
};

class Image2D {
public:
    Image2D() = default;
    Image2D(cl_mem m, bool) : handle_(m) {}
    cl_mem get() const { return handle_; }
    operator cl_mem() const { return handle_; }
    template <int Param>
    size_t getImageInfo() const { return 0; }  // NV12-image helper unused by lucid-engine
private:
    cl_mem handle_ = nullptr;
};

}  // namespace cl
