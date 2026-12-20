#include <QCoreApplication>
#include <QTimer>
#include <QEventLoop>
#include <QDebug>
#include <iostream>
#include "ProgressParser.h"
#include "DownloadProgressAggregator.h"
#include "ProcessRunner.h"
#include "CommandBuilder.h"

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);

    std::cout << "=========================================================" << std::endl;
    std::cout << "  RUNNING TWITCH ERROR & REGRESSION SUITE PASS          " << std::endl;
    std::cout << "=========================================================" << std::endl;

    bool overallPass = true;

    // -----------------------------------------------------------------
    // TEST 1: Deleted / Expired Twitch VOD Error Mapping Test
    // -----------------------------------------------------------------
    std::cout << "\n[TEST 1] Deleted Twitch VOD output sequence mapping..." << std::endl;

    DownloadProgressAggregator agg1;
    agg1.processLine("[twitch:vod] Extracting URL: https://www.twitch.tv/videos/2836984275");
    agg1.processLine("[twitch:vod] 2836984275: Downloading video access token GraphQL");
    ParsedProgress p1 = agg1.processLine("ERROR: 'NoneType' object is not subscriptable");

    std::cout << "  Parsed status: " << p1.statusMessage.toStdString() << std::endl;
    QString expectedTwitchMsg = "🔒  Стрим недоступен или удалён — VOD больше не существует на Twitch";
    if (p1.statusMessage == expectedTwitchMsg && p1.isError) {
        std::cout << "  [TEST 1 RESULT]: PASS (Correct narrow Twitch VOD error mapped)" << std::endl;
    } else {
        std::cerr << "  [TEST 1 RESULT]: FAIL (Expected '" << expectedTwitchMsg.toStdString() << "', got '" << p1.statusMessage.toStdString() << "')" << std::endl;
        overallPass = false;
    }

    // -----------------------------------------------------------------
    // TEST 2: General Restricted/Private Video Error Mapping Test
    // -----------------------------------------------------------------
    std::cout << "\n[TEST 2] General private/restricted content error mapping..." << std::endl;

    DownloadProgressAggregator agg2;
    agg2.processLine("[youtube] Extracting URL: https://www.youtube.com/watch?v=private_id");
    ParsedProgress p2 = agg2.processLine("ERROR: [youtube] private_id: This video is private");

    std::cout << "  Parsed status: " << p2.statusMessage.toStdString() << std::endl;
    QString expectedGeneralMsg = "🔒  Контент недоступен (видео было удалено с сервера, приватное или доступ только по подписке)";
    if (p2.statusMessage == expectedGeneralMsg && p2.isError) {
        std::cout << "  [TEST 2 RESULT]: PASS (Correct distinct general restricted error mapped)" << std::endl;
    } else {
        std::cerr << "  [TEST 2 RESULT]: FAIL (Expected '" << expectedGeneralMsg.toStdString() << "')" << std::endl;
        overallPass = false;
    }

    // -----------------------------------------------------------------
    // TEST 3: Regression test on 2 working Twitch VODs + 1 YouTube video
    // -----------------------------------------------------------------
    std::cout << "\n[TEST 3] Regression test on 2 working Twitch VODs + 1 YouTube video..." << std::endl;

    QString twitchUrl1 = "https://www.twitch.tv/videos/2733270222";
    QString twitchUrl2 = "https://www.twitch.tv/videos/2733268193";
    QString youtubeUrl = "https://www.youtube.com/watch?v=8suersEn_hw";

    auto verifyUrlDoesNotTriggerFalseError = [&](const QString &url, const QString &label) {
        std::cout << "  Testing " << label.toStdString() << " (" << url.toStdString() << ")..." << std::endl;
        QStringList args = CommandBuilder::buildCommand(url, "1080p", DownloadMode::Video, "D:/test_regression_temp");
        ProcessRunner runner;
        bool hasFalseError = false;

        QObject::connect(&runner, &ProcessRunner::progressUpdated, [&](const ParsedProgress &prog) {
            if (prog.statusMessage.contains("Стрим недоступен") || prog.statusMessage.contains("Контент недоступен")) {
                hasFalseError = true;
                std::cerr << "    [FALSE TRIGGER]: " << prog.statusMessage.toStdString() << std::endl;
            }
        });

        runner.startDownload(args, "D:/test_regression_temp");
        QEventLoop loop;
        QTimer::singleShot(4000, [&]() {
            runner.cancel();
            loop.quit();
        });
        loop.exec();

        if (!hasFalseError) {
            std::cout << "    " << label.toStdString() << ": PASS (No false error trigger)" << std::endl;
            return true;
        } else {
            std::cerr << "    " << label.toStdString() << ": FAIL (Triggered false error!)" << std::endl;
            return false;
        }
    };

    bool tw1Pass = verifyUrlDoesNotTriggerFalseError(twitchUrl1, "Twitch VOD #1");
    bool tw2Pass = verifyUrlDoesNotTriggerFalseError(twitchUrl2, "Twitch VOD #2");
    bool ytPass  = verifyUrlDoesNotTriggerFalseError(youtubeUrl, "YouTube Video");

    if (tw1Pass && tw2Pass && ytPass) {
        std::cout << "  [TEST 3 RESULT]: PASS (All working URLs processed without false error triggers)" << std::endl;
    } else {
        std::cerr << "  [TEST 3 RESULT]: FAIL" << std::endl;
        overallPass = false;
    }

    std::cout << "\n=========================================================" << std::endl;
    std::cout << "  TWITCH ERROR & REGRESSION SUITE: " << (overallPass ? "ALL PASSED" : "FAILED") << std::endl;
    std::cout << "=========================================================" << std::endl;

    return overallPass ? 0 : 1;
}
