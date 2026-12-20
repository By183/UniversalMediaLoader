// Deterministic offline safety tests for EngineUpdater (Fix 3).
// Runs against a local loopback QTcpServer and isolated QTemporaryDir instances; never touches
// the real network, the installed yt-dlp.exe, ~/.uml_config.json, or Downloads.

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
#include <QUrl>
#include <functional>
#include <iostream>
#include <string>
#include <vector>
#include <windows.h>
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

    void setRoute(const QString &path, int statusCode, const QByteArray &reason, const QByteArray &body) {
        m_routes.insert(path, {statusCode, reason, body});
    }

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

                const HttpRoute route = m_routes.value(path, HttpRoute{404, "Not Found", "Not Found"});
                QByteArray resp;
                resp += "HTTP/1.1 " + QByteArray::number(route.statusCode) + " " + route.reason + "\r\n";
                resp += "Content-Type: application/octet-stream\r\n";
                resp += "Content-Length: " + QByteArray::number(route.body.size()) + "\r\n";
                resp += "Connection: close\r\n\r\n";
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
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), ".bak backup must be deleted on success");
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

    // Simulate release rolling between SHA2-256SUMS (hash of oldExe) and yt-dlp.exe (newExe bytes)
    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.oldExe)));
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

void testVersionTimeoutKillsAndRestoresBackup(const Binaries &bins) {
    QTemporaryDir dir;
    TEST_ASSERT(dir.isValid(), "temp dir");
    const QString target = QDir(dir.path()).filePath(QStringLiteral("yt-dlp.exe"));
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");

    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.hangExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.hangExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    updater.setVerifyTimeoutMs(600);
    const UpdateOutcome out = runUpdater(updater);

    TEST_ASSERT(!out.success, "hanging --version must time out and fail");
    TEST_ASSERT(readTestFile(target) == bins.oldExe, "old yt-dlp.exe must be restored after kill + rollback");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.01.01"), "restored yt-dlp.exe must run");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak")), ".bak must be gone after restore");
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
    const QString staleBak = target + QStringLiteral(".bak");
    TEST_ASSERT(writeTestFile(target, bins.oldExe), "write oldExe");
    TEST_ASSERT(writeTestFile(staleBak, "locked stale backup from running download"), "write staleBak");

    // Lock stale yt-dlp.exe.bak without FILE_SHARE_DELETE, simulating an older running yt-dlp process
    const QString nativeBak = QDir::toNativeSeparators(staleBak);
    HANDLE hBakLock = CreateFileW(
        reinterpret_cast<LPCWSTR>(nativeBak.utf16()),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    TEST_ASSERT(hBakLock != INVALID_HANDLE_VALUE, "failed to lock stale .bak");

    struct HandleGuard {
        HANDLE *h;
        ~HandleGuard() {
            if (*h != INVALID_HANDLE_VALUE) {
                CloseHandle(*h);
                *h = INVALID_HANDLE_VALUE;
            }
        }
    } bakGuard{&hBakLock};

    // Part A: Update succeeds despite locked yt-dlp.exe.bak by using fallback yt-dlp.exe.bak.1
    LocalReleaseServer server;
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.newExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.newExe);

    EngineUpdater updater;
    updater.setTargetDir(dir.path());
    updater.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out1 = runUpdater(updater);

    TEST_ASSERT(out1.success, "locked stale .bak must not block upgrade: " + out1.message.toStdString());
    TEST_ASSERT(readTestFile(target) == bins.newExe, "yt-dlp.exe must be upgraded to newExe");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak.1")), "fallback .bak.1 must be cleaned up on success");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".download")), ".download must not remain");

    // Part B: With stale .bak STILL locked, a broken binary must still roll back via fallback .bak.1
    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.failExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.failExe);

    EngineUpdater updater2;
    updater2.setTargetDir(dir.path());
    updater2.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out2 = runUpdater(updater2);

    TEST_ASSERT(!out2.success, "failing --version must still fail with locked stale .bak");
    TEST_ASSERT(readTestFile(target) == bins.newExe, "rollback via fallback .bak.1 must restore newExe");
    TEST_ASSERT(runVersionStdout(target) == QStringLiteral("2026.12.12"), "rolled-back yt-dlp.exe must run");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak.1")), "fallback .bak.1 must be gone after rollback");

    // Part C: Once the stale .bak lock is released, the next successful update cleans it up too
    CloseHandle(hBakLock);
    hBakLock = INVALID_HANDLE_VALUE;

    server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", buildRealisticSums(sha256Hex(bins.oldExe)));
    server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", bins.oldExe);

    EngineUpdater updater3;
    updater3.setTargetDir(dir.path());
    updater3.setReleaseBaseUrl(server.baseUrl());
    const UpdateOutcome out3 = runUpdater(updater3);

    TEST_ASSERT(out3.success, "subsequent update after unlock must succeed");
    TEST_ASSERT(!QFileInfo::exists(staleBak), "unlocked stale .bak must be cleaned up on next update");
    TEST_ASSERT(!QFileInfo::exists(target + QStringLiteral(".bak.1")), "no .bak.1 leftover");
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);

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
        {"version-timeout-kills-and-restores-backup", testVersionTimeoutKillsAndRestoresBackup},
        {"locked-existing-binary-aborts-before-download", testLockedExistingBinaryAbortsBeforeDownload},
        {"unwritable-dir-aborts-before-download", testUnwritableDirAbortsBeforeDownload},
        {"locked-stale-bak-nonfatal-and-rollback", testLockedStaleBakNonFatalAndRollback},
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
