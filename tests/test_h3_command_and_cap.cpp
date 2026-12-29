// Stage H3-1 regression tests (quality cap, F-07a, F-08, F-09, F-18).
// Uses ONLY the public API present in base 149923b plus findChild by objectName
// so this exact source compiles unmodified on 149923b (failing-before proof)
// and on Stage H3-1 (passing-after verification).
//
// Modes:
//   1. Default ctest / offline mode (S1..S6):
//        TestH3CommandAndCap.exe <path-to-FakeYtDlp.exe>
//   2. Real bundled yt-dlp + ffmpeg local HTTP mode (R1..R4):
//        TestH3CommandAndCap.exe --real-ytdlp <path-to-yt-dlp.exe> --ffmpeg-dir <path-to-ffmpeg-dir>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLibraryInfo>
#include <QLineEdit>
#include <QMap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>
#include "CommandBuilder.h"
#include "MainPanel.h"
#include "MainWindow.h"
#include "ProcessRunner.h"
#include "ProgressParser.h"
#include "SidebarWidget.h"
#include "test_helpers.h"

namespace {

int maybeRunFakeYtDlpMode(int argc, char *argv[]) {
    if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
        std::printf("2026.99.01\n");
        std::fflush(stdout);
        return 0;
    }
    if (argc >= 2 && std::strncmp(argv[argc - 1], "https://example.test/", 21) == 0) {
        std::printf("[download]   5.0%% of 10.00MiB at 1.00MiB/s ETA 00:09\n");
        std::fflush(stdout);
        for (;;) {
            Sleep(60000);
        }
    }
    return -1;
}

struct ScopedEnvVar {
    QByteArray name;
    QByteArray oldVal;
    bool hadOld = false;

    ScopedEnvVar(const char *varName, const QByteArray &newVal)
        : name(varName), hadOld(qEnvironmentVariableIsSet(varName)), oldVal(qgetenv(varName)) {
        qputenv(varName, newVal);
    }

    ~ScopedEnvVar() {
        if (hadOld) {
            qputenv(name.constData(), oldVal);
        } else {
            qunsetenv(name.constData());
        }
    }
};

struct ConnectionGuard {
    QMetaObject::Connection conn;
    ~ConnectionGuard() {
        if (conn) {
            QObject::disconnect(conn);
        }
    }
};

struct FileLockGuard {
    HANDLE handle = INVALID_HANDLE_VALUE;
    void lockExclusive(const QString &path) {
        const std::wstring wPath = QDir::toNativeSeparators(path).toStdWString();
        handle = CreateFileW(wPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        TEST_ASSERT(handle != INVALID_HANDLE_VALUE, "failed to lock file exclusively: " + path.toStdString());
    }
    void unlock() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }
    ~FileLockGuard() { unlock(); }
};

struct RunnerCleanupGuard {
    ProcessRunner *runner = nullptr;
    ~RunnerCleanupGuard() {
        if (runner && (runner->isRunning() || runner->isPaused())) {
            runner->cancel();
            waitUntil([&] { return !runner->isRunning() && !runner->isPaused(); }, 8000);
        }
    }
};

QStringList patchCommand(QStringList args, const QString &ytdlpPath, const QString &ffmpegDir) {
    if (!args.isEmpty()) {
        args[0] = QDir::toNativeSeparators(ytdlpPath);
    }
    if (!ffmpegDir.isEmpty()) {
        const QString nativeFf = QDir::toNativeSeparators(ffmpegDir);
        const int idx = args.indexOf(QStringLiteral("--ffmpeg-location"));
        if (idx >= 0 && idx + 1 < args.size()) {
            args[idx + 1] = nativeFf;
        } else if (args.size() >= 2) {
            args.insert(args.size() - 1, QStringLiteral("--ffmpeg-location"));
            args.insert(args.size() - 1, nativeFf);
        }
    }
    return args;
}

struct RunResult {
    bool finished = false;
    bool success = false;
    int exitCode = 0;
    QStringList logs;
    QStringList statuses;
};

RunResult runProcess(const QStringList &args, const QString &outputDir, int timeoutMs = 45000) {
    ProcessRunner runner;
    RunResult res;
    ConnectionGuard c1{QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        res.logs.append(line);
    })};
    ConnectionGuard c2{QObject::connect(&runner, &ProcessRunner::progressUpdated, [&](const ParsedProgress &p) {
        if (!p.statusMessage.isEmpty()) {
            res.statuses.append(p.statusMessage);
        }
    })};
    ConnectionGuard c3{QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res.finished = true;
        res.success = ok;
        res.exitCode = code;
    })};

    runner.startDownload(args, outputDir);
    TEST_ASSERT(waitUntil([&] { return res.finished; }, timeoutMs),
                "ProcessRunner timed out running: " + args.join(QLatin1Char(' ')).toStdString());
    return res;
}

class LocalHttpServer : public QObject {
public:
    struct Route {
        QByteArray contentType;
        QByteArray body;
    };

    explicit LocalHttpServer(QObject *parent = nullptr) : QObject(parent) {
        TEST_ASSERT(m_server.listen(QHostAddress::LocalHost, 0), "LocalHttpServer listen failed");
        QObject::connect(&m_server, &QTcpServer::newConnection, this, &LocalHttpServer::onNewConnection);
    }

    QString urlFor(const QString &path) const {
        return QStringLiteral("http://127.0.0.1:%1%2").arg(m_server.serverPort()).arg(path);
    }

    void setRoute(const QString &path, const QByteArray &contentType, const QByteArray &body) {
        m_routes.insert(path, Route{contentType, body});
    }

private:
    void onNewConnection() {
        while (QTcpSocket *sock = m_server.nextPendingConnection()) {
            auto *reqBuf = new QByteArray();
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [this, sock, reqBuf]() {
                reqBuf->append(sock->readAll());
                if (reqBuf->indexOf("\r\n\r\n") < 0) return;
                const QByteArray firstLine = reqBuf->left(reqBuf->indexOf("\r\n"));
                const QList<QByteArray> parts = firstLine.split(' ');
                const QString method = (parts.size() >= 1) ? QString::fromLatin1(parts[0]) : QStringLiteral("GET");
                const QString path = (parts.size() >= 2) ? QString::fromLatin1(parts[1]) : QStringLiteral("/");
                reqBuf->clear();

                if (!m_routes.contains(path)) {
                    const QByteArray resp =
                        "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nNot Found";
                    sock->write(resp);
                    sock->flush();
                    sock->disconnectFromHost();
                    return;
                }

                const Route r = m_routes.value(path);
                const QByteArray hdr =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: " + r.contentType + "\r\n"
                    "Content-Length: " + QByteArray::number(r.body.size()) + "\r\n"
                    "Accept-Ranges: bytes\r\n"
                    "Connection: close\r\n\r\n";

                sock->write(hdr);
                if (method != QStringLiteral("HEAD")) {
                    sock->write(r.body);
                }
                sock->flush();
                sock->disconnectFromHost();
            });
            QObject::connect(sock, &QTcpSocket::disconnected, sock, [sock, reqBuf]() {
                delete reqBuf;
                sock->deleteLater();
            });
        }
    }

    QTcpServer m_server;
    QMap<QString, Route> m_routes;
};

QByteArray readAllBytes(const QString &path) {
    QFile f(path);
    TEST_ASSERT(f.open(QIODevice::ReadOnly), "cannot open file: " + path.toStdString());
    return f.readAll();
}

