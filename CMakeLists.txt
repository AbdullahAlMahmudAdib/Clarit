cmake_minimum_required(VERSION 3.20)
project(clarit_linux CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# OpenVINO: prefer a system installation; fall back to the user-space venv
# bundle used during development (.venv/.../openvino with include/, libs/
# and cmake/OpenVINOConfig.cmake). The Debian package bundles the runtime
# libraries into /usr/lib/clarit.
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
set(LUCID_HAVE_DBUS OFF)
set(LUCID_HAVE_UI OFF)
if(PkgConfig_FOUND)
  pkg_check_modules(LUCID_X11 QUIET x11 xext)
  if(LUCID_X11_FOUND)
    set(LUCID_HAVE_X11 ON)
  endif()
  # Phase 6: GIO provides the session-bus D-Bus service in the engine and
  # the client/tray interfaces in clarit-ui. libglib2.0-dev is already
  # installed on the target; without it the engine builds headless
  # (no D-Bus) and clarit-ui is skipped rather than failing the build.
  pkg_check_modules(LUCID_GIO QUIET gio-2.0)
  if(LUCID_GIO_FOUND)
    set(LUCID_HAVE_DBUS ON)
  endif()
  pkg_check_modules(LUCID_GTK4 QUIET gtk4)
  pkg_check_modules(LUCID_ADWAITA QUIET libadwaita-1)
  if(LUCID_GIO_FOUND AND LUCID_GTK4_FOUND AND LUCID_ADWAITA_FOUND)
    set(LUCID_HAVE_UI ON)
  endif()
endif()

# Dev-tree OpenVINO libs live next to the config; add them to the runtime
# search path so the uninstalled binary runs from the build tree.
get_filename_component(_ov_prefix "${OpenVINO_DIR}" DIRECTORY)
set(_ov_libs "${_ov_prefix}/libs")

set(LUCID_ENGINE_CORE_SOURCES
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
add_executable(clarit-engine
  engine/src/main.cpp
  ${LUCID_ENGINE_CORE_SOURCES}
)
if(LUCID_HAVE_DBUS)
  target_sources(clarit-engine PRIVATE engine/src/dbus_service.cpp)
  target_compile_definitions(clarit-engine PRIVATE LUCID_HAVE_DBUS=1)
  target_include_directories(clarit-engine PRIVATE ${LUCID_GIO_INCLUDE_DIRS})
endif()
target_include_directories(clarit-engine PRIVATE engine/src)
if(LUCID_HAVE_X11)
  target_compile_definitions(clarit-engine PRIVATE LUCID_HAVE_X11=1)
  target_include_directories(clarit-engine PRIVATE ${LUCID_X11_INCLUDE_DIRS})
endif()
# OpenVINO's intel_gpu/ocl header includes <CL/cl2.hpp>; use the in-tree
# minimal stub only when the system opencl-headers package is absent.
if(NOT EXISTS "/usr/include/CL/cl2.hpp")
  target_include_directories(clarit-engine PRIVATE engine/include)
endif()
target_compile_options(clarit-engine PRIVATE -Wall -Wextra)
target_link_libraries(clarit-engine PRIVATE openvino::runtime Threads::Threads "-l:libOpenCL.so.1")
if(LUCID_HAVE_DBUS)
  target_link_libraries(clarit-engine PRIVATE ${LUCID_GIO_LIBRARIES})
endif()
if(LUCID_HAVE_X11)
  target_link_libraries(clarit-engine PRIVATE ${LUCID_X11_LIBRARIES})
endif()
set_target_properties(clarit-engine PROPERTIES
  BUILD_RPATH "${_ov_libs}"
  INSTALL_RPATH "$ORIGIN/../lib/clarit")

# Targeted lifecycle regression tests for EngineDbusService (F-01/F-02).
option(LUCID_BUILD_TESTS "Build targeted lifecycle regression tests" OFF)
if(LUCID_BUILD_TESTS AND LUCID_HAVE_DBUS)
  add_executable(clarit-dbus-lifecycle-test
    tests/dbus_lifecycle_test.cpp
    ${LUCID_ENGINE_CORE_SOURCES}
    engine/src/dbus_service.cpp)
  target_compile_definitions(clarit-dbus-lifecycle-test PRIVATE LUCID_HAVE_DBUS=1)
  target_include_directories(clarit-dbus-lifecycle-test PRIVATE
    engine/src ${LUCID_GIO_INCLUDE_DIRS})
  if(LUCID_HAVE_X11)
    target_compile_definitions(clarit-dbus-lifecycle-test PRIVATE LUCID_HAVE_X11=1)
    target_include_directories(clarit-dbus-lifecycle-test PRIVATE ${LUCID_X11_INCLUDE_DIRS})
  endif()
  if(NOT EXISTS "/usr/include/CL/cl2.hpp")
    target_include_directories(clarit-dbus-lifecycle-test PRIVATE engine/include)
  endif()
  target_compile_options(clarit-dbus-lifecycle-test PRIVATE -Wall -Wextra)
  target_link_libraries(clarit-dbus-lifecycle-test PRIVATE
    openvino::runtime Threads::Threads "-l:libOpenCL.so.1" ${LUCID_GIO_LIBRARIES})
  if(LUCID_HAVE_X11)
    target_link_libraries(clarit-dbus-lifecycle-test PRIVATE ${LUCID_X11_LIBRARIES})
  endif()
  set_target_properties(clarit-dbus-lifecycle-test PROPERTIES
    BUILD_RPATH "${_ov_libs}")
endif()

if(LUCID_BUILD_TESTS)
  add_executable(clarit-colour-siting-test
    tests/colour_siting_test.cpp
    engine/src/colour.cpp
    engine/src/json.cpp)
  target_include_directories(clarit-colour-siting-test PRIVATE engine/src)
  target_compile_options(clarit-colour-siting-test PRIVATE -Wall -Wextra)
endif()

# Clarit control panel: the separate GTK4/libadwaita process. It talks to
# clarit-engine over the session D-Bus (internal compatibility interface
# org.lucid.Engine) and exports a StatusNotifierItem tray entry itself; no
# GTK3 appindicator library is used, so nothing here can drag GTK3 into the
# engine process.
if(LUCID_HAVE_UI)
  add_executable(clarit-ui ui/clarit_ui.cpp)
  target_compile_options(clarit-ui PRIVATE -Wall -Wextra)
  target_include_directories(clarit-ui PRIVATE
    ${LUCID_GTK4_INCLUDE_DIRS} ${LUCID_ADWAITA_INCLUDE_DIRS} ${LUCID_GIO_INCLUDE_DIRS})
  target_link_libraries(clarit-ui PRIVATE
    ${LUCID_GTK4_LIBRARIES} ${LUCID_ADWAITA_LIBRARIES} ${LUCID_GIO_LIBRARIES}
    Threads::Threads)
  set_target_properties(clarit-ui PROPERTIES
    BUILD_RPATH "${_ov_libs}")
  install(TARGETS clarit-ui RUNTIME DESTINATION bin)
  install(PROGRAMS packaging/clarit DESTINATION bin)
  install(FILES packaging/com.clarit.App.desktop DESTINATION share/applications)
  install(DIRECTORY ui/icons/hicolor/ DESTINATION share/icons/hicolor
          FILES_MATCHING PATTERN "*.svg" PATTERN "*.png")
  install(FILES packaging/systemd/clarit-ui.service DESTINATION lib/systemd/user)
else()
  message(STATUS "clarit-ui skipped: gtk4/libadwaita-1/gio-2.0 not all found via pkg-config")
endif()

install(TARGETS clarit-engine RUNTIME DESTINATION bin)
install(DIRECTORY engine/shaders/ DESTINATION share/clarit/shaders FILES_MATCHING PATTERN "*.cl" PATTERN "plane.h")
install(DIRECTORY models/openvino/ DESTINATION share/clarit/models/openvino
        FILES_MATCHING PATTERN "*.xml" PATTERN "*.bin")
install(FILES packaging/systemd/clarit.service DESTINATION lib/systemd/user)
install(DIRECTORY extension/clarit-companion/ DESTINATION share/clarit/extension)
install(FILES assets/CompanionSetup.html DESTINATION share/clarit)
install(DIRECTORY assets/TestSite/ DESTINATION share/clarit/TestSite)
install(FILES LICENSE NOTICE THIRD-PARTY-NOTICES.txt
        DESTINATION share/doc/clarit)
install(FILES licenses/OpenVINO-LICENSE.txt DESTINATION share/doc/clarit)
