// Linux screen-capture fallback — X11 backend (see capture.hpp for the
// upstream mapping and platform limits).
//
// Compiled only when the build found X11 development files
// (LUCID_HAVE_X11); otherwise every method reports unavailable and the
// coordinator keeps its previous behaviour.
#include "capture.hpp"

#include "bridge.hpp"
#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#ifdef LUCID_HAVE_X11
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/shape.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <unistd.h>
#endif

namespace lucid {

#ifdef LUCID_HAVE_X11
namespace {

constexpr int kMinBrowserW = 200, kMinBrowserH = 150;
constexpr double kFrameMatchTolerance = 48.0;

std::string toLower(std::string s) {
    for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string windowName(Display *d, Window w) {
    // _NET_WM_NAME (UTF8) preferred, then WM_NAME.
    Atom netWmName = XInternAtom(d, "_NET_WM_NAME", False);
    Atom utf8 = XInternAtom(d, "UTF8_STRING", False);
    Atom type = None; int format = 0; unsigned long n = 0, after = 0; unsigned char *data = nullptr;
    if (XGetWindowProperty(d, w, netWmName, 0, 1024, False, utf8, &type, &format, &n, &after, &data) == Success && data) {
        std::string s(reinterpret_cast<char *>(data), n);
        XFree(data);
        return s;
    }
    char *name = nullptr;
    if (XFetchName(d, w, &name) && name) {
        std::string s(name);
        XFree(name);
        return s;
    }
    return {};
}

std::string windowClass(Display *d, Window w) {
    XClassHint hint{};
    if (XGetClassHint(d, w, &hint)) {
        std::string s = (hint.res_name ? hint.res_name : "");
        if (hint.res_class) { s += " "; s += hint.res_class; }
        if (hint.res_name) XFree(hint.res_name);
        if (hint.res_class) XFree(hint.res_class);
        return s;
    }
    return {};
}

bool classMatchesBrowser(const std::string &cls, const std::string &browser) {
    const std::string c = toLower(cls), b = toLower(browser);
    auto has = [&](const char *k) { return c.find(k) != std::string::npos; };
    if (b.find("chrome") != std::string::npos || b == "chromium") return has("chrome") || has("chromium");
    if (b.find("edge") != std::string::npos) return has("edge") || has("chrome");
    if (b.find("safari") != std::string::npos) return has("safari");
    if (b.find("brave") != std::string::npos) return has("brave");
    if (b.find("arc") != std::string::npos) return has("arc");
    return has("chrome") || has("chromium") || has("safari") || has("edge") || has("firefox");
}

struct WinInfo {
    Window id = 0;              // client window (capture target)
    std::string title, cls;
    int fx = 0, fy = 0, fw = 0, fh = 0;   // top-level frame bounds, root coords
    int cx = 0, cy = 0, cw = 0, ch = 0;   // client origin/size, root coords
};

void collectClients(Display *d, Window w, Window root, int fx, int fy, int fw, int fh,
                    int depth, std::vector<WinInfo> &out) {
    if (depth > 5) return;
    XWindowAttributes a;
    if (!XGetWindowAttributes(d, w, &a) || a.map_state != IsViewable) return;
    std::string cls = windowClass(d, w);
    if (!cls.empty()) {
        int ax = 0, ay = 0;
        Window child = 0;
        if (XTranslateCoordinates(d, w, root, 0, 0, &ax, &ay, &child)) {
            WinInfo wi;
            wi.id = w;
            wi.cls = cls;
            wi.title = windowName(d, w);
            wi.fx = fx; wi.fy = fy; wi.fw = fw; wi.fh = fh;
            wi.cx = ax; wi.cy = ay; wi.cw = a.width; wi.ch = a.height;
            out.push_back(std::move(wi));
        }
    }
    Window r = 0, p = 0, *kids = nullptr;
    unsigned n = 0;
    if (XQueryTree(d, w, &r, &p, &kids, &n)) {
        for (unsigned i = 0; i < n; ++i)
            collectClients(d, kids[i], root, fx, fy, fw, fh, depth + 1, out);
        if (kids) XFree(kids);
    }
}

std::vector<WinInfo> listWindows(Display *d) {
    std::vector<WinInfo> out;
    const Window root = DefaultRootWindow(d);
    Window r = 0, p = 0, *kids = nullptr;
    unsigned n = 0;
    if (!XQueryTree(d, root, &r, &p, &kids, &n)) return out;
    for (unsigned i = 0; i < n; ++i) {
        XWindowAttributes a;
        if (!XGetWindowAttributes(d, kids[i], &a) || a.map_state != IsViewable) continue;
        int tx = 0, ty = 0;
        Window child = 0;
        if (!XTranslateCoordinates(d, kids[i], root, 0, 0, &tx, &ty, &child)) continue;
        const int tw = a.width + 2 * a.border_width;
        const int th = a.height + 2 * a.border_width;
        if (tw <= kMinBrowserW || th <= kMinBrowserH) continue;
        collectClients(d, kids[i], root, tx, ty, tw, th, 0, out);
    }
    if (kids) XFree(kids);
    return out;
}

bool clientGeometry(Display *d, Window win, int &x, int &y, int &w, int &h) {
    XWindowAttributes a;
    if (!XGetWindowAttributes(d, win, &a)) return false;
    int ax = 0, ay = 0;
    Window child = 0;
    if (!XTranslateCoordinates(d, win, DefaultRootWindow(d), 0, 0, &ax, &ay, &child)) return false;
    x = ax; y = ay; w = a.width; h = a.height;
    return true;
}

double frameDistance(const WinInfo &w, double rx, double ry, double rw, double rh) {
    return std::fabs(w.fx - rx) + std::fabs(w.fy - ry) + std::fabs(w.fw - rw) + std::fabs(w.fh - rh);
}

// BGRA (32-bit, from XShmGetImage) -> tight NV12 (video-range BT.709), 2x2 box chroma.
void bgraToNv12(const uint8_t *bgra, int stride, int w, int h, std::vector<uint8_t> &y, std::vector<uint8_t> &uv) {
    y.resize(static_cast<size_t>(w) * h);
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;
    uv.resize(static_cast<size_t>(cw) * ch * 2);
    const double kr = 0.2126, kb = 0.0722, kg = 1.0 - kr - kb;
    auto s = [&](int x, int yy) -> const uint8_t * {
        return bgra + static_cast<size_t>(yy) * stride + static_cast<size_t>(x) * 4;
    };
    for (int yy = 0; yy < h; ++yy) {
        for (int xx = 0; xx < w; ++xx) {
            const uint8_t *p = s(xx, yy);
            const double b = p[0] / 255.0, g = p[1] / 255.0, r = p[2] / 255.0;
            const double yl = kr * r + kg * g + kb * b;
            y[static_cast<size_t>(yy) * w + xx] = static_cast<uint8_t>(std::clamp(std::lrint(16.0 + 219.0 * yl), 0L, 255L));
        }
    }
    for (int yy = 0; yy < ch; ++yy) {
        for (int xx = 0; xx < cw; ++xx) {
            double sr = 0, sg = 0, sb = 0;
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const int sx = std::min(2 * xx + dx, w - 1), sy = std::min(2 * yy + dy, h - 1);
                    const uint8_t *p = s(sx, sy);
                    sb += p[0] / 255.0; sg += p[1] / 255.0; sr += p[2] / 255.0;
                }
            sr /= 4; sg /= 4; sb /= 4;
            const double yl = kr * sr + kg * sg + kb * sb;
            const double cb = (sb - yl) / (2.0 * (1.0 - kb));
            const double cr = (sr - yl) / (2.0 * (1.0 - kr));
            uint8_t *dst = uv.data() + (static_cast<size_t>(yy) * cw + xx) * 2;
            dst[0] = static_cast<uint8_t>(std::clamp(std::lrint(128.0 + 224.0 * cb), 0L, 255L));
            dst[1] = static_cast<uint8_t>(std::clamp(std::lrint(128.0 + 224.0 * cr), 0L, 255L));
        }
    }
}

// NV12 -> BGRA (XImage is 32-bit BGRX on little-endian X servers).
void nv12ToBgra(const uint8_t *y, const uint8_t *uv, int w, int h, uint8_t *bgra, int stride) {
    const double kr = 0.2126, kb = 0.0722, kg = 1.0 - kr - kb;
    const int cw = (w + 1) / 2;
    for (int yy = 0; yy < h; ++yy) {
        for (int xx = 0; xx < w; ++xx) {
            const double yl = (y[static_cast<size_t>(yy) * w + xx] - 16.0) / 219.0;
            const uint8_t *u = uv + (static_cast<size_t>(yy / 2) * cw + xx / 2) * 2;
            const double cb = (u[0] - 128.0) / 224.0, cr = (u[1] - 128.0) / 224.0;
            const double b = yl + cb * 2.0 * (1.0 - kb);
            const double r = yl + cr * 2.0 * (1.0 - kr);
            const double g = (yl - kr * r - kb * b) / kg;
            uint8_t *p = bgra + static_cast<size_t>(yy) * stride + static_cast<size_t>(xx) * 4;
            p[0] = static_cast<uint8_t>(std::clamp(std::lrint(b * 255.0), 0L, 255L));
            p[1] = static_cast<uint8_t>(std::clamp(std::lrint(g * 255.0), 0L, 255L));
            p[2] = static_cast<uint8_t>(std::clamp(std::lrint(r * 255.0), 0L, 255L));
            p[3] = 255;
        }
    }
}

// Physical-pixel rect of the video box inside the X window, mirroring
// BrowserVideoReport.windowLocalRect: the viewport sits below the browser
// chrome (and between symmetric side borders), so its origin is derived from
// the window size and the reported viewport (innerWidth/innerHeight, CSS px)
// scaled by dpr.
bool videoBoxFor(Display *d, Window win, const BrowserVideoReport &report,
                 int &bx, int &by, int &bw, int &bh) {
    if (!report.video) return false;
    int wx = 0, wy = 0, ww = 0, wh = 0;
    if (!clientGeometry(d, win, wx, wy, ww, wh)) return false;
    const double dpr = report.dpr > 0 ? report.dpr : 1.0;
    const double innerW = report.innerWidth > 0 ? report.innerWidth : ww / dpr;
    const double innerH = report.innerHeight > 0 ? report.innerHeight : wh / dpr;
    const double chromeLeft = std::max(0.0, (ww - innerW * dpr) / 2.0);
    const double chromeTop = std::max(0.0, wh - innerH * dpr);
    const auto &r = report.video->rect;
    bx = wx + static_cast<int>(std::lround(chromeLeft + r.x * dpr));
    by = wy + static_cast<int>(std::lround(chromeTop + r.y * dpr));
    bw = std::max(2, static_cast<int>(std::lround(r.w * dpr)));
    bh = std::max(2, static_cast<int>(std::lround(r.h * dpr)));
    return true;
}

// Bilinear resample of a BGRA image to out size (matches the video box
// scale from its physical size to the decoded capture/overlay size).
void resampleBgra(const uint8_t *src, int sw, int sh, int sstride,
                  std::vector<uint8_t> &dst, int dw, int dh) {
    dst.resize(static_cast<size_t>(dw) * dh * 4);
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    auto px = [&](int x, int y, int c) -> double {
        x = std::clamp(x, 0, sw - 1); y = std::clamp(y, 0, sh - 1);
        return src[static_cast<size_t>(y) * sstride + static_cast<size_t>(x) * 4 + c];
    };
    for (int y = 0; y < dh; ++y) {
        const double sy = (y + 0.5) * sh / dh - 0.5;
        const int y0 = static_cast<int>(std::floor(sy)), y1 = y0 + 1;
        const double fy = sy - y0;
        for (int x = 0; x < dw; ++x) {
            const double sx = (x + 0.5) * sw / dw - 0.5;
            const int x0 = static_cast<int>(std::floor(sx)), x1 = x0 + 1;
            const double fx = sx - x0;
            uint8_t *q = dst.data() + (static_cast<size_t>(y) * dw + x) * 4;
            for (int c = 0; c < 3; ++c) {
                const double v = (px(x0, y0, c) * (1 - fx) + px(x1, y0, c) * fx) * (1 - fy) +
                                 (px(x0, y1, c) * (1 - fx) + px(x1, y1, c) * fx) * fy;
                q[c] = static_cast<uint8_t>(std::clamp(std::lrint(v), 0L, 255L));
            }
            q[3] = 255;
        }
    }
}

}  // namespace
#endif  // LUCID_HAVE_X11

struct ScreenCapture::Impl {
#ifdef LUCID_HAVE_X11
    Impl() {
        capShm.shmid = -1;
        ovShm.shmid = -1;
        monitorThread = std::thread([this] { monitorLoop(); });
    }
    ~Impl() {
        monitorStop.store(true);
        if (monitorThread.joinable()) monitorThread.join();
    }
    Display *dpy = nullptr;
    int screen = 0;
    Window window = 0;
    // capture
    XShmSegmentInfo capShm{};
    XImage *capImg = nullptr;
    bool capShmAttached = false;
    // overlay
    Window overlay = 0;
    XShmSegmentInfo ovShm{};
    XImage *ovImg = nullptr;
    bool ovShmAttached = false;
    int ovW = 0, ovH = 0;
    bool overlayMapped = false;
    std::thread monitorThread;
    std::atomic<bool> monitorStop{false};
#endif
    std::mutex mu;
    std::thread thread;
    std::atomic<bool> running{false};
    std::atomic<bool> hidden{false};
    std::atomic<bool> overlayShowing{false};
    Window windowId = 0;

