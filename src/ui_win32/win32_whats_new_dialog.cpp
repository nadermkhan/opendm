#include "win32_whats_new_dialog.hpp"
#include "dpi_helper.hpp"
#include "win32_dialogs_common.hpp"
#include "../core/update_checker.hpp"
#include "../core/win32_unicode.hpp"
#include <shellapi.h>

namespace opendm {
namespace win32 {

namespace {

constexpr int IDC_WN_TOGGLE   = 721;
constexpr int IDC_WN_RELEASES = 722;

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

struct WhatsNewState {
    HWND hwnd{nullptr};
    HWND hEdit{nullptr};
    HWND hBtnToggle{nullptr};
    HFONT hFont{nullptr};
    HFONT hFontBold{nullptr};
    bool showing_full{false};
    bool done{false};
};

void refresh_notes(WhatsNewState* state) {
    std::string raw = state->showing_full
        ? UpdateChecker::get_full_bundled_changelog()
        : UpdateChecker::get_bundled_whats_new(OPENDM_VERSION_STR);
    if (raw.empty()) {
        raw = "No release notes are bundled for OpenDM " + std::string(OPENDM_VERSION_STR) + ".";
    }
    std::string formatted = UpdateChecker::format_notes_plain_text(raw);
    SetWindowTextW(state->hEdit, to_crlf_wide(formatted).c_str());
    SetWindowTextW(state->hBtnToggle,
        state->showing_full ? L"This Version Only" : L"Full Changelog");
}

LRESULT CALLBACK WhatsNewWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<WhatsNewState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            state = reinterpret_cast<WhatsNewState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            state->hwnd = hwnd;
            return 0;
        }
        case WM_COMMAND: {
            if (!state) break;
            int id = LOWORD(wParam);
            if (id == IDC_WN_TOGGLE) {
                state->showing_full = !state->showing_full;
                refresh_notes(state);
                return 0;
            }
            if (id == IDC_WN_RELEASES) {
                ShellExecuteW(hwnd, L"open", sys::utf8_to_wide(OPENDM_RELEASES_URL).c_str(),
                              nullptr, nullptr, SW_SHOWNORMAL);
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

void Win32WhatsNewDialog::show(HWND parent, bool full_history) {
    WhatsNewState state;
    state.showing_full = full_history;
    UINT dpi = DpiHelper::get_dpi(parent);
    state.hFont = DpiHelper::create_font(9, FW_NORMAL, false, dpi);
    state.hFontBold = DpiHelper::create_font(11, FW_BOLD, false, dpi);

    static bool s_registered = false;
    const wchar_t* className = L"OpenDM_WhatsNewDialog";
    if (!s_registered) {
        WNDCLASSEXW wc = {sizeof(WNDCLASSEXW)};
        wc.lpfnWndProc = WhatsNewWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = className;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        s_registered = true;
    }

    std::wstring title = sys::utf8_to_wide("What's New in OpenDM " + std::string(OPENDM_VERSION_STR));
    int dlg_w = DpiHelper::scale(580, dpi);
    int dlg_h = DpiHelper::scale(440, dpi);
    int x = 0, y = 0;
    compute_centered_pos(parent, dlg_w, dlg_h, x, y);

    HWND hwnd = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        className,
        title.c_str(),
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, dlg_w, dlg_h,
        parent, nullptr, GetModuleHandleW(nullptr), &state);

    RECT rc{};
    GetClientRect(hwnd, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    int pad = DpiHelper::scale(16, dpi);
    int inner_w = cw - pad * 2;

    HWND hTitle = CreateWindowExW(0, L"STATIC", title.c_str(),
        WS_CHILD | WS_VISIBLE, pad, pad, inner_w, DpiHelper::scale(24, dpi),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hTitle, WM_SETFONT, (WPARAM)state.hFontBold, TRUE);

    int btn_h = DpiHelper::scale(26, dpi);
    int btn_y = ch - pad - btn_h;
    int notes_y = pad + DpiHelper::scale(32, dpi);
    int notes_h = btn_y - notes_y - DpiHelper::scale(12, dpi);

    state.hEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        pad, notes_y, inner_w, notes_h,
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hEdit, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    state.hBtnToggle = CreateWindowExW(0, L"BUTTON", L"Full Changelog",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        pad, btn_y, DpiHelper::scale(125, dpi), btn_h,
        hwnd, (HMENU)IDC_WN_TOGGLE, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(state.hBtnToggle, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    HWND hBtnRel = CreateWindowExW(0, L"BUTTON", L"GitHub Releases",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        pad + DpiHelper::scale(133, dpi), btn_y, DpiHelper::scale(120, dpi), btn_h,
        hwnd, (HMENU)IDC_WN_RELEASES, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hBtnRel, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    int close_w = DpiHelper::scale(84, dpi);
    HWND hBtnClose = CreateWindowExW(0, L"BUTTON", L"Close",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        cw - pad - close_w, btn_y, close_w, btn_h,
        hwnd, (HMENU)IDOK, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hBtnClose, WM_SETFONT, (WPARAM)state.hFont, TRUE);

    refresh_notes(&state);
    run_modal_loop(hwnd, parent, state.done);

    if (state.hFont) DeleteObject(state.hFont);
    if (state.hFontBold) DeleteObject(state.hFontBold);
}

} // namespace win32
} // namespace opendm
