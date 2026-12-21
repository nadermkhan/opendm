#pragma once

#include <windows.h>

namespace opendm {
namespace win32 {

class Win32WhatsNewDialog {
public:
    static void show(HWND parent, bool full_history = false);
};

} // namespace win32
} // namespace opendm
