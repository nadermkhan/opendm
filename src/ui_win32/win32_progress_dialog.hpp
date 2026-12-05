#pragma once

#include <windows.h>
#include <commctrl.h>
#include <memory>
#include <string>
#include "../core/download_session.hpp"

namespace opendm {
namespace win32 {

class Win32ProgressDialog {
public:
    explicit Win32ProgressDialog(std::shared_ptr<DownloadSession> session,
                                 HWND parent = nullptr,
                                 HWND notify_hwnd = nullptr);
    ~Win32ProgressDialog();

    void show();
    void close();
    HWND get_hwnd() const { return hwnd_; }

    bool save_snapshot(const std::string& filename);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK VisualizerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void setup_ui();
    void update_ui();
    void on_pause_resume();
    void on_cancel();

    std::shared_ptr<DownloadSession> session_;
    HWND parent_{nullptr};
    HWND notify_hwnd_{nullptr};
    HWND hwnd_{nullptr};

    HWND hStaticStatus_{nullptr};
    HWND hStaticSize_{nullptr};
    HWND hStaticDownloaded_{nullptr};
    HWND hStaticSpeed_{nullptr};
    HWND hStaticEta_{nullptr};
    HWND hStaticResume_{nullptr};
    HWND hProgressBar_{nullptr};
    HWND hVisualizer_{nullptr};
    HWND hListConns_{nullptr};
    HWND hBtnPauseResume_{nullptr};
    HWND hBtnCancel_{nullptr};

    HFONT hFont_{nullptr};
    HFONT hFontBold_{nullptr};
    UINT timer_id_{0};
    UINT dpi_{96};
    bool completed_notified_{false};

    // Cached values to prevent redundant SetWindowTextW flicker every 200ms
    std::string last_title_;
    std::string last_status_;
    std::string last_size_;
    std::string last_dl_;
    std::string last_speed_;
    std::string last_eta_;
    int last_resume_{-1};
    int last_pbar_pos_{-1};
    std::string last_btn_label_;
};

} // namespace win32
} // namespace opendm
