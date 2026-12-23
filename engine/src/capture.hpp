#pragma once
// Linux screen-capture fallback — the closest reliable equivalent of the
// upstream ScreenCaptureKit window capture + shadow-layer overlay
// (upstream Lucid/Capture/CaptureSession.swift, Lucid/Overlay/*.swift).
//
// Upstream triggers this only when the page cannot draw decoded frames
// (no `frames`/`draws`, or 6 s with zero decoded frames): it matches the
// browser window, captures the video box at decoded resolution, runs the
// same pipeline and presents the enhanced frame in a borderless overlay
// window pinned over the video box.
//
// On Linux the equivalent is an X11 backend (Xlib/XShm/XComposite):
//   * window enumeration + title/class matching (WindowTracker.matchWindow),
//   * XShm window capture of the video box (CaptureSession),
//   * an override-redirect, input-transparent, always-on-top window pinned
//     over the video box (ShadowLayerWindow + ShadowLayerController).
//
// Platform limits (recorded in docs/parity-gaps.md):
//   * Wayland-native windows are invisible to X11; the portal ScreenCast
//     backend needs an interactive picker (Start blocks) and Wayland cannot
//     position a client window over another application's window.
//   * So the fallback is available when the browser is an X11/XWayland
//     client; otherwise `available()` is false and the coordinator reports
//     the same "Browser cannot provide decoded frames" status as before.
//
// No permission bypass: X11 window capture needs no system permission
// (same as any X11 client); nothing here reads other users' data or
// circumvents compositor security.
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <atomic>
#include <vector>

#include "colour.hpp"

namespace lucid {

struct BrowserVideoReport;

// One captured frame in the pipeline's normalised NV12 form.
struct CapturedNV12 {
    int w = 0, h = 0;
    std::vector<uint8_t> y, uv;
    double captureTimeMs = 0;   // wall-clock capture time (performance.timeOrigin-style)
    int64_t seq = 0;
};

class ScreenCapture {
public:
    using FrameHandler = std::function<void(CapturedNV12 &&frame)>;
    using EnhancedHandler = std::function<void(const NV12Frame &frame, const BrowserVideoReport &report)>;

    ScreenCapture();
    ~ScreenCapture();

    // True when an X11 display is reachable (compiled with X11 and DISPLAY set).
    static bool platformAvailable(std::string *reason = nullptr);

    // Starts capturing the video box at `outW`x`outH` (decoded resolution) and
    // emitting NV12 frames to `onFrame`. Returns false + reason on failure.
    bool start(const BrowserVideoReport &report, int outW, int outH, FrameHandler onFrame, std::string &reason);
    // Finds the browser window for a report (title equality/prefix, then frame
    // distance; owner class must match the browser). Returns false + reason.
    bool findWindow(const BrowserVideoReport &report, std::string &reason);
    bool hasWindow() const;
    // True while the matched window is still mapped/viewable.
    bool windowAlive() const;
    // Re-programs the video box/output size while running (follow).
    void update(const BrowserVideoReport &report, int outW, int outH);
    void stop();

    // Overlay presentation (when the page cannot draw): show the enhanced
    // frame over the video box; called from the pipeline thread.
    void presentEnhanced(const NV12Frame &frame);
    // Shows/hides the overlay (forced hidden while comparing).
    void setOverlayHidden(bool hidden);
    bool overlayShowing() const;
    // True once the overlay window exists.
    bool overlayAvailable() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace lucid
