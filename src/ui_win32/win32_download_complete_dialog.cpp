#include "win32_download_complete_dialog.hpp"
#include "win32_dialogs_common.hpp"
#include "dpi_helper.hpp"
#include "win32_assets.hpp"
#include "resource.h"
#include "../core/download_queue.hpp"
#include "../core/win32_unicode.hpp"
#include <commctrl.h>
#include <shellapi.h>
#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;

namespace opendm {
namespace win32 {

namespace {

constexpr int IDC_COMPLETE_OPEN      = 401;
constexpr int IDC_COMPLETE_FOLDER    = 402;
constexpr int IDC_COMPLETE_CLOSE     = 403;
constexpr int IDC_COMPLETE_DONT_SHOW = 404;
constexpr int IDC_COMPLETE_LIST      = 405;
constexpr UINT_PTR TIMER_ID_OPEN_COOLDOWN = 1;
constexpr UINT OPEN_COOLDOWN_MS           = 1200;

inline std::wstring utf8_to_wide(const std::string& str) { return sys::utf8_to_wide(str); }
inline std::string wide_to_utf8(const std::wstring& wstr) { return sys::wide_to_utf8(wstr); }

std::string format_size(uint64_t bytes) {
    return (bytes == 0) ? "0 Bytes" : sys::format_bytes(static_cast<int64_t>(bytes));
}

std::string lowercase_ext(const std::string& filepath) {
    std::string ext = sys::path_to_utf8(sys::path_from_utf8(filepath).extension());
    return sys::ascii_tolower(ext);
}

void compute_window_size_for_client(HWND hwnd, int client_w, int client_h, int& out_win_w, int& out_win_h) {
    DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
    DWORD ex_style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
    RECT rc{0, 0, client_w, client_h};
    if (AdjustWindowRectEx(&rc, style, FALSE, ex_style)) {
        out_win_w = rc.right - rc.left;
        out_win_h = rc.bottom - rc.top;
    } else {
        out_win_w = client_w + 16;
        out_win_h = client_h + 39;
    }
}

void clamp_rect_to_work_area(HWND anchor, int win_w, int win_h, int& io_x, int& io_y) {
    HMONITOR hMon = (anchor && IsWindow(anchor))
        ? MonitorFromWindow(anchor, MONITOR_DEFAULTTONEAREST)
        : MonitorFromPoint(POINT{io_x + win_w / 2, io_y + win_h / 2}, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    RECT rcWork{};
    if (GetMonitorInfoW(hMon, &mi)) {
        rcWork = mi.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &rcWork, 0);
    }
    if (io_x + win_w > rcWork.right) io_x = rcWork.right - win_w;
    if (io_y + win_h > rcWork.bottom) io_y = rcWork.bottom - win_h;
    if (io_x < rcWork.left) io_x = rcWork.left;
    if (io_y < rcWork.top) io_y = rcWork.top;
}

} // namespace

Win32DownloadCompleteDialog::~Win32DownloadCompleteDialog() {
    close();
    cleanup_resources();
}

void Win32DownloadCompleteDialog::cleanup_resources() {
    if (hFont_) {
        DeleteObject(hFont_);
        hFont_ = nullptr;
    }
    if (hFontBold_) {
        DeleteObject(hFontBold_);
        hFontBold_ = nullptr;
    }
    if (hFileIcon_) {
        DestroyIcon(hFileIcon_);
        hFileIcon_ = nullptr;
    }
    if (himlSmall_) {
        ImageList_Destroy(himlSmall_);
        himlSmall_ = nullptr;
    }
    ext_icon_map_.clear();
}

void Win32DownloadCompleteDialog::close() {
    if (hwnd_ && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
}

void Win32DownloadCompleteDialog::add_completed_item(HWND owner, const CompletedDownloadItem& item) {
    if (item.filepath.empty() && item.session_id.empty()) return;

    // Deduplicate against items currently shown in the open dialog
    for (auto& existing : items_) {
        bool same = !item.session_id.empty()
            ? (existing.session_id == item.session_id)
            : (existing.filepath == item.filepath);
        if (same) {
            existing.filepath = item.filepath;
            existing.file_size = item.file_size;
            if (is_open()) {
                relayout_and_refresh(false);
            }
            return;
        }
    }

    const bool was_open = is_open();
    items_.push_back(item);

    if (!was_open) {
        if (!ensure_created(owner)) {
            items_.clear();
            return;
        }
        relayout_and_refresh(true);
        ShowWindow(hwnd_, SW_SHOWNORMAL);
        UpdateWindow(hwnd_);
        bring_popup_to_foreground(hwnd_, false);
        if (hBtnOpen_ && IsWindow(hBtnOpen_)) {
            SetFocus(hBtnOpen_);
        }
    } else {
        relayout_and_refresh(false);
    }
}

bool Win32DownloadCompleteDialog::ensure_created(HWND owner) {
    if (is_open()) return true;

    cleanup_resources();
    is_multi_mode_ = false;

    effective_owner_ = (owner && IsWindow(owner) && IsWindowVisible(owner) && !IsIconic(owner))
        ? owner
        : nullptr;

    dpi_ = DpiHelper::get_dpi(effective_owner_);
    hFont_ = DpiHelper::create_font(9, FW_NORMAL, false, dpi_);
    hFontBold_ = DpiHelper::create_font(9, FW_SEMIBOLD, false, dpi_);

    int small_sz = std::max(16, DpiHelper::scale(16, dpi_));
    himlSmall_ = ImageList_Create(small_sz, small_sz, ILC_COLOR32 | ILC_MASK, 8, 8);

    static bool s_registered = false;
    const wchar_t* className = L"OpenDM_CompleteDialog";
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!s_registered) {
        WNDCLASSEXW wc = {sizeof(WNDCLASSEXW)};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = hInst;
        wc.hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = className;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        s_registered = true;
    }

    DWORD ex_style = WS_EX_DLGMODALFRAME | (effective_owner_ ? 0 : WS_EX_APPWINDOW);
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;

    hwnd_ = CreateWindowExW(
        ex_style,
        className,
        L"Download complete",
        style,
        0, 0, DpiHelper::scale(480, dpi_), DpiHelper::scale(215, dpi_),
        effective_owner_, nullptr, hInst, this
    );
    if (!hwnd_) {
        cleanup_resources();
        return false;
    }

    create_controls();
    return true;
}

void Win32DownloadCompleteDialog::create_controls() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);

