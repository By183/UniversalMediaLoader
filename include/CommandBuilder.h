#ifndef COMMANDBUILDER_H
#define COMMANDBUILDER_H

#include <QString>
#include <QStringList>

enum class DownloadMode {
    Video,
    Audio,
    Thumbnail
};

class CommandBuilder {
public:
    static constexpr qint64 kMinFreeDiskBytes = 50LL * 1024 * 1024;

    static QString sanitizeFilename(const QString &input);
    static QString escapeOutputTemplateLiteral(const QString &literal);
    static int computeMaxStemLength(const QString &outputDir, int fixedSuffixChars, int defaultCap);
    static bool hasEnoughDiskSpace(qint64 bytesAvailable, qint64 minRequiredBytes = kMinFreeDiskBytes);
    static bool parseTimestampToSeconds(const QString &input, double &outSeconds, QString *outFormatted = nullptr);
    static bool validateCropTimestamps(const QString &timeStart, const QString &timeEnd, QString *errorMessage = nullptr);
    static QString formatTimestamp(const QString &input);

    static QString findYtDlpCmd();
    static QString findFfmpegDir();
    static QString findBundledJsRuntimePath();
    static bool hasDetectedJsRuntime();
    static QString jsRuntimeArgValue();

    static QString computeJobKey(
        const QString &url,
        const QString &quality,
        DownloadMode mode,
        const QString &customName = QString(),
        const QString &timeStart = QString(),
        const QString &timeEnd = QString()
    );

    static QStringList buildCommand(
        const QString &url,
        const QString &quality,
        DownloadMode mode,
        const QString &outputDir,
        const QString &customName = QString(),
        const QString &timeStart = QString(),
        const QString &timeEnd = QString()
    );
};

#endif // COMMANDBUILDER_H
