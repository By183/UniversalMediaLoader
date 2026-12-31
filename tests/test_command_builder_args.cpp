// Deterministic unit tests for CommandBuilder arguments (--encoding utf-8, --js-runtimes)
// and ProcessRunner's friendly Russian missing-JS-runtime hint.

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTimer>
#include <iostream>
#include "CommandBuilder.h"
#include "ProcessRunner.h"
#include "test_helpers.h"

namespace {

const QString kExpectedHint = QStringLiteral(
    "Не найден JS-рантайм (проверьте наличие tools\\qjs.exe в папке программы "
    "или установите Node.js / Deno): часть видео с YouTube может не скачаться (ошибка 403).");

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

struct ScopedAppDirEnv {
    QByteArray oldAppDir;
    bool hadAppDir = false;

    explicit ScopedAppDirEnv(const QString &newAppDir) {
        hadAppDir = qEnvironmentVariableIsSet("UML_APP_DIR");
        oldAppDir = qgetenv("UML_APP_DIR");
        qputenv("UML_APP_DIR", QFile::encodeName(newAppDir));
    }

    ~ScopedAppDirEnv() {
        if (hadAppDir) {
            qputenv("UML_APP_DIR", oldAppDir);
        } else {
            qunsetenv("UML_APP_DIR");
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
    // 1a. Bundled tools/qjs.exe present + empty PATH -> --no-js-runtimes --js-runtimes quickjs:<path>
    {
        QTemporaryDir appDir;
        QTemporaryDir emptyBinDir;
        TEST_ASSERT(appDir.isValid() && emptyBinDir.isValid(), "bundled qjs temp dirs");
        TEST_ASSERT(QDir(appDir.path()).mkpath(QStringLiteral("tools")), "mkpath tools");
        const QString toolsDir = QDir(appDir.path()).filePath(QStringLiteral("tools"));
        createStubExe(toolsDir, QStringLiteral("qjs.exe"));

        ScopedAppDirEnv appEnv(QDir::toNativeSeparators(appDir.path()));
        ScopedPathEnv pathEnv(QDir::toNativeSeparators(emptyBinDir.path()));

        const QString expectedQjsPath = QDir::toNativeSeparators(
            QFileInfo(QDir(toolsDir).filePath(QStringLiteral("qjs.exe"))).absoluteFilePath());
        TEST_ASSERT(CommandBuilder::hasDetectedJsRuntime(), "bundled qjs.exe must be detected");
        TEST_ASSERT(CommandBuilder::findBundledJsRuntimePath().compare(expectedQjsPath, Qt::CaseInsensitive) == 0,
                    "unexpected bundled qjs path: got " + CommandBuilder::findBundledJsRuntimePath().toStdString());

        const QStringList args = CommandBuilder::buildCommand(
            "https://www.youtube.com/watch?v=jNQXAC9IVRw", "360p", DownloadMode::Video, outDir);
        const int idx = args.indexOf(QStringLiteral("--js-runtimes"));
        TEST_ASSERT(idx >= 1 && idx + 1 < args.size(), "--js-runtimes missing when bundled qjs.exe exists");
        TEST_ASSERT(args[idx - 1] == QStringLiteral("--no-js-runtimes"),
                    "--no-js-runtimes must precede --js-runtimes quickjs:...");
        const QString expectedArg = QStringLiteral("quickjs:%1").arg(expectedQjsPath);
        TEST_ASSERT(args[idx + 1].compare(expectedArg, Qt::CaseInsensitive) == 0,
                    "unexpected --js-runtimes value for bundled qjs: got " + args[idx + 1].toStdString() +
                    ", expected " + expectedArg.toStdString());
    }

    // 1b. Bundled tools/qjs.exe present + BOTH deno.exe and node.exe on PATH -> bundled qjs.exe STILL wins
    {
        QTemporaryDir appDir;
        QTemporaryDir bothBinDir;
        TEST_ASSERT(appDir.isValid() && bothBinDir.isValid(), "bundled vs path temp dirs");
        TEST_ASSERT(QDir(appDir.path()).mkpath(QStringLiteral("tools")), "mkpath tools (override)");
        const QString toolsDir = QDir(appDir.path()).filePath(QStringLiteral("tools"));
        createStubExe(toolsDir, QStringLiteral("qjs.exe"));
        createStubExe(bothBinDir.path(), QStringLiteral("deno.exe"));
        createStubExe(bothBinDir.path(), QStringLiteral("node.exe"));

        ScopedAppDirEnv appEnv(QDir::toNativeSeparators(appDir.path()));
        ScopedPathEnv pathEnv(QDir::toNativeSeparators(bothBinDir.path()));

        TEST_ASSERT(CommandBuilder::hasDetectedJsRuntime(), "bundled qjs + path must be detected");
        const QStringList args = CommandBuilder::buildCommand(
            "https://www.youtube.com/watch?v=jNQXAC9IVRw", "360p", DownloadMode::Video, outDir);
        const int idx = args.indexOf(QStringLiteral("--js-runtimes"));
        TEST_ASSERT(idx >= 1 && idx + 1 < args.size(), "--js-runtimes missing when bundled qjs overrides PATH");
        TEST_ASSERT(args[idx - 1] == QStringLiteral("--no-js-runtimes"),
                    "--no-js-runtimes must precede --js-runtimes when bundled qjs overrides deno/node");
        const QString expectedQjsPath = QDir::toNativeSeparators(
            QFileInfo(QDir(toolsDir).filePath(QStringLiteral("qjs.exe"))).absoluteFilePath());
        const QString expectedArg = QStringLiteral("quickjs:%1").arg(expectedQjsPath);
        TEST_ASSERT(args[idx + 1].compare(expectedArg, Qt::CaseInsensitive) == 0,
                    "bundled qjs must override deno/node on PATH: got " + args[idx + 1].toStdString());
    }

    // 2. Bundled tools/qjs.exe missing + stub node.exe only on PATH -> --js-runtimes node:<path> MUST be present
    {
        QTemporaryDir emptyAppDir;
        QTemporaryDir binDir;
        TEST_ASSERT(emptyAppDir.isValid() && binDir.isValid(), "binDir node");
        createStubExe(binDir.path(), QStringLiteral("node.exe"));
        ScopedAppDirEnv appEnv(QDir::toNativeSeparators(emptyAppDir.path()));
        ScopedPathEnv env(QDir::toNativeSeparators(binDir.path()));

        TEST_ASSERT(CommandBuilder::findBundledJsRuntimePath().isEmpty(), "no bundled qjs expected");
        TEST_ASSERT(CommandBuilder::hasDetectedJsRuntime(), "node.exe must be detected");
        const QStringList args = CommandBuilder::buildCommand(
            "https://www.youtube.com/watch?v=jNQXAC9IVRw", "360p", DownloadMode::Video, outDir);
        TEST_ASSERT(!args.contains(QStringLiteral("--no-js-runtimes")),
                    "--no-js-runtimes must not be passed for node fallback");
        const int idx = args.indexOf(QStringLiteral("--js-runtimes"));
        TEST_ASSERT(idx >= 0 && idx + 1 < args.size(), "--js-runtimes missing when node.exe is on PATH");
        const QString val = args[idx + 1];
        const QString expected = QStringLiteral("node:%1").arg(
            QDir::toNativeSeparators(QDir(binDir.path()).filePath(QStringLiteral("node.exe"))));
        TEST_ASSERT(val.compare(expected, Qt::CaseInsensitive) == 0,
                    "unexpected --js-runtimes value: got " + val.toStdString() +
                    ", expected " + expected.toStdString());
    }

    // 3. Bundled tools/qjs.exe missing + empty PATH (neither node nor deno) -> --js-runtimes MUST be absent
    {
        QTemporaryDir emptyAppDir;
        QTemporaryDir emptyBinDir;
        TEST_ASSERT(emptyAppDir.isValid() && emptyBinDir.isValid(), "emptyBinDir");
        ScopedAppDirEnv appEnv(QDir::toNativeSeparators(emptyAppDir.path()));
        ScopedPathEnv env(QDir::toNativeSeparators(emptyBinDir.path()));

        TEST_ASSERT(!CommandBuilder::hasDetectedJsRuntime(), "no runtime should be detected on empty PATH");
        const QStringList args = CommandBuilder::buildCommand(
            "https://www.youtube.com/watch?v=jNQXAC9IVRw", "360p", DownloadMode::Video, outDir);
        TEST_ASSERT(!args.contains(QStringLiteral("--no-js-runtimes")),
                    "--no-js-runtimes must be absent when no runtime is available");
        TEST_ASSERT(!args.contains(QStringLiteral("--js-runtimes")),
                    "--js-runtimes must be absent when neither bundled qjs nor node/deno is available");
    }

    // 4a. Bundled tools/qjs.exe missing + stub deno.exe only on PATH -> rely on yt-dlp default (flag absent)
    {
        QTemporaryDir emptyAppDir;
        QTemporaryDir denoDir;
        TEST_ASSERT(emptyAppDir.isValid() && denoDir.isValid(), "denoDir");
        createStubExe(denoDir.path(), QStringLiteral("deno.exe"));
        ScopedAppDirEnv appEnv(QDir::toNativeSeparators(emptyAppDir.path()));
        ScopedPathEnv env(QDir::toNativeSeparators(denoDir.path()));

        TEST_ASSERT(CommandBuilder::hasDetectedJsRuntime(), "deno.exe must be detected");
        const QStringList args = CommandBuilder::buildCommand(
            "https://www.youtube.com/watch?v=jNQXAC9IVRw", "360p", DownloadMode::Video, outDir);
        TEST_ASSERT(!args.contains(QStringLiteral("--no-js-runtimes")),
                    "--no-js-runtimes must be absent when falling back to deno.exe on PATH");
        TEST_ASSERT(!args.contains(QStringLiteral("--js-runtimes")),
                    "--js-runtimes must be absent when deno.exe is on PATH");
    }

    // 4b. Bundled tools/qjs.exe missing + both deno.exe and node.exe on PATH -> deno wins (flag absent)
    {
        QTemporaryDir emptyAppDir;
        QTemporaryDir bothDir;
        TEST_ASSERT(emptyAppDir.isValid() && bothDir.isValid(), "bothDir");
        createStubExe(bothDir.path(), QStringLiteral("deno.exe"));
        createStubExe(bothDir.path(), QStringLiteral("node.exe"));
        ScopedAppDirEnv appEnv(QDir::toNativeSeparators(emptyAppDir.path()));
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
    // 5a. Fake yt-dlp prints the English JS runtime warning twice + 403 -> raw warning hidden,
    //     friendly Russian line appears EXACTLY ONCE.
    {
        QTemporaryDir outDir;
        QTemporaryDir emptyAppDir;
        QTemporaryDir emptyBinDir;
        TEST_ASSERT(outDir.isValid() && emptyAppDir.isValid() && emptyBinDir.isValid(), "temp dirs for warning test");
        ScopedAppDirEnv appEnv(QDir::toNativeSeparators(emptyAppDir.path()));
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

    // 5b. YouTube HTTP 403 without the warning line and without any runtime -> friendly hint appears once
    {
        QTemporaryDir outDir;
        QTemporaryDir emptyAppDir;
        QTemporaryDir emptyBinDir;
        TEST_ASSERT(outDir.isValid() && emptyAppDir.isValid() && emptyBinDir.isValid(), "temp dirs for 403 no-runtime test");
        ScopedAppDirEnv appEnv(QDir::toNativeSeparators(emptyAppDir.path()));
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

    // 5c. YouTube HTTP 403 without the warning line when bundled tools/qjs.exe IS present (empty PATH) -> NOT emitted
    {
        QTemporaryDir outDir;
        QTemporaryDir appDir;
        QTemporaryDir emptyBinDir;
        TEST_ASSERT(outDir.isValid() && appDir.isValid() && emptyBinDir.isValid(), "temp dirs for 403 with-bundled-qjs test");
        TEST_ASSERT(QDir(appDir.path()).mkpath(QStringLiteral("tools")), "mkpath tools for 403 test");
        createStubExe(QDir(appDir.path()).filePath(QStringLiteral("tools")), QStringLiteral("qjs.exe"));
        ScopedAppDirEnv appEnv(QDir::toNativeSeparators(appDir.path()));
        ScopedPathEnv env(QDir::toNativeSeparators(emptyBinDir.path()));

        const QStringList logs = runFakeScenario(fakeExe, QStringLiteral("youtube-403-no-warning"), outDir.path());
        int friendlyCount = 0;
        for (const QString &l : logs) {
            if (l == kExpectedHint) {
                friendlyCount++;
            }
        }
        TEST_ASSERT(friendlyCount == 0,
                    "friendly hint must NOT appear on 403 when bundled tools/qjs.exe is present, got " +
                    std::to_string(friendlyCount));
    }

    // 5d. YouTube HTTP 403 without the warning line when node.exe IS on PATH -> friendly hint NOT emitted
    {
        QTemporaryDir outDir;
        QTemporaryDir emptyAppDir;
        QTemporaryDir nodeBinDir;
        TEST_ASSERT(outDir.isValid() && emptyAppDir.isValid() && nodeBinDir.isValid(), "temp dirs for 403 with-node test");
        createStubExe(nodeBinDir.path(), QStringLiteral("node.exe"));
        ScopedAppDirEnv appEnv(QDir::toNativeSeparators(emptyAppDir.path()));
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

void testQualitySelectionArgs(const QString &outDir) {
    struct QualityCase {
        const char *option;
        const char *expectedFormat;
    };
    const QualityCase cases[] = {
        {"max",   "bestvideo+bestaudio/best"},
        {"MAX",   "bestvideo+bestaudio/best"},
        {"Макс",  "bestvideo+bestaudio/best"},
        {"1080p", "bestvideo[aspect_ratio>=1][height<=1080]+bestaudio/bestvideo[aspect_ratio<1][width<=1080]+bestaudio/bestvideo[height<=1080][width<=?1080]+bestaudio/bestvideo[width<=1080][height<=?1080]+bestaudio/best[aspect_ratio>=1][height<=1080]/best[aspect_ratio<1][width<=1080]/best[height<=?1080][width<=?1080]"},
        {"720p",  "bestvideo[aspect_ratio>=1][height<=720]+bestaudio/bestvideo[aspect_ratio<1][width<=720]+bestaudio/bestvideo[height<=720][width<=?720]+bestaudio/bestvideo[width<=720][height<=?720]+bestaudio/best[aspect_ratio>=1][height<=720]/best[aspect_ratio<1][width<=720]/best[height<=?720][width<=?720]"},
        {"480p",  "bestvideo[aspect_ratio>=1][height<=480]+bestaudio/bestvideo[aspect_ratio<1][width<=480]+bestaudio/bestvideo[height<=480][width<=?480]+bestaudio/bestvideo[width<=480][height<=?480]+bestaudio/best[aspect_ratio>=1][height<=480]/best[aspect_ratio<1][width<=480]/best[height<=?480][width<=?480]"},
        {"360p",  "bestvideo[aspect_ratio>=1][height<=360]+bestaudio/bestvideo[aspect_ratio<1][width<=360]+bestaudio/bestvideo[height<=360][width<=?360]+bestaudio/bestvideo[width<=360][height<=?360]+bestaudio/best[aspect_ratio>=1][height<=360]/best[aspect_ratio<1][width<=360]/best[height<=?360][width<=?360]"},
        {"",      "bestvideo+bestaudio/best"},
    };

    for (const auto &tc : cases) {
        const QStringList args = CommandBuilder::buildCommand(
            QStringLiteral("https://example.com/watch?v=sample"),
            QString::fromUtf8(tc.option),
            DownloadMode::Video,
            outDir);

        const int fIdx = args.indexOf(QStringLiteral("-f"));
        TEST_ASSERT(fIdx >= 0 && fIdx + 1 < args.size(),
                    std::string("-f missing for quality ") + tc.option);
        TEST_ASSERT(args[fIdx + 1] == QString::fromLatin1(tc.expectedFormat),
                    std::string("unexpected -f for quality ") + tc.option +
                    ": got " + args[fIdx + 1].toStdString());

        const int sIdx = args.indexOf(QStringLiteral("-S"));
        TEST_ASSERT(sIdx >= 0 && sIdx + 1 < args.size(),
                    std::string("-S missing for quality ") + tc.option);
        const QStringList sortTokens = args[sIdx + 1].split(',', Qt::SkipEmptyParts);
        const int resIdx = sortTokens.indexOf(QStringLiteral("res"));
        const int fpsIdx = sortTokens.indexOf(QStringLiteral("fps"));
        const int protoIdx = sortTokens.indexOf(QStringLiteral("proto"));
        const int aextIdx = sortTokens.indexOf(QStringLiteral("aext:m4a"));
        const int brIdx = sortTokens.indexOf(QStringLiteral("br"));
        TEST_ASSERT(resIdx >= 0 && fpsIdx >= 0 && protoIdx >= 0 && aextIdx >= 0 && brIdx >= 0,
                    std::string("-S must include res,fps,proto,aext:m4a,br for quality ") + tc.option +
                    ": got " + args[sIdx + 1].toStdString());
        TEST_ASSERT(resIdx < fpsIdx && fpsIdx < protoIdx && protoIdx < aextIdx && aextIdx < brIdx,
                    std::string("-S must rank res < fps < proto < aext:m4a < br for quality ") + tc.option +
                    ": got " + args[sIdx + 1].toStdString());
    }

    // Audio and Thumbnail modes must not pass video format sort flags.
    for (DownloadMode mode : {DownloadMode::Audio, DownloadMode::Thumbnail}) {
        const QStringList args = CommandBuilder::buildCommand(
            QStringLiteral("https://example.com/watch?v=sample"),
            QStringLiteral("1080p"),
            mode,
            outDir);
        TEST_ASSERT(!args.contains(QStringLiteral("-S")),
                    "-S must not be passed for non-video modes");
    }
}

void testCropOutputFilenameArgs(const QString &outDir) {
    auto extractOutputArg = [](const QStringList &args) -> QString {
        const int idx = args.indexOf(QStringLiteral("-o"));
        TEST_ASSERT(idx >= 0 && idx + 1 < args.size(), "-o argument missing");
        return args[idx + 1];
    };
    auto extractFileNamePart = [](const QString &fullTemplate) -> QString {
        const int sep = qMax(fullTemplate.lastIndexOf('\\'), fullTemplate.lastIndexOf('/'));
        return (sep >= 0) ? fullTemplate.mid(sep + 1) : fullTemplate;
    };
    auto assertWindowsSafeFilename = [](const QString &fileNamePart) {
        // Strip yt-dlp template fields such as %(title)s or %(height& [{}p]|)s before checking
        // literal characters for Windows-invalid path characters.
        static const QRegularExpression ytDlpFieldRe(QStringLiteral(R"(%\([^)]*\)(?:\.\d+)?s)"));
        QString literalPart = fileNamePart;
        literalPart.remove(ytDlpFieldRe);
        const QString invalid = QStringLiteral(":*?\"<>|\\/");
        for (QChar ch : invalid) {
            TEST_ASSERT(!literalPart.contains(ch),
                        "output filename template contains invalid Windows char '" +
                        std::string(1, ch.toLatin1()) + "': " + fileNamePart.toStdString());
        }
    };

    const QString url = QStringLiteral("https://example.com/watch?v=sample");

    // 1. Video full vs cropped must produce distinct output templates, keeping --force-keyframes-at-cuts.
    const QStringList fullVideo = CommandBuilder::buildCommand(url, QStringLiteral("1080p"), DownloadMode::Video, outDir);
    const QStringList cropVideoA = CommandBuilder::buildCommand(url, QStringLiteral("1080p"), DownloadMode::Video, outDir,
                                                                QString(), QStringLiteral("00:05:00"), QStringLiteral("00:05:10"));
    const QStringList cropVideoB = CommandBuilder::buildCommand(url, QStringLiteral("1080p"), DownloadMode::Video, outDir,
                                                                QString(), QStringLiteral("00:05:10"), QStringLiteral("00:05:25"));
    const QString outFullVideo = extractOutputArg(fullVideo);
    const QString outCropA = extractOutputArg(cropVideoA);
    const QString outCropB = extractOutputArg(cropVideoB);

    TEST_ASSERT(outCropA != outFullVideo,
                "cropped video output must differ from full video output: " + outCropA.toStdString());
    TEST_ASSERT(outCropA != outCropB,
                "different crop ranges must produce distinct output paths");
    TEST_ASSERT(cropVideoA.contains(QStringLiteral("--force-keyframes-at-cuts")),
                "--force-keyframes-at-cuts must remain enabled when cropping");

    const QString nameCropA = extractFileNamePart(outCropA);
    assertWindowsSafeFilename(nameCropA);
    TEST_ASSERT(nameCropA.contains(QStringLiteral("[00-05-00_00-05-10]")),
                "cropped video filename must include Windows-safe range suffix: got " + nameCropA.toStdString());
    TEST_ASSERT(nameCropA.endsWith(QStringLiteral(".%(ext)s")),
                "cropped video filename must end with .%(ext)s: got " + nameCropA.toStdString());

    // 2. Open-ended ranges: start-only -> [00-05-00_end], end-only -> [00-00-00_00-15-00].
    const QStringList cropStartOnly = CommandBuilder::buildCommand(url, QStringLiteral("720p"), DownloadMode::Video, outDir,
                                                                   QString(), QStringLiteral("00:05:00"), QString());
    const QString nameStartOnly = extractFileNamePart(extractOutputArg(cropStartOnly));
    assertWindowsSafeFilename(nameStartOnly);
    TEST_ASSERT(nameStartOnly.contains(QStringLiteral("[00-05-00_end]")),
                "start-only crop must use _end suffix: got " + nameStartOnly.toStdString());

    const QStringList cropEndOnly = CommandBuilder::buildCommand(url, QStringLiteral("720p"), DownloadMode::Video, outDir,
                                                                 QString(), QString(), QStringLiteral("00:15:00"));
    const QString nameEndOnly = extractFileNamePart(extractOutputArg(cropEndOnly));
    assertWindowsSafeFilename(nameEndOnly);
    TEST_ASSERT(nameEndOnly.contains(QStringLiteral("[00-00-00_00-15-00]")),
                "end-only crop must use 00-00-00_ prefix: got " + nameEndOnly.toStdString());

    // 3. Audio full vs cropped must also produce distinct output templates.
    const QStringList fullAudio = CommandBuilder::buildCommand(url, QStringLiteral("360p"), DownloadMode::Audio, outDir);
    const QStringList cropAudio = CommandBuilder::buildCommand(url, QStringLiteral("360p"), DownloadMode::Audio, outDir,
                                                               QString(), QStringLiteral("00:01:00"), QStringLiteral("00:01:30"));
    const QString nameCropAudio = extractFileNamePart(extractOutputArg(cropAudio));
    assertWindowsSafeFilename(nameCropAudio);
    TEST_ASSERT(extractOutputArg(cropAudio) != extractOutputArg(fullAudio),
                "cropped audio output must differ from full audio output");
    TEST_ASSERT(nameCropAudio.contains(QStringLiteral("[00-01-00_00-01-30]")),
                "cropped audio filename must include range suffix: got " + nameCropAudio.toStdString());

    // 4. Explicit custom name must preserve name + conditional playlist index (no time-range suffix).
    const QStringList customCrop = CommandBuilder::buildCommand(url, QStringLiteral("1080p"), DownloadMode::Video, outDir,
                                                                QStringLiteral("my_clip"), QStringLiteral("00:05:00"), QStringLiteral("00:05:10"));
    const QString nameCustomCrop = extractFileNamePart(extractOutputArg(customCrop));
    TEST_ASSERT(nameCustomCrop == QStringLiteral("my_clip%(playlist_index&_{}|)s.%(ext)s"),
                "custom filename must preserve name with conditional playlist index when cropping: got " + nameCustomCrop.toStdString());
}

void testCropPreservesVideoStreamArgs(const QString &outDir) {
    const QString ytUrl = QStringLiteral("https://example.com/watch?v=sample");
    const QString twitchUrl = QStringLiteral("https://www.twitch.tv/videos/123456");

    // 1. All video qualities (cropped and full) must rank proto before br in -S
    //    so direct HTTPS/DASH streams are preferred over fragmented-MP4 HLS manifests
    //    (which lose their video stream under FFmpeg --download-sections).
    const QStringList qualities = {
        QStringLiteral("1080p"),
        QStringLiteral("720p"),
        QStringLiteral("480p"),
        QStringLiteral("360p"),
        QStringLiteral("best")
    };
    for (const QString &q : qualities) {
        for (bool cropped : {false, true}) {
            const QStringList args = CommandBuilder::buildCommand(
                ytUrl, q, DownloadMode::Video, outDir, QString(),
                cropped ? QStringLiteral("00:05:00") : QString(),
                cropped ? QStringLiteral("00:05:10") : QString());

            const int sIdx = args.indexOf(QStringLiteral("-S"));
            TEST_ASSERT(sIdx >= 0 && sIdx + 1 < args.size(),
                        "-S missing for video quality " + q.toStdString());
            const QStringList tokens = args[sIdx + 1].split(',', Qt::SkipEmptyParts);
            const int resIdx = tokens.indexOf(QStringLiteral("res"));
            const int fpsIdx = tokens.indexOf(QStringLiteral("fps"));
            const int protoIdx = tokens.indexOf(QStringLiteral("proto"));
            const int brIdx = tokens.indexOf(QStringLiteral("br"));

            TEST_ASSERT(resIdx >= 0 && fpsIdx >= 0 && protoIdx >= 0 && brIdx >= 0,
                        "-S must contain res,fps,proto,br for quality " + q.toStdString() +
                        ": got " + args[sIdx + 1].toStdString());
            TEST_ASSERT(resIdx < fpsIdx && fpsIdx < protoIdx && protoIdx < brIdx,
                        "-S must order res < fps < proto < br for quality " + q.toStdString() +
                        ": got " + args[sIdx + 1].toStdString());

            // Non-cropped and cropped video must both keep mp4 merge and thumbnail embedding.
            TEST_ASSERT(args.contains(QStringLiteral("--merge-output-format")),
                        "--merge-output-format missing");
            TEST_ASSERT(args.contains(QStringLiteral("--embed-thumbnail")),
                        "--embed-thumbnail missing for video");
            TEST_ASSERT(args.contains(QStringLiteral("--convert-thumbnails")),
                        "--convert-thumbnails missing for video");

            if (cropped) {
                TEST_ASSERT(args.contains(QStringLiteral("--download-sections")),
                            "--download-sections missing when cropped");
                TEST_ASSERT(args.contains(QStringLiteral("--force-keyframes-at-cuts")),
                            "--force-keyframes-at-cuts missing when cropped");
            } else {
                TEST_ASSERT(!args.contains(QStringLiteral("--download-sections")),
                            "--download-sections must not be passed for non-cropped video");
            }
        }
    }

    // 2. Twitch video crop also uses the same safe -S ordering and does not exclude HLS fallback.
    const QStringList twitchCrop = CommandBuilder::buildCommand(
        twitchUrl, QStringLiteral("1080p"), DownloadMode::Video, outDir, QString(),
        QStringLiteral("00:00:05"), QStringLiteral("00:00:15"));
    const int tsIdx = twitchCrop.indexOf(QStringLiteral("-S"));
    TEST_ASSERT(tsIdx >= 0 && tsIdx + 1 < twitchCrop.size() &&
                twitchCrop[tsIdx + 1] == QStringLiteral("res,fps,proto,aext:m4a,br"),
                "Twitch video crop must use -S res,fps,proto,aext:m4a,br");

    // 3. MP3 cover art flags remain intact for non-TikTok audio (full and cropped).
    for (bool cropped : {false, true}) {
        const QStringList audioArgs = CommandBuilder::buildCommand(
            ytUrl, QStringLiteral("1080p"), DownloadMode::Audio, outDir, QString(),
            cropped ? QStringLiteral("00:00:10") : QString(),
            cropped ? QStringLiteral("00:00:20") : QString());
        TEST_ASSERT(audioArgs.contains(QStringLiteral("-x")), "-x missing for audio");
        TEST_ASSERT(audioArgs.contains(QStringLiteral("mp3")), "mp3 missing for audio");
        TEST_ASSERT(audioArgs.contains(QStringLiteral("--embed-thumbnail")),
                    "--embed-thumbnail missing for MP3 cover art");
        TEST_ASSERT(audioArgs.contains(QStringLiteral("--convert-thumbnails")),
                    "--convert-thumbnails missing for MP3 cover art");
        TEST_ASSERT(!audioArgs.contains(QStringLiteral("-S")),
                    "-S must not be passed for Audio mode");
    }
}

void testMaxQualityAndConditionalHeightTemplate(const QString &outDir) {
    auto extractFileNamePart = [](const QStringList &args) -> QString {
        const int idx = args.indexOf(QStringLiteral("-o"));
        TEST_ASSERT(idx >= 0 && idx + 1 < args.size(), "-o argument missing");
        const QString fullTemplate = args[idx + 1];
        const int sep = qMax(fullTemplate.lastIndexOf('\\'), fullTemplate.lastIndexOf('/'));
        return (sep >= 0) ? fullTemplate.mid(sep + 1) : fullTemplate;
    };

    const QString url = QStringLiteral("https://example.com/watch?v=sample");

    // 1. Max quality tokens (internal "max", uppercase "MAX", UI alias "Макс") must select
    //    uncapped bestvideo+bestaudio/best with -S res,fps,proto,br and --merge-output-format mp4.
    const QStringList maxTokens = {
        QStringLiteral("max"),
        QStringLiteral("MAX"),
        QString::fromUtf8("Макс")
    };
    for (const QString &token : maxTokens) {
        for (bool cropped : {false, true}) {
            const QStringList args = CommandBuilder::buildCommand(
                url, token, DownloadMode::Video, outDir, QString(),
                cropped ? QStringLiteral("00:00:10") : QString(),
                cropped ? QStringLiteral("00:00:20") : QString());

            const int fIdx = args.indexOf(QStringLiteral("-f"));
            TEST_ASSERT(fIdx >= 0 && fIdx + 1 < args.size(), "-f missing for max quality");
            TEST_ASSERT(args[fIdx + 1] == QStringLiteral("bestvideo+bestaudio/best"),
                        "max quality must use uncapped bestvideo+bestaudio/best: got " +
                        args[fIdx + 1].toStdString());
            TEST_ASSERT(!args[fIdx + 1].contains(QStringLiteral("height<=")),
                        "max quality must not apply a height cap: got " +
                        args[fIdx + 1].toStdString());

            const int sIdx = args.indexOf(QStringLiteral("-S"));
            TEST_ASSERT(sIdx >= 0 && sIdx + 1 < args.size() &&
                        args[sIdx + 1] == QStringLiteral("res,fps,proto,aext:m4a,br"),
                        "max quality must use -S res,fps,proto,aext:m4a,br");

            const int mIdx = args.indexOf(QStringLiteral("--merge-output-format"));
            TEST_ASSERT(mIdx >= 0 && mIdx + 1 < args.size() &&
                        args[mIdx + 1] == QStringLiteral("mp4"),
                        "max quality must merge to mp4");
        }
    }

    // 2. Video output template must use conditional %(height& [{}p]|)s instead of raw [%(height)sp]
    //    so missing height metadata never produces "[NAp]" in filenames.
    for (const QString &q : {QStringLiteral("max"), QStringLiteral("1080p"), QStringLiteral("360p")}) {
        const QString fullName = extractFileNamePart(
            CommandBuilder::buildCommand(url, q, DownloadMode::Video, outDir));
        TEST_ASSERT(!fullName.contains(QStringLiteral("[%(height)sp]")),
                    "raw [%(height)sp] must not be used in video filename template: got " +
                    fullName.toStdString());
        TEST_ASSERT(fullName == QStringLiteral("%(title).120s%(height& [{}p]|)s.%(ext)s"),
                    "unexpected full video filename template for " + q.toStdString() +
                    ": got " + fullName.toStdString());

        const QString cropName = extractFileNamePart(
            CommandBuilder::buildCommand(url, q, DownloadMode::Video, outDir,
                                         QString(), QStringLiteral("00:00:10"), QStringLiteral("00:00:20")));
        TEST_ASSERT(!cropName.contains(QStringLiteral("[%(height)sp]")),
                    "raw [%(height)sp] must not be used in cropped video filename template: got " +
                    cropName.toStdString());
        TEST_ASSERT(cropName == QStringLiteral("%(title).120s%(height& [{}p]|)s [00-00-10_00-00-20].%(ext)s"),
                    "unexpected cropped video filename template for " + q.toStdString() +
                    ": got " + cropName.toStdString());
    }

    // 3. Audio, Thumbnail, and custom filename templates remain unchanged.
    TEST_ASSERT(extractFileNamePart(CommandBuilder::buildCommand(url, QStringLiteral("max"), DownloadMode::Audio, outDir)) ==
                QStringLiteral("%(title).120s.%(ext)s"),
                "audio filename template changed unexpectedly");
    TEST_ASSERT(extractFileNamePart(CommandBuilder::buildCommand(url, QStringLiteral("max"), DownloadMode::Thumbnail, outDir)) ==
                QStringLiteral("%(title).120s_preview.%(ext)s"),
                "thumbnail filename template changed unexpectedly");
    TEST_ASSERT(extractFileNamePart(CommandBuilder::buildCommand(url, QStringLiteral("max"), DownloadMode::Video, outDir, QStringLiteral("my_clip"))) ==
                QStringLiteral("my_clip%(playlist_index&_{}|)s.%(ext)s"),
                "custom filename template changed unexpectedly");
}


void testHostBasedPlatformDetection(const QString &outDir) {
    // 1. Real TikTok hosts (apex and subdomains) strip tracking query params and skip audio thumbnails.
    const QStringList realTikTokUrls = {
        QStringLiteral("https://www.tiktok.com/@sample/video/12345?is_from_webapp=1&sender_device=pc"),
        QStringLiteral("https://vm.tiktok.com/ZM0000000/?k=1"),
        QStringLiteral("https://tiktok.com/@sample/video/67890?ref=share")
    };
    for (const QString &u : realTikTokUrls) {
        const QStringList audioArgs = CommandBuilder::buildCommand(u, QStringLiteral("max"), DownloadMode::Audio, outDir);
        TEST_ASSERT(!audioArgs.last().contains('?'),
                    "real TikTok URL must strip query params: got " + audioArgs.last().toStdString());
        TEST_ASSERT(audioArgs.contains(QStringLiteral("--no-write-thumbnail")) &&
                    audioArgs.contains(QStringLiteral("--no-embed-thumbnail")),
                    "real TikTok audio must disable thumbnail embedding: " + u.toStdString());
    }

    // 2. Non-TikTok URLs mentioning "tiktok" in path, query, or lookalike host must NOT be treated as TikTok.
    const QStringList nonTikTokUrls = {
        QStringLiteral("https://example.com/posts/tiktok-review?id=42&ref=tiktok"),
        QStringLiteral("https://not-tiktok.com/watch?v=99&mode=hd")
    };
    for (const QString &u : nonTikTokUrls) {
        const QStringList audioArgs = CommandBuilder::buildCommand(u, QStringLiteral("max"), DownloadMode::Audio, outDir);
        TEST_ASSERT(audioArgs.last() == u,
                    "non-TikTok URL must keep query params intact: got " + audioArgs.last().toStdString());
        TEST_ASSERT(audioArgs.contains(QStringLiteral("--embed-thumbnail")),
                    "non-TikTok audio must keep --embed-thumbnail: " + u.toStdString());
        TEST_ASSERT(!audioArgs.contains(QStringLiteral("--no-embed-thumbnail")),
                    "non-TikTok audio must not pass --no-embed-thumbnail: " + u.toStdString());
    }

    // 3. Real Twitch hosts (apex and subdomains) enable --concurrent-fragments 10.
    const QStringList realTwitchUrls = {
        QStringLiteral("https://www.twitch.tv/videos/123456"),
        QStringLiteral("https://clips.twitch.tv/SampleClipSlug"),
        QStringLiteral("https://twitch.tv/samplechannel")
    };
    for (const QString &u : realTwitchUrls) {
        const QStringList videoArgs = CommandBuilder::buildCommand(u, QStringLiteral("max"), DownloadMode::Video, outDir);
        const int idx = videoArgs.indexOf(QStringLiteral("--concurrent-fragments"));
        TEST_ASSERT(idx >= 0 && idx + 1 < videoArgs.size() && videoArgs[idx + 1] == QStringLiteral("10"),
                    "real Twitch URL must pass --concurrent-fragments 10: " + u.toStdString());
    }

    // 4. Non-Twitch URLs mentioning "twitch" in path, query, or lookalike host must NOT be treated as Twitch.
    const QStringList nonTwitchUrls = {
        QStringLiteral("https://example.com/watch?from=twitch&v=1"),
        QStringLiteral("https://not-twitch.tv/videos/123456")
    };
    for (const QString &u : nonTwitchUrls) {
        const QStringList videoArgs = CommandBuilder::buildCommand(u, QStringLiteral("max"), DownloadMode::Video, outDir);
        TEST_ASSERT(!videoArgs.contains(QStringLiteral("--concurrent-fragments")),
                    "non-Twitch URL must not pass --concurrent-fragments: " + u.toStdString());
    }
}


void testTitleLengthCapForMaxPath(const QString &outDir) {
    auto extractFileNamePart = [](const QStringList &args) -> QString {
        const int idx = args.indexOf(QStringLiteral("-o"));
        TEST_ASSERT(idx >= 0 && idx + 1 < args.size(), "-o argument missing");
        const QString fullTemplate = args[idx + 1];
        const int sep = qMax(fullTemplate.lastIndexOf('\\'), fullTemplate.lastIndexOf('/'));
        return (sep >= 0) ? fullTemplate.mid(sep + 1) : fullTemplate;
    };

    const QString url = QStringLiteral("https://example.com/watch?v=longtitle");

    // 1. All auto-generated templates cap %(title)s to 120 chars and avoid global --trim-filenames
    //    so height, crop range, and _preview suffixes are never truncated.
    const QList<QStringList> autoCases = {
        CommandBuilder::buildCommand(url, QStringLiteral("max"), DownloadMode::Video, outDir),
        CommandBuilder::buildCommand(url, QStringLiteral("1080p"), DownloadMode::Video, outDir, QString(),
                                     QStringLiteral("00:05:00"), QStringLiteral("00:05:10")),
        CommandBuilder::buildCommand(url, QStringLiteral("max"), DownloadMode::Audio, outDir),
        CommandBuilder::buildCommand(url, QStringLiteral("max"), DownloadMode::Audio, outDir, QString(),
                                     QStringLiteral("00:01:00"), QStringLiteral("00:01:30")),
        CommandBuilder::buildCommand(url, QStringLiteral("max"), DownloadMode::Thumbnail, outDir)
    };
    for (const QStringList &args : autoCases) {
        TEST_ASSERT(!args.contains(QStringLiteral("--trim-filenames")),
                    "--trim-filenames must not be used (it can chop suffixes)");
        const QString name = extractFileNamePart(args);
        TEST_ASSERT(name.startsWith(QStringLiteral("%(title).120s")),
                    "auto filename template must cap title with %(title).120s: got " + name.toStdString());
        TEST_ASSERT(!name.contains(QStringLiteral("%(title)s")),
                    "unbounded %(title)s must not be used: got " + name.toStdString());
    }

    // 2. Explicit custom filename remains untouched by %(title).120s and includes conditional playlist index.
    const QStringList customArgs = CommandBuilder::buildCommand(
        url, QStringLiteral("max"), DownloadMode::Video, outDir, QStringLiteral("custom_clip"));
    TEST_ASSERT(extractFileNamePart(customArgs) == QStringLiteral("custom_clip%(playlist_index&_{}|)s.%(ext)s"),
                "custom filename template must stay unchanged");
}

void testPostprocessorArgsScopedToMerger(const QString &outDir) {
    const QString url = QStringLiteral("https://example.com/watch?v=cropcheck");

    // 1. Cropped Video must NOT pass dead Merger+ffmpeg or unscoped ffmpeg: --postprocessor-args (F-07a).
    const QStringList croppedVideoArgs = CommandBuilder::buildCommand(
        url, QStringLiteral("1080p"), DownloadMode::Video, outDir, QString(),
        QStringLiteral("00:00:10"), QStringLiteral("00:00:20"));
    TEST_ASSERT(!croppedVideoArgs.contains(QStringLiteral("--postprocessor-args")),
                "cropped video must not pass dead Merger+ffmpeg --postprocessor-args");

    // 2. Non-cropped Video, cropped Audio, and Thumbnail must not pass video --postprocessor-args.
    const QStringList fullVideoArgs = CommandBuilder::buildCommand(
        url, QStringLiteral("1080p"), DownloadMode::Video, outDir);
    TEST_ASSERT(!fullVideoArgs.contains(QStringLiteral("--postprocessor-args")),
                "non-cropped video must not pass --postprocessor-args");

    const QStringList croppedAudioArgs = CommandBuilder::buildCommand(
        url, QStringLiteral("max"), DownloadMode::Audio, outDir, QString(),
        QStringLiteral("00:00:10"), QStringLiteral("00:00:20"));
    TEST_ASSERT(!croppedAudioArgs.contains(QStringLiteral("--postprocessor-args")),
                "cropped audio must not pass video --postprocessor-args");

    const QStringList thumbArgs = CommandBuilder::buildCommand(
        url, QStringLiteral("max"), DownloadMode::Thumbnail, outDir);
    TEST_ASSERT(!thumbArgs.contains(QStringLiteral("--postprocessor-args")),
                "thumbnail mode must not pass --postprocessor-args");
}

void testTimestampValidationAndDiskSpaceGuard() {
    double sec = -1.0;
    QString formatted;
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("5"), sec, &formatted) &&
                sec == 300.0 && formatted == QStringLiteral("00:05:00"),
                "minutes '5' must parse to 300s / 00:05:00");
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("1.5"), sec, &formatted) &&
                sec == 90.0 && formatted == QStringLiteral("00:01:30"),
                "fractional minutes '1.5' must parse to 90s / 00:01:30");
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("1,5"), sec, &formatted) &&
                sec == 90.0 && formatted == QStringLiteral("00:01:30"),
                "fractional minutes with comma '1,5' must parse to 90s / 00:01:30");
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("0,5"), sec, &formatted) &&
                sec == 30.0 && formatted == QStringLiteral("00:00:30"),
                "fractional minutes with comma '0,5' must parse to 30s / 00:00:30");
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("90,5"), sec, &formatted) &&
                sec == 5430.0 && formatted == QStringLiteral("01:30:30"),
                "fractional minutes with comma '90,5' must parse to 5430s / 01:30:30");
    TEST_ASSERT(CommandBuilder::formatTimestamp(QStringLiteral("1,5")) == QStringLiteral("00:01:30"),
                "formatTimestamp('1,5') must return 00:01:30");
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("00:10"), sec, &formatted) &&
                sec == 10.0 && formatted == QStringLiteral("00:10"),
                "MM:SS '00:10' must parse to 10s / 00:10");
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("01:02:03.5"), sec, &formatted) &&
                sec == 3723.5 && formatted == QStringLiteral("01:02:03.5"),
                "HH:MM:SS.ms '01:02:03.5' must parse to 3723.5s / 01:02:03.5");
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("60:00"), sec, &formatted) &&
                sec == 3600.0 && formatted == QStringLiteral("01:00:00"),
                "MM:SS '60:00' must parse to 3600s / 01:00:00");
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("90:00"), sec, &formatted) &&
                sec == 5400.0 && formatted == QStringLiteral("01:30:00"),
                "MM:SS '90:00' must parse to 5400s / 01:30:00");
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("125:5.25"), sec, &formatted) &&
                sec == 7505.25 && formatted == QStringLiteral("02:05:05.25"),
                "MM:SS '125:5.25' must parse to 7505.25s / 02:05:05.25");

    for (const QString &bad : {QStringLiteral("5m"), QStringLiteral("abc"), QStringLiteral("00:99"),
                               QStringLiteral("90:60"), QStringLiteral("10081:00"),
                               QStringLiteral("1:60:00"), QStringLiteral("-5"), QStringLiteral("1:2:3:4"),
                               QStringLiteral("1,,5"), QStringLiteral("1,2,3"), QStringLiteral("1,5.2"),
                               QStringLiteral(",5"), QStringLiteral("1,")}) {
        TEST_ASSERT(!CommandBuilder::parseTimestampToSeconds(bad, sec),
                    "invalid timestamp must be rejected: " + bad.toStdString());
        TEST_ASSERT(CommandBuilder::formatTimestamp(bad).isEmpty(),
                    "formatTimestamp must return empty for invalid input: " + bad.toStdString());
    }

    QString err;
    TEST_ASSERT(CommandBuilder::validateCropTimestamps(QStringLiteral("00:01"), QStringLiteral("00:04"), &err) &&
                err.isEmpty(), "valid range 00:01..00:04 must pass");
    TEST_ASSERT(CommandBuilder::validateCropTimestamps(QStringLiteral("1,5"), QStringLiteral("3,5"), &err) &&
                err.isEmpty(), "valid comma-decimal range 1,5..3,5 must pass");
    TEST_ASSERT(CommandBuilder::computeJobKey(QStringLiteral("https://example.com/v"), QStringLiteral("1080p"), DownloadMode::Video, QString(), QStringLiteral("1,5"), QStringLiteral("3,5")) ==
                CommandBuilder::computeJobKey(QStringLiteral("https://example.com/v"), QStringLiteral("1080p"), DownloadMode::Video, QString(), QStringLiteral("1.5"), QStringLiteral("3.5")),
                "jobKey for comma-decimal '1,5'..'3,5' must match '1.5'..'3.5'");
    TEST_ASSERT(CommandBuilder::validateCropTimestamps(QStringLiteral("90:00"), QStringLiteral("95:30"), &err) &&
                err.isEmpty(), "valid MM:SS >= 60 range 90:00..95:30 must pass");
    TEST_ASSERT(!CommandBuilder::validateCropTimestamps(QStringLiteral("90:00"), QStringLiteral("01:20:00"), &err) &&
                !err.isEmpty(), "reversed mixed range 90:00..01:20:00 must fail");
    TEST_ASSERT(!CommandBuilder::validateCropTimestamps(QStringLiteral("00:04"), QStringLiteral("00:01"), &err) &&
                !err.isEmpty(), "reversed range 00:04..00:01 must fail");
    TEST_ASSERT(!CommandBuilder::validateCropTimestamps(QStringLiteral("00:05"), QStringLiteral("00:05"), &err) &&
                !err.isEmpty(), "equal range 00:05..00:05 must fail");
    TEST_ASSERT(!CommandBuilder::validateCropTimestamps(QStringLiteral("5m"), QString(), &err) &&
                !err.isEmpty(), "invalid start '5m' must fail");

    // Disk space guard (F-09): negative bytesAvailable (unknown on network/virtual FS) must NOT block.
    TEST_ASSERT(CommandBuilder::hasEnoughDiskSpace(-1), "bytesAvailable < 0 must not block");
    TEST_ASSERT(!CommandBuilder::hasEnoughDiskSpace(0), "0 bytes available must block");
    TEST_ASSERT(!CommandBuilder::hasEnoughDiskSpace(10LL * 1024 * 1024), "10 MiB available must block");
    TEST_ASSERT(CommandBuilder::hasEnoughDiskSpace(CommandBuilder::kMinFreeDiskBytes),
                "kMinFreeDiskBytes available must pass");
}

