#include "win32_youtube_playlist_dialog.hpp"
#include "win32_dialogs_common.hpp"
#include "dpi_helper.hpp"
#include "../core/download_queue.hpp"
#include "../core/win32_unicode.hpp"
#include <commctrl.h>
#include <shlobj.h>

namespace opendm {
namespace win32 {

namespace {

constexpr int IDC_PL_LIST      = 1101;
constexpr int IDC_PL_SEL_ALL   = 1102;
constexpr int IDC_PL_SEL_NONE  = 1103;
constexpr int IDC_PL_QUALITY   = 1104;
constexpr int IDC_PL_DIR_EDIT  = 1105;
constexpr int IDC_PL_BROWSE    = 1106;
constexpr int IDC_PL_SUBFOLDER = 1107;
constexpr int IDC_PL_PREFIX    = 1108;
constexpr int IDC_PL_ADD_QUEUE = 1109;

struct PlaylistDialogState {
    HWND hwnd{nullptr};
    HWND hListView{nullptr};
    HWND hLblSummary{nullptr};
    HWND hComboQuality{nullptr};
    HWND hEditDir{nullptr};
    HWND hChkSubfolder{nullptr};
    HWND hChkPrefix{nullptr};
    HWND hBtnStart{nullptr};
    HWND hBtnQueue{nullptr};

    HFONT hFont{nullptr};
    HFONT hFontBold{nullptr};
    HFONT hFontTitle{nullptr};

