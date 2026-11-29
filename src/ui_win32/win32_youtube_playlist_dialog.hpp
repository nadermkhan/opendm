#pragma once

#include <windows.h>
#ifdef ERROR
#undef ERROR
#endif
#include "../core/youtube_engine.hpp"
#include <string>
#include <vector>

namespace opendm {
namespace win32 {

struct YoutubePlaylistResult {
    bool accepted{false};
    bool add_only{false};
    std::vector<YouTubePlaylistItem> selected_items;
    YouTubeQualityPreset quality{YouTubeQualityPreset::BEST_AVAILABLE};
    std::string destination_dir;
    bool create_subfolder{true};
    bool prefix_index{true};
};

class Win32YoutubePlaylistDialog {
public:
    static YoutubePlaylistResult show(HWND parent, const YouTubePlaylistInfo& info);
};

} // namespace win32
} // namespace opendm
