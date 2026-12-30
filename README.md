<div align="center">

**[English](README.md)** · **[Русский](README.ru.md)**

---

# Universal Media Loader

A fast, native Windows desktop app for downloading video, audio, and thumbnails from YouTube, Twitch, TikTok, and other yt-dlp-supported sites.

</div>

**Universal Media Loader** is a native C++17 / Qt 6 media downloader built on top of **yt-dlp**, **FFmpeg / FFprobe**, and **QuickJS-NG**. It is distributed as a portable Windows x64 ZIP archive — no installer required.

## System Requirements

- **Windows 10 (version 1809 or newer) or Windows 11 — 64-bit (x64)**

## Download & Portable Layout

Download **UniversalMediaLoader-v2.0.2-win64.zip**, extract the **entire** folder anywhere, and run **UniversalMediaLoader.exe**:

[**Download UniversalMediaLoader-v2.0.2-win64.zip**](https://github.com/By183/UniversalMediaLoader/releases/latest/download/UniversalMediaLoader-v2.0.2-win64.zip)

Contents of the extracted portable folder:
- `UniversalMediaLoader.exe` — main GUI application (MIT)
- `yt-dlp.exe` — standalone yt-dlp engine (upgradable in-app from upstream GitHub Releases)
- `tools/ffmpeg.exe` & `tools/ffprobe.exe` — FFmpeg/FFprobe binaries for merging, MP3 conversion, trimming, and output verification
- `tools/qjs.exe` — bundled QuickJS-NG runtime for YouTube extraction without installing Node.js or Deno
- Qt 6.8.3 runtime DLLs, `platforms/`, `imageformats/` (including JPEG & WebP plugins), `styles/`, `tls/`, `translations/`, and VC++ x64 CRT DLLs
- `licenses/` — verbatim third-party licenses and notices (`THIRD-PARTY-NOTICES.txt`)

> **Upgrading from v2.0.1:** FFmpeg/FFprobe are no longer embedded inside `UniversalMediaLoader.exe` and are no longer extracted into `%APPDATA%\UniversalMediaLoader\bin`. Keep the `tools/` folder next to `UniversalMediaLoader.exe`; any leftover `%APPDATA%\UniversalMediaLoader\bin` folder from v2.0.1 is no longer needed and can be safely removed.

## Features

- **Quality cap with vertical-video support:** Max / 1080p / 720p / 480p / 360p (defaults to 1080p and saves your selection; resolution cap applies to the shorter side so vertical 1080×1920 videos match 1080p while landscape never exceeds the selected cap)
- **User file safety & per-job staging:** Each download runs inside a hidden per-job staging directory (`.uml_<hash>`) inside the output folder. Only finished outputs are moved out and existing user files are never overwritten (conflicts get ` (1)`, ` (2)`, ...). Cancelling removes only that job's staging folder while preserving already-completed playlist items; errors keep staging so retrying the same job resumes cleanly
- **Audio (MP3) & Thumbnail modes:** MP3 extraction with embedded cover art, plus standalone thumbnail/preview download
- **Time-range cropping:** Supports minutes (`5`, `1.5`, `1,5`), `MM:SS` (including `>= 60` minutes such as `90:00`), and `HH:MM:SS`, with async `ffprobe` verification and automatic 2-step fallback for direct MP4 URLs without HTTP Range support
- **Full-tree pause / resume & non-blocking cancel:** Suspends/resumes the entire download process tree (`yt-dlp` + `ffmpeg`) via Win32 Job Objects; cancelling never freezes the UI
- **Self-updating engine:** Verifies official upstream `SHA2-256SUMS` before replacing `yt-dlp.exe`, skips downloads when already up to date, checks `--version` asynchronously, and auto-recovers from `.bak` after interrupted updates
- **Playlists, Unicode/Cyrillic filenames, custom output names, and Dark/Light themes**

## Building from Source (Windows x64)

### Prerequisites

- Visual Studio 2022 (MSVC x64 C++17 toolchain)
- [CMake](https://cmake.org/) 3.16+
- [Qt 6.8.3](https://www.qt.io/download-qt-installer) (`win64_msvc2022_64`, including the **`qtimageformats`** module for `qjpeg.dll` / `qwebp.dll`)
- External runtime tools for running the built app: `yt-dlp.exe` next to `UniversalMediaLoader.exe`, plus `ffmpeg.exe`, `ffprobe.exe`, and `qjs.exe` under `tools/` next to `UniversalMediaLoader.exe` (or `ffmpeg.exe`/`ffprobe.exe` in `ffmpeg/` or `PATH`)

### Configure & Build

By default, `UML_EMBED_FFMPEG=OFF` (FFmpeg/FFprobe are loaded from `tools/` rather than embedded in the `.exe`):

```powershell
cmake -S . -B build -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/msvc2022_64 -DBUILD_TESTS=ON -DBUILD_NETWORK_TESTS=OFF -DUML_EMBED_FFMPEG=OFF
cmake --build build --config Release --parallel
```

## Running Tests

Run the deterministic offline test suite (isolate config/tools to temp directories):

```powershell
$env:UML_CONFIG_PATH = "$env:TEMP\uml_test_config.json"
$env:UML_TOOLS_DIR   = "$env:TEMP\uml_test_tools"
ctest --test-dir build -C Release --output-on-failure
```

## Packaging a Release

To build a verified portable folder and ZIP archive (`UniversalMediaLoader-v2.0.2-win64.zip`):

1. Place pinned `ffmpeg.exe` and `ffprobe.exe` (`7.1-essentials_build-www.gyan.dev`) under `ffmpeg/` (or pass `-FfmpegDir`).
2. Run the packager (verifies pinned SHA-256 checksums for FFmpeg, FFprobe, `yt-dlp.exe`, and `qjs.exe`, runs CTest, verifies clean-PATH plugins/layout and PE import closure):

```powershell
powershell -ExecutionPolicy Bypass -File scripts/package_release.ps1 -QtDir C:\Qt\6.8.3\msvc2022_64 -OutputDir out\release
```

3. Before publishing any public release, complete every item in [RELEASE_CHECKLIST.md](RELEASE_CHECKLIST.md) (GPLv3/LGPLv3 Corresponding Source attachments and third-party license notices).

## Licenses & Credits

Universal Media Loader is licensed under the [MIT License](LICENSE). Third-party components (`yt-dlp`, `FFmpeg`, `Qt 6`, `QuickJS-NG`) and their verbatim licenses are documented in [licenses/THIRD-PARTY-NOTICES.txt](licenses/THIRD-PARTY-NOTICES.txt).
