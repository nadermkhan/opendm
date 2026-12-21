#include "download_queue.hpp"
#include "win32_unicode.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <regex>
#include <sstream>
#include <unordered_set>

namespace fs = std::filesystem;

namespace opendm {

namespace {

constexpr const char* kDefaultInterceptExtensions =
    "3GP 7Z AAC ACE AI AIF APK ARJ ASF AVI BIN BZ2 DEB DMG DOC DOCX EPUB EXE "
    "FLAC FLV GZ GZIP IMG ISO LZH M4A M4V MKV MOV MP3 MP4 MPA MPE MPEG MPG MSI "
    "MSU OGG OGV PDF PKG PLJ PPS PPT PPTX QT R0* RA RAR RM RMVB RPM SEA SIT SITX "
    "TAR TORRENT TS VTT WAV WEBM WMA WMV XLS XLSX Z ZIP";

// Targeted repair helper for legacy downloads.json files written with unescaped Windows backslashes
// and unescaped HTTP ETag quotes ("etag": ""abc"").
std::string sanitize_legacy_downloads_json(const std::string& raw) {
    std::istringstream in(raw);
    std::ostringstream out;
    std::string line;
    bool first = true;

    while (std::getline(in, line)) {
        if (!first) out << "\n";
        first = false;

        // Trim leading whitespace to inspect "key": "value" lines
        size_t indent_end = line.find_first_not_of(" \t\r");
        if (indent_end == std::string::npos) {
            out << line;
            continue;
        }

        size_t colon = line.find("\": \"", indent_end);
        if (colon != std::string::npos && line[indent_end] == '"') {
            std::string key = line.substr(indent_end + 1, colon - (indent_end + 1));
            size_t val_start = colon + 4;
            bool has_comma = false;
            size_t rtrim = line.find_last_not_of(" \t\r");
            if (rtrim != std::string::npos && rtrim > val_start) {
                if (line[rtrim] == ',' && line[rtrim - 1] == '"') {
                    has_comma = true;
                    rtrim--;
                }
                if (line[rtrim] == '"' && rtrim >= val_start) {
                    std::string val = line.substr(val_start, rtrim - val_start);
                    // Re-encode safely using nlohmann::json
                    nlohmann::json jv = val;
                    out << line.substr(0, indent_end) << "\"" << key << "\": " << jv.dump();
                    if (has_comma) out << ",";
                    continue;
                }
            }
        }
        out << line;
    }
    return out.str();
}

} // namespace

DownloadQueue::DownloadQueue(const std::string& id, const std::string& name, size_t max_concurrent)
    : id_(id), name_(name), max_concurrent_(max_concurrent) {
    loop_running_ = true;
    queue_thread_ = std::thread(&DownloadQueue::queue_scheduler_loop, this);
}

DownloadQueue::~DownloadQueue() {
    loop_running_ = false;
    if (queue_thread_.joinable()) {
        queue_thread_.join();
    }
}

void DownloadQueue::fire_update_callback() {
    QueueUpdatedCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = update_callback_;
    }
    if (cb) {
        cb();
    }
}

void DownloadQueue::set_max_concurrent(size_t max_concurrent) {
    std::lock_guard<std::mutex> lock(mutex_);
    max_concurrent_ = std::clamp<size_t>(max_concurrent, 1, 16);
}

size_t DownloadQueue::get_max_concurrent() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return max_concurrent_;
}

void DownloadQueue::add_session(std::shared_ptr<DownloadSession> session, bool start_now, bool persist) {
    if (!session) return;

    session->set_global_speed_limiter(QueueManager::instance().get_global_speed_limiter());
    session->set_dirty_callback([]() {
        QueueManager::instance().mark_dirty();
    });

    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = std::find_if(items_.begin(), items_.end(),
            [&session](const std::shared_ptr<DownloadSession>& s) {
                return s->get_id() == session->get_id();
            });
        if (it == items_.end()) {
            items_.push_back(session);
        }
    }

    if (start_now) {
        session->start();
    }

    if (persist) {
        QueueManager::instance().save_to_file();
    }

    fire_update_callback();
}

bool DownloadQueue::remove_session(const std::string& session_id, bool persist) {
    std::shared_ptr<DownloadSession> to_cancel;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = std::find_if(items_.begin(), items_.end(),
            [&session_id](const std::shared_ptr<DownloadSession>& s) {
                return s && s->get_id() == session_id;
            });
        if (it == items_.end()) {
            return false;
        }
        to_cancel = *it;
        items_.erase(it);
    }

    if (to_cancel) {
        to_cancel->request_stop(true);
        QueueManager::instance().cancel_session_async(std::move(to_cancel));
    }

    if (persist) {
        QueueManager::instance().save_to_file();
    }

    fire_update_callback();
    return true;
}

std::shared_ptr<DownloadSession> DownloadQueue::get_session(const std::string& session_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& item : items_) {
        if (item->get_id() == session_id) {
            return item;
        }
    }
    return nullptr;
}

std::vector<std::shared_ptr<DownloadSession>> DownloadQueue::get_all_sessions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_;
}

void DownloadQueue::move_item_up(const std::string& session_id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (size_t i = 1; i < items_.size(); ++i) {
            if (items_[i]->get_id() == session_id) {
                std::swap(items_[i], items_[i - 1]);
                break;
            }
        }
    }
    fire_update_callback();
}

void DownloadQueue::move_item_down(const std::string& session_id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (size_t i = 0; i + 1 < items_.size(); ++i) {
            if (items_[i]->get_id() == session_id) {
                std::swap(items_[i], items_[i + 1]);
                break;
            }
        }
    }
    fire_update_callback();
}