void runFfmpegChecked(const QString &ffmpegExe, const QStringList &args) {
    QProcess p;
    p.start(ffmpegExe, args);
    TEST_ASSERT(p.waitForFinished(30000), "ffmpeg timed out");
    TEST_ASSERT(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0,
                "ffmpeg failed (" + std::to_string(p.exitCode()) + "): " +
                QString::fromUtf8(p.readAllStandardError()).toStdString());
}

int probeVideoHeight(const QString &ffprobeExe, const QString &mediaFile) {
    QProcess p;
    p.start(ffprobeExe, {
        QStringLiteral("-v"), QStringLiteral("error"),
        QStringLiteral("-select_streams"), QStringLiteral("v:0"),
        QStringLiteral("-show_entries"), QStringLiteral("stream=height"),
        QStringLiteral("-of"), QStringLiteral("csv=p=0"),
        QDir::toNativeSeparators(mediaFile)
    });
    TEST_ASSERT(p.waitForFinished(15000), "ffprobe timed out");
    TEST_ASSERT(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0,
                "ffprobe failed: " + QString::fromUtf8(p.readAllStandardError()).toStdString());
    bool ok = false;
    const int h = QString::fromUtf8(p.readAllStandardOutput()).trimmed().toInt(&ok);
    TEST_ASSERT(ok, "ffprobe returned non-integer height");
    return h;
}

// ---- Offline Scenarios (S1..S6) ---------------------------------------------

void testS1CappedFormatAndM4aSortAndNoDeadMerger() {
    QTemporaryDir outDir;
    TEST_ASSERT(outDir.isValid(), "S1 outDir");

    const QString url = QStringLiteral("https://example.com/watch?v=cap");
    for (const QString &q : {QStringLiteral("1080p"), QStringLiteral("720p"),
                             QStringLiteral("480p"), QStringLiteral("360p")}) {
        const QString cap = q.left(q.size() - 1);
        const QStringList args = CommandBuilder::buildCommand(url, q, DownloadMode::Video, outDir.path());
        const int fIdx = args.indexOf(QStringLiteral("-f"));
        TEST_ASSERT(fIdx >= 0 && fIdx + 1 < args.size(), "S1: -f missing");
        const QString expectedF = QStringLiteral(
            "bestvideo[aspect_ratio>=1][height<=%1]+bestaudio/"
            "bestvideo[aspect_ratio<1][width<=%1]+bestaudio/"
            "bestvideo[height<=%1][width<=?%1]+bestaudio/"
            "bestvideo[width<=%1][height<=?%1]+bestaudio/"
            "best[aspect_ratio>=1][height<=%1]/"
            "best[aspect_ratio<1][width<=%1]/"
            "best[height<=?%1][width<=?%1]").arg(cap);
        TEST_ASSERT(args[fIdx + 1] == expectedF,
                    "S1: -f mismatch for " + q.toStdString() + ": got " + args[fIdx + 1].toStdString());
        TEST_ASSERT(!args[fIdx + 1].endsWith(QStringLiteral("/best")),
                    "S1: uncapped /best fallback must not be used for " + q.toStdString());

        const int sIdx = args.indexOf(QStringLiteral("-S"));
        TEST_ASSERT(sIdx >= 0 && sIdx + 1 < args.size(), "S1: -S missing");
        TEST_ASSERT(args[sIdx + 1] == QStringLiteral("res,fps,proto,aext:m4a,br"),
                    "S1: -S must be res,fps,proto,aext:m4a,br: got " + args[sIdx + 1].toStdString());
    }

    const QStringList cropped = CommandBuilder::buildCommand(
        url, QStringLiteral("720p"), DownloadMode::Video, outDir.path(), QString(),
        QStringLiteral("00:00:02"), QStringLiteral("00:00:06"));
    TEST_ASSERT(!cropped.contains(QStringLiteral("--postprocessor-args")),
                "S1: dead Merger+ffmpeg --postprocessor-args must be removed");
}

void testS2CropValidationBlocksInvalidAndReverseInUi(const QString &selfFakeYtDlpDir) {
    QTemporaryDir sandbox;
    TEST_ASSERT(sandbox.isValid(), "S2 sandbox");
    const QString downloadsDir = QDir(sandbox.path()).filePath(QStringLiteral("downloads"));
    TEST_ASSERT(QDir().mkpath(downloadsDir), "S2 downloadsDir");
    const QString cfgPath = QDir(sandbox.path()).filePath(QStringLiteral("s2_config.json"));
    TEST_ASSERT(writeTestFile(cfgPath, QStringLiteral("{\"output_dir\":\"%1\",\"is_dark\":true,\"quality\":\"1080p\"}")
                                           .arg(QDir::fromNativeSeparators(downloadsDir)).toUtf8()),
                "S2 write config");

    ScopedEnvVar cfgEnv("UML_CONFIG_PATH", cfgPath.toUtf8());
    const QString qtBinDir = QLibraryInfo::path(QLibraryInfo::BinariesPath);
    const QString newPath = QDir::toNativeSeparators(selfFakeYtDlpDir) + QLatin1Char(';') +
                            QDir::toNativeSeparators(qtBinDir) + QLatin1Char(';') +
                            QString::fromLocal8Bit(qgetenv("PATH"));
    ScopedEnvVar pathEnv("PATH", newPath.toLocal8Bit());

    MainWindow w;
    auto *panel = w.findChild<MainPanel *>();
    auto *runner = w.findChild<ProcessRunner *>();
    auto *urlInput = w.findChild<QLineEdit *>(QStringLiteral("UrlInput"));
    auto *cropCheck = w.findChild<QCheckBox *>(QStringLiteral("timeCropCheckbox"));
    auto *startEdit = w.findChild<QLineEdit *>(QStringLiteral("timeStartInput"));
    auto *endEdit = w.findChild<QLineEdit *>(QStringLiteral("timeEndInput"));
    auto *statusLabel = w.findChild<QLabel *>(QStringLiteral("StatusLabel"));
    TEST_ASSERT(panel && runner && urlInput && cropCheck && startEdit && endEdit && statusLabel,
                "S2: missing MainWindow child widgets");

    RunnerCleanupGuard guard{runner};

    // Case A: reversed range (start > end) must NOT start yt-dlp and must show warning
    urlInput->setText(QStringLiteral("https://example.test/hang"));
    cropCheck->setChecked(true);
    startEdit->setText(QStringLiteral("00:04"));
    endEdit->setText(QStringLiteral("00:01"));
    panel->downloadButton()->click();
    QCoreApplication::processEvents();
    TEST_ASSERT(!runner->isRunning(), "S2-A: reversed crop range must block download start");
    TEST_ASSERT(statusLabel->text().startsWith(QStringLiteral("⚠")),
                "S2-A: expected warning status, got: " + statusLabel->text().toStdString());

    // Case B: invalid syntax ("5m") must NOT start yt-dlp and formatTimestamp must return empty
    statusLabel->setText(QStringLiteral("reset"));
    startEdit->setText(QStringLiteral("5m"));
    endEdit->setText(QString());
    panel->downloadButton()->click();
    QCoreApplication::processEvents();
    TEST_ASSERT(!runner->isRunning(), "S2-B: invalid timestamp '5m' must block download start");
    TEST_ASSERT(statusLabel->text().startsWith(QStringLiteral("⚠")),
                "S2-B: expected warning status, got: " + statusLabel->text().toStdString());
    TEST_ASSERT(CommandBuilder::formatTimestamp(QStringLiteral("5m")).isEmpty(),
                "S2-B: formatTimestamp('5m') must be empty, got: " +
                CommandBuilder::formatTimestamp(QStringLiteral("5m")).toStdString());

    // Case C: crop checkbox checked with both fields empty must block start with warning
    statusLabel->setText(QStringLiteral("reset"));
    startEdit->setText(QString());
    endEdit->setText(QString());
    panel->downloadButton()->click();
    QCoreApplication::processEvents();
    TEST_ASSERT(!runner->isRunning(), "S2-C: empty crop fields with checkbox checked must block start");
    TEST_ASSERT(statusLabel->text().startsWith(QStringLiteral("⚠")),
                "S2-C: expected warning status, got: " + statusLabel->text().toStdString());
}

