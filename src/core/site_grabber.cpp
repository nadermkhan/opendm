#include "site_grabber.hpp"
#include "download_queue.hpp"
#include "curl_utils.hpp"
#include "win32_unicode.hpp"
#include <curl/curl.h>
#include <algorithm>
#include <cctype>
#include <iostream>
#include <sstream>
#include <vector>

namespace opendm {

namespace {

constexpr size_t MAX_GRABBER_HTML_BYTES = 4 * 1024 * 1024;
constexpr const char* kGrabberUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0.0.0 Safari/537.36";

struct GrabberWriteState {
    std::string* body{nullptr};
    bool truncated{false};
};

size_t curl_string_writer(char* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t total = size * nmemb;
    auto* st = static_cast<GrabberWriteState*>(userdata);
    if (!st || !st->body) return 0;
    if (st->body->size() >= MAX_GRABBER_HTML_BYTES) {
        st->truncated = true;
        return 0;
    }
    size_t space = MAX_GRABBER_HTML_BYTES - st->body->size();
    if (total > space) {
        st->body->append(ptr, space);
        st->truncated = true;
        return 0;
    }
    st->body->append(ptr, total);
    return total;
}

int grabber_xfer_cb(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* running = static_cast<std::atomic<bool>*>(clientp);
    return (running && !running->load()) ? 1 : 0;
}

std::string trim_ascii(std::string_view sv) {
    while (!sv.empty() && static_cast<unsigned char>(sv.front()) <= 32) sv.remove_prefix(1);
    while (!sv.empty() && static_cast<unsigned char>(sv.back()) <= 32) sv.remove_suffix(1);
    return std::string(sv);
}

std::string decode_basic_html_entities(const std::string& input) {
    if (input.find('&') == std::string::npos) return input;
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] != '&') {
            out.push_back(input[i]);
            continue;
        }
        size_t semi = input.find(';', i + 1);
        if (semi == std::string::npos || semi - i > 10) {
            out.push_back(input[i]);
            continue;
        }
        std::string ent = sys::ascii_tolower(input.substr(i + 1, semi - i - 1));
        if (ent == "amp" || ent == "#38" || ent == "#x26") {
            out.push_back('&');
        } else if (ent == "quot" || ent == "#34" || ent == "#x22") {
            out.push_back('"');
        } else if (ent == "#39" || ent == "#x27" || ent == "apos") {
            out.push_back('\'');
        } else if (ent == "lt" || ent == "#60" || ent == "#x3c") {
            out.push_back('<');
        } else if (ent == "gt" || ent == "#62" || ent == "#x3e") {
            out.push_back('>');
        } else if (ent == "#47" || ent == "#x2f") {
            out.push_back('/');
        } else if (ent == "#58" || ent == "#x3a") {
            out.push_back(':');
        } else if (ent == "#63" || ent == "#x3f") {
            out.push_back('?');
        } else if (ent == "#61" || ent == "#x3d") {
            out.push_back('=');
        } else {
            out.append(input, i, semi - i + 1);
        }
        i = semi;
    }
    return out;
}

std::string strip_www_prefix(const std::string& host) {
    if (host.size() > 4 && host.rfind("www.", 0) == 0) {
        return host.substr(4);
    }
    return host;
}

bool host_matches_scope(const std::string& host, const std::string& base_host, DomainScope scope) {
    if (scope == DomainScope::ANY_DOMAIN) return true;
    if (host.empty() || base_host.empty()) return false;
    std::string norm_h = strip_www_prefix(host);
    std::string norm_b = strip_www_prefix(base_host);
    if (scope == DomainScope::SAME_DOMAIN_ONLY) {
        return norm_h == norm_b;
    }
    // INCLUDE_SUBDOMAINS
    if (norm_h == norm_b) return true;
    std::string suffix = "." + norm_b;
    return norm_h.size() > suffix.size() &&
           norm_h.compare(norm_h.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string normalize_url_path(const std::string& path) {
    std::vector<std::string> segments;
    bool leading_slash = (!path.empty() && path.front() == '/');
    bool trailing_slash = (path.size() > 1 && path.back() == '/');

    size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && path[i] == '/') ++i;
        if (i >= path.size()) break;
        size_t j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        std::string seg = path.substr(i, j - i);
        if (seg == "..") {
            if (!segments.empty()) segments.pop_back();
        } else if (seg != "." && !seg.empty()) {
            segments.push_back(std::move(seg));
        }
        i = j + 1;
    }

    std::string out = leading_slash ? "/" : "";
    for (size_t k = 0; k < segments.size(); ++k) {
        if (k > 0) out.push_back('/');
        out += segments[k];
    }
    if (trailing_slash && (out.empty() || out.back() != '/')) {
        out.push_back('/');
    }
    return out;
}

