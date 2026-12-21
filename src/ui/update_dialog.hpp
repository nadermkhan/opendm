#pragma once

#include "../core/update_checker.hpp"
#include <gtk/gtk.h>
#include <optional>

namespace opendm {

class UpdateDialog {
public:
    // If initial_info is nullopt, starts an async check immediately.
    static void show(GtkWindow* parent,
                     std::optional<UpdateInfo> initial_info = std::nullopt,
                     bool manual_check = true);
};

} // namespace opendm
