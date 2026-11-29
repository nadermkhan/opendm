#include "youtube_playlist_dialog.hpp"
#include "download_info_dialog.hpp"
#include "../core/download_queue.hpp"
#include <cstdlib>
#include <filesystem>

namespace fs = std::filesystem;

namespace opendm {

namespace {

std::string default_playlist_dir(bool is_audio) {
    std::string cat = is_audio ? "Music" : "Video";
    std::string dir = DownloadInfoDialog::load_category_dir(cat);
    if (!dir.empty()) return dir;
    std::string base = QueueManager::instance().get_default_save_dir();
    if (base.empty()) {
        const char* home = getenv("HOME");
        base = home ? (fs::path(home) / "Downloads").string() : "/tmp";
    }
    return (fs::path(base) / cat).string();
}

} // namespace

void YouTubePlaylistDialog::show(GtkWindow* parent, const YouTubePlaylistInfo& info, Callback callback) {
    auto* dlg = new YouTubePlaylistDialog(parent, info, std::move(callback));
    dlg->setup_ui();
}

YouTubePlaylistDialog::YouTubePlaylistDialog(GtkWindow* parent, const YouTubePlaylistInfo& info, Callback callback)
    : parent_(parent), info_(info), callback_(std::move(callback)) {}

YouTubePlaylistDialog::~YouTubePlaylistDialog() {
    destroyed_ = true;
}

void YouTubePlaylistDialog::setup_ui() {
    dialog_ = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(dialog_), "YouTube Playlist Download");
    gtk_window_set_modal(GTK_WINDOW(dialog_), TRUE);
    if (parent_) gtk_window_set_transient_for(GTK_WINDOW(dialog_), parent_);
    gtk_window_set_default_size(GTK_WINDOW(dialog_), 680, 520);

    g_signal_connect_swapped(dialog_, "close-request", G_CALLBACK(+[](YouTubePlaylistDialog* self) -> gboolean {
        YouTubePlaylistResult cancel_res;
        cancel_res.accepted = false;
        if (self->callback_) self->callback_(cancel_res);
        gtk_window_destroy(GTK_WINDOW(self->dialog_));
        delete self;
        return TRUE;
    }), this);

    GtkWidget* main_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(main_vbox, 14);
    gtk_widget_set_margin_end(main_vbox, 14);
    gtk_widget_set_margin_top(main_vbox, 14);
    gtk_widget_set_margin_bottom(main_vbox, 14);
    gtk_window_set_child(GTK_WINDOW(dialog_), main_vbox);

    GtkWidget* lbl_title = gtk_label_new(info_.title.c_str());
    gtk_label_set_xalign(GTK_LABEL(lbl_title), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(lbl_title), PANGO_ELLIPSIZE_END);
    PangoAttrList* attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    pango_attr_list_insert(attrs, pango_attr_scale_new(1.15));
    gtk_label_set_attributes(GTK_LABEL(lbl_title), attrs);
    pango_attr_list_unref(attrs);
    gtk_box_append(GTK_BOX(main_vbox), lbl_title);

