#include "whats_new_dialog.hpp"
#include "../core/update_checker.hpp"
#include <gio/gio.h>

namespace opendm {

namespace {

struct WhatsNewCtx {
    GtkWidget* dialog{nullptr};
    GtkWidget* text_view{nullptr};
    GtkWidget* btn_toggle{nullptr};
    bool showing_full{false};
};

void refresh_text(WhatsNewCtx* ctx) {
    std::string raw = ctx->showing_full
        ? UpdateChecker::get_full_bundled_changelog()
        : UpdateChecker::get_bundled_whats_new(OPENDM_VERSION_STR);
    if (raw.empty()) {
        raw = "No release notes are bundled for OpenDM " + std::string(OPENDM_VERSION_STR) + ".";
    }
    std::string formatted = UpdateChecker::format_notes_plain_text(raw);
    GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(ctx->text_view));
    gtk_text_buffer_set_text(buf, formatted.c_str(), -1);
    gtk_button_set_label(GTK_BUTTON(ctx->btn_toggle),
                         ctx->showing_full ? "This Version Only" : "Full Changelog");
}

} // namespace

void WhatsNewDialog::show(GtkWindow* parent, bool full_history) {
    auto* ctx = new WhatsNewCtx();
    ctx->showing_full = full_history;

    ctx->dialog = gtk_window_new();
    std::string title = "What's New in OpenDM " + std::string(OPENDM_VERSION_STR);
    gtk_window_set_title(GTK_WINDOW(ctx->dialog), title.c_str());
    gtk_window_set_modal(GTK_WINDOW(ctx->dialog), TRUE);
    if (parent) {
        gtk_window_set_transient_for(GTK_WINDOW(ctx->dialog), parent);
    }
    gtk_window_set_default_size(GTK_WINDOW(ctx->dialog), 580, 440);

    g_signal_connect_swapped(ctx->dialog, "destroy", G_CALLBACK(+[](WhatsNewCtx* c) {
        delete c;
    }), ctx);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(root, 18);
    gtk_widget_set_margin_end(root, 18);
    gtk_widget_set_margin_top(root, 16);
    gtk_widget_set_margin_bottom(root, 16);
    gtk_window_set_child(GTK_WINDOW(ctx->dialog), root);

    GtkWidget* lbl_title = gtk_label_new(title.c_str());
    gtk_widget_add_css_class(lbl_title, "title-3");
    gtk_label_set_xalign(GTK_LABEL(lbl_title), 0.0f);
    gtk_box_append(GTK_BOX(root), lbl_title);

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
    ctx->btn_toggle = gtk_button_new_with_label("Full Changelog");
    gtk_box_append(GTK_BOX(btn_row), ctx->btn_toggle);

    GtkWidget* btn_releases = gtk_button_new_with_label("GitHub Releases");
    gtk_box_append(GTK_BOX(btn_row), btn_releases);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(btn_row), spacer);

    GtkWidget* btn_close = gtk_button_new_with_label("Close");
    gtk_widget_add_css_class(btn_close, "suggested-action");
    gtk_box_append(GTK_BOX(btn_row), btn_close);
    gtk_box_append(GTK_BOX(root), btn_row);

    g_signal_connect_swapped(ctx->btn_toggle, "clicked", G_CALLBACK(+[](WhatsNewCtx* c) {
        c->showing_full = !c->showing_full;
        refresh_text(c);
    }), ctx);

    g_signal_connect(btn_releases, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
        g_app_info_launch_default_for_uri(OPENDM_RELEASES_URL, nullptr, nullptr);
    }), nullptr);

    g_signal_connect_swapped(btn_close, "clicked", G_CALLBACK(+[](WhatsNewCtx* c) {
        gtk_window_destroy(GTK_WINDOW(c->dialog));
    }), ctx);

    refresh_text(ctx);
    gtk_window_present(GTK_WINDOW(ctx->dialog));
}

} // namespace opendm
