#include "core/download_queue.hpp"
#include "core/download_session.hpp"
#include "core/win32_unicode.hpp"
#include <curl/curl.h>
#include <cassert>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#ifdef ERROR
#undef ERROR
#endif
#include "ui_win32/dpi_helper.hpp"
#include "ui_win32/win32_assets.hpp"
#include "ui_win32/win32_download_complete_dialog.hpp"
#include "ui_win32/win32_main_window.hpp"
#define close_sock closesocket
#define SHUT_BOTH SD_BOTH
typedef int socklen_t;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#define close_sock close
#define SHUT_BOTH SHUT_RDWR
#endif

namespace fs = std::filesystem;

namespace {

class LocalPayloadServer {
public:
    explicit LocalPayloadServer(std::vector<uint8_t> payload)
        : payload_(std::move(payload)) {}

    ~LocalPayloadServer() { stop(); }

    bool start() {
        server_fd_ = static_cast<int>(socket(AF_INET, SOCK_STREAM, 0));
        if (server_fd_ < 0) return false;
        int opt = 1;
        setsockopt(server_fd_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(server_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            close_sock(server_fd_);
            server_fd_ = -1;
            return false;
        }
        if (listen(server_fd_, 16) < 0) {
            close_sock(server_fd_);
            server_fd_ = -1;
            return false;
        }
        sockaddr_in bound{};
        socklen_t len = sizeof(bound);
        if (getsockname(server_fd_, reinterpret_cast<sockaddr*>(&bound), &len) < 0) {
            close_sock(server_fd_);
            server_fd_ = -1;
            return false;
        }
        port_ = ntohs(bound.sin_port);
        running_ = true;
        thread_ = std::thread([this]() { serve(); });
        return true;
    }

    void stop() {
        if (!running_.exchange(false)) return;
        if (server_fd_ >= 0) {
            shutdown(server_fd_, SHUT_BOTH);
            close_sock(server_fd_);
            server_fd_ = -1;
        }
        if (thread_.joinable()) thread_.join();
    }

    int port() const { return port_; }

private:
    void serve() {
        while (running_) {
            sockaddr_in cli{};
            socklen_t clen = sizeof(cli);
            int cfd = static_cast<int>(accept(server_fd_, reinterpret_cast<sockaddr*>(&cli), &clen));
            if (cfd < 0) {
                if (!running_) break;
                continue;
            }
            std::thread([this, cfd]() {
                char buf[2048];
                int n = static_cast<int>(recv(cfd, buf, sizeof(buf) - 1, 0));
                if (n > 0) {
                    buf[n] = '\0';
                    std::string req(buf);
                    bool is_head = (req.rfind("HEAD ", 0) == 0);
                    std::ostringstream hdr;
                    hdr << "HTTP/1.1 200 OK\r\n"
                        << "Content-Length: " << payload_.size() << "\r\n"
                        << "Content-Type: application/octet-stream\r\n"
                        << "Accept-Ranges: none\r\n"
                        << "Connection: close\r\n\r\n";
                    std::string h = hdr.str();
                    send(cfd, h.data(), static_cast<int>(h.size()), 0);
                    if (!is_head && !payload_.empty()) {
                        send(cfd, reinterpret_cast<const char*>(payload_.data()),
                             static_cast<int>(payload_.size()), 0);
                    }
                }
                close_sock(cfd);
            }).detach();
        }
    }

    std::vector<uint8_t> payload_;
    std::atomic<bool> running_{false};
    int server_fd_{-1};
    int port_{0};
    std::thread thread_;
};

#ifdef _WIN32
struct CompleteWndEnumCtx {
    DWORD thread_id{0};
    std::vector<HWND> hwnds;
};

BOOL CALLBACK EnumCompleteWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<CompleteWndEnumCtx*>(lParam);
    if (GetWindowThreadProcessId(hwnd, nullptr) != ctx->thread_id) {
        return TRUE;
    }
    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, 128);
    if (wcscmp(cls, L"OpenDM_CompleteDialog") == 0) {
        ctx->hwnds.push_back(hwnd);
    }
    return TRUE;
}

std::vector<HWND> find_thread_complete_dialogs() {
    CompleteWndEnumCtx ctx{GetCurrentThreadId(), {}};
    EnumThreadWindows(ctx.thread_id, EnumCompleteWindowsProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.hwnds;
}

void pump_messages_ms(int ms) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < deadline) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
}
#endif

} // namespace

