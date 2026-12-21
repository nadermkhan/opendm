#include "core/download_queue.hpp"
#include "core/download_session.hpp"
#include "core/batch_importer.hpp"
#include "core/media_muxer.hpp"
#include "core/site_logon.hpp"
#include "core/youtube_engine.hpp"
#include "core/native_host_setup.hpp"
#include "core/update_checker.hpp"
#include "core/win32_unicode.hpp"
#include "cli/cli_parser.hpp"
#include "ipc/ipc_server.hpp"
#include <nlohmann/json.hpp>

#ifdef _WIN32
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#ifdef ERROR
#undef ERROR
#endif
#include "ui_win32/win32_main_window.hpp"
#include "ui_win32/win32_about_dialog.hpp"
#include "ui_win32/win32_download_info_dialog.hpp"
#include "ui_win32/win32_progress_dialog.hpp"
#include "ui_win32/dpi_helper.hpp"
#include "ui_win32/win32_assets.hpp"
#include "ui_win32/resource.h"
#else
#include "ui/main_window.hpp"
#include "ui/about_dialog.hpp"
#include "ui/download_info_dialog.hpp"
#include "ui/progress_dialog.hpp"
#include <fcntl.h>
#include <gtk/gtk.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <curl/curl.h>
#include <filesystem>
#include <iostream>
#include <chrono>
#include <thread>
#include <csignal>
#include <atomic>
#include <cstdio>
#include <vector>

namespace {
std::atomic<bool> g_shutdown_requested{false};

void signal_handler(int) {
    g_shutdown_requested = true;
}

#ifdef _WIN32
void ensure_console_attached_if_needed() {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD ftype = (hOut && hOut != INVALID_HANDLE_VALUE) ? GetFileType(hOut) : FILE_TYPE_UNKNOWN;
    if (ftype == FILE_TYPE_UNKNOWN) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            std::freopen("CONOUT$", "w", stdout);
            std::freopen("CONOUT$", "w", stderr);
            std::freopen("CONIN$", "r", stdin);
            std::ios::sync_with_stdio();
        }
    }
}
#endif
}

