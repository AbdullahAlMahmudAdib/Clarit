#include "bridge.hpp"

#include "util.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lucid {
namespace {

constexpr uint32_t kMagicIn = 0x4C554346;   // LUCF
constexpr uint32_t kMagicOut = 0x4C554345;  // LUCE (used by pipeline sender)
constexpr int kMaxFramesInFlight = 1;       // upstream maximumFramesInFlight

uint32_t readBE32(const uint8_t *p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

std::optional<double> numField(const Json &j, const char *k) {
    const Json *v = j.find(k);
    if (!v) return std::nullopt;
    return v->asNumber();
}
std::optional<std::string> strField(const Json &j, const char *k) {
    const Json *v = j.find(k);
    if (!v) return std::nullopt;
    return v->asString();
}
std::optional<bool> boolField(const Json &j, const char *k) {
    const Json *v = j.find(k);
    if (!v) return std::nullopt;
    return v->asBool();
}
double numOr(const Json &j, const char *k, double dflt) { return numField(j, k).value_or(dflt); }

}  // namespace

std::optional<BrowserVideoReport> parseReport(const Json &j) {
    BrowserVideoReport r;
    auto type = strField(j, "type");
    auto browser = strField(j, "browser");
    auto session = strField(j, "session");
    if (!type || !browser || !session) return std::nullopt;
    r.type = *type; r.browser = *browser; r.session = *session;
    r.title = strField(j, "title").value_or("");
    r.url = strField(j, "url");
    r.focused = boolField(j, "focused");
    r.visible = boolField(j, "visible").value_or(false);
    r.screenX = numOr(j, "screenX", 0); r.screenY = numOr(j, "screenY", 0);
    r.outerWidth = numOr(j, "outerWidth", 0); r.outerHeight = numOr(j, "outerHeight", 0);
    r.innerWidth = numOr(j, "innerWidth", 0); r.innerHeight = numOr(j, "innerHeight", 0);
    r.dpr = numOr(j, "dpr", 1);
    r.unsupportedReason = strField(j, "unsupportedReason");
    r.frames = boolField(j, "frames");
    r.draws = boolField(j, "draws");
    r.moving = boolField(j, "moving").value_or(false);
    r.hover = boolField(j, "hover").value_or(false);
    r.ts = numOr(j, "ts", 0);
    if (const Json *v = j.find("video")) {
        if (v->isObject() && !v->find("null")) {
            VideoReportInfo vi;
            if (const Json *rect = v->find("rect")) {
                vi.rect.x = numOr(*rect, "x", 0); vi.rect.y = numOr(*rect, "y", 0);
                vi.rect.w = numOr(*rect, "w", 0); vi.rect.h = numOr(*rect, "h", 0);
            }
            vi.iw = static_cast<int>(numOr(*v, "iw", 0));
            vi.ih = static_cast<int>(numOr(*v, "ih", 0));
            vi.paused = boolField(*v, "paused").value_or(false);
            vi.ended = boolField(*v, "ended").value_or(false);
            vi.fullscreen = boolField(*v, "fullscreen").value_or(false);
            vi.pip = boolField(*v, "pip").value_or(false);
            vi.radius = numOr(*v, "radius", 0);
            r.video = vi;
        }
    }
    if (const Json *cut = j.find("cutouts")) {
        if (cut->isArray()) {
            for (const auto &c : cut->arr) {
                VideoReportInfo::Rect gt;
                gt.x = numOr(c, "x", 0); gt.y = numOr(c, "y", 0);
                gt.w = numOr(c, "w", 0); gt.h = numOr(c, "h", 0);
                r.cutouts.push_back(gt);
            }
        }
    }
    return r;
}

std::optional<PresentationMetrics> PresentationWindow::record(const PresentationAck &ack) {
    if (ack.seq <= lastSequence_ || !std::isfinite(ack.latencyMilliseconds) ||
        ack.latencyMilliseconds < 0.0 || ack.latencyMilliseconds > 2000.0) {
        return std::nullopt;
    }
    lastSequence_ = ack.seq;
    latencies_.push_back(ack.latencyMilliseconds);
    double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started_).count();
    if (elapsed < 1.0) return std::nullopt;
    std::vector<double> sorted = latencies_;
    std::sort(sorted.begin(), sorted.end());
    auto pct = [&](double p) {
        size_t idx = static_cast<size_t>(std::ceil(p / 100.0 * static_cast<double>(sorted.size()))) - 1;
        if (idx >= sorted.size()) idx = sorted.size() - 1;
        return sorted[idx];
    };
    PresentationMetrics m;
    m.session = ack.session;
    m.framesPerSecond = static_cast<double>(sorted.size()) / elapsed;
    m.medianMilliseconds = pct(50);
    m.p95Milliseconds = pct(95);
    m.p99Milliseconds = pct(99);
    m.samples = static_cast<int>(sorted.size());
    started_ = std::chrono::steady_clock::now();
    latencies_.clear();
    return m;
}