void DownloadQueue::clear() {
    std::vector<std::shared_ptr<DownloadSession>> to_cancel;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        to_cancel.swap(items_);
    }
    for (auto& s : to_cancel) {
        if (s) {
            s->request_stop(true);
            QueueManager::instance().cancel_session_async(std::move(s));
        }
    }
    fire_update_callback();
}

void DownloadQueue::start_queue() {
    status_ = QueueStatus::RUNNING;
    fire_update_callback();
}

void DownloadQueue::stop_queue() {
    status_ = QueueStatus::STOPPED;

    std::vector<std::shared_ptr<DownloadSession>> active_sessions;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& s : items_) {
            auto st = s->get_status();
            if (st == SessionStatus::DOWNLOADING || st == SessionStatus::PROBING) {
                active_sessions.push_back(s);
            }
        }
    }

    for (auto& s : active_sessions) {
        s->pause();
    }

    fire_update_callback();
}

bool DownloadQueue::is_running() const {
    return status_ == QueueStatus::RUNNING;
}

QueueStatus DownloadQueue::get_status() const {
    return status_.load();
}

void DownloadQueue::set_scheduler(const SchedulerConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    scheduler_ = config;
}

SchedulerConfig DownloadQueue::get_scheduler() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return scheduler_;
}

void DownloadQueue::set_update_callback(QueueUpdatedCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    update_callback_ = std::move(cb);
}

void DownloadQueue::check_schedule_triggers() {
    SchedulerConfig cfg;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cfg = scheduler_;
    }

    if (!cfg.enabled) return;

    auto now = std::chrono::system_clock::now();
    std::time_t now_c = std::chrono::system_clock::to_time_t(now);
    std::tm now_tm{};
#ifdef _WIN32
    localtime_s(&now_tm, &now_c);
#else
    localtime_r(&now_c, &now_tm);
#endif

    const int minute_key = now_tm.tm_yday * 1440 + now_tm.tm_hour * 60 + now_tm.tm_min;

    if (cfg.start_hour >= 0 && cfg.start_minute >= 0) {
        if (now_tm.tm_hour == cfg.start_hour && now_tm.tm_min == cfg.start_minute &&
            last_start_trigger_key_ != minute_key) {
            last_start_trigger_key_ = minute_key;
            if (status_ != QueueStatus::RUNNING) {
                start_queue();
            }
        }
    }

    if (cfg.stop_hour >= 0 && cfg.stop_minute >= 0) {
        if (now_tm.tm_hour == cfg.stop_hour && now_tm.tm_min == cfg.stop_minute &&
            last_stop_trigger_key_ != minute_key) {
            last_stop_trigger_key_ = minute_key;
            if (status_ == QueueStatus::RUNNING) {
                stop_queue();
            }
        }
    }
}

void DownloadQueue::process_pending_items() {
    if (status_ != QueueStatus::RUNNING) {
        return;
    }

    std::vector<std::shared_ptr<DownloadSession>> snapshot;
    size_t max_conns = 1;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot = items_;
        max_conns = max_concurrent_;
    }

    size_t active_count = 0;
    std::shared_ptr<DownloadSession> next_candidate = nullptr;
    bool all_finished = true;

    for (const auto& s : snapshot) {
        auto st = s->get_status();
        if (st == SessionStatus::DOWNLOADING || st == SessionStatus::PROBING || st == SessionStatus::ASSEMBLING) {
            active_count++;
            all_finished = false;
        } else if (st == SessionStatus::IDLE) {
            all_finished = false;
            if (!next_candidate && active_count < max_conns) {
                next_candidate = s;
            }
        } else if (st == SessionStatus::PAUSED || st == SessionStatus::ERROR) {
            all_finished = false;
        }
    }

    if (next_candidate && active_count < max_conns) {
        next_candidate->start();
    }

    if (all_finished && !snapshot.empty() && status_ == QueueStatus::RUNNING) {
        status_ = QueueStatus::STOPPED;
        SchedulerConfig cfg;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cfg = scheduler_;
        }

        if (cfg.enabled) {
            if (!cfg.post_download_command.empty()) {
                (void)std::system(cfg.post_download_command.c_str());
            }
            if (cfg.shutdown_on_completion) {
#ifdef _WIN32
                sys::run_hidden_process("shutdown.exe", {"/s", "/t", "5"});
#else
                (void)std::system("shutdown -h now");
#endif
            }
        }

        fire_update_callback();
    }
}

void DownloadQueue::queue_scheduler_loop() {
    while (loop_running_) {
        check_schedule_triggers();
        process_pending_items();
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}

QueueManager& QueueManager::instance() {
    static QueueManager mgr;
    return mgr;
}

QueueManager::QueueManager()
    : intercept_extensions_(kDefaultInterceptExtensions) {
    main_queue_ = std::make_shared<DownloadQueue>("main_queue", "Main Download Queue", 2);
    queues_.push_back(main_queue_);
    storage_path_ = get_default_storage_path();
    default_save_dir_ = sys::get_downloads_dir_utf8();
}

DownloadQueue& QueueManager::get_main_queue() {
    return *main_queue_;
}

void QueueManager::track_background_task(std::future<void> fut) {
    std::lock_guard<std::mutex> lock(teardown_mutex_);
    teardowns_.erase(std::remove_if(teardowns_.begin(), teardowns_.end(),
        [](std::future<void>& f) {
            return !f.valid() || f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        }), teardowns_.end());
    teardowns_.push_back(std::move(fut));
}

void QueueManager::cancel_session_async(std::shared_ptr<DownloadSession> session) {
    if (!session) return;
    session->request_stop(false);

    try {
        track_background_task(std::async(std::launch::async, [s = std::move(session)]() mutable {
            try {
                s->cancel();
            } catch (...) {
            }
            s.reset();
        }));
    } catch (...) {
        if (session) session->cancel();
    }
}

void QueueManager::wait_for_pending_teardowns() {
    std::vector<std::future<void>> pending;
    {
        std::lock_guard<std::mutex> lock(teardown_mutex_);
        pending.swap(teardowns_);
    }
    for (auto& f : pending) {
        if (f.valid()) f.wait();
    }
}

void QueueManager::shutdown_all_sessions() {
    std::vector<std::shared_ptr<DownloadSession>> all_sessions;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& q : queues_) {
            if (!q) continue;
            auto q_items = q->get_all_sessions();
            all_sessions.insert(all_sessions.end(), q_items.begin(), q_items.end());
        }
    }

    for (auto& s : all_sessions) {
        if (!s) continue;
        auto st = s->get_status();
        if (st == SessionStatus::DOWNLOADING || st == SessionStatus::PROBING || st == SessionStatus::ASSEMBLING) {
            s->pause();
        }
    }

    for (auto& s : all_sessions) {
        if (s) {
            s->wait_for_stop();
        }
    }

    wait_for_pending_teardowns();
    save_to_file();
}

