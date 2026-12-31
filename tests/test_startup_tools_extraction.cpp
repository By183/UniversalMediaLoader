// Deterministic unit tests for EmbeddedToolsManager startup extraction & warning paths (C2).
// Links fake_embedded_tools.rc (tiny 16-byte RCDATA 101/102) so the real Win32 FindResourceW /
// LoadResource / LockResource extraction path is exercised even in UML_EMBED_FFMPEG=OFF builds.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <iostream>
#include "EmbeddedToolsManager.h"
#include "test_helpers.h"

namespace {

struct ScopedToolsEnv {
    QByteArray oldToolsDir;
    bool hadToolsDir = false;
    QByteArray oldAppDir;
    bool hadAppDir = false;
    QByteArray oldPath;
    QByteArray oldPathExt;
    bool hadPathExt = false;

    ScopedToolsEnv(const QString &toolsDir, const QString &pathOverride, const QString &appDirOverride = QString()) {
        hadToolsDir = qEnvironmentVariableIsSet("UML_TOOLS_DIR");
        oldToolsDir = qgetenv("UML_TOOLS_DIR");
        hadAppDir = qEnvironmentVariableIsSet("UML_APP_DIR");
        oldAppDir = qgetenv("UML_APP_DIR");
        oldPath = qgetenv("PATH");
        hadPathExt = qEnvironmentVariableIsSet("PATHEXT");
        oldPathExt = qgetenv("PATHEXT");

        qputenv("UML_TOOLS_DIR", QFile::encodeName(toolsDir));
        if (!appDirOverride.isEmpty()) {
            qputenv("UML_APP_DIR", QFile::encodeName(appDirOverride));
        }
        qputenv("PATH", QFile::encodeName(pathOverride));
        qputenv("PATHEXT", QByteArray(".COM;.EXE;.BAT;.CMD"));
    }

