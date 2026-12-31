// Offscreen Qt UI guard tests for MainWindow / MainPanel / SidebarWidget.
// Verifies with QT_QPA_PLATFORM=offscreen that:
//  - "Обновить движок" is disabled while a download is running, paused, or cancelling;
//  - Download / MP3 / Preview and "Обновить движок" are disabled while EngineUpdater is updating;
//  - All buttons re-enable in every exit path (normal finish, error exit, cancel while paused,
//    async updater error, sync updater precheck failure, and full valid update).
// Uses UML_CONFIG_PATH and QTemporaryDir exclusively; never touches ~/.uml_config.json,
// Downloads, the repo's yt-dlp.exe, or the external network.

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QLibraryInfo>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrl>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <windows.h>
#include "CommandBuilder.h"
#include "EngineUpdater.h"
#include "MainPanel.h"
#include "MainWindow.h"
#include "ProcessRunner.h"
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
        const char *url = argv[argc - 1];
        std::printf("[download]   5.0%% of 10.00MiB at 1.00MiB/s ETA 00:09\n");
        std::fflush(stdout);

        const char *gatePath = std::getenv("UML_TEST_GATE_FILE");
        auto waitForGate = [&]() {
            for (int i = 0; i < 1000; ++i) {
                if (gatePath && gatePath[0] != '\0' && GetFileAttributesA(gatePath) != INVALID_FILE_ATTRIBUTES) {
                    return;
                }
                Sleep(10);
            }
        };

        if (std::strstr(url, "/ok") != nullptr) {
            waitForGate();
            // Produce one finished file in -P and report it to --print-to-file so ProcessRunner
            // sees a genuine completed result (exit 0 with 0 results is treated as failure).
            std::string stageDir;
            std::string doneFile;
            for (int i = 1; i < argc; ++i) {
                if (std::strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
                    stageDir = argv[++i];
                } else if (std::strcmp(argv[i], "--print-to-file") == 0 && i + 2 < argc) {
                    ++i;
                    doneFile = argv[++i];
                }
            }
            if (!stageDir.empty() && !doneFile.empty()) {
                const std::string outFile = stageDir + "\\ok_dummy.mp4";
                if (FILE *fp = std::fopen(outFile.c_str(), "wb")) {
                    std::fwrite("ok", 1, 2, fp);
                    std::fclose(fp);
                }
                if (FILE *df = std::fopen(doneFile.c_str(), "ab")) {
                    std::fprintf(df, "%s\n", outFile.c_str());
                    std::fclose(df);
                }
            }
            return 0;
        }
        if (std::strstr(url, "/fail") != nullptr) {
            waitForGate();
            return 1;
        }
        if (std::strstr(url, "/hang") != nullptr) {
            for (;;) {
                Sleep(60000);
            }
        }
        return 2;
    }
    return -1;
}

QString sha256Hex(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex()).toLower();
}

class GatedHttpServer : public QObject {
public:
    explicit GatedHttpServer(QObject *parent = nullptr) : QObject(parent) {
        TEST_ASSERT(m_server.listen(QHostAddress::LocalHost, 0), "QTcpServer failed to listen");
        QObject::connect(&m_server, &QTcpServer::newConnection, this, &GatedHttpServer::onNewConnection);
    }

    QUrl baseUrl() const {
        return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()));
    }

    void setHoldFirstResponse(bool hold) { m_holdFirst = hold; }

    void setRoute(const QString &path, int statusCode, const QByteArray &reason, const QByteArray &body) {
        m_routes.insert(path, {statusCode, reason, body});
    }

    bool hasHeldSocket() const { return !m_heldSocket.isNull(); }

    void releaseHeldResponse() {
        if (!m_heldSocket.isNull()) {
            sendResponse(m_heldSocket, m_heldPath);
            m_heldSocket.clear();
            m_heldPath.clear();
        }
    }

