#include "win32_update_dialog.hpp"
#include "dpi_helper.hpp"
#include "win32_dialogs_common.hpp"
#include "../core/download_queue.hpp"
#include "../core/download_session.hpp"
#include "../core/win32_unicode.hpp"
#include <atomic>
#include <filesystem>
#include <iomanip>
#include <memory>
#include <shellapi.h>
#include <sstream>

namespace opendm {
namespace win32 {

namespace {

constexpr UINT WM_OPENDM_UPDATE_RESULT = WM_APP + 241;
constexpr int IDC_UPD_SKIP     = 701;
constexpr int IDC_UPD_OPEN     = 702;
constexpr int IDC_UPD_DOWNLOAD = 703;

std::wstring to_crlf_wide(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 64);
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r')) {
            out.push_back('\r');
        }
        out.push_back(s[i]);
    }
    return sys::utf8_to_wide(out);
}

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

struct UpdateDlgState {
    HWND hwnd{nullptr};
    HWND hLblHeadline{nullptr};
    HWND hLblMeta{nullptr};
    HWND hEditNotes{nullptr};
    HWND hBtnSkip{nullptr};
    HWND hBtnOpen{nullptr};
    HWND hBtnDownload{nullptr};
    HFONT hFont{nullptr};
    HFONT hFontBold{nullptr};
    UpdateInfo info;
    std::shared_ptr<std::atomic<bool>> alive{std::make_shared<std::atomic<bool>>(true)};
    bool done{false};
};

void apply_info_to_ui(UpdateDlgState* state, const UpdateInfo& info) {
    state->info = info;
    const std::string ver_cur = info.current_version.empty() ? OPENDM_VERSION_STR : info.current_version;

    if (info.status == UpdateCheckStatus::UpdateAvailable ||
        info.status == UpdateCheckStatus::Skipped) {
        std::string headline = "Update available: OpenDM " + info.latest_version;
        if (info.is_prerelease) headline += " (pre-release)";
        SetWindowTextW(state->hLblHeadline, sys::utf8_to_wide(headline).c_str());

        std::string meta = "Current version: " + ver_cur;
        if (!info.published_at.empty()) {
            meta += "  |  Released: " + info.published_at.substr(0, 10);
        }
        if (!info.asset_name.empty()) {
            meta += "\r\nPackage: " + info.asset_name;
            if (info.asset_size > 0) meta += " (" + format_bytes_human(info.asset_size) + ")";
        }
        if (!info.asset_sha256.empty()) {
            meta += "\r\nSHA-256: " + info.asset_sha256;
        }
        SetWindowTextW(state->hLblMeta, sys::utf8_to_wide(meta).c_str());

        std::string notes = info.release_notes.empty()
            ? "No release notes provided for this version."
            : UpdateChecker::format_notes_plain_text(info.release_notes);
        SetWindowTextW(state->hEditNotes, to_crlf_wide(notes).c_str());

        ShowWindow(state->hBtnDownload, info.asset_url.empty() ? SW_HIDE : SW_SHOW);
        ShowWindow(state->hBtnSkip, SW_SHOW);
        return;
    }

    ShowWindow(state->hBtnDownload, SW_HIDE);
    ShowWindow(state->hBtnSkip, SW_HIDE);

    if (info.status == UpdateCheckStatus::UpToDate ||
        info.status == UpdateCheckStatus::NotModified) {
        SetWindowTextW(state->hLblHeadline, L"You're up to date!");
        SetWindowTextW(state->hLblMeta,
            sys::utf8_to_wide("OpenDM " + ver_cur + " is the latest available version.").c_str());
        std::string notes = info.error_message.empty()
            ? UpdateChecker::format_notes_plain_text(UpdateChecker::get_bundled_whats_new(ver_cur))
            : info.error_message;
        SetWindowTextW(state->hEditNotes, to_crlf_wide(notes).c_str());
    } else if (info.status == UpdateCheckStatus::RateLimited) {
        SetWindowTextW(state->hLblHeadline, L"Could not check right now");
        SetWindowTextW(state->hLblMeta, L"GitHub API rate limit reached.");
        SetWindowTextW(state->hEditNotes, to_crlf_wide(
            info.error_message + "\n\nYou can still inspect releases directly on GitHub.").c_str());
    } else {
        SetWindowTextW(state->hLblHeadline, L"Update check failed");
        SetWindowTextW(state->hLblMeta,
            sys::utf8_to_wide("Current version: " + ver_cur).c_str());
        SetWindowTextW(state->hEditNotes, to_crlf_wide(
            info.error_message.empty()
                ? "Unable to reach GitHub Releases. Please check your internet connection."
                : info.error_message).c_str());
    }
}