bool is_static_non_page_ext(const std::string& ext) {
    static const std::set<std::string> kNonPageExts = {
        "css", "js", "mjs", "cjs", "map", "json", "xml", "rss", "atom",
        "png", "jpg", "jpeg", "gif", "webp", "svg", "ico", "bmp", "avif",
        "woff", "woff2", "ttf", "otf", "eot",
        "mp4", "mkv", "avi", "webm", "flv", "mov", "wmv", "m4v", "3gp", "ts", "m3u8", "mpd",
        "mp3", "wav", "flac", "aac", "m4a", "ogg", "opus", "wma",
        "zip", "rar", "7z", "tar", "gz", "bz2", "xz", "iso", "img",
        "exe", "msi", "msix", "dmg", "pkg", "deb", "rpm", "apk", "appimage",
        "pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "epub", "mobi",
        "vtt", "srt", "ass", "ssa", "sub", "torrent", "bin"
    };
    return kNonPageExts.count(ext) > 0;
}

bool is_crawlable_attr(const std::string& name_lower) {
    return name_lower == "href" ||
           name_lower == "src" ||
           name_lower == "data-src" ||
           name_lower == "data-href" ||
           name_lower == "poster";
}

bool is_ident_char(unsigned char c) {
    return std::isalnum(c) || c == '-' || c == '_' || c == ':';
}

} // namespace

SiteGrabber::SiteGrabber() {}

SiteGrabber::~SiteGrabber() {
    stop();
}

void SiteGrabber::start(const GrabberConfig& config, FileFoundCallback on_file_found, StatusCallback on_status) {
    stop();

    config_ = config;
    config_.seed_url = normalize_seed_url(config.seed_url);
    on_file_found_ = std::move(on_file_found);
    on_status_ = std::move(on_status);
    base_host_ = extract_host(config_.seed_url);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        visited_urls_.clear();
        discovered_files_.clear();
        last_error_.clear();
    }
    running_ = true;

    worker_thread_ = std::thread(&SiteGrabber::crawl_loop, this);
}

void SiteGrabber::stop() {
    running_ = false;
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

bool SiteGrabber::is_running() const {
    return running_;
}

std::vector<DiscoveredFile> SiteGrabber::get_discovered_files() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return discovered_files_;
}

std::string SiteGrabber::get_last_error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

std::string SiteGrabber::normalize_seed_url(const std::string& raw_url) {
    std::string s = trim_ascii(raw_url);
    if (s.empty()) return "";

    // Fix accidental duplicate paste like "https://https://example.com"
    std::string low = sys::ascii_tolower(s);
    if (low.rfind("https://https://", 0) == 0) {
        s = s.substr(8);
        low = sys::ascii_tolower(s);
    } else if (low.rfind("http://http://", 0) == 0) {
        s = s.substr(7);
        low = sys::ascii_tolower(s);
    } else if (low.rfind("https://http://", 0) == 0) {
        s = s.substr(8);
        low = sys::ascii_tolower(s);
    } else if (low.rfind("http://https://", 0) == 0) {
        s = s.substr(7);
        low = sys::ascii_tolower(s);
    }

    if (low == "http://" || low == "https://" || low == "ftp://") {
        return "";
    }

    if (low.rfind("http://", 0) != 0 && low.rfind("https://", 0) != 0 && low.rfind("ftp://", 0) != 0) {
        if (s.find("://") != std::string::npos) {
            return "";
        }
        s = "https://" + s;
    }

    std::string host = extract_host(s);
    if (host.empty()) return "";
    return s;
}

std::string SiteGrabber::extract_host(const std::string& url) {
    size_t start = url.find("://");
    if (start == std::string::npos) {
        start = 0;
    } else {
        start += 3;
    }

    size_t path_end = url.find_first_of("/?#", start);
    if (path_end == std::string::npos) {
        path_end = url.length();
    }

    std::string authority = url.substr(start, path_end - start);
    size_t at_pos = authority.rfind('@');
    if (at_pos != std::string::npos) {
        authority = authority.substr(at_pos + 1);
    }

    std::string host;
    if (!authority.empty() && authority.front() == '[') {
        size_t close_bracket = authority.find(']');
        host = (close_bracket != std::string::npos)
            ? authority.substr(1, close_bracket - 1)
            : authority;
    } else {
        size_t colon = authority.find(':');
        host = (colon != std::string::npos) ? authority.substr(0, colon) : authority;
    }
    return sys::ascii_tolower(host);
}

