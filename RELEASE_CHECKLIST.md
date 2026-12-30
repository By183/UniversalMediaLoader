# Release Compliance Checklist — Universal Media Loader v2.0.2

> **STATUS: PUBLIC RELEASE BLOCKED**  
> Publishing `UniversalMediaLoader-v2.0.2-win64.zip` publicly (e.g. on GitHub Releases) is **BLOCKED** until every `[UNVERIFIED — BLOCKS RELEASE]` item below is completed, verified, and attached to the same GitHub Release page (GPLv3 §6 / LGPLv3 §4).

---

## 1. Pinned Shipped Binaries (Verified Locally by `scripts/package_release.ps1`)

| File in Release `.zip` | Version | Pinned SHA-256 | License |
| --- | --- | --- | --- |
| `UniversalMediaLoader.exe` | `2.0.2` (`UML_EMBED_FFMPEG=OFF`, `< 10 MB`) | Built from commit | MIT |
| `tools/ffmpeg.exe` | `7.1-essentials_build-www.gyan.dev` | `2ce797a0f88d7f067180338fb227f7b1928ea727bd9a4d7a1d022f7c52af71a3` | GPL-3.0-or-later |
| `tools/ffprobe.exe` | `7.1-essentials_build-www.gyan.dev` | `436bf02524d50135ed9965b90d1e0ad7f26c5c236132613a2edb87ef8b6873d0` | GPL-3.0-or-later |
| `yt-dlp.exe` | `2026.12.12` | `4ecf269cf8d492df9a1e5c8b52658a2b531bb18cb7739045229707fa3d8c76b6` | The Unlicense + bundled GPL/LGPL/MPL/permissive (see `licenses/LICENSE-yt-dlp-third-party.txt`) |
| `tools/qjs.exe` | `v0.18.0` | `ff03398d74ea6e6bd3a8e58058f7003225abcac229d7d57775b7aaae812a49c7` | MIT |
| Qt 6 DLLs & plugins (`qtbase`, `qtsvg`, `qtimageformats`, `opengl32sw.dll`) | `6.8.3` (`win64_msvc2022_64`) | Deployed by `windeployqt` | LGPL-3.0-only + bundled 3rd-party libs |

---

## 2. FFmpeg & FFprobe (`7.1-essentials_build-www.gyan.dev`) — GPLv3 §6 Obligations

Moving `ffmpeg.exe` and `ffprobe.exe` out of `RT_RCDATA` into `tools/` establishes mere aggregation (GPLv3 §5), keeping `UniversalMediaLoader.exe` under MIT, but **distributing the FFmpeg binaries still triggers full GPLv3 §6 Corresponding Source obligations**.

Build configuration verified from `ffmpeg.exe -buildconf` (includes `--enable-gpl --enable-version3 --enable-static`, `--enable-libx264`, `--enable-libmp3lame` required by the trim fallback, plus `--enable-libx265`, `--enable-libxvid`, `--enable-libvidstab`, `--enable-librubberband`, `--enable-libopencore-amrnb`, `--enable-libopencore-amrwb`, `--enable-libvo-amrwbenc`, `--enable-gnutls`, `--enable-gmp`, `--enable-libwebp`, `--enable-libvpx`, `--enable-libaom`, `--enable-libopenjpeg`, `--enable-libass`, `--enable-libfreetype`, `--enable-libfribidi`, `--enable-libharfbuzz`, `--enable-libvmaf`, `--enable-libzimg`, `--enable-libsrt`, `--enable-libssh`, `--enable-libzmq`, `--enable-libxml2`, `--enable-fontconfig`, `--enable-iconv`, `--enable-sdl2`, `--enable-libgme`, `--enable-libopenmpt`, `--enable-libopus`, `--enable-libspeex`, `--enable-libvorbis`, `--enable-libtheora`, `--enable-libgsm`, `--enable-bzlib`, `--enable-lzma`, `--enable-zlib`).

