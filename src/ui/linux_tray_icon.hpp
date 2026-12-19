#pragma once

#include <gio/gio.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace opendm {

struct TrayCallbacks {
    std::function<void()> on_open;
    std::function<void()> on_add_url;
    std::function<void()> on_pause_all;
    std::function<void()> on_exit;
};

/**
 * Native Linux system tray integration via D-Bus StatusNotifierItem
 * (org.kde.StatusNotifierItem + com.canonical.dbusmenu) using GLib GIO.
 * Works across KDE, XFCE, COSMIC, LXQt, and GNOME AppIndicator hosts with
 * zero GTK3/external dependencies.
 */
class LinuxTrayIcon {
public:
    explicit LinuxTrayIcon(TrayCallbacks callbacks);
    ~LinuxTrayIcon();

    LinuxTrayIcon(const LinuxTrayIcon&) = delete;
    LinuxTrayIcon& operator=(const LinuxTrayIcon&) = delete;

    bool start();
    void stop();
    bool has_tray_host() const;

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

} // namespace opendm
