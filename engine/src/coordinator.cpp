#include "coordinator.hpp"

#include "util.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace lucid {

Coordinator::Coordinator(BridgeServer &bridge, FramePipeline &pipeline, const Calibration *calibration,
                         ScreenCapture *capture)
    : bridge_(bridge), pipeline_(pipeline), calibration_(calibration), capture_(capture) {
    persisted_ = loadPersistedSettings();
    if (auto s = envVar("LUCID_STRENGTH")) persisted_.strength = strengthFromName(*s, persisted_.strength);
    tuning_ = Tuning::load();
    tuning_.apply(persisted_.strength);
}

bool Coordinator::captureAvailable() const {
    // LUCID_SCREEN_CAPTURE=0 disables the fallback (default: available).
    if (envVar("LUCID_SCREEN_CAPTURE").value_or("1") == "0") return false;
    return capture_ != nullptr && ScreenCapture::platformAvailable();
}

bool Coordinator::overlaySession(const std::string &session) const {
    std::lock_guard<std::recursive_mutex> lk(const_cast<std::recursive_mutex &>(mutex_));
    return session_ && session_->id == session && !session_->pageRenders;
}

void Coordinator::syncOverlayHidden() {
    // caller holds mutex_ (control/session paths); comparing_ or pageRenders
    // both force the overlay away (upstream setComparing + setPageRenders).
    if (!capture_) return;
    const bool hidden = comparing_ || !session_ || session_->pageRenders;
    capture_->setOverlayHidden(hidden);
}

Coordinator::~Coordinator() { stop(); }

void Coordinator::start() {
    if (running_.exchange(true)) return;
    reloadTuning();
    routerThread_ = std::thread([this] { routerLoop(); });
    timerThread_ = std::thread([this] { timerLoop(); });
    broadcastStatus();
}

void Coordinator::stop() {
    if (!running_.exchange(false)) return;
    {
        std::lock_guard<std::mutex> lk(routerMutex_);
        routerClosed_ = true;
    }
    routerCv_.notify_all();
    if (routerThread_.joinable()) routerThread_.join();
    if (timerThread_.joinable()) timerThread_.join();
    stopScreenCapture();
}

void Coordinator::routerLoop() {
    while (true) {
        std::optional<DecodedFrameMsg> msg;
        {
            std::unique_lock<std::mutex> lk(routerMutex_);
            routerCv_.wait(lk, [this] { return routerClosed_ || routerPending_.has_value(); });
            if (routerClosed_) return;
            msg = std::move(routerPending_);
            routerPending_.reset();
        }
        if (!msg) continue;
        auto frame = convertToNV12(msg->header, msg->payload.data(), msg->payload.size());
        if (frame) {
            bool use = true;
            bool centerChroma = false;
            {
                std::lock_guard<std::recursive_mutex> lk(mutex_);
                centerChroma = tuning_.stageSiting <= 0.5f;
                if (session_ && session_->id == frame->session) {
                    if (session_->usingScreenCapture) use = false;
                    else session_->decodedFrames++;
                } else if (session_) {
                    use = false;  // frame for another session
                }
            }
            if (use) {
                if (centerChroma) shiftChromaToCenter(*frame);
                pipeline_.enqueue(std::move(*frame));
            }
        }
    }
}

void Coordinator::onFrame(DecodedFrameMsg msg) {
    {
        std::lock_guard<std::mutex> lk(routerMutex_);
        if (routerClosed_) return;
        routerPending_ = std::move(msg);  // newest replaces pending
    }
    routerCv_.notify_one();
}

void Coordinator::timerLoop() {
    while (running_) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!running_) break;
        {
            std::lock_guard<std::recursive_mutex> lk(mutex_);
            auto now = std::chrono::steady_clock::now();
            std::vector<std::string> stale;
            for (const auto &[id, tr] : reports_)
                if (now - tr.received > std::chrono::seconds(3)) stale.push_back(id);
            for (const auto &id : stale) reports_.erase(id);
            evaluate();
            checkDecodeFallback();
            checkWindowAlive();
        }
        broadcastStatus();
    }
}

