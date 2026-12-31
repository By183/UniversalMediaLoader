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
- [x] Downloaded and verified `ffmpeg-7.1.tar.xz` (`11,011,364` B, SHA-256 `40973d44970dbc83ef302b0609f2e74982be2d85916dd2ee7472d30678a7abe6`) locally in `D:\UML_release_v2.0.2\corresponding_source\ffmpeg\ffmpeg-7.1.tar.xz` (upstream: https://ffmpeg.org/releases/ffmpeg-7.1.tar.xz).
- [x] Extracted verbatim `gyan-ffmpeg-7.1-LICENSE` (`35,147` B) and `gyan-ffmpeg-7.1-README.txt` (`40,515` B) from official `ffmpeg-7.1-essentials_build.zip` into `D:\UML_release_v2.0.2\corresponding_source\ffmpeg\` (verified bundled `ffmpeg.exe`/`ffprobe.exe` SHA-256 match pinned hashes).
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Copy `gyan-ffmpeg-7.1-LICENSE` and `gyan-ffmpeg-7.1-README.txt` into repo `licenses/` and rebuild `UniversalMediaLoader-v2.0.2-win64.zip` before publishing (currently staged only in `D:\UML_release_v2.0.2\corresponding_source\ffmpeg\`, keeping the ZIP matched to commit `eb3b29f`).
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Attach `ffmpeg-7.1.tar.xz` to the **same GitHub Release** (GPLv3 §6(d)).
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Verify and attach the complete **Corresponding Source** archives, patches, and build scripts for **all statically linked libraries** compiled into Gyan's `7.1-essentials_build` (upstream tag: https://github.com/GyanD/codexffmpeg/releases/tag/7.1). `gyan-ffmpeg-7.1-README.txt` now provides exact versions/commits for 35 libraries (incl. `x264 v0.164.3192`, `x265 4.0-6-ga009ec077`, `xvid v1.3.7`, `vidstab v1.1.1-13-g8dff7ad`, `rubberband v1.8.1`, `lame 3.100`, `libopencore-amrnb/wb 0.1.6`, `vo-amrwbenc 0.1.3`, `libwebp v1.4.0-97-g220ee529`, `vpx v1.14.1-371-g32de9c2be`, `aom v3.10.0-110-g3817481261`, `libass 0.17.3-32-g5298859`, `freetype VER-2-13-3`, `fribidi v1.0.16`, `harfbuzz 10.0.1-1-gc7ef6a2e`, `vmaf v3.0.0-95-gd95b69e0`, `zimg release-3.0.5-150-g7143181`, `srt v1.5.4-rc.0-11-ga7b3711`, `libssh 0.11.1`, `zeromq 4.3.5`, `SDL prerelease-2.29.2-377-g1edaad172`, `libgme 0.6.3`, `libopenmpt-0.6.19-9-g1a29ac622`, `opus v1.5.2-21-gff6dea5e`, `speex Speex-1.2.1-28-g1de1260`, `vorbis v1.3.7-10-g84c02369`, `libtheora 1.1.1`, `gsm 1.0.22`, `AMF v1.4.34-6-g3db6164`, `AviSynthPlus v3.7.3-75-gc6649361`, `ffnvcodec n12.2.72.0-1-g9934f17`, `oneVPL 2.13`, `VAAPI 2.23.0.`), but does **not** list exact versions for `gnutls`, `gmp`, `libxml2`, `libfontconfig`, `iconv`, `libopenjpeg`, `bzlib`, `lzma`, `zlib`, and the source tarballs/build scripts are not yet collected or attached.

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
- [x] Downloaded and verified locally in `D:\UML_release_v2.0.2\corresponding_source\yt-dlp\`:
  - `yt-dlp.tar.gz` (`6,048,678` B, SHA-256 `8376e3b29d340851a8e17fe1d061dc78c9e9ff137f0e3bc21581105039acec25`, matches official `SHA2-256SUMS`)
  - `SHA2-256SUMS` (`1,595` B) and `uv.lock` (`278,127` B) from tag `2026.12.12`
  - `mutagen-1.48.1.tar.gz` (`1,276,978` B, GPL-2.0-or-later, SHA-256 `8f95637ab9f6f305cec6bd1294e197debe207998e3e068596563c74f86b0a173`, matches `uv.lock`)
  - `certifi-2026.11.20.tar.gz` (`128,901` B, MPL-2.0, SHA-256 `af1cb240a8133f105aa52684a3a3258339d7f2fd0bd4e2812698ff5cf5588c4e`, matches `uv.lock`)
  - Inspected `yt-dlp.exe` PyInstaller TOC (119 DLL/PYD entries): `GNU Readline`, `libidn2`, `libunistring`, `libintl`, `libstdc++`, and `libgcc` are **not** bundled as DLL/PYD in Windows `yt-dlp.exe` (they appear in `THIRD_PARTY_LICENSES.txt` because upstream aggregates all platforms; Windows uses MSVC `VCRUNTIME140.dll`/`ucrtbase.dll` and CPython `3.14`).
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Attach `yt-dlp.tar.gz`, `uv.lock`, `SHA2-256SUMS`, `mutagen-1.48.1.tar.gz`, and `certifi-2026.11.20.tar.gz` to the **same GitHub Release**, and verify whether `pyinstaller-6.22.3.tar.gz` / CPython `3.14` / `curl_cffi` (`0.17.0`) `libcurl-impersonate` build sources also need to be attached.

---

## 4. Qt `6.8.3` (`win64_msvc2022_64`, `qtbase` + `qtsvg` + `qtimageformats`) — LGPL-3.0-only & 3rd-Party Notices

- [x] Dynamic linking verified (`Qt6*.dll` and `imageformats/*.dll` replaceable by user).
- [x] Verbatim `licenses/LICENSE-Qt-LGPLv3.txt` and `licenses/LICENSE-FFmpeg-GPLv3.txt` included in `licenses/`.
- [x] `licenses/NOTICE-Qt.txt` updated with Qt `6.8.3` modules, `qtimageformats` plugins (`qwebp.dll`, `qjpeg.dll`, `qtiff.dll`, etc.), `opengl32sw.dll`, and official Qt `6.8.3` source URLs.
- [x] Downloaded official verbatim third-party `qt_attribution.json` and license texts from `qt/qtbase` `v6.8.3`, `qt/qtimageformats` `v6.8.3`, `llvm/llvm-project` `llvmorg-3.6.2`, and `mesa/mesa` `mesa-11.2.2` into `D:\UML_release_v2.0.2\corresponding_source\qt-6.8.3\attributions\` (48 files covering **`libwebp 1.5.0`**, **`libjpeg-turbo 3.1.0`**, **`libtiff 4.7.0`**, **`Mesa 11.2.2` / `LLVM 3.6.2`** in `opengl32sw.dll`, `freetype 2.13.3`, `harfbuzz-ng 10.4.0`, `libpng`, `pcre2 10.45`, `zlib 1.3.1`, and other `qtbase` 3rdparty entries).
- [x] Downloaded and MD5-verified Qt `6.8.3` submodule source tarballs locally in `D:\UML_release_v2.0.2\corresponding_source\qt-6.8.3\` (verified against official `md5sums.txt`):
  - `qtbase-everywhere-src-6.8.3.tar.xz` (`48,426,536` B, MD5 `540e9665dbfd9a2cf98e6e4b4aa4bb98`, SHA-256 `56001b905601bb9023d399f3ba780d7fa940f3e4861e496a7c490331f49e0b80`)
  - `qtsvg-everywhere-src-6.8.3.tar.xz` (`2,009,072` B, MD5 `4748ec76af552d21f2bf2acce45b39af`, SHA-256 `35eb516460f00f264eb504baa253432384351cf23fb9980a5857190e8deef438`)
  - `qtimageformats-everywhere-src-6.8.3.tar.xz` (`2,035,140` B, MD5 `2f4c280e717cffaa3fc7ac06c1c3c316`, SHA-256 `049bfb99845e4801672aca07c3c4fc4c140f932a3a33faa899419579e33ef1c8`)
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Copy the verbatim Qt `6.8.3` third-party attribution/license files (incl. `libwebp`, `libjpeg-turbo`, `libtiff`, `Mesa 11.2.2`, `LLVM 3.6.2`) from `D:\UML_release_v2.0.2\corresponding_source\qt-6.8.3\attributions\` into repo `licenses/` and rebuild `UniversalMediaLoader-v2.0.2-win64.zip` before publishing.
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Attach the verified Qt `6.8.3` source tarballs (`qtbase`, `qtsvg`, `qtimageformats` from https://download.qt.io/archive/qt/6.8/6.8.3/submodules/) to the GitHub Release if required for LGPL-3.0 §4(d)(1) independent source availability.

---

## 5. QuickJS-NG (`tools/qjs.exe`, `v0.18.0`) & Release Integrity Gate

- [x] Verbatim MIT license included in `licenses/LICENSE-QuickJS-NG.txt`.
- [x] `scripts/package_release.ps1` enforces pinned tag & SHA-256 for `yt-dlp.exe`, `qjs.exe`, `ffmpeg.exe`, and `ffprobe.exe`, verifies `ffmpeg.exe -buildconf` (`libx264`, `libmp3lame`), verifies `UniversalMediaLoader.exe` `< 10 MB` (`UML_EMBED_FFMPEG=OFF`), runs clean-`PATH` + poisoned `UML_APP_DIR`/`UML_TOOLS_DIR` (`F-11`) verification, and verifies PE import closure (`dumpbin`).
- [ ] **[UNVERIFIED — BLOCKS RELEASE]** Do not publish the GitHub Release until every unchecked `[UNVERIFIED — BLOCKS RELEASE]` item above is completed and attached.