    // Programmed region (screen coords) + output size.
    int capX = 0, capY = 0, capW = 0, capH = 0;
    int outW = 0, outH = 0;
    FrameHandler onFrame;
    int64_t seq = 0;
    std::chrono::steady_clock::time_point lastPresented{};
    std::chrono::steady_clock::time_point lastFrame{};
    bool haveFrame = false;

    void captureLoop();
    void monitorLoop();
    bool captureOne();
    void overlayShow(const uint8_t *bgra, int w, int h);
    void overlayHideLocked();
    void overlayCreateLocked();
    void overlayDestroyLocked();
};

#ifdef LUCID_HAVE_X11
void ScreenCapture::Impl::overlayDestroyLocked() {
    if (!dpy) return;
    if (overlay) { XDestroyWindow(dpy, overlay); overlay = 0; }
    if (ovShmAttached) { XShmDetach(dpy, &ovShm); ovShmAttached = false; }
    if (ovImg) {
        if (ovImg->data) shmdt(ovImg->data);
        ovImg->data = nullptr;
        XDestroyImage(ovImg); ovImg = nullptr;
    }
    if (ovShm.shmid >= 0) { shmctl(ovShm.shmid, IPC_RMID, nullptr); ovShm.shmid = -1; }
    ovW = ovH = 0;
    overlayMapped = false;
    overlayShowing.store(false);
}

void ScreenCapture::Impl::overlayCreateLocked() {
    if (overlay || !dpy) return;
    XSetWindowAttributes at{};
    at.override_redirect = True;
    at.background_pixel = 0;
    at.border_pixel = 0;
    at.event_mask = StructureNotifyMask;
    overlay = XCreateWindow(dpy, DefaultRootWindow(dpy), 0, 0, 16, 9, 0, CopyFromParent,
                            InputOutput, CopyFromParent,
                            CWOverrideRedirect | CWBackPixel | CWBorderPixel | CWEventMask, &at);
    if (!overlay) return;
    XStoreName(dpy, overlay, "lucid-overlay");
    Atom above = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
    Atom state = XInternAtom(dpy, "_NET_WM_STATE", False);
    XChangeProperty(dpy, overlay, state, XA_ATOM, 32, PropModeReplace,
                    reinterpret_cast<unsigned char *>(&above), 1);
    // Click-through: an empty input shape means events fall through to the
    // browser underneath.
    XShapeCombineRectangles(dpy, overlay, ShapeInput, 0, 0, nullptr, 0, ShapeSet, Unsorted);
}

void ScreenCapture::Impl::overlayShow(const uint8_t *bgra, int w, int h) {
    if (!dpy || w < 2 || h < 2) return;
    if (!overlay) overlayCreateLocked();
    if (!overlay) return;
    if (w != ovW || h != ovH || !ovImg) {
        overlayDestroyLocked();
        overlayCreateLocked();
        ovImg = XShmCreateImage(dpy, DefaultVisual(dpy, screen), static_cast<unsigned>(DefaultDepth(dpy, screen)),
                                ZPixmap, nullptr, &ovShm, w, h);
        if (!ovImg) return;
        ovShm.shmid = shmget(IPC_PRIVATE, static_cast<size_t>(ovImg->bytes_per_line) * ovImg->height,
                             IPC_CREAT | 0600);
        if (ovShm.shmid < 0) { XDestroyImage(ovImg); ovImg = nullptr; return; }
        ovShm.shmaddr = ovImg->data = static_cast<char *>(shmat(ovShm.shmid, nullptr, 0));
        ovShm.readOnly = False;
        if (!XShmAttach(dpy, &ovShm)) {
            if (ovImg->data) shmdt(ovImg->data);
            ovImg->data = nullptr;
            XDestroyImage(ovImg); ovImg = nullptr;
            shmctl(ovShm.shmid, IPC_RMID, nullptr); ovShm.shmid = -1;
            return;
        }
        ovShmAttached = true;
        XSync(dpy, False);
        ovW = w; ovH = h;
    }
    for (int y = 0; y < h; ++y)
        std::memcpy(ovImg->data + static_cast<size_t>(y) * ovImg->bytes_per_line,
                    bgra + static_cast<size_t>(y) * w * 4, static_cast<size_t>(w) * 4);
    // Position the overlay over the video box (screen coordinates).
    XMoveResizeWindow(dpy, overlay, capX, capY, capW, capH);
    XShmPutImage(dpy, overlay, DefaultGC(dpy, screen), ovImg, 0, 0, 0, 0,
                 static_cast<unsigned>(w), static_cast<unsigned>(h), False);
    if (!overlayMapped) { XMapRaised(dpy, overlay); overlayMapped = true; }
    XFlush(dpy);
    // Publish ordering and buffer safety: XShmPutImage is asynchronous, so
    // wait for the server to finish reading ovImg before the next frame
    // memcpy overwrites it (F-06 tearing race). This also keeps other
    // clients from observing a newly mapped overlay before the first put
    // has been processed (a race the Phase 5 pixel check exposed).
    XSync(dpy, False);
}

void ScreenCapture::Impl::overlayHideLocked() {
    if (dpy && overlay && overlayMapped) {
        XUnmapWindow(dpy, overlay);
        XFlush(dpy);
        overlayMapped = false;
    }
}

bool ScreenCapture::Impl::captureOne() {
    if (!dpy || !windowId) return false;
    // Capture the whole video box at its physical size, then resample to the
    // decoded output size (upstream CaptureSession crops the video rect at the
    // decoded resolution).
    int wx0 = 0, wy0 = 0, ww0 = 0, wh0 = 0;
    if (!clientGeometry(dpy, windowId, wx0, wy0, ww0, wh0)) return false;
    const int wx = capX - wx0, wy = capY - wy0;
    const int aw = std::min(capW, ww0 - wx);
    const int ah = std::min(capH, wh0 - wy);
    if (wx < 0 || wy < 0 || aw < 2 || ah < 2) return false;
    if (!capImg || capImg->width != aw || capImg->height != ah) {
        if (capImg) {
            if (capShmAttached) { XShmDetach(dpy, &capShm); capShmAttached = false; }
            if (capImg->data) shmdt(capImg->data);
            capImg->data = nullptr;
            XDestroyImage(capImg); capImg = nullptr;
        }
        capImg = XShmCreateImage(dpy, DefaultVisual(dpy, screen), static_cast<unsigned>(DefaultDepth(dpy, screen)),
                                 ZPixmap, nullptr, &capShm, static_cast<unsigned>(aw), static_cast<unsigned>(ah));
        if (!capImg) return false;
        capShm.shmid = shmget(IPC_PRIVATE, static_cast<size_t>(capImg->bytes_per_line) * capImg->height,
                              IPC_CREAT | 0600);
        if (capShm.shmid < 0) { XDestroyImage(capImg); capImg = nullptr; return false; }
        capShm.shmaddr = capImg->data = static_cast<char *>(shmat(capShm.shmid, nullptr, 0));
        capShm.readOnly = False;
        if (!XShmAttach(dpy, &capShm)) {
            if (capImg->data) shmdt(capImg->data);
            capImg->data = nullptr;
            XDestroyImage(capImg); capImg = nullptr;
            shmctl(capShm.shmid, IPC_RMID, nullptr); capShm.shmid = -1;
            return false;
        }
        capShmAttached = true;
        XSync(dpy, False);
    }
    if (!XShmGetImage(dpy, windowId, capImg, wx, wy, AllPlanes)) return false;
    // MIT-SHM completion is asynchronous: the server writes the segment
    // after XShmGetImage returns. Sync so the first frame is not read from
    // the zero-initialised segment (black) and later frames do not lag one
    // capture behind.
    XSync(dpy, False);
    std::vector<uint8_t> bgra;
    if (aw != outW || ah != outH) {
        resampleBgra(reinterpret_cast<const uint8_t *>(capImg->data), aw, ah, capImg->bytes_per_line,
                     bgra, outW, outH);
    } else {
        bgra.resize(static_cast<size_t>(outW) * outH * 4);
        for (int y = 0; y < outH; ++y)
            std::memcpy(bgra.data() + static_cast<size_t>(y) * outW * 4,
                        capImg->data + static_cast<size_t>(y) * capImg->bytes_per_line,
                        static_cast<size_t>(outW) * 4);
    }
    CapturedNV12 frame;
    frame.w = outW; frame.h = outH;
    bgraToNv12(bgra.data(), outW * 4, outW, outH, frame.y, frame.uv);
    frame.seq = ++seq;
    frame.captureTimeMs = static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count()) / 1000.0;
    lastFrame = std::chrono::steady_clock::now();
    haveFrame = true;
    if (onFrame) onFrame(std::move(frame));
    return true;
}

