#include "win32_download_info_dialog.hpp"
#include "win32_dialogs_common.hpp"
#include "dpi_helper.hpp"
#include "win32_assets.hpp"
#include "../core/download_queue.hpp"
#include "../core/site_logon.hpp"
#include "../core/win32_unicode.hpp"
#include "../core/curl_utils.hpp"
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <gdiplus.h>
#include <curl/curl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <thread>
#include <atomic>
#include <memory>
#include <vector>

namespace fs = std::filesystem;

namespace opendm {
namespace win32 {

namespace {

static const char* kCategories[] = {
    "General",
    "Compressed",
    "Documents",
    "Music",
    "Programs",
    "Video",
    nullptr
};

inline std::wstring utf8_to_wide(const std::string& str) { return sys::utf8_to_wide(str); }
inline std::string wide_to_utf8(const std::wstring& wstr) { return sys::wide_to_utf8(wstr); }

std::string get_default_downloads_dir() {
    std::string configured = QueueManager::instance().get_default_save_dir();
    if (!configured.empty()) return configured;
    return sys::get_downloads_dir_utf8();
}

std::string format_size(uint64_t bytes) {
    if (bytes == 0) return "Unknown";
    constexpr double KB = 1024.0;
    constexpr double MB = 1024.0 * KB;
    constexpr double GB = 1024.0 * MB;

    std::ostringstream ss;
    ss << std::fixed << std::setprecision(2);
    if (bytes >= GB) {
        ss << (bytes / GB) << " GB";
    } else if (bytes >= MB) {
        ss << (bytes / MB) << " MB";
    } else if (bytes >= KB) {
        ss << (bytes / KB) << " KB";
    } else {
        ss << bytes << " Bytes";
    }
    ss << " (" << bytes << " bytes)";
    return ss.str();
}

#define WM_PROBE_COMPLETE (WM_USER + 101)

struct ProbeResult {
    uint64_t file_size{0};
    std::string filename;
};

struct InfoDialogState {
    HWND hwnd{nullptr};
    HWND hEditUrl{nullptr};
    HWND hComboCat{nullptr};
    HWND hEditSaveAs{nullptr};
    HWND hBtnBrowse{nullptr};
    HWND hStaticSize{nullptr};
    HWND hEditDesc{nullptr};
    HWND hChkDontShow{nullptr};
    HWND hBtnStart{nullptr};
    HWND hBtnLater{nullptr};
    HWND hBtnCancel{nullptr};
    HWND hBtnZip{nullptr};

    HFONT hFont{nullptr};
    HFONT hFontBold{nullptr};

