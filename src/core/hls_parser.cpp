#include "hls_parser.hpp"
#include "curl_utils.hpp"
#include "site_grabber.hpp"
#include "win32_unicode.hpp"

#include <curl/curl.h>
#include <algorithm>
#include <cctype>
#include <map>
#include <sstream>

namespace opendm {

namespace {

constexpr size_t MAX_HLS_PLAYLIST_BYTES = 4 * 1024 * 1024;

size_t hls_curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t total = size * nmemb;
    auto* buf = static_cast<std::string*>(userdata);
    if (!buf || buf->size() + total > MAX_HLS_PLAYLIST_BYTES) return 0;
    buf->append(ptr, total);
    return total;
}

std::string trim_line(std::string_view sv) {
    while (!sv.empty() && static_cast<unsigned char>(sv.front()) <= 32) sv.remove_prefix(1);
    while (!sv.empty() && static_cast<unsigned char>(sv.back()) <= 32) sv.remove_suffix(1);
    return std::string(sv);
}

// Parses HLS attribute lists like: BANDWIDTH=2500000,RESOLUTION=1920x1080,CODECS="avc1.640028,mp4a.40.2"
std::map<std::string, std::string> parse_hls_attributes(std::string_view raw) {
    std::map<std::string, std::string> attrs;
    size_t pos = 0;
    const size_t n = raw.size();
    while (pos < n) {
        while (pos < n && (raw[pos] == ' ' || raw[pos] == '\t' || raw[pos] == ',')) ++pos;
        if (pos >= n) break;
        size_t eq = raw.find('=', pos);
        if (eq == std::string_view::npos) break;
        std::string key = trim_line(raw.substr(pos, eq - pos));
        for (char& c : key) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        pos = eq + 1;
        if (pos >= n) break;

        std::string val;
        if (raw[pos] == '"') {
            ++pos;
            size_t end_q = raw.find('"', pos);
            if (end_q == std::string_view::npos) {
                val = std::string(raw.substr(pos));
                pos = n;
            } else {
                val = std::string(raw.substr(pos, end_q - pos));
                pos = end_q + 1;
            }
        } else {
            size_t comma = raw.find(',', pos);
            if (comma == std::string_view::npos) {
                val = trim_line(raw.substr(pos));
                pos = n;
            } else {
                val = trim_line(raw.substr(pos, comma - pos));
                pos = comma + 1;
            }
        }
        if (!key.empty()) {
            attrs[std::move(key)] = std::move(val);
        }
    }
    return attrs;
}

uint64_t parse_u64_safe(const std::string& s) {
    try { return std::stoull(s); } catch (...) { return 0; }
}

double parse_double_safe(const std::string& s) {
    try { return std::stod(s); } catch (...) { return 0.0; }
}

void parse_resolution(const std::string& res, int& out_w, int& out_h) {
    size_t x = res.find('x');
    if (x == std::string::npos) x = res.find('X');
    if (x == std::string::npos) return;
    try {
        out_w = std::stoi(res.substr(0, x));
        out_h = std::stoi(res.substr(x + 1));
    } catch (...) {
        out_w = 0;
        out_h = 0;
    }
}

std::string strip_utf8_bom(std::string_view sv) {
    if (sv.size() >= 3 &&
        static_cast<unsigned char>(sv[0]) == 0xEF &&
        static_cast<unsigned char>(sv[1]) == 0xBB &&
        static_cast<unsigned char>(sv[2]) == 0xBF) {
        sv.remove_prefix(3);
    }
    return std::string(sv);
}

} // namespace

bool HlsParser::is_hls_manifest(const std::string& content) {
    std::string clean = strip_utf8_bom(content);
    std::string trimmed = trim_line(clean);
    return trimmed.rfind("#EXTM3U", 0) == 0;
}

