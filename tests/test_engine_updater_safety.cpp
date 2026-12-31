// Deterministic offline safety tests for EngineUpdater (Fix 3).
// Runs against a local loopback QTcpServer and isolated QTemporaryDir instances; never touches
// the real network, the installed yt-dlp.exe, ~/.uml_config.json, or Downloads.

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QMap>
#include <QPointer>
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
#include <windows.h>
#include "CommandBuilder.h"
#include "EngineUpdater.h"
#include "test_helpers.h"

namespace {

QString resolveFakeEngineBinary(int argc, char *argv[]) {
    if (argc >= 2 && QFileInfo::exists(QString::fromLocal8Bit(argv[1]))) {
        return QString::fromLocal8Bit(argv[1]);
    }
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("FakeEngineBinary.exe"));
}

QByteArray patchEngineBinary(const QByteArray &templateExe, const QByteArray &modeSpec) {
    const QByteArray prefix("UML_FAKE_ENGINE_CFG:");
    const QByteArray uniqueSlot("UML_FAKE_ENGINE_CFG:OK:2026.99.01");
    const int pos = templateExe.indexOf(uniqueSlot);
    TEST_ASSERT(pos >= 0, "unique g_config slot not found in FakeEngineBinary.exe");
    TEST_ASSERT(templateExe.indexOf(uniqueSlot, pos + 1) < 0, "unique g_config slot appeared more than once");
    TEST_ASSERT(pos + 64 <= templateExe.size(), "marker region out of bounds");

    QByteArray replacement = prefix + modeSpec;
    TEST_ASSERT(replacement.size() < 64, "modeSpec exceeds 64-byte marker slot");
    replacement.append(64 - replacement.size(), '\0');

    QByteArray patched = templateExe;
    patched.replace(pos, 64, replacement);
    return patched;
}

QString sha256Hex(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex()).toLower();
}

QByteArray buildRealisticSums(const QString &ytDlpExeHash) {
    const QString text = QStringLiteral(
        "64dc23fcd1838b1c085d20b4e60c63add7d8847f93348f58f28dc91ddf9a07cf  yt-dlp\n"
        "%1  yt-dlp.exe\n"
        "3d672ebda85418e572033f6239c9f93f1c93b0db4f85460a84e62333e3e2a229  yt-dlp_arm64.exe\n"
        "297e4b4e86a1b7fe35c154b1391e99bca7e3025b7dd96afa9fca794389acc863  yt-dlp_x86.exe\n"
    ).arg(ytDlpExeHash);
    return text.toUtf8();
}

QString runVersionStdout(const QString &exePath) {
    QProcess proc;
    proc.start(exePath, {QStringLiteral("--version")});
    TEST_ASSERT(proc.waitForStarted(5000), "failed to start exe for --version check");
    TEST_ASSERT(proc.waitForFinished(5000), "exe --version timed out");
    TEST_ASSERT(proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0,
                "exe --version exited non-zero");
    return QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
}

struct HttpRoute {
    int statusCode = 200;
    QByteArray reason = "OK";
    QByteArray body;
    int truncateAfterBytes = -1;
};

class LocalReleaseServer : public QObject {
public:
    explicit LocalReleaseServer(QObject *parent = nullptr) : QObject(parent) {
        TEST_ASSERT(m_server.listen(QHostAddress::LocalHost, 0), "QTcpServer failed to listen on 127.0.0.1");
        QObject::connect(&m_server, &QTcpServer::newConnection, this, &LocalReleaseServer::onNewConnection);
    }

    QUrl baseUrl() const {
        return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()));
    }

    void setRoute(const QString &path, int statusCode, const QByteArray &reason, const QByteArray &body,
                  int truncateAfterBytes = -1) {
        m_routes.insert(path, {statusCode, reason, body, truncateAfterBytes});
    }

    void setRequestCallback(const QString &path, std::function<void()> cb) {
        m_callbacks.insert(path, std::move(cb));
    }

    void setHoldPath(const QString &path) {
        m_holdPath = path;
        m_heldSocket.clear();
    }

    bool hasHeldSocket() const { return !m_heldSocket.isNull(); }

    int requestCount() const { return m_requestedPaths.size(); }
    const QStringList &requestedPaths() const { return m_requestedPaths; }

private:
    void onNewConnection() {
        while (QTcpSocket *socket = m_server.nextPendingConnection()) {
            auto *reqBuf = new QByteArray();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, reqBuf]() {
                reqBuf->append(socket->readAll());
                const int headerEnd = reqBuf->indexOf("\r\n\r\n");
                if (headerEnd < 0) {
                    return;
                }
                const QByteArray firstLine = reqBuf->left(reqBuf->indexOf("\r\n"));
                const QList<QByteArray> parts = firstLine.split(' ');
                const QString path = (parts.size() >= 2) ? QString::fromLatin1(parts[1]) : QStringLiteral("/");
                m_requestedPaths.append(path);

                if (m_callbacks.contains(path) && m_callbacks[path]) {
                    m_callbacks[path]();
                }

                if (!m_holdPath.isEmpty() && path == m_holdPath) {
                    m_heldSocket = socket;
                    return;
                }

                const HttpRoute route = m_routes.value(path, HttpRoute{404, "Not Found", "Not Found", -1});
                QByteArray resp;
                resp += "HTTP/1.1 " + QByteArray::number(route.statusCode) + " " + route.reason + "\r\n";
                resp += "Content-Type: application/octet-stream\r\n";
                resp += "Content-Length: " + QByteArray::number(route.body.size()) + "\r\n";
                resp += "Connection: close\r\n\r\n";
                if (route.truncateAfterBytes >= 0 && route.truncateAfterBytes < route.body.size()) {
                    resp += route.body.left(route.truncateAfterBytes);
                    socket->write(resp);
                    socket->flush();
                    socket->abort();
                    return;
                }
                resp += route.body;

                socket->write(resp);
                socket->flush();
                socket->disconnectFromHost();
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, [socket, reqBuf]() {
                delete reqBuf;
                socket->deleteLater();
            });
        }
    }

    QTcpServer m_server;
    QMap<QString, HttpRoute> m_routes;
    QMap<QString, std::function<void()>> m_callbacks;
    QString m_holdPath;
    QPointer<QTcpSocket> m_heldSocket;
    QStringList m_requestedPaths;
};

struct UpdateOutcome {
    bool finished = false;
    bool success = false;
    QString message;
};

UpdateOutcome runUpdater(EngineUpdater &updater, int timeoutMs = 15000) {
    UpdateOutcome out;
    QObject::connect(&updater, &EngineUpdater::finished, [&](bool ok, const QString &msg) {
        out = {true, ok, msg};
    });
    updater.startUpdate();
    TEST_ASSERT(waitUntil([&] { return out.finished; }, timeoutMs), "EngineUpdater::finished not emitted");
    TEST_ASSERT(!updater.isUpdating(), "isUpdating() must be false after finished");
    return out;
}

