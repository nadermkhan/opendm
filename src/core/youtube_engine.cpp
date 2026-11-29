#include "youtube_engine.hpp"
#include "dash_parser.hpp"
#include "curl_utils.hpp"
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <regex>
#include <sstream>
#include <iomanip>
#include <iostream>
#include <algorithm>
#include <unordered_set>
#include <mutex>
#include <thread>
#include <chrono>
#include <cctype>

namespace opendm {

using json = nlohmann::json;

namespace {

static std::string s_cached_visitor_data;
static std::mutex s_visitor_mutex;

size_t curl_string_write(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    std::string* str = static_cast<std::string*>(userp);
    str->append(static_cast<char*>(contents), total);
    return total;
}

size_t curl_discard_write(void* contents, size_t size, size_t nmemb, void* userp) {
    return size * nmemb;
}

int curl_cancel_xferinfo(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* cancel_flag = static_cast<const std::atomic<bool>*>(clientp);
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        return 1; // Abort CURL operation immediately
    }
    return 0;
}

void attach_curl_cancel_hook(CURL* curl, const std::atomic<bool>* cancel_flag) {
    if (curl && cancel_flag) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, curl_cancel_xferinfo);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool>*>(cancel_flag));
    }
}

bool sleep_abortable(int total_ms, const std::atomic<bool>* cancel_flag) {
    const int step_ms = 25;
    for (int waited = 0; waited < total_ms; waited += step_ms) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(step_ms, total_ms - waited)));
    }
    return !(cancel_flag && cancel_flag->load(std::memory_order_relaxed));
}

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool is_youtube_host(const std::string& host_lower) {
    if (host_lower == "youtu.be" || host_lower == "youtube.com" || host_lower == "youtube-nocookie.com") {
        return true;
    }
    if (host_lower.size() > 12 && host_lower.rfind(".youtube.com") == host_lower.size() - 12) {
        return true;
    }
    if (host_lower.size() > 20 && host_lower.rfind(".youtube-nocookie.com") == host_lower.size() - 20) {
        return true;
    }
    return false;
}

std::string extract_url_host_lower(const std::string& url) {
    size_t scheme_pos = url.find("://");
    size_t host_start = 0;
    if (scheme_pos != std::string::npos) {
        host_start = scheme_pos + 3;
    } else if (url.find('/') != std::string::npos) {
        host_start = 0;
    } else {
        return "";
    }
    size_t host_end = url.find_first_of("/?#:", host_start);
    std::string host = (host_end == std::string::npos)
        ? url.substr(host_start)
        : url.substr(host_start, host_end - host_start);
    std::string low = to_lower_ascii(host);
    if (scheme_pos == std::string::npos && !is_youtube_host(low)) {
        return "";
    }
    return low;
}

} // namespace

std::string quality_preset_to_string(YouTubeQualityPreset preset) {
    switch (preset) {
        case YouTubeQualityPreset::P2160: return "2160p";
        case YouTubeQualityPreset::P1440: return "1440p";
        case YouTubeQualityPreset::P1080: return "1080p";
        case YouTubeQualityPreset::P720: return "720p";
        case YouTubeQualityPreset::P480: return "480p";
        case YouTubeQualityPreset::P360: return "360p";
        case YouTubeQualityPreset::AUDIO_BEST_M4A: return "audio_m4a";
        case YouTubeQualityPreset::BEST_AVAILABLE:
        default: return "best";
    }
}

YouTubeQualityPreset quality_preset_from_string(const std::string& s) {
    std::string low = to_lower_ascii(s);
    if (low == "2160p" || low == "2160" || low == "4k") return YouTubeQualityPreset::P2160;
    if (low == "1440p" || low == "1440" || low == "2k") return YouTubeQualityPreset::P1440;
    if (low == "1080p" || low == "1080") return YouTubeQualityPreset::P1080;
    if (low == "720p" || low == "720") return YouTubeQualityPreset::P720;
    if (low == "480p" || low == "480") return YouTubeQualityPreset::P480;
    if (low == "360p" || low == "360") return YouTubeQualityPreset::P360;
    if (low == "audio" || low == "audio_m4a" || low == "m4a" || low == "mp3") return YouTubeQualityPreset::AUDIO_BEST_M4A;
    return YouTubeQualityPreset::BEST_AVAILABLE;
}

bool YouTubeEngine::is_youtube_url(const std::string& url) {
    if (url.empty()) return false;
    std::string host = extract_url_host_lower(url);
    if (is_youtube_host(host)) {
        if (host == "youtu.be" && url.find("youtu.be/") != std::string::npos) {
            return true;
        }
        if (url.find("/watch") != std::string::npos ||
            url.find("/shorts/") != std::string::npos ||
            url.find("/embed/") != std::string::npos ||
            url.find("/v/") != std::string::npos ||
            url.find("/live/") != std::string::npos) {
            return true;
        }
        if (!extract_video_id(url).empty()) {
            return true;
        }
    }
    // Also check if raw 11-char ID
    if (url.length() == 11) {
        static const std::regex id_rx("^[0-9A-Za-z_-]{11}$");
        if (std::regex_match(url, id_rx)) return true;
    }
    return false;
}

std::string YouTubeEngine::extract_video_id(const std::string& url) {
    if (url.empty()) return "";
    if (url.length() == 11) {
        static const std::regex id_rx("^[0-9A-Za-z_-]{11}$");
        if (std::regex_match(url, id_rx)) return url;
    }

    // Check for ?v=, &v=, /shorts/, /embed/, /v/, /live/, youtu.be/
    {
        static const std::regex v_param_rx(R"((?:[?&]v=|\/shorts\/|\/embed\/|\/v\/|\/live\/|youtu\.be\/)([0-9A-Za-z_-]{11}))");
        std::smatch m;
        if (std::regex_search(url, m, v_param_rx) && m.size() > 1) {
            return m[1].str();
        }
    }

    return "";
}