    DownloadInfoResult result;
    bool done{false};
    bool user_edited_save_as{false};
    bool programmatic_save_edit{false};
    std::atomic<bool> destroyed{false};
    std::shared_ptr<std::atomic<bool>> alive{std::make_shared<std::atomic<bool>>(true)};
};

enum class DupChoice {
    CANCEL,
    RENAME,
    OVERWRITE,
    OPEN_FILE,
    RESUME_EXISTING
};

struct DupPromptState {
    DupChoice choice{DupChoice::CANCEL};
    bool done{false};
    HFONT hFont{nullptr};
    HFONT hFontBold{nullptr};
};

LRESULT CALLBACK DupPromptWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<DupPromptState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = reinterpret_cast<DupPromptState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            if (!st) break;
            if (id == 701) { st->choice = DupChoice::RENAME; st->done = true; DestroyWindow(hwnd); return 0; }
            if (id == 702) { st->choice = DupChoice::OVERWRITE; st->done = true; DestroyWindow(hwnd); return 0; }
            if (id == 703) { st->choice = DupChoice::OPEN_FILE; st->done = true; DestroyWindow(hwnd); return 0; }
            if (id == 704) { st->choice = DupChoice::RESUME_EXISTING; st->done = true; DestroyWindow(hwnd); return 0; }
            if (id == IDCANCEL || id == 705) { st->choice = DupChoice::CANCEL; st->done = true; DestroyWindow(hwnd); return 0; }
            break;
        }
        case WM_CLOSE: {
            if (st) { st->choice = DupChoice::CANCEL; st->done = true; }
            DestroyWindow(hwnd);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

DupChoice show_duplicate_warning_dialog(HWND parent, const std::string& save_as, const DuplicateMatch& dup) {
    DupPromptState st;
    UINT dpi = DpiHelper::get_dpi(parent);
    st.hFont = DpiHelper::create_font(9, FW_NORMAL, false, dpi);
    st.hFontBold = DpiHelper::create_font(10, FW_SEMIBOLD, false, dpi);

    static bool s_reg = false;
    const wchar_t* cls = L"OpenDM_DupPromptDialog";
    if (!s_reg) {
        WNDCLASSEXW wc = {sizeof(WNDCLASSEXW)};
        wc.lpfnWndProc = DupPromptWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = cls;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        s_reg = true;
    }

    const bool has_completed_sess = (dup.session && dup.session->get_status() == SessionStatus::COMPLETED);
    const bool has_active_sess = (dup.session && dup.session->get_status() != SessionStatus::COMPLETED);

    std::string existing_path = dup.session ? dup.session->get_destination_path() : save_as;
    std::error_code ec;
    bool existing_on_disk = !existing_path.empty() && fs::exists(sys::path_from_utf8(existing_path), ec) &&
                            !fs::is_directory(sys::path_from_utf8(existing_path), ec);

    std::wstring title = L"File Already Exists";
    std::wstring heading = L"A file with this name already exists.";
    std::string detail;

    fs::path disp_p = sys::path_from_utf8(existing_on_disk ? existing_path : save_as);
    std::string fname = sys::path_to_utf8(disp_p.filename());
    if (fname.empty()) fname = save_as;

    if (has_completed_sess && existing_on_disk) {
        title = L"File Already Downloaded";
        heading = L"\"" + utf8_to_wide(fname) + L"\" has already been downloaded.";
        uint64_t disk_sz = static_cast<uint64_t>(fs::file_size(disp_p, ec));
        detail = "Saved to: " + existing_path + "\nSize: " + sys::format_bytes(static_cast<int64_t>(disk_sz)) +
                 "   |   Added: " + sys::format_date_added(dup.session->get_added_at());
    } else if (has_active_sess) {
        title = L"Download Already in Queue";
        heading = L"\"" + utf8_to_wide(dup.session->get_filename()) + L"\" is already in your download list.";
        auto st_val = dup.session->get_status();
        std::string st_txt = "Queued";
        if (st_val == SessionStatus::DOWNLOADING) st_txt = "Downloading";
        else if (st_val == SessionStatus::PAUSED) st_txt = "Paused";
        else if (st_val == SessionStatus::ERROR) st_txt = "Error";
        else if (st_val == SessionStatus::PROBING) st_txt = "Connecting";
        detail = "Status: " + st_txt + "   |   Added: " + sys::format_date_added(dup.session->get_added_at()) +
                 "\nLocation: " + existing_path;
    } else {
        uint64_t disk_sz = dup.file_exists_on_disk
            ? static_cast<uint64_t>(fs::file_size(sys::path_from_utf8(save_as), ec))
            : 0;
        heading = L"\"" + utf8_to_wide(fname) + L"\" already exists in the destination folder.";
        detail = "Location: " + save_as;
        if (disk_sz > 0) {
            detail += "\nExisting size: " + sys::format_bytes(static_cast<int64_t>(disk_sz));
        }
    }

    int dlg_w = DpiHelper::scale(500, dpi);
    int dlg_h = DpiHelper::scale(195, dpi);
    int x = 0, y = 0;
    compute_centered_pos(parent, dlg_w, dlg_h, x, y);

    HWND hwnd = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        cls, title.c_str(),
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, dlg_w, dlg_h,
        parent, nullptr, GetModuleHandleW(nullptr), &st);

    int margin = DpiHelper::scale(18, dpi);
    int icon_sz = DpiHelper::scale(32, dpi);
    HWND hIcon = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ICON,
        margin, margin, icon_sz, icon_sz, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hIcon, STM_SETICON, reinterpret_cast<WPARAM>(LoadIconW(nullptr, IDI_WARNING)), 0);

    int tx = margin + icon_sz + DpiHelper::scale(14, dpi);
    int tw = dlg_w - tx - margin - DpiHelper::scale(16, dpi);
    HWND hHead = CreateWindowExW(0, L"STATIC", heading.c_str(),
        WS_CHILD | WS_VISIBLE | SS_NOPREFIX | SS_ENDELLIPSIS,
        tx, margin, tw, DpiHelper::scale(22, dpi), hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hHead, WM_SETFONT, (WPARAM)st.hFontBold, TRUE);

