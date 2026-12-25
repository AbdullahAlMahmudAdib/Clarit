// clarit-ui: GTK4/libadwaita control panel for clarit-engine (Clarit).
//
// A separate process from the engine. It talks to the engine only over the
// session bus (org.lucid.Engine, async GDBus) and exports its own
// org.kde.StatusNotifierItem + com.canonical.dbusmenu tray entry directly
// over GDBus - no GTK3 appindicator library, and the engine process is
// never linked with GTK. The tray menu always has an explicit
// "Open panel" item (never relies on left-click/Activate alone); if no
// StatusNotifierWatcher is available the panel simply runs as a window.
//
// Controls, labels, ranges, defaults and persisted keys mirror upstream
// ControlPanel.swift / MenuBarController.swift: sliders and stage toggles
// are applied live and not persisted; strength/enabled/latencySeconds
// persist in the engine's settings.json.
#include <adwaita.h>
#include <gio/gio.h>
#include <gtk/gtk.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <unistd.h>
#include <string>
#include <utility>
#include <vector>

namespace {

const char *kEngineIface = "org.lucid.Engine";
const char *kEnginePath = "/org/lucid/Engine";
const char *kVersion = "1.0.2";

const char *kStrengthNames[4] = {"off", "subtle", "standard", "strong"};
const char *kStrengthLabels[4] = {"Clean", "Subtle", "Standard", "Strong"};
const char *kStrengthDetails[4] = {
    "Reconstruction with the original color and contrast",
    "Gentle detail and a light touch on contrast",
    "Balanced detail for everyday streaming",
    "For very soft sources",
};

struct SliderDef {
    const char *key;
    const char *name;
    const char *help;
    double lo, hi;
};
const SliderDef kSliders[6] = {
    {"sharpness", "Sharpen", "How hard edges are pulled up", 0.0, 1.6},
    {"fine", "Detail", "Gain on fine texture", 0.0, 2.0},
    {"sourceDeblock", "Deblock", "Smooths compression blocking before scaling", 0.0, 0.08},
    {"blackPoint", "Black", "Puts crushed blacks back where they belong", 0.0, 0.10},
    {"contrast", "Contrast", "S-curve strength", 0.0, 0.50},
    {"saturation", "Colour", "Saturation, applied in Oklab when that stage is on", 0.8, 1.4},
};

struct StageDef {
    const char *key;
    const char *name;
    const char *help;
};
const StageDef kStages[7] = {
    {"stageSiting", "Chroma siting",
     "4:2:0 chroma is left-sited; without this colour lands half a pixel off"},
    {"stageMotion", "Motion alignment", "Reprojects history and rejects unreliable motion"},
    {"stageTaa", "Temporal", "Steadies compression noise between frames"},
    {"stageOklab", "Oklab colour", "Saturation that does not also change brightness"},
    {"stageLoopFilter", "Deblocking filter", "The H.264 loop filter, run without the bitstream"},
    {"stageCdef", "Dering", "AV1's CDEF, for mosquito noise around edges"},
    {"stageDeband", "Debanding", "Breaks up banding in skies and fades, and adds fine grain"},
};

// Tray menu item ids (com.canonical.dbusmenu).
enum MenuId {
    MID_OPEN = 1,
    MID_SEP1 = 2,
    MID_STATUS = 3,
    MID_STATS = 4,
    MID_SEP2 = 5,
    MID_ENABLE = 6,
    MID_QUALITY = 7,
    MID_Q0 = 71,
    MID_Q1 = 72,
    MID_Q2 = 73,
    MID_Q3 = 74,
    MID_SEP3 = 8,
    MID_LOGIN = 9,
    MID_LAB = 10,
    MID_SEP4 = 11,
    MID_VERSION = 12,
    MID_SEP5 = 13,
    MID_QUIT = 14,
};

struct App {
    GtkApplication *app = nullptr;
    GtkWindow *window = nullptr;
    bool debug = false;
    bool noTray = false;

    GtkSwitch *enableSwitch = nullptr;
    GtkLabel *badge = nullptr;
    GtkLabel *statusLabel = nullptr;
    GtkLabel *statsLabel = nullptr;
    GtkButton *compareBtn = nullptr;
    GtkLabel *compareLabel = nullptr;
    GtkToggleButton *qualityBtns[4] = {nullptr, nullptr, nullptr, nullptr};
    GtkLabel *qualityDetail = nullptr;
    GtkWidget *connHelp = nullptr;
    GtkSwitch *loginSwitch = nullptr;
    GtkLabel *loginError = nullptr;
    GtkScale *sliderScales[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    GtkLabel *sliderValues[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    GtkCheckButton *stageChecks[7] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    GtkWidget *devExpander = nullptr;
    GtkButton *testLabBtn = nullptr;

    GDBusProxy *proxy = nullptr;
    bool proxyCreating = false;
    guint proxyRetrySource = 0;
    guint proxySubId = 0;
    bool updating = false;

    // Mirror of engine state, for the tray menu and compare gating.
    bool curEnabled = true;
    bool curEnhancing = false;
    bool curComparing = false;
    int curStrength = 2;  // standard
    std::string curStatus = "Waiting for browser video";
    std::string curStats;
    bool loginEnabled = false;

    // Tray (StatusNotifierItem) state.
    GDBusConnection *trayConn = nullptr;
    bool trayActive = false;
    guint menuRevision = 1;
};

App g;

std::string exeDir() {
    char buf[4096];
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return ".";
    buf[n] = '\0';
    return std::filesystem::path(buf).parent_path().string();
}

std::string formatValue(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), v >= 1 ? "%.2f" : "%.3f", v);
    return buf;
}

int strengthIndex(const std::string &name) {
    for (int i = 0; i < 4; ++i)
        if (name == kStrengthNames[i]) return i;
    return 2;
}

// --- GVariant dict helpers -------------------------------------------------

std::string dictString(GVariant *dict, const char *key, const std::string &fallback) {
    if (!dict) return fallback;
    GVariant *v = g_variant_lookup_value(dict, key, G_VARIANT_TYPE_STRING);
    if (!v) return fallback;
    const char *s = g_variant_get_string(v, nullptr);
    std::string out = s ? s : "";
    g_variant_unref(v);
    return out;
}

bool dictBool(GVariant *dict, const char *key, bool fallback) {
    if (!dict) return fallback;
    GVariant *v = g_variant_lookup_value(dict, key, G_VARIANT_TYPE_BOOLEAN);
    if (!v) return fallback;
    bool out = g_variant_get_boolean(v) != FALSE;
    g_variant_unref(v);
    return out;
}

double dictDouble(GVariant *dict, const char *key, double fallback) {
    if (!dict) return fallback;
    GVariant *v = g_variant_lookup_value(dict, key, G_VARIANT_TYPE_DOUBLE);
    if (!v) {
        v = g_variant_lookup_value(dict, key, G_VARIANT_TYPE_INT64);
        if (!v) return fallback;
        double out = static_cast<double>(g_variant_get_int64(v));
        g_variant_unref(v);
        return out;
    }
    double out = g_variant_get_double(v);
    g_variant_unref(v);
    return out;
}

GVariant *tuningDict(GVariant *status) {
    if (!status) return nullptr;
    return g_variant_lookup_value(status, "tuning", G_VARIANT_TYPE_VARDICT);
}

// --- Engine D-Bus client (all async) ---------------------------------------

void callEngine(const char *method, GVariant *params) {
    if (!g.proxy) {
        g_warning("clarit-ui: engine proxy unavailable, dropping %s", method);
        if (params) g_variant_unref(params);
        return;
    }
    g_dbus_proxy_call(g.proxy, method, params, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
                      [](GObject *p, GAsyncResult *res, gpointer) {
                          GError *err = nullptr;
                          GVariant *r = g_dbus_proxy_call_finish(G_DBUS_PROXY(p), res, &err);
                          if (r) g_variant_unref(r);
                          if (err) {
                              g_warning("clarit-ui: engine call failed: %s", err->message);
                              g_error_free(err);
                          }
                      },
                      nullptr);
}

void callGetStatus();
void applyStatus(GVariant *dict);

void callSetEnabled(bool enabled) {
    callEngine("SetEnabled", g_variant_new("(b)", enabled));
}
void callSetStrength(int idx) {
    callEngine("SetStrength", g_variant_new("(s)", kStrengthNames[idx]));
}
void callSetComparing(bool comparing) {
    callEngine("SetComparing", g_variant_new("(b)", comparing));
}
void callResetTuning() { callEngine("ResetTuning", g_variant_new_tuple(nullptr, 0)); }
void callSetTuningOne(const char *key, double value) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    GVariant *v = g_variant_new_double(value);
    g_variant_builder_add(&b, "{sv}", key, v);
    GVariant *dict = g_variant_builder_end(&b);
    // builder_add refs v; the tuple takes the dict.
    callEngine("SetTuning", g_variant_new("(@a{sv})", dict));
}