bool HlsParser::parse_m3u8(const std::string& content,
                           const std::string& playlist_url,
                           HlsPlaylist& out_playlist,
                           std::string* out_error) {
    out_playlist = HlsPlaylist{};
    out_playlist.base_url = playlist_url;

    std::string clean = strip_utf8_bom(content);
    if (!is_hls_manifest(clean)) {
        if (out_error) *out_error = "Playlist does not begin with #EXTM3U header.";
        return false;
    }

    std::istringstream iss(clean);
    std::string raw_line;

    bool awaiting_variant_url = false;
    HlsVariant pending_variant;
    bool awaiting_seg_url = false;
    HlsSegment pending_segment;

    while (std::getline(iss, raw_line)) {
        std::string line = trim_line(raw_line);
        if (line.empty()) continue;

        if (line[0] == '#') {
            if (line.rfind("#EXT-X-STREAM-INF:", 0) == 0) {
                out_playlist.is_master = true;
                auto attrs = parse_hls_attributes(std::string_view(line).substr(18));
                pending_variant = HlsVariant{};
                if (attrs.count("BANDWIDTH")) pending_variant.bandwidth = parse_u64_safe(attrs["BANDWIDTH"]);
                if (attrs.count("AVERAGE-BANDWIDTH")) pending_variant.average_bandwidth = parse_u64_safe(attrs["AVERAGE-BANDWIDTH"]);
                if (attrs.count("RESOLUTION")) parse_resolution(attrs["RESOLUTION"], pending_variant.width, pending_variant.height);
                if (attrs.count("FRAME-RATE")) pending_variant.frame_rate = parse_double_safe(attrs["FRAME-RATE"]);
                if (attrs.count("CODECS")) pending_variant.codecs = attrs["CODECS"];
                if (attrs.count("AUDIO")) pending_variant.audio_group = attrs["AUDIO"];
                if (attrs.count("SUBTITLES")) pending_variant.subtitle_group = attrs["SUBTITLES"];
                if (attrs.count("NAME")) pending_variant.name = attrs["NAME"];
                awaiting_variant_url = true;
            } else if (line.rfind("#EXT-X-MEDIA:", 0) == 0) {
                out_playlist.is_master = true;
                auto attrs = parse_hls_attributes(std::string_view(line).substr(13));
                HlsMediaRendition r;
                if (attrs.count("TYPE")) r.type = attrs["TYPE"];
                if (attrs.count("GROUP-ID")) r.group_id = attrs["GROUP-ID"];
                if (attrs.count("NAME")) r.name = attrs["NAME"];
                if (attrs.count("LANGUAGE")) r.language = attrs["LANGUAGE"];
                if (attrs.count("URI")) r.url = SiteGrabber::resolve_url(playlist_url, attrs["URI"]);
                if (attrs.count("DEFAULT")) r.is_default = (sys::ascii_tolower(attrs["DEFAULT"]) == "yes");
                if (attrs.count("AUTOSELECT")) r.auto_select = (sys::ascii_tolower(attrs["AUTOSELECT"]) == "yes");
                if (!r.type.empty()) {
                    out_playlist.renditions.push_back(std::move(r));
                }
            } else if (line.rfind("#EXTINF:", 0) == 0) {
                std::string dur_str = line.substr(8);
                size_t comma = dur_str.find(',');
                if (comma != std::string::npos) dur_str = dur_str.substr(0, comma);
                pending_segment = HlsSegment{};
                pending_segment.duration_sec = parse_double_safe(trim_line(dur_str));
                awaiting_seg_url = true;
            } else if (line.rfind("#EXT-X-BYTERANGE:", 0) == 0) {
                pending_segment.byte_range = trim_line(line.substr(17));
            } else if (line.rfind("#EXT-X-TARGETDURATION:", 0) == 0) {
                out_playlist.target_duration_sec = parse_double_safe(trim_line(line.substr(22)));
            } else if (line.rfind("#EXT-X-MAP:", 0) == 0) {
                auto attrs = parse_hls_attributes(std::string_view(line).substr(11));
                if (attrs.count("URI")) {
                    out_playlist.init_map_url = SiteGrabber::resolve_url(playlist_url, attrs["URI"]);
                }
            } else if (line.rfind("#EXT-X-KEY:", 0) == 0) {
                auto attrs = parse_hls_attributes(std::string_view(line).substr(11));
                if (attrs.count("METHOD")) out_playlist.key.method = attrs["METHOD"];
                if (attrs.count("URI")) out_playlist.key.uri = SiteGrabber::resolve_url(playlist_url, attrs["URI"]);
                if (attrs.count("IV")) out_playlist.key.iv = attrs["IV"];
            } else if (line == "#EXT-X-ENDLIST") {
                out_playlist.has_endlist = true;
            }
            continue;
        }

        // Non-comment URI line
        std::string resolved = SiteGrabber::resolve_url(playlist_url, line);
        if (awaiting_variant_url) {
            pending_variant.url = resolved;
            if (!pending_variant.url.empty()) {
                out_playlist.variants.push_back(std::move(pending_variant));
            }
            awaiting_variant_url = false;
        } else if (awaiting_seg_url) {
            pending_segment.url = resolved;
            if (!pending_segment.url.empty()) {
                out_playlist.total_duration_sec += pending_segment.duration_sec;
                out_playlist.segments.push_back(std::move(pending_segment));
            }
            awaiting_seg_url = false;
        }
    }

    if (!out_playlist.is_master) {
        out_playlist.is_live = !out_playlist.has_endlist;
    }

    // Sort variants highest resolution & bandwidth first
    std::sort(out_playlist.variants.begin(), out_playlist.variants.end(),
              [](const HlsVariant& a, const HlsVariant& b) {
                  if (a.height != b.height) return a.height > b.height;
                  if (a.width != b.width) return a.width > b.width;
                  return a.bandwidth > b.bandwidth;
              });

    if (out_playlist.variants.empty() && out_playlist.segments.empty()) {
        if (out_error) *out_error = "HLS playlist contained no playable variants or media segments.";
        return false;
    }
    return true;
}