void ScreenCapture::Impl::monitorLoop() {
    while (!monitorStop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        if (monitorStop.load()) break;
        std::lock_guard<std::mutex> lk(mu);
        // Stale-overlay watchdog for both capture-source and decoded-source
        // overlay sessions: presentEnhanced() keeps lastPresented fresh; if
        // the stream stalls for 400 ms, hide the last frame.
        if (overlayShowing.load() && !hidden.load() &&
            std::chrono::steady_clock::now() - lastPresented > std::chrono::milliseconds(400)) {
            overlayHideLocked();
            overlayShowing.store(false);
        }
    }
}

void ScreenCapture::Impl::captureLoop() {
    while (running.load()) {
        {
            std::lock_guard<std::mutex> lk(mu);
            captureOne();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(33));  // ~30 fps
    }
}
#endif  // LUCID_HAVE_X11

ScreenCapture::ScreenCapture() : impl_(std::make_unique<Impl>()) {}

ScreenCapture::~ScreenCapture() { stop(); }

bool ScreenCapture::platformAvailable(std::string *reason) {
#ifdef LUCID_HAVE_X11
    Display *d = XOpenDisplay(nullptr);
    if (!d) {
        if (reason) *reason = "no X11 display";
        return false;
    }
    XCloseDisplay(d);
    return true;
#else
    if (reason) *reason = "engine built without X11 support";
    return false;
#endif
}

