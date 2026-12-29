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

void createBinaryFile(const std::wstring &path, const unsigned char *data, size_t len) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(h, data, static_cast<DWORD>(len), &written, nullptr);
    CloseHandle(h);
}

constexpr unsigned char kValid2x2Jpg[] = {
    0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x01, 0x00, 0x60,
    0x00, 0x60, 0x00, 0x00, 0xFF, 0xDB, 0x00, 0x43, 0x00, 0x03, 0x02, 0x02, 0x03, 0x02, 0x02, 0x03,
    0x03, 0x03, 0x03, 0x04, 0x03, 0x03, 0x04, 0x05, 0x08, 0x05, 0x05, 0x04, 0x04, 0x05, 0x0A, 0x07,
    0x07, 0x06, 0x08, 0x0C, 0x0A, 0x0C, 0x0C, 0x0B, 0x0A, 0x0B, 0x0B, 0x0D, 0x0E, 0x12, 0x10, 0x0D,
    0x0E, 0x11, 0x0E, 0x0B, 0x0B, 0x10, 0x16, 0x10, 0x11, 0x13, 0x14, 0x15, 0x15, 0x15, 0x0C, 0x0F,
    0x17, 0x18, 0x16, 0x14, 0x18, 0x12, 0x14, 0x15, 0x14, 0xFF, 0xDB, 0x00, 0x43, 0x01, 0x03, 0x04,
    0x04, 0x05, 0x04, 0x05, 0x09, 0x05, 0x05, 0x09, 0x14, 0x0D, 0x0B, 0x0D, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0xFF, 0xC0,
    0x00, 0x11, 0x08, 0x00, 0x02, 0x00, 0x02, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11,
    0x01, 0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
    0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05,
    0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7D, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21,
    0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23,
    0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17,
    0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A,
    0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A,
    0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
    0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
    0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5,
    0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1,
    0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFF, 0xC4, 0x00, 0x1F, 0x01, 0x00, 0x03,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x11, 0x00,
    0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00,
    0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13,
    0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15,
    0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27,
    0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
    0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6,
    0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4,
    0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9,
    0xFA, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00, 0xFC,
    0xB0, 0xBD, 0xBD, 0xB8, 0xD4, 0x6F, 0x27, 0xBB, 0xBB, 0x9E, 0x5B, 0xAB, 0xA9, 0xE4, 0x69, 0x66,
    0x9E, 0x67, 0x2E, 0xF2, 0x3B, 0x1C, 0xB3, 0x33, 0x1E, 0x49, 0x24, 0x92, 0x49, 0xEB, 0x45, 0x14,
    0x56, 0x95, 0x7E, 0x39, 0x7A, 0xB2, 0x21, 0xF0, 0xA3, 0xFF, 0xD9
};

