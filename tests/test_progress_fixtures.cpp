// Golden and seeded property-based regression tests built on real sanitized yt-dlp output
// fixtures for YouTube, Twitch, and TikTok (Stage B1b).
// Verifies:
// - fixture sanitization and size hygiene (< 200 KB, zero sensitive markers),
// - percentages always finite and in [0, 100],
// - monotonic non-decreasing progress within every item,
// - resets ONLY on a new playlist item index (never on duplicate item lines or noise),
// - 100% emitted ONLY at or after the last download line of the item (no premature 100%),
// - no excessive zero-plateau at start (including Twitch --concurrent-fragments 10),
// - Twitch context detection lifecycle (m_isTwitchContext set on [twitch:*] and cleared on reset),
// - all invariants hold under 320 seeded randomized fuzz trials (interleaved blanks, warnings,
//   stderr-like lines, and duplicated progress lines).

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>
#include <QTextStream>
#include <QVector>
#include <cmath>
#include <functional>
#include <iostream>
#include <random>
#include <string>
#include <vector>
#include "DownloadProgressAggregator.h"
#include "test_helpers.h"

namespace {

constexpr double kEps = 1e-6;
constexpr qint64 kMaxFixtureBytes = 200 * 1024;

const QStringList kFixtureNames = {
    QStringLiteral("youtube_video.txt"),
    QStringLiteral("youtube_1080p.txt"),
    QStringLiteral("youtube_720p.txt"),
    QStringLiteral("youtube_playlist.txt"),
    QStringLiteral("youtube_mp3.txt"),
    QStringLiteral("twitch_hls.txt"),
    QStringLiteral("twitch_crop.txt"),
    QStringLiteral("twitch_clip.txt"),
    QStringLiteral("twitch_mp3.txt"),
    QStringLiteral("tiktok_video.txt"),
    QStringLiteral("tiktok_mp3.txt"),
};

const QStringList kPreviewFixtureNames = {
    QStringLiteral("youtube_preview.txt"),
    QStringLiteral("tiktok_preview.txt"),
};

const QStringList kLiveFixtureNames = {
    QStringLiteral("twitch_live.txt"),
};

QString g_fixturesDir;

QStringList loadFixtureLines(const QString &fileName) {
    const QString fullPath = QDir(g_fixturesDir).filePath(fileName);
    QFile f(fullPath);
    TEST_ASSERT(f.open(QIODevice::ReadOnly | QIODevice::Text),
                "cannot open fixture: " + fullPath.toStdString());
    QTextStream in(&f);
    in.setEncoding(QStringConverter::Utf8);
    QStringList lines;
    while (!in.atEnd()) {
        lines.append(in.readLine());
    }
    TEST_ASSERT(!lines.isEmpty(), "fixture is empty: " + fileName.toStdString());
    return lines;
}

bool isDownloadProgressLine(const QString &line) {
    static const QRegularExpression rxDlPct(
        R"(^\[download\]\s+\d+\.?\d*%\s+of\b)",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression rxDlFrag(
        R"(^\[download\]\s+Downloading\s+fragment\s+\d+\s+of\s+\d+)",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression rxFfmpegTime(
        R"(time=\s*([0-9]+:[0-9]+:[0-9]+(?:\.[0-9]+)?|[0-9]+:[0-9]+(?:\.[0-9]+)?))",
        QRegularExpression::CaseInsensitiveOption);
    const QString t = line.trimmed();
    return rxDlPct.match(t).hasMatch() || rxDlFrag.match(t).hasMatch() || rxFfmpegTime.match(t).hasMatch();
}

bool isCompletionSummaryLine(const QString &line) {
    static const QRegularExpression rxSummary(
        R"(^\[download\]\s+100(?:\.0+)?%\s+of\s+(?!~)\S+\s+in\s+\S+)",
        QRegularExpression::CaseInsensitiveOption);
    return rxSummary.match(line.trimmed()).hasMatch();
}

int parsePlaylistItemIndex(const QString &line) {
    static const QRegularExpression rxPlayItem(
        R"(\[download\]\s+Downloading\s+(?:video|item|file)\s+(\d+)\s+of\s+(\d+))",
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = rxPlayItem.match(line);
    return m.hasMatch() ? m.captured(1).toInt() : -1;
}

struct ItemBoundary {
    int itemIndex = -1;
    int startLine = 0;
    int endLine = 0;
    int lastDownloadLine = -1;
};

void verifyFixtureInvariants(
    const QStringList &lines,
    bool isAudioOnly,
    bool isGoldenUnmodified,
    bool checkZeroPlateau,
    const std::string &label
) {
    // First pass: map out true playlist item spans (new item ONLY when playlist index changes)
    QVector<ItemBoundary> spans;
    {
        ItemBoundary cur;
        cur.itemIndex = -1;
        cur.startLine = 0;
        int seenPlaylistIdx = -1;
        for (int i = 0; i < lines.size(); ++i) {
            const int plIdx = parsePlaylistItemIndex(lines[i]);
            if (plIdx >= 0 && plIdx != seenPlaylistIdx) {
                if (seenPlaylistIdx >= 0) {
                    cur.endLine = i - 1;
                    spans.push_back(cur);
                }
                cur = ItemBoundary{plIdx, i, i, -1};
                seenPlaylistIdx = plIdx;
            }
            if (isDownloadProgressLine(lines[i])) {
                cur.lastDownloadLine = i;
            }
            cur.endLine = i;
        }
        spans.push_back(cur);
    }

    DownloadProgressAggregator agg;
    agg.setAudioOnly(isAudioOnly);

    int spanPos = 0;
    int activePlaylistIdx = -1;
    bool hasAnyPctOverall = false;
    double prevPctOverall = 0.0;

    QVector<QVector<double>> itemPcts(spans.size());
    QVector<int> itemFirst100Line(spans.size(), -1);
    QVector<int> itemZeroLead(spans.size(), 0);
    QVector<bool> itemSawNonZero(spans.size(), false);

    for (int i = 0; i < lines.size(); ++i) {
        while (spanPos + 1 < spans.size() && i >= spans[spanPos + 1].startLine) {
            spanPos++;
        }

        const QString &line = lines[i];
        const int plIdx = parsePlaylistItemIndex(line);
        const bool isNewPlaylistItem = (plIdx >= 0 && plIdx != activePlaylistIdx);
        const bool isDuplicatePlaylistItem = (plIdx >= 0 && plIdx == activePlaylistIdx);
        if (isNewPlaylistItem) {
            activePlaylistIdx = plIdx;
        }

        // In mutated property runs, verify no stream Destination or non-summary download line
        // occurs inside the same item after 100% was already emitted.
        if (!isGoldenUnmodified && itemFirst100Line[spanPos] >= 0) {
            TEST_ASSERT(!line.contains("[download] Destination:"),
                        label + ": new Destination stream started after 100% at line " + std::to_string(i));
            if (isDownloadProgressLine(line) && !isCompletionSummaryLine(line)) {
                TEST_ASSERT(false,
                            label + ": non-summary download line occurred after 100% at line " +
                                std::to_string(i) + ": " + line.toStdString());
            }
        }

        const ParsedProgress p = agg.processLine(line);

        if (isNewPlaylistItem) {
            TEST_ASSERT(p.hasPercentage && std::abs(p.percentage - 0.0) <= kEps,
                        label + ": new playlist item " + std::to_string(plIdx) +
                            " must emit 0.0% reset at line " + std::to_string(i));
        } else if (isDuplicatePlaylistItem) {
            TEST_ASSERT(!p.hasPercentage,
                        label + ": duplicate playlist item announcement must NOT emit reset at line " +
                            std::to_string(i));
        }

        if (p.hasPercentage) {
            TEST_ASSERT(std::isfinite(p.percentage),
                        label + ": non-finite percentage at line " + std::to_string(i));
            TEST_ASSERT(p.percentage >= -kEps && p.percentage <= 100.0 + kEps,
                        label + ": percentage out of [0,100] at line " + std::to_string(i) +
                            ": " + std::to_string(p.percentage));

            // Global drop check: drops are ONLY permitted on a new playlist item boundary
            if (hasAnyPctOverall && p.percentage + kEps < prevPctOverall) {
                TEST_ASSERT(isNewPlaylistItem,
                            label + ": progress went backwards inside item at line " +
                                std::to_string(i) + " (" + std::to_string(prevPctOverall) +
                                "% -> " + std::to_string(p.percentage) + "%) on line: " +
                                line.toStdString());
            }
            hasAnyPctOverall = true;
            prevPctOverall = p.percentage;

            if (!itemPcts[spanPos].isEmpty()) {
                TEST_ASSERT(p.percentage + kEps >= itemPcts[spanPos].last(),
                            label + ": non-monotonic within item " + std::to_string(spanPos + 1) +
                                " at line " + std::to_string(i) + " (" +
                                std::to_string(itemPcts[spanPos].last()) + "% -> " +
                                std::to_string(p.percentage) + "%)");
            }
            itemPcts[spanPos].append(p.percentage);

            if (!itemSawNonZero[spanPos]) {
                if (p.percentage <= kEps) {
                    itemZeroLead[spanPos]++;
                } else {
                    itemSawNonZero[spanPos] = true;
                }
            }

            if (p.percentage >= 100.0 - kEps) {
                if (itemFirst100Line[spanPos] < 0) {
                    itemFirst100Line[spanPos] = i;
                }
                if (isGoldenUnmodified && spans[spanPos].lastDownloadLine >= 0) {
                    TEST_ASSERT(i >= spans[spanPos].lastDownloadLine,
                                label + ": premature 100.0% at line " + std::to_string(i) +
                                    " before last download line " +
                                    std::to_string(spans[spanPos].lastDownloadLine) +
                                    " (line=\"" + line.toStdString() + "\")");
                }
            }
        }
    }

    for (int s = 0; s < spans.size(); ++s) {
        TEST_ASSERT(!itemPcts[s].isEmpty(),
                    label + ": item " + std::to_string(s + 1) + " emitted no percentage events");
        TEST_ASSERT(std::abs(itemPcts[s].last() - 100.0) <= kEps,
                    label + ": item " + std::to_string(s + 1) + " ended at " +
                        std::to_string(itemPcts[s].last()) + "% instead of 100%");
        TEST_ASSERT(itemFirst100Line[s] >= 0,
                    label + ": item " + std::to_string(s + 1) + " never reached 100%");

        if (checkZeroPlateau && itemPcts[s].size() >= 10) {
            const double zeroRatio =
                static_cast<double>(itemZeroLead[s]) / static_cast<double>(itemPcts[s].size());
            TEST_ASSERT(zeroRatio <= 0.25,
                        label + ": item " + std::to_string(s + 1) + " zero-plateau too long (" +
                            std::to_string(itemZeroLead[s]) + "/" +
                            std::to_string(itemPcts[s].size()) + " events at 0.0%)");
        }
    }
}

void testFixtureHygieneAndSanitization() {
    static const QRegularExpression rxSensitive(
        R"(Users|@|token|sig=|expires|cookie)",
        QRegularExpression::CaseInsensitiveOption);

    QStringList allFixtures = kFixtureNames;
    allFixtures.append(kPreviewFixtureNames);
    allFixtures.append(kLiveFixtureNames);

    for (const QString &name : allFixtures) {
        const QString fullPath = QDir(g_fixturesDir).filePath(name);
        const QFileInfo fi(fullPath);
        TEST_ASSERT(fi.exists() && fi.isFile(), "missing fixture: " + name.toStdString());
        TEST_ASSERT(fi.size() > 0 && fi.size() < kMaxFixtureBytes,
                    "fixture size out of bounds (0..200KB): " + name.toStdString() +
                        " (" + std::to_string(fi.size()) + " B)");

        const QStringList lines = loadFixtureLines(name);
        for (int i = 0; i < lines.size(); ++i) {
            const QRegularExpressionMatch m = rxSensitive.match(lines[i]);
            TEST_ASSERT(!m.hasMatch(),
                        "unsanitized match '" + m.captured(0).toStdString() + "' in " +
                            name.toStdString() + ":" + std::to_string(i + 1));
        }
    }
}

void testGoldenFixturesAllPlatforms() {
    for (const QString &name : kFixtureNames) {
        const QStringList lines = loadFixtureLines(name);
        const bool isMp3 = name.endsWith(QStringLiteral("_mp3.txt"));

        // Mode-matched pass (as ProcessRunner configures m_aggregator)
        verifyFixtureInvariants(
            lines, isMp3, /*isGoldenUnmodified=*/true, /*checkZeroPlateau=*/true,
            "golden:" + name.toStdString());

        // Default-constructed aggregator pass (fixture must be self-sufficient even without setAudioOnly)
        if (isMp3) {
            verifyFixtureInvariants(
                lines, /*isAudioOnly=*/false, /*isGoldenUnmodified=*/true, /*checkZeroPlateau=*/true,
                "golden-default:" + name.toStdString());
        }
    }
}

void testTwitchContextFlagLifecycle() {
    const QStringList twitchLines = loadFixtureLines(QStringLiteral("twitch_hls.txt"));

    DownloadProgressAggregator agg;
    for (int i = 0; i < qMin(5, static_cast<int>(twitchLines.size())); ++i) {
        agg.processLine(twitchLines[i]);
    }

    const ParsedProgress twitchErr = agg.processLine("ERROR: 'NoneType' object is not subscriptable");
    TEST_ASSERT(twitchErr.isError, "expected error result for Twitch NoneType error");
    TEST_ASSERT(twitchErr.statusMessage.contains(QStringLiteral("Twitch")),
                "m_isTwitchContext must be active after [twitch:vod] lines; got: " +
                    twitchErr.statusMessage.toStdString());

    agg.reset();
    const ParsedProgress genericErr = agg.processLine("ERROR: 'NoneType' object is not subscriptable");
    TEST_ASSERT(genericErr.isError, "expected error result after reset");
    TEST_ASSERT(!genericErr.statusMessage.contains(QStringLiteral("Twitch")),
                "m_isTwitchContext must be cleared after reset(); got: " +
                    genericErr.statusMessage.toStdString());
}

void testSeededPropertyFuzzAllFixtures() {
    const QStringList blanks = {QStringLiteral(""), QStringLiteral("   "), QStringLiteral("\t  ")};
    const QStringList warnings = {
        QStringLiteral("WARNING: [generic] Falling back on generic information extractor"),
        QStringLiteral("WARNING: [youtube] No supported JavaScript runtime could be found"),
        QStringLiteral("WARNING: Retrying fragment 2 (1/10)..."),
    };
    const QStringList stderrNoise = {
        QStringLiteral("[https <at> 000001] Opening 'https://cdn.twitch.invalid/segment' for reading"),
        QStringLiteral("[mpegts <at> 000001] Packet corrupt (stream = 1, dts = 12345)."),
        QStringLiteral("Last message repeated 1 times"),
        QStringLiteral("frame=    0 fps=0.0 q=0.0 size=       0KiB time=N/A bitrate=N/A speed=N/A"),
    };

    std::mt19937 rng(0x554D4C32u);
    std::uniform_int_distribution<int> pctRoll(0, 99);
    constexpr int kTrialsPerFixture = 40;

    for (const QString &name : kFixtureNames) {
        const QStringList baseLines = loadFixtureLines(name);
        const bool isMp3 = name.endsWith(QStringLiteral("_mp3.txt"));

        for (int trial = 0; trial < kTrialsPerFixture; ++trial) {
            QStringList fuzzed;
            fuzzed.reserve(baseLines.size() * 2);

            QString pendingDelayedDup;
            int delayedCountdown = 0;

            for (int i = 0; i < baseLines.size(); ++i) {
                const QString &line = baseLines[i];

                // Never leak a delayed in-flight progress duplicate across a Destination,
                // stream completion summary, or playlist item boundary.
                const bool isBoundary = line.contains("[download] Destination:") ||
                                        isCompletionSummaryLine(line) ||
                                        parsePlaylistItemIndex(line) >= 0;
                if (isBoundary) {
                    pendingDelayedDup.clear();
                    delayedCountdown = 0;
                }

                // Randomly interleave blank, warning, and stderr-like lines
                if (pctRoll(rng) < 18) {
                    fuzzed.append(blanks[rng() % blanks.size()]);
                }
                if (pctRoll(rng) < 12) {
                    fuzzed.append(warnings[rng() % warnings.size()]);
                }
                if (pctRoll(rng) < 14) {
                    fuzzed.append(stderrNoise[rng() % stderrNoise.size()]);
                }

                fuzzed.append(line);

                const bool isDuplicableProgress =
                    isDownloadProgressLine(line) || (parsePlaylistItemIndex(line) >= 0);
                if (isDuplicableProgress && pctRoll(rng) < 25) {
                    // Immediate duplicate (including duplicate playlist item or duplicate progress tick)
                    fuzzed.append(line);
                } else if (isDownloadProgressLine(line) && !isCompletionSummaryLine(line) &&
                           pendingDelayedDup.isEmpty() && pctRoll(rng) < 15) {
                    // Delayed out-of-order duplicate of an earlier in-flight progress line (1-2 lines later)
                    pendingDelayedDup = line;
                    delayedCountdown = 1 + static_cast<int>(rng() % 2);
                }

                if (!pendingDelayedDup.isEmpty()) {
                    if (delayedCountdown <= 0) {
                        // Only emit delayed in-flight duplicate if the current line is NOT a final summary
                        if (!isCompletionSummaryLine(line)) {
                            fuzzed.append(pendingDelayedDup);
                        }
                        pendingDelayedDup.clear();
                    } else {
                        delayedCountdown--;
                    }
                }
            }

            verifyFixtureInvariants(
                fuzzed, isMp3, /*isGoldenUnmodified=*/false, /*checkZeroPlateau=*/false,
                "fuzz:" + name.toStdString() + "#trial" + std::to_string(trial));
        }
    }
}

void testPreviewFixtures() {
    for (const QString &name : kPreviewFixtureNames) {
        const QStringList lines = loadFixtureLines(name);
        DownloadProgressAggregator agg;
        double prevPct = -1.0;
        for (int i = 0; i < lines.size(); ++i) {
            const ParsedProgress p = agg.processLine(lines[i]);
            TEST_ASSERT(!p.isError,
                        "preview fixture emitted error at line " + std::to_string(i) + ": " + name.toStdString());
            if (p.hasPercentage) {
                TEST_ASSERT(std::isfinite(p.percentage) && p.percentage >= -kEps && p.percentage <= 100.0 + kEps,
                            "preview fixture percentage out of [0,100]: " + name.toStdString());
                if (prevPct >= 0.0) {
                    TEST_ASSERT(p.percentage + kEps >= prevPct,
                                "preview fixture progress went backwards: " + name.toStdString());
                }
                prevPct = p.percentage;
            }
        }
        // Preview mode (--skip-download --write-thumbnail) completes via ProcessRunner finished(true, 0),
        // so the stream itself must not emit a premature 100% before process exit.
        TEST_ASSERT(prevPct < 100.0 - kEps,
                    "preview fixture emitted premature 100%: " + name.toStdString());
    }
}

void testLiveFixtures() {
    for (const QString &name : kLiveFixtureNames) {
        const QStringList lines = loadFixtureLines(name);
        DownloadProgressAggregator agg;
        int indeterminateEvents = 0;
        int determinateEvents = 0;
        int streamLabelEvents = 0;
        for (int i = 0; i < lines.size(); ++i) {
            const ParsedProgress p = agg.processLine(lines[i]);
            TEST_ASSERT(!p.isError,
                        "live fixture emitted error at line " + std::to_string(i) + ": " + name.toStdString());
            if (p.isIndeterminate) {
                indeterminateEvents++;
            }
            if (p.hasPercentage) {
                determinateEvents++;
                TEST_ASSERT(p.percentage < 100.0 - kEps,
                            "live fixture emitted premature 100% at line " + std::to_string(i) + ": " + name.toStdString());
            }
            if (!p.statusMessage.isEmpty()) {
                TEST_ASSERT(!p.statusMessage.contains(QString::fromUtf8("Вырезание")),
                            "live fixture (crop OFF) must NOT show crop label at line " + std::to_string(i) +
                                ": " + p.statusMessage.toStdString());
                if (p.statusMessage.contains(QString::fromUtf8("Загрузка потока"))) {
                    streamLabelEvents++;
                }
            }
        }
        TEST_ASSERT(indeterminateEvents > 0,
                    "live fixture must emit indeterminate progress phases: " + name.toStdString());
        TEST_ASSERT(determinateEvents == 0,
                    "live fixture must remain indeterminate without fake percentages: " + name.toStdString());
        TEST_ASSERT(streamLabelEvents > 0,
                    "live fixture must emit neutral stream status label: " + name.toStdString());

        // Twitch live stream must also activate Twitch context.
        const ParsedProgress twitchErr = agg.processLine("ERROR: 'NoneType' object is not subscriptable");
        TEST_ASSERT(twitchErr.isError && twitchErr.statusMessage.contains(QStringLiteral("Twitch")),
                    "live fixture must activate Twitch context: " + name.toStdString());
    }
}

void testCropVsLiveFfmpegStatusLabels() {
    // 1. Stateless ProgressParser::parseLine on FFmpeg prompt uses neutral stream label.
    const ParsedProgress statelessPrompt =
        ProgressParser::parseLine(QStringLiteral("Press [q] to stop, [?] for help"));
    TEST_ASSERT(statelessPrompt.isIndeterminate, "stateless prompt must be indeterminate");
    TEST_ASSERT(statelessPrompt.statusMessage.contains(QString::fromUtf8("Загрузка потока")),
                "stateless prompt must use neutral stream label: got " + statelessPrompt.statusMessage.toStdString());
    TEST_ASSERT(!statelessPrompt.statusMessage.contains(QString::fromUtf8("Вырезание")),
                "stateless prompt must not assume crop: got " + statelessPrompt.statusMessage.toStdString());

    // 2. Active bounded crop (twitch_crop.txt) keeps crop label.
    {
        const QStringList cropLines = loadFixtureLines(QStringLiteral("twitch_crop.txt"));
        DownloadProgressAggregator agg;
        int cropLabelEvents = 0;
        for (int i = 0; i < cropLines.size(); ++i) {
            const ParsedProgress p = agg.processLine(cropLines[i]);
            if (p.statusMessage.contains(QString::fromUtf8("Вырезание фрагмента"))) {
                cropLabelEvents++;
            }
            TEST_ASSERT(!p.statusMessage.contains(QString::fromUtf8("Загрузка потока")),
                        "active crop must not show neutral stream label at line " + std::to_string(i));
        }
        TEST_ASSERT(cropLabelEvents > 0, "active bounded crop must emit crop status labels");
    }

    // 3. Active open-ended crop (*00:05:00-inf) keeps crop label while staying indeterminate.
    {
        DownloadProgressAggregator agg;
        agg.setCropRange(300.0, -1.0);
        const ParsedProgress prompt = agg.processLine(QStringLiteral("Press [q] to stop, [?] for help"));
        TEST_ASSERT(prompt.isIndeterminate && prompt.statusMessage.contains(QString::fromUtf8("Вырезание фрагмента")),
                    "open-ended crop prompt must keep crop label: got " + prompt.statusMessage.toStdString());

        const ParsedProgress tick = agg.processLine(
            QStringLiteral("frame=  300 fps=60 q=-1.0 size= 2048KiB time=00:00:12.50 bitrate=1300kbits/s speed=1.50x"));
        TEST_ASSERT(tick.isIndeterminate && !tick.hasPercentage,
                    "open-ended crop tick must stay indeterminate without percentage");
        TEST_ASSERT(tick.statusMessage.contains(QString::fromUtf8("Вырезание фрагмента")),
                    "open-ended crop tick must keep crop label: got " + tick.statusMessage.toStdString());
    }

    // 4. Non-crop FFmpeg stream uses neutral stream label with time and speed.
    {
        DownloadProgressAggregator agg;
        const ParsedProgress prompt = agg.processLine(QStringLiteral("Press [q] to stop, [?] for help"));
        TEST_ASSERT(prompt.isIndeterminate && prompt.statusMessage.contains(QString::fromUtf8("Загрузка потока")),
                    "non-crop prompt must use neutral stream label: got " + prompt.statusMessage.toStdString());

        const ParsedProgress tick = agg.processLine(
            QStringLiteral("frame=  600 fps=60 q=-1.0 size= 4096KiB time=00:00:27.00 bitrate=1200kbits/s speed=1.23x"));
        TEST_ASSERT(tick.isIndeterminate && !tick.hasPercentage,
                    "non-crop live tick must stay indeterminate without percentage");
        TEST_ASSERT(tick.statusMessage.contains(QString::fromUtf8("Загрузка потока")) &&
                        tick.statusMessage.contains(QStringLiteral("00:27")) &&
                        tick.statusMessage.contains(QStringLiteral("1.23x")),
                    "non-crop live tick must show neutral stream label with time and speed: got " +
                        tick.statusMessage.toStdString());
        TEST_ASSERT(!tick.statusMessage.contains(QString::fromUtf8("Вырезание")),
                    "non-crop live tick must not show crop label: got " + tick.statusMessage.toStdString());
    }
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    if (argc < 2) {
        std::cerr << "Usage: TestProgressFixtures <fixtures_dir>" << std::endl;
        return 2;
    }
    g_fixturesDir = QString::fromLocal8Bit(argv[1]);

    struct Scenario {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Scenario> scenarios = {
        {"fixture-hygiene-and-sanitization", testFixtureHygieneAndSanitization},
        {"golden-fixtures-all-platforms", testGoldenFixturesAllPlatforms},
        {"preview-fixtures-invariants", testPreviewFixtures},
        {"live-fixtures-invariants", testLiveFixtures},
        {"crop-vs-live-ffmpeg-status-labels", testCropVsLiveFfmpegStatusLabels},
        {"twitch-context-flag-lifecycle", testTwitchContextFlagLifecycle},
        {"seeded-property-fuzz-all-fixtures", testSeededPropertyFuzzAllFixtures},
    };

    int passed = 0;
    int failed = 0;
    for (const Scenario &s : scenarios) {
        std::cout << "[RUN] " << s.name << std::endl;
        try {
            s.fn();
            std::cout << "[PASS] " << s.name << std::endl;
            ++passed;
        } catch (const TestFailure &failure) {
            std::cerr << "[FAIL] " << s.name << ": " << failure.what() << std::endl;
            ++failed;
        } catch (const std::exception &ex) {
            std::cerr << "[FAIL] " << s.name << ": unexpected exception: " << ex.what() << std::endl;
            ++failed;
        }
    }

    std::cout << passed << " passed, " << failed << " failed" << std::endl;
    return failed == 0 ? 0 : 1;
}