int main(int argc, char* argv[]) {
#ifndef _WIN32
    // Ensure child exit status is reapable via waitpid() even if launched by a parent with SIG_IGN.
    std::signal(SIGCHLD, SIG_DFL);
#endif
    // Initialize libcurl
    curl_global_init(CURL_GLOBAL_ALL);

#ifdef _WIN32
    std::vector<std::string> utf8_args = opendm::sys::get_cli_args_utf8(argc, argv);
    std::vector<char*> utf8_argv;
    utf8_argv.reserve(utf8_args.size());
    for (auto& s : utf8_args) {
        utf8_argv.push_back(s.data());
    }
    opendm::CliOptions opts = opendm::CliParser::parse(static_cast<int>(utf8_argv.size()), utf8_argv.data());
#else
    opendm::CliOptions opts = opendm::CliParser::parse(argc, argv);
#endif

    if (opts.show_help) {
#ifdef _WIN32
        ensure_console_attached_if_needed();
#endif
        opendm::CliParser::print_help(
#ifdef _WIN32
            utf8_args.empty() ? argv[0] : utf8_args[0].c_str()
#else
            argv[0]
#endif
        );
        curl_global_cleanup();
        return 0;
    }

    if (opts.show_version) {
#ifdef _WIN32
        ensure_console_attached_if_needed();
#endif
        opendm::CliParser::print_version();
        curl_global_cleanup();
        return 0;
    }

    if (opts.check_update) {
#ifdef _WIN32
        ensure_console_attached_if_needed();
#endif
        opendm::UpdateCheckOptions uopts;
        uopts.current_version = OPENDM_VERSION_STR;
        auto info = opendm::UpdateChecker::check_for_updates(uopts);
        int exit_code = 0;
        if (info.status == opendm::UpdateCheckStatus::UpdateAvailable ||
            info.status == opendm::UpdateCheckStatus::Skipped) {
            std::cout << "Update available: " << info.current_version
                      << " -> " << info.latest_version << "\n";
            if (!info.asset_name.empty()) {
                std::cout << "Package: " << info.asset_name << "\n";
            }
            if (!info.asset_url.empty()) {
                std::cout << "Download: " << info.asset_url << "\n";
            }
            if (!info.asset_sha256.empty()) {
                std::cout << "SHA-256: " << info.asset_sha256 << "\n";
            }
            if (!info.release_url.empty()) {
                std::cout << "Release: " << info.release_url << "\n";
            }
            exit_code = 10;
        } else if (info.status == opendm::UpdateCheckStatus::UpToDate ||
                   info.status == opendm::UpdateCheckStatus::NotModified) {
            std::cout << "OpenDM " << info.current_version << " is up to date.\n";
            exit_code = 0;
        } else {
            std::cerr << "Update check failed (" << opendm::UpdateChecker::status_to_string(info.status)
                      << "): " << info.error_message << "\n";
            exit_code = 1;
        }
        curl_global_cleanup();
        return exit_code;
    }

    if (opts.register_native_host) {
#ifdef _WIN32
        ensure_console_attached_if_needed();
#endif
        auto reg = opendm::register_native_messaging_hosts();
        if (reg.ok) {
            std::cout << "Registered OpenDM native messaging host for "
                      << reg.registered_targets.size() << " target(s):\n";
            for (const auto& t : reg.registered_targets) {
                std::cout << "  - " << t << "\n";
            }
            if (!reg.chrome_manifest_path.empty()) {
                std::cout << "Chromium manifest: " << reg.chrome_manifest_path << "\n";
            }
            if (!reg.firefox_manifest_path.empty()) {
                std::cout << "Firefox manifest:  " << reg.firefox_manifest_path << "\n";
            }
        } else {
            std::cerr << "Failed to register OpenDM native messaging host: "
                      << reg.error_message << std::endl;
        }
        curl_global_cleanup();
        return reg.ok ? 0 : 1;
    }

    // Try communicating with an existing instance if URL or action provided (skip if screenshot or local CLI playlist/quality requested)
    bool local_cli_yt = !opts.show_gui && !opts.url.empty() &&
        (opts.force_playlist || !opts.quality.empty() || opendm::YouTubeEngine::is_playlist_url(opts.url));
    if ((!opts.url.empty() || opts.start_queue) && opts.screenshot_path.empty() && !local_cli_yt) {
        nlohmann::json req_json;
        if (!opts.url.empty()) {
            req_json["action"] = "download";
            req_json["url"] = opts.url;
            if (!opts.path.empty()) req_json["path"] = opts.path;
            if (!opts.filename.empty()) req_json["filename"] = opts.filename;
            if (opts.add_only) req_json["add_only"] = "true";
            if (opts.force_playlist) req_json["force_playlist"] = "true";
            if (opts.connections > 0) req_json["connections"] = std::to_string(opts.connections);
            if (opts.speed_limit_kb > 0) req_json["speed_limit"] = std::to_string(opts.speed_limit_kb);
        } else if (opts.start_queue) {
            req_json["action"] = "start_queue";
        }

        int connect_attempts = 20;
#ifdef _WIN32
        if (HANDLE hExisting = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\OpenDM_MainInstanceMutex")) {
            CloseHandle(hExisting);
            connect_attempts = 80;
        }
#endif
        std::string resp = opendm::IpcServer::send_command(
            req_json.dump(),
            opendm::IpcServer::DEFAULT_SOCKET_PATH,
            connect_attempts);
        if (resp.find("Could not connect") == std::string::npos && !resp.empty()) {
#ifdef _WIN32
            if (!opts.show_gui) ensure_console_attached_if_needed();
#endif
            std::cout << "Forwarded request to running OpenDM instance: " << resp << std::endl;
            curl_global_cleanup();
            return 0;
        }
    }

#ifdef _WIN32
    struct InstanceMutexGuard {
        HANDLE handle{nullptr};
        ~InstanceMutexGuard() {
            if (handle) CloseHandle(handle);
        }
    } instance_mutex;

    if (opts.show_gui && opts.screenshot_path.empty()) {
        instance_mutex.handle = CreateMutexW(nullptr, FALSE, L"Local\\OpenDM_MainInstanceMutex");
        if (instance_mutex.handle && GetLastError() == ERROR_ALREADY_EXISTS) {
            if (!opts.start_background) {
                opendm::IpcServer::send_command(
                    "{\"action\":\"present\"}",
                    opendm::IpcServer::DEFAULT_SOCKET_PATH,
                    40);
            }
            curl_global_cleanup();
            return 0;
        }
    }
#endif

#ifndef _WIN32
    struct PosixInstanceLock {
        int fd{-1};
        ~PosixInstanceLock() {
            if (fd >= 0) {
                flock(fd, LOCK_UN);
                close(fd);
            }
        }
    } posix_instance_lock;

    if (opts.show_gui && opts.screenshot_path.empty()) {
        std::string xdg_rt = opendm::sys::get_env_utf8("XDG_RUNTIME_DIR");
        std::string lock_file = !xdg_rt.empty() ? (xdg_rt + "/opendm.instance.lock") : "/tmp/opendm.instance.lock";
        posix_instance_lock.fd = open(lock_file.c_str(), O_CREAT | O_RDWR, 0600);
        if (posix_instance_lock.fd >= 0 && flock(posix_instance_lock.fd, LOCK_EX | LOCK_NB) != 0) {
            if (!opts.start_background) {
                opendm::IpcServer::send_command(
                    "{\"action\":\"present\"}",
                    opendm::IpcServer::DEFAULT_SOCKET_PATH,
                    40);
            }
            curl_global_cleanup();
            return 0;
        }
    }
#endif

    // Load persisted download state from disk
    opendm::QueueManager::instance().load_from_file();

    // Process batch file import (.ef2 or text file)
    if (!opts.import_file.empty()) {
        std::string err;
        auto items = opendm::BatchImporter::import_file(opts.import_file, err);
        if (items.empty()) {
#ifdef _WIN32
            if (!opts.show_gui) ensure_console_attached_if_needed();
#endif
            std::cerr << "Failed to import batch file: " << err << std::endl;
        } else {
            std::cout << "Imported " << items.size() << " downloads from " << opts.import_file << std::endl;
            std::string fallback_dir = !opts.path.empty() ? opts.path
                : (!opendm::QueueManager::instance().get_default_save_dir().empty()
                    ? opendm::QueueManager::instance().get_default_save_dir()
                    : opendm::sys::get_downloads_dir_utf8());
            for (const auto& item : items) {
                std::string dest_dir = item.path.empty() ? fallback_dir : item.path;
                std::string item_fn = (item.filename.empty() || item.filename == "download.bin")
                    ? opendm::DownloadSession::extract_filename_from_url(item.url)
                    : opendm::DownloadSession::sanitize_filename(opendm::DownloadSession::url_decode(item.filename));
                std::string dest_file = opendm::sys::path_to_utf8(
                    opendm::sys::path_from_utf8(dest_dir) / opendm::sys::path_from_utf8(item_fn));
                dest_file = opendm::QueueManager::instance().make_unique_destination_path(dest_file);
                static std::atomic<uint64_t> counter{1};
                std::string id = "import_" + std::to_string(std::time(nullptr)) + "_" + std::to_string(counter.fetch_add(1));
                auto s = std::make_shared<opendm::DownloadSession>(id, item.url, dest_file);
                opendm::SiteLogonManager::instance().apply_to_session(*s, item.url);
                if (!item.referer.empty()) s->set_header("Referer", item.referer);
                if (!item.cookies.empty()) s->set_header("Cookie", item.cookies);
                if (!item.user_agent.empty()) s->set_header("User-Agent", item.user_agent);
                opendm::QueueManager::instance().get_main_queue().add_session(s, opts.start_queue);
            }
        }
    }

    // Configure IPC server; Win32 GUI starts listening after HWND and callbacks are bound
    opendm::IpcServer ipc_server;
    ipc_server.set_gui_mode(opts.show_gui);
#ifdef _WIN32
    if (!opts.show_gui) {
        ipc_server.start();
    }
#else
    ipc_server.start();
#endif

    // Signal handlers for graceful exit
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    int exit_code = 0;

    if (!opts.show_gui) {
#ifdef _WIN32
        ensure_console_attached_if_needed();
#endif
        // Headless / CLI / Daemon mode
        std::cout << "OpenDM running in CLI/background mode." << std::endl;

        if (!opts.url.empty()) {
            const auto url_kind = opendm::YouTubeEngine::classify_url(opts.url);
            const bool run_as_playlist =
                (url_kind == opendm::YouTubeUrlKind::PURE_PLAYLIST) ||
                (url_kind == opendm::YouTubeUrlKind::VIDEO_IN_PLAYLIST && opts.force_playlist);

            if (url_kind == opendm::YouTubeUrlKind::UNSUPPORTED_MIX ||
                url_kind == opendm::YouTubeUrlKind::UNSUPPORTED_PRIVATE) {
                std::cerr << (url_kind == opendm::YouTubeUrlKind::UNSUPPORTED_MIX
                    ? "Dynamic YouTube Mix playlists (RD...) are unbounded and cannot be downloaded as playlists."
                    : "Private account playlists (Watch Later / Liked Videos) require login and are not supported.")
                          << std::endl;
                curl_global_cleanup();
                return 1;
            }

            if (run_as_playlist) {
                std::cout << "Detected YouTube playlist URL. Fetching playlist items..." << std::endl;
                opendm::YouTubePlaylistInfo pl_info;
                std::string pl_err;
                bool ok = opendm::YouTubeEngine::extract_playlist_info(
                    opts.url, pl_info, &pl_err,
                    [](int fetched, int total) {
                        std::cout << "\rFetching playlist metadata: " << fetched
                                  << (total > 0 ? (" / " + std::to_string(total)) : "") << " items..." << std::flush;
                        return !g_shutdown_requested.load();
                    },
                    nullptr);
                std::cout << std::endl;
                if (!ok) {
                    std::cerr << "OpenDM YouTube Playlist extraction failed: " << pl_err << std::endl;
                    curl_global_cleanup();
                    return 1;
                }

                opendm::PlaylistEnqueueRequest pl_req;
                pl_req.playlist_id = pl_info.playlist_id;
                pl_req.playlist_title = pl_info.title;
                pl_req.items = std::move(pl_info.items);
                pl_req.quality = opendm::quality_preset_from_string(opts.quality);
                pl_req.base_dir = opts.path;
                pl_req.create_subfolder = true;
                pl_req.prefix_index = true;
                pl_req.add_only = opts.add_only;
                pl_req.max_connections = opts.connections;

                auto enq = opendm::QueueManager::instance().enqueue_youtube_playlist(pl_req);
                std::cout << "Playlist \"" << pl_info.title << "\": queued " << enq.queued_count
                          << " items to " << enq.target_dir
                          << " (skipped unavailable=" << enq.skipped_unplayable
                          << ", duplicates=" << enq.skipped_duplicates << ")" << std::endl;

                if (!opts.add_only && !enq.session_ids.empty()) {
                    while (!g_shutdown_requested) {
                        size_t done_count = 0;
                        size_t err_count = 0;
                        for (const auto& sid : enq.session_ids) {
                            auto s = opendm::QueueManager::instance().find_session(sid);
                            if (!s) {
                                done_count++;
                                continue;
                            }
                            auto st = s->get_status();
                            if (st == opendm::SessionStatus::COMPLETED) {
                                done_count++;
                            } else if (st == opendm::SessionStatus::ERROR) {
                                done_count++;
                                err_count++;
                            }
                        }
                        std::cout << "\rPlaylist progress: " << done_count << " / " << enq.session_ids.size()
                                  << " completed (errors: " << err_count << ")    " << std::flush;
                        if (done_count >= enq.session_ids.size()) {
                            if (err_count > 0) exit_code = 1;
                            break;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(400));
                    }
                    std::cout << std::endl;
                }
            } else {
                std::string download_url = opts.url;
                std::string audio_stream_url;
                std::string user_agent;
                std::string default_fname = opendm::DownloadSession::extract_filename_from_url(opts.url);

                if (opendm::YouTubeEngine::is_youtube_url(opts.url)) {
                    std::cout << "Detected YouTube video URL. Analyzing streams via OpenDM Native Engine..." << std::endl;
                    opendm::YouTubeVideoInfo yt_info;
                    std::string yt_err;
                    bool ok = opendm::YouTubeEngine::extract_video_info(opts.url, yt_info, &yt_err);
                    if (!ok || !yt_info.has_playable_formats()) {
                        std::cerr << "OpenDM YouTube Engine extraction failed: " << (yt_err.empty() ? "No playable formats found" : yt_err) << std::endl;
                        curl_global_cleanup();
                        return 1;
                    }

                    std::cout << "  Title: " << yt_info.title << std::endl;
                    std::cout << "  Author: " << yt_info.author << std::endl;
                    std::cout << "  Duration: " << opendm::YouTubeEngine::format_duration(yt_info.duration_seconds) << std::endl;
                    std::cout << "  Engine Client: " << yt_info.client_used << std::endl;

                    const opendm::YouTubeQualityPreset preset = opendm::quality_preset_from_string(opts.quality);
                    const bool ffmpeg_ok = !opendm::MediaMuxer::find_ffmpeg().empty();
                    opendm::YouTubeFormat sel_v, sel_a;
                    bool is_muxed = false;
                    if (opendm::YouTubeEngine::select_format_for_preset(yt_info, preset, ffmpeg_ok, sel_v, sel_a, is_muxed)) {
                        if (sel_v.url.empty() && !sel_a.url.empty()) {
                            download_url = sel_a.url;
                            user_agent = sel_a.user_agent;
                            default_fname = yt_info.title + "." + (sel_a.container == "WEBM" ? "webm" : "m4a");
                            std::cout << "  Selected: Audio (" << opendm::YouTubeEngine::format_bitrate(sel_a.bitrate) << ")" << std::endl;
                        } else if (is_muxed) {
                            download_url = sel_v.url;
                            audio_stream_url = sel_a.url;
                            user_agent = sel_v.user_agent.empty() ? sel_a.user_agent : sel_v.user_agent;
                            default_fname = yt_info.title + "." + (sel_v.container == "MP4" ? "mp4" : "mkv");
                            std::cout << "  Selected: " << sel_v.quality_label << " (" << sel_v.container << ") + Audio ("
                                      << opendm::YouTubeEngine::format_bitrate(sel_a.bitrate) << ") [Auto-Muxing]" << std::endl;
                        } else {
                            download_url = sel_v.url;
                            user_agent = sel_v.user_agent;
                            default_fname = yt_info.title + "." + (sel_v.container == "WEBM" ? "webm" : "mp4");
                            std::cout << "  Selected: " << sel_v.quality_label << " (" << sel_v.container << " - Progressive)" << std::endl;
                        }
                    }

                    default_fname = opendm::DownloadSession::sanitize_filename(default_fname);
                }

                std::string dest_dir = !opts.path.empty() ? opts.path
                    : (!opendm::QueueManager::instance().get_default_save_dir().empty()
                        ? opendm::QueueManager::instance().get_default_save_dir()
                        : ".");
                std::string chosen_fn = opts.filename.empty()
                    ? default_fname
                    : opendm::DownloadSession::sanitize_filename(opts.filename);
                std::string dest_file = opendm::sys::path_to_utf8(
                    opendm::sys::path_from_utf8(dest_dir) / opendm::sys::path_from_utf8(chosen_fn));
                
                auto session = std::make_shared<opendm::DownloadSession>("cli_task", download_url, dest_file);
                if (!audio_stream_url.empty()) {
                    session->set_audio_stream_url(audio_stream_url);
                }
                if (!user_agent.empty()) {
                    session->set_header("User-Agent", user_agent);
                }
                session->set_header("Referer", "https://www.youtube.com/");
                opendm::SiteLogonManager::instance().apply_to_session(*session, download_url);
                session->set_max_connections(opts.connections);
                if (opts.speed_limit_kb > 0) {
                    session->set_speed_limit(opts.speed_limit_kb * 1024);
                    session->enable_speed_limit(true);
                }

                opendm::QueueManager::instance().get_main_queue().add_session(session, !opts.add_only);

                if (!opts.add_only) {
                    // Monitor progress in terminal
                    while (!g_shutdown_requested &&
                           session->get_status() != opendm::SessionStatus::COMPLETED &&
                           session->get_status() != opendm::SessionStatus::ERROR) {
                        auto p = session->get_progress();
                        std::cout << "\rProgress: " << static_cast<int>(p.progress_fraction * 100)
                                  << "% [" << (p.downloaded_bytes / 1024) << " KB / " << (p.total_size / 1024) << " KB] "
                                  << "Speed: " << (p.speed_bytes_per_sec / 1024) << " KB/s "
                                  << "Active conns: " << p.active_connections << "    " << std::flush;
                        std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    }
                    std::cout << std::endl;
                    if (session->get_status() == opendm::SessionStatus::COMPLETED) {
                        std::cout << "Download completed successfully: " << dest_file << std::endl;
                    } else if (session->get_status() == opendm::SessionStatus::ERROR) {
                        std::cerr << "Download failed: " << session->get_progress().error_message << std::endl;
                        exit_code = 1;
                    }
                }
            }
        } else if (opts.is_daemon) {
            std::cout << "OpenDM daemon active on " << opendm::IpcServer::DEFAULT_SOCKET_PATH << std::endl;
            while (!g_shutdown_requested) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
        }
    } else {
#ifdef _WIN32
        // Win32 API GUI Mode with Common Controls v6, DPI v2, and COM apartment initialization
        HRESULT hr_com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        opendm::win32::DpiHelper::init_dpi_awareness();

        INITCOMMONCONTROLSEX iccex = {sizeof(INITCOMMONCONTROLSEX)};
        iccex.dwICC = ICC_WIN95_CLASSES | ICC_COOL_CLASSES | ICC_BAR_CLASSES |
                      ICC_USEREX_CLASSES | ICC_PROGRESS_CLASS | ICC_TAB_CLASSES |
                      ICC_TREEVIEW_CLASSES | ICC_LISTVIEW_CLASSES;
        InitCommonControlsEx(&iccex);

        opendm::win32::Win32Assets::init_gdiplus();

        auto main_win = std::make_unique<opendm::win32::Win32MainWindow>(GetModuleHandleW(nullptr));
        if (opts.start_background && main_win->get_hwnd()) {
            ShowWindow(main_win->get_hwnd(), SW_SHOWMINNOACTIVE);
        } else {
            main_win->present();
        }

        if (main_win->get_hwnd()) {
            ipc_server.set_download_prompt_callback([win = main_win.get()](const opendm::DownloadPromptInfo& info) {
                // Invoked on the IPC server thread: marshal to the UI thread. Creating
                // windows / modal dialogs from a worker thread freezes and crashes Win32.
                win->post_prompt_download(info);
            });
            ipc_server.set_present_callback([win = main_win.get()]() {
                win->post_present();
            });
        }
        ipc_server.start();

        // Silently register browser native messaging manifests once on startup if opendm-native-host.exe is present
        if (opts.screenshot_path.empty() && !opendm::is_native_host_registered()) {
            std::filesystem::path host_exe =
                opendm::sys::path_from_utf8(opendm::sys::get_exe_dir_utf8()) / "opendm-native-host.exe";
            std::error_code ec;
            if (std::filesystem::exists(host_exe, ec)) {
                opendm::register_native_messaging_hosts();
            }
        }

        if (opts.start_queue) {
            opendm::QueueManager::instance().get_main_queue().start_queue();
        }

        if (opts.speed_limit_kb > 0) {
            opendm::QueueManager::instance().enable_global_speed_limit(true);
            opendm::QueueManager::instance().set_global_speed_limit(opts.speed_limit_kb * 1024);
        }

        // Demo progress screenshot
        if (opts.url == "demo_progress" && !opts.screenshot_path.empty()) {
            std::string json_state = R"({
                "id": "demo_prog",
                "url": "https://www.internetdownloadmanager.com/video2/idm.ogv",
                "destination_path": "idm.ogv",
                "filename": "idm.ogv",
                "category": "Video",
                "total_size": 18607144960,
                "supports_ranges": true,
                "status": 2,
                "chunk_manager": {
                    "total_file_size": 18607144960,
                    "is_streaming": false,
                    "next_chunk_id": 6,
                    "chunks": [
                        {"id": 0, "start_offset": 0, "end_offset": 3101190826, "downloaded_bytes": 671744000, "status": 1, "temp_filepath": ""},
                        {"id": 1, "start_offset": 3101190827, "end_offset": 6202381653, "downloaded_bytes": 808895488, "status": 1, "temp_filepath": ""},
                        {"id": 2, "start_offset": 6202381654, "end_offset": 9303572480, "downloaded_bytes": 656000000, "status": 1, "temp_filepath": ""},
                        {"id": 3, "start_offset": 9303572481, "end_offset": 12404763307, "downloaded_bytes": 592000000, "status": 1, "temp_filepath": ""},
                        {"id": 4, "start_offset": 12404763308, "end_offset": 15505954134, "downloaded_bytes": 464000000, "status": 1, "temp_filepath": ""},
                        {"id": 5, "start_offset": 15505954135, "end_offset": 18607144959, "downloaded_bytes": 439999488, "status": 1, "temp_filepath": ""}
                    ]
                }
            })";
            auto mock_sess = opendm::DownloadSession::deserialize(json_state);
            if (!mock_sess) {
                mock_sess = std::make_shared<opendm::DownloadSession>("demo_prog", "https://www.internetdownloadmanager.com/video2/idm.ogv", "idm.ogv");
            }
            auto dlg = std::make_shared<opendm::win32::Win32ProgressDialog>(mock_sess, main_win->get_hwnd());
            dlg->show();
            for (int round = 0; round < 10; ++round) {
                MSG pmsg;
                while (PeekMessageW(&pmsg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&pmsg);
                    DispatchMessageW(&pmsg);
                }
                RedrawWindow(dlg->get_hwnd(), nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN | RDW_ERASENOW);
                Sleep(25);
            }
            dlg->save_snapshot(opts.screenshot_path);
            opendm::win32::Win32Assets::shutdown_gdiplus();
            opendm::QueueManager::instance().save_to_file();
            ipc_server.stop();
            curl_global_cleanup();
            return 0;
        }

        // Add URL prompt / screenshot
        if (!opts.url.empty() && !opts.screenshot_path.empty()) {
            opendm::DownloadPromptInfo prompt_info;
            prompt_info.url = opts.url;
            prompt_info.filename = opts.filename.empty() ? "idm_al.zip" : opts.filename;
            prompt_info.category = opendm::QueueManager::detect_category(prompt_info.filename);
            prompt_info.file_size = 38656; // 37.75 KB

            opendm::win32::Win32DownloadInfoDialog::save_snapshot(main_win->get_hwnd(), prompt_info, opts.screenshot_path);
            opendm::win32::Win32Assets::shutdown_gdiplus();
            opendm::QueueManager::instance().save_to_file();
            ipc_server.stop();
            curl_global_cleanup();
            return 0;
        }

        if (!opts.url.empty()) {
            main_win->add_download_url(opts.url, opts.path, opts.filename, !opts.add_only, opts.force_playlist);
        }

        if (opts.show_about || opts.show_appreciation) {
            if (!opts.screenshot_path.empty()) {
                opendm::win32::Win32AboutDialog::save_snapshot(main_win->get_hwnd(), opts.screenshot_path);
                opendm::win32::Win32Assets::shutdown_gdiplus();
                opendm::QueueManager::instance().save_to_file();
                ipc_server.stop();
                curl_global_cleanup();
                return 0;
            } else {
                opendm::win32::Win32AboutDialog::show(main_win->get_hwnd());
            }
        }

        if (!opts.screenshot_path.empty()) {
            UpdateWindow(main_win->get_hwnd());
            MSG pmsg;
            for (int i = 0; i < 30 && PeekMessageW(&pmsg, nullptr, 0, 0, PM_REMOVE); ++i) {
                TranslateMessage(&pmsg);
                DispatchMessageW(&pmsg);
            }
            main_win->save_snapshot(opts.screenshot_path);
            opendm::win32::Win32Assets::shutdown_gdiplus();
            opendm::QueueManager::instance().save_to_file();
            ipc_server.stop();
            curl_global_cleanup();
            return 0;
        }

        HACCEL hAccel = LoadAcceleratorsW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDR_MAIN_ACCEL));

        bool quit_posted = false;
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0)) {
            if (opts.exit_after_download && !quit_posted) {
                auto sessions = opendm::QueueManager::instance().get_main_queue().get_all_sessions();
                if (!sessions.empty()) {
                    bool all_done = true;
                    for (const auto& s : sessions) {
                        auto st = s->get_status();
                        if (st != opendm::SessionStatus::COMPLETED && st != opendm::SessionStatus::ERROR) {
                            all_done = false;
                            break;
                        }
                    }
                    if (all_done) {
                        quit_posted = true;
                        main_win->request_exit();
                    }
                }
            }
            // Only route keystrokes aimed at the main window (or its children) through
            // the accelerator table; otherwise e.g. pressing Del inside a progress
            // window would trigger "Delete download" in the main list.
            if (main_win->preprocess_message(&msg)) {
                continue;
            }
            HWND main_hwnd = main_win->get_hwnd();
            bool for_main = (msg.hwnd == main_hwnd) || IsChild(main_hwnd, msg.hwnd);
            if (!hAccel || !for_main || !TranslateAcceleratorW(main_hwnd, hAccel, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        ipc_server.stop();
        ipc_server.set_download_prompt_callback(nullptr);
        ipc_server.set_present_callback(nullptr);
        main_win.reset();
        opendm::win32::Win32Assets::shutdown_gdiplus();
        if (SUCCEEDED(hr_com)) CoUninitialize();
#else
        // GTK4 GUI Mode (Linux)
        GtkApplication* app = nullptr;
        if (!opts.screenshot_path.empty()) {
            app = gtk_application_new(nullptr, G_APPLICATION_NON_UNIQUE);
        } else {
            app = gtk_application_new("com.opendm.app", G_APPLICATION_DEFAULT_FLAGS);
        }

        struct AppContext {
            opendm::CliOptions opts;
            std::unique_ptr<opendm::MainWindow> main_win;
            opendm::IpcServer* ipc{nullptr};
        } ctx{opts, nullptr, &ipc_server};

        // Register quit action on app for Tasks -> Exit menubar item
        GSimpleAction* act_quit = g_simple_action_new("quit", nullptr);
        g_signal_connect(act_quit, "activate", G_CALLBACK(+[](GSimpleAction*, GVariant*, gpointer user_data) {
            auto* context = static_cast<AppContext*>(user_data);
            if (context && context->main_win) {
                context->main_win->request_quit();
            } else {
                g_application_quit(G_APPLICATION(g_application_get_default()));
            }
        }), &ctx);
        g_action_map_add_action(G_ACTION_MAP(app), G_ACTION(act_quit));

        g_signal_connect(app, "activate", (GCallback)(+[](GtkApplication* a, gpointer user_data) {
            auto* context = static_cast<AppContext*>(user_data);
            if (context->main_win) {
                context->main_win->present();
                return;
            }
            context->main_win = std::make_unique<opendm::MainWindow>(a);
            context->main_win->present();

            if (context->ipc) {
                context->ipc->set_download_prompt_callback([win = context->main_win.get()](const opendm::DownloadPromptInfo& info) {
                    win->prompt_download(info);
                });
                context->ipc->set_present_callback([win = context->main_win.get()]() {
                    win->present();
                });
            }

            if (context->opts.start_queue) {
                opendm::QueueManager::instance().get_main_queue().start_queue();
            }

            if (context->opts.speed_limit_kb > 0) {
                opendm::QueueManager::instance().enable_global_speed_limit(true);
                opendm::QueueManager::instance().set_global_speed_limit(context->opts.speed_limit_kb * 1024);
            }

            if (context->opts.exit_after_download) {
                g_timeout_add(500, +[](gpointer u) -> gboolean {
                    auto* c = static_cast<AppContext*>(u);
                    auto sessions = opendm::QueueManager::instance().get_main_queue().get_all_sessions();
                    if (sessions.empty()) return G_SOURCE_CONTINUE;
                    bool all_done = true;
                    for (const auto& s : sessions) {
                        auto st = s->get_status();
                        if (st != opendm::SessionStatus::COMPLETED && st != opendm::SessionStatus::ERROR) {
                            all_done = false;
                            break;
                        }
                    }
                    if (all_done) {
                        std::cout << "All downloads completed, exiting due to -q / --quit-after flag." << std::endl;
                        if (c && c->main_win) {
                            c->main_win->request_quit();
                        } else {
                            g_application_quit(G_APPLICATION(g_application_get_default()));
                        }
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                }, context);
            }

            if (context->opts.url == "demo_progress" && !context->opts.screenshot_path.empty()) {
                gtk_window_present(GTK_WINDOW(context->main_win->get_widget()));
                std::string json_state = R"({
                    "id": "demo_prog",
                    "url": "https://www.internetdownloadmanager.com/video2/idm.ogv",
                    "destination_path": "/home/nader/Downloads/Video/idm.ogv",
                    "filename": "idm.ogv",
                    "category": "Video",
                    "total_size": 18607144960,
                    "supports_ranges": true,
                    "status": 2,
                    "chunk_manager": {
                        "total_file_size": 18607144960,
                        "is_streaming": false,
                        "next_chunk_id": 6,
                        "chunks": [
                            {"id": 0, "start_offset": 0, "end_offset": 3101190826, "downloaded_bytes": 671744000, "status": 1, "temp_filepath": ""},
                            {"id": 1, "start_offset": 3101190827, "end_offset": 6202381653, "downloaded_bytes": 808895488, "status": 1, "temp_filepath": ""},
                            {"id": 2, "start_offset": 6202381654, "end_offset": 9303572480, "downloaded_bytes": 656000000, "status": 1, "temp_filepath": ""},
                            {"id": 3, "start_offset": 9303572481, "end_offset": 12404763307, "downloaded_bytes": 592000000, "status": 1, "temp_filepath": ""},
                            {"id": 4, "start_offset": 12404763308, "end_offset": 15505954134, "downloaded_bytes": 464000000, "status": 1, "temp_filepath": ""},
                            {"id": 5, "start_offset": 15505954135, "end_offset": 18607144959, "downloaded_bytes": 439999488, "status": 1, "temp_filepath": ""}
                        ]
                    }
                })";
                auto mock_sess = opendm::DownloadSession::deserialize(json_state);
                if (!mock_sess) {
                    mock_sess = std::make_shared<opendm::DownloadSession>("demo_prog", "https://www.internetdownloadmanager.com/video2/idm.ogv", "/tmp/idm.ogv");
                }
                auto* dlg = new opendm::ProgressDialog(mock_sess, GTK_WINDOW(context->main_win->get_widget()));
                dlg->show();

                struct ProgSnapData {
                    opendm::ProgressDialog* dlg;
                    std::string path;
                    int ticks;
                };
                auto* psd = new ProgSnapData{dlg, context->opts.screenshot_path, 0};
                gtk_widget_add_tick_callback(dlg->get_widget(), +[](GtkWidget*, GdkFrameClock*, gpointer d) -> gboolean {
                    auto* data = static_cast<ProgSnapData*>(d);
                    data->ticks++;
                    if (data->ticks >= 15) {
                        data->dlg->save_snapshot(data->path);
                        g_application_quit(G_APPLICATION(g_application_get_default()));
                        delete data;
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                }, psd, nullptr);
                return;
            }

            if (!context->opts.url.empty() && !context->opts.screenshot_path.empty()) {
                gtk_window_present(GTK_WINDOW(context->main_win->get_widget()));
                opendm::DownloadPromptInfo prompt_info;
                prompt_info.url = context->opts.url;
                prompt_info.filename = context->opts.filename.empty() ? "idm_al.zip" : context->opts.filename;
                prompt_info.category = opendm::QueueManager::detect_category(prompt_info.filename);
                prompt_info.file_size = 38656; // 37.75 KB

                auto* dlg = opendm::DownloadInfoDialog::show(GTK_WINDOW(context->main_win->get_widget()), prompt_info, nullptr);
                struct InfoSnapData {
                    opendm::DownloadInfoDialog* dlg;
                    std::string path;
                    int ticks;
                };
                auto* isd = new InfoSnapData{dlg, context->opts.screenshot_path, 0};
                gtk_widget_add_tick_callback(dlg->get_widget(), +[](GtkWidget*, GdkFrameClock*, gpointer d) -> gboolean {
                    auto* data = static_cast<InfoSnapData*>(d);
                    data->ticks++;
                    if (data->ticks >= 10) {
                        data->dlg->save_snapshot(data->path);
                        g_application_quit(G_APPLICATION(g_application_get_default()));
                        delete data;
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                }, isd, nullptr);
                return;
            }

            if (!context->opts.url.empty()) {
                context->main_win->add_download_url(
                    context->opts.url, context->opts.path, context->opts.filename, !context->opts.add_only, context->opts.force_playlist);
            }

            if (context->opts.show_about || context->opts.show_appreciation) {
                gtk_window_present(GTK_WINDOW(context->main_win->get_widget()));
                auto* dlg = opendm::AboutDialog::show(GTK_WINDOW(context->main_win->get_widget()));
                if (!context->opts.screenshot_path.empty()) {
                    struct AboutSnapData {
                        opendm::AboutDialog* dlg;
                        std::string path;
                        int ticks;
                    };
                    auto* asd = new AboutSnapData{dlg, context->opts.screenshot_path, 0};
                    gtk_widget_add_tick_callback(dlg->get_widget(), +[](GtkWidget*, GdkFrameClock*, gpointer d) -> gboolean {
                        auto* data = static_cast<AboutSnapData*>(d);
                        data->ticks++;
                        if (data->ticks >= 10) {
                            data->dlg->save_snapshot(data->path);
                            g_application_quit(G_APPLICATION(g_application_get_default()));
                            delete data;
                            return G_SOURCE_REMOVE;
                        }
                        return G_SOURCE_CONTINUE;
                    }, asd, nullptr);
                    return;
                }
            }

            if (!context->opts.screenshot_path.empty()) {
                struct SnapData {
                    AppContext* ctx;
                    int ticks;
                };
                auto* snap_data = new SnapData{context, 0};
                gtk_widget_add_tick_callback(context->main_win->get_widget(), +[](GtkWidget*, GdkFrameClock*, gpointer d) -> gboolean {
                    auto* sd = static_cast<SnapData*>(d);
                    sd->ticks++;
                    if (sd->ticks >= 10) {
                        sd->ctx->main_win->save_snapshot(sd->ctx->opts.screenshot_path);
                        g_application_quit(G_APPLICATION(g_application_get_default()));
                        delete sd;
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                }, snap_data, nullptr);
            }
        }), &ctx);

        // Run GTK main loop (pass no args to gtk so custom cli flags don't conflict)
        char* empty_argv[] = {argv[0], nullptr};
        exit_code = g_application_run(G_APPLICATION(app), 1, empty_argv);
        g_object_unref(app);
#endif
    }

    opendm::QueueManager::instance().shutdown_all_sessions();
    opendm::QueueManager::instance().save_to_file();
    ipc_server.stop();
    // Let background session teardowns finish before libcurl is torn down
    opendm::QueueManager::instance().wait_for_pending_teardowns();
    curl_global_cleanup();
    return exit_code;
}
