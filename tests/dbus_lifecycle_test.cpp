// Targeted lifecycle regressions for EngineDbusService (F-01 / F-02):
// normal start/stop, repeated start/stop, stop-before-loop-run, and
// concurrent StatusChanged emission during shutdown.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gio/gio.h>

#include "bridge.hpp"
#include "capture.hpp"
#include "cl_engine.hpp"
#include "coordinator.hpp"
#include "dbus_service.hpp"
#include "json.hpp"
#include "ov_engine.hpp"
#include "pipeline.hpp"

using namespace lucid;

namespace {

bool waitForName(GDBusConnection *bus, const char *name, bool want, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        GError *err = nullptr;
        GVariant *res = g_dbus_connection_call_sync(
            bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
            "NameHasOwner", g_variant_new("(s)", name), G_VARIANT_TYPE("(b)"),
            G_DBUS_CALL_FLAGS_NONE, 200, nullptr, &err);
        if (res) {
            gboolean has = FALSE;
            g_variant_get(res, "(b)", &has);
            g_variant_unref(res);
            if ((has != FALSE) == want) return true;
        }
        if (err) g_error_free(err);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

bool checkGetStatus(GDBusConnection *bus) {
    GError *err = nullptr;
    GVariant *res = g_dbus_connection_call_sync(
        bus, "org.lucid.Engine", "/org/lucid/Engine", "org.lucid.Engine", "GetStatus",
        nullptr, G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &err);
    if (!res) {
        if (err) g_error_free(err);
        return false;
    }
    g_variant_unref(res);
    return true;
}

// F-03 regression: integer-typed tuning values (byte/int16/uint16/int32/
// uint32/int64/uint64) must be decoded rather than silently dropped.
bool checkIntegerTuning(GDBusConnection *bus) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b, "{sv}", "sharpness", g_variant_new_int32(1));
    g_variant_builder_add(&b, "{sv}", "fine", g_variant_new_int64(1));
    g_variant_builder_add(&b, "{sv}", "deblock", g_variant_new_byte(1));
    g_variant_builder_add(&b, "{sv}", "sourceDeblock", g_variant_new_uint16(1));
    g_variant_builder_add(&b, "{sv}", "temporal", g_variant_new_int16(0));
    g_variant_builder_add(&b, "{sv}", "stageSiting", g_variant_new_uint32(0));
    g_variant_builder_add(&b, "{sv}", "stageOklab", g_variant_new_uint64(0));
    GError *err = nullptr;
    GVariant *params = g_variant_new("(a{sv})", &b);
    GVariant *res = g_dbus_connection_call_sync(
        bus, "org.lucid.Engine", "/org/lucid/Engine", "org.lucid.Engine", "SetTuning",
        params, nullptr, G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &err);
    if (!res) {
        if (err) g_error_free(err);
        return false;
    }
    g_variant_unref(res);
    err = nullptr;
    res = g_dbus_connection_call_sync(
        bus, "org.lucid.Engine", "/org/lucid/Engine", "org.lucid.Engine", "GetStatus",
        nullptr, G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &err);
    if (!res) {
        if (err) g_error_free(err);
        return false;
    }
    GVariant *status = g_variant_get_child_value(res, 0);
    GVariant *tuning = g_variant_lookup_value(status, "tuning", G_VARIANT_TYPE("a{sv}"));
    auto is = [&](const char *key, double want) {
        if (!tuning) return false;
        double got = 0;
        if (!g_variant_lookup(tuning, key, "d", &got)) return false;
        return std::fabs(got - want) < 1e-6;
    };
    const bool ok = is("sharpness", 1.0) && is("fine", 1.0) && is("deblock", 1.0) &&
                    is("sourceDeblock", 1.0) && is("temporal", 0.0) &&
                    is("stageSiting", 0.0) && is("stageOklab", 0.0);
    if (tuning) g_variant_unref(tuning);
    g_variant_unref(status);
    g_variant_unref(res);
    // Restore preset-independent defaults so later lifecycle checks are clean.
    err = nullptr;
    res = g_dbus_connection_call_sync(
        bus, "org.lucid.Engine", "/org/lucid/Engine", "org.lucid.Engine", "ResetTuning",
        nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &err);
    if (res) g_variant_unref(res);
    if (err) g_error_free(err);
    return ok;
}

}  // namespace