void PresentationWindow::reset() {
    latencies_.clear();
    lastSequence_ = -1;
    started_ = std::chrono::steady_clock::now();
}

BridgeServer::BridgeServer(uint16_t port, std::string token, ReportHandler onReport,
                           DisconnectHandler onDisconnect, ControlHandler onControl,
                           FrameHandler onFrame, PresentationHandler onPresentation)
    : port_(port), token_(std::move(token)), onReport_(std::move(onReport)),
      onDisconnect_(std::move(onDisconnect)), onControl_(std::move(onControl)),
      onFrame_(std::move(onFrame)), onPresentation_(std::move(onPresentation)) {}

BridgeServer::~BridgeServer() { stop(); }

bool BridgeServer::start(std::string &error) {
    server_ = std::make_unique<WsServer>(port_,
        [this](const std::shared_ptr<WsConnection> &c, WsMessage m) { onWsMessage(c, std::move(m)); },
        [this](const std::shared_ptr<WsConnection> &c) { onWsClose(c); });
    if (!server_->start(error)) return false;
    running_ = true;
    watchdog_ = std::thread([this] { watchdogLoop(); });
    logInfo("Browser bridge listening on ws://127.0.0.1:" + std::to_string(port_));
    return true;
}

void BridgeServer::stop() {
    if (!running_.exchange(false)) return;
    if (server_) server_->stop();
    if (watchdog_.joinable()) watchdog_.join();
}

void BridgeServer::watchdogLoop() {
    while (running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        std::vector<uint64_t> deadIds;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            auto now = std::chrono::steady_clock::now();
            for (const auto &[id, at] : connectedAt_) {
                if (!authenticated_.count(id) && now - at > std::chrono::seconds(2)) deadIds.push_back(id);
            }
            for (uint64_t id : deadIds) {
                logDebug("Bridge: dropped unauthenticated connection");
                connectedAt_.erase(id);
            }
        }
        if (!deadIds.empty() && server_) {
            for (auto &c : server_->connections())
                if (std::find(deadIds.begin(), deadIds.end(), c->id()) != deadIds.end()) c->close();
        }
    }
}

void BridgeServer::setActiveSession(const std::string &session) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (activeSession_ != session) presentation_.reset();
    activeSession_ = session;
}

void BridgeServer::sendTextTo(const std::shared_ptr<WsConnection> &conn, const std::string &text) {
    conn->sendText(text);
}

void BridgeServer::broadcastStatus(const Json &status) {
    if (!server_) return;
    std::string text = stringifyJson(status);
    for (auto &c : server_->connections()) {
        std::lock_guard<std::mutex> lk(mutex_);
        if (authenticated_.count(c->id())) c->sendText(text);
    }
}

void BridgeServer::broadcastNudge() {
    if (!server_) return;
    Json j = Json::makeObject();
    j.set("type", Json::makeString("nudge"));
    std::string text = stringifyJson(j);
    for (auto &c : server_->connections()) {
        std::lock_guard<std::mutex> lk(mutex_);
        if (authenticated_.count(c->id())) c->sendText(text);
    }
}

void BridgeServer::sendBinaryToSession(const uint8_t *data, size_t len, const std::string &session) {
    if (!server_) return;
    auto conns = server_->connections();
    offered_++;
    std::vector<std::shared_ptr<WsConnection>> targets;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (auto &c : conns) {
            if (!c->alive() || !authenticated_.count(c->id())) continue;
            auto it = attachedByConn_.find(c->id());
            if (it != attachedByConn_.end() && it->second.count(session)) targets.push_back(c);
        }
        if (targets.empty()) {
            for (auto &c : conns) {
                if (!c->alive() || !authenticated_.count(c->id())) continue;
                auto it = sessionsByConn_.find(c->id());
                if (it != sessionsByConn_.end() && it->second.count(session)) targets.push_back(c);
            }
        }
        if (targets.empty()) unmatched_++;
        reportDeliveryLocked();
    }
    for (auto &c : targets) {
        if (c->pendingBinary() >= kMaxFramesInFlight) { dropped_++; continue; }
        if (c->sendBinary(data, len)) delivered_++;
        else dropped_++;
    }
}

void BridgeServer::reportDeliveryLocked() {
    double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - windowStart_).count();
    if (elapsed < 1.0 || offered_ == 0) return;
    logDebug("bridge offered=" + std::to_string(static_cast<uint64_t>(offered_ / elapsed)) +
             "fps delivered=" + std::to_string(static_cast<uint64_t>(delivered_ / elapsed)) +
             " dropped=" + std::to_string(dropped_.load()) + " unmatched=" + std::to_string(unmatched_.load()));
    offered_ = 0; delivered_ = 0; unmatched_ = 0;
    windowStart_ = std::chrono::steady_clock::now();
}