struct AclResetGuard {
    QString dirPath;
    void reset() {
        if (!dirPath.isEmpty()) {
            QProcess::execute(QStringLiteral("icacls.exe"),
                              {QDir::toNativeSeparators(dirPath), QStringLiteral("/reset"), QStringLiteral("/T"), QStringLiteral("/Q")});
            dirPath.clear();
        }
    }
    ~AclResetGuard() { reset(); }
};

struct Binaries {
    QByteArray oldExe;
    QByteArray newExe;
    QByteArray userCustomExe;
    QByteArray failExe;
    QByteArray emptyExe;
    QByteArray hangExe;
};

void testParseSha256SumsFormats(const Binaries &) {
    const QString hashExe = QStringLiteral("4ecf269cf8d492df9a1e5c8b52658a2b531bb18cb7739045229707fa3d8c76b6");
    const QByteArray multi =
        "64dc23fcd1838b1c085d20b4e60c63add7d8847f93348f58f28dc91ddf9a07cf  yt-dlp\r\n"
        "4ECF269CF8D492DF9A1E5C8B52658A2B531BB18CB7739045229707FA3D8C76B6  yt-dlp.exe\r\n"
        "3d672ebda85418e572033f6239c9f93f1c93b0db4f85460a84e62333e3e2a229  yt-dlp_arm64.exe\r\n"
        "297e4b4e86a1b7fe35c154b1391e99bca7e3025b7dd96afa9fca794389acc863  yt-dlp_x86.exe\r\n";
    TEST_ASSERT(EngineUpdater::parseExpectedSha256(multi) == hashExe,
                "must extract exact yt-dlp.exe hash lowercased");

    const QByteArray binaryMode =
        "4ecf269cf8d492df9a1e5c8b52658a2b531bb18cb7739045229707fa3d8c76b6 *yt-dlp.exe\n";
    TEST_ASSERT(EngineUpdater::parseExpectedSha256(binaryMode) == hashExe,
                "must accept sha256sum binary '*' marker");

    const QByteArray missing =
        "64dc23fcd1838b1c085d20b4e60c63add7d8847f93348f58f28dc91ddf9a07cf  yt-dlp\n"
        "297e4b4e86a1b7fe35c154b1391e99bca7e3025b7dd96afa9fca794389acc863  yt-dlp_x86.exe\n";
    TEST_ASSERT(EngineUpdater::parseExpectedSha256(missing).isEmpty(),
                "must not match yt-dlp or yt-dlp_x86.exe as yt-dlp.exe");
}

void testHappyPathUpgradeExisting(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(out.success, "expected upgrade success: " + out.message.toStdString());
    TEST_ASSERT(out.message.contains(QStringLiteral("2026.12.12")), "success message must report new version");
    TEST_ASSERT(readTestFile(target) == bins.newExe, "yt-dlp.exe bytes must equal newExe");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.12.12"), "new yt-dlp.exe --version mismatch");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), ".bak backup must not exist");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".uml-bak")), ".uml-bak backup must be deleted on success");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download temp must not remain");
}

void testHappyPathFreshInstall(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(out.success, "expected fresh install success: " + out.message.toStdString());
    TEST_ASSERT(readTestFile(target) == bins.newExe, "yt-dlp.exe bytes must equal newExe");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), ".bak must not exist");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must not exist");
}

void testSha256MismatchKeepsOld(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    const QString bystander = QDir(dir.path()).filePath(QStringLiteral("unrelated_app_file.dll"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");
    TEST_ASSERT(writeTestFile(bystander, "app dll bytes"), "write bystander");

    // Simulate release rolling between SHA2-256SUMS (hash of userCustomExe) and yt-dlp.exe (newExe bytes)
    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.userCustomExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "SHA-256 mismatch must fail");
    TEST_ASSERT(out.message.contains(QStringLiteral("SHA-256")), "error must mention SHA-256");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "old yt-dlp.exe must remain untouched");
    TEST_ASSERT(readTestFile(bystander) == QByteArray("app dll bytes"), "unrelated app file must remain untouched");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), ".bak must not exist");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must be deleted");
}

void testSha256SumsMissingEntryAbortsBeforeBinary(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK",
                    "64dc23fcd1838b1c085d20b4e60c63add7d8847f93348f58f28dc91ddf9a07cf  yt-dlp\n");
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "missing SHA2-256SUMS entry must fail");
    TEST_ASSERT(!server.requestedPaths().contains(QStringLiteral("/yt-dlp.exe")),
                "must not download yt-dlp.exe when SHA2-256SUMS has no entry for it");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "old yt-dlp.exe must remain untouched");
}

void testSha256SumsHttpErrorKeepsOld(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 404, "Not Found", "missing");

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "404 on SHA2-256SUMS must fail");
    TEST_ASSERT(!server.requestedPaths().contains(QStringLiteral("/yt-dlp.exe")), "must not fetch binary after sums 404");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "old yt-dlp.exe must remain untouched");
}

void testBinaryHttpErrorKeepsOld(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 500, "Internal Server Error", "boom");

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "500 on binary download must fail");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "old yt-dlp.exe must remain untouched");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must be deleted");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), ".bak must not exist");
}

void testVersionExitNonzeroRestoresBackup(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.failExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.failExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "failing --version must fail update");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "old yt-dlp.exe must be restored byte-for-byte");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "restored yt-dlp.exe must still run");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), ".bak must be gone after restore");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must be gone");
}

void testVersionEmptyStdoutRestoresBackup(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.emptyExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.emptyExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "empty --version output must fail update");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "old yt-dlp.exe must be restored byte-for-byte");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), ".bak must be gone after restore");
}

void testCorruptNonPeRestoresBackup(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    const QByteArray corruptBytes("This is definitely not a valid Win32 PE executable image.");
    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(corruptBytes)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", corruptBytes);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "corrupt non-PE binary must fail --version check");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "old yt-dlp.exe must be restored byte-for-byte");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "restored yt-dlp.exe must run");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), ".bak must be gone after restore");
}