int main() {
    char tmpl[] = "/tmp/lucid-dbus-lifecycle-XXXXXX";
    char *tmp = mkdtemp(tmpl);
    if (!tmp) {
        std::cerr << "FAIL: mkdtemp\n";
        return 1;
    }
    setenv("XDG_CONFIG_HOME", tmp, 1);
    setenv("XDG_STATE_HOME", tmp, 1);
    unsetenv("LUCID_STRENGTH");
    unsetenv("LUCID_TUNING");
    unsetenv("LUCID_EPHEMERAL");

    int failures = 0;
    auto require = [&](bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAIL: " << what << "\n";
            ++failures;
        }
    };

    GError *busErr = nullptr;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &busErr);
    if (!bus) {
        std::cerr << "FAIL: session bus unavailable: " << (busErr ? busErr->message : "unknown")
                  << "\n";
        if (busErr) g_error_free(busErr);
        std::filesystem::remove_all(tmp);
        return 1;
    }

    {
        BridgeServer bridge(47991, "lifecycle-test-token",
                            [](BrowserVideoReport) {}, [](const std::set<std::string> &) {},
                            [](BridgeControl) {}, [](DecodedFrameMsg) {},
                            [](PresentationMetrics) {});
        OvEngine ov("unused-models");
        ClEngine cl;
        FramePipeline pipeline(ov, cl, nullptr,
                               [](const std::string &, std::vector<uint8_t>) {},
                               [](const PipelineStats &) {}, []() {});
        Coordinator coord(bridge, pipeline, nullptr, nullptr);
        Json status = Json::makeObject();
        status.set("connected", Json::makeBool(false));
        status.set("presentedFPS", Json::makeNumber(0.0));
        status.set("status", Json::makeString("Waiting for browser video"));
        std::string err;

        // Normal startup/shutdown + D-Bus method availability.
        {
            EngineDbusService svc(coord);
            require(svc.start(err), "normal start");
            require(waitForName(bus, "org.lucid.Engine", true, 3000), "bus name acquired");
            require(checkGetStatus(bus), "GetStatus responds");
            require(checkIntegerTuning(bus), "integer-typed tuning values applied (F-03)");
            svc.notifyStatus(status);
            svc.stop();
            require(waitForName(bus, "org.lucid.Engine", false, 3000), "bus name released");
            svc.notifyStatus(status);  // post-stop notify must be a no-op
        }

        // Repeated normal start/stop on one service instance.
        {
            EngineDbusService svc(coord);
            for (int i = 0; i < 5; ++i) {
                require(svc.start(err), "repeated start");
                require(waitForName(bus, "org.lucid.Engine", true, 3000), "repeated name acquired");
                svc.stop();
                require(waitForName(bus, "org.lucid.Engine", false, 3000), "repeated name released");
            }
        }

        // stop() immediately after start() (stop-before-loop-run race).
        {
            EngineDbusService svc(coord);
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < 100; ++i) {
                require(svc.start(err), "immediate start");
                svc.stop();
            }
            const double ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - t0)
                                  .count();
            require(ms < 5000.0, "immediate start/stop completed without hang");
        }

        // StatusChanged emission concurrent with service shutdown.
        for (int iter = 0; iter < 20; ++iter) {
            EngineDbusService svc(coord);
            require(svc.start(err), "concurrent start");
            waitForName(bus, "org.lucid.Engine", true, 1000);
            std::atomic<bool> running{true};
            std::thread notifier([&] {
                while (running.load()) svc.notifyStatus(status);
            });
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            svc.stop();
            running = false;
            notifier.join();
        }
    }

    g_object_unref(bus);
    std::filesystem::remove_all(tmp);
    if (failures == 0) {
        std::cout << "PASS: dbus lifecycle tests\n";
        return 0;
    }
    return 1;
}