std::optional<std::string> Coordinator::ineligibilityReason(const BrowserVideoReport &report, bool keeping) const {
    if (report.type != "video" || !report.visible || !report.video) return std::string("Waiting for browser video");
    if (report.unsupportedReason) return report.unsupportedReason;
    const auto &v = *report.video;
    if (v.ended) return std::string("Video ended");
    if (v.pip) return std::string("Play video in the browser to enhance it");
    if (v.iw < 128 || v.ih < 72) return std::string("Waiting for video to load");
    if (!supportsSize(v.iw, v.ih, calibration_))
        return std::to_string(v.ih) + "p source · choose 720p or lower to enhance";
    if (v.rect.w < 200 || v.rect.h < 100) return std::string("Enlarge the video player to enhance it");
    const double factor = keeping ? 1.0 : 1.15;
    if (!(v.rect.w * report.dpr > static_cast<double>(v.iw) * factor))
        return std::string("Video already fits its display resolution");
    return std::nullopt;
}

std::optional<BrowserVideoReport> Coordinator::preferredReport(const std::vector<BrowserVideoReport> &reports,
                                                               const std::optional<std::string> &keepingId) const {
    std::optional<BrowserVideoReport> best;
    auto priority = [](const BrowserVideoReport &r) {
        int p = 0;
        if (r.video && !r.video->paused) p += 2;
        if (r.focused.value_or(false)) p += 1;
        return p;
    };
    for (const auto &r : reports) {
        const bool keeping = keepingId && r.session == *keepingId;
        if (!isEnhanceable(r, keeping)) continue;
        if (!best) { best = r; continue; }
        const int pa = priority(r), pb = priority(*best);
        bool take = false;
        if (pa != pb) take = pa > pb;
        else {
            const bool aCur = keepingId && r.session == *keepingId;
            const bool bCur = keepingId && best->session == *keepingId;
            if (aCur != bCur) take = aCur;
            else {
                const double aa = r.video ? r.video->rect.w * r.video->rect.h : 0;
                const double ba = best->video ? best->video->rect.w * best->video->rect.h : 0;
                take = aa == ba ? r.session < best->session : aa > ba;
            }
        }
        if (take) best = r;
    }
    return best;
}

std::string Coordinator::waitingStatus(const std::vector<BrowserVideoReport> &reports) const {
    std::vector<BrowserVideoReport> visible;
    for (const auto &r : reports) if (r.type == "video" && r.visible) visible.push_back(r);
    std::sort(visible.begin(), visible.end(), [](const BrowserVideoReport &a, const BrowserVideoReport &b) {
        const bool af = a.focused.value_or(false), bf = b.focused.value_or(false);
        if (af != bf) return af;
        const bool ap = a.video && !a.video->paused, bp = b.video && !b.video->paused;
        if (ap != bp) return ap;
        return a.session < b.session;
    });
    if (visible.empty()) return "Waiting for browser video";
    return ineligibilityReason(visible.front(), false).value_or("Waiting for browser video");
}

int Coordinator::deliveryWidthFor(const BrowserVideoReport &report) const {
    if (auto forced = envVar("LUCID_MAXW")) {
        try { return std::stoi(*forced); } catch (...) {}
    }
    if (!report.video) return 1280;
    if (!(report.dpr > 0)) return 1280;
    int physical = static_cast<int>(std::ceil(report.video->rect.w * report.dpr));
    return std::clamp(physical, 640, 3840);
}

void Coordinator::evaluate() {
    // caller holds mutex_
    connectedBrowsers_.clear();
    for (const auto &[id, tr] : reports_) connectedBrowsers_.insert(tr.report.browser);
    if (!persisted_.enabled || stopping_) return;

    std::vector<BrowserVideoReport> all;
    for (const auto &[id, tr] : reports_) all.push_back(tr.report);

    if (session_) {
        auto it = reports_.find(session_->id);
        if (it != reports_.end()) {
            auto pref = preferredReport(all, session_->id);
            if (pref && pref->session == session_->id) {
                sessionMissingSince_.reset();
                pipeline_.setDeliveryBoxWidth(deliveryWidthFor(it->second.report));
                return;
            }
        } else {
            if (!sessionMissingSince_) sessionMissingSince_ = std::chrono::steady_clock::now();
            if (std::chrono::steady_clock::now() - *sessionMissingSince_ < std::chrono::milliseconds(1500)) return;
        }
        sessionMissingSince_.reset();
        const std::string id = session_->id;
        stopScreenCapture();
        session_.reset();
        pipeline_.clearSession();
        bridge_.setActiveSession("");
        if (capture_) capture_->setOverlayHidden(true);
        statusLine_ = "Switching video";
        logInfo("session " + id.substr(0, 8) + " stopped (switching video)");
        return;
    }

    auto best = preferredReport(all, std::nullopt);
    if (!best) {
        statusLine_ = waitingStatus(all);
        return;
    }
    startSession(*best);
}