void onGetStatus(GObject *p, GAsyncResult *res, gpointer) {
    GError *err = nullptr;
    GVariant *r = g_dbus_proxy_call_finish(G_DBUS_PROXY(p), res, &err);
    if (err) {
        g_warning("clarit-ui: GetStatus failed: %s", err->message);
        g_error_free(err);
        return;
    }
    if (!r) return;
    GVariant *dict = g_variant_get_child_value(r, 0);
    applyStatus(dict);
    g_variant_unref(dict);
    g_variant_unref(r);
}

void callGetStatus() {
    if (!g.proxy) return;
    g_dbus_proxy_call(g.proxy, "GetStatus", nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
                      onGetStatus, nullptr);
}

void onStatusChanged(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                     const gchar *, GVariant *parameters, gpointer) {
    GVariant *dict = g_variant_get_child_value(parameters, 0);
    applyStatus(dict);
    g_variant_unref(dict);
}

void onProxyReady(GObject *, GAsyncResult *res, gpointer) {
    GError *err = nullptr;
    GDBusProxy *proxy = g_dbus_proxy_new_finish(res, &err);
    g.proxyCreating = false;
    if (err || !proxy) {
        g_warning("clarit-ui: engine not reachable yet (%s); will retry",
                  err ? err->message : "unknown");
        if (err) g_error_free(err);
        g.proxy = nullptr;
        return;
    }
    g.proxy = proxy;
    g.proxySubId = g_dbus_connection_signal_subscribe(
        g_dbus_proxy_get_connection(proxy), kEngineIface, kEngineIface, "StatusChanged",
        kEnginePath, nullptr, G_DBUS_SIGNAL_FLAGS_NONE, onStatusChanged, nullptr, nullptr);
    g_debug("clarit-ui: connected to engine D-Bus service");
    callGetStatus();
}

void ensureProxy() {
    if (g.proxy || g.proxyCreating) return;
    g.proxyCreating = true;
    g_dbus_proxy_new_for_bus(G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, nullptr, kEngineIface,
                             kEnginePath, kEngineIface, nullptr, onProxyReady, nullptr);
}

gboolean onProxyRetry(gpointer) {
    if (!g.proxy) ensureProxy();
    return G_SOURCE_CONTINUE;
}

// --- Tray (StatusNotifierItem + dbusmenu) ----------------------------------

void trayBumpMenu();
void showPanel();

GVariant *lookupTrayProperty(const char *iface, const char *prop) {
    const bool isItem = std::strcmp(iface, "org.kde.StatusNotifierItem") == 0;
    const bool isMenu = std::strcmp(iface, "com.canonical.dbusmenu") == 0;
    if (!isItem && !isMenu) return nullptr;
    if (isItem) {
        if (std::strcmp(prop, "Category") == 0) return g_variant_new_string("ApplicationStatus");
        if (std::strcmp(prop, "Id") == 0) return g_variant_new_string("clarit-ui");
        if (std::strcmp(prop, "Title") == 0) return g_variant_new_string("Clarit");
        if (std::strcmp(prop, "Status") == 0)
            return g_variant_new_string(g.curEnabled ? "Active" : "Passive");
        if (std::strcmp(prop, "WindowId") == 0) return g_variant_new_int32(0);
        if (std::strcmp(prop, "IconName") == 0) return g_variant_new_string("com.clarit.App");
        if (std::strcmp(prop, "IconTheme") == 0) return g_variant_new_string("");
        if (std::strcmp(prop, "AttentionIconName") == 0) return g_variant_new_string("");
        if (std::strcmp(prop, "AttentionMovieName") == 0) return g_variant_new_string("");
        if (std::strcmp(prop, "Menu") == 0) return g_variant_new_object_path("/StatusNotifierItem/Menu");
        if (std::strcmp(prop, "ItemIsMenu") == 0) return g_variant_new_boolean(FALSE);
        return nullptr;
    }
    if (std::strcmp(prop, "Revision") == 0) return g_variant_new_uint32(g.menuRevision);
    if (std::strcmp(prop, "TextDirection") == 0) return g_variant_new_string("ltr");
    if (std::strcmp(prop, "Version") == 0) return g_variant_new_uint32(3);
    if (std::strcmp(prop, "Status") == 0) return g_variant_new_string("normal");
    return nullptr;
}

const char *const kItemProps[] = {"Category", "Id", "Title", "Status", "WindowId",
                                  "IconName", "IconTheme", "AttentionIconName",
                                  "AttentionMovieName", "Menu", "ItemIsMenu"};
const char *const kMenuProps[] = {"Revision", "TextDirection", "Version", "Status"};

GVariant *propsDict(const char *iface) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    const char *const *list = std::strcmp(iface, "org.kde.StatusNotifierItem") == 0 ? kItemProps : kMenuProps;
    const std::size_t n = std::strcmp(iface, "org.kde.StatusNotifierItem") == 0
                              ? sizeof(kItemProps) / sizeof(kItemProps[0])
                              : sizeof(kMenuProps) / sizeof(kMenuProps[0]);
    for (std::size_t i = 0; i < n; ++i) {
        GVariant *v = lookupTrayProperty(iface, list[i]);
        if (v) g_variant_builder_add(&b, "{sv}", list[i], v);  // sinks v
    }
    return g_variant_builder_end(&b);
}

GVariant *onTrayGetProperty(GDBusConnection *, const gchar *, const gchar *,
                            const gchar *interfaceName, const gchar *propertyName,
                            GError **error, gpointer) {
    GVariant *v = lookupTrayProperty(interfaceName, propertyName);
    if (!v) {
        g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
                    "Unknown property %s.%s", interfaceName, propertyName);
        return nullptr;
    }
    return g_variant_ref_sink(v);
}

const char *kItemXml =
    "<node>"
    "  <interface name=\"org.kde.StatusNotifierItem\">"
    "    <method name=\"Activate\"><arg type=\"i\" direction=\"in\"/><arg type=\"i\" direction=\"in\"/></method>"
    "    <method name=\"SecondaryActivate\"><arg type=\"i\" direction=\"in\"/><arg type=\"i\" direction=\"in\"/></method>"
    "    <method name=\"ContextMenu\"><arg type=\"i\" direction=\"in\"/><arg type=\"i\" direction=\"in\"/></method>"
    "    <method name=\"Scroll\"><arg type=\"i\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/></method>"
    "    <signal name=\"NewTitle\"/>"
    "    <signal name=\"NewIcon\"/>"
    "    <signal name=\"NewStatus\"><arg type=\"s\"/></signal>"
    "    <signal name=\"NewAttentionIcon\"/>"
    "    <signal name=\"NewOverlayIcon\"/>"
    "    <signal name=\"NewToolTip\"/>"
    "    <property name=\"Category\" type=\"s\" access=\"read\"/>"
    "    <property name=\"Id\" type=\"s\" access=\"read\"/>"
    "    <property name=\"Title\" type=\"s\" access=\"read\"/>"
    "    <property name=\"Status\" type=\"s\" access=\"read\"/>"
    "    <property name=\"WindowId\" type=\"i\" access=\"read\"/>"
    "    <property name=\"IconName\" type=\"s\" access=\"read\"/>"
    "    <property name=\"IconTheme\" type=\"s\" access=\"read\"/>"
    "    <property name=\"Menu\" type=\"o\" access=\"read\"/>"
    "    <property name=\"AttentionIconName\" type=\"s\" access=\"read\"/>"
    "    <property name=\"AttentionMovieName\" type=\"s\" access=\"read\"/>"
    "    <property name=\"ItemIsMenu\" type=\"b\" access=\"read\"/>"
    "  </interface>"
    "</node>";

const char *kMenuXml =
    "<node>"
    "  <interface name=\"com.canonical.dbusmenu\">"
    "    <method name=\"GetLayout\">"
    "      <arg type=\"u\" name=\"parentId\" direction=\"in\"/>"
    "      <arg type=\"i\" name=\"recursionDepth\" direction=\"in\"/>"
    "      <arg type=\"as\" name=\"propertyNames\" direction=\"in\"/>"
    "      <arg type=\"u\" name=\"revision\" direction=\"out\"/>"
    "      <arg type=\"v\" name=\"layout\" direction=\"out\"/>"
    "    </method>"
    "    <method name=\"GetGroupProperties\">"
    "      <arg type=\"au\" name=\"ids\" direction=\"in\"/>"
    "      <arg type=\"as\" name=\"propertyNames\" direction=\"in\"/>"
    "      <arg type=\"a(ia{sv})\" name=\"properties\" direction=\"out\"/>"
    "    </method>"
    "    <method name=\"AboutToShow\">"
    "      <arg type=\"u\" name=\"id\" direction=\"in\"/>"
    "      <arg type=\"b\" name=\"willShow\" direction=\"out\"/>"
    "    </method>"
    "    <method name=\"Event\">"
    "      <arg type=\"u\" name=\"id\" direction=\"in\"/>"
    "      <arg type=\"s\" name=\"eventId\" direction=\"in\"/>"
    "      <arg type=\"v\" name=\"data\" direction=\"in\"/>"
    "      <arg type=\"u\" name=\"timestamp\" direction=\"in\"/>"
    "    </method>"
    "    <signal name=\"LayoutUpdated\">"
    "      <arg type=\"u\" name=\"revision\"/>"
    "      <arg type=\"u\" name=\"parent\"/>"
    "    </signal>"
    "    <property name=\"Revision\" type=\"u\" access=\"read\"/>"
    "    <property name=\"TextDirection\" type=\"s\" access=\"read\"/>"
    "    <property name=\"Version\" type=\"u\" access=\"read\"/>"
    "    <property name=\"Status\" type=\"s\" access=\"read\"/>"
    "  </interface>"
    "</node>";

