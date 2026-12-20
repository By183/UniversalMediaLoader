#include "DownloadProgressAggregator.h"
#include <QFileInfo>
#include <QRegularExpression>
#include <QtMath>

namespace {

// yt-dlp prints separate video/audio streams before merging as "<name>.f137.mp4", "<name>.f140-drc.m4a"
bool isIntermediateStreamFile(const QString &path) {
    static const QRegularExpression rx(R"(\.f\d+(?:-[0-9A-Za-z]+)?\.[0-9A-Za-z]+$)");
    return rx.match(QFileInfo(path).fileName()).hasMatch();
}

// Parse seconds from yt-dlp's "Downloading 1 time ranges: 15.0-105.0" or "300.0-inf"
double parseRangeSeconds(const QString &str) {
    const QString trimmed = str.trimmed();
    if (trimmed.isEmpty() ||
        trimmed.compare("inf", Qt::CaseInsensitive) == 0 ||
        trimmed.compare("infinity", Qt::CaseInsensitive) == 0) {
        return -1.0;
    }
    if (trimmed.contains(':')) {
        const QStringList parts = trimmed.split(':');
        if (parts.size() == 3) {
            return parts[0].toDouble() * 3600.0 + parts[1].toDouble() * 60.0 + parts[2].toDouble();
        }
        if (parts.size() == 2) {
            return parts[0].toDouble() * 60.0 + parts[1].toDouble();
        }
        return -1.0;
    }
    bool ok = false;
    const double secs = trimmed.toDouble(&ok);
    return (ok && secs >= 0.0) ? secs : -1.0;
}

} // namespace

static double parseTimeToSeconds(const QString &tsStr) {
    if (tsStr.trimmed().isEmpty()) return -1.0;
    QString str = tsStr.trimmed();

    if (str.compare("inf", Qt::CaseInsensitive) == 0 || str.compare("infinity", Qt::CaseInsensitive) == 0) {
        return -1.0;
    }

    if (!str.contains(':')) {
        bool ok = false;
        double mins = str.toDouble(&ok);
        if (ok && mins >= 0) {
            return mins * 60.0;
        }
        return -1.0;
    }

    QStringList parts = str.split(':');
    if (parts.size() == 3) {
        return parts[0].toDouble() * 3600.0 + parts[1].toDouble() * 60.0 + parts[2].toDouble();
    }
    if (parts.size() == 2) {
        return parts[0].toDouble() * 60.0 + parts[1].toDouble();
    }
    return -1.0;
}

static QString formatSeconds(double totalSecs) {
    if (totalSecs <= 0) return "00:00";
    int s = static_cast<int>(totalSecs);
    int h = s / 3600;
    int m = (s % 3600) / 60;
    int sec = s % 60;
    if (h > 0) {
        return QString::asprintf("%02d:%02d:%02d", h, m, sec);
    }
    return QString::asprintf("%02d:%02d", m, sec);
}

DownloadProgressAggregator::DownloadProgressAggregator() {
    reset();
}

void DownloadProgressAggregator::resetItemState() {
    m_currentStreamIndex = -1;
    m_expectedStreams = 1;
    m_streams.clear();
    m_itemMaxPercentage = 0.0;
    m_streamStartBasePct = 0.0;
}

void DownloadProgressAggregator::reset() {
    m_currentPlaylistIndex = -1;
    resetItemState();
    m_cropStartSeconds = -1.0;
    m_cropEndSeconds = -1.0;
    m_cropDurationSeconds = -1.0;
    m_isAudioOnly = false;
    m_isTwitchContext = false;
}

bool DownloadProgressAggregator::hasActiveCrop() const {
    return m_cropDurationSeconds > 0.0 || m_cropStartSeconds >= 0.0 || m_cropEndSeconds > 0.0;
}

void DownloadProgressAggregator::setCropRange(double startSecs, double endSecs) {
    m_cropStartSeconds = startSecs;
    m_cropEndSeconds = endSecs;
    if (endSecs > startSecs && startSecs >= 0) {
        m_cropDurationSeconds = endSecs - startSecs;
    } else {
        m_cropDurationSeconds = -1.0;
    }
}