- [x] Verbatim `licenses/LICENSE-FFmpeg-GPLv3.txt` included in release `.zip`.
- [x] Updated `licenses/NOTICE-FFmpeg.txt` with exact version, SHA-256, and verbatim `-buildconf`.
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Attach `ffmpeg-7.1.tar.xz` (FFmpeg `7.1`, commit `b08d7969c5`, upstream: https://ffmpeg.org/releases/ffmpeg-7.1.tar.xz) to the **same GitHub Release** (GPLv3 §6(d)).
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Verify and attach the complete **Corresponding Source** archive for Gyan's `7.1-essentials_build` (upstream tag: https://github.com/GyanD/codexffmpeg/releases/tag/7.1) covering the exact source versions, patches, and build scripts of **all statically linked libraries** compiled into `ffmpeg.exe` / `ffprobe.exe` (not only `ffmpeg-7.1.tar.xz`): `x264`, `x265`, `xvid`, `vid.stab`, `rubberband`, `mp3lame`, `gnutls`, `gmp`, `opencore-amr`, `vo-amrwbenc`, `libwebp`, `libvpx`, `libaom`, `openjpeg`, `libass`, `freetype`, `fribidi`, `harfbuzz`, `vmaf`, `zimg`, `srt`, `libssh`, `libzmq`, `libxml2`, `fontconfig`, `libiconv`, `sdl2`, `gme`, `openmpt`, `opus`, `speex`, `vorbis`, `theora`, `gsm`, `bzip2`, `xz`, `zlib`. (Could not be verified offline; local workspace only holds `ffmpeg.exe` and `ffprobe.exe`.)
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Obtain Gyan's verbatim `LICENSE` / `README.txt` attribution file from the official `ffmpeg-7.1-essentials_build.zip` release asset and include it verbatim in `licenses/` (not present locally offline).

---

## 3. Official `yt-dlp.exe` (`2026.12.12`) PyInstaller Bundle — GPL / LGPL / MPL Obligations

Inspection of `_internal/THIRD_PARTY_LICENSES.txt` (`249,743` B) inside the official `yt-dlp.exe` (`2026.12.12`) confirms it bundles copyleft components alongside `yt-dlp` (`The Unlicense`):
- **`mutagen`** — `GPL-2.0-or-later`
- **`GNU Readline`** — `GPL-3.0-or-later`
- **`libstdc++`, `libgcc`** — `GPL-3.0-with-GCC-exception`
- **`libidn2`, `libunistring`** — `LGPL-3.0-or-later`
- **`libintl`** — `LGPL-2.1-or-later`
- **`certifi`** — `MPL-2.0`
- Plus CPython `3.14` (`PSF-2.0`), OpenSSL 3 / BoringSSL (`Apache-2.0`), `curl_cffi` / `libcurl-impersonate` / `PyCryptodome` / `websockets` / `brotli` / `requests` / `urllib3` / `yt-dlp-ejs`, etc.

- [x] Verbatim `_internal/THIRD_PARTY_LICENSES.txt` extracted directly from `yt-dlp.exe` (`2026.12.12`) into `licenses/LICENSE-yt-dlp-third-party.txt` (and auto-extracted by `scripts/package_release.ps1`).
- [x] `licenses/LICENSE-yt-dlp.txt` and `licenses/THIRD-PARTY-NOTICES.txt` document both the bundled dependencies and the fact that the in-app updater downloads newer `yt-dlp.exe` binaries from upstream GitHub (`https://github.com/yt-dlp/yt-dlp/releases`).
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Attach `yt-dlp` `2026.12.12` source archive (https://github.com/yt-dlp/yt-dlp/releases/tag/2026.12.12) **plus** the exact Corresponding Source archives for the GPL/LGPL/MPL dependencies bundled inside `yt-dlp.exe` `2026.12.12` (`mutagen`, `GNU Readline`, `libidn2`, `libunistring`, `libintl`, `certifi`, and matching PyInstaller/Python build recipe) to the same GitHub Release. (Exact pure-Python package versions for `mutagen`/`certifi` inside `PYZ.pyz` could not be verified offline without upstream `yt-dlp` build lockfiles.)

---

## 4. Qt `6.8.3` (`win64_msvc2022_64`, `qtbase` + `qtsvg` + `qtimageformats`) — LGPL-3.0-only & 3rd-Party Notices

- [x] Dynamic linking verified (`Qt6*.dll` and `imageformats/*.dll` replaceable by user).
- [x] Verbatim `licenses/LICENSE-Qt-LGPLv3.txt` and `licenses/LICENSE-FFmpeg-GPLv3.txt` included in `licenses/`.
- [x] `licenses/NOTICE-Qt.txt` updated with Qt `6.8.3` modules, `qtimageformats` plugins (`qwebp.dll`, `qjpeg.dll`, `qtiff.dll`, etc.), `opengl32sw.dll`, and official Qt `6.8.3` source URLs.
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Obtain the official verbatim third-party attribution notices from Qt `6.8.3` (`https://download.qt.io/archive/qt/6.8/6.8.3/single/qt-everywhere-src-6.8.3.tar.xz`, specifically `qtbase` and `qtimageformats` `qt_attribution.json` / `LICENSE*` files) for libraries statically linked into Qt's prebuilt MSVC DLLs/plugins: **`libwebp`** (BSD-3-Clause, inside `qwebp.dll`), **`libjpeg-turbo`** (BSD-3-Clause / IJG / zlib, inside `qjpeg.dll`), **`libtiff`** (inside `qtiff.dll`), **Mesa 3D / LLVM** (inside `opengl32sw.dll`), `freetype`, `harfbuzz`, `libpng`, `pcre2`, `zlib` — and add those verbatim notices to `licenses/`. (Local `C:\Qt\6.8.3\msvc2022_64` installed by `aqtinstall` omits Qt's `Licenses/` and `qt_attribution.json` files, so they could not be copied verbatim offline.)
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Verify/mirror Qt `6.8.3` source archive (`qt-everywhere-src-6.8.3.tar.xz` or corresponding `qtbase`/`qtsvg`/`qtimageformats` tarballs from https://download.qt.io/archive/qt/6.8/6.8.3/submodules/) on the GitHub Release if required for LGPL-3.0 §4(d)(1) independent source availability.

---

## 5. QuickJS-NG (`tools/qjs.exe`, `v0.18.0`) & Release Integrity Gate

- [x] Verbatim MIT license included in `licenses/LICENSE-QuickJS-NG.txt`.
- [x] `scripts/package_release.ps1` enforces pinned tag & SHA-256 for `yt-dlp.exe`, `qjs.exe`, `ffmpeg.exe`, and `ffprobe.exe`, verifies `ffmpeg.exe -buildconf` (`libx264`, `libmp3lame`), verifies `UniversalMediaLoader.exe` `< 10 MB` (`UML_EMBED_FFMPEG=OFF`), runs clean-`PATH` + poisoned `UML_APP_DIR`/`UML_TOOLS_DIR` (`F-11`) verification, and verifies PE import closure (`dumpbin`).
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Do not publish the GitHub Release until every unchecked `[UNVERIFIED — BLOCKS RELEASE]` item above is completed and attached.