// --- dbusmenu layout construction ------------------------------------------

// Ownership rules (verified empirically against GLib 2.88):
//  - g_variant_builder_add with a floating GVariant* sinks (consumes) it.
//  - g_variant_new_variant sinks a floating child.
//  - "v" in a g_variant_new/builder_add format wraps the passed GVariant in
//    a variant (so passing an already-wrapped variant double-wraps it).
//  - "@type" in g_variant_new format sinks the argument.
// So: never unref a floating variant after handing it to a builder,
// g_variant_new_variant, or an "@" format. menuItem/childrenArray take
// ownership of floating args.
GVariant *menuItem(gint id, GVariant *props /*a{sv} floating*/, GVariant *children /*av floating or null*/) {
    GVariant *kids = children ? children : g_variant_new_array(G_VARIANT_TYPE_VARIANT, nullptr, 0);
    return g_variant_new("(i@a{sv}@av)", id, props, kids);
}

GVariant *childrenArray(std::vector<GVariant *> items) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("av"));
    for (GVariant *it : items)
        g_variant_builder_add(&b, "v", it);  // "v" wraps it and sinks it
    return g_variant_builder_end(&b);
}

GVariant *labelProps(const char *label, gboolean enabled, gboolean visible = TRUE) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(label));
    g_variant_builder_add(&b, "{sv}", "enabled", g_variant_new_boolean(enabled));
    g_variant_builder_add(&b, "{sv}", "visible", g_variant_new_boolean(visible));
    return g_variant_builder_end(&b);
}

GVariant *toggleProps(const char *label, const char *toggleType, gint state) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(label));
    g_variant_builder_add(&b, "{sv}", "enabled", g_variant_new_boolean(TRUE));
    g_variant_builder_add(&b, "{sv}", "toggle-type", g_variant_new_string(toggleType));
    g_variant_builder_add(&b, "{sv}", "toggle-state", g_variant_new_int32(state));
    return g_variant_builder_end(&b);
}

GVariant *separatorItem(gint id) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b, "{sv}", "type", g_variant_new_string("separator"));
    return menuItem(id, g_variant_builder_end(&b), nullptr);
}

GVariant *buildMenuLayout() {
    std::vector<GVariant *> qualityKids;
    for (int i = 0; i < 4; ++i) {
        qualityKids.push_back(menuItem(MID_Q0 + i,
                                       toggleProps(kStrengthLabels[i], "radio",
                                                   g.curStrength == i ? 1 : 0),
                                       nullptr));
    }
    GVariant *rootProps = labelProps("", TRUE);
    std::vector<GVariant *> kids;
    kids.push_back(menuItem(MID_OPEN, labelProps("Open panel", TRUE), nullptr));
    kids.push_back(separatorItem(MID_SEP1));
    kids.push_back(menuItem(MID_STATUS, labelProps(g.curStatus.c_str(), FALSE), nullptr));
    kids.push_back(menuItem(MID_STATS,
                            labelProps(g.curStats.c_str(), FALSE, !g.curStats.empty()),
                            nullptr));
    kids.push_back(separatorItem(MID_SEP2));
    kids.push_back(menuItem(MID_ENABLE,
                            toggleProps("Enhance Browser Video", "checkmark",
                                        g.curEnabled ? 1 : 0),
                            nullptr));
    kids.push_back(menuItem(MID_QUALITY, labelProps("Quality", TRUE),
                            childrenArray(std::move(qualityKids))));
    kids.push_back(separatorItem(MID_SEP3));
    kids.push_back(menuItem(MID_LOGIN,
                            toggleProps("Launch at Login", "checkmark",
                                        g.loginEnabled ? 1 : 0),
                            nullptr));
    kids.push_back(menuItem(MID_LAB, labelProps("Open Test Lab\xe2\x80\xa6", TRUE), nullptr));
    kids.push_back(separatorItem(MID_SEP4));
    kids.push_back(menuItem(MID_VERSION, labelProps(("Clarit " + std::string(kVersion)).c_str(), FALSE),
                            nullptr));
    kids.push_back(separatorItem(MID_SEP5));
    kids.push_back(menuItem(MID_QUIT, labelProps("Quit Clarit", TRUE), nullptr));
    return menuItem(0, rootProps, childrenArray(std::move(kids)));
}

// Property filtering and lookup for GetGroupProperties. Layout nodes are
// (id, properties, children) tuples; findMenuProps returns a new ref to the
// matching item's a{sv}, or nullptr.
bool propertyRequested(GVariant *names, const char *key) {
    gsize n = g_variant_n_children(names);
    if (n == 0) return true;
    for (gsize i = 0; i < n; ++i) {
        GVariant *v = g_variant_get_child_value(names, i);
        const gchar *name = g_variant_get_string(v, nullptr);
        bool match = std::strcmp(name, key) == 0;
        g_variant_unref(v);
        if (match) return true;
    }
    return false;
}

GVariant *filterMenuProps(GVariant *props, GVariant *names) {
    if (g_variant_n_children(names) == 0) return props;
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    GVariantIter iter;
    g_variant_iter_init(&iter, props);
    const gchar *key = nullptr;
    GVariant *value = nullptr;
    while (g_variant_iter_next(&iter, "{&sv}", &key, &value)) {
        if (propertyRequested(names, key))
            g_variant_builder_add(&b, "{sv}", key, value);
        else
            g_variant_unref(value);
    }
    g_variant_unref(props);
    return g_variant_builder_end(&b);
}

GVariant *findMenuProps(GVariant *node, guint target) {
    gint id = 0;
    GVariant *props = nullptr;
    GVariant *kids = nullptr;
    g_variant_get(node, "(i@a{sv}@av)", &id, &props, &kids);
    if (static_cast<guint>(id) == target) {
        g_variant_unref(kids);
        return props;
    }
    GVariant *found = nullptr;
    gsize n = g_variant_n_children(kids);
    for (gsize i = 0; i < n && !found; ++i) {
        GVariant *child = g_variant_get_child_value(kids, i);
        GVariant *sub = g_variant_get_variant(child);
        found = findMenuProps(sub, target);
        g_variant_unref(sub);
        g_variant_unref(child);
    }
    g_variant_unref(kids);
    g_variant_unref(props);
    return found;
}

void collectMenuProps(GVariant *node, GVariant *names, GVariantBuilder *b) {
    gint id = 0;
    GVariant *props = nullptr;
    GVariant *kids = nullptr;
    g_variant_get(node, "(i@a{sv}@av)", &id, &props, &kids);
    g_variant_builder_add(b, "(i@a{sv})", id, filterMenuProps(props, names));
    gsize n = g_variant_n_children(kids);
    for (gsize i = 0; i < n; ++i) {
        GVariant *child = g_variant_get_child_value(kids, i);
        GVariant *sub = g_variant_get_variant(child);
        collectMenuProps(sub, names, b);
        g_variant_unref(sub);
        g_variant_unref(child);
    }
    g_variant_unref(kids);
}

void trayBumpMenu() {
    g.menuRevision++;
    if (!g.trayConn) return;
    GError *err = nullptr;
    g_dbus_connection_emit_signal(g.trayConn, nullptr, "/StatusNotifierItem/Menu",
                                  "com.canonical.dbusmenu", "LayoutUpdated",
                                  g_variant_new("(uu)", g.menuRevision, 0u), &err);
    if (err) {
        g_warning("clarit-ui: LayoutUpdated emit failed: %s", err->message);
        g_error_free(err);
        err = nullptr;
    }
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b, "{sv}", "Status",
                          g_variant_new_string(g.curEnabled ? "Active" : "Passive"));
    GVariant *changed = g_variant_builder_end(&b);
    // "@" takes ownership of changed; nullptr is an empty string array.
    GVariant *params = g_variant_new("(s@a{sv}as)", "org.kde.StatusNotifierItem", changed,
                                     nullptr);
    g_dbus_connection_emit_signal(g.trayConn, nullptr, "/StatusNotifierItem",
                                  "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                  params, &err);
    if (err) {
        g_warning("clarit-ui: PropertiesChanged emit failed: %s", err->message);
        g_error_free(err);
    }
    // g_dbus_connection_emit_signal() takes ownership of params.
}