bool ScreenCapture::findWindow(const BrowserVideoReport &report, std::string &reason) {
#ifdef LUCID_HAVE_X11
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->dpy) impl_->dpy = XOpenDisplay(nullptr);
    if (!impl_->dpy) { reason = "no X11 display"; return false; }
    auto wins = listWindows(impl_->dpy);
    std::vector<WinInfo> cand;
    for (auto &w : wins)
        if (classMatchesBrowser(w.cls, report.browser)) cand.push_back(w);
    if (cand.empty()) { reason = "Browser window not found"; return false; }
    // Title equality wins (closest frame among ties), then prefix, then frame
    // distance (upstream WindowTracker.matchWindow).
    const auto closest = [&](const std::vector<WinInfo> &v) -> const WinInfo * {
        const WinInfo *b = nullptr;
        double bd = 1e18;
        for (const auto &w : v) {
            const double d = frameDistance(w, report.screenX, report.screenY, report.outerWidth, report.outerHeight);
            if (d < bd) { bd = d; b = &w; }
        }
        return b;
    };
    std::vector<WinInfo> eq, pre;
    for (const auto &w : cand) {
        if (!report.title.empty() && w.title == report.title) eq.push_back(w);
        else if (!report.title.empty() && w.title.rfind(report.title, 0) == 0) pre.push_back(w);
    }
    Window chosen = 0;
    if (!eq.empty()) chosen = closest(eq)->id;
    else if (pre.size() == 1) chosen = pre[0].id;
    else if (!pre.empty()) chosen = closest(pre)->id;
    else {
        const WinInfo *best = closest(cand);
        if (best) {
            const double dist = frameDistance(*best, report.screenX, report.screenY, report.outerWidth, report.outerHeight);
            const double scale = std::max(1.0, (report.outerWidth + report.outerHeight) / 2.0);
            if (dist < std::min(kFrameMatchTolerance, scale * 0.05)) chosen = best->id;
        }
    }
    if (!chosen) { reason = "Browser window not found"; return false; }
    impl_->windowId = chosen;
    // Program the overlay box immediately so enhanced frames can be presented
    // in the overlay before/without starting the capture stream.
    if (report.video && !videoBoxFor(impl_->dpy, chosen, report,
                                     impl_->capX, impl_->capY, impl_->capW, impl_->capH)) {
        impl_->windowId = 0;
        reason = "window lost";
        return false;
    }
    return true;