std::string SiteGrabber::resolve_url(const std::string& base_url, const std::string& raw_rel_url) {
    std::string rel_url = trim_ascii(raw_rel_url);
    if (rel_url.empty()) return "";

    // Strip fragment identifier cleanly
    size_t frag = rel_url.find('#');
    if (frag != std::string::npos) {
        rel_url.erase(frag);
    }
    if (rel_url.empty()) return "";

    std::string lower_prefix = sys::ascii_tolower(rel_url.substr(0, std::min<size_t>(rel_url.size(), 16)));
    if (lower_prefix.rfind("javascript:", 0) == 0 ||
        lower_prefix.rfind("mailto:", 0) == 0 ||
        lower_prefix.rfind("data:", 0) == 0 ||
        lower_prefix.rfind("tel:", 0) == 0 ||
        lower_prefix.rfind("blob:", 0) == 0 ||
        lower_prefix.rfind("about:", 0) == 0) {
        return "";
    }

    if (lower_prefix.rfind("http://", 0) == 0 ||
        lower_prefix.rfind("https://", 0) == 0 ||
        lower_prefix.rfind("ftp://", 0) == 0) {
        return rel_url;
    }

    // Parse base URL without query/fragment
    size_t b_qf = base_url.find_first_of("?#");
    std::string base_clean = (b_qf != std::string::npos) ? base_url.substr(0, b_qf) : base_url;

    size_t proto_end = base_clean.find("://");
    if (rel_url.rfind("//", 0) == 0) {
        std::string proto = (proto_end != std::string::npos) ? base_clean.substr(0, proto_end + 1) : "https:";
        return proto + rel_url;
    }
    if (proto_end == std::string::npos) return rel_url;

    std::string proto = base_clean.substr(0, proto_end + 3);
    size_t path_start = base_clean.find('/', proto.length());
    std::string origin = (path_start != std::string::npos) ? base_clean.substr(0, path_start) : base_clean;
    std::string base_path = (path_start != std::string::npos) ? base_clean.substr(path_start) : "/";

    if (rel_url.front() == '?') {
        return base_clean + rel_url;
    }

    // Split relative path and query
    size_t r_q = rel_url.find('?');
    std::string rel_path = (r_q != std::string::npos) ? rel_url.substr(0, r_q) : rel_url;
    std::string rel_query = (r_q != std::string::npos) ? rel_url.substr(r_q) : "";

    std::string combined_path;
    if (!rel_path.empty() && rel_path.front() == '/') {
        combined_path = rel_path;
    } else {
        size_t last_slash = base_path.find_last_of('/');
        std::string base_dir = (last_slash != std::string::npos) ? base_path.substr(0, last_slash + 1) : "/";
        combined_path = base_dir + rel_path;
    }

    std::string normalized = normalize_url_path(combined_path);
    if (normalized.empty() || normalized.front() != '/') {
        normalized = "/" + normalized;
    }
    return origin + normalized + rel_query;
}

