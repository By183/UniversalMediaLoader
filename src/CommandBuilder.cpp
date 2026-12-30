#include "CommandBuilder.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QDir>
#include <QStandardPaths>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>
#include <cmath>
#ifdef _WIN32
#include <windows.h>
#endif
#include "EmbeddedToolsManager.h"
#include "EngineUpdater.h"

namespace {

bool isUrlHostInDomain(const QString &url, const QString &domain) {
    const QUrl parsed = QUrl::fromUserInput(url.trimmed());
    const QString host = parsed.host().toLower();
    if (host.isEmpty()) {
        return false;
    }
    const QString target = domain.toLower();
    return host == target || host.endsWith(QLatin1Char('.') + target);
}

QString resolveApplicationDir() {
#ifdef UML_ALLOW_TEST_OVERRIDES
    const QString overrideDir = qEnvironmentVariable("UML_APP_DIR").trimmed();
    if (!overrideDir.isEmpty()) {
        return overrideDir;
    }
#endif
    return QCoreApplication::applicationDirPath();
}

QString normalizeTargetUrl(const QString &url) {
    QString targetUrl = url.trimmed();
    if (isUrlHostInDomain(targetUrl, QStringLiteral("tiktok.com"))) {
        QUrl parsed(targetUrl);
        if (parsed.isValid() && parsed.hasQuery()) {
            const QUrlQuery inQuery(parsed);
            QUrlQuery keptQuery;
            const auto items = inQuery.queryItems(QUrl::FullyEncoded);
            for (const auto &pair : items) {
                if (pair.first.compare(QStringLiteral("item_id"), Qt::CaseInsensitive) == 0 ||
                    pair.first.compare(QStringLiteral("video_id"), Qt::CaseInsensitive) == 0 ||
                    pair.first.compare(QStringLiteral("aweme_id"), Qt::CaseInsensitive) == 0) {
                    keptQuery.addQueryItem(pair.first, pair.second);
                }
            }
            if (keptQuery.isEmpty()) {
                parsed.setQuery(QString());
            } else {
                parsed.setQuery(keptQuery);
            }
            targetUrl = parsed.toString(QUrl::FullyEncoded);
        }
    }
    return targetUrl;
}

QString normalizeQualityToken(const QString &quality) {
    const QString trimmed = quality.trimmed();
    if (trimmed == QStringLiteral("1080p") ||
        trimmed == QStringLiteral("720p") ||
        trimmed == QStringLiteral("480p") ||
        trimmed == QStringLiteral("360p")) {
        return trimmed;
    }
    return QStringLiteral("max");
}

QString buildCappedVideoFormatSelector(int cap) {
    // Apply the resolution cap to the SHORTER side:
    // - landscape/square (aspect_ratio >= 1): height <= cap (landscape never exceeds cap)
    // - vertical (aspect_ratio < 1, e.g. 1080x1920 Shorts/TikTok): width <= cap
    // - single known dimension: enforce cap on the known dimension
    // - unknown dimensions (e.g. direct MP4): allow only when neither known dimension exceeds cap
    return QStringLiteral(
        "bestvideo[aspect_ratio>=1][height<=%1]+bestaudio/"
        "bestvideo[aspect_ratio<1][width<=%1]+bestaudio/"
        "bestvideo[height<=%1][width<=?%1]+bestaudio/"
        "bestvideo[width<=%1][height<=?%1]+bestaudio/"
        "best[aspect_ratio>=1][height<=%1]/"
        "best[aspect_ratio<1][width<=%1]/"
        "best[height<=?%1][width<=?%1]")
        .arg(cap);
}

int effectiveOutputDirLength(const QString &outputDir) {
    if (outputDir.trimmed().isEmpty()) {
        return 0;
    }
    QString nativeDir = QDir::toNativeSeparators(QDir::cleanPath(QDir::fromNativeSeparators(outputDir)));
    while (nativeDir.length() > 3 && nativeDir.endsWith(QLatin1Char('\\'))) {
        nativeDir.chop(1);
    }
    int bestLen = nativeDir.length();
#ifdef _WIN32
    if (bestLen > 120) {
        std::wstring wideQuery = nativeDir.toStdWString();
        if (wideQuery.rfind(L"\\\\?\\", 0) != 0) {
            if (wideQuery.rfind(L"\\\\", 0) == 0) {
                wideQuery = L"\\\\?\\UNC\\" + wideQuery.substr(2);
            } else if (wideQuery.size() >= 2 && wideQuery[1] == L':') {
                wideQuery = L"\\\\?\\" + wideQuery;
            }
        }
        const DWORD needed = GetShortPathNameW(wideQuery.c_str(), nullptr, 0);
        if (needed > 0) {
            std::wstring shortBuf(needed, L'\0');
            const DWORD written = GetShortPathNameW(wideQuery.c_str(), shortBuf.data(), needed);
            if (written > 0 && written < needed) {
                shortBuf.resize(written);
                if (shortBuf.rfind(L"\\\\?\\UNC\\", 0) == 0) {
                    shortBuf = L"\\\\" + shortBuf.substr(8);
                } else if (shortBuf.rfind(L"\\\\?\\", 0) == 0) {
                    shortBuf = shortBuf.substr(4);
                }
                if (static_cast<int>(shortBuf.size()) < bestLen) {
                    bestLen = static_cast<int>(shortBuf.size());
                }
            }
        }
    }
#endif
    return bestLen;
}

} // namespace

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

