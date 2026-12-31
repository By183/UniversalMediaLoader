#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>
#include <iostream>
#include "CommandBuilder.h"
#include "DownloadProgressAggregator.h"
#include "ProcessRunner.h"
#include "ProgressParser.h"
#include "test_helpers.h"

int main(int argc, char *argv[]) {
    // Isolate config and tools paths before running any core logic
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

    QCoreApplication app(argc, argv);

    try {
        // TEST 1: Deleted / Expired Twitch VOD Error Mapping
        std::cout << "[RUN] deleted-twitch-vod-error-mapping" << std::endl;
        {
            DownloadProgressAggregator agg1;
            agg1.processLine(QStringLiteral("[twitch:vod] Extracting URL: https://www.twitch.tv/videos/2836984275"));
            agg1.processLine(QStringLiteral("[twitch:vod] 2836984275: Downloading video access token GraphQL"));
            const ParsedProgress p1 = agg1.processLine(QStringLiteral("ERROR: 'NoneType' object is not subscriptable"));

            const QString expectedTwitchMsg = QStringLiteral("🔒  Стрим недоступен или удалён — VOD больше не существует на Twitch");
            TEST_ASSERT(p1.isError && p1.statusMessage == expectedTwitchMsg,
                        "expected narrow Twitch VOD error mapping, got: " + p1.statusMessage.toStdString());
        }
        std::cout << "[PASS] deleted-twitch-vod-error-mapping" << std::endl;

        // TEST 2: General Restricted/Private Video Error Mapping
        std::cout << "[RUN] restricted-video-error-mapping" << std::endl;
        {
            DownloadProgressAggregator agg2;
            agg2.processLine(QStringLiteral("[youtube] Extracting URL: https://www.youtube.com/watch?v=private_id"));
            const ParsedProgress p2 = agg2.processLine(QStringLiteral("ERROR: [youtube] private_id: This video is private"));

            const QString expectedGeneralMsg = QStringLiteral("🔒  Контент недоступен (видео было удалено с сервера, приватное или доступ только по подписке)");
            TEST_ASSERT(p2.isError && p2.statusMessage == expectedGeneralMsg,
                        "expected distinct general restricted error mapping, got: " + p2.statusMessage.toStdString());
        }
        std::cout << "[PASS] restricted-video-error-mapping" << std::endl;

        // TEST 3: Live network regression on working URLs (no false restricted-content error trigger)
        std::cout << "[RUN] working-urls-no-false-error-trigger" << std::endl;
        auto verifyUrlDoesNotTriggerFalseError = [&](const QString &url, const QString &label) {
            QTemporaryDir outDir;
            TEST_ASSERT(outDir.isValid(), "failed to create temp output dir for " + label.toStdString());

            const QStringList args = CommandBuilder::buildCommand(url, QStringLiteral("1080p"), DownloadMode::Video, outDir.path());
            const QString jobKey = CommandBuilder::computeJobKey(url, QStringLiteral("1080p"), DownloadMode::Video);
            ProcessRunner runner;
            bool hasFalseError = false;
            bool finishedSeen = false;

            QObject::connect(&runner, &ProcessRunner::progressUpdated, [&](const ParsedProgress &prog) {
                if (prog.statusMessage.contains(QStringLiteral("Стрим недоступен")) ||
                    prog.statusMessage.contains(QStringLiteral("Контент недоступен"))) {
                    hasFalseError = true;
                }
            });
            QObject::connect(&runner, &ProcessRunner::finished, [&](bool, int) {
                finishedSeen = true;
            });

            runner.startDownload(args, outDir.path(), jobKey);
            {
                QEventLoop loop;
                QTimer::singleShot(4000, &loop, &QEventLoop::quit);
                loop.exec();
            }
            if (runner.isRunning() || runner.isPaused()) {
                runner.cancel();
                TEST_ASSERT(waitUntil([&]() { return finishedSeen && !runner.isRunning(); }, 15000),
                            "cancel did not complete cleanly for " + label.toStdString());
            }
            TEST_ASSERT(!hasFalseError, "triggered false restricted error on " + label.toStdString());
        };

        verifyUrlDoesNotTriggerFalseError(QStringLiteral("https://www.twitch.tv/videos/2733270222"), QStringLiteral("Twitch VOD #1"));
        verifyUrlDoesNotTriggerFalseError(QStringLiteral("https://www.twitch.tv/videos/2733268193"), QStringLiteral("Twitch VOD #2"));
        verifyUrlDoesNotTriggerFalseError(QStringLiteral("https://www.youtube.com/watch?v=8suersEn_hw"), QStringLiteral("YouTube Video"));
        std::cout << "[PASS] working-urls-no-false-error-trigger" << std::endl;

        std::cout << "3 passed, 0 failed" << std::endl;
        return 0;
    } catch (const TestFailure &failure) {
        std::cerr << "FAIL: " << failure.what() << std::endl;
        return 1;
    } catch (const std::exception &ex) {
        std::cerr << "FAIL: unexpected exception: " << ex.what() << std::endl;
        return 1;
    }
}