int main() {
#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    curl_global_init(CURL_GLOBAL_ALL);

    fs::path temp_root = fs::temp_directory_path() / "opendm_completion_test";
    std::error_code ec;
    fs::remove_all(temp_root, ec);
    fs::create_directories(temp_root, ec);

    std::string storage_path = opendm::sys::path_to_utf8(temp_root / "queue.json");
    opendm::QueueManager::instance().clear_all();
    opendm::QueueManager::instance().set_storage_path(storage_path);
    opendm::QueueManager::instance().set_show_completion_dialog(true);

    // 1. Test show_completion_dialog persistence
    std::cout << "[Test 1] QueueManager show_completion_dialog persistence..." << std::endl;
    assert(opendm::QueueManager::instance().is_show_completion_dialog() == true);
    opendm::QueueManager::instance().set_show_completion_dialog(false);
    assert(opendm::QueueManager::instance().save_to_file(storage_path));
    opendm::QueueManager::instance().set_show_completion_dialog(true);
    assert(opendm::QueueManager::instance().load_from_file(storage_path));
    assert(opendm::QueueManager::instance().is_show_completion_dialog() == false);
    opendm::QueueManager::instance().set_show_completion_dialog(true);
    opendm::QueueManager::instance().save_to_file(storage_path);
    std::cout << "  [PASS]" << std::endl;

    // 2. Test DownloadSession completion_serial_ across live completion & deserialization
    std::cout << "[Test 2] DownloadSession completion_serial_ lifecycle..." << std::endl;
    std::vector<uint8_t> payload(4096, 0x5A);
    LocalPayloadServer srv(payload);
    assert(srv.start());

    std::string dest1 = opendm::sys::path_to_utf8(temp_root / "file1.bin");
    std::string temp1 = opendm::sys::path_to_utf8(temp_root / "chunks1");
    std::string url1 = "http://127.0.0.1:" + std::to_string(srv.port()) + "/file1.bin";
    auto s1 = std::make_shared<opendm::DownloadSession>("comp_test_1", url1, dest1, temp1);
    assert(s1->get_completion_serial() == 0);
    assert(s1->start());

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (s1->get_status() != opendm::SessionStatus::COMPLETED &&
           s1->get_status() != opendm::SessionStatus::ERROR &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    assert(s1->get_status() == opendm::SessionStatus::COMPLETED);
    assert(s1->get_completion_serial() == 1);

    // Deserializing a completed session from disk must start with completion_serial == 0
    // so restarts do not replay completion dialogs.
    auto s1_reloaded = opendm::DownloadSession::deserialize(s1->serialize());
    assert(s1_reloaded != nullptr);
    assert(s1_reloaded->get_status() == opendm::SessionStatus::COMPLETED);
    assert(s1_reloaded->get_completion_serial() == 0);

    // Redownloading increments completion_serial_ to 2
    assert(s1->redownload());
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (s1->get_status() != opendm::SessionStatus::COMPLETED &&
           s1->get_status() != opendm::SessionStatus::ERROR &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    assert(s1->get_status() == opendm::SessionStatus::COMPLETED);
    assert(s1->get_completion_serial() == 2);
    std::cout << "  [PASS]" << std::endl;

#ifdef _WIN32
    HRESULT hr_com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    opendm::win32::DpiHelper::init_dpi_awareness();
    INITCOMMONCONTROLSEX iccex{sizeof(INITCOMMONCONTROLSEX),
        ICC_WIN95_CLASSES | ICC_COOL_CLASSES | ICC_BAR_CLASSES |
        ICC_USEREX_CLASSES | ICC_PROGRESS_CLASS | ICC_TAB_CLASSES |
        ICC_TREEVIEW_CLASSES | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&iccex);
    opendm::win32::Win32Assets::init_gdiplus();

    // 3. Test Win32DownloadCompleteDialog single -> multi consolidation & deduplication
    std::cout << "[Test 3] Win32DownloadCompleteDialog consolidation & deduplication..." << std::endl;
    {
        opendm::win32::Win32DownloadCompleteDialog dlg;
        dlg.add_completed_item(nullptr, {"id_a", dest1, 4096});
        assert(dlg.is_open());
        assert(dlg.item_count() == 1);
        HWND hwnd_first = dlg.get_hwnd();
        assert(hwnd_first != nullptr);
        assert(find_thread_complete_dialogs().size() == 1);

        // Duplicate session_id must NOT open a 2nd window or add a duplicate item
        dlg.add_completed_item(nullptr, {"id_a", dest1, 4096});
        assert(dlg.get_hwnd() == hwnd_first);
        assert(dlg.item_count() == 1);
        assert(find_thread_complete_dialogs().size() == 1);

        // Adding 2 more distinct items keeps the SAME HWND and consolidates into 3 items
        std::string dest2 = opendm::sys::path_to_utf8(temp_root / "file2.zip");
        std::string dest3 = opendm::sys::path_to_utf8(temp_root / "file3.mp4");
        dlg.add_completed_item(nullptr, {"id_b", dest2, 8192});
        dlg.add_completed_item(nullptr, {"id_c", dest3, 16384});
        assert(dlg.get_hwnd() == hwnd_first);
        assert(dlg.item_count() == 3);
        assert(find_thread_complete_dialogs().size() == 1);

        wchar_t title_buf[128]{};
        GetWindowTextW(hwnd_first, title_buf, 128);
        assert(std::wstring(title_buf) == L"3 downloads complete");

        dlg.close();
        pump_messages_ms(50);
        assert(!dlg.is_open());
        assert(find_thread_complete_dialogs().empty());
    }
    std::cout << "  [PASS]" << std::endl;

    // 4. End-to-end regression test: minimized Win32MainWindow + Win32ProgressDialog +
    //    multiple simultaneous completions -> strictly ONE OpenDM_CompleteDialog window!
    std::cout << "[Test 4] Minimized Win32MainWindow + Win32ProgressDialog no-double & consolidation..." << std::endl;
    {
        opendm::QueueManager::instance().clear_all();
        opendm::win32::Win32MainWindow main_win(GetModuleHandleW(nullptr));
        ShowWindow(main_win.get_hwnd(), SW_MINIMIZE);
        pump_messages_ms(60);

        std::string dest_a = opendm::sys::path_to_utf8(temp_root / "e2e_a.bin");
        std::string dest_b = opendm::sys::path_to_utf8(temp_root / "e2e_b.bin");
        std::string url_a = "http://127.0.0.1:" + std::to_string(srv.port()) + "/e2e_a.bin";
        std::string url_b = "http://127.0.0.1:" + std::to_string(srv.port()) + "/e2e_b.bin";

        auto sess_a = std::make_shared<opendm::DownloadSession>(
            "e2e_a", url_a, dest_a, opendm::sys::path_to_utf8(temp_root / "chunks_a"));
        auto sess_b = std::make_shared<opendm::DownloadSession>(
            "e2e_b", url_b, dest_b, opendm::sys::path_to_utf8(temp_root / "chunks_b"));

        opendm::QueueManager::instance().get_main_queue().add_session(sess_a, true, false);
        opendm::QueueManager::instance().get_main_queue().add_session(sess_b, true, false);

        // Open Win32ProgressDialog while main window is minimized (prog_owner == nullptr!)
        main_win.show_progress_dialog(sess_a);
        main_win.show_progress_dialog(sess_b);

        // Pump UI timers until both sessions finish and completion dialog updates
        auto ui_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < ui_deadline) {
            pump_messages_ms(120);
            if (sess_a->get_status() == opendm::SessionStatus::COMPLETED &&
                sess_b->get_status() == opendm::SessionStatus::COMPLETED) {
                pump_messages_ms(600);
                break;
            }
        }
        assert(sess_a->get_status() == opendm::SessionStatus::COMPLETED);
        assert(sess_b->get_status() == opendm::SessionStatus::COMPLETED);

        auto open_dlgs = find_thread_complete_dialogs();
        assert(open_dlgs.size() == 1);

        wchar_t title_buf[128]{};
        GetWindowTextW(open_dlgs[0], title_buf, 128);
        assert(std::wstring(title_buf) == L"2 downloads complete");

        // Pump extra timer ticks and verify no second dialog spawns
        pump_messages_ms(600);
        assert(find_thread_complete_dialogs().size() == 1);

        // Close via WM_CLOSE and verify none remain
        SendMessageW(open_dlgs[0], WM_CLOSE, 0, 0);
        pump_messages_ms(500);
        assert(find_thread_complete_dialogs().empty());

        DestroyWindow(main_win.get_hwnd());
        pump_messages_ms(50);
    }
    std::cout << "  [PASS]" << std::endl;

    opendm::win32::Win32Assets::shutdown_gdiplus();
    if (SUCCEEDED(hr_com)) CoUninitialize();
#endif

    srv.stop();
    opendm::QueueManager::instance().clear_all();
    fs::remove_all(temp_root, ec);
    curl_global_cleanup();
#ifdef _WIN32
    WSACleanup();
#endif
    std::cout << "=== All completion dialog tests PASSED ===" << std::endl;
    return 0;
}
