// Deterministic unit tests for CommandBuilder arguments (--encoding utf-8, --js-runtimes)
// and ProcessRunner's friendly Russian missing-JS-runtime hint.

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimer>
#include <iostream>
#include "CommandBuilder.h"
#include "ProcessRunner.h"
#include "test_helpers.h"

namespace {

const QString kExpectedHint = QStringLiteral(
    "Не найден Node.js или Deno: часть видео с YouTube может не скачаться (ошибка 403). "
    "Установите Node.js с nodejs.org и перезапустите программу.");

struct ScopedPathEnv {
    QByteArray oldPath;
    QByteArray oldPathExt;
    bool hadPathExt = false;

    explicit ScopedPathEnv(const QString &newPath) {
        oldPath = qgetenv("PATH");
        hadPathExt = qEnvironmentVariableIsSet("PATHEXT");
        oldPathExt = qgetenv("PATHEXT");
        qputenv("PATH", QFile::encodeName(newPath));
        qputenv("PATHEXT", QByteArray(".COM;.EXE;.BAT;.CMD"));
    }

    ~ScopedPathEnv() {
        qputenv("PATH", oldPath);
        if (hadPathExt) {
            qputenv("PATHEXT", oldPathExt);
        } else {
            qunsetenv("PATHEXT");
        }
    }
};

void createStubExe(const QString &dirPath, const QString &fileName) {
    QFile f(QDir(dirPath).filePath(fileName));
    TEST_ASSERT(f.open(QIODevice::WriteOnly | QIODevice::Truncate),
                "cannot create stub exe: " + fileName.toStdString());
    f.write("MZ");
    f.close();
}

void checkEncodingArgs(DownloadMode mode, const char *modeName, const QString &outDir) {
    const QStringList args = CommandBuilder::buildCommand(
        "https://example.com/v", "360p", mode, outDir, "", "", "");
    const int idx = args.indexOf("--encoding");
    TEST_ASSERT(idx >= 0, std::string("--encoding missing for mode ") + modeName);
    TEST_ASSERT(idx + 1 < args.size(), std::string("--encoding has no value for mode ") + modeName);
    TEST_ASSERT(args[idx + 1] == "utf-8",
                std::string("--encoding value is not utf-8 for mode ") + modeName +
                ": got " + args[idx + 1].toStdString());
}

void testJsRuntimeDetectionArgs(const QString &outDir) {
    // 1. Stub node.exe only on PATH -> --js-runtimes node:<path> MUST be present
    {
        QTemporaryDir binDir;
        TEST_ASSERT(binDir.isValid(), "binDir node");
        createStubExe(binDir.path(), QStringLiteral("node.exe"));
        ScopedPathEnv env(QDir::toNativeSeparators(binDir.path()));

        TEST_ASSERT(CommandBuilder::hasDetectedJsRuntime(), "node.exe must be detected");
        const QStringList args = CommandBuilder::buildCommand(
            "https://www.youtube.com/watch?v=jNQXAC9IVRw", "360p", DownloadMode::Video, outDir);
        const int idx = args.indexOf(QStringLiteral("--js-runtimes"));
        TEST_ASSERT(idx >= 0 && idx + 1 < args.size(), "--js-runtimes missing when node.exe is on PATH");
        const QString val = args[idx + 1];
        const QString expected = QStringLiteral("node:%1").arg(
            QDir::toNativeSeparators(QDir(binDir.path()).filePath(QStringLiteral("node.exe"))));
        TEST_ASSERT(val.compare(expected, Qt::CaseInsensitive) == 0,
                    "unexpected --js-runtimes value: got " + val.toStdString() +
                    ", expected " + expected.toStdString());
    }

    // 2. Empty PATH (neither node nor deno) -> --js-runtimes MUST be absent
    {
        QTemporaryDir emptyBinDir;
        TEST_ASSERT(emptyBinDir.isValid(), "emptyBinDir");
        ScopedPathEnv env(QDir::toNativeSeparators(emptyBinDir.path()));

        TEST_ASSERT(!CommandBuilder::hasDetectedJsRuntime(), "no runtime should be detected on empty PATH");
        const QStringList args = CommandBuilder::buildCommand(
            "https://www.youtube.com/watch?v=jNQXAC9IVRw", "360p", DownloadMode::Video, outDir);
        TEST_ASSERT(!args.contains(QStringLiteral("--js-runtimes")),
                    "--js-runtimes must be absent when neither node nor deno is on PATH");
    }

    // 3a. Stub deno.exe only on PATH -> rely on yt-dlp default (flag absent, runtime detected)
    {
        QTemporaryDir denoDir;
        TEST_ASSERT(denoDir.isValid(), "denoDir");
        createStubExe(denoDir.path(), QStringLiteral("deno.exe"));
        ScopedPathEnv env(QDir::toNativeSeparators(denoDir.path()));

        TEST_ASSERT(CommandBuilder::hasDetectedJsRuntime(), "deno.exe must be detected");
        const QStringList args = CommandBuilder::buildCommand(
            "https://www.youtube.com/watch?v=jNQXAC9IVRw", "360p", DownloadMode::Video, outDir);
        TEST_ASSERT(!args.contains(QStringLiteral("--js-runtimes")),
                    "--js-runtimes must be absent when deno.exe is on PATH");
    }

    // 3b. Both deno.exe and node.exe on PATH -> deno wins, rely on yt-dlp default (flag absent)
    {
        QTemporaryDir bothDir;
        TEST_ASSERT(bothDir.isValid(), "bothDir");
        createStubExe(bothDir.path(), QStringLiteral("deno.exe"));
        createStubExe(bothDir.path(), QStringLiteral("node.exe"));
        ScopedPathEnv env(QDir::toNativeSeparators(bothDir.path()));

        TEST_ASSERT(CommandBuilder::hasDetectedJsRuntime(), "deno+node must be detected");
        const QStringList args = CommandBuilder::buildCommand(
            "https://www.youtube.com/watch?v=jNQXAC9IVRw", "360p", DownloadMode::Video, outDir);
        TEST_ASSERT(!args.contains(QStringLiteral("--js-runtimes")),
                    "--js-runtimes must be absent when deno.exe is preferred over node.exe");
    }
}

QStringList runFakeScenario(const QString &fakeExe, const QString &scenario, const QString &outDir) {
    ProcessRunner runner;
    QStringList logs;
    bool finished = false;
    QEventLoop loop;

    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        logs.append(line);
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool, int) {
        finished = true;
        loop.quit();
    });

    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(10000);

    runner.startDownload({fakeExe, scenario, outDir}, outDir);
    if (!finished) {
        loop.exec();
    }
    TEST_ASSERT(finished, "fake yt-dlp scenario timed out: " + scenario.toStdString());
    return logs;
}

