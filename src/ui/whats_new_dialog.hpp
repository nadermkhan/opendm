#pragma once

#include <gtk/gtk.h>

namespace opendm {

class WhatsNewDialog {
public:
    static void show(GtkWindow* parent, bool full_history = false);
};

} // namespace opendm
