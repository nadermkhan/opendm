#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace opendm {

struct HlsVariant {
    std::string url;
    uint64_t bandwidth{0};
    uint64_t average_bandwidth{0};
    int width{0};
    int height{0};
    double frame_rate{0.0};
    std::string codecs;
    std::string audio_group;
    std::string subtitle_group;
    std::string name;
};

struct HlsMediaRendition {
    std::string type;      // "AUDIO" or "SUBTITLES" or "CLOSED-CAPTIONS"
    std::string group_id;
    std::string name;
    std::string language;
    std::string url;
    bool is_default{false};
    bool auto_select{false};
};

struct HlsSegment {
    std::string url;
    double duration_sec{0.0};
    std::string byte_range;
};

struct HlsKeyInfo {
    std::string method; // "NONE", "AES-128", "SAMPLE-AES", etc.
    std::string uri;
    std::string iv;
    bool is_drm() const {
        return !method.empty() && method != "NONE" && method != "AES-128";
    }
    bool is_encrypted() const {
        return !method.empty() && method != "NONE";
    }
};

struct HlsPlaylist {
    std::string base_url;
    bool is_master{false};
    bool is_live{false};
    bool has_endlist{false};
    double target_duration_sec{0.0};
    double total_duration_sec{0.0};
    std::string init_map_url;
    HlsKeyInfo key;
    std::vector<HlsVariant> variants;
    std::vector<HlsMediaRendition> renditions;
    std::vector<HlsSegment> segments;
};

class HlsParser {
public:
    static bool is_hls_manifest(const std::string& content);
    static bool parse_m3u8(const std::string& content,
                           const std::string& playlist_url,
                           HlsPlaylist& out_playlist,
                           std::string* out_error = nullptr);
    static bool fetch_and_parse(const std::string& playlist_url,
                                HlsPlaylist& out_playlist,
                                const std::vector<std::pair<std::string, std::string>>& headers = {},
                                std::string* out_error = nullptr);
    static const HlsVariant* select_best_variant(const HlsPlaylist& playlist);
    static std::string format_variant_label(const HlsVariant& variant);
};

} // namespace opendm
