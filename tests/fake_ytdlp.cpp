// Stand-in for yt-dlp.exe used by the offline tests (see test_cleanup_safety.cpp,
// test_h1_file_safety.cpp, and test_progress_passthrough.cpp).
// It never touches the network: parses -P, --print-to-file, --download-archive, and -o
// directly from argv (zero environment overrides), writes simulated files into the staging
// directory (-P), and records finished outputs to --print-to-file just like real yt-dlp.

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

void emitLine(const std::string &line) {
    const std::string out = line + "\n";
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), out.data(), static_cast<DWORD>(out.size()), &written, nullptr);
}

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

bool fileExists(const std::wstring &path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void createFile(const std::wstring &path, const char *content) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(h, content, static_cast<DWORD>(std::char_traits<char>::length(content)), &written, nullptr);
    CloseHandle(h);
}

void appendUtf8Line(const std::wstring &path, const std::string &line) {
    if (path.empty()) return;
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    const std::string payload = line + "\n";
    DWORD written = 0;
    WriteFile(h, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr);
    CloseHandle(h);
}

std::string readFileUtf8(const std::wstring &path) {
    if (path.empty()) return {};
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::string out;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) {
        out.append(buf, n);
    }
    CloseHandle(h);
    return out;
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

void waitForGateFile(const std::wstring &gatePath) {
    if (gatePath.empty()) return;
    for (int i = 0; i < 1500; ++i) {
        if (fileExists(gatePath)) {
            return;
        }
        Sleep(10);
    }
}

std::string jsonEscape(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else out += c;
    }
    return out;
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

bool spawnSelf(const std::wstring &argsTail) {
    wchar_t exePath[32768];
    const DWORD cap = static_cast<DWORD>(sizeof(exePath) / sizeof(exePath[0]));
    const DWORD len = GetModuleFileNameW(nullptr, exePath, cap);
    if (len == 0 || len >= cap) {
        return false;
    }
    const std::wstring cmdLine = L"\"" + std::wstring(exePath, len) + L"\" " + argsTail;
    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

int countNonEmptyLines(const std::string &text) {
    int count = 0;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        bool hasNonWs = false;
        for (size_t i = pos; i < nl; ++i) {
            if (text[i] != ' ' && text[i] != '\r' && text[i] != '\t') {
                hasNonWs = true;
                break;
            }
        }
        if (hasNonWs) ++count;
        pos = nl + 1;
    }
    return count;
}

struct ParsedFlags {
    std::wstring stageDir;
    std::wstring printSpec;
    std::wstring doneFile;
    std::wstring archiveFile;
    bool skipDownload = false;
};

void recordFinishedOutput(const ParsedFlags &flags,
                          const std::wstring &finalPath,
                          const std::string &archiveKey = "",
                          bool emitAnnouncement = true) {
    if (!flags.doneFile.empty()) {
        if (flags.printSpec.find(L"thumbnails") != std::wstring::npos) {
            const std::string jsonArr = "[\"" + jsonEscape(toUtf8(finalPath)) + "\"]";
            const std::string line = archiveKey.empty() ? jsonArr : (archiveKey + "\t" + jsonArr);
            appendUtf8Line(flags.doneFile, line);
            if (emitAnnouncement) {
                emitLine("[info] Writing '%(thumbnails.:.filepath)j' to: " + toUtf8(flags.doneFile));
            }
        } else {
            appendUtf8Line(flags.doneFile, toUtf8(finalPath));
            if (emitAnnouncement) {
                emitLine("[info] Writing '%(filepath)s' to: " + toUtf8(flags.doneFile));
            }
        }
    }
    if (!flags.archiveFile.empty() && !archiveKey.empty() && !flags.skipDownload) {
        appendUtf8Line(flags.archiveFile, archiveKey);
    }
}