std::shared_ptr<DownloadQueue> QueueManager::create_queue(const std::string& name, size_t max_concurrent) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string id = "queue_" + std::to_string(queues_.size() + 1);
    auto q = std::make_shared<DownloadQueue>(id, name, max_concurrent);
    queues_.push_back(q);
    return q;
}

std::vector<std::shared_ptr<DownloadQueue>> QueueManager::get_all_queues() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queues_;
}

std::shared_ptr<DownloadSession> QueueManager::find_session(const std::string& session_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& q : queues_) {
        auto s = q->get_session(session_id);
        if (s) return s;
    }
    return nullptr;
}

std::string QueueManager::detect_category(const std::string& filename) {
    if (filename.empty() || filename == "download.bin") {
        return "General";
    }
    size_t dot_pos = filename.find_last_of('.');
    if (dot_pos == std::string::npos) {
        return "General";
    }

    std::string ext = sys::ascii_tolower(filename.substr(dot_pos + 1));

    if (ext == "zip" || ext == "rar" || ext == "7z" || ext == "tar" ||
        ext == "gz" || ext == "bz2" || ext == "xz" || ext == "tgz" ||
        ext == "tbz2" || ext == "iso") {
        return "Compressed";
    }

    if (ext == "pdf" || ext == "doc" || ext == "docx" || ext == "xls" ||
        ext == "xlsx" || ext == "ppt" || ext == "pptx" || ext == "txt" ||
        ext == "odt" || ext == "ods" || ext == "odp" || ext == "rtf" ||
        ext == "epub" || ext == "md") {
        return "Documents";
    }

    if (ext == "mp3" || ext == "flac" || ext == "wav" || ext == "aac" ||
        ext == "ogg" || ext == "oga" || ext == "m4a" || ext == "m4b" ||
        ext == "wma" || ext == "opus" || ext == "weba" || ext == "aiff" ||
        ext == "aif" || ext == "mpa" || ext == "amr" || ext == "ape") {
        return "Music";
    }

    if (ext == "exe" || ext == "msi" || ext == "deb" || ext == "rpm" ||
        ext == "appimage" || ext == "dmg" || ext == "pkg" || ext == "sh" ||
        ext == "bin") {
        return "Programs";
    }

    if (ext == "mp4" || ext == "mkv" || ext == "avi" || ext == "webm" ||
        ext == "flv" || ext == "mov" || ext == "wmv" || ext == "ts" ||
        ext == "m4v" || ext == "mpg" || ext == "mpeg" || ext == "3gp") {
        return "Video";
    }

    return "General";
}

void QueueManager::set_global_speed_limit(uint64_t bytes_per_sec) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        global_limit_bytes_per_sec_ = bytes_per_sec;
    }
    global_speed_limiter_.set_limit_bytes_per_sec(bytes_per_sec);
}

void QueueManager::enable_global_speed_limit(bool enable) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        global_limit_enabled_ = enable;
    }
    global_speed_limiter_.set_enabled(enable);
}

bool QueueManager::is_global_speed_limit_enabled() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return global_limit_enabled_;
}

uint64_t QueueManager::get_global_speed_limit() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return global_limit_bytes_per_sec_;
}

void QueueManager::set_default_max_connections(size_t max_conns) {
    size_t clamped = std::clamp<size_t>(max_conns, 1, 32);
    default_max_connections_.store(clamped, std::memory_order_relaxed);
    std::vector<std::shared_ptr<DownloadQueue>> queues_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queues_copy = queues_;
    }
    for (auto& q : queues_copy) {
        if (!q) continue;
        for (auto& s : q->get_all_sessions()) {
            if (s) s->set_max_connections(clamped);
        }
    }
}

size_t QueueManager::get_default_max_connections() const {
    return default_max_connections_.load(std::memory_order_relaxed);
}

void QueueManager::set_default_save_dir(const std::string& dir) {
    std::lock_guard<std::mutex> lock(mutex_);
    default_save_dir_ = dir.empty() ? sys::get_downloads_dir_utf8() : dir;
}

std::string QueueManager::get_default_save_dir() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return default_save_dir_.empty() ? sys::get_downloads_dir_utf8() : default_save_dir_;
}

void QueueManager::set_show_completion_dialog(bool show) {
    show_completion_dialog_.store(show, std::memory_order_relaxed);
}

bool QueueManager::is_show_completion_dialog() const {
    return show_completion_dialog_.load(std::memory_order_relaxed);
}

