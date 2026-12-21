#pragma once

#include "opendm_version.hpp"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace opendm {

struct SemVer {
    int major{0};
    int minor{0};
    int patch{0};
    std::string prerelease; // empty for stable releases
    bool valid{false};
};

enum class UpdateCheckStatus {
    UpToDate,
    UpdateAvailable,
    Skipped,
    NotModified,
    RateLimited,
    Error
};

struct ReleaseAsset {
    std::string name;
    std::string download_url;
    uint64_t size{0};
};

struct UpdateInfo {
    UpdateCheckStatus status{UpdateCheckStatus::Error};
    std::string current_version;
    std::string latest_version;
    std::string tag_name;
    std::string release_name;
    std::string published_at;
    std::string release_url;
    std::string release_notes;
    std::string asset_name;
    std::string asset_url;
    uint64_t asset_size{0};
    std::string asset_sha256;
    bool is_prerelease{false};
    std::string etag;
    long http_status{0};
    std::string error_message;
};

struct UpdateCheckOptions {
    std::string current_version{OPENDM_VERSION_STR};
    std::string skipped_version;
    std::string if_none_match_etag;
    bool include_prereleases{false};
    bool fetch_sha256{true};
    int connect_timeout_sec{5};
    int total_timeout_sec{15};
    std::string api_url_override;
};

class UpdateChecker {
public:
    static constexpr int64_t kDefaultAutoCheckIntervalSec = 24 * 60 * 60; // 24 hours

    static SemVer parse_semver(const std::string& raw);
    // Returns -1 if a < b, 0 if equal, +1 if a > b.
    static int compare_semver(const SemVer& a, const SemVer& b);
    static bool is_newer_version(const std::string& candidate, const std::string& current);

    static ReleaseAsset select_platform_asset(const std::vector<ReleaseAsset>& assets,
                                              bool is_windows,
                                              bool is_deb_install);
    static std::string parse_sha256sums(const std::string& sha256_text,
                                        const std::string& target_filename);
    static UpdateInfo parse_release_json(const std::string& json_body,
                                         const UpdateCheckOptions& opts,
                                         bool is_windows,
                                         bool is_deb_install,
                                         std::string* out_sha256sums_url = nullptr);

    static std::string extract_changelog_section(const std::string& markdown,
                                                 const std::string& version);
    static std::string format_notes_plain_text(const std::string& markdown);
    static std::string get_full_bundled_changelog();
    static std::string get_bundled_whats_new(const std::string& version = OPENDM_VERSION_STR);

    static bool detect_is_windows();
    static bool detect_linux_deb_install();
    static bool should_auto_check(bool enabled,
                                  int64_t last_check_epoch,
                                  int64_t now_epoch,
                                  int64_t interval_sec = kDefaultAutoCheckIntervalSec);
    static bool should_show_whats_new(const std::string& last_seen_version,
                                      const std::string& current_version = OPENDM_VERSION_STR);

    static std::string status_to_string(UpdateCheckStatus status);
    static int64_t now_epoch_seconds();

    static UpdateInfo check_for_updates(const UpdateCheckOptions& opts = {});
    static void check_async(const UpdateCheckOptions& opts,
                            std::function<void(UpdateInfo)> callback);
};

} // namespace opendm