// --- Tray method handlers ----------------------------------------------------

void handlePropertiesCall(const char *interfaceName, const char *methodName,
                          GVariant *parameters, GDBusMethodInvocation *invocation) {
    if (std::strcmp(methodName, "Get") == 0) {
        const gchar *iface = nullptr, *prop = nullptr;
        g_variant_get(parameters, "(&s&s)", &iface, &prop);
        GVariant *v = lookupTrayProperty(interfaceName, prop);
        // lookupTrayProperty keys on the object interface, not the
        // Properties interface name passed in the call.
        if (!v) v = lookupTrayProperty(iface, prop);
        if (!v) {
            g_dbus_method_invocation_return_dbus_error(
                invocation, "org.freedesktop.DBus.UnknownProperty", prop);
            return;
        }
        GVariant *wrapped = g_variant_new_variant(v);  // sinks v
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(v)", wrapped));
        g_variant_unref(wrapped);  // "(v)" refs wrapped; balance our ref
        return;
    }
    if (std::strcmp(methodName, "GetAll") == 0) {
        GVariant *dict = propsDict(interfaceName);
        GVariant *children[1] = {g_variant_ref_sink(dict)};
        GVariant *tuple = g_variant_new_tuple(children, 1);
        g_dbus_method_invocation_return_value(invocation, tuple);
        return;
    }
    g_dbus_method_invocation_return_dbus_error(invocation,
                                               "org.freedesktop.DBus.UnknownMethod", methodName);
}

void onItemMethodCall(GDBusConnection *, const gchar *, const gchar *, const gchar *interfaceName,
                      const gchar *methodName, GVariant *, GDBusMethodInvocation *invocation,
                      gpointer) {
    if (std::strcmp(interfaceName, "org.freedesktop.DBus.Properties") == 0) {
        handlePropertiesCall("org.kde.StatusNotifierItem", methodName,
                             g_dbus_method_invocation_get_parameters(invocation), invocation);
        return;
    }
    if (std::strcmp(interfaceName, "org.freedesktop.DBus.Introspectable") == 0) {
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(s)", kItemXml));
        return;
    }
    if (std::strcmp(methodName, "Activate") == 0 ||
        std::strcmp(methodName, "SecondaryActivate") == 0) {
        // Convenience only: the menu's explicit "Open panel" is primary.
        showPanel();
        g_dbus_method_invocation_return_value(invocation, g_variant_new_tuple(nullptr, 0));
        return;
    }
    g_dbus_method_invocation_return_value(invocation, g_variant_new_tuple(nullptr, 0));
}

void setLoginEnabled(bool enabled);
void openTestLab();

void onMenuMethodCall(GDBusConnection *, const gchar *, const gchar *, const gchar *interfaceName,
                      const gchar *methodName, GVariant *parameters,
                      GDBusMethodInvocation *invocation, gpointer) {
    if (std::strcmp(interfaceName, "org.freedesktop.DBus.Properties") == 0) {
        handlePropertiesCall("com.canonical.dbusmenu", methodName, parameters, invocation);
        return;
    }
    if (std::strcmp(interfaceName, "org.freedesktop.DBus.Introspectable") == 0) {
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(s)", kMenuXml));
        return;
    }
    if (std::strcmp(methodName, "GetLayout") == 0) {
        GVariant *layout = buildMenuLayout();                    // floating
        GVariant *wrapped = g_variant_new_variant(layout);       // sinks layout
        g_dbus_method_invocation_return_value(
            invocation, g_variant_new("(u@v)", g.menuRevision, wrapped));  // sinks wrapped
        return;
    }
    if (std::strcmp(methodName, "GetGroupProperties") == 0) {
        GVariant *ids = g_variant_get_child_value(parameters, 0);
        GVariant *names = g_variant_get_child_value(parameters, 1);
        GVariant *layout = buildMenuLayout();
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a(ia{sv})"));
        gsize nIds = g_variant_n_children(ids);
        if (nIds == 0) {
            collectMenuProps(layout, names, &b);
        } else {
            for (gsize i = 0; i < nIds; ++i) {
                GVariant *idv = g_variant_get_child_value(ids, i);
                guint id = g_variant_get_uint32(idv);
                g_variant_unref(idv);
                GVariant *props = findMenuProps(layout, id);
                if (props)
                    g_variant_builder_add(&b, "(i@a{sv})", static_cast<gint>(id),
                                          filterMenuProps(props, names));
            }
        }
        g_variant_unref(ids);
        g_variant_unref(names);
        g_variant_unref(layout);
        g_dbus_method_invocation_return_value(
            invocation, g_variant_new("(@a(ia{sv}))", g_variant_builder_end(&b)));
        return;
    }
    if (std::strcmp(methodName, "AboutToShow") == 0) {
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(b)", FALSE));
        return;
    }
    if (std::strcmp(methodName, "Event") == 0) {
        guint32 id = 0;
        const gchar *eventId = nullptr;
        GVariant *data = nullptr;
        guint32 timestamp = 0;
        g_variant_get(parameters, "(u&svu)", &id, &eventId, &data, &timestamp);
        if (data) g_variant_unref(data);
        if (eventId && std::strcmp(eventId, "clicked") == 0) {
            switch (id) {
                case MID_OPEN: showPanel(); break;
                case MID_ENABLE: callSetEnabled(!g.curEnabled); break;
                case MID_Q0: case MID_Q1: case MID_Q2: case MID_Q3:
                    callSetStrength(static_cast<int>(id) - MID_Q0);
                    break;
                case MID_LOGIN: setLoginEnabled(!g.loginEnabled); break;
                case MID_LAB: openTestLab(); break;
                case MID_QUIT: g_application_quit(G_APPLICATION(g.app)); break;
                default: break;
            }
        }
        g_dbus_method_invocation_return_value(invocation, g_variant_new_tuple(nullptr, 0));
        return;
    }
    g_dbus_method_invocation_return_dbus_error(invocation,
                                               "org.freedesktop.DBus.UnknownMethod", methodName);
}

void onWatcherRegister(GObject *, GAsyncResult *res, gpointer) {
    GError *err = nullptr;
    GVariant *r = g_dbus_connection_call_finish(g.trayConn, res, &err);
    if (r) g_variant_unref(r);
    if (err) {
        g_warning("clarit-ui: StatusNotifierWatcher unavailable (%s); window-only mode",
                  err->message);
        g_error_free(err);
        g.trayActive = false;
        return;
    }
    g.trayActive = true;
    g_info("clarit-ui: StatusNotifierItem registered with watcher");
}

void setupTray() {
    if (g.noTray) {
        g_info("clarit-ui: tray disabled (--no-tray), window-only mode");
        return;
    }
    g_bus_get(G_BUS_TYPE_SESSION, nullptr,
              [](GObject *, GAsyncResult *res, gpointer) {
                  GError *err = nullptr;
                  GDBusConnection *conn = g_bus_get_finish(res, &err);
                  if (!conn) {
                      g_warning("clarit-ui: no session bus (%s); window-only mode",
                                err ? err->message : "?");
                      if (err) g_error_free(err);
                      return;
                  }
                  g.trayConn = conn;
                  static const GDBusInterfaceVTable itemVtable = {onItemMethodCall, onTrayGetProperty, nullptr, {nullptr}};
                  static const GDBusInterfaceVTable menuVtable = {onMenuMethodCall, onTrayGetProperty, nullptr, {nullptr}};
                  GDBusNodeInfo *itemInfo = g_dbus_node_info_new_for_xml(kItemXml, &err);
                  GDBusNodeInfo *menuInfo = g_dbus_node_info_new_for_xml(kMenuXml, &err);
                  if (!itemInfo || !menuInfo) {
                      g_warning("clarit-ui: tray introspection parse failed: %s",
                                err ? err->message : "?");
                      if (err) g_error_free(err);
                      return;
                  }
                  guint itemReg = g_dbus_connection_register_object(
                      conn, "/StatusNotifierItem", itemInfo->interfaces[0], &itemVtable, nullptr, nullptr, nullptr);
                  guint menuReg = g_dbus_connection_register_object(
                      conn, "/StatusNotifierItem/Menu", menuInfo->interfaces[0], &menuVtable, nullptr, nullptr, nullptr);
                  g_dbus_node_info_unref(itemInfo);
                  g_dbus_node_info_unref(menuInfo);
                  if (!itemReg || !menuReg) {
                      g_warning("clarit-ui: tray object registration failed; window-only mode");
                      return;
                  }
                  const gchar *unique = g_dbus_connection_get_unique_name(conn);
                  std::string service = std::string(unique ? unique : ":1.0") + "/StatusNotifierItem";
                  g_dbus_connection_call(conn, "org.kde.StatusNotifierWatcher",
                                         "/StatusNotifierWatcher",
                                         "org.kde.StatusNotifierWatcher",
                                         "RegisterStatusNotifierItem",
                                         g_variant_new("(s)", service.c_str()), nullptr,
                                         G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, onWatcherRegister,
                                         nullptr);
              },
              nullptr);
}

