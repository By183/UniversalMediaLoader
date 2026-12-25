// Stage H1 user file safety regression tests.
// Uses only the e62021c-compatible public API (CommandBuilder::buildCommand and ProcessRunner)
// so this exact source compiles unmodified on e62021c (where all 10 core scenarios FAIL)
// and on hotfix/v2.0.2 (where all scenarios PASS).
//
// Modes:
//   1. Default ctest / offline mode:
//        TestH1FileSafety.exe <path-to-FakeYtDlp.exe>
//   2. Real bundled yt-dlp + ffmpeg local HTTP mode:
//        TestH1FileSafety.exe --real-ytdlp <path-to-yt-dlp.exe> --ffmpeg-dir <path-to-ffmpeg-dir>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QMap>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <functional>
#include <iostream>
#include <string>
#include <vector>
#include "CommandBuilder.h"
#include "ProcessRunner.h"
#include "test_helpers.h"

namespace {

QString sha256File(const QString &path) {
    QFile f(path);
    TEST_ASSERT(f.open(QIODevice::ReadOnly), "cannot open file for sha256: " + path.toStdString());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!f.atEnd()) {
        hash.addData(f.read(65536));
    }
    return QString::fromLatin1(hash.result().toHex()).toLower();
}

struct DecoySha {
    QString path;
    QString sha256;
    qint64 size = 0;
};

DecoySha plantDecoyBytes(const QString &dir, const QString &name, const QByteArray &bytes) {
    DecoySha d;
    d.path = QDir(dir).filePath(name);
    TEST_ASSERT(writeTestFile(d.path, bytes), "failed to write decoy: " + name.toStdString());
    d.sha256 = sha256File(d.path);
    d.size = QFileInfo(d.path).size();
    return d;
}

void assertDecoyShaUntouched(const DecoySha &d, const std::string &ctx = "") {
    TEST_ASSERT(QFileInfo::exists(d.path),
                ctx + " decoy was deleted: " + d.path.toStdString());
    const QString after = sha256File(d.path);
    TEST_ASSERT(after == d.sha256,
                ctx + " decoy SHA-256 mutated: " + d.path.toStdString() +
                " before=" + d.sha256.toStdString() + " after=" + after.toStdString());
}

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

struct AclResetGuard {
    QString dir;
    bool active = false;
    void denyAddFile() {
        const int rc = QProcess::execute(
            QStringLiteral("icacls.exe"),
            {QDir::toNativeSeparators(dir), QStringLiteral("/deny"), QStringLiteral("*S-1-1-0:(WD)"), QStringLiteral("/Q")});
        TEST_ASSERT(rc == 0, "icacls /deny WD failed");
        active = true;
    }
    void reset() {
        if (!active) return;
        QProcess::execute(
            QStringLiteral("icacls.exe"),
            {QDir::toNativeSeparators(dir), QStringLiteral("/reset"), QStringLiteral("/Q")});
        active = false;
    }
    ~AclResetGuard() { reset(); }
};

struct RunResult {
    bool finished = false;
    bool success = false;
    int exitCode = 0;
    QStringList logs;
    QStringList statuses;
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

// Local HTTP media server for deterministic real yt-dlp + ffmpeg tests (no external network).
class LocalMediaServer : public QObject {
public:
    struct Route {
        QByteArray contentType;
        QByteArray body;
        int dripChunkBytes = 0;
        int dripIntervalMs = 0;
        int initialDelayMs = 0;
    };

    explicit LocalMediaServer(QObject *parent = nullptr) : QObject(parent) {
        TEST_ASSERT(m_server.listen(QHostAddress::LocalHost, 0), "LocalMediaServer listen failed");
        QObject::connect(&m_server, &QTcpServer::newConnection, this, &LocalMediaServer::onNewConnection);
    }

    QString urlFor(const QString &path) const {
        return QStringLiteral("http://127.0.0.1:%1%2").arg(m_server.serverPort()).arg(path);
    }