void testH1SafetyCommandArgs(const QString &outDir) {
    auto extractFileNamePart = [](const QStringList &args) -> QString {
        const int idx = args.indexOf(QStringLiteral("-o"));
        TEST_ASSERT(idx >= 0 && idx + 1 < args.size(), "-o argument missing");
        const QString fullTemplate = args[idx + 1];
        const int sep = qMax(fullTemplate.lastIndexOf('\\'), fullTemplate.lastIndexOf('/'));
        return (sep >= 0) ? fullTemplate.mid(sep + 1) : fullTemplate;
    };

    const QString url = QStringLiteral("https://example.com/watch?v=h1check");

    // 1. --ignore-config and --no-overwrites present across all 3 modes
    for (DownloadMode mode : {DownloadMode::Video, DownloadMode::Audio, DownloadMode::Thumbnail}) {
        const QStringList args = CommandBuilder::buildCommand(url, QStringLiteral("1080p"), mode, outDir);
        TEST_ASSERT(args.contains(QStringLiteral("--ignore-config")), "--ignore-config missing");
        TEST_ASSERT(args.contains(QStringLiteral("--no-overwrites")), "--no-overwrites missing");
    }

    // 2. Literal '%' in custom name must be escaped as '%%' (never expanded as template)
    TEST_ASSERT(CommandBuilder::escapeOutputTemplateLiteral(QStringLiteral("100% %(title)s %s")) ==
                QStringLiteral("100%% %%(title)s %%s"),
                "escapeOutputTemplateLiteral mismatch");
    const QStringList pctVid = CommandBuilder::buildCommand(
        url, QStringLiteral("1080p"), DownloadMode::Video, outDir, QStringLiteral("100% hit %(title)s"));
    TEST_ASSERT(extractFileNamePart(pctVid) ==
                QStringLiteral("100%% hit %%(title)s%(playlist_index&_{}|)s.%(ext)s"),
                "unexpected escaped custom video template: " + extractFileNamePart(pctVid).toStdString());
    const QStringList pctPrev = CommandBuilder::buildCommand(
        url, QStringLiteral("1080p"), DownloadMode::Thumbnail, outDir, QStringLiteral("50% %(id)s"));
    TEST_ASSERT(extractFileNamePart(pctPrev) ==
                QStringLiteral("50%% %%(id)s%(playlist_index&_{}|)s_preview.%(ext)s"),
                "unexpected escaped custom preview template: " + extractFileNamePart(pctPrev).toStdString());

    // 3. Dynamic MAX_PATH stem budget shrinks cleanly for deep non-existent outputDir paths
    const QString deepNonExistentDir = QStringLiteral("Z:\\") + QString(170, QLatin1Char('d'));
    const QStringList deepAuto = CommandBuilder::buildCommand(url, QStringLiteral("1080p"), DownloadMode::Video, deepNonExistentDir);
    const QString deepName = extractFileNamePart(deepAuto);
    TEST_ASSERT(!deepName.startsWith(QStringLiteral("%(title).120s")),
                "deep outputDir must shrink %(title).Ns below 120: got " + deepName.toStdString());
    const int deepCap = CommandBuilder::computeMaxStemLength(deepNonExistentDir, 8, 120);
    TEST_ASSERT(deepCap >= 8 && deepCap < 60, "unexpected deepCap=" + std::to_string(deepCap));
    TEST_ASSERT(deepName.startsWith(QStringLiteral("%(title).%1s").arg(deepCap)),
                "deep auto template must match computeMaxStemLength: got " + deepName.toStdString());

    // 4. computeJobKey determinism & sensitivity to URL, mode, quality, crop range, and custom name
    const QString kBase = CommandBuilder::computeJobKey(url, QStringLiteral("1080p"), DownloadMode::Video, QStringLiteral("clip"), QStringLiteral("00:01:00"), QStringLiteral("00:02:00"));
    const QString kSame = CommandBuilder::computeJobKey(url, QStringLiteral("1080p"), DownloadMode::Video, QStringLiteral(" clip "), QStringLiteral("1"), QStringLiteral("2"));
    TEST_ASSERT(kBase.size() == 12 && kBase == kSame, "equivalent job parameters must yield identical 12-hex jobKey");
    TEST_ASSERT(CommandBuilder::computeJobKey(QStringLiteral("https://example.com/watch?v=other"), QStringLiteral("1080p"), DownloadMode::Video, QStringLiteral("clip"), QStringLiteral("00:01:00"), QStringLiteral("00:02:00")) != kBase, "URL change must change jobKey");
    TEST_ASSERT(CommandBuilder::computeJobKey(url, QStringLiteral("1080p"), DownloadMode::Audio, QStringLiteral("clip"), QStringLiteral("00:01:00"), QStringLiteral("00:02:00")) != kBase, "mode change must change jobKey");
    TEST_ASSERT(CommandBuilder::computeJobKey(url, QStringLiteral("720p"), DownloadMode::Video, QStringLiteral("clip"), QStringLiteral("00:01:00"), QStringLiteral("00:02:00")) != kBase, "quality change must change jobKey");
    TEST_ASSERT(CommandBuilder::computeJobKey(url, QStringLiteral("1080p"), DownloadMode::Video, QStringLiteral("clip"), QStringLiteral("00:01:00"), QStringLiteral("00:03:00")) != kBase, "crop range change must change jobKey");
    TEST_ASSERT(CommandBuilder::computeJobKey(url, QStringLiteral("1080p"), DownloadMode::Video, QStringLiteral("clip2"), QStringLiteral("00:01:00"), QStringLiteral("00:02:00")) != kBase, "customName change must change jobKey");
}

