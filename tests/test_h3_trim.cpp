// Stage H3-2 regression tests (trim validation via ffprobe/QImageReader & async 2-step direct-MP4 fallback).
// Uses ONLY the public API present in base H3-1 so this exact source compiles unmodified
// on H3-1 (failing-before proof) and on Stage H3-2 (passing-after verification).
//
// Modes:
//   1. Default ctest / offline mode (S1..S8):
//        TestH3Trim.exe <path-to-FakeYtDlp.exe>
//   2. Real bundled yt-dlp + ffmpeg + ffprobe local HTTP mode (R1..R5):
//        TestH3Trim.exe --real-ytdlp <path-to-yt-dlp.exe> --ffmpeg-dir <path-to-ffmpeg-dir>

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>
#include "CommandBuilder.h"
#include "ProcessRunner.h"
#include "test_helpers.h"

namespace {

std::string toLowerAscii(const std::string &s) {
    std::string out = s;
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string readFileStd(const char *path) {
    if (!path) return {};
    FILE *fp = std::fopen(path, "rb");
    if (!fp) return {};
    std::string out;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) {
        out.append(buf, n);
    }
    std::fclose(fp);
    return out;
}

bool writeFileStd(const char *path, const char *content) {
    if (!path) return false;
    FILE *fp = std::fopen(path, "wb");
    if (!fp) return false;
    const size_t len = std::strlen(content);
    const bool ok = (std::fwrite(content, 1, len, fp) == len);
    std::fclose(fp);
    return ok;
}

int maybeRunFakeFfToolMode(int argc, char *argv[]) {
    if (argc < 1 || !argv[0]) return -1;
    std::string exe = toLowerAscii(argv[0]);
    const size_t slash = exe.find_last_of("\\/");
    const std::string base = (slash != std::string::npos) ? exe.substr(slash + 1) : exe;

    if (base == "ffprobe.exe" || base == "ffprobe") {
        if (argc < 2) return 2;
        const std::string content = readFileStd(argv[argc - 1]);
        if (content.find("FAKE_FFPROBE_EMPTY_STREAMS") != std::string::npos) {
            std::printf("{\"streams\":[],\"format\":{\"size\":\"261\"}}\n");
            std::fflush(stdout);
            return 0;
        }
        if (content.find("FAKE_FFPROBE_ATTACHED_PIC_ONLY") != std::string::npos) {
            std::printf("{\"streams\":[{\"index\":0,\"codec_type\":\"video\",\"codec_name\":\"mjpeg\","
                        "\"duration\":\"3.000000\",\"disposition\":{\"attached_pic\":1}}],"
                        "\"format\":{\"duration\":\"3.000000\",\"size\":\"1234\"}}\n");
            std::fflush(stdout);
            return 0;
        }
        if (content.find("FAKE_FFPROBE_LONG_DURATION_60S") != std::string::npos) {
            std::printf("{\"streams\":[{\"index\":0,\"codec_type\":\"video\",\"codec_name\":\"h264\","
                        "\"duration\":\"60.000000\",\"disposition\":{\"attached_pic\":0}},"
                        "{\"index\":1,\"codec_type\":\"audio\",\"codec_name\":\"aac\","
                        "\"duration\":\"60.000000\",\"disposition\":{\"attached_pic\":0}}],"
                        "\"format\":{\"duration\":\"60.000000\",\"size\":\"123456\"}}\n");
            std::fflush(stdout);
            return 0;
        }
        if (content.find("FAKE_FFPROBE_VALID_3S_AUDIO") != std::string::npos) {
            std::printf("{\"streams\":[{\"index\":0,\"codec_type\":\"audio\",\"codec_name\":\"mp3\","
                        "\"duration\":\"3.020000\",\"disposition\":{\"attached_pic\":0}}],"
                        "\"format\":{\"duration\":\"3.020000\",\"size\":\"48000\"}}\n");
            std::fflush(stdout);
            return 0;
        }
        if (content.find("FAKE_FFPROBE_VALID_3S_VIDEO") != std::string::npos) {
            std::printf("{\"streams\":[{\"index\":0,\"codec_type\":\"video\",\"codec_name\":\"h264\","
                        "\"duration\":\"3.000000\",\"disposition\":{\"attached_pic\":0}},"
                        "{\"index\":1,\"codec_type\":\"audio\",\"codec_name\":\"aac\","
                        "\"duration\":\"3.000000\",\"disposition\":{\"attached_pic\":0}}],"
                        "\"format\":{\"duration\":\"3.000000\",\"size\":\"65536\"}}\n");
            std::fflush(stdout);
            return 0;
        }
        if (content.find("FAKE_FFPROBE_VALID_6S_VIDEO") != std::string::npos) {
            std::printf("{\"streams\":[{\"index\":0,\"codec_type\":\"video\",\"codec_name\":\"h264\","
                        "\"duration\":\"6.000000\",\"disposition\":{\"attached_pic\":0}},"
                        "{\"index\":1,\"codec_type\":\"audio\",\"codec_name\":\"aac\","
                        "\"duration\":\"6.000000\",\"disposition\":{\"attached_pic\":0}}],"
                        "\"format\":{\"duration\":\"6.000000\",\"size\":\"98304\"}}\n");
            std::fflush(stdout);
            return 0;
        }
        if (content.find("FAKE_FFPROBE_VALID_8S_VIDEO") != std::string::npos) {
            std::printf("{\"streams\":[{\"index\":0,\"codec_type\":\"video\",\"codec_name\":\"h264\","
                        "\"duration\":\"8.000000\",\"disposition\":{\"attached_pic\":0}},"
                        "{\"index\":1,\"codec_type\":\"audio\",\"codec_name\":\"aac\","
                        "\"duration\":\"8.000000\",\"disposition\":{\"attached_pic\":0}}],"
                        "\"format\":{\"duration\":\"8.000000\",\"size\":\"131072\"}}\n");
            std::fflush(stdout);
            return 0;
        }
        if (content.find("FAKE_FFPROBE_SHORT_1_2S_VIDEO") != std::string::npos) {
            std::printf("{\"streams\":[{\"index\":0,\"codec_type\":\"video\",\"codec_name\":\"h264\","
                        "\"duration\":\"1.200000\",\"disposition\":{\"attached_pic\":0}},"
                        "{\"index\":1,\"codec_type\":\"audio\",\"codec_name\":\"aac\","
                        "\"duration\":\"1.200000\",\"disposition\":{\"attached_pic\":0}}],"
                        "\"format\":{\"duration\":\"1.200000\",\"size\":\"16384\"}}\n");
            std::fflush(stdout);
            return 0;
        }
        if (content.find("FAKE_FFPROBE_MISSING_DURATION_VALID_VIDEO") != std::string::npos) {
            std::printf("{\"streams\":[{\"index\":0,\"codec_type\":\"video\",\"codec_name\":\"h264\","
                        "\"disposition\":{\"attached_pic\":0}}],"
                        "\"format\":{\"format_name\":\"matroska,webm\",\"size\":\"40960\"}}\n");
            std::fflush(stdout);
            return 0;
        }
        if (content.find("FAKE_FFPROBE_EXIT1_PERMISSION_DENIED") != std::string::npos) {
            std::printf("{\n\n}\n");
            std::fflush(stdout);
            std::fprintf(stderr, "%s: Permission denied\n", argv[argc - 1]);
            std::fflush(stderr);
            return 1;
        }
        if (content.find("FAKE_FFPROBE_EXIT1_UNKNOWN_ERROR") != std::string::npos) {
            std::printf("{\n\n}\n");
            std::fflush(stdout);
            std::fprintf(stderr, "Unknown internal decoder error\n");
            std::fflush(stderr);
            return 1;
        }
        if (content.find("FAKE_FFPROBE_EXIT1_MOOV_NOT_FOUND") != std::string::npos) {
            std::printf("{\n\n}\n");
            std::fflush(stdout);
            std::fprintf(stderr, "[mov,mp4,m4a @ 0x1234] moov atom not found\n%s: Invalid data found when processing input\n", argv[argc - 1]);
            std::fflush(stderr);
            return 1;
        }
        const std::string pidTag = "FAKE_FFPROBE_SLEEP_PID:";
        const size_t pidPos = content.find(pidTag);
        if (pidPos != std::string::npos) {
            std::string pidPath = content.substr(pidPos + pidTag.size());
            while (!pidPath.empty() && (pidPath.back() == '\r' || pidPath.back() == '\n' || pidPath.back() == ' ')) {
                pidPath.pop_back();
            }
            const std::string pidStr = std::to_string(GetCurrentProcessId());
            writeFileStd(pidPath.c_str(), pidStr.c_str());
            for (;;) {
                Sleep(60000);
            }
        }
        if (content.find("FAKE_FFPROBE_SLEEP_FOREVER") != std::string::npos) {
            for (;;) {
                Sleep(60000);
            }
        }
        std::fprintf(stderr, "fake ffprobe: unrecognized input\n");
        return 1;
    }

    if (base == "ffmpeg.exe" || base == "ffmpeg") {
        const char *inPath = nullptr;
        for (int i = 1; i + 1 < argc; ++i) {
            if (std::strcmp(argv[i], "-i") == 0) {
                inPath = argv[i + 1];
                break;
            }
        }
        const char *outPath = (argc >= 2) ? argv[argc - 1] : nullptr;
        if (!inPath || !outPath) return 2;

        const std::string inData = readFileStd(inPath);
        if (inData.find("SLEEP_FOR_CANCEL") != std::string::npos) {
            std::fprintf(stderr, "FAKE_FFMPEG_STEP2B: READY\n");
            std::fflush(stderr);
            for (;;) {
                Sleep(60000);
            }
        }
        if (inData.find("FAIL_STEP2B_AFTER_PARTIAL") != std::string::npos) {
            writeFileStd(outPath, "PARTIAL_BROKEN_FFMPEG_OUTPUT");
            std::fprintf(stderr, "fake ffmpeg: simulated transcode failure\n");
            return 1;
        }
        const std::string outLower = toLowerAscii(outPath);
        const bool isMp3 = (outLower.size() >= 4 && outLower.substr(outLower.size() - 4) == ".mp3");
        if (!writeFileStd(outPath, isMp3 ? "FAKE_FFPROBE_VALID_3S_AUDIO" : "FAKE_FFPROBE_VALID_3S_VIDEO")) {
            return 1;
        }
        return 0;
    }

    return -1;
}

struct ConnectionGuard {
    QMetaObject::Connection conn;
    ~ConnectionGuard() {
        if (conn) {
            QObject::disconnect(conn);
        }
    }
};

struct RunResult {
    bool finished = false;
    bool success = false;
    int exitCode = 0;
    QStringList logs;
    QStringList statuses;
};

QStringList listStagingDirs(const QString &dir) {
    QDir d(dir);
    QStringList out;
    const QFileInfoList entries = d.entryInfoList(QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : entries) {
        if (fi.fileName().startsWith(QStringLiteral(".uml_"))) {
            out.append(fi.absoluteFilePath());
        }
    }
    return out;
}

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

RunResult runProcess(const QStringList &args, const QString &outputDir, int timeoutMs = 45000,
                     std::function<void(ProcessRunner &, const QString &)> onLog = nullptr,
                     std::function<void(ProcessRunner &)> onInit = nullptr) {
    ProcessRunner runner;
    if (onInit) {
        onInit(runner);
    }
    RunResult res;
    ConnectionGuard c1{QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        res.logs.append(line);
        if (onLog) onLog(runner, line);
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

class LocalRangeHttpServer : public QObject {
public:
    struct Route {
        QByteArray contentType;
        QByteArray body;
        bool supportRanges = true;
        qint64 advertisedHeadContentLength = -1;
        bool omitHeadContentLength = false;
        QByteArray rawHeadContentLengthOverride;
    };

    explicit LocalRangeHttpServer(QObject *parent = nullptr) : QObject(parent) {
        TEST_ASSERT(m_server.listen(QHostAddress::LocalHost, 0), "LocalRangeHttpServer listen failed");
        QObject::connect(&m_server, &QTcpServer::newConnection, this, &LocalRangeHttpServer::onNewConnection);
    }

    QString urlFor(const QString &path) const {
        return QStringLiteral("http://127.0.0.1:%1%2").arg(m_server.serverPort()).arg(path);
    }

    void setRoute(const QString &path, const QByteArray &contentType, const QByteArray &body,
                  bool supportRanges, qint64 advertisedHeadContentLength = -1,
                  bool omitHeadContentLength = false,
                  const QByteArray &rawHeadContentLengthOverride = QByteArray()) {
        m_routes.insert(path, Route{contentType, body, supportRanges, advertisedHeadContentLength,
                                    omitHeadContentLength, rawHeadContentLengthOverride});
    }

    int requestCount(const QString &path) const {
        return m_requestCounts.value(path, 0);
    }

    int headRequestCount(const QString &path) const {
        return m_headCounts.value(path, 0);
    }

    int getRequestCount(const QString &path) const {
        return m_getCounts.value(path, 0);
    }

    void resetRequestCounts() {
        m_requestCounts.clear();
        m_headCounts.clear();
        m_getCounts.clear();
    }

private:
    void onNewConnection() {
        while (QTcpSocket *sock = m_server.nextPendingConnection()) {
            auto *reqBuf = new QByteArray();
            auto handleIncoming = [this, sock, reqBuf]() {
                reqBuf->append(sock->readAll());
                const int hdrEnd = reqBuf->indexOf("\r\n\r\n");
                if (hdrEnd < 0) return;

                const QByteArray rawHdr = reqBuf->left(hdrEnd);
                reqBuf->clear();
                const QList<QByteArray> lines = rawHdr.split('\n');
                const QList<QByteArray> parts = lines.first().trimmed().split(' ');
                const QString method = (parts.size() >= 1) ? QString::fromLatin1(parts[0]) : QStringLiteral("GET");
                const QString path = (parts.size() >= 2) ? QString::fromLatin1(parts[1]) : QStringLiteral("/");

                m_requestCounts[path] = m_requestCounts.value(path, 0) + 1;
                if (method == QStringLiteral("HEAD")) {
                    m_headCounts[path] = m_headCounts.value(path, 0) + 1;
                } else {
                    m_getCounts[path] = m_getCounts.value(path, 0) + 1;
                }

                if (!m_routes.contains(path)) {
                    const QByteArray resp =
                        "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nNot Found";
                    sock->write(resp);
                    sock->flush();
                    sock->disconnectFromHost();
                    return;
                }

                const Route r = m_routes.value(path);
                const qint64 total = r.body.size();

                if (method == QStringLiteral("HEAD")) {
                    QByteArray hdr =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: " + r.contentType + "\r\n";
                    if (!r.omitHeadContentLength) {
                        if (!r.rawHeadContentLengthOverride.isEmpty()) {
                            hdr += "Content-Length: " + r.rawHeadContentLengthOverride + "\r\n";
                        } else {
                            const qint64 headLen = (r.advertisedHeadContentLength > 0)
                                ? r.advertisedHeadContentLength
                                : total;
                            hdr += "Content-Length: " + QByteArray::number(headLen) + "\r\n";
                        }
                    }
                    if (r.supportRanges) {
                        hdr += "Accept-Ranges: bytes\r\n";
                    }
                    hdr += "Connection: close\r\n\r\n";
                    sock->write(hdr);
                    sock->flush();
                    sock->disconnectFromHost();
                    return;
                }

                qint64 rangeStart = -1;
                qint64 rangeEnd = -1;
                if (r.supportRanges) {
                    static const QRegularExpression rxRange(
                        QStringLiteral(R"(^Range:\s*bytes=(\d+)-(\d*))"),
                        QRegularExpression::CaseInsensitiveOption);
                    for (int i = 1; i < lines.size(); ++i) {
                        const QString l = QString::fromLatin1(lines[i]).trimmed();
                        const QRegularExpressionMatch m = rxRange.match(l);
                        if (m.hasMatch()) {
                            rangeStart = m.captured(1).toLongLong();
                            rangeEnd = m.captured(2).isEmpty()
                                ? (total - 1)
                                : qMin(m.captured(2).toLongLong(), total - 1);
                            break;
                        }
                    }
                }

                if (r.supportRanges && rangeStart >= 0) {
                    if (rangeStart >= total || rangeStart > rangeEnd) {
                        const QByteArray resp =
                            "HTTP/1.1 416 Range Not Satisfiable\r\n"
                            "Content-Range: bytes */" + QByteArray::number(total) + "\r\n"
                            "Content-Length: 0\r\nConnection: close\r\n\r\n";
                        sock->write(resp);
                        sock->flush();
                        sock->disconnectFromHost();
                        return;
                    }
                    const qint64 len = rangeEnd - rangeStart + 1;
                    const QByteArray hdr =
                        "HTTP/1.1 206 Partial Content\r\n"
                        "Content-Type: " + r.contentType + "\r\n"
                        "Accept-Ranges: bytes\r\n"
                        "Content-Range: bytes " + QByteArray::number(rangeStart) + "-" +
                        QByteArray::number(rangeEnd) + "/" + QByteArray::number(total) + "\r\n"
                        "Content-Length: " + QByteArray::number(len) + "\r\n"
                        "Connection: close\r\n\r\n";
                    sock->write(hdr);
                    sock->write(r.body.constData() + rangeStart, len);
                    sock->flush();
                    sock->disconnectFromHost();
                    return;
                }

                // Non-Range or full GET -> 200 OK full body
                QByteArray hdr =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: " + r.contentType + "\r\n"
                    "Content-Length: " + QByteArray::number(total) + "\r\n";
                if (r.supportRanges) {
                    hdr += "Accept-Ranges: bytes\r\n";
                }
                hdr += "Connection: close\r\n\r\n";
                sock->write(hdr);
                sock->write(r.body);
                sock->flush();
                sock->disconnectFromHost();
            };
            QObject::connect(sock, &QTcpSocket::readyRead, sock, handleIncoming);
            if (sock->bytesAvailable() > 0) {
                handleIncoming();
            }
            QObject::connect(sock, &QTcpSocket::disconnected, sock, [sock, reqBuf]() {
                delete reqBuf;
                sock->deleteLater();
            });
        }
    }

    QTcpServer m_server;
    QMap<QString, Route> m_routes;
    QMap<QString, int> m_requestCounts;
    QMap<QString, int> m_headCounts;
    QMap<QString, int> m_getCounts;
};

struct ScopedEnvVar {
    QByteArray name;
    bool wasSet = false;
    QByteArray oldVal;

    ScopedEnvVar(const char *varName, const QByteArray &newVal, bool unset = false)
        : name(varName), wasSet(qEnvironmentVariableIsSet(varName)), oldVal(qgetenv(varName)) {
        if (unset) {
            qunsetenv(varName);
        } else {
            qputenv(varName, newVal);
        }
    }

    ~ScopedEnvVar() {
        if (wasSet) {
            qputenv(name.constData(), oldVal);
        } else {
            qunsetenv(name.constData());
        }
    }
};

QStringList findFilesMatchingPrefixRecursive(const QString &rootDir, const QString &prefix) {
    QStringList matches;
    QDirIterator it(rootDir,
                    QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString fullPath = it.next();
        if (it.fileName().startsWith(prefix, Qt::CaseInsensitive)) {
            matches.append(fullPath);
        }
    }
    return matches;
}

bool hasAnyWarningLog(const QStringList &logs) {
    for (const QString &l : logs) {
        if (l.contains(QStringLiteral("⚠")) || l.contains(QStringLiteral("сохранён"), Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

bool hasDiskSpaceErrorLog(const QStringList &logs) {
    for (const QString &l : logs) {
        if (l.contains(QStringLiteral("Недостаточно свободного места на диске"), Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

bool isPidAliveWin32(DWORD pid) {
    if (pid == 0) return false;
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    const DWORD waitRc = WaitForSingleObject(h, 0);
    DWORD exitCode = 0;
    const BOOL gotExit = GetExitCodeProcess(h, &exitCode);
    CloseHandle(h);
    return (waitRc == WAIT_TIMEOUT) && (!gotExit || exitCode == STILL_ACTIVE);
}

int runSubtestNoImagePlugins(const QString &fakeYtDlp) {
    // Strip all external plugin directories (including Qt's compiled-in QLibraryInfo::PluginsPath)
    // so external imageformats plugins (qjpeg.dll, qwebp.dll) are genuinely not loaded.
    QCoreApplication::setLibraryPaths(QStringList{});
    const QList<QByteArray> fmts = QImageReader::supportedImageFormats();
    TEST_ASSERT(!fmts.contains(QByteArrayLiteral("jpeg")) && !fmts.contains(QByteArrayLiteral("jpg")),
                "subtest-no-image-plugins: qjpeg unexpectedly loaded");
    TEST_ASSERT(!fmts.contains(QByteArrayLiteral("webp")),
                "subtest-no-image-plugins: qwebp unexpectedly loaded");

    // 1. Valid JPEG when qjpeg is NOT loaded -> CannotVerify -> NEVER delete, promote & warn!
    {
        QTemporaryDir outDir;
        TEST_ASSERT(outDir.isValid(), "subtest jpg outDir");
        const RunResult r = runProcess({
            fakeYtDlp, QStringLiteral("h3-thumb-valid-jpg"), outDir.path(),
            QStringLiteral("--skip-download")
        }, outDir.path());
        const QString savedJpg = QDir(outDir.path()).filePath(QStringLiteral("ok_preview.jpg"));
        TEST_ASSERT(QFileInfo::exists(savedJpg) && QFileInfo(savedJpg).size() > 100,
                    "subtest-no-image-plugins: valid JPEG was DELETED when qjpeg plugin was not loaded!");
        TEST_ASSERT(r.success, "subtest-no-image-plugins: CannotVerify JPEG must keep file and succeed with warning");
        TEST_ASSERT(hasAnyWarningLog(r.logs), "subtest-no-image-plugins: missing user warning for unloaded qjpeg");
    }

    // 2. Valid WebP when qwebp is NOT loaded -> CannotVerify -> NEVER delete, promote & warn!
    {
        QTemporaryDir outDir;
        TEST_ASSERT(outDir.isValid(), "subtest webp outDir");
        const RunResult r = runProcess({
            fakeYtDlp, QStringLiteral("h3-thumb-valid-webp"), outDir.path(),
            QStringLiteral("--skip-download")
        }, outDir.path());
        const QString savedWebp = QDir(outDir.path()).filePath(QStringLiteral("ok_preview.webp"));
        TEST_ASSERT(QFileInfo::exists(savedWebp) && QFileInfo(savedWebp).size() >= 36,
                    "subtest-no-image-plugins: valid WebP was DELETED when qwebp plugin was not loaded!");
        TEST_ASSERT(r.success, "subtest-no-image-plugins: CannotVerify WebP must keep file and succeed with warning");
        TEST_ASSERT(hasAnyWarningLog(r.logs), "subtest-no-image-plugins: missing user warning for unloaded qwebp");
    }

    // 3. Proven-corrupt non-image garbage with .jpg extension -> STILL ProvenInvalid -> deleted & fails!
    {
        QTemporaryDir outDir;
        TEST_ASSERT(outDir.isValid(), "subtest corrupt jpg outDir");
        const RunResult r = runProcess({
            fakeYtDlp, QStringLiteral("h3-thumb-corrupt-jpg"), outDir.path(),
            QStringLiteral("--skip-download")
        }, outDir.path());
        TEST_ASSERT(!r.success, "subtest-no-image-plugins: non-image garbage .jpg must still fail as ProvenInvalid");
        TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                    "subtest-no-image-plugins: non-image garbage .jpg must NOT be promoted");
    }

    return 0;
}

struct ProbeInfo {
    int videoStreams = 0;
    int audioStreams = 0;
    double duration = -1.0;
};

ProbeInfo probeMediaReal(const QString &ffprobeExe, const QString &mediaFile) {
    QProcess p;
    p.start(ffprobeExe, {
        QStringLiteral("-v"), QStringLiteral("error"),
        QStringLiteral("-print_format"), QStringLiteral("json"),
        QStringLiteral("-show_format"),
        QStringLiteral("-show_streams"),
        QDir::toNativeSeparators(mediaFile)
    });
    TEST_ASSERT(p.waitForFinished(15000), "ffprobe timed out");
    TEST_ASSERT(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0,
                "ffprobe failed: " + QString::fromUtf8(p.readAllStandardError()).toStdString());
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(p.readAllStandardOutput(), &err);
    TEST_ASSERT(err.error == QJsonParseError::NoError && doc.isObject(), "invalid ffprobe JSON");
    const QJsonObject root = doc.object();
    ProbeInfo info;
    for (const QJsonValue &sv : root.value(QStringLiteral("streams")).toArray()) {
        const QJsonObject so = sv.toObject();
        if (so.value(QStringLiteral("disposition")).toObject().value(QStringLiteral("attached_pic")).toInt(0) != 0) {
            continue;
        }
        const QString ct = so.value(QStringLiteral("codec_type")).toString();
        if (ct == QStringLiteral("video")) ++info.videoStreams;
        else if (ct == QStringLiteral("audio")) ++info.audioStreams;
    }
    bool ok = false;
    const double d = root.value(QStringLiteral("format")).toObject().value(QStringLiteral("duration")).toString().toDouble(&ok);
    if (ok && std::isfinite(d)) {
        info.duration = d;
    }
    return info;
}

void runFfmpegChecked(const QString &ffmpegExe, const QStringList &args) {
    QProcess p;
    p.start(ffmpegExe, args);
    TEST_ASSERT(p.waitForFinished(30000), "ffmpeg timed out");
    TEST_ASSERT(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0,
                "ffmpeg failed (" + std::to_string(p.exitCode()) + "): " +
                QString::fromUtf8(p.readAllStandardError()).toStdString());
}

QByteArray readAllBytes(const QString &path) {
    QFile f(path);
    TEST_ASSERT(f.open(QIODevice::ReadOnly), "cannot open file: " + path.toStdString());
    return f.readAll();
}

// ---- Offline Suite (S1..S8) -------------------------------------------------

int runOfflineSuite(const QString &fakeYtDlp, const QString &fakeFfDir) {
    LocalRangeHttpServer offlineServer;
    const QByteArray tinyBody("OFFLINE_DIRECT_PLACEHOLDER");
    offlineServer.setRoute(QStringLiteral("/direct/norange_ok.mp4"), "video/mp4", tinyBody, false, 65536);
    offlineServer.setRoute(QStringLiteral("/direct/norange_cancel_step2a.mp4"), "video/mp4", tinyBody, false, 65536);
    offlineServer.setRoute(QStringLiteral("/direct/norange_cancel_step2b.mp4"), "video/mp4", tinyBody, false, 65536);
    offlineServer.setRoute(QStringLiteral("/direct/norange_fail_step2a_part.mp4"), "video/mp4", tinyBody, false, 65536);
    offlineServer.setRoute(QStringLiteral("/direct/norange_fail_step2b_ffmpeg.mp4"), "video/mp4", tinyBody, false, 65536);
    offlineServer.setRoute(QStringLiteral("/direct/norange_cancel_step2a_with_part.mp4"), "video/mp4", tinyBody, false, 65536);
    offlineServer.setRoute(QStringLiteral("/direct/http403.mp4"), "video/mp4", tinyBody, false, 65536);
    offlineServer.setRoute(QStringLiteral("/direct/norange_disk_progress_overflow.mp4"), "video/mp4", tinyBody, false, -1, true);

    struct Case {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Case> cases = {
        {"S1_empty_streams_farcrop_exit0_rejected", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "S1 outDir");
            const RunResult r = runProcess({
                fakeYtDlp, QStringLiteral("h3-trim-empty-streams"), outDir.path(),
                QStringLiteral("--download-sections"), QStringLiteral("*00:00:12-00:00:13"),
                QStringLiteral("--ffmpeg-location"), fakeFfDir
            }, outDir.path());
            TEST_ASSERT(!r.success, "S1: exit 0 with empty streams must NOT report success");
            TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                        "S1: invalid trimmed file must NOT be promoted to outputDir");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S1: staging dir must be removed");
        }},
        {"S2_attached_pic_only_video_exit0_rejected", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "S2 outDir");
            const RunResult r = runProcess({
                fakeYtDlp, QStringLiteral("h3-trim-attached-pic-only"), outDir.path(),
                QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                QStringLiteral("--ffmpeg-location"), fakeFfDir
            }, outDir.path());
            TEST_ASSERT(!r.success, "S2: video with only attached_pic stream must NOT report success");
            TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                        "S2: attached_pic-only mp4 must NOT be promoted");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S2: staging dir leaked");
        }},
        {"S3_excessive_duration_60s_for_3s_crop_kept_with_warning", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "S3 outDir");
            const RunResult r = runProcess({
                fakeYtDlp, QStringLiteral("h3-trim-wrong-duration"), outDir.path(),
                QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                QStringLiteral("--ffmpeg-location"), fakeFfDir
            }, outDir.path());
            const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
            TEST_ASSERT(r.success && r.exitCode == 0,
                        "S3: playable file with mismatched duration (60s for 3s crop) must be kept with warning, not failed/deleted");
            TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                        "S3: playable file with duration mismatch was DELETED instead of kept!");
            TEST_ASSERT(hasAnyWarningLog(r.logs),
                        "S3: duration mismatch must emit a user warning");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S3: staging dir leaked");
        }},
        {"S4_corrupt_thumbnail_jpg_exit0_rejected", [&]() {
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S4A outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-thumb-corrupt-jpg"), outDir.path(),
                    QStringLiteral("--skip-download")
                }, outDir.path());
                TEST_ASSERT(!r.success, "S4A: corrupt jpg thumbnail must NOT report success");
                TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                            "S4A: corrupt jpg must NOT be promoted to outputDir");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S4A: staging dir leaked");
            }
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S4B outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-thumb-corrupt-webp"), outDir.path(),
                    QStringLiteral("--skip-download")
                }, outDir.path());
                TEST_ASSERT(!r.success, "S4B: corrupt webp thumbnail (with qwebp loaded) must NOT report success");
                TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                            "S4B: corrupt webp must NOT be promoted to outputDir");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S4B: staging dir leaked");
            }
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S4C outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-thumb-valid-webp"), outDir.path(),
                    QStringLiteral("--skip-download")
                }, outDir.path());
                TEST_ASSERT(r.success && r.exitCode == 0, "S4C: valid webp thumbnail must decode via qwebp and succeed");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("ok_preview.webp"))),
                            "S4C: ok_preview.webp missing");
                TEST_ASSERT(!hasAnyWarningLog(r.logs), "S4C: valid webp with qwebp loaded must NOT emit CannotVerify warning");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S4C: staging dir leaked");
            }
        }},
        {"S5_direct_mp4_norange_async_2step_video_and_mp3_succeeds", [&]() {
            // Subcase A: Video
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S5A outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, offlineServer.urlFor(QStringLiteral("/direct/norange_ok.mp4")), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                TEST_ASSERT(r.success && r.exitCode == 0, "S5A: direct MP4 non-Range fallback video must succeed");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("clip.mp4"))),
                            "S5A: trimmed clip.mp4 missing in outputDir");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S5A: staging dir leaked");
            }
            // Subcase B: Audio (MP3)
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S5B outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, offlineServer.urlFor(QStringLiteral("/direct/norange_ok.mp4")), outDir.path(),
                    QStringLiteral("-x"), QStringLiteral("--audio-format"), QStringLiteral("mp3"),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                TEST_ASSERT(r.success && r.exitCode == 0, "S5B: direct MP4 non-Range fallback MP3 must succeed");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("clip.mp3"))),
                            "S5B: trimmed clip.mp3 missing in outputDir");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S5B: staging dir leaked");
            }
        }},
        {"S6_async_cancel_during_step2a_nonblocking_and_cleans_staging", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "S6 outDir");
            bool sawStep2a = false;
            qint64 cancelMs = -1;
            const RunResult r = runProcess({
                fakeYtDlp, offlineServer.urlFor(QStringLiteral("/direct/norange_cancel_step2a.mp4")), outDir.path(),
                QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                QStringLiteral("--ffmpeg-location"), fakeFfDir
            }, outDir.path(), 20000, [&](ProcessRunner &runner, const QString &line) {
                if (!sawStep2a && line.contains(QStringLiteral("FAKE_YTDLP_STEP2A: READY"))) {
                    sawStep2a = true;
                    QElapsedTimer t;
                    t.start();
                    runner.cancel();
                    cancelMs = t.elapsed();
                }
            });
            TEST_ASSERT(sawStep2a, "S6: Step 2a never started");
            TEST_ASSERT(cancelMs >= 0 && cancelMs < 250,
                        "S6: cancel() blocked GUI thread for " + std::to_string(cancelMs) + " ms");
            TEST_ASSERT(!r.success && r.exitCode == -1, "S6: cancel must finish with exitCode -1");
            TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                        "S6: no file should be promoted on cancel");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S6: staging dir leaked after Step 2a cancel");
        }},
        {"S7_async_cancel_during_step2b_ffmpeg_kills_job_and_cleans_staging", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "S7 outDir");
            bool sawStep2b = false;
            qint64 cancelMs = -1;
            const RunResult r = runProcess({
                fakeYtDlp, offlineServer.urlFor(QStringLiteral("/direct/norange_cancel_step2b.mp4")), outDir.path(),
                QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                QStringLiteral("--ffmpeg-location"), fakeFfDir
            }, outDir.path(), 20000, [&](ProcessRunner &runner, const QString &line) {
                if (!sawStep2b && line.contains(QStringLiteral("FAKE_FFMPEG_STEP2B: READY"))) {
                    sawStep2b = true;
                    QElapsedTimer t;
                    t.start();
                    runner.cancel();
                    cancelMs = t.elapsed();
                }
            });
            TEST_ASSERT(sawStep2b, "S7: Step 2b local ffmpeg never started");
            TEST_ASSERT(cancelMs >= 0 && cancelMs < 250,
                        "S7: cancel() blocked GUI thread for " + std::to_string(cancelMs) + " ms");
            TEST_ASSERT(!r.success && r.exitCode == -1, "S7: cancel must finish with exitCode -1");
            TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                        "S7: no file should be promoted on Step 2b cancel");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S7: staging dir leaked after Step 2b cancel");
        }},
        {"S8_fallback_never_triggers_on_youtube_or_http403", [&]() {
            // Subcase A: YouTube URL with FFmpegFD failure must NOT trigger fallback
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S8A outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("https://www.youtube.com/watch?v=h3_no_fallback"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                TEST_ASSERT(!r.success, "S8A: YouTube failure must fail");
                TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("youtube_unexpected_fallback.flag"))),
                            "S8A: fallback MUST NOT trigger on YouTube URLs");
            }
            // Subcase B: Direct MP4 returning HTTP 403 must NOT trigger fallback
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S8B outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, offlineServer.urlFor(QStringLiteral("/direct/http403.mp4")), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                TEST_ASSERT(!r.success, "S8B: HTTP 403 must fail");
                TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("http403_unexpected_fallback.flag"))),
                            "S8B: fallback MUST NOT trigger on HTTP 403");
            }
        }},
        {"S9_cannot_verify_never_deletes_keeps_file_and_warns", [&]() {
            // 9A: ffprobe missing -> CannotVerify -> keep file in outputDir and warn user
            {
                QTemporaryDir outDir;
                QTemporaryDir emptyFfDir;
                QTemporaryDir emptyAppData;
                TEST_ASSERT(outDir.isValid() && emptyFfDir.isValid() && emptyAppData.isValid(), "S9A temp dirs");
                ScopedEnvVar guardAppData("APPDATA", emptyAppData.path().toUtf8());
                ScopedEnvVar guardTools("UML_TOOLS_DIR", emptyAppData.path().toUtf8());
                ScopedEnvVar guardPath("PATH", QByteArrayLiteral("C:\\Windows\\System32;C:\\Windows"));
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-valid-3s"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), emptyFfDir.path()
                }, outDir.path());
                const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
                TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                            "S9A (ffprobe missing): downloaded file was DELETED instead of kept!");
                TEST_ASSERT(r.success, "S9A (ffprobe missing): should keep file and finish without deleting");
                TEST_ASSERT(hasAnyWarningLog(r.logs), "S9A (ffprobe missing): user was not warned");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S9A: staging dir leaked");
            }

            // 9B: ffprobe failed to start (non-MZ invalid executable bytes -> instant FailedToStart without 16-bit MZ dialog)
            {
                QTemporaryDir outDir;
                QTemporaryDir badFfDir;
                TEST_ASSERT(outDir.isValid() && badFfDir.isValid(), "S9B temp dirs");
                const QString badProbePath = QDir(badFfDir.path()).filePath(QStringLiteral("ffprobe.exe"));
                const QByteArray corruptPe("This is definitely not a valid Win32 PE executable image.");
                QFile badExe(badProbePath);
                TEST_ASSERT(badExe.open(QIODevice::WriteOnly) && badExe.write(corruptPe) == corruptPe.size(),
                            "S9B: failed to write invalid ffprobe.exe");
                badExe.close();

                QElapsedTimer timerB;
                timerB.start();
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-valid-3s"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), badFfDir.path()
                }, outDir.path());
                const qint64 elapsedMsB = timerB.elapsed();
                const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
                TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                            "S9B (ffprobe failed to start): downloaded file was DELETED instead of kept!");
                TEST_ASSERT(r.success, "S9B (ffprobe failed to start): should keep file");
                TEST_ASSERT(hasAnyWarningLog(r.logs), "S9B (ffprobe failed to start): user was not warned");
                TEST_ASSERT(elapsedMsB < 3000,
                            "S9B (ffprobe failed to start): stalled instead of failing fast, took " +
                            std::to_string(elapsedMsB) + " ms");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S9B: staging dir leaked");
            }

            // 9C: ffprobe timeout -> CannotVerify -> kill hung ffprobe, keep file, and warn user
            {
                QTemporaryDir outDir;
                QTemporaryDir pidSandbox;
                TEST_ASSERT(outDir.isValid() && pidSandbox.isValid(), "S9C temp dirs");
                const QString pidFile = QDir(pidSandbox.path()).filePath(QStringLiteral("probe.pid"));
                QElapsedTimer timer;
                timer.start();
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-hang-ffprobe"), outDir.path(), pidFile,
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path(), 20000, nullptr, [](ProcessRunner &runner) {
                    runner.setProperty("ffprobeTimeoutMs", 400);
                });
                const qint64 elapsedMs = timer.elapsed();
                const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
                TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                            "S9C (ffprobe timeout): downloaded file was DELETED on ffprobe timeout!");
                TEST_ASSERT(r.success, "S9C (ffprobe timeout): should keep file");
                TEST_ASSERT(hasAnyWarningLog(r.logs), "S9C (ffprobe timeout): user was not warned");
                TEST_ASSERT(elapsedMs < 6000,
                            "S9C (ffprobe timeout): expected fast async timeout, took " + std::to_string(elapsedMs) + " ms");
                const DWORD probePid = static_cast<DWORD>(QString::fromLatin1(readAllBytes(pidFile)).trimmed().toULong());
                TEST_ASSERT(probePid > 0 && waitUntil([&] { return !isPidAliveWin32(probePid); }, 2000),
                            "S9C: timed-out ffprobe.exe process was left alive");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S9C: staging dir leaked");
            }

            // 9D: imageformat plugins (qjpeg / qwebp) not loaded -> CannotVerify -> keep valid images & warn, still reject garbage
            {
                QTemporaryDir emptyPluginsDir;
                QTemporaryDir subProfile;
                TEST_ASSERT(emptyPluginsDir.isValid() && subProfile.isValid(), "S9D temp dirs");
                QProcess sub;
                QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
                env.insert(QStringLiteral("QT_PLUGIN_PATH"), emptyPluginsDir.path());
                env.insert(QStringLiteral("APPDATA"), QDir(subProfile.path()).filePath(QStringLiteral("Roaming")));
                env.insert(QStringLiteral("LOCALAPPDATA"), QDir(subProfile.path()).filePath(QStringLiteral("Local")));
                env.insert(QStringLiteral("UML_CONFIG_PATH"), QDir(subProfile.path()).filePath(QStringLiteral("cfg.json")));
                env.insert(QStringLiteral("UML_TOOLS_DIR"), QDir(subProfile.path()).filePath(QStringLiteral("tools")));
                sub.setProcessEnvironment(env);
                sub.setWorkingDirectory(emptyPluginsDir.path());
                sub.start(QCoreApplication::applicationFilePath(), {
                    QStringLiteral("--subtest-no-image-plugins"),
                    fakeYtDlp
                });
                TEST_ASSERT(sub.waitForFinished(15000), "S9D subtest timed out");
                if (sub.exitStatus() != QProcess::NormalExit || sub.exitCode() != 0) {
                    const QString out = QString::fromUtf8(sub.readAllStandardOutput()) +
                                        QString::fromUtf8(sub.readAllStandardError());
                    TEST_ASSERT(false, "S9D (image plugin not loaded) failed: " + out.trimmed().toStdString());
                }
            }
        }},
        {"S10_clean_path_deployed_release_loads_qjpeg_and_qwebp", [&]() {
            const QString appDir = QCoreApplication::applicationDirPath();
            QString umlExe = QDir(appDir).filePath(QStringLiteral("../../Release/UniversalMediaLoader.exe"));
            if (!QFileInfo::exists(umlExe)) {
                umlExe = QDir(appDir).filePath(QStringLiteral("../UniversalMediaLoader.exe"));
            }
            umlExe = QDir::cleanPath(umlExe);
            TEST_ASSERT(QFileInfo::exists(umlExe),
                        "S10: UniversalMediaLoader.exe not found at " + umlExe.toStdString());

            const QString releaseDir = QFileInfo(umlExe).absolutePath();
            const QString qjpegDll = QDir(releaseDir).filePath(QStringLiteral("imageformats/qjpeg.dll"));
            const QString qwebpDll = QDir(releaseDir).filePath(QStringLiteral("imageformats/qwebp.dll"));
            TEST_ASSERT(QFileInfo::exists(qjpegDll), "S10: deployed imageformats/qjpeg.dll missing in " + releaseDir.toStdString());
            TEST_ASSERT(QFileInfo::exists(qwebpDll), "S10: deployed imageformats/qwebp.dll missing in " + releaseDir.toStdString());

            QTemporaryDir cleanSandbox;
            TEST_ASSERT(cleanSandbox.isValid(), "S10 cleanSandbox");
            const QString reportJson = QDir(cleanSandbox.path()).filePath(QStringLiteral("plugins_report.json"));

            QProcess proc;
            QProcessEnvironment cleanEnv;
            const QString sysRoot = qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows"));
            cleanEnv.insert(QStringLiteral("SystemRoot"), sysRoot);
            cleanEnv.insert(QStringLiteral("WINDIR"), sysRoot);
            cleanEnv.insert(QStringLiteral("TEMP"), cleanSandbox.path());
            cleanEnv.insert(QStringLiteral("TMP"), cleanSandbox.path());
            cleanEnv.insert(QStringLiteral("APPDATA"), QDir(cleanSandbox.path()).filePath(QStringLiteral("AppData/Roaming")));
            cleanEnv.insert(QStringLiteral("LOCALAPPDATA"), QDir(cleanSandbox.path()).filePath(QStringLiteral("AppData/Local")));
            cleanEnv.insert(QStringLiteral("UML_CONFIG_PATH"), QDir(cleanSandbox.path()).filePath(QStringLiteral("uml.json")));
            cleanEnv.insert(QStringLiteral("UML_TOOLS_DIR"), QDir(cleanSandbox.path()).filePath(QStringLiteral("tools")));
            cleanEnv.insert(QStringLiteral("PATH"), sysRoot + QStringLiteral("\\System32;") + sysRoot);
            QDir().mkpath(cleanEnv.value(QStringLiteral("APPDATA")));
            QDir().mkpath(cleanEnv.value(QStringLiteral("LOCALAPPDATA")));
            QDir().mkpath(cleanEnv.value(QStringLiteral("UML_TOOLS_DIR")));

            proc.setProcessEnvironment(cleanEnv);
            proc.setWorkingDirectory(releaseDir);
            proc.start(umlExe, {QStringLiteral("--verify-image-plugins"), reportJson});
            if (!proc.waitForFinished(8000)) {
                proc.kill();
                proc.waitForFinished(2000);
                TEST_ASSERT(false, "S10: UniversalMediaLoader.exe --verify-image-plugins timed out (missing CLI support?)");
            }
            TEST_ASSERT(QFileInfo::exists(reportJson), "S10: report JSON was not written");
            const QByteArray rawJson = readAllBytes(reportJson);
            const QJsonObject rep = QJsonDocument::fromJson(rawJson).object();
            TEST_ASSERT(proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0,
                        "S10: clean-PATH plugin check failed: " + QString::fromUtf8(rawJson).toStdString());
            TEST_ASSERT(rep.value(QStringLiteral("jpegDecoded")).toBool(), "S10: jpegDecoded != true");
            TEST_ASSERT(rep.value(QStringLiteral("webpDecoded")).toBool(), "S10: webpDecoded != true");
            TEST_ASSERT(rep.value(QStringLiteral("qjpegLoadedFromAppDir")).toBool(), "S10: qjpeg not loaded from release dir");
            TEST_ASSERT(rep.value(QStringLiteral("qwebpLoadedFromAppDir")).toBool(), "S10: qwebp not loaded from release dir");
        }},
        {"S11_async_ffprobe_nonblocking_gui_in_job_and_cancellable", [&]() {
            QTemporaryDir outDir;
            QTemporaryDir pidSandbox;
            TEST_ASSERT(outDir.isValid() && pidSandbox.isValid(), "S11 temp dirs");
            const QString pidFile = QDir(pidSandbox.path()).filePath(QStringLiteral("probe_async.pid"));

            ProcessRunner runner;
            RunResult res;
            ConnectionGuard c1{QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
                res.logs.append(line);
            })};
            ConnectionGuard c2{QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
                res.finished = true;
                res.success = ok;
                res.exitCode = code;
            })};

            int guiTicks = 0;
            QTimer heartbeat;
            heartbeat.setInterval(20);
            QObject::connect(&heartbeat, &QTimer::timeout, [&]() { ++guiTicks; });
            heartbeat.start();

            QElapsedTimer startTimer;
            startTimer.start();
            runner.startDownload({
                fakeYtDlp, QStringLiteral("h3-trim-hang-ffprobe"), outDir.path(), pidFile,
                QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                QStringLiteral("--ffmpeg-location"), fakeFfDir
            }, outDir.path());

            // If ffprobe ran via waitForFinished(15000) on the GUI thread, startDownload/readyRead/finished
            // would block the event loop for 15,000 ms before waitUntil could observe pidFile!
            const bool sawProbeStart = waitUntil([&] {
                return QFileInfo::exists(pidFile) && QFileInfo(pidFile).size() > 0;
            }, 4000);
            const qint64 detectElapsedMs = startTimer.elapsed();
            if (!sawProbeStart || detectElapsedMs >= 4000 || res.finished) {
                runner.cancel();
                waitUntil([&] { return res.finished || !runner.isRunning(); }, 3000);
                TEST_ASSERT(false,
                            "S11: ffprobe blocked GUI thread or finished prematurely (detectElapsedMs=" +
                            std::to_string(detectElapsedMs) + ", finished=" + std::to_string(res.finished) + ")");
            }

            // Prove event loop ticks freely while ffprobe is actively running
            guiTicks = 0;
            waitUntil([&] { return guiTicks >= 4; }, 1000);
            TEST_ASSERT(guiTicks >= 4 && !res.finished,
                        "S11: GUI event loop froze while ffprobe was running (ticks=" + std::to_string(guiTicks) + ")");

            // Prove ffprobe is attached to a Win32 Job Object
            const DWORD probePid = static_cast<DWORD>(QString::fromLatin1(readAllBytes(pidFile)).trimmed().toULong());
            TEST_ASSERT(probePid > 0, "S11: invalid ffprobe PID");
            BOOL inJob = FALSE;
            HANDLE hProbe = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, probePid);
            TEST_ASSERT(hProbe != nullptr, "S11: OpenProcess on running ffprobe failed");
            const BOOL queriedJob = IsProcessInJob(hProbe, nullptr, &inJob);
            CloseHandle(hProbe);
            TEST_ASSERT(queriedJob && inJob, "S11: ffprobe.exe is running OUTSIDE Job Object!");

            // Prove cancel() is non-blocking and terminates ffprobe immediately (<< 15000 ms)
            QElapsedTimer cancelTimer;
            cancelTimer.start();
            runner.cancel();
            const qint64 cancelCallMs = cancelTimer.elapsed();
            TEST_ASSERT(cancelCallMs < 250,
                        "S11: cancel() during ffprobe blocked GUI thread for " + std::to_string(cancelCallMs) + " ms");
            TEST_ASSERT(waitUntil([&] { return res.finished; }, 3000),
                        "S11: cancel() during ffprobe did not finish promptly");
            TEST_ASSERT(!res.success && res.exitCode == -1,
                        "S11: cancel during ffprobe must emit finished(false, -1)");
            TEST_ASSERT(waitUntil([&] { return !isPidAliveWin32(probePid); }, 2000),
                        "S11: ffprobe.exe survived cancel()");
            const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
            TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                        "S11: finished trimmed file was DELETED on cancel during ffprobe instead of moved unverified!");
            TEST_ASSERT(hasAnyWarningLog(res.logs),
                        "S11: moving finished file unverified on cancel must warn user");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S11: staging dir leaked after ffprobe cancel");
        }},
        {"S12_fallback_checks_disk_space_for_source_plus_trimmed_output", [&]() {
            // 12A: Source alone fits in free disk space (avail - 10 MiB), but source + trimmed output does NOT!
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S12A outDir");
                const QStorageInfo storage(outDir.path());
                TEST_ASSERT(storage.isValid() && storage.isReady() && storage.bytesAvailable() > 200LL * 1024 * 1024,
                            "S12A: QStorageInfo unavailable on temp drive");
                const qint64 avail = storage.bytesAvailable();
                const qint64 sourceJustUnderAvail = avail - (10LL * 1024 * 1024);

                LocalRangeHttpServer server;
                server.setRoute(QStringLiteral("/norange_fake_disk_head.mp4"),
                                "video/mp4",
                                QByteArray("TINY_PLACEHOLDER"),
                                false,
                                sourceJustUnderAvail);

                const RunResult r = runProcess({
                    fakeYtDlp, server.urlFor(QStringLiteral("/norange_fake_disk_head.mp4")), outDir.path(),
                    QStringLiteral("-o"), QDir::toNativeSeparators(QDir(outDir.path()).filePath(QStringLiteral("clip.%(ext)s"))),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-inf"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());

                TEST_ASSERT(!r.success, "S12A: fallback must fail when free disk < source + trimmed output");
                TEST_ASSERT(server.headRequestCount(QStringLiteral("/norange_fake_disk_head.mp4")) >= 1,
                            "S12A: fallback never checked source Content-Length via HEAD");
                TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("step2a_unexpected_started.flag"))),
                            "S12A: Step 2a full download started despite insufficient disk space for source + trimmed output!");
                TEST_ASSERT(hasDiskSpaceErrorLog(r.logs), "S12A: missing Russian disk-space error message");
                TEST_ASSERT(findFilesMatchingPrefixRecursive(outDir.path(), QStringLiteral("_umlsrc_")).isEmpty(),
                            "S12A: _umlsrc_* leaked");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S12A: staging dir leaked");
            }

            // 12B: HEAD has no Content-Length, Step 2a yt-dlp progress reveals 999999 GiB -> aborts & cleans _umlsrc_*.part
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S12B outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, offlineServer.urlFor(QStringLiteral("/direct/norange_disk_progress_overflow.mp4")), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                TEST_ASSERT(!r.success, "S12B: Step 2a must abort when reported size exceeds free disk space");
                TEST_ASSERT(hasDiskSpaceErrorLog(r.logs), "S12B: missing Russian disk-space error message");
                TEST_ASSERT(findFilesMatchingPrefixRecursive(outDir.path(), QStringLiteral("_umlsrc_")).isEmpty(),
                            "S12B: _umlsrc_* (.part/.ytdl) leaked after disk-space abort");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S12B: staging dir leaked");
            }

            // 12C: Duplicate/raw Content-Length header on HEAD (where Qt's parsed ContentLengthHeader is invalid)
            // must STILL be parsed via rawHeader("Content-Length") and reject fallback before Step 2a!
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S12C outDir");
                const QStorageInfo storage(outDir.path());
                TEST_ASSERT(storage.isValid() && storage.isReady() && storage.bytesAvailable() > 200LL * 1024 * 1024,
                            "S12C: QStorageInfo unavailable on temp drive");
                const qint64 sourceJustUnderAvail = storage.bytesAvailable() - (10LL * 1024 * 1024);
                const QByteArray numStr = QByteArray::number(sourceJustUnderAvail);
                const QByteArray dupHeader = numStr + ", " + numStr;

                LocalRangeHttpServer server;
                server.setRoute(QStringLiteral("/norange_fake_disk_head.mp4"),
                                "video/mp4",
                                QByteArray("TINY_PLACEHOLDER"),
                                false,
                                -1,
                                false,
                                dupHeader);

                const RunResult r = runProcess({
                    fakeYtDlp, server.urlFor(QStringLiteral("/norange_fake_disk_head.mp4")), outDir.path(),
                    QStringLiteral("-o"), QDir::toNativeSeparators(QDir(outDir.path()).filePath(QStringLiteral("clip.%(ext)s"))),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-inf"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());

                TEST_ASSERT(!r.success, "S12C: fallback must fail when raw/duplicate HEAD Content-Length exceeds half free space");
                TEST_ASSERT(server.headRequestCount(QStringLiteral("/norange_fake_disk_head.mp4")) >= 1,
                            "S12C: HEAD probe was not sent");
                TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("step2a_unexpected_started.flag"))),
                            "S12C: Step 2a started because raw Content-Length was ignored!");
                TEST_ASSERT(hasDiskSpaceErrorLog(r.logs), "S12C: missing Russian disk-space error message");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S12C: staging dir leaked");
            }

            // 12D: Saturated qint64 requiredBytes (LLONG_MAX) must NEVER pass hasEnoughDiskSpace even when avail == LLONG_MAX
            {
                TEST_ASSERT(!CommandBuilder::hasEnoughDiskSpace(LLONG_MAX, LLONG_MAX),
                            "S12D: overflow-saturated requiredBytes (LLONG_MAX) must NEVER pass disk-space check!");
                TEST_ASSERT(!CommandBuilder::hasEnoughDiskSpace(-1, LLONG_MAX),
                            "S12D: overflow-saturated requiredBytes (LLONG_MAX) must reject even on unknown FS");

                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S12D outDir");
                const qint64 hugeSource = LLONG_MAX - (10LL * 1024 * 1024);
                LocalRangeHttpServer server;
                server.setRoute(QStringLiteral("/norange_fake_disk_head.mp4"),
                                "video/mp4",
                                QByteArray("TINY_PLACEHOLDER"),
                                false,
                                hugeSource);

                const RunResult r = runProcess({
                    fakeYtDlp, server.urlFor(QStringLiteral("/norange_fake_disk_head.mp4")), outDir.path(),
                    QStringLiteral("-o"), QDir::toNativeSeparators(QDir(outDir.path()).filePath(QStringLiteral("clip.%(ext)s"))),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-inf"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());

                TEST_ASSERT(!r.success, "S12D: huge LLONG_MAX-adjacent Content-Length must reject fallback");
                TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("step2a_unexpected_started.flag"))),
                            "S12D: Step 2a started despite overflow-saturated required disk bytes!");
                TEST_ASSERT(hasDiskSpaceErrorLog(r.logs), "S12D: missing Russian disk-space error message");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S12D: staging dir leaked");
            }
        }},
        {"S13_duration_lower_bound_truncated_end_inf_and_end_beyond_source", [&]() {
            // 13A: Shorter 1.2s playable file for 10s requested crop (00:02-00:12 on 20s source) -> KEPT WITH WARNING
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S13A outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-truncated-1s-of-20s"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:12"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
                TEST_ASSERT(r.success && r.exitCode == 0,
                            "S13A: playable 1.2s file for 10s crop must be kept with warning, not deleted");
                TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                            "S13A: playable file with duration shortfall was DELETED instead of kept!");
                TEST_ASSERT(hasAnyWarningLog(r.logs), "S13A: missing user warning for duration shortfall");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S13A: staging dir leaked");
            }

            // 13B: end=inf shorter 1.2s playable file on 10s source (*00:00:02-inf expects 8s) -> KEPT WITH WARNING
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S13B outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-end-inf-truncated"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-inf"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
                TEST_ASSERT(r.success && r.exitCode == 0,
                            "S13B: playable 1.2s file for *00:00:02-inf on 10s source must be kept with warning, not deleted");
                TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                            "S13B: playable end=inf file with duration shortfall was DELETED instead of kept!");
                TEST_ASSERT(hasAnyWarningLog(r.logs), "S13B: missing user warning for end=inf duration shortfall");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S13B: staging dir leaked");
            }

            // 13C: end=inf valid 8.0s file on 10s source (*00:00:02-inf expects 8s) -> ACCEPTED WITHOUT WARNING
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S13C outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-end-inf-valid"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-inf"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                TEST_ASSERT(r.success && r.exitCode == 0, "S13C: valid 8s output for *00:00:02-inf on 10s source must succeed");
                TEST_ASSERT(!hasAnyWarningLog(r.logs), "S13C: valid 8s output must NOT emit duration warning");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"))),
                            "S13C: trimmed.mp4 missing");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S13C: staging dir leaked");
            }

            // 13D: end beyond source length (00:02-00:25 on 8s source -> effective expected 6s) valid 6.0s output -> ACCEPTED WITHOUT WARNING
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S13D outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-beyond-source-valid"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:25"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                TEST_ASSERT(r.success && r.exitCode == 0,
                            "S13D: valid 6s output when end (25s) > source (8s) must succeed");
                TEST_ASSERT(!hasAnyWarningLog(r.logs), "S13D: valid 6s output must NOT emit duration warning");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"))),
                            "S13D: trimmed.mp4 missing");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S13D: staging dir leaked");
            }

            // 13E: end beyond source length (00:02-00:25 on 8s source -> effective expected 6s) shorter 1.2s playable output -> KEPT WITH WARNING
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S13E outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-beyond-source-truncated"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:25"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
                TEST_ASSERT(r.success && r.exitCode == 0,
                            "S13E: playable 1.2s output when end (25s) > source (8s) must be kept with warning, not deleted");
                TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                            "S13E: playable file was DELETED instead of kept!");
                TEST_ASSERT(hasAnyWarningLog(r.logs), "S13E: missing user warning for duration shortfall");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S13E: staging dir leaked");
            }
        }},
        {"S14_umlsrc_and_part_removed_on_failure_and_cancel_in_steps_2a_2b", [&]() {
            // 14A: Step 2a failure after writing non-empty _umlsrc_clip.mp4.part and .ytdl
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S14A outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, offlineServer.urlFor(QStringLiteral("/direct/norange_fail_step2a_part.mp4")), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                TEST_ASSERT(!r.success, "S14A: Step 2a error must fail");
                const QStringList leakedUmlSrc = findFilesMatchingPrefixRecursive(outDir.path(), QStringLiteral("_umlsrc_"));
                TEST_ASSERT(leakedUmlSrc.isEmpty(),
                            "S14A: _umlsrc_* (.part/.ytdl) leaked on Step 2a failure: " +
                            leakedUmlSrc.join(QLatin1Char(',')).toStdString());
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(),
                            "S14A: staging dir kept due to uncleaned _umlsrc_*.part on Step 2a failure");
            }

            // 14B: Step 2b failure after Step 2a wrote _umlsrc_clip.mp4 and Step 2b wrote partial clip.mp4
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S14B outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, offlineServer.urlFor(QStringLiteral("/direct/norange_fail_step2b_ffmpeg.mp4")), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                TEST_ASSERT(!r.success, "S14B: Step 2b ffmpeg error must fail");
                TEST_ASSERT(findFilesMatchingPrefixRecursive(outDir.path(), QStringLiteral("_umlsrc_")).isEmpty(),
                            "S14B: _umlsrc_* leaked on Step 2b failure");
                TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                            "S14B: partial Step 2b output must NOT be promoted");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S14B: staging dir leaked on Step 2b failure");
            }

            // 14C: Step 2a cancel after writing non-empty _umlsrc_clip.mp4.part and .ytdl
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S14C outDir");
                bool cancelled = false;
                const RunResult r = runProcess({
                    fakeYtDlp, offlineServer.urlFor(QStringLiteral("/direct/norange_cancel_step2a_with_part.mp4")), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path(), 20000, [&](ProcessRunner &runner, const QString &line) {
                    if (!cancelled && line.contains(QStringLiteral("FAKE_YTDLP_STEP2A_PART: READY"))) {
                        cancelled = true;
                        runner.cancel();
                    }
                });
                TEST_ASSERT(cancelled && !r.success && r.exitCode == -1, "S14C: Step 2a cancel with .part must exit -1");
                TEST_ASSERT(findFilesMatchingPrefixRecursive(outDir.path(), QStringLiteral("_umlsrc_")).isEmpty(),
                            "S14C: _umlsrc_*.part leaked on Step 2a cancel");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S14C: staging dir leaked on Step 2a cancel");
            }
        }},
        {"S15_duration_unknown_and_ffprobe_nonzero_rules", [&]() {
            // 15A: Missing/unknown duration in ffprobe JSON with a valid required video stream -> KEPT WITH WARNING (never deleted!)
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S15A outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-missing-duration"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
                TEST_ASSERT(r.success && r.exitCode == 0,
                            "S15A: valid stream with missing/unknown duration must NOT fail");
                TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                            "S15A: valid stream with missing duration was DELETED!");
                TEST_ASSERT(hasAnyWarningLog(r.logs), "S15A: missing warning for unknown duration");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S15A: staging dir leaked");
            }

            // 15B-1: ffprobe non-zero exit due to locked/Permission denied even when filename contains "corrupt" -> CannotVerify (keep + warn)
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S15B1 outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-ffprobe-locked-corrupt-name"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("corrupt_clip.mp4"));
                TEST_ASSERT(r.success && r.exitCode == 0,
                            "S15B1: Permission denied on 'corrupt_clip.mp4' must be CannotVerify, not ProvenInvalid");
                TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                            "S15B1: locked file whose name contains 'corrupt' was DELETED!");
                TEST_ASSERT(hasAnyWarningLog(r.logs), "S15B1: missing warning for Permission denied");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S15B1: staging dir leaked");
            }

            // 15B-2: ffprobe non-zero exit with unknown error -> CannotVerify (keep + warn)
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S15B2 outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-ffprobe-unknown-err"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                const QString keptFile = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
                TEST_ASSERT(r.success && r.exitCode == 0,
                            "S15B2: unknown ffprobe non-zero exit must be CannotVerify");
                TEST_ASSERT(QFileInfo::exists(keptFile) && QFileInfo(keptFile).size() > 0,
                            "S15B2: file was DELETED on unknown ffprobe error!");
                TEST_ASSERT(hasAnyWarningLog(r.logs), "S15B2: missing warning for unknown ffprobe error");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S15B2: staging dir leaked");
            }

            // 15C: ffprobe non-zero exit with clear container corruption ("moov atom not found" / "Invalid data") -> ProvenInvalid (delete & fail)
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S15C outDir");
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-trim-ffprobe-corrupt-moov"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path());
                TEST_ASSERT(!r.success, "S15C: moov atom not found + Invalid data must fail as ProvenInvalid");
                TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                            "S15C: proven-corrupt file must NOT be promoted to outputDir");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S15C: staging dir leaked");
            }
        }},
        {"S16_cancel_with_crop_moves_finished_unverified_no_overwrite_removes_partials", [&]() {
            // 16A: Cropped playlist cancelled mid-Item-2 while Item 1 is being probed; pre-existing decoy pl_1.mp4 must NOT be overwritten
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S16A outDir");
                const QString decoyPath = QDir(outDir.path()).filePath(QStringLiteral("pl_1.mp4"));
                const QByteArray decoyBytes("EXISTING_USER_FILE_DO_NOT_TOUCH");
                TEST_ASSERT(writeTestFile(decoyPath, decoyBytes), "S16A write decoy");

                bool cancelled = false;
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-crop-playlist-cancel"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path(), 20000, [&](ProcessRunner &runner, const QString &line) {
                    if (!cancelled && line.contains(QStringLiteral("FAKE_CROP_PLAYLIST_ITEM2: READY"))) {
                        cancelled = true;
                        runner.cancel();
                    }
                });
                TEST_ASSERT(cancelled && !r.success && r.exitCode == -1,
                            "S16A: cropped playlist cancel must exit -1");
                TEST_ASSERT(readAllBytes(decoyPath) == decoyBytes,
                            "S16A: pre-existing decoy pl_1.mp4 was modified or overwritten!");
                const QString promotedItem1 = QDir(outDir.path()).filePath(QStringLiteral("pl_1 (1).mp4"));
                TEST_ASSERT(QFileInfo::exists(promotedItem1) &&
                            readAllBytes(promotedItem1) == QByteArrayLiteral("FAKE_FFPROBE_SLEEP_FOREVER"),
                            "S16A: finished cropped playlist item 1 was DELETED on cancel instead of moved unverified as 'pl_1 (1).mp4'!");
                TEST_ASSERT(hasAnyWarningLog(r.logs),
                            "S16A: moving finished file unverified on cancel must emit a warning");
                TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("pl_2.mp4"))) &&
                            !QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("pl_2.mp4.part"))) &&
                            !QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("pl_2.mp4.ytdl"))) &&
                            !QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("pl_2.temp.mp4"))),
                            "S16A: partial Item 2 files must NOT be moved to outputDir");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(),
                            "S16A: staging dir (with partial Item 2 files) must be removed on cancel");
            }

            // 16B: Cropped run cancelled after .uml.done written without stdout announcement (unread .uml.done + partial .part)
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S16B outDir");
                bool cancelled = false;
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-crop-unannounced-done-cancel"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path(), 20000, [&](ProcessRunner &runner, const QString &line) {
                    if (!cancelled && line.contains(QStringLiteral("FAKE_CROP_QUIET_DONE: READY"))) {
                        cancelled = true;
                        runner.cancel();
                    }
                });
                TEST_ASSERT(cancelled && !r.success && r.exitCode == -1,
                            "S16B: cropped cancel must exit -1");
                const QString finishedOut = QDir(outDir.path()).filePath(QStringLiteral("finished_quiet.mp4"));
                TEST_ASSERT(QFileInfo::exists(finishedOut) &&
                            readAllBytes(finishedOut) == QByteArrayLiteral("FINISHED_QUIET_TRIM"),
                            "S16B: unread finished file in .uml.done was DELETED on cancel!");
                TEST_ASSERT(hasAnyWarningLog(r.logs),
                            "S16B: moving finished file unverified on cancel must emit a warning");
                TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("in_progress.mp4.part"))),
                            "S16B: partial .part file must NOT be promoted");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(),
                            "S16B: staging dir must be removed on cancel");
            }

            // 16C: Finished file titled "x.temp.mp4" reported in .uml.done MUST be kept on cancel (not filtered by name),
            // while unlisted partial files (y.temp.mp4, y.part-Frag1, y.mp4.part) are removed with staging.
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "S16C outDir");
                bool cancelled = false;
                const RunResult r = runProcess({
                    fakeYtDlp, QStringLiteral("h3-crop-tricky-temp-name-cancel"), outDir.path(),
                    QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05"),
                    QStringLiteral("--ffmpeg-location"), fakeFfDir
                }, outDir.path(), 20000, [&](ProcessRunner &runner, const QString &line) {
                    if (!cancelled && line.contains(QStringLiteral("FAKE_CROP_TRICKY_CANCEL: READY"))) {
                        cancelled = true;
                        runner.cancel();
                    }
                });
                TEST_ASSERT(cancelled && !r.success && r.exitCode == -1,
                            "S16C: cancel must exit -1");
                const QString finishedTricky = QDir(outDir.path()).filePath(QStringLiteral("x.temp.mp4"));
                TEST_ASSERT(QFileInfo::exists(finishedTricky) &&
                            readAllBytes(finishedTricky) == QByteArrayLiteral("FAKE_FFPROBE_SLEEP_FOREVER"),
                            "S16C: finished 'x.temp.mp4' reported in .uml.done was DROPPED/DELETED on cancel!");
                TEST_ASSERT(hasAnyWarningLog(r.logs),
                            "S16C: moving finished file unverified on cancel must emit a warning");
                TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("y.temp.mp4"))) &&
                            !QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("y.part-Frag1"))) &&
                            !QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("y.mp4.part"))),
                            "S16C: unlisted partial files must NOT be promoted");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(),
                            "S16C: staging dir must be removed on cancel");
            }
        }},
        {"S17_release_v202_no_embed_tools_layout_and_f11_env_guard", [&]() {
            const QString appDir = QCoreApplication::applicationDirPath();
            QString umlExe = QDir(appDir).filePath(QStringLiteral("../../Release/UniversalMediaLoader.exe"));
            if (!QFileInfo::exists(umlExe)) {
                umlExe = QDir(appDir).filePath(QStringLiteral("../UniversalMediaLoader.exe"));
            }
            umlExe = QDir::cleanPath(umlExe);
            TEST_ASSERT(QFileInfo::exists(umlExe),
                        "S17: UniversalMediaLoader.exe not found at " + umlExe.toStdString());

            // Default Release build must have UML_EMBED_FFMPEG=OFF (< 10 MB, no 175 MB RT_RCDATA)
            const qint64 exeSize = QFileInfo(umlExe).size();
            TEST_ASSERT(exeSize > 0 && exeSize < 10LL * 1024 * 1024,
                        "S17: UniversalMediaLoader.exe unexpectedly large (" + std::to_string(exeSize) +
                        " B) — expected UML_EMBED_FFMPEG=OFF by default");

            // Stage an isolated release folder with tools/{ffmpeg,ffprobe,qjs}.exe and yt-dlp.exe
            QTemporaryDir stageSandbox;
            TEST_ASSERT(stageSandbox.isValid(), "S17 stageSandbox");
            const QString stageDir = QDir(stageSandbox.path()).filePath(QStringLiteral("release_stage"));
            const QString stageTools = QDir(stageDir).filePath(QStringLiteral("tools"));
            const QString poisonDir = QDir(stageSandbox.path()).filePath(QStringLiteral("poison_override"));
            const QString poisonTools = QDir(poisonDir).filePath(QStringLiteral("tools"));
            TEST_ASSERT(QDir().mkpath(stageTools) && QDir().mkpath(poisonTools), "S17 mkpath stage/poison");

            const QString releaseDir = QFileInfo(umlExe).absolutePath();
            const QString stagedExe = QDir(stageDir).filePath(QStringLiteral("UniversalMediaLoader.exe"));
            TEST_ASSERT(QFile::copy(umlExe, stagedExe), "S17 copy UniversalMediaLoader.exe");

            // Copy deployed Qt/CRT DLLs and required plugin folders (platforms, imageformats, styles, tls)
            const QFileInfoList rootDlls = QDir(releaseDir).entryInfoList({QStringLiteral("*.dll")}, QDir::Files);
            for (const QFileInfo &fi : rootDlls) {
                QFile::copy(fi.absoluteFilePath(), QDir(stageDir).filePath(fi.fileName()));
            }
            for (const QString &sub : {QStringLiteral("platforms"), QStringLiteral("imageformats"),
                                       QStringLiteral("styles"), QStringLiteral("tls")}) {
                const QString srcSub = QDir(releaseDir).filePath(sub);
                if (!QDir(srcSub).exists()) continue;
                const QString dstSub = QDir(stageDir).filePath(sub);
                TEST_ASSERT(QDir().mkpath(dstSub), "S17 mkpath " + sub.toStdString());
                for (const QFileInfo &fi : QDir(srcSub).entryInfoList({QStringLiteral("*.dll")}, QDir::Files)) {
                    QFile::copy(fi.absoluteFilePath(), QDir(dstSub).filePath(fi.fileName()));
                }
            }

            auto writeStub = [](const QString &p) {
                QFile f(p);
                TEST_ASSERT(f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write("MZ_STUB") == 7,
                            "S17 write stub: " + p.toStdString());
                f.close();
            };
            writeStub(QDir(stageDir).filePath(QStringLiteral("yt-dlp.exe")));
            writeStub(QDir(stageTools).filePath(QStringLiteral("ffmpeg.exe")));
            writeStub(QDir(stageTools).filePath(QStringLiteral("ffprobe.exe")));
            writeStub(QDir(stageTools).filePath(QStringLiteral("qjs.exe")));

            writeStub(QDir(poisonDir).filePath(QStringLiteral("yt-dlp.exe")));
            writeStub(QDir(poisonDir).filePath(QStringLiteral("ffmpeg.exe")));
            writeStub(QDir(poisonDir).filePath(QStringLiteral("ffprobe.exe")));
            writeStub(QDir(poisonTools).filePath(QStringLiteral("qjs.exe")));

            const QString reportJson = QDir(stageSandbox.path()).filePath(QStringLiteral("stage_report.json"));
            QProcess proc;
            QProcessEnvironment cleanEnv;
            const QString sysRoot = qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows"));
            cleanEnv.insert(QStringLiteral("SystemRoot"), sysRoot);
            cleanEnv.insert(QStringLiteral("WINDIR"), sysRoot);
            cleanEnv.insert(QStringLiteral("TEMP"), stageSandbox.path());
            cleanEnv.insert(QStringLiteral("TMP"), stageSandbox.path());
            cleanEnv.insert(QStringLiteral("APPDATA"), QDir(stageSandbox.path()).filePath(QStringLiteral("AppData/Roaming")));
            cleanEnv.insert(QStringLiteral("LOCALAPPDATA"), QDir(stageSandbox.path()).filePath(QStringLiteral("AppData/Local")));
            cleanEnv.insert(QStringLiteral("UML_CONFIG_PATH"), QDir(stageSandbox.path()).filePath(QStringLiteral("uml.json")));
            // Poisoned overrides: Release UniversalMediaLoader.exe MUST ignore UML_APP_DIR & UML_TOOLS_DIR (F-11)
            cleanEnv.insert(QStringLiteral("UML_APP_DIR"), QDir::toNativeSeparators(poisonDir));
            cleanEnv.insert(QStringLiteral("UML_TOOLS_DIR"), QDir::toNativeSeparators(poisonDir));
            cleanEnv.insert(QStringLiteral("PATH"), sysRoot + QStringLiteral("\\System32;") + sysRoot);
            QDir().mkpath(cleanEnv.value(QStringLiteral("APPDATA")));
            QDir().mkpath(cleanEnv.value(QStringLiteral("LOCALAPPDATA")));

            proc.setProcessEnvironment(cleanEnv);
            proc.setWorkingDirectory(stageDir);
            proc.start(stagedExe, {QStringLiteral("--verify-image-plugins"), reportJson});
            if (!proc.waitForFinished(8000)) {
                proc.kill();
                proc.waitForFinished(2000);
                TEST_ASSERT(false, "S17: UniversalMediaLoader.exe --verify-image-plugins timed out");
            }
            const QByteArray rawJson = readAllBytes(reportJson);
            const QJsonObject rep = QJsonDocument::fromJson(rawJson).object();
            TEST_ASSERT(proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0,
                        "S17: staged release check failed: " + QString::fromUtf8(rawJson).toStdString());
            TEST_ASSERT(rep.value(QStringLiteral("appVersion")).toString() == QStringLiteral("2.0.2"),
                        "S17: expected appVersion 2.0.2, got: " + rep.value(QStringLiteral("appVersion")).toString().toStdString());
            TEST_ASSERT(!rep.value(QStringLiteral("hasEmbeddedResources")).toBool(true),
                        "S17: release UniversalMediaLoader.exe must have hasEmbeddedResources == false");
            TEST_ASSERT(rep.value(QStringLiteral("toolsAvailable")).toBool(false),
                        "S17: release UniversalMediaLoader.exe must detect tools/{ffmpeg,ffprobe}.exe");
            const QString gotFfDir = QDir::cleanPath(QDir::fromNativeSeparators(rep.value(QStringLiteral("resolvedFfmpegDir")).toString()));
            const QString gotYtCmd = QDir::cleanPath(QDir::fromNativeSeparators(rep.value(QStringLiteral("resolvedYtDlpCmd")).toString()));
            const QString gotQjs = QDir::cleanPath(QDir::fromNativeSeparators(rep.value(QStringLiteral("resolvedJsRuntime")).toString()));
            TEST_ASSERT(gotFfDir.compare(QDir::cleanPath(stageTools), Qt::CaseInsensitive) == 0,
                        "S17 (F-11): resolvedFfmpegDir must equal <stage>/tools (ignoring UML_TOOLS_DIR), got: " + gotFfDir.toStdString());
            TEST_ASSERT(gotYtCmd.compare(QDir::cleanPath(QDir(stageDir).filePath(QStringLiteral("yt-dlp.exe"))), Qt::CaseInsensitive) == 0,
                        "S17 (F-11): resolvedYtDlpCmd must equal <stage>/yt-dlp.exe (ignoring UML_APP_DIR), got: " + gotYtCmd.toStdString());
            TEST_ASSERT(gotQjs.compare(QDir::cleanPath(QDir(stageTools).filePath(QStringLiteral("qjs.exe"))), Qt::CaseInsensitive) == 0,
                        "S17 (F-11): resolvedJsRuntime must equal <stage>/tools/qjs.exe (ignoring UML_APP_DIR), got: " + gotQjs.toStdString());
        }},
        {"S18_missing_tools_dir_never_deletes_downloaded_files", [&]() {
            QTemporaryDir outDir;
            QTemporaryDir emptyApp;
            QTemporaryDir emptyTools;
            TEST_ASSERT(outDir.isValid() && emptyApp.isValid() && emptyTools.isValid(), "S18 temp dirs");

            ScopedEnvVar guardApp("UML_APP_DIR", emptyApp.path().toUtf8());
            ScopedEnvVar guardTools("UML_TOOLS_DIR", emptyTools.path().toUtf8());
            ScopedEnvVar guardAppData("APPDATA", emptyTools.path().toUtf8());
            ScopedEnvVar guardPath("PATH", QByteArrayLiteral("C:\\Windows\\System32;C:\\Windows"));

            const QString decoyFile = QDir(outDir.path()).filePath(QStringLiteral("existing_user_video.mp4"));
            {
                QFile f(decoyFile);
                TEST_ASSERT(f.open(QIODevice::WriteOnly) && f.write("DECOY_USER_DATA") == 15, "S18 write decoy");
            }

            // 18A: Cropped download finishes while tools/ (ffprobe.exe) is missing -> kept in outputDir with warning
            const RunResult rTrim = runProcess({
                fakeYtDlp, QStringLiteral("h3-trim-valid-3s"), outDir.path(),
                QStringLiteral("--download-sections"), QStringLiteral("*00:00:02-00:00:05")
            }, outDir.path());
            const QString keptTrim = QDir(outDir.path()).filePath(QStringLiteral("trimmed.mp4"));
            TEST_ASSERT(rTrim.success && QFileInfo::exists(keptTrim) && QFileInfo(keptTrim).size() > 0,
                        "S18A: missing tools/ must NEVER delete a finished downloaded file");
            TEST_ASSERT(hasAnyWarningLog(rTrim.logs), "S18A: missing ffprobe must warn user");
            TEST_ASSERT(readAllBytes(decoyFile) == QByteArrayLiteral("DECOY_USER_DATA"), "S18A: decoy untouched");

            // 18B: Postprocessing fails due to missing ffmpeg -> staging payload kept for retry, decoy untouched
            const RunResult rFail = runProcess({
                fakeYtDlp, QStringLiteral("error-merge-failed"), outDir.path()
            }, outDir.path());
            TEST_ASSERT(!rFail.success, "S18B: failed merge must report failure");
            TEST_ASSERT(readAllBytes(decoyFile) == QByteArrayLiteral("DECOY_USER_DATA"), "S18B: decoy untouched");
            const QStringList stages = listStagingDirs(outDir.path());
            TEST_ASSERT(stages.size() == 1, "S18B: staging dir must be kept on postprocessing failure");
            TEST_ASSERT(QFileInfo::exists(QDir(stages.first()).filePath(QStringLiteral("Song [360p].f134.mp4"))) &&
                        QFileInfo::exists(QDir(stages.first()).filePath(QStringLiteral("Song [360p].f140.m4a"))),
                        "S18B: downloaded streams in staging must not be deleted on failure");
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
    std::cout << "H3-2 OFFLINE SUMMARY: " << passed << " passed, " << failed << " failed" << std::endl;
    return (failed == 0) ? 0 : 1;
}

// ---- Real yt-dlp + ffmpeg + ffprobe Suite (R1..R5) --------------------------

int runRealYtDlpSuite(const QString &ytdlpPath, const QString &ffmpegDir) {
    TEST_ASSERT(QFileInfo::exists(ytdlpPath), "real yt-dlp.exe not found: " + ytdlpPath.toStdString());
    const QString ffmpegExe = QDir(ffmpegDir).filePath(QStringLiteral("ffmpeg.exe"));
    const QString ffprobeExe = QDir(ffmpegDir).filePath(QStringLiteral("ffprobe.exe"));
    TEST_ASSERT(QFileInfo::exists(ffmpegExe) && QFileInfo::exists(ffprobeExe),
                "ffmpeg.exe / ffprobe.exe not found in: " + ffmpegDir.toStdString());

    // Generate 8-second non-faststart MP4 (moov atom at EOF -> fails FFmpegFD without HTTP Range)
    QTemporaryDir mediaDir;
    TEST_ASSERT(mediaDir.isValid(), "mediaDir");
    const QString srcMp4Path = QDir(mediaDir.path()).filePath(QStringLiteral("clip8s_nofast.mp4"));
    runFfmpegChecked(ffmpegExe, {
        QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-y"),
        QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("testsrc=size=320x240:rate=25:duration=8"),
        QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("sine=frequency=440:duration=8"),
        QStringLiteral("-c:v"), QStringLiteral("libx264"),
        QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
        QStringLiteral("-preset"), QStringLiteral("ultrafast"),
        QStringLiteral("-c:a"), QStringLiteral("aac"),
        QDir::toNativeSeparators(srcMp4Path)
    });
    const QByteArray mp4Bytes = readAllBytes(srcMp4Path);

    LocalRangeHttpServer server;
    server.setRoute(QStringLiteral("/range/clip.mp4"), "video/mp4", mp4Bytes, true);
    server.setRoute(QStringLiteral("/norange/clip.mp4"), "video/mp4", mp4Bytes, false);

    struct Case {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Case> cases = {
        {"R1_real_farcrop_00_12_to_00_13_rejected", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R1 outDir");
            QStringList args = CommandBuilder::buildCommand(
                server.urlFor(QStringLiteral("/range/clip.mp4")), QStringLiteral("360p"),
                DownloadMode::Video, outDir.path(), QStringLiteral("farcrop_out"),
                QStringLiteral("00:12"), QStringLiteral("00:13"));
            args = patchCommand(args, ytdlpPath, ffmpegDir);
            const RunResult r = runProcess(args, outDir.path(), 60000);
            TEST_ASSERT(r.finished && !r.success && r.exitCode != 0,
                        "R1: farCrop 00:12-00:13 on 8s MP4 must NOT report success (got success=" +
                        std::to_string(r.success) + ", rc=" + std::to_string(r.exitCode) + ")");
            TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                        "R1: empty farCrop mp4 must NOT exist in outputDir");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "R1: staging dir leaked");
        }},
        {"R2_real_direct_mp4_with_range_video_and_audio_trim", [&]() {
            // Video
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "R2A outDir");
                QStringList args = CommandBuilder::buildCommand(
                    server.urlFor(QStringLiteral("/range/clip.mp4")), QStringLiteral("360p"),
                    DownloadMode::Video, outDir.path(), QStringLiteral("range_vid"),
                    QStringLiteral("00:02"), QStringLiteral("00:05"));
                args = patchCommand(args, ytdlpPath, ffmpegDir);
                const RunResult r = runProcess(args, outDir.path(), 60000);
                TEST_ASSERT(r.finished && r.success && r.exitCode == 0, "R2A: Range MP4 video trim must succeed");
                const QString outFile = QDir(outDir.path()).filePath(QStringLiteral("range_vid.mp4"));
                TEST_ASSERT(QFileInfo::exists(outFile), "R2A: range_vid.mp4 missing");
                const ProbeInfo pi = probeMediaReal(ffprobeExe, outFile);
                TEST_ASSERT(pi.videoStreams >= 1 && pi.audioStreams >= 1 &&
                            pi.duration >= 2.5 && pi.duration <= 4.5,
                            "R2A: unexpected probe video=" + std::to_string(pi.videoStreams) +
                            " audio=" + std::to_string(pi.audioStreams) + " dur=" + std::to_string(pi.duration));
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "R2A: staging dir leaked");
            }
            // Audio (MP3)
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "R2B outDir");
                QStringList args = CommandBuilder::buildCommand(
                    server.urlFor(QStringLiteral("/range/clip.mp4")), QStringLiteral("360p"),
                    DownloadMode::Audio, outDir.path(), QStringLiteral("range_aud"),
                    QStringLiteral("00:02"), QStringLiteral("00:05"));
                args = patchCommand(args, ytdlpPath, ffmpegDir);
                const RunResult r = runProcess(args, outDir.path(), 60000);
                TEST_ASSERT(r.finished && r.success && r.exitCode == 0, "R2B: Range MP4 audio trim must succeed");
                const QString outFile = QDir(outDir.path()).filePath(QStringLiteral("range_aud.mp3"));
                TEST_ASSERT(QFileInfo::exists(outFile), "R2B: range_aud.mp3 missing");
                const ProbeInfo pi = probeMediaReal(ffprobeExe, outFile);
                TEST_ASSERT(pi.audioStreams >= 1 && pi.duration >= 2.5 && pi.duration <= 4.5,
                            "R2B: unexpected probe audio=" + std::to_string(pi.audioStreams) +
                            " dur=" + std::to_string(pi.duration));
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "R2B: staging dir leaked");
            }
        }},
        {"R3_real_direct_mp4_without_range_fallback_video_and_audio", [&]() {
            // Video
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "R3A outDir");
                QStringList args = CommandBuilder::buildCommand(
                    server.urlFor(QStringLiteral("/norange/clip.mp4")), QStringLiteral("360p"),
                    DownloadMode::Video, outDir.path(), QStringLiteral("norange_vid"),
                    QStringLiteral("00:02"), QStringLiteral("00:05"));
                args = patchCommand(args, ytdlpPath, ffmpegDir);
                const RunResult r = runProcess(args, outDir.path(), 90000);
                TEST_ASSERT(r.finished && r.success && r.exitCode == 0,
                            "R3A: non-Range MP4 fallback video trim must succeed");
                const QString outFile = QDir(outDir.path()).filePath(QStringLiteral("norange_vid.mp4"));
                TEST_ASSERT(QFileInfo::exists(outFile), "R3A: norange_vid.mp4 missing");
                const ProbeInfo pi = probeMediaReal(ffprobeExe, outFile);
                TEST_ASSERT(pi.videoStreams >= 1 && pi.audioStreams >= 1 &&
                            pi.duration >= 2.5 && pi.duration <= 4.5,
                            "R3A: unexpected probe video=" + std::to_string(pi.videoStreams) +
                            " audio=" + std::to_string(pi.audioStreams) + " dur=" + std::to_string(pi.duration));
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "R3A: staging dir leaked");
            }
            // Audio (MP3)
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "R3B outDir");
                QStringList args = CommandBuilder::buildCommand(
                    server.urlFor(QStringLiteral("/norange/clip.mp4")), QStringLiteral("360p"),
                    DownloadMode::Audio, outDir.path(), QStringLiteral("norange_aud"),
                    QStringLiteral("00:02"), QStringLiteral("00:05"));
                args = patchCommand(args, ytdlpPath, ffmpegDir);
                const RunResult r = runProcess(args, outDir.path(), 90000);
                TEST_ASSERT(r.finished && r.success && r.exitCode == 0,
                            "R3B: non-Range MP4 fallback audio trim must succeed");
                const QString outFile = QDir(outDir.path()).filePath(QStringLiteral("norange_aud.mp3"));
                TEST_ASSERT(QFileInfo::exists(outFile), "R3B: norange_aud.mp3 missing");
                const ProbeInfo pi = probeMediaReal(ffprobeExe, outFile);
                TEST_ASSERT(pi.audioStreams >= 1 && pi.duration >= 2.5 && pi.duration <= 4.5,
                            "R3B: unexpected probe audio=" + std::to_string(pi.audioStreams) +
                            " dur=" + std::to_string(pi.duration));
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "R3B: staging dir leaked");
            }
        }},
        {"R4_real_direct_mp4_without_range_farcrop_rejected", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R4 outDir");
            QStringList args = CommandBuilder::buildCommand(
                server.urlFor(QStringLiteral("/norange/clip.mp4")), QStringLiteral("360p"),
                DownloadMode::Video, outDir.path(), QStringLiteral("norange_far"),
                QStringLiteral("00:12"), QStringLiteral("00:13"));
            args = patchCommand(args, ytdlpPath, ffmpegDir);
            const RunResult r = runProcess(args, outDir.path(), 90000);
            TEST_ASSERT(r.finished && !r.success && r.exitCode != 0,
                        "R4: non-Range farCrop 00:12-00:13 must be rejected by ffprobe");
            TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                        "R4: no empty file must be promoted");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "R4: staging dir leaked");
        }},
        {"R5_real_direct_mp4_http_404_no_fallback", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R5 outDir");
            server.resetRequestCounts();
            QStringList args = CommandBuilder::buildCommand(
                server.urlFor(QStringLiteral("/norange/missing.mp4")), QStringLiteral("360p"),
                DownloadMode::Video, outDir.path(), QStringLiteral("missing_out"),
                QStringLiteral("00:01"), QStringLiteral("00:03"));
            args = patchCommand(args, ytdlpPath, ffmpegDir);
            const RunResult r = runProcess(args, outDir.path(), 45000);
            TEST_ASSERT(r.finished && !r.success, "R5: HTTP 404 must fail");
            for (const QString &l : r.logs) {
                TEST_ASSERT(!l.contains(QStringLiteral("скачивание файла целиком для локальной обрезки")),
                            "R5: fallback MUST NOT trigger on HTTP 404");
            }
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "R5: staging dir leaked");
        }},
        {"R6_real_fallback_disk_space_source_plus_trimmed_rejected", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "R6 outDir");
            const QStorageInfo storage(outDir.path());
            TEST_ASSERT(storage.isValid() && storage.isReady() && storage.bytesAvailable() > 200LL * 1024 * 1024,
                        "R6: QStorageInfo unavailable");
            const qint64 sourceJustUnderAvail = storage.bytesAvailable() - (10LL * 1024 * 1024);
            server.setRoute(QStringLiteral("/norange/huge_clip.mp4"),
                            "video/mp4",
                            mp4Bytes,
                            false,
                            sourceJustUnderAvail);

            QStringList args = CommandBuilder::buildCommand(
                server.urlFor(QStringLiteral("/norange/huge_clip.mp4")), QStringLiteral("360p"),
                DownloadMode::Video, outDir.path(), QStringLiteral("huge_out"),
                QStringLiteral("00:02"), QString());
            args = patchCommand(args, ytdlpPath, ffmpegDir);
            const RunResult r = runProcess(args, outDir.path(), 60000);
            TEST_ASSERT(r.finished && !r.success,
                        "R6: real fallback must reject when free disk < source + trimmed output");
            TEST_ASSERT(hasDiskSpaceErrorLog(r.logs), "R6: expected Russian disk-space error");
            TEST_ASSERT(QDir(outDir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                        "R6: no file must be promoted");
            TEST_ASSERT(findFilesMatchingPrefixRecursive(outDir.path(), QStringLiteral("_umlsrc_")).isEmpty(),
                        "R6: _umlsrc_* leaked");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "R6: staging dir leaked");
        }},
        {"R7_real_duration_end_inf_and_end_beyond_source_valid", [&]() {
            // 7A: Range MP4 with end=inf (00:02 to end on 8s MP4 -> ~6s)
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "R7A outDir");
                QStringList args = CommandBuilder::buildCommand(
                    server.urlFor(QStringLiteral("/range/clip.mp4")), QStringLiteral("360p"),
                    DownloadMode::Video, outDir.path(), QStringLiteral("range_inf"),
                    QStringLiteral("00:02"), QString());
                args = patchCommand(args, ytdlpPath, ffmpegDir);
                const RunResult r = runProcess(args, outDir.path(), 60000);
                TEST_ASSERT(r.finished && r.success && r.exitCode == 0, "R7A: Range end=inf trim must succeed");
                TEST_ASSERT(!hasAnyWarningLog(r.logs), "R7A: expected Valid outcome with known source duration, not CannotVerify warning");
                const QString outFile = QDir(outDir.path()).filePath(QStringLiteral("range_inf.mp4"));
                TEST_ASSERT(QFileInfo::exists(outFile), "R7A: range_inf.mp4 missing");
                const ProbeInfo pi = probeMediaReal(ffprobeExe, outFile);
                TEST_ASSERT(pi.videoStreams >= 1 && pi.duration >= 5.0 && pi.duration <= 7.5,
                            "R7A: unexpected duration " + std::to_string(pi.duration));
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "R7A: staging dir leaked");
            }
            // 7B: Non-Range MP4 fallback with end beyond source length (00:02 to 00:25 on 8s MP4 -> ~6s)
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "R7B outDir");
                QStringList args = CommandBuilder::buildCommand(
                    server.urlFor(QStringLiteral("/norange/clip.mp4")), QStringLiteral("360p"),
                    DownloadMode::Video, outDir.path(), QStringLiteral("norange_beyond"),
                    QStringLiteral("00:02"), QStringLiteral("00:25"));
                args = patchCommand(args, ytdlpPath, ffmpegDir);
                const RunResult r = runProcess(args, outDir.path(), 90000);
                TEST_ASSERT(r.finished && r.success && r.exitCode == 0,
                            "R7B: non-Range end-beyond-source (00:02-00:25 on 8s) trim must succeed");
                TEST_ASSERT(!hasAnyWarningLog(r.logs), "R7B: expected Valid outcome with known source duration, not CannotVerify warning");
                const QString outFile = QDir(outDir.path()).filePath(QStringLiteral("norange_beyond.mp4"));
                TEST_ASSERT(QFileInfo::exists(outFile), "R7B: norange_beyond.mp4 missing");
                const ProbeInfo pi = probeMediaReal(ffprobeExe, outFile);
                TEST_ASSERT(pi.videoStreams >= 1 && pi.duration >= 5.0 && pi.duration <= 7.5,
                            "R7B: unexpected duration " + std::to_string(pi.duration));
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "R7B: staging dir leaked");
            }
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
    std::cout << "H3-2 REAL YT-DLP SUMMARY: " << passed << " passed, " << failed << " failed" << std::endl;
    return (failed == 0) ? 0 : 1;
}

} // namespace