    HWND hDet = CreateWindowExW(0, L"STATIC", utf8_to_wide(detail).c_str(),
        WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
        tx, margin + DpiHelper::scale(26, dpi), tw, DpiHelper::scale(52, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hDet, WM_SETFONT, (WPARAM)st.hFont, TRUE);

    int btn_h = DpiHelper::scale(26, dpi);
    int btn_y = dlg_h - btn_h - DpiHelper::scale(48, dpi);
    int gap = DpiHelper::scale(8, dpi);

    struct BtnDef { int id; const wchar_t* text; int w; bool def; };
    std::vector<BtnDef> btns;
    if (has_active_sess) {
        btns.push_back({704, L"Resume / Show", DpiHelper::scale(112, dpi), true});
        btns.push_back({701, L"Download Copy", DpiHelper::scale(112, dpi), false});
        btns.push_back({705, L"Cancel", DpiHelper::scale(84, dpi), false});
    } else if (has_completed_sess && existing_on_disk) {
        btns.push_back({701, L"Rename & Download", DpiHelper::scale(130, dpi), true});
        btns.push_back({702, L"Overwrite", DpiHelper::scale(90, dpi), false});
        btns.push_back({703, L"Open Existing", DpiHelper::scale(105, dpi), false});
        btns.push_back({705, L"Cancel", DpiHelper::scale(80, dpi), false});
    } else {
        btns.push_back({701, L"Rename & Download", DpiHelper::scale(135, dpi), true});
        btns.push_back({702, L"Overwrite", DpiHelper::scale(95, dpi), false});
        btns.push_back({705, L"Cancel", DpiHelper::scale(86, dpi), false});
    }

    int total_w = 0;
    for (size_t i = 0; i < btns.size(); ++i) {
        total_w += btns[i].w + (i > 0 ? gap : 0);
    }
    int bx = dlg_w - margin - DpiHelper::scale(16, dpi) - total_w;
    HWND first_btn = nullptr;
    for (const auto& b : btns) {
        DWORD bs = WS_CHILD | WS_VISIBLE | WS_TABSTOP | (b.def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON);
        HWND hb = CreateWindowExW(0, L"BUTTON", b.text, bs, bx, btn_y, b.w, btn_h,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(b.id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(hb, WM_SETFONT, (WPARAM)st.hFont, TRUE);
        if (b.def) first_btn = hb;
        bx += b.w + gap;
    }
    if (first_btn) SetFocus(first_btn);

    run_modal_loop(hwnd, parent, st.done);
    if (st.hFont) DeleteObject(st.hFont);
    if (st.hFontBold) DeleteObject(st.hFontBold);
    return st.choice;
}

LRESULT CALLBACK DownloadInfoWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    InfoDialogState* state = reinterpret_cast<InfoDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            state = reinterpret_cast<InfoDialogState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            state->hwnd = hwnd;
            return 0;
        }
        case WM_PROBE_COMPLETE: {
            std::unique_ptr<ProbeResult> pr(reinterpret_cast<ProbeResult*>(lParam));
            if (state && !state->destroyed && pr) {
                if (pr->file_size > 0) {
                    state->result.info.file_size = pr->file_size;
                    std::string sz_str = format_size(pr->file_size);
                    std::wstring wsz = utf8_to_wide(sz_str);
                    SetWindowTextW(state->hStaticSize, wsz.c_str());
                }
                if (!pr->filename.empty() && pr->filename != "download.bin" &&
                    !state->user_edited_save_as &&
                    (state->result.info.filename.empty() || state->result.info.filename == "download.bin")) {
                    state->result.info.filename = pr->filename;
                    std::string new_cat = QueueManager::detect_category(pr->filename);
                    state->result.info.category = new_cat;
                    for (int i = 0; kCategories[i]; ++i) {
                        if (new_cat == kCategories[i]) {
                            SendMessageW(state->hComboCat, CB_SETCURSEL, i, 0);
                            break;
                        }
                    }
                    std::string root = get_default_downloads_dir();
                    fs::path dp = (new_cat == "General")
                        ? fs::path(utf8_to_wide(root))
                        : (fs::path(utf8_to_wide(root)) / utf8_to_wide(new_cat));
                    state->result.info.destination_dir = wide_to_utf8(dp.wstring());
                    fs::path sp = dp / utf8_to_wide(state->result.info.filename);
                    state->result.info.save_as_path = wide_to_utf8(sp.wstring());
                    std::wstring wsa = utf8_to_wide(state->result.info.save_as_path);
                    state->programmatic_save_edit = true;
                    SetWindowTextW(state->hEditSaveAs, wsa.c_str());
                    state->programmatic_save_edit = false;
                }
            }
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);

            if (id == 207 && code == EN_CHANGE) {
                if (state && !state->programmatic_save_edit) {
                    state->user_edited_save_as = true;
                }
                return 0;
            }
            if (id == 201 && code == CBN_SELCHANGE) { // Category combobox
                int idx = static_cast<int>(SendMessageW(state->hComboCat, CB_GETCURSEL, 0, 0));
                if (idx >= 0 && idx < 6) {
                    state->result.info.category = kCategories[idx];

                    // Preserve user-edited filename from edit box if present
                    std::string cur_save = get_window_text_utf8(state->hEditSaveAs);
                    if (!cur_save.empty()) {
                        fs::path cur_p = sys::path_from_utf8(cur_save);
                        if (!cur_p.filename().wstring().empty()) {
                            state->result.info.filename = sys::path_to_utf8(cur_p.filename());
                        }
                    }

                    std::string root = get_default_downloads_dir();
                    fs::path dp = (state->result.info.category == "General")
                        ? sys::path_from_utf8(root)
                        : (sys::path_from_utf8(root) / sys::path_from_utf8(state->result.info.category));
                    std::string new_dir = sys::path_to_utf8(dp);
                    state->result.info.destination_dir = new_dir;
                    fs::path full_p = dp / sys::path_from_utf8(state->result.info.filename);
                    state->result.info.save_as_path = sys::path_to_utf8(full_p);
                    std::wstring ws = utf8_to_wide(state->result.info.save_as_path);
                    state->programmatic_save_edit = true;
                    SetWindowTextW(state->hEditSaveAs, ws.c_str());
                    state->programmatic_save_edit = false;
                }
                return 0;
            }
            if (id == 202) { // Browse button
                std::vector<wchar_t> szFile(4096, L'\0');
                std::wstring ws = utf8_to_wide(state->result.info.save_as_path);
                wcsncpy(szFile.data(), ws.c_str(), szFile.size() - 1);

                OPENFILENAMEW ofn = {sizeof(OPENFILENAMEW)};
                ofn.hwndOwner = hwnd;
                ofn.lpstrFile = szFile.data();
                ofn.nMaxFile = static_cast<DWORD>(szFile.size());
                ofn.lpstrFilter = L"All Files (*.*)\0*.*\0";
                ofn.nFilterIndex = 1;
                ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT;

                if (GetSaveFileNameW(&ofn)) {
                    std::wstring chosen(szFile.data());
                    state->result.info.save_as_path = wide_to_utf8(chosen);
                    fs::path cp(chosen);
                    state->result.info.destination_dir = wide_to_utf8(cp.parent_path().wstring());
                    state->result.info.filename = wide_to_utf8(cp.filename().wstring());
                    state->programmatic_save_edit = true;
                    SetWindowTextW(state->hEditSaveAs, chosen.c_str());
                    state->programmatic_save_edit = false;
                }
                return 0;
            }
            if (id == 203 || id == 204) { // Start Download / Download Later
                std::string save_as = get_window_text_utf8(state->hEditSaveAs);
                while (!save_as.empty() && (save_as.front() == ' ' || save_as.front() == '\t')) save_as.erase(0, 1);
                while (!save_as.empty() && (save_as.back() == ' ' || save_as.back() == '\t')) save_as.pop_back();

                std::error_code ec;
                fs::path cp = sys::path_from_utf8(save_as);
                std::string raw_fn = sys::path_to_utf8(cp.filename());
                if (save_as.empty() || raw_fn.empty() || fs::is_directory(cp, ec)) {
                    MessageBoxW(hwnd, L"Please enter a valid destination file path (including filename).",
                                L"Invalid Destination", MB_OK | MB_ICONWARNING);
                    SetFocus(state->hEditSaveAs);
                    return 0;
                }

                std::string clean_fn = DownloadSession::sanitize_filename(raw_fn);
                if (clean_fn != raw_fn) {
                    cp = cp.parent_path() / sys::path_from_utf8(clean_fn);
                    save_as = sys::path_to_utf8(cp);
                }

                auto dup = QueueManager::instance().find_duplicate_download(state->result.info.url, save_as);
                if (dup.session || dup.file_exists_on_disk) {
                    DupChoice choice = show_duplicate_warning_dialog(hwnd, save_as, dup);
                    if (choice == DupChoice::CANCEL) {
                        return 0;
                    }
                    if (choice == DupChoice::OPEN_FILE) {
                        std::string target = (dup.session && !dup.session->get_destination_path().empty())
                            ? dup.session->get_destination_path()
                            : save_as;
                        ShellExecuteW(hwnd, L"open", utf8_to_wide(target).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        state->result.action = DownloadInfoAction::CANCEL;
                        state->done = true;
                        DestroyWindow(hwnd);
                        return 0;
                    }
                    if (choice == DupChoice::RESUME_EXISTING && dup.session) {
                        state->result.action = DownloadInfoAction::RESUME_EXISTING;
                        state->result.existing_session_id = dup.session->get_id();
                        state->done = true;
                        DestroyWindow(hwnd);
                        return 0;
                    }
                    if (choice == DupChoice::RENAME) {
                        save_as = QueueManager::instance().make_unique_destination_path(save_as);
                        cp = sys::path_from_utf8(save_as);
                        clean_fn = sys::path_to_utf8(cp.filename());
                    }
                }

                if (state->hChkDontShow &&
                    SendMessageW(state->hChkDontShow, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                    QueueManager::instance().set_show_download_start_dialog(false);
                    QueueManager::instance().save_to_file();
                }
                state->result.info.save_as_path = save_as;
                state->result.info.destination_dir = sys::path_to_utf8(cp.parent_path());
                state->result.info.filename = clean_fn;
                state->result.action = (id == 203) ? DownloadInfoAction::START_NOW : DownloadInfoAction::DOWNLOAD_LATER;
                state->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDCANCEL || id == 205) { // Cancel
                state->result.action = DownloadInfoAction::CANCEL;
                state->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == 206) { // ZIP Preview
                state->result.action = DownloadInfoAction::ZIP_PREVIEW;
                state->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_CLOSE: {
            state->result.action = DownloadInfoAction::CANCEL;
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            if (state) {
                state->destroyed = true;
                if (state->alive) state->alive->store(false);
            }
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

DownloadInfoResult Win32DownloadInfoDialog::show(HWND parent, const DownloadPromptInfo& initial_info) {
    InfoDialogState state;
    state.result.info = initial_info;

    if (state.result.info.filename.empty() || state.result.info.filename == "download.bin") {
        state.result.info.filename = DownloadSession::extract_filename_from_url(state.result.info.url);
    } else if (state.result.info.filename.find('%') != std::string::npos) {
        std::string decoded = DownloadSession::sanitize_filename(DownloadSession::url_decode(state.result.info.filename));
        if (!decoded.empty() && decoded != "download.bin") {
            state.result.info.filename = decoded;
        }
    }
    if (state.result.info.category.empty() ||
        (state.result.info.category == "General" && QueueManager::detect_category(state.result.info.filename) != "General")) {
        state.result.info.category = QueueManager::detect_category(state.result.info.filename);
    }
    if (state.result.info.destination_dir.empty()) {
        std::string root = get_default_downloads_dir();
        fs::path dp = (state.result.info.category == "General") ? fs::path(utf8_to_wide(root)) : (fs::path(utf8_to_wide(root)) / utf8_to_wide(state.result.info.category));
        state.result.info.destination_dir = wide_to_utf8(dp.wstring());
    }
    if (state.result.info.save_as_path.empty()) {
        fs::path sp = fs::path(utf8_to_wide(state.result.info.destination_dir)) / utf8_to_wide(state.result.info.filename);
        state.result.info.save_as_path = wide_to_utf8(sp.wstring());
    }

    // Check if archive
    std::string ext = "";
    size_t dot = state.result.info.filename.rfind('.');
    if (dot != std::string::npos) {
        ext = state.result.info.filename.substr(dot + 1);
        for (char& c : ext) c = static_cast<char>(std::tolower(c));
    }
    bool is_zip = (ext == "zip" || state.result.info.is_archive);

    UINT dpi = DpiHelper::get_dpi(parent);
    state.hFont = DpiHelper::create_font(9, FW_NORMAL, false, dpi);
    state.hFontBold = DpiHelper::create_font(9, FW_SEMIBOLD, false, dpi);

    static bool s_registered = false;
    const wchar_t* className = L"OpenDM_DownloadInfoDialog";
    if (!s_registered) {
        WNDCLASSEXW wc = {sizeof(WNDCLASSEXW)};
        wc.lpfnWndProc = DownloadInfoWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = className;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        s_registered = true;
    }

    int dlg_w = DpiHelper::scale(580, dpi);
    int dlg_h = DpiHelper::scale(360, dpi);

    int x = 0, y = 0;
    compute_centered_pos(parent, dlg_w, dlg_h, x, y);

    DWORD ex_style = WS_EX_DLGMODALFRAME | (parent ? 0 : (WS_EX_TOPMOST | WS_EX_APPWINDOW));
    HWND hwnd = CreateWindowExW(
        ex_style,
        className,
        L"Download File Info",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, dlg_w, dlg_h,
        parent, nullptr, GetModuleHandleW(nullptr), &state
    );

    int margin_x = DpiHelper::scale(18, dpi);
    int lbl_w = DpiHelper::scale(90, dpi);
    int input_x = margin_x + lbl_w + DpiHelper::scale(8, dpi);
    int input_w = dlg_w - input_x - margin_x - DpiHelper::scale(16, dpi);
    int row_h = DpiHelper::scale(24, dpi);
    int cur_y = DpiHelper::scale(16, dpi);

    // URL row
    HWND hLblUrl = CreateWindowExW(0, L"STATIC", L"URL:", WS_CHILD | WS_VISIBLE,
        margin_x, cur_y + 2, lbl_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblUrl, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    state.hEditUrl = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_READONLY,
        input_x, cur_y, input_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditUrl, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    std::wstring wurl = utf8_to_wide(state.result.info.url);
    SetWindowTextW(state.hEditUrl, wurl.c_str());

    cur_y += DpiHelper::scale(32, dpi);

    // Category row
    HWND hLblCat = CreateWindowExW(0, L"STATIC", L"Category:", WS_CHILD | WS_VISIBLE,
        margin_x, cur_y + 2, lbl_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblCat, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    state.hComboCat = CreateWindowExW(0, L"COMBOBOX", L"",
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP,
        input_x, cur_y, DpiHelper::scale(180, dpi), DpiHelper::scale(150, dpi),
        hwnd, (HMENU)201, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hComboCat, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    int cat_sel = 0;
    for (int i = 0; kCategories[i]; ++i) {
        std::wstring wc(kCategories[i], kCategories[i] + strlen(kCategories[i]));
        SendMessageW(state.hComboCat, CB_ADDSTRING, 0, (LPARAM)wc.c_str());
        if (state.result.info.category == kCategories[i]) cat_sel = i;
    }
    SendMessageW(state.hComboCat, CB_SETCURSEL, cat_sel, 0);

    cur_y += DpiHelper::scale(32, dpi);

    // Save As row
    HWND hLblSave = CreateWindowExW(0, L"STATIC", L"Save As:", WS_CHILD | WS_VISIBLE,
        margin_x, cur_y + 2, lbl_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblSave, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    int browse_btn_w = DpiHelper::scale(36, dpi);
    state.hEditSaveAs = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        input_x, cur_y, input_w - browse_btn_w - DpiHelper::scale(6, dpi), row_h,
        hwnd, (HMENU)207, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditSaveAs, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    std::wstring wsa = utf8_to_wide(state.result.info.save_as_path);
    state.programmatic_save_edit = true;
    SetWindowTextW(state.hEditSaveAs, wsa.c_str());
    state.programmatic_save_edit = false;

    state.hBtnBrowse = CreateWindowExW(0, L"BUTTON", L"...",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        input_x + input_w - browse_btn_w, cur_y, browse_btn_w, row_h,
        hwnd, (HMENU)202, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnBrowse, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    cur_y += DpiHelper::scale(32, dpi);

    // File Size row
    HWND hLblSize = CreateWindowExW(0, L"STATIC", L"File Size:", WS_CHILD | WS_VISIBLE,
        margin_x, cur_y + 2, lbl_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblSize, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    std::string sz_str = (state.result.info.file_size > 0) ? format_size(state.result.info.file_size) : "Checking file size...";
    std::wstring wsz(sz_str.begin(), sz_str.end());
    state.hStaticSize = CreateWindowExW(0, L"STATIC", wsz.c_str(),
        WS_CHILD | WS_VISIBLE,
        input_x, cur_y + 2, input_w, row_h,
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hStaticSize, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    cur_y += DpiHelper::scale(28, dpi);

    // Description row
    HWND hLblDesc = CreateWindowExW(0, L"STATIC", L"Description:", WS_CHILD | WS_VISIBLE,
        margin_x, cur_y + 2, lbl_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblDesc, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    state.hEditDesc = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        input_x, cur_y, input_w, row_h,
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditDesc, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    cur_y += DpiHelper::scale(30, dpi);

    state.hChkDontShow = CreateWindowExW(0, L"BUTTON", L"Don't show this dialog again",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        input_x, cur_y, input_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkDontShow, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    cur_y += DpiHelper::scale(34, dpi);

    // Action buttons
    int btn_w = DpiHelper::scale(120, dpi);
    int btn_h = DpiHelper::scale(28, dpi);
    int cur_btn_x = margin_x;

    if (is_zip) {
        state.hBtnZip = CreateWindowExW(0, L"BUTTON", L"ZIP Preview...",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            cur_btn_x, cur_y, DpiHelper::scale(105, dpi), btn_h,
            hwnd, (HMENU)206, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(state.hBtnZip, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    }

    int right_btns_w = btn_w * 3 + DpiHelper::scale(16, dpi);
    int right_x = dlg_w - margin_x - right_btns_w - DpiHelper::scale(16, dpi);

    state.hBtnStart = CreateWindowExW(0, L"BUTTON", L"Start Download",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        right_x, cur_y, btn_w, btn_h,
        hwnd, (HMENU)203, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnStart, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    state.hBtnLater = CreateWindowExW(0, L"BUTTON", L"Download Later",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        right_x + btn_w + DpiHelper::scale(8, dpi), cur_y, btn_w, btn_h,
        hwnd, (HMENU)204, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnLater, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    state.hBtnCancel = CreateWindowExW(0, L"BUTTON", L"Cancel",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        right_x + (btn_w + DpiHelper::scale(8, dpi)) * 2, cur_y, btn_w - DpiHelper::scale(20, dpi), btn_h,
        hwnd, (HMENU)205, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnCancel, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    SetFocus(state.hBtnStart);

    // Background resource probe if size is 0 or filename is still download.bin
    if (state.result.info.file_size == 0 || state.result.info.filename == "download.bin") {
        auto alive = state.alive;
        std::thread([hwnd, alive, url = state.result.info.url, ua = state.result.info.user_agent]() {
            CURL* curl = curl_easy_init();
            if (!curl) return;

            struct HeaderCapture {
                uint64_t content_range_total{0};
                uint64_t content_length{0};
                std::string cd_filename;
            } hc;

            auto hdr_cb = +[](char* buffer, size_t size, size_t nitems, void* userdata) -> size_t {
                size_t total = size * nitems;
                auto* h = static_cast<HeaderCapture*>(userdata);
                std::string line(buffer, total);
                std::string lower = line;
                for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

                if (lower.rfind("content-disposition:", 0) == 0) {
                    std::string fn = DownloadSession::extract_filename_from_content_disposition(line.substr(20));
                    if (!fn.empty()) h->cd_filename = fn;
                } else if (lower.rfind("content-range:", 0) == 0) {
                    size_t slash = line.find('/');
                    if (slash != std::string::npos) {
                        try { h->content_range_total = std::stoull(line.substr(slash + 1)); } catch (...) {}
                    }
                } else if (lower.rfind("content-length:", 0) == 0) {
                    try { h->content_length = std::stoull(line.substr(15)); } catch (...) {}
                }
                return total;
            };

            auto sink_cb = +[](char*, size_t, size_t, void*) -> size_t {
                return 0; // Abort body transfer immediately after headers
            };

            curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
            net::configure_curl_ssl(curl);
            curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(curl, CURLOPT_NOBODY, 0L);
            curl_easy_setopt(curl, CURLOPT_RANGE, "0-0");
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 6L);
            curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, hdr_cb);
            curl_easy_setopt(curl, CURLOPT_HEADERDATA, &hc);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, sink_cb);
            std::string user_agent = ua.empty() ? "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0.0.0 Safari/537.36" : ua;
            curl_easy_setopt(curl, CURLOPT_USERAGENT, user_agent.c_str());

            SiteCredential cred;
            std::string userpwd;
            if (SiteLogonManager::instance().get_credential_for_url(url, cred)) {
                if (!cred.username.empty() && !cred.password.empty()) {
                    userpwd = cred.username + ":" + cred.password;
                    curl_easy_setopt(curl, CURLOPT_HTTPAUTH, CURLAUTH_ANY);
                    curl_easy_setopt(curl, CURLOPT_USERPWD, userpwd.c_str());
                }
                if (!cred.custom_cookies.empty()) {
                    curl_easy_setopt(curl, CURLOPT_COOKIE, cred.custom_cookies.c_str());
                }
            }

            curl_easy_perform(curl);

            std::string eff_fn;
            char* eff_url = nullptr;
            if (curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &eff_url) == CURLE_OK && eff_url && *eff_url) {
                eff_fn = DownloadSession::extract_filename_from_url(eff_url);
            }
            curl_easy_cleanup(curl);

            uint64_t final_sz = (hc.content_range_total > 0) ? hc.content_range_total : hc.content_length;
            std::string final_fn = !hc.cd_filename.empty() ? hc.cd_filename : eff_fn;

            if ((final_sz > 0 || (!final_fn.empty() && final_fn != "download.bin")) &&
                alive && alive->load() && IsWindow(hwnd)) {
                auto* pr = new ProbeResult{final_sz, final_fn};
                if (!PostMessageW(hwnd, WM_PROBE_COMPLETE, 0, reinterpret_cast<LPARAM>(pr))) {
                    delete pr;
                }
            }
        }).detach();
    }

    bring_popup_to_foreground(hwnd, parent == nullptr);
    run_modal_loop(hwnd, parent, state.done);

    if (state.hFont) DeleteObject(state.hFont);
    if (state.hFontBold) DeleteObject(state.hFontBold);

    return state.result;
}

bool Win32DownloadInfoDialog::save_snapshot(HWND parent, const DownloadPromptInfo& initial_info, const std::string& filename) {
    InfoDialogState state;
    state.result.info = initial_info;

    if (state.result.info.filename.empty() || state.result.info.filename == "download.bin") {
        state.result.info.filename = DownloadSession::extract_filename_from_url(state.result.info.url);
    } else if (state.result.info.filename.find('%') != std::string::npos) {
        std::string decoded = DownloadSession::sanitize_filename(DownloadSession::url_decode(state.result.info.filename));
        if (!decoded.empty() && decoded != "download.bin") {
            state.result.info.filename = decoded;
        }
    }
    if (state.result.info.category.empty() ||
        (state.result.info.category == "General" && QueueManager::detect_category(state.result.info.filename) != "General")) {
        state.result.info.category = QueueManager::detect_category(state.result.info.filename);
    }
    if (state.result.info.destination_dir.empty()) {
        std::string root = get_default_downloads_dir();
        fs::path dp = (state.result.info.category == "General") ? fs::path(utf8_to_wide(root)) : (fs::path(utf8_to_wide(root)) / utf8_to_wide(state.result.info.category));
        state.result.info.destination_dir = wide_to_utf8(dp.wstring());
    }
    if (state.result.info.save_as_path.empty()) {
        fs::path sp = fs::path(utf8_to_wide(state.result.info.destination_dir)) / utf8_to_wide(state.result.info.filename);
        state.result.info.save_as_path = wide_to_utf8(sp.wstring());
    }

    std::string ext = "";
    size_t dot = state.result.info.filename.rfind('.');
    if (dot != std::string::npos) {
        ext = state.result.info.filename.substr(dot + 1);
        for (char& c : ext) c = static_cast<char>(std::tolower(c));
    }
    bool is_zip = (ext == "zip" || state.result.info.is_archive);

    UINT dpi = DpiHelper::get_dpi(parent);
    state.hFont = DpiHelper::create_font(9, FW_NORMAL, false, dpi);
    state.hFontBold = DpiHelper::create_font(9, FW_SEMIBOLD, false, dpi);

    static bool s_registered = false;
    const wchar_t* className = L"OpenDM_DownloadInfoDialog";
    if (!s_registered) {
        WNDCLASSEXW wc = {sizeof(WNDCLASSEXW)};
        wc.lpfnWndProc = DownloadInfoWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = className;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        s_registered = true;
    }

    int dlg_w = DpiHelper::scale(580, dpi);
    int dlg_h = DpiHelper::scale(360, dpi);
    HWND hwnd = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        className, L"Download File Info",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        100, 100, dlg_w, dlg_h,
        parent, nullptr, GetModuleHandleW(nullptr), &state
    );

    int margin_x = DpiHelper::scale(18, dpi);
    int lbl_w = DpiHelper::scale(90, dpi);
    int input_x = margin_x + lbl_w + DpiHelper::scale(8, dpi);
    int input_w = dlg_w - input_x - margin_x - DpiHelper::scale(16, dpi);
    int row_h = DpiHelper::scale(24, dpi);
    int cur_y = DpiHelper::scale(16, dpi);

    HWND hLblUrl = CreateWindowExW(0, L"STATIC", L"URL:", WS_CHILD | WS_VISIBLE,
        margin_x, cur_y + 2, lbl_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblUrl, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    state.hEditUrl = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_READONLY,
        input_x, cur_y, input_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditUrl, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    std::wstring wurl = utf8_to_wide(state.result.info.url);
    SetWindowTextW(state.hEditUrl, wurl.c_str());

    cur_y += DpiHelper::scale(32, dpi);

    HWND hLblCat = CreateWindowExW(0, L"STATIC", L"Category:", WS_CHILD | WS_VISIBLE,
        margin_x, cur_y + 2, lbl_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblCat, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    state.hComboCat = CreateWindowExW(0, L"COMBOBOX", L"",
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP,
        input_x, cur_y, DpiHelper::scale(180, dpi), DpiHelper::scale(150, dpi),
        hwnd, (HMENU)201, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hComboCat, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    int cat_sel = 0;
    for (int i = 0; kCategories[i]; ++i) {
        std::wstring wc(kCategories[i], kCategories[i] + strlen(kCategories[i]));
        SendMessageW(state.hComboCat, CB_ADDSTRING, 0, (LPARAM)wc.c_str());
        if (state.result.info.category == kCategories[i]) cat_sel = i;
    }
    SendMessageW(state.hComboCat, CB_SETCURSEL, cat_sel, 0);

    cur_y += DpiHelper::scale(32, dpi);

    HWND hLblSave = CreateWindowExW(0, L"STATIC", L"Save As:", WS_CHILD | WS_VISIBLE,
        margin_x, cur_y + 2, lbl_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblSave, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    int browse_btn_w = DpiHelper::scale(36, dpi);
    state.hEditSaveAs = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        input_x, cur_y, input_w - browse_btn_w - DpiHelper::scale(6, dpi), row_h,
        hwnd, (HMENU)207, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditSaveAs, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    std::wstring wsa = utf8_to_wide(state.result.info.save_as_path);
    state.programmatic_save_edit = true;
    SetWindowTextW(state.hEditSaveAs, wsa.c_str());
    state.programmatic_save_edit = false;

    state.hBtnBrowse = CreateWindowExW(0, L"BUTTON", L"...",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        input_x + input_w - browse_btn_w, cur_y, browse_btn_w, row_h,
        hwnd, (HMENU)202, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnBrowse, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    cur_y += DpiHelper::scale(32, dpi);

    HWND hLblSize = CreateWindowExW(0, L"STATIC", L"File Size:", WS_CHILD | WS_VISIBLE,
        margin_x, cur_y + 2, lbl_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblSize, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    std::string sz_str = (state.result.info.file_size > 0) ? format_size(state.result.info.file_size) : "37.75 KB (38656 bytes)";
    std::wstring wsz(sz_str.begin(), sz_str.end());
    state.hStaticSize = CreateWindowExW(0, L"STATIC", wsz.c_str(),
        WS_CHILD | WS_VISIBLE,
        input_x, cur_y + 2, input_w, row_h,
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hStaticSize, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    cur_y += DpiHelper::scale(28, dpi);

    HWND hLblDesc = CreateWindowExW(0, L"STATIC", L"Description:", WS_CHILD | WS_VISIBLE,
        margin_x, cur_y + 2, lbl_w, row_h, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hLblDesc, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    state.hEditDesc = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        input_x, cur_y, input_w, row_h,
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditDesc, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    cur_y += DpiHelper::scale(30, dpi);

    state.hChkDontShow = CreateWindowExW(0, L"BUTTON", L"Don't show this dialog again",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        input_x, cur_y, input_w, DpiHelper::scale(22, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hChkDontShow, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    cur_y += DpiHelper::scale(34, dpi);

    int btn_w = DpiHelper::scale(120, dpi);
    int btn_h = DpiHelper::scale(28, dpi);
    int cur_btn_x = margin_x;

    if (is_zip) {
        state.hBtnZip = CreateWindowExW(0, L"BUTTON", L"ZIP Preview...",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            cur_btn_x, cur_y, DpiHelper::scale(105, dpi), btn_h,
            hwnd, (HMENU)206, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(state.hBtnZip, WM_SETFONT, (WPARAM)state.hFont, TRUE);
    }

    int right_btns_w = btn_w * 3 + DpiHelper::scale(16, dpi);
    int right_x = dlg_w - margin_x - right_btns_w - DpiHelper::scale(16, dpi);

    state.hBtnStart = CreateWindowExW(0, L"BUTTON", L"Start Download",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        right_x, cur_y, btn_w, btn_h,
        hwnd, (HMENU)203, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnStart, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    state.hBtnLater = CreateWindowExW(0, L"BUTTON", L"Download Later",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        right_x + btn_w + DpiHelper::scale(8, dpi), cur_y, btn_w, btn_h,
        hwnd, (HMENU)204, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnLater, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    state.hBtnCancel = CreateWindowExW(0, L"BUTTON", L"Cancel",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        right_x + (btn_w + DpiHelper::scale(8, dpi)) * 2, cur_y, btn_w - DpiHelper::scale(20, dpi), btn_h,
        hwnd, (HMENU)205, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnCancel, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    UpdateWindow(hwnd);
    MSG pmsg;
    for (int i = 0; i < 30 && PeekMessageW(&pmsg, nullptr, 0, 0, PM_REMOVE); ++i) {
        TranslateMessage(&pmsg);
        DispatchMessageW(&pmsg);
    }

    RECT rc;
    GetWindowRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;

    HDC hdcWin = GetWindowDC(hwnd);
    HDC hdcMem = CreateCompatibleDC(hdcWin);
    HBITMAP hBitmap = CreateCompatibleBitmap(hdcWin, w, h);
    HGDIOBJ hOld = SelectObject(hdcMem, hBitmap);

    PrintWindow(hwnd, hdcMem, 2);

    Win32Assets::init_gdiplus();
    Gdiplus::Bitmap gdiBmp(hBitmap, nullptr);

    CLSID pngClsid{};
    Gdiplus::Status st = Gdiplus::GenericError;
    if (get_gdiplus_encoder_clsid(L"image/png", &pngClsid) >= 0) {
        std::wstring wpath = sys::path_from_utf8(filename).wstring();
        st = gdiBmp.Save(wpath.c_str(), &pngClsid, nullptr);
    }

    SelectObject(hdcMem, hOld);
    DeleteObject(hBitmap);
    DeleteDC(hdcMem);
    ReleaseDC(hwnd, hdcWin);
    DestroyWindow(hwnd);
    if (state.hFont) DeleteObject(state.hFont);
    if (state.hFontBold) DeleteObject(state.hFontBold);

    return (st == Gdiplus::Ok);
}

} // namespace win32
} // namespace opendm