#else
    reason = "engine built without X11 support";
    return false;
#endif
}

bool ScreenCapture::start(const BrowserVideoReport &report, int outW, int outH, FrameHandler onFrame,
                          std::string &reason) {
    stop();
#ifdef LUCID_HAVE_X11
    if (!impl_->windowId) {
        if (!findWindow(report, reason)) return false;
    }
    if (outW < 2 || outH < 2) { reason = "degenerate capture size"; return false; }
    if (!report.video) { reason = "report has no video"; return false; }
    // The video box in screen coordinates: viewport CSS rect -> physical.
    if (!impl_->dpy) impl_->dpy = XOpenDisplay(nullptr);
    if (!impl_->dpy) { reason = "no X11 display"; return false; }
    if (!videoBoxFor(impl_->dpy, impl_->windowId, report,
                     impl_->capX, impl_->capY, impl_->capW, impl_->capH)) {
        reason = "window lost";
        return false;
    }
    impl_->outW = outW; impl_->outH = outH;
    impl_->onFrame = std::move(onFrame);
    impl_->running.store(true);
    impl_->thread = std::thread([this] { impl_->captureLoop(); });
    return true;
#else
    (void)report; (void)outW; (void)outH; (void)onFrame;
    reason = "engine built without X11 support";
    return false;
#endif
}