bool YouTubeEngine::is_mix_playlist_id(const std::string& playlist_id) {
    if (playlist_id.size() < 2) return false;
    std::string upper;
    upper.reserve(playlist_id.size());
    for (char c : playlist_id) {
        upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    // Curated YouTube Music albums/playlists use RDCLAK5uy_; dynamic algorithmic mixes use RD...
    if (upper.rfind("RDCLAK", 0) == 0) {
        return false;
    }
    return upper.rfind("RD", 0) == 0;
}

bool YouTubeEngine::is_private_account_playlist_id(const std::string& playlist_id) {
    std::string upper;
    upper.reserve(playlist_id.size());
    for (char c : playlist_id) {
        upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    return upper == "WL" || upper == "LL" || upper == "LM" || upper == "HL";
}

std::string YouTubeEngine::extract_playlist_id(const std::string& url) {
    if (url.empty()) return "";
    // Direct playlist ID support (for CLI/testing/API inputs)
    if (url.find("://") == std::string::npos && url.find('/') == std::string::npos) {
        static const std::regex raw_pl_rx("^(?:PL|UU|FL|OLAK5uy_|RDCLAK5uy_|RD|WL|LL|LM|HL)[0-9A-Za-z_-]{0,120}$");
        if (std::regex_match(url, raw_pl_rx)) {
            return url;
        }
        return "";
    }

    std::string host = extract_url_host_lower(url);
    if (!is_youtube_host(host)) {
        return "";
    }

    static const std::regex list_rx(R"([?&]list=([0-9A-Za-z_-]{2,128}))");
    std::smatch m;
    if (std::regex_search(url, m, list_rx) && m.size() > 1) {
        return m[1].str();
    }
    static const std::regex browse_vl_rx(R"(\/browse\/VL([0-9A-Za-z_-]{2,128}))");
    if (std::regex_search(url, m, browse_vl_rx) && m.size() > 1) {
        return m[1].str();
    }
    return "";
}

YouTubeUrlKind YouTubeEngine::classify_url(const std::string& url) {
    std::string vid = extract_video_id(url);
    std::string pid = extract_playlist_id(url);

    if (vid.empty() && pid.empty()) {
        return YouTubeUrlKind::NOT_YOUTUBE;
    }
    if (!pid.empty()) {
        if (is_mix_playlist_id(pid)) {
            return vid.empty() ? YouTubeUrlKind::UNSUPPORTED_MIX : YouTubeUrlKind::SINGLE_VIDEO;
        }
        if (is_private_account_playlist_id(pid)) {
            return vid.empty() ? YouTubeUrlKind::UNSUPPORTED_PRIVATE : YouTubeUrlKind::SINGLE_VIDEO;
        }
        return vid.empty() ? YouTubeUrlKind::PURE_PLAYLIST : YouTubeUrlKind::VIDEO_IN_PLAYLIST;
    }
    return YouTubeUrlKind::SINGLE_VIDEO;
}

bool YouTubeEngine::is_playlist_url(const std::string& url) {
    YouTubeUrlKind kind = classify_url(url);
    return kind == YouTubeUrlKind::PURE_PLAYLIST || kind == YouTubeUrlKind::VIDEO_IN_PLAYLIST;
}

bool YouTubeEngine::is_pure_playlist_url(const std::string& url) {
    return classify_url(url) == YouTubeUrlKind::PURE_PLAYLIST;
}

std::vector<YouTubeEngine::InnerTubeClient> YouTubeEngine::get_client_hierarchy() {
    std::vector<InnerTubeClient> clients;

    // 1. ANDROID_VR: Primary 4K (2160p) VP9/AV1 + H.264 adaptive client.
    // Native ExoPlayer client delivering direct signed range-seekable 4K/1440p/1080p URLs without PO token.
    {
        InnerTubeClient c;
        c.name = "ANDROID_VR";
        c.client_name = "ANDROID_VR";
        c.client_version = "1.65.10";
        c.client_id = "28";
        c.device_make = "Oculus";
        c.device_model = "Quest 3";
        c.android_sdk_version = 32;
        c.os_name = "Android";
        c.os_version = "12L";
        c.platform = "MOBILE";
        c.user_agent = "com.google.android.apps.youtube.vr.oculus/1.65.10 (Linux; U; Android 12L; eureka-user Build/SQ3A.220605.009.A1) gzip";
        clients.push_back(c);
    }

    // 2. VISIONOS: Secondary high-definition client (Apple Vision Pro RealityDevice17,1).
    {
        InnerTubeClient c;
        c.name = "VISIONOS";
        c.client_name = "VISIONOS";
        c.client_version = "1.02";
        c.client_id = "101";
        c.device_make = "Apple";
        c.device_model = "RealityDevice17,1";
        c.os_name = "visionOS";
        c.os_version = "26.5.23O471";
        c.platform = "DESKTOP";
        c.user_agent = "Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15";
        clients.push_back(c);
    }

    // 3. ANDROID_TESTSUITE: High-res Android fallback client supported by DownloadSession.
    {
        InnerTubeClient c;
        c.name = "ANDROID_TESTSUITE";
        c.client_name = "ANDROID_TESTSUITE";
        c.client_version = "1.9";
        c.client_id = "30";
        c.android_sdk_version = 30;
        c.os_name = "Android";
        c.os_version = "11";
        c.platform = "MOBILE";
        c.user_agent = "com.google.android.youtube/1.9 (Linux; U; Android 11) gzip";
        clients.push_back(c);
    }

    // 4. ANDROID_KIDS: Unlocks 1080p/4K adaptive streams on "Made for Kids" videos where VR/VisionOS/TestSuite return UNPLAYABLE.
    {
        InnerTubeClient c;
        c.name = "ANDROID_KIDS";
        c.client_name = "ANDROID_KIDS";
        c.client_version = "9.40.2";
        c.client_id = "18";
        c.android_sdk_version = 34;
        c.os_name = "Android";
        c.os_version = "14";
        c.platform = "MOBILE";
        c.user_agent = "com.google.android.apps.youtube.kids/9.40.2 (Linux; U; Android 14) gzip";
        clients.push_back(c);
    }

    // 5. IOS_KIDS: Secondary Kids client delivering direct 1080p adaptive streams without PO token.
    {
        InnerTubeClient c;
        c.name = "IOS_KIDS";
        c.client_name = "IOS_KIDS";
        c.client_version = "9.40.2";
        c.client_id = "19";
        c.device_make = "Apple";
        c.device_model = "iPhone16,2";
        c.os_name = "iPhone";
        c.os_version = "18.1.0.22B83";
        c.platform = "MOBILE";
        c.user_agent = "com.google.ios.youtubekids/9.40.2 (iPhone16,2; U; CPU iOS 18_1_0 like Mac OS X;)";
        clients.push_back(c);
    }

    // 4. TVHTML5 (Cobalt 25.lts): Returns clean direct streams for 4K VP9 TV playback.
    {
        InnerTubeClient c;
        c.name = "TVHTML5";
        c.client_name = "TVHTML5";
        c.client_version = "7.20260707.07.00";
        c.client_id = "7";
        c.os_name = "ChromiumStylePlatform";
        c.platform = "TV";
        c.user_agent = "Mozilla/5.0 (ChromiumStylePlatform) Cobalt/25.lts.30.1034943-gold (unlike Gecko), Unknown_TV_Unknown_0/Unknown (Unknown, Unknown)";
        clients.push_back(c);
    }

    // 5. TVHTML5_SIMPLY_EMBEDDED_PLAYER: Bypasses age-gate and music/embed restrictions.
    {
        InnerTubeClient c;
        c.name = "TVHTML5_SIMPLY";
        c.client_name = "TVHTML5_SIMPLY_EMBEDDED_PLAYER";
        c.client_version = "2.0";
        c.client_id = "85";
        c.platform = "TV";
        c.user_agent = "Mozilla/5.0 (PlayStation; PlayStation 4/12.00) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/15.4 Safari/605.1.15";
        c.embed_url = "https://www.youtube.com/";
        clients.push_back(c);
    }

    // 6. IOS: Native Apple mobile client.
    {
        InnerTubeClient c;
        c.name = "IOS";
        c.client_name = "IOS";
        c.client_version = "21.26.4";
        c.client_id = "5";
        c.device_make = "Apple";
        c.device_model = "iPhone16,2";
        c.os_name = "iPhone";
        c.os_version = "18.3.2.22D82";
        c.platform = "MOBILE";
        c.user_agent = "com.google.ios.youtube/21.26.4 (iPhone16,2; U; CPU iOS 18_3_2 like Mac OS X;)";
        clients.push_back(c);
    }

    // 7. ANDROID: Progressive 360p fallback client (kept after all HD/4K clients).
    {
        InnerTubeClient c;
        c.name = "ANDROID";
        c.client_name = "ANDROID";
        c.client_version = "21.26.364";
        c.client_id = "3";
        c.android_sdk_version = 30;
        c.os_name = "Android";
        c.os_version = "11";
        c.platform = "MOBILE";
        c.user_agent = "com.google.android.youtube/21.26.364 (Linux; U; Android 11) gzip";
        clients.push_back(c);
    }

    // 8. WEB_EMBEDDED_PLAYER: Embedded desktop player fallback.
    {
        InnerTubeClient c;
        c.name = "WEB_EMBEDDED_PLAYER";
        c.client_name = "WEB_EMBEDDED_PLAYER";
        c.client_version = "2.20260708.00.00";
        c.client_id = "56";
        c.platform = "DESKTOP";
        c.user_agent = "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/15.5 Safari/605.1.15,gzip(gfe)";
        c.embed_url = "https://www.youtube.com";
        clients.push_back(c);
    }

    return clients;
}

bool YouTubeEngine::is_valid_stream_url(const std::string& url) {
    if (url.empty()) return false;
    if (url.find("sabr=1") != std::string::npos ||
        url.find("sabr=2") != std::string::npos) {
        return false;
    }
    // Reject c=WEB URLs with encrypted n= challenge
    if ((url.find("c=WEB") != std::string::npos || url.find("c=web") != std::string::npos) &&
        (url.find("?n=") != std::string::npos || url.find("&n=") != std::string::npos)) {
        return false;
    }
    return true;
}

void YouTubeEngine::parse_codecs_from_mime(
    const std::string& mime,
    std::string& out_container,
    std::string& out_vcodec,
    std::string& out_acodec) {

    out_container = "MP4";
    out_vcodec = "";
    out_acodec = "";

    if (mime.find("video/webm") != std::string::npos || mime.find("audio/webm") != std::string::npos) {
        out_container = "WEBM";
    } else if (mime.find("audio/mp4") != std::string::npos) {
        out_container = "M4A";
    } else if (mime.find("video/mp4") != std::string::npos) {
        out_container = "MP4";
    }

    // Extract codecs parameter: codecs="avc1.4d401f, mp4a.40.2"
    size_t c_pos = mime.find("codecs=\"");
    if (c_pos != std::string::npos) {
        size_t end_pos = mime.find("\"", c_pos + 8);
        if (end_pos != std::string::npos) {
            std::string codecs_str = mime.substr(c_pos + 8, end_pos - (c_pos + 8));
            size_t comma = codecs_str.find(",");
            if (comma != std::string::npos) {
                out_vcodec = codecs_str.substr(0, comma);
                out_acodec = codecs_str.substr(comma + 1);
                while (!out_acodec.empty() && out_acodec.front() == ' ') out_acodec.erase(0, 1);
            } else {
                if (mime.find("audio") != std::string::npos) {
                    out_acodec = codecs_str;
                } else {
                    out_vcodec = codecs_str;
                }
            }
        }
    }
}

std::string YouTubeEngine::get_or_fetch_visitor_data(
    const std::string& video_id,
    const std::atomic<bool>* cancel_flag) {
    {
        std::lock_guard<std::mutex> lock(s_visitor_mutex);
        if (!s_cached_visitor_data.empty()) {
            return s_cached_visitor_data;
        }
    }
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        return "";
    }

    // Fetch lightweight InnerTube guide/sw.js_data or compressed watch page
    std::string url = "https://www.youtube.com/sw.js_data";
    CURL* curl = curl_easy_init();
    if (!curl) return "";

    std::string html_resp;
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "User-Agent: Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0");
    headers = curl_slist_append(headers, "Accept-Language: en-US,en;q=0.5");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    net::configure_curl_ssl(curl);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    attach_curl_cancel_hook(curl, cancel_flag);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, ""); // Enable gzip/br decompression
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_string_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &html_resp);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    CURLcode res = curl_easy_perform(curl);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        return "";
    }

    auto extract_vd = [](const std::string& body) -> std::string {
        static const std::regex vd_rx(R"lit((?:\"VISITOR_DATA\":\s*\"([^\"]+)\"|\"(Cg[st][0-9A-Za-z_%=-]{16,})\"))lit");
        std::smatch m;
        if (std::regex_search(body, m, vd_rx)) {
            return (m[1].matched && !m[1].str().empty()) ? m[1].str() : m[2].str();
        }
        return "";
    };

    if (res == CURLE_OK && !html_resp.empty()) {
        std::string token = extract_vd(html_resp);
        if (!token.empty()) {
            std::lock_guard<std::mutex> lock(s_visitor_mutex);
            s_cached_visitor_data = token;
            return s_cached_visitor_data;
        }
    }

    // Fallback to compressed watch page if sw.js_data did not contain visitor data
    if (!video_id.empty()) {
        std::string watch_url = "https://www.youtube.com/watch?v=" + video_id;
        CURL* curl2 = curl_easy_init();
        if (curl2) {
            std::string watch_resp;
            struct curl_slist* h2 = nullptr;
            h2 = curl_slist_append(h2, "User-Agent: Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0");
            h2 = curl_slist_append(h2, "Accept-Language: en-US,en;q=0.5");

            curl_easy_setopt(curl2, CURLOPT_URL, watch_url.c_str());
            net::configure_curl_ssl(curl2);
            curl_easy_setopt(curl2, CURLOPT_NOSIGNAL, 1L);
            attach_curl_cancel_hook(curl2, cancel_flag);
            curl_easy_setopt(curl2, CURLOPT_HTTPHEADER, h2);
            curl_easy_setopt(curl2, CURLOPT_ACCEPT_ENCODING, "");
            curl_easy_setopt(curl2, CURLOPT_WRITEFUNCTION, curl_string_write);
            curl_easy_setopt(curl2, CURLOPT_WRITEDATA, &watch_resp);
            curl_easy_setopt(curl2, CURLOPT_TIMEOUT, 5L);
            curl_easy_setopt(curl2, CURLOPT_CONNECTTIMEOUT, 3L);
            curl_easy_setopt(curl2, CURLOPT_FOLLOWLOCATION, 1L);

            CURLcode res2 = curl_easy_perform(curl2);
            curl_slist_free_all(h2);
            curl_easy_cleanup(curl2);

            if (res2 == CURLE_OK && !watch_resp.empty()) {
                std::string token = extract_vd(watch_resp);
                if (!token.empty()) {
                    std::lock_guard<std::mutex> lock(s_visitor_mutex);
                    s_cached_visitor_data = token;
                    return s_cached_visitor_data;
                }
            }
        }
    }

    return "";
}

void YouTubeEngine::invalidate_visitor_data() {
    std::lock_guard<std::mutex> lock(s_visitor_mutex);
    s_cached_visitor_data.clear();
}

bool YouTubeEngine::query_innertube_client(
    const InnerTubeClient& client,
    const std::string& video_id,
    const std::string& visitor_data,
    std::string& out_response_json,
    std::string* out_error,
    const std::atomic<bool>* cancel_flag) {
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }
    CURL* curl = curl_easy_init();
    if (!curl) {
        if (out_error) *out_error = "Failed to initialize libcurl";
        return false;
    }

    json req;
    req["videoId"] = video_id;
    req["racyCheckOk"] = true;
    req["contentCheckOk"] = true; // FIX: Required for music/age-advisory 4K streams

    json client_obj;
    client_obj["clientName"] = client.client_name;
    client_obj["clientVersion"] = client.client_version;
    client_obj["hl"] = "en";
    client_obj["gl"] = "US";
    client_obj["timeZone"] = "UTC";
    client_obj["utcOffsetMinutes"] = 0;

    if (!visitor_data.empty()) {
        client_obj["visitorData"] = visitor_data;
    }
    if (client.android_sdk_version > 0) client_obj["androidSdkVersion"] = client.android_sdk_version;
    if (!client.os_name.empty()) client_obj["osName"] = client.os_name;
    if (!client.os_version.empty()) client_obj["osVersion"] = client.os_version;
    if (!client.platform.empty()) client_obj["platform"] = client.platform;
    if (!client.device_make.empty()) client_obj["deviceMake"] = client.device_make;
    if (!client.device_model.empty()) client_obj["deviceModel"] = client.device_model;
    if (!client.user_agent.empty()) client_obj["userAgent"] = client.user_agent;

    req["context"] = json::object();
    req["context"]["client"] = client_obj;

    if (!client.embed_url.empty()) {
        req["context"]["thirdParty"] = {
            {"embedUrl", "https://www.youtube.com/watch?v=" + video_id}
        };
    }

    // FIX: Only send html5Preference to HTML5/Web/TV clients, NEVER to native Android/iOS/VR apps
    bool is_native_mobile = (client.client_name.find("ANDROID") != std::string::npos ||
                             client.client_name.find("IOS") != std::string::npos);
    if (!is_native_mobile) {
        req["playbackContext"] = {
            {"contentPlaybackContext", {
                {"html5Preference", "HTML5_PREF_WANTS"}
            }}
        };
    }

    std::string req_body = req.dump();
    std::string response_data;

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    std::string ua_hdr = "User-Agent: " + client.user_agent;
    headers = curl_slist_append(headers, ua_hdr.c_str());
    std::string client_name_hdr = "X-YouTube-Client-Name: " + client.client_id;
    headers = curl_slist_append(headers, client_name_hdr.c_str());
    std::string client_ver_hdr = "X-YouTube-Client-Version: " + client.client_version;
    headers = curl_slist_append(headers, client_ver_hdr.c_str());

    // FIX: Attach X-Goog-Visitor-Id header so GVS edge tokens match visitorData
    if (!visitor_data.empty()) {
        std::string vd_hdr = "X-Goog-Visitor-Id: " + visitor_data;
        headers = curl_slist_append(headers, vd_hdr.c_str());
    }
    if (!is_native_mobile) {
        headers = curl_slist_append(headers, "Origin: https://www.youtube.com");
        headers = curl_slist_append(headers, "Referer: https://www.youtube.com/");
    }

    const char* api_url = "https://www.youtube.com/youtubei/v1/player?prettyPrint=false";
    curl_easy_setopt(curl, CURLOPT_URL, api_url);
    net::configure_curl_ssl(curl);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    attach_curl_cancel_hook(curl, cancel_flag);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req_body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(req_body.length()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_string_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_data);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || http_code != 200) {
        if (out_error) *out_error = "InnerTube request failed (HTTP " + std::to_string(http_code) + ", curl " + std::to_string(res) + ")";
        return false;
    }

    out_response_json = std::move(response_data);
    return true;
}