constexpr unsigned char kValid2x2Webp[] = {
    0x52, 0x49, 0x46, 0x46, 0x0E, 0x01, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56, 0x50, 0x38, 0x20,
    0x02, 0x01, 0x00, 0x00, 0xF0, 0x05, 0x00, 0x9D, 0x01, 0x2A, 0x10, 0x00, 0x10, 0x00, 0x02, 0x00,
    0x34, 0x25, 0xB0, 0x02, 0x74, 0x72, 0x00, 0xFB, 0x66, 0xB9, 0x49, 0xFD, 0x66, 0xDF, 0x55, 0xE0,
    0x00, 0xE9, 0x18, 0xFD, 0x55, 0xFF, 0x55, 0xEA, 0xC7, 0x72, 0x02, 0xB8, 0x05, 0x46, 0xDC, 0xD1,
    0x37, 0xC0, 0x3F, 0x50, 0x0B, 0x67, 0x99, 0x32, 0xDE, 0xBB, 0xC0, 0x00, 0x00, 0xFE, 0xF9, 0x67,
    0xE2, 0x78, 0xB7, 0x28, 0x7F, 0x96, 0x5E, 0x6F, 0x52, 0xE6, 0xC1, 0x36, 0x72, 0x82, 0xDE, 0x1F,
    0x93, 0x44, 0x2F, 0x1D, 0xDC, 0xE9, 0x53, 0xF4, 0x73, 0x07, 0x30, 0xF7, 0xB9, 0x8C, 0xC1, 0x38,
    0x1C, 0xD7, 0x9C, 0x6C, 0x6B, 0xDF, 0x24, 0xCE, 0x58, 0x22, 0xF1, 0xF4, 0xBE, 0x2D, 0xF0, 0xEB,
    0x9F, 0xFE, 0xFF, 0xCC, 0xEA, 0xA1, 0x38, 0xF9, 0xBB, 0x9F, 0x41, 0x5D, 0x49, 0xF3, 0xFE, 0xBF,
    0xEC, 0x66, 0xCC, 0x4C, 0x37, 0xF4, 0x1D, 0x53, 0x5A, 0xD1, 0x17, 0x8E, 0x28, 0xEE, 0xAC, 0x53,
    0xDC, 0xF6, 0x00, 0xDC, 0x6B, 0x4E, 0xAC, 0xF9, 0xC4, 0xCF, 0x80, 0x67, 0xA9, 0xC8, 0x71, 0x09,
    0x29, 0xE6, 0xFC, 0xC4, 0x0A, 0x8B, 0x10, 0x3C, 0x64, 0xBB, 0xFF, 0xC7, 0x67, 0xEF, 0x4E, 0x5D,
    0x5A, 0xEB, 0x75, 0x98, 0x9F, 0xFC, 0xC8, 0x6D, 0xFA, 0x19, 0x6C, 0xD7, 0x8F, 0x68, 0x91, 0x9B,
    0xF8, 0xC4, 0xE6, 0x47, 0xF5, 0xAF, 0x22, 0x75, 0xF2, 0xCF, 0xF7, 0x97, 0x07, 0x4B, 0xF8, 0xC4,
    0x70, 0x76, 0x3F, 0x2F, 0x7A, 0x76, 0x8C, 0xA7, 0xD7, 0x45, 0xFC, 0xFF, 0xBA, 0x9D, 0x71, 0x5F,
    0xE6, 0x9B, 0x6F, 0x41, 0xEF, 0x33, 0xD9, 0xC2, 0x77, 0xF5, 0xE5, 0x07, 0xF5, 0xCA, 0xA0, 0xDB,
    0xFF, 0xD1, 0xAD, 0x71, 0x2E, 0xFA, 0x52, 0x6D, 0xA3, 0x16, 0xE2, 0x99, 0xFF, 0xA3, 0xD3, 0x45,
    0x6E, 0xAA, 0xE2, 0xBA, 0x00, 0x00
};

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
    std::wstring outTemplate;
    std::wstring downloadSections;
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