void ScreenCapture::update(const BrowserVideoReport &report, int outW, int outH) {
#ifdef LUCID_HAVE_X11
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->dpy || !impl_->windowId || !report.video) return;
    videoBoxFor(impl_->dpy, impl_->windowId, report,
                impl_->capX, impl_->capY, impl_->capW, impl_->capH);
    if (outW >= 2 && outH >= 2) { impl_->outW = outW; impl_->outH = outH; }
#else
    (void)report; (void)outW; (void)outH;
#endif
}

void ScreenCapture::stop() {
#ifdef LUCID_HAVE_X11
    impl_->running.store(false);
    if (impl_->thread.joinable()) impl_->thread.join();
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->overlayDestroyLocked();
    if (impl_->capImg) {
        if (impl_->capShmAttached) { XShmDetach(impl_->dpy, &impl_->capShm); impl_->capShmAttached = false; }
        if (impl_->capImg->data) shmdt(impl_->capImg->data);
        impl_->capImg->data = nullptr;
        XDestroyImage(impl_->capImg); impl_->capImg = nullptr;
    }
    if (impl_->capShm.shmid >= 0) { shmctl(impl_->capShm.shmid, IPC_RMID, nullptr); impl_->capShm.shmid = -1; }
    if (impl_->dpy) { XCloseDisplay(impl_->dpy); impl_->dpy = nullptr; }
    impl_->windowId = 0;
    impl_->haveFrame = false;
    impl_->overlayShowing.store(false);
#else
    impl_->running.store(false);
    if (impl_->thread.joinable()) impl_->thread.join();
#endif
}