bool YouTubeEngine::probe_stream_range(
    const std::string& url,
    const std::string& user_agent,
    uint64_t content_length,
    const std::atomic<bool>* cancel_flag) {
    if (url.empty()) return false;
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) return false;

    uint64_t range_start = content_length > 65536 ? (content_length - 4096) : 2097152;
    uint64_t range_end = content_length > 65536 ? (content_length - 1) : 2098175;

    auto do_probe = [&](uint64_t start, uint64_t end) -> long {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) return 0;
        CURL* curl = curl_easy_init();
        if (!curl) return 0;

        std::string range_hdr = std::to_string(start) + "-" + std::to_string(end);
        struct curl_slist* headers = nullptr;
        if (!user_agent.empty()) {
            std::string ua = "User-Agent: " + user_agent;
            headers = curl_slist_append(headers, ua.c_str());
        }

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        net::configure_curl_ssl(curl);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        attach_curl_cancel_hook(curl, cancel_flag);
        curl_easy_setopt(curl, CURLOPT_RANGE, range_hdr.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_discard_write);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 6L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

        CURLcode res = curl_easy_perform(curl);
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);

        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        return (res == CURLE_OK) ? code : 0;
    };

    long code = do_probe(range_start, range_end);
    // FIX: Always fallback to byte 0-1023 if EOF/2MB range returns 416 or 404 (e.g. OTF streams or short clips)
    if (code == 416 || (content_length == 0 && code == 404)) {
        code = do_probe(0, 1023);
    }

    return (code == 200 || code == 206);
}

bool YouTubeEngine::parse_player_response(
    const std::string& json_str,
    const InnerTubeClient& client,
    const std::string& video_id,
    YouTubeVideoInfo& out_info,
    std::string* out_error) {
    json root;
    try {
        root = json::parse(json_str);
    } catch (const std::exception& e) {
        if (out_error) *out_error = std::string("JSON parse error: ") + e.what();
        return false;
    }

    auto jstr = [](const json& obj, const char* key, const std::string& def = "") -> std::string {
        if (!obj.is_object()) return def;
        auto it = obj.find(key);
        if (it == obj.end() || it->is_null()) return def;
        if (it->is_string()) return it->get<std::string>();
        if (it->is_number_integer()) return std::to_string(it->get<int64_t>());
        return def;
    };
    auto jint = [](const json& obj, const char* key, int def = 0) -> int {
        if (!obj.is_object()) return def;
        auto it = obj.find(key);
        if (it == obj.end() || it->is_null()) return def;
        if (it->is_number_integer()) return it->get<int>();
        if (it->is_string()) { try { return std::stoi(it->get<std::string>()); } catch (...) {} }
        return def;
    };
    auto ju64 = [](const json& obj, const char* key, uint64_t def = 0) -> uint64_t {
        if (!obj.is_object()) return def;
        auto it = obj.find(key);
        if (it == obj.end() || it->is_null()) return def;
        if (it->is_number_unsigned()) return it->get<uint64_t>();
        if (it->is_number_integer()) {
            int64_t v = it->get<int64_t>();
            return v > 0 ? static_cast<uint64_t>(v) : def;
        }
        if (it->is_string()) { try { return std::stoull(it->get<std::string>()); } catch (...) {} }
        return def;
    };

    if (!root.is_object()) {
        if (out_error) *out_error = "Response JSON is not an object";
        return false;
    }

    if (root.contains("playabilityStatus") && root["playabilityStatus"].is_object()) {
        std::string status = jstr(root["playabilityStatus"], "status");
        if (status != "OK") {
            std::string reason = jstr(root["playabilityStatus"], "reason", status);
            if (out_error) *out_error = "Playability status: " + status + " (" + reason + ")";
            return false;
        }
    }

    if (!root.contains("streamingData") || !root["streamingData"].is_object()) {
        if (out_error) *out_error = "Response contains no streamingData";
        return false;
    }

    out_info.video_id = video_id;
    out_info.client_used = client.name;

    if (root.contains("videoDetails") && root["videoDetails"].is_object()) {
        const auto& vd = root["videoDetails"];
        out_info.title = jstr(vd, "title");
        out_info.author = jstr(vd, "author");
        out_info.duration_seconds = ju64(vd, "lengthSeconds", 0);

        if (vd.contains("thumbnail") && vd["thumbnail"].is_object() &&
            vd["thumbnail"].contains("thumbnails") && vd["thumbnail"]["thumbnails"].is_array()) {
            const auto& thumbs = vd["thumbnail"]["thumbnails"];
            if (!thumbs.empty() && thumbs.back().is_object()) {
                out_info.thumbnail_url = jstr(thumbs.back(), "url");
            }
        }
    }

    const auto& sd = root["streamingData"];

    auto parse_fmt = [&](const json& j, bool is_prog, bool is_aud) -> YouTubeFormat {
        YouTubeFormat f;
        f.itag = jint(j, "itag", 0);
        f.quality_label = jstr(j, "qualityLabel");
        f.width = jint(j, "width", 0);
        f.height = jint(j, "height", 0);
        f.fps = jint(j, "fps", 0);
        f.mime_type = jstr(j, "mimeType");
        f.bitrate = ju64(j, "bitrate", 0);
        f.url = jstr(j, "url");
        f.user_agent = client.user_agent;
        f.is_progressive = is_prog;
        f.is_audio = is_aud;
        f.content_length = ju64(j, "contentLength", 0);

        parse_codecs_from_mime(f.mime_type, f.container, f.vcodec, f.acodec);

        if (f.quality_label.empty() && f.height > 0) {
            f.quality_label = std::to_string(f.height) + "p";
        }
        return f;
    };

    // FIX: Decouple progressive probe state from adaptive probe state!
    // Never allow a passing 360p progressive stream to mark adaptive streams as valid,
    // and sort adaptive streams highest-resolution first before probing.
    int prog_probe_attempts = 0;
    bool prog_probe_ok = false;

    if (sd.contains("formats") && sd["formats"].is_array()) {
        for (const auto& item : sd["formats"]) {
            if (!item.is_object()) continue;
            std::string u = jstr(item, "url");
            if (!is_valid_stream_url(u)) continue;

            YouTubeFormat fmt = parse_fmt(item, true, false);
            if (prog_probe_ok || (prog_probe_attempts++ < 2 && probe_stream_range(fmt.url, fmt.user_agent, fmt.content_length))) {
                prog_probe_ok = true;
                out_info.progressive_formats.push_back(fmt);
            }
        }
    }

    // Collect candidate adaptive formats first, sort highest resolution first, then verify
    std::vector<YouTubeFormat> candidate_videos;
    std::vector<YouTubeFormat> candidate_audios;

    if (sd.contains("adaptiveFormats") && sd["adaptiveFormats"].is_array()) {
        for (const auto& item : sd["adaptiveFormats"]) {
            if (!item.is_object()) continue;
            std::string u = jstr(item, "url");
            if (!is_valid_stream_url(u)) continue;

            std::string mime = jstr(item, "mimeType");
            bool is_aud = (mime.find("audio") != std::string::npos);
            YouTubeFormat fmt = parse_fmt(item, false, is_aud);
            if (is_aud) {
                candidate_audios.push_back(fmt);
            } else {
                candidate_videos.push_back(fmt);
            }
        }
    }

    // Sort candidate video formats by height descending so 4K/1440p/1080p are probed FIRST
    std::sort(candidate_videos.begin(), candidate_videos.end(),
        [](const YouTubeFormat& a, const YouTubeFormat& b) {
            if (a.height != b.height) return a.height > b.height;
            if (a.fps != b.fps) return a.fps > b.fps;
            return a.bitrate > b.bitrate;
        });

    int video_probe_attempts = 0;
    bool video_probe_ok = false;
    for (const auto& fmt : candidate_videos) {
        if (video_probe_ok || (video_probe_attempts < 4 && (++video_probe_attempts, probe_stream_range(fmt.url, fmt.user_agent, fmt.content_length)))) {
            video_probe_ok = true;
            out_info.video_formats.push_back(fmt);
        }
    }

    int audio_probe_attempts = 0;
    bool audio_probe_ok = false;
    for (const auto& fmt : candidate_audios) {
        if (audio_probe_ok || (audio_probe_attempts < 3 && (++audio_probe_attempts, probe_stream_range(fmt.url, fmt.user_agent, fmt.content_length)))) {
            audio_probe_ok = true;
            out_info.audio_formats.push_back(fmt);
        }
    }

    // FIX: Fallback to dashManifestUrl via DashParser if adaptiveFormats yielded no HD video
    if (out_info.video_formats.empty() && sd.contains("dashManifestUrl")) {
        std::string mpd_url = jstr(sd, "dashManifestUrl");
        DashManifest manifest;
        if (!mpd_url.empty() && DashParser::fetch_and_parse(mpd_url, manifest)) {
            for (const auto& v : manifest.video_streams) {
                if (!is_valid_stream_url(v.base_url)) continue;
                YouTubeFormat fmt;
                try { fmt.itag = std::stoi(v.id); } catch (...) { fmt.itag = 0; }
                fmt.width = static_cast<int>(v.width);
                fmt.height = static_cast<int>(v.height);
                fmt.quality_label = fmt.height > 0 ? (std::to_string(fmt.height) + "p") : "";
                fmt.bitrate = v.bandwidth;
                fmt.mime_type = v.mime_type + "; codecs=\"" + v.codecs + "\"";
                fmt.url = v.base_url;
                fmt.user_agent = client.user_agent;
                parse_codecs_from_mime(fmt.mime_type, fmt.container, fmt.vcodec, fmt.acodec);
                out_info.video_formats.push_back(fmt);
            }
            for (const auto& a : manifest.audio_streams) {
                if (!is_valid_stream_url(a.base_url)) continue;
                YouTubeFormat fmt;
                try { fmt.itag = std::stoi(a.id); } catch (...) { fmt.itag = 0; }
                fmt.bitrate = a.bandwidth;
                fmt.mime_type = a.mime_type + "; codecs=\"" + a.codecs + "\"";
                fmt.url = a.base_url;
                fmt.user_agent = client.user_agent;
                fmt.is_audio = true;
                parse_codecs_from_mime(fmt.mime_type, fmt.container, fmt.vcodec, fmt.acodec);
                out_info.audio_formats.push_back(fmt);
            }
        }
    }

    if (out_info.progressive_formats.empty() && out_info.video_formats.empty() && out_info.audio_formats.empty()) {
        if (out_error) *out_error = "Client " + client.name + " returned formats but none passed stream range verification";
        return false;
    }

    std::sort(out_info.progressive_formats.begin(), out_info.progressive_formats.end(),
        [](const YouTubeFormat& a, const YouTubeFormat& b) {
            if (a.height != b.height) return a.height > b.height;
            return a.bitrate > b.bitrate;
        });

    std::sort(out_info.video_formats.begin(), out_info.video_formats.end(),
        [](const YouTubeFormat& a, const YouTubeFormat& b) {
            if (a.height != b.height) return a.height > b.height;
            if (a.fps != b.fps) return a.fps > b.fps;
            return a.bitrate > b.bitrate;
        });

    std::sort(out_info.audio_formats.begin(), out_info.audio_formats.end(),
        [](const YouTubeFormat& a, const YouTubeFormat& b) {
            int a_score = (a.itag == 140 || a.container == "M4A") ? 10 : 0;
            int b_score = (b.itag == 140 || b.container == "M4A") ? 10 : 0;
            if (a_score != b_score) return a_score > b_score;
            return a.bitrate > b.bitrate;
        });

    if (!out_info.progressive_formats.empty()) {
        out_info.best_progressive = out_info.progressive_formats.front();
    }
    if (!out_info.video_formats.empty()) {
        out_info.best_video = out_info.video_formats.front();
    }
    if (!out_info.audio_formats.empty()) {
        out_info.best_audio = out_info.audio_formats.front();
    }

    return true;
}