private:
    struct Route {
        int status = 404;
        QByteArray reason = "Not Found";
        QByteArray body = "Not Found";
    };

    void sendResponse(QTcpSocket *socket, const QString &path) {
        const Route r = m_routes.value(path, Route{});
        QByteArray resp;
        resp += "HTTP/1.1 " + QByteArray::number(r.status) + " " + r.reason + "\r\n";
        resp += "Content-Type: application/octet-stream\r\n";
        resp += "Content-Length: " + QByteArray::number(r.body.size()) + "\r\n";
        resp += "Connection: close\r\n\r\n";
        resp += r.body;
        socket->write(resp);
        socket->flush();
        socket->disconnectFromHost();
    }

    void onNewConnection() {
        while (QTcpSocket *socket = m_server.nextPendingConnection()) {
            auto *reqBuf = new QByteArray();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, reqBuf]() {
                reqBuf->append(socket->readAll());
                if (reqBuf->indexOf("\r\n\r\n") < 0) {
                    return;
                }
                const QByteArray firstLine = reqBuf->left(reqBuf->indexOf("\r\n"));
                const QList<QByteArray> parts = firstLine.split(' ');
                const QString path = (parts.size() >= 2) ? QString::fromLatin1(parts[1]) : QStringLiteral("/");
                if (m_holdFirst) {
                    m_holdFirst = false;
                    m_heldSocket = socket;
                    m_heldPath = path;
                    return;
                }
                sendResponse(socket, path);
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, [socket, reqBuf]() {
                delete reqBuf;
                socket->deleteLater();
            });
        }
    }

    QTcpServer m_server;
    QMap<QString, Route> m_routes;
    bool m_holdFirst = false;
    QPointer<QTcpSocket> m_heldSocket;
    QString m_heldPath;
};

void assertAllIdleEnabled(SidebarWidget *sidebar, MainPanel *panel, const std::string &ctx) {
    TEST_ASSERT(sidebar->updateEngineButton()->isEnabled(), ctx + ": update button must be enabled");
    TEST_ASSERT(panel->downloadButton()->isEnabled(), ctx + ": download button must be enabled");
    TEST_ASSERT(panel->audioOnlyButton()->isEnabled(), ctx + ": MP3 button must be enabled");
    TEST_ASSERT(panel->thumbnailButton()->isEnabled(), ctx + ": preview button must be enabled");
    TEST_ASSERT(!panel->pauseButton()->isEnabled(), ctx + ": pause button must be disabled");
    TEST_ASSERT(!panel->cancelButton()->isEnabled(), ctx + ": cancel button must be disabled");
}

void assertDownloadActiveDisabled(SidebarWidget *sidebar, MainPanel *panel, const std::string &ctx) {
    TEST_ASSERT(!sidebar->updateEngineButton()->isEnabled(), ctx + ": update button must be disabled while downloading");
    TEST_ASSERT(!panel->downloadButton()->isEnabled(), ctx + ": download button must be disabled");
    TEST_ASSERT(!panel->audioOnlyButton()->isEnabled(), ctx + ": MP3 button must be disabled");
    TEST_ASSERT(!panel->thumbnailButton()->isEnabled(), ctx + ": preview button must be disabled");
    TEST_ASSERT(panel->pauseButton()->isEnabled(), ctx + ": pause button must be enabled");
    TEST_ASSERT(panel->cancelButton()->isEnabled(), ctx + ": cancel button must be enabled");
}

void assertUpdatingDisabled(SidebarWidget *sidebar, MainPanel *panel, const std::string &ctx) {
    TEST_ASSERT(!sidebar->updateEngineButton()->isEnabled(), ctx + ": update button must be disabled while updating");
    TEST_ASSERT(!panel->downloadButton()->isEnabled(), ctx + ": download button must be disabled while updating");
    TEST_ASSERT(!panel->audioOnlyButton()->isEnabled(), ctx + ": MP3 button must be disabled while updating");
    TEST_ASSERT(!panel->thumbnailButton()->isEnabled(), ctx + ": preview button must be disabled while updating");
    TEST_ASSERT(!panel->pauseButton()->isEnabled(), ctx + ": pause button must stay disabled while updating");
    TEST_ASSERT(!panel->cancelButton()->isEnabled(), ctx + ": cancel button must stay disabled while updating");
}

} // namespace

