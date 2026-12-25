#include "dbus_service.hpp"

#include "coordinator.hpp"
#include "util.hpp"

#include <gio/gio.h>
#include <chrono>
#include <cstring>

namespace lucid {
namespace {

const char *kBusName = "org.lucid.Engine";
const char *kObjectPath = "/org/lucid/Engine";
const char *kInterface = "org.lucid.Engine";

const char *kIntrospectionXml =
    "<node>"
    "  <interface name=\"org.lucid.Engine\">"
    "    <method name=\"GetStatus\">"
    "      <arg type=\"a{sv}\" name=\"status\" direction=\"out\"/>"
    "    </method>"
    "    <method name=\"SetEnabled\">"
    "      <arg type=\"b\" name=\"enabled\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"SetStrength\">"
    "      <arg type=\"s\" name=\"strength\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"SetLatency\">"
    "      <arg type=\"d\" name=\"latencySeconds\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"SetComparing\">"
    "      <arg type=\"b\" name=\"comparing\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"SetTuning\">"
    "      <arg type=\"a{sv}\" name=\"tuning\" direction=\"in\"/>"
    "    </method>"
    "    <method name=\"ResetTuning\"/>"
    "    <signal name=\"StatusChanged\">"
    "      <arg type=\"a{sv}\" name=\"status\"/>"
    "    </signal>"
    "  </interface>"
    "</node>";

// Json -> GVariant (floating reference sunk by the caller-facing helpers).
GVariant *jsonToVariant(const Json &j) {
    switch (j.type) {
        case Json::Type::Bool: return g_variant_new_boolean(j.boolean);
        case Json::Type::Number: return g_variant_new_double(j.number);
        case Json::Type::String: return g_variant_new_string(j.str.c_str());
        case Json::Type::Array: {
            GVariantBuilder b;
            g_variant_builder_init(&b, G_VARIANT_TYPE("av"));
            for (const auto &e : j.arr) {
                GVariant *c = g_variant_ref_sink(jsonToVariant(e));
                g_variant_builder_add(&b, "v", c);
                g_variant_unref(c);
            }
            return g_variant_builder_end(&b);
        }
        case Json::Type::Object: {
            GVariantBuilder b;
            g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
            for (const auto &[k, v] : j.obj) {
                GVariant *c = g_variant_ref_sink(jsonToVariant(v));
                g_variant_builder_add(&b, "{sv}", k.c_str(), c);
                g_variant_unref(c);
            }
            return g_variant_builder_end(&b);
        }
        case Json::Type::Null: break;
    }
    return g_variant_new_string("");
}

Json variantToJson(GVariant *v) {
    const GVariantType *t = g_variant_get_type(v);
    if (g_variant_type_equal(t, G_VARIANT_TYPE_VARIANT)) {
        GVariant *inner = g_variant_get_variant(v);
        Json out = variantToJson(inner);
        g_variant_unref(inner);
        return out;
    }
    if (g_variant_type_equal(t, G_VARIANT_TYPE_STRING))
        return Json::makeString(g_variant_get_string(v, nullptr));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_BOOLEAN))
        return Json::makeBool(g_variant_get_boolean(v));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_DOUBLE))
        return Json::makeNumber(g_variant_get_double(v));
    // Numeric tuning values may arrive as any D-Bus integer width depending
    // on the client SDK; accept all of them instead of silently dropping them.
    if (g_variant_type_equal(t, G_VARIANT_TYPE_BYTE))
        return Json::makeNumber(g_variant_get_byte(v));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_INT16))
        return Json::makeNumber(g_variant_get_int16(v));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_UINT16))
        return Json::makeNumber(g_variant_get_uint16(v));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_INT32))
        return Json::makeNumber(g_variant_get_int32(v));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_UINT32))
        return Json::makeNumber(g_variant_get_uint32(v));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_INT64))
        return Json::makeNumber(static_cast<double>(g_variant_get_int64(v)));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_UINT64))
        return Json::makeNumber(static_cast<double>(g_variant_get_uint64(v)));
    if (g_variant_type_equal(t, G_VARIANT_TYPE("a{sv}"))) {
        Json obj = Json::makeObject();
        GVariantIter *it = g_variant_iter_new(v);
        const char *key = nullptr;
        GVariant *val = nullptr;
        while (g_variant_iter_loop(it, "{sv}", &key, &val))
            obj.set(key, variantToJson(val));
        g_variant_iter_free(it);
        return obj;
    }
    if (g_variant_type_equal(t, G_VARIANT_TYPE_ARRAY)) {
        Json arr = Json::makeArray();
        GVariantIter *it = g_variant_iter_new(v);
        GVariant *child = nullptr;
        while (g_variant_iter_next(it, "v", &child)) {
            GVariant *inner = g_variant_get_variant(child);
            arr.arr.push_back(variantToJson(inner));
            g_variant_unref(inner);
            g_variant_unref(child);
        }
        g_variant_iter_free(it);
        return arr;
    }
    return Json::null();
}

