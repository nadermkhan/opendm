#include "win32_options_dialog.hpp"
#include "win32_dialogs_common.hpp"
#include "dpi_helper.hpp"
#include "../core/download_queue.hpp"
#include "../core/native_host_setup.hpp"
#include "../core/win32_unicode.hpp"
#include <commctrl.h>
#include <shlobj.h>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;

namespace opendm {
namespace win32 {

namespace {

constexpr const wchar_t* kStartupRunSubkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kStartupValueName = L"OpenDM";

std::wstring get_current_exe_quoted_wide() {
    std::wstring buf(32768, L'\0');
    DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0 || len >= buf.size()) {
        return {};
    }
    buf.resize(len);
    return L"\"" + buf + L"\"";
}

bool is_windows_startup_enabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupRunSubkey, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    LONG rc = RegQueryValueExW(hKey, kStartupValueName, nullptr, &type, nullptr, &size);
    bool enabled = false;
    if (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size >= sizeof(wchar_t)) {
        std::wstring buf(size / sizeof(wchar_t) + 1, L'\0');
        DWORD read_size = size;
        if (RegQueryValueExW(hKey, kStartupValueName, nullptr, &type,
                             reinterpret_cast<LPBYTE>(buf.data()), &read_size) == ERROR_SUCCESS) {
            size_t nul = buf.find(L'\0');
            if (nul != std::wstring::npos) buf.resize(nul);
            enabled = !buf.empty();
        }
    }
    RegCloseKey(hKey);
    return enabled;
}

bool set_windows_startup_enabled(bool enable, std::string& out_err) {
    if (enable) {
        std::wstring cmd = get_current_exe_quoted_wide();
        if (cmd.empty()) {
            out_err = "Could not determine the OpenDM executable path.";
            return false;
        }
        HKEY hKey = nullptr;
        LONG rc = RegCreateKeyExW(
            HKEY_CURRENT_USER,
            kStartupRunSubkey,
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE,
            nullptr,
            &hKey,
            nullptr);
        if (rc != ERROR_SUCCESS) {
            out_err = "Failed to open Windows startup registry key (error " + std::to_string(rc) + ").";
            return false;
        }
        DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        rc = RegSetValueExW(
            hKey,
            kStartupValueName,
            0,
            REG_SZ,
            reinterpret_cast<const BYTE*>(cmd.c_str()),
            bytes);
        RegCloseKey(hKey);
        if (rc != ERROR_SUCCESS) {
            out_err = "Failed to write Windows startup registry entry (error " + std::to_string(rc) + ").";
            return false;
        }
        return true;
    }

    HKEY hKey = nullptr;
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, kStartupRunSubkey, 0, KEY_SET_VALUE, &hKey);
    if (rc == ERROR_FILE_NOT_FOUND) {
        return true;
    }
    if (rc != ERROR_SUCCESS) {
        out_err = "Failed to open Windows startup registry key (error " + std::to_string(rc) + ").";
        return false;
    }
    rc = RegDeleteValueW(hKey, kStartupValueName);
    RegCloseKey(hKey);
    if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND) {
        out_err = "Failed to remove Windows startup registry entry (error " + std::to_string(rc) + ").";
        return false;
    }
    return true;
}

std::string get_default_downloads_dir() {
    std::string configured = QueueManager::instance().get_default_save_dir();
    if (!configured.empty()) return configured;
    return sys::get_downloads_dir_utf8();
}

struct OptionsDialogState {
    HWND hwnd{nullptr};
    HWND hTab{nullptr};
    HWND hBtnOk{nullptr};
    HWND hBtnCancel{nullptr};

    // General tab controls
    HWND hChkStartup{nullptr};
    HWND hChkClipboard{nullptr};
    HWND hChkShowComplete{nullptr};
    HWND hChkSkipStartDialog{nullptr};
    HWND hChkMinimizeToTray{nullptr};
    HWND hChkAutoUpdate{nullptr};
    HWND hChkIncludePrereleases{nullptr};
    HWND hComboFontScale{nullptr};
    HWND hBtnRegisterExt{nullptr};
    HWND hLblExtStatus{nullptr};

    // Connection tab controls
    HWND hComboMaxConns{nullptr};
    HWND hChkSpeedLimit{nullptr};
    HWND hEditSpeedLimit{nullptr};

    // File Types tab controls
    HWND hEditExts{nullptr};

    // Save To tab controls
    HWND hEditSaveDir{nullptr};
    HWND hBtnBrowse{nullptr};
    HWND hChkUseCategoryFolders{nullptr};

