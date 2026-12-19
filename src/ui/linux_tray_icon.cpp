#include "linux_tray_icon.hpp"
#include "ui_assets.hpp"

#include <gtk/gtk.h>
#include <cstdint>
#include <filesystem>
#include <vector>
#include <unistd.h>

namespace fs = std::filesystem;

namespace opendm {

namespace {

static const char* kSniXml = R"xml(
<node>
  <interface name="org.kde.StatusNotifierItem">
    <property name="Category" type="s" access="read"/>
    <property name="Id" type="s" access="read"/>
    <property name="Title" type="s" access="read"/>
    <property name="Status" type="s" access="read"/>
    <property name="IconName" type="s" access="read"/>
    <property name="IconThemePath" type="s" access="read"/>
    <property name="IconPixmap" type="a(iiay)" access="read"/>
    <property name="ItemIsMenu" type="b" access="read"/>
    <property name="Menu" type="o" access="read"/>
    <property name="ToolTip" type="(sa(iiay)ss)" access="read"/>
    <method name="ContextMenu">
      <arg name="x" type="i" direction="in"/>
      <arg name="y" type="i" direction="in"/>
    </method>
    <method name="Activate">
      <arg name="x" type="i" direction="in"/>
      <arg name="y" type="i" direction="in"/>
    </method>
    <method name="SecondaryActivate">
      <arg name="x" type="i" direction="in"/>
      <arg name="y" type="i" direction="in"/>
    </method>
    <method name="Scroll">
      <arg name="delta" type="i" direction="in"/>
      <arg name="orientation" type="s" direction="in"/>
    </method>
  </interface>
</node>
)xml";

static const char* kMenuXml = R"xml(
<node>
  <interface name="com.canonical.dbusmenu">
    <property name="Version" type="u" access="read"/>
    <property name="TextDirection" type="s" access="read"/>
    <property name="Status" type="s" access="read"/>
    <property name="IconThemePath" type="as" access="read"/>
    <method name="GetLayout">
      <arg name="parentId" type="i" direction="in"/>
      <arg name="recursionDepth" type="i" direction="in"/>
      <arg name="propertyNames" type="as" direction="in"/>
      <arg name="revision" type="u" direction="out"/>
      <arg name="layout" type="(ia{sv}av)" direction="out"/>
    </method>
    <method name="GetGroupProperties">
      <arg name="ids" type="ai" direction="in"/>
      <arg name="propertyNames" type="as" direction="in"/>
      <arg name="properties" type="a(ia{sv})" direction="out"/>
    </method>
    <method name="GetProperty">
      <arg name="id" type="i" direction="in"/>
      <arg name="name" type="s" direction="in"/>
      <arg name="value" type="v" direction="out"/>
    </method>
    <method name="Event">
      <arg name="id" type="i" direction="in"/>
      <arg name="eventId" type="s" direction="in"/>
      <arg name="data" type="v" direction="in"/>
      <arg name="timestamp" type="u" direction="in"/>
    </method>
    <method name="EventGroup">
      <arg name="events" type="a(isvu)" direction="in"/>
      <arg name="idErrors" type="ai" direction="out"/>
    </method>
    <method name="AboutToShow">
      <arg name="id" type="i" direction="in"/>
      <arg name="needUpdate" type="b" direction="out"/>
    </method>
  </interface>
</node>
)xml";

std::string find_icon_theme_dir() {
    std::vector<fs::path> candidates = {
        "data/icons/hicolor",
    };
    const char* home = getenv("HOME");
    if (home) {
        candidates.push_back(fs::path(home) / ".local" / "share" / "icons" / "hicolor");
    }
    candidates.push_back("/usr/local/share/icons/hicolor");
    candidates.push_back("/usr/share/icons/hicolor");

    for (const auto& p : candidates) {
        std::error_code ec;
        if (fs::exists(p / "32x32" / "apps" / "opendm.png", ec) ||
            fs::exists(p / "48x48" / "apps" / "opendm.png", ec)) {
            return fs::absolute(p, ec).string();
        }
    }
    return {};
}

std::string find_icon_png_path() {
    std::vector<fs::path> candidates = {
        "data/icons/hicolor/32x32/apps/opendm.png",
        "data/icons/hicolor/48x48/apps/opendm.png",
    };
    const char* home = getenv("HOME");
    if (home) {
        candidates.push_back(fs::path(home) / ".local" / "share" / "icons" / "hicolor" / "32x32" / "apps" / "opendm.png");
    }
    for (const auto& p : candidates) {
        std::error_code ec;
        if (fs::exists(p, ec)) return p.string();
    }
    return UiAssets::get_path("logo32.png");
}