    lbl_summary_ = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(lbl_summary_), 0.0f);
    gtk_box_append(GTK_BOX(main_vbox), lbl_summary_);

    GtkWidget* sel_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* btn_all = gtk_button_new_with_label("Select All");
    GtkWidget* btn_none = gtk_button_new_with_label("Select None");
    gtk_box_append(GTK_BOX(sel_bar), btn_all);
    gtk_box_append(GTK_BOX(sel_bar), btn_none);
    gtk_box_append(GTK_BOX(main_vbox), sel_bar);

    g_signal_connect_swapped(btn_all, "clicked", G_CALLBACK(+[](YouTubePlaylistDialog* self) {
        self->set_all_checks(true);
    }), this);
    g_signal_connect_swapped(btn_none, "clicked", G_CALLBACK(+[](YouTubePlaylistDialog* self) {
        self->set_all_checks(false);
    }), this);

    GtkWidget* scrolled = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scrolled, TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_box_append(GTK_BOX(main_vbox), scrolled);

    GtkWidget* list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_margin_start(list_box, 6);
    gtk_widget_set_margin_end(list_box, 6);
    gtk_widget_set_margin_top(list_box, 4);
    gtk_widget_set_margin_bottom(list_box, 4);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), list_box);

    row_checks_.reserve(info_.items.size());
    updating_ui_ = true;
    for (size_t i = 0; i < info_.items.size(); ++i) {
        const auto& it = info_.items[i];
        int num = it.index > 0 ? it.index : static_cast<int>(i + 1);
        std::string dur = it.duration_seconds > 0 ? YouTubeEngine::format_duration(it.duration_seconds) : "--:--";
        std::string row_lbl = std::to_string(num) + ". " + it.title + " [" + dur + "]";
        if (!it.is_playable) {
            row_lbl += " (" + (it.unplayable_reason.empty() ? "Unavailable" : it.unplayable_reason) + ")";
        }

        GtkWidget* chk = gtk_check_button_new_with_label(row_lbl.c_str());
        gtk_check_button_set_active(GTK_CHECK_BUTTON(chk), it.is_playable ? TRUE : FALSE);
        gtk_widget_set_sensitive(chk, it.is_playable ? TRUE : FALSE);
        g_signal_connect_swapped(chk, "toggled", G_CALLBACK(+[](YouTubePlaylistDialog* self) {
            if (!self->updating_ui_) self->update_summary();
        }), this);
        gtk_box_append(GTK_BOX(list_box), chk);
        row_checks_.push_back(chk);
    }
    updating_ui_ = false;

    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
    gtk_box_append(GTK_BOX(main_vbox), grid);

    GtkWidget* lbl_q = gtk_label_new("Quality:");
    gtk_label_set_xalign(GTK_LABEL(lbl_q), 0.0f);
    gtk_grid_attach(GTK_GRID(grid), lbl_q, 0, 0, 1, 1);

    combo_quality_ = gtk_combo_box_text_new();
    const char* presets[] = {
        "Best Available (<= 2160p)",
        "2160p (4K)",
        "1440p (2K)",
        "1080p HD",
        "720p HD",
        "480p",
        "360p",
        "Audio Only (M4A)"
    };
    for (const char* p : presets) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo_quality_), p);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo_quality_), 0);
    gtk_widget_set_hexpand(combo_quality_, TRUE);
    gtk_grid_attach(GTK_GRID(grid), combo_quality_, 1, 0, 2, 1);
    g_signal_connect_swapped(combo_quality_, "changed", G_CALLBACK(+[](YouTubePlaylistDialog* self) {
        self->on_quality_changed();
    }), this);

    GtkWidget* lbl_dir = gtk_label_new("Save To:");
    gtk_label_set_xalign(GTK_LABEL(lbl_dir), 0.0f);
    gtk_grid_attach(GTK_GRID(grid), lbl_dir, 0, 1, 1, 1);

    entry_dir_ = gtk_entry_new();
    gtk_widget_set_hexpand(entry_dir_, TRUE);
    updating_ui_ = true;
    gtk_editable_set_text(GTK_EDITABLE(entry_dir_), default_playlist_dir(false).c_str());
    updating_ui_ = false;
    g_signal_connect_swapped(entry_dir_, "changed", G_CALLBACK(+[](YouTubePlaylistDialog* self) {
        if (!self->updating_ui_) self->path_manually_edited_ = true;
    }), this);
    gtk_grid_attach(GTK_GRID(grid), entry_dir_, 1, 1, 1, 1);

    GtkWidget* btn_browse = gtk_button_new_with_label("Browse...");
    gtk_grid_attach(GTK_GRID(grid), btn_browse, 2, 1, 1, 1);
    g_signal_connect_swapped(btn_browse, "clicked", G_CALLBACK(+[](YouTubePlaylistDialog* self) {
        self->on_browse_clicked();
    }), this);

    GtkWidget* opt_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    chk_subfolder_ = gtk_check_button_new_with_label("Create subfolder for playlist");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(chk_subfolder_), TRUE);
    chk_prefix_ = gtk_check_button_new_with_label("Number files (001 - Title)");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(chk_prefix_), TRUE);
    gtk_box_append(GTK_BOX(opt_box), chk_subfolder_);
    gtk_box_append(GTK_BOX(opt_box), chk_prefix_);
    gtk_box_append(GTK_BOX(main_vbox), opt_box);

    GtkWidget* btn_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(btn_box, GTK_ALIGN_END);
    btn_start_ = gtk_button_new_with_label("Start Download");
    gtk_widget_add_css_class(btn_start_, "suggested-action");
    GtkWidget* btn_queue = gtk_button_new_with_label("Add to Queue");
    GtkWidget* btn_cancel = gtk_button_new_with_label("Cancel");
    gtk_box_append(GTK_BOX(btn_box), btn_start_);
    gtk_box_append(GTK_BOX(btn_box), btn_queue);
    gtk_box_append(GTK_BOX(btn_box), btn_cancel);
    gtk_box_append(GTK_BOX(main_vbox), btn_box);

    g_signal_connect_swapped(btn_start_, "clicked", G_CALLBACK(+[](YouTubePlaylistDialog* self) {
        self->on_commit(false);
    }), this);
    g_signal_connect_swapped(btn_queue, "clicked", G_CALLBACK(+[](YouTubePlaylistDialog* self) {
        self->on_commit(true);
    }), this);
    g_signal_connect_swapped(btn_cancel, "clicked", G_CALLBACK(+[](YouTubePlaylistDialog* self) {
        YouTubePlaylistResult cancel_res;
        cancel_res.accepted = false;
        if (self->callback_) self->callback_(cancel_res);
        gtk_window_destroy(GTK_WINDOW(self->dialog_));
        delete self;
    }), this);

    update_summary();
    gtk_window_present(GTK_WINDOW(dialog_));
}

