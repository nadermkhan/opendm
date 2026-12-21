#include "update_checker.hpp"
#include "curl_utils.hpp"
#include "opendm_whats_new.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <sstream>
#include <thread>

namespace opendm {

namespace {

std::string trim_copy(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

std::string to_lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool is_all_digits(const std::string& s) {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (!std::isdigit(c)) return false;
    }
    return true;
}

std::vector<std::string> split_char(const std::string& s, char delim) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        size_t pos = s.find(delim, start);
        if (pos == std::string::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

bool parse_int_strict(const std::string& s, int& out) {
    if (!is_all_digits(s)) return false;
    try {
        size_t idx = 0;
        long v = std::stol(s, &idx, 10);
        if (idx != s.size() || v < 0) return false;
        out = static_cast<int>(v);
        return true;
    } catch (...) {
        return false;
    }
}

struct HttpFetchResult {
    long status_code{0};
    std::string body;
    std::string etag;
    std::string error;
};

size_t write_body_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    const size_t total = size * nmemb;
    auto* body = static_cast<std::string*>(userdata);
    if (body && body->size() + total <= 4 * 1024 * 1024) {
        body->append(ptr, total);
    }
    return total;
}

size_t write_header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
    const size_t total = size * nitems;
    auto* etag = static_cast<std::string*>(userdata);
    if (!etag || total == 0) return total;

    std::string line(buffer, total);
    std::string lower = to_lower_copy(line);
    if (lower.rfind("etag:", 0) == 0) {
        *etag = trim_copy(line.substr(5));
    }
    return total;
}

HttpFetchResult http_get_text(const std::string& url,
                              const std::string& user_agent,
                              const std::string& accept,
                              const std::string& if_none_match,
                              int connect_timeout_sec,
                              int total_timeout_sec) {
    HttpFetchResult res;
    CURL* curl = curl_easy_init();
    if (!curl) {
        res.error = "Failed to initialize libcurl";
        return res;
    }

    curl_slist* headers = nullptr;
    if (!accept.empty()) {
        headers = curl_slist_append(headers, ("Accept: " + accept).c_str());
    }
    headers = curl_slist_append(headers, "X-GitHub-Api-Version: 2022-11-28");
    if (!if_none_match.empty()) {
        headers = curl_slist_append(headers, ("If-None-Match: " + if_none_match).c_str());
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, user_agent.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, static_cast<long>(std::max(1, connect_timeout_sec)));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(std::max(1, total_timeout_sec)));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_body_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &res.body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, write_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &res.etag);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    net::configure_curl_ssl(curl);

    CURLcode code = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.status_code);
    if (code != CURLE_OK) {
        res.error = curl_easy_strerror(code);
    }

    if (headers) curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return res;
}

} // namespace

SemVer UpdateChecker::parse_semver(const std::string& raw) {
    SemVer v;
    std::string s = trim_copy(raw);
    if (s.empty()) return v;
    if (s[0] == 'v' || s[0] == 'V') s.erase(0, 1);

    // Strip +build metadata
    const size_t plus_pos = s.find('+');
    if (plus_pos != std::string::npos) {
        s = s.substr(0, plus_pos);
    }

    // Separate -prerelease
    const size_t dash_pos = s.find('-');
    std::string core = s;
    if (dash_pos != std::string::npos) {
        core = s.substr(0, dash_pos);
        v.prerelease = s.substr(dash_pos + 1);
        if (v.prerelease.empty()) return SemVer{};
    }

    auto nums = split_char(core, '.');
    if (nums.size() != 3) return SemVer{};
    if (!parse_int_strict(nums[0], v.major) ||
        !parse_int_strict(nums[1], v.minor) ||
        !parse_int_strict(nums[2], v.patch)) {
        return SemVer{};
    }

    v.valid = true;
    return v;
}

int UpdateChecker::compare_semver(const SemVer& a, const SemVer& b) {
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;

    if (a.prerelease == b.prerelease) return 0;
    if (a.prerelease.empty()) return 1;  // stable > prerelease
    if (b.prerelease.empty()) return -1; // prerelease < stable

    auto ap = split_char(a.prerelease, '.');
    auto bp = split_char(b.prerelease, '.');
    const size_t n = std::min(ap.size(), bp.size());
    for (size_t i = 0; i < n; ++i) {
        if (ap[i] == bp[i]) continue;
        bool a_num = is_all_digits(ap[i]);
        bool b_num = is_all_digits(bp[i]);
        if (a_num && b_num) {
            int ai = 0, bi = 0;
            parse_int_strict(ap[i], ai);
            parse_int_strict(bp[i], bi);
            return ai < bi ? -1 : 1;
        }
        if (a_num != b_num) {
            return a_num ? -1 : 1; // numeric < non-numeric per SemVer 2.0
        }
        return ap[i] < bp[i] ? -1 : 1;
    }
    if (ap.size() == bp.size()) return 0;
    return ap.size() < bp.size() ? -1 : 1;
}

