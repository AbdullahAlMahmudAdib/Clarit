#pragma once
// Session coordinator: admission policy, single-session selection, status
// broadcast, bridge control handling, frame router. Port of the relevant
// parts of upstream AppCoordinator (macOS window/overlay roles are the
// deferred screen-capture fallback — see docs/phase0-audit.md).
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "bridge.hpp"
#include "calibration.hpp"
#include "capture.hpp"
#include "pipeline.hpp"
#include "tuning.hpp"

namespace lucid {

class Coordinator {
public:
    Coordinator(BridgeServer &bridge, FramePipeline &pipeline,
                const Calibration *calibration, ScreenCapture *capture = nullptr);
    ~Coordinator();

    void start();
    void stop();

    // True while the active session's enhanced frames must be presented by
    // the overlay instead of the page (upstream: pageRenders == false).
    bool overlaySession(const std::string &session) const;
    // True when a screen-capture fallback is available on this platform.
    bool captureAvailable() const;

    // Bridge callbacks
    void onReport(BrowserVideoReport report);
    void onDisconnect(const std::set<std::string> &sessions);
    void onControl(BridgeControl control);
    void onPresentation(PresentationMetrics metrics);
    void onFrame(DecodedFrameMsg msg);
    void onPipelineStats(PipelineStats stats);
    void onFirstFrame();
    void broadcastStatus();

    // Phase 6 (lucid-ui): the same status payload broadcast to browsers,
    // returned for the D-Bus service. Adds "connected" and "strength".
    Json statusSnapshot();
    // Persist strength, apply its preset, reload tuning (upstream
    // AppCoordinator.onStrengthChanged + MenuBarController.strength setter).
    void applyStrength(Strength s);
    // Notified with each broadcast status (D-Bus StatusChanged signal).
    void setStatusListener(std::function<void(const Json &)> listener);

private:
    struct Session {
        std::string id;
        // True while the page draws the enhanced frames itself (upstream
        // pageRenders = report.draws); false means the overlay presents them.
        bool pageRenders = false;
        // True when a browser window was matched (upstream windowID != 0):
        // enables overlay presentation and the 6 s screen-capture fallback.
        bool windowMatched = false;
        // True once the decoded source was replaced by screen capture.
        bool usingScreenCapture = false;
        int captureOutW = 0, captureOutH = 0;
        std::chrono::steady_clock::time_point startedAt = std::chrono::steady_clock::now();
        bool decodeFallbackChecked = false;
        int decodedFrames = 0;
    };
    struct TimedReport {
        BrowserVideoReport report;
        std::chrono::steady_clock::time_point received;
    };

    void routerLoop();
    void timerLoop();
    void evaluate();
    void startSession(const BrowserVideoReport &report);
    void stopSession(const std::string &reason);
    void reloadTuning();
    void refreshPresentationState();
    std::optional<std::string> ineligibilityReason(const BrowserVideoReport &report, bool keeping) const;
    bool isEnhanceable(const BrowserVideoReport &report, bool keeping) const {
        return !ineligibilityReason(report, keeping).has_value();
    }
    std::optional<BrowserVideoReport> preferredReport(const std::vector<BrowserVideoReport> &reports,
                                                      const std::optional<std::string> &keepingId) const;
    std::string waitingStatus(const std::vector<BrowserVideoReport> &reports) const;
    int deliveryWidthFor(const BrowserVideoReport &report) const;
    bool hasRecentPresentation() const;
    bool startCaptureForSession(const BrowserVideoReport &report, std::string &reason);
    void stopScreenCapture();
    void checkDecodeFallback();   // 6 s with zero decoded frames -> capture
    void syncOverlayHidden();     // comparing / page rendering state -> overlay
    void checkWindowAlive();      // browser window closed -> end session

    BridgeServer &bridge_;
    FramePipeline &pipeline_;
    const Calibration *calibration_;
    ScreenCapture *capture_ = nullptr;

    std::recursive_mutex mutex_;  // recursive: evaluate()/startSession broadcast under lock
    std::map<std::string, TimedReport> reports_;
    std::optional<Session> session_;
    std::optional<std::chrono::steady_clock::time_point> sessionMissingSince_;
    bool stopping_ = false;
    bool comparing_ = false;
    PersistedSettings persisted_;
    Tuning tuning_;
    PipelineStats lastStats_;
    PresentationMetrics presentation_;
    std::optional<std::chrono::steady_clock::time_point> lastPresentationAt_;
    std::string statusLine_ = "Waiting for browser video";
    std::string statsLine_;
    bool isEnhancing_ = false;
    std::function<void(const Json &)> statusListener_;
    std::set<std::string> connectedBrowsers_;

    // Frame router: one pending decoded frame (upstream DecodedFrameRouter).
    std::thread routerThread_;
    std::mutex routerMutex_;
    std::condition_variable routerCv_;
    std::optional<DecodedFrameMsg> routerPending_;
    bool routerClosed_ = false;

    std::thread timerThread_;
    std::atomic<bool> running_{false};
};

}  // namespace lucid