// --- Launch at login (systemd --user) --------------------------------------

void refreshLoginState();

using DoneFn = void (*)(bool, const std::string &);

void onSubprocessDone(GObject *proc, GAsyncResult *res, gpointer userData) {
    auto *done = static_cast<DoneFn *>(userData);
    GError *err = nullptr;
    GBytes *out = nullptr, *errBytes = nullptr;
    g_subprocess_communicate_finish(G_SUBPROCESS(proc), res, &out, &errBytes, &err);
    std::string stdoutText, stderrText;
    if (out) {
        gsize len = 0;
        const char *data = static_cast<const char *>(g_bytes_get_data(out, &len));
        if (data) stdoutText.assign(data, len);
        g_bytes_unref(out);
    }
    if (errBytes) {
        gsize len = 0;
        const char *data = static_cast<const char *>(g_bytes_get_data(errBytes, &len));
        if (data) stderrText.assign(data, len);
        g_bytes_unref(errBytes);
    }
    int status = g_subprocess_get_exit_status(G_SUBPROCESS(proc));
    if (err) {
        (*done)(false, err->message);
        g_error_free(err);
    } else if (status != 0) {
        std::string msg = stderrText.empty() ? "systemctl exited nonzero" : stderrText;
        while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) msg.pop_back();
        (*done)(false, msg);
    } else {
        (*done)(true, stdoutText);
    }
    delete done;
}

void runSystemctl(std::vector<const char *> args, DoneFn done) {
    GSubprocessLauncher *launcher = g_subprocess_launcher_new(
        static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                      G_SUBPROCESS_FLAGS_STDERR_PIPE));
    GError *err = nullptr;
    GSubprocess *proc = g_subprocess_launcher_spawnv(launcher, args.data(), &err);
    g_object_unref(launcher);
    if (!proc) {
        g_warning("clarit-ui: failed to spawn systemctl: %s", err ? err->message : "?");
        if (err) g_error_free(err);
        done(false, "could not run systemctl");
        return;
    }
    auto *cb = new DoneFn(done);
    g_subprocess_communicate_async(proc, nullptr, nullptr, onSubprocessDone, cb);
    g_object_unref(proc);
}

std::string trimCopy(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
    std::size_t begin = 0;
    while (begin < s.size() && (s[begin] == ' ' || s[begin] == '\t')) ++begin;
    return s.substr(begin);
}

void refreshLoginStateImpl(bool ok, const std::string &out) {
    bool enabled = ok && trimCopy(out) == "enabled";
    g.loginEnabled = enabled;
    if (g.loginSwitch) {
        g.updating = true;
        gtk_switch_set_active(g.loginSwitch, enabled);
        g.updating = false;
    }
    if (!ok && g.loginError) {
        // is-enabled prints "disabled"/errors for missing units; stay silent
        // unless the switch was just used (setLoginEnabled reports there).
    }
    trayBumpMenu();
}

void refreshLoginState() {
    runSystemctl({"systemctl", "--user", "is-enabled", "clarit-ui.service", nullptr},
                 refreshLoginStateImpl);
}

void onLoginToggled(bool ok, const std::string &msg) {
    if (!ok && g.loginError) {
        std::string text = "Couldn\xe2\x80\x99t change launch at login: " + trimCopy(msg);
        gtk_label_set_text(g.loginError, text.c_str());
        gtk_widget_set_visible(GTK_WIDGET(g.loginError), TRUE);
    } else if (ok && g.loginError) {
        gtk_widget_set_visible(GTK_WIDGET(g.loginError), FALSE);
    }
    refreshLoginState();
}

void setLoginEnabled(bool enabled) {
    const char *verb = enabled ? "enable" : "disable";
    runSystemctl({"systemctl", "--user", verb, "clarit.service", "clarit-ui.service", nullptr},
                 onLoginToggled);
}

// --- Status application ------------------------------------------------------

void applyStatus(GVariant *dict) {
    if (!dict) return;
    g.updating = true;

    g.curEnabled = dictBool(dict, "enabled", g.curEnabled);
    g.curEnhancing = dictBool(dict, "enhancing", false);
    g.curComparing = dictBool(dict, "comparing", false);
    g.curStrength = strengthIndex(dictString(dict, "strength", kStrengthNames[g.curStrength]));
    g.curStatus = dictString(dict, "status", "");
    g.curStats = dictString(dict, "stats", "");

    if (g.enableSwitch) gtk_switch_set_active(g.enableSwitch, g.curEnabled);

    if (g.badge) {
        const char *badge = g.curEnhancing ? "ENHANCING LIVE"
                              : g.curEnabled ? "READY WHEN YOU ARE"
                                             : "PAUSED";
        gtk_label_set_text(g.badge, badge);
        if (g.curEnhancing) {
            gtk_widget_add_css_class(GTK_WIDGET(g.badge), "lucid-accent");
            gtk_widget_remove_css_class(GTK_WIDGET(g.badge), "dim-label");
        } else {
            gtk_widget_remove_css_class(GTK_WIDGET(g.badge), "lucid-accent");
            gtk_widget_add_css_class(GTK_WIDGET(g.badge), "dim-label");
        }
    }
    if (g.statusLabel)
        gtk_label_set_text(g.statusLabel,
                           g.curStatus.empty() ? "Play a browser video to begin"
                                               : g.curStatus.c_str());
    if (g.statsLabel)
        gtk_label_set_text(g.statsLabel, g.curStats.empty()
                                             ? "Restores compressed video locally on this computer."
                                             : g.curStats.c_str());

    for (int i = 0; i < 4; ++i) {
        if (g.qualityBtns[i])
            gtk_toggle_button_set_active(g.qualityBtns[i], i == g.curStrength);
    }
    if (g.qualityDetail)
        gtk_label_set_text(g.qualityDetail, kStrengthDetails[g.curStrength]);

    if (g.compareBtn) {
        gtk_widget_set_sensitive(GTK_WIDGET(g.compareBtn), g.curEnhancing);
        if (g.curComparing)
            gtk_widget_add_css_class(GTK_WIDGET(g.compareBtn), "suggested-action");
        else
            gtk_widget_remove_css_class(GTK_WIDGET(g.compareBtn), "suggested-action");
    }
    if (g.compareLabel)
        gtk_label_set_text(g.compareLabel,
                           g.curComparing ? "Original video" : "Hold to see original");

    if (g.connHelp) {
        bool connected = dictBool(dict, "connected", false);
        gtk_widget_set_visible(g.connHelp, !connected);
    }

    if (GVariant *tuning = tuningDict(dict)) {
        for (int i = 0; i < 6; ++i) {
            if (!g.sliderScales[i]) continue;
            double v = dictDouble(tuning, kSliders[i].key,
                                  gtk_range_get_value(GTK_RANGE(g.sliderScales[i])));
            gtk_range_set_value(GTK_RANGE(g.sliderScales[i]), v);
            if (g.sliderValues[i]) gtk_label_set_text(g.sliderValues[i], formatValue(v).c_str());
        }
        for (int i = 0; i < 7; ++i) {
            if (!g.stageChecks[i]) continue;
            bool on = dictDouble(tuning, kStages[i].key, 0.0) > 0.5;
            gtk_check_button_set_active(g.stageChecks[i], on);
        }
        g_variant_unref(tuning);
    }

    g.updating = false;
    trayBumpMenu();
}

// --- Window construction -----------------------------------------------------

void showPanel() {
    if (!g.window) return;
    gtk_window_present(g.window);
}

void showAlert(const std::string &message) {
    GtkAlertDialog *d = gtk_alert_dialog_new("%s", message.c_str());
    gtk_alert_dialog_show(d, g.window);
    g_object_unref(d);
}

bool findFile(const std::vector<std::string> &candidates, std::string &found) {
    for (const auto &c : candidates) {
        if (!c.empty() && std::filesystem::exists(c)) {
            found = c;
            return true;
        }
    }
    return false;
}

void openLocalPage(const std::vector<std::string> &candidates, const std::string &missingMessage) {
    std::string path;
    if (findFile(candidates, path)) {
        std::string uri = std::string("file://") + path;
        GtkUriLauncher *launcher = gtk_uri_launcher_new(uri.c_str());
        gtk_uri_launcher_launch(launcher, g.window, nullptr, nullptr, nullptr);
        g_object_unref(launcher);
    } else {
        showAlert(missingMessage);
    }
}