    hIcon_ = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | WS_VISIBLE | SS_ICON,
        0, 0, 32, 32,
        hwnd_, nullptr, hInst, nullptr);

    // Single-item labels
    hLblName_ = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | SS_NOPREFIX | SS_ENDELLIPSIS,
        0, 0, 100, 20,
        hwnd_, nullptr, hInst, nullptr);
    SendMessageW(hLblName_, WM_SETFONT, (WPARAM)hFontBold_, TRUE);

    hLblSize_ = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | SS_NOPREFIX,
        0, 0, 100, 20,
        hwnd_, nullptr, hInst, nullptr);
    SendMessageW(hLblSize_, WM_SETFONT, (WPARAM)hFont_, TRUE);

    hLblPath_ = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | SS_NOPREFIX | SS_PATHELLIPSIS,
        0, 0, 100, 20,
        hwnd_, nullptr, hInst, nullptr);
    SendMessageW(hLblPath_, WM_SETFONT, (WPARAM)hFont_, TRUE);

    // Multi-item summary header & ListView
    hLblSummaryTitle_ = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | SS_NOPREFIX,
        0, 0, 100, 20,
        hwnd_, nullptr, hInst, nullptr);
    SendMessageW(hLblSummaryTitle_, WM_SETFONT, (WPARAM)hFontBold_, TRUE);

    hLblSummarySub_ = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | SS_NOPREFIX,
        0, 0, 100, 20,
        hwnd_, nullptr, hInst, nullptr);
    SendMessageW(hLblSummarySub_, WM_SETFONT, (WPARAM)hFont_, TRUE);

    hList_ = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        0, 0, 100, 100,
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_COMPLETE_LIST)), hInst, nullptr);
    SendMessageW(hList_, WM_SETFONT, (WPARAM)hFont_, TRUE);
    ListView_SetExtendedListViewStyle(hList_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);
    if (himlSmall_) {
        ListView_SetImageList(hList_, himlSmall_, LVSIL_SMALL);
    }

    LVCOLUMNW lvc{};
    lvc.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    lvc.iSubItem = 0;
    lvc.cx = DpiHelper::scale(220, dpi_);
    lvc.pszText = const_cast<LPWSTR>(L"File Name");
    ListView_InsertColumn(hList_, 0, &lvc);

    lvc.iSubItem = 1;
    lvc.cx = DpiHelper::scale(85, dpi_);
    lvc.pszText = const_cast<LPWSTR>(L"Size");
    ListView_InsertColumn(hList_, 1, &lvc);

    lvc.iSubItem = 2;
    lvc.cx = DpiHelper::scale(195, dpi_);
    lvc.pszText = const_cast<LPWSTR>(L"Saved To");
    ListView_InsertColumn(hList_, 2, &lvc);

    // Bottom controls
    hChkDontShow_ = CreateWindowExW(0, L"BUTTON", L"Don't show this dialog again",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        0, 0, 200, 22,
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_COMPLETE_DONT_SHOW)), hInst, nullptr);
    SendMessageW(hChkDontShow_, WM_SETFONT, (WPARAM)hFont_, TRUE);

    hBtnOpen_ = CreateWindowExW(0, L"BUTTON", L"Open",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        0, 0, 100, 26,
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_COMPLETE_OPEN)), hInst, nullptr);
    SendMessageW(hBtnOpen_, WM_SETFONT, (WPARAM)hFont_, TRUE);

    hBtnFolder_ = CreateWindowExW(0, L"BUTTON", L"Open Folder",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        0, 0, 100, 26,
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_COMPLETE_FOLDER)), hInst, nullptr);
    SendMessageW(hBtnFolder_, WM_SETFONT, (WPARAM)hFont_, TRUE);

    hBtnClose_ = CreateWindowExW(0, L"BUTTON", L"Close",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        0, 0, 100, 26,
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_COMPLETE_CLOSE)), hInst, nullptr);
    SendMessageW(hBtnClose_, WM_SETFONT, (WPARAM)hFont_, TRUE);
}