void QueueManager::set_show_download_start_dialog(bool show) {
    show_download_start_dialog_.store(show, std::memory_order_relaxed);
}

bool QueueManager::is_show_download_start_dialog() const {
    return show_download_start_dialog_.load(std::memory_order_relaxed);
}

void QueueManager::set_ui_font_scale_percent(int percent) {
    int clamped = std::clamp(percent, 100, 175);
    ui_font_scale_percent_.store(clamped, std::memory_order_relaxed);
}

int QueueManager::get_ui_font_scale_percent() const {
    return ui_font_scale_percent_.load(std::memory_order_relaxed);
}

void QueueManager::set_minimize_to_tray(bool enable) {
    minimize_to_tray_.store(enable, std::memory_order_relaxed);
}

bool QueueManager::is_minimize_to_tray() const {
    return minimize_to_tray_.load(std::memory_order_relaxed);
}

void QueueManager::set_launch_on_startup(bool enable) {
    launch_on_startup_.store(enable, std::memory_order_relaxed);
}

bool QueueManager::is_launch_on_startup() const {
    return launch_on_startup_.load(std::memory_order_relaxed);
}

void QueueManager::set_monitor_clipboard(bool enable) {
    monitor_clipboard_.store(enable, std::memory_order_relaxed);
}

bool QueueManager::is_monitor_clipboard() const {
    return monitor_clipboard_.load(std::memory_order_relaxed);
}

void QueueManager::set_show_categories_sidebar(bool show) {
    show_categories_sidebar_.store(show, std::memory_order_relaxed);
}

bool QueueManager::is_show_categories_sidebar() const {
    return show_categories_sidebar_.load(std::memory_order_relaxed);
}

void QueueManager::set_use_category_subfolders(bool enable) {
    use_category_subfolders_.store(enable, std::memory_order_relaxed);
}

bool QueueManager::is_use_category_subfolders() const {
    return use_category_subfolders_.load(std::memory_order_relaxed);
}

void QueueManager::set_check_updates_on_startup(bool enable) {
    check_updates_on_startup_.store(enable, std::memory_order_relaxed);
}

bool QueueManager::is_check_updates_on_startup() const {
    return check_updates_on_startup_.load(std::memory_order_relaxed);
}

void QueueManager::set_include_prereleases(bool enable) {
    include_prereleases_.store(enable, std::memory_order_relaxed);
}

bool QueueManager::is_include_prereleases() const {
    return include_prereleases_.load(std::memory_order_relaxed);
}

void QueueManager::set_last_update_check_epoch(int64_t epoch) {
    last_update_check_epoch_.store(epoch, std::memory_order_relaxed);
}

int64_t QueueManager::get_last_update_check_epoch() const {
    return last_update_check_epoch_.load(std::memory_order_relaxed);
}

void QueueManager::set_skipped_version(const std::string& ver) {
    std::lock_guard<std::mutex> lock(mutex_);
    skipped_version_ = ver;
}

std::string QueueManager::get_skipped_version() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return skipped_version_;
}

void QueueManager::set_last_seen_version(const std::string& ver) {
    std::lock_guard<std::mutex> lock(mutex_);
    last_seen_version_ = ver;
}

std::string QueueManager::get_last_seen_version() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_seen_version_;
}

void QueueManager::set_update_etag(const std::string& etag) {
    std::lock_guard<std::mutex> lock(mutex_);
    update_etag_ = etag;
}

std::string QueueManager::get_update_etag() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return update_etag_;
}

const char* QueueManager::default_intercept_extensions() {
    return kDefaultInterceptExtensions;
}

void QueueManager::set_intercept_extensions(const std::string& exts) {
    // Normalize whitespace/comma/semicolon-separated tokens while preserving order and deduplicating
    std::vector<std::string> tokens;
    std::unordered_set<std::string> seen;
    std::string cur;
    auto flush = [&]() {
        if (cur.empty()) return;
        if (cur.front() == '.') cur.erase(0, 1);
        for (char& c : cur) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        if (!cur.empty() && seen.insert(cur).second) {
            tokens.push_back(cur);
        }
        cur.clear();
    };
    for (unsigned char ch : exts) {
        if (ch <= 32 || ch == ',' || ch == ';') {
            flush();
        } else {
            cur.push_back(static_cast<char>(ch));
        }
    }
    flush();

    std::string normalized;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (i > 0) normalized.push_back(' ');
        normalized += tokens[i];
    }
    std::lock_guard<std::mutex> lock(mutex_);
    intercept_extensions_ = std::move(normalized);
}

std::string QueueManager::get_intercept_extensions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return intercept_extensions_;
}

bool QueueManager::is_intercept_extension(const std::string& ext) const {
    if (ext.empty()) return false;
    std::string upper_ext = ext;
    if (upper_ext.front() == '.') upper_ext.erase(0, 1);
    if (upper_ext.empty()) return false;
    for (char& c : upper_ext) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }

    std::string list_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        list_copy = intercept_extensions_;
    }

    std::string tok;
    auto check_token = [&]() -> bool {
        if (tok.empty()) return false;
        if (tok.front() == '.') tok.erase(0, 1);
        for (char& c : tok) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        bool matched = false;
        if (!tok.empty() && tok.back() == '*') {
            std::string prefix = tok.substr(0, tok.size() - 1);
            matched = !prefix.empty() && upper_ext.rfind(prefix, 0) == 0;
        } else {
            matched = (upper_ext == tok);
        }
        tok.clear();
        return matched;
    };

    for (unsigned char ch : list_copy) {
        if (ch <= 32 || ch == ',' || ch == ';') {
            if (check_token()) return true;
        } else {
            tok.push_back(static_cast<char>(ch));
        }
    }
    return check_token();
}