    // Scheduler tab controls
    HWND hChkSchedEnabled{nullptr};
    HWND hComboMaxConcurrent{nullptr};
    HWND hChkSchedStart{nullptr};
    HWND hEditStartHour{nullptr};
    HWND hEditStartMin{nullptr};
    HWND hChkSchedStop{nullptr};
    HWND hEditStopHour{nullptr};
    HWND hEditStopMin{nullptr};
    HWND hChkSchedShutdown{nullptr};
    HWND hEditSchedPostCmd{nullptr};

    std::vector<HWND> tab_controls[5];
    int current_tab{0};

    HFONT hFont{nullptr};
    HFONT hFontBold{nullptr};
    bool done{false};
};

void SwitchTab(OptionsDialogState* state, int tab) {
    if (tab < 0 || tab >= 5) tab = 0;
    state->current_tab = tab;
    for (int t = 0; t < 5; ++t) {
        BOOL show = (t == tab);
        for (HWND h : state->tab_controls[t]) {
            ShowWindow(h, show ? SW_SHOW : SW_HIDE);
        }
    }
}

LRESULT CALLBACK OptionsWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    OptionsDialogState* state = reinterpret_cast<OptionsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            state = reinterpret_cast<OptionsDialogState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            state->hwnd = hwnd;
            return 0;
        }
        case WM_NOTIFY: {
            NMHDR* nmhdr = reinterpret_cast<NMHDR*>(lParam);
            if (nmhdr->hwndFrom == state->hTab && nmhdr->code == TCN_SELCHANGE) {
                int sel = TabCtrl_GetCurSel(state->hTab);
                SwitchTab(state, sel);
                return 0;
            }
            break;
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            if (id == 602) { // Register browser native messaging host
                auto res = opendm::register_native_messaging_hosts();
                if (res.ok) {
                    if (state->hLblExtStatus) {
                        SetWindowTextW(state->hLblExtStatus,
                            L"Browser host registered (Chrome, Edge, Brave, Firefox, Opera, Vivaldi).");
                    }
                    std::wstring msg = L"Registered OpenDM browser integration for " +
                                       std::to_wstring(res.registered_targets.size()) +
                                       L" browser targets.\n\nIf you load the unpacked extension locally, its Chromium ID is:\n"
                                       L"ekehfpkieofbbgakjbmefknbbabjpoog";
                    MessageBoxW(hwnd, msg.c_str(), L"OpenDM Browser Integration", MB_OK | MB_ICONINFORMATION);
                } else {
                    if (state->hLblExtStatus) {
                        SetWindowTextW(state->hLblExtStatus, L"Registration failed (opendm-native-host.exe missing).");
                    }
                    std::wstring err = L"Could not register browser extension host:\n\n" +
                                       sys::utf8_to_wide(res.error_message);
                    MessageBoxW(hwnd, err.c_str(), L"OpenDM Browser Integration", MB_OK | MB_ICONWARNING);
                }
                return 0;
            }
            if (id == 603) { // Reset default intercepted file extensions
                std::wstring wdef = sys::utf8_to_wide(QueueManager::default_intercept_extensions());
                SetWindowTextW(state->hEditExts, wdef.c_str());
                return 0;
            }
            if (id == 601) { // Browse save directory
                wchar_t szDir[MAX_PATH] = {0};
                BROWSEINFOW bi = {};
                bi.hwndOwner = hwnd;
                bi.pszDisplayName = szDir;
                bi.lpszTitle = L"Select Default Download Folder";
                bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
                PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
                if (pidl) {
                    if (SHGetPathFromIDListW(pidl, szDir)) {
                        SetWindowTextW(state->hEditSaveDir, szDir);
                    }
                    CoTaskMemFree(pidl);
                }
                return 0;
            }
            if (id == IDOK) {
                // Apply all persisted settings
                if (state->hComboMaxConns) {
                    int sel = static_cast<int>(SendMessageW(state->hComboMaxConns, CB_GETCURSEL, 0, 0));
                    int conns_val[] = {1, 2, 4, 8, 16, 24, 32};
                    if (sel >= 0 && sel < 7) {
                        QueueManager::instance().set_default_max_connections(conns_val[sel]);
                    }
                }
                if (state->hChkSpeedLimit) {
                    bool enable = (SendMessageW(state->hChkSpeedLimit, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    QueueManager::instance().enable_global_speed_limit(enable);
                    wchar_t buf[64] = {0};
                    GetWindowTextW(state->hEditSpeedLimit, buf, 64);
                    int kb = _wtoi(buf);
                    if (kb > 0) {
                        QueueManager::instance().set_global_speed_limit(static_cast<uint64_t>(kb) * 1024);
                    }
                }
                if (state->hEditExts) {
                    std::string exts = get_window_text_utf8(state->hEditExts);
                    QueueManager::instance().set_intercept_extensions(exts);
                }
                if (state->hEditSaveDir) {
                    std::string save_dir = get_window_text_utf8(state->hEditSaveDir);
                    if (!save_dir.empty()) {
                        QueueManager::instance().set_default_save_dir(save_dir);
                    }
                }
                if (state->hChkUseCategoryFolders) {
                    bool use_sub = (SendMessageW(state->hChkUseCategoryFolders, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    QueueManager::instance().set_use_category_subfolders(use_sub);
                }
                if (state->hChkStartup) {
                    bool launch_startup = (SendMessageW(state->hChkStartup, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    std::string startup_err;
                    if (set_windows_startup_enabled(launch_startup, startup_err)) {
                        QueueManager::instance().set_launch_on_startup(launch_startup);
                    } else {
                        std::wstring err = sys::utf8_to_wide(startup_err);
                        MessageBoxW(hwnd, err.c_str(), L"OpenDM Startup Setting", MB_OK | MB_ICONWARNING);
                    }
                }
                if (state->hChkClipboard) {
                    bool monitor_clipboard = (SendMessageW(state->hChkClipboard, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    QueueManager::instance().set_monitor_clipboard(monitor_clipboard);
                }
                if (state->hChkShowComplete) {
                    bool show_complete = (SendMessageW(state->hChkShowComplete, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    QueueManager::instance().set_show_completion_dialog(show_complete);
                }
                if (state->hChkSkipStartDialog) {
                    bool skip_start = (SendMessageW(state->hChkSkipStartDialog, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    QueueManager::instance().set_show_download_start_dialog(!skip_start);
                }
                if (state->hChkMinimizeToTray) {
                    bool min_tray = (SendMessageW(state->hChkMinimizeToTray, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    QueueManager::instance().set_minimize_to_tray(min_tray);
                }
                if (state->hChkAutoUpdate) {
                    bool auto_upd = (SendMessageW(state->hChkAutoUpdate, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    QueueManager::instance().set_check_updates_on_startup(auto_upd);
                }
                if (state->hChkIncludePrereleases) {
                    bool inc_pre = (SendMessageW(state->hChkIncludePrereleases, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    QueueManager::instance().set_include_prereleases(inc_pre);
                }
                if (state->hComboFontScale) {
                    int sel = static_cast<int>(SendMessageW(state->hComboFontScale, CB_GETCURSEL, 0, 0));
                    int scale_vals[] = {100, 115, 130, 145, 160, 175};
                    if (sel >= 0 && sel < 6) {
                        QueueManager::instance().set_ui_font_scale_percent(scale_vals[sel]);
                        DpiHelper::set_font_scale_percent(scale_vals[sel]);
                    }
                }
                if (state->hChkSchedEnabled) {
                    SchedulerConfig cfg = QueueManager::instance().get_main_queue().get_scheduler();
                    cfg.enabled = (SendMessageW(state->hChkSchedEnabled, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    if (state->hChkSchedStart &&
                        SendMessageW(state->hChkSchedStart, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                        wchar_t hb[8] = {0}, mb[8] = {0};
                        GetWindowTextW(state->hEditStartHour, hb, 8);
                        GetWindowTextW(state->hEditStartMin, mb, 8);
                        int hh = _wtoi(hb);
                        int mm = _wtoi(mb);
                        cfg.start_hour = (hh < 0) ? 0 : (hh > 23 ? 23 : hh);
                        cfg.start_minute = (mm < 0) ? 0 : (mm > 59 ? 59 : mm);
                    } else {
                        cfg.start_hour = -1;
                        cfg.start_minute = -1;
                    }
                    if (state->hChkSchedStop &&
                        SendMessageW(state->hChkSchedStop, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                        wchar_t hb[8] = {0}, mb[8] = {0};
                        GetWindowTextW(state->hEditStopHour, hb, 8);
                        GetWindowTextW(state->hEditStopMin, mb, 8);
                        int hh = _wtoi(hb);
                        int mm = _wtoi(mb);
                        cfg.stop_hour = (hh < 0) ? 0 : (hh > 23 ? 23 : hh);
                        cfg.stop_minute = (mm < 0) ? 0 : (mm > 59 ? 59 : mm);
                    } else {
                        cfg.stop_hour = -1;
                        cfg.stop_minute = -1;
                    }
                    if (state->hChkSchedShutdown) {
                        cfg.shutdown_on_completion =
                            (SendMessageW(state->hChkSchedShutdown, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    }
                    if (state->hEditSchedPostCmd) {
                        cfg.post_download_command = get_window_text_utf8(state->hEditSchedPostCmd);
                    }
                    QueueManager::instance().get_main_queue().set_scheduler(cfg);
                }
                if (state->hComboMaxConcurrent) {
                    int sel = static_cast<int>(SendMessageW(state->hComboMaxConcurrent, CB_GETCURSEL, 0, 0));
                    if (sel >= 0 && sel < 10) {
                        QueueManager::instance().get_main_queue().set_max_concurrent(static_cast<size_t>(sel + 1));
                    }
                }
                QueueManager::instance().save_to_file();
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
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void Win32OptionsDialog::show(HWND parent, int initial_tab) {
    OptionsDialogState state;
    UINT dpi = DpiHelper::get_dpi(parent);

    state.hFont = DpiHelper::create_font(9, FW_NORMAL, false, dpi);
    state.hFontBold = DpiHelper::create_font(9, FW_SEMIBOLD, false, dpi);

    static bool s_registered = false;
    const wchar_t* className = L"OpenDM_OptionsDialog";
    if (!s_registered) {
        WNDCLASSEXW wc = {sizeof(WNDCLASSEXW)};
        wc.lpfnWndProc = OptionsWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = className;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        s_registered = true;
    }

    int dlg_w = DpiHelper::scale(520, dpi);
    int dlg_h = DpiHelper::scale(456, dpi);

    int x = 0, y = 0;
    compute_centered_pos(parent, dlg_w, dlg_h, x, y);

    HWND hwnd = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        className, L"Options and Preferences",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, dlg_w, dlg_h,
        parent, nullptr, GetModuleHandleW(nullptr), &state
    );

    int margin_x = DpiHelper::scale(12, dpi);
    int tab_w = dlg_w - margin_x * 2 - DpiHelper::scale(16, dpi);
    int tab_h = DpiHelper::scale(346, dpi);

    state.hTab = CreateWindowExW(
        0, WC_TABCONTROLW, L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        margin_x, DpiHelper::scale(10, dpi), tab_w, tab_h,
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr
    );
    SendMessageW(state.hTab, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    TCITEMW tie = {TCIF_TEXT};
    tie.pszText = (LPWSTR)L"General";
    TabCtrl_InsertItem(state.hTab, 0, &tie);
    tie.pszText = (LPWSTR)L"Connection";
    TabCtrl_InsertItem(state.hTab, 1, &tie);
    tie.pszText = (LPWSTR)L"File Types";
    TabCtrl_InsertItem(state.hTab, 2, &tie);
    tie.pszText = (LPWSTR)L"Save To";
    TabCtrl_InsertItem(state.hTab, 3, &tie);
    tie.pszText = (LPWSTR)L"Scheduler";
    TabCtrl_InsertItem(state.hTab, 4, &tie);

    int page_x = margin_x + DpiHelper::scale(16, dpi);
    int page_y = DpiHelper::scale(45, dpi);
    int page_w = tab_w - DpiHelper::scale(32, dpi);

    // Tab 0: General
    state.hChkStartup = CreateWindowExW(0, L"BUTTON", L"Launch OpenDM on Windows startup",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y, page_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkStartup, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (is_windows_startup_enabled()) {
        SendMessageW(state.hChkStartup, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[0].push_back(state.hChkStartup);

    state.hChkClipboard = CreateWindowExW(0, L"BUTTON", L"Automatically monitor clipboard for downloadable URLs",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y + DpiHelper::scale(28, dpi), page_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkClipboard, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (QueueManager::instance().is_monitor_clipboard()) {
        SendMessageW(state.hChkClipboard, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[0].push_back(state.hChkClipboard);

    state.hChkShowComplete = CreateWindowExW(0, L"BUTTON", L"Show \"Download complete\" dialog",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y + DpiHelper::scale(56, dpi), page_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkShowComplete, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (QueueManager::instance().is_show_completion_dialog()) {
        SendMessageW(state.hChkShowComplete, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[0].push_back(state.hChkShowComplete);

    state.hChkSkipStartDialog = CreateWindowExW(0, L"BUTTON", L"Don't show download start dialog (auto-start downloads)",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y + DpiHelper::scale(84, dpi), page_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkSkipStartDialog, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (!QueueManager::instance().is_show_download_start_dialog()) {
        SendMessageW(state.hChkSkipStartDialog, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[0].push_back(state.hChkSkipStartDialog);

    state.hChkMinimizeToTray = CreateWindowExW(0, L"BUTTON", L"Minimize to system tray instead of closing window",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y + DpiHelper::scale(112, dpi), page_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkMinimizeToTray, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (QueueManager::instance().is_minimize_to_tray()) {
        SendMessageW(state.hChkMinimizeToTray, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[0].push_back(state.hChkMinimizeToTray);

    HWND hLblFontScale = CreateWindowExW(0, L"STATIC", L"UI Font Size:",
        WS_CHILD, page_x, page_y + DpiHelper::scale(144, dpi), DpiHelper::scale(110, dpi), DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblFontScale, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[0].push_back(hLblFontScale);

    state.hComboFontScale = CreateWindowExW(0, L"COMBOBOX", L"",
        WS_CHILD | CBS_DROPDOWNLIST | WS_TABSTOP,
        page_x + DpiHelper::scale(115, dpi), page_y + DpiHelper::scale(141, dpi),
        DpiHelper::scale(220, dpi), DpiHelper::scale(160, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hComboFontScale, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    const wchar_t* scale_opts[] = {
        L"100% (Compact)",
        L"115% (Comfortable - Default)",
        L"130% (Large)",
        L"145% (Extra Large)",
        L"160% (Huge)",
        L"175% (Maximum)",
        nullptr
    };
    const int scale_vals[] = {100, 115, 130, 145, 160, 175};
    int cur_scale_pct = QueueManager::instance().get_ui_font_scale_percent();
    int scale_sel = 1;
    int best_scale_diff = 1000;
    for (int i = 0; scale_opts[i]; ++i) {
        SendMessageW(state.hComboFontScale, CB_ADDSTRING, 0, (LPARAM)scale_opts[i]);
        int d = (cur_scale_pct > scale_vals[i]) ? (cur_scale_pct - scale_vals[i]) : (scale_vals[i] - cur_scale_pct);
        if (d < best_scale_diff) {
            best_scale_diff = d;
            scale_sel = i;
        }
    }
    SendMessageW(state.hComboFontScale, CB_SETCURSEL, scale_sel, 0);
    state.tab_controls[0].push_back(state.hComboFontScale);

    state.hBtnRegisterExt = CreateWindowExW(0, L"BUTTON", L"Register Browser Extension Host",
        WS_CHILD | BS_PUSHBUTTON | WS_TABSTOP, page_x, page_y + DpiHelper::scale(178, dpi),
        DpiHelper::scale(220, dpi), DpiHelper::scale(28, dpi),
        hwnd, (HMENU)602, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnRegisterExt, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[0].push_back(state.hBtnRegisterExt);

    const wchar_t* ext_status = opendm::is_native_host_registered()
        ? L"Status: Registered for Chromium & Firefox browsers."
        : L"Status: Not registered yet. Click above to enable browser integration.";
    state.hLblExtStatus = CreateWindowExW(0, L"STATIC", ext_status,
        WS_CHILD, page_x, page_y + DpiHelper::scale(214, dpi), page_w, DpiHelper::scale(30, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hLblExtStatus, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[0].push_back(state.hLblExtStatus);

    state.hChkAutoUpdate = CreateWindowExW(0, L"BUTTON", L"Automatically check for updates on startup",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y + DpiHelper::scale(246, dpi),
        page_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkAutoUpdate, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (QueueManager::instance().is_check_updates_on_startup()) {
        SendMessageW(state.hChkAutoUpdate, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[0].push_back(state.hChkAutoUpdate);

    state.hChkIncludePrereleases = CreateWindowExW(0, L"BUTTON", L"Include pre-release versions (beta / RC)",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y + DpiHelper::scale(272, dpi),
        page_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkIncludePrereleases, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (QueueManager::instance().is_include_prereleases()) {
        SendMessageW(state.hChkIncludePrereleases, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[0].push_back(state.hChkIncludePrereleases);

    // Tab 1: Connection
    HWND hLblConns = CreateWindowExW(0, L"STATIC", L"Max concurrent connections per download:",
        WS_CHILD, page_x, page_y, page_w, DpiHelper::scale(20, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblConns, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[1].push_back(hLblConns);

    state.hComboMaxConns = CreateWindowExW(0, L"COMBOBOX", L"",
        WS_CHILD | CBS_DROPDOWNLIST | WS_TABSTOP,
        page_x, page_y + DpiHelper::scale(24, dpi), DpiHelper::scale(120, dpi), DpiHelper::scale(120, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hComboMaxConns, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    const wchar_t* conn_opts[] = {L"1", L"2", L"4", L"8", L"16", L"24", L"32", nullptr};
    int current_max = static_cast<int>(QueueManager::instance().get_default_max_connections());
    int cur_sel = 4; // default 16
    int conns_val[] = {1, 2, 4, 8, 16, 24, 32};
    for (int i = 0; conn_opts[i]; ++i) {
        SendMessageW(state.hComboMaxConns, CB_ADDSTRING, 0, (LPARAM)conn_opts[i]);
        if (conns_val[i] == current_max) cur_sel = i;
    }
    SendMessageW(state.hComboMaxConns, CB_SETCURSEL, cur_sel, 0);
    state.tab_controls[1].push_back(state.hComboMaxConns);

    state.hChkSpeedLimit = CreateWindowExW(0, L"BUTTON", L"Enable global speed limiter (KB/s):",
        WS_CHILD | BS_AUTOCHECKBOX, page_x, page_y + DpiHelper::scale(65, dpi), DpiHelper::scale(240, dpi), DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkSpeedLimit, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (QueueManager::instance().is_global_speed_limit_enabled()) {
        SendMessageW(state.hChkSpeedLimit, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[1].push_back(state.hChkSpeedLimit);

    uint64_t cur_limit_kb = QueueManager::instance().get_global_speed_limit() / 1024;
    std::wstring wlimit = std::to_wstring(cur_limit_kb > 0 ? cur_limit_kb : 1024);
    state.hEditSpeedLimit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", wlimit.c_str(),
        WS_CHILD | ES_NUMBER, page_x + DpiHelper::scale(245, dpi), page_y + DpiHelper::scale(64, dpi), DpiHelper::scale(70, dpi), DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditSpeedLimit, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[1].push_back(state.hEditSpeedLimit);

    // Tab 2: File Types
    HWND hLblExts = CreateWindowExW(0, L"STATIC", L"Automatically intercept downloads for these file extensions:",
        WS_CHILD, page_x, page_y, page_w, DpiHelper::scale(20, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblExts, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[2].push_back(hLblExts);

    std::wstring w_exts = sys::utf8_to_wide(QueueManager::instance().get_intercept_extensions());
    state.hEditExts = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", w_exts.c_str(),
        WS_CHILD | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
        page_x, page_y + DpiHelper::scale(26, dpi), page_w, DpiHelper::scale(120, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditExts, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[2].push_back(state.hEditExts);

    HWND hBtnResetExts = CreateWindowExW(0, L"BUTTON", L"Reset Defaults",
        WS_CHILD | BS_PUSHBUTTON | WS_TABSTOP,
        page_x, page_y + DpiHelper::scale(154, dpi), DpiHelper::scale(120, dpi), DpiHelper::scale(26, dpi),
        hwnd, (HMENU)603, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hBtnResetExts, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[2].push_back(hBtnResetExts);

    // Tab 3: Save To
    HWND hLblSave = CreateWindowExW(0, L"STATIC", L"Default download directory:",
        WS_CHILD, page_x, page_y, page_w, DpiHelper::scale(20, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblSave, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[3].push_back(hLblSave);

    std::string def_dir = get_default_downloads_dir();
    std::wstring wdef_dir = sys::utf8_to_wide(def_dir);
    state.hEditSaveDir = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", wdef_dir.c_str(),
        WS_CHILD | ES_AUTOHSCROLL,
        page_x, page_y + DpiHelper::scale(26, dpi), page_w - DpiHelper::scale(40, dpi), DpiHelper::scale(24, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditSaveDir, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[3].push_back(state.hEditSaveDir);

    state.hBtnBrowse = CreateWindowExW(0, L"BUTTON", L"...",
        WS_CHILD | BS_PUSHBUTTON,
        page_x + page_w - DpiHelper::scale(35, dpi), page_y + DpiHelper::scale(26, dpi), DpiHelper::scale(35, dpi), DpiHelper::scale(24, dpi),
        hwnd, (HMENU)601, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnBrowse, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[3].push_back(state.hBtnBrowse);

    state.hChkUseCategoryFolders = CreateWindowExW(0, L"BUTTON",
        L"Organize downloads into category subfolders (Video, Music, etc.)",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP,
        page_x, page_y + DpiHelper::scale(64, dpi), page_w, DpiHelper::scale(24, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkUseCategoryFolders, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (QueueManager::instance().is_use_category_subfolders()) {
        SendMessageW(state.hChkUseCategoryFolders, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[3].push_back(state.hChkUseCategoryFolders);

    HWND hLblSaveHint = CreateWindowExW(0, L"STATIC",
        L"Uncheck to save all downloaded files directly in the folder above.",
        WS_CHILD,
        page_x, page_y + DpiHelper::scale(92, dpi), page_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblSaveHint, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[3].push_back(hLblSaveHint);

    // Tab 4: Scheduler
    SchedulerConfig sched = QueueManager::instance().get_main_queue().get_scheduler();

    state.hChkSchedEnabled = CreateWindowExW(0, L"BUTTON", L"Enable download queue scheduler",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y, page_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkSchedEnabled, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (sched.enabled) {
        SendMessageW(state.hChkSchedEnabled, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[4].push_back(state.hChkSchedEnabled);

    HWND hLblMaxConc = CreateWindowExW(0, L"STATIC", L"Maximum concurrent downloads:",
        WS_CHILD, page_x, page_y + DpiHelper::scale(34, dpi), DpiHelper::scale(215, dpi), DpiHelper::scale(20, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblMaxConc, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[4].push_back(hLblMaxConc);

    state.hComboMaxConcurrent = CreateWindowExW(0, L"COMBOBOX", L"",
        WS_CHILD | CBS_DROPDOWNLIST | WS_TABSTOP,
        page_x + DpiHelper::scale(220, dpi), page_y + DpiHelper::scale(31, dpi),
        DpiHelper::scale(80, dpi), DpiHelper::scale(180, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hComboMaxConcurrent, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    size_t cur_mconc = QueueManager::instance().get_main_queue().get_max_concurrent();
    int mconc_sel = 1; // default 2
    for (int i = 1; i <= 10; ++i) {
        std::wstring lbl = std::to_wstring(i);
        SendMessageW(state.hComboMaxConcurrent, CB_ADDSTRING, 0, (LPARAM)lbl.c_str());
        if (static_cast<size_t>(i) == cur_mconc) mconc_sel = i - 1;
    }
    SendMessageW(state.hComboMaxConcurrent, CB_SETCURSEL, mconc_sel, 0);
    state.tab_controls[4].push_back(state.hComboMaxConcurrent);

    auto fmt_two = [](int v) -> std::wstring {
        if (v < 0) return L"00";
        return (v < 10 ? L"0" : L"") + std::to_wstring(v);
    };

    state.hChkSchedStart = CreateWindowExW(0, L"BUTTON", L"Start queue at (HH:MM, 24h):",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y + DpiHelper::scale(70, dpi),
        DpiHelper::scale(215, dpi), DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkSchedStart, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    bool has_start = (sched.start_hour >= 0 && sched.start_minute >= 0);
    if (has_start) {
        SendMessageW(state.hChkSchedStart, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[4].push_back(state.hChkSchedStart);

    std::wstring w_sh = fmt_two(has_start ? sched.start_hour : 2);
    state.hEditStartHour = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", w_sh.c_str(),
        WS_CHILD | ES_NUMBER | WS_TABSTOP,
        page_x + DpiHelper::scale(220, dpi), page_y + DpiHelper::scale(69, dpi),
        DpiHelper::scale(36, dpi), DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditStartHour, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    SendMessageW(state.hEditStartHour, EM_SETLIMITTEXT, 2, 0);
    state.tab_controls[4].push_back(state.hEditStartHour);

    HWND hLblStartColon = CreateWindowExW(0, L"STATIC", L":",
        WS_CHILD | SS_CENTER,
        page_x + DpiHelper::scale(258, dpi), page_y + DpiHelper::scale(71, dpi),
        DpiHelper::scale(10, dpi), DpiHelper::scale(20, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblStartColon, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[4].push_back(hLblStartColon);

    std::wstring w_sm = fmt_two(has_start ? sched.start_minute : 0);
    state.hEditStartMin = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", w_sm.c_str(),
        WS_CHILD | ES_NUMBER | WS_TABSTOP,
        page_x + DpiHelper::scale(270, dpi), page_y + DpiHelper::scale(69, dpi),
        DpiHelper::scale(36, dpi), DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditStartMin, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    SendMessageW(state.hEditStartMin, EM_SETLIMITTEXT, 2, 0);
    state.tab_controls[4].push_back(state.hEditStartMin);

    state.hChkSchedStop = CreateWindowExW(0, L"BUTTON", L"Stop queue at (HH:MM, 24h):",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y + DpiHelper::scale(104, dpi),
        DpiHelper::scale(215, dpi), DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkSchedStop, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    bool has_stop = (sched.stop_hour >= 0 && sched.stop_minute >= 0);
    if (has_stop) {
        SendMessageW(state.hChkSchedStop, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[4].push_back(state.hChkSchedStop);

    std::wstring w_eh = fmt_two(has_stop ? sched.stop_hour : 6);
    state.hEditStopHour = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", w_eh.c_str(),
        WS_CHILD | ES_NUMBER | WS_TABSTOP,
        page_x + DpiHelper::scale(220, dpi), page_y + DpiHelper::scale(103, dpi),
        DpiHelper::scale(36, dpi), DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditStopHour, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    SendMessageW(state.hEditStopHour, EM_SETLIMITTEXT, 2, 0);
    state.tab_controls[4].push_back(state.hEditStopHour);

    HWND hLblStopColon = CreateWindowExW(0, L"STATIC", L":",
        WS_CHILD | SS_CENTER,
        page_x + DpiHelper::scale(258, dpi), page_y + DpiHelper::scale(105, dpi),
        DpiHelper::scale(10, dpi), DpiHelper::scale(20, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblStopColon, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[4].push_back(hLblStopColon);

    std::wstring w_em = fmt_two(has_stop ? sched.stop_minute : 0);
    state.hEditStopMin = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", w_em.c_str(),
        WS_CHILD | ES_NUMBER | WS_TABSTOP,
        page_x + DpiHelper::scale(270, dpi), page_y + DpiHelper::scale(103, dpi),
        DpiHelper::scale(36, dpi), DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditStopMin, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    SendMessageW(state.hEditStopMin, EM_SETLIMITTEXT, 2, 0);
    state.tab_controls[4].push_back(state.hEditStopMin);

    state.hChkSchedShutdown = CreateWindowExW(0, L"BUTTON", L"Turn off computer when downloads finish",
        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, page_x, page_y + DpiHelper::scale(140, dpi),
        page_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkSchedShutdown, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    if (sched.shutdown_on_completion) {
        SendMessageW(state.hChkSchedShutdown, BM_SETCHECK, BST_CHECKED, 0);
    }
    state.tab_controls[4].push_back(state.hChkSchedShutdown);

    HWND hLblPostCmd = CreateWindowExW(0, L"STATIC", L"Run command when finished (optional):",
        WS_CHILD, page_x, page_y + DpiHelper::scale(174, dpi), page_w, DpiHelper::scale(20, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblPostCmd, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[4].push_back(hLblPostCmd);

    std::wstring w_cmd = sys::utf8_to_wide(sched.post_download_command);
    state.hEditSchedPostCmd = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", w_cmd.c_str(),
        WS_CHILD | ES_AUTOHSCROLL | WS_TABSTOP,
        page_x, page_y + DpiHelper::scale(196, dpi), page_w, DpiHelper::scale(24, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditSchedPostCmd, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    state.tab_controls[4].push_back(state.hEditSchedPostCmd);

    // Select initial tab
    if (initial_tab < 0 || initial_tab >= 5) initial_tab = 0;
    TabCtrl_SetCurSel(state.hTab, initial_tab);
    SwitchTab(&state, initial_tab);

    // OK and Cancel buttons
    int btn_w = DpiHelper::scale(88, dpi);
    int btn_h = DpiHelper::scale(26, dpi);
    int btn_y = tab_h + DpiHelper::scale(20, dpi);

    state.hBtnOk = CreateWindowExW(0, L"BUTTON", L"OK",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        dlg_w - margin_x - btn_w * 2 - DpiHelper::scale(24, dpi), btn_y, btn_w, btn_h,
        hwnd, (HMENU)IDOK, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnOk, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    state.hBtnCancel = CreateWindowExW(0, L"BUTTON", L"Cancel",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        dlg_w - margin_x - btn_w - DpiHelper::scale(16, dpi), btn_y, btn_w, btn_h,
        hwnd, (HMENU)IDCANCEL, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnCancel, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    SetFocus(state.hBtnOk);

    run_modal_loop(hwnd, parent, state.done);

    if (state.hFont) DeleteObject(state.hFont);
    if (state.hFontBold) DeleteObject(state.hFontBold);
}

} // namespace win32
} // namespace opendm