bool YouTubeEngine::extract_video_info(
    const std::string& url_or_id,
    YouTubeVideoInfo& out_info,
    std::string* out_error,
    const std::atomic<bool>* cancel_flag) {
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }

    std::string vid = extract_video_id(url_or_id);
    if (vid.empty()) {
        if (out_error) *out_error = "Could not parse YouTube video ID from URL: " + url_or_id;
        return false;
    }

    std::vector<InnerTubeClient> clients = get_client_hierarchy();
    std::string primary_error;
    std::string last_error;

    // FIX 1: Always ensure visitorData is populated BEFORE the first extraction pass!
    std::string visitor_data = get_or_fetch_visitor_data(vid, cancel_flag);
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }

    YouTubeVideoInfo merged_info;
    std::unordered_set<int> seen_prog_itags;
    std::unordered_set<int> seen_video_itags;
    std::unordered_set<int> seen_audio_itags;
    std::vector<std::string> clients_used;

    auto has_adaptive_hd = [](const YouTubeVideoInfo& info) -> bool {
        if (info.audio_formats.empty()) return false;
        for (const auto& vf : info.video_formats) {
            if (vf.height >= 720) return true;
        }
        return false;
    };

    auto has_mp4_hd = [](const YouTubeVideoInfo& info) -> bool {
        bool has_m4a_or_mp4_audio = false;
        for (const auto& af : info.audio_formats) {
            if (af.container == "M4A" || af.container == "MP4") {
                has_m4a_or_mp4_audio = true;
                break;
            }
        }
        if (!has_m4a_or_mp4_audio) return false;
        for (const auto& vf : info.video_formats) {
            if (vf.container == "MP4" && vf.height >= 720) return true;
        }
        return false;
    };

    auto run_extraction_pass = [&](const std::string& v_data) -> bool {
        merged_info = YouTubeVideoInfo();
        merged_info.video_id = vid;
        seen_prog_itags.clear();
        seen_video_itags.clear();
        seen_audio_itags.clear();
        clients_used.clear();

        for (const auto& client : clients) {
            if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
                last_error = "Cancelled";
                return false;
            }
            std::string resp_json;
            std::string err;
            if (!query_innertube_client(client, vid, v_data, resp_json, &err, cancel_flag)) {
                last_error = client.name + ": " + err;
                if (primary_error.empty()) primary_error = last_error;
                continue;
            }

            YouTubeVideoInfo client_info;
            if (!parse_player_response(resp_json, client, vid, client_info, &err)) {
                last_error = client.name + ": " + err;
                if (primary_error.empty()) primary_error = last_error;
                continue;
            }

            if (merged_info.title.empty()) merged_info.title = client_info.title;
            if (merged_info.author.empty()) merged_info.author = client_info.author;
            if (merged_info.thumbnail_url.empty()) merged_info.thumbnail_url = client_info.thumbnail_url;
            if (merged_info.duration_seconds == 0) merged_info.duration_seconds = client_info.duration_seconds;

            bool added_any = false;

            for (const auto& fmt : client_info.progressive_formats) {
                if (seen_prog_itags.find(fmt.itag) == seen_prog_itags.end()) {
                    seen_prog_itags.insert(fmt.itag);
                    merged_info.progressive_formats.push_back(fmt);
                    added_any = true;
                }
            }

            for (const auto& fmt : client_info.video_formats) {
                if (seen_video_itags.find(fmt.itag) == seen_video_itags.end()) {
                    seen_video_itags.insert(fmt.itag);
                    merged_info.video_formats.push_back(fmt);
                    added_any = true;
                }
            }

            for (const auto& fmt : client_info.audio_formats) {
                if (seen_audio_itags.find(fmt.itag) == seen_audio_itags.end()) {
                    seen_audio_itags.insert(fmt.itag);
                    merged_info.audio_formats.push_back(fmt);
                    added_any = true;
                }
            }

            if (added_any) {
                clients_used.push_back(client.name);
            }

            // FIX 2: Break early once 4K (2160p) + an MP4 HD option is obtained, OR once we have adaptive HD (>= 720p)
            // from any of our primary direct-stream clients (including ANDROID_KIDS / IOS_KIDS)
            bool has_4k = false;
            for (const auto& vf : merged_info.video_formats) {
                if (vf.height >= 2160) {
                    has_4k = true;
                    break;
                }
            }
            if (has_4k && has_mp4_hd(merged_info)) {
                break;
            }
            if (has_adaptive_hd(merged_info) && has_mp4_hd(merged_info) &&
                (client.name == "ANDROID_TESTSUITE" || client.name == "ANDROID_KIDS" || client.name == "IOS_KIDS")) {
                break;
            }
        }

        // FIX 3: Treat a 360p-only result (no adaptive HD formats) as needing a fresh visitorData retry
        return has_adaptive_hd(merged_info);
    };

    bool pass_ok = run_extraction_pass(visitor_data);
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }
    if (!pass_ok) {
        // If no adaptive HD (>= 720p) streams were found (e.g. only 360p itag 18 or stale token),
        // invalidate cached visitor data and re-fetch freshly from the watch page
        YouTubeVideoInfo fallback_360p = merged_info;
        invalidate_visitor_data();
        std::string fresh_vd = get_or_fetch_visitor_data(vid, cancel_flag);
        if (!fresh_vd.empty() && fresh_vd != visitor_data) {
            run_extraction_pass(fresh_vd);
        }
        if (!merged_info.has_playable_formats() && fallback_360p.has_playable_formats()) {
            merged_info = std::move(fallback_360p);
        }
    }

    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }

    if (!merged_info.has_playable_formats()) {
        if (out_error) {
            if (primary_error == last_error || primary_error.empty()) {
                *out_error = "Failed to extract video using all fallback clients (" + last_error + ")";
            } else {
                *out_error = "Failed to extract video using all fallback clients (" + primary_error + "; " + last_error + ")";
            }
        }
        return false;
    }

    std::string client_summary;
    for (size_t i = 0; i < clients_used.size(); ++i) {
        if (i > 0) client_summary += "+";
        client_summary += clients_used[i];
    }
    merged_info.client_used = client_summary;

    std::sort(merged_info.progressive_formats.begin(), merged_info.progressive_formats.end(),
        [](const YouTubeFormat& a, const YouTubeFormat& b) {
            if (a.height != b.height) return a.height > b.height;
            return a.bitrate > b.bitrate;
        });

    std::sort(merged_info.video_formats.begin(), merged_info.video_formats.end(),
        [](const YouTubeFormat& a, const YouTubeFormat& b) {
            if (a.height != b.height) return a.height > b.height;
            if (a.fps != b.fps) return a.fps > b.fps;
            return a.bitrate > b.bitrate;
        });

    std::sort(merged_info.audio_formats.begin(), merged_info.audio_formats.end(),
        [](const YouTubeFormat& a, const YouTubeFormat& b) {
            int a_score = (a.itag == 140 || a.container == "M4A") ? 10 : 0;
            int b_score = (b.itag == 140 || b.container == "M4A") ? 10 : 0;
            if (a_score != b_score) return a_score > b_score;
            return a.bitrate > b.bitrate;
        });

    if (!merged_info.progressive_formats.empty()) {
        merged_info.best_progressive = merged_info.progressive_formats.front();
    }
    if (!merged_info.video_formats.empty()) {
        merged_info.best_video = merged_info.video_formats.front();
    }
    if (!merged_info.audio_formats.empty()) {
        merged_info.best_audio = merged_info.audio_formats.front();
    }

    out_info = std::move(merged_info);
    return true;
}

std::string YouTubeEngine::format_duration(uint64_t seconds) {
    uint64_t hrs = seconds / 3600;
    uint64_t mins = (seconds % 3600) / 60;
    uint64_t secs = seconds % 60;

    std::ostringstream ss;
    if (hrs > 0) {
        ss << hrs << ":" << std::setfill('0') << std::setw(2) << mins << ":" << std::setfill('0') << std::setw(2) << secs;
    } else {
        ss << std::setfill('0') << std::setw(2) << mins << ":" << std::setfill('0') << std::setw(2) << secs;
    }
    return ss.str();
}

std::string YouTubeEngine::format_bitrate(uint64_t bps) {
    if (bps >= 1000000) {
        double mbps = static_cast<double>(bps) / 1000000.0;
        std::ostringstream ss;
        ss << std::fixed << std::setprecision(1) << mbps << " Mbps";
        return ss.str();
    } else {
        uint64_t kbps = bps / 1000;
        return std::to_string(kbps) + " kbps";
    }
}

