// Stand-in for yt-dlp.exe used by the offline tests (see test_cleanup_safety.cpp and
// test_progress_passthrough.cpp).
// It never touches the network: for a given scenario it prints the same lines yt-dlp prints,
// creates the files those lines announce in the output directory, and then either exits or
// sleeps until the test cancels it.
//
// Usage: fake_ytdlp.exe <scenario> <output-dir> [ready-marker-file] [outside-file-to-report] [-o <template>]
//   cancel-single            report Song.mp4 + thumbnail lines and create their temp files, then sleep
//   cancel-brackets          same with a "[1080p]" file name (glob metacharacters), then sleep
//   finish-single            download Song.mp4 + thumbnail files and leave the images behind, exit 0
//   cancel-playlist          finish item 1, start item 2, then sleep
//   cancel-extract           report source already downloaded, start ExtractAudio, then sleep
//   exact-preexisting        report exact target already downloaded (for pre-existing -o test), then sleep
//   exact-new                create .part for a new exact -o target, then sleep
//   cancel-separate-streams  complete .f133.mp4, partial .f140.m4a + thumbnail, then sleep
//   cancel-cyrillic          Cyrillic filename .part + frag + thumbnail, then sleep
//   cancel-combining-accent  NFD combining-accent filename ("Cafe\u0301") .part + frag + thumbnail, sleep
//   cancel-mixed-path        report Destination with uppercased dir and backslashes, then sleep
//   already-downloaded-embed report existing file already downloaded, then embed thumbnail/metadata, sleep
//   finish-preexisting-image report existing file already downloaded and existing thumbnail path, exit 0
//   error-after-thumbnail    write/convert thumbnail, start .f134.mp4, emit 403 error on stderr, exit 1
//   error-merge-failed       complete .f134/.f140, start Merger with temp files, emit error, exit 1
//   error-embed-failed       complete merged .mp4, delete .fNNN, start EmbedThumbnail, emit error, exit 1
//   error-thumbnail-mode     write _preview.webp in thumbnail mode, emit conversion error, exit 1
//   progress-sequence        print kProgressSequenceLines with {DIR} substituted, exit 0

#include <windows.h>
#include <shellapi.h>
#include <cwctype>
#include <string>
#include <vector>
#include "progress_sequence_lines.h"

namespace {

std::string toUtf8(const std::wstring &wide) {
    if (wide.empty()) {
        return {};
    }
    int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                   nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
}

// Writes UTF-8 directly to the stdout pipe, independent of the console code page
void emitLine(const std::string &line) {
    const std::string out = line + "\n";
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), out.data(), static_cast<DWORD>(out.size()), &written, nullptr);
}

// Writes UTF-8 directly to the stderr pipe, independent of the console code page
void emitErrLine(const std::string &line) {
    const std::string out = line + "\n";
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), out.data(), static_cast<DWORD>(out.size()), &written, nullptr);
}

std::wstring joinPath(const std::wstring &dir, const wchar_t *name) {
    if (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        return dir + name;
    }
    return dir + L"\\" + name;
}

std::string pathArg(const std::wstring &dir, const wchar_t *name) {
    return toUtf8(joinPath(dir, name));
}

void createFile(const std::wstring &path, const char *content) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(h, content, static_cast<DWORD>(std::char_traits<char>::length(content)), &written, nullptr);
    CloseHandle(h);
}

void removeFile(const std::wstring &path) {
    DeleteFileW(path.c_str());
}

void reportDownload(const std::wstring &dir, const wchar_t *name) {
    emitLine("[download] Destination: " + pathArg(dir, name));
}

void writeReadyMarker(const std::wstring &markerPath) {
    if (!markerPath.empty()) {
        createFile(markerPath, "ready");
    }
}

std::string replaceAll(std::string text, const std::string &from, const std::string &to) {
    size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
    return text;
}

[[noreturn]] void sleepForever() {
    for (;;) {
        Sleep(60000);
    }
}