void testS3TikTokQueryPreservesItemIdStripsTracking() {
    QTemporaryDir outDir;
    TEST_ASSERT(outDir.isValid(), "S3 outDir");

    const QString shareUrl = QStringLiteral(
        "https://m.tiktok.com/v/share?item_id=7206382937372134662&is_from_webapp=1&sender_device=pc");
    const QStringList shareArgs = CommandBuilder::buildCommand(shareUrl, QStringLiteral("max"), DownloadMode::Video, outDir.path());
    TEST_ASSERT(shareArgs.last() == QStringLiteral("https://m.tiktok.com/v/share?item_id=7206382937372134662"),
                "S3: item_id must be preserved while stripping tracking params: got " +
                shareArgs.last().toStdString());

    const QString videoUrl = QStringLiteral(
        "https://www.tiktok.com/@user/video/123456789?is_from_webapp=1&sender_device=pc");
    const QStringList videoArgs = CommandBuilder::buildCommand(videoUrl, QStringLiteral("max"), DownloadMode::Video, outDir.path());
    TEST_ASSERT(videoArgs.last() == QStringLiteral("https://www.tiktok.com/@user/video/123456789"),
                "S3: tracking-only query must be stripped completely: got " +
                videoArgs.last().toStdString());
}

void testS4YoutubeDetectionIgnoresOutputDirPath(const QString &fakeExe) {
    QTemporaryDir sandbox;
    QTemporaryDir emptyAppDir;
    QTemporaryDir emptyBinDir;
    TEST_ASSERT(sandbox.isValid() && emptyAppDir.isValid() && emptyBinDir.isValid(), "S4 temp dirs");

    const QString trickyOutDir = QDir(sandbox.path()).filePath(QStringLiteral("youtube.com_archive"));
    TEST_ASSERT(QDir().mkpath(trickyOutDir), "S4 mkpath trickyOutDir");

    ScopedEnvVar appEnv("UML_APP_DIR", QFile::encodeName(QDir::toNativeSeparators(emptyAppDir.path())));
    ScopedEnvVar pathEnv("PATH", QFile::encodeName(QDir::toNativeSeparators(emptyBinDir.path())));
    ScopedEnvVar pathExtEnv("PATHEXT", QByteArray(".COM;.EXE;.BAT;.CMD"));

    TEST_ASSERT(!CommandBuilder::hasDetectedJsRuntime(), "S4: expected no JS runtime in isolated env");

    const RunResult nonYt = runProcess({fakeExe, QStringLiteral("generic-403-no-youtube"), trickyOutDir}, trickyOutDir);
    TEST_ASSERT(nonYt.finished && !nonYt.success, "S4: generic-403-no-youtube must exit non-zero");
    for (const QString &line : nonYt.logs) {
        TEST_ASSERT(!line.contains(QStringLiteral("Не найден JS-рантайм")) &&
                    !line.contains(QStringLiteral("Не найден Node.js")),
                    "S4: non-YouTube 403 in folder named youtube.com_archive must NOT emit JS runtime hint: " +
                    line.toStdString());
    }

    const RunResult yt = runProcess({fakeExe, QStringLiteral("youtube-403-no-warning"), trickyOutDir}, trickyOutDir);
    bool sawUpdatedHint = false;
    for (const QString &line : yt.logs) {
        if (line.contains(QStringLiteral("tools\\qjs.exe"))) {
            sawUpdatedHint = true;
        }
    }
    TEST_ASSERT(sawUpdatedHint, "S4: real YouTube 403 without runtime must emit updated hint mentioning tools\\qjs.exe");
}

void testS5ProgressParserDiskFullAndUnavailableQualityRu() {
    const ParsedProgress diskFull = ProgressParser::parseLine(
        QStringLiteral("ERROR: unable to write data: [Errno 28] No space left on device"));
    TEST_ASSERT(diskFull.type == ProgressType::Error && diskFull.isError, "S5: disk full must parse as Error");
    TEST_ASSERT(diskFull.statusMessage.contains(QStringLiteral("Недостаточно свободного места на диске")),
                "S5: expected Russian disk-full message, got: " + diskFull.statusMessage.toStdString());

    const ParsedProgress noFmt = ProgressParser::parseLine(
        QStringLiteral("ERROR: [generic] only720: Requested format is not available. Use --list-formats"));
    TEST_ASSERT(noFmt.type == ProgressType::Error && noFmt.isError, "S5: format unavailable must parse as Error");
    TEST_ASSERT(noFmt.statusMessage.contains(QStringLiteral("Выбранное качество недоступно")),
                "S5: expected Russian unavailable-quality message, got: " + noFmt.statusMessage.toStdString());
}

void testS6SaveConfigPreservesUnknownKeysAndLogsFailure() {
    QTemporaryDir sandbox;
    TEST_ASSERT(sandbox.isValid(), "S6 sandbox");
    const QString downloadsDir = QDir(sandbox.path()).filePath(QStringLiteral("downloads"));
    TEST_ASSERT(QDir().mkpath(downloadsDir), "S6 downloadsDir");
    const QString cfgPath = QDir(sandbox.path()).filePath(QStringLiteral("s6_config.json"));

    QJsonObject initial;
    initial[QStringLiteral("output_dir")] = downloadsDir;
    initial[QStringLiteral("is_dark")] = true;
    initial[QStringLiteral("quality")] = QStringLiteral("1080p");
    initial[QStringLiteral("custom_future_key")] = QStringLiteral("keep_me");
    TEST_ASSERT(writeTestFile(cfgPath, QJsonDocument(initial).toJson(QJsonDocument::Indented)),
                "S6 write initial config");

    ScopedEnvVar cfgEnv("UML_CONFIG_PATH", cfgPath.toUtf8());

    MainWindow w;
    auto *qualityCombo = w.findChild<QComboBox *>(QStringLiteral("QualityComboBox"));
    auto *logArea = w.findChild<QPlainTextEdit *>(QStringLiteral("LogArea"));
    TEST_ASSERT(qualityCombo && logArea, "S6: missing QualityComboBox or LogArea");

    // 1. Trigger saveConfig() by changing quality from 1080p (index 1) to 720p (index 2)
    qualityCombo->setCurrentIndex(2);
    QCoreApplication::processEvents();

    QJsonParseError pe;
    const QJsonDocument afterDoc = QJsonDocument::fromJson(readAllBytes(cfgPath), &pe);
    TEST_ASSERT(pe.error == QJsonParseError::NoError && afterDoc.isObject(), "S6: invalid saved config JSON");
    const QJsonObject afterObj = afterDoc.object();
    TEST_ASSERT(afterObj.value(QStringLiteral("quality")).toString() == QStringLiteral("720p"),
                "S6: quality should be updated to 720p");
    TEST_ASSERT(afterObj.value(QStringLiteral("custom_future_key")).toString() == QStringLiteral("keep_me"),
                "S6: unknown key 'custom_future_key' must be preserved across saveConfig()");

    // 2. Exclusively lock cfgPath so QSaveFile::commit() fails -> must log Russian warning
    FileLockGuard lock;
    lock.lockExclusive(cfgPath);
    logArea->clear();
    qualityCombo->setCurrentIndex(3); // 480p
    QCoreApplication::processEvents();
    const QString logText = logArea->toPlainText();
    lock.unlock();

    TEST_ASSERT(logText.contains(QStringLiteral("Не удалось сохранить настройки")),
                "S6: failed saveConfig() must log warning to LogArea, got: " + logText.toStdString());
}