int runScenario(const std::wstring &scenario, const std::wstring &origDir,
                const std::wstring &marker, const std::wstring &outsideFile,
                const ParsedFlags &flags) {
    const std::wstring dir = flags.stageDir.empty() ? origDir : flags.stageDir;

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
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Song.webp"));
        createFile(joinPath(dir, L"Song.webp"), "webp cover");
        emitLine("[ThumbnailsConvertor] Converting thumbnail \"" + pathArg(dir, L"Song.webp") + "\" to jpg");
        createFile(joinPath(dir, L"Song.jpg"), "jpg cover");
        emitLine("[EmbedThumbnail] ffmpeg: Adding thumbnail to \"" + pathArg(dir, L"Song.mp4") + "\"");
        recordFinishedOutput(flags, joinPath(dir, L"Song.mp4"));
        return 0;
    }

    if (scenario == L"cancel-playlist") {
        emitLine("[download] Downloading item 1 of 3");
        reportDownload(dir, L"Item 1 [1080p].mp4");
        createFile(joinPath(dir, L"Item 1 [1080p].mp4.part"), "partial");
        emitLine("[download] 100% of  10.00MiB in 00:02");
        removeFile(joinPath(dir, L"Item 1 [1080p].mp4.part"));
        createFile(joinPath(dir, L"Item 1 [1080p].mp4"), "completed item 1");
        recordFinishedOutput(flags, joinPath(dir, L"Item 1 [1080p].mp4"), "fake item1");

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
        reportDownload(dir, L"Old Video.mp4");
        createFile(joinPath(dir, L"Old Video.mp4"), "new staged mp4");
        emitLine("[info] Writing video thumbnail 39 to: " + pathArg(dir, L"Old Video.jpg"));
        createFile(joinPath(dir, L"Old Video.jpg"), "new staged thumb");
        recordFinishedOutput(flags, joinPath(dir, L"Old Video.mp4"));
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
        const std::string dirUtf8 = toUtf8(origDir);
        for (const char *rawLine : kProgressSequenceLines) {
            emitLine(replaceAll(std::string(rawLine), "{DIR}", dirUtf8));
        }
        // Silently emit one finished result to .uml.done without altering stdout lines
        createFile(joinPath(dir, L"progress_seq_ok.mp4"), "ok");
        recordFinishedOutput(flags, joinPath(dir, L"progress_seq_ok.mp4"), "", false);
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

    if (scenario == L"generic-403-no-youtube") {
        emitLine("[generic] Extracting URL: https://cdn.example.com/clip.mp4");
        emitLine("ERROR: unable to download video data: HTTP Error 403: Forbidden");
        return 1;
    }

    // ---- Stage H1 offline scenarios -----------------------------------------

    if (scenario == L"h1-mp3-name") {
        createFile(joinPath(dir, L"name.webm"), "staged webm intermediate");
        createFile(joinPath(dir, L"name.jpg"), "staged jpg cover");
        emitLine("[ExtractAudio] Destination: " + pathArg(dir, L"name.mp3"));
        createFile(joinPath(dir, L"name.mp3"), "staged mp3 output");
        removeFile(joinPath(dir, L"name.webm"));
        removeFile(joinPath(dir, L"name.jpg"));
        recordFinishedOutput(flags, joinPath(dir, L"name.mp3"));
        return 0;
    }

    if (scenario == L"h1-video-name") {
        createFile(joinPath(dir, L"name.jpg"), "staged jpg cover");
        reportDownload(dir, L"name.mp4");
        createFile(joinPath(dir, L"name.mp4"), "staged mp4 output");
        removeFile(joinPath(dir, L"name.jpg"));
        recordFinishedOutput(flags, joinPath(dir, L"name.mp4"));
        return 0;
    }

    if (scenario == L"h1-preview-name") {
        emitLine("[info] Writing video thumbnail 0 to: " + pathArg(dir, L"name_preview.png"));
        createFile(joinPath(dir, L"name_preview.png"), "staged png");
        emitLine("[ThumbnailsConvertor] Converting thumbnail \"" + pathArg(dir, L"name_preview.png") + "\" to jpg");
        createFile(joinPath(dir, L"name_preview.jpg"), "staged jpg preview");
        removeFile(joinPath(dir, L"name_preview.png"));
        recordFinishedOutput(flags, joinPath(dir, L"name_preview.jpg"), "fake prev1");
        return 0;
    }

    if (scenario == L"h1-cancel-unreported-temp") {
        reportDownload(dir, L"CancelTarget.mp4");
        createFile(joinPath(dir, L"CancelTarget.mp4.part"), "partial");
        // Unreported temp created inside engine working dir (must disappear with staging!)
        createFile(joinPath(dir, L"engine_unreported.temp.mp4"), "unreported temp");
        emitLine("FAKE_YTDLP: READY");
        sleepForever();
    }

    if (scenario == L"h1-gated-finish") {
        reportDownload(dir, L"GatedClip.mp4");
        createFile(joinPath(dir, L"GatedClip.mp4"), "finished gated clip bytes");
        emitLine("FAKE_YTDLP: READY");
        waitForGateFile(marker);
        recordFinishedOutput(flags, joinPath(dir, L"GatedClip.mp4"));
        return 0;
    }

    if (scenario == L"h1-zero-results-exit0") {
        emitLine("[info] There are no video thumbnails to download");
        return 0;
    }

    if (scenario == L"h1-tricky-playlist-cancel") {
        emitLine("[download] Downloading item 1 of 3");
        reportDownload(dir, L"Song.temp.mp4");
        createFile(joinPath(dir, L"Song.temp.mp4"), "finished song temp");
        recordFinishedOutput(flags, joinPath(dir, L"Song.temp.mp4"), "fake t1");

        emitLine("[download] Downloading item 2 of 3");
        reportDownload(dir, L"clip.f1.mp4");
        createFile(joinPath(dir, L"clip.f1.mp4"), "finished clip f1");
        recordFinishedOutput(flags, joinPath(dir, L"clip.f1.mp4"), "fake t2");

        emitLine("[download] Downloading item 3 of 3");
        reportDownload(dir, L"Song.mp4");
        createFile(joinPath(dir, L"Song.mp4.part"), "partial song 3");
        emitLine("FAKE_YTDLP: READY");
        sleepForever();
    }

    if (scenario == L"h1-sample-video") {
        reportDownload(dir, L"sample.mp4");
        createFile(joinPath(dir, L"sample.mp4"), "sample video bytes");
        recordFinishedOutput(flags, joinPath(dir, L"sample.mp4"));
        return 0;
    }

    if (scenario == L"h1-sample-mp3") {
        createFile(joinPath(dir, L"sample.mp4"), "staged mp4 input for mp3");
        emitLine("[ExtractAudio] Destination: " + pathArg(dir, L"sample.mp3"));
        createFile(joinPath(dir, L"sample.mp3"), "sample mp3 bytes");
        removeFile(joinPath(dir, L"sample.mp4"));
        recordFinishedOutput(flags, joinPath(dir, L"sample.mp3"));
        return 0;
    }

    if (scenario == L"h1-preview-substring-cancel") {
        emitLine("[info] Writing video thumbnail 0 to: " + pathArg(dir, L"Game_preview_trailer.jpg"));
        createFile(joinPath(dir, L"Game_preview_trailer.jpg"), "thumb");
        reportDownload(dir, L"Game_preview_trailer.mp4");
        createFile(joinPath(dir, L"Game_preview_trailer.mp4.part"), "partial");
        emitLine("FAKE_YTDLP: READY");
        sleepForever();
    }

    if (scenario == L"h1-retry-resume-part") {
        // First run (no .part in staging): creates .part and exits 1.
        // Second run (with marker == "cancel"): sees .part, sleeps until cancelled.
        // Second run (with marker == "succeed"): sees .part, promotes ResumeClip.mp4 and exits 0.
        const std::wstring partPath = joinPath(dir, L"ResumeClip.mp4.part");
        if (!fileExists(partPath)) {
            reportDownload(dir, L"ResumeClip.mp4");
            createFile(partPath, "resumable half bytes");
            emitErrLine("ERROR: simulated network drop");
            return 1;
        }
        emitLine("[download] Resuming download at byte 20");
        if (marker == L"cancel") {
            emitLine("FAKE_YTDLP: READY");
            sleepForever();
        }
        removeFile(partPath);
        createFile(joinPath(dir, L"ResumeClip.mp4"), "resumed complete bytes");
        recordFinishedOutput(flags, joinPath(dir, L"ResumeClip.mp4"));
        return 0;
    }

    if (scenario == L"h1-concurrent-gated") {
        reportDownload(dir, L"Song.mp4");
        createFile(joinPath(dir, L"Song.mp4.part"), "in-progress");
        emitLine("FAKE_YTDLP: READY");
        waitForGateFile(marker);
        removeFile(joinPath(dir, L"Song.mp4.part"));
        createFile(joinPath(dir, L"Song.mp4"), "concurrent final bytes");
        recordFinishedOutput(flags, joinPath(dir, L"Song.mp4"));
        return 0;
    }

    if (scenario == L"h1-playlist-archive-retry") {
        const std::string arch = readFileUtf8(flags.archiveFile);
        emitLine("[download] Downloading item 1 of 2");
        if (arch.find("fake pl_item1") != std::string::npos) {
            emitLine("[download] pl_item1: Item 1 has already been recorded in the archive");
        } else {
            reportDownload(dir, L"pl_1.mp4");
            createFile(joinPath(dir, L"pl_1.mp4"), "item 1 bytes");
            recordFinishedOutput(flags, joinPath(dir, L"pl_1.mp4"), "fake pl_item1");
        }
        emitLine("[download] Downloading item 2 of 2");
        if (marker == L"fail2") {
            emitErrLine("ERROR: simulated item 2 network error");
            return 1;
        }
        reportDownload(dir, L"pl_2.mp4");
        createFile(joinPath(dir, L"pl_2.mp4"), "item 2 bytes");
        recordFinishedOutput(flags, joinPath(dir, L"pl_2.mp4"), "fake pl_item2");
        return 0;
    }

    if (scenario == L"h1-thumb-na-id-archive") {
        emitLine("[download] Downloading item 1 of 2");
        emitLine("[info] Writing video thumbnail 0 to: " + pathArg(dir, L"p1_preview.jpg"));
        createFile(joinPath(dir, L"p1_preview.jpg"), "thumb 1 bytes");
        recordFinishedOutput(flags, joinPath(dir, L"p1_preview.jpg"), "youtube aB3NA9kLmPq");
        emitLine("[download] Downloading item 2 of 2");
        emitErrLine("ERROR: simulated item 2 thumbnail error");
        return 1;
    }

    if (scenario == L"h2-tree") {
        const std::wstring &pidsFile = marker;
        const std::wstring &hbFile = outsideFile;
        appendUtf8Line(pidsFile, "root " + std::to_string(GetCurrentProcessId()));
        if (!spawnSelf(L"--h2-tree-child \"" + pidsFile + L"\" \"" + hbFile + L"\"")) {
            emitErrLine("ERROR: failed to spawn h2-tree child");
            return 2;
        }
        for (int i = 0; i < 250; ++i) {
            if (countNonEmptyLines(readFileUtf8(pidsFile)) >= 3) {
                break;
            }
            Sleep(20);
        }
        emitLine("FAKE_YTDLP: READY");
        sleepForever();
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

    if (argc >= 4 && std::wstring(argv[1]) == L"--h2-tree-child") {
        const std::wstring pidsFile(argv[2]);
        const std::wstring hbFile(argv[3]);
        LocalFree(argv);
        appendUtf8Line(pidsFile, "child " + std::to_string(GetCurrentProcessId()));
        spawnSelf(L"--h2-tree-grandchild \"" + hbFile + L"\" \"" + pidsFile + L"\"");
        sleepForever();
    }

    if (argc >= 4 && std::wstring(argv[1]) == L"--h2-tree-grandchild") {
        const std::wstring hbFile(argv[2]);
        const std::wstring pidsFile(argv[3]);
        LocalFree(argv);
        appendUtf8Line(pidsFile, "grandchild " + std::to_string(GetCurrentProcessId()));
        unsigned long long counter = 0;
        for (;;) {
            ++counter;
            const std::string val = std::to_string(counter);
            createFile(hbFile, val.c_str());
            Sleep(20);
        }
    }

    std::vector<std::wstring> positional;
    ParsedFlags flags;
    bool collectingPositional = true;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg(argv[i]);
        if (collectingPositional && !arg.empty() && arg[0] == L'-') {
            collectingPositional = false;
        }
        if (collectingPositional) {
            positional.emplace_back(arg);
            continue;
        }
        if (arg == L"-P" && i + 1 < argc) {
            flags.stageDir = argv[++i];
        } else if (arg == L"--print-to-file" && i + 2 < argc) {
            flags.printSpec = argv[++i];
            flags.doneFile = argv[++i];
        } else if (arg == L"--download-archive" && i + 1 < argc) {
            flags.archiveFile = argv[++i];
        } else if (arg == L"--skip-download") {
            flags.skipDownload = true;
        }
    }
    LocalFree(argv);

    if (positional.size() < 2) {
        emitLine("usage: fake_ytdlp.exe <scenario> <output-dir> [ready-marker] [outside-file] [flags...]");
        return 2;
    }

    const std::wstring scenario = positional[0];
    const std::wstring dir = positional[1];
    const std::wstring marker = (positional.size() >= 3) ? positional[2] : L"";
    const std::wstring outsideFile = (positional.size() >= 4) ? positional[3] : L"";

    return runScenario(scenario, dir, marker, outsideFile, flags);
}