GVariant *tupleOf(GVariant *inner) {  // takes ownership of inner
    GVariant *children[1] = {inner};
    GVariant *tuple = g_variant_new_tuple(children, 1);
    g_variant_unref(inner);
    return tuple;
}

void onMethodCall(GDBusConnection *, const gchar *, const gchar *objectPath,
                  const gchar *interfaceName, const gchar *methodName,
                  GVariant *parameters, GDBusMethodInvocation *invocation,
                  gpointer userData) {
    // userData is the Coordinator& registered with the object.
    Coordinator &coord = *static_cast<Coordinator *>(userData);
    (void)objectPath;
    if (std::strcmp(interfaceName, "org.freedesktop.DBus.Introspectable") == 0 &&
        std::strcmp(methodName, "Introspect") == 0) {
        g_dbus_method_invocation_return_value(
            invocation, g_variant_new("(s)", kIntrospectionXml));
        return;
    }
    if (std::strcmp(interfaceName, "org.freedesktop.DBus.Properties") == 0) {
        if (std::strcmp(methodName, "GetAll") == 0) {
            GVariantBuilder b;
            g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
            GVariant *empty = g_variant_builder_end(&b);
            g_dbus_method_invocation_return_value(
                invocation, tupleOf(g_variant_ref_sink(empty)));
            return;
        }
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.UnknownProperty", "No such property");
        return;
    }
    if (std::strcmp(interfaceName, kInterface) != 0) {
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.UnknownInterface", interfaceName);
        return;
    }
    const std::string method = methodName;
    if (method == "GetStatus") {
        GVariant *inner = g_variant_ref_sink(jsonToVariant(coord.statusSnapshot()));
        g_dbus_method_invocation_return_value(invocation, tupleOf(inner));
    } else if (method == "SetEnabled") {
        gboolean enabled = FALSE;
        g_variant_get(parameters, "(b)", &enabled);
        BridgeControl c;
        c.enabled = enabled != FALSE;
        coord.onControl(std::move(c));
        g_dbus_method_invocation_return_value(invocation, g_variant_new_tuple(nullptr, 0));
    } else if (method == "SetStrength") {
        const gchar *name = nullptr;
        g_variant_get(parameters, "(&s)", &name);
        const std::string s = name ? name : "";
        if (s != "off" && s != "subtle" && s != "standard" && s != "strong") {
            g_dbus_method_invocation_return_dbus_error(
                invocation, "org.lucid.Engine.InvalidStrength",
                "strength must be off, subtle, standard or strong");
            return;
        }
        coord.applyStrength(strengthFromName(s, Strength::Standard));
        g_dbus_method_invocation_return_value(invocation, g_variant_new_tuple(nullptr, 0));
    } else if (method == "SetLatency") {
        gdouble secs = 0;
        g_variant_get(parameters, "(d)", &secs);
        if (secs > 0) {
            BridgeControl c;
            c.latency = secs;
            coord.onControl(std::move(c));
        }
        g_dbus_method_invocation_return_value(invocation, g_variant_new_tuple(nullptr, 0));
    } else if (method == "SetComparing") {
        gboolean comparing = FALSE;
        g_variant_get(parameters, "(b)", &comparing);
        BridgeControl c;
        c.comparing = comparing != FALSE;
        coord.onControl(std::move(c));
        g_dbus_method_invocation_return_value(invocation, g_variant_new_tuple(nullptr, 0));
    } else if (method == "SetTuning") {
        GVariant *dict = g_variant_get_child_value(parameters, 0);
        Json j = variantToJson(dict);
        g_variant_unref(dict);
        if (j.isObject()) {
            BridgeControl c;
            c.tuning = j;
            coord.onControl(std::move(c));
        }
        g_dbus_method_invocation_return_value(invocation, g_variant_new_tuple(nullptr, 0));
    } else if (method == "ResetTuning") {
        BridgeControl c;
        c.resetTuning = true;
        coord.onControl(std::move(c));
        g_dbus_method_invocation_return_value(invocation, g_variant_new_tuple(nullptr, 0));
    } else {
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.UnknownMethod", methodName);
    }
}

}  // namespace