    ~ScopedToolsEnv() {
        if (hadToolsDir) {
            qputenv("UML_TOOLS_DIR", oldToolsDir);
        } else {
            qunsetenv("UML_TOOLS_DIR");
        }
        if (hadAppDir) {
            qputenv("UML_APP_DIR", oldAppDir);
        } else {
            qunsetenv("UML_APP_DIR");
        }
        qputenv("PATH", oldPath);
        if (hadPathExt) {
            qputenv("PATHEXT", oldPathExt);
        } else {
            qunsetenv("PATHEXT");
        }
    }
};

void createDummyFile(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    TEST_ASSERT(f.open(QIODevice::WriteOnly | QIODevice::Truncate),
                "cannot write file: " + path.toStdString());
    TEST_ASSERT(f.write(bytes) == bytes.size(), "short write: " + path.toStdString());
    f.close();
}

QByteArray buildMinimalValidPe() {
    QByteArray pe(512, '\0');
    pe[0] = 'M';
    pe[1] = 'Z';
    pe[0x3C] = static_cast<char>(0x80); // e_lfanew = 0x80
    pe[0x80] = 'P';
    pe[0x81] = 'E';
    pe[0x82] = '\0';
    pe[0x83] = '\0';
    pe[0x86] = 1;                        // NumberOfSections = 1
    pe[0x94] = static_cast<char>(0xF0);  // SizeOfOptionalHeader = 0xF0
    // Section 0 at 0x80 + 24 + 0xF0 = 0x188: SizeOfRawData = 0x50 (80), PointerToRawData = 0x1B0 (432)
    pe[0x198] = static_cast<char>(0x50);
    pe[0x19C] = static_cast<char>(0xB0);
    pe[0x19D] = static_cast<char>(0x01);
    return pe;
}

void testWritableExtractionProducesNoWarning() {
    QTemporaryDir tempDir;
    QTemporaryDir emptyPathDir;
    TEST_ASSERT(tempDir.isValid() && emptyPathDir.isValid(), "temp dirs");

    const QString targetDir = QDir(tempDir.path()).filePath(QStringLiteral("extracted_bin"));
    ScopedToolsEnv env(targetDir, QDir::toNativeSeparators(emptyPathDir.path()));

    TEST_ASSERT(EmbeddedToolsManager::hasEmbeddedResources(),
                "test binary must have RCDATA 101 & 102 linked");

    const StartupToolsCheckResult r1 = EmbeddedToolsManager::ensureToolsAvailable(true);
    TEST_ASSERT(r1.ok, "writable extraction must succeed: " + r1.errorDetail.toStdString());
    TEST_ASSERT(r1.hadEmbeddedResources && !r1.extractionFailed && r1.toolsFound,
                "unexpected result flags on writable extraction");
    TEST_ASSERT(r1.warningMessage.isEmpty(), "writable extraction must not produce a warning");

    const QFileInfo ff(QDir(targetDir).filePath(QStringLiteral("ffmpeg.exe")));
    const QFileInfo fp(QDir(targetDir).filePath(QStringLiteral("ffprobe.exe")));
    TEST_ASSERT(ff.exists() && ff.size() == 16, "extracted ffmpeg.exe missing or wrong size");
    TEST_ASSERT(fp.exists() && fp.size() == 16, "extracted ffprobe.exe missing or wrong size");

    // Re-running when files already exist with matching size must stay clean and silent
    const StartupToolsCheckResult r2 = EmbeddedToolsManager::ensureToolsAvailable(true);
    TEST_ASSERT(r2.ok && r2.warningMessage.isEmpty(), "second startup extraction check must be silent");

    // Corrupted (128-byte MZ) or outdated (different-size valid PE) ffmpeg.exe / ffprobe.exe
    // MUST be repaired/updated by embedded extraction (previous behavior restored for non-yt-dlp tools).
    QByteArray corruptMz(128, 'C');
    corruptMz[0] = 'M';
    corruptMz[1] = 'Z';
    const QByteArray outdatedValidPe = buildMinimalValidPe();
    const QString ffmpegPath = QDir(targetDir).filePath(QStringLiteral("ffmpeg.exe"));
    const QString ffprobePath = QDir(targetDir).filePath(QStringLiteral("ffprobe.exe"));
    createDummyFile(ffmpegPath, corruptMz);
    createDummyFile(ffprobePath, outdatedValidPe);

    const StartupToolsCheckResult r3 = EmbeddedToolsManager::ensureToolsAvailable(true);
    TEST_ASSERT(r3.ok && r3.warningMessage.isEmpty(), "repair/update of ffmpeg/ffprobe must succeed silently");
    TEST_ASSERT(QFileInfo(ffmpegPath).size() == 16,
                "corrupted MZ ffmpeg.exe must be repaired back to embedded resource size");
    TEST_ASSERT(QFileInfo(ffprobePath).size() == 16,
                "outdated PE ffprobe.exe must be updated to embedded resource size");

    // Only yt-dlp.exe is user-updatable: preserve a structurally valid PE yt-dlp.exe,
    // but do NOT preserve a truncated yt-dlp.exe.
    const QString ytDlpPath = QDir(targetDir).filePath(QStringLiteral("yt-dlp.exe"));
    createDummyFile(ytDlpPath, outdatedValidPe);
    TEST_ASSERT(EmbeddedToolsManager::extractResourceIfMissing(101, ytDlpPath),
                "extractResourceIfMissing on valid yt-dlp.exe must succeed");
    {
        QFile checkYt(ytDlpPath);
        TEST_ASSERT(checkYt.open(QIODevice::ReadOnly), "open valid yt-dlp.exe");
        TEST_ASSERT(checkYt.readAll() == outdatedValidPe,
                    "structurally valid user-updated yt-dlp.exe must be preserved");
    }

    const QByteArray truncatedPe = outdatedValidPe.left(300);
    createDummyFile(ytDlpPath, truncatedPe);
    TEST_ASSERT(EmbeddedToolsManager::extractResourceIfMissing(101, ytDlpPath),
                "extractResourceIfMissing on truncated yt-dlp.exe must succeed");
    TEST_ASSERT(QFileInfo(ytDlpPath).size() == 16,
                "truncated yt-dlp.exe must NOT be preserved forever");
}

void testBlockedPathTriggersActionableWarning() {
    // 2a. Target parent path is a regular file -> mkpath fails
    {
        QTemporaryDir tempDir;
        QTemporaryDir emptyPathDir;
        TEST_ASSERT(tempDir.isValid() && emptyPathDir.isValid(), "temp dirs 2a");

        const QString blocker = QDir(tempDir.path()).filePath(QStringLiteral("not_a_dir"));
        createDummyFile(blocker, "blocker");
        const QString impossibleToolsDir = blocker + QStringLiteral("/bin");

        ScopedToolsEnv env(impossibleToolsDir, QDir::toNativeSeparators(emptyPathDir.path()));

        const StartupToolsCheckResult r = EmbeddedToolsManager::ensureToolsAvailable(true);
        TEST_ASSERT(!r.ok && r.hadEmbeddedResources && r.extractionFailed,
                    "blocked mkpath must report extraction failure");
        TEST_ASSERT(!r.warningTitle.isEmpty(), "warningTitle must be set");
        TEST_ASSERT(r.warningMessage.contains(QDir::toNativeSeparators(impossibleToolsDir)),
                    "warningMessage must name target folder");
        TEST_ASSERT(r.warningMessage.contains(QStringLiteral("права доступа")) &&
                    r.warningMessage.contains(QStringLiteral("антивирус")),
                    "warningMessage must mention permissions and antivirus");
    }

    // 2b. Target directory exists, but ffmpeg.exe path is occupied by a subdirectory -> open() fails
    {
        QTemporaryDir tempDir;
        QTemporaryDir emptyPathDir;
        TEST_ASSERT(tempDir.isValid() && emptyPathDir.isValid(), "temp dirs 2b");

        const QString targetDir = QDir(tempDir.path()).filePath(QStringLiteral("bin"));
        TEST_ASSERT(QDir().mkpath(QDir(targetDir).filePath(QStringLiteral("ffmpeg.exe"))),
                    "failed to create directory obstructing ffmpeg.exe");

        ScopedToolsEnv env(targetDir, QDir::toNativeSeparators(emptyPathDir.path()));

        const StartupToolsCheckResult r = EmbeddedToolsManager::ensureToolsAvailable(true);
        TEST_ASSERT(!r.ok && r.hadEmbeddedResources && r.extractionFailed,
                    "obstructed ffmpeg.exe must report extraction failure");
        TEST_ASSERT(r.warningMessage.contains(QDir::toNativeSeparators(targetDir)),
                    "warningMessage must name target folder on write failure");
        TEST_ASSERT(r.warningMessage.contains(QStringLiteral("ffmpeg.exe")),
                    "warningMessage must state which file failed");
        TEST_ASSERT(r.warningMessage.contains(QStringLiteral("права доступа")) &&
                    r.warningMessage.contains(QStringLiteral("антивирус")),
                    "warningMessage must mention permissions and antivirus");
    }
}

void testNoEmbedBuildBehavior() {
    // 3a. No-embed build (allowEmbedded=false) with ffmpeg.exe & ffprobe.exe on PATH -> NO warning
    {
        QTemporaryDir toolsDir;
        QTemporaryDir pathDir;
        TEST_ASSERT(toolsDir.isValid() && pathDir.isValid(), "temp dirs 3a");
        createDummyFile(QDir(pathDir.path()).filePath(QStringLiteral("ffmpeg.exe")), "MZ");
        createDummyFile(QDir(pathDir.path()).filePath(QStringLiteral("ffprobe.exe")), "MZ");

        ScopedToolsEnv env(toolsDir.path(), QDir::toNativeSeparators(pathDir.path()));

        const StartupToolsCheckResult r = EmbeddedToolsManager::ensureToolsAvailable(false);
        TEST_ASSERT(r.ok && !r.hadEmbeddedResources && !r.extractionFailed && r.toolsFound,
                    "no-embed build with tools on PATH must succeed silently");
        TEST_ASSERT(r.warningMessage.isEmpty(),
                    "no-embed build must NOT warn when ffmpeg/ffprobe are on PATH");
    }

    // 3b. No-embed build (allowEmbedded=false) with NO ffmpeg/ffprobe anywhere -> clear Russian warning naming <appDir>\tools
    {
        QTemporaryDir toolsDir;
        QTemporaryDir appDir;
        QTemporaryDir emptyPathDir;
        TEST_ASSERT(toolsDir.isValid() && appDir.isValid() && emptyPathDir.isValid(), "temp dirs 3b");

        ScopedToolsEnv env(toolsDir.path(), QDir::toNativeSeparators(emptyPathDir.path()), appDir.path());

        const StartupToolsCheckResult r = EmbeddedToolsManager::ensureToolsAvailable(false);
        TEST_ASSERT(!r.ok && !r.hadEmbeddedResources && !r.extractionFailed && !r.toolsFound,
                    "no-embed build without any ffmpeg/ffprobe must report missing tools");
        TEST_ASSERT(!r.warningTitle.isEmpty() && !r.warningMessage.isEmpty(),
                    "missing tools in no-embed build must produce a clear Russian warning");
        const QString expectedAppTools = QDir::toNativeSeparators(QDir(appDir.path()).filePath(QStringLiteral("tools")));
        TEST_ASSERT(r.warningMessage.contains(expectedAppTools),
                    "missing tools warning must name expected <appDir>\\tools folder: " + r.warningMessage.toStdString());
    }

    // 3c. No-embed build (allowEmbedded=false) with <appDir>/tools/ffmpeg.exe + ffprobe.exe -> silent OK, no AppData mkpath
    {
        QTemporaryDir sandbox;
        QTemporaryDir emptyPathDir;
        TEST_ASSERT(sandbox.isValid() && emptyPathDir.isValid(), "temp dirs 3c");
        const QString appDir = QDir(sandbox.path()).filePath(QStringLiteral("app"));
        const QString appToolsDir = QDir(appDir).filePath(QStringLiteral("tools"));
        const QString uncreatedAppData = QDir(sandbox.path()).filePath(QStringLiteral("uncreated_appdata/bin"));
        TEST_ASSERT(QDir().mkpath(appToolsDir), "mkpath 3c appToolsDir");
        createDummyFile(QDir(appToolsDir).filePath(QStringLiteral("ffmpeg.exe")), "MZ");
        createDummyFile(QDir(appToolsDir).filePath(QStringLiteral("ffprobe.exe")), "MZ");

        ScopedToolsEnv env(uncreatedAppData, QDir::toNativeSeparators(emptyPathDir.path()), appDir);

        const StartupToolsCheckResult r = EmbeddedToolsManager::ensureToolsAvailable(false);
        TEST_ASSERT(r.ok && !r.hadEmbeddedResources && !r.extractionFailed && r.toolsFound,
                    "no-embed build with <appDir>/tools/ffmpeg+ffprobe must succeed silently");
        TEST_ASSERT(r.warningMessage.isEmpty(),
                    "no-embed build must NOT warn when <appDir>/tools/ffmpeg+ffprobe are present");
        TEST_ASSERT(!QDir(uncreatedAppData).exists(),
                    "ensureToolsAvailable(false) must NOT create legacy AppData/bin folder");
    }
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    try {
        testWritableExtractionProducesNoWarning();
        testBlockedPathTriggersActionableWarning();
        testNoEmbedBuildBehavior();
        std::cout << "STARTUP TOOLS EXTRACTION TEST PASSED" << std::endl;
        return 0;
    } catch (const TestFailure &failure) {
        std::cerr << "FAIL: " << failure.what() << std::endl;
        return 1;
    }
}