void append_icon_pixmap_entries(GVariantBuilder* arr_builder, int width, int height, const std::vector<uint8_t>& argb) {
    if (width <= 0 || height <= 0 || argb.empty()) return;
    GVariantBuilder bytes_b;
    g_variant_builder_init(&bytes_b, G_VARIANT_TYPE("ay"));
    for (uint8_t byte : argb) {
        g_variant_builder_add(&bytes_b, "y", byte);
    }
    g_variant_builder_add(arr_builder, "(ii@ay)", width, height, g_variant_builder_end(&bytes_b));
}

bool load_argb_icon(const std::string& png_path, int& out_w, int& out_h, std::vector<uint8_t>& out_argb) {
    if (png_path.empty()) return false;
    GError* err = nullptr;
    GdkTexture* tex = gdk_texture_new_from_filename(png_path.c_str(), &err);
    if (err) g_error_free(err);
    if (!tex) return false;

    out_w = gdk_texture_get_width(tex);
    out_h = gdk_texture_get_height(tex);
    if (out_w <= 0 || out_h <= 0 || out_w > 256 || out_h > 256) {
        g_object_unref(tex);
        return false;
    }

    const size_t stride = static_cast<size_t>(out_w) * 4;
    std::vector<uint8_t> bgra(static_cast<size_t>(out_h) * stride, 0);
    gdk_texture_download(tex, bgra.data(), stride);
    g_object_unref(tex);

    // StatusNotifierItem IconPixmap expects network byte order (A, R, G, B)
    out_argb.resize(bgra.size());
    for (size_t i = 0; i + 3 < bgra.size(); i += 4) {
        out_argb[i + 0] = bgra[i + 3]; // A
        out_argb[i + 1] = bgra[i + 2]; // R
        out_argb[i + 2] = bgra[i + 1]; // G
        out_argb[i + 3] = bgra[i + 0]; // B
    }
    return true;
}

void add_menu_item_props(GVariantBuilder* props_b, int id) {
    switch (id) {
        case 0:
            g_variant_builder_add(props_b, "{sv}", "children-display", g_variant_new_string("submenu"));
            break;
        case 1:
            g_variant_builder_add(props_b, "{sv}", "label", g_variant_new_string("Open OpenDM"));
            g_variant_builder_add(props_b, "{sv}", "visible", g_variant_new_boolean(TRUE));
            g_variant_builder_add(props_b, "{sv}", "enabled", g_variant_new_boolean(TRUE));
            break;
        case 2:
            g_variant_builder_add(props_b, "{sv}", "label", g_variant_new_string("Add Download..."));
            g_variant_builder_add(props_b, "{sv}", "visible", g_variant_new_boolean(TRUE));
            g_variant_builder_add(props_b, "{sv}", "enabled", g_variant_new_boolean(TRUE));
            break;
        case 3:
            g_variant_builder_add(props_b, "{sv}", "label", g_variant_new_string("Pause All"));
            g_variant_builder_add(props_b, "{sv}", "visible", g_variant_new_boolean(TRUE));
            g_variant_builder_add(props_b, "{sv}", "enabled", g_variant_new_boolean(TRUE));
            break;
        case 4:
            g_variant_builder_add(props_b, "{sv}", "type", g_variant_new_string("separator"));
            g_variant_builder_add(props_b, "{sv}", "visible", g_variant_new_boolean(TRUE));
            break;
        case 5:
            g_variant_builder_add(props_b, "{sv}", "label", g_variant_new_string("Exit OpenDM"));
            g_variant_builder_add(props_b, "{sv}", "visible", g_variant_new_boolean(TRUE));
            g_variant_builder_add(props_b, "{sv}", "enabled", g_variant_new_boolean(TRUE));
            break;
        default:
            break;
    }
}

GVariant* build_menu_node(int id, int recursion_depth) {
    GVariantBuilder props_b;
    g_variant_builder_init(&props_b, G_VARIANT_TYPE("a{sv}"));
    add_menu_item_props(&props_b, id);

    GVariantBuilder children_b;
    g_variant_builder_init(&children_b, G_VARIANT_TYPE("av"));
    if (id == 0 && recursion_depth != 0) {
        const int next_depth = (recursion_depth > 0) ? (recursion_depth - 1) : -1;
        for (int cid : {1, 2, 3, 4, 5}) {
            g_variant_builder_add(&children_b, "v", build_menu_node(cid, next_depth));
        }
    }

    return g_variant_new("(i@a{sv}@av)", id, g_variant_builder_end(&props_b), g_variant_builder_end(&children_b));
}

} // namespace

