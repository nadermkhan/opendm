#include "../src/core/update_checker.hpp"
#include <cassert>
#include <iostream>

using opendm::ReleaseAsset;
using opendm::UpdateChecker;
using opendm::UpdateCheckOptions;
using opendm::UpdateCheckStatus;

static void test_semver_parsing_and_comparison() {
    auto v1 = UpdateChecker::parse_semver("1.0.0");
    assert(v1.valid && v1.major == 1 && v1.minor == 0 && v1.patch == 0 && v1.prerelease.empty());

    auto v2 = UpdateChecker::parse_semver("v1.2.3-beta.2+build.45");
    assert(v2.valid && v2.major == 1 && v2.minor == 2 && v2.patch == 3 && v2.prerelease == "beta.2");

    auto vbad = UpdateChecker::parse_semver("not-a-version");
    assert(!vbad.valid);

    assert(UpdateChecker::is_newer_version("1.1.0", "1.0.0"));
    assert(UpdateChecker::is_newer_version("v2.0.0", "1.9.9"));
    assert(!UpdateChecker::is_newer_version("1.0.0", "1.0.0"));
    assert(!UpdateChecker::is_newer_version("1.0.0", "1.1.0"));

    // Pre-release precedence per SemVer 2.0
    assert(UpdateChecker::is_newer_version("1.1.0", "1.1.0-beta.1"));
    assert(!UpdateChecker::is_newer_version("1.1.0-beta.1", "1.1.0"));
    assert(UpdateChecker::is_newer_version("1.1.0-beta.10", "1.1.0-beta.2"));
    assert(UpdateChecker::is_newer_version("1.1.0-rc.1", "1.1.0-beta.99"));
    std::cout << "  [PASS] SemVer parsing and precedence\n";
}

static void test_asset_selection_and_sha256() {
    std::vector<ReleaseAsset> assets = {
        {"OpenDM-Windows-x64.zip", "https://example.com/win.zip", 1000},
        {"OpenDM-Linux-amd64.deb", "https://example.com/linux.deb", 2000},
        {"OpenDM-Linux-x86_64.tar.gz", "https://example.com/linux.tar.gz", 1500},
        {"SHA256SUMS.txt", "https://example.com/SHA256SUMS.txt", 120},
    };

    assert(UpdateChecker::select_platform_asset(assets, true, false).name == "OpenDM-Windows-x64.zip");
    assert(UpdateChecker::select_platform_asset(assets, false, true).name == "OpenDM-Linux-amd64.deb");
    assert(UpdateChecker::select_platform_asset(assets, false, false).name == "OpenDM-Linux-x86_64.tar.gz");

    const std::string sums =
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa  OpenDM-Windows-x64.zip\n"
        "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB *release-assets/OpenDM-Linux-amd64.deb\n";
    assert(UpdateChecker::parse_sha256sums(sums, "OpenDM-Windows-x64.zip") ==
           "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    assert(UpdateChecker::parse_sha256sums(sums, "OpenDM-Linux-amd64.deb") ==
           "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    assert(UpdateChecker::parse_sha256sums(sums, "missing.zip").empty());
    std::cout << "  [PASS] Asset selection and SHA256SUMS parsing\n";
}

static void test_release_json_parsing() {
    const std::string single_release = R"({
        "tag_name": "v1.2.0",
        "name": "OpenDM v1.2.0",
        "published_at": "2026-12-21T12:00:00Z",
        "html_url": "https://github.com/nadermkhan/opendm/releases/tag/v1.2.0",
        "body": "### Added\n- **HLS** support",
        "prerelease": false,
        "assets": [
            {"name": "OpenDM-Linux-amd64.deb", "browser_download_url": "https://example.com/a.deb", "size": 12345},
            {"name": "SHA256SUMS.txt", "browser_download_url": "https://example.com/sums.txt", "size": 99}
        ]
    })";

    UpdateCheckOptions opts;
    opts.current_version = "1.1.0";
    std::string sha_url;
    auto info = UpdateChecker::parse_release_json(single_release, opts, false, true, &sha_url);
    assert(info.status == UpdateCheckStatus::UpdateAvailable);
    assert(info.latest_version == "1.2.0");
    assert(info.asset_name == "OpenDM-Linux-amd64.deb");
    assert(info.asset_size == 12345);
    assert(sha_url == "https://example.com/sums.txt");

    // Skipped version
    opts.skipped_version = "1.2.0";
    auto skipped = UpdateChecker::parse_release_json(single_release, opts, false, true);
    assert(skipped.status == UpdateCheckStatus::Skipped);

    // Pre-release array filtering
    const std::string rel_array = R"([
        {"tag_name": "v2.0.0-beta.1", "prerelease": true, "draft": false, "assets": []},
        {"tag_name": "v1.1.0", "prerelease": false, "draft": false, "assets": []}
    ])";
    opts.skipped_version.clear();
    opts.include_prereleases = false;
    assert(UpdateChecker::parse_release_json(rel_array, opts, false, false).status == UpdateCheckStatus::UpToDate);
    opts.include_prereleases = true;
    auto pre = UpdateChecker::parse_release_json(rel_array, opts, false, false);
    assert(pre.status == UpdateCheckStatus::UpdateAvailable);
    assert(pre.latest_version == "2.0.0-beta.1");
    assert(pre.is_prerelease);
    std::cout << "  [PASS] Release JSON parsing and filtering\n";
}

static void test_changelog_and_triggers() {
    const std::string md =
        "# Changelog\n\n"
        "## [1.1.0] - 2026-12-21\n"
        "### Added\n"
        "- **Updater**: checks `releases/latest`.\n\n"
        "## [1.0.0] - 2026-10-29\n"
        "### Added\n"
        "- Initial release.\n";

    auto sec = UpdateChecker::extract_changelog_section(md, "v1.1.0");
    assert(sec.find("Updater") != std::string::npos);
    assert(sec.find("Initial release") == std::string::npos);

    auto plain = UpdateChecker::format_notes_plain_text(sec);
    assert(plain.find("**") == std::string::npos);
    assert(plain.find('`') == std::string::npos);
    assert(plain.find("• Updater") != std::string::npos);

    assert(!UpdateChecker::get_bundled_whats_new().empty());
    assert(!UpdateChecker::should_show_whats_new("", "1.1.0"));
    assert(UpdateChecker::should_show_whats_new("1.0.0", "1.1.0"));
    assert(!UpdateChecker::should_show_whats_new("1.1.0", "1.1.0"));
    assert(UpdateChecker::should_auto_check(true, 0, 1000));
    assert(!UpdateChecker::should_auto_check(true, 1000, 1000 + 3600));
    assert(UpdateChecker::should_auto_check(true, 1000, 1000 + 90000));
    assert(!UpdateChecker::should_auto_check(false, 0, 999999));
    std::cout << "  [PASS] Changelog extraction and startup triggers\n";
}

int main() {
    std::cout << "=== Running UpdateChecker Unit Tests ===\n";
    test_semver_parsing_and_comparison();
    test_asset_selection_and_sha256();
    test_release_json_parsing();
    test_changelog_and_triggers();
    std::cout << "All UpdateChecker tests passed! (OpenDM " << OPENDM_VERSION_STR << ")\n";
    return 0;
}