namespace {

std::string yt_extract_text(const json& obj) {
    if (obj.is_string()) return obj.get<std::string>();
    if (!obj.is_object()) return "";
    if (obj.contains("content") && obj["content"].is_string()) {
        return obj["content"].get<std::string>();
    }
    if (obj.contains("dynamicTextViewModel") && obj["dynamicTextViewModel"].is_object() &&
        obj["dynamicTextViewModel"].contains("text")) {
        return yt_extract_text(obj["dynamicTextViewModel"]["text"]);
    }
    if (obj.contains("simpleText") && obj["simpleText"].is_string()) {
        return obj["simpleText"].get<std::string>();
    }
    if (obj.contains("runs") && obj["runs"].is_array()) {
        std::string joined;
        for (const auto& r : obj["runs"]) {
            if (r.is_object() && r.contains("text") && r["text"].is_string()) {
                joined += r["text"].get<std::string>();
            }
        }
        return joined;
    }
    return "";
}

std::string yt_trim_ascii(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.erase(0, 1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.pop_back();
    }
    return s;
}

std::string yt_strip_leading_by(std::string s) {
    s = yt_trim_ascii(std::move(s));
    if (s.size() > 3 && to_lower_ascii(s.substr(0, 3)) == "by ") {
        s = yt_trim_ascii(s.substr(3));
    }
    return s;
}

int yt_parse_first_int(const std::string& text) {
    std::string digits;
    for (char ch : text) {
        if (ch >= '0' && ch <= '9') {
            digits.push_back(ch);
        } else if (!digits.empty() && ch != ',') {
            break;
        }
    }
    if (digits.empty()) return 0;
    try {
        return std::stoi(digits);
    } catch (...) {
        return 0;
    }
}

int yt_parse_declared_item_count(const std::string& text) {
    std::string low = to_lower_ascii(text);
    if (low.find("view") != std::string::npos) {
        return 0;
    }
    if (low.find("video") != std::string::npos ||
        low.find("episode") != std::string::npos ||
        low.find("short") != std::string::npos ||
        low.find("track") != std::string::npos ||
        low.find("song") != std::string::npos) {
        return yt_parse_first_int(text);
    }
    return 0;
}

uint64_t yt_parse_hms_string(const std::string& raw) {
    std::string txt = yt_trim_ascii(raw);
    if (txt.empty() || txt.find(':') == std::string::npos) {
        return 0;
    }
    uint64_t total = 0;
    std::stringstream ss(txt);
    std::string seg;
    bool had_seg = false;
    while (std::getline(ss, seg, ':')) {
        seg = yt_trim_ascii(seg);
        if (seg.empty()) return 0;
        for (char c : seg) {
            if (c < '0' || c > '9') return 0;
        }
        try {
            total = total * 60 + std::stoull(seg);
            had_seg = true;
        } catch (...) {
            return 0;
        }
    }
    return had_seg ? total : 0;
}

uint64_t yt_parse_duration_sec(const json& pvr) {
    if (pvr.contains("lengthSeconds")) {
        const auto& ls = pvr["lengthSeconds"];
        if (ls.is_number_unsigned()) return ls.get<uint64_t>();
        if (ls.is_number_integer()) {
            int64_t v = ls.get<int64_t>();
            return v > 0 ? static_cast<uint64_t>(v) : 0;
        }
        if (ls.is_string()) {
            try { return std::stoull(ls.get<std::string>()); } catch (...) {}
        }
    }
    if (pvr.contains("lengthText")) {
        return yt_parse_hms_string(yt_extract_text(pvr["lengthText"]));
    }
    return 0;
}

bool array_has_playlist_entries(const json& arr) {
    if (!arr.is_array()) return false;
    for (const auto& el : arr) {
        if (!el.is_object()) continue;
        if (el.contains("playlistVideoRenderer") ||
            el.contains("lockupViewModel") ||
            el.contains("shortsLockupViewModel") ||
            el.contains("reelItemRenderer") ||
            el.contains("richItemRenderer")) {
            return true;
        }
    }
    return false;
}

const json* find_named_contents_array(const json& node, const char* renderer_key, bool require_entries, int depth = 0) {
    if (depth > 16) return nullptr;
    if (node.is_object()) {
        auto it = node.find(renderer_key);
        if (it != node.end() && it->is_object() && it->contains("contents") && (*it)["contents"].is_array()) {
            const json& arr = (*it)["contents"];
            if (!require_entries || array_has_playlist_entries(arr)) {
                return &arr;
            }
        }
        for (auto cit = node.begin(); cit != node.end(); ++cit) {
            const std::string& k = cit.key();
            if (k == "actions" || k == "alerts" || k == "menuButton" || k == "menuOnTap" || k == "overlays") {
                continue;
            }
            if (const json* found = find_named_contents_array(cit.value(), renderer_key, require_entries, depth + 1)) {
                return found;
            }
        }
    } else if (node.is_array()) {
        for (const auto& elem : node) {
            if (const json* found = find_named_contents_array(elem, renderer_key, require_entries, depth + 1)) {
                return found;
            }
        }
    }
    return nullptr;
}

const json* find_playlist_video_list_array(const json& node) {
    // 1. Legacy playlistVideoListRenderer
    if (const json* arr = find_named_contents_array(node, "playlistVideoListRenderer", false)) {
        return arr;
    }
    // 2. YouTube 2026 ViewModel list inside itemSectionRenderer.contents
    if (const json* arr = find_named_contents_array(node, "itemSectionRenderer", true)) {
        return arr;
    }
    // 3. Shorts playlist richGridRenderer.contents
    if (const json* arr = find_named_contents_array(node, "richGridRenderer", true)) {
        return arr;
    }
    return nullptr;
}

std::string extract_continuation_token(const json& renderer_obj) {
    if (!renderer_obj.is_object()) return "";

    // Legacy continuationItemRenderer: continuationEndpoint.continuationCommand.token
    if (renderer_obj.contains("continuationEndpoint") && renderer_obj["continuationEndpoint"].is_object()) {
        const auto& ep = renderer_obj["continuationEndpoint"];
        if (ep.contains("continuationCommand") && ep["continuationCommand"].is_object()) {
            const auto& cmd = ep["continuationCommand"];
            if (cmd.contains("token") && cmd["token"].is_string()) {
                return cmd["token"].get<std::string>();
            }
        }
        if (ep.contains("browseContinuation") && ep["browseContinuation"].is_object()) {
            const auto& bc = ep["browseContinuation"];
            if (bc.contains("continuation") && bc["continuation"].is_string()) {
                return bc["continuation"].get<std::string>();
            }
        }
    }

    // ViewModel continuationItemViewModel: continuationCommand.innertubeCommand.continuationCommand.token
    if (renderer_obj.contains("continuationCommand") && renderer_obj["continuationCommand"].is_object()) {
        const auto& cc = renderer_obj["continuationCommand"];
        if (cc.contains("token") && cc["token"].is_string()) {
            return cc["token"].get<std::string>();
        }
        if (cc.contains("innertubeCommand") && cc["innertubeCommand"].is_object()) {
            const auto& ic = cc["innertubeCommand"];
            if (ic.contains("continuationCommand") && ic["continuationCommand"].is_object()) {
                const auto& inner = ic["continuationCommand"];
                if (inner.contains("token") && inner["token"].is_string()) {
                    return inner["token"].get<std::string>();
                }
            }
        }
    }

    // Button-based "Load more" continuation fallback
    if (renderer_obj.contains("button") && renderer_obj["button"].is_object() &&
        renderer_obj["button"].contains("buttonRenderer") && renderer_obj["button"]["buttonRenderer"].is_object()) {
        const auto& br = renderer_obj["button"]["buttonRenderer"];
        for (const char* cmd_key : {"command", "navigationEndpoint"}) {
            if (br.contains(cmd_key) && br[cmd_key].is_object() &&
                br[cmd_key].contains("continuationCommand") && br[cmd_key]["continuationCommand"].is_object()) {
                const auto& inner = br[cmd_key]["continuationCommand"];
                if (inner.contains("token") && inner["token"].is_string()) {
                    return inner["token"].get<std::string>();
                }
            }
        }
    }

    return "";
}

bool text_node_has_channel_endpoint(const json& text_obj) {
    if (!text_obj.is_object() || !text_obj.contains("commandRuns") || !text_obj["commandRuns"].is_array()) {
        return false;
    }
    for (const auto& cr : text_obj["commandRuns"]) {
        if (!cr.is_object() || !cr.contains("onTap") || !cr["onTap"].is_object()) continue;
        const auto& tap = cr["onTap"];
        if (tap.contains("innertubeCommand") && tap["innertubeCommand"].is_object() &&
            tap["innertubeCommand"].contains("browseEndpoint")) {
            return true;
        }
    }
    return false;
}

bool looks_like_stats_part(const std::string& s) {
    std::string low = to_lower_ascii(s);
    return low.find(" views") != std::string::npos ||
           low.find(" view") != std::string::npos ||
           low.find(" ago") != std::string::npos ||
           low == "playlist" ||
           low.find("updated ") == 0;
}

bool fetch_playlist_html_page(
    const std::string& playlist_id,
    std::string& out_html,
    long* out_http_code,
    std::string* out_error,
    const std::atomic<bool>* cancel_flag) {
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }
    CURL* curl = curl_easy_init();
    if (!curl) {
        if (out_error) *out_error = "Failed to initialize libcurl";
        return false;
    }

    std::string url = "https://www.youtube.com/playlist?list=" + playlist_id + "&hl=en";
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36");
    headers = curl_slist_append(headers, "Accept-Language: en-US,en;q=0.9");
    headers = curl_slist_append(headers, "Cookie: SOCS=CAI");

    std::string body;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    net::configure_curl_ssl(curl);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    attach_curl_cancel_hook(curl, cancel_flag);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_string_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (out_http_code) *out_http_code = code;
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }
    if (res != CURLE_OK || code != 200) {
        if (out_error) *out_error = "Playlist page request failed (HTTP " + std::to_string(code) + ", curl " + std::to_string(res) + ")";
        return false;
    }
    out_html = std::move(body);
    return true;
}

} // namespace

bool YouTubeEngine::extract_yt_initial_data_json(const std::string& html, std::string& out_json) {
    out_json.clear();
    if (html.empty()) return false;

    static const char* kMarkers[] = {
        "var ytInitialData",
        "window[\"ytInitialData\"]",
        "window['ytInitialData']",
        "ytInitialData ="
    };

    size_t marker_pos = std::string::npos;
    for (const char* marker : kMarkers) {
        size_t pos = html.find(marker);
        if (pos != std::string::npos) {
            marker_pos = pos;
            break;
        }
    }
    if (marker_pos == std::string::npos) return false;

    size_t brace_start = html.find('{', marker_pos);
    if (brace_start == std::string::npos) return false;

    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (size_t i = brace_start; i < html.size(); ++i) {
        char ch = html[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
            continue;
        }
        if (ch == '"') {
            in_string = true;
        } else if (ch == '{') {
            ++depth;
        } else if (ch == '}') {
            --depth;
            if (depth == 0) {
                out_json = html.substr(brace_start, i - brace_start + 1);
                return !out_json.empty();
            }
        }
    }
    return false;
}

