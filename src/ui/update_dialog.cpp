#include "update_dialog.hpp"
#include "../core/download_queue.hpp"
#include "../core/download_session.hpp"
#include "../core/win32_unicode.hpp"
#include <atomic>
#include <filesystem>
#include <gio/gio.h>
#include <iomanip>
#include <memory>
#include <sstream>

namespace opendm {

namespace {

std::string format_bytes_human(uint64_t bytes) {
    if (bytes == 0) return "";
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1);
    if (bytes >= 1024ULL * 1024 * 1024) {
        oss << (static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0)) << " GB";
    } else if (bytes >= 1024ULL * 1024) {
        oss << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << " MB";
    } else if (bytes >= 1024ULL) {
        oss << (static_cast<double>(bytes) / 1024.0) << " KB";
    } else {
        return std::to_string(bytes) + " B";
    }
    return oss.str();
}

struct UpdateDialogCtx {
    GtkWidget* dialog{nullptr};
    GtkWidget* lbl_headline{nullptr};
    GtkWidget* lbl_meta{nullptr};
    GtkWidget* spinner{nullptr};
    GtkWidget* text_view{nullptr};
    GtkWidget* btn_download{nullptr};
    GtkWidget* btn_open_page{nullptr};
    GtkWidget* btn_skip{nullptr};
    UpdateInfo info;
    std::shared_ptr<std::atomic<bool>> alive{std::make_shared<std::atomic<bool>>(true)};
};

void set_text_buffer(GtkWidget* tv, const std::string& text) {
    GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
    gtk_text_buffer_set_text(buf, text.c_str(), -1);
}

void apply_update_info(UpdateDialogCtx* ctx, const UpdateInfo& info) {
    ctx->info = info;
    gtk_spinner_stop(GTK_SPINNER(ctx->spinner));
    gtk_widget_set_visible(ctx->spinner, FALSE);

    const std::string ver_cur = info.current_version.empty() ? OPENDM_VERSION_STR : info.current_version;

    if (info.status == UpdateCheckStatus::UpdateAvailable ||
        info.status == UpdateCheckStatus::Skipped) {
        std::string headline = "Update available: OpenDM " + info.latest_version;
        if (info.is_prerelease) headline += " (pre-release)";
        gtk_label_set_text(GTK_LABEL(ctx->lbl_headline), headline.c_str());

        std::string meta = "Current version: " + ver_cur;
        if (!info.published_at.empty()) {
            meta += "  •  Released: " + info.published_at.substr(0, 10);
        }
        if (!info.asset_name.empty()) {
            meta += "\nPackage: " + info.asset_name;
            if (info.asset_size > 0) {
                meta += " (" + format_bytes_human(info.asset_size) + ")";
            }
        }
        if (!info.asset_sha256.empty()) {
            meta += "\nSHA-256: " + info.asset_sha256;
        }
        gtk_label_set_text(GTK_LABEL(ctx->lbl_meta), meta.c_str());

        std::string notes = info.release_notes.empty()
            ? "No release notes provided for this version."
            : UpdateChecker::format_notes_plain_text(info.release_notes);
        set_text_buffer(ctx->text_view, notes);

        gtk_widget_set_visible(ctx->btn_download, !info.asset_url.empty());
        gtk_widget_set_sensitive(ctx->btn_download, !info.asset_url.empty());
        gtk_widget_set_visible(ctx->btn_skip, TRUE);
        gtk_widget_set_visible(ctx->btn_open_page, TRUE);
        return;
    }

    gtk_widget_set_visible(ctx->btn_download, FALSE);
    gtk_widget_set_visible(ctx->btn_skip, FALSE);
    gtk_widget_set_visible(ctx->btn_open_page, TRUE);

    if (info.status == UpdateCheckStatus::UpToDate ||
        info.status == UpdateCheckStatus::NotModified) {
        gtk_label_set_text(GTK_LABEL(ctx->lbl_headline), "You're up to date!");
        gtk_label_set_text(GTK_LABEL(ctx->lbl_meta),
            ("OpenDM " + ver_cur + " is the latest available version.").c_str());
        set_text_buffer(ctx->text_view,
            info.error_message.empty()
                ? UpdateChecker::format_notes_plain_text(UpdateChecker::get_bundled_whats_new(ver_cur))
                : info.error_message);
    } else if (info.status == UpdateCheckStatus::RateLimited) {
        gtk_label_set_text(GTK_LABEL(ctx->lbl_headline), "Could not check right now");
        gtk_label_set_text(GTK_LABEL(ctx->lbl_meta), "GitHub API rate limit reached.");
        set_text_buffer(ctx->text_view,
            info.error_message + "\n\nYou can still inspect releases directly on GitHub.");
    } else {
        gtk_label_set_text(GTK_LABEL(ctx->lbl_headline), "Update check failed");
        gtk_label_set_text(GTK_LABEL(ctx->lbl_meta), ("Current version: " + ver_cur).c_str());
        set_text_buffer(ctx->text_view,
            info.error_message.empty()
                ? "Unable to reach GitHub Releases. Please check your internet connection."
                : info.error_message);
    }
}