void testVersionTimeoutNonBlockingAndKeepsVerified(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    const QString extraBak = target + QStringLiteral(".uml-bak.2");
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");
    TEST_ASSERT(writeTestFile(extraBak, "existing-unlocked-extra-bak"), "write extra .uml-bak.2");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.hangExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.hangExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    updater.setVerifyTimeoutMs(500);

    int heartbeatTicks = 0;
    bool inVerifyPhase = false;
    QObject::connect(&updater, &EngineUpdater::statusEmitted, [&](const QString &status) {
        if (status.contains(QStringLiteral("--version"))) {
            inVerifyPhase = true;
        }
    });
    QTimer heartbeat;
    heartbeat.setInterval(25);
    QObject::connect(&heartbeat, &QTimer::timeout, [&]() {
        if (inVerifyPhase) {
            ++heartbeatTicks;
        }
    });
    heartbeat.start();

    const UpdateOutcome out = runUpdater(updater);
    heartbeat.stop();

    TEST_ASSERT(heartbeatTicks >= 5,
                "GUI event loop was blocked during --version (ticks=" + std::to_string(heartbeatTicks) + ")");
    TEST_ASSERT(out.success,
                "timeout alone on SHA-256-verified binary must NOT trigger deletion or rollback: " + out.message.toStdString());
    TEST_ASSERT(readTestFile(target) == bins.hangExe,
                "SHA-256-verified binary must be kept on --version timeout (not rolled back)");
    TEST_ASSERT(QFileInfo::exists(target + QStringLiteral(".uml-bak")),
                ".uml-bak MUST be kept when verifyTimedOut=true because the new binary never completed --version");
    TEST_ASSERT(readTestFile(target + QStringLiteral(".uml-bak")) == bins.oldExe,
                "kept .uml-bak must contain the previous working oldExe");
    TEST_ASSERT(runVersionStdout(target + QStringLiteral(".uml-bak")) == QStringLiteral("2026.01.01"),
                "kept .uml-bak must still be executable");
    TEST_ASSERT(QFileInfo::exists(extraBak),
                "cleanupUnlockedStaleBackups must NOT be called when verifyTimedOut=true");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must not remain");
    TEST_ASSERT(!QFileInfo::exists(QDir(dir.path()).filePath(QStringLiteral("yt-dlp.verify.exe"))),
                "yt-dlp.verify.exe must not remain");

    // Re-running update when SHA-256 already matches must not delete the kept .uml-bak either
    EngineUpdater updater2;
    updater2.setTargetDir(dir.path());
    updater2.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out2 = runUpdater(updater2);
    TEST_ASSERT(out2.success, "subsequent local SHA-256 skip must succeed");
    TEST_ASSERT(QFileInfo::exists(target + QStringLiteral(".uml-bak")),
                "local SHA-256 skip must preserve .uml-bak kept after verifyTimedOut=true");
}

void testTruncatedYtDlpRepairedViaUpdateEngine(const Binaries &bins) {
    // Part A: mid-PE truncated yt-dlp.exe (no .bak) -> repaired via "update engine"
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir A");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(writeTestFile(target, bins.oldExe.left(1024)), "write mid-PE truncated yt-dlp.exe");

        LocalReleaseServer server;
        server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
        server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

        EngineUpdater updater;
        updater.setTargetDir(dir.path());
        updater.setReleaseBaseUrl(server.baseUrl());
        const UpdateOutcome out = runUpdater(updater);

        TEST_ASSERT(out.success, "mid-PE truncated yt-dlp.exe must be repairable via update engine");
        TEST_ASSERT(readTestFile(target) == bins.newExe, "yt-dlp.exe must be replaced with newExe");
        TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.12.12"), "repaired yt-dlp.exe must run");
    }

    // Part B: overlay-truncated yt-dlp.exe (valid PE headers, wrong SHA-256, no .bak) -> repaired via "update engine"
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir B");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        QByteArray overlayTruncated = bins.oldExe;
        overlayTruncated.append("TRUNCATED_OVERLAY_PAYLOAD");
        TEST_ASSERT(writeTestFile(target, overlayTruncated), "write overlay-truncated yt-dlp.exe");

        LocalReleaseServer server;
        server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
        server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

        EngineUpdater updater;
        updater.setTargetDir(dir.path());
        updater.setReleaseBaseUrl(server.baseUrl());
        const UpdateOutcome out = runUpdater(updater);

        TEST_ASSERT(out.success, "overlay-truncated yt-dlp.exe must be repairable via update engine");
        TEST_ASSERT(readTestFile(target) == bins.newExe, "overlay-truncated yt-dlp.exe must be replaced with newExe");
        TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.12.12"), "repaired yt-dlp.exe must run");
    }

    // Part C: mid-PE truncated yt-dlp.exe WITH valid .bak + offline server -> auto-repaired from .bak
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir C");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(writeTestFile(target, bins.oldExe.left(1024)), "write mid-PE truncated yt-dlp.exe");
        TEST_ASSERT(writeTestFile(target + QStringLiteral(".bak"), bins.oldExe), "write valid .bak");

        LocalReleaseServer server;
        server.setRoute(QStringLiteral("/SHA2-256SUMS"), 500, "Internal Server Error", "offline");

        EngineUpdater updater;
        updater.setTargetDir(dir.path());
        updater.setReleaseBaseUrl(server.baseUrl());
        const UpdateOutcome out = runUpdater(updater);

        TEST_ASSERT(!out.success, "offline 500 must fail update");
        TEST_ASSERT(readTestFile(target) == bins.oldExe,
                    "mid-PE truncated yt-dlp.exe must be auto-recovered from valid .bak");
        TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "recovered yt-dlp.exe must run");
    }
}

void testLocalSha256SkipAlreadyUpToDate(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.newExe), "write newExe");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(out.success, "up-to-date check must succeed: " + out.message.toStdString());
    TEST_ASSERT(server.requestedPaths().contains(QStringLiteral("/SHA2-256SUMS")),
                "must fetch SHA2-256SUMS");
    TEST_ASSERT(!server.requestedPaths().contains(QStringLiteral("/yt-dlp.exe")),
                "must skip downloading /yt-dlp.exe when local SHA-256 already matches");
    TEST_ASSERT(readTestFile(target) == bins.newExe, "yt-dlp.exe must remain intact");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), "no .bak should be left");
}

void testAutoRecoveryFromBakOnStartUpdate(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    const QString bak = target + QStringLiteral(".bak");
    // Simulate crash between renames: yt-dlp.exe is missing while yt-dlp.exe.bak holds the working copy
    TEST_ASSERT(writeTestFile(bak, bins.oldExe), "write working .bak");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 500, "Internal Server Error", "offline");

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "offline 500 must fail update");
    TEST_ASSERT(QFileInfo::exists(target), "yt-dlp.exe must be auto-recovered from .bak");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "recovered yt-dlp.exe must match .bak byte-for-byte");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "recovered yt-dlp.exe must run");
}

void testInterruptedTruncatedDownloadKeepsOld(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe, 2048);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "interrupted/truncated download must fail");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "working yt-dlp.exe must remain untouched");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "working yt-dlp.exe must still run");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must be deleted");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), ".bak must not exist");
}