LRESULT CALLBACK UpdateDlgWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<UpdateDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            state = reinterpret_cast<UpdateDlgState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            state->hwnd = hwnd;
            return 0;
        }
        case WM_OPENDM_UPDATE_RESULT: {
            std::unique_ptr<UpdateInfo> res(reinterpret_cast<UpdateInfo*>(lParam));
            if (state && res) {
                apply_info_to_ui(state, *res);
            }
            return 0;
        }
        case WM_COMMAND: {
            if (!state) break;
            int id = LOWORD(wParam);
            if (id == IDC_UPD_SKIP) {
                if (!state->info.latest_version.empty()) {
                    QueueManager::instance().set_skipped_version(state->info.latest_version);
                    QueueManager::instance().save_to_file();
                }
                state->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDC_UPD_OPEN) {
                std::string url = state->info.release_url.empty() ? OPENDM_RELEASES_URL : state->info.release_url;
                ShellExecuteW(hwnd, L"open", sys::utf8_to_wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                return 0;
            }
            if (id == IDC_UPD_DOWNLOAD) {
                if (!state->info.asset_url.empty()) {
                    auto& qm = QueueManager::instance();
                    std::string save_dir = qm.get_default_save_dir();
                    if (save_dir.empty()) save_dir = ".";
                    std::string fname = state->info.asset_name.empty() ? "opendm-update.zip" : state->info.asset_name;
                    std::filesystem::path dest = sys::path_from_utf8(save_dir) / sys::path_from_utf8(fname);
                    std::string unique_dest = qm.make_unique_destination_path(sys::path_to_utf8(dest));

                    std::string id = "update-" + state->info.latest_version + "-" + std::to_string(UpdateChecker::now_epoch_seconds());
                    auto session = std::make_shared<DownloadSession>(id, state->info.asset_url, unique_dest);
                    session->set_max_connections(qm.get_default_max_connections());
                    session->set_category("Programs");
                    qm.get_main_queue().add_session(session, true, true);
                    qm.save_to_file();
                }
                state->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDOK || id == IDCANCEL) {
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

void Win32UpdateDialog::show(HWND parent,
                             std::optional<UpdateInfo> initial_info,
                             bool manual_check) {
    UpdateDlgState state;
    UINT dpi = DpiHelper::get_dpi(parent);
    state.hFont = DpiHelper::create_font(9, FW_NORMAL, false, dpi);
    state.hFontBold = DpiHelper::create_font(11, FW_BOLD, false, dpi);

    static bool s_registered = false;
    const wchar_t* className = L"OpenDM_UpdateDialog";
    if (!s_registered) {
        WNDCLASSEXW wc = {sizeof(WNDCLASSEXW)};
        wc.lpfnWndProc = UpdateDlgWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = className;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        s_registered = true;
    }

    int dlg_w = DpiHelper::scale(560, dpi);
    int dlg_h = DpiHelper::scale(420, dpi);
    int x = 0, y = 0;
    compute_centered_pos(parent, dlg_w, dlg_h, x, y);

    HWND hwnd = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        className,
        L"OpenDM Updates",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, dlg_w, dlg_h,
        parent, nullptr, GetModuleHandleW(nullptr), &state);

    RECT rc{};
    GetClientRect(hwnd, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    int pad = DpiHelper::scale(16, dpi);
    int inner_w = cw - pad * 2;

    state.hLblHeadline = CreateWindowExW(0, L"STATIC", L"Checking for updates...",
        WS_CHILD | WS_VISIBLE, pad, pad, inner_w, DpiHelper::scale(24, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hLblHeadline, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    state.hLblMeta = CreateWindowExW(0, L"STATIC",
        sys::utf8_to_wide("Current version: " + std::string(OPENDM_VERSION_STR)).c_str(),
        WS_CHILD | WS_VISIBLE, pad, pad + DpiHelper::scale(28, dpi), inner_w, DpiHelper::scale(50, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hLblMeta, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    int btn_h = DpiHelper::scale(26, dpi);
    int btn_y = ch - pad - btn_h;
    int notes_y = pad + DpiHelper::scale(84, dpi);
    int notes_h = btn_y - notes_y - DpiHelper::scale(12, dpi);

    state.hEditNotes = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"Contacting GitHub Releases...",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        pad, notes_y, inner_w, notes_h,
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEditNotes, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    state.hBtnSkip = CreateWindowExW(0, L"BUTTON", L"Skip This Version",
        WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
        pad, btn_y, DpiHelper::scale(120, dpi), btn_h,
        hwnd, (HMENU)IDC_UPD_SKIP, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnSkip, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    state.hBtnOpen = CreateWindowExW(0, L"BUTTON", L"Open Release Page",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        pad + DpiHelper::scale(128, dpi), btn_y, DpiHelper::scale(130, dpi), btn_h,
        hwnd, (HMENU)IDC_UPD_OPEN, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnOpen, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    int close_w = DpiHelper::scale(80, dpi);
    int dl_w = DpiHelper::scale(126, dpi);

    state.hBtnDownload = CreateWindowExW(0, L"BUTTON", L"Download Update",
        WS_CHILD | WS_TABSTOP | BS_DEFPUSHBUTTON,
        cw - pad - close_w - DpiHelper::scale(8, dpi) - dl_w, btn_y, dl_w, btn_h,
        hwnd, (HMENU)IDC_UPD_DOWNLOAD, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnDownload, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    HWND hBtnClose = CreateWindowExW(0, L"BUTTON", L"Close",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        cw - pad - close_w, btn_y, close_w, btn_h,
        hwnd, (HMENU)IDOK, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hBtnClose, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    if (initial_info.has_value()) {
        apply_info_to_ui(&state, *initial_info);
    } else {
        UpdateCheckOptions opts;
        auto& qm = QueueManager::instance();
        opts.current_version = OPENDM_VERSION_STR;
        opts.include_prereleases = qm.is_include_prereleases();
        if (!manual_check) {
            opts.skipped_version = qm.get_skipped_version();
            opts.if_none_match_etag = qm.get_update_etag();
        }
        auto alive = state.alive;
        UpdateChecker::check_async(opts, [hwnd, alive, manual_check](UpdateInfo res) {
            if (!res.etag.empty()) {
                QueueManager::instance().set_update_etag(res.etag);
            }
            QueueManager::instance().set_last_update_check_epoch(UpdateChecker::now_epoch_seconds());
            QueueManager::instance().mark_dirty();
            if (manual_check && res.status == UpdateCheckStatus::Skipped) {
                res.status = UpdateCheckStatus::UpdateAvailable;
            }
            if (alive->load()) {
                auto* payload = new UpdateInfo(std::move(res));
                if (!PostMessageW(hwnd, WM_OPENDM_UPDATE_RESULT, 0, reinterpret_cast<LPARAM>(payload))) {
                    delete payload;
                }
            }
        });
    }

    run_modal_loop(hwnd, parent, state.done);
    state.alive->store(false);

    if (state.hFont) DeleteObject(state.hFont);
    if (state.hFontBold) DeleteObject(state.hFontBold);
}

} // namespace win32
} // namespace opendm