int main(int argc, char *argv[]) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const int fakeRc = maybeRunFakeFfToolMode(argc, argv);
    if (fakeRc >= 0) {
        return fakeRc;
    }

    QCoreApplication app(argc, argv);

    QString realYtDlp;
    QString ffmpegDir;
    QString fakeYtDlp;
    QString subtestNoImagePluginsFake;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QStringLiteral("--subtest-no-image-plugins") && i + 1 < argc) {
            subtestNoImagePluginsFake = QString::fromLocal8Bit(argv[++i]);
        } else if (a == QStringLiteral("--real-ytdlp") && i + 1 < argc) {
            realYtDlp = QString::fromLocal8Bit(argv[++i]);
        } else if (a == QStringLiteral("--ffmpeg-dir") && i + 1 < argc) {
            ffmpegDir = QString::fromLocal8Bit(argv[++i]);
        } else if (fakeYtDlp.isEmpty()) {
            fakeYtDlp = a;
        }
    }

    if (!subtestNoImagePluginsFake.isEmpty()) {
        try {
            return runSubtestNoImagePlugins(subtestNoImagePluginsFake);
        } catch (const TestFailure &ex) {
            std::cerr << "FAIL: " << ex.what() << std::endl;
            return 1;
        }
    }

    if (!realYtDlp.isEmpty()) {
        try {
            return runRealYtDlpSuite(realYtDlp, ffmpegDir);
        } catch (const TestFailure &ex) {
            std::cerr << "FAIL: " << ex.what() << std::endl;
            return 1;
        }
    }

    if (fakeYtDlp.isEmpty()) {
        fakeYtDlp = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("FakeYtDlp.exe"));
    }
    if (!QFileInfo::exists(fakeYtDlp)) {
        std::cerr << "FAIL: FakeYtDlp.exe not found: " << fakeYtDlp.toStdString() << std::endl;
        return 1;
    }

    // Stage self-copies as ffprobe.exe and ffmpeg.exe in a temp folder for offline tests.
    QTemporaryDir fakeFfSandbox;
    if (!fakeFfSandbox.isValid()) {
        std::cerr << "FAIL: cannot create fakeFfSandbox" << std::endl;
        return 1;
    }
    const QString selfPath = QCoreApplication::applicationFilePath();
    if (!QFile::copy(selfPath, QDir(fakeFfSandbox.path()).filePath(QStringLiteral("ffprobe.exe"))) ||
        !QFile::copy(selfPath, QDir(fakeFfSandbox.path()).filePath(QStringLiteral("ffmpeg.exe")))) {
        std::cerr << "FAIL: cannot stage fake ffprobe.exe / ffmpeg.exe" << std::endl;
        return 1;
    }

    return runOfflineSuite(fakeYtDlp, fakeFfSandbox.path());
}
