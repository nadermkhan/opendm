#pragma once

#include <windows.h>
#include <commctrl.h>
#ifdef ERROR
#undef ERROR
#endif
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace opendm {
namespace win32 {

struct CompletedDownloadItem {
    std::string session_id;
    std::string filepath;
    uint64_t file_size{0};
};

// Single-instance, modeless completion dialog that shows a compact view for
// one completed download and automatically consolidates additional completed
// downloads into an in-place list without opening duplicate or per-file popups.
class Win32DownloadCompleteDialog {
public:
    Win32DownloadCompleteDialog() = default;
    ~Win32DownloadCompleteDialog();

    Win32DownloadCompleteDialog(const Win32DownloadCompleteDialog&) = delete;
    Win32DownloadCompleteDialog& operator=(const Win32DownloadCompleteDialog&) = delete;

    // Adds a completed download to this dialog, creating/presenting it if closed
    // or updating it in-place if already open (deduplicated by session_id/filepath).
    void add_completed_item(HWND owner, const CompletedDownloadItem& item);

    bool is_open() const { return hwnd_ != nullptr && IsWindow(hwnd_) != FALSE; }
    HWND get_hwnd() const { return hwnd_; }
    size_t item_count() const { return items_.size(); }

    void close();

    // Convenience modal helper when no Win32MainWindow owns completions.
    static void show(HWND parent, const std::string& filepath, uint64_t file_size);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool ensure_created(HWND owner);
    void create_controls();
    void relayout_and_refresh(bool initial_show);
    void sync_list_items();
    int get_or_add_small_icon(const std::string& filepath);
    int get_target_item_index() const;
    std::string item_key_at(int index) const;
    void start_open_cooldown(const std::string& item_key);
    void end_open_cooldown();
    void open_item(int index);
    void open_folder(int index);
    void persist_dont_show_if_checked();
    void handle_close_action();
    void cleanup_resources();

    HWND hwnd_{nullptr};
    HWND effective_owner_{nullptr};

    HWND hIcon_{nullptr};
    HWND hLblName_{nullptr};
    HWND hLblSize_{nullptr};
    HWND hLblPath_{nullptr};

    HWND hLblSummaryTitle_{nullptr};
    HWND hLblSummarySub_{nullptr};
    HWND hList_{nullptr};

    HWND hChkDontShow_{nullptr};
    HWND hBtnOpen_{nullptr};
    HWND hBtnFolder_{nullptr};
    HWND hBtnClose_{nullptr};

    HFONT hFont_{nullptr};
    HFONT hFontBold_{nullptr};
    HICON hFileIcon_{nullptr};
    HIMAGELIST himlSmall_{nullptr};
    std::map<std::string, int> ext_icon_map_;

    UINT dpi_{96};
    bool is_multi_mode_{false};
    bool open_cooldown_active_{false};
    std::string last_opened_key_;
    std::vector<CompletedDownloadItem> items_;
};

} // namespace win32
} // namespace opendm