    void setRoute(const QString &path, const QByteArray &contentType, const QByteArray &body,
                  int dripChunkBytes = 0, int dripIntervalMs = 0, int initialDelayMs = 0) {
        m_routes.insert(path, Route{contentType, body, dripChunkBytes, dripIntervalMs, initialDelayMs});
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
                    const QByteArray resp = "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nNot Found";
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

                if (method == QStringLiteral("HEAD")) {
                    sock->write(hdr);
                    sock->flush();
                    sock->disconnectFromHost();
                    return;
                }

                auto startSend = [sock, hdr, r]() {
                    if (sock->state() != QAbstractSocket::ConnectedState) return;
                    sock->write(hdr);
                    if (r.dripChunkBytes <= 0 || r.dripIntervalMs <= 0) {
                        sock->write(r.body);
                        sock->flush();
                        sock->disconnectFromHost();
                        return;
                    }
                    auto *offset = new int(0);
                    auto *timer = new QTimer(sock);
                    timer->setInterval(r.dripIntervalMs);
                    QObject::connect(timer, &QTimer::timeout, sock, [sock, r, offset, timer]() {
                        if (sock->state() != QAbstractSocket::ConnectedState) {
                            timer->stop();
                            delete offset;
                            return;
                        }
                        const int remain = r.body.size() - *offset;
                        if (remain <= 0) {
                            timer->stop();
                            delete offset;
                            sock->flush();
                            sock->disconnectFromHost();
                            return;
                        }
                        const int take = qMin(remain, r.dripChunkBytes);
                        sock->write(r.body.constData() + *offset, take);
                        sock->flush();
                        *offset += take;
                    });
                    timer->start();
                };

                if (r.initialDelayMs > 0) {
                    QTimer::singleShot(r.initialDelayMs, sock, startSend);
                } else {
                    startSend();
                }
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

struct GeneratedMedia {
    QByteArray mp4;
    QByteArray mp4Alt;
    QByteArray webm;
    QByteArray webmAlt;
    QByteArray thumbPng;
};

GeneratedMedia generateMediaFixtures(const QString &ffmpegDir) {
    QTemporaryDir mediaDir;
    TEST_ASSERT(mediaDir.isValid(), "mediaDir");
    const QString ffmpegExe = QDir(ffmpegDir).filePath(QStringLiteral("ffmpeg.exe"));
    TEST_ASSERT(QFileInfo::exists(ffmpegExe), "ffmpeg.exe not found in " + ffmpegDir.toStdString());

    auto runFf = [&](const QStringList &ffArgs) {
        QProcess p;
        p.start(ffmpegExe, ffArgs);
        TEST_ASSERT(p.waitForFinished(30000) && p.exitCode() == 0,
                    "ffmpeg failed: " + QString::fromUtf8(p.readAllStandardError()).toStdString());
    };

    const QString thumbPath = QDir(mediaDir.path()).filePath(QStringLiteral("thumb.png"));
    const QString mp4Path = QDir(mediaDir.path()).filePath(QStringLiteral("v1.mp4"));
    const QString mp4AltPath = QDir(mediaDir.path()).filePath(QStringLiteral("v2.mp4"));
    const QString webmPath = QDir(mediaDir.path()).filePath(QStringLiteral("a1.webm"));
    const QString webmAltPath = QDir(mediaDir.path()).filePath(QStringLiteral("a2.webm"));

    runFf({"-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "color=c=green:s=160x120:d=1",
           "-frames:v", "1", thumbPath});
    runFf({"-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "testsrc=size=160x120:rate=10:duration=2",
           "-f", "lavfi", "-i", "sine=f=440:d=2", "-c:v", "libx264", "-c:a", "aac", mp4Path});
    runFf({"-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "color=c=blue:s=160x120:rate=10:duration=1",
           "-f", "lavfi", "-i", "sine=f=660:d=1", "-c:v", "libx264", "-c:a", "aac", mp4AltPath});
    runFf({"-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "testsrc=size=160x120:rate=10:duration=2",
           "-f", "lavfi", "-i", "sine=f=520:d=2", "-c:v", "libvpx-vp9", "-c:a", "libopus", webmPath});
    runFf({"-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "color=c=red:s=160x120:rate=10:duration=1",
           "-f", "lavfi", "-i", "sine=f=880:d=1", "-c:v", "libvpx-vp9", "-c:a", "libopus", webmAltPath});

    GeneratedMedia m;
    m.thumbPng = readTestFile(thumbPath);
    m.mp4 = readTestFile(mp4Path);
    m.mp4Alt = readTestFile(mp4AltPath);
    m.webm = readTestFile(webmPath);
    m.webmAlt = readTestFile(webmAltPath);
    TEST_ASSERT(!m.mp4.isEmpty() && !m.webm.isEmpty() && !m.thumbPng.isEmpty(), "generated fixtures empty");
    return m;
}

QByteArray makeHtmlPage(const QString &title, const QString &videoUrl, const QString &thumbUrl = QString()) {
    QString html = QStringLiteral("<html><head><title>%1</title>").arg(title);
    if (!thumbUrl.isEmpty()) {
        html += QStringLiteral("<meta property=\"og:image\" content=\"%1\"/>").arg(thumbUrl);
    }
    html += QStringLiteral("<meta property=\"og:video\" content=\"%1\"/></head><body></body></html>").arg(videoUrl);
    return html.toUtf8();
}

QByteArray makeRssPlaylist(const QString &plTitle, const QVector<QPair<QString, QPair<QString, QString>>> &items) {
    QString xml = QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?><rss version=\"2.0\"><channel><title>%1</title>").arg(plTitle);
    int idx = 1;
    for (const auto &it : items) {
        xml += QStringLiteral("<item><title>%1</title><guid>item-%2</guid><enclosure url=\"%3\" type=\"%4\"/></item>")
                   .arg(it.first)
                   .arg(idx++)
                   .arg(it.second.first)
                   .arg(it.second.second);
    }
    xml += QStringLiteral("</channel></rss>");
    return xml.toUtf8();
}

// =========================================================================
// REAL BUNDLED YT-DLP + FFMPEG LOCAL SERVER SUITE (ALL 10 CORE + 1 EXTRA)
// =========================================================================
int runRealEngineSuite(const QString &ytdlpPath, const QString &ffmpegDir) {
    const GeneratedMedia media = generateMediaFixtures(ffmpegDir);
    LocalMediaServer server;

    server.setRoute(QStringLiteral("/thumb.png"), "image/png", media.thumbPng);
    server.setRoute(QStringLiteral("/v1.mp4"), "video/mp4", media.mp4);
    server.setRoute(QStringLiteral("/v2.mp4"), "video/mp4", media.mp4Alt);
    server.setRoute(QStringLiteral("/a1.webm"), "video/webm", media.webm);
    // Slow-dripped MP4 for deterministic cancel tests (~25 KB / 1024 B every 150 ms ~= 3.5 s)
    server.setRoute(QStringLiteral("/slow.mp4"), "video/mp4", media.mp4, 1024, 150, 0);
    // Moderately delayed finish (~600 ms total) so move-failure test can apply ACL mid-run
    server.setRoute(QStringLiteral("/mid.mp4"), "video/mp4", media.mp4, 4096, 120, 0);

    server.setRoute(QStringLiteral("/webm_page.html"), "text/html; charset=utf-8",
                    makeHtmlPage(QStringLiteral("WebmTrack"), server.urlFor("/a1.webm"), server.urlFor("/thumb.png")));
    server.setRoute(QStringLiteral("/mp4_page.html"), "text/html; charset=utf-8",
                    makeHtmlPage(QStringLiteral("Mp4Clip"), server.urlFor("/v1.mp4"), server.urlFor("/thumb.png")));
    server.setRoute(QStringLiteral("/slow_page.html"), "text/html; charset=utf-8",
                    makeHtmlPage(QStringLiteral("SlowClip"), server.urlFor("/slow.mp4"), server.urlFor("/thumb.png")));
    server.setRoute(QStringLiteral("/mid_page.html"), "text/html; charset=utf-8",
                    makeHtmlPage(QStringLiteral("MidClip"), server.urlFor("/mid.mp4"), server.urlFor("/thumb.png")));
    server.setRoute(QStringLiteral("/nothumb.html"), "text/html; charset=utf-8",
                    makeHtmlPage(QStringLiteral("NoThumbVideo"), server.urlFor("/v1.mp4")));
    server.setRoute(QStringLiteral("/expanded_title.html"), "text/html; charset=utf-8",
                    makeHtmlPage(QStringLiteral("ExpandedWrong"), server.urlFor("/v1.mp4"), server.urlFor("/thumb.png")));

    server.setRoute(QStringLiteral("/pl2.xml"), "application/rss+xml; charset=utf-8",
                    makeRssPlaylist(QStringLiteral("TwoItems"), {
                        {QStringLiteral("FirstItem"), {server.urlFor("/v1.mp4"), QStringLiteral("video/mp4")}},
                        {QStringLiteral("SecondItem"), {server.urlFor("/v2.mp4"), QStringLiteral("video/mp4")}},
                    }));
    server.setRoute(QStringLiteral("/pl2_slow2.xml"), "application/rss+xml; charset=utf-8",
                    makeRssPlaylist(QStringLiteral("TwoItemsSlow2"), {
                        {QStringLiteral("FirstItem"), {server.urlFor("/v1.mp4"), QStringLiteral("video/mp4")}},
                        {QStringLiteral("SecondSlow"), {server.urlFor("/slow.mp4"), QStringLiteral("video/mp4")}},
                    }));
    server.setRoute(QStringLiteral("/pl_tricky_full.xml"), "application/rss+xml; charset=utf-8",
                    makeRssPlaylist(QStringLiteral("TrickyFull"), {
                        {QStringLiteral("clip.f1"), {server.urlFor("/v1.mp4"), QStringLiteral("video/mp4")}},
                        {QStringLiteral("x.temp"), {server.urlFor("/v2.mp4"), QStringLiteral("video/mp4")}},
                    }));
    server.setRoute(QStringLiteral("/pl_tricky_cancel.xml"), "application/rss+xml; charset=utf-8",
                    makeRssPlaylist(QStringLiteral("TrickyCancel"), {
                        {QStringLiteral("Song.temp"), {server.urlFor("/v1.mp4"), QStringLiteral("video/mp4")}},
                        {QStringLiteral("clip.f1"), {server.urlFor("/v2.mp4"), QStringLiteral("video/mp4")}},
                        {QStringLiteral("Song"), {server.urlFor("/slow.mp4"), QStringLiteral("video/mp4")}},
                    }));

    auto runRealJob = [&](const QString &url, DownloadMode mode, const QString &dir,
                          const QString &customName,
                          std::function<void(ProcessRunner &, const QString &)> onLogHook = nullptr,
                          int timeoutMs = 45000) -> RunResult {
        QStringList args = CommandBuilder::buildCommand(url, QStringLiteral("360p"), mode, dir, customName);
        args = patchCommand(args, ytdlpPath, ffmpegDir);

        ProcessRunner runner;
        RunResult res;
        QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
            res.logs.append(line);
            if (onLogHook) onLogHook(runner, line);
        });
        QObject::connect(&runner, &ProcessRunner::progressUpdated, [&](const ParsedProgress &p) {
            if (!p.statusMessage.isEmpty()) res.statuses.append(p.statusMessage);
        });
        QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
            res.finished = true;
            res.success = ok;
            res.exitCode = code;
        });

        runner.startDownload(args, dir);
        TEST_ASSERT(waitUntil([&] { return res.finished; }, timeoutMs), "real yt-dlp job timed out");
        return res;
    };

    struct Scenario {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Scenario> scenarios = {
        {"S1_existing_webm_then_mp3", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const DecoySha decoyWebm = plantDecoyBytes(outDir.path(), QStringLiteral("name.webm"), media.webmAlt);
            const DecoySha decoyJpg = plantDecoyBytes(outDir.path(), QStringLiteral("name.jpg"), "USER_JPG_DO_NOT_TOUCH");

            const RunResult res = runRealJob(server.urlFor("/webm_page.html"), DownloadMode::Audio,
                                             outDir.path(), QStringLiteral("name"));
            TEST_ASSERT(res.success && res.exitCode == 0, "MP3 download must succeed");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("name.mp3"))),
                        "name.mp3 must be created in outputDir");
            assertDecoyShaUntouched(decoyWebm, "S1 webm");
            assertDecoyShaUntouched(decoyJpg, "S1 jpg");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S1 staging dir leaked");
        }},
        {"S2_existing_jpg_and_mp4", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const DecoySha decoyMp4 = plantDecoyBytes(outDir.path(), QStringLiteral("name.mp4"), media.mp4Alt);
            const DecoySha decoyJpg = plantDecoyBytes(outDir.path(), QStringLiteral("name.jpg"), "USER_OWN_PHOTO_20B!!");

            const RunResult res = runRealJob(server.urlFor("/mp4_page.html"), DownloadMode::Video,
                                             outDir.path(), QStringLiteral("name"));
            TEST_ASSERT(res.success && res.exitCode == 0, "Video download must succeed");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("name (1).mp4"))),
                        "name (1).mp4 must be created next to existing name.mp4");
            assertDecoyShaUntouched(decoyMp4, "S2 mp4");
            assertDecoyShaUntouched(decoyJpg, "S2 jpg");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S2 staging dir leaked");
        }},
        {"S3_existing_name_preview_jpg", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const DecoySha decoyPrev = plantDecoyBytes(outDir.path(), QStringLiteral("name_preview.jpg"),
                                                       "USER_PREVIEW_IMAGE_22B");

            const RunResult res = runRealJob(server.urlFor("/mp4_page.html"), DownloadMode::Thumbnail,
                                             outDir.path(), QStringLiteral("name"));
            TEST_ASSERT(res.success && res.exitCode == 0, "Preview download must succeed");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("name_preview (1).jpg"))),
                        "name_preview (1).jpg must be created next to existing name_preview.jpg");
            assertDecoyShaUntouched(decoyPrev, "S3 preview");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S3 staging dir leaked");
        }},
        {"S4_temp_files_created_during_cancel", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            DecoySha targetTemp;
            DecoySha newTemp;
            bool plantedAndCancelled = false;

            const RunResult res = runRealJob(
                server.urlFor("/slow_page.html"), DownloadMode::Video, outDir.path(),
                QStringLiteral("CancelTarget"),
                [&](ProcessRunner &runner, const QString &line) {
                    if (!plantedAndCancelled && line.contains(QStringLiteral("[download] Destination:"))) {
                        plantedAndCancelled = true;
                        targetTemp = plantDecoyBytes(outDir.path(), QStringLiteral("CancelTarget.temp.mp4"),
                                                     "USER_TEMP_CREATED_DURING_CANCEL_1");
                        newTemp = plantDecoyBytes(outDir.path(), QStringLiteral("new.temp.mp4"),
                                                  "USER_NEW_TEMP_CREATED_DURING_CANCEL_2");
                        QTimer::singleShot(120, &runner, [&runner]() { runner.cancel(); });
                    }
                });
            TEST_ASSERT(plantedAndCancelled, "never observed Destination line to plant files & cancel");
            TEST_ASSERT(!res.success && res.exitCode == -1, "cancel must report exitCode -1");
            assertDecoyShaUntouched(targetTemp, "S4 CancelTarget.temp.mp4");
            assertDecoyShaUntouched(newTemp, "S4 new.temp.mp4");
            // Ensure no yt-dlp leftovers (.part, .png, .jpg, .uml_*) leaked into outputDir
            const QStringList remaining = QDir(outDir.path()).entryList(QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
            TEST_ASSERT(remaining.size() == 2,
                        "unexpected leftovers in outputDir after cancel: " + remaining.join(", ").toStdString());
        }},
        {"S5_same_custom_name_in_playlist", [&]() {
            // Part A: full 2-item playlist with same customName produces 2 distinct indexed files
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "outDir");
                const DecoySha keep = plantDecoyBytes(outDir.path(), QStringLiteral("keep.txt"), "playlist decoy");
                const RunResult res = runRealJob(server.urlFor("/pl2.xml"), DownloadMode::Video,
                                                 outDir.path(), QStringLiteral("pl_item"));
                TEST_ASSERT(res.success && res.exitCode == 0, "playlist download must succeed");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("pl_item_1.mp4"))),
                            "pl_item_1.mp4 missing");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("pl_item_2.mp4"))),
                            "pl_item_2.mp4 missing (items collided!)");
                assertDecoyShaUntouched(keep, "S5A decoy");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S5A staging dir leaked");
            }
            // Part B: cancel during item 2 keeps finished pl_item_1.mp4 and wipes item 2
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "outDir");
                bool sawItem2 = false;
                bool cancelled = false;
                const RunResult res = runRealJob(
                    server.urlFor("/pl2_slow2.xml"), DownloadMode::Video, outDir.path(),
                    QStringLiteral("pl_item"),
                    [&](ProcessRunner &runner, const QString &line) {
                        if (line.contains(QStringLiteral("Downloading item 2 of 2"))) {
                            sawItem2 = true;
                        }
                        if (sawItem2 && !cancelled && line.contains(QStringLiteral("[download] Destination:"))) {
                            cancelled = true;
                            QTimer::singleShot(150, &runner, [&runner]() { runner.cancel(); });
                        }
                    });
                TEST_ASSERT(cancelled, "never cancelled on item 2");
                TEST_ASSERT(!res.success && res.exitCode == -1, "cancel must report -1");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("pl_item_1.mp4"))),
                            "finished pl_item_1.mp4 must be kept on cancel");
                TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("pl_item_2.mp4"))),
                            "unfinished pl_item_2.mp4 must not exist");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S5B staging dir leaked after cancel");
            }
        }},
        {"S6_move_failure_keeps_staging_and_reports_failure", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            AclResetGuard acl{outDir.path(), false};
            bool denied = false;

            const RunResult res = runRealJob(
                server.urlFor("/mid_page.html"), DownloadMode::Video, outDir.path(),
                QStringLiteral("moved_clip"),
                [&](ProcessRunner &, const QString &line) {
                    if (!denied && line.contains(QStringLiteral("[download] Destination:"))) {
                        denied = true;
                        acl.denyAddFile();
                    }
                });

            const QStringList stagingDirs = listStagingDirs(outDir.path());
            acl.reset();

            TEST_ASSERT(denied, "never triggered ACL deny mid-download");
            TEST_ASSERT(!res.success, "move failure MUST report failure, NOT success");
            TEST_ASSERT(!stagingDirs.isEmpty(),
                        "staging folder MUST be kept when moving finished file fails");
            const QString keptStage = stagingDirs.first();
            TEST_ASSERT(QFileInfo::exists(QDir(keptStage).filePath(QStringLiteral("moved_clip.mp4"))),
                        "finished file moved_clip.mp4 must remain intact inside kept staging folder");
            const QString nativeKept = QDir::toNativeSeparators(keptStage);
            bool pathShown = false;
            for (const QString &msg : res.logs + res.statuses) {
                if (msg.contains(nativeKept, Qt::CaseInsensitive) ||
                    msg.contains(QFileInfo(keptStage).fileName(), Qt::CaseInsensitive)) {
                    pathShown = true;
                    break;
                }
            }
            TEST_ASSERT(pathShown, "user logs/status must show the kept staging folder path");
        }},
        {"S7_exit_zero_with_zero_results_is_failure", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const RunResult res = runRealJob(server.urlFor("/nothumb.html"), DownloadMode::Thumbnail,
                                             outDir.path(), QStringLiteral("absent_thumb"));
            TEST_ASSERT(!res.success, "exit code 0 with zero finished results MUST NOT be reported as success");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S7 empty staging dir should be removed");
        }},
        {"S8_tricky_names_clip_f1_and_x_temp_not_lost", [&]() {
            // Part A: full playlist with titles "clip.f1" and "x.temp"
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "outDir");
                const RunResult res = runRealJob(server.urlFor("/pl_tricky_full.xml"), DownloadMode::Video,
                                                 outDir.path(), QString());
                TEST_ASSERT(res.success && res.exitCode == 0, "S8A tricky titles must succeed");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("clip.f1.mp4"))),
                            "clip.f1.mp4 was lost!");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("x.temp.mp4"))),
                            "x.temp.mp4 was lost!");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S8A staging dir leaked");
            }
            // Part B: playlist cancel on Item 3 ("Song") must NOT delete finished Item 1 ("Song.temp.mp4") or Item 2 ("clip.f1.mp4")
            {
                QTemporaryDir outDir;
                TEST_ASSERT(outDir.isValid(), "outDir");
                bool sawItem3 = false;
                bool cancelled = false;
                const RunResult res = runRealJob(
                    server.urlFor("/pl_tricky_cancel.xml"), DownloadMode::Video, outDir.path(), QString(),
                    [&](ProcessRunner &runner, const QString &line) {
                        if (line.contains(QStringLiteral("Downloading item 3 of 3"))) {
                            sawItem3 = true;
                        }
                        if (sawItem3 && !cancelled && line.contains(QStringLiteral("[download] Destination:"))) {
                            cancelled = true;
                            QTimer::singleShot(150, &runner, [&runner]() { runner.cancel(); });
                        }
                    });
                TEST_ASSERT(cancelled, "S8B never cancelled on item 3");
                TEST_ASSERT(!res.success && res.exitCode == -1, "S8B cancel must report -1");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("Song.temp.mp4"))),
                            "finished Song.temp.mp4 was deleted during cancel of Song!");
                TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("clip.f1.mp4"))),
                            "finished clip.f1.mp4 was deleted during cancel!");
                TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S8B staging dir leaked");
            }
        }},
        {"S9_literal_percent_in_custom_name", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const RunResult res = runRealJob(server.urlFor("/expanded_title.html"), DownloadMode::Video,
                                             outDir.path(), QStringLiteral("100% hit %(title)s"));
            TEST_ASSERT(res.success && res.exitCode == 0, "literal % custom name download must succeed");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("100% hit %(title)s.mp4"))),
                        "exact literal filename '100% hit %(title)s.mp4' missing");
            TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("100% hit ExpandedWrong.mp4"))),
                        "%(title)s in custom name must NOT be expanded!");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S9 staging dir leaked");
        }},
        {"S10_video_sample_then_mp3_sample", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const RunResult res1 = runRealJob(server.urlFor("/mp4_page.html"), DownloadMode::Video,
                                              outDir.path(), QStringLiteral("sample"));
            TEST_ASSERT(res1.success && res1.exitCode == 0, "S10 step 1 video 'sample' must succeed");
            const QString mp4Path = QDir(outDir.path()).filePath(QStringLiteral("sample.mp4"));
            TEST_ASSERT(QFileInfo::exists(mp4Path), "S10 sample.mp4 missing after step 1");
            const QString shaBefore = sha256File(mp4Path);

            const RunResult res2 = runRealJob(server.urlFor("/mp4_page.html"), DownloadMode::Audio,
                                              outDir.path(), QStringLiteral("sample"));
            TEST_ASSERT(res2.success && res2.exitCode == 0, "S10 step 2 MP3 'sample' must succeed");
            TEST_ASSERT(QFileInfo::exists(mp4Path), "S10 sample.mp4 was DELETED by MP3 download!");
            TEST_ASSERT(sha256File(mp4Path) == shaBefore, "S10 sample.mp4 SHA-256 changed after MP3 download!");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("sample.mp3"))),
                        "S10 sample.mp3 must appear next to sample.mp4");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "S10 staging dir leaked");
        }},
    };

    int passed = 0;
    int failed = 0;
    for (const Scenario &s : scenarios) {
        std::cout << "[RUN-REAL] " << s.name << std::endl;
        try {
            s.fn();
            std::cout << "[PASS-REAL] " << s.name << std::endl;
            ++passed;
        } catch (const TestFailure &f) {
            std::cerr << "[FAIL-REAL] " << s.name << ": " << f.what() << std::endl;
            ++failed;
        } catch (const std::exception &ex) {
            std::cerr << "[FAIL-REAL] " << s.name << ": exception: " << ex.what() << std::endl;
            ++failed;
        }
    }
    std::cout << "REAL SUITE: " << passed << " passed, " << failed << " failed" << std::endl;
    return failed == 0 ? 0 : 1;
}