void openTestLab() {
    const char *env = std::getenv("LUCID_TEST_PAGE");
    std::vector<std::string> candidates;
    if (env) candidates.emplace_back(env);
    std::string dir = exeDir();
    candidates.push_back(dir + "/../../assets/TestSite/lab.html");
    candidates.push_back("assets/TestSite/lab.html");
    candidates.push_back(dir + "/../upstream/TestSite/lab.html");
    candidates.push_back("upstream/TestSite/lab.html");
    candidates.push_back(dir + "/../../upstream/TestSite/lab.html");
    candidates.push_back(dir + "/../share/clarit/TestSite/lab.html");
    openLocalPage(candidates, "Test page not found; set the testPagePath default to TestSite/lab.html");
}

void openCompanionSetup() {
    const char *env = std::getenv("LUCID_COMPANION_PAGE");
    std::vector<std::string> candidates;
    if (env) candidates.emplace_back(env);
    std::string dir = exeDir();
    candidates.push_back(dir + "/../../assets/CompanionSetup.html");
    candidates.push_back("assets/CompanionSetup.html");
    candidates.push_back(dir + "/../share/clarit/CompanionSetup.html");
    candidates.push_back(dir + "/../upstream/Lucid/Resources/CompanionSetup.html");
    candidates.push_back("upstream/Lucid/Resources/CompanionSetup.html");
    openLocalPage(candidates, "Companion setup page not found next to the installed app.");
}

// Control callbacks (user gestures only; guarded by g.updating).
void onEnableSwitch(GtkSwitch *, GParamSpec *, gpointer) {
    if (g.updating) return;
    callSetEnabled(gtk_switch_get_active(g.enableSwitch));
}

void onQualityToggled(GtkToggleButton *btn, gpointer userData) {
    if (g.updating || !g.proxy || !gtk_toggle_button_get_active(btn)) return;
    int idx = static_cast<int>(reinterpret_cast<intptr_t>(userData));
    for (int i = 0; i < 4; ++i) {
        if (i != idx && g.qualityBtns[i]) gtk_toggle_button_set_active(g.qualityBtns[i], FALSE);
    }
    callSetStrength(idx);
}

void onSliderChanged(GtkRange *range, gpointer) {
    for (int i = 0; i < 6; ++i) {
        if (reinterpret_cast<GtkRange *>(g.sliderScales[i]) == range) {
            double v = gtk_range_get_value(range);
            if (g.sliderValues[i]) gtk_label_set_text(g.sliderValues[i], formatValue(v).c_str());
            if (!g.updating) callSetTuningOne(kSliders[i].key, v);
            return;
        }
    }
}

void onStageToggled(GtkCheckButton *btn, gpointer) {
    if (g.updating) return;
    for (int i = 0; i < 7; ++i) {
        if (g.stageChecks[i] == btn) {
            callSetTuningOne(kStages[i].key, gtk_check_button_get_active(btn) ? 1.0 : 0.0);
            return;
        }
    }
}

// GTK4 GtkButton has no pressed/released signals; a capture-phase click
// gesture on the button provides press-and-hold semantics.
void onCompareGesturePressed(GtkGestureClick *, guint, gdouble, gdouble, gpointer) {
    if (!g.curEnhancing || g.curComparing) return;
    g.curComparing = true;
    if (g.compareLabel) gtk_label_set_text(g.compareLabel, "Original video");
    gtk_widget_add_css_class(GTK_WIDGET(g.compareBtn), "suggested-action");
    callSetComparing(true);
}

void onCompareGestureReleased(GtkGestureClick *, guint, gdouble, gdouble, gpointer) {
    if (!g.curComparing) return;
    g.curComparing = false;
    if (g.compareLabel) gtk_label_set_text(g.compareLabel, "Hold to see original");
    gtk_widget_remove_css_class(GTK_WIDGET(g.compareBtn), "suggested-action");
    callSetComparing(false);
}

void onCompareGestureCancel(GtkGesture *, gpointer) {
    GtkGestureClick *click = GTK_GESTURE_CLICK(g_object_get_data(G_OBJECT(g.compareBtn), "lucid-gesture"));
    (void)click;
    if (!g.curComparing) return;
    g.curComparing = false;
    if (g.compareLabel) gtk_label_set_text(g.compareLabel, "Hold to see original");
    gtk_widget_remove_css_class(GTK_WIDGET(g.compareBtn), "suggested-action");
    callSetComparing(false);
}

void onLoginSwitch(GtkSwitch *sw, GParamSpec *, gpointer) {
    if (g.updating) return;
    setLoginEnabled(gtk_switch_get_active(sw));
}

void onResetClicked(GtkButton *, gpointer) {
    callResetTuning();
    callGetStatus();
}

void onQuitClicked(GtkButton *, gpointer) { g_application_quit(G_APPLICATION(g.app)); }

gboolean onWindowCloseRequest(GtkWindow *, gpointer) {
    // Upstream popover: onDisappear resets comparing.
    if (g.curComparing) {
        g.curComparing = false;
        callSetComparing(false);
    }
    if (g.trayActive) {
        gtk_widget_set_visible(GTK_WIDGET(g.window), FALSE);
        return TRUE;  // keep running in the tray; "Open panel" reopens
    }
    return FALSE;  // window-only mode: closing quits
}

GtkLabel *sectionLabel(const char *text, GtkWidget *parent) {
    GtkLabel *l = GTK_LABEL(gtk_label_new(text));
    gtk_label_set_xalign(l, 0.0f);
    gtk_widget_add_css_class(GTK_WIDGET(l), "caption-heading");
    gtk_widget_add_css_class(GTK_WIDGET(l), "dim-label");
    gtk_box_append(GTK_BOX(parent), GTK_WIDGET(l));
    return l;
}

GtkWidget *sliderRow(GtkWidget *parent, int idx) {
    GtkBox *row = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    gtk_widget_set_margin_start(GTK_WIDGET(row), 12);
    gtk_widget_set_margin_end(GTK_WIDGET(row), 12);
    gtk_widget_set_margin_top(GTK_WIDGET(row), 6);
    gtk_widget_set_margin_bottom(GTK_WIDGET(row), 6);

    GtkLabel *name = GTK_LABEL(gtk_label_new(kSliders[idx].name));
    gtk_label_set_xalign(name, 0.0f);
    gtk_widget_set_size_request(GTK_WIDGET(name), 58, -1);
    gtk_box_append(row, GTK_WIDGET(name));

    GtkAdjustment *adj = gtk_adjustment_new(0.0, kSliders[idx].lo, kSliders[idx].hi, 0.001, 0.01, 0.0);
    GtkScale *scale = GTK_SCALE(gtk_scale_new(GTK_ORIENTATION_HORIZONTAL, adj));
    gtk_scale_set_digits(scale, 3);
    gtk_scale_set_draw_value(scale, FALSE);
    gtk_widget_set_hexpand(GTK_WIDGET(scale), TRUE);
    gtk_widget_set_tooltip_text(GTK_WIDGET(scale), kSliders[idx].help);
    gtk_box_append(row, GTK_WIDGET(scale));
    g.sliderScales[idx] = scale;
    g_signal_connect(scale, "value-changed", G_CALLBACK(onSliderChanged), nullptr);

    GtkLabel *value = GTK_LABEL(gtk_label_new(""));
    gtk_label_set_xalign(value, 1.0f);
    gtk_widget_set_size_request(GTK_WIDGET(value), 34, -1);
    gtk_widget_add_css_class(GTK_WIDGET(value), "dim-label");
    gtk_widget_add_css_class(GTK_WIDGET(value), "caption");
    gtk_box_append(row, GTK_WIDGET(value));
    g.sliderValues[idx] = value;

    GtkListBoxRow *listRow = GTK_LIST_BOX_ROW(gtk_list_box_row_new());
    gtk_list_box_row_set_child(listRow, GTK_WIDGET(row));
    gtk_list_box_row_set_activatable(listRow, FALSE);
    gtk_list_box_row_set_selectable(listRow, FALSE);
    gtk_list_box_append(GTK_LIST_BOX(parent), GTK_WIDGET(listRow));
    return GTK_WIDGET(listRow);
}