bool UpdateChecker::is_newer_version(const std::string& candidate, const std::string& current) {
    SemVer c = parse_semver(candidate);
    SemVer cur = parse_semver(current);
    if (!c.valid || !cur.valid) return false;
    return compare_semver(c, cur) > 0;
}

ReleaseAsset UpdateChecker::select_platform_asset(const std::vector<ReleaseAsset>& assets,
                                                  bool is_windows,
                                                  bool is_deb_install) {
    auto find_exact = [&](const std::string& name) -> const ReleaseAsset* {
        for (const auto& a : assets) {
            if (a.name == name) return &a;
        }
        return nullptr;
    };
    auto find_suffix = [&](const std::string& suffix) -> const ReleaseAsset* {
        std::string lsuf = to_lower_copy(suffix);
        for (const auto& a : assets) {
            std::string lname = to_lower_copy(a.name);
            if (lname.size() >= lsuf.size() &&
                lname.compare(lname.size() - lsuf.size(), lsuf.size(), lsuf) == 0) {
                return &a;
            }
        }
        return nullptr;
    };

    if (is_windows) {
        if (auto* a = find_exact("OpenDM-Windows-x64.zip")) return *a;
        if (auto* a = find_suffix("-windows-x64.zip")) return *a;
        if (auto* a = find_suffix(".exe")) return *a;
    } else {
        if (is_deb_install) {
            if (auto* a = find_exact("OpenDM-Linux-amd64.deb")) return *a;
            if (auto* a = find_suffix(".deb")) return *a;
        }
        if (auto* a = find_exact("OpenDM-Linux-x86_64.tar.gz")) return *a;
        if (auto* a = find_suffix(".tar.gz")) return *a;
        if (auto* a = find_exact("OpenDM-Linux-amd64.deb")) return *a;
        if (auto* a = find_suffix(".deb")) return *a;
    }
    return {};
}

std::string UpdateChecker::parse_sha256sums(const std::string& sha256_text,
                                            const std::string& target_filename) {
    if (sha256_text.empty() || target_filename.empty()) return "";
    std::istringstream iss(sha256_text);
    std::string line;
    while (std::getline(iss, line)) {
        line = trim_copy(line);
        if (line.empty() || line[0] == '#') continue;
        // Standard sha256sum output: "<64-hex>  <filename>" or "<64-hex> *<filename>"
        size_t sp = line.find_first_of(" \t");
        if (sp == std::string::npos) continue;
        std::string hash = line.substr(0, sp);
        if (hash.size() != 64) continue;
        std::string file = trim_copy(line.substr(sp));
        if (!file.empty() && file[0] == '*') file = file.substr(1);
        // Strip leading "./" or directory prefix
        if (file.rfind("./", 0) == 0) file = file.substr(2);
        size_t slash = file.find_last_of("/\\");
        std::string base = (slash == std::string::npos) ? file : file.substr(slash + 1);
        if (base == target_filename || file == target_filename) {
            return to_lower_copy(hash);
        }
    }
    return "";
}