void Coordinator::startSession(const BrowserVideoReport &report) {
    // caller holds mutex_
    if (session_) return;
    const bool decodedAndDrawn = report.frames.value_or(false) && report.draws.value_or(false);
    if (!decodedAndDrawn) {
        // Upstream: a session that does not use page-decoded frames drawn in
        // the page needs the browser window (title/class match) for screen
        // capture and/or the overlay.
        if (!captureAvailable()) {
            statusLine_ = "Browser cannot provide decoded frames";
            logWarn("session not started: browser window matching unavailable (no screen capture fallback)");
            return;
        }
        std::string reason;
        if (!capture_->findWindow(report, reason)) {
            statusLine_ = "Browser window not found";
            logWarn("session not started: " + reason + " (" + report.browser + " \"" +
                    report.title.substr(0, 60) + "\")");
            return;
        }
    }
    session_ = Session{};
    session_->id = report.session;
    session_->pageRenders = report.draws.value_or(false);
    session_->windowMatched = !decodedAndDrawn;
    session_->usingScreenCapture = false;
    pipeline_.setSession(report.session);
    pipeline_.setDeliveryBoxWidth(deliveryWidthFor(report));
    bridge_.setActiveSession(report.session);
    syncOverlayHidden();
    if (report.video)
        logInfo("session " + report.session.substr(0, 8) + ": " + report.browser + " video " +
                std::to_string(report.video->iw) + "x" + std::to_string(report.video->ih) +
                (decodedAndDrawn ? " (page-decoded)" : " (window matched)"));
    statusLine_ = "Connecting to video player";
    broadcastStatus();
}

bool Coordinator::startCaptureForSession(const BrowserVideoReport &report, std::string &reason) {
    // caller holds mutex_
    if (!capture_ || !report.video || !session_) { reason = "no capture backend"; return false; }
    const int iw = report.video->iw, ih = report.video->ih;
    const std::string session = report.session;
    session_->captureOutW = iw;
    session_->captureOutH = ih;
    auto onFrame = [this, session](CapturedNV12 &&f) {
        NV12Frame nf;
        nf.w = f.w; nf.h = f.h;
        nf.y = std::move(f.y);
        nf.uv = std::move(f.uv);
        nf.color = VideoColorInfo::rec709();
        nf.ts = f.captureTimeMs * 1000.0;  // microseconds, like decoded frames
        nf.seq = f.seq;
        nf.captureTime = f.captureTimeMs;
        nf.session = session;
        pipeline_.enqueue(std::move(nf));
    };
    if (!capture_->start(report, iw, ih, onFrame, reason)) return false;
    session_->usingScreenCapture = true;
    return true;
}

void Coordinator::stopScreenCapture() {
    if (capture_) capture_->stop();
}

void Coordinator::checkDecodeFallback() {
    // caller holds mutex_. Upstream start(): wait 6 s (24 x 250 ms) for the
    // page's decoded frames; if none arrive, switch the source to screen
    // capture (requires a matched window) or end the session.
    if (!session_ || session_->usingScreenCapture || session_->decodeFallbackChecked) return;
    if (std::chrono::steady_clock::now() - session_->startedAt < std::chrono::seconds(6)) return;
    session_->decodeFallbackChecked = true;
    if (session_->decodedFrames > 0) return;  // decoded frames are flowing
    if (!session_->windowMatched || !captureAvailable()) {
        stopSession("Browser cannot provide decoded frames");
        evaluate();
        return;
    }
    const auto it = reports_.find(session_->id);
    if (it == reports_.end()) return;
    std::string reason;
    if (!startCaptureForSession(it->second.report, reason)) {
        logWarn("screen capture fallback failed after 6 s without decoded frames: " + reason);
        stopSession("Capture failed: " + reason);
        evaluate();
    } else {
        logInfo("no decoded frames after 6 s; falling back to screen capture");
    }
}

void Coordinator::checkWindowAlive() {
    // caller holds mutex_
    if (!session_ || !session_->windowMatched || !capture_) return;
    if (!capture_->hasWindow()) return;
    if (!capture_->windowAlive()) {
        stopSession("Browser window closed");
        evaluate();
    }
}

void Coordinator::stopSession(const std::string &reason) {
    // caller holds mutex_ (evaluate path) or takes it (control path wraps)
    if (!session_) { statusLine_ = reason; return; }
    const std::string id = session_->id;
    stopScreenCapture();
    session_.reset();
    pipeline_.clearSession();
    bridge_.setActiveSession("");
    statusLine_ = reason;
    if (capture_) capture_->setOverlayHidden(true);
    logInfo("session " + id.substr(0, 8) + " stopped: " + reason);
}