bool ScreenCapture::overlayAvailable() const { return impl_->windowId != 0; }
bool ScreenCapture::hasWindow() const { return impl_->windowId != 0; }
bool ScreenCapture::overlayShowing() const { return impl_->overlayShowing.load(); }

bool ScreenCapture::windowAlive() const {
#ifdef LUCID_HAVE_X11
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->dpy || !impl_->windowId) return false;
    XWindowAttributes a;
    return XGetWindowAttributes(impl_->dpy, impl_->windowId, &a) && a.map_state == IsViewable;
#else
    return false;
#endif
}

void ScreenCapture::presentEnhanced(const NV12Frame &frame) {
#ifdef LUCID_HAVE_X11
    if (frame.w < 2 || frame.h < 2) return;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->dpy || !impl_->windowId) return;
    if (impl_->hidden.load()) { impl_->overlayHideLocked(); impl_->overlayShowing.store(false); return; }
    std::vector<uint8_t> bgra(static_cast<size_t>(frame.w) * frame.h * 4);
    nv12ToBgra(frame.y.data(), frame.uv.data(), frame.w, frame.h, bgra.data(), frame.w * 4);
    const int tw = std::max(2, impl_->capW), th = std::max(2, impl_->capH);
    if (tw != frame.w || th != frame.h) {
        std::vector<uint8_t> scaled;
        resampleBgra(bgra.data(), frame.w, frame.h, frame.w * 4, scaled, tw, th);
        bgra = std::move(scaled);
    }
    impl_->overlayShow(bgra.data(), tw, th);
    impl_->lastPresented = std::chrono::steady_clock::now();
    impl_->overlayShowing.store(true);
#else
    (void)frame;
#endif
}

void ScreenCapture::setOverlayHidden(bool hidden) {
    impl_->hidden.store(hidden);
#ifdef LUCID_HAVE_X11
    if (hidden) {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->overlayHideLocked();
        impl_->overlayShowing.store(false);
    }
#else
    (void)hidden;
#endif
}

}  // namespace lucid
