#pragma once

#include <gtk/gtk.h>
#include "../core/youtube_engine.hpp"
#include <functional>
#include <string>
#include <vector>

namespace opendm {

struct YouTubePlaylistResult {
    bool accepted{false};
    bool add_only{false};
    std::vector<YouTubePlaylistItem> selected_items;
    YouTubeQualityPreset quality{YouTubeQualityPreset::BEST_AVAILABLE};
    std::string destination_dir;
    bool create_subfolder{true};
    bool prefix_index{true};
};

class YouTubePlaylistDialog {
public:
    using Callback = std::function<void(const YouTubePlaylistResult& result)>;
    static void show(GtkWindow* parent, const YouTubePlaylistInfo& info, Callback callback);

private:
    YouTubePlaylistDialog(GtkWindow* parent, const YouTubePlaylistInfo& info, Callback callback);
    ~YouTubePlaylistDialog();

    void setup_ui();
    void update_summary();
    void set_all_checks(bool check);
    void on_quality_changed();
    void on_browse_clicked();
    void on_commit(bool add_only);

    GtkWindow* parent_{nullptr};
    GtkWidget* dialog_{nullptr};
    GtkWidget* lbl_summary_{nullptr};
    GtkWidget* combo_quality_{nullptr};
    GtkWidget* entry_dir_{nullptr};
    GtkWidget* chk_subfolder_{nullptr};
    GtkWidget* chk_prefix_{nullptr};
    GtkWidget* btn_start_{nullptr};
    std::vector<GtkWidget*> row_checks_;

    YouTubePlaylistInfo info_;
    Callback callback_;
    bool path_manually_edited_{false};
    bool updating_ui_{false};
    bool destroyed_{false};
};

} // namespace opendm