QString CommandBuilder::escapeOutputTemplateLiteral(const QString &literal) {
    QString escaped = literal;
    escaped.replace(QLatin1Char('%'), QStringLiteral("%%"));
    return escaped;
}

int CommandBuilder::computeMaxStemLength(const QString &outputDir, int fixedSuffixChars, int defaultCap) {
    // Reserve budget inside Windows MAX_PATH (260 including NUL) for the extra per-job staging
    // folder ("\.uml_<12hex>_99\" = 21 chars), fixed template suffixes, and yt-dlp/ffmpeg
    // temporary extensions (".f999.mp4.part-Frag9999" / ".keyframes.temp.webm" = 24 chars),
    // because embedded ffmpeg.exe is not longPathAware.
    static constexpr int kMaxPathSafeLimit = 259;
    static constexpr int kStagingDirReserve = 19;
    static constexpr int kTempExtReserve = 22;
    static constexpr int kMinStemChars = 8;

    const int dirLen = effectiveOutputDirLength(outputDir);
    const int budget = kMaxPathSafeLimit - dirLen - kStagingDirReserve - qMax(0, fixedSuffixChars) - kTempExtReserve;
    return qBound(kMinStemChars, budget, qMax(kMinStemChars, defaultCap));
}

bool CommandBuilder::hasEnoughDiskSpace(qint64 bytesAvailable, qint64 minRequiredBytes) {
    if (bytesAvailable < 0) {
        return true;
    }
    return bytesAvailable >= minRequiredBytes;
}