UpdateInfo UpdateChecker::parse_release_json(const std::string& json_body,
                                             const UpdateCheckOptions& opts,
                                             bool is_windows,
                                             bool is_deb_install,
                                             std::string* out_sha256sums_url) {
    UpdateInfo info;
    info.current_version = opts.current_version;
    if (out_sha256sums_url) out_sha256sums_url->clear();

    nlohmann::json parsed;
    try {
        parsed = nlohmann::json::parse(json_body);
    } catch (const std::exception& e) {
        info.status = UpdateCheckStatus::Error;
        info.error_message = std::string("Invalid release JSON: ") + e.what();
        return info;
    }

    const nlohmann::json* chosen = nullptr;
    if (parsed.is_object()) {
        chosen = &parsed;
    } else if (parsed.is_array()) {
        SemVer best_ver;
        for (const auto& item : parsed) {
            if (!item.is_object()) continue;
            if (item.value("draft", false)) continue;
            bool pre = item.value("prerelease", false);
            if (pre && !opts.include_prereleases) continue;
            std::string tag = item.value("tag_name", "");
            SemVer sv = parse_semver(tag);
            if (!sv.valid) continue;
            if (!chosen || compare_semver(sv, best_ver) > 0) {
                chosen = &item;
                best_ver = sv;
            }
        }
    }

    if (!chosen) {
        info.status = UpdateCheckStatus::UpToDate;
        info.latest_version = opts.current_version;
        return info;
    }

    info.tag_name = chosen->value("tag_name", "");
    SemVer latest_sv = parse_semver(info.tag_name);
    if (!latest_sv.valid) {
        info.status = UpdateCheckStatus::Error;
        info.error_message = "Release tag is not a valid SemVer version: " + info.tag_name;
        return info;
    }

    info.latest_version = std::to_string(latest_sv.major) + "." +
                          std::to_string(latest_sv.minor) + "." +
                          std::to_string(latest_sv.patch) +
                          (latest_sv.prerelease.empty() ? "" : "-" + latest_sv.prerelease);
    info.release_name = chosen->value("name", info.tag_name);
    info.published_at = chosen->value("published_at", "");
    info.release_url = chosen->value("html_url", OPENDM_RELEASES_URL);
    info.release_notes = chosen->value("body", "");
    info.is_prerelease = chosen->value("prerelease", false);

    std::vector<ReleaseAsset> assets;
    if (chosen->contains("assets") && (*chosen)["assets"].is_array()) {
        for (const auto& a : (*chosen)["assets"]) {
            if (!a.is_object()) continue;
            ReleaseAsset ra;
            ra.name = a.value("name", "");
            ra.download_url = a.value("browser_download_url", "");
            ra.size = a.value("size", static_cast<uint64_t>(0));
            if (ra.name == "SHA256SUMS.txt" && out_sha256sums_url) {
                *out_sha256sums_url = ra.download_url;
            }
            if (!ra.name.empty() && !ra.download_url.empty()) {
                assets.push_back(std::move(ra));
            }
        }
    }

    ReleaseAsset picked = select_platform_asset(assets, is_windows, is_deb_install);
    info.asset_name = picked.name;
    info.asset_url = picked.download_url;
    info.asset_size = picked.size;

    if (!is_newer_version(info.latest_version, opts.current_version)) {
        info.status = UpdateCheckStatus::UpToDate;
        return info;
    }

    if (!opts.skipped_version.empty()) {
        SemVer skip_sv = parse_semver(opts.skipped_version);
        if (skip_sv.valid && compare_semver(skip_sv, latest_sv) == 0) {
            info.status = UpdateCheckStatus::Skipped;
            return info;
        }
    }

    info.status = UpdateCheckStatus::UpdateAvailable;
    return info;
}

std::string UpdateChecker::extract_changelog_section(const std::string& markdown,
                                                     const std::string& version) {
    if (markdown.empty() || version.empty()) return "";
    std::string needle = version;
    if (!needle.empty() && (needle[0] == 'v' || needle[0] == 'V')) {
        needle.erase(0, 1);
    }
    const std::string header_prefix = "## [" + needle + "]";

    std::istringstream iss(markdown);
    std::string line;
    bool in_section = false;
    std::string out;

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!in_section) {
            if (line.rfind(header_prefix, 0) == 0) {
                in_section = true;
                continue;
            }
        } else {
            if (line.rfind("## [", 0) == 0 || line.rfind("## ", 0) == 0) {
                break;
            }
            out += line;
            out.push_back('\n');
        }
    }
    return trim_copy(out);
}

std::string UpdateChecker::format_notes_plain_text(const std::string& markdown) {
    std::istringstream iss(markdown);
    std::string line;
    std::string out;

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string trimmed = trim_copy(line);

        if (trimmed.rfind("### ", 0) == 0) {
            if (!out.empty()) out.push_back('\n');
            out += trimmed.substr(4) + "\n";
            continue;
        }
        if (trimmed.rfind("## ", 0) == 0) {
            if (!out.empty()) out.push_back('\n');
            out += trimmed.substr(3) + "\n";
            continue;
        }
        if (trimmed.rfind("- ", 0) == 0 || trimmed.rfind("* ", 0) == 0) {
            trimmed = "• " + trimmed.substr(2);
        }

        // Strip inline markdown bold markers "**" and backticks "`"
        std::string cleaned;
        cleaned.reserve(trimmed.size());
        for (size_t i = 0; i < trimmed.size(); ++i) {
            if (trimmed[i] == '*' && i + 1 < trimmed.size() && trimmed[i + 1] == '*') {
                ++i;
                continue;
            }
            if (trimmed[i] == '`') continue;
            cleaned.push_back(trimmed[i]);
        }
        out += cleaned;
        out.push_back('\n');
    }
    return trim_copy(out);
}

std::string UpdateChecker::get_full_bundled_changelog() {
    return std::string(OPENDM_BUNDLED_CHANGELOG);
}

