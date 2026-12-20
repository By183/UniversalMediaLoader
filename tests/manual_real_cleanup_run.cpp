// Manual real-run harness for ProcessRunner + CommandBuilder verification.
// Never uses ~/.uml_config.json or the user's Downloads folder: output dir, yt-dlp path, and
// ffmpeg dir are all passed explicitly via CLI arguments.

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringConverter>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <iostream>
#include "CommandBuilder.h"
#include "ProcessRunner.h"

namespace {

QString quoteArg(const QString &arg) {
    QString escaped = arg;
    escaped.replace('"', "\\\"");
    return QStringLiteral("\"") + escaped + QStringLiteral("\"");
}

class Logger {
public:
    explicit Logger(const QString &logPath) {
        if (!logPath.isEmpty()) {
            m_file.setFileName(logPath);
            if (m_file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
                m_stream.setDevice(&m_file);
                m_stream.setEncoding(QStringConverter::Utf8);
            }
        }
    }

    void writeLine(const QString &line) {
        const QByteArray utf8 = line.toUtf8();
        std::cout.write(utf8.constData(), utf8.size());
        std::cout << std::endl;
        if (m_file.isOpen()) {
            m_stream << line << "\n";
            m_stream.flush();
        }
    }

private:
    QFile m_file;
    QTextStream m_stream;
};

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);

    QCommandLineParser parser;
    parser.setApplicationDescription("Manual real-run harness for ProcessRunner cleanup verification");
    parser.addHelpOption();

    QCommandLineOption optYtDlp("ytdlp", "Path to yt-dlp.exe", "path");
    QCommandLineOption optFfmpegDir("ffmpeg-dir", "Directory containing ffmpeg.exe/ffprobe.exe", "dir");
    QCommandLineOption optOut("out", "Output directory", "dir");
    QCommandLineOption optUrl("url", "Target URL", "url");
    QCommandLineOption optMode("mode", "Download mode: video|audio|thumbnail", "mode", "video");
    QCommandLineOption optQuality("quality", "Video quality (e.g. 360p)", "quality", "360p");
    QCommandLineOption optName("name", "Optional custom output name", "name", "");
    QCommandLineOption optTimeStart("time-start", "Optional crop start timestamp", "time", "");
    QCommandLineOption optTimeEnd("time-end", "Optional crop end timestamp", "time", "");
    QCommandLineOption optExtra("extra", "Extra yt-dlp argument (repeatable, one argv token each)", "arg");
    QCommandLineOption optStripUa("strip-ua-headers", "Remove --user-agent and --add-header pairs");
    QCommandLineOption optArmOn("arm-on", "Regex that arms the cancel counter", "regex", "");
    QCommandLineOption optCancelOn("cancel-on", "Regex that increments cancel counter", "regex", "");
    QCommandLineOption optCancelCount("cancel-count", "Number of matches before cancelling", "count", "1");
    QCommandLineOption optCancelDelay("cancel-delay-ms", "Delay in ms before cancelling", "ms", "0");
    QCommandLineOption optPauseBeforeCancel("pause-before-cancel", "Pause for 300 ms before cancelling");
    QCommandLineOption optPlantOn("plant-on", "Regex that triggers planting a fresh decoy file", "regex", "");
    QCommandLineOption optPlantFile("plant-file", "Filename of the fresh decoy to plant in --out", "name", "");
    QCommandLineOption optTimeout("timeout-s", "Timeout in seconds", "seconds", "600");
    QCommandLineOption optLog("log", "UTF-8 log file path", "file", "");

    parser.addOptions({
        optYtDlp, optFfmpegDir, optOut, optUrl, optMode, optQuality, optName,
        optTimeStart, optTimeEnd,
        optExtra, optStripUa, optArmOn, optCancelOn, optCancelCount, optCancelDelay,
        optPauseBeforeCancel, optPlantOn, optPlantFile, optTimeout, optLog
    });

    parser.process(app);

    const QString ytdlpPath = parser.value(optYtDlp);
    const QString ffmpegDir = parser.value(optFfmpegDir);
    const QString outDir = parser.value(optOut);
    const QString url = parser.value(optUrl);
    const QString modeStr = parser.value(optMode).toLower();
    const QString quality = parser.value(optQuality);
    const QString customName = parser.value(optName);
    const QString timeStart = parser.value(optTimeStart);
    const QString timeEnd = parser.value(optTimeEnd);
    const QStringList extras = parser.values(optExtra);
    const bool stripUaHeaders = parser.isSet(optStripUa);
    const QString armOnPattern = parser.value(optArmOn);
    const QString cancelOnPattern = parser.value(optCancelOn);
    const int cancelCount = parser.value(optCancelCount).toInt();
    const int cancelDelayMs = parser.value(optCancelDelay).toInt();
    const bool pauseBeforeCancel = parser.isSet(optPauseBeforeCancel);
    const QString plantOnPattern = parser.value(optPlantOn);
    const QString plantFile = parser.value(optPlantFile);
    const int timeoutSeconds = parser.value(optTimeout).toInt();
    const QString logPath = parser.value(optLog);

    if (ytdlpPath.isEmpty() || outDir.isEmpty() || url.isEmpty()) {
        std::cerr << "ERROR: --ytdlp, --out, and --url are required." << std::endl;
        return 2;
    }

    QDir().mkpath(outDir);
    Logger logger(logPath);

    const DownloadMode mode = (modeStr == "audio")
        ? DownloadMode::Audio
        : ((modeStr == "thumbnail") ? DownloadMode::Thumbnail : DownloadMode::Video);
    QStringList args = CommandBuilder::buildCommand(url, quality, mode, outDir, customName, timeStart, timeEnd);
    if (args.isEmpty()) {
        logger.writeLine("ERROR: CommandBuilder returned empty args");
        return 2;
    }

    args[0] = QDir::toNativeSeparators(ytdlpPath);

    if (!ffmpegDir.isEmpty()) {
        const QString nativeFfmpeg = QDir::toNativeSeparators(ffmpegDir);
        const int ffIdx = args.indexOf("--ffmpeg-location");
        if (ffIdx >= 0 && ffIdx + 1 < args.size()) {
            args[ffIdx + 1] = nativeFfmpeg;
        } else {
            args.insert(args.size() - 1, "--ffmpeg-location");
            args.insert(args.size() - 1, nativeFfmpeg);
        }
    }

    if (stripUaHeaders) {
        QStringList filtered;
        filtered.reserve(args.size());
        for (int i = 0; i < args.size(); ++i) {
            if ((args[i] == "--user-agent" || args[i] == "--add-header") && i + 1 < args.size()) {
                ++i;
                continue;
            }
            filtered.append(args[i]);
        }
        args = filtered;
    }

    if (!extras.isEmpty()) {
        const QString targetUrl = args.takeLast();
        for (const QString &extra : extras) {
            args.append(extra);
        }
        args.append(targetUrl);
    }

    QStringList quoted;
    quoted.reserve(args.size());
    for (const QString &a : args) {
        quoted.append(quoteArg(a));
    }
    logger.writeLine(QStringLiteral("CMD: ") + quoted.join(' '));

    const bool hasArm = !armOnPattern.isEmpty();
    const bool hasCancel = !cancelOnPattern.isEmpty();
    const bool hasPlant = !plantOnPattern.isEmpty() && !plantFile.isEmpty();
    const QRegularExpression rxArm(armOnPattern);
    const QRegularExpression rxCancel(cancelOnPattern);
    const QRegularExpression rxPlant(plantOnPattern);

    bool armed = !hasArm;
    int cancelHits = 0;
    bool cancelScheduled = false;
    bool planted = false;
    bool timedOut = false;
    bool finishedSeen = false;

    ProcessRunner runner;

    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    QObject::connect(&timeoutTimer, &QTimer::timeout, [&]() {
        if (finishedSeen) return;
        timedOut = true;
        logger.writeLine(QString("TIMEOUT after %1 s; cancelling").arg(timeoutSeconds));
        runner.cancel();
        QTimer::singleShot(500, &app, [&]() { app.exit(3); });
    });
    timeoutTimer.start(timeoutSeconds * 1000);

    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        logger.writeLine(QStringLiteral("LOG: ") + line);

        if (hasPlant && !planted && rxPlant.match(line).hasMatch()) {
            const QString target = QDir(outDir).filePath(plantFile);
            QFile f(target);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write("fresh decoy planted during download");
                f.close();
                planted = true;
                logger.writeLine(QStringLiteral("ACTION: planted fresh decoy ") + plantFile);
            }
        }

        if (hasArm && !armed && rxArm.match(line).hasMatch()) {
            armed = true;
            logger.writeLine(QStringLiteral("ACTION: cancel armed"));
        }

        if (hasCancel && armed && !cancelScheduled && rxCancel.match(line).hasMatch()) {
            ++cancelHits;
            logger.writeLine(QString("ACTION: cancel match %1/%2").arg(cancelHits).arg(cancelCount));
            if (cancelHits >= cancelCount) {
                cancelScheduled = true;
                QTimer::singleShot(cancelDelayMs, &app, [&]() {
                    if (finishedSeen) return;
                    if (pauseBeforeCancel) {
                        logger.writeLine(QStringLiteral("ACTION: pause"));
                        runner.pause();
                        QElapsedTimer pauseTimer;
                        pauseTimer.start();
                        while (pauseTimer.elapsed() < 300) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            QThread::msleep(10);
                        }
                    }
                    logger.writeLine(QStringLiteral("ACTION: cancel"));
                    runner.cancel();
                });
            }
        }
    });

    QObject::connect(&runner, &ProcessRunner::finished, [&](bool success, int exitCode) {
        finishedSeen = true;
        timeoutTimer.stop();
        logger.writeLine(QString("FINISHED success=%1 exitCode=%2")
                             .arg(success ? "true" : "false")
                             .arg(exitCode));
        if (!timedOut) {
            QTimer::singleShot(500, &app, &QCoreApplication::quit);
        }
    });

    runner.startDownload(args, outDir);
    return app.exec();
}