std::string QueueManager::get_category_save_dir(const std::string& category) const {
    if (!is_use_category_subfolders()) {
        return get_default_save_dir();
    }
    const std::string cat = category.empty() ? "General" : category;
    fs::path cfg_path = sys::path_from_utf8(sys::get_appdata_dir_utf8()) / "category_paths.cfg";
    std::ifstream in(cfg_path, std::ios::binary);
    if (in.is_open()) {
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t eq = line.find('=');
            if (eq != std::string::npos) {
                std::string k = line.substr(0, eq);
                std::string v = line.substr(eq + 1);
                if (k == cat && !v.empty()) {
                    return v;
                }
            }
        }
    }

    std::string root = get_default_save_dir();
    if (cat == "General") {
        return root;
    }
    return sys::path_to_utf8(sys::path_from_utf8(root) / sys::path_from_utf8(cat));
}

std::string QueueManager::resolve_auto_destination_path(const std::string& url,
                                                        const std::string& filename_hint,
                                                        const std::string& category_hint,
                                                        const std::string& explicit_dir,
                                                        const std::string& explicit_save_as,
                                                        std::string* out_category,
                                                        std::string* out_filename) const {
    std::string fn = filename_hint;
    if (fn.empty() || fn == "download.bin") {
        fn = DownloadSession::extract_filename_from_url(url);
    } else if (fn.find('%') != std::string::npos) {
        std::string decoded = DownloadSession::sanitize_filename(DownloadSession::url_decode(fn));
        if (!decoded.empty() && decoded != "download.bin") {
            fn = decoded;
        }
    }
    fn = DownloadSession::sanitize_filename(fn);
    if (fn.empty()) fn = "download.bin";

    std::string cat = category_hint;
    if (cat.empty() || (cat == "General" && detect_category(fn) != "General")) {
        cat = detect_category(fn);
    }

    std::string raw_dest;
    if (!explicit_save_as.empty()) {
        raw_dest = explicit_save_as;
    } else {
        std::string dir = !explicit_dir.empty() ? explicit_dir : get_category_save_dir(cat);
        raw_dest = sys::path_to_utf8(sys::path_from_utf8(dir) / sys::path_from_utf8(fn));
    }

    std::string unique_dest = make_unique_destination_path(raw_dest);
    std::error_code ec;
    fs::path parent = sys::path_from_utf8(unique_dest).parent_path();
    if (!parent.empty()) {
        fs::create_directories(parent, ec);
    }

    if (out_category) *out_category = cat;
    if (out_filename) {
        std::string final_fn = sys::path_to_utf8(sys::path_from_utf8(unique_dest).filename());
        *out_filename = final_fn.empty() ? fn : final_fn;
    }
    return unique_dest;
}

std::string QueueManager::get_default_storage_path() {
    fs::path dir = sys::path_from_utf8(sys::get_appdata_dir_utf8());
    std::error_code ec;
    fs::create_directories(dir, ec);
    return sys::path_to_utf8(dir / "downloads.json");
}

namespace {
std::string normalize_path_key(const std::string& path_utf8) {
    if (path_utf8.empty()) return {};
    std::string norm = sys::path_to_utf8(sys::path_from_utf8(path_utf8).lexically_normal());
#ifdef _WIN32
    return sys::ascii_tolower(norm);
#else
    return norm;
#endif
}
} // namespace

DuplicateMatch QueueManager::find_duplicate_download(const std::string& url,
                                                   const std::string& dest_path,
                                                   const std::string& exclude_session_id) const {
    DuplicateMatch match;
    if (!dest_path.empty()) {
        std::error_code ec;
        fs::path dp = sys::path_from_utf8(dest_path);
        match.file_exists_on_disk = fs::exists(dp, ec) && !fs::is_directory(dp, ec);
    }

    std::vector<std::shared_ptr<DownloadQueue>> queues_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queues_copy = queues_;
    }

    const std::string target_path_key = normalize_path_key(dest_path);
    int best_score = 0;

    for (const auto& q : queues_copy) {
        if (!q) continue;
        for (const auto& s : q->get_all_sessions()) {
            if (!s) continue;
            if (!exclude_session_id.empty() && s->get_id() == exclude_session_id) continue;

            const bool same_url = !url.empty() && (s->get_url() == url);
            const std::string s_path_key = normalize_path_key(s->get_destination_path());
            const bool same_path = !target_path_key.empty() && (s_path_key == target_path_key);
            if (!same_url && !same_path) continue;

            const SessionStatus st = s->get_status();
            int score = 1;
            if (st == SessionStatus::COMPLETED) score = 3;
            else if (st != SessionStatus::ERROR) score = 2;
            if (same_url && same_path) score += 2;
            else if (same_url) score += 1;

            if (score > best_score) {
                best_score = score;
                match.session = s;
                match.same_url = same_url;
                match.same_path = same_path;
            }
        }
    }

    return match;
}