struct LinuxTrayIcon::Impl : public std::enable_shared_from_this<Impl> {
    TrayCallbacks callbacks;
    GDBusConnection* conn{nullptr};
    GDBusNodeInfo* sni_info{nullptr};
    GDBusNodeInfo* menu_info{nullptr};
    guint sni_reg_id{0};
    guint menu_reg_id{0};
    guint owner_id{0};
    guint watcher_id{0};
    bool watcher_available{false};
    std::string bus_name;
    std::string icon_theme_path;
    int icon_w{0};
    int icon_h{0};
    std::vector<uint8_t> icon_argb;

    void register_with_watcher() {
        if (!conn || bus_name.empty()) return;
        g_dbus_connection_call(
            conn,
            "org.kde.StatusNotifierWatcher",
            "/StatusNotifierWatcher",
            "org.kde.StatusNotifierWatcher",
            "RegisterStatusNotifierItem",
            g_variant_new("(s)", bus_name.c_str()),
            nullptr,
            G_DBUS_CALL_FLAGS_NONE,
            -1,
            nullptr,
            nullptr,
            nullptr);
    }

    void dispatch_menu_click(int id) {
        switch (id) {
            case 1:
                if (callbacks.on_open) callbacks.on_open();
                break;
            case 2:
                if (callbacks.on_add_url) callbacks.on_add_url();
                break;
            case 3:
                if (callbacks.on_pause_all) callbacks.on_pause_all();
                break;
            case 5:
                if (callbacks.on_exit) callbacks.on_exit();
                break;
            default:
                break;
        }
    }
};