std::string UpdateChecker::get_bundled_whats_new(const std::string& version) {
    std::string section = extract_changelog_section(OPENDM_BUNDLED_CHANGELOG, version);
    if (!section.empty()) return section;
    return extract_changelog_section(OPENDM_BUNDLED_CHANGELOG, OPENDM_VERSION_STR);
}

bool UpdateChecker::detect_is_windows() {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

bool UpdateChecker::detect_linux_deb_install() {
#ifdef _WIN32
    return false;
#else
    std::error_code ec;
    return std::filesystem::exists("/var/lib/dpkg/info/opendm.list", ec) ||
           std::filesystem::exists("/var/lib/dpkg/info/opendm:amd64.list", ec);
#endif
}

bool UpdateChecker::should_auto_check(bool enabled,
                                      int64_t last_check_epoch,
                                      int64_t now_epoch,
                                      int64_t interval_sec) {
    if (!enabled) return false;
    if (last_check_epoch <= 0) return true;
    if (now_epoch < last_check_epoch) return true;
    return (now_epoch - last_check_epoch) >= interval_sec;
}

bool UpdateChecker::should_show_whats_new(const std::string& last_seen_version,
                                          const std::string& current_version) {
    if (last_seen_version.empty()) return false; // fresh install: record silently
    return is_newer_version(current_version, last_seen_version);
}

std::string UpdateChecker::status_to_string(UpdateCheckStatus status) {
    switch (status) {
        case UpdateCheckStatus::UpToDate:        return "up_to_date";
        case UpdateCheckStatus::UpdateAvailable: return "update_available";
        case UpdateCheckStatus::Skipped:         return "skipped";
        case UpdateCheckStatus::NotModified:     return "not_modified";
        case UpdateCheckStatus::RateLimited:     return "rate_limited";
        case UpdateCheckStatus::Error:           return "error";
    }
    return "error";
}

int64_t UpdateChecker::now_epoch_seconds() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

UpdateInfo UpdateChecker::check_for_updates(const UpdateCheckOptions& opts) {
    UpdateInfo info;
    info.current_version = opts.current_version.empty() ? OPENDM_VERSION_STR : opts.current_version;

    const std::string url = !opts.api_url_override.empty()
        ? opts.api_url_override
        : (opts.include_prereleases ? OPENDM_RELEASES_API_URL : OPENDM_LATEST_RELEASE_API_URL);

    const std::string ua = "OpenDM/" + info.current_version;
    HttpFetchResult resp = http_get_text(
        url,
        ua,
        "application/vnd.github+json",
        opts.if_none_match_etag,
        opts.connect_timeout_sec,
        opts.total_timeout_sec
    );

    info.http_status = resp.status_code;
    info.etag = resp.etag;

    if (!resp.error.empty()) {
        info.status = UpdateCheckStatus::Error;
        info.error_message = resp.error;
        return info;
    }

    if (resp.status_code == 304) {
        info.status = UpdateCheckStatus::NotModified;
        info.latest_version = info.current_version;
        info.etag = opts.if_none_match_etag;
        return info;
    }

    if (resp.status_code == 403 || resp.status_code == 429) {
        info.status = UpdateCheckStatus::RateLimited;
        info.error_message = "GitHub API rate limit reached. Please try again later.";
        return info;
    }

    if (resp.status_code == 404) {
        info.status = UpdateCheckStatus::UpToDate;
        info.latest_version = info.current_version;
        info.error_message = "No published releases found yet.";
        return info;
    }

    if (resp.status_code < 200 || resp.status_code >= 300) {
        info.status = UpdateCheckStatus::Error;
        info.error_message = "HTTP " + std::to_string(resp.status_code) + " while checking for updates.";
        return info;
    }

    std::string sha_url;
    info = parse_release_json(resp.body, opts, detect_is_windows(), detect_linux_deb_install(), &sha_url);
    info.http_status = resp.status_code;
    info.etag = resp.etag;

    if (opts.fetch_sha256 && info.status == UpdateCheckStatus::UpdateAvailable &&
        !sha_url.empty() && !info.asset_name.empty()) {
        HttpFetchResult sha_resp = http_get_text(
            sha_url, ua, "text/plain", "", opts.connect_timeout_sec, opts.total_timeout_sec);
        if (sha_resp.error.empty() && sha_resp.status_code >= 200 && sha_resp.status_code < 300) {
            info.asset_sha256 = parse_sha256sums(sha_resp.body, info.asset_name);
        }
    }

    return info;
}

void UpdateChecker::check_async(const UpdateCheckOptions& opts,
                                std::function<void(UpdateInfo)> callback) {
    std::thread([opts, cb = std::move(callback)]() mutable {
        UpdateInfo info = check_for_updates(opts);
        if (cb) cb(std::move(info));
    }).detach();
}

} // namespace opendm