void testCopyFileWBackupFailureAbortsBeforeMove(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    QStringList readOnlyPaths;
    auto markReadOnly = [&](const QString &p) {
        TEST_ASSERT(writeTestFile(p, "readonly-blocker"), "write blocker");
        const std::wstring wp = QDir::toNativeSeparators(p).toStdWString();
        TEST_ASSERT(SetFileAttributesW(wp.c_str(), FILE_ATTRIBUTE_READONLY) != 0, "set readonly attr");
        readOnlyPaths.append(p);
    };
    struct ReadOnlyResetGuard {
        QStringList *paths;
        ~ReadOnlyResetGuard() {
            for (const QString &p : *paths) {
                const std::wstring wp = QDir::toNativeSeparators(p).toStdWString();
                SetFileAttributesW(wp.c_str(), FILE_ATTRIBUTE_NORMAL);
            }
        }
    } roGuard{&readOnlyPaths};

    markReadOnly(target + QStringLiteral(".uml-bak"));
    for (int i = 1; i <= 64; ++i) {
        markReadOnly(QStringLiteral("%1.uml-bak.%2").arg(target).arg(i));
    }

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "CopyFileW backup failure must abort update before MoveFileExW");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "existing working yt-dlp.exe must remain untouched");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "existing yt-dlp.exe must still run");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must be cleaned up");
    TEST_ASSERT(!QFileInfo::exists(QDir(dir.path()).filePath(QStringLiteral("yt-dlp.verify.exe"))),
                "yt-dlp.verify.exe must be cleaned up");
}

void testCorrupt16BitMzNoPopupPreservesOld(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    // 128-byte MZ header without valid PE signature triggers STATUS_INVALID_IMAGE_WIN_16 popup
    // unless SEM_FAILCRITICALERRORS is set around CreateProcessW.
    QByteArray corruptMz(128, '\0');
    corruptMz[0] = 'M';
    corruptMz[1] = 'Z';
    corruptMz[2] = 'B';
    corruptMz[3] = 'A';
    corruptMz[4] = 'D';

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(corruptMz)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", corruptMz);

    const UINT prevMode = SetErrorMode(0);
    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater, 5000);
    SetErrorMode(prevMode);

    TEST_ASSERT(!out.success, "corrupt 16-bit MZ binary must fail --version without popup");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "old yt-dlp.exe must remain untouched");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "old yt-dlp.exe must still run");
    TEST_ASSERT(!QFileInfo::exists(QDir(dir.path()).filePath(QStringLiteral("yt-dlp.verify.exe"))),
                "yt-dlp.verify.exe must be deleted");
}

void testRecoverFromBakDirectAndFindYtDlp(const Binaries &bins) {
    // Part A: 0-byte truncated yt-dlp.exe, non-PE .bak junk, valid PE .bak.1 -> restores from .bak.1
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir A");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(writeTestFile(target, QByteArray()), "write 0-byte target");
        TEST_ASSERT(writeTestFile(target + QStringLiteral(".bak"), "not-a-pe-file"), "write junk .bak");
        TEST_ASSERT(writeTestFile(target + QStringLiteral(".bak.1"), bins.oldExe), "write valid .bak.1");

        QString recoveredFrom;
        TEST_ASSERT(EngineUpdater::recoverFromBackupIfNeeded(dir.path(), &recoveredFrom),
                    "recoverFromBackupIfNeeded must recover from valid PE .bak.1");
        TEST_ASSERT(recoveredFrom.endsWith(QStringLiteral(".bak.1")), "must select valid PE .bak.1 over junk .bak");
        TEST_ASSERT(readTestFile(target) == bins.oldExe, "recovered yt-dlp.exe must match .bak.1");
        TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "recovered yt-dlp.exe must run");
    }

    // Part B: CommandBuilder::findYtDlpCmd() auto-recovers yt-dlp.exe from .bak in app dir
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir B");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(writeTestFile(target + QStringLiteral(".bak"), bins.oldExe), "write .bak");

        const bool hadAppDir = qEnvironmentVariableIsSet("UML_APP_DIR");
        const QByteArray oldAppDir = qgetenv("UML_APP_DIR");
        qputenv("UML_APP_DIR", QDir::toNativeSeparators(dir.path()).toUtf8());
        struct EnvGuard {
            bool had;
            QByteArray old;
            ~EnvGuard() {
                if (had) qputenv("UML_APP_DIR", old);
                else qunsetenv("UML_APP_DIR");
            }
        } envGuard{hadAppDir, oldAppDir};

        const QString resolved = CommandBuilder::findYtDlpCmd();
        TEST_ASSERT(QDir::fromNativeSeparators(resolved).compare(
                        QDir::fromNativeSeparators(target), Qt::CaseInsensitive) == 0,
                    "findYtDlpCmd must auto-recover and return local yt-dlp.exe");
        TEST_ASSERT(readTestFile(target) == bins.oldExe, "auto-recovered yt-dlp.exe must match .bak");
    }
}

void testRecoveryAndSwapNeverOverwriteNewerUserEngine(const Binaries &bins) {
    // Part A: existing newer yt-dlp.exe + older .bak -> recovery must NEVER overwrite yt-dlp.exe
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir A");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(writeTestFile(target, bins.newExe), "write newer yt-dlp.exe");
        TEST_ASSERT(writeTestFile(target + QStringLiteral(".bak"), bins.oldExe), "write older .bak");

        TEST_ASSERT(!EngineUpdater::recoverFromBackupIfNeeded(dir.path()),
                    "recovery must NOT run when valid yt-dlp.exe already exists");
        TEST_ASSERT(readTestFile(target) == bins.newExe, "newer yt-dlp.exe must remain untouched");
        TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.12.12"), "newer version must be preserved");
    }

    // Part B: user manually replaces yt-dlp.exe while update is downloading -> swap must NOT overwrite it
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir B");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

        LocalReleaseServer server;
        server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
        server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);
        server.setRequestCallback(QStringLiteral("/yt-dlp.exe"), [&]() {
            // Simulate user dropping a newer custom yt-dlp.exe while download is in progress
            writeTestFile(target, bins.userCustomExe);
        });

        EngineUpdater updater;
        updater.setTargetDir(dir.path());
        updater.setReleaseBaseUrl(server.baseUrl());
        const UpdateOutcome out = runUpdater(updater);

        TEST_ASSERT(!out.success, "must abort swap if yt-dlp.exe was modified externally mid-update");
        TEST_ASSERT(readTestFile(target) == bins.userCustomExe, "user-updated yt-dlp.exe must NEVER be overwritten");
        TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.12.31"), "user custom version must run");
        TEST_ASSERT(!QFileInfo::exists(QDir(dir.path()).filePath(QStringLiteral("yt-dlp.verify.exe"))),
                    "yt-dlp.verify.exe must be cleaned up");
    }
}