void buildWindow() {
    g.window = GTK_WINDOW(gtk_application_window_new(g.app));
    gtk_window_set_title(g.window, "Clarit");
    gtk_window_set_default_size(g.window, 400, 700);

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(
        css,
        ".lucid-accent { color: #2bbfa8; }"
        ".lucid-badge { font-size: 9px; font-weight: 600; }"
        ".lucid-heading { font-size: 20px; font-weight: 600; }");
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkBox *root = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    gtk_window_set_child(g.window, GTK_WIDGET(root));

    // Header (upstream): aperture mark, "Clarit", tagline, enable switch.
    GtkHeaderBar *header = GTK_HEADER_BAR(gtk_header_bar_new());
    GtkBox *titleBox = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10));
    GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
    gtk_icon_theme_add_search_path(theme, (exeDir() + "/../ui/icons").c_str());
    GtkImage *mark = GTK_IMAGE(gtk_image_new_from_icon_name("com.clarit.App"));
    gtk_image_set_pixel_size(mark, 30);
    gtk_widget_add_css_class(GTK_WIDGET(mark), "lucid-accent");
    gtk_box_append(titleBox, GTK_WIDGET(mark));
    GtkBox *titleText = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    GtkLabel *title = GTK_LABEL(gtk_label_new("Clarit"));
    gtk_label_set_xalign(title, 0.0f);
    gtk_widget_add_css_class(GTK_WIDGET(title), "lucid-heading");
    gtk_box_append(titleText, GTK_WIDGET(title));
    GtkLabel *tagline = GTK_LABEL(gtk_label_new("A clearer kind of watching."));
    gtk_label_set_xalign(tagline, 0.0f);
    gtk_widget_add_css_class(GTK_WIDGET(tagline), "dim-label");
    gtk_widget_add_css_class(GTK_WIDGET(tagline), "caption");
    gtk_box_append(titleText, GTK_WIDGET(tagline));
    gtk_box_append(titleBox, GTK_WIDGET(titleText));
    gtk_header_bar_set_title_widget(header, GTK_WIDGET(titleBox));

    GtkBox *enableBox = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    GtkLabel *enableLabel = GTK_LABEL(gtk_label_new("Enhance browser video"));
    gtk_box_append(enableBox, GTK_WIDGET(enableLabel));
    g.enableSwitch = GTK_SWITCH(gtk_switch_new());
    gtk_switch_set_active(g.enableSwitch, TRUE);
    gtk_box_append(enableBox, GTK_WIDGET(g.enableSwitch));
    g_signal_connect(g.enableSwitch, "notify::active", G_CALLBACK(onEnableSwitch), nullptr);
    gtk_header_bar_pack_end(header, GTK_WIDGET(enableBox));
    gtk_window_set_titlebar(g.window, GTK_WIDGET(header));

    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
    gtk_widget_set_vexpand(GTK_WIDGET(scroll), TRUE);
    gtk_box_append(root, GTK_WIDGET(scroll));

    GtkBox *body = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 18));
    gtk_widget_set_margin_start(GTK_WIDGET(body), 20);
    gtk_widget_set_margin_end(GTK_WIDGET(body), 20);
    gtk_widget_set_margin_top(GTK_WIDGET(body), 20);
    gtk_widget_set_margin_bottom(GTK_WIDGET(body), 20);
    gtk_scrolled_window_set_child(scroll, GTK_WIDGET(body));

    // Activity card.
    GtkFrame *card = GTK_FRAME(gtk_frame_new(nullptr));
    GtkBox *cardBox = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 9));
    gtk_widget_set_margin_start(GTK_WIDGET(cardBox), 14);
    gtk_widget_set_margin_end(GTK_WIDGET(cardBox), 14);
    gtk_widget_set_margin_top(GTK_WIDGET(cardBox), 14);
    gtk_widget_set_margin_bottom(GTK_WIDGET(cardBox), 14);
    g.badge = GTK_LABEL(gtk_label_new("READY WHEN YOU ARE"));
    gtk_label_set_xalign(g.badge, 0.0f);
    gtk_widget_add_css_class(GTK_WIDGET(g.badge), "lucid-badge");
    gtk_widget_add_css_class(GTK_WIDGET(g.badge), "dim-label");
    gtk_box_append(cardBox, GTK_WIDGET(g.badge));
    g.statusLabel = GTK_LABEL(gtk_label_new("Play a browser video to begin"));
    gtk_label_set_xalign(g.statusLabel, 0.0f);
    gtk_label_set_wrap(g.statusLabel, TRUE);
    gtk_box_append(cardBox, GTK_WIDGET(g.statusLabel));
    g.statsLabel = GTK_LABEL(gtk_label_new("Restores compressed video locally on this computer."));
    gtk_label_set_xalign(g.statsLabel, 0.0f);
    gtk_label_set_wrap(g.statsLabel, TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(g.statsLabel), "monospace");
    gtk_widget_add_css_class(GTK_WIDGET(g.statsLabel), "caption");
    gtk_widget_add_css_class(GTK_WIDGET(g.statsLabel), "dim-label");
    gtk_box_append(cardBox, GTK_WIDGET(g.statsLabel));
    gtk_frame_set_child(card, GTK_WIDGET(cardBox));
    gtk_box_append(body, GTK_WIDGET(card));

    // Quality segmented control.
    GtkBox *qualityBox = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 6));
    sectionLabel("QUALITY", GTK_WIDGET(qualityBox));
    GtkBox *qualityRow = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
    gtk_widget_add_css_class(GTK_WIDGET(qualityRow), "linked");
    for (int i = 0; i < 4; ++i) {
        GtkToggleButton *b = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label(kStrengthLabels[i]));
        gtk_widget_set_hexpand(GTK_WIDGET(b), TRUE);
        gtk_box_append(qualityRow, GTK_WIDGET(b));
        g.qualityBtns[i] = b;
        g_signal_connect(b, "toggled", G_CALLBACK(onQualityToggled),
                         reinterpret_cast<gpointer>(static_cast<intptr_t>(i)));
    }
    gtk_toggle_button_set_active(g.qualityBtns[2], TRUE);
    gtk_box_append(qualityBox, GTK_WIDGET(qualityRow));
    g.qualityDetail = GTK_LABEL(gtk_label_new(kStrengthDetails[2]));
    gtk_label_set_xalign(g.qualityDetail, 0.0f);
    gtk_label_set_wrap(g.qualityDetail, TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(g.qualityDetail), "dim-label");
    gtk_widget_add_css_class(GTK_WIDGET(g.qualityDetail), "caption");
    gtk_box_append(qualityBox, GTK_WIDGET(g.qualityDetail));
    gtk_box_append(body, GTK_WIDGET(qualityBox));

    // Hold to compare.
    g.compareBtn = GTK_BUTTON(gtk_button_new());
    GtkBox *compareBox = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    gtk_widget_set_margin_start(GTK_WIDGET(compareBox), 12);
    gtk_widget_set_margin_end(GTK_WIDGET(compareBox), 12);
    gtk_widget_set_margin_top(GTK_WIDGET(compareBox), 10);
    gtk_widget_set_margin_bottom(GTK_WIDGET(compareBox), 10);
    g.compareLabel = GTK_LABEL(gtk_label_new("Hold to see original"));
    gtk_widget_set_hexpand(GTK_WIDGET(g.compareLabel), TRUE);
    gtk_box_append(compareBox, GTK_WIDGET(g.compareLabel));
    gtk_button_set_child(g.compareBtn, GTK_WIDGET(compareBox));
    gtk_widget_set_sensitive(GTK_WIDGET(g.compareBtn), FALSE);
    GtkGesture *compareGesture = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(compareGesture), GDK_BUTTON_PRIMARY);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(compareGesture),
                                               GTK_PHASE_CAPTURE);
    gtk_widget_add_controller(GTK_WIDGET(g.compareBtn), GTK_EVENT_CONTROLLER(compareGesture));
    g_object_set_data(G_OBJECT(g.compareBtn), "lucid-gesture", compareGesture);
    g_signal_connect(compareGesture, "pressed", G_CALLBACK(onCompareGesturePressed), nullptr);
    g_signal_connect(compareGesture, "released", G_CALLBACK(onCompareGestureReleased), nullptr);
    g_signal_connect(compareGesture, "cancel", G_CALLBACK(onCompareGestureCancel), nullptr);
    gtk_box_append(body, GTK_WIDGET(g.compareBtn));

    // Launch at login (systemd --user equivalent of SMAppService).
    GtkBox *startupBox = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 6));
    GtkListBox *loginList = GTK_LIST_BOX(gtk_list_box_new());
    gtk_widget_add_css_class(GTK_WIDGET(loginList), "boxed-list");
    GtkBox *loginBox = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12));
    gtk_widget_set_margin_start(GTK_WIDGET(loginBox), 12);
    gtk_widget_set_margin_end(GTK_WIDGET(loginBox), 12);
    gtk_widget_set_margin_top(GTK_WIDGET(loginBox), 10);
    gtk_widget_set_margin_bottom(GTK_WIDGET(loginBox), 10);
    GtkBox *loginText = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 2));
    gtk_widget_set_hexpand(GTK_WIDGET(loginText), TRUE);
    GtkLabel *loginTitle = GTK_LABEL(gtk_label_new("Launch at login"));
    gtk_label_set_xalign(loginTitle, 0.0f);
    gtk_box_append(loginText, GTK_WIDGET(loginTitle));
    GtkLabel *loginSub = GTK_LABEL(gtk_label_new(
        "Keeps Clarit ready in the menu bar when you sign in."));
    gtk_label_set_xalign(loginSub, 0.0f);
    gtk_label_set_wrap(loginSub, TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(loginSub), "dim-label");
    gtk_widget_add_css_class(GTK_WIDGET(loginSub), "caption");
    gtk_box_append(loginText, GTK_WIDGET(loginSub));
    gtk_box_append(loginBox, GTK_WIDGET(loginText));
    GtkSwitch *loginSwitch = GTK_SWITCH(gtk_switch_new());
    gtk_widget_set_valign(GTK_WIDGET(loginSwitch), GTK_ALIGN_CENTER);
    gtk_box_append(loginBox, GTK_WIDGET(loginSwitch));
    g.loginSwitch = loginSwitch;
    g_signal_connect(loginSwitch, "notify::active", G_CALLBACK(onLoginSwitch), nullptr);
    GtkListBoxRow *loginListRow = GTK_LIST_BOX_ROW(gtk_list_box_row_new());
    gtk_list_box_row_set_child(loginListRow, GTK_WIDGET(loginBox));
    gtk_list_box_row_set_activatable(loginListRow, FALSE);
    gtk_list_box_row_set_selectable(loginListRow, FALSE);
    gtk_list_box_append(loginList, GTK_WIDGET(loginListRow));
    gtk_box_append(startupBox, GTK_WIDGET(loginList));
    g.loginError = GTK_LABEL(gtk_label_new(""));
    gtk_label_set_xalign(g.loginError, 0.0f);
    gtk_label_set_wrap(g.loginError, TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(g.loginError), "error");
    gtk_widget_set_visible(GTK_WIDGET(g.loginError), FALSE);
    gtk_box_append(startupBox, GTK_WIDGET(g.loginError));
    gtk_box_append(body, GTK_WIDGET(startupBox));

    // Browser connection help (shown when no browser is connected).
    GtkBox *helpBox = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 7));
    GtkLabel *helpTitle = GTK_LABEL(gtk_label_new("Connect your browser"));
    gtk_label_set_xalign(helpTitle, 0.0f);
    gtk_widget_add_css_class(GTK_WIDGET(helpTitle), "heading");
    gtk_box_append(helpBox, GTK_WIDGET(helpTitle));
    GtkLabel *helpText = GTK_LABEL(gtk_label_new(
        "Enable the Clarit companion in Chrome, Edge, or Safari, then play a "
        "144p\xe2\x80\x93" "480p video. Enhancement starts automatically."));
    gtk_label_set_xalign(helpText, 0.0f);
    gtk_label_set_wrap(helpText, TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(helpText), "dim-label");
    gtk_widget_add_css_class(GTK_WIDGET(helpText), "caption");
    gtk_box_append(helpBox, GTK_WIDGET(helpText));
    GtkButton *companionBtn = GTK_BUTTON(gtk_button_new_with_label("Open companion setup"));
    gtk_widget_set_halign(GTK_WIDGET(companionBtn), GTK_ALIGN_START);
    gtk_widget_add_css_class(GTK_WIDGET(companionBtn), "flat");
    g_signal_connect(companionBtn, "clicked", G_CALLBACK(+[](GtkButton *, gpointer) { openCompanionSetup(); }), nullptr);
    gtk_box_append(helpBox, GTK_WIDGET(companionBtn));
    g.connHelp = GTK_WIDGET(helpBox);
    gtk_box_append(body, GTK_WIDGET(helpBox));

    // Picture adjustments (expandable).
    GtkListBox *adjList = GTK_LIST_BOX(gtk_list_box_new());
    gtk_widget_add_css_class(GTK_WIDGET(adjList), "boxed-list");
    GtkExpander *adjExpander = GTK_EXPANDER(gtk_expander_new("Picture adjustments"));
    gtk_expander_set_child(adjExpander, GTK_WIDGET(adjList));
    gtk_box_append(body, GTK_WIDGET(adjExpander));
    for (int i = 0; i < 6; ++i) sliderRow(GTK_WIDGET(adjList), i);

    // Developer controls (only with LUCID_DEBUG=1, upstream parity).
    GtkListBox *devList = GTK_LIST_BOX(gtk_list_box_new());
    gtk_widget_add_css_class(GTK_WIDGET(devList), "boxed-list");
    GtkExpander *devExpander = GTK_EXPANDER(gtk_expander_new("Developer controls"));
    gtk_expander_set_child(devExpander, GTK_WIDGET(devList));
    g.devExpander = GTK_WIDGET(devExpander);
    for (int i = 0; i < 7; ++i) {
        GtkCheckButton *check = GTK_CHECK_BUTTON(gtk_check_button_new_with_label(kStages[i].name));
        gtk_widget_set_tooltip_text(GTK_WIDGET(check), kStages[i].help);
        gtk_widget_set_margin_start(GTK_WIDGET(check), 12);
        gtk_widget_set_margin_end(GTK_WIDGET(check), 12);
        gtk_widget_set_margin_top(GTK_WIDGET(check), 6);
        gtk_widget_set_margin_bottom(GTK_WIDGET(check), 6);
        g.stageChecks[i] = check;
        g_signal_connect(check, "toggled", G_CALLBACK(onStageToggled), nullptr);
        GtkListBoxRow *row = GTK_LIST_BOX_ROW(gtk_list_box_row_new());
        gtk_list_box_row_set_child(row, GTK_WIDGET(check));
        gtk_list_box_row_set_activatable(row, FALSE);
        gtk_list_box_row_set_selectable(row, FALSE);
        gtk_list_box_append(devList, GTK_WIDGET(row));
    }
    gtk_box_append(body, GTK_WIDGET(devExpander));
    gtk_widget_set_visible(g.devExpander, g.debug);

    // Footer: Reset [Test Lab] .... Quit
    gtk_box_append(root, GTK_WIDGET(gtk_separator_new(GTK_ORIENTATION_HORIZONTAL)));
    GtkBox *footer = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10));
    gtk_widget_set_margin_start(GTK_WIDGET(footer), 14);
    gtk_widget_set_margin_end(GTK_WIDGET(footer), 14);
    gtk_widget_set_margin_top(GTK_WIDGET(footer), 9);
    gtk_widget_set_margin_bottom(GTK_WIDGET(footer), 9);
    GtkButton *resetBtn = GTK_BUTTON(gtk_button_new_with_label("Reset"));
    gtk_widget_add_css_class(GTK_WIDGET(resetBtn), "flat");
    g_signal_connect(resetBtn, "clicked", G_CALLBACK(onResetClicked), nullptr);
    gtk_box_append(footer, GTK_WIDGET(resetBtn));
    GtkButton *labBtn = GTK_BUTTON(gtk_button_new_with_label("Test Lab"));
    gtk_widget_add_css_class(GTK_WIDGET(labBtn), "flat");
    g_signal_connect(labBtn, "clicked",
                     G_CALLBACK(+[](GtkButton *, gpointer) { openTestLab(); }), nullptr);
    gtk_box_append(footer, GTK_WIDGET(labBtn));
    g.testLabBtn = labBtn;
    gtk_widget_set_visible(GTK_WIDGET(labBtn), g.debug);
    GtkBox *spacer = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
    gtk_widget_set_hexpand(GTK_WIDGET(spacer), TRUE);
    gtk_box_append(footer, GTK_WIDGET(spacer));
    GtkButton *quitBtn = GTK_BUTTON(gtk_button_new_with_label("Quit"));
    gtk_widget_add_css_class(GTK_WIDGET(quitBtn), "flat");
    gtk_widget_add_css_class(GTK_WIDGET(quitBtn), "dim-label");
    g_signal_connect(quitBtn, "clicked", G_CALLBACK(onQuitClicked), nullptr);
    gtk_box_append(footer, GTK_WIDGET(quitBtn));
    gtk_box_append(root, GTK_WIDGET(footer));

    g_signal_connect(g.window, "close-request", G_CALLBACK(onWindowCloseRequest), nullptr);
    gtk_window_present(g.window);
}

