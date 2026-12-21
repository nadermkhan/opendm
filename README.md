# OpenDM

<div align="center">

[![Latest Release](https://img.shields.io/github/v/release/nadermkhan/opendm?style=flat-square)](https://github.com/nadermkhan/opendm/releases/latest)
[![Build Status](https://img.shields.io/github/actions/workflow/status/nadermkhan/opendm/release.yml?style=flat-square&label=CI)](.github/workflows/release.yml)
[![Firefox Add-on](https://img.shields.io/badge/Firefox%20Add--on-Install-FF7139?style=flat-square&logo=firefox-browser&logoColor=white)](https://addons.mozilla.org/en-US/firefox/addon/opendm-integration-module/)
[![License: GPL-3.0](https://img.shields.io/badge/License-GPL--3.0-orange?style=flat-square)](LICENSE)
[![Website](https://img.shields.io/badge/Website-opendm-0ea5e9?style=flat-square)](https://nadermkhan.github.io/opendm/)

**Fast, native C++20 download manager for Windows (Win32) and Linux (GTK4).**  
Zero ads. Zero telemetry. Open source under GPL-3.0.

[Screenshots](#screenshots) · [Features](#features) · [Install](#installation) · [Browser Extension](#browser-integration) · [CLI](#command-line-usage) · [Build](#building-from-source) · [Changelog](CHANGELOG.md)

</div>

---

## Screenshots

<table>
  <tr>
    <th width="50%">Windows (Native Win32)</th>
    <th width="50%">Linux (Native GTK4)</th>
  </tr>
  <tr>
    <td><img src="docs/screenshots/win32_main_window.png" alt="OpenDM Windows Main Window"></td>
    <td><img src="docs/screenshots/main_window.png" alt="OpenDM Linux Main Window"></td>
  </tr>
</table>

<details>
<summary>More screenshots (dialogs & stream selector)</summary>

<br>

<table>
  <tr>
    <th width="50%">Windows</th>
    <th width="50%">Linux</th>
  </tr>
  <tr>
    <td><img src="docs/screenshots/win32_download_progress.png" alt="Windows Download Progress"></td>
    <td><img src="docs/screenshots/download_progress.png" alt="Linux Download Progress"></td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/win32_download_file_info.png" alt="Windows File Info Dialog"></td>
    <td><img src="docs/screenshots/download_file_info.png" alt="Linux File Info Dialog"></td>
  </tr>
  <tr>
    <td colspan="2" align="center"><img src="docs/screenshots/win32_youtube_options.png" alt="YouTube Stream Selector"></td>
  </tr>
</table>

</details>

---

## Features

- **Dynamic Multipart Downloads**: Splits active transfers into up to 32 concurrent connections with mid-flight re-segmentation, pause/resume, and weak-ETag/redirect fallback handling.
- **Streaming Video & Audio**:
  - YouTube adaptive video/audio extraction, playlist picker, and pure C++ ISOBMFF MP4 muxing (FFmpeg fallback for WebM/VP9/Opus).
  - Native HLS (`.m3u8`) parser and FFmpeg-backed HLS/DASH (`.m3u8`/`.mpd`) downloader with DRM/live detection.
  - Subtitle detection (`.vtt`/`.srt`).
- **Browser Integration**: Native Messaging host (`opendm-native-host`) for Chromium (Chrome, Brave, Edge, Vivaldi, Opera) and Firefox with header forwarding, manifest sniffing, and site scrapers for Meta (Facebook/Instagram/Threads), TikTok, Douyin, and Vimeo.
- **Downloads Management**: Category folders or single-folder save mode, editable file-type interception rules, speed limiter, batch `.ef2` import/export, remote ZIP preview, site grabber, queue scheduler, and system tray support.
- **Updates & Release Notes**: Built-in GitHub Releases update checker (ETag-cached, 24h throttled, SHA-256 display), offline **What's New** dialog powered by [CHANGELOG.md](CHANGELOG.md), and extension/host version mismatch warnings.

---

## Installation

Download pre-built packages from [**GitHub Releases**](https://github.com/nadermkhan/opendm/releases/latest):

| Platform | Package |
| --- | --- |
| Windows (x64) | `OpenDM-Windows-x64.zip` (portable Win32 build) |
| Linux (Debian / Ubuntu) | `OpenDM-Linux-amd64.deb` |
| Linux (Portable x86_64) | `OpenDM-Linux-x86_64.tar.gz` |
| Firefox Extension | [Firefox Add-ons (AMO)](https://addons.mozilla.org/en-US/firefox/addon/opendm-integration-module/) or `opendm_extension.xpi` |
| Chromium Extension | `opendm-extension-chromium.zip` |

Verify downloads against the `SHA256SUMS.txt` attached to each release.

---

## Browser Integration

1. **Register the native host**
   - **Windows**: Launch `opendm.exe` once (or use **Options → Register Browser Extension Host** / `opendm.exe --register-native-host` / `scripts/install_native_host.ps1`).
   - **Linux**: Run `./install_desktop.sh` or `./install_native_host.sh` (registers Chrome, Chromium, Brave, Edge, Vivaldi, Opera, Firefox, and LibreWolf).
2. **Install the extension**
   - **Firefox**: Install from [Firefox Add-ons](https://addons.mozilla.org/en-US/firefox/addon/opendm-integration-module/), or load `dist/extension/firefox/manifest.json` via `about:debugging`.
   - **Chromium**: Build locally (`node extension/scripts/build.mjs`), open `chrome://extensions`, enable **Developer mode**, and load `dist/extension/chromium/`.

---

## Command Line Usage

```bash
# Download with 16 connections
opendm -d https://example.com/file.iso -p ~/Downloads -c 16

# Add to queue without starting, or limit speed (KB/s)
opendm -a -d https://example.com/file.iso -p ~/Downloads
opendm -d https://example.com/file.iso -l 500

# YouTube quality / playlist download
opendm -d "https://www.youtube.com/watch?v=..." --quality 1080p
opendm -d "https://www.youtube.com/playlist?list=..." --playlist

# Import IDM batch file (.ef2) and start queue
opendm -i downloads.ef2 -s

# Silent / headless download
opendm -n -d https://example.com/archive.zip -p /tmp

# Version and update check (exit 0 = up to date, 10 = update available, 1 = error)
opendm --version
opendm --check-update
```

---

## Building from Source

### Linux (GTK4)

Install dependencies:
- **Debian / Ubuntu**: `sudo apt-get install -y cmake ninja-build g++ pkg-config libgtk-4-dev libcurl4-openssl-dev zlib1g-dev libssl-dev nlohmann-json3-dev`
- **Fedora / RHEL**: `sudo dnf install cmake ninja-build gcc-c++ gtk4-devel libcurl-devel zlib-devel openssl-devel json-devel`
- **Arch Linux**: `sudo pacman -S cmake ninja gcc gtk4 curl zlib openssl nlohmann-json`

Build, test, and install desktop integration:
```bash
git clone https://github.com/nadermkhan/opendm.git
cd opendm
cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure -E YouTubeEngineTest
./install_desktop.sh
```

### Windows (MSYS2 UCRT64)

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-toolchain mingw-w64-ucrt-x86_64-cmake \
    mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-curl \
    mingw-w64-ucrt-x86_64-zlib mingw-w64-ucrt-x86_64-nlohmann-json
cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure -E YouTubeEngineTest
```

### Browser Extension

```bash
node extension/scripts/build.mjs
node --test tests/test_extension_suite.mjs
node tests/test_extension_universal_panel.js
```

---

## Versioning & Releases

All version numbers are tracked in [VERSION](VERSION) and synced across CMake, Win32 resources, the extension manifest, `.deb`/AppStream metadata, and [docs/index.html](docs/index.html).

```bash
node scripts/bump_version.mjs --check     # Verify everything matches VERSION
node scripts/bump_version.mjs 1.2.0       # Bump VERSION and all synced files
```

GitHub Releases are published automatically by [release.yml](.github/workflows/release.yml) when a `v*` tag is pushed (or via `workflow_dispatch`), pulling release notes from [CHANGELOG.md](CHANGELOG.md).

---

## Project Structure

```text
opendm/
├── src/
│   ├── core/        # Download engine, queues, HLS/DASH/YouTube parsers, muxer, updater
│   ├── ipc/         # Named Pipe / Unix Socket server & Native Messaging host
│   ├── cli/         # CLI switch parser
│   ├── ui/          # Linux GTK4 interface
│   ├── ui_win32/    # Windows Win32 interface & resources
│   └── main.cpp     # Entry point
├── extension/       # MV3 WebExtension source & packager (Chromium / Firefox)
├── data/            # Icons, Win32 manifest, desktop & AppStream metadata
├── scripts/         # Version bump, packaging, and native host helpers
├── tests/           # CTest C++ suites & Node extension tests
├── VERSION          # Single source of truth for version
└── CHANGELOG.md     # Release notes (bundled for offline What's New)
```

---

## License & Credits

- Created by **Nader Mahbub Khan** ([@nadermkhan](https://github.com/nadermkhan) · `muhammadnadermahbubkhan@gmail.com`).
- Licensed under [GPL-3.0](LICENSE). Redistributions and forks must retain [NOTICE](NOTICE) and credit the creator (GPL-3.0 Section 7).
- Independent clean-room implementation; not affiliated with or endorsed by Tonec Inc. *Internet Download Manager (IDM)* is a registered trademark of Tonec Inc.