void testS7MmssOver60MinAcceptedInBuilderAndUi(const QString &selfFakeYtDlpDir) {
    QTemporaryDir sandbox;
    TEST_ASSERT(sandbox.isValid(), "S7 sandbox");
    const QString downloadsDir = QDir(sandbox.path()).filePath(QStringLiteral("downloads"));
    const QString toolsDir = QDir(sandbox.path()).filePath(QStringLiteral("tools"));
    TEST_ASSERT(QDir().mkpath(downloadsDir) && QDir().mkpath(toolsDir), "S7 dirs");

    double sec = -1.0;
    QString formatted;
    TEST_ASSERT(CommandBuilder::parseTimestampToSeconds(QStringLiteral("90:00"), sec, &formatted) &&
                sec == 5400.0 && formatted == QStringLiteral("01:30:00"),
                "S7: '90:00' must parse to 5400s / 01:30:00");
    TEST_ASSERT(CommandBuilder::formatTimestamp(QStringLiteral("90:00")) == QStringLiteral("01:30:00"),
                "S7: formatTimestamp('90:00') must be 01:30:00");

    const QStringList cmd = CommandBuilder::buildCommand(
        QStringLiteral("https://example.test/long"), QStringLiteral("720p"), DownloadMode::Video,
        downloadsDir, QString(), QStringLiteral("90:00"), QStringLiteral("95:00"));
    const int secIdx = cmd.indexOf(QStringLiteral("--download-sections"));
    TEST_ASSERT(secIdx >= 0 && secIdx + 1 < cmd.size() &&
                cmd[secIdx + 1] == QStringLiteral("*01:30:00-01:35:00"),
                "S7: expected --download-sections *01:30:00-01:35:00");

    const QString k1 = CommandBuilder::computeJobKey(
        QStringLiteral("https://example.test/long"), QStringLiteral("720p"), DownloadMode::Video,
        QString(), QStringLiteral("90"), QString());
    const QString k2 = CommandBuilder::computeJobKey(
        QStringLiteral("https://example.test/long"), QStringLiteral("720p"), DownloadMode::Video,
        QString(), QStringLiteral("90:00"), QString());
    const QString k3 = CommandBuilder::computeJobKey(
        QStringLiteral("https://example.test/long"), QStringLiteral("720p"), DownloadMode::Video,
        QString(), QStringLiteral("01:30:00"), QString());
    TEST_ASSERT(k1 == k2 && k2 == k3, "S7: canonical job key must match across '90', '90:00', and '01:30:00'");

    const QString cfgPath = QDir(sandbox.path()).filePath(QStringLiteral("s7_config.json"));
    TEST_ASSERT(writeTestFile(cfgPath, QStringLiteral("{\"output_dir\":\"%1\",\"is_dark\":true,\"quality\":\"1080p\"}")
                                           .arg(QDir::fromNativeSeparators(downloadsDir)).toUtf8()),
                "S7 write config");
    ScopedEnvVar cfgEnv("UML_CONFIG_PATH", cfgPath.toUtf8());
    ScopedEnvVar toolsEnv("UML_TOOLS_DIR", toolsDir.toUtf8());
    const QString qtBinDir = QLibraryInfo::path(QLibraryInfo::BinariesPath);
    const QString newPath = QDir::toNativeSeparators(selfFakeYtDlpDir) + QLatin1Char(';') +
                            QDir::toNativeSeparators(qtBinDir) + QLatin1Char(';') +
                            QString::fromLocal8Bit(qgetenv("PATH"));
    ScopedEnvVar pathEnv("PATH", newPath.toLocal8Bit());

    MainWindow w;
    auto *panel = w.findChild<MainPanel *>();
    auto *runner = w.findChild<ProcessRunner *>();
    auto *urlInput = w.findChild<QLineEdit *>(QStringLiteral("UrlInput"));
    auto *cropCheck = w.findChild<QCheckBox *>(QStringLiteral("timeCropCheckbox"));
    auto *startEdit = w.findChild<QLineEdit *>(QStringLiteral("timeStartInput"));
    auto *endEdit = w.findChild<QLineEdit *>(QStringLiteral("timeEndInput"));
    auto *statusLabel = w.findChild<QLabel *>(QStringLiteral("StatusLabel"));
    TEST_ASSERT(panel && runner && urlInput && cropCheck && startEdit && endEdit && statusLabel,
                "S7: missing MainWindow child widgets");
    RunnerCleanupGuard guard{runner};

    // Invalid seconds >= 60 ("90:60") must still be blocked in UI
    urlInput->setText(QStringLiteral("https://example.test/hang"));
    cropCheck->setChecked(true);
    startEdit->setText(QStringLiteral("90:60"));
    endEdit->setText(QString());
    panel->downloadButton()->click();
    QCoreApplication::processEvents();
    TEST_ASSERT(!runner->isRunning(), "S7: invalid '90:60' must block download start");
    TEST_ASSERT(statusLabel->text().startsWith(QStringLiteral("⚠")),
                "S7: expected warning status for '90:60'");

    // Valid MM:SS with minutes >= 60 ("90:00".."95:00") must be accepted and start download
    statusLabel->setText(QStringLiteral("reset"));
    startEdit->setText(QStringLiteral("90:00"));
    endEdit->setText(QStringLiteral("95:00"));
    panel->downloadButton()->click();
    TEST_ASSERT(waitUntil([&] { return runner->isRunning(); }, 5000),
                "S7: valid '90:00'..'95:00' must start download instead of being rejected");
    runner->cancel();
    TEST_ASSERT(waitUntil([&] { return !runner->isRunning() && !runner->isPaused(); }, 8000),
                "S7: cancel after start did not finish");
}

// ---- Real yt-dlp + ffmpeg Scenarios (R1..R4) --------------------------------