bool YouTubeEngine::parse_playlist_browse_response(
    const std::string& response_json,
    const std::string& playlist_id,
    YouTubePlaylistInfo& out_info,
    std::string& out_continuation_token,
    std::unordered_set<std::string>& seen_video_ids,
    bool is_continuation_page,
    std::string* out_error) {
    out_continuation_token.clear();

    json root;
    try {
        root = json::parse(response_json);
    } catch (const std::exception& e) {
        if (out_error) *out_error = std::string("Playlist JSON parse error: ") + e.what();
        return false;
    }

    if (!root.is_object()) {
        if (out_error) *out_error = "Playlist response JSON is not an object";
        return false;
    }

    if (out_info.playlist_id.empty()) {
        out_info.playlist_id = playlist_id;
    }

    // Check alerts[] for explicit errors (private, login-required, unavailable)
    std::string alert_error;
    if (root.contains("alerts") && root["alerts"].is_array()) {
        for (const auto& al : root["alerts"]) {
            if (!al.is_object()) continue;
            const json* renderer = nullptr;
            std::string alert_type;
            if (al.contains("alertRenderer") && al["alertRenderer"].is_object()) {
                renderer = &al["alertRenderer"];
            } else if (al.contains("alertWithButtonRenderer") && al["alertWithButtonRenderer"].is_object()) {
                renderer = &al["alertWithButtonRenderer"];
            }
            if (!renderer) continue;
            if (renderer->contains("type") && (*renderer)["type"].is_string()) {
                alert_type = (*renderer)["type"].get<std::string>();
            }
            std::string text = renderer->contains("text") ? yt_extract_text((*renderer)["text"]) : "";
            if (!text.empty() && (alert_type == "ERROR" || alert_type.empty())) {
                alert_error = text;
            }
        }
    }

    // Extract playlist header, sidebar & microformat metadata on initial browse page
    if (!is_continuation_page) {
        if (root.contains("metadata") && root["metadata"].is_object() &&
            root["metadata"].contains("playlistMetadataRenderer") &&
            root["metadata"]["playlistMetadataRenderer"].is_object()) {
            const auto& pm = root["metadata"]["playlistMetadataRenderer"];
            if (out_info.title.empty() && pm.contains("title") && pm["title"].is_string()) {
                out_info.title = pm["title"].get<std::string>();
            }
        }

        if (root.contains("header") && root["header"].is_object()) {
            const auto& hdr = root["header"];
            if (hdr.contains("playlistHeaderRenderer") && hdr["playlistHeaderRenderer"].is_object()) {
                const auto& phr = hdr["playlistHeaderRenderer"];
                if (phr.contains("title")) {
                    std::string t = yt_extract_text(phr["title"]);
                    if (!t.empty()) out_info.title = t;
                }
                if (phr.contains("ownerText")) {
                    std::string a = yt_extract_text(phr["ownerText"]);
                    if (!a.empty()) out_info.author = a;
                }
                if (out_info.declared_count == 0 && phr.contains("numVideosText")) {
                    out_info.declared_count = yt_parse_first_int(yt_extract_text(phr["numVideosText"]));
                }
                if (out_info.declared_count == 0 && phr.contains("stats") && phr["stats"].is_array()) {
                    for (const auto& st : phr["stats"]) {
                        int cnt = yt_parse_declared_item_count(yt_extract_text(st));
                        if (cnt > 0) {
                            out_info.declared_count = cnt;
                            break;
                        }
                    }
                }
            }
            if (hdr.contains("pageHeaderRenderer") && hdr["pageHeaderRenderer"].is_object()) {
                const auto& pghr = hdr["pageHeaderRenderer"];
                if (out_info.title.empty() && pghr.contains("pageTitle") && pghr["pageTitle"].is_string()) {
                    out_info.title = pghr["pageTitle"].get<std::string>();
                }
                if (pghr.contains("content") && pghr["content"].is_object() &&
                    pghr["content"].contains("pageHeaderViewModel") &&
                    pghr["content"]["pageHeaderViewModel"].is_object()) {
                    const auto& phvm = pghr["content"]["pageHeaderViewModel"];
                    if (phvm.contains("title")) {
                        std::string t = yt_extract_text(phvm["title"]);
                        if (!t.empty()) out_info.title = t;
                    }
                    if (phvm.contains("metadata") && phvm["metadata"].is_object() &&
                        phvm["metadata"].contains("contentMetadataViewModel") &&
                        phvm["metadata"]["contentMetadataViewModel"].is_object()) {
                        const auto& cmvm = phvm["metadata"]["contentMetadataViewModel"];
                        if (cmvm.contains("metadataRows") && cmvm["metadataRows"].is_array()) {
                            for (const auto& row : cmvm["metadataRows"]) {
                                if (!row.is_object() || !row.contains("metadataParts") || !row["metadataParts"].is_array()) {
                                    continue;
                                }
                                for (const auto& part : row["metadataParts"]) {
                                    if (!part.is_object()) continue;
                                    if (out_info.author.empty() &&
                                        part.contains("avatarStack") && part["avatarStack"].is_object() &&
                                        part["avatarStack"].contains("avatarStackViewModel") &&
                                        part["avatarStack"]["avatarStackViewModel"].is_object()) {
                                        const auto& asvm = part["avatarStack"]["avatarStackViewModel"];
                                        if (asvm.contains("text")) {
                                            std::string a = yt_strip_leading_by(yt_extract_text(asvm["text"]));
                                            if (!a.empty()) out_info.author = a;
                                        }
                                    }
                                    if (part.contains("text")) {
                                        std::string txt = yt_extract_text(part["text"]);
                                        if (out_info.author.empty() && text_node_has_channel_endpoint(part["text"])) {
                                            std::string a = yt_strip_leading_by(txt);
                                            if (!a.empty()) out_info.author = a;
                                        }
                                        if (out_info.declared_count == 0) {
                                            int cnt = yt_parse_declared_item_count(txt);
                                            if (cnt > 0) out_info.declared_count = cnt;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // Sidebar fallback / clean channel owner name
        if (root.contains("sidebar") && root["sidebar"].is_object() &&
            root["sidebar"].contains("playlistSidebarRenderer") &&
            root["sidebar"]["playlistSidebarRenderer"].is_object() &&
            root["sidebar"]["playlistSidebarRenderer"].contains("items") &&
            root["sidebar"]["playlistSidebarRenderer"]["items"].is_array()) {
            for (const auto& sbi : root["sidebar"]["playlistSidebarRenderer"]["items"]) {
                if (!sbi.is_object()) continue;
                if (sbi.contains("playlistSidebarPrimaryInfoRenderer") &&
                    sbi["playlistSidebarPrimaryInfoRenderer"].is_object()) {
                    const auto& pri = sbi["playlistSidebarPrimaryInfoRenderer"];
                    if (out_info.title.empty() && pri.contains("title")) {
                        std::string t = yt_extract_text(pri["title"]);
                        if (!t.empty()) out_info.title = t;
                    }
                    if (out_info.declared_count == 0 && pri.contains("stats") && pri["stats"].is_array()) {
                        for (const auto& st : pri["stats"]) {
                            int cnt = yt_parse_declared_item_count(yt_extract_text(st));
                            if (cnt > 0) {
                                out_info.declared_count = cnt;
                                break;
                            }
                        }
                    }
                }
                if (sbi.contains("playlistSidebarSecondaryInfoRenderer") &&
                    sbi["playlistSidebarSecondaryInfoRenderer"].is_object()) {
                    const auto& sec = sbi["playlistSidebarSecondaryInfoRenderer"];
                    if (sec.contains("videoOwner") && sec["videoOwner"].is_object() &&
                        sec["videoOwner"].contains("videoOwnerRenderer") &&
                        sec["videoOwner"]["videoOwnerRenderer"].is_object()) {
                        const auto& vor = sec["videoOwner"]["videoOwnerRenderer"];
                        if (vor.contains("title")) {
                            std::string owner = yt_trim_ascii(yt_extract_text(vor["title"]));
                            if (!owner.empty()) {
                                out_info.author = owner;
                            }
                        }
                    }
                }
            }
        }

        if (out_info.title.empty() && root.contains("microformat") && root["microformat"].is_object() &&
            root["microformat"].contains("microformatDataRenderer") &&
            root["microformat"]["microformatDataRenderer"].is_object()) {
            const auto& mf = root["microformat"]["microformatDataRenderer"];
            if (mf.contains("title") && mf["title"].is_string()) {
                out_info.title = mf["title"].get<std::string>();
            }
        }
    }

    auto append_parsed_item = [&](YouTubePlaylistItem&& item) {
        if (!item.video_id.empty() && seen_video_ids.count(item.video_id) > 0) {
            return;
        }
        if (item.index <= 0) {
            item.index = static_cast<int>(out_info.items.size()) + 1;
        }
        if (item.title == "[Private video]" || item.title == "[Deleted video]" ||
            item.title == "Private video" || item.title == "Deleted video") {
            item.is_playable = false;
            item.unplayable_reason = item.title;
        }
        if (!item.video_id.empty()) {
            seen_video_ids.insert(item.video_id);
        }
        if (item.title.empty()) {
            item.title = item.video_id.empty() ? "Unavailable Video" : ("Video " + item.video_id);
        }
        out_info.items.push_back(std::move(item));
    };

    auto parse_playlist_video_renderer = [&](const json& pvr) {
        YouTubePlaylistItem item;
        if (pvr.contains("videoId") && pvr["videoId"].is_string()) {
            item.video_id = pvr["videoId"].get<std::string>();
        }
        if (!item.video_id.empty() && seen_video_ids.count(item.video_id) > 0) {
            return;
        }

        item.title = pvr.contains("title") ? yt_extract_text(pvr["title"]) : "";
        item.author = pvr.contains("shortBylineText") ? yt_extract_text(pvr["shortBylineText"]) : "";
        item.duration_seconds = yt_parse_duration_sec(pvr);
        if (pvr.contains("index")) {
            item.index = yt_parse_first_int(yt_extract_text(pvr["index"]));
        }

        bool playable = true;
        std::string reason;
        if (item.video_id.empty()) {
            playable = false;
            reason = "Unavailable video";
        } else if (pvr.contains("isPlayable") && pvr["isPlayable"].is_boolean() && !pvr["isPlayable"].get<bool>()) {
            playable = false;
            reason = "Unplayable video";
        } else if (!pvr.contains("navigationEndpoint")) {
            playable = false;
            reason = "Private or deleted video";
        } else if (pvr.contains("upcomingEventData")) {
            playable = false;
            reason = "Upcoming premiere/stream";
        }
        item.is_playable = playable;
        item.unplayable_reason = std::move(reason);
        append_parsed_item(std::move(item));
    };

    auto parse_lockup_view_model = [&](const json& lvm) {
        if (!lvm.is_object()) return;
        if (lvm.contains("contentType") && lvm["contentType"].is_string()) {
            const std::string ct = lvm["contentType"].get<std::string>();
            if (!ct.empty() &&
                ct != "LOCKUP_CONTENT_TYPE_VIDEO" &&
                ct != "LOCKUP_CONTENT_TYPE_SHORT") {
                return;
            }
        }

        const json* innertube_cmd = nullptr;
        const json* watch_ep = nullptr;
        const json* reel_ep = nullptr;
        if (lvm.contains("rendererContext") && lvm["rendererContext"].is_object()) {
            const auto& rctx = lvm["rendererContext"];
            if (rctx.contains("commandContext") && rctx["commandContext"].is_object() &&
                rctx["commandContext"].contains("onTap") && rctx["commandContext"]["onTap"].is_object() &&
                rctx["commandContext"]["onTap"].contains("innertubeCommand") &&
                rctx["commandContext"]["onTap"]["innertubeCommand"].is_object()) {
                innertube_cmd = &rctx["commandContext"]["onTap"]["innertubeCommand"];
                if (innertube_cmd->contains("watchEndpoint") && (*innertube_cmd)["watchEndpoint"].is_object()) {
                    watch_ep = &(*innertube_cmd)["watchEndpoint"];
                }
                if (innertube_cmd->contains("reelWatchEndpoint") && (*innertube_cmd)["reelWatchEndpoint"].is_object()) {
                    reel_ep = &(*innertube_cmd)["reelWatchEndpoint"];
                }
            }
        }

        YouTubePlaylistItem item;
        if (lvm.contains("contentId") && lvm["contentId"].is_string()) {
            item.video_id = lvm["contentId"].get<std::string>();
        }
        if (item.video_id.empty() && watch_ep && watch_ep->contains("videoId") && (*watch_ep)["videoId"].is_string()) {
            item.video_id = (*watch_ep)["videoId"].get<std::string>();
        }
        if (item.video_id.empty() && reel_ep && reel_ep->contains("videoId") && (*reel_ep)["videoId"].is_string()) {
            item.video_id = (*reel_ep)["videoId"].get<std::string>();
        }
        if (!item.video_id.empty() && seen_video_ids.count(item.video_id) > 0) {
            return;
        }

        if (lvm.contains("metadata") && lvm["metadata"].is_object() &&
            lvm["metadata"].contains("lockupMetadataViewModel") &&
            lvm["metadata"]["lockupMetadataViewModel"].is_object()) {
            const auto& lmvm = lvm["metadata"]["lockupMetadataViewModel"];
            if (lmvm.contains("title")) {
                item.title = yt_extract_text(lmvm["title"]);
            }
            if (lmvm.contains("metadata") && lmvm["metadata"].is_object() &&
                lmvm["metadata"].contains("contentMetadataViewModel") &&
                lmvm["metadata"]["contentMetadataViewModel"].is_object()) {
                const auto& cmvm = lmvm["metadata"]["contentMetadataViewModel"];
                if (cmvm.contains("metadataRows") && cmvm["metadataRows"].is_array()) {
                    std::string fallback_author;
                    for (const auto& row : cmvm["metadataRows"]) {
                        if (!row.is_object() || !row.contains("metadataParts") || !row["metadataParts"].is_array()) {
                            continue;
                        }
                        for (const auto& part : row["metadataParts"]) {
                            if (!part.is_object() || !part.contains("text")) continue;
                            std::string part_txt = yt_trim_ascii(yt_extract_text(part["text"]));
                            if (part_txt.empty()) continue;
                            if (text_node_has_channel_endpoint(part["text"])) {
                                item.author = part_txt;
                                break;
                            }
                            if (fallback_author.empty() && !looks_like_stats_part(part_txt)) {
                                fallback_author = part_txt;
                            }
                        }
                        if (!item.author.empty()) break;
                    }
                    if (item.author.empty()) {
                        item.author = std::move(fallback_author);
                    }
                }
            }
        }

        bool is_upcoming = false;
        if (lvm.contains("contentImage") && lvm["contentImage"].is_object() &&
            lvm["contentImage"].contains("thumbnailViewModel") &&
            lvm["contentImage"]["thumbnailViewModel"].is_object()) {
            const auto& tvm = lvm["contentImage"]["thumbnailViewModel"];
            if (tvm.contains("overlays") && tvm["overlays"].is_array()) {
                for (const auto& ov : tvm["overlays"]) {
                    if (!ov.is_object() || !ov.contains("thumbnailBottomOverlayViewModel") ||
                        !ov["thumbnailBottomOverlayViewModel"].is_object()) {
                        continue;
                    }
                    const auto& bvm = ov["thumbnailBottomOverlayViewModel"];
                    if (!bvm.contains("badges") || !bvm["badges"].is_array()) continue;
                    for (const auto& badge : bvm["badges"]) {
                        if (!badge.is_object() || !badge.contains("thumbnailBadgeViewModel") ||
                            !badge["thumbnailBadgeViewModel"].is_object()) {
                            continue;
                        }
                        const auto& tb = badge["thumbnailBadgeViewModel"];
                        std::string bstyle = (tb.contains("badgeStyle") && tb["badgeStyle"].is_string())
                            ? tb["badgeStyle"].get<std::string>() : "";
                        std::string btxt = tb.contains("text") ? yt_trim_ascii(yt_extract_text(tb["text"])) : "";
                        std::string btxt_low = to_lower_ascii(btxt);
                        if (bstyle == "THUMBNAIL_OVERLAY_BADGE_STYLE_UPCOMING" ||
                            btxt_low == "upcoming" || btxt_low == "premiere") {
                            is_upcoming = true;
                        }
                        if (item.duration_seconds == 0 && !btxt.empty()) {
                            item.duration_seconds = yt_parse_hms_string(btxt);
                        }
                    }
                }
            }
        }

        if (watch_ep && watch_ep->contains("index") && (*watch_ep)["index"].is_number_integer()) {
            int zero_based = (*watch_ep)["index"].get<int>();
            if (zero_based >= 0) {
                item.index = zero_based + 1;
            }
        } else if (innertube_cmd &&
                   innertube_cmd->contains("commandMetadata") && (*innertube_cmd)["commandMetadata"].is_object() &&
                   (*innertube_cmd)["commandMetadata"].contains("webCommandMetadata") &&
                   (*innertube_cmd)["commandMetadata"]["webCommandMetadata"].is_object()) {
            const auto& wcm = (*innertube_cmd)["commandMetadata"]["webCommandMetadata"];
            if (wcm.contains("url") && wcm["url"].is_string()) {
                static const std::regex idx_rx(R"([?&]index=(\d+))");
                std::smatch m;
                const std::string u = wcm["url"].get<std::string>();
                if (std::regex_search(u, m, idx_rx) && m.size() > 1) {
                    try { item.index = std::stoi(m[1].str()); } catch (...) {}
                }
            }
        }

        bool playable = true;
        std::string reason;
        if (item.video_id.empty()) {
            playable = false;
            reason = "Unavailable video";
        } else if (!watch_ep && !reel_ep) {
            playable = false;
            reason = "Private or deleted video";
        } else if (is_upcoming) {
            playable = false;
            reason = "Upcoming premiere/stream";
        }
        item.is_playable = playable;
        item.unplayable_reason = std::move(reason);
        append_parsed_item(std::move(item));
    };

    auto parse_shorts_lockup_view_model = [&](const json& slvm) {
        if (!slvm.is_object()) return;
        const json* watch_ep = nullptr;
        const json* reel_ep = nullptr;
        if (slvm.contains("onTap") && slvm["onTap"].is_object() &&
            slvm["onTap"].contains("innertubeCommand") && slvm["onTap"]["innertubeCommand"].is_object()) {
            const auto& ic = slvm["onTap"]["innertubeCommand"];
            if (ic.contains("reelWatchEndpoint") && ic["reelWatchEndpoint"].is_object()) {
                reel_ep = &ic["reelWatchEndpoint"];
            }
            if (ic.contains("watchEndpoint") && ic["watchEndpoint"].is_object()) {
                watch_ep = &ic["watchEndpoint"];
            }
        }

        YouTubePlaylistItem item;
        if (reel_ep && reel_ep->contains("videoId") && (*reel_ep)["videoId"].is_string()) {
            item.video_id = (*reel_ep)["videoId"].get<std::string>();
        } else if (watch_ep && watch_ep->contains("videoId") && (*watch_ep)["videoId"].is_string()) {
            item.video_id = (*watch_ep)["videoId"].get<std::string>();
        }
        if (!item.video_id.empty() && seen_video_ids.count(item.video_id) > 0) {
            return;
        }

        if (slvm.contains("overlayMetadata") && slvm["overlayMetadata"].is_object() &&
            slvm["overlayMetadata"].contains("primaryText")) {
            item.title = yt_extract_text(slvm["overlayMetadata"]["primaryText"]);
        }
        if (item.title.empty() && slvm.contains("accessibilityText") && slvm["accessibilityText"].is_string()) {
            std::string a11y = slvm["accessibilityText"].get<std::string>();
            size_t tail = a11y.rfind(" - play Short");
            if (tail != std::string::npos) {
                a11y = a11y.substr(0, tail);
                size_t comma = a11y.rfind(", ");
                if (comma != std::string::npos) {
                    a11y = a11y.substr(0, comma);
                }
            }
            item.title = yt_trim_ascii(std::move(a11y));
        }

        item.author = out_info.author;
        item.is_playable = !item.video_id.empty() && (reel_ep || watch_ep);
        if (!item.is_playable) {
            item.unplayable_reason = item.video_id.empty() ? "Unavailable video" : "Private or deleted video";
        }
        append_parsed_item(std::move(item));
    };

    auto parse_reel_item_renderer = [&](const json& rir) {
        if (!rir.is_object()) return;
        YouTubePlaylistItem item;
        if (rir.contains("videoId") && rir["videoId"].is_string()) {
            item.video_id = rir["videoId"].get<std::string>();
        }
        if (!item.video_id.empty() && seen_video_ids.count(item.video_id) > 0) {
            return;
        }
        if (rir.contains("headline")) {
            item.title = yt_extract_text(rir["headline"]);
        }
        item.author = out_info.author;
        item.is_playable = !item.video_id.empty() && rir.contains("navigationEndpoint");
        if (!item.is_playable) {
            item.unplayable_reason = item.video_id.empty() ? "Unavailable video" : "Private or deleted video";
        }
        append_parsed_item(std::move(item));
    };

    std::function<void(const json&)> process_entry = [&](const json& entry) {
        if (!entry.is_object()) return;
        if (entry.contains("playlistVideoRenderer") && entry["playlistVideoRenderer"].is_object()) {
            parse_playlist_video_renderer(entry["playlistVideoRenderer"]);
        } else if (entry.contains("lockupViewModel") && entry["lockupViewModel"].is_object()) {
            parse_lockup_view_model(entry["lockupViewModel"]);
        } else if (entry.contains("shortsLockupViewModel") && entry["shortsLockupViewModel"].is_object()) {
            parse_shorts_lockup_view_model(entry["shortsLockupViewModel"]);
        } else if (entry.contains("reelItemRenderer") && entry["reelItemRenderer"].is_object()) {
            parse_reel_item_renderer(entry["reelItemRenderer"]);
        } else if (entry.contains("richItemRenderer") && entry["richItemRenderer"].is_object() &&
                   entry["richItemRenderer"].contains("content") && entry["richItemRenderer"]["content"].is_object()) {
            process_entry(entry["richItemRenderer"]["content"]);
        } else if (entry.contains("continuationItemRenderer") && entry["continuationItemRenderer"].is_object()) {
            std::string tok = extract_continuation_token(entry["continuationItemRenderer"]);
            if (!tok.empty()) {
                out_continuation_token = std::move(tok);
            }
        } else if (entry.contains("continuationItemViewModel") && entry["continuationItemViewModel"].is_object()) {
            std::string tok = extract_continuation_token(entry["continuationItemViewModel"]);
            if (!tok.empty()) {
                out_continuation_token = std::move(tok);
            }
        }
    };

    auto process_items_array = [&](const json& arr) {
        if (!arr.is_array()) return;
        for (const auto& entry : arr) {
            process_entry(entry);
        }
    };

    bool found_container = false;
    if (is_continuation_page) {
        for (const char* list_key : {"onResponseReceivedActions", "onResponseReceivedEndpoints"}) {
            if (!root.contains(list_key) || !root[list_key].is_array()) continue;
            for (const auto& act : root[list_key]) {
                if (!act.is_object()) continue;
                for (const char* action_key : {"appendContinuationItemsAction", "reloadContinuationItemsCommand"}) {
                    if (act.contains(action_key) && act[action_key].is_object()) {
                        const auto& app = act[action_key];
                        if (app.contains("continuationItems") && app["continuationItems"].is_array()) {
                            process_items_array(app["continuationItems"]);
                            found_container = true;
                        }
                    }
                }
            }
        }
    }

    if (!found_container && root.contains("contents")) {
        if (const json* arr = find_playlist_video_list_array(root["contents"])) {
            process_items_array(*arr);
            found_container = true;
        }
    }

    if (!found_container) {
        if (!alert_error.empty()) {
            if (out_error) *out_error = alert_error;
            return false;
        }
        if (!is_continuation_page) {
            if (out_error) *out_error = "Playlist contents unavailable (private or non-existent playlist).";
            return false;
        }
    }

    if (out_info.items.empty() && !alert_error.empty()) {
        if (out_error) *out_error = alert_error;
        return false;
    }

    return true;
}

bool YouTubeEngine::query_playlist_browse_page(
    const std::string& browse_id,
    const std::string& continuation_token,
    const std::string& visitor_data,
    const std::string& client_version,
    std::string& out_response_json,
    long* out_http_code,
    std::string* out_error,
    const std::atomic<bool>* cancel_flag) {
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }
    CURL* curl = curl_easy_init();
    if (!curl) {
        if (out_error) *out_error = "Failed to initialize libcurl";
        return false;
    }

    const std::string eff_ver = client_version.empty() ? "2.20261125.00.00" : client_version;
    json client_obj = {
        {"clientName", "WEB"},
        {"clientVersion", eff_ver},
        {"hl", "en"},
        {"gl", "US"},
        {"timeZone", "UTC"},
        {"utcOffsetMinutes", 0},
        {"platform", "DESKTOP"}
    };
    if (!visitor_data.empty()) {
        client_obj["visitorData"] = visitor_data;
    }

    json req = {
        {"context", {{"client", client_obj}}}
    };
    if (!continuation_token.empty()) {
        req["continuation"] = continuation_token;
    } else {
        req["browseId"] = browse_id;
    }

    std::string req_body = req.dump();
    std::string response_data;

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36");
    headers = curl_slist_append(headers, "X-YouTube-Client-Name: 1");
    std::string ver_hdr = "X-YouTube-Client-Version: " + eff_ver;
    headers = curl_slist_append(headers, ver_hdr.c_str());
    headers = curl_slist_append(headers, "Origin: https://www.youtube.com");
    headers = curl_slist_append(headers, "Referer: https://www.youtube.com/");
    headers = curl_slist_append(headers, "Cookie: SOCS=CAI");
    if (!visitor_data.empty()) {
        std::string vd_hdr = "X-Goog-Visitor-Id: " + visitor_data;
        headers = curl_slist_append(headers, vd_hdr.c_str());
    }

    const char* api_url = "https://www.youtube.com/youtubei/v1/browse?prettyPrint=false";
    curl_easy_setopt(curl, CURLOPT_URL, api_url);
    net::configure_curl_ssl(curl);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    attach_curl_cancel_hook(curl, cancel_flag);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req_body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(req_body.size()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_string_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_data);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (out_http_code) *out_http_code = http_code;
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }
    if (res != CURLE_OK || http_code != 200) {
        if (out_error) *out_error = "InnerTube browse failed (HTTP " + std::to_string(http_code) + ", curl " + std::to_string(res) + ")";
        return false;
    }

    out_response_json = std::move(response_data);
    return true;
}

bool YouTubeEngine::extract_playlist_info(
    const std::string& url_or_id,
    YouTubePlaylistInfo& out_info,
    std::string* out_error,
    std::function<bool(int fetched, int total)> progress_cb,
    const std::atomic<bool>* cancel_flag,
    size_t max_items) {
    out_info = YouTubePlaylistInfo{};
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }

    std::string pid = extract_playlist_id(url_or_id);
    if (pid.empty()) {
        if (out_error) *out_error = "Could not parse YouTube playlist ID from URL: " + url_or_id;
        return false;
    }
    if (is_mix_playlist_id(pid)) {
        if (out_error) *out_error = "Dynamic YouTube Mix playlists (RD...) are infinite algorithmic streams and cannot be downloaded as fixed playlists.";
        return false;
    }
    if (is_private_account_playlist_id(pid)) {
        if (out_error) *out_error = "Private account playlists (Watch Later / Liked Videos) require login and are not supported.";
        return false;
    }

    out_info.playlist_id = pid;
    std::unordered_set<std::string> seen_video_ids;
    std::unordered_set<std::string> seen_tokens;
    std::string continuation_token;

    std::string visitor_data = get_or_fetch_visitor_data("", cancel_flag);
    std::string web_client_version = "2.20261125.00.00";
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }

    // Page 1: GET /playlist?list=<id>&hl=en (embeds ytInitialData cleanly), fallback to InnerTube POST /browse
    bool page1_ok = false;
    std::string page1_err;
    std::string html;
    long http_code = 0;
    if (fetch_playlist_html_page(pid, html, &http_code, &page1_err, cancel_flag)) {
        if (visitor_data.empty()) {
            // Try grabbing visitorData from page HTML if sw.js_data failed
            static const std::regex vd_rx(R"lit(\"VISITOR_DATA\":\s*\"([^\"]+)\")lit");
            std::smatch m;
            if (std::regex_search(html, m, vd_rx) && m.size() > 1) {
                visitor_data = m[1].str();
            }
        }
        {
            static const std::regex cver_rx(R"lit(\"INNERTUBE_CLIENT_VERSION\":\s*\"([^\"]+)\")lit");
            std::smatch m;
            if (std::regex_search(html, m, cver_rx) && m.size() > 1 && !m[1].str().empty()) {
                web_client_version = m[1].str();
            }
        }
        std::string initial_json;
        if (extract_yt_initial_data_json(html, initial_json)) {
            page1_ok = parse_playlist_browse_response(
                initial_json, pid, out_info, continuation_token, seen_video_ids, false, &page1_err);
        } else {
            page1_err = "Could not locate ytInitialData in playlist page";
        }
    }

    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }

    if (!page1_ok) {
        std::string browse_json;
        std::string browse_err;
        long browse_code = 0;
        std::string browse_id = (pid.rfind("VL", 0) == 0) ? pid : ("VL" + pid);
        if (query_playlist_browse_page(browse_id, "", visitor_data, web_client_version, browse_json, &browse_code, &browse_err, cancel_flag) &&
            parse_playlist_browse_response(browse_json, pid, out_info, continuation_token, seen_video_ids, false, &browse_err)) {
            page1_ok = true;
        } else {
            if (out_error) *out_error = !browse_err.empty() ? browse_err : page1_err;
            return false;
        }
    }

    if (progress_cb && !progress_cb(static_cast<int>(out_info.items.size()), out_info.declared_count)) {
        if (out_error) *out_error = "Cancelled";
        return false;
    }

    // Continuation pages (>100 items) via InnerTube POST /youtubei/v1/browse JSON body
    int empty_pages = 0;
    while (!continuation_token.empty() && out_info.items.size() < max_items) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            if (out_error) *out_error = "Cancelled";
            return false;
        }
        if (!seen_tokens.insert(continuation_token).second) {
            break; // Guard against duplicate continuation token loops
        }

        if (!sleep_abortable(120, cancel_flag)) {
            if (out_error) *out_error = "Cancelled";
            return false;
        }

        std::string next_json;
        std::string next_err;
        long next_code = 0;
        bool fetched_next = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (query_playlist_browse_page("", continuation_token, visitor_data, web_client_version, next_json, &next_code, &next_err, cancel_flag)) {
                fetched_next = true;
                break;
            }
            if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
                if (out_error) *out_error = "Cancelled";
                return false;
            }
            if (next_code == 429 || next_code == 503) {
                if (!sleep_abortable(500 * (1 << attempt), cancel_flag)) {
                    if (out_error) *out_error = "Cancelled";
                    return false;
                }
                continue;
            }
            break;
        }
        if (!fetched_next) {
            break; // Keep items collected so far instead of losing earlier pages
        }

        const size_t before_count = out_info.items.size();
        std::string next_token;
        if (!parse_playlist_browse_response(
                next_json, pid, out_info, next_token, seen_video_ids, true, &next_err)) {
            break;
        }
        if (out_info.items.size() == before_count) {
            if (++empty_pages >= 2) break;
        } else {
            empty_pages = 0;
        }

        continuation_token = std::move(next_token);
        if (progress_cb && !progress_cb(static_cast<int>(out_info.items.size()), out_info.declared_count)) {
            if (out_error) *out_error = "Cancelled";
            return false;
        }
    }

    if (out_info.items.size() > max_items) {
        out_info.items.resize(max_items);
        out_info.truncated = true;
    } else if (!continuation_token.empty() && out_info.items.size() >= max_items) {
        out_info.truncated = true;
    }

    if (out_info.title.empty()) {
        out_info.title = "YouTube Playlist " + pid;
    }

    if (out_info.items.empty()) {
        if (out_error) *out_error = "Playlist contains no downloadable videos (empty or private).";
        return false;
    }

    return true;
}