double DownloadProgressAggregator::parseBytes(const QString &sizeStr) {
    if (sizeStr.isEmpty()) return 0.0;
    QString str = sizeStr.trimmed();

    double factor = 1.0;
    if (str.endsWith("GiB", Qt::CaseInsensitive) || str.endsWith("GB", Qt::CaseInsensitive)) {
        factor = 1024.0 * 1024.0 * 1024.0;
    } else if (str.endsWith("MiB", Qt::CaseInsensitive) || str.endsWith("MB", Qt::CaseInsensitive)) {
        factor = 1024.0 * 1024.0;
    } else if (str.endsWith("KiB", Qt::CaseInsensitive) || str.endsWith("KB", Qt::CaseInsensitive)) {
        factor = 1024.0;
    } else if (str.endsWith("B", Qt::CaseInsensitive)) {
        factor = 1.0;
    }

    QString numPart;
    for (QChar c : str) {
        if (c.isDigit() || c == '.') {
            numPart.append(c);
        }
    }
    return numPart.toDouble() * factor;
}

QString DownloadProgressAggregator::formatBytes(double bytes) {
    if (bytes >= 1024.0 * 1024.0 * 1024.0) {
        return QString("%1 GiB").arg(bytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
    }
    if (bytes >= 1024.0 * 1024.0) {
        return QString("%1 MiB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 2);
    }
    if (bytes >= 1024.0) {
        return QString("%1 KiB").arg(bytes / 1024.0, 0, 'f', 1);
    }
    return QString("%1 B").arg(bytes, 0, 'f', 0);
}

ParsedProgress DownloadProgressAggregator::processLine(const QString &line) {
    if (line.contains("[twitch", Qt::CaseInsensitive)) {
        m_isTwitchContext = true;
    }
    ParsedProgress parsed = ProgressParser::parseLine(line, m_isTwitchContext);

    // 0. Playlist item boundary: reset per-item progress state exactly once per new playlist index
    static QRegularExpression rxPlayItem(
        R"(\[download\]\s+Downloading\s+(?:video|item|file)\s+(\d+)\s+of\s+(\d+))",
        QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatch playMatch = rxPlayItem.match(line);
    if (playMatch.hasMatch()) {
        const int itemIndex = playMatch.captured(1).toInt();
        if (itemIndex != m_currentPlaylistIndex) {
            m_currentPlaylistIndex = itemIndex;
            resetItemState();
            parsed.hasPercentage = true;
            parsed.percentage = 0.0;
            parsed.isIndeterminate = false;
        }
        return parsed;
    }

    // 0.5 Expected stream count for this item: "[info] <id>: Downloading 1 format(s): 230+258"
    static QRegularExpression rxFormats(
        R"(\[info\].*?:\s+Downloading\s+\d+\s+format\(s\):\s*([^\s,]+))",
        QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatch fmtMatch = rxFormats.match(line);
    if (fmtMatch.hasMatch() && !hasActiveCrop() && !m_isAudioOnly) {
        const int streamCount = fmtMatch.captured(1).split('+', Qt::SkipEmptyParts).size();
        if (streamCount > 1) {
            m_expectedStreams = streamCount;
        }
    }

    // 1. Track crop range from yt-dlp time ranges output: [info] ... Downloading 1 time ranges: 15.0-105.0 or 300.0-inf
    static QRegularExpression rxTimeRanges(
        R"(Downloading\s+\d+\s+time\s+ranges:\s*(\d+(?:\.\d+)?)-(\S+))",
        QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatch rangeMatch = rxTimeRanges.match(line);
    if (rangeMatch.hasMatch()) {
        double startSec = parseRangeSeconds(rangeMatch.captured(1));
        double endSec = parseRangeSeconds(rangeMatch.captured(2));
        setCropRange(startSec, endSec);
        // yt-dlp's FFmpegFD muxes video+audio in a single cropped Destination pass
        m_expectedStreams = 1;
    }

    // 2. Track crop range from app launch log: Обрезка фрагмента: От 15 До конец / 45
    static QRegularExpression rxCropInfo(
        R"(Обрезка\s+фрагмента:\s+От\s+(\S+)\s+До\s+(\S+))",
        QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatch cropMatch = rxCropInfo.match(line);
    if (cropMatch.hasMatch()) {
        double startSec = parseTimeToSeconds(cropMatch.captured(1));
        double endSec = parseTimeToSeconds(cropMatch.captured(2));
        setCropRange(startSec, endSec);
        m_expectedStreams = 1;
    }

    // 3. Track crop range from --download-sections args: --download-sections *00:15:00-inf
    static QRegularExpression rxSectionInfo(
        R"(--download-sections\s+\*(\S+)-(\S+))",
        QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatch secMatch = rxSectionInfo.match(line);
    if (secMatch.hasMatch()) {
        double startSec = parseTimeToSeconds(secMatch.captured(1));
        double endSec = parseTimeToSeconds(secMatch.captured(2));
        setCropRange(startSec, endSec);
        m_expectedStreams = 1;
    }

    // Override generic prompt with crop-specific or neutral stream prompt
    if (line.contains("Press [q] to stop", Qt::CaseInsensitive)) {
        parsed.type = ProgressType::GenericInfo;
        parsed.isIndeterminate = true;
        if (hasActiveCrop()) {
            parsed.statusMessage = m_isAudioOnly
                ? "✂  Вырезание фрагмента аудио (обработка ffmpeg)..."
                : "✂  Вырезание фрагмента видео (обработка ffmpeg)...";
        } else {
            parsed.statusMessage = "⏳  Загрузка потока (обработка ffmpeg)...";
        }
        return parsed;
    }

    // Independent fail-safe FFmpeg time and speed extraction
    static QRegularExpression rxTime(
        R"(time=\s*([0-9]+:[0-9]+:[0-9]+(?:\.[0-9]+)?|[0-9]+:[0-9]+(?:\.[0-9]+)?))",
        QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression rxSpeed(
        R"(speed=\s*([0-9.]+\s*x))",
        QRegularExpression::CaseInsensitiveOption);

    QRegularExpressionMatch tMatch = rxTime.match(line);
    if (tMatch.hasMatch()) {
        QString timeStr = tMatch.captured(1);
        double currentSecs = parseTimeToSeconds(timeStr);

        QString speedStr;
        QRegularExpressionMatch sMatch = rxSpeed.match(line);
        if (sMatch.hasMatch()) {
            speedStr = sMatch.captured(1).trimmed();
        }

        QString mediaTypeStr = m_isAudioOnly ? "аудио" : "видео";

        if (currentSecs >= 0 && m_cropDurationSeconds > 0) {
            double pct = (currentSecs / m_cropDurationSeconds) * 100.0;
            if (pct > 99.9) pct = 99.9;
            if (pct < m_itemMaxPercentage) {
                pct = m_itemMaxPercentage;
            } else {
                m_itemMaxPercentage = pct;
            }
            parsed.hasPercentage = true;
            parsed.percentage = pct;
            parsed.isIndeterminate = false;
            if (!speedStr.isEmpty()) {
                parsed.statusMessage = QString("✂  Вырезание фрагмента %1: %2% (%3 / %4)   •   Скорость: %5")
                                           .arg(mediaTypeStr)
                                           .arg(pct, 0, 'f', 1)
                                           .arg(formatSeconds(currentSecs))
                                           .arg(formatSeconds(m_cropDurationSeconds))
                                           .arg(speedStr);
            } else {
                parsed.statusMessage = QString("✂  Вырезание фрагмента %1: %2% (%3 / %4)")
                                           .arg(mediaTypeStr)
                                           .arg(pct, 0, 'f', 1)
                                           .arg(formatSeconds(currentSecs))
                                           .arg(formatSeconds(m_cropDurationSeconds));
            }
        } else if (currentSecs >= 0) {
            parsed.isIndeterminate = true;
            if (hasActiveCrop()) {
                if (!speedStr.isEmpty()) {
                    parsed.statusMessage = QString("✂  Вырезание фрагмента %1: %2   •   Скорость: %3")
                                               .arg(mediaTypeStr)
                                               .arg(formatSeconds(currentSecs))
                                               .arg(speedStr);
                } else {
                    parsed.statusMessage = QString("✂  Вырезание фрагмента %1: %2")
                                               .arg(mediaTypeStr)
                                               .arg(formatSeconds(currentSecs));
                }
            } else {
                if (!speedStr.isEmpty()) {
                    parsed.statusMessage = QString("⏳  Загрузка потока: %1   •   Скорость: %2")
                                               .arg(formatSeconds(currentSecs))
                                               .arg(speedStr);
                } else {
                    parsed.statusMessage = QString("⏳  Загрузка потока: %1")
                                               .arg(formatSeconds(currentSecs));
                }
            }
        }
        return parsed;
    }

    // Handle "has already been downloaded" without jumping to 100% if only 1 of N streams is cached
    if (parsed.type == ProgressType::AlreadyDownloaded) {
        static QRegularExpression rxAlready(
            R"(\[download\]\s+(.+?)\s+has\s+already\s+been\s+downloaded\b)",
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch alreadyMatch = rxAlready.match(line);
        const QString alreadyPath = alreadyMatch.hasMatch() ? alreadyMatch.captured(1).trimmed() : QString();

        if (!alreadyPath.isEmpty() && isIntermediateStreamFile(alreadyPath) && !m_isAudioOnly && !hasActiveCrop()) {
            m_expectedStreams = qMax(m_expectedStreams, 2);
            m_currentStreamIndex++;
            if (m_currentStreamIndex >= m_streams.size()) {
                m_streams.resize(m_currentStreamIndex + 1);
            }
            m_streams[m_currentStreamIndex].isFinished = true;
            m_streams[m_currentStreamIndex].lastPercentage = 100.0;

            int finishedCount = 0;
            for (const StreamInfo &s : m_streams) {
                if (s.isFinished) {
                    finishedCount++;
                }
            }
            const int totalStreams = qMax(m_expectedStreams, static_cast<int>(m_streams.size()));
            double targetPct = (finishedCount >= totalStreams)
                ? 100.0
                : (100.0 * static_cast<double>(finishedCount)) / static_cast<double>(totalStreams);
            targetPct = qBound(m_itemMaxPercentage, targetPct, 100.0);
            m_itemMaxPercentage = targetPct;
            m_streamStartBasePct = targetPct;
            parsed.percentage = targetPct;
        } else {
            m_itemMaxPercentage = 100.0;
            m_streamStartBasePct = 100.0;
            parsed.percentage = 100.0;
        }
        return parsed;
    }

    if (line.contains("[download] Destination:")) {
        const QString destPath = line.mid(line.indexOf("Destination:") + 12).trimmed();
        m_currentStreamIndex++;
        if (m_currentStreamIndex >= m_streams.size()) {
            m_streams.resize(m_currentStreamIndex + 1);
        }
        if (m_currentStreamIndex == 0 && m_expectedStreams == 1 &&
            !m_isAudioOnly && !hasActiveCrop() && isIntermediateStreamFile(destPath)) {
            m_expectedStreams = 2;
        }
        if (m_streams.size() > m_expectedStreams) {
            m_expectedStreams = m_streams.size();
        }
        m_streamStartBasePct = m_itemMaxPercentage;
    }

    if (parsed.hasPercentage) {
        if (m_currentStreamIndex < 0) {
            m_currentStreamIndex = 0;
            m_streams.resize(1);
            m_streamStartBasePct = m_itemMaxPercentage;
        }

        StreamInfo &cur = m_streams[m_currentStreamIndex];
        double rawStreamPct = qBound(0.0, parsed.percentage, 100.0);
        const double currentTotal = parseBytes(parsed.sizeStr);

        // On HLS/DASH fragmented streams (notably YouTube fMP4 where frag 0/N is a ~1 KiB init
        // segment), yt-dlp extrapolates total size from fragments seen so far and prints lines
        // such as "100.0% of ~ 1.00KiB ... (frag 0/46)" on byte 1 or 84-100% on frag 1..2/3.
        // Cap raw stream percentage by completed+in-flight fragment ratio:
        // - Sequential streams: fragIdx / fragTotal (0% during frag 0/N init segment).
        // - Twitch (--concurrent-fragments 10): up to 10 fragments transfer bytes in parallel
        //   while fragIdx (completed count) is still 0, so allow (fragIdx + 10) / fragTotal
        //   unless frag 0 reports a tiny (<64 KiB) 99%+ init-header spike.
        static QRegularExpression rxInlineFrag(
            R"(\(frag\s+(\d+)/(\d+)\))",
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch fragMatch = rxInlineFrag.match(line);
        const bool hasInlineFrag = fragMatch.hasMatch();
        bool hasIncompleteInlineFrag = false;
        if (hasInlineFrag) {
            const int fragIdx = fragMatch.captured(1).toInt();
            const int fragTotal = fragMatch.captured(2).toInt();
            if (fragTotal > 0 && fragIdx >= 0 && fragIdx <= fragTotal) {
                const bool isTinyInitSpike =
                    (fragIdx == 0 && currentTotal > 0.0 && currentTotal < 65536.0 && rawStreamPct >= 99.0);
                const int concurrentAllowance = (m_isTwitchContext && !isTinyInitSpike) ? 10 : 0;
                const int effectiveFrag = qMin(fragTotal, fragIdx + concurrentAllowance);
                const double fragCapPct =
                    (100.0 * static_cast<double>(effectiveFrag)) / static_cast<double>(fragTotal);
                rawStreamPct = qMin(rawStreamPct, fragCapPct);
                hasIncompleteInlineFrag = (fragIdx < fragTotal);
            }
        }

        // Keep in-flight ETA / approximate ("~") / inline-fragment ticks at <= 99.9% (matching
        // live ffmpeg crop progress) so 100.0% is emitted only when the stream's final completion
        // summary ("[download] 100% of <size> in <time>") or AlreadyDownloaded arrives.
        const bool isInFlightProgress =
            (parsed.type == ProgressType::ProgressWithEta) ||
            hasInlineFrag ||
            line.contains(QStringLiteral(" of ~"));
        if (isInFlightProgress && rawStreamPct > 99.9) {
            rawStreamPct = 99.9;
        }

        if (currentTotal > 0.0) {
            cur.totalBytes = currentTotal;
            cur.downloadedBytes = (currentTotal * rawStreamPct) / 100.0;
        } else if (cur.totalBytes > 0.0) {
            cur.downloadedBytes = qMax(cur.downloadedBytes, (cur.totalBytes * rawStreamPct) / 100.0);
        }
        cur.lastPercentage = qMax(cur.lastPercentage, rawStreamPct);
        if (rawStreamPct >= 99.9 && !hasIncompleteInlineFrag) {
            cur.isFinished = true;
        }

        const int totalStreams = qMax(m_expectedStreams, static_cast<int>(m_streams.size()));
        double streamEndCap = 100.0;
        if (totalStreams == 2 && m_currentStreamIndex == 0) {
            streamEndCap = 85.0;
        } else if (totalStreams > 2 && m_currentStreamIndex + 1 < totalStreams) {
            streamEndCap = (100.0 * static_cast<double>(m_currentStreamIndex + 1)) / static_cast<double>(totalStreams);
        }

        double combinedPct = m_streamStartBasePct + (streamEndCap - m_streamStartBasePct) * (rawStreamPct / 100.0);
        combinedPct = qBound(0.0, combinedPct, 100.0);
        if (combinedPct < m_itemMaxPercentage) {
            combinedPct = m_itemMaxPercentage;
        } else {
            m_itemMaxPercentage = combinedPct;
        }
        parsed.percentage = combinedPct;

        double totalDownloadedAll = 0.0;
        double totalSizeAll = 0.0;
        for (const StreamInfo &s : m_streams) {
            totalDownloadedAll += s.downloadedBytes;
            totalSizeAll += s.totalBytes;
        }

        if (totalSizeAll > 0.0 && parsed.type != ProgressType::FragmentProgress) {
            QString dlStr = formatBytes(totalDownloadedAll);
            QString totalStr = formatBytes(totalSizeAll);

            if (!parsed.speedStr.isEmpty()) {
                parsed.statusMessage = QString("⬇  %1%  (%2 / %3)   •   %4")
                                           .arg(combinedPct, 0, 'f', 1)
                                           .arg(dlStr)
                                           .arg(totalStr)
                                           .arg(parsed.speedStr);
            } else {
                parsed.statusMessage = QString("⬇  %1%  (%2 / %3)")
                                           .arg(combinedPct, 0, 'f', 1)
                                           .arg(dlStr)
                                           .arg(totalStr);
            }
        }
    }

    return parsed;
}
