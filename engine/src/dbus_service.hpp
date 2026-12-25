#pragma once
// Phase 6: session-bus D-Bus service for lucid-ui.
// Owns org.lucid.Engine at /org/lucid/Engine and mirrors the coordinator
// status/control surface (the same callbacks browsers use via BridgeControl)
// for the separate GTK4/libadwaita process. Runs its own GMainContext thread;
// all engine state stays behind Coordinator's mutex. Failure to reach the
// session bus is non-fatal: the engine keeps serving browsers headless.
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "json.hpp"

typedef struct _GMainLoop GMainLoop;
typedef struct _GDBusConnection GDBusConnection;

namespace lucid {

class Coordinator;

class EngineDbusService {
public:
    explicit EngineDbusService(Coordinator &coord);
    ~EngineDbusService();
    EngineDbusService(const EngineDbusService &) = delete;
    EngineDbusService &operator=(const EngineDbusService &) = delete;

    // Returns false and fills error if the service thread cannot start or the
    // session bus cannot be reached; a failed service never prevents the
    // engine from running headless.
    bool start(std::string &error);
    void stop();
    // Thread-safe: emits the StatusChanged signal if the bus name is owned.
    void notifyStatus(const Json &status);
    bool running() const { return running_.load(); }

private:
    void run();
    void requestQuit();
    void settleStart(bool ok, const std::string &error);
    Coordinator &coord_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopped_{false};
    GMainLoop *loop_ = nullptr;
    GDBusConnection *conn_ = nullptr;
    unsigned regId_ = 0;
    unsigned ownerId_ = 0;
    std::mutex mutex_;
    std::condition_variable startCv_;
    bool startSettled_ = false;
    bool startOk_ = false;
    std::string startError_;
};

}  // namespace lucid