// =========================================================================
// OFFLINE CTEST SUITE USING FakeYtDlp.exe (clean-clone / CI safe)
// =========================================================================
int runOfflineFakeSuite(const QString &fakeEngine) {
    auto runFake = [&](const QStringList &args, const QString &dir,
                       std::function<void(ProcessRunner &, const QString &)> onLog = nullptr) -> RunResult {
        ProcessRunner runner;
        RunResult res;
        QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
            res.logs.append(line);
            if (onLog) onLog(runner, line);
        });
        QObject::connect(&runner, &ProcessRunner::progressUpdated, [&](const ParsedProgress &p) {
            if (!p.statusMessage.isEmpty()) res.statuses.append(p.statusMessage);
        });
        QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
            res.finished = true;
            res.success = ok;
            res.exitCode = code;
        });
        runner.startDownload(args, dir);
        TEST_ASSERT(waitUntil([&] { return res.finished; }, 15000), "fake scenario timed out");
        return res;
    };

    struct Scenario {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Scenario> scenarios = {
        {"offline_S1_existing_webm_then_mp3", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const DecoySha dWebm = plantDecoyBytes(outDir.path(), QStringLiteral("name.webm"), "USER_WEBM_BYTES");
            const DecoySha dJpg = plantDecoyBytes(outDir.path(), QStringLiteral("name.jpg"), "USER_JPG_BYTES");
            const RunResult res = runFake({fakeEngine, "h1-mp3-name", outDir.path(), "-x", "--audio-format", "mp3"}, outDir.path());
            TEST_ASSERT(res.success && res.exitCode == 0, "offline S1 must succeed");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("name.mp3"))), "name.mp3 missing");
            assertDecoyShaUntouched(dWebm, "offline S1 webm");
            assertDecoyShaUntouched(dJpg, "offline S1 jpg");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "staging leaked");
        }},
        {"offline_S2_existing_jpg_and_mp4", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const DecoySha dMp4 = plantDecoyBytes(outDir.path(), QStringLiteral("name.mp4"), "USER_MP4_BYTES");
            const DecoySha dJpg = plantDecoyBytes(outDir.path(), QStringLiteral("name.jpg"), "USER_JPG_BYTES");
            const RunResult res = runFake({fakeEngine, "h1-video-name", outDir.path()}, outDir.path());
            TEST_ASSERT(res.success && res.exitCode == 0, "offline S2 must succeed");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("name (1).mp4"))), "name (1).mp4 missing");
            assertDecoyShaUntouched(dMp4, "offline S2 mp4");
            assertDecoyShaUntouched(dJpg, "offline S2 jpg");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "staging leaked");
        }},
        {"offline_S3_existing_name_preview_jpg", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const DecoySha dPrev = plantDecoyBytes(outDir.path(), QStringLiteral("name_preview.jpg"), "USER_PREV_BYTES");
            const RunResult res = runFake({fakeEngine, "h1-preview-name", outDir.path(), "--skip-download"}, outDir.path());
            TEST_ASSERT(res.success && res.exitCode == 0, "offline S3 must succeed");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("name_preview (1).jpg"))),
                        "name_preview (1).jpg missing");
            assertDecoyShaUntouched(dPrev, "offline S3 prev");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "staging leaked");
        }},
        {"offline_S4_temp_files_created_during_cancel", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            DecoySha userTargetTemp;
            DecoySha userNewTemp;
            bool ready = false;
            const RunResult res = runFake(
                {fakeEngine, "h1-cancel-unreported-temp", outDir.path()}, outDir.path(),
                [&](ProcessRunner &runner, const QString &line) {
                    if (!ready && line.contains(QStringLiteral("FAKE_YTDLP: READY"))) {
                        ready = true;
                        userTargetTemp = plantDecoyBytes(outDir.path(), QStringLiteral("CancelTarget.temp.mp4"), "USER_TEMP_1");
                        userNewTemp = plantDecoyBytes(outDir.path(), QStringLiteral("new.temp.mp4"), "USER_TEMP_2");
                        runner.cancel();
                    }
                });
            TEST_ASSERT(ready, "ready never seen");
            TEST_ASSERT(!res.success && res.exitCode == -1, "cancel must emit -1");
            assertDecoyShaUntouched(userTargetTemp, "offline S4 targetTemp");
            assertDecoyShaUntouched(userNewTemp, "offline S4 newTemp");
            TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("engine_unreported.temp.mp4"))),
                        "engine unreported temp leaked to outputDir");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "staging leaked after cancel");
        }},
        {"offline_S6_move_failure_keeps_staging_and_reports_failure", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            QTemporaryDir gateDir;
            TEST_ASSERT(gateDir.isValid(), "gateDir");
            const QString gateFile = QDir(gateDir.path()).filePath(QStringLiteral("go.gate"));
            AclResetGuard acl{outDir.path(), false};
            bool denied = false;

            const RunResult res = runFake(
                {fakeEngine, "h1-gated-finish", outDir.path(), gateFile}, outDir.path(),
                [&](ProcessRunner &, const QString &line) {
                    if (!denied && line.contains(QStringLiteral("FAKE_YTDLP: READY"))) {
                        denied = true;
                        acl.denyAddFile();
                        TEST_ASSERT(writeTestFile(gateFile, "go"), "write gateFile");
                    }
                });
            const QStringList stagingDirs = listStagingDirs(outDir.path());
            acl.reset();

            TEST_ASSERT(denied, "never denied ACL");
            TEST_ASSERT(!res.success, "move failure must report failure");
            TEST_ASSERT(!stagingDirs.isEmpty(), "staging dir must be kept on move failure");
            TEST_ASSERT(QFileInfo::exists(QDir(stagingDirs.first()).filePath(QStringLiteral("GatedClip.mp4"))),
                        "finished file must stay intact in staging dir");
            bool pathShown = false;
            for (const QString &msg : res.logs + res.statuses) {
                if (msg.contains(QFileInfo(stagingDirs.first()).fileName(), Qt::CaseInsensitive)) {
                    pathShown = true;
                    break;
                }
            }
            TEST_ASSERT(pathShown, "staging dir path must be shown to user on move failure");
        }},
        {"offline_S7_exit_zero_with_zero_results_is_failure", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const RunResult res = runFake({fakeEngine, "h1-zero-results-exit0", outDir.path()}, outDir.path());
            TEST_ASSERT(!res.success, "exit 0 with 0 results must report failure");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "empty staging must be removed");
        }},
        {"offline_S8_tricky_names_clip_f1_and_x_temp_not_lost", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            bool ready = false;
            const RunResult res = runFake(
                {fakeEngine, "h1-tricky-playlist-cancel", outDir.path()}, outDir.path(),
                [&](ProcessRunner &runner, const QString &line) {
                    if (!ready && line.contains(QStringLiteral("FAKE_YTDLP: READY"))) {
                        ready = true;
                        runner.cancel();
                    }
                });
            TEST_ASSERT(ready, "ready never seen");
            TEST_ASSERT(!res.success && res.exitCode == -1, "cancel must emit -1");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("Song.temp.mp4"))),
                        "Song.temp.mp4 lost!");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("clip.f1.mp4"))),
                        "clip.f1.mp4 lost!");
            TEST_ASSERT(!QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("Song.mp4"))),
                        "cancelled Song.mp4 must not exist");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "staging leaked");
        }},
        {"offline_S10_video_sample_then_mp3_sample", [&]() {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "outDir");
            const RunResult r1 = runFake({fakeEngine, "h1-sample-video", outDir.path()}, outDir.path());
            TEST_ASSERT(r1.success && r1.exitCode == 0, "step 1 sample.mp4 failed");
            const QString mp4 = QDir(outDir.path()).filePath(QStringLiteral("sample.mp4"));
            TEST_ASSERT(QFileInfo::exists(mp4), "sample.mp4 missing");
            const QString shaBefore = sha256File(mp4);

            const RunResult r2 = runFake({fakeEngine, "h1-sample-mp3", outDir.path(), "-x", "--audio-format", "mp3"}, outDir.path());
            TEST_ASSERT(r2.success && r2.exitCode == 0, "step 2 sample.mp3 failed");
            TEST_ASSERT(QFileInfo::exists(mp4) && sha256File(mp4) == shaBefore, "sample.mp4 altered or deleted");
            TEST_ASSERT(QFileInfo::exists(QDir(outDir.path()).filePath(QStringLiteral("sample.mp3"))), "sample.mp3 missing");
            TEST_ASSERT(listStagingDirs(outDir.path()).isEmpty(), "staging leaked");
        }},
    };

    int passed = 0;
    int failed = 0;
    for (const Scenario &s : scenarios) {
        std::cout << "[RUN-OFFLINE] " << s.name << std::endl;
        try {
            s.fn();
            std::cout << "[PASS-OFFLINE] " << s.name << std::endl;
            ++passed;
        } catch (const TestFailure &f) {
            std::cerr << "[FAIL-OFFLINE] " << s.name << ": " << f.what() << std::endl;
            ++failed;
        } catch (const std::exception &ex) {
            std::cerr << "[FAIL-OFFLINE] " << s.name << ": exception: " << ex.what() << std::endl;
            ++failed;
        }
    }
    std::cout << "OFFLINE SUITE: " << passed << " passed, " << failed << " failed" << std::endl;
    return failed == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);

    QString realYtDlp;
    QString ffmpegDir;
    QString fakeEngine;

    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QStringLiteral("--real-ytdlp") && i + 1 < argc) {
            realYtDlp = QString::fromLocal8Bit(argv[++i]);
        } else if (arg == QStringLiteral("--ffmpeg-dir") && i + 1 < argc) {
            ffmpegDir = QString::fromLocal8Bit(argv[++i]);
        } else if (fakeEngine.isEmpty() && !arg.startsWith(QLatin1Char('-'))) {
            fakeEngine = arg;
        }
    }

    if (!realYtDlp.isEmpty()) {
        if (!QFileInfo::exists(realYtDlp)) {
            std::cerr << "FAIL: yt-dlp not found: " << realYtDlp.toStdString() << std::endl;
            return 1;
        }
        return runRealEngineSuite(realYtDlp, ffmpegDir);
    }

    if (fakeEngine.isEmpty()) {
        fakeEngine = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("FakeYtDlp.exe"));
    }
    if (!QFileInfo::exists(fakeEngine)) {
        std::cerr << "FAIL: FakeYtDlp.exe not found: " << fakeEngine.toStdString() << std::endl;
        return 1;
    }
    return runOfflineFakeSuite(fakeEngine);
}