void Coordinator::onReport(BrowserVideoReport report) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    connectedBrowsers_.insert(report.browser);
    if (report.type == "hello") return;
    if (report.type == "gone") {
        reports_.erase(report.session);
    } else if (report.type == "video") {
        reports_[report.session] = TimedReport{report, std::chrono::steady_clock::now()};
        if (session_ && session_->id == report.session) {
            const bool renders = report.draws.value_or(false);
            if (renders != session_->pageRenders) {
                if (!renders && !session_->windowMatched) {
                    // Upstream setPageRenders: the page stopped drawing and
                    // there is no window for the overlay fallback.
                    stopSession("Browser drawing unavailable");
                    evaluate();
                    return;
                }
                session_->pageRenders = renders;
                logInfo(renders ? "page is drawing the enhanced frames"
                                : "falling back to the overlay window");
                syncOverlayHidden();
            }
            if (session_->windowMatched && report.video) {
                capture_->update(report, report.video->iw, report.video->ih);
            }
        }
    }
    evaluate();
}

void Coordinator::onDisconnect(const std::set<std::string> &sessions) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    for (const auto &id : sessions) reports_.erase(id);
    evaluate();
}

void Coordinator::onControl(BridgeControl control) {
    bool doBroadcast = true;
    {
        std::lock_guard<std::recursive_mutex> lk(mutex_);
        if (control.comparing) {
            comparing_ = *control.comparing;
            // Comparing shows the original: the overlay steps aside (upstream
            // setComparing -> window alpha 0).
            syncOverlayHidden();
        }
        if (control.enabled && *control.enabled != persisted_.enabled) {
            persisted_.enabled = *control.enabled;
            savePersistedSettings(persisted_);
            if (!persisted_.enabled) {
                if (session_) {
                    stopScreenCapture();
                    pipeline_.clearSession();
                    bridge_.setActiveSession("");
                    session_.reset();
                    syncOverlayHidden();
                }
                statusLine_ = "Paused";
            } else {
                evaluate();
            }
        }
        if (control.tuning && control.tuning->isObject()) {
            tuning_.applyDict(*control.tuning);
            if (tuning_.flipCycle > 0.5f) logWarn("flipCycle tuning is not implemented on Linux (experiment toggle, default off)");
            reloadTuning();
        }
        if (control.resetTuning.value_or(false)) {
            tuning_ = Tuning::load();
            reloadTuning();
        }
        if (control.latency && *control.latency > 0) {
            persisted_.latencySeconds = *control.latency;
            savePersistedSettings(persisted_);
        }
        if (control.shoot && !control.shoot->empty()) {
            const bool allowed = debugLogging() || envFlag("LUCID_SHOOT");
            if (allowed) logWarn("shoot requested: comparison shooter is diagnostics tooling deferred on Linux");
            else logInfo("shoot refused — set LUCID_SHOOT=1 to allow comparison stills");
        }
    }
    if (doBroadcast) broadcastStatus();
}

void Coordinator::reloadTuning() {
    // caller holds mutex_ (or start())
    DetailSettings ds = makeDetailSettings(tuning_, 2, 0.0f);
    ds.referenceRadius = 4;
    pipeline_.updateSettings(ds);
}

void Coordinator::onPresentation(PresentationMetrics metrics) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    if (!session_ || session_->id != metrics.session) return;
    presentation_ = metrics;
    lastPresentationAt_ = std::chrono::steady_clock::now();
    broadcastStatus();
}

void Coordinator::onPipelineStats(PipelineStats stats) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    lastStats_ = stats;
}

void Coordinator::onFirstFrame() {
    logDebug("pipeline produced first frame");
}

bool Coordinator::hasRecentPresentation() const {
    if (presentation_.samples <= 0 || !lastPresentationAt_) return false;
    double age = std::chrono::duration<double>(std::chrono::steady_clock::now() - *lastPresentationAt_).count();
    return age >= 0.0 && age < 2.0;
}