void testNoReplaceWhileDownloadRunning(const Binaries &bins) {
    // Part A: download already active at startUpdate()
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir A");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

        LocalReleaseServer server;
        server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
        server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

        EngineUpdater updater;
        updater.setTargetDir(dir.path());
        updater.setReleaseBaseUrl(server.baseUrl());
        updater.setDownloadActiveChecker([]() { return true; });
        const UpdateOutcome out = runUpdater(updater);

        TEST_ASSERT(!out.success, "must refuse startUpdate while download is active");
        TEST_ASSERT(server.requestCount() == 0, "must not make HTTP requests while download is active");
        TEST_ASSERT(readTestFile(target) == bins.oldExe, "yt-dlp.exe must remain untouched");
    }

    // Part B: download becomes active mid-update -> swap must abort before touching yt-dlp.exe
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir B");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

        bool downloadActive = false;
        LocalReleaseServer server;
        server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
        server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);
        server.setRequestCallback(QStringLiteral("/yt-dlp.exe"), [&]() {
            downloadActive = true;
        });

        EngineUpdater updater;
        updater.setTargetDir(dir.path());
        updater.setReleaseBaseUrl(server.baseUrl());
        updater.setDownloadActiveChecker([&]() { return downloadActive; });
        const UpdateOutcome out = runUpdater(updater);

        TEST_ASSERT(!out.success, "must refuse to replace yt-dlp.exe if download became active mid-update");
        TEST_ASSERT(readTestFile(target) == bins.oldExe, "yt-dlp.exe must remain untouched");
        TEST_ASSERT(!QFileInfo::exists(QDir(dir.path()).filePath(QStringLiteral("yt-dlp.verify.exe"))),
                    "yt-dlp.verify.exe must be deleted");
    }
}

void testCancelUpdateDuringDownloadAndAsyncVersion(const Binaries &bins) {
    // Part A: cancel while binary download HTTP response is in flight
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir A");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

        LocalReleaseServer server;
        server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
        server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);
        server.setHoldPath(QStringLiteral("/yt-dlp.exe"));

        EngineUpdater updater;
        updater.setTargetDir(dir.path());
        updater.setReleaseBaseUrl(server.baseUrl());

        UpdateOutcome out;
        QObject::connect(&updater, &EngineUpdater::finished, [&](bool ok, const QString &msg) {
            out = {true, ok, msg};
        });
        updater.startUpdate();
        TEST_ASSERT(waitUntil([&] { return server.hasHeldSocket(); }, 5000), "binary download never started");

        QElapsedTimer elapsed;
        elapsed.start();
        updater.cancelUpdate();
        TEST_ASSERT(waitUntil([&] { return out.finished; }, 3000), "cancel during download did not emit finished");
        TEST_ASSERT(elapsed.elapsed() < 1500, "cancel during download blocked too long");
        TEST_ASSERT(!out.success, "cancelled download must report false");
        TEST_ASSERT(!updater.isUpdating(), "isUpdating must be false after cancel");
        TEST_ASSERT(readTestFile(target) == bins.oldExe, "yt-dlp.exe must remain untouched");
        TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must be removed");
    }

    // Part B: cancel while async --version is running (hanging probe)
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir B");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

        LocalReleaseServer server;
        server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.hangExe)));
        server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.hangExe);

        EngineUpdater updater;
        updater.setTargetDir(dir.path());
        updater.setReleaseBaseUrl(server.baseUrl());
        updater.setVerifyTimeoutMs(10000);

        bool enteredVerify = false;
        UpdateOutcome out;
        QObject::connect(&updater, &EngineUpdater::statusEmitted, [&](const QString &status) {
            if (status.contains(QStringLiteral("--version"))) {
                enteredVerify = true;
            }
        });
        QObject::connect(&updater, &EngineUpdater::finished, [&](bool ok, const QString &msg) {
            out = {true, ok, msg};
        });

        updater.startUpdate();
        TEST_ASSERT(waitUntil([&] { return enteredVerify; }, 5000), "updater never entered --version stage");

        QElapsedTimer elapsed;
        elapsed.start();
        updater.cancelUpdate();
        TEST_ASSERT(waitUntil([&] { return out.finished; }, 3000), "cancel during --version did not emit finished");
        TEST_ASSERT(elapsed.elapsed() < 2000, "cancel during --version took too long");
        TEST_ASSERT(!out.success, "cancelled --version must report false");
        TEST_ASSERT(!updater.isUpdating(), "isUpdating must be false after cancel");
        TEST_ASSERT(readTestFile(target) == bins.oldExe, "yt-dlp.exe must remain untouched after cancel");
        TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "old yt-dlp.exe must still run");
        TEST_ASSERT(!QFileInfo::exists(QDir(dir.path()).filePath(QStringLiteral("yt-dlp.verify.exe"))),
                    "yt-dlp.verify.exe must be deleted after cancel");
    }
}

void testSimulatedDiskFullMidDownloadKeepsOld(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    updater.setSimulatedMaxDownloadBytesForTesting(1024);
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "disk full mid-download must fail");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "working yt-dlp.exe must remain untouched");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "working yt-dlp.exe must still run");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must be deleted");
}

void testLockedTargetMidDownloadAbortsBeforeSwap(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    HANDLE hLock = INVALID_HANDLE_VALUE;
    struct HandleGuard {
        HANDLE *h;
        ~HandleGuard() {
            if (*h != INVALID_HANDLE_VALUE) {
                CloseHandle(*h);
                *h = INVALID_HANDLE_VALUE;
            }
        }
    } guard{&hLock};

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);
    server.setRequestCallback(QStringLiteral("/yt-dlp.exe"), [&]() {
        const QString nativeTarget = QDir::toNativeSeparators(target);
        hLock = CreateFileW(
            reinterpret_cast<LPCWSTR>(nativeTarget.utf16()),
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
    });

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(hLock != INVALID_HANDLE_VALUE, "failed to acquire mid-download lock handle");
    TEST_ASSERT(!out.success, "locking target mid-download must abort swap");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "existing yt-dlp.exe must remain untouched");
    TEST_ASSERT(!QFileInfo::exists(QDir(dir.path()).filePath(QStringLiteral("yt-dlp.verify.exe"))),
                "yt-dlp.verify.exe must be cleaned up");
}

void testLockedExistingBinaryAbortsBeforeDownload(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    // Hold target open without FILE_SHARE_DELETE, simulating a running yt-dlp.exe process
    const QString nativeTarget = QDir::toNativeSeparators(target);
    HANDLE hLock = CreateFileW(
        reinterpret_cast<LPCWSTR>(nativeTarget.utf16()),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    TEST_ASSERT(hLock != INVALID_HANDLE_VALUE, "failed to acquire lock handle on yt-dlp.exe");

    struct HandleGuard {
        HANDLE h;
        ~HandleGuard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    } guard{hLock};

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "locked yt-dlp.exe must fail");
    TEST_ASSERT(server.requestCount() == 0, "must fail BEFORE downloading when yt-dlp.exe is locked");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "old yt-dlp.exe must remain untouched");
}

