#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include <functional>
#include <memory>
#include <atomic>
#include <unordered_set>

namespace opendm {

enum class YouTubeUrlKind {
    NOT_YOUTUBE,
    SINGLE_VIDEO,          // Watch / shorts / youtu.be with no extractable playlist
    PURE_PLAYLIST,         // /playlist?list=... or URL with list= and no video_id
    VIDEO_IN_PLAYLIST,     // Both video_id and extractable playlist_id present
    UNSUPPORTED_MIX,       // Algorithmic list=RD... (excluding curated RDCLAK5uy_...)
    UNSUPPORTED_PRIVATE    // Account-private list=WL, LL, LM, HL
};

enum class YouTubeQualityPreset {
    BEST_AVAILABLE = 0,    // Highest <= 2160p (MP4+M4A preferred)
    P2160,
    P1440,
    P1080,
    P720,
    P480,
    P360,
    AUDIO_BEST_M4A
};

std::string quality_preset_to_string(YouTubeQualityPreset preset);
YouTubeQualityPreset quality_preset_from_string(const std::string& s);

struct YouTubePlaylistItem {
    int index{0};
    std::string video_id;
    std::string title;
    std::string author;
    uint64_t duration_seconds{0};
    bool is_playable{true};
    std::string unplayable_reason;
};

struct YouTubePlaylistInfo {
    std::string playlist_id;
    std::string title;
    std::string author;
    int declared_count{0};
    std::vector<YouTubePlaylistItem> items;
    bool truncated{false};
};

struct YouTubeFormat {
    int itag{0};
    std::string quality_label; // e.g. "1080p", "720p", "360p"
    int width{0};
    int height{0};
    int fps{0};
    std::string mime_type;     // e.g. "video/mp4; codecs=\"avc1.640028\""
    std::string container;     // "MP4", "WEBM", "M4A"
    std::string vcodec;        // "avc1", "vp9", "av01"
    std::string acodec;        // "mp4a.40.2", "opus"
    uint64_t bitrate{0};
    uint64_t content_length{0};
    std::string url;
    std::string user_agent;
    bool is_progressive{false};
    bool is_audio{false};
};

struct YouTubeVideoInfo {
    std::string video_id;
    std::string title;
    std::string author;
    uint64_t duration_seconds{0};
    std::string thumbnail_url;
    std::string client_used;

    std::vector<YouTubeFormat> progressive_formats;
    std::vector<YouTubeFormat> video_formats;
    std::vector<YouTubeFormat> audio_formats;

    YouTubeFormat best_video;
    YouTubeFormat best_audio;
    YouTubeFormat best_progressive;

    bool has_playable_formats() const {
        return !progressive_formats.empty() || (!video_formats.empty() && !audio_formats.empty());
    }
};

class YouTubeEngine {
public:
    // URL pattern recognition & ID extraction
    static bool is_youtube_url(const std::string& url);
    static std::string extract_video_id(const std::string& url);
    static YouTubeUrlKind classify_url(const std::string& url);
    static std::string extract_playlist_id(const std::string& url);
    static bool is_playlist_url(const std::string& url);
    static bool is_pure_playlist_url(const std::string& url);
    static bool is_mix_playlist_id(const std::string& playlist_id);
    static bool is_private_account_playlist_id(const std::string& playlist_id);

    // Core extraction following yt-dlp's multi-client fallback hierarchy
    static bool extract_video_info(
        const std::string& url_or_id,
        YouTubeVideoInfo& out_info,
        std::string* out_error = nullptr,
        const std::atomic<bool>* cancel_flag = nullptr);

    // Playlist extraction via /playlist HTML ytInitialData + InnerTube /browse continuations
    static bool extract_playlist_info(
        const std::string& url_or_id,
        YouTubePlaylistInfo& out_info,
        std::string* out_error = nullptr,
        std::function<bool(int fetched, int total)> progress_cb = nullptr,
        const std::atomic<bool>* cancel_flag = nullptr,
        size_t max_items = 2000);

    // Deterministic preset selector shared across JIT playlist items & CLI
    static bool select_format_for_preset(
        const YouTubeVideoInfo& info,
        YouTubeQualityPreset preset,
        bool ffmpeg_available,
        YouTubeFormat& out_video_fmt,
        YouTubeFormat& out_audio_fmt,
        bool& out_is_muxed);

    // Offline-testable HTML & InnerTube playlist JSON parsers
    static bool extract_yt_initial_data_json(const std::string& html, std::string& out_json);
    static bool parse_playlist_browse_response(
        const std::string& response_json,
        const std::string& playlist_id,
        YouTubePlaylistInfo& out_info,
        std::string& out_continuation_token,
        std::unordered_set<std::string>& seen_video_ids,
        bool is_continuation_page = false,
        std::string* out_error = nullptr);

    // Range request prober: verifies stream accepts range requests and is not 403-capped
    static bool probe_stream_range(
        const std::string& url,
        const std::string& user_agent,
        uint64_t content_length = 0,
        const std::atomic<bool>* cancel_flag = nullptr);

    // Helper: format duration string e.g. "03:45"
    static std::string format_duration(uint64_t seconds);

    // Helper: format bitrate / size string
    static std::string format_bitrate(uint64_t bps);

    // Visitor data session token helper (bypasses YouTube anti-bot / login_required checks)
    static std::string get_or_fetch_visitor_data(
        const std::string& video_id,
        const std::atomic<bool>* cancel_flag = nullptr);
    static void invalidate_visitor_data();

private:
    struct InnerTubeClient {
        std::string name;
        std::string client_name;
        std::string client_version;
        std::string client_id;
        int android_sdk_version{0};
        std::string os_name;
        std::string os_version;
        std::string platform;
        std::string client_form_factor;
        std::string device_make;
        std::string device_model;
        std::string user_agent;
        std::string embed_url;
    };

    static std::vector<InnerTubeClient> get_client_hierarchy();

    static bool query_innertube_client(
        const InnerTubeClient& client,
        const std::string& video_id,
        const std::string& visitor_data,
        std::string& out_response_json,
        std::string* out_error,
        const std::atomic<bool>* cancel_flag = nullptr);

    static bool query_playlist_browse_page(
        const std::string& browse_id,
        const std::string& continuation_token,
        const std::string& visitor_data,
        const std::string& client_version,
        std::string& out_response_json,
        long* out_http_code,
        std::string* out_error,
        const std::atomic<bool>* cancel_flag = nullptr);

    static bool parse_player_response(
        const std::string& json_str,
        const InnerTubeClient& client,
        const std::string& video_id,
        YouTubeVideoInfo& out_info,
        std::string* out_error);

    static bool is_valid_stream_url(const std::string& url);
    static void parse_codecs_from_mime(
        const std::string& mime,
        std::string& out_container,
        std::string& out_vcodec,
        std::string& out_acodec);
};

} // namespace opendm