int Win32DownloadCompleteDialog::get_or_add_small_icon(const std::string& filepath) {
    if (!himlSmall_) return -1;
    std::string ext = lowercase_ext(filepath);
    auto it = ext_icon_map_.find(ext);
    if (it != ext_icon_map_.end()) {
        return it->second;
    }
    HICON hIcon = Win32Assets::get_file_type_icon(filepath, true);
    int idx = -1;
    if (hIcon) {
        idx = ImageList_AddIcon(himlSmall_, hIcon);
        DestroyIcon(hIcon);
    }
    ext_icon_map_[ext] = idx;
    return idx;
}

void Win32DownloadCompleteDialog::sync_list_items() {
    if (!hList_ || !IsWindow(hList_)) return;

    int prev_sel = ListView_GetNextItem(hList_, -1, LVNI_SELECTED);
    int cur_count = ListView_GetItemCount(hList_);

    SendMessageW(hList_, WM_SETREDRAW, FALSE, 0);

    for (size_t i = 0; i < items_.size(); ++i) {
        const auto& item = items_[i];
        fs::path p = sys::path_from_utf8(item.filepath);
        std::wstring wname = p.filename().wstring();
        if (wname.empty()) wname = utf8_to_wide(item.filepath);
        std::wstring wsize = utf8_to_wide(format_size(item.file_size));
        std::wstring wdir = p.parent_path().wstring();
        int icon_idx = get_or_add_small_icon(item.filepath);

        if (static_cast<int>(i) >= cur_count) {
            LVITEMW lvi{};
            lvi.mask = LVIF_TEXT | LVIF_IMAGE;
            lvi.iItem = static_cast<int>(i);
            lvi.iSubItem = 0;
            lvi.iImage = icon_idx;
            lvi.pszText = const_cast<LPWSTR>(wname.c_str());
            ListView_InsertItem(hList_, &lvi);
        } else {
            LVITEMW lvi{};
            lvi.mask = LVIF_TEXT | LVIF_IMAGE;
            lvi.iItem = static_cast<int>(i);
            lvi.iSubItem = 0;
            lvi.iImage = icon_idx;
            lvi.pszText = const_cast<LPWSTR>(wname.c_str());
            ListView_SetItem(hList_, &lvi);
        }
        ListView_SetItemText(hList_, static_cast<int>(i), 1, const_cast<LPWSTR>(wsize.c_str()));
        ListView_SetItemText(hList_, static_cast<int>(i), 2, const_cast<LPWSTR>(wdir.c_str()));
    }

    while (ListView_GetItemCount(hList_) > static_cast<int>(items_.size())) {
        ListView_DeleteItem(hList_, ListView_GetItemCount(hList_) - 1);
    }

    if (!items_.empty()) {
        int sel = (prev_sel >= 0 && prev_sel < static_cast<int>(items_.size())) ? prev_sel : 0;
        ListView_SetItemState(hList_, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }

    SendMessageW(hList_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(hList_, nullptr, FALSE);
}

void Win32DownloadCompleteDialog::relayout_and_refresh(bool initial_show) {
    if (!is_open() || items_.empty()) return;

    const bool multi = items_.size() >= 2;
    const bool mode_changed = (multi != is_multi_mode_);
    is_multi_mode_ = multi;

    const int client_w = DpiHelper::scale(multi ? 560 : 468, dpi_);
    const int client_h = DpiHelper::scale(multi ? 330 : 168, dpi_);

    if (initial_show || mode_changed) {
        int win_w = 0, win_h = 0;
        compute_window_size_for_client(hwnd_, client_w, client_h, win_w, win_h);

        int x = 0, y = 0;
        if (initial_show) {
            compute_centered_pos(effective_owner_, win_w, win_h, x, y);
        } else {
            RECT rcCur{};
            GetWindowRect(hwnd_, &rcCur);
            int cx = (rcCur.left + rcCur.right) / 2;
            int cy = (rcCur.top + rcCur.bottom) / 2;
            x = cx - win_w / 2;
            y = cy - win_h / 2;
            clamp_rect_to_work_area(hwnd_, win_w, win_h, x, y);
        }
        SetWindowPos(hwnd_, nullptr, x, y, win_w, win_h, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    const int margin = DpiHelper::scale(18, dpi_);
    const int icon_size = DpiHelper::scale(32, dpi_);
    const int text_x = margin + icon_size + DpiHelper::scale(14, dpi_);
    const int text_w = client_w - text_x - margin;

    SetWindowPos(hIcon_, nullptr, margin, margin, icon_size, icon_size, SWP_NOZORDER | SWP_NOACTIVATE);

    const int chk_h = DpiHelper::scale(20, dpi_);
    const int btn_w = DpiHelper::scale(100, dpi_);
    const int btn_h = DpiHelper::scale(26, dpi_);
    const int btn_gap = DpiHelper::scale(8, dpi_);
    const int btn_y = client_h - margin - btn_h;
    const int chk_y = btn_y - chk_h - DpiHelper::scale(10, dpi_);

    const int total_btns_w = btn_w * 3 + btn_gap * 2;
    const int start_btn_x = (client_w - total_btns_w) / 2;

    SetWindowPos(hChkDontShow_, nullptr, margin, chk_y, client_w - margin * 2, chk_h, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(hBtnOpen_, nullptr, start_btn_x, btn_y, btn_w, btn_h, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(hBtnFolder_, nullptr, start_btn_x + btn_w + btn_gap, btn_y, btn_w, btn_h, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(hBtnClose_, nullptr, start_btn_x + (btn_w + btn_gap) * 2, btn_y, btn_w, btn_h, SWP_NOZORDER | SWP_NOACTIVATE);

    // Update icon from the first (or latest) item
    const std::string& icon_path = items_.front().filepath;
    HICON new_icon = Win32Assets::get_file_type_icon(icon_path, false);
    if (new_icon) {
        if (hFileIcon_) DestroyIcon(hFileIcon_);
        hFileIcon_ = new_icon;
        SendMessageW(hIcon_, STM_SETICON, reinterpret_cast<WPARAM>(hFileIcon_), 0);
    }

    if (!multi) {
        ShowWindow(hLblSummaryTitle_, SW_HIDE);
        ShowWindow(hLblSummarySub_, SW_HIDE);
        ShowWindow(hList_, SW_HIDE);

        ShowWindow(hLblName_, SW_SHOW);
        ShowWindow(hLblSize_, SW_SHOW);
        ShowWindow(hLblPath_, SW_SHOW);

        const int row_h = DpiHelper::scale(20, dpi_);
        SetWindowPos(hLblName_, nullptr, text_x, margin, text_w, row_h, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(hLblSize_, nullptr, text_x, margin + DpiHelper::scale(24, dpi_), text_w, row_h, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(hLblPath_, nullptr, text_x, margin + DpiHelper::scale(46, dpi_), text_w, row_h, SWP_NOZORDER | SWP_NOACTIVATE);

        const auto& item = items_.front();
        fs::path p = sys::path_from_utf8(item.filepath);
        std::wstring wfn = p.filename().wstring();
        if (wfn.empty()) wfn = utf8_to_wide(item.filepath);

        SetWindowTextW(hwnd_, L"Download complete");
        SetWindowTextW(hLblName_, wfn.c_str());
        SetWindowTextW(hLblSize_, utf8_to_wide("Size: " + format_size(item.file_size)).c_str());
        SetWindowTextW(hLblPath_, utf8_to_wide("Saved to: " + wide_to_utf8(p.parent_path().wstring())).c_str());
    } else {
        ShowWindow(hLblName_, SW_HIDE);
        ShowWindow(hLblSize_, SW_HIDE);
        ShowWindow(hLblPath_, SW_HIDE);

        ShowWindow(hLblSummaryTitle_, SW_SHOW);
        ShowWindow(hLblSummarySub_, SW_SHOW);
        ShowWindow(hList_, SW_SHOW);

        const int row_h = DpiHelper::scale(20, dpi_);
        SetWindowPos(hLblSummaryTitle_, nullptr, text_x, margin, text_w, row_h, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(hLblSummarySub_, nullptr, text_x, margin + DpiHelper::scale(22, dpi_), text_w, row_h, SWP_NOZORDER | SWP_NOACTIVATE);

        const int list_y = margin + icon_size + DpiHelper::scale(16, dpi_);
        const int list_w = client_w - margin * 2;
        const int list_h = std::max(DpiHelper::scale(90, dpi_), chk_y - list_y - DpiHelper::scale(10, dpi_));
        SetWindowPos(hList_, nullptr, margin, list_y, list_w, list_h, SWP_NOZORDER | SWP_NOACTIVATE);

        int col0 = DpiHelper::scale(220, dpi_);
        int col1 = DpiHelper::scale(85, dpi_);
        int col2 = std::max(DpiHelper::scale(100, dpi_), list_w - col0 - col1 - DpiHelper::scale(24, dpi_));
        ListView_SetColumnWidth(hList_, 0, col0);
        ListView_SetColumnWidth(hList_, 1, col1);
        ListView_SetColumnWidth(hList_, 2, col2);

        uint64_t total_bytes = 0;
        for (const auto& it : items_) {
            total_bytes += it.file_size;
        }

        std::wstring wtitle = std::to_wstring(items_.size()) + L" downloads complete";
        std::wstring wheading = std::to_wstring(items_.size()) + L" downloads completed";
        std::wstring wsub = utf8_to_wide("Total size: " + format_size(total_bytes) + "  -  Select an item to open");

        SetWindowTextW(hwnd_, wtitle.c_str());
        SetWindowTextW(hLblSummaryTitle_, wheading.c_str());
        SetWindowTextW(hLblSummarySub_, wsub.c_str());

        sync_list_items();
    }
}

int Win32DownloadCompleteDialog::get_target_item_index() const {
    if (items_.empty()) return -1;
    if (items_.size() == 1) return 0;
    if (hList_ && IsWindow(hList_)) {
        int sel = ListView_GetNextItem(hList_, -1, LVNI_SELECTED);
        if (sel >= 0 && sel < static_cast<int>(items_.size())) {
            return sel;
        }
    }
    return 0;
}

std::string Win32DownloadCompleteDialog::item_key_at(int index) const {
    if (index < 0 || index >= static_cast<int>(items_.size())) return "";
    const auto& item = items_[static_cast<size_t>(index)];
    return !item.session_id.empty() ? item.session_id : item.filepath;
}

void Win32DownloadCompleteDialog::start_open_cooldown(const std::string& item_key) {
    open_cooldown_active_ = true;
    last_opened_key_ = item_key;
    if (hBtnOpen_ && IsWindow(hBtnOpen_)) {
        SetWindowTextW(hBtnOpen_, L"Opening...");
        EnableWindow(hBtnOpen_, FALSE);
        UpdateWindow(hBtnOpen_);
    }
}

void Win32DownloadCompleteDialog::end_open_cooldown() {
    if (hwnd_ && IsWindow(hwnd_)) {
        KillTimer(hwnd_, TIMER_ID_OPEN_COOLDOWN);
    }
    open_cooldown_active_ = false;
    last_opened_key_.clear();
    if (hBtnOpen_ && IsWindow(hBtnOpen_)) {
        SetWindowTextW(hBtnOpen_, L"Open");
        EnableWindow(hBtnOpen_, TRUE);
    }
}

void Win32DownloadCompleteDialog::open_item(int index) {
    if (index < 0 || index >= static_cast<int>(items_.size())) return;
    std::string key = item_key_at(index);
    if (open_cooldown_active_ && last_opened_key_ == key) {
        return;
    }

    std::wstring wp = utf8_to_wide(items_[static_cast<size_t>(index)].filepath);
    std::error_code ec;
    if (!fs::exists(fs::path(wp), ec)) {
        end_open_cooldown();
        MessageBoxW(hwnd_, L"The downloaded file no longer exists on disk.", L"Open File", MB_OK | MB_ICONWARNING);
        return;
    }

    start_open_cooldown(key);
    INT_PTR res = reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd_, L"open", wp.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (res <= 32) {
        end_open_cooldown();
        MessageBoxW(hwnd_, format_shell_execute_error(res).c_str(), L"Open File", MB_OK | MB_ICONERROR);
        return;
    }

    if (items_.size() <= 1) {
        handle_close_action();
    } else if (hwnd_ && IsWindow(hwnd_)) {
        SetTimer(hwnd_, TIMER_ID_OPEN_COOLDOWN, OPEN_COOLDOWN_MS, nullptr);
    }
}

void Win32DownloadCompleteDialog::open_folder(int index) {
    if (index < 0 || index >= static_cast<int>(items_.size())) return;
    std::wstring wp = utf8_to_wide(items_[static_cast<size_t>(index)].filepath);
    std::error_code ec;
    if (fs::exists(fs::path(wp), ec)) {
        std::wstring param = L"/select,\"" + wp + L"\"";
        ShellExecuteW(hwnd_, L"open", L"explorer.exe", param.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        std::wstring pdir = fs::path(wp).parent_path().wstring();
        ShellExecuteW(hwnd_, L"open", pdir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    if (items_.size() <= 1) {
        handle_close_action();
    }
}

void Win32DownloadCompleteDialog::persist_dont_show_if_checked() {
    if (hChkDontShow_ && IsWindow(hChkDontShow_)) {
        if (SendMessageW(hChkDontShow_, BM_GETCHECK, 0, 0) == BST_CHECKED) {
            QueueManager::instance().set_show_completion_dialog(false);
            QueueManager::instance().save_to_file();
        }
    }
}

void Win32DownloadCompleteDialog::handle_close_action() {
    persist_dont_show_if_checked();
    close();
}

LRESULT CALLBACK Win32DownloadCompleteDialog::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<Win32DownloadCompleteDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = reinterpret_cast<Win32DownloadCompleteDialog*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            if (self) self->hwnd_ = hwnd;
            return 0;
        }
        case WM_NOTIFY: {
            auto* nmhdr = reinterpret_cast<NMHDR*>(lParam);
            if (self && nmhdr && nmhdr->hwndFrom == self->hList_) {
                if (nmhdr->code == NM_DBLCLK) {
                    auto* nmia = reinterpret_cast<NMITEMACTIVATE*>(lParam);
                    int idx = (nmia && nmia->iItem >= 0) ? nmia->iItem : self->get_target_item_index();
                    self->open_item(idx);
                    return 0;
                }
                if (nmhdr->code == LVN_KEYDOWN) {
                    auto* nmkd = reinterpret_cast<NMLVKEYDOWN*>(lParam);
                    if (nmkd && nmkd->wVKey == VK_RETURN) {
                        self->open_item(self->get_target_item_index());
                        return 0;
                    }
                }
                if (nmhdr->code == LVN_ITEMCHANGED && self->open_cooldown_active_) {
                    auto* nmlv = reinterpret_cast<NMLISTVIEW*>(lParam);
                    if (nmlv && (nmlv->uChanged & LVIF_STATE) &&
                        (nmlv->uNewState & LVIS_SELECTED) && !(nmlv->uOldState & LVIS_SELECTED)) {
                        if (self->item_key_at(nmlv->iItem) != self->last_opened_key_) {
                            self->end_open_cooldown();
                        }
                    }
                }
            }
            break;
        }
        case WM_TIMER: {
            if (self && wParam == TIMER_ID_OPEN_COOLDOWN) {
                self->end_open_cooldown();
                return 0;
            }
            break;
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            if (!self) break;
            if (id == IDOK || id == IDC_COMPLETE_OPEN) {
                self->open_item(self->get_target_item_index());
                return 0;
            }
            if (id == IDC_COMPLETE_FOLDER) {
                self->open_folder(self->get_target_item_index());
                return 0;
            }
            if (id == IDC_COMPLETE_CLOSE || id == IDCANCEL) {
                self->handle_close_action();
                return 0;
            }
            break;
        }
        case WM_CLOSE: {
            if (self) {
                self->handle_close_action();
            } else {
                DestroyWindow(hwnd);
            }
            return 0;
        }
        case WM_DESTROY: {
            KillTimer(hwnd, TIMER_ID_OPEN_COOLDOWN);
            if (self) {
                self->open_cooldown_active_ = false;
                self->last_opened_key_.clear();
                self->hwnd_ = nullptr;
                self->effective_owner_ = nullptr;
                self->hIcon_ = nullptr;
                self->hLblName_ = nullptr;
                self->hLblSize_ = nullptr;
                self->hLblPath_ = nullptr;
                self->hLblSummaryTitle_ = nullptr;
                self->hLblSummarySub_ = nullptr;
                self->hList_ = nullptr;
                self->hChkDontShow_ = nullptr;
                self->hBtnOpen_ = nullptr;
                self->hBtnFolder_ = nullptr;
                self->hBtnClose_ = nullptr;
                self->is_multi_mode_ = false;
                self->items_.clear();
                self->cleanup_resources();
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void Win32DownloadCompleteDialog::show(HWND parent, const std::string& filepath, uint64_t file_size) {
    Win32DownloadCompleteDialog dlg;
    HWND valid_parent = (parent && IsWindow(parent) && parent != GetDesktopWindow()) ? parent : nullptr;
    dlg.add_completed_item(valid_parent, CompletedDownloadItem{"", filepath, file_size});
    if (!dlg.is_open()) return;

    bool done = false;
    HWND dlg_hwnd = dlg.get_hwnd();
    if (valid_parent && IsWindow(valid_parent) && IsWindowVisible(valid_parent) && !IsIconic(valid_parent)) {
        EnableWindow(valid_parent, FALSE);
    } else {
        valid_parent = nullptr;
    }

    MSG msg;
    while (!done && dlg.is_open()) {
        BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
        if (gm == 0) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            done = true;
            break;
        }
        if (gm < 0) {
            done = true;
            break;
        }
        if (!IsWindow(dlg_hwnd) || !IsDialogMessageW(dlg_hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (valid_parent && IsWindow(valid_parent)) {
        EnableWindow(valid_parent, TRUE);
        SetForegroundWindow(valid_parent);
    }
}

} // namespace win32
} // namespace opendm
