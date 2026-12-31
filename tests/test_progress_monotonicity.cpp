// Deterministic regression tests for DownloadProgressAggregator & ProcessRunner progress (Fix 2).
// Verifies that progress is strictly monotonic non-decreasing within every item, resets exactly
// once per new playlist item index (including after HTTP 403 failures), handles separate
// video+audio streams, "has already been downloaded", approximate ("~") size jumps, HLS fragments,
// crop mode (--download-sections / ffmpeg live progress), audio-only, indeterminate merge/extract
// phases, and pause/resume mid-item.

#include <QCoreApplication>
#include <QDir>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QThread>
#include <QVector>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>
#include <windows.h>
#include "DownloadProgressAggregator.h"
#include "ProcessRunner.h"
#include "test_helpers.h"

namespace {

constexpr double kEps = 1e-6;

int maybeRunFakeStreamProcess(int argc, char *argv[]) {
    if (argc >= 2 && std::strcmp(argv[1], "--simulate-pause-resume") == 0) {
        const char *resumeGate = (argc >= 3) ? argv[2] : nullptr;
        std::printf("[download] Destination: C:\\fake\\PauseTest [360p].mp4\n");
        std::printf("[download]  15.0%% of ~  10.00MiB at  1.00MiB/s ETA 00:08\n");
        std::printf("[download]  35.0%% of ~  10.00MiB at  1.00MiB/s ETA 00:06\n");
        std::fflush(stdout);

        // Wait for the test to pause, inspect, resume, and plant the resume gate file
        for (int i = 0; i < 1000; ++i) {
            if (resumeGate && GetFileAttributesA(resumeGate) != INVALID_FILE_ATTRIBUTES) {
                break;
            }
            Sleep(10);
        }

        // After resume, approximate total size jumps upward causing raw % to dip (35% -> 22%)
        std::printf("[download]  22.0%% of ~  20.00MiB at  1.00MiB/s ETA 00:15\n");
        std::printf("[download]  60.0%% of ~  20.00MiB at  1.20MiB/s ETA 00:07\n");
        std::printf("[download] 100%% of  20.00MiB in 00:00:16 at  1.25MiB/s\n");
        std::fflush(stdout);

        std::string stageDir;
        std::string doneFile;
        for (int i = 1; i < argc; ++i) {
            if (std::strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
                stageDir = argv[++i];
            } else if (std::strcmp(argv[i], "--print-to-file") == 0 && i + 2 < argc) {
                ++i;
                doneFile = argv[++i];
            }
        }
        if (!stageDir.empty() && !doneFile.empty()) {
            const std::string outFile = stageDir + "\\PauseTest [360p].mp4";
            if (FILE *fp = std::fopen(outFile.c_str(), "wb")) {
                std::fwrite("ok", 1, 2, fp);
                std::fclose(fp);
            }
            if (FILE *df = std::fopen(doneFile.c_str(), "ab")) {
                std::fprintf(df, "%s\n", outFile.c_str());
                std::fclose(df);
            }
        }
        return 0;
    }
    return -1;
}

void assertMonotonicSequence(const QVector<double> &pcts, const std::string &ctx) {
    TEST_ASSERT(!pcts.isEmpty(), ctx + ": expected at least one percentage event");
    for (int i = 1; i < pcts.size(); ++i) {
        TEST_ASSERT(pcts[i] + kEps >= pcts[i - 1],
                    ctx + ": progress went backwards at index " + std::to_string(i) +
                    " (" + std::to_string(pcts[i - 1]) + "% -> " + std::to_string(pcts[i]) + "%)");
    }
}

void testSeparateStreamsVideoAndAudio() {
    // 1a. Typical YouTube separate video+audio streams (10 MiB video + 550 KiB audio -> old code dropped 100% -> 95%)
    {
        DownloadProgressAggregator agg;
        const QStringList lines = {
            "[info] jNQXAC9IVRw: Downloading 1 format(s): 137+140",
            "[download] Destination: C:\\out\\Clip [1080p].f137.mp4",
            "[download]   0.0% of   10.00MiB at  5.00MiB/s ETA 00:02",
            "[download]  50.0% of   10.00MiB at  5.00MiB/s ETA 00:01",
            "[download] 100.0% of   10.00MiB at  5.00MiB/s ETA 00:00",
            "[download] 100% of   10.00MiB in 00:00:02 at 5.00MiB/s",
            "[download] Destination: C:\\out\\Clip [1080p].f140.m4a",
            "[download]   0.0% of  550.00KiB at  2.00MiB/s ETA 00:00",
            "[download]  50.0% of  550.00KiB at  2.00MiB/s ETA 00:00",
            "[download] 100% of  550.00KiB in 00:00:00 at 2.00MiB/s",
            "[Merger] Merging formats into \"C:\\out\\Clip [1080p].mp4\"",
        };

        QVector<double> pcts;
        bool sawIndeterminateMerger = false;
        double pctAfterVideoStream = -1.0;
        for (const QString &line : lines) {
            const ParsedProgress p = agg.processLine(line);
            if (p.hasPercentage) {
                pcts.append(p.percentage);
                if (line.contains("100% of   10.00MiB")) {
                    pctAfterVideoStream = p.percentage;
                }
            }
            if (p.type == ProgressType::Merger) {
                TEST_ASSERT(p.isIndeterminate && !p.hasPercentage, "Merger must remain indeterminate without percentage");
                sawIndeterminateMerger = true;
            }
        }

        assertMonotonicSequence(pcts, "separate-streams-with-info");
        TEST_ASSERT(pctAfterVideoStream > 0.0 && pctAfterVideoStream < 99.0,
                    "video stream alone should not reach 100% before audio starts; got " + std::to_string(pctAfterVideoStream));
        TEST_ASSERT(std::abs(pcts.last() - 100.0) <= 0.1, "final combined progress must reach 100%");
        TEST_ASSERT(sawIndeterminateMerger, "indeterminate Merger phase must be emitted");
    }

    // 1b. Bare two-Destination streams without [info] format line or .fNNN suffix must still never drop 100% -> 95%
    {
        DownloadProgressAggregator agg;
        const QStringList lines = {
            "[download] Destination: C:\\out\\BareVideo.mp4",
            "[download]  50.0% of   10.00MiB at  5.00MiB/s ETA 00:01",
            "[download] 100% of   10.00MiB in 00:00:02 at 5.00MiB/s",
            "[download] Destination: C:\\out\\BareAudio.m4a",
            "[download]   0.0% of  550.00KiB at  2.00MiB/s ETA 00:00",
            "[download] 100% of  550.00KiB in 00:00:00 at 2.00MiB/s",
        };
        QVector<double> pcts;
        for (const QString &line : lines) {
            const ParsedProgress p = agg.processLine(line);
            if (p.hasPercentage) pcts.append(p.percentage);
        }
        assertMonotonicSequence(pcts, "separate-streams-bare");
        TEST_ASSERT(std::abs(pcts.last() - 100.0) <= 0.1, "bare two-stream must end at 100%");
    }
}

void testPlaylistThreeItemsResetOnceEach() {
    DownloadProgressAggregator agg;
    const QStringList lines = {
        "[download] Downloading item 1 of 3",
        "[info] vid1: Downloading 1 format(s): 134+140",
        "[download] Destination: C:\\out\\Item1.f134.mp4",
        "[download]  50.0% of   15.00MiB at  5.00MiB/s ETA 00:01",
        "[download] 100% of   15.00MiB in 00:00:03 at 5.00MiB/s",
        "[download] Destination: C:\\out\\Item1.f140.m4a",
        "[download] 100% of    2.00MiB in 00:00:01 at 2.00MiB/s",
        "[Merger] Merging formats into \"C:\\out\\Item1.mp4\"",

        "[download] Downloading item 2 of 3",
        "[info] vid2: Downloading 1 format(s): 134+140",
        "[download] Destination: C:\\out\\Item2.f134.mp4",
        "[download]   0.0% of   13.00MiB at  5.00MiB/s ETA 00:03",
        "[download]  50.0% of   13.00MiB at  5.00MiB/s ETA 00:01",
        // Duplicate announcement of the same playlist index must NOT reset progress mid-item
        "[download] Downloading item 2 of 3",
        "[download] 100% of   13.00MiB in 00:00:03 at 5.00MiB/s",
        "[download] Destination: C:\\out\\Item2.f140.m4a",
        "[download] 100% of    1.00MiB in 00:00:01 at 1.00MiB/s",

        "[download] Downloading item 3 of 3",
        "[info] vid3: Downloading 1 format(s): 18",
        "[download] Destination: C:\\out\\Item3.mp4",
        "[download]  25.0% of    8.00MiB at  4.00MiB/s ETA 00:01",
        "[download] 100% of    8.00MiB in 00:00:02 at 4.00MiB/s",
    };

    static const QRegularExpression rxItem(R"(\[download\]\s+Downloading\s+item\s+(\d+)\s+of\s+3)");
    QVector<QVector<double>> itemPcts(3);
    int curItem = -1;
    int resetEvents = 0;

    for (const QString &line : lines) {
        const QRegularExpressionMatch m = rxItem.match(line);
        const bool isNewItemLine = m.hasMatch() && (m.captured(1).toInt() - 1 != curItem);
        if (isNewItemLine) {
            curItem = m.captured(1).toInt() - 1;
        }
        const ParsedProgress p = agg.processLine(line);
        if (isNewItemLine) {
            TEST_ASSERT(p.hasPercentage && std::abs(p.percentage - 0.0) <= kEps,
                        "new playlist item " + std::to_string(curItem + 1) + " must reset progress to 0%");
            resetEvents++;
        } else if (m.hasMatch()) {
            TEST_ASSERT(!p.hasPercentage, "duplicate playlist item announcement must NOT emit reset");
        }
        if (p.hasPercentage && curItem >= 0) {
            itemPcts[curItem].append(p.percentage);
        }
    }

    TEST_ASSERT(resetEvents == 3, "expected exactly 3 playlist resets (one per new item index)");
    for (int i = 0; i < 3; ++i) {
        assertMonotonicSequence(itemPcts[i], "playlist-item-" + std::to_string(i + 1));
        TEST_ASSERT(std::abs(itemPcts[i].first() - 0.0) <= kEps,
                    "playlist item " + std::to_string(i + 1) + " must start at 0%");
        TEST_ASSERT(std::abs(itemPcts[i].last() - 100.0) <= 0.1,
                    "playlist item " + std::to_string(i + 1) + " must reach 100%");
    }
    // Specifically confirm item 2's first byte-progress line (0% of 13 MiB) was NOT ~56% (17 / 30)
    TEST_ASSERT(itemPcts[1][1] <= 1.0,
                "item 2 start must be near 0%, not leftover ~56% from item 1; got " + std::to_string(itemPcts[1][1]));
}

void testPlaylistItem1Error403ThenItem2Resets() {
    DownloadProgressAggregator agg;
    const QStringList lines = {
        "[download] Downloading item 1 of 2",
        "[info] vid1: Downloading 1 format(s): 230+258",
        "[download] Destination: C:\\out\\Item1.f230.mp4",
        "[download]  50.0% of   10.00MiB at  2.00MiB/s ETA 00:02",
        "ERROR: [youtube] vid1: unable to download video data: HTTP Error 403: Forbidden",
        "[download] Downloading item 2 of 2",
        "[info] vid2: Downloading 1 format(s): 230+258",
        "[download] Destination: C:\\out\\Item2.f230.mp4",
        "[download]  10.0% of   10.00MiB at  2.00MiB/s ETA 00:05",
        "[download] 100% of   10.00MiB in 00:00:05 at 2.00MiB/s",
        "[download] Destination: C:\\out\\Item2.f258.m4a",
        "[download] 100% of    2.00MiB in 00:00:01 at 2.00MiB/s",
    };

    QVector<double> item1Pcts;
    QVector<double> item2Pcts;
    int item = 0;
    for (const QString &line : lines) {
        if (line.contains("Downloading item 1 of 2")) item = 1;
        if (line.contains("Downloading item 2 of 2")) item = 2;
        const ParsedProgress p = agg.processLine(line);
        if (p.hasPercentage) {
            if (item == 1) item1Pcts.append(p.percentage);
            if (item == 2) item2Pcts.append(p.percentage);
        }
    }

    assertMonotonicSequence(item1Pcts, "item1-before-403");
    TEST_ASSERT(item1Pcts.last() >= 40.0, "item 1 should have progressed past 40% before 403");
    assertMonotonicSequence(item2Pcts, "item2-after-403");
    TEST_ASSERT(std::abs(item2Pcts.first() - 0.0) <= kEps,
                "item 2 must reset to 0% after item 1 HTTP 403, not stay at " + std::to_string(item2Pcts.first()));
    TEST_ASSERT(item2Pcts[1] < 20.0,
                "item 2 10% progress must not inherit item 1's 42.5% value; got " + std::to_string(item2Pcts[1]));
    TEST_ASSERT(std::abs(item2Pcts.last() - 100.0) <= 0.1, "item 2 must reach 100%");
}

void testAlreadyDownloadedVariants() {
    // 4a. Multi-stream item where video .f230.mp4 is already downloaded and audio .f258.m4a downloads now
    {
        DownloadProgressAggregator agg;
        const QStringList lines = {
            "[info] abc: Downloading 1 format(s): 230+258",
            "[download] C:\\out\\Bunny [360p].f230.mp4 has already been downloaded",
            "[download] Destination: C:\\out\\Bunny [360p].f258.m4a",
            "[download]   0.0% of   10.00MiB at  5.00MiB/s ETA 00:02",
            "[download]  50.0% of   10.00MiB at  5.00MiB/s ETA 00:01",
            "[download] 100% of   10.00MiB in 00:00:02 at 5.00MiB/s",
        };
        QVector<double> pcts;
        for (const QString &line : lines) {
            const ParsedProgress p = agg.processLine(line);
            if (p.hasPercentage) pcts.append(p.percentage);
        }
        assertMonotonicSequence(pcts, "already-downloaded-first-stream-of-two");
        TEST_ASSERT(pcts.first() >= 40.0 && pcts.first() < 95.0,
                    "first cached stream of 2 must not jump to 100%; got " + std::to_string(pcts.first()));
        TEST_ASSERT(std::abs(pcts.last() - 100.0) <= 0.1, "must finish at 100%");
    }

    // 4b. Final merged file already downloaded in playlist item 1, followed by item 2 resetting cleanly
    {
        DownloadProgressAggregator agg;
        const QStringList lines = {
            "[download] Downloading item 1 of 2",
            "[info] vid1: Downloading 1 format(s): 230+258",
            "[download] C:\\out\\AlreadyDone [360p].mp4 has already been downloaded",
            "[download] Downloading item 2 of 2",
            "[info] vid2: Downloading 1 format(s): 18",
            "[download] Destination: C:\\out\\NewItem.mp4",
            "[download]  20.0% of    5.00MiB at  2.00MiB/s ETA 00:02",
            "[download] 100% of    5.00MiB in 00:00:02 at 2.00MiB/s",
        };
        QVector<double> item1;
        QVector<double> item2;
        int item = 0;
        for (const QString &line : lines) {
            if (line.contains("item 1 of 2")) item = 1;
            if (line.contains("item 2 of 2")) item = 2;
            const ParsedProgress p = agg.processLine(line);
            if (p.hasPercentage) {
                if (item == 1) item1.append(p.percentage);
                if (item == 2) item2.append(p.percentage);
            }
        }
        assertMonotonicSequence(item1, "already-downloaded-item1");
        TEST_ASSERT(std::abs(item1.last() - 100.0) <= 0.1, "already-downloaded final file must report 100%");
        assertMonotonicSequence(item2, "already-downloaded-item2");
        TEST_ASSERT(std::abs(item2.first() - 0.0) <= kEps, "item 2 after already-downloaded item 1 must reset to 0%");
        TEST_ASSERT(std::abs(item2.last() - 100.0) <= 0.1, "item 2 must reach 100%");
    }
}

void testApproximateTildeSizeChanges() {
    DownloadProgressAggregator agg;
    const QStringList lines = {
        "[download] Destination: C:\\out\\Approx.mp4",
        "[download]  20.0% of ~  10.00MiB at  2.00MiB/s ETA 00:04",
        // Approximate size jumps upward from 10 MiB to 25 MiB -> yt-dlp prints 10.0%
        "[download]  10.0% of ~  25.00MiB at  2.00MiB/s ETA 00:11",
        "[download]  18.0% of ~  25.00MiB at  2.00MiB/s ETA 00:10",
        "[download]  30.0% of ~  25.00MiB at  2.50MiB/s ETA 00:07",
        "[download] 100% of  24.50MiB in 00:00:10 at 2.45MiB/s",
    };

    QVector<double> pcts;
    for (const QString &line : lines) {
        const ParsedProgress p = agg.processLine(line);
        if (p.hasPercentage) pcts.append(p.percentage);
    }

    assertMonotonicSequence(pcts, "approximate-tilde-size-changes");
    TEST_ASSERT(pcts.size() == 5, "expected 5 percentage events");
    TEST_ASSERT(std::abs(pcts[0] - 20.0) <= 0.1, "first pct must be 20%");
    TEST_ASSERT(pcts[1] >= 20.0 - kEps, "pct must not drop when ~ size grows");
    TEST_ASSERT(std::abs(pcts.last() - 100.0) <= 0.1, "must end at 100%");
}

void testHlsFragmentsAndInterleavedLines() {
    DownloadProgressAggregator agg;
    const QStringList lines = {
        "[hlsnative] Total fragments: 45",
        "[download] Destination: C:\\out\\TwitchVod [360p].mp4",
        "[download]   2.2% of ~  50.00MiB at  2.00MiB/s ETA 00:24 (frag 1/45)",
        "[download]   6.7% of ~  52.00MiB at  2.50MiB/s ETA 00:19 (frag 3/45)",
        "[download]  10.0% of ~  48.00MiB at  2.60MiB/s ETA 00:16 (frag 4/45)",
        // Interleaved fragment line with smaller ratio + ~ size jump
        "[download] Downloading fragment 3 of 45",
        "[download]   8.5% of ~  65.00MiB at  2.40MiB/s ETA 00:24 (frag 5/45)",
        "[download]  25.0% of ~  62.00MiB at  3.00MiB/s ETA 00:15 (frag 12/45)",
        "[download] 100% of  61.40MiB in 00:00:20 at 3.07MiB/s",
    };

    QVector<double> pcts;
    bool sawFragmentStatus = false;
    for (const QString &line : lines) {
        const ParsedProgress p = agg.processLine(line);
        if (p.hasPercentage) pcts.append(p.percentage);
        if (p.type == ProgressType::FragmentProgress && p.statusMessage.contains("Фрагмент 3 из 45")) {
            sawFragmentStatus = true;
        }
    }

    assertMonotonicSequence(pcts, "hls-fragments");
    TEST_ASSERT(sawFragmentStatus, "HLS fragment status message must still work");
    TEST_ASSERT(std::abs(pcts.last() - 100.0) <= 0.1, "HLS must end at 100%");
}

void testCropModeFfmpegLiveProgress() {
    DownloadProgressAggregator agg;
    agg.setCropRange(15.0, 105.0);

    const QStringList lines = {
        "[info] aqz-KE-bpKQ: Downloading 1 format(s): 230+140",
        "[info] aqz-KE-bpKQ: Downloading 1 time ranges: 15.0-105.0",
        "[download] Destination: C:\\out\\CropClip [360p].mp4",
        "Press [q] to stop, [?] for help",
        "frame=  180 fps=60.0 q=23.0 size=    512kB time=00:00:18.00 bitrate= 233.0kbits/s speed=2.5x",
        "frame=  450 fps=60.0 q=23.0 size=   1200kB time=00:00:45.00 bitrate= 218.5kbits/s speed=3.0x",
        "frame=  900 fps=60.0 q=23.0 size=   2400kB time=00:01:30.00 bitrate= 218.5kbits/s speed=3.2x",
        "[download] 100% of    2.40MiB in 00:00:28 at 87.80KiB/s",
    };

    QVector<double> pcts;
    bool sawIndeterminatePrompt = false;
    for (const QString &line : lines) {
        const ParsedProgress p = agg.processLine(line);
        if (line.contains("Press [q] to stop")) {
            TEST_ASSERT(p.isIndeterminate && !p.hasPercentage, "Press [q] to stop must be indeterminate");
            sawIndeterminatePrompt = true;
        }
        if (p.hasPercentage) pcts.append(p.percentage);
    }

    TEST_ASSERT(sawIndeterminatePrompt, "crop indeterminate prompt missing");
    assertMonotonicSequence(pcts, "crop-mode");
    TEST_ASSERT(pcts.size() == 4, "expected 4 percentage events in crop mode");
    TEST_ASSERT(std::abs(pcts[0] - 20.0) <= 0.5,
                "18s / 90s crop must be ~20%, got " + std::to_string(pcts[0]));
    TEST_ASSERT(std::abs(pcts[1] - 50.0) <= 0.5,
                "45s / 90s crop must be ~50%, got " + std::to_string(pcts[1]));
    TEST_ASSERT(pcts[2] >= 99.0 && pcts[2] <= 99.9 + kEps,
                "90s / 90s crop live ffmpeg line must be ~99.9%, got " + std::to_string(pcts[2]));
    TEST_ASSERT(std::abs(pcts[3] - 100.0) <= 0.1, "final crop summary must reach 100%");
}

void testAudioOnlyWithExtractAudio() {
    DownloadProgressAggregator agg;
    agg.setAudioOnly(true);

    const QStringList lines = {
        "[info] jNQXAC9IVRw: Downloading 1 format(s): 251",
        "[download] Destination: C:\\out\\Song.webm",
        "[download]   0.0% of  300.00KiB at  150.00KiB/s ETA 00:02",
        "[download]  45.0% of  300.00KiB at  150.00KiB/s ETA 00:01",
        "[download] 100% of  300.00KiB in 00:00:02 at 150.00KiB/s",
        "[ExtractAudio] Destination: C:\\out\\Song.mp3",
        "[ExtractAudio] Converting audio to mp3...",
    };

    QVector<double> pcts;
    bool sawExtractIndeterminate = false;
    for (const QString &line : lines) {
        const ParsedProgress p = agg.processLine(line);
        if (p.hasPercentage) pcts.append(p.percentage);
        if (p.type == ProgressType::AudioExtraction) {
            TEST_ASSERT(p.isIndeterminate && !p.hasPercentage, "ExtractAudio must be indeterminate");
            sawExtractIndeterminate = true;
        }
    }

    assertMonotonicSequence(pcts, "audio-only");
    TEST_ASSERT(std::abs(pcts.first() - 0.0) <= kEps, "audio-only must start at 0%");
    TEST_ASSERT(std::abs(pcts[1] - 45.0) <= 0.1, "audio-only mid progress must be 45%");
    TEST_ASSERT(std::abs(pcts.last() - 100.0) <= 0.1, "audio-only must reach 100%");
    TEST_ASSERT(sawExtractIndeterminate, "indeterminate ExtractAudio phase must be emitted");
}

void testPauseResumeMidItemProcessRunner() {
    QTemporaryDir tempDir;
    TEST_ASSERT(tempDir.isValid(), "temp dir");
    const QString gateFile = QDir(tempDir.path()).filePath(QStringLiteral("resume_gate.flag"));
    const QString selfExe = QCoreApplication::applicationFilePath();

    ProcessRunner runner;
    QVector<double> pcts;
    bool finished = false;
    bool success = false;
    bool sawPauseStatus = false;
    bool sawResumeStatus = false;

    QObject::connect(&runner, &ProcessRunner::progressUpdated, [&](const ParsedProgress &p) {
        if (p.hasPercentage) {
            pcts.append(p.percentage);
        }
        if (p.statusMessage.contains(QStringLiteral("приостановлена"))) {
            sawPauseStatus = true;
        }
        if (p.statusMessage.contains(QStringLiteral("возобновлена"))) {
            sawResumeStatus = true;
        }
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int) {
        finished = true;
        success = ok;
    });

    runner.startDownload({selfExe, QStringLiteral("--simulate-pause-resume"), gateFile}, tempDir.path());
    TEST_ASSERT(waitUntil([&] { return pcts.size() >= 2; }), "never received initial progress before pause");
    TEST_ASSERT(pcts.last() >= 34.9, "expected >= 35% before pause");

    TEST_ASSERT(runner.pause(), "pause failed");
    QThread::msleep(150);
    QCoreApplication::processEvents();
    TEST_ASSERT(runner.resume(), "resume failed");
    TEST_ASSERT(writeTestFile(gateFile, "go"), "write resume gate");

    TEST_ASSERT(waitUntil([&] { return finished; }), "process never finished after resume");
    TEST_ASSERT(success, "process must exit 0 after resume");
    TEST_ASSERT(sawPauseStatus && sawResumeStatus, "pause/resume status notifications missing");
    TEST_ASSERT(pcts.size() >= 5, "expected post-resume progress events");
    assertMonotonicSequence(pcts, "pause-resume-mid-item");
    TEST_ASSERT(std::abs(pcts.last() - 100.0) <= 0.1, "must reach 100% after resume");
}

void testYoutubeHlsFrag0InitSpike() {
    DownloadProgressAggregator agg;
    const QStringList lines = {
        "[info] jNQXAC9IVRw: Downloading 1 format(s): 230+140",
        "[download] Destination: C:\\out\\Video [360p].f230.mp4",
        "[download] 100.0% of ~   1.00KiB at    3.99KiB/s ETA Unknown (frag 0/46)",
        "[download]   6.5% of ~  46.00KiB at    2.30KiB/s ETA Unknown (frag 0/46)",
        "[download]   1.1% of ~   7.95MiB at    2.30KiB/s ETA Unknown (frag 1/46)",
        "[download]   6.2% of ~   7.95MiB at  133.17KiB/s ETA Unknown (frag 1/46)",
        "[download]  50.0% of ~  10.00MiB at    4.50MiB/s ETA 00:01 (frag 23/46)",
        "[download]  99.5% of ~   9.83MiB at    5.61MiB/s ETA 00:00 (frag 46/46)",
        "[download] 100% of    9.83MiB in 00:00:02 at 4.90MiB/s",
        "[download] Destination: C:\\out\\Video [360p].f140.m4a",
        "[download]  50.0% of    3.92MiB at    2.00MiB/s ETA 00:01",
        "[download] 100% of    3.92MiB in 00:00:01 at 3.92MiB/s",
    };

    QVector<double> pcts;
    for (const QString &line : lines) {
        const ParsedProgress p = agg.processLine(line);
        if (p.hasPercentage) pcts.append(p.percentage);
    }

    assertMonotonicSequence(pcts, "youtube-hls-frag0-init-spike");
    TEST_ASSERT(pcts.size() == 9, "expected 9 percentage events");
    TEST_ASSERT(std::abs(pcts[0] - 0.0) <= kEps,
                "frag 0/46 100% of ~1KiB must not jump to 85%/100%, got " + std::to_string(pcts[0]));
    TEST_ASSERT(pcts[2] > 0.5 && pcts[3] < 5.0,
                "frag 1/46 must progress smoothly around 0.9%..1.85%, got " +
                    std::to_string(pcts[2]) + ".." + std::to_string(pcts[3]));
    TEST_ASSERT(pcts[4] > 35.0 && pcts[4] < 45.0,
                "frag 23/46 must be ~42.5%, got " + std::to_string(pcts[4]));
    TEST_ASSERT(std::abs(pcts[6] - 85.0) <= 0.1,
                "end of video stream must reach 85.0%, got " + std::to_string(pcts[6]));
    TEST_ASSERT(pcts[7] > 92.0 && pcts[7] < 93.0,
                "mid audio stream must be ~92.5%, got " + std::to_string(pcts[7]));
    TEST_ASSERT(std::abs(pcts.last() - 100.0) <= 0.1, "must end at 100%");
}

void testTwitchConcurrentFrag0NoZeroPlateauAndInFlightCap() {
    DownloadProgressAggregator agg;
    const QStringList lines = {
        "[twitch:vod] Extracting URL: https://www.twitch.tv/videos/2733270222",
        "[info] v2733270222: Downloading 1 format(s): 360p",
        "[hlsnative] Total fragments: 3",
        "[download] Destination: C:\\out\\TwitchClip [360p].mp4",
        "[download]   0.2% of ~ 617.98KiB at    5.53KiB/s ETA Unknown (frag 0/3)",
        "[download]   4.7% of ~ 662.98KiB at    5.53KiB/s ETA Unknown (frag 0/3)",
        "[download]  22.6% of ~   1.16MiB at  356.47KiB/s ETA Unknown (frag 0/3)",
        "[download]  18.8% of ~   1.39MiB at  356.47KiB/s ETA Unknown (frag 1/3)",
        "[download] 100.0% of ~   1.02MiB at    1.11MiB/s ETA 00:00 (frag 3/3)",
        "[download] 100% of    1.02MiB in 00:00:00 at 3.35MiB/s",
    };

    QVector<double> pcts;
    for (const QString &line : lines) {
        const ParsedProgress p = agg.processLine(line);
        if (p.hasPercentage) pcts.append(p.percentage);
    }

    assertMonotonicSequence(pcts, "twitch-concurrent-frag0");
    TEST_ASSERT(pcts.size() == 6, "expected 6 percentage events");
    TEST_ASSERT(pcts[0] > 0.1 && pcts[0] < 1.0,
                "Twitch concurrent frag 0/3 must advance immediately (>0%), got " + std::to_string(pcts[0]));
    TEST_ASSERT(std::abs(pcts[2] - 22.6) <= 0.1,
                "Twitch concurrent frag 0/3 must reach 22.6% without zero-plateau, got " + std::to_string(pcts[2]));
    TEST_ASSERT(pcts[4] <= 99.9 + kEps && pcts[4] < 100.0 - kEps,
                "in-flight (frag 3/3) 100.0% must cap at 99.9% until summary line, got " + std::to_string(pcts[4]));
    TEST_ASSERT(std::abs(pcts[5] - 100.0) <= kEps,
                "final completion summary must reach 100.0%, got " + std::to_string(pcts[5]));
}

} // namespace

