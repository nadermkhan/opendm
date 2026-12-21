#pragma once

#include "chunk_manager.hpp"
#include "speed_limiter.hpp"
#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef ERROR
#undef ERROR
#endif

namespace opendm {

enum class SessionStatus {
    IDLE,
    PROBING,
    DOWNLOADING,
    ASSEMBLING,
    PAUSED,
    COMPLETED,
    ERROR
};

struct DownloadProgress {
    SessionStatus status{SessionStatus::IDLE};
    int64_t total_size{0};
    int64_t downloaded_bytes{0};
    double progress_fraction{0.0};
    uint64_t speed_bytes_per_sec{0};
    int64_t eta_seconds{0};
    size_t active_connections{0};
    std::string error_message;
    std::vector<Chunk> chunks;
};

using ProgressCallback = std::function<void(const DownloadProgress&)>;

class DownloadSession : public std::enable_shared_from_this<DownloadSession> {
public:
    DownloadSession(const std::string& id, const std::string& url,
                    const std::string& dest_path, const std::string& temp_dir = "");
    ~DownloadSession();

    // Configuration
    void set_max_connections(size_t max_conns);
    size_t get_max_connections() const;

    void set_header(const std::string& name, const std::string& value);
    void set_credentials(const std::string& username, const std::string& password);
    void set_speed_limit(uint64_t bytes_per_sec);
    void enable_speed_limit(bool enable);
    bool is_speed_limit_enabled() const { return speed_limiter_.is_enabled(); }
    uint64_t get_speed_limit() const { return speed_limiter_.get_limit_bytes_per_sec(); }
    void set_global_speed_limiter(SpeedLimiter* global_limiter) {
        global_speed_limiter_.store(global_limiter, std::memory_order_relaxed);
    }

    void set_audio_stream_url(const std::string& audio_url) {
        std::lock_guard<std::mutex> lock(meta_mutex_);
        audio_stream_url_ = audio_url;
    }
    std::string get_audio_stream_url() const {
        std::lock_guard<std::mutex> lock(meta_mutex_);
        return audio_stream_url_;
    }

    // Lazy YouTube playlist source metadata (resolved just-in-time in run_session)
    void set_youtube_lazy_source(const std::string& video_id, const std::string& quality_preset);
    std::string get_youtube_video_id() const;
    std::string get_youtube_quality_preset() const;
    bool has_youtube_lazy_source() const;

    // Lifecycle
    bool start();
    void pause();
    void resume();
    void cancel();
    bool redownload();

    // Force-resets an interrupted ASSEMBLING state cleanly on startup load
    void reset_interrupted_assembling();

    // Non-blocking: signal all threads to abort without joining them.
    void request_stop(bool permanent = false);
    // Blocks until coordinator and worker threads exit cleanly
    void wait_for_stop();
    bool is_disposed() const { return disposed_.load(); }

    // Query status
    std::string get_id() const { return id_; }
    std::string get_url() const { return url_; }
    std::string get_destination_path() const;
    std::string get_filename() const;
    std::string get_category() const;
    std::string get_last_error() const;
    void set_category(const std::string& cat);
    void set_custom_filename(const std::string& fname);
    SessionStatus get_status() const { return status_.load(); }
    uint64_t get_completion_serial() const { return completion_serial_.load(std::memory_order_acquire); }
    DownloadProgress get_progress() const;
    bool is_pause_requested() const { return pause_requested_.load(); }
    bool is_stop_requested() const { return stop_requested_.load(); }

    // Listeners & dirty persistence hook
    void set_progress_callback(ProgressCallback cb);
    void set_dirty_callback(std::function<void()> cb);

    // State persistence
    std::string serialize() const;
    static std::shared_ptr<DownloadSession> deserialize(const std::string& json_str);

    // URL & filename utilities
    static std::string url_decode(const std::string& encoded);
    static std::string sanitize_filename(const std::string& filename);
    static std::string extract_filename_from_url(const std::string& url);
    static std::string extract_filename_from_content_disposition(const std::string& content_disposition);

    // Metadata accessors
    std::string get_last_modified() const;
    std::string get_etag() const;
    int64_t get_total_size() const { return total_size_.load(); }
    bool supports_ranges() const { return supports_ranges_.load(); }
    int64_t get_added_at() const { return added_at_.load(std::memory_order_relaxed); }
    int64_t get_completed_at() const { return completed_at_.load(std::memory_order_relaxed); }
    void set_added_at(int64_t ts) { added_at_.store(ts, std::memory_order_relaxed); }