void BridgeServer::onWsClose(const std::shared_ptr<WsConnection> &conn) {
    std::set<std::string> sessions;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        authenticated_.erase(conn->id());
        connectedAt_.erase(conn->id());
        auto it = sessionsByConn_.find(conn->id());
        if (it != sessionsByConn_.end()) { sessions = it->second; sessionsByConn_.erase(it); }
        attachedByConn_.erase(conn->id());
    }
    if (!sessions.empty() && onDisconnect_) onDisconnect_(sessions);
}

void BridgeServer::handleBinary(const std::shared_ptr<WsConnection> &conn, std::string &&data) {
    if (data.size() <= 8) return;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(data.data());
    if (readBE32(p) != kMagicIn) return;
    uint32_t headerLen = readBE32(p + 4);
    if (data.size() < 8ull + headerLen) return;
    std::string headerText(data.data() + 8, headerLen);
    auto hj = parseJson(headerText);
    if (!hj) return;
    auto header = parseFrameHeader(*hj);
    if (!header) return;
    Json ack = Json::makeObject();
    ack.set("type", Json::makeString("accepted"));
    ack.set("session", Json::makeString(header->session));
    ack.set("seq", Json::makeNumber(static_cast<double>(header->seq)));
    sendTextTo(conn, stringifyJson(ack));
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (header->session != activeSession_) return;
    }
    DecodedFrameMsg msg;
    msg.header = *header;
    const uint8_t *payload = p + 8 + headerLen;
    msg.payload.assign(payload, payload + (data.size() - 8 - headerLen));
    if (onFrame_) onFrame_(std::move(msg));
}

void BridgeServer::onWsMessage(const std::shared_ptr<WsConnection> &conn, WsMessage msg) {
    const uint64_t id = conn->id();
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!connectedAt_.count(id)) connectedAt_[id] = std::chrono::steady_clock::now();
    }
    bool authed;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        authed = authenticated_.count(id) > 0;
    }
    if (!authed) {
        bool ok = false;
        if (!msg.binary) {
            if (auto j = parseJson(msg.data)) {
                auto type = strField(*j, "type");
                auto tok = strField(*j, "token");
                if (type && *type == "hello" && tokensEqual(token_, tok)) ok = true;
            }
        }
        if (ok) {
            std::lock_guard<std::mutex> lk(mutex_);
            authenticated_.insert(id);
            logInfo("Bridge: browser authenticated");
            return;
        }
        logInfo("Bridge: rejected handshake");
        conn->close();
        return;
    }
    if (msg.binary) {
        // binary magic check happens in handleBinary
        if (msg.data.size() > 8) {
            const uint8_t *p = reinterpret_cast<const uint8_t *>(msg.data.data());
            if (readBE32(p) == kMagicIn) {
                handleBinary(conn, std::move(msg.data));
                return;
            }
        }
        return;
    }
    auto j = parseJson(msg.data);
    if (!j) return;
    auto type = strField(*j, "type").value_or("");
    if (type == "presented") {
        auto session = strField(*j, "session");
        auto seq = numField(*j, "seq");
        auto lat = numField(*j, "latencyMilliseconds");
        if (session && seq && lat) {
            std::optional<PresentationMetrics> metrics;
            {
                std::lock_guard<std::mutex> lk(mutex_);
                auto it = attachedByConn_.find(id);
                bool attached = it != attachedByConn_.end() && it->second.count(*session);
                if (*session == activeSession_ && attached) {
                    PresentationAck ack{*session, static_cast<int64_t>(*seq), *lat};
                    metrics = presentation_.record(ack);
                }
            }
            if (metrics && onPresentation_) onPresentation_(*metrics);
        }
        return;
    }
    if (type == "control") {
        BridgeControl c;
        c.comparing = boolField(*j, "comparing");
        c.enabled = boolField(*j, "enabled");
        c.latency = numField(*j, "latency");
        c.engine = strField(*j, "engine");
        c.shoot = strField(*j, "shoot");
        if (const Json *t = j->find("tuning")) c.tuning = *t;
        c.resetTuning = boolField(*j, "resetTuning");
        if (onControl_) onControl_(c);
        return;
    }
    if (type == "attach") {
        auto session = strField(*j, "session");
        if (session && !session->empty()) {
            std::lock_guard<std::mutex> lk(mutex_);
            sessionsByConn_[id].insert(*session);
            attachedByConn_[id].insert(*session);
        }
        return;
    }
    if (auto report = parseReport(*j)) {
        {
            std::lock_guard<std::mutex> lk(mutex_);
            sessionsByConn_[id].insert(report->session);
        }
        if (onReport_) onReport_(*report);
        return;
    }
    if (debugLogging()) logWarn("Bridge: undecodable message: " + msg.data.substr(0, 200));
}

}  // namespace lucid
