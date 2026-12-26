// Concern 4 + F-22 regression test: verifies that ProcessRunner + ProgressParser +
// DownloadProgressAggregator emit the exact hardcoded expected progress events and log lines
// for a representative yt-dlp stdout sequence (without comparing the aggregator against itself).

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QVector>
#include <cmath>
#include <iostream>
#include <string>
#include "ProcessRunner.h"
#include "progress_sequence_lines.h"
#include "test_helpers.h"

namespace {

QString resolveFakeEngine(int argc, char *argv[]) {
    if (argc >= 2 && QFileInfo::exists(QString::fromLocal8Bit(argv[1]))) {
        return QString::fromLocal8Bit(argv[1]);
    }
    return QDir(QCoreApplication::applicationDirPath()).filePath("FakeYtDlp.exe");
}

struct ExpectedEvent {
    ProgressType type = ProgressType::GenericInfo;
    bool hasPercentage = false;
    double percentage = 0.0;
    bool isIndeterminate = false;
    bool isError = false;
    QString statusMessage;
    QString destinationFile;
};

void assertProgressMatches(const ParsedProgress &actual, const ExpectedEvent &expected, int index) {
    const std::string ctx = "at progress index " + std::to_string(index);
    TEST_ASSERT(actual.type == expected.type,
                "type mismatch " + ctx + " actual=" + std::to_string(static_cast<int>(actual.type)) +
                " expected=" + std::to_string(static_cast<int>(expected.type)));
    TEST_ASSERT(actual.hasPercentage == expected.hasPercentage, "hasPercentage mismatch " + ctx);
    if (expected.hasPercentage) {
        TEST_ASSERT(std::abs(actual.percentage - expected.percentage) <= 0.01,
                    "percentage mismatch " + ctx + " actual=" + std::to_string(actual.percentage) +
                    " expected=" + std::to_string(expected.percentage));
    }
    TEST_ASSERT(actual.isIndeterminate == expected.isIndeterminate, "isIndeterminate mismatch " + ctx);
    TEST_ASSERT(actual.isError == expected.isError, "isError mismatch " + ctx);
    if (!expected.statusMessage.isEmpty()) {
        TEST_ASSERT(actual.statusMessage == expected.statusMessage,
                    "statusMessage mismatch " + ctx +
                    ": actual=[" + actual.statusMessage.toStdString() +
                    "] expected=[" + expected.statusMessage.toStdString() + "]");
    }
    if (!expected.destinationFile.isEmpty()) {
        TEST_ASSERT(actual.destinationFile == expected.destinationFile,
                    "destinationFile mismatch " + ctx +
                    ": actual=[" + actual.destinationFile.toStdString() +
                    "] expected=[" + expected.destinationFile.toStdString() + "]");
    }
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    try {
        const QString fakeEngine = resolveFakeEngine(argc, argv);
        TEST_ASSERT(QFileInfo::exists(fakeEngine), "fake_ytdlp helper executable not found: " + fakeEngine.toStdString());

        QTemporaryDir outputDir;
        TEST_ASSERT(outputDir.isValid(), "temp dir");
        const QString dir = QDir::toNativeSeparators(outputDir.path());

        QVector<ParsedProgress> actualProgress;
        QStringList actualLogs;
        bool finished = false;
        bool success = false;
        int exitCode = -1;

        ProcessRunner runner;
        QObject::connect(&runner, &ProcessRunner::progressUpdated, [&](const ParsedProgress &p) {
            actualProgress.append(p);
        });
        QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
            if (line.startsWith(QStringLiteral("🗑")) || line.startsWith(QStringLiteral("⚠  Не удалось"))) {
                return;
            }
            actualLogs.append(line);
        });
        QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
            finished = true;
            success = ok;
            exitCode = code;
        });

        runner.startDownload({fakeEngine, "progress-sequence", dir}, dir);
        TEST_ASSERT(waitUntil([&] { return finished; }), "finished signal not emitted");
        TEST_ASSERT(success && exitCode == 0, "expected successful finish");

        const QString expectedJsHint = QStringLiteral(
            "Не найден JS-рантайм (проверьте наличие tools\\qjs.exe в папке программы "
            "или установите Node.js / Deno): часть видео с YouTube может не скачаться (ошибка 403).");

        QStringList expectedLogs;
        for (const char *rawLine : kProgressSequenceLines) {
            QString line = QString::fromUtf8(rawLine);
            line.replace(QStringLiteral("{DIR}"), dir);
            if (line.contains(QStringLiteral("No supported JavaScript runtime could be found"), Qt::CaseInsensitive)) {
                expectedLogs.append(expectedJsHint);
            } else {
                expectedLogs.append(line);
            }
        }

        TEST_ASSERT(expectedLogs.size() == 24, "expected 24 input/log lines in kProgressSequenceLines");
        TEST_ASSERT(actualLogs.size() == expectedLogs.size(),
                    "log count mismatch: actual=" + std::to_string(actualLogs.size()) +
                    " expected=" + std::to_string(expectedLogs.size()));
        for (int i = 0; i < expectedLogs.size(); ++i) {
            TEST_ASSERT(actualLogs[i] == expectedLogs[i],
                        "log line mismatch at index " + std::to_string(i) +
                        ": actual=[" + actualLogs[i].toStdString() +
                        "] expected=[" + expectedLogs[i].toStdString() + "]");
        }

        // Hardcoded golden expectations for the 23 non-ignored lines of kProgressSequenceLines.
        const QVector<ExpectedEvent> expectedProgress = {
            // 0: [youtube] Extracting URL
            {ProgressType::GenericInfo, false, 0.0, false, false, {}, {}},
            // 1: [youtube] Downloading webpage
            {ProgressType::ExtractingInfo, false, 0.0, true, false,
             QStringLiteral("🔍  Анализ ссылки и формата..."), {}},
            // 2: [info] Downloading 1 format(s): 133+140
            {ProgressType::GenericInfo, false, 0.0, false, false, {}, {}},
            // 3: [info] Writing video thumbnail
            {ProgressType::GenericInfo, false, 0.0, false, false, {}, {}},
            // 4: [ThumbnailsConvertor] Converting thumbnail
            {ProgressType::GenericInfo, false, 0.0, false, false, {}, {}},
            // 5: [download] Destination: f133.mp4
            {ProgressType::Destination, false, 0.0, false, false,
             QStringLiteral("📁  Сохранение: Me at the zoo [240p].f133.mp4"),
             dir + QStringLiteral("\\Me at the zoo [240p].f133.mp4")},
            // 6: [download] 0.0% of 1.00MiB at 500.00KiB/s ETA 00:02
            {ProgressType::ProgressWithEta, true, 0.0, false, false,
             QStringLiteral("⬇  0.0%  (0 B / 1.00 MiB)   •   500.00KiB/s"), {}},
            // 7: [download] 50.0% of 1.00MiB at 1.00MiB/s ETA 00:01 (stream 1 of 2 -> 50% * 85% = 42.5%)
            {ProgressType::ProgressWithEta, true, 42.5, false, false,
             QStringLiteral("⬇  42.5%  (512.0 KiB / 1.00 MiB)   •   1.00MiB/s"), {}},
            // 8: [download] 100.0% of 1.00MiB at 1.00MiB/s ETA 00:00 (in-flight cap 99.9% * 85% = 84.915%)
            {ProgressType::ProgressWithEta, true, 84.915, false, false,
             QStringLiteral("⬇  84.9%  (1023.0 KiB / 1.00 MiB)   •   1.00MiB/s"), {}},
            // 9: [download] 100% of 1.00MiB in 00:00:01 at 1.00MiB/s (stream 1 done -> 85.0%)
            {ProgressType::PercentOnly, true, 85.0, false, false,
             QStringLiteral("⬇  85.0%  (1.00 MiB / 1.00 MiB)"), {}},
            // 10: [download] Destination: f140.m4a
            {ProgressType::Destination, false, 0.0, false, false,
             QStringLiteral("📁  Сохранение: Me at the zoo [240p].f140.m4a"),
             dir + QStringLiteral("\\Me at the zoo [240p].f140.m4a")},
            // 11: [download] 25.0% of 300.00KiB (stream 2 of 2 -> 85% + 15% * 0.25 = 88.75%)
            {ProgressType::ProgressWithEta, true, 88.75, false, false, {}, {}},
            // 12: [download] 100% of 300.00KiB in 00:00:01 (stream 2 done -> 100.0%)
            {ProgressType::PercentOnly, true, 100.0, false, false, {}, {}},
            // 13: [Merger] Merging formats into mp4
            {ProgressType::Merger, false, 0.0, true, false,
             QStringLiteral("🎬  Объединение видео и аудио потоков..."),
             dir + QStringLiteral("\\Me at the zoo [240p].mp4")},
            // 14: Deleting original file
            {ProgressType::GenericInfo, false, 0.0, false, false, {}, {}},
            // 15: [EmbedThumbnail] ffmpeg: Adding thumbnail
            {ProgressType::GenericInfo, false, 0.0, false, false, {}, {}},
            // (WARNING JS runtime line is IgnoredLine -> emits no progress event)
            // 16: [download] Downloading item 2 of 3 (resets to 0%)
            {ProgressType::FragmentProgress, true, 0.0, false, false,
             QStringLiteral("📋  Видео 2 из 3 в плейлисте"), {}},
            // 17: [download] Destination: Тест кириллица [360p].f134.mp4
            {ProgressType::Destination, false, 0.0, false, false,
             QStringLiteral("📁  Сохранение: Тест кириллица [360p].f134.mp4"),
             dir + QStringLiteral("\\Тест кириллица [360p].f134.mp4")},
            // 18: [download] 10.0% of ~ 20.00MiB (frag 1/10) -> 10% * 85% = 8.5%
            {ProgressType::ProgressWithEta, true, 8.5, false, false, {}, {}},
            // 19: [hlsnative] Total fragments: 45
            {ProgressType::GenericInfo, false, 0.0, false, false, {}, {}},
            // 20: [download] Old.mp4 has already been downloaded -> 100.0%
            {ProgressType::AlreadyDownloaded, true, 100.0, false, false,
             QStringLiteral("✅  Файл уже скачан"), {}},
            // 21: [ExtractAudio] Destination: Old.mp3
            {ProgressType::Destination, false, 0.0, false, false,
             QStringLiteral("📁  Сохранение: Old.mp3"),
             dir + QStringLiteral("\\Old.mp3")},
            // 22: ERROR: test error line
            {ProgressType::Error, false, 0.0, false, true,
             QStringLiteral("❌  ERROR: test error line"), {}},
        };

        TEST_ASSERT(actualProgress.size() == expectedProgress.size(),
                    "progress count mismatch: actual=" + std::to_string(actualProgress.size()) +
                    " expected=" + std::to_string(expectedProgress.size()));
        for (int i = 0; i < expectedProgress.size(); ++i) {
            assertProgressMatches(actualProgress[i], expectedProgress[i], i);
        }

        std::cout << "PROGRESS PASSTHROUGH TEST PASSED (" << actualProgress.size()
                  << " progress events, " << actualLogs.size() << " log lines)" << std::endl;
        return 0;
    } catch (const TestFailure &failure) {
        std::cerr << "FAIL: " << failure.what() << std::endl;
        return 1;
    }
}