void Coordinator::refreshPresentationState() {
    // caller holds mutex_
    if (!session_) { isEnhancing_ = false; return; }
    auto it = reports_.find(session_->id);
    if (it == reports_.end() || !it->second.report.video) return;
    const auto &v = *it->second.report.video;
    const bool displayed = !session_->pageRenders || hasRecentPresentation();
    isEnhancing_ = displayed && !comparing_;
    if (comparing_) {
        statusLine_ = "Showing original video";
    } else if (displayed) {
        std::string browser = it->second.report.browser;
        if (!browser.empty()) browser[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(browser[0])));
        statusLine_ = "Enhancing " + browser + " video " + std::to_string(v.iw) + "×" + std::to_string(v.ih) + " → 2×";
    } else {
        statusLine_ = lastStats_.outputFPS > 0 ? "Video processed · waiting for browser display"
                                               : "Connecting to video player";
    }
    if (comparing_) {
        statsLine_ = "Showing original video";
    } else if (displayed && session_->pageRenders) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%.0f fps presented · %.0f ms p95",
                      presentation_.framesPerSecond, presentation_.p95Milliseconds);
        statsLine_ = buf;
    } else {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%.0f fps processed · %.1f ms",
                      lastStats_.outputFPS, lastStats_.processingMilliseconds);
        statsLine_ = buf;
    }
}

Json Coordinator::statusSnapshot() {
    Json status;
    {
        std::lock_guard<std::recursive_mutex> lk(mutex_);
        refreshPresentationState();
        const bool recent = hasRecentPresentation();
        status = Json::makeObject();
        status.set("type", Json::makeString("status"));
        status.set("enabled", Json::makeBool(persisted_.enabled));
        // Phase 6 additions for lucid-ui (bridge clients ignore unknowns).
        status.set("connected", Json::makeBool(!connectedBrowsers_.empty()));
        const char *strengthName = "standard";
        switch (persisted_.strength) {
            case Strength::Off: strengthName = "off"; break;
            case Strength::Subtle: strengthName = "subtle"; break;
            case Strength::Standard: strengthName = "standard"; break;
            case Strength::Strong: strengthName = "strong"; break;
        }
        status.set("strength", Json::makeString(strengthName));
        if (session_) status.set("activeSession", Json::makeString(session_->id));
        status.set("captureIntervalMilliseconds", Json::makeNumber(std::max(0.0, lastStats_.processingMilliseconds * 1.05)));
        status.set("enhancing", Json::makeBool(isEnhancing_));
        status.set("comparing", Json::makeBool(comparing_));
        status.set("engine", Json::makeString("learned"));
        Json engines = Json::makeArray(); engines.arr.push_back(Json::makeString("learned"));
        status.set("engines", engines);
        Json labels = Json::makeArray(); labels.arr.push_back(Json::makeString("Clarit"));
        status.set("engineLabels", labels);
        status.set("tuning", tuning_.toDictionary());
        status.set("status", Json::makeString(statusLine_));
        status.set("stats", Json::makeString(statsLine_));
        status.set("latency", Json::makeNumber(persisted_.latencySeconds));
        status.set("sourceFPS", Json::makeNumber(lastStats_.sourceFPS));
        status.set("outputFPS", Json::makeNumber(lastStats_.outputFPS));
        status.set("presentedFPS", Json::makeNumber(recent ? presentation_.framesPerSecond : 0.0));
        status.set("presentationP50Milliseconds", Json::makeNumber(recent ? presentation_.medianMilliseconds : 0.0));
        status.set("presentationP95Milliseconds", Json::makeNumber(recent ? presentation_.p95Milliseconds : 0.0));
        status.set("presentationP99Milliseconds", Json::makeNumber(recent ? presentation_.p99Milliseconds : 0.0));
        status.set("processingMilliseconds", Json::makeNumber(lastStats_.processingMilliseconds));
        status.set("tileCount", Json::makeNumber(0));
        status.set("outputWidth", Json::makeNumber(lastStats_.outputWidth));
        status.set("outputHeight", Json::makeNumber(lastStats_.outputHeight));
        if (lastStats_.lastError) status.set("error", Json::makeString(*lastStats_.lastError));
    }
    return status;
}

void Coordinator::broadcastStatus() {
    Json status = statusSnapshot();
    bridge_.broadcastStatus(status);
    if (statusListener_) statusListener_(status);
}

void Coordinator::applyStrength(Strength s) {
    {
        std::lock_guard<std::recursive_mutex> lk(mutex_);
        persisted_.strength = s;
        savePersistedSettings(persisted_);
        tuning_.apply(s);
        reloadTuning();
    }
    broadcastStatus();
}

void Coordinator::setStatusListener(std::function<void(const Json &)> listener) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    statusListener_ = std::move(listener);
}

}  // namespace lucid