void start_asset_download(UpdateDialogCtx* ctx) {
    if (ctx->info.asset_url.empty()) {
        std::string url = ctx->info.release_url.empty() ? OPENDM_RELEASES_URL : ctx->info.release_url;
        g_app_info_launch_default_for_uri(url.c_str(), nullptr, nullptr);
        return;
    }

    auto& qm = QueueManager::instance();
    std::string save_dir = qm.get_default_save_dir();
    if (save_dir.empty()) save_dir = ".";
    std::string fname = ctx->info.asset_name.empty() ? "opendm-update" : ctx->info.asset_name;
    std::filesystem::path dest = sys::path_from_utf8(save_dir) / sys::path_from_utf8(fname);
    std::string unique_dest = qm.make_unique_destination_path(sys::path_to_utf8(dest));

    std::string id = "update-" + ctx->info.latest_version + "-" + std::to_string(UpdateChecker::now_epoch_seconds());
    auto session = std::make_shared<DownloadSession>(id, ctx->info.asset_url, unique_dest);
    session->set_max_connections(qm.get_default_max_connections());
    session->set_category("Programs");
    qm.get_main_queue().add_session(session, true, true);
    qm.save_to_file();

    gtk_window_destroy(GTK_WINDOW(ctx->dialog));
}

} // namespace