void recordFinishedOutputWithDuration(const ParsedFlags &flags,
                                      const std::wstring &finalPath,
                                      const std::string &durationStr) {
    if (!flags.doneFile.empty()) {
        if (flags.printSpec.find(L"duration") != std::wstring::npos) {
            appendUtf8Line(flags.doneFile, durationStr + "\t" + toUtf8(finalPath));
            emitLine("[info] Writing '%(duration)s\\t%(filepath)s' to: " + toUtf8(flags.doneFile));
        } else {
            appendUtf8Line(flags.doneFile, toUtf8(finalPath));
            emitLine("[info] Writing '%(filepath)s' to: " + toUtf8(flags.doneFile));
        }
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
        createBinaryFile(joinPath(dir, L"name_preview.jpg"), kValid2x2Jpg, sizeof(kValid2x2Jpg));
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
        createBinaryFile(joinPath(dir, L"p1_preview.jpg"), kValid2x2Jpg, sizeof(kValid2x2Jpg));
        recordFinishedOutput(flags, joinPath(dir, L"p1_preview.jpg"), "youtube aB3NA9kLmPq");
        emitLine("[download] Downloading item 2 of 2");
        emitErrLine("ERROR: simulated item 2 thumbnail error");
        return 1;
    }

    // ---- Stage H3-2 offline trim validation & fallback scenarios ------------

    if (scenario == L"h3-trim-empty-streams") {
        reportDownload(dir, L"trimmed.mp4");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_EMPTY_STREAMS");
        recordFinishedOutput(flags, joinPath(dir, L"trimmed.mp4"));
        return 0;
    }

    if (scenario == L"h3-trim-attached-pic-only") {
        reportDownload(dir, L"trimmed.mp4");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_ATTACHED_PIC_ONLY");
        recordFinishedOutput(flags, joinPath(dir, L"trimmed.mp4"));
        return 0;
    }

    if (scenario == L"h3-trim-wrong-duration") {
        reportDownload(dir, L"trimmed.mp4");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_LONG_DURATION_60S");
        recordFinishedOutput(flags, joinPath(dir, L"trimmed.mp4"));
        return 0;
    }

    if (scenario == L"h3-thumb-corrupt-jpg") {
        emitLine("[info] Writing video thumbnail 0 to: " + pathArg(dir, L"bad_preview.jpg"));
        createFile(joinPath(dir, L"bad_preview.jpg"), "NOT_A_VALID_JPEG_CORRUPT_DATA");
        recordFinishedOutput(flags, joinPath(dir, L"bad_preview.jpg"), "fake badthumb");
        return 0;
    }

    if (scenario == L"h3-thumb-valid-jpg") {
        emitLine("[info] Writing video thumbnail 0 to: " + pathArg(dir, L"ok_preview.jpg"));
        createBinaryFile(joinPath(dir, L"ok_preview.jpg"), kValid2x2Jpg, sizeof(kValid2x2Jpg));
        recordFinishedOutput(flags, joinPath(dir, L"ok_preview.jpg"), "fake okjpg");
        return 0;
    }

    if (scenario == L"h3-thumb-valid-webp") {
        emitLine("[info] Writing video thumbnail 0 to: " + pathArg(dir, L"ok_preview.webp"));
        createBinaryFile(joinPath(dir, L"ok_preview.webp"), kValid2x2Webp, sizeof(kValid2x2Webp));
        recordFinishedOutput(flags, joinPath(dir, L"ok_preview.webp"), "fake okwebp");
        return 0;
    }

    if (scenario == L"h3-thumb-corrupt-webp") {
        emitLine("[info] Writing video thumbnail 0 to: " + pathArg(dir, L"bad_preview.webp"));
        // Valid RIFF..WEBPVP8 header length, but corrupted VP8 bitstream inside!
        unsigned char badWebp[64] = {
            'R', 'I', 'F', 'F', 56, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', ' ',
            44, 0, 0, 0, 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x00, 0xFF, 0xFF
        };
        createBinaryFile(joinPath(dir, L"bad_preview.webp"), badWebp, sizeof(badWebp));
        recordFinishedOutput(flags, joinPath(dir, L"bad_preview.webp"), "fake badwebp");
        return 0;
    }

    if (scenario == L"h3-trim-valid-3s") {
        reportDownload(dir, L"trimmed.mp4");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_VALID_3S_VIDEO");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"trimmed.mp4"), "10.0");
        return 0;
    }

    if (scenario == L"h3-trim-hang-ffprobe") {
        reportDownload(dir, L"trimmed.mp4");
        const std::string payload = marker.empty()
            ? std::string("FAKE_FFPROBE_SLEEP_FOREVER")
            : (std::string("FAKE_FFPROBE_SLEEP_PID:") + toUtf8(marker));
        createFile(joinPath(dir, L"trimmed.mp4"), payload.c_str());
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"trimmed.mp4"), "10.0");
        return 0;
    }

    if (scenario == L"h3-trim-truncated-1s-of-20s") {
        reportDownload(dir, L"trimmed.mp4");
        emitErrLine("  Duration: 00:00:20.00, start: 0.000000, bitrate: 500 kb/s");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_SHORT_1_2S_VIDEO");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"trimmed.mp4"), "20.0");
        return 0;
    }

    if (scenario == L"h3-trim-end-inf-truncated") {
        reportDownload(dir, L"trimmed.mp4");
        emitErrLine("  Duration: 00:00:10.00, start: 0.000000, bitrate: 500 kb/s");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_SHORT_1_2S_VIDEO");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"trimmed.mp4"), "10.0");
        return 0;
    }

    if (scenario == L"h3-trim-end-inf-valid") {
        reportDownload(dir, L"trimmed.mp4");
        emitErrLine("  Duration: 00:00:10.00, start: 0.000000, bitrate: 500 kb/s");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_VALID_8S_VIDEO");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"trimmed.mp4"), "10.0");
        return 0;
    }

    if (scenario == L"h3-trim-beyond-source-valid") {
        reportDownload(dir, L"trimmed.mp4");
        emitErrLine("  Duration: 00:00:08.00, start: 0.000000, bitrate: 500 kb/s");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_VALID_6S_VIDEO");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"trimmed.mp4"), "8.0");
        return 0;
    }

    if (scenario == L"h3-trim-beyond-source-truncated") {
        reportDownload(dir, L"trimmed.mp4");
        emitErrLine("  Duration: 00:00:08.00, start: 0.000000, bitrate: 500 kb/s");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_SHORT_1_2S_VIDEO");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"trimmed.mp4"), "8.0");
        return 0;
    }

    if (scenario == L"h3-trim-missing-duration") {
        reportDownload(dir, L"trimmed.mp4");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_MISSING_DURATION_VALID_VIDEO");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"trimmed.mp4"), "10.0");
        return 0;
    }

    if (scenario == L"h3-trim-ffprobe-locked-corrupt-name") {
        reportDownload(dir, L"corrupt_clip.mp4");
        createFile(joinPath(dir, L"corrupt_clip.mp4"), "FAKE_FFPROBE_EXIT1_PERMISSION_DENIED");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"corrupt_clip.mp4"), "10.0");
        return 0;
    }

    if (scenario == L"h3-trim-ffprobe-unknown-err") {
        reportDownload(dir, L"trimmed.mp4");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_EXIT1_UNKNOWN_ERROR");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"trimmed.mp4"), "10.0");
        return 0;
    }

    if (scenario == L"h3-trim-ffprobe-corrupt-moov") {
        reportDownload(dir, L"trimmed.mp4");
        createFile(joinPath(dir, L"trimmed.mp4"), "FAKE_FFPROBE_EXIT1_MOOV_NOT_FOUND");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"trimmed.mp4"), "10.0");
        return 0;
    }

    if (scenario == L"h3-crop-playlist-cancel") {
        emitLine("[download] Downloading item 1 of 2");
        reportDownload(dir, L"pl_1.mp4");
        createFile(joinPath(dir, L"pl_1.mp4"), "FAKE_FFPROBE_SLEEP_FOREVER");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"pl_1.mp4"), "10.0");
        emitLine("[download] Downloading item 2 of 2");
        reportDownload(dir, L"pl_2.mp4");
        createFile(joinPath(dir, L"pl_2.mp4.part"), "PARTIAL_ITEM_2_BYTES");
        createFile(joinPath(dir, L"pl_2.mp4.ytdl"), "{\"downloader\":{}}");
        createFile(joinPath(dir, L"pl_2.temp.mp4"), "POSTPROC_TEMP_BYTES");
        emitLine("FAKE_CROP_PLAYLIST_ITEM2: READY");
        sleepForever();
    }

    if (scenario == L"h3-crop-unannounced-done-cancel") {
        reportDownload(dir, L"finished_quiet.mp4");
        const std::wstring finishedPath = joinPath(dir, L"finished_quiet.mp4");
        createFile(finishedPath, "FINISHED_QUIET_TRIM");
        if (!flags.doneFile.empty()) {
            appendUtf8Line(flags.doneFile, "10.0\t" + toUtf8(finishedPath));
        }
        createFile(joinPath(dir, L"in_progress.mp4.part"), "PARTIAL_BYTES");
        emitLine("FAKE_CROP_QUIET_DONE: READY");
        sleepForever();
    }

    if (scenario == L"h3-crop-tricky-temp-name-cancel") {
        emitLine("[download] Downloading item 1 of 2");
        reportDownload(dir, L"x.temp.mp4");
        createFile(joinPath(dir, L"x.temp.mp4"), "FAKE_FFPROBE_SLEEP_FOREVER");
        recordFinishedOutputWithDuration(flags, joinPath(dir, L"x.temp.mp4"), "10.0");
        emitLine("[download] Downloading item 2 of 2");
        reportDownload(dir, L"y.mp4");
        createFile(joinPath(dir, L"y.temp.mp4"), "UNFINISHED_POSTPROC_TEMP");
        createFile(joinPath(dir, L"y.part-Frag1"), "UNFINISHED_FRAG");
        createFile(joinPath(dir, L"y.mp4.part"), "PARTIAL_Y");
        emitLine("FAKE_CROP_TRICKY_CANCEL: READY");
        sleepForever();
    }

    if (scenario.rfind(L"http://127.0.0.1:", 0) == 0 &&
        scenario.find(L"/norange_fake_disk_head.mp4") != std::wstring::npos) {
        if (!flags.downloadSections.empty()) {
            emitLine("[generic] Extracting URL: " + toUtf8(scenario));
            reportDownload(dir, L"clip.mp4");
            createFile(joinPath(dir, L"clip.mp4.part"), "");
            emitErrLine("ERROR: ffmpeg exited with code 3199971767");
            return 1;
        }
        createFile(joinPath(origDir, L"step2a_unexpected_started.flag"), "unexpected");
        createFile(joinPath(dir, L"_umlsrc_clip.mp4"), "FULL_MP4_SOURCE");
        recordFinishedOutput(flags, joinPath(dir, L"_umlsrc_clip.mp4"));
        return 0;
    }

    auto isDirectScenarioUrl = [&](const wchar_t *suffix) -> bool {
        if (scenario.rfind(L"http://127.0.0.1", 0) != 0) return false;
        const std::wstring sfx(suffix);
        return scenario.size() >= sfx.size() &&
               scenario.compare(scenario.size() - sfx.size(), sfx.size(), sfx) == 0;
    };

    if (isDirectScenarioUrl(L"/direct/norange_disk_progress_overflow.mp4")) {
        if (!flags.downloadSections.empty()) {
            emitLine("[generic] Extracting URL: " + toUtf8(scenario));
            reportDownload(dir, L"clip.mp4");
            createFile(joinPath(dir, L"clip.mp4.part"), "");
            emitErrLine("ERROR: ffmpeg exited with code 3199971767");
            return 1;
        }
        const std::string bigPart(4096, 'P');
        createFile(joinPath(dir, L"_umlsrc_clip.mp4.part"), bigPart.c_str());
        createFile(joinPath(dir, L"_umlsrc_clip.mp4.ytdl"), "{\"downloader\":{}}");
        emitLine("[download] Destination: " + pathArg(dir, L"_umlsrc_clip.mp4"));
        emitLine("[download]   1.0% of 999999.00GiB at 10.00MiB/s ETA 99:99");
        Sleep(3000);
        createFile(joinPath(dir, L"_umlsrc_clip.mp4"), "FULL_MP4_SOURCE");
        recordFinishedOutput(flags, joinPath(dir, L"_umlsrc_clip.mp4"));
        return 0;
    }

    if (isDirectScenarioUrl(L"/direct/norange_fail_step2a_part.mp4")) {
        if (!flags.downloadSections.empty()) {
            emitLine("[generic] Extracting URL: " + toUtf8(scenario));
            reportDownload(dir, L"clip.mp4");
            createFile(joinPath(dir, L"clip.mp4.part"), "");
            emitErrLine("ERROR: ffmpeg exited with code 3199971767");
            return 1;
        }
        const std::string bigPart(4096, 'X');
        createFile(joinPath(dir, L"_umlsrc_clip.mp4.part"), bigPart.c_str());
        createFile(joinPath(dir, L"_umlsrc_clip.mp4.ytdl"), "{\"downloader\":{}}");
        emitLine("[download] Destination: " + pathArg(dir, L"_umlsrc_clip.mp4"));
        emitErrLine("ERROR: simulated connection drop mid Step 2a");
        return 1;
    }

    if (isDirectScenarioUrl(L"/direct/norange_fail_step2b_ffmpeg.mp4")) {
        if (!flags.downloadSections.empty()) {
            emitLine("[generic] Extracting URL: " + toUtf8(scenario));
            reportDownload(dir, L"clip.mp4");
            createFile(joinPath(dir, L"clip.mp4.part"), "");
            emitErrLine("ERROR: ffmpeg exited with code 3199971767");
            return 1;
        }
        createFile(joinPath(dir, L"_umlsrc_clip.mp4"), "FAIL_STEP2B_AFTER_PARTIAL");
        recordFinishedOutput(flags, joinPath(dir, L"_umlsrc_clip.mp4"));
        return 0;
    }

    if (isDirectScenarioUrl(L"/direct/norange_cancel_step2a_with_part.mp4")) {
        if (!flags.downloadSections.empty()) {
            emitLine("[generic] Extracting URL: " + toUtf8(scenario));
            reportDownload(dir, L"clip.mp4");
            createFile(joinPath(dir, L"clip.mp4.part"), "");
            emitErrLine("ERROR: ffmpeg exited with code 3199971767");
            return 1;
        }
        const std::string bigPart(4096, 'C');
        createFile(joinPath(dir, L"_umlsrc_clip.mp4.part"), bigPart.c_str());
        createFile(joinPath(dir, L"_umlsrc_clip.mp4.ytdl"), "{\"downloader\":{}}");
        emitLine("[generic] Extracting URL: " + toUtf8(scenario));
        emitLine("FAKE_YTDLP_STEP2A_PART: READY");
        sleepForever();
    }

    if (scenario == L"https://www.youtube.com/watch?v=h3_no_fallback") {
        if (!flags.downloadSections.empty()) {
            emitLine("[youtube] Extracting URL: https://www.youtube.com/watch?v=h3_no_fallback");
            emitErrLine("ERROR: ffmpeg exited with code 3199971767");
            return 1;
        }
        createFile(joinPath(origDir, L"youtube_unexpected_fallback.flag"), "unexpected");
        return 0;
    }

    if (isDirectScenarioUrl(L"/direct/http403.mp4")) {
        if (!flags.downloadSections.empty()) {
            emitLine("[generic] Extracting URL: " + toUtf8(scenario));
            emitErrLine("ERROR: unable to download video data: HTTP Error 403: Forbidden");
            return 1;
        }
        createFile(joinPath(origDir, L"http403_unexpected_fallback.flag"), "unexpected");
        return 0;
    }

    if (isDirectScenarioUrl(L"/direct/norange_ok.mp4") ||
        isDirectScenarioUrl(L"/direct/norange_cancel_step2a.mp4") ||
        isDirectScenarioUrl(L"/direct/norange_cancel_step2b.mp4")) {
        if (!flags.downloadSections.empty()) {
            emitLine("[generic] Extracting URL: " + toUtf8(scenario));
            reportDownload(dir, L"clip.mp4");
            createFile(joinPath(dir, L"clip.mp4.part"), "");
            emitErrLine("ERROR: ffmpeg exited with code 3199971767");
            return 1;
        }
        if (isDirectScenarioUrl(L"/direct/norange_cancel_step2a.mp4")) {
            emitLine("[generic] Extracting URL: " + toUtf8(scenario));
            emitLine("FAKE_YTDLP_STEP2A: READY");
            sleepForever();
        }
        const std::wstring outName = (flags.outTemplate.find(L"_umlsrc_") != std::wstring::npos)
            ? L"_umlsrc_clip.mp4"
            : L"clip.mp4";
        const char *payload = isDirectScenarioUrl(L"/direct/norange_cancel_step2b.mp4")
            ? "SLEEP_FOR_CANCEL"
            : "FULL_MP4_SOURCE";
        createFile(joinPath(dir, outName.c_str()), payload);
        recordFinishedOutput(flags, joinPath(dir, outName.c_str()));
        return 0;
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
        } else if (arg == L"-o" && i + 1 < argc) {
            flags.outTemplate = argv[++i];
        } else if (arg == L"--download-sections" && i + 1 < argc) {
            flags.downloadSections = argv[++i];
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