bool CommandBuilder::parseTimestampToSeconds(const QString &input, double &outSeconds, QString *outFormatted) {
    const QString s = input.trimmed();
    if (s.isEmpty()) {
        return false;
    }

    if (!s.contains(QLatin1Char(':'))) {
        QString normalized = s;
        normalized.replace(QLatin1Char(','), QLatin1Char('.'));
        static const QRegularExpression rxMinutes(QStringLiteral(R"(^\d+(?:\.\d+)?$)"));
        if (!rxMinutes.match(normalized).hasMatch()) {
            return false;
        }
        bool ok = false;
        const double mins = normalized.toDouble(&ok);
        if (!ok || !std::isfinite(mins) || mins < 0.0 || mins > 10080.0) {
            return false;
        }
        outSeconds = mins * 60.0;
        if (outFormatted) {
            const double rounded = std::round(outSeconds);
            if (std::abs(outSeconds - rounded) < 1e-4) {
                const qint64 totalInt = static_cast<qint64>(rounded);
                const int hh = static_cast<int>(totalInt / 3600);
                const int mm = static_cast<int>((totalInt % 3600) / 60);
                const int ss = static_cast<int>(totalInt % 60);
                *outFormatted = QString::asprintf("%02d:%02d:%02d", hh, mm, ss);
            } else {
                const qint64 totalInt = static_cast<qint64>(std::floor(outSeconds));
                const int hh = static_cast<int>(totalInt / 3600);
                const int mm = static_cast<int>((totalInt % 3600) / 60);
                const double secPart = outSeconds - static_cast<double>(hh * 3600 + mm * 60);
                QString secStr = QString::asprintf("%06.3f", secPart);
                while (secStr.endsWith(QLatin1Char('0')) && !secStr.endsWith(QStringLiteral(".0"))) {
                    secStr.chop(1);
                }
                *outFormatted = QStringLiteral("%1:%2:%3")
                    .arg(hh, 2, 10, QLatin1Char('0'))
                    .arg(mm, 2, 10, QLatin1Char('0'))
                    .arg(secStr);
            }
        }
        return true;
    }

    static const QRegularExpression rxMMSS(QStringLiteral(R"(^(\d{1,5}):(\d{1,2}(?:\.\d{1,3})?)$)"));
    QRegularExpressionMatch m = rxMMSS.match(s);
    if (m.hasMatch()) {
        bool mmOk = false;
        const int mm = m.captured(1).toInt(&mmOk);
        const double ss = m.captured(2).toDouble();
        if (!mmOk || mm < 0 || mm > 10080 || !std::isfinite(ss) || ss < 0.0 || ss >= 60.0) {
            return false;
        }
        const double totalSec = static_cast<double>(mm) * 60.0 + ss;
        if (totalSec > 168.0 * 3600.0) {
            return false;
        }
        outSeconds = totalSec;
        if (outFormatted) {
            if (mm < 60) {
                *outFormatted = s;
            } else {
                const int hh = mm / 60;
                const int remMm = mm % 60;
                QString secToken = m.captured(2);
                const int dotIdx = secToken.indexOf(QLatin1Char('.'));
                const int wholeDigits = (dotIdx >= 0) ? dotIdx : secToken.length();
                if (wholeDigits == 1) {
                    secToken.prepend(QLatin1Char('0'));
                }
                *outFormatted = QStringLiteral("%1:%2:%3")
                    .arg(hh, 2, 10, QLatin1Char('0'))
                    .arg(remMm, 2, 10, QLatin1Char('0'))
                    .arg(secToken);
            }
        }
        return true;
    }

    static const QRegularExpression rxHHMMSS(QStringLiteral(R"(^(\d{1,3}):(\d{1,2}):(\d{1,2}(?:\.\d{1,3})?)$)"));
    m = rxHHMMSS.match(s);
    if (m.hasMatch()) {
        const int hh = m.captured(1).toInt();
        const int mm = m.captured(2).toInt();
        const double ss = m.captured(3).toDouble();
        if (hh < 0 || hh > 168 || mm < 0 || mm >= 60 || !std::isfinite(ss) || ss < 0.0 || ss >= 60.0) {
            return false;
        }
        outSeconds = static_cast<double>(hh) * 3600.0 + static_cast<double>(mm) * 60.0 + ss;
        if (outFormatted) {
            *outFormatted = s;
        }
        return true;
    }

    return false;
}

bool CommandBuilder::validateCropTimestamps(const QString &timeStart, const QString &timeEnd, QString *errorMessage) {
    const QString s = timeStart.trimmed();
    const QString e = timeEnd.trimmed();
    if (s.isEmpty() && e.isEmpty()) {
        return true;
    }

    double startSec = 0.0;
    if (!s.isEmpty() && !parseTimestampToSeconds(s, startSec)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("⚠  Некорректное время «От» — укажите минуты (например 5) или чч:мм:сс (например 00:01:30)");
        }
        return false;
    }

    double endSec = -1.0;
    if (!e.isEmpty() && !parseTimestampToSeconds(e, endSec)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("⚠  Некорректное время «До» — укажите минуты (например 10) или чч:мм:сс (например 00:05:00)");
        }
        return false;
    }

    if (!e.isEmpty() && endSec <= startSec) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("⚠  Время окончания обрезки («До») должно быть больше времени начала («От»)");
        }
        return false;
    }

    return true;
}

QString CommandBuilder::formatTimestamp(const QString &input) {
    double secs = 0.0;
    QString formatted;
    if (parseTimestampToSeconds(input, secs, &formatted)) {
        return formatted;
    }
    return QString();
}

