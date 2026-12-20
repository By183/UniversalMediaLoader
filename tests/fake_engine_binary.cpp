// Pure Win32 stand-in for yt-dlp.exe used by TestEngineUpdaterSafety.
// Zero Qt DLL dependencies so it executes cleanly from any isolated QTemporaryDir.
// Test code patches the 64-byte g_config marker in-memory to produce distinct binaries
// (valid version output, non-zero exit, empty stdout, or timeout/hang) with distinct SHA-256 hashes.

#include <windows.h>
#include <cstring>

static volatile char g_config[64] = "UML_FAKE_ENGINE_CFG:OK:2026.99.01";

static void writeAll(DWORD stdHandle, const char *text) {
    HANDLE h = GetStdHandle(stdHandle);
    if (h == INVALID_HANDLE_VALUE || !h) {
        return;
    }
    DWORD written = 0;
    WriteFile(h, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
}

int main(int argc, char *argv[]) {
    if (argc < 2 || std::strcmp(argv[1], "--version") != 0) {
        writeAll(STD_ERROR_HANDLE, "usage: fake_engine_binary.exe --version\n");
        return 2;
    }

    char buf[64];
    for (int i = 0; i < 64; ++i) {
        buf[i] = g_config[i];
    }
    buf[63] = '\0';

    const char *prefix = "UML_FAKE_ENGINE_CFG:";
    const size_t prefixLen = std::strlen(prefix);
    if (std::strncmp(buf, prefix, prefixLen) != 0) {
        writeAll(STD_ERROR_HANDLE, "invalid test config marker\n");
        return 3;
    }

    const char *mode = buf + prefixLen;
    if (std::strncmp(mode, "OK:", 3) == 0) {
        writeAll(STD_OUTPUT_HANDLE, mode + 3);
        writeAll(STD_OUTPUT_HANDLE, "\n");
        return 0;
    }
    if (std::strcmp(mode, "FAIL") == 0) {
        writeAll(STD_ERROR_HANDLE, "simulated engine --version failure\n");
        return 1;
    }
    if (std::strcmp(mode, "EMPTY") == 0) {
        return 0;
    }
    if (std::strcmp(mode, "HANG") == 0) {
        Sleep(30000);
        return 0;
    }

    writeAll(STD_ERROR_HANDLE, "unknown test mode\n");
    return 4;
}