void onActivate(GtkApplication *app, gpointer) {
    if (g.window) {
        showPanel();
        return;
    }
    g.app = app;
    buildWindow();
    setupTray();
    ensureProxy();
    g.proxyRetrySource = g_timeout_add(3000, onProxyRetry, nullptr);
    refreshLoginState();
}

}  // namespace

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--no-tray") == 0) g.noTray = true;
        else if (std::strcmp(argv[i], "--version") == 0 || std::strcmp(argv[i], "-V") == 0) {
            std::printf("clarit-ui %s (Linux)\n", kVersion);
            return 0;
        } else if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            std::printf("clarit-ui %s (Linux)\n"
                        "  --no-tray   run window-only (no StatusNotifierItem)\n"
                        "  --version   print version\n"
                        "Env: LUCID_DEBUG=1 enables developer controls and Test Lab\n",
                        kVersion);
            return 0;
        }
    }
    if (const char *e = std::getenv("LUCID_UI_NO_TRAY"); e && std::strcmp(e, "1") == 0)
        g.noTray = true;
    if (const char *e = std::getenv("LUCID_DEBUG"); e && std::strcmp(e, "1") == 0)
        g.debug = true;

    GtkApplication *app = gtk_application_new("com.clarit.App", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(onActivate), nullptr);
    int rc = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return rc;
}