bool YouTubeEngine::select_format_for_preset(
    const YouTubeVideoInfo& info,
    YouTubeQualityPreset preset,
    bool ffmpeg_available,
    YouTubeFormat& out_video_fmt,
    YouTubeFormat& out_audio_fmt,
    bool& out_is_muxed) {
    out_video_fmt = YouTubeFormat{};
    out_audio_fmt = YouTubeFormat{};
    out_is_muxed = false;

    auto find_best_audio = [&](bool m4a_only) -> const YouTubeFormat* {
        const YouTubeFormat* best = nullptr;
        for (const auto& af : info.audio_formats) {
            if (af.url.empty()) continue;
            if (m4a_only && af.container != "M4A" && af.container != "MP4" && af.itag != 140) continue;
            if (!best) {
                best = &af;
                continue;
            }
            int af_pref = (af.container == "M4A" || af.itag == 140) ? 1 : 0;
            int best_pref = (best->container == "M4A" || best->itag == 140) ? 1 : 0;
            if (af_pref != best_pref) {
                if (af_pref > best_pref) best = &af;
            } else if (af.bitrate > best->bitrate) {
                best = &af;
            }
        }
        return best;
    };

    if (preset == YouTubeQualityPreset::AUDIO_BEST_M4A) {
        const YouTubeFormat* aud = find_best_audio(false);
        if (aud) {
            out_audio_fmt = *aud;
            out_is_muxed = false;
            return true;
        }
        if (!info.progressive_formats.empty() && !info.progressive_formats.front().url.empty()) {
            out_video_fmt = info.progressive_formats.front();
            out_is_muxed = false;
            return true;
        }
        return false;
    }

    int cap_height = 2160;
    switch (preset) {
        case YouTubeQualityPreset::P2160: cap_height = 2160; break;
        case YouTubeQualityPreset::P1440: cap_height = 1440; break;
        case YouTubeQualityPreset::P1080: cap_height = 1080; break;
        case YouTubeQualityPreset::P720:  cap_height = 720;  break;
        case YouTubeQualityPreset::P480:  cap_height = 480;  break;
        case YouTubeQualityPreset::P360:  cap_height = 360;  break;
        case YouTubeQualityPreset::BEST_AVAILABLE:
        default: cap_height = 2160; break;
    }

    struct Candidate {
        YouTubeFormat video;
        YouTubeFormat audio;
        bool is_muxed{false};
        bool is_mp4_compatible{true};
    };

    std::vector<Candidate> candidates;
    const YouTubeFormat* best_m4a = find_best_audio(true);
    const YouTubeFormat* best_any_aud = find_best_audio(false);

    for (const auto& vf : info.video_formats) {
        if (vf.url.empty()) continue;
        if (vf.container == "MP4" && best_m4a) {
            candidates.push_back({vf, *best_m4a, true, true});
        } else if (ffmpeg_available && best_any_aud) {
            candidates.push_back({vf, *best_any_aud, true, false});
        }
    }
    for (const auto& pf : info.progressive_formats) {
        if (pf.url.empty()) continue;
        candidates.push_back({pf, YouTubeFormat{}, false, pf.container == "MP4"});
    }

    if (candidates.empty()) return false;

    auto better_candidate = [&](const Candidate& a, const Candidate& b, bool below_cap) -> bool {
        if (below_cap) {
            if (a.video.height != b.video.height) return a.video.height > b.video.height;
        } else {
            if (a.video.height != b.video.height) return a.video.height < b.video.height;
        }
        if (a.is_mp4_compatible != b.is_mp4_compatible) return a.is_mp4_compatible;
        if (a.is_muxed != b.is_muxed) return a.is_muxed; // Prefer higher-bitrate adaptive over 360p progressive at same height
        if (a.video.fps != b.video.fps) return a.video.fps > b.video.fps;
        return a.video.bitrate > b.video.bitrate;
    };

    const Candidate* best_within_cap = nullptr;
    const Candidate* lowest_above_cap = nullptr;
    for (const auto& c : candidates) {
        if (c.video.height <= cap_height) {
            if (!best_within_cap || better_candidate(c, *best_within_cap, true)) {
                best_within_cap = &c;
            }
        } else {
            if (!lowest_above_cap || better_candidate(c, *lowest_above_cap, false)) {
                lowest_above_cap = &c;
            }
        }
    }

    const Candidate* chosen = best_within_cap ? best_within_cap : lowest_above_cap;
    if (!chosen) return false;

    out_video_fmt = chosen->video;
    out_audio_fmt = chosen->audio;
    out_is_muxed = chosen->is_muxed;
    return true;
}

} // namespace opendm