EngineDbusService::EngineDbusService(Coordinator &coord) : coord_(coord) {}

EngineDbusService::~EngineDbusService() { stop(); }

bool EngineDbusService::start(std::string &error) {
    if (running_.exchange(true)) {
        error.clear();
        return true;
    }
    stopped_ = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        startSettled_ = false;
        startOk_ = false;
        startError_.clear();
    }
    try {
        thread_ = std::thread([this] { run(); });
    } catch (const std::exception &e) {
        running_ = false;
        stopped_ = true;
        error = std::string("failed to start D-Bus service thread: ") + e.what();
        return false;
    }
    std::unique_lock<std::mutex> lk(mutex_);
    if (!startCv_.wait_for(lk, std::chrono::seconds(10),
                           [this] { return startSettled_; })) {
        error = "timed out waiting for session bus";
        return false;
    }
    error = startOk_ ? std::string() : startError_;
    return startOk_;
}

void EngineDbusService::settleStart(bool ok, const std::string &error) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (startSettled_) return;
        startSettled_ = true;
        startOk_ = ok;
        startError_ = error;
    }
    startCv_.notify_all();
}

void EngineDbusService::stop() {
    if (stopped_.exchange(true)) return;
    running_ = false;
    requestQuit();
    if (thread_.joinable()) thread_.join();
}

void EngineDbusService::requestQuit() {
    GMainLoop *loop = nullptr;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!loop_) return;
        loop = static_cast<GMainLoop *>(g_main_loop_ref(loop_));
    }
    // Queue the quit on the service's context rather than calling
    // g_main_loop_quit() directly: if stop() runs before g_main_loop_run()
    // starts, an early quit is lost. An attached source is dispatched once
    // the loop starts (and safely dropped if the loop already ended). The
    // source stores `this` rather than a GMainLoop ref so an undelivered
    // source cannot keep the loop/context alive.
    GSource *source = g_idle_source_new();
    g_source_set_callback(
        source,
        [](gpointer data) -> gboolean {
            auto *self = static_cast<EngineDbusService *>(data);
            GMainLoop *current = nullptr;
            {
                std::lock_guard<std::mutex> lk(self->mutex_);
                if (self->loop_) current = static_cast<GMainLoop *>(g_main_loop_ref(self->loop_));
            }
            if (current) {
                g_main_loop_quit(current);
                g_main_loop_unref(current);
            }
            return G_SOURCE_REMOVE;
        },
        this, nullptr);
    g_source_attach(source, g_main_loop_get_context(loop));
    g_source_unref(source);
    g_main_loop_unref(loop);
}