QString CommandBuilder::findYtDlpCmd() {
    QString appDir = resolveApplicationDir();
    QString localBinary = QDir(appDir).filePath("yt-dlp.exe");
    const QFileInfo localInfo(localBinary);
    if (!localInfo.exists() || localInfo.size() <= 0) {
        EngineUpdater::recoverFromBackupIfNeeded(appDir);
    }
    if (QFileInfo::exists(localBinary) && QFileInfo(localBinary).size() > 0) {
        return QDir::toNativeSeparators(localBinary);
    }
    QString systemPath = QStandardPaths::findExecutable("yt-dlp");
    if (!systemPath.isEmpty()) {
        return QDir::toNativeSeparators(systemPath);
    }
    return "yt-dlp";
}

QString CommandBuilder::findFfmpegDir() {
    auto hasBothTools = [](const QString &dirPath) -> bool {
        if (dirPath.isEmpty()) {
            return false;
        }
        const QFileInfo ff(QDir(dirPath).filePath(QStringLiteral("ffmpeg.exe")));
        const QFileInfo fp(QDir(dirPath).filePath(QStringLiteral("ffprobe.exe")));
        return ff.exists() && ff.isFile() && fp.exists() && fp.isFile();
    };

    const QString appDir = resolveApplicationDir();
    if (!appDir.isEmpty()) {
        // 1. Primary release layout: <appDir>/tools/ffmpeg.exe + ffprobe.exe
        const QString appToolsDir = QDir(appDir).filePath(QStringLiteral("tools"));
        if (hasBothTools(appToolsDir)) {
            return QDir::toNativeSeparators(appToolsDir);
        }
        // 2. Local dev/source-tree layout: <appDir>/ffmpeg/ffmpeg.exe + ffprobe.exe
        const QString appFfmpegDir = QDir(appDir).filePath(QStringLiteral("ffmpeg"));
        if (hasBothTools(appFfmpegDir)) {
            return QDir::toNativeSeparators(appFfmpegDir);
        }
    }

    // 3. Legacy v2.0.1 %APPDATA%\UniversalMediaLoader\bin (or UML_TOOLS_DIR in test builds) — strictly read-only
    const QString legacyToolsDir = EmbeddedToolsManager::peekToolsDirPath();
    if (hasBothTools(legacyToolsDir)) {
        return QDir::toNativeSeparators(legacyToolsDir);
    }

    // 4. Fallback to system PATH
    const QString systemPath = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (!systemPath.isEmpty()) {
        return QDir::toNativeSeparators(QFileInfo(systemPath).absolutePath());
    }
    return QString();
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

QString CommandBuilder::computeJobKey(
    const QString &url,
    const QString &quality,
    DownloadMode mode,
    const QString &customName,
    const QString &timeStart,
    const QString &timeEnd
) {
    const QString targetUrl = normalizeTargetUrl(url);
    const QString modeStr = (mode == DownloadMode::Audio)
        ? QStringLiteral("audio")
        : ((mode == DownloadMode::Thumbnail) ? QStringLiteral("thumbnail") : QStringLiteral("video"));
    const QString normQuality = normalizeQualityToken(quality);

    QString cropSpec;
    if (mode != DownloadMode::Thumbnail && validateCropTimestamps(timeStart, timeEnd)) {
        const QString formattedStart = formatTimestamp(timeStart);
        const QString formattedEnd = formatTimestamp(timeEnd);
        if (!formattedStart.isEmpty() || !formattedEnd.isEmpty()) {
            const QString startSpec = formattedStart.isEmpty() ? QStringLiteral("00:00:00") : formattedStart;
            const QString endSpec = formattedEnd.isEmpty() ? QStringLiteral("inf") : formattedEnd;
            cropSpec = QStringLiteral("*%1-%2").arg(startSpec, endSpec);
        }
    }

    const QString normName = sanitizeFilename(customName);
    const QString canonical = targetUrl + QLatin1Char('\n')
                            + modeStr + QLatin1Char('\n')
                            + normQuality + QLatin1Char('\n')
                            + cropSpec + QLatin1Char('\n')
                            + normName;
    const QByteArray digest = QCryptographicHash::hash(canonical.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QString::fromLatin1(digest.left(12)).toLower();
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

    // Ignore user/system yt-dlp config files (e.g. --quiet, -o, -P, -i) so app invariants hold,
    // and refuse overwriting existing files as defense-in-depth alongside per-job staging.
    args << "--ignore-config";
    args << "--no-overwrites";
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
        // Time-cropping section handling (only when timestamps are valid and end > start)
        const bool cropValid = validateCropTimestamps(timeStart, timeEnd);
        const QString formattedStart = cropValid ? formatTimestamp(timeStart) : QString();
        const QString formattedEnd = cropValid ? formatTimestamp(timeEnd) : QString();

        if (!formattedStart.isEmpty() || !formattedEnd.isEmpty()) {
            QString startSpec = formattedStart.isEmpty() ? "00:00:00" : formattedStart;
            QString endSpec = formattedEnd.isEmpty() ? "inf" : formattedEnd;
            args << "--download-sections" << QString("*%1-%2").arg(startSpec, endSpec);
            args << "--force-keyframes-at-cuts";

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
                args << "-f" << buildCappedVideoFormatSelector(1080);
            } else if (normalizedQuality == "720p") {
                args << "-f" << buildCappedVideoFormatSelector(720);
            } else if (normalizedQuality == "480p") {
                args << "-f" << buildCappedVideoFormatSelector(480);
            } else if (normalizedQuality == "360p") {
                args << "-f" << buildCappedVideoFormatSelector(360);
            } else {
                args << "-f" << "bestvideo+bestaudio/best";
            }
            // Prioritize highest resolution within the selected height cap, then fps,
            // direct protocols, MP4-compatible AAC (m4a) audio over Opus, and bitrate.
            args << "-S" << "res,fps,proto,aext:m4a,br";
            args << "--merge-output-format" << "mp4";
        }
    }

    QString sanitized = sanitizeFilename(customName);
    QString outputTemplate;

    if (!sanitized.isEmpty()) {
        // Reserve space for optional playlist index ("_9999") and "_preview" suffix within MAX_PATH,
        // then escape literal '%' so yt-dlp never expands user text as template fields.
        const int customFixedSuffix = (mode == DownloadMode::Thumbnail) ? 13 : 5;
        const int maxCustomLen = computeMaxStemLength(outputDir, customFixedSuffix, 150);
        if (sanitized.length() > maxCustomLen) {
            sanitized = sanitized.left(maxCustomLen).trimmed();
        }
        const QString escaped = escapeOutputTemplateLiteral(sanitized);
        if (mode == DownloadMode::Thumbnail) {
            outputTemplate = QDir(outputDir).filePath(escaped + QStringLiteral("%(playlist_index&_{}|)s_preview.%(ext)s"));
        } else {
            outputTemplate = QDir(outputDir).filePath(escaped + QStringLiteral("%(playlist_index&_{}|)s.%(ext)s"));
        }
    } else {
        // Dynamically cap %(title)s (up to 120 Unicode chars on normal paths) so staging dir +
        // title + height/crop/_preview suffixes + temp extensions stay under Windows MAX_PATH.
        const int autoFixedSuffix = (mode == DownloadMode::Thumbnail)
            ? 8
            : ((mode == DownloadMode::Audio) ? cropSuffix.length() : (8 + cropSuffix.length()));
        const int titleCap = computeMaxStemLength(outputDir, autoFixedSuffix, 120);
        const QString titleField = QStringLiteral("%(title).%1s").arg(titleCap);

        if (mode == DownloadMode::Thumbnail) {
            outputTemplate = QDir(outputDir).filePath(titleField + QStringLiteral("_preview.%(ext)s"));
        } else if (mode == DownloadMode::Audio) {
            outputTemplate = QDir(outputDir).filePath(titleField + cropSuffix + QStringLiteral(".%(ext)s"));
        } else {
            outputTemplate = QDir(outputDir).filePath(titleField + QStringLiteral("%(height& [{}p]|)s") + cropSuffix + QStringLiteral(".%(ext)s"));
        }
    }

    outputTemplate = QDir::toNativeSeparators(outputTemplate);
    args << "-o" << outputTemplate;
    args << normalizeTargetUrl(url);

    return args;
}