int main(int argc, char *argv[]) {
    const int fakeRc = maybeRunFakeStreamProcess(argc, argv);
    if (fakeRc >= 0) {
        return fakeRc;
    }

    QCoreApplication app(argc, argv);

    struct Scenario {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Scenario> scenarios = {
        {"separate-streams-video-and-audio", testSeparateStreamsVideoAndAudio},
        {"playlist-three-items-reset-once-each", testPlaylistThreeItemsResetOnceEach},
        {"playlist-item1-403-error-then-item2-resets", testPlaylistItem1Error403ThenItem2Resets},
        {"already-downloaded-variants", testAlreadyDownloadedVariants},
        {"approximate-tilde-size-changes", testApproximateTildeSizeChanges},
        {"hls-fragments-and-interleaved-lines", testHlsFragmentsAndInterleavedLines},
        {"crop-mode-ffmpeg-live-progress", testCropModeFfmpegLiveProgress},
        {"audio-only-with-extract-audio", testAudioOnlyWithExtractAudio},
        {"pause-resume-mid-item-process-runner", testPauseResumeMidItemProcessRunner},
        {"youtube-hls-frag0-init-spike", testYoutubeHlsFrag0InitSpike},
        {"twitch-concurrent-frag0-no-zero-plateau-and-inflight-cap", testTwitchConcurrentFrag0NoZeroPlateauAndInFlightCap},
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
