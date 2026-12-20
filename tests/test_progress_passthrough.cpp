// Concern 4 regression test: verifies that ProcessRunner's path tracking does not alter what
// ProgressParser / DownloadProgressAggregator receive or emit via progressUpdated and logOutputEmitted.

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QVector>
#include <cmath>
#include <iostream>
#include <string>
#include "DownloadProgressAggregator.h"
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

void assertProgressEqual(const ParsedProgress &actual, const ParsedProgress &expected, int index) {
    const std::string ctx = "at progress index " + std::to_string(index);
    TEST_ASSERT(actual.type == expected.type, "type mismatch " + ctx);
    TEST_ASSERT(actual.hasPercentage == expected.hasPercentage, "hasPercentage mismatch " + ctx);
    TEST_ASSERT(std::abs(actual.percentage - expected.percentage) <= 1e-9, "percentage mismatch " + ctx);
    TEST_ASSERT(actual.sizeStr == expected.sizeStr, "sizeStr mismatch " + ctx);
    TEST_ASSERT(actual.speedStr == expected.speedStr, "speedStr mismatch " + ctx);
    TEST_ASSERT(actual.etaStr == expected.etaStr, "etaStr mismatch " + ctx);
    TEST_ASSERT(actual.statusMessage == expected.statusMessage, "statusMessage mismatch " + ctx);
    TEST_ASSERT(actual.destinationFile == expected.destinationFile, "destinationFile mismatch " + ctx);
    TEST_ASSERT(actual.isError == expected.isError, "isError mismatch " + ctx);
    TEST_ASSERT(actual.isIndeterminate == expected.isIndeterminate, "isIndeterminate mismatch " + ctx);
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

        DownloadProgressAggregator expectedAgg;
        expectedAgg.setAudioOnly(false);

        QVector<ParsedProgress> expectedProgress;
        QStringList expectedLogs;
        bool expectedHintEmitted = false;
        for (const char *rawLine : kProgressSequenceLines) {
            QString line = QString::fromUtf8(rawLine);
            line.replace(QStringLiteral("{DIR}"), dir);
            ParsedProgress p = expectedAgg.processLine(line);
            if (p.type == ProgressType::IgnoredLine) {
                if (!expectedHintEmitted &&
                    line.contains(QStringLiteral("No supported JavaScript runtime could be found"), Qt::CaseInsensitive)) {
                    expectedHintEmitted = true;
                    expectedLogs.append(QStringLiteral(
                        "Не найден Node.js или Deno: часть видео с YouTube может не скачаться (ошибка 403). "
                        "Установите Node.js с nodejs.org и перезапустите программу."));
                }
                continue;
            }
            expectedLogs.append(line);
            expectedProgress.append(p);
        }

        TEST_ASSERT(actualLogs.size() == expectedLogs.size(),
                    "log count mismatch: actual=" + std::to_string(actualLogs.size()) +
                    " expected=" + std::to_string(expectedLogs.size()));
        for (int i = 0; i < expectedLogs.size(); ++i) {
            TEST_ASSERT(actualLogs[i] == expectedLogs[i],
                        "log line mismatch at index " + std::to_string(i) +
                        ": actual=[" + actualLogs[i].toStdString() +
                        "] expected=[" + expectedLogs[i].toStdString() + "]");
        }

        TEST_ASSERT(actualProgress.size() == expectedProgress.size(),
                    "progress count mismatch: actual=" + std::to_string(actualProgress.size()) +
                    " expected=" + std::to_string(expectedProgress.size()));
        for (int i = 0; i < expectedProgress.size(); ++i) {
            assertProgressEqual(actualProgress[i], expectedProgress[i], i);
        }

        std::cout << "PROGRESS PASSTHROUGH TEST PASSED (" << actualProgress.size()
                  << " progress events, " << actualLogs.size() << " log lines)" << std::endl;
        return 0;
    } catch (const TestFailure &failure) {
        std::cerr << "FAIL: " << failure.what() << std::endl;
        return 1;
    }
}
