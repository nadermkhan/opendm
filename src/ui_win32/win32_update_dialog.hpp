#pragma once

#include "../core/update_checker.hpp"
#include <optional>
#include <windows.h>

namespace opendm {
namespace win32 {

class Win32UpdateDialog {
public:
    static void show(HWND parent,
                     std::optional<UpdateInfo> initial_info = std::nullopt,
                     bool manual_check = true);
};

} // namespace win32
} // namespace opendm
