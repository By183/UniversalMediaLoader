#include "CommandBuilder.h"
#include <QCoreApplication>
#include <QFileInfo>
#include <QDir>
#include <QStandardPaths>
#include <QRegularExpression>
#include <QUrl>
#include "EmbeddedToolsManager.h"

QString CommandBuilder::sanitizeFilename(const QString &input) {
    if (input.trimmed().isEmpty()) return QString();
    QString cleaned = input;
    static QRegularExpression invalidChars(R"([\\/:*?"<>|])");
    cleaned.replace(invalidChars, "_");
    cleaned = cleaned.trimmed();
    if (cleaned.length() > 150) {
        cleaned = cleaned.left(150).trimmed();
    }
    return cleaned;
}

QString CommandBuilder::formatTimestamp(const QString &input) {
    QString trimmed = input.trimmed();
    if (trimmed.isEmpty()) return QString();

    if (trimmed.contains(':')) {
        return trimmed;
    }

    bool ok = false;
    int minutes = trimmed.toInt(&ok);
    if (ok && minutes >= 0) {
        int hours = minutes / 60;
        int mins = minutes % 60;
        return QString::asprintf("%02d:%02d:00", hours, mins);
    }

    return trimmed;
}

QString CommandBuilder::findYtDlpCmd() {
    QString appDir = QCoreApplication::applicationDirPath();
    QString localBinary = QDir(appDir).filePath("yt-dlp.exe");
    if (QFileInfo::exists(localBinary)) {
        return QDir::toNativeSeparators(localBinary);
    }
    QString systemPath = QStandardPaths::findExecutable("yt-dlp");
    if (!systemPath.isEmpty()) {
        return QDir::toNativeSeparators(systemPath);
    }
    return "yt-dlp";
}

QString CommandBuilder::findFfmpegDir() {
    // 1. Check extracted private AppData location (%APPDATA%\UniversalMediaLoader\bin)
    QString appDataDir = EmbeddedToolsManager::getToolsDir();
    if (QFileInfo::exists(appDataDir + "/ffmpeg.exe") && QFileInfo::exists(appDataDir + "/ffprobe.exe")) {
        return QDir::toNativeSeparators(appDataDir);
    }
    // 2. Check local application directory ffmpeg/ folder
    QString appDir = QCoreApplication::applicationDirPath();
    QString localFfmpeg = QDir(appDir).filePath("ffmpeg/ffmpeg.exe");
    if (QFileInfo::exists(localFfmpeg)) {
        return QDir::toNativeSeparators(QDir(appDir).filePath("ffmpeg"));
    }
    // 3. Fallback to system PATH
    QString systemPath = QStandardPaths::findExecutable("ffmpeg");
    if (!systemPath.isEmpty()) {
        return QDir::toNativeSeparators(QFileInfo(systemPath).absolutePath());
    }
    return QString();
}

static bool isUrlHostInDomain(const QString &url, const QString &domain) {
    const QUrl parsed = QUrl::fromUserInput(url.trimmed());
    const QString host = parsed.host().toLower();
    if (host.isEmpty()) {
        return false;
    }
    const QString target = domain.toLower();
    return host == target || host.endsWith(QLatin1Char('.') + target);
}

static QString resolveApplicationDir() {
    const QString overrideDir = qEnvironmentVariable("UML_APP_DIR").trimmed();
    if (!overrideDir.isEmpty()) {
        return overrideDir;
    }
    return QCoreApplication::applicationDirPath();
}

QString CommandBuilder::findBundledJsRuntimePath() {
    const QString appDir = resolveApplicationDir();
    if (appDir.isEmpty()) {
        return QString();
    }
    const QString bundledQjs = QDir(appDir).filePath(QStringLiteral("tools/qjs.exe"));
    const QFileInfo fi(bundledQjs);
    if (fi.exists() && fi.isFile()) {
        return QDir::toNativeSeparators(fi.absoluteFilePath());
    }
    return QString();
}