void UpdateDialog::show(GtkWindow* parent,
                        std::optional<UpdateInfo> initial_info,
                        bool manual_check) {
    auto* ctx = new UpdateDialogCtx();

    ctx->dialog = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(ctx->dialog), "OpenDM Updates");
    gtk_window_set_modal(GTK_WINDOW(ctx->dialog), TRUE);
    if (parent) {
        gtk_window_set_transient_for(GTK_WINDOW(ctx->dialog), parent);
    }
    gtk_window_set_default_size(GTK_WINDOW(ctx->dialog), 560, 420);

    g_signal_connect_swapped(ctx->dialog, "destroy", G_CALLBACK(+[](UpdateDialogCtx* c) {
        c->alive->store(false);
        delete c;
    }), ctx);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(root, 18);
    gtk_widget_set_margin_end(root, 18);
    gtk_widget_set_margin_top(root, 16);
    gtk_widget_set_margin_bottom(root, 16);
    gtk_window_set_child(GTK_WINDOW(ctx->dialog), root);

    GtkWidget* hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    ctx->spinner = gtk_spinner_new();
    gtk_box_append(GTK_BOX(hdr), ctx->spinner);

    ctx->lbl_headline = gtk_label_new("Checking for updates...");
    gtk_widget_add_css_class(ctx->lbl_headline, "title-3");
    gtk_label_set_xalign(GTK_LABEL(ctx->lbl_headline), 0.0f);
    gtk_box_append(GTK_BOX(hdr), ctx->lbl_headline);
    gtk_box_append(GTK_BOX(root), hdr);

    ctx->lbl_meta = gtk_label_new(("Current version: " + std::string(OPENDM_VERSION_STR)).c_str());
    gtk_label_set_xalign(GTK_LABEL(ctx->lbl_meta), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(ctx->lbl_meta), TRUE);
    gtk_label_set_selectable(GTK_LABEL(ctx->lbl_meta), TRUE);
    gtk_box_append(GTK_BOX(root), ctx->lbl_meta);

    GtkWidget* scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    ctx->text_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(ctx->text_view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(ctx->text_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(ctx->text_view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(ctx->text_view), 10);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(ctx->text_view), 10);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(ctx->text_view), 8);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(ctx->text_view), 8);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), ctx->text_view);
    gtk_box_append(GTK_BOX(root), scroll);

    GtkWidget* btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    ctx->btn_skip = gtk_button_new_with_label("Skip This Version");
    gtk_widget_set_visible(ctx->btn_skip, FALSE);
    gtk_box_append(GTK_BOX(btn_row), ctx->btn_skip);

    ctx->btn_open_page = gtk_button_new_with_label("Open Release Page");
    gtk_box_append(GTK_BOX(btn_row), ctx->btn_open_page);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(btn_row), spacer);

    ctx->btn_download = gtk_button_new_with_label("Download Update");
    gtk_widget_add_css_class(ctx->btn_download, "suggested-action");
    gtk_widget_set_visible(ctx->btn_download, FALSE);
    gtk_box_append(GTK_BOX(btn_row), ctx->btn_download);

    GtkWidget* btn_close = gtk_button_new_with_label("Close");
    gtk_box_append(GTK_BOX(btn_row), btn_close);
    gtk_box_append(GTK_BOX(root), btn_row);

    g_signal_connect_swapped(ctx->btn_skip, "clicked", G_CALLBACK(+[](UpdateDialogCtx* c) {
        if (!c->info.latest_version.empty()) {
            QueueManager::instance().set_skipped_version(c->info.latest_version);
            QueueManager::instance().save_to_file();
        }
        gtk_window_destroy(GTK_WINDOW(c->dialog));
    }), ctx);

    g_signal_connect_swapped(ctx->btn_open_page, "clicked", G_CALLBACK(+[](UpdateDialogCtx* c) {
        std::string url = c->info.release_url.empty() ? OPENDM_RELEASES_URL : c->info.release_url;
        g_app_info_launch_default_for_uri(url.c_str(), nullptr, nullptr);
    }), ctx);

    g_signal_connect_swapped(ctx->btn_download, "clicked", G_CALLBACK(+[](UpdateDialogCtx* c) {
        start_asset_download(c);
    }), ctx);

    g_signal_connect_swapped(btn_close, "clicked", G_CALLBACK(+[](UpdateDialogCtx* c) {
        gtk_window_destroy(GTK_WINDOW(c->dialog));
    }), ctx);

    if (initial_info.has_value()) {
        apply_update_info(ctx, *initial_info);
    } else {
        gtk_spinner_start(GTK_SPINNER(ctx->spinner));
        set_text_buffer(ctx->text_view, "Contacting GitHub Releases...");

        UpdateCheckOptions opts;
        auto& qm = QueueManager::instance();
        opts.current_version = OPENDM_VERSION_STR;
        opts.include_prereleases = qm.is_include_prereleases();
        if (!manual_check) {
            opts.skipped_version = qm.get_skipped_version();
            opts.if_none_match_etag = qm.get_update_etag();
        }

        auto alive = ctx->alive;
        UpdateChecker::check_async(opts, [ctx, alive, manual_check](UpdateInfo res) {
            if (!res.etag.empty()) {
                QueueManager::instance().set_update_etag(res.etag);
            }
            QueueManager::instance().set_last_update_check_epoch(UpdateChecker::now_epoch_seconds());
            QueueManager::instance().mark_dirty();

            // Manual checks ignore skipped version so the user always sees what's available
            if (manual_check && res.status == UpdateCheckStatus::Skipped) {
                res.status = UpdateCheckStatus::UpdateAvailable;
            }

            struct IdlePayload {
                UpdateDialogCtx* ctx;
                std::shared_ptr<std::atomic<bool>> alive;
                UpdateInfo info;
            };
            auto* payload = new IdlePayload{ctx, alive, std::move(res)};
            g_idle_add(+[](gpointer data) -> gboolean {
                std::unique_ptr<IdlePayload> p(static_cast<IdlePayload*>(data));
                if (p->alive->load()) {
                    apply_update_info(p->ctx, p->info);
                }
                return G_SOURCE_REMOVE;
            }, payload);
        });
    }

    gtk_window_present(GTK_WINDOW(ctx->dialog));
}

} // namespace opendm
