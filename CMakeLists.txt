cmake_minimum_required(VERSION 3.20)
project(lucid_linux CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# OpenVINO: prefer a system installation; fall back to the user-space venv
# bundle used during development (.venv/.../openvino with include/, libs/
# and cmake/OpenVINOConfig.cmake). Packaging (Phase 8) will depend on a
# system OpenVINO instead.
if(NOT DEFINED OpenVINO_DIR AND EXISTS "${CMAKE_SOURCE_DIR}/.venv/lib/python3.14/site-packages/openvino/cmake/OpenVINOConfig.cmake")
  set(OpenVINO_DIR "${CMAKE_SOURCE_DIR}/.venv/lib/python3.14/site-packages/openvino/cmake")
endif()
find_package(OpenVINO REQUIRED)
find_package(Threads REQUIRED)

# Optional X11 backend for the screen-capture fallback (Phase 5). Uses the
# X11 development files already installed; no new packages are required. When
# they are absent the engine builds without the fallback and reports it as
# unavailable (same behaviour as Phase 4).
find_package(PkgConfig QUIET)
set(LUCID_HAVE_X11 OFF)
if(PkgConfig_FOUND)
  pkg_check_modules(LUCID_X11 QUIET x11 xext)
  if(LUCID_X11_FOUND)
    set(LUCID_HAVE_X11 ON)
  endif()
endif()

# Dev-tree OpenVINO libs live next to the config; add them to the runtime
# search path so the uninstalled binary runs from the build tree.
get_filename_component(_ov_prefix "${OpenVINO_DIR}" DIRECTORY)
set(_ov_libs "${_ov_prefix}/libs")

add_executable(lucid-engine
  engine/src/main.cpp
  engine/src/json.cpp
  engine/src/websocket.cpp
  engine/src/token_server.cpp
  engine/src/util.cpp
  engine/src/colour.cpp
  engine/src/tuning.cpp
  engine/src/calibration.cpp
  engine/src/cl_engine.cpp
  engine/src/ov_engine.cpp
  engine/src/bridge.cpp
  engine/src/pipeline.cpp
  engine/src/coordinator.cpp
  engine/src/capture.cpp
)
target_include_directories(lucid-engine PRIVATE engine/src)
if(LUCID_HAVE_X11)
  target_compile_definitions(lucid-engine PRIVATE LUCID_HAVE_X11=1)
  target_include_directories(lucid-engine PRIVATE ${LUCID_X11_INCLUDE_DIRS})
endif()
# OpenVINO's intel_gpu/ocl header includes <CL/cl2.hpp>; use the in-tree
# minimal stub only when the system opencl-headers package is absent.
if(NOT EXISTS "/usr/include/CL/cl2.hpp")
  target_include_directories(lucid-engine PRIVATE engine/include)
endif()
target_compile_options(lucid-engine PRIVATE -Wall -Wextra)
target_link_libraries(lucid-engine PRIVATE openvino::runtime Threads::Threads "-l:libOpenCL.so.1")
if(LUCID_HAVE_X11)
  target_link_libraries(lucid-engine PRIVATE ${LUCID_X11_LIBRARIES})
endif()
set_target_properties(lucid-engine PROPERTIES
  BUILD_RPATH "${_ov_libs}"
  INSTALL_RPATH "$ORIGIN/../lib/lucid:${_ov_libs}")

install(TARGETS lucid-engine RUNTIME DESTINATION bin)
install(DIRECTORY engine/shaders/ DESTINATION share/lucid/shaders FILES_MATCHING PATTERN "*.cl" PATTERN "plane.h")
install(DIRECTORY models/openvino/ DESTINATION share/lucid/models/openvino
        FILES_MATCHING PATTERN "*.xml" PATTERN "*.bin")
install(FILES packaging/systemd/lucid-engine.service DESTINATION lib/systemd/user)