int runRealYtDlpSuite(const QString &ytdlpPath, const QString &ffmpegDir) {
    TEST_ASSERT(QFileInfo::exists(ytdlpPath), "real yt-dlp.exe not found: " + ytdlpPath.toStdString());
    const QString ffmpegExe = QDir(ffmpegDir).filePath(QStringLiteral("ffmpeg.exe"));
    const QString ffprobeExe = QDir(ffmpegDir).filePath(QStringLiteral("ffprobe.exe"));
    TEST_ASSERT(QFileInfo::exists(ffmpegExe) && QFileInfo::exists(ffprobeExe),
                "ffmpeg.exe / ffprobe.exe not found in: " + ffmpegDir.toStdString());

    QTemporaryDir mediaDir;
    TEST_ASSERT(mediaDir.isValid(), "mediaDir");

    auto makeTs = [&](const QString &name, const QString &size) -> QByteArray {
        const QString path = QDir(mediaDir.path()).filePath(name);
        runFfmpegChecked(ffmpegExe, {
            QStringLiteral("-y"),
            QStringLiteral("-f"), QStringLiteral("lavfi"),
            QStringLiteral("-i"), QStringLiteral("testsrc=size=%1:rate=25:duration=1").arg(size),
            QStringLiteral("-f"), QStringLiteral("lavfi"),
            QStringLiteral("-i"), QStringLiteral("sine=frequency=440:duration=1"),
            QStringLiteral("-c:v"), QStringLiteral("libx264"),
            QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
            QStringLiteral("-preset"), QStringLiteral("ultrafast"),
            QStringLiteral("-c:a"), QStringLiteral("aac"),
            QStringLiteral("-f"), QStringLiteral("mpegts"),
            QDir::toNativeSeparators(path)
        });
        return readAllBytes(path);
    };

    const QByteArray ts360 = makeTs(QStringLiteral("seg360.ts"), QStringLiteral("640x360"));
    const QByteArray ts720 = makeTs(QStringLiteral("seg720.ts"), QStringLiteral("1280x720"));
    const QByteArray ts1080 = makeTs(QStringLiteral("seg1080.ts"), QStringLiteral("1920x1080"));

    const QString directMp4Path = QDir(mediaDir.path()).filePath(QStringLiteral("direct720.mp4"));
    runFfmpegChecked(ffmpegExe, {
        QStringLiteral("-y"),
        QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("testsrc=size=1280x720:rate=25:duration=1"),
        QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("sine=frequency=440:duration=1"),
        QStringLiteral("-c:v"), QStringLiteral("libx264"),
        QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
        QStringLiteral("-preset"), QStringLiteral("ultrafast"),
        QStringLiteral("-c:a"), QStringLiteral("aac"),
        QStringLiteral("-movflags"), QStringLiteral("+faststart"),
        QDir::toNativeSeparators(directMp4Path)
    });
    const QByteArray directMp4 = readAllBytes(directMp4Path);

    LocalHttpServer server;
    server.setRoute(QStringLiteral("/seg360.ts"), "video/mp2t", ts360);
    server.setRoute(QStringLiteral("/seg720.ts"), "video/mp2t", ts720);
    server.setRoute(QStringLiteral("/seg1080.ts"), "video/mp2t", ts1080);
    server.setRoute(QStringLiteral("/direct_sample.mp4"), "video/mp4", directMp4);

    auto mediaPlaylist = [](const QByteArray &segName) -> QByteArray {
        return "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n#EXTINF:1.0,\n" + segName + "\n#EXT-X-ENDLIST\n";
    };
    server.setRoute(QStringLiteral("/media360.m3u8"), "application/vnd.apple.mpegurl", mediaPlaylist("seg360.ts"));
    server.setRoute(QStringLiteral("/media720.m3u8"), "application/vnd.apple.mpegurl", mediaPlaylist("seg720.ts"));
    server.setRoute(QStringLiteral("/media1080.m3u8"), "application/vnd.apple.mpegurl", mediaPlaylist("seg1080.ts"));

    server.setRoute(QStringLiteral("/only720.m3u8"), "application/vnd.apple.mpegurl",
                    "#EXTM3U\n"
                    "#EXT-X-STREAM-INF:BANDWIDTH=1200000,RESOLUTION=1280x720\n"
                    "media720.m3u8\n");

    server.setRoute(QStringLiteral("/multi.m3u8"), "application/vnd.apple.mpegurl",
                    "#EXTM3U\n"
                    "#EXT-X-STREAM-INF:BANDWIDTH=400000,RESOLUTION=640x360\n"
                    "media360.m3u8\n"
                    "#EXT-X-STREAM-INF:BANDWIDTH=1200000,RESOLUTION=1280x720\n"
                    "media720.m3u8\n"
                    "#EXT-X-STREAM-INF:BANDWIDTH=2500000,RESOLUTION=1920x1080\n"
                    "media1080.m3u8\n");

    struct Case {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Case> cases = {
        {"R1_hls_only_720p_rejected_when_360p_selected", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R1 outDir");
            QStringList args = CommandBuilder::buildCommand(
                server.urlFor(QStringLiteral("/only720.m3u8")), QStringLiteral("360p"),
                DownloadMode::Video, outDir.path());
            args = patchCommand(args, ytdlpPath, ffmpegDir);
            const RunResult r = runProcess(args, outDir.path(), 60000);
            TEST_ASSERT(r.finished && !r.success && r.exitCode != 0,
                        "R1: 720p-only HLS must be rejected under 360p cap (got success=" +
                        std::to_string(r.success) + ", rc=" + std::to_string(r.exitCode) + ")");
            const QFileInfoList files = QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
            TEST_ASSERT(files.isEmpty(), "R1: no media file must be produced in outputDir");
            bool sawRuStatus = false;
            for (const QString &st : r.statuses) {
                if (st.contains(QStringLiteral("Выбранное качество недоступно"))) {
                    sawRuStatus = true;
                    break;
                }
            }
            TEST_ASSERT(sawRuStatus, "R1: expected Russian unavailable-quality status");
        }},
        {"R2_hls_multi_variant_picks_720p_cap", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R2 outDir");
            QStringList args = CommandBuilder::buildCommand(
                server.urlFor(QStringLiteral("/multi.m3u8")), QStringLiteral("720p"),
                DownloadMode::Video, outDir.path(), QStringLiteral("multi_cap"));
            args = patchCommand(args, ytdlpPath, ffmpegDir);
            const RunResult r = runProcess(args, outDir.path(), 60000);
            TEST_ASSERT(r.finished && r.success && r.exitCode == 0,
                        "R2: multi-variant HLS under 720p cap must succeed");
            const QString outMp4 = QDir(outDir.path()).filePath(QStringLiteral("multi_cap.mp4"));
            TEST_ASSERT(QFileInfo::exists(outMp4), "R2: multi_cap.mp4 missing");
            const int h = probeVideoHeight(ffprobeExe, outMp4);
            TEST_ASSERT(h == 720, "R2: expected height 720, got " + std::to_string(h));
        }},
        {"R3_direct_mp4_unknown_height_succeeds_under_360p_cap", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R3 outDir");
            QStringList args = CommandBuilder::buildCommand(
                server.urlFor(QStringLiteral("/direct_sample.mp4")), QStringLiteral("360p"),
                DownloadMode::Video, outDir.path(), QStringLiteral("direct_cap"));
            args = patchCommand(args, ytdlpPath, ffmpegDir);
            const RunResult r = runProcess(args, outDir.path(), 60000);
            TEST_ASSERT(r.finished && r.success && r.exitCode == 0,
                        "R3: direct MP4 with unknown height must succeed under 360p cap");
            const QString outMp4 = QDir(outDir.path()).filePath(QStringLiteral("direct_cap.mp4"));
            TEST_ASSERT(QFileInfo::exists(outMp4) && QFileInfo(outMp4).size() > 0,
                        "R3: direct_cap.mp4 missing or empty");
        }},
        {"R4_info_json_720p_plus_m4a_rejected_under_360p_cap", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R4 outDir");
            const QString infoPath = QDir(outDir.path()).filePath(QStringLiteral("cap_check.info.json"));
            const QByteArray infoJson =
                "{\n"
                "  \"id\": \"cap720\",\n"
                "  \"title\": \"Cap Check 720p Only\",\n"
                "  \"extractor\": \"youtube\",\n"
                "  \"extractor_key\": \"Youtube\",\n"
                "  \"webpage_url\": \"https://www.youtube.com/watch?v=cap720\",\n"
                "  \"formats\": [\n"
                "    {\"format_id\": \"140\", \"ext\": \"m4a\", \"vcodec\": \"none\", \"acodec\": \"mp4a.40.2\", \"abr\": 128, \"url\": \"http://127.0.0.1/a140.m4a\"},\n"
                "    {\"format_id\": \"136\", \"ext\": \"mp4\", \"vcodec\": \"avc1.4d401f\", \"acodec\": \"none\", \"width\": 1280, \"height\": 720, \"url\": \"http://127.0.0.1/v136.mp4\"},\n"
                "    {\"format_id\": \"22\", \"ext\": \"mp4\", \"vcodec\": \"avc1.64001f\", \"acodec\": \"mp4a.40.2\", \"width\": 1280, \"height\": 720, \"url\": \"http://127.0.0.1/m22.mp4\"}\n"
                "  ]\n"
                "}\n";
            TEST_ASSERT(writeTestFile(infoPath, infoJson), "R4 write info.json");

            const QStringList built = CommandBuilder::buildCommand(
                QStringLiteral("https://www.youtube.com/watch?v=cap720"),
                QStringLiteral("360p"), DownloadMode::Video, outDir.path());
            const int fIdx = built.indexOf(QStringLiteral("-f"));
            const int sIdx = built.indexOf(QStringLiteral("-S"));
            TEST_ASSERT(fIdx >= 0 && fIdx + 1 < built.size(), "R4: -f missing");
            TEST_ASSERT(sIdx >= 0 && sIdx + 1 < built.size(), "R4: -S missing");

            QProcess p;
            p.setProcessChannelMode(QProcess::MergedChannels);
            p.start(ytdlpPath, {
                QStringLiteral("--ignore-config"),
                QStringLiteral("--simulate"),
                QStringLiteral("--load-info-json"), QDir::toNativeSeparators(infoPath),
                QStringLiteral("-f"), built[fIdx + 1],
                QStringLiteral("-S"), built[sIdx + 1]
            });
            TEST_ASSERT(p.waitForFinished(30000), "R4: yt-dlp simulate timed out");
            const QString combined = QString::fromUtf8(p.readAll());
            TEST_ASSERT(p.exitCode() != 0,
                        "R4: 720p+m4a info.json must be rejected under 360p cap; output=" + combined.toStdString());
            TEST_ASSERT(combined.contains(QStringLiteral("Requested format is not available"), Qt::CaseInsensitive),
                        "R4: expected 'Requested format is not available', got: " + combined.toStdString());
        }},
        {"R5_info_json_vertical_1080x1920_accepted_under_1080p_rejected_under_720p", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R5 outDir");
            const QString infoPath = QDir(outDir.path()).filePath(QStringLiteral("vert1080.info.json"));
            const QByteArray infoJson =
                "{\n"
                "  \"id\": \"vert1080\",\n"
                "  \"title\": \"Vertical 1080x1920\",\n"
                "  \"extractor\": \"youtube\",\n"
                "  \"extractor_key\": \"Youtube\",\n"
                "  \"webpage_url\": \"https://www.youtube.com/shorts/vert1080\",\n"
                "  \"formats\": [\n"
                "    {\"format_id\": \"140\", \"ext\": \"m4a\", \"vcodec\": \"none\", \"acodec\": \"mp4a.40.2\", \"abr\": 128, \"url\": \"http://127.0.0.1/a140.m4a\"},\n"
                "    {\"format_id\": \"137\", \"ext\": \"mp4\", \"vcodec\": \"avc1.640028\", \"acodec\": \"none\", \"width\": 1080, \"height\": 1920, \"fps\": 30, \"url\": \"http://127.0.0.1/v137.mp4\"}\n"
                "  ]\n"
                "}\n";
            TEST_ASSERT(writeTestFile(infoPath, infoJson), "R5 write info.json");

            auto runSim = [&](const QString &quality, int &outRc) -> QString {
                const QStringList built = CommandBuilder::buildCommand(
                    QStringLiteral("https://www.youtube.com/shorts/vert1080"),
                    quality, DownloadMode::Video, outDir.path());
                const int fIdx = built.indexOf(QStringLiteral("-f"));
                const int sIdx = built.indexOf(QStringLiteral("-S"));
                TEST_ASSERT(fIdx >= 0 && fIdx + 1 < built.size() && sIdx >= 0 && sIdx + 1 < built.size(),
                            "R5: -f/-S missing");
                QProcess p;
                p.setProcessChannelMode(QProcess::MergedChannels);
                p.start(ytdlpPath, {
                    QStringLiteral("--ignore-config"),
                    QStringLiteral("--simulate"),
                    QStringLiteral("--load-info-json"), QDir::toNativeSeparators(infoPath),
                    QStringLiteral("-f"), built[fIdx + 1],
                    QStringLiteral("-S"), built[sIdx + 1],
                    QStringLiteral("-O"), QStringLiteral("%(format_id)s %(width)sx%(height)s")
                });
                TEST_ASSERT(p.waitForFinished(30000), "R5: yt-dlp simulate timed out");
                outRc = p.exitCode();
                return QString::fromUtf8(p.readAll()).trimmed();
            };

            int rc1080 = -1;
            const QString out1080 = runSim(QStringLiteral("1080p"), rc1080);
            TEST_ASSERT(rc1080 == 0 && out1080 == QStringLiteral("137+140 1080x1920"),
                        "R5A: vertical 1080x1920 must be ACCEPTED under 1080p cap; rc=" +
                        std::to_string(rc1080) + " out=" + out1080.toStdString());

            int rc720 = -1;
            const QString out720 = runSim(QStringLiteral("720p"), rc720);
            TEST_ASSERT(rc720 != 0 && out720.contains(QStringLiteral("Requested format is not available"), Qt::CaseInsensitive),
                        "R5B: vertical 1080x1920 must be REJECTED under 720p cap; rc=" +
                        std::to_string(rc720) + " out=" + out720.toStdString());
        }},
        {"R6_info_json_vertical_ladder_picks_shorter_side_cap", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R6 outDir");

            auto runSim = [&](const QString &infoPath, const QString &quality, int &outRc) -> QString {
                const QStringList built = CommandBuilder::buildCommand(
                    QStringLiteral("https://www.youtube.com/shorts/vmulti"),
                    quality, DownloadMode::Video, outDir.path());
                const int fIdx = built.indexOf(QStringLiteral("-f"));
                const int sIdx = built.indexOf(QStringLiteral("-S"));
                TEST_ASSERT(fIdx >= 0 && fIdx + 1 < built.size() && sIdx >= 0 && sIdx + 1 < built.size(),
                            "R6: -f/-S missing");
                QProcess p;
                p.setProcessChannelMode(QProcess::MergedChannels);
                p.start(ytdlpPath, {
                    QStringLiteral("--ignore-config"),
                    QStringLiteral("--simulate"),
                    QStringLiteral("--load-info-json"), QDir::toNativeSeparators(infoPath),
                    QStringLiteral("-f"), built[fIdx + 1],
                    QStringLiteral("-S"), built[sIdx + 1],
                    QStringLiteral("-O"), QStringLiteral("%(format_id)s %(width)sx%(height)s")
                });
                TEST_ASSERT(p.waitForFinished(30000), "R6: yt-dlp simulate timed out");
                outRc = p.exitCode();
                return QString::fromUtf8(p.readAll()).trimmed();
            };

            // 6A: Separate bestvideo+bestaudio vertical ladder (360..2160 shorter side)
            const QString sepPath = QDir(outDir.path()).filePath(QStringLiteral("vert_ladder.info.json"));
            TEST_ASSERT(writeTestFile(sepPath,
                "{\n"
                "  \"id\": \"vmulti\", \"title\": \"Vertical Ladder\", \"extractor\": \"youtube\", \"extractor_key\": \"Youtube\",\n"
                "  \"webpage_url\": \"https://www.youtube.com/shorts/vmulti\",\n"
                "  \"formats\": [\n"
                "    {\"format_id\": \"140\", \"ext\": \"m4a\", \"vcodec\": \"none\", \"acodec\": \"mp4a.40.2\", \"abr\": 128, \"url\": \"http://127.0.0.1/a140.m4a\"},\n"
                "    {\"format_id\": \"v360\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"width\": 360, \"height\": 640, \"fps\": 30, \"url\": \"http://127.0.0.1/v360.mp4\"},\n"
                "    {\"format_id\": \"v540\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"width\": 540, \"height\": 960, \"fps\": 30, \"url\": \"http://127.0.0.1/v540.mp4\"},\n"
                "    {\"format_id\": \"v720\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"width\": 720, \"height\": 1280, \"fps\": 30, \"url\": \"http://127.0.0.1/v720.mp4\"},\n"
                "    {\"format_id\": \"v1080\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"width\": 1080, \"height\": 1920, \"fps\": 30, \"url\": \"http://127.0.0.1/v1080.mp4\"},\n"
                "    {\"format_id\": \"v2160\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"width\": 2160, \"height\": 3840, \"fps\": 30, \"url\": \"http://127.0.0.1/v2160.mp4\"}\n"
                "  ]\n"
                "}\n"), "R6A write info.json");

            int rc = -1;
            QString out = runSim(sepPath, QStringLiteral("1080p"), rc);
            TEST_ASSERT(rc == 0 && out == QStringLiteral("v1080+140 1080x1920"),
                        "R6A(1080p): expected v1080+140 1080x1920, got rc=" + std::to_string(rc) + " out=" + out.toStdString());
            out = runSim(sepPath, QStringLiteral("720p"), rc);
            TEST_ASSERT(rc == 0 && out == QStringLiteral("v720+140 720x1280"),
                        "R6A(720p): expected v720+140 720x1280, got rc=" + std::to_string(rc) + " out=" + out.toStdString());
            out = runSim(sepPath, QStringLiteral("360p"), rc);
            TEST_ASSERT(rc == 0 && out == QStringLiteral("v360+140 360x640"),
                        "R6A(360p): expected v360+140 360x640, got rc=" + std::to_string(rc) + " out=" + out.toStdString());

            // 6B: Pre-merged vertical formats (TikTok-style, no separate bestaudio)
            const QString muxPath = QDir(outDir.path()).filePath(QStringLiteral("vert_muxed.info.json"));
            TEST_ASSERT(writeTestFile(muxPath,
                "{\n"
                "  \"id\": \"vmux\", \"title\": \"Vertical Muxed\", \"extractor\": \"tiktok\", \"extractor_key\": \"TikTok\",\n"
                "  \"webpage_url\": \"https://www.tiktok.com/@u/video/123\",\n"
                "  \"formats\": [\n"
                "    {\"format_id\": \"b576\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"mp4a\", \"width\": 576, \"height\": 1024, \"fps\": 30, \"url\": \"http://127.0.0.1/b576.mp4\"},\n"
                "    {\"format_id\": \"b720\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"mp4a\", \"width\": 720, \"height\": 1280, \"fps\": 30, \"url\": \"http://127.0.0.1/b720.mp4\"},\n"
                "    {\"format_id\": \"b1080\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"mp4a\", \"width\": 1080, \"height\": 1920, \"fps\": 30, \"url\": \"http://127.0.0.1/b1080.mp4\"}\n"
                "  ]\n"
                "}\n"), "R6B write info.json");

            out = runSim(muxPath, QStringLiteral("1080p"), rc);
            TEST_ASSERT(rc == 0 && out == QStringLiteral("b1080 1080x1920"),
                        "R6B(1080p): expected b1080 1080x1920, got rc=" + std::to_string(rc) + " out=" + out.toStdString());
            out = runSim(muxPath, QStringLiteral("720p"), rc);
            TEST_ASSERT(rc == 0 && out == QStringLiteral("b720 720x1280"),
                        "R6B(720p): expected b720 720x1280, got rc=" + std::to_string(rc) + " out=" + out.toStdString());
        }},
        {"R7_info_json_landscape_never_exceeds_cap", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R7 outDir");

            auto runSim = [&](const QString &infoPath, const QString &quality, int &outRc) -> QString {
                const QStringList built = CommandBuilder::buildCommand(
                    QStringLiteral("https://www.youtube.com/watch?v=land1"),
                    quality, DownloadMode::Video, outDir.path());
                const int fIdx = built.indexOf(QStringLiteral("-f"));
                const int sIdx = built.indexOf(QStringLiteral("-S"));
                TEST_ASSERT(fIdx >= 0 && fIdx + 1 < built.size() && sIdx >= 0 && sIdx + 1 < built.size(),
                            "R7: -f/-S missing");
                QProcess p;
                p.setProcessChannelMode(QProcess::MergedChannels);
                p.start(ytdlpPath, {
                    QStringLiteral("--ignore-config"),
                    QStringLiteral("--simulate"),
                    QStringLiteral("--load-info-json"), QDir::toNativeSeparators(infoPath),
                    QStringLiteral("-f"), built[fIdx + 1],
                    QStringLiteral("-S"), built[sIdx + 1],
                    QStringLiteral("-O"), QStringLiteral("%(format_id)s %(width)sx%(height)s")
                });
                TEST_ASSERT(p.waitForFinished(30000), "R7: yt-dlp simulate timed out");
                outRc = p.exitCode();
                return QString::fromUtf8(p.readAll()).trimmed();
            };

            // 7A: Standard landscape ladder (360..1440): 720p cap must never pick 1080p, 1080p cap must never pick 1440p
            const QString landPath = QDir(outDir.path()).filePath(QStringLiteral("land_ladder.info.json"));
            TEST_ASSERT(writeTestFile(landPath,
                "{\n"
                "  \"id\": \"land1\", \"title\": \"Landscape Ladder\", \"extractor\": \"youtube\", \"extractor_key\": \"Youtube\",\n"
                "  \"webpage_url\": \"https://www.youtube.com/watch?v=land1\",\n"
                "  \"formats\": [\n"
                "    {\"format_id\": \"140\", \"ext\": \"m4a\", \"vcodec\": \"none\", \"acodec\": \"mp4a.40.2\", \"abr\": 128, \"url\": \"http://127.0.0.1/a140.m4a\"},\n"
                "    {\"format_id\": \"l360\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"width\": 640, \"height\": 360, \"fps\": 30, \"url\": \"http://127.0.0.1/l360.mp4\"},\n"
                "    {\"format_id\": \"l720\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"width\": 1280, \"height\": 720, \"fps\": 30, \"url\": \"http://127.0.0.1/l720.mp4\"},\n"
                "    {\"format_id\": \"l1080\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"width\": 1920, \"height\": 1080, \"fps\": 30, \"url\": \"http://127.0.0.1/l1080.mp4\"},\n"
                "    {\"format_id\": \"l1440\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"width\": 2560, \"height\": 1440, \"fps\": 30, \"url\": \"http://127.0.0.1/l1440.mp4\"}\n"
                "  ]\n"
                "}\n"), "R7A write info.json");

            int rc = -1;
            QString out = runSim(landPath, QStringLiteral("720p"), rc);
            TEST_ASSERT(rc == 0 && out == QStringLiteral("l720+140 1280x720"),
                        "R7A(720p): landscape exceeded 720p cap: rc=" + std::to_string(rc) + " out=" + out.toStdString());
            out = runSim(landPath, QStringLiteral("1080p"), rc);
            TEST_ASSERT(rc == 0 && out == QStringLiteral("l1080+140 1920x1080"),
                        "R7A(1080p): landscape exceeded 1080p cap: rc=" + std::to_string(rc) + " out=" + out.toStdString());

            // 7B: Ultrawide 1920x800 (shorter side 800 > 720) and height=1080/width=null must BOTH be rejected under 720p cap
            const QString uwPath = QDir(outDir.path()).filePath(QStringLiteral("uw800.info.json"));
            TEST_ASSERT(writeTestFile(uwPath,
                "{\n"
                "  \"id\": \"uw800\", \"title\": \"Ultrawide 1920x800\", \"extractor\": \"youtube\", \"extractor_key\": \"Youtube\",\n"
                "  \"webpage_url\": \"https://www.youtube.com/watch?v=uw800\",\n"
                "  \"formats\": [\n"
                "    {\"format_id\": \"140\", \"ext\": \"m4a\", \"vcodec\": \"none\", \"acodec\": \"mp4a.40.2\", \"abr\": 128, \"url\": \"http://127.0.0.1/a140.m4a\"},\n"
                "    {\"format_id\": \"uw\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"width\": 1920, \"height\": 800, \"fps\": 30, \"url\": \"http://127.0.0.1/uw.mp4\"}\n"
                "  ]\n"
                "}\n"), "R7B1 write info.json");
            out = runSim(uwPath, QStringLiteral("720p"), rc);
            TEST_ASSERT(rc != 0 && out.contains(QStringLiteral("Requested format is not available"), Qt::CaseInsensitive),
                        "R7B1: 1920x800 must be rejected under 720p cap; rc=" + std::to_string(rc) + " out=" + out.toStdString());

            const QString noWPath = QDir(outDir.path()).filePath(QStringLiteral("no_width_1080.info.json"));
            TEST_ASSERT(writeTestFile(noWPath,
                "{\n"
                "  \"id\": \"now1080\", \"title\": \"Height 1080 No Width\", \"extractor\": \"youtube\", \"extractor_key\": \"Youtube\",\n"
                "  \"webpage_url\": \"https://www.youtube.com/watch?v=now1080\",\n"
                "  \"formats\": [\n"
                "    {\"format_id\": \"140\", \"ext\": \"m4a\", \"vcodec\": \"none\", \"acodec\": \"mp4a.40.2\", \"abr\": 128, \"url\": \"http://127.0.0.1/a140.m4a\"},\n"
                "    {\"format_id\": \"nw\", \"ext\": \"mp4\", \"vcodec\": \"avc1\", \"acodec\": \"none\", \"height\": 1080, \"fps\": 30, \"url\": \"http://127.0.0.1/nw.mp4\"}\n"
                "  ]\n"
                "}\n"), "R7B2 write info.json");
            out = runSim(noWPath, QStringLiteral("720p"), rc);
            TEST_ASSERT(rc != 0 && out.contains(QStringLiteral("Requested format is not available"), Qt::CaseInsensitive),
                        "R7B2: height=1080 with unknown width must be rejected under 720p cap; rc=" + std::to_string(rc) + " out=" + out.toStdString());
        }}
    };

    int passed = 0;
    int failed = 0;
    for (const auto &c : cases) {
        try {
            c.fn();
            std::cout << "[PASS] " << c.name << std::endl;
            ++passed;
        } catch (const TestFailure &ex) {
            std::cerr << "[FAIL] " << c.name << ": " << ex.what() << std::endl;
            ++failed;
        }
    }
    std::cout << "H3-1 REAL YT-DLP SUMMARY: " << passed << " passed, " << failed << " failed" << std::endl;
    return (failed == 0) ? 0 : 1;
}

} // namespace

