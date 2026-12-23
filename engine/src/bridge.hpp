#pragma once
// Browser bridge: loopback WebSocket protocol ported from upstream
// BrowserBridgeServer.swift + BrowserVideoReport.swift + PresentationMetrics.
// Wire compat: extension is unmodified. LUCF (page->engine) / LUCE
// (engine->page) binary packets, hello token auth (2 s), attach routing,
// one binary frame in flight per connection, status/control/presented.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "colour.hpp"
#include "json.hpp"
#include "websocket.hpp"

namespace lucid {

struct VideoReportInfo {
    struct Rect { double x = 0, y = 0, w = 0, h = 0; };
    Rect rect;
    int iw = 0, ih = 0;
    bool paused = false, ended = false, fullscreen = false, pip = false;
    double radius = 0;
};

struct BrowserVideoReport {
    std::string type;  // hello|video|gone
    std::string browser;
    std::string session;
    std::string title;
    std::optional<std::string> url;
    std::optional<bool> focused;
    bool visible = false;
    double screenX = 0, screenY = 0, outerWidth = 0, outerHeight = 0;
    double innerWidth = 0, innerHeight = 0, dpr = 1;
    std::optional<VideoReportInfo> video;
    std::optional<std::string> unsupportedReason;
    std::optional<bool> frames;
    std::optional<bool> draws;
    bool moving = false;
    bool hover = false;
    std::vector<VideoReportInfo::Rect> cutouts;
    double ts = 0;
};

std::optional<BrowserVideoReport> parseReport(const Json &j);

struct BridgeControl {
    std::optional<bool> comparing;
    std::optional<bool> enabled;
    std::optional<double> latency;
    std::optional<std::string> engine;  // accepted, ignored (upstream parity)
    std::optional<std::string> shoot;
    std::optional<Json> tuning;
    std::optional<bool> resetTuning;
};

struct PresentationAck {
    std::string session;
    int64_t seq = 0;
    double latencyMilliseconds = 0;
};

struct PresentationMetrics {
    std::string session;
    double framesPerSecond = 0, medianMilliseconds = 0, p95Milliseconds = 0, p99Milliseconds = 0;
    int samples = 0;
};

// Port of PresentationWindow: 1 s windows, monotonic seq, sane latencies.
class PresentationWindow {
public:
    std::optional<PresentationMetrics> record(const PresentationAck &ack);
    void reset();

private:
    std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
    std::vector<double> latencies_;
    int64_t lastSequence_ = -1;
};

struct DecodedFrameMsg {
    DecodedFrameHeader header;
    std::vector<uint8_t> payload;
};

class BridgeServer {
public:
    using ReportHandler = std::function<void(BrowserVideoReport)>;
    using DisconnectHandler = std::function<void(const std::set<std::string> &)>;
    using ControlHandler = std::function<void(BridgeControl)>;
    using FrameHandler = std::function<void(DecodedFrameMsg)>;
    using PresentationHandler = std::function<void(PresentationMetrics)>;

    BridgeServer(uint16_t port, std::string token, ReportHandler onReport,
                 DisconnectHandler onDisconnect, ControlHandler onControl,
                 FrameHandler onFrame, PresentationHandler onPresentation);
    ~BridgeServer();
    bool start(std::string &error);
    void stop();

    void setActiveSession(const std::string &session);
    void broadcastStatus(const Json &status);
    void broadcastNudge();
    // Enhanced LUCE packet to the attached connection for `session`
    // (fallback: any authenticated connection that mentioned it).
    void sendBinaryToSession(const uint8_t *data, size_t len, const std::string &session);

    uint64_t droppedFrames() const { return dropped_.load(); }

private:
    void onWsMessage(const std::shared_ptr<WsConnection> &conn, WsMessage msg);
    void onWsClose(const std::shared_ptr<WsConnection> &conn);
    void watchdogLoop();
    void handleBinary(const std::shared_ptr<WsConnection> &conn, std::string &&data);
    void sendTextTo(const std::shared_ptr<WsConnection> &conn, const std::string &text);

    uint16_t port_;
    std::string token_;
    ReportHandler onReport_;
    DisconnectHandler onDisconnect_;
    ControlHandler onControl_;
    FrameHandler onFrame_;
    PresentationHandler onPresentation_;

    std::unique_ptr<WsServer> server_;
    std::thread watchdog_;
    std::atomic<bool> running_{false};

    std::mutex mutex_;
    std::set<uint64_t> authenticated_;
    std::map<uint64_t, std::chrono::steady_clock::time_point> connectedAt_;
    std::map<uint64_t, std::set<std::string>> sessionsByConn_;
    std::map<uint64_t, std::set<std::string>> attachedByConn_;
    std::string activeSession_;
    PresentationWindow presentation_;

    std::atomic<uint64_t> dropped_{0};
    std::atomic<uint64_t> offered_{0};
    std::atomic<uint64_t> delivered_{0};
    std::atomic<uint64_t> unmatched_{0};
    std::chrono::steady_clock::time_point windowStart_ = std::chrono::steady_clock::now();
    void reportDeliveryLocked();  // caller holds mutex_
};

}  // namespace lucid