void testUnwritableDirAbortsBeforeDownload(const Binaries &bins) {
    QTemporaryDir rootDir;
    TEST_ASSERT(rootDir.isValid(), "temp root dir");
    const QString protectedDir = QDir(rootDir.path()).filePath(QStringLiteral("protected_program_files"));
    TEST_ASSERT(QDir().mkpath(protectedDir), "mkpath protectedDir");
    const QString target = QDir(protectedDir).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe in protectedDir");

    AclResetGuard aclGuard{protectedDir};
    const int icaclsRc = QProcess::execute(
        QStringLiteral("icacls.exe"),
        {QDir::toNativeSeparators(protectedDir), QStringLiteral("/deny"), QStringLiteral("*S-1-1-0:(OI)(CI)(W)"), QStringLiteral("/Q")});
    TEST_ASSERT(icaclsRc == 0, "icacls /deny failed");

    // Non-vacuous check: prove the OS actually blocks writing into protectedDir
    QFile sanityProbe(QDir(protectedDir).filePath(QStringLiteral("sanity_probe.tmp")));
    TEST_ASSERT(!sanityProbe.open(QIODevice::WriteOnly),
                "icacls /deny did not block file creation in protectedDir");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(protectedDir);
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "unwritable directory must fail");
    TEST_ASSERT(out.message.contains(QStringLiteral("недоступна для записи")),
                "error message must clearly state directory is not writable");
    TEST_ASSERT(server.requestCount() == 0, "must NOT send any HTTP request when directory is not writable");
    aclGuard.reset();
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "existing yt-dlp.exe must remain intact");
}

void testLockedStaleBakNonFatalAndRollback(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    const QString staleBak = target + QStringLiteral(".uml-bak");
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");
    TEST_ASSERT(writeTestFile(staleBak, "locked stale backup from running download"), "write staleBak");

    // Lock stale yt-dlp.exe.uml-bak without FILE_SHARE_DELETE, simulating an older running yt-dlp process
    const QString nativeBak = QDir::toNativeSeparators(staleBak);
    HANDLE hBakLock = CreateFileW(
        reinterpret_cast<LPCWSTR>(nativeBak.utf16()),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    TEST_ASSERT(hBakLock != INVALID_HANDLE_VALUE, "failed to lock stale .uml-bak");

    struct HandleGuard {
        HANDLE *h;
        ~HandleGuard() {
            if (*h != INVALID_HANDLE_VALUE) {
                CloseHandle(*h);
                *h = INVALID_HANDLE_VALUE;
            }
        }
    } bakGuard{&hBakLock};

    // Part A: Update succeeds despite locked yt-dlp.exe.uml-bak by using fallback yt-dlp.exe.uml-bak.1
    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out1 = runUpdater(updater);

    TEST_ASSERT(out1.success, "locked stale .uml-bak must not block upgrade: " + out1.message.toStdString());
    TEST_ASSERT(readTestFile(target) == bins.newExe, "yt-dlp.exe must be upgraded to newExe");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".uml-bak.1")), "fallback .uml-bak.1 must be cleaned up on success");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must not remain");

    // Part B: With stale .uml-bak STILL locked, a broken binary must still roll back via fallback .uml-bak.1
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.failExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.failExe);

    EngineUpdater updater2;
    updater2.setTargetDir(dir.path());
    updater2.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out2 = runUpdater(updater2);

    TEST_ASSERT(!out2.success, "failing --version must still fail with locked stale .uml-bak");
    TEST_ASSERT(readTestFile(target) == bins.newExe, "rollback via fallback .uml-bak.1 must restore newExe");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.12.12"), "rolled-back yt-dlp.exe must run");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".uml-bak.1")), "fallback .uml-bak.1 must be gone after rollback");

    // Part C: Once the stale .uml-bak lock is released, the next successful update cleans it up too
    CloseHandle(hBakLock);
    hBakLock = INVALID_HANDLE_VALUE;

    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.oldExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.oldExe);

    EngineUpdater updater3;
    updater3.setTargetDir(dir.path());
    updater3.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out3 = runUpdater(updater3);

    TEST_ASSERT(out3.success, "subsequent update after unlock must succeed");
    TEST_ASSERT(!QFileInfo::exists(staleBak), "unlocked stale .uml-bak must be cleaned up on next update");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".uml-bak.1")), "no .uml-bak.1 leftover");
}

void testUserOwnedLegacyBakNeverOverwrittenOrDeleted(const Binaries &bins) {
    // Part A: Existing user yt-dlp.exe.bak and yt-dlp.exe.bak.1 must NEVER be overwritten by CopyFileW
    // or deleted by cleanupUnlockedStaleBackups across upgrades and rollbacks.
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir A");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        const QString userBak = target + QStringLiteral(".bak");
        const QString userBak1 = target + QStringLiteral(".bak.1");
        const QByteArray userBakBytes("USER_OWNED_LEGACY_BAK_DO_NOT_OVERWRITE_OR_DELETE");
        const QByteArray userBak1Bytes("USER_OWNED_LEGACY_BAK_1_DO_NOT_OVERWRITE_OR_DELETE");
        const QString userBakSha = sha256Hex(userBakBytes);
        const QString userBak1Sha = sha256Hex(userBak1Bytes);

        TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");
        TEST_ASSERT(writeTestFile(userBak, userBakBytes), "write user .bak");
        TEST_ASSERT(writeTestFile(userBak1, userBak1Bytes), "write user .bak.1");

        LocalReleaseServer server;
        server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
        server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

        EngineUpdater updater1;
        updater1.setTargetDir(dir.path());
        updater1.setReleaseBaseUrl(server.baseUrl());
        const UpdateOutcome out1 = runUpdater(updater1);
        TEST_ASSERT(out1.success, "upgrade 1 must succeed: " + out1.message.toStdString());
        TEST_ASSERT(readTestFile(target) == bins.newExe, "yt-dlp.exe must be upgraded to newExe");
        TEST_ASSERT(QFileInfo::exists(userBak) && sha256Hex(readTestFile(userBak)) == userBakSha,
                    "user yt-dlp.exe.bak was overwritten or deleted during successful upgrade!");
        TEST_ASSERT(QFileInfo::exists(userBak1) && sha256Hex(readTestFile(userBak1)) == userBak1Sha,
                    "user yt-dlp.exe.bak.1 was overwritten or deleted during successful upgrade!");
        TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".uml-bak")),
                    "app-owned .uml-bak must be cleaned up on verified upgrade");

        // Failing --version upgrade must also leave user .bak/.bak.1 completely untouched
        server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.failExe)));
        server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.failExe);

        EngineUpdater updater2;
        updater2.setTargetDir(dir.path());
        updater2.setReleaseBaseUrl(server.baseUrl());
        const UpdateOutcome out2 = runUpdater(updater2);
        TEST_ASSERT(!out2.success, "failing --version upgrade must fail");
        TEST_ASSERT(readTestFile(target) == bins.newExe, "yt-dlp.exe must remain newExe");
        TEST_ASSERT(QFileInfo::exists(userBak) && sha256Hex(readTestFile(userBak)) == userBakSha,
                    "user yt-dlp.exe.bak was modified or deleted on failed upgrade!");
        TEST_ASSERT(QFileInfo::exists(userBak1) && sha256Hex(readTestFile(userBak1)) == userBak1Sha,
                    "user yt-dlp.exe.bak.1 was modified or deleted on failed upgrade!");
    }

    // Part B: Legacy .bak may be READ for auto-recovery when yt-dlp.exe is missing,
    // but must NEVER be deleted or moved away.
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir B");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        const QString legacyBak = target + QStringLiteral(".bak");
        const QString legacySha = sha256Hex(bins.oldExe);
        TEST_ASSERT(writeTestFile(legacyBak, bins.oldExe), "write legacy .bak");

        QString recoveredFrom;
        TEST_ASSERT(EngineUpdater::recoverFromBackupIfNeeded(dir.path(), &recoveredFrom),
                    "legacy .bak must still recover missing yt-dlp.exe");
        TEST_ASSERT(readTestFile(target) == bins.oldExe, "recovered yt-dlp.exe must equal legacy .bak");
        TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "recovered yt-dlp.exe must run");
        TEST_ASSERT(QFileInfo::exists(legacyBak) && sha256Hex(readTestFile(legacyBak)) == legacySha,
                    "legacy yt-dlp.exe.bak must NOT be deleted or modified during recovery!");
    }
}