std::string QueueManager::make_unique_destination_path(const std::string& desired_path,
                                                       const std::string& exclude_session_id) const {
    if (desired_path.empty()) return {};

    std::vector<std::shared_ptr<DownloadQueue>> queues_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queues_copy = queues_;
    }

    std::unordered_set<std::string> used_keys;
    for (const auto& q : queues_copy) {
        if (!q) continue;
        for (const auto& s : q->get_all_sessions()) {
            if (!s) continue;
            if (!exclude_session_id.empty() && s->get_id() == exclude_session_id) continue;
            std::string key = normalize_path_key(s->get_destination_path());
            if (!key.empty()) used_keys.insert(std::move(key));
        }
    }

    auto is_taken = [&](const fs::path& cand_p) -> bool {
        std::error_code ec;
        if (fs::exists(cand_p, ec)) return true;
        std::string key = normalize_path_key(sys::path_to_utf8(cand_p));
        return used_keys.count(key) > 0;
    };

    fs::path p = sys::path_from_utf8(desired_path);
    if (!is_taken(p)) {
        return desired_path;
    }

    fs::path parent = p.parent_path();
    std::string stem = sys::path_to_utf8(p.stem());
    std::string ext = sys::path_to_utf8(p.extension());
    if (stem.empty()) stem = "download";

    for (int n = 2; n <= 9999; ++n) {
        fs::path cand = parent / sys::path_from_utf8(stem + " (" + std::to_string(n) + ")" + ext);
        if (!is_taken(cand)) {
            return sys::path_to_utf8(cand);
        }
    }
    return desired_path;
}

void QueueManager::set_storage_path(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    storage_path_ = path;
}

std::string QueueManager::get_storage_path() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return storage_path_;
}

void QueueManager::clear_all() {
    std::vector<std::shared_ptr<DownloadQueue>> queues_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queues_copy = queues_;
    }
    for (auto& q : queues_copy) {
        if (q) q->clear();
    }
}

void QueueManager::mark_dirty() {
    dirty_.store(true, std::memory_order_relaxed);
}

void QueueManager::save_if_dirty() {
    if (dirty_.exchange(false, std::memory_order_relaxed)) {
        save_to_file();
    }
}

bool QueueManager::save_to_file(const std::string& filepath) const {
    std::string target;
    bool gl_enabled = false;
    uint64_t gl_bps = 0;
    std::string save_dir;
    std::string intercept_exts;
    std::string skipped_ver;
    std::string last_seen_ver;
    std::string update_etag;
    std::vector<std::shared_ptr<DownloadQueue>> queues_copy;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        target = filepath.empty() ? (storage_path_.empty() ? get_default_storage_path() : storage_path_) : filepath;
        gl_enabled = global_limit_enabled_;
        gl_bps = global_limit_bytes_per_sec_;
        save_dir = default_save_dir_;
        intercept_exts = intercept_extensions_;
        skipped_ver = skipped_version_;
        last_seen_ver = last_seen_version_;
        update_etag = update_etag_;
        queues_copy = queues_;
    }

    size_t max_conc = main_queue_ ? main_queue_->get_max_concurrent() : 2;
    SchedulerConfig sched = main_queue_ ? main_queue_->get_scheduler() : SchedulerConfig{};

    // Serialize all sessions OUTSIDE mutex_ so slow JSON/disk work does not stall the UI
    nlohmann::json queues_arr = nlohmann::json::array();
    for (const auto& q : queues_copy) {
        if (!q) continue;
        nlohmann::json items_arr = nlohmann::json::array();
        for (const auto& s : q->get_all_sessions()) {
            if (!s) continue;
            try {
                items_arr.push_back(nlohmann::json::parse(s->serialize()));
            } catch (...) {}
        }
        queues_arr.push_back({
            {"name", q->get_name()},
            {"items", std::move(items_arr)}
        });
    }

    nlohmann::json root = {
        {"version", 1},
        {"default_max_connections", default_max_connections_.load(std::memory_order_relaxed)},
        {"settings", {
            {"default_max_connections", default_max_connections_.load(std::memory_order_relaxed)},
            {"max_concurrent_downloads", max_conc},
            {"global_limit_enabled", gl_enabled},
            {"global_limit_bytes_per_sec", gl_bps},
            {"default_save_dir", save_dir},
            {"show_completion_dialog", show_completion_dialog_.load(std::memory_order_relaxed)},
            {"show_download_start_dialog", show_download_start_dialog_.load(std::memory_order_relaxed)},
            {"ui_font_scale_percent", ui_font_scale_percent_.load(std::memory_order_relaxed)},
            {"minimize_to_tray", minimize_to_tray_.load(std::memory_order_relaxed)},
            {"launch_on_startup", launch_on_startup_.load(std::memory_order_relaxed)},
            {"monitor_clipboard", monitor_clipboard_.load(std::memory_order_relaxed)},
            {"show_categories_sidebar", show_categories_sidebar_.load(std::memory_order_relaxed)},
            {"use_category_subfolders", use_category_subfolders_.load(std::memory_order_relaxed)},
            {"check_updates_on_startup", check_updates_on_startup_.load(std::memory_order_relaxed)},
            {"include_prereleases", include_prereleases_.load(std::memory_order_relaxed)},
            {"last_update_check_epoch", last_update_check_epoch_.load(std::memory_order_relaxed)},
            {"skipped_version", skipped_ver},
            {"last_seen_version", last_seen_ver},
            {"update_etag", update_etag},
            {"intercept_extensions", intercept_exts},
            {"scheduler", {
                {"enabled", sched.enabled},
                {"start_hour", sched.start_hour},
                {"start_minute", sched.start_minute},
                {"stop_hour", sched.stop_hour},
                {"stop_minute", sched.stop_minute},
                {"shutdown_on_completion", sched.shutdown_on_completion},
                {"post_download_command", sched.post_download_command}
            }}
        }},
        {"queues", std::move(queues_arr)}
    };

    fs::path target_p = sys::path_from_utf8(target);
    std::error_code ec;
    if (target_p.has_parent_path()) {
        fs::create_directories(target_p.parent_path(), ec);
    }

    fs::path tmp_p = sys::path_from_utf8(target + ".tmp");
    std::ofstream out(tmp_p, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    out << root.dump(2) << "\n";
    out.flush();
    bool write_ok = out.good();
    out.close();

    if (!write_ok) {
        fs::remove(tmp_p, ec);
        return false;
    }

    bool replaced = sys::atomic_replace_file(tmp_p, target_p, ec);
    if (!replaced) {
        fs::remove(tmp_p, ec);
    } else {
        dirty_.store(false, std::memory_order_relaxed);
    }
    return replaced;
}

