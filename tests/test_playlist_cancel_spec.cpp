#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTimer>
#include <iostream>
#include "MainWindow.h"
#include "test_helpers.h"

int main(int argc, char *argv[]) {
    // Isolate config and tools paths before QApplication / MainWindow initialization
    QTemporaryDir envSandbox;
    if (!envSandbox.isValid()) {
        std::cerr << "FAIL: could not create isolated env sandbox" << std::endl;
        return 1;
    }
    const QString cfgPath = QDir(envSandbox.path()).filePath(QStringLiteral("uml_config.json"));
    const QString toolsDir = QDir(envSandbox.path()).filePath(QStringLiteral("tools"));
    QDir().mkpath(toolsDir);
    qputenv("UML_CONFIG_PATH", QFile::encodeName(cfgPath));
    qputenv("UML_TOOLS_DIR", QFile::encodeName(toolsDir));

    QApplication app(argc, argv);

    try {
        QTemporaryDir playlistOutDir;
        QTemporaryDir singleOutDir;
        TEST_ASSERT(playlistOutDir.isValid() && singleOutDir.isValid(),
                    "failed to create temporary output directories");

        MainWindow window;
        window.show();

        SidebarWidget *sidebar = window.findChild<SidebarWidget *>();
        MainPanel *mainPanel = window.findChild<MainPanel *>();
        ProcessRunner *runner = window.findChild<ProcessRunner *>();
        TEST_ASSERT(sidebar && mainPanel && runner,
                    "failed to locate SidebarWidget, MainPanel, or ProcessRunner");

        // TEST 1: Playlist cancel preserves completed items and leaves no partial files
        std::cout << "[RUN] playlist-cancel-preserves-completed-items" << std::endl;
        sidebar->setSavePath(playlistOutDir.path());
        mainPanel->setUrlText(QStringLiteral("https://www.youtube.com/playlist?list=PLMC9KNkIncKtPzgY-5rmhvj7fax8fdxoj"));

        int currentItemIndex = 0;
        bool cancelTriggered = false;
        bool finishedSeen = false;
        auto connLog = QObject::connect(runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
            if (line.contains(QStringLiteral("Downloading video")) ||
                line.contains(QStringLiteral("Downloading item")) ||
                line.contains(QStringLiteral("Downloading file"))) {
                static const QRegularExpression rxPlayItem(
                    QStringLiteral(R"(\[download\]\s+Downloading\s+(?:video|item|file)\s+(\d+)\s+of\s+(\d+))"),
                    QRegularExpression::CaseInsensitiveOption);
                const QRegularExpressionMatch m = rxPlayItem.match(line);
                if (m.hasMatch()) {
                    currentItemIndex = m.captured(1).toInt();
                }
            }
        });
        auto connFin = QObject::connect(runner, &ProcessRunner::finished, [&](bool, int) {
            finishedSeen = true;
        });

        window.onStartDownload(DownloadMode::Video);
        TEST_ASSERT(waitUntil([&]() { return currentItemIndex >= 2; }, 120000),
                    "playlist download did not reach item 2 within 120s");

        // Allow brief partial writing on item 2 before cancelling
        {
            QEventLoop pauseLoop;
            QTimer::singleShot(2000, &pauseLoop, &QEventLoop::quit);
            pauseLoop.exec();
        }
        cancelTriggered = true;
        window.onCancelRequested();
        TEST_ASSERT(waitUntil([&]() { return finishedSeen && !runner->isRunning(); }, 15000),
                    "playlist cancel did not finish cleanly");
        QObject::disconnect(connLog);
        QObject::disconnect(connFin);

        const QFileInfoList filesAfterPlaylistCancel = QDir(playlistOutDir.path()).entryInfoList(QDir::Files);
        int completedMediaCount = 0;
        int partialTempCount = 0;
        for (const QFileInfo &f : filesAfterPlaylistCancel) {
            if (f.fileName().endsWith(QStringLiteral(".part")) ||
                f.fileName().endsWith(QStringLiteral(".ytdl")) ||
                f.fileName().contains(QStringLiteral(".temp."))) {
                ++partialTempCount;
            } else {
                ++completedMediaCount;
            }
        }
        TEST_ASSERT(cancelTriggered && completedMediaCount >= 1 && partialTempCount == 0,
                    "playlist cancel must preserve >=1 completed file and leave 0 partial files");
        std::cout << "[PASS] playlist-cancel-preserves-completed-items" << std::endl;

        // TEST 2: Single video cancel cleans up all temporary/staging files
        std::cout << "[RUN] single-video-cancel-cleanup" << std::endl;
        finishedSeen = false;
        auto connFin2 = QObject::connect(runner, &ProcessRunner::finished, [&](bool, int) {
            finishedSeen = true;
        });

        sidebar->setSavePath(singleOutDir.path());
        mainPanel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ"));
        window.onStartDownload(DownloadMode::Video);
        TEST_ASSERT(waitUntil([&]() { return runner->isRunning(); }, 5000),
                    "single video download never started");
        {
            QEventLoop runLoop;
            QTimer::singleShot(2500, &runLoop, &QEventLoop::quit);
            runLoop.exec();
        }
        window.onCancelRequested();
        TEST_ASSERT(waitUntil([&]() { return finishedSeen && !runner->isRunning(); }, 15000),
                    "single video cancel did not finish cleanly");
        QObject::disconnect(connFin2);

        const QFileInfoList filesAfterSingleCancel = QDir(singleOutDir.path()).entryInfoList(QDir::Files);
        TEST_ASSERT(filesAfterSingleCancel.isEmpty(),
                    "single video cancel must leave output directory clean");
        std::cout << "[PASS] single-video-cancel-cleanup" << std::endl;

        std::cout << "2 passed, 0 failed" << std::endl;
        return 0;
    } catch (const TestFailure &failure) {
        std::cerr << "FAIL: " << failure.what() << std::endl;
        return 1;
    } catch (const std::exception &ex) {
        std::cerr << "FAIL: unexpected exception: " << ex.what() << std::endl;
        return 1;
    }
}