int main(int argc, char *argv[]) {
    const int fakeRc = maybeRunFakeYtDlpMode(argc, argv);
    if (fakeRc >= 0) {
        return fakeRc;
    }

    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }

    QApplication app(argc, argv);

    try {
        QTemporaryDir sandbox;
        TEST_ASSERT(sandbox.isValid(), "failed to create sandbox temp dir");

        const QString tempConfig = QDir(sandbox.path()).filePath(QStringLiteral("uml_test_config.json"));
        qputenv("UML_CONFIG_PATH", tempConfig.toUtf8());

        const QString binDir = QDir(sandbox.path()).filePath(QStringLiteral("bin"));
        const QString downloadsDir = QDir(sandbox.path()).filePath(QStringLiteral("downloads"));
        const QString updaterDir = QDir(sandbox.path()).filePath(QStringLiteral("updater_target"));
        TEST_ASSERT(QDir().mkpath(binDir) && QDir().mkpath(downloadsDir) && QDir().mkpath(updaterDir),
                    "failed to create sandbox subdirs");

        const QString selfPath = QCoreApplication::applicationFilePath();
        const QString fakeYtDlpPath = QDir(binDir).filePath(QStringLiteral("yt-dlp.exe"));
        TEST_ASSERT(QFile::copy(selfPath, fakeYtDlpPath), "failed to stage fake yt-dlp.exe");

        // Ensure QStandardPaths::findExecutable("yt-dlp") finds our sandbox copy first and Qt DLLs stay on PATH
        const QString qtBinDir = QLibraryInfo::path(QLibraryInfo::BinariesPath);
        const QByteArray oldPath = qgetenv("PATH");
        const QString newPath = QDir::toNativeSeparators(binDir) + QLatin1Char(';')
                                + QDir::toNativeSeparators(qtBinDir) + QLatin1Char(';')
                                + QString::fromLocal8Bit(oldPath);
        qputenv("PATH", newPath.toLocal8Bit());

        const QString resolvedYt = QDir::fromNativeSeparators(CommandBuilder::findYtDlpCmd());
        TEST_ASSERT(resolvedYt.compare(QDir::fromNativeSeparators(fakeYtDlpPath), Qt::CaseInsensitive) == 0,
                    "CommandBuilder did not resolve sandbox fake yt-dlp.exe: " + resolvedYt.toStdString());

        MainWindow window;
        window.show();
        QCoreApplication::processEvents();

        SidebarWidget *sidebar = window.findChild<SidebarWidget*>();
        MainPanel *panel = window.findChild<MainPanel*>();
        ProcessRunner *runner = window.findChild<ProcessRunner*>();
        EngineUpdater *updater = window.findChild<EngineUpdater*>();
        TEST_ASSERT(sidebar && panel && runner && updater, "failed to locate MainWindow children");

        sidebar->setSavePath(downloadsDir);
        updater->setTargetDir(updaterDir);

        // Scenario 1: initial idle state
        std::cout << "[RUN] initial-idle-state" << std::endl;
        assertAllIdleEnabled(sidebar, panel, "initial-idle");
        std::cout << "[PASS] initial-idle-state" << std::endl;

        // Scenario 2: download running -> normal finish (exit 0)
        std::cout << "[RUN] download-normal-finish" << std::endl;
        {
            const QString gate = QDir(sandbox.path()).filePath(QStringLiteral("gate_ok"));
            qputenv("UML_TEST_GATE_FILE", QDir::toNativeSeparators(gate).toLocal8Bit());
            bool finishedSeen = false;
            bool finishOk = false;
            auto conn = QObject::connect(runner, &ProcessRunner::finished, [&](bool ok, int) {
                finishedSeen = true;
                finishOk = ok;
            });

            panel->setUrlText(QStringLiteral("https://example.test/ok"));
            panel->downloadButton()->click();
            TEST_ASSERT(waitUntil([&] { return runner->isRunning(); }), "ok download never started");
            assertDownloadActiveDisabled(sidebar, panel, "download-ok-running");

            TEST_ASSERT(writeTestFile(gate, "go"), "write gate_ok");
            TEST_ASSERT(waitUntil([&] { return finishedSeen; }), "ok download never finished");
            QObject::disconnect(conn);
            TEST_ASSERT(finishOk, "expected exit 0 success");
            assertAllIdleEnabled(sidebar, panel, "download-ok-finished");
        }
        std::cout << "[PASS] download-normal-finish" << std::endl;

        // Scenario 3: download running -> error exit (exit 1)
        std::cout << "[RUN] download-error-exit" << std::endl;
        {
            const QString gate = QDir(sandbox.path()).filePath(QStringLiteral("gate_fail"));
            qputenv("UML_TEST_GATE_FILE", QDir::toNativeSeparators(gate).toLocal8Bit());
            bool finishedSeen = false;
            bool finishOk = true;
            auto conn = QObject::connect(runner, &ProcessRunner::finished, [&](bool ok, int) {
                finishedSeen = true;
                finishOk = ok;
            });

            panel->setUrlText(QStringLiteral("https://example.test/fail"));
            panel->audioOnlyButton()->click();
            TEST_ASSERT(waitUntil([&] { return runner->isRunning(); }), "fail download never started");
            assertDownloadActiveDisabled(sidebar, panel, "download-fail-running");

            TEST_ASSERT(writeTestFile(gate, "go"), "write gate_fail");
            TEST_ASSERT(waitUntil([&] { return finishedSeen; }), "fail download never finished");
            QObject::disconnect(conn);
            TEST_ASSERT(!finishOk, "expected error exit");
            assertAllIdleEnabled(sidebar, panel, "download-fail-finished");
        }
        std::cout << "[PASS] download-error-exit" << std::endl;

        // Scenario 4: download running -> paused -> cancel while paused
        std::cout << "[RUN] download-pause-and-cancel-while-paused" << std::endl;
        {
            bool sawOutput = false;
            bool finishedSeen = false;
            int finishCode = 0;
            auto connLog = QObject::connect(runner, &ProcessRunner::logOutputEmitted, [&](const QString &) {
                sawOutput = true;
            });
            auto connFin = QObject::connect(runner, &ProcessRunner::finished, [&](bool, int code) {
                finishedSeen = true;
                finishCode = code;
            });

            panel->setUrlText(QStringLiteral("https://example.test/hang"));
            panel->downloadButton()->click();
            TEST_ASSERT(waitUntil([&] { return runner->isRunning() && sawOutput; }), "hang download never started");
            assertDownloadActiveDisabled(sidebar, panel, "hang-running");

            panel->pauseButton()->click();
            QCoreApplication::processEvents();
            TEST_ASSERT(runner->isPaused(), "runner must be paused");
            assertDownloadActiveDisabled(sidebar, panel, "hang-paused");

            panel->cancelButton()->click();
            TEST_ASSERT(waitUntil([&] { return finishedSeen; }), "cancel while paused did not emit finished");
            QObject::disconnect(connLog);
            QObject::disconnect(connFin);
            TEST_ASSERT(finishCode == -1, "cancel must emit exitCode -1");
            TEST_ASSERT(!runner->isRunning() && !runner->isPaused(), "runner must be idle after cancel");
            assertAllIdleEnabled(sidebar, panel, "hang-after-cancel");
        }
        std::cout << "[PASS] download-pause-and-cancel-while-paused" << std::endl;

        // Scenario 5: EngineUpdater updating (in-flight HTTP error, sync precheck error, and full valid upgrade)
        std::cout << "[RUN] updater-disables-downloads-and-reenables-all-paths" << std::endl;
        {
            GatedHttpServer server;
            updater->setReleaseBaseUrl(server.baseUrl());

            // 5a. In-flight HTTP 404 error
            server.setRoute(QStringLiteral("/SHA2-256SUMS"), 404, "Not Found", "missing");
            server.setHoldFirstResponse(true);
            bool updFinished = false;
            bool updOk = true;
            auto connUpd = QObject::connect(updater, &EngineUpdater::finished, [&](bool ok, const QString &) {
                updFinished = true;
                updOk = ok;
            });

            sidebar->updateEngineButton()->click();
            TEST_ASSERT(waitUntil([&] { return server.hasHeldSocket(); }), "updater never sent HTTP request");
            TEST_ASSERT(updater->isUpdating(), "updater must be in updating state");
            assertUpdatingDisabled(sidebar, panel, "updater-in-flight-404");

            server.releaseHeldResponse();
            TEST_ASSERT(waitUntil([&] { return updFinished; }), "updater 404 never finished");
            TEST_ASSERT(!updOk, "expected 404 update failure");
            assertAllIdleEnabled(sidebar, panel, "updater-after-404");

            // 5b. Synchronous pre-check failure (non-existent target dir)
            updFinished = false;
            updOk = true;
            updater->setTargetDir(QDir(sandbox.path()).filePath(QStringLiteral("does_not_exist")));
            sidebar->updateEngineButton()->click();
            TEST_ASSERT(waitUntil([&] { return updFinished; }), "sync precheck failure did not emit finished");
            TEST_ASSERT(!updOk, "expected unwritable-dir failure");
            assertAllIdleEnabled(sidebar, panel, "updater-after-sync-precheck-fail");

            // 5c. Full valid upgrade (self binary responds to --version with 2026.99.01)
            updFinished = false;
            updOk = false;
            updater->setTargetDir(updaterDir);
            const QByteArray selfBytes = readTestFile(selfPath);
            TEST_ASSERT(!selfBytes.isEmpty(), "failed to read self exe bytes");
            const QByteArray sums = (sha256Hex(selfBytes) + QStringLiteral("  yt-dlp.exe\n")).toUtf8();
            server.setRoute(QStringLiteral("/SHA2-256SUMS"), 200, "OK", sums);
            server.setRoute(QStringLiteral("/yt-dlp.exe"), 200, "OK", selfBytes);
            server.setHoldFirstResponse(true);

            sidebar->updateEngineButton()->click();
            TEST_ASSERT(waitUntil([&] { return server.hasHeldSocket(); }), "valid upgrade never sent HTTP request");
            assertUpdatingDisabled(sidebar, panel, "updater-in-flight-valid");

            server.releaseHeldResponse();
            TEST_ASSERT(waitUntil([&] { return updFinished; }, 15000), "valid upgrade never finished");
            QObject::disconnect(connUpd);
            TEST_ASSERT(updOk, "expected valid upgrade success");
            assertAllIdleEnabled(sidebar, panel, "updater-after-valid-upgrade");
            TEST_ASSERT(sidebar->updateEngineButton()->text().contains(QStringLiteral("Обновить движок")),
                        "update button text must reset after upgrade");
        }
        std::cout << "[PASS] updater-disables-downloads-and-reenables-all-paths" << std::endl;

        std::cout << "5 passed, 0 failed" << std::endl;
        return 0;
    } catch (const TestFailure &failure) {
        std::cerr << "FAIL: " << failure.what() << std::endl;
        return 1;
    } catch (const std::exception &ex) {
        std::cerr << "FAIL: unexpected exception: " << ex.what() << std::endl;
        return 1;
    }
}
