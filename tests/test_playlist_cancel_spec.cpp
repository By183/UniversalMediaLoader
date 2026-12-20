#include <QApplication>
#include <QTimer>
#include <QEventLoop>
#include <QDir>
#include <QFileInfo>
#include <QDebug>
#include <iostream>
#include "MainWindow.h"

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);

    std::cout << "=========================================================" << std::endl;
    std::cout << "  TESTING PLAYLIST CANCEL vs SINGLE CANCEL CLEANUP LOGIC  " << std::endl;
    std::cout << "=========================================================" << std::endl;

    QString testDirStr = "D:/test_playlist_cancel_dir";
    QDir testDir(testDirStr);
    if (testDir.exists()) {
        testDir.removeRecursively();
    }
    QDir().mkpath(testDirStr);

    MainWindow window;
    window.show();

    SidebarWidget *sidebar = window.findChild<SidebarWidget*>();
    MainPanel *mainPanel = window.findChild<MainPanel*>();

    if (!sidebar || !mainPanel) {
        std::cerr << "FAIL: Could not find SidebarWidget or MainPanel!" << std::endl;
        return 1;
    }

    sidebar->setSavePath(testDirStr);

    auto processEventsFor = [](int msec) {
        QEventLoop loop;
        QTimer::singleShot(msec, &loop, &QEventLoop::quit);
        loop.exec();
    };

    // -------------------------------------------------------------
    // TEST 1: PLAYLIST CANCEL TEST
    // -------------------------------------------------------------
    std::cout << "\n[TEST 1] Playlist download -> let 2 items complete -> cancel during item 3..." << std::endl;
    QString playlistUrl = "https://www.youtube.com/playlist?list=PLMC9KNkIncKtPzgY-5rmhvj7fax8fdxoj";
    mainPanel->setUrlText(playlistUrl);

    int itemsCompleted = 0;
    int currentItemIndex = 0;
    bool cancelTriggered = false;

    // Connect to log output to monitor playlist progress
    ProcessRunner *runner = window.findChild<ProcessRunner*>();
    if (!runner) {
        std::cerr << "FAIL: Could not find ProcessRunner!" << std::endl;
        return 1;
    }

    QObject::connect(runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        std::cout << "  [LOG] " << line.toStdString() << std::endl;
        if (line.contains("Downloading video") || line.contains("Downloading item") || line.contains("Downloading file")) {
            static QRegularExpression rxPlayItem(R"(\[download\]\s+Downloading\s+(?:video|item|file)\s+(\d+)\s+of\s+(\d+))", QRegularExpression::CaseInsensitiveOption);
            QRegularExpressionMatch m = rxPlayItem.match(line);
            if (m.hasMatch()) {
                currentItemIndex = m.captured(1).toInt();
                std::cout << "  >>> PLAYLIST ITEM DETECTED: " << currentItemIndex << " of " << m.captured(2).toStdString() << " <<<" << std::endl;
            }
        }
    });

    window.onStartDownload(DownloadMode::Video);

    // Wait until currentItemIndex reaches 2 (item 1 finished, item 2 in progress)
    QEventLoop playlistLoop;
    QTimer checkTimer;
    checkTimer.setInterval(300);
    QObject::connect(&checkTimer, &QTimer::timeout, [&]() {
        if (currentItemIndex >= 2 && !cancelTriggered) {
            cancelTriggered = true;
            std::cout << "  Item 2 detected! Waiting 2s to allow partial file writing before cancellation..." << std::endl;
            QTimer::singleShot(2000, [&]() {
                std::cout << "  Triggering onCancelRequested() during item 2..." << std::endl;
                window.onCancelRequested();
                checkTimer.stop();
                playlistLoop.quit();
            });
        }
    });
    checkTimer.start();
    
    // Safety timeout 120s
    QTimer::singleShot(120000, &playlistLoop, &QEventLoop::quit);
    playlistLoop.exec();

    processEventsFor(2000);

    QFileInfoList filesAfterPlaylistCancel = testDir.entryInfoList(QDir::Files);
    std::cout << "  Files remaining after playlist cancel (" << filesAfterPlaylistCancel.size() << " file(s)): " << std::endl;
    int completedMediaCount = 0;
    int partialTempCount = 0;

    for (const QFileInfo &f : filesAfterPlaylistCancel) {
        std::cout << "    • " << f.fileName().toStdString() << " (" << f.size() << " bytes)" << std::endl;
        if (f.fileName().endsWith(".part") || f.fileName().endsWith(".ytdl") || f.fileName().contains(".f")) {
            partialTempCount++;
        } else {
            completedMediaCount++;
        }
    }

    bool playlistTestPass = (completedMediaCount >= 1) && (partialTempCount == 0);
    std::cout << "  [TEST 1 RESULT]: Playlist cancel preserved completed files: " << (playlistTestPass ? "PASS" : "FAIL") << std::endl;


    // -------------------------------------------------------------
    // TEST 2: SINGLE VIDEO CANCEL TEST
    // -------------------------------------------------------------
    std::cout << "\n[TEST 2] Single Video download -> cancel mid-download..." << std::endl;
    QString singleDirStr = "D:/test_single_cancel_dir";
    QDir singleDir(singleDirStr);
    if (singleDir.exists()) singleDir.removeRecursively();
    QDir().mkpath(singleDirStr);
    sidebar->setSavePath(singleDirStr);

    mainPanel->setUrlText("https://www.youtube.com/watch?v=dQw4w9WgXcQ");
    window.onStartDownload(DownloadMode::Video);
    processEventsFor(2500);

    std::cout << "  Triggering onCancelRequested() on single video..." << std::endl;
    window.onCancelRequested();
    processEventsFor(2000);

    QFileInfoList filesAfterSingleCancel = singleDir.entryInfoList(QDir::Files);
    std::cout << "  Files remaining after single video cancel: " << filesAfterSingleCancel.size() << std::endl;
    bool singleTestPass = (filesAfterSingleCancel.isEmpty());
    std::cout << "  [TEST 2 RESULT]: Single video cancel clean: " << (singleTestPass ? "PASS" : "FAIL") << std::endl;

    std::cout << "\n=========================================================" << std::endl;
    std::cout << "  PLAYLIST & SINGLE CANCEL TESTS OVERALL: " << ((playlistTestPass && singleTestPass) ? "ALL TESTS PASSED" : "FAILED") << std::endl;
    std::cout << "=========================================================" << std::endl;

    return (playlistTestPass && singleTestPass) ? 0 : 1;
}