int runScenario(const std::wstring &scenario, const std::wstring &dir,
                const std::wstring &marker, const std::wstring &outsideFile) {
    if (scenario == L"cancel-single") {
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Song.webp"));
        createFile(joinPath(dir, L"Song.webp"), "webp thumb");
        emitLine("[ThumbnailsConvertor] Converting thumbnail \"" + pathArg(dir, L"Song.webp") + "\" to jpg");
        createFile(joinPath(dir, L"Song.jpg"), "jpg thumb");
        reportDownload(dir, L"Song.mp4");
        createFile(joinPath(dir, L"Song.mp4.part"), "partial media bytes");
        createFile(joinPath(dir, L"Song.mp4.ytdl"), "{}");
        emitLine("[download]  10.0% of  ~ 150.00MiB at  5.00MiB/s ETA 00:27");
        emitLine("[download] Downloading fragment 3 of 45");
        createFile(joinPath(dir, L"Song.mp4.part-Frag3"), "fragment bytes");
        createFile(joinPath(dir, L"Song.temp.mp4"), "post-processor temp bytes");
        if (!outsideFile.empty()) {
            // A line pointing outside the output directory must be ignored by cleanup
            emitLine("[download] Destination: " + toUtf8(outsideFile));
        }
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"cancel-brackets") {
        reportDownload(dir, L"Clip [1080p].mp4");
        createFile(joinPath(dir, L"Clip [1080p].mp4.part"), "partial");
        createFile(joinPath(dir, L"Clip [1080p].mp4.part-Frag7"), "fragment");
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"finish-single") {
        reportDownload(dir, L"Song.mp4");
        createFile(joinPath(dir, L"Song.mp4.part"), "partial");
        emitLine("[download]  50.0% of  150.00MiB at  5.00MiB/s ETA 00:15");
        emitLine("[download] 100% of  150.00MiB in 00:30");
        removeFile(joinPath(dir, L"Song.mp4.part"));
        createFile(joinPath(dir, L"Song.mp4"), "final media bytes");
        emitLine("[Merger] Merging formats into \"" + pathArg(dir, L"Song.mp4") + "\"");
        // Real yt-dlp announces thumbnail writes via "[info] Writing video thumbnail N to: ..."
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Song.webp"));
        createFile(joinPath(dir, L"Song.webp"), "webp cover");
        emitLine("[ThumbnailsConvertor] Converting thumbnail \"" + pathArg(dir, L"Song.webp") + "\" to jpg");
        createFile(joinPath(dir, L"Song.jpg"), "jpg cover");
        emitLine("[EmbedThumbnail] ffmpeg: Adding thumbnail to \"" + pathArg(dir, L"Song.mp4") + "\"");
        return 0;
    }

    if (scenario == L"cancel-playlist") {
        emitLine("[download] Downloading item 1 of 3");
        reportDownload(dir, L"Item 1 [1080p].mp4");
        createFile(joinPath(dir, L"Item 1 [1080p].mp4.part"), "partial");
        emitLine("[download] 100% of  10.00MiB in 00:02");
        removeFile(joinPath(dir, L"Item 1 [1080p].mp4.part"));
        createFile(joinPath(dir, L"Item 1 [1080p].mp4"), "completed item 1");

        emitLine("[download] Downloading item 2 of 3");
        reportDownload(dir, L"Item 2 [1080p].mp4");
        createFile(joinPath(dir, L"Item 2 [1080p].mp4.part"), "partial item 2");
        createFile(joinPath(dir, L"Item 2 [1080p].mp4.ytdl"), "{}");
        createFile(joinPath(dir, L"Item 2 [1080p].mp4.part-Frag2"), "fragment");
        emitLine("[download]  15.0% of  ~ 20.00MiB at  2.00MiB/s ETA 00:08");
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"cancel-extract") {
        // Source already existed before this session: yt-dlp does not print a Destination line for it
        emitLine("[download] " + pathArg(dir, L"OldName.mp4") + " has already been downloaded");
        emitLine("[ExtractAudio] Destination: " + pathArg(dir, L"OldName.mp3"));
        createFile(joinPath(dir, L"OldName.mp3"), "partial mp3");
        createFile(joinPath(dir, L"OldName.temp.mp3"), "temp mp3");
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"exact-preexisting") {
        emitLine("[download] " + pathArg(dir, L"CustomExact.mp4") + " has already been downloaded");
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"exact-new") {
        createFile(joinPath(dir, L"CustomNew.mp4.part"), "partial exact target");
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"cancel-separate-streams") {
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Song.webp"));
        createFile(joinPath(dir, L"Song.webp"), "webp thumb");
        emitLine("[ThumbnailsConvertor] Converting thumbnail \"" + pathArg(dir, L"Song.webp") + "\" to jpg");
        createFile(joinPath(dir, L"Song.jpg"), "jpg thumb");
        reportDownload(dir, L"Clip [240p].f133.mp4");
        createFile(joinPath(dir, L"Clip [240p].f133.mp4"), "complete video stream");
        emitLine("[download] 100% of    1.00MiB in 00:00:01 at 1.00MiB/s");
        reportDownload(dir, L"Clip [240p].f140.m4a");
        createFile(joinPath(dir, L"Clip [240p].f140.m4a.part"), "partial audio stream");
        createFile(joinPath(dir, L"Clip [240p].f140.m4a.ytdl"), "{}");
        emitLine("[download]  20.0% of  300.00KiB at   50.00KiB/s ETA 00:05");
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"cancel-cyrillic") {
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Тест кириллица [360p].webp"));
        createFile(joinPath(dir, L"Тест кириллица [360p].webp"), "cyrillic webp");
        reportDownload(dir, L"Тест кириллица [360p].mp4");
        createFile(joinPath(dir, L"Тест кириллица [360p].mp4.part"), "cyrillic partial");
        createFile(joinPath(dir, L"Тест кириллица [360p].mp4.part-Frag1"), "cyrillic frag");
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"cancel-combining-accent") {
        const std::wstring base = L"Cafe\u0301 Song [360p]";
        const std::wstring webp = base + L".webp";
        const std::wstring mp4 = base + L".mp4";
        const std::wstring part = mp4 + L".part";
        const std::wstring frag = mp4 + L".part-Frag1";
        emitLine("[info] Writing video thumbnail 45 to: " + pathArg(dir, webp.c_str()));
        createFile(joinPath(dir, webp.c_str()), "accent webp");
        reportDownload(dir, mp4.c_str());
        createFile(joinPath(dir, part.c_str()), "accent partial");
        createFile(joinPath(dir, frag.c_str()), "accent frag");
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"cancel-mixed-path") {
        std::wstring upperDir = dir;
        for (wchar_t &ch : upperDir) {
            if (ch == L'/') {
                ch = L'\\';
            } else {
                ch = static_cast<wchar_t>(std::towupper(ch));
            }
        }
        while (!upperDir.empty() && upperDir.back() == L'\\') {
            upperDir.pop_back();
        }
        emitLine("[download] Destination: " + toUtf8(upperDir + L"\\Mixed Case.mp4"));
        createFile(joinPath(dir, L"Mixed Case.mp4.part"), "mixed case partial");
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"already-downloaded-embed") {
        emitLine("[download] " + pathArg(dir, L"Old Video.mp4") + " has already been downloaded");
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Old Video.webp"));
        createFile(joinPath(dir, L"Old Video.webp"), "webp thumb");
        emitLine("[ThumbnailsConvertor] Converting thumbnail \"" + pathArg(dir, L"Old Video.webp") + "\" to jpg");
        createFile(joinPath(dir, L"Old Video.jpg"), "jpg thumb");
        emitLine("[EmbedThumbnail] ffmpeg: Adding thumbnail to \"" + pathArg(dir, L"Old Video.mp4") + "\"");
        createFile(joinPath(dir, L"Old Video.temp.mp4"), "temp during embed");
        emitLine("[Metadata] Adding metadata to \"" + pathArg(dir, L"Old Video.mp4") + "\"");
        emitLine("FAKE_YTDLP: READY");
        writeReadyMarker(marker);
        sleepForever();
    }

    if (scenario == L"finish-preexisting-image") {
        emitLine("[download] " + pathArg(dir, L"Old Video.mp4") + " has already been downloaded");
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Old Video.jpg"));
        return 0;
    }

    if (scenario == L"error-after-thumbnail") {
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Song.webp"));
        createFile(joinPath(dir, L"Song.webp"), "webp thumb");
        emitLine("[ThumbnailsConvertor] Converting thumbnail \"" + pathArg(dir, L"Song.webp") + "\" to jpg");
        createFile(joinPath(dir, L"Song.jpg"), "jpg thumb");
        reportDownload(dir, L"Song [360p].f134.mp4");
        createFile(joinPath(dir, L"Song [360p].f134.mp4.part"), "partial before 403");
        createFile(joinPath(dir, L"Song [360p].f134.mp4.ytdl"), "{}");
        createFile(joinPath(dir, L"Song [360p].f134.mp4.part-Frag1"), "fragment before 403");
        emitErrLine("ERROR: [youtube] abc: unable to download video data: HTTP Error 403: Forbidden");
        return 1;
    }

    if (scenario == L"error-merge-failed") {
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Song.webp"));
        createFile(joinPath(dir, L"Song.webp"), "webp thumb");
        emitLine("[ThumbnailsConvertor] Converting thumbnail \"" + pathArg(dir, L"Song.webp") + "\" to jpg");
        createFile(joinPath(dir, L"Song.jpg"), "jpg thumb");
        reportDownload(dir, L"Song [360p].f134.mp4");
        createFile(joinPath(dir, L"Song [360p].f134.mp4"), "complete video stream");
        reportDownload(dir, L"Song [360p].f140.m4a");
        createFile(joinPath(dir, L"Song [360p].f140.m4a"), "complete audio stream");
        emitLine("[Merger] Merging formats into \"" + pathArg(dir, L"Song [360p].mp4") + "\"");
        createFile(joinPath(dir, L"Song [360p].temp.mp4"), "partial merge output");
        createFile(joinPath(dir, L"Song [360p].keyframes.temp.mp4"), "keyframes temp output");
        emitErrLine("ERROR: Postprocessing: Conversion failed!");
        return 1;
    }

    if (scenario == L"error-embed-failed") {
        reportDownload(dir, L"Song [360p].f134.mp4");
        createFile(joinPath(dir, L"Song [360p].f134.mp4"), "complete video stream");
        reportDownload(dir, L"Song [360p].f140.m4a");
        createFile(joinPath(dir, L"Song [360p].f140.m4a"), "complete audio stream");
        emitLine("[Merger] Merging formats into \"" + pathArg(dir, L"Song [360p].mp4") + "\"");
        createFile(joinPath(dir, L"Song [360p].mp4"), "complete merged mp4");
        removeFile(joinPath(dir, L"Song [360p].f134.mp4"));
        removeFile(joinPath(dir, L"Song [360p].f140.m4a"));
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Song.webp"));
        createFile(joinPath(dir, L"Song.webp"), "webp thumb");
        emitLine("[ThumbnailsConvertor] Converting thumbnail \"" + pathArg(dir, L"Song.webp") + "\" to jpg");
        createFile(joinPath(dir, L"Song.jpg"), "jpg thumb");
        emitLine("[EmbedThumbnail] ffmpeg: Adding thumbnail to \"" + pathArg(dir, L"Song [360p].mp4") + "\"");
        createFile(joinPath(dir, L"Song [360p].temp.mp4"), "temp during failed embed");
        emitErrLine("ERROR: Postprocessing: Error opening output files: Invalid argument");
        return 1;
    }

    if (scenario == L"error-thumbnail-mode") {
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Song_preview.webp"));
        createFile(joinPath(dir, L"Song_preview.webp"), "preview webp");
        emitErrLine("ERROR: Postprocessing: Thumbnail conversion failed!");
        return 1;
    }

    if (scenario == L"progress-sequence") {
        const std::string dirUtf8 = toUtf8(dir);
        for (const char *rawLine : kProgressSequenceLines) {
            emitLine(replaceAll(std::string(rawLine), "{DIR}", dirUtf8));
        }
        return 0;
    }

    if (scenario == L"js-runtime-warning-twice") {
        emitLine("[youtube] Extracting URL: https://www.youtube.com/watch?v=jNQXAC9IVRw");
        emitLine("WARNING: [youtube] No supported JavaScript runtime could be found. Only deno is enabled by default.");
        emitLine("WARNING: [youtube] No supported JavaScript runtime could be found. Only deno is enabled by default.");
        emitLine("ERROR: unable to download video data: HTTP Error 403: Forbidden");
        return 1;
    }

    if (scenario == L"youtube-403-no-warning") {
        emitLine("[youtube] Extracting URL: https://www.youtube.com/watch?v=jNQXAC9IVRw");
        emitLine("[youtube] jNQXAC9IVRw: Downloading webpage");
        emitLine("ERROR: unable to download video data: HTTP Error 403: Forbidden");
        return 1;
    }

    emitLine("unknown scenario");
    return 2;
}

} // namespace

int main() {
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        return 2;
    }

    // Stop collecting positional arguments at the first CLI flag ("-o", "--skip-download", etc.)
    // so flags passed to exercise ProcessRunner options are never misinterpreted as a ready-marker path.
    std::vector<std::wstring> positional;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg(argv[i]);
        if (!arg.empty() && arg[0] == L'-') {
            break;
        }
        positional.emplace_back(arg);
    }
    LocalFree(argv);

    if (positional.size() < 2) {
        emitLine("usage: fake_ytdlp.exe <scenario> <output-dir> [ready-marker] [outside-file] [-o <template>]");
        return 2;
    }

    const std::wstring scenario = positional[0];
    const std::wstring dir = positional[1];
    const std::wstring marker = (positional.size() >= 3) ? positional[2] : L"";
    const std::wstring outsideFile = (positional.size() >= 4) ? positional[3] : L"";

    return runScenario(scenario, dir, marker, outsideFile);
}