std::vector<std::string> SiteGrabber::extract_links_from_html(const std::string& html, std::string* out_base_href) {
    std::vector<std::string> links;
    if (out_base_href) out_base_href->clear();

    const size_t n = html.size();
    size_t pos = 0;
    while (pos < n) {
        size_t lt = html.find('<', pos);
        if (lt == std::string::npos) break;
        pos = lt + 1;
        if (pos >= n) break;

        // Skip HTML comments <!-- ... -->
        if (html.compare(pos, 3, "!--") == 0) {
            size_t end_comment = html.find("-->", pos + 3);
            pos = (end_comment == std::string::npos) ? n : end_comment + 3;
            continue;
        }
        // Skip closing tags and declarations
        if (html[pos] == '/' || html[pos] == '!' || html[pos] == '?') {
            continue;
        }

        // Read tag name
        size_t name_start = pos;
        while (pos < n && is_ident_char(static_cast<unsigned char>(html[pos]))) ++pos;
        if (pos == name_start) continue;
        std::string tag_name = sys::ascii_tolower(html.substr(name_start, pos - name_start));

        // Skip <script> and <style> bodies so embedded JS/CSS literals are not parsed as tags
        const bool is_script = (tag_name == "script");
        const bool is_style = (tag_name == "style");
        const bool is_base = (tag_name == "base");

        // Parse attributes until '>'
        while (pos < n) {
            while (pos < n && static_cast<unsigned char>(html[pos]) <= 32) ++pos;
            if (pos >= n || html[pos] == '>') {
                if (pos < n) ++pos;
                break;
            }
            if (html[pos] == '/') {
                ++pos;
                continue;
            }

            size_t attr_start = pos;
            while (pos < n && is_ident_char(static_cast<unsigned char>(html[pos]))) ++pos;
            if (pos == attr_start) {
                ++pos;
                continue;
            }
            std::string attr_name = sys::ascii_tolower(html.substr(attr_start, pos - attr_start));

            while (pos < n && static_cast<unsigned char>(html[pos]) <= 32) ++pos;
            if (pos >= n || html[pos] != '=') {
                continue; // Boolean attribute
            }
            ++pos; // consume '='
            while (pos < n && static_cast<unsigned char>(html[pos]) <= 32) ++pos;
            if (pos >= n) break;

            std::string val;
            if (html[pos] == '"' || html[pos] == '\'') {
                char quote = html[pos++];
                size_t val_start = pos;
                size_t val_end = html.find(quote, val_start);
                if (val_end == std::string::npos) val_end = n;
                val = html.substr(val_start, val_end - val_start);
                pos = (val_end < n) ? val_end + 1 : n;
            } else {
                size_t val_start = pos;
                while (pos < n &&
                       static_cast<unsigned char>(html[pos]) > 32 &&
                       html[pos] != '>' &&
                       html[pos] != '"' &&
                       html[pos] != '\'') {
                    ++pos;
                }
                val = html.substr(val_start, pos - val_start);
            }

            if (is_base && attr_name == "href" && out_base_href && out_base_href->empty()) {
                *out_base_href = trim_ascii(decode_basic_html_entities(val));
            } else if (!is_script && !is_style && is_crawlable_attr(attr_name)) {
                std::string cleaned = trim_ascii(decode_basic_html_entities(val));
                if (!cleaned.empty()) {
                    links.push_back(std::move(cleaned));
                }
            }
        }

        if (is_script || is_style) {
            std::string close_pat = is_script ? "</script" : "</style";
            size_t scan = pos;
            while (scan < n) {
                size_t next_lt = html.find('<', scan);
                if (next_lt == std::string::npos) {
                    pos = n;
                    break;
                }
                if (next_lt + close_pat.size() <= n &&
                    sys::ascii_tolower(html.substr(next_lt, close_pat.size())) == close_pat) {
                    size_t gt = html.find('>', next_lt + close_pat.size());
                    pos = (gt == std::string::npos) ? n : gt + 1;
                    break;
                }
                scan = next_lt + 1;
            }
        }
    }
    return links;
}