    YouTubePlaylistInfo info;
    std::vector<bool> checked;
    YoutubePlaylistResult result;
    bool updating_list{false};
    bool path_manually_edited{false};
    bool done{false};
};

std::string default_category_dir(bool is_audio) {
    std::string base = QueueManager::instance().get_default_save_dir();
    if (base.empty()) base = sys::get_downloads_dir_utf8();
    return sys::path_to_utf8(sys::path_from_utf8(base) / (is_audio ? "Music" : "Video"));
}

void update_selected_summary(PlaylistDialogState* state) {
    if (!state || !state->hLblSummary) return;
    size_t playable = 0;
    size_t chosen = 0;
    for (size_t i = 0; i < state->info.items.size(); ++i) {
        if (state->info.items[i].is_playable) {
            playable++;
            if (i < state->checked.size() && state->checked[i]) {
                chosen++;
            }
        }
    }
    std::string msg = "Author: " + (state->info.author.empty() ? "YouTube" : state->info.author) +
                      "   |   Videos: " + std::to_string(state->info.items.size()) +
                      "   |   Selected: " + std::to_string(chosen) + " / " + std::to_string(playable);
    if (state->info.truncated) {
        msg += " (capped)";
    }
    SetWindowTextW(state->hLblSummary, sys::utf8_to_wide(msg).c_str());
    if (state->hBtnStart) {
        EnableWindow(state->hBtnStart, chosen > 0 ? TRUE : FALSE);
    }
    if (state->hBtnQueue) {
        EnableWindow(state->hBtnQueue, chosen > 0 ? TRUE : FALSE);
    }
}

void set_all_checks(PlaylistDialogState* state, bool check) {
    if (!state || !state->hListView) return;
    state->updating_list = true;
    for (size_t i = 0; i < state->info.items.size(); ++i) {
        bool val = check && state->info.items[i].is_playable;
        state->checked[i] = val;
        ListView_SetCheckState(state->hListView, static_cast<int>(i), val ? TRUE : FALSE);
    }
    state->updating_list = false;
    update_selected_summary(state);
}

void commit_result(PlaylistDialogState* state, bool add_only) {
    state->result.accepted = true;
    state->result.add_only = add_only;
    state->result.selected_items.clear();
    for (size_t i = 0; i < state->info.items.size(); ++i) {
        if (state->info.items[i].is_playable && i < state->checked.size() && state->checked[i]) {
            state->result.selected_items.push_back(state->info.items[i]);
        }
    }
    int q_idx = static_cast<int>(SendMessageW(state->hComboQuality, CB_GETCURSEL, 0, 0));
    if (q_idx >= 0 && q_idx <= static_cast<int>(YouTubeQualityPreset::AUDIO_BEST_M4A)) {
        state->result.quality = static_cast<YouTubeQualityPreset>(q_idx);
    } else {
        state->result.quality = YouTubeQualityPreset::BEST_AVAILABLE;
    }
    state->result.destination_dir = get_window_text_utf8(state->hEditDir);
    state->result.create_subfolder = (SendMessageW(state->hChkSubfolder, BM_GETCHECK, 0, 0) == BST_CHECKED);
    state->result.prefix_index = (SendMessageW(state->hChkPrefix, BM_GETCHECK, 0, 0) == BST_CHECKED);
}

LRESULT CALLBACK YtPlaylistWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<PlaylistDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            state = reinterpret_cast<PlaylistDialogState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            state->hwnd = hwnd;
            return 0;
        }
        case WM_NOTIFY: {
            auto* nmhdr = reinterpret_cast<NMHDR*>(lParam);
            if (state && !state->updating_list && nmhdr &&
                nmhdr->idFrom == IDC_PL_LIST && nmhdr->code == LVN_ITEMCHANGED) {
                auto* pnmv = reinterpret_cast<NMLISTVIEW*>(lParam);
                if (pnmv && (pnmv->uChanged & LVIF_STATE) &&
                    ((pnmv->uNewState ^ pnmv->uOldState) & LVIS_STATEIMAGEMASK)) {
                    int row = pnmv->iItem;
                    if (row >= 0 && row < static_cast<int>(state->info.items.size())) {
                        bool now_checked = (((pnmv->uNewState & LVIS_STATEIMAGEMASK) >> 12) == 2);
                        if (!state->info.items[row].is_playable && now_checked) {
                            state->updating_list = true;
                            ListView_SetCheckState(state->hListView, row, FALSE);
                            state->updating_list = false;
                            state->checked[row] = false;
                        } else {
                            state->checked[row] = now_checked;
                        }
                        update_selected_summary(state);
                    }
                }
                return 0;
            }
            break;
        }
        case WM_COMMAND: {
            if (!state) break;
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDC_PL_SEL_ALL) {
                set_all_checks(state, true);
                return 0;
            }
            if (id == IDC_PL_SEL_NONE) {
                set_all_checks(state, false);
                return 0;
            }
            if (id == IDC_PL_DIR_EDIT && code == EN_CHANGE && !state->updating_list) {
                state->path_manually_edited = true;
                return 0;
            }
            if (id == IDC_PL_QUALITY && code == CBN_SELCHANGE) {
                int q_idx = static_cast<int>(SendMessageW(state->hComboQuality, CB_GETCURSEL, 0, 0));
                if (!state->path_manually_edited) {
                    bool is_aud = (q_idx == static_cast<int>(YouTubeQualityPreset::AUDIO_BEST_M4A));
                    state->updating_list = true;
                    SetWindowTextW(state->hEditDir, sys::utf8_to_wide(default_category_dir(is_aud)).c_str());
                    state->updating_list = false;
                }
                return 0;
            }
            if (id == IDC_PL_BROWSE) {
                BROWSEINFOW bi = {};
                bi.hwndOwner = hwnd;
                bi.lpszTitle = L"Select Destination Folder for Playlist";
                bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
                PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
                if (pidl) {
                    wchar_t path_buf[MAX_PATH] = {};
                    if (SHGetPathFromIDListW(pidl, path_buf)) {
                        state->path_manually_edited = true;
                        SetWindowTextW(state->hEditDir, path_buf);
                    }
                    CoTaskMemFree(pidl);
                }
                return 0;
            }
            if (id == IDOK || id == IDC_PL_ADD_QUEUE) {
                commit_result(state, id == IDC_PL_ADD_QUEUE);
                if (state->result.selected_items.empty()) {
                    MessageBoxW(hwnd, L"Please select at least one playable video.", L"No Videos Selected", MB_OK | MB_ICONINFORMATION);
                    state->result.accepted = false;
                    return 0;
                }
                state->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDCANCEL) {
                state->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_CLOSE: {
            if (state) state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

YoutubePlaylistResult Win32YoutubePlaylistDialog::show(HWND parent, const YouTubePlaylistInfo& info) {
    PlaylistDialogState state;
    state.info = info;
    state.checked.resize(info.items.size(), false);
    for (size_t i = 0; i < info.items.size(); ++i) {
        state.checked[i] = info.items[i].is_playable;
    }

    UINT dpi = DpiHelper::get_dpi(parent);
    state.hFont = DpiHelper::create_font(9, FW_NORMAL, false, dpi);
    state.hFontBold = DpiHelper::create_font(9, FW_SEMIBOLD, false, dpi);
    state.hFontTitle = DpiHelper::create_font(11, FW_BOLD, false, dpi);

    static bool s_registered = false;
    const wchar_t* className = L"OpenDM_YtPlaylistDialog";
    if (!s_registered) {
        WNDCLASSEXW wc = {sizeof(WNDCLASSEXW)};
        wc.lpfnWndProc = YtPlaylistWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = className;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        s_registered = true;
    }

    int dlg_w = DpiHelper::scale(680, dpi);
    int dlg_h = DpiHelper::scale(520, dpi);

    int x = 0, y = 0;
    compute_centered_pos(parent, dlg_w, dlg_h, x, y);

    DWORD ex_style = WS_EX_DLGMODALFRAME | (parent ? 0 : (WS_EX_TOPMOST | WS_EX_APPWINDOW));
    HWND hwnd = CreateWindowExW(
        ex_style,
        className, L"YouTube Playlist Download",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, dlg_w, dlg_h,
        parent, nullptr, GetModuleHandleW(nullptr), &state
    );

    int margin_x = DpiHelper::scale(16, dpi);
    int cur_y = DpiHelper::scale(14, dpi);
    int content_w = dlg_w - margin_x * 2 - DpiHelper::scale(16, dpi);

    HWND hTitle = CreateWindowExW(0, L"STATIC", sys::utf8_to_wide(info.title).c_str(),
        WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
        margin_x, cur_y, content_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hTitle, WM_SETFONT, (WPARAM)state.hFontTitle, TRUE);
    cur_y += DpiHelper::scale(24, dpi);

    state.hLblSummary = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
        margin_x, cur_y, content_w, DpiHelper::scale(18, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hLblSummary, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    cur_y += DpiHelper::scale(24, dpi);

    int small_btn_w = DpiHelper::scale(95, dpi);
    int small_btn_h = DpiHelper::scale(24, dpi);
    HWND hSelAll = CreateWindowExW(0, L"BUTTON", L"Select All",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        margin_x, cur_y, small_btn_w, small_btn_h,
        hwnd, (HMENU)(INT_PTR)IDC_PL_SEL_ALL, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hSelAll, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    HWND hSelNone = CreateWindowExW(0, L"BUTTON", L"Select None",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        margin_x + small_btn_w + DpiHelper::scale(8, dpi), cur_y, small_btn_w, small_btn_h,
        hwnd, (HMENU)(INT_PTR)IDC_PL_SEL_NONE, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hSelNone, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    cur_y += small_btn_h + DpiHelper::scale(8, dpi);

    int list_h = DpiHelper::scale(235, dpi);
    state.hListView = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_SHOWSELALWAYS | WS_TABSTOP,
        margin_x, cur_y, content_w, list_h,
        hwnd, (HMENU)(INT_PTR)IDC_PL_LIST, GetModuleHandleW(nullptr), nullptr
    );
    SendMessageW(state.hListView, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    ListView_SetExtendedListViewStyle(state.hListView, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);

    LVCOLUMNW lvc = {LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM};
    lvc.cx = DpiHelper::scale(55, dpi);
    lvc.pszText = (LPWSTR)L"#";
    ListView_InsertColumn(state.hListView, 0, &lvc);

    lvc.cx = DpiHelper::scale(350, dpi);
    lvc.pszText = (LPWSTR)L"Title";
    ListView_InsertColumn(state.hListView, 1, &lvc);

    lvc.cx = DpiHelper::scale(75, dpi);
    lvc.pszText = (LPWSTR)L"Duration";
    ListView_InsertColumn(state.hListView, 2, &lvc);

    lvc.cx = DpiHelper::scale(125, dpi);
    lvc.pszText = (LPWSTR)L"Status";
    ListView_InsertColumn(state.hListView, 3, &lvc);

    state.updating_list = true;
    for (size_t i = 0; i < info.items.size(); ++i) {
        const auto& it = info.items[i];
        int num = it.index > 0 ? it.index : static_cast<int>(i + 1);
        std::wstring wnum = std::to_wstring(num);
        std::wstring wtitle = sys::utf8_to_wide(it.title);
        std::wstring wdur = sys::utf8_to_wide(it.duration_seconds > 0 ? YouTubeEngine::format_duration(it.duration_seconds) : "--:--");
        std::wstring wstatus = it.is_playable
            ? L"Ready"
            : sys::utf8_to_wide(it.unplayable_reason.empty() ? "Unavailable" : it.unplayable_reason);

        LVITEMW lvi = {LVIF_TEXT};
        lvi.iItem = static_cast<int>(i);
        lvi.pszText = (LPWSTR)wnum.c_str();
        ListView_InsertItem(state.hListView, &lvi);
        ListView_SetItemText(state.hListView, static_cast<int>(i), 1, (LPWSTR)wtitle.c_str());
        ListView_SetItemText(state.hListView, static_cast<int>(i), 2, (LPWSTR)wdur.c_str());
        ListView_SetItemText(state.hListView, static_cast<int>(i), 3, (LPWSTR)wstatus.c_str());
        ListView_SetCheckState(state.hListView, static_cast<int>(i), it.is_playable ? TRUE : FALSE);
    }
    state.updating_list = false;
    cur_y += list_h + DpiHelper::scale(12, dpi);

    // Quality preset row
    int lbl_w = DpiHelper::scale(75, dpi);
    int row_h = DpiHelper::scale(24, dpi);
    HWND hLblQ = CreateWindowExW(0, L"STATIC", L"Quality:",
        WS_CHILD | WS_VISIBLE, margin_x, cur_y + DpiHelper::scale(3, dpi), lbl_w, DpiHelper::scale(18, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblQ, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    state.hComboQuality = CreateWindowExW(0, L"COMBOBOX", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        margin_x + lbl_w, cur_y, DpiHelper::scale(230, dpi), DpiHelper::scale(180, dpi),
        hwnd, (HMENU)(INT_PTR)IDC_PL_QUALITY, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hComboQuality, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    const wchar_t* presets[] = {
        L"Best Available (<= 2160p)",
        L"2160p (4K)",
        L"1440p (2K)",
        L"1080p HD",
        L"720p HD",
        L"480p",
        L"360p",
        L"Audio Only (M4A)"
    };
    for (const wchar_t* p : presets) {
        SendMessageW(state.hComboQuality, CB_ADDSTRING, 0, (LPARAM)p);
    }
    SendMessageW(state.hComboQuality, CB_SETCURSEL, 0, 0);
    cur_y += row_h + DpiHelper::scale(8, dpi);

    // Save To row
    HWND hLblDir = CreateWindowExW(0, L"STATIC", L"Save To:",
        WS_CHILD | WS_VISIBLE, margin_x, cur_y + DpiHelper::scale(3, dpi), lbl_w, DpiHelper::scale(18, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblDir, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    int browse_w = DpiHelper::scale(82, dpi);
    state.updating_list = true;
    state.hEditDir = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT",
        sys::utf8_to_wide(default_category_dir(false)).c_str(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        margin_x + lbl_w, cur_y, content_w - lbl_w - browse_w - DpiHelper::scale(8, dpi), row_h,
        hwnd, (HMENU)(INT_PTR)IDC_PL_DIR_EDIT, GetModuleHandleW(nullptr), nullptr);
    state.updating_list = false;
    SendMessageW(state.hEditDir, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    HWND hBrowse = CreateWindowExW(0, L"BUTTON", L"Browse...",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        margin_x + content_w - browse_w, cur_y, browse_w, row_h,
        hwnd, (HMENU)(INT_PTR)IDC_PL_BROWSE, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hBrowse, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    cur_y += row_h + DpiHelper::scale(8, dpi);

    // Checkboxes row
    state.hChkSubfolder = CreateWindowExW(0, L"BUTTON", L"Create subfolder for playlist",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        margin_x, cur_y, DpiHelper::scale(220, dpi), DpiHelper::scale(20, dpi),
        hwnd, (HMENU)(INT_PTR)IDC_PL_SUBFOLDER, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkSubfolder, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    SendMessageW(state.hChkSubfolder, BM_SETCHECK, BST_CHECKED, 0);

    state.hChkPrefix = CreateWindowExW(0, L"BUTTON", L"Number files (001 - Title)",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        margin_x + DpiHelper::scale(235, dpi), cur_y, DpiHelper::scale(220, dpi), DpiHelper::scale(20, dpi),
        hwnd, (HMENU)(INT_PTR)IDC_PL_PREFIX, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkPrefix, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    SendMessageW(state.hChkPrefix, BM_SETCHECK, BST_CHECKED, 0);
    cur_y += DpiHelper::scale(28, dpi);

    // Action buttons
    int btn_w = DpiHelper::scale(130, dpi);
    int btn_h = DpiHelper::scale(28, dpi);
    state.hBtnStart = CreateWindowExW(0, L"BUTTON", L"Start Download",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        margin_x, cur_y, btn_w, btn_h,
        hwnd, (HMENU)IDOK, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnStart, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    state.hBtnQueue = CreateWindowExW(0, L"BUTTON", L"Add to Queue",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        margin_x + btn_w + DpiHelper::scale(8, dpi), cur_y, btn_w, btn_h,
        hwnd, (HMENU)(INT_PTR)IDC_PL_ADD_QUEUE, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnQueue, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    int cancel_w = DpiHelper::scale(90, dpi);
    HWND hBtnCancel = CreateWindowExW(0, L"BUTTON", L"Cancel",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        margin_x + content_w - cancel_w, cur_y, cancel_w, btn_h,
        hwnd, (HMENU)IDCANCEL, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hBtnCancel, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    update_selected_summary(&state);
    SetFocus(state.hBtnStart);

    bring_popup_to_foreground(hwnd, parent == nullptr);
    run_modal_loop(hwnd, parent, state.done);

    if (state.hFont) DeleteObject(state.hFont);
    if (state.hFontBold) DeleteObject(state.hFontBold);
    if (state.hFontTitle) DeleteObject(state.hFontTitle);

    return state.result;
}

} // namespace win32
} // namespace opendm
