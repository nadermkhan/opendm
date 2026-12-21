# Changelog

All notable changes to OpenDM will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.1.0] - 2026-12-21

### Added
- **Update Checker & What's New**: Automatic background update checks against GitHub Releases (with ETag caching and 24-hour throttling), `Check for Updates...` and `What's New...` dialogs on Linux (GTK4) and Windows (Win32), `SHA256SUMS.txt` integrity display, `--check-update` CLI flag, and popup version mismatch notice.
- **Single-Source Versioning**: Unified `VERSION` file driving CMake, `opendm_version.hpp`, Windows `VERSIONINFO` resources, `.deb`/AppStream metadata, browser extension manifest, and release CI checks.
- **HLS/DASH Streaming Downloads**: Native `HlsParser` (`#EXTM3U` master/media playlists, variant sorting, AES-128/DRM detection, VOD/live detection) and FFmpeg-backed `.m3u8`/`.mpd` stream downloading with live progress tracking.
- **Enhanced Browser Video Scraping**: Allow-listed request header joining (`requestId` → `headers` IPC pipeline), Meta `efg`/byte-range URL cleanup, 4 KiB manifest magic-byte sniffing, and ISOLATED-world scrapers for Meta (Facebook/Instagram/Threads), TikTok, Douyin, and Vimeo.
- **Single-Folder Save Option**: Added `use_category_subfolders` toggle to save all downloads into one folder (#4).
- **Scheduler Tab (Win32)**: Added Scheduler tab in Win32 Options dialog and persisted scheduler configuration across restarts (#15).

### Fixed
- **Editable File Types Extensions**: Persisted and honored editable `intercept_extensions` in Options → File Types and IPC server (#14).
- **Site Grabber**: Fixed redirect/scope handling, HTML attribute parsing, seed URL normalization, and error reporting (#16).
- **Categories Sidebar Persistence**: Saved and restored sidebar visibility across restarts on Win32 and GTK4 (#17).
- **GitHub Resume & Weak ETag**: Handled expired redirect URLs (403) and weak ETag `If-Range` omission on resume (#10).
- **Facebook Overlay & Subtitles**: Fixed hover popup clickability/stacking/pointer isolation and `.vtt`/`.srt` subtitle detection (#10).
- **Startup & Clipboard Options**: Persisted `launch_on_startup` and `monitor_clipboard` settings on Win32 (#12).
- **Windows Test Serialization**: Escaped JSON paths properly via `nlohmann::json` in `SessionPauseTest`.

### Changed
- **Release Workflow Hygiene**: Restricted GitHub Release publishing in CI to `v*` tags and manual `workflow_dispatch`, with version consistency checks and changelog-driven release notes.
- **About Dialog & CLI**: About dialog and `--version` now report the unified build version and optional short commit hash.

## [1.0.0] - 2026-10-29

### Added
- Initial release of OpenDM for Linux (GTK4) and Windows (Win32).
- Dynamic multipart segmentation engine (up to 32 concurrent connections) with pause/resume and speed limiting.
- Native browser integration via Native Messaging for Chromium-based browsers and Firefox.
- YouTube 4K/adaptive stream extraction, playlist downloads, and automatic FFmpeg muxing.
- Remote ZIP preview, Site Grabber, batch import/export (`.ef2`), and credential vault.
