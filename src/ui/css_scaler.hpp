#pragma once

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>

namespace opendm {

inline std::string build_scaled_css(const std::string& base_css, int font_scale_percent) {
    const int clamped = std::clamp(font_scale_percent, 100, 175);
    const double factor = static_cast<double>(clamped) / 100.0;

    std::string out;
    out.reserve(base_css.size() + 512);

    size_t i = 0;
    const size_t n = base_css.size();
    while (i < n) {
        if ((base_css[i] >= '0' && base_css[i] <= '9') ||
            (base_css[i] == '.' && i + 1 < n && base_css[i + 1] >= '0' && base_css[i + 1] <= '9')) {
            const bool prev_ident = (i > 0) &&
                (std::isalnum(static_cast<unsigned char>(base_css[i - 1])) ||
                 base_css[i - 1] == '_' || base_css[i - 1] == '-');
            if (!prev_ident) {
                size_t j = i;
                bool seen_dot = false;
                while (j < n && ((base_css[j] >= '0' && base_css[j] <= '9') || (base_css[j] == '.' && !seen_dot))) {
                    if (base_css[j] == '.') seen_dot = true;
                    ++j;
                }
                if (j + 3 <= n && base_css.compare(j, 3, "rem") == 0) {
                    const bool next_ident = (j + 3 < n) &&
                        (std::isalnum(static_cast<unsigned char>(base_css[j + 3])) ||
                         base_css[j + 3] == '_' || base_css[j + 3] == '-');
                    if (!next_ident) {
                        try {
                            double val = std::stod(base_css.substr(i, j - i));
                            std::ostringstream ss;
                            ss.imbue(std::locale::classic());
                            ss << std::fixed << std::setprecision(3) << (val * factor) << "rem";
                            out += ss.str();
                            i = j + 3;
                            continue;
                        } catch (...) {
                        }
                    }
                }
            }
        }
        out.push_back(base_css[i]);
        ++i;
    }

    if (clamped != 100) {
        std::ostringstream ss;
        ss.imbue(std::locale::classic());
        ss << "\n/* Dynamic UI font scale (" << clamped << "%) */\n"
           << "window, dialog, popover, menubar, menubar item, popover.menu modelbutton,\n"
           << "notebook tab label, frame > label, checkbutton label, entry, spinbutton, dropdown,\n"
           << "button > label {\n"
           << "    font-size: " << std::fixed << std::setprecision(3) << factor << "rem;\n"
           << "}\n";
        out += ss.str();
    }
    return out;
}

} // namespace opendm