void testAutoRecoveryRenamesNonEmptyInvalidYtDlpAside(const Binaries &bins) {
    // Part A: Non-empty invalid yt-dlp.exe + valid backup -> renamed aside to unique name (never destroyed!)
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir A");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        const QByteArray invalidPayload("#!/usr/bin/env python3\n# user custom non-PE file that must never be destroyed\n");
        const QString invalidSha = sha256Hex(invalidPayload);
        TEST_ASSERT(writeTestFile(target, invalidPayload), "write non-empty invalid yt-dlp.exe");
        TEST_ASSERT(writeTestFile(target + QStringLiteral(".bak"), bins.oldExe), "write valid legacy .bak");

        QString recoveredFrom;
        TEST_ASSERT(EngineUpdater::recoverFromBackupIfNeeded(dir.path(), &recoveredFrom),
                    "recovery must succeed for non-empty invalid yt-dlp.exe when valid backup exists");
        TEST_ASSERT(readTestFile(target) == bins.oldExe, "yt-dlp.exe must be restored from backup");
        TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "restored yt-dlp.exe must run");

        // Locate renamed-aside copy with exact original SHA-256
        bool foundPreservedCopy = false;
        const QFileInfoList files = QDir(dir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
        for (const QFileInfo &fi : files) {
            if (fi.fileName().compare(QStringLiteral("yt-dlp.exe"), Qt::CaseInsensitive) == 0 ||
                fi.fileName().compare(QStringLiteral("yt-dlp.exe.bak"), Qt::CaseInsensitive) == 0) {
                continue;
            }
            if (sha256Hex(readTestFile(fi.absoluteFilePath())) == invalidSha) {
                foundPreservedCopy = true;
                break;
            }
        }
        TEST_ASSERT(foundPreservedCopy,
                    "non-empty invalid yt-dlp.exe was DESTROYED instead of renamed aside to a unique filename!");
        TEST_ASSERT(QFileInfo::exists(target + QStringLiteral(".bak")),
                    "legacy .bak must remain intact after recovery");
    }

    // Part B: Two sequential recoveries of different non-empty invalid files -> both preserved under unique names
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir B");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        const QByteArray payload1 = bins.oldExe.left(768);
        const QByteArray payload2("SECOND_DISTINCT_INVALID_YTDLP_PAYLOAD_BYTES");
        const QString sha1 = sha256Hex(payload1);
        const QString sha2 = sha256Hex(payload2);

        TEST_ASSERT(writeTestFile(target + QStringLiteral(".bak"), bins.oldExe), "write legacy .bak");

        TEST_ASSERT(writeTestFile(target, payload1), "write invalid payload 1");
        TEST_ASSERT(EngineUpdater::recoverFromBackupIfNeeded(dir.path()), "first recovery must succeed");
        TEST_ASSERT(readTestFile(target) == bins.oldExe, "first recovery restored yt-dlp.exe");

        TEST_ASSERT(writeTestFile(target, payload2), "write invalid payload 2");
        TEST_ASSERT(EngineUpdater::recoverFromBackupIfNeeded(dir.path()), "second recovery must succeed");
        TEST_ASSERT(readTestFile(target) == bins.oldExe, "second recovery restored yt-dlp.exe");

        bool found1 = false;
        bool found2 = false;
        const QFileInfoList files = QDir(dir.path()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
        for (const QFileInfo &fi : files) {
            if (fi.fileName().compare(QStringLiteral("yt-dlp.exe"), Qt::CaseInsensitive) == 0 ||
                fi.fileName().compare(QStringLiteral("yt-dlp.exe.bak"), Qt::CaseInsensitive) == 0) {
                continue;
            }
            const QString h = sha256Hex(readTestFile(fi.absoluteFilePath()));
            if (h == sha1) found1 = true;
            if (h == sha2) found2 = true;
        }
        TEST_ASSERT(found1 && found2,
                    "sequential auto-recoveries must preserve BOTH non-empty invalid files under unique names!");
    }

    // Part C: Locked non-empty invalid yt-dlp.exe cannot be renamed aside -> recovery must abort, never destroy it
    {
        QTemporaryDir dir;
        TEST_ASSERT(dir.isValid(), "temp dir C");
        const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
        const QByteArray lockedInvalid("LOCKED_NON_EMPTY_INVALID_FILE");
        TEST_ASSERT(writeTestFile(target, lockedInvalid), "write locked invalid yt-dlp.exe");
        TEST_ASSERT(writeTestFile(target + QStringLiteral(".bak"), bins.oldExe), "write valid .bak");

        const QString nativeTarget = QDir::toNativeSeparators(target);
        HANDLE hLock = CreateFileW(
            reinterpret_cast<LPCWSTR>(nativeTarget.utf16()),
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        TEST_ASSERT(hLock != INVALID_HANDLE_VALUE, "lock invalid yt-dlp.exe");
        struct Guard { HANDLE h; ~Guard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } g{hLock};

        TEST_ASSERT(!EngineUpdater::recoverFromBackupIfNeeded(dir.path()),
                    "recovery must abort if non-empty invalid yt-dlp.exe cannot be renamed aside");
        TEST_ASSERT(readTestFile(target) == lockedInvalid,
                    "locked non-empty invalid yt-dlp.exe must remain untouched");
    }
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);

    QTemporaryDir envSandbox;
    if (!envSandbox.isValid()) {
        std::cerr << "FAIL: could not create isolated env sandbox" << std::endl;
        return 1;
    }
    const QString toolsDir = QDir(envSandbox.path()).filePath(QStringLiteral("tools"));
    const QString roamingDir = QDir(envSandbox.path()).filePath(QStringLiteral("appdata_roaming"));
    const QString localDir = QDir(envSandbox.path()).filePath(QStringLiteral("appdata_local"));
    QDir().mkpath(toolsDir);
    QDir().mkpath(roamingDir);
    QDir().mkpath(localDir);
    qputenv("UML_TOOLS_DIR", QDir::toNativeSeparators(toolsDir).toUtf8());
    qputenv("UML_CONFIG_PATH", QDir::toNativeSeparators(QDir(envSandbox.path()).filePath(QStringLiteral("uml_config.json"))).toUtf8());
    qputenv("APPDATA", QDir::toNativeSeparators(roamingDir).toUtf8());
    qputenv("LOCALAPPDATA", QDir::toNativeSeparators(localDir).toUtf8());

    const QString templatePath = resolveFakeEngineBinary(argc, argv);
    if (!QFileInfo::exists(templatePath)) {
        std::cerr << "FAIL: FakeEngineBinary.exe not found: " << templatePath.toStdString() << std::endl;
        return 1;
    }

    const QByteArray templateExe = readTestFile(templatePath);
    if (templateExe.isEmpty()) {
        std::cerr << "FAIL: could not read FakeEngineBinary.exe" << std::endl;
        return 1;
    }

    Binaries bins;
    try {
        bins.oldExe = patchEngineBinary(templateExe, "OK:2026.01.01");
        bins.newExe = patchEngineBinary(templateExe, "OK:2026.12.12");
        bins.userCustomExe = patchEngineBinary(templateExe, "OK:2026.12.31");
        bins.failExe = patchEngineBinary(templateExe, "FAIL");
        bins.emptyExe = patchEngineBinary(templateExe, "EMPTY");
        bins.hangExe = patchEngineBinary(templateExe, "HANG");
    } catch (const std::exception &ex) {
        std::cerr << "FAIL: preparing test binaries: " << ex.what() << std::endl;
        return 1;
    }

    struct Scenario {
        const char *name;
        std::function<void(const Binaries &)> fn;
    };

    const std::vector<Scenario> scenarios = {
        {"parse-sha256sums-formats", testParseSha256SumsFormats},
        {"happy-path-upgrade-existing", testHappyPathUpgradeExisting},
        {"happy-path-fresh-install", testHappyPathFreshInstall},
        {"sha256-mismatch-keeps-old", testSha256MismatchKeepsOld},
        {"sha256sums-missing-entry-aborts-before-binary", testSha256SumsMissingEntryAbortsBeforeBinary},
        {"sha256sums-http-error-keeps-old", testSha256SumsHttpErrorKeepsOld},
        {"binary-http-error-keeps-old", testBinaryHttpErrorKeepsOld},
        {"version-exit-nonzero-restores-backup", testVersionExitNonzeroRestoresBackup},
        {"version-empty-stdout-restores-backup", testVersionEmptyStdoutRestoresBackup},
        {"corrupt-non-pe-restores-backup", testCorruptNonPeRestoresBackup},
        {"version-timeout-nonblocking-and-keeps-verified", testVersionTimeoutNonBlockingAndKeepsVerified},
        {"truncated-ytdlp-repaired-via-update-engine", testTruncatedYtDlpRepairedViaUpdateEngine},
        {"local-sha256-skip-already-up-to-date", testLocalSha256SkipAlreadyUpToDate},
        {"auto-recovery-from-bak-on-start-update", testAutoRecoveryFromBakOnStartUpdate},
        {"interrupted-truncated-download-keeps-old", testInterruptedTruncatedDownloadKeepsOld},
        {"copyfilew-backup-failure-aborts-before-move", testCopyFileWBackupFailureAbortsBeforeMove},
        {"corrupt-16bit-mz-no-popup-preserves-old", testCorrupt16BitMzNoPopupPreservesOld},
        {"recover-from-bak-direct-and-find-ytdlp", testRecoverFromBakDirectAndFindYtDlp},
        {"recovery-and-swap-never-overwrite-newer-user-engine", testRecoveryAndSwapNeverOverwriteNewerUserEngine},
        {"no-replace-while-download-running", testNoReplaceWhileDownloadRunning},
        {"cancel-update-during-download-and-async-version", testCancelUpdateDuringDownloadAndAsyncVersion},
        {"simulated-disk-full-mid-download-keeps-old", testSimulatedDiskFullMidDownloadKeepsOld},
        {"locked-target-mid-download-aborts-before-swap", testLockedTargetMidDownloadAbortsBeforeSwap},
        {"locked-existing-binary-aborts-before-download", testLockedExistingBinaryAbortsBeforeDownload},
        {"unwritable-dir-aborts-before-download", testUnwritableDirAbortsBeforeDownload},
        {"locked-stale-bak-nonfatal-and-rollback", testLockedStaleBakNonFatalAndRollback},
        {"h4-user-owned-legacy-bak-never-overwritten-or-deleted", testUserOwnedLegacyBakNeverOverwrittenOrDeleted},
        {"h4-auto-recovery-renames-non-empty-invalid-ytdlp-aside", testAutoRecoveryRenamesNonEmptyInvalidYtDlpAside},
    };

    int passed = 0;
    int failed = 0;
    for (const Scenario &s : scenarios) {
        std::cout << "[RUN] " << s.name << std::endl;
        try {
            s.fn(bins);
            std::cout << "[PASS] " << s.name << std::endl;
            ++passed;
        } catch (const TestFailure &failure) {
            std::cerr << "[FAIL] " << s.name << ": " << failure.what() << std::endl;
            ++failed;
        } catch (const std::exception &ex) {
            std::cerr << "[FAIL] " << s.name << ": unexpected exception: " << ex.what() << std::endl;
            ++failed;
        }
    }

    std::cout << passed << " passed, " << failed << " failed" << std::endl;
    return failed == 0 ? 0 : 1;
}