bool CommandBuilder::hasDetectedJsRuntime() {
    if (!findBundledJsRuntimePath().isEmpty()) {
        return true;
    }
    if (!QStandardPaths::findExecutable(QStringLiteral("deno")).isEmpty()) {
        return true;
    }
    return !QStandardPaths::findExecutable(QStringLiteral("node")).isEmpty();
}

QString CommandBuilder::jsRuntimeArgValue() {
    // 1. Prefer the bundled QuickJS-NG runtime shipped next to UniversalMediaLoader.exe (tools/qjs.exe).
    const QString bundledQjs = findBundledJsRuntimePath();
    if (!bundledQjs.isEmpty()) {
        return QStringLiteral("quickjs:%1").arg(bundledQjs);
    }
    // 2. Fall back to Deno or Node.js on PATH (yt-dlp enables deno by default).
    if (!QStandardPaths::findExecutable(QStringLiteral("deno")).isEmpty()) {
        return QString();
    }
    const QString nodePath = QStandardPaths::findExecutable(QStringLiteral("node"));
    if (!nodePath.isEmpty()) {
        return QStringLiteral("node:%1").arg(QDir::toNativeSeparators(nodePath));
    }
    return QString();
}

QStringList CommandBuilder::buildCommand(
    const QString &url,
    const QString &quality,
    DownloadMode mode,
    const QString &outputDir,
    const QString &customName,
    const QString &timeStart,
    const QString &timeEnd
) {
    QStringList args;

    args << findYtDlpCmd();

    args << "--newline";
    args << "--progress";
    args << "--no-cache-dir";
    // Force UTF-8 stdout: the frozen yt-dlp.exe ignores PYTHONIOENCODING and would print paths in the
    // ANSI code page, dropping characters (e.g. "Café" -> "Cafe"); cleanup relies on exact reported paths.
    args << "--encoding" << "utf-8";
    const QString jsRuntime = jsRuntimeArgValue();
    if (!jsRuntime.isEmpty()) {
        if (jsRuntime.startsWith(QStringLiteral("quickjs:"), Qt::CaseInsensitive)) {
            // yt-dlp enables "deno" by default at higher priority than "quickjs"; clear defaults
            // first so the bundled QuickJS-NG runtime is preferred even if deno is on PATH.
            args << "--no-js-runtimes";
        }
        args << "--js-runtimes" << jsRuntime;
    }
    args << "--user-agent" << "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36";
    args << "--add-header" << "Accept-Language: en-US,en;q=0.9";
    args << "--add-header" << "Sec-Fetch-Mode: navigate";

    bool isTikTok = isUrlHostInDomain(url, QStringLiteral("tiktok.com"));
    bool isTwitch = isUrlHostInDomain(url, QStringLiteral("twitch.tv"));

    if (isTwitch) {
        args << "--concurrent-fragments" << "10";
    }

    if (mode == DownloadMode::Thumbnail) {
        args << "--write-thumbnail";
        args << "--skip-download";
        args << "--convert-thumbnails" << "jpg";
    } else {
        // Disable thumbnail downloading and embedding for TikTok audio downloads to prevent extra standalone image files
        if (isTikTok && mode == DownloadMode::Audio) {
            args << "--no-write-thumbnail";
            args << "--no-embed-thumbnail";
        } else {
            args << "--convert-thumbnails" << "jpg";
            args << "--embed-thumbnail";
        }
    }

    QString ffmpegDir = findFfmpegDir();
    if (!ffmpegDir.isEmpty()) {
        args << "--ffmpeg-location" << ffmpegDir;
    }

    QString cropSuffix;
    if (mode != DownloadMode::Thumbnail) {
        // Time-cropping section handling
        QString formattedStart = formatTimestamp(timeStart);
        QString formattedEnd = formatTimestamp(timeEnd);

        if (!formattedStart.isEmpty() || !formattedEnd.isEmpty()) {
            QString startSpec = formattedStart.isEmpty() ? "00:00:00" : formattedStart;
            QString endSpec = formattedEnd.isEmpty() ? "inf" : formattedEnd;
            args << "--download-sections" << QString("*%1-%2").arg(startSpec, endSpec);
            args << "--force-keyframes-at-cuts";
            if (mode == DownloadMode::Video) {
                // Scope FFmpeg post-processor flags to Merger so video/crop flags do not leak
                // into ThumbnailsConvertor or EmbedThumbnail.
                args << "--postprocessor-args"
                     << "Merger+ffmpeg:-avoid_negative_ts make_zero -fflags +genpts -async 1 -fps_mode cfr";
            }

            // Build a Windows-safe range suffix so cropped downloads do not collide with full downloads.
            QString safeStart = startSpec;
            safeStart.replace(':', '-');
            safeStart = sanitizeFilename(safeStart);
            QString safeEnd = formattedEnd.isEmpty() ? QStringLiteral("end") : formattedEnd;
            safeEnd.replace(':', '-');
            safeEnd = sanitizeFilename(safeEnd);
            cropSuffix = QStringLiteral(" [%1_%2]").arg(safeStart, safeEnd);
        }

        if (mode == DownloadMode::Audio) {
            args << "-x" << "--audio-format" << "mp3" << "--audio-quality" << "0";
        } else {
            const QString normalizedQuality = quality.trimmed();
            if (normalizedQuality.compare(QStringLiteral("max"), Qt::CaseInsensitive) == 0 ||
                normalizedQuality.compare(QString::fromUtf8("Макс"), Qt::CaseInsensitive) == 0) {
                args << "-f" << "bestvideo+bestaudio/best";
            } else if (normalizedQuality == "1080p") {
                args << "-f" << "bestvideo[height<=1080]+bestaudio/best[height<=1080]/best";
            } else if (normalizedQuality == "720p") {
                args << "-f" << "bestvideo[height<=720]+bestaudio/best[height<=720]/best";
            } else if (normalizedQuality == "480p") {
                args << "-f" << "bestvideo[height<=480]+bestaudio/best[height<=480]/best";
            } else if (normalizedQuality == "360p") {
                args << "-f" << "bestvideo[height<=360]+bestaudio/best[height<=360]/best";
            } else {
                args << "-f" << "bestvideo+bestaudio/best";
            }
            // Prioritize highest resolution within the selected height cap, then fps,
            // direct protocols (https/DASH over fragmented-MP4 HLS to preserve video on crop), and bitrate.
            args << "-S" << "res,fps,proto,br";
            args << "--merge-output-format" << "mp4";
        }
    }

    QString sanitized = sanitizeFilename(customName);
    QString outputTemplate;

    if (!sanitized.isEmpty()) {
        if (mode == DownloadMode::Thumbnail) {
            outputTemplate = QDir(outputDir).filePath(sanitized + "_preview.%(ext)s");
        } else {
            outputTemplate = QDir(outputDir).filePath(sanitized + ".%(ext)s");
        }
    } else {
        // Cap %(title)s to 120 Unicode characters to avoid Windows MAX_PATH failures on long
        // third-party post titles while keeping height, crop-range, and _preview suffixes intact.
        if (mode == DownloadMode::Thumbnail) {
            outputTemplate = QDir(outputDir).filePath("%(title).120s_preview.%(ext)s");
        } else if (mode == DownloadMode::Audio) {
            outputTemplate = QDir(outputDir).filePath("%(title).120s" + cropSuffix + ".%(ext)s");
        } else {
            outputTemplate = QDir(outputDir).filePath("%(title).120s%(height& [{}p]|)s" + cropSuffix + ".%(ext)s");
        }
    }

    outputTemplate = QDir::toNativeSeparators(outputTemplate);
    args << "-o" << outputTemplate;

    // Clean TikTok tracking URL parameters (e.g. ?is_from_webapp=1&sender_device=pc)
    QString targetUrl = url.trimmed();
    if (isTikTok) {
        int qIdx = targetUrl.indexOf('?');
        if (qIdx != -1) {
            targetUrl = targetUrl.left(qIdx);
        }
    }

    args << targetUrl;

    return args;
}