bool QueueManager::load_from_file(const std::string& filepath) {
    std::string target;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!filepath.empty()) {
            storage_path_ = filepath;
        }
        target = storage_path_.empty() ? get_default_storage_path() : storage_path_;
    }

    fs::path target_p = sys::path_from_utf8(target);
    std::error_code ec;
    if (!fs::exists(target_p, ec)) return true;

    std::ifstream in(target_p, std::ios::binary);
    if (!in.is_open()) return false;

    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();

    if (content.empty()) return true;

    nlohmann::json root;
    bool migrated = false;
    try {
        root = nlohmann::json::parse(content);
    } catch (...) {
        try {
            std::string repaired = sanitize_legacy_downloads_json(content);
            root = nlohmann::json::parse(repaired);
            migrated = true;
            std::error_code bak_ec;
            fs::copy_file(target_p, sys::path_from_utf8(target + ".bak"), fs::copy_options::overwrite_existing, bak_ec);
        } catch (...) {
            return false;
        }
    }

    if (!root.is_object()) return false;

    size_t dmc = root.value("default_max_connections", default_max_connections_.load(std::memory_order_relaxed));
    if (root.contains("settings") && root["settings"].is_object()) {
        const auto& s = root["settings"];
        dmc = s.value("default_max_connections", dmc);
        size_t mconc = s.value("max_concurrent_downloads", size_t{2});
        bool gl_en = s.value("global_limit_enabled", false);
        uint64_t gl_bps = s.value("global_limit_bytes_per_sec", uint64_t{0});
        std::string sdir = s.value("default_save_dir", std::string{});
        bool show_complete = s.value("show_completion_dialog", true);
        bool show_start = s.value("show_download_start_dialog", true);
        int font_scale = s.value("ui_font_scale_percent", 115);
        bool min_tray = s.value("minimize_to_tray", true);
        bool launch_startup = s.value("launch_on_startup", false);
        bool monitor_clip = s.value("monitor_clipboard", true);
        bool show_sidebar = s.value("show_categories_sidebar", true);
        bool use_cat_folders = s.value("use_category_subfolders", true);
        bool check_updates = s.value("check_updates_on_startup", true);
        bool include_pre = s.value("include_prereleases", false);
        int64_t last_upd_epoch = s.value("last_update_check_epoch", int64_t{0});
        std::string skipped_ver = s.value("skipped_version", std::string{});
        std::string last_seen_ver = s.value("last_seen_version", std::string{});
        std::string upd_etag = s.value("update_etag", std::string{});

        if (main_queue_) main_queue_->set_max_concurrent(mconc);
        enable_global_speed_limit(gl_en);
        set_global_speed_limit(gl_bps);
        if (!sdir.empty()) set_default_save_dir(sdir);
        set_show_completion_dialog(show_complete);
        set_show_download_start_dialog(show_start);
        set_ui_font_scale_percent(font_scale);
        set_minimize_to_tray(min_tray);
        set_launch_on_startup(launch_startup);
        set_monitor_clipboard(monitor_clip);
        set_show_categories_sidebar(show_sidebar);
        set_use_category_subfolders(use_cat_folders);
        set_check_updates_on_startup(check_updates);
        set_include_prereleases(include_pre);
        set_last_update_check_epoch(last_upd_epoch);
        set_skipped_version(skipped_ver);
        set_last_seen_version(last_seen_ver);
        set_update_etag(upd_etag);
        if (s.contains("intercept_extensions") && s["intercept_extensions"].is_string()) {
            set_intercept_extensions(s["intercept_extensions"].get<std::string>());
        }

        if (main_queue_ && s.contains("scheduler") && s["scheduler"].is_object()) {
            const auto& scj = s["scheduler"];
            SchedulerConfig sc;
            sc.enabled = scj.value("enabled", false);
            sc.start_hour = std::clamp(scj.value("start_hour", -1), -1, 23);
            sc.start_minute = std::clamp(scj.value("start_minute", -1), -1, 59);
            sc.stop_hour = std::clamp(scj.value("stop_hour", -1), -1, 23);
            sc.stop_minute = std::clamp(scj.value("stop_minute", -1), -1, 59);
            sc.shutdown_on_completion = scj.value("shutdown_on_completion", false);
            sc.post_download_command = scj.value("post_download_command", std::string{});
            main_queue_->set_scheduler(sc);
        }
    }
    default_max_connections_.store(std::clamp<size_t>(dmc, 1, 32), std::memory_order_relaxed);

    if (root.contains("queues") && root["queues"].is_array()) {
        for (const auto& qobj : root["queues"]) {
            if (!qobj.is_object() || !qobj.contains("items") || !qobj["items"].is_array()) continue;
            for (const auto& item : qobj["items"]) {
                if (!item.is_object()) continue;
                auto session = DownloadSession::deserialize(item.dump());
                if (session) {
                    session->reset_interrupted_assembling();
                    if (!find_session(session->get_id())) {
                        main_queue_->add_session(session, false, false);
                    }
                }
            }
        }
    }

    if (migrated) {
        save_to_file(target);
    }

    return true;
}