bool HlsParser::fetch_and_parse(const std::string& playlist_url,
                                HlsPlaylist& out_playlist,
                                const std::vector<std::pair<std::string, std::string>>& headers,
                                std::string* out_error) {
    CURL* curl = curl_easy_init();
    if (!curl) {
        if (out_error) *out_error = "Failed to initialize CURL for HLS playlist.";
        return false;
    }

    std::string body;
    struct curl_slist* hdr_list = nullptr;
    for (const auto& [k, v] : headers) {
        if (!k.empty()) {
            std::string h = k + ": " + v;
            hdr_list = curl_slist_append(hdr_list, h.c_str());
        }
    }

    net::configure_curl_ssl(curl);
    curl_easy_setopt(curl, CURLOPT_URL, playlist_url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 12L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, hls_curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    if (hdr_list) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdr_list);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    char* eff_raw = nullptr;
    curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &eff_raw);
    std::string eff_url = (eff_raw && *eff_raw) ? eff_raw : playlist_url;

    if (hdr_list) curl_slist_free_all(hdr_list);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        if (out_error) *out_error = std::string("HLS fetch error: ") + curl_easy_strerror(res);
        return false;
    }
    if (http_code >= 400) {
        if (out_error) *out_error = "HLS playlist returned HTTP " + std::to_string(http_code);
        return false;
    }
    return parse_m3u8(body, eff_url, out_playlist, out_error);
}

const HlsVariant* HlsParser::select_best_variant(const HlsPlaylist& playlist) {
    if (playlist.variants.empty()) return nullptr;
    return &playlist.variants.front();
}

std::string HlsParser::format_variant_label(const HlsVariant& variant) {
    std::ostringstream oss;
    if (variant.height > 0) {
        oss << variant.height << "p";
    } else if (!variant.name.empty()) {
        oss << variant.name;
    } else {
        oss << "Stream";
    }
    if (variant.frame_rate > 31.0) {
        oss << " " << static_cast<int>(variant.frame_rate + 0.5) << "fps";
    }
    if (variant.bandwidth > 0) {
        oss << " (" << (variant.bandwidth / 1000) << " kbps)";
    }
    return oss.str();
}

} // namespace opendm