void YouTubePlaylistDialog::update_summary() {
    size_t playable = 0;
    size_t selected = 0;
    for (size_t i = 0; i < info_.items.size() && i < row_checks_.size(); ++i) {
        if (info_.items[i].is_playable) {
            playable++;
            if (gtk_check_button_get_active(GTK_CHECK_BUTTON(row_checks_[i]))) {
                selected++;
            }
        }
    }
    std::string text = "Author: " + (info_.author.empty() ? "YouTube" : info_.author) +
                       "  |  Videos: " + std::to_string(info_.items.size()) +
                       "  |  Selected: " + std::to_string(selected) + " / " + std::to_string(playable);
    if (info_.truncated) text += " (capped)";
    gtk_label_set_text(GTK_LABEL(lbl_summary_), text.c_str());
    gtk_widget_set_sensitive(btn_start_, selected > 0 ? TRUE : FALSE);
}

void YouTubePlaylistDialog::set_all_checks(bool check) {
    updating_ui_ = true;
    for (size_t i = 0; i < info_.items.size() && i < row_checks_.size(); ++i) {
        bool val = check && info_.items[i].is_playable;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(row_checks_[i]), val ? TRUE : FALSE);
    }
    updating_ui_ = false;
    update_summary();
}

void YouTubePlaylistDialog::on_quality_changed() {
    if (path_manually_edited_) return;
    int idx = gtk_combo_box_get_active(GTK_COMBO_BOX(combo_quality_));
    bool is_audio = (idx == static_cast<int>(YouTubeQualityPreset::AUDIO_BEST_M4A));
    updating_ui_ = true;
    gtk_editable_set_text(GTK_EDITABLE(entry_dir_), default_playlist_dir(is_audio).c_str());
    updating_ui_ = false;
}

void YouTubePlaylistDialog::on_browse_clicked() {
    GtkFileChooserNative* native = gtk_file_chooser_native_new(
        "Select Destination Directory",
        dialog_ ? GTK_WINDOW(dialog_) : parent_,
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Select",
        "_Cancel"
    );

    std::string cur_dir = gtk_editable_get_text(GTK_EDITABLE(entry_dir_));
    std::error_code ec;
    if (!cur_dir.empty() && fs::exists(cur_dir, ec)) {
        GFile* folder = g_file_new_for_path(cur_dir.c_str());
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(native), folder, nullptr);
        g_object_unref(folder);
    }

    g_signal_connect(native, "response", G_CALLBACK(+[](GtkNativeDialog* dlg, int response_id, gpointer user_data) {
        if (response_id == GTK_RESPONSE_ACCEPT) {
            GtkFileChooser* chooser = GTK_FILE_CHOOSER(dlg);
            GFile* file = gtk_file_chooser_get_file(chooser);
            if (file) {
                char* chosen_path = g_file_get_path(file);
                if (chosen_path) {
                    auto* self = static_cast<YouTubePlaylistDialog*>(user_data);
                    if (self && !self->destroyed_) {
                        self->path_manually_edited_ = true;
                        self->updating_ui_ = true;
                        gtk_editable_set_text(GTK_EDITABLE(self->entry_dir_), chosen_path);
                        self->updating_ui_ = false;
                    }
                    g_free(chosen_path);
                }
                g_object_unref(file);
            }
        }
        g_object_unref(dlg);
    }), this);

    gtk_native_dialog_show(GTK_NATIVE_DIALOG(native));
}

void YouTubePlaylistDialog::on_commit(bool add_only) {
    YouTubePlaylistResult res;
    res.accepted = true;
    res.add_only = add_only;
    for (size_t i = 0; i < info_.items.size() && i < row_checks_.size(); ++i) {
        if (info_.items[i].is_playable && gtk_check_button_get_active(GTK_CHECK_BUTTON(row_checks_[i]))) {
            res.selected_items.push_back(info_.items[i]);
        }
    }
    if (res.selected_items.empty()) {
        return;
    }

    int q_idx = gtk_combo_box_get_active(GTK_COMBO_BOX(combo_quality_));
    if (q_idx >= 0 && q_idx <= static_cast<int>(YouTubeQualityPreset::AUDIO_BEST_M4A)) {
        res.quality = static_cast<YouTubeQualityPreset>(q_idx);
    }
    res.destination_dir = gtk_editable_get_text(GTK_EDITABLE(entry_dir_));
    res.create_subfolder = gtk_check_button_get_active(GTK_CHECK_BUTTON(chk_subfolder_));
    res.prefix_index = gtk_check_button_get_active(GTK_CHECK_BUTTON(chk_prefix_));

    if (callback_) callback_(res);
    gtk_window_destroy(GTK_WINDOW(dialog_));
    delete this;
}

} // namespace opendm