PlaylistEnqueueResult QueueManager::enqueue_youtube_playlist(const PlaylistEnqueueRequest& req) {
    PlaylistEnqueueResult res;
    const bool is_audio = (req.quality == YouTubeQualityPreset::AUDIO_BEST_M4A);
    const std::string ext = is_audio ? ".m4a" : ".mp4";
    const std::string category = is_audio ? "Music" : "Video";

    std::string root_dir = req.base_dir;
    if (root_dir.empty()) {
        std::string def_dir = get_default_save_dir();
        if (def_dir.empty()) def_dir = sys::get_downloads_dir_utf8();
        root_dir = sys::path_to_utf8(sys::path_from_utf8(def_dir) / category);
    }

    fs::path target_p = sys::path_from_utf8(root_dir);
    if (req.create_subfolder) {
        std::string pl_folder = DownloadSession::sanitize_filename(req.playlist_title);
        if (pl_folder.empty() || pl_folder == "download.bin") {
            pl_folder = !req.playlist_id.empty() ? ("YouTube_Playlist_" + req.playlist_id) : "YouTube_Playlist";
        }
        target_p = target_p / sys::path_from_utf8(pl_folder);
    }

    std::error_code ec;
    fs::create_directories(target_p, ec);
    res.target_dir = sys::path_to_utf8(target_p);

    DownloadQueue& main_q = get_main_queue();

    // Collect already-queued video IDs targeting the same directory + normalize paths
    std::unordered_set<std::string> queued_vids;
    std::unordered_set<std::string> reserved_names_lower;
    fs::path norm_target = target_p.lexically_normal();

    for (const auto& existing : main_q.get_all_sessions()) {
        if (!existing) continue;
        std::string existing_vid = existing->get_youtube_video_id();
        fs::path ex_parent = sys::path_from_utf8(existing->get_destination_path()).parent_path().lexically_normal();
        if (ex_parent == norm_target) {
            if (!existing_vid.empty()) {
                queued_vids.insert(existing_vid);
            }
            reserved_names_lower.insert(sys::ascii_tolower(existing->get_filename()));
        }
    }

    if (fs::exists(target_p, ec)) {
        for (const auto& entry : fs::directory_iterator(target_p, ec)) {
            if (entry.is_regular_file(ec)) {
                reserved_names_lower.insert(sys::ascii_tolower(sys::path_to_utf8(entry.path().filename())));
            }
        }
    }

    int max_index = static_cast<int>(req.items.size());
    for (const auto& item : req.items) {
        if (item.index > max_index) max_index = item.index;
    }
    int pad_width = 3;
    for (int v = max_index; v >= 1000; v /= 10) {
        pad_width++;
    }

    const size_t conns = req.max_connections > 0 ? req.max_connections : get_default_max_connections();
    const std::string preset_str = quality_preset_to_string(req.quality);

    static std::atomic<uint64_t> seq_counter{1};
    static std::mutex rng_mutex;
    static std::mt19937_64 rng([]() {
        std::random_device rd;
        return (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
    }());

    auto make_unique_id = [&]() -> std::string {
        uint64_t rand_bits = 0;
        {
            std::lock_guard<std::mutex> lock(rng_mutex);
            rand_bits = rng();
        }
        std::ostringstream oss;
        oss << "ytpl_" << std::hex << std::setw(12) << std::setfill('0') << (rand_bits & 0xFFFFFFFFFFFFULL)
            << "_" << std::dec << seq_counter.fetch_add(1, std::memory_order_relaxed);
        return oss.str();
    };

    for (size_t i = 0; i < req.items.size(); ++i) {
        const auto& item = req.items[i];
        if (!item.is_playable || item.video_id.empty()) {
            res.skipped_unplayable++;
            continue;
        }
        if (queued_vids.count(item.video_id) > 0) {
            res.skipped_duplicates++;
            continue;
        }

        std::string safe_title = DownloadSession::sanitize_filename(item.title);
        if (safe_title.empty() || safe_title == "download.bin") {
            safe_title = item.video_id;
        }
        // Trim excessively long video titles cleanly before extension/index
        if (safe_title.size() > 140) {
            safe_title.resize(140);
            while (!safe_title.empty() && (safe_title.back() == ' ' || safe_title.back() == '.')) {
                safe_title.pop_back();
            }
        }

        std::string base_stem = safe_title;
        if (req.prefix_index) {
            int pos = item.index > 0 ? item.index : static_cast<int>(i + 1);
            std::ostringstream prefix;
            prefix << std::setw(pad_width) << std::setfill('0') << pos << " - ";
            base_stem = prefix.str() + safe_title;
        }

        std::string candidate_name = base_stem + ext;
        int suffix = 2;
        while (reserved_names_lower.count(sys::ascii_tolower(candidate_name)) > 0) {
            candidate_name = base_stem + " (" + std::to_string(suffix++) + ")" + ext;
        }
        reserved_names_lower.insert(sys::ascii_tolower(candidate_name));
        queued_vids.insert(item.video_id);

        std::string sess_id = make_unique_id();
        std::string watch_url = "https://www.youtube.com/watch?v=" + item.video_id;
        std::string dest_file = sys::path_to_utf8(target_p / sys::path_from_utf8(candidate_name));

        auto session = std::make_shared<DownloadSession>(sess_id, watch_url, dest_file);
        session->set_category(category);
        session->set_custom_filename(candidate_name);
        session->set_youtube_lazy_source(item.video_id, preset_str);
        session->set_header("Referer", "https://www.youtube.com/");
        session->set_max_connections(conns);

        main_q.add_session(session, false, false); // persist=false for single-flush O(N) performance
        res.queued_count++;
        res.session_ids.push_back(std::move(sess_id));
    }

    if (res.queued_count > 0) {
        save_to_file();
        if (!req.add_only) {
            main_q.start_queue();
        }
    }

    return res;
}

} // namespace opendm