void testFriendlyJsRuntimeHint(const QString &fakeExe) {
    // 4. Fake yt-dlp prints the English JS runtime warning twice + 403 -> raw warning hidden,
    //    friendly Russian line appears EXACTLY ONCE.
    {
        QTemporaryDir outDir;
        QTemporaryDir emptyBinDir;
        TEST_ASSERT(outDir.isValid() && emptyBinDir.isValid(), "temp dirs for warning test");
        ScopedPathEnv env(QDir::toNativeSeparators(emptyBinDir.path()));

        const QStringList logs = runFakeScenario(fakeExe, QStringLiteral("js-runtime-warning-twice"), outDir.path());
        int rawCount = 0;
        int friendlyCount = 0;
        for (const QString &l : logs) {
            if (l.contains(QStringLiteral("No supported JavaScript runtime"), Qt::CaseInsensitive)) {
                rawCount++;
            }
            if (l == kExpectedHint) {
                friendlyCount++;
            }
        }
        TEST_ASSERT(rawCount == 0, "raw English JS runtime warning must remain hidden");
        TEST_ASSERT(friendlyCount == 1,
                    "friendly Russian hint must appear exactly once, got " + std::to_string(friendlyCount));
    }

    // 5a. YouTube HTTP 403 without the warning line and without Node/Deno -> friendly hint appears once
    {
        QTemporaryDir outDir;
        QTemporaryDir emptyBinDir;
        TEST_ASSERT(outDir.isValid() && emptyBinDir.isValid(), "temp dirs for 403 no-runtime test");
        ScopedPathEnv env(QDir::toNativeSeparators(emptyBinDir.path()));

        const QStringList logs = runFakeScenario(fakeExe, QStringLiteral("youtube-403-no-warning"), outDir.path());
        int friendlyCount = 0;
        for (const QString &l : logs) {
            if (l == kExpectedHint) {
                friendlyCount++;
            }
        }
        TEST_ASSERT(friendlyCount == 1,
                    "friendly hint on YouTube 403 without runtime must appear once, got " +
                    std::to_string(friendlyCount));
    }

    // 5b. YouTube HTTP 403 without the warning line when node.exe IS on PATH -> friendly hint NOT emitted
    {
        QTemporaryDir outDir;
        QTemporaryDir nodeBinDir;
        TEST_ASSERT(outDir.isValid() && nodeBinDir.isValid(), "temp dirs for 403 with-node test");
        createStubExe(nodeBinDir.path(), QStringLiteral("node.exe"));
        ScopedPathEnv env(QDir::toNativeSeparators(nodeBinDir.path()));

        const QStringList logs = runFakeScenario(fakeExe, QStringLiteral("youtube-403-no-warning"), outDir.path());
        int friendlyCount = 0;
        for (const QString &l : logs) {
            if (l == kExpectedHint) {
                friendlyCount++;
            }
        }
        TEST_ASSERT(friendlyCount == 0,
                    "friendly hint must NOT appear on 403 when a JS runtime is detected, got " +
                    std::to_string(friendlyCount));
    }
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    try {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");

        checkEncodingArgs(DownloadMode::Video, "Video", tempDir.path());
        checkEncodingArgs(DownloadMode::Audio, "Audio", tempDir.path());
        checkEncodingArgs(DownloadMode::Thumbnail, "Thumbnail", tempDir.path());

        testJsRuntimeDetectionArgs(tempDir.path());

        if (argc >= 2) {
            testFriendlyJsRuntimeHint(QString::fromLocal8Bit(argv[1]));
        } else {
            TEST_ASSERT(false, "expected path to FakeYtDlp.exe as argv[1]");
        }

        std::cout << "COMMAND BUILDER ARGS TEST PASSED" << std::endl;
        return 0;
    } catch (const TestFailure &failure) {
        std::cerr << "FAIL: " << failure.what() << std::endl;
        return 1;
    }
}