namespace {

static void on_sni_method(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                          const gchar* method_name, GVariant*, GDBusMethodInvocation* invocation,
                          gpointer user_data) {
    auto* impl = static_cast<LinuxTrayIcon::Impl*>(user_data);
    if (g_strcmp0(method_name, "Activate") == 0 ||
        g_strcmp0(method_name, "SecondaryActivate") == 0) {
        if (impl->callbacks.on_open) {
            impl->callbacks.on_open();
        }
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
}

static GVariant* on_sni_get_prop(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                                 const gchar* property_name, GError**, gpointer user_data) {
    auto* impl = static_cast<LinuxTrayIcon::Impl*>(user_data);
    if (g_strcmp0(property_name, "Category") == 0) return g_variant_new_string("ApplicationStatus");
    if (g_strcmp0(property_name, "Id") == 0) return g_variant_new_string("opendm");
    if (g_strcmp0(property_name, "Title") == 0) return g_variant_new_string("OpenDM");
    if (g_strcmp0(property_name, "Status") == 0) return g_variant_new_string("Active");
    if (g_strcmp0(property_name, "IconName") == 0) return g_variant_new_string("opendm");
    if (g_strcmp0(property_name, "IconThemePath") == 0) return g_variant_new_string(impl->icon_theme_path.c_str());
    if (g_strcmp0(property_name, "IconPixmap") == 0) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a(iiay)"));
        append_icon_pixmap_entries(&b, impl->icon_w, impl->icon_h, impl->icon_argb);
        return g_variant_builder_end(&b);
    }
    if (g_strcmp0(property_name, "ItemIsMenu") == 0) return g_variant_new_boolean(FALSE);
    if (g_strcmp0(property_name, "Menu") == 0) return g_variant_new_object_path("/MenuBar");
    if (g_strcmp0(property_name, "ToolTip") == 0) {
        GVariantBuilder empty_pix;
        g_variant_builder_init(&empty_pix, G_VARIANT_TYPE("a(iiay)"));
        return g_variant_new("(s@a(iiay)ss)", "opendm", g_variant_builder_end(&empty_pix),
                             "OpenDM", "OpenDM - Download Manager");
    }
    return nullptr;
}

static void on_menu_method(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                           const gchar* method_name, GVariant* parameters,
                           GDBusMethodInvocation* invocation, gpointer user_data) {
    auto* impl = static_cast<LinuxTrayIcon::Impl*>(user_data);
    if (g_strcmp0(method_name, "GetLayout") == 0) {
        gint parent_id = 0;
        gint depth = -1;
        GVariant* prop_names = nullptr;
        g_variant_get(parameters, "(ii@as)", &parent_id, &depth, &prop_names);
        if (prop_names) g_variant_unref(prop_names);

        GVariant* node = build_menu_node(parent_id, depth);
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(u@(ia{sv}av))", 1u, node));
        return;
    }
    if (g_strcmp0(method_name, "GetGroupProperties") == 0) {
        GVariant* ids_var = nullptr;
        GVariant* prop_names = nullptr;
        g_variant_get(parameters, "(@ai@as)", &ids_var, &prop_names);
        GVariantBuilder res_b;
        g_variant_builder_init(&res_b, G_VARIANT_TYPE("a(ia{sv})"));
        if (ids_var) {
            GVariantIter iter;
            g_variant_iter_init(&iter, ids_var);
            gint id = 0;
            while (g_variant_iter_next(&iter, "i", &id)) {
                GVariantBuilder props_b;
                g_variant_builder_init(&props_b, G_VARIANT_TYPE("a{sv}"));
                add_menu_item_props(&props_b, id);
                g_variant_builder_add(&res_b, "(i@a{sv})", id, g_variant_builder_end(&props_b));
            }
            g_variant_unref(ids_var);
        }
        if (prop_names) g_variant_unref(prop_names);
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(@a(ia{sv}))", g_variant_builder_end(&res_b)));
        return;
    }
    if (g_strcmp0(method_name, "GetProperty") == 0) {
        gint id = 0;
        const gchar* name = nullptr;
        g_variant_get(parameters, "(i&s)", &id, &name);
        GVariant* val = nullptr;
        if (id == 1 && g_strcmp0(name, "label") == 0) val = g_variant_new_string("Open OpenDM");
        else if (id == 2 && g_strcmp0(name, "label") == 0) val = g_variant_new_string("Add Download...");
        else if (id == 3 && g_strcmp0(name, "label") == 0) val = g_variant_new_string("Pause All");
        else if (id == 5 && g_strcmp0(name, "label") == 0) val = g_variant_new_string("Exit OpenDM");
        else if (id == 4 && g_strcmp0(name, "type") == 0) val = g_variant_new_string("separator");
        else val = g_variant_new_boolean(TRUE);
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(v)", val));
        return;
    }
    if (g_strcmp0(method_name, "Event") == 0) {
        gint id = 0;
        const gchar* event_id = nullptr;
        GVariant* data = nullptr;
        guint32 ts = 0;
        g_variant_get(parameters, "(i&s@vu)", &id, &event_id, &data, &ts);
        if (data) g_variant_unref(data);
        if (g_strcmp0(event_id, "clicked") == 0) {
            impl->dispatch_menu_click(id);
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
        return;
    }
    if (g_strcmp0(method_name, "EventGroup") == 0) {
        GVariant* events_var = nullptr;
        g_variant_get(parameters, "(@a(isvu))", &events_var);
        if (events_var) {
            GVariantIter iter;
            g_variant_iter_init(&iter, events_var);
            gint id = 0;
            const gchar* event_id = nullptr;
            GVariant* data = nullptr;
            guint32 ts = 0;
            while (g_variant_iter_next(&iter, "(i&s@vu)", &id, &event_id, &data, &ts)) {
                if (data) g_variant_unref(data);
                if (g_strcmp0(event_id, "clicked") == 0) {
                    impl->dispatch_menu_click(id);
                }
            }
            g_variant_unref(events_var);
        }
        GVariantBuilder err_b;
        g_variant_builder_init(&err_b, G_VARIANT_TYPE("ai"));
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(@ai)", g_variant_builder_end(&err_b)));
        return;
    }
    if (g_strcmp0(method_name, "AboutToShow") == 0) {
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(b)", FALSE));
        return;
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
}

static GVariant* on_menu_get_prop(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                                  const gchar* property_name, GError**, gpointer user_data) {
    auto* impl = static_cast<LinuxTrayIcon::Impl*>(user_data);
    if (g_strcmp0(property_name, "Version") == 0) return g_variant_new_uint32(3);
    if (g_strcmp0(property_name, "TextDirection") == 0) return g_variant_new_string("ltr");
    if (g_strcmp0(property_name, "Status") == 0) return g_variant_new_string("normal");
    if (g_strcmp0(property_name, "IconThemePath") == 0) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
        if (!impl->icon_theme_path.empty()) {
            g_variant_builder_add(&b, "s", impl->icon_theme_path.c_str());
        }
        return g_variant_builder_end(&b);
    }
    return nullptr;
}

static const GDBusInterfaceVTable kSniVtable = {on_sni_method, on_sni_get_prop, nullptr, {nullptr}};
static const GDBusInterfaceVTable kMenuVtable = {on_menu_method, on_menu_get_prop, nullptr, {nullptr}};

} // namespace

LinuxTrayIcon::LinuxTrayIcon(TrayCallbacks callbacks)
    : impl_(std::make_shared<Impl>()) {
    impl_->callbacks = std::move(callbacks);
    impl_->icon_theme_path = find_icon_theme_dir();
    load_argb_icon(find_icon_png_path(), impl_->icon_w, impl_->icon_h, impl_->icon_argb);
}

LinuxTrayIcon::~LinuxTrayIcon() {
    stop();
}

bool LinuxTrayIcon::start() {
    if (impl_->conn) return true;

    GError* err = nullptr;
    impl_->conn = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (err) {
        g_error_free(err);
        err = nullptr;
    }
    if (!impl_->conn) return false;

    impl_->sni_info = g_dbus_node_info_new_for_xml(kSniXml, nullptr);
    impl_->menu_info = g_dbus_node_info_new_for_xml(kMenuXml, nullptr);
    if (!impl_->sni_info || !impl_->menu_info) {
        stop();
        return false;
    }

    impl_->sni_reg_id = g_dbus_connection_register_object(
        impl_->conn,
        "/StatusNotifierItem",
        impl_->sni_info->interfaces[0],
        &kSniVtable,
        impl_.get(),
        nullptr,
        nullptr);

    impl_->menu_reg_id = g_dbus_connection_register_object(
        impl_->conn,
        "/MenuBar",
        impl_->menu_info->interfaces[0],
        &kMenuVtable,
        impl_.get(),
        nullptr,
        nullptr);

    if (impl_->sni_reg_id == 0 || impl_->menu_reg_id == 0) {
        stop();
        return false;
    }

    impl_->bus_name = "org.kde.StatusNotifierItem-" + std::to_string(getpid()) + "-1";
    impl_->owner_id = g_bus_own_name_on_connection(
        impl_->conn,
        impl_->bus_name.c_str(),
        G_BUS_NAME_OWNER_FLAGS_NONE,
        +[](GDBusConnection*, const gchar*, gpointer user_data) {
            auto* self = static_cast<Impl*>(user_data);
            if (self->watcher_available) {
                self->register_with_watcher();
            }
        },
        nullptr,
        impl_.get(),
        nullptr);

    impl_->watcher_id = g_bus_watch_name_on_connection(
        impl_->conn,
        "org.kde.StatusNotifierWatcher",
        G_BUS_NAME_WATCHER_FLAGS_NONE,
        +[](GDBusConnection*, const gchar*, const gchar*, gpointer user_data) {
            auto* self = static_cast<Impl*>(user_data);
            self->watcher_available = true;
            self->register_with_watcher();
        },
        +[](GDBusConnection*, const gchar*, gpointer user_data) {
            auto* self = static_cast<Impl*>(user_data);
            self->watcher_available = false;
        },
        impl_.get(),
        nullptr);

    return true;
}

void LinuxTrayIcon::stop() {
    if (!impl_) return;
    if (impl_->watcher_id > 0) {
        g_bus_unwatch_name(impl_->watcher_id);
        impl_->watcher_id = 0;
    }
    if (impl_->owner_id > 0) {
        g_bus_unown_name(impl_->owner_id);
        impl_->owner_id = 0;
    }
    if (impl_->conn) {
        if (impl_->sni_reg_id > 0) {
            g_dbus_connection_unregister_object(impl_->conn, impl_->sni_reg_id);
            impl_->sni_reg_id = 0;
        }
        if (impl_->menu_reg_id > 0) {
            g_dbus_connection_unregister_object(impl_->conn, impl_->menu_reg_id);
            impl_->menu_reg_id = 0;
        }
        g_object_unref(impl_->conn);
        impl_->conn = nullptr;
    }
    if (impl_->sni_info) {
        g_dbus_node_info_unref(impl_->sni_info);
        impl_->sni_info = nullptr;
    }
    if (impl_->menu_info) {
        g_dbus_node_info_unref(impl_->menu_info);
        impl_->menu_info = nullptr;
    }
    impl_->watcher_available = false;
}

bool LinuxTrayIcon::has_tray_host() const {
    return impl_ && impl_->watcher_available;
}

} // namespace opendm