    // Progress & Throttling (called from worker callbacks)
    void set_chunk_progress(int chunk_id, int64_t bytes, uint64_t speed);
    void apply_throttle(size_t bytes);
    bool get_chunk_bounds(int chunk_id, int64_t& start_offset, int64_t& end_offset) const;
    size_t clamp_and_update_chunk(
        int chunk_id, int64_t current_bytes_received, size_t incoming_bytes,
        uint64_t speed, bool& out_reached_boundary);
    void rollback_chunk_write(int chunk_id, int64_t committed_bytes);

private:
    void run_session();
    bool is_playlist_stream_url(const std::string& url) const;
    bool run_playlist_stream_download(const std::string& playlist_url, bool is_hls);
    bool probe_resource(bool* out_identity_changed = nullptr, long* out_http_code = nullptr);
    bool resolve_youtube_lazy_streams(bool force_refresh, std::string* out_err = nullptr);
    std::string get_active_transfer_url() const;
    void download_chunk_worker(int chunk_id);
    void dynamic_split_loop();
    void assemble_file();
    void update_speed_and_eta();
    void stop_and_join_locked();
    void notify_dirty();

    std::string resolve_user_agent_for_url(const std::string& target_url) const;
    static bool is_googlevideo_url(const std::string& target_url);
    bool download_audio_stream_to_file(const std::string& audio_url,
                                       const std::string& audio_tmp_path,
                                       int64_t expected_size = 0);
    std::string video_tmp_path_for(const std::string& dest_path) const;
    std::string audio_tmp_path_for(const std::string& dest_path) const;
    std::string audio_done_path_for(const std::string& dest_path) const;
    std::string mux_tmp_path_for(const std::string& dest_path) const;
    void cleanup_mux_staging_files(const std::string& dest_path) const;
    bool has_unjoined_part_files() const;

    std::string id_;
    std::string url_;
    std::string temp_dir_;

    // Protected by meta_mutex_ (Lock rank 7, after ChunkManager::mutex_ rank 6)
    mutable std::mutex meta_mutex_;
    std::map<std::string, std::string> custom_headers_;
    std::string auth_userpwd_;
    std::string effective_url_;
    std::string destination_path_;
    std::string filename_;
    std::string category_{"General"};
    std::string last_error_;
    std::string etag_;
    std::string last_modified_;
    bool custom_filename_set_{false};
    std::string audio_stream_url_;
    std::string yt_video_id_;
    std::string yt_quality_preset_;
    int yt_video_itag_{0};
    int yt_audio_itag_{0};
    int64_t yt_audio_expected_size_{0};

    std::atomic<bool> audio_download_complete_{false};
    std::atomic<bool> yt_cancel_requested_{false};
    std::atomic<long> last_worker_http_code_{0};
    std::atomic<SessionStatus> status_{SessionStatus::IDLE};
    std::atomic<uint64_t> completion_serial_{0};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> pause_requested_{false};
    std::atomic<bool> disposed_{false};

    std::atomic<size_t> max_connections_{16};
    std::atomic<size_t> active_workers_count_{0};
    std::atomic<bool> playlist_mode_{false};
    std::atomic<int64_t> playlist_downloaded_bytes_{0};
    std::atomic<double> playlist_progress_fraction_{0.0};
    std::atomic<bool> supports_ranges_{false};
    std::atomic<int64_t> total_size_{-1};

    ChunkManager chunk_manager_;
    SpeedLimiter speed_limiter_;
    std::atomic<SpeedLimiter*> global_speed_limiter_{nullptr};

    void* curl_share_{nullptr};
    std::array<std::mutex, 8> share_mutexes_;
    mutable std::mutex split_mutex_;
    mutable std::mutex lifecycle_mutex_;
    mutable std::mutex workers_mutex_;
    std::vector<std::thread> worker_threads_;
    std::thread coordinator_thread_;

    mutable std::mutex callback_mutex_;
    ProgressCallback progress_callback_;
    std::function<void()> dirty_callback_;

    // Speed & timestamp tracking
    std::atomic<uint64_t> current_speed_{0};
    std::atomic<int64_t> eta_seconds_{0};
    std::atomic<int64_t> added_at_{0};
    std::atomic<int64_t> completed_at_{0};
};

} // namespace opendm