int main(int argc, char *argv[]) {
    const int fakeRc = maybeRunFakeYtDlpMode(argc, argv);
    if (fakeRc >= 0) {
        return fakeRc;
    }

    QString realYtDlp;
    QString ffmpegDir;
    QString fakeExe;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QStringLiteral("--real-ytdlp") && i + 1 < argc) {
            realYtDlp = QString::fromLocal8Bit(argv[++i]);
        } else if (a == QStringLiteral("--ffmpeg-dir") && i + 1 < argc) {
            ffmpegDir = QString::fromLocal8Bit(argv[++i]);
        } else if (fakeExe.isEmpty()) {
            fakeExe = a;
        }
    }

    if (!realYtDlp.isEmpty()) {
        QCoreApplication app(argc, argv);
        try {
            return runRealYtDlpSuite(realYtDlp, ffmpegDir);
        } catch (const TestFailure &ex) {
            std::cerr << "FAIL: " << ex.what() << std::endl;
            return 1;
        }
    }

    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }

    QApplication app(argc, argv);

    if (fakeExe.isEmpty()) {
        fakeExe = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("FakeYtDlp.exe"));
    }
    if (!QFileInfo::exists(fakeExe)) {
        std::cerr << "FAIL: FakeYtDlp.exe not found: " << fakeExe.toStdString() << std::endl;
        return 1;
    }

    // Stage a self-copy as yt-dlp.exe in a temporary bin dir for UI scenario S2.
    QTemporaryDir binSandbox;
    if (!binSandbox.isValid()) {
        std::cerr << "FAIL: failed to create binSandbox" << std::endl;
        return 1;
    }
    const QString fakeYtDlpPath = QDir(binSandbox.path()).filePath(QStringLiteral("yt-dlp.exe"));
    if (!QFile::copy(QCoreApplication::applicationFilePath(), fakeYtDlpPath)) {
        std::cerr << "FAIL: failed to stage self-copy yt-dlp.exe" << std::endl;
        return 1;
    }

    struct Case {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Case> cases = {
        {"S1_capped_format_and_m4a_sort_and_no_dead_merger", []() { testS1CappedFormatAndM4aSortAndNoDeadMerger(); }},
        {"S2_crop_validation_blocks_invalid_and_reverse_in_ui", [&]() { testS2CropValidationBlocksInvalidAndReverseInUi(binSandbox.path()); }},
        {"S3_tiktok_query_preserves_item_id_strips_tracking", []() { testS3TikTokQueryPreservesItemIdStripsTracking(); }},
        {"S4_youtube_detection_ignores_output_dir_path", [&]() { testS4YoutubeDetectionIgnoresOutputDirPath(fakeExe); }},
        {"S5_progress_parser_disk_full_and_unavailable_quality_ru", []() { testS5ProgressParserDiskFullAndUnavailableQualityRu(); }},
        {"S6_save_config_preserves_unknown_keys_and_logs_failure", []() { testS6SaveConfigPreservesUnknownKeysAndLogsFailure(); }},
        {"S7_mmss_over_60_min_accepted_in_builder_and_ui", [&]() { testS7MmssOver60MinAcceptedInBuilderAndUi(binSandbox.path()); }},
    };

    int passed = 0;
    int failed = 0;
    for (const auto &c : cases) {
        try {
            c.fn();
            std::cout << "[PASS] " << c.name << std::endl;
            ++passed;
        } catch (const TestFailure &ex) {
            std::cerr << "[FAIL] " << c.name << ": " << ex.what() << std::endl;
            ++failed;
        }
    }

    std::cout << "H3-1 OFFLINE SUMMARY: " << passed << " passed, " << failed << " failed" << std::endl;
    return (failed == 0) ? 0 : 1;
}