void testFfmpegToolsDirPriorityAndLegacyFallback() {
    struct ScopedToolsDirEnv {
        QByteArray oldVal;
        bool hadVal = false;
        explicit ScopedToolsDirEnv(const QString &newVal) {
            hadVal = qEnvironmentVariableIsSet("UML_TOOLS_DIR");
            oldVal = qgetenv("UML_TOOLS_DIR");
            qputenv("UML_TOOLS_DIR", QFile::encodeName(newVal));
        }
        ~ScopedToolsDirEnv() {
            if (hadVal) qputenv("UML_TOOLS_DIR", oldVal);
            else qunsetenv("UML_TOOLS_DIR");
        }
    };

    QTemporaryDir sandbox;
    TEST_ASSERT(sandbox.isValid(), "H3-4 ffmpeg priority sandbox");
    const QString appDir = QDir(sandbox.path()).filePath(QStringLiteral("app"));
    const QString appToolsDir = QDir(appDir).filePath(QStringLiteral("tools"));
    const QString appFfmpegDir = QDir(appDir).filePath(QStringLiteral("ffmpeg"));
    const QString legacyAppDataDir = QDir(sandbox.path()).filePath(QStringLiteral("legacy_appdata_bin"));
    const QString pathDir = QDir(sandbox.path()).filePath(QStringLiteral("sys_path"));
    const QString uncreatedAppDataDir = QDir(sandbox.path()).filePath(QStringLiteral("must_not_be_created/bin"));

    TEST_ASSERT(QDir().mkpath(appToolsDir) && QDir().mkpath(appFfmpegDir) &&
                QDir().mkpath(legacyAppDataDir) && QDir().mkpath(pathDir),
                "mkpath priority test dirs");
    for (const QString &d : {appToolsDir, appFfmpegDir, legacyAppDataDir, pathDir}) {
        createStubExe(d, QStringLiteral("ffmpeg.exe"));
        createStubExe(d, QStringLiteral("ffprobe.exe"));
    }

    ScopedAppDirEnv appEnv(appDir);
    ScopedPathEnv pathEnv(QDir::toNativeSeparators(pathDir));

    // 1. Primary release layout: <appDir>/tools MUST beat legacy %APPDATA% (v2.0.1 upgrade), <appDir>/ffmpeg, and PATH
    {
        ScopedToolsDirEnv toolsEnv(legacyAppDataDir);
        const QString found = CommandBuilder::findFfmpegDir();
        TEST_ASSERT(QDir::fromNativeSeparators(found).compare(
                        QDir::fromNativeSeparators(appToolsDir), Qt::CaseInsensitive) == 0,
                    "expected <appDir>/tools to win over legacy AppData/ffmpeg/PATH, got: " + found.toStdString());
    }

    // 2. Dev layout fallback: removing <appDir>/tools falls back to <appDir>/ffmpeg before legacy AppData
    TEST_ASSERT(QDir(appToolsDir).removeRecursively(), "remove appToolsDir");
    {
        ScopedToolsDirEnv toolsEnv(legacyAppDataDir);
        const QString found = CommandBuilder::findFfmpegDir();
        TEST_ASSERT(QDir::fromNativeSeparators(found).compare(
                        QDir::fromNativeSeparators(appFfmpegDir), Qt::CaseInsensitive) == 0,
                    "expected <appDir>/ffmpeg fallback, got: " + found.toStdString());
    }

    // 3. v2.0.1 upgrade fallback: removing <appDir>/ffmpeg falls back to legacy %APPDATA%/bin (UML_TOOLS_DIR)
    TEST_ASSERT(QDir(appFfmpegDir).removeRecursively(), "remove appFfmpegDir");
    {
        ScopedToolsDirEnv toolsEnv(legacyAppDataDir);
        const QString found = CommandBuilder::findFfmpegDir();
        TEST_ASSERT(QDir::fromNativeSeparators(found).compare(
                        QDir::fromNativeSeparators(legacyAppDataDir), Qt::CaseInsensitive) == 0,
                    "expected legacy AppData/bin fallback, got: " + found.toStdString());
    }

    // 4. Read-only lookup: findFfmpegDir() must NEVER create missing %APPDATA%/bin directory via mkpath
    {
        QTemporaryDir emptyPath;
        TEST_ASSERT(emptyPath.isValid(), "emptyPath");
        ScopedPathEnv emptyPathEnv(QDir::toNativeSeparators(emptyPath.path()));
        ScopedToolsDirEnv toolsEnv(uncreatedAppDataDir);
        const QString found = CommandBuilder::findFfmpegDir();
        TEST_ASSERT(found.isEmpty(), "expected empty findFfmpegDir when tools missing everywhere, got: " + found.toStdString());
        TEST_ASSERT(!QDir(uncreatedAppDataDir).exists(),
                    "findFfmpegDir() must be read-only and must NOT create missing AppData/bin directory");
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
        testQualitySelectionArgs(tempDir.path());
        testCropOutputFilenameArgs(tempDir.path());
        testCropPreservesVideoStreamArgs(tempDir.path());
        testMaxQualityAndConditionalHeightTemplate(tempDir.path());
        testHostBasedPlatformDetection(tempDir.path());
        testTitleLengthCapForMaxPath(tempDir.path());
        testPostprocessorArgsScopedToMerger(tempDir.path());
        testTimestampValidationAndDiskSpaceGuard();
        testH1SafetyCommandArgs(tempDir.path());
        testFfmpegToolsDirPriorityAndLegacyFallback();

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