void EngineDbusService::notifyStatus(const Json &status) {
    GDBusConnection *conn = nullptr;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (conn_) conn = G_DBUS_CONNECTION(g_object_ref(conn_));
    }
    if (!conn) return;
    GVariant *inner = g_variant_ref_sink(jsonToVariant(status));
    GVariant *params = tupleOf(inner);
    GError *err = nullptr;
    g_dbus_connection_emit_signal(conn, nullptr, kObjectPath, kInterface,
                                  "StatusChanged", params, &err);
    if (err) {
        logWarn(std::string("D-Bus StatusChanged emit failed: ") + err->message);
        g_error_free(err);
    }
    // g_dbus_connection_emit_signal() takes ownership of params.
    // The connection reference keeps it alive if teardown starts concurrently.
    g_object_unref(conn);
}

void EngineDbusService::run() {
    GMainContext *ctx = g_main_context_new();
    g_main_context_push_thread_default(ctx);
    GMainLoop *loop = g_main_loop_new(ctx, FALSE);
    bool stopEarly = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (stopped_.load())
            stopEarly = true;
        else
            loop_ = loop;
    }
    if (stopEarly) {
        settleStart(false, "service stopped before start completed");
    } else {
        g_bus_get(G_BUS_TYPE_SESSION, nullptr,
                  [](GObject *, GAsyncResult *res, gpointer userData) {
                      auto *self = static_cast<EngineDbusService *>(userData);
                      GError *err = nullptr;
                      GDBusConnection *conn = g_bus_get_finish(res, &err);
                      if (!conn) {
                          std::string why = std::string("D-Bus session bus unavailable (") +
                                            (err ? err->message : "unknown") + ")";
                          logWarn(why + "; continuing headless without clarit-ui service");
                          if (err) g_error_free(err);
                          self->settleStart(false, why);
                          self->requestQuit();
                          return;
                      }
                      {
                          std::lock_guard<std::mutex> lk(self->mutex_);
                          self->conn_ = conn;
                      }
                      GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(kIntrospectionXml, &err);
                      if (!info) {
                          std::string why = std::string("D-Bus introspection parse failed: ") +
                                            (err ? err->message : "unknown");
                          logWarn(why);
                          if (err) g_error_free(err);
                          self->settleStart(false, why);
                          self->requestQuit();
                          return;
                      }
                      static const GDBusInterfaceVTable vtable = {onMethodCall, nullptr, nullptr, {nullptr}};
                      err = nullptr;
                      self->regId_ = g_dbus_connection_register_object(
                          conn, kObjectPath, info->interfaces[0], &vtable, &self->coord_, nullptr, &err);
                      g_dbus_node_info_unref(info);
                      if (!self->regId_) {
                          std::string why = std::string("D-Bus object registration failed: ") +
                                            (err ? err->message : "unknown");
                          logWarn(why);
                          if (err) g_error_free(err);
                          self->settleStart(false, why);
                          self->requestQuit();
                          return;
                      }
                      self->ownerId_ = g_bus_own_name_on_connection(
                          conn, kBusName, G_BUS_NAME_OWNER_FLAGS_NONE, nullptr, nullptr, self, nullptr);
                      self->settleStart(true, "");
                      logInfo("D-Bus UI service registered on session bus (org.lucid.Engine)");
                  },
                  this);
        g_main_loop_run(loop);
    }

    if (ownerId_) g_bus_unown_name(ownerId_);
    ownerId_ = 0;
    GDBusConnection *conn = nullptr;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        conn = conn_;
        conn_ = nullptr;
    }
    if (conn) {
        if (regId_) g_dbus_connection_unregister_object(conn, regId_);
        regId_ = 0;
        g_object_unref(conn);
    }
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (loop_ == loop) loop_ = nullptr;
    }
    g_main_loop_unref(loop);
    g_main_context_pop_thread_default(ctx);
    g_main_context_unref(ctx);
}

}  // namespace lucid