void SiteGrabber::crawl_loop() {
    if (config_.seed_url.empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            last_error_ = "Invalid start URL. Please enter a valid http:// or https:// address.";
        }
        running_ = false;
        if (on_status_) {
            on_status_("Crawl complete", 0, 0);
        }
        return;
    }

    std::queue<std::pair<std::string, int>> q;
    q.push({config_.seed_url, 0});
    visited_urls_.insert(config_.seed_url);

    size_t pages_crawled = 0;

    while (running_ && !q.empty() && pages_crawled < config_.max_pages) {
        auto [current_url, depth] = q.front();
        q.pop();

        if (on_status_) {
            size_t found_cnt = 0;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                found_cnt = discovered_files_.size();
            }
            on_status_("Crawling: " + current_url, pages_crawled, found_cnt);
        }

        // Fetch page HTML
        CURL* curl = curl_easy_init();
        if (!curl) {
            if (depth == 0) {
                std::lock_guard<std::mutex> lock(mutex_);
                last_error_ = "Failed to initialize HTTP client.";
            }
            break;
        }

        std::string html_body;
        GrabberWriteState write_state{&html_body, false};
        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
        headers = curl_slist_append(headers, "Accept-Language: en-US,en;q=0.9");

        curl_easy_setopt(curl, CURLOPT_URL, current_url.c_str());
        net::configure_curl_ssl(curl);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 12L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
        curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
        curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
        curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_string_writer);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &write_state);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, grabber_xfer_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &running_);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, kGrabberUserAgent);

        CURLcode res = curl_easy_perform(curl);
        long http_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
        char* eff_url_raw = nullptr;
        curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &eff_url_raw);
        std::string effective_url = (eff_url_raw && *eff_url_raw) ? eff_url_raw : current_url;
        char* content_type_raw = nullptr;
        curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &content_type_raw);
        std::string content_type = content_type_raw ? sys::ascii_tolower(content_type_raw) : "";
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        pages_crawled++;

        if (depth == 0) {
            std::string eff_host = extract_host(effective_url);
            if (!eff_host.empty()) {
                base_host_ = eff_host;
            }
            if (!effective_url.empty()) {
                visited_urls_.insert(effective_url);
            }
        }

        const bool ok_body = (res == CURLE_OK || (res == CURLE_WRITE_ERROR && write_state.truncated)) && !html_body.empty();
        if (!ok_body) {
            if (depth == 0 && running_) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (res != CURLE_OK) {
                    last_error_ = std::string("Failed to fetch start page: ") + curl_easy_strerror(res);
                } else if (http_code >= 400) {
                    last_error_ = "Start page returned HTTP " + std::to_string(http_code) + ".";
                } else {
                    last_error_ = "Start page returned an empty response.";
                }
            }
            continue;
        }
        if (http_code >= 400) {
            if (depth == 0) {
                std::lock_guard<std::mutex> lock(mutex_);
                last_error_ = "Start page returned HTTP " + std::to_string(http_code) + ".";
            }
            continue;
        }
        if (!content_type.empty() &&
            content_type.find("html") == std::string::npos &&
            content_type.find("xml") == std::string::npos &&
            content_type.find("text/plain") == std::string::npos) {
            if (depth == 0) {
                std::lock_guard<std::mutex> lock(mutex_);
                last_error_ = "Start URL is not an HTML webpage (" + content_type + ").";
            }
            continue;
        }

        std::string base_href;
        auto raw_links = extract_links_from_html(html_body, &base_href);
        std::string resolve_base = effective_url;
        if (!base_href.empty()) {
            std::string resolved_base = resolve_url(effective_url, base_href);
            if (!resolved_base.empty()) {
                resolve_base = resolved_base;
            }
        }

        for (const auto& raw_url : raw_links) {
            if (!running_) break;
            std::string full_url = resolve_url(resolve_base, raw_url);
            if (full_url.empty()) continue;

            std::string host = extract_host(full_url);
            if (host.empty()) continue;

            // Strip query/fragment before computing path and extension
            size_t q_or_f = full_url.find_first_of("?#");
            std::string clean_path = (q_or_f != std::string::npos) ? full_url.substr(0, q_or_f) : full_url;
            size_t proto_sep = clean_path.find("://");
            size_t path_start = (proto_sep != std::string::npos) ? clean_path.find('/', proto_sep + 3) : 0;
            std::string ext;
            if (path_start != std::string::npos) {
                size_t dot_pos = clean_path.find_last_of('.');
                size_t slash_pos = clean_path.find_last_of('/');
                if (dot_pos != std::string::npos && (slash_pos == std::string::npos || dot_pos > slash_pos)) {
                    ext = sys::ascii_tolower(clean_path.substr(dot_pos + 1));
                }
            }

            // Check if matches requested file filters
            bool matches_filter = false;
            if (config_.file_extensions.empty()) {
                matches_filter = (!ext.empty() && ext != "html" && ext != "htm" && ext != "xhtml" &&
                                  ext != "php" && ext != "asp" && ext != "aspx" && ext != "jsp" &&
                                  ext != "css" && ext != "js" && ext != "mjs");
            } else {
                for (const auto& f : config_.file_extensions) {
                    if (ext == sys::ascii_tolower(f)) {
                        matches_filter = true;
                        break;
                    }
                }
            }

            // Check domain scope
            const bool in_scope = host_matches_scope(host, base_host_, config_.domain_scope);
            if (!in_scope) {
                continue;
            }

            if (matches_filter) {
                DiscoveredFile df;
                df.url = full_url;
                size_t fn_slash = clean_path.find_last_of('/');
                std::string raw_fn = (fn_slash != std::string::npos) ? clean_path.substr(fn_slash + 1) : "file.bin";
                df.filename = DownloadSession::sanitize_filename(DownloadSession::url_decode(raw_fn.empty() ? "file.bin" : raw_fn));
                df.category = QueueManager::detect_category(df.filename);
                df.parent_page = effective_url;

                bool already_found = false;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    for (const auto& existing : discovered_files_) {
                        if (existing.url == df.url) {
                            already_found = true;
                            break;
                        }
                    }
                    if (!already_found) {
                        discovered_files_.push_back(df);
                    }
                }

                if (!already_found && on_file_found_) {
                    on_file_found_(df);
                }
            } else if (depth + 1 <= config_.max_depth && !is_static_non_page_ext(ext)) {
                if (visited_urls_.find(full_url) == visited_urls_.end()) {
                    visited_urls_.insert(full_url);
                    q.push({full_url, depth + 1});
                }
            }
        }
    }

    size_t final_found = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        final_found = discovered_files_.size();
    }
    running_ = false;
    if (on_status_) {
        on_status_("Crawl complete", pages_crawled, final_found);
    }
}

} // namespace opendm
