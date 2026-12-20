// Regression test for ProcessRunner cleanup (cancel, successful finish, and error exit).
//
// Cleanup used to delete every file in the output directory modified since the download started
// (-15 s), every *.part file, and everything starting with the video title. With the default
// output directory being Downloads, that destroyed unrelated user files. Cleanup must only ever
// remove files yt-dlp itself reported for the current session plus their known temp siblings,
// and must never delete files that already existed in the output directory before start.
//
// Each scenario plants decoy files - including an old "Song lyrics.txt", a foreign .part file,
// and an unrelated screenshot .png saved *during* the download - and asserts they all survive.

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QMap>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <functional>
#include <iostream>
#include <string>
#include <vector>
#include "ProcessRunner.h"
#include "test_helpers.h"

namespace {

QString resolveFakeEngine(int argc, char *argv[]) {
    if (argc >= 2 && QFileInfo::exists(QString::fromLocal8Bit(argv[1]))) {
        return QString::fromLocal8Bit(argv[1]);
    }
    const QString sibling = QDir(QCoreApplication::applicationDirPath()).filePath("FakeYtDlp.exe");
    return sibling;
}

struct Decoy {
    QString path;
    QByteArray content;
    QDateTime modified;
};

Decoy plantDecoy(const QString &dir, const QString &name, const QByteArray &content, bool old) {
    Decoy d;
    d.path = QDir(dir).filePath(name);
    d.content = content;
    const QDateTime when = old ? QDateTime::currentDateTime().addYears(-2) : QDateTime::currentDateTime();
    TEST_ASSERT(writeTestFile(d.path, content), "failed to write decoy " + name.toStdString());
    TEST_ASSERT(setTestFileModified(d.path, when), "failed to set mtime on decoy " + name.toStdString());
    // Read back the timestamp: the filesystem may round it
    d.modified = QFileInfo(d.path).lastModified();
    return d;
}

void assertDecoyUntouched(const Decoy &d) {
    TEST_ASSERT(QFileInfo::exists(d.path), "decoy was deleted: " + d.path.toStdString());
    TEST_ASSERT(readTestFile(d.path) == d.content, "decoy content changed: " + d.path.toStdString());
    TEST_ASSERT(QFileInfo(d.path).lastModified() == d.modified, "decoy mtime changed: " + d.path.toStdString());
}

void assertRemoved(const QString &dir, const QString &name) {
    const QString path = QDir(dir).filePath(name);
    TEST_ASSERT(!QFileInfo::exists(path), "session file was not cleaned up: " + name.toStdString());
}

struct RunResult {
    bool finished = false;
    bool success = false;
    int exitCode = 0;
};

void testCancelSingle(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    QTemporaryDir outsideDir;
    TEST_ASSERT(outputDir.isValid() && outsideDir.isValid(), "temp dirs");

    const QString dir = outputDir.path();
    const QVector<Decoy> decoys = {
        plantDecoy(dir, "Song lyrics.txt", "my old lyrics", true),
        plantDecoy(dir, "Song (cover).jpg", "my old cover", true),
        plantDecoy(dir, "foreign download.part", "another program's partial download", true),
        plantDecoy(dir, "unrelated_cover.jpg", "old unrelated jpg", true),
    };
    const Decoy outsideDecoy = plantDecoy(outsideDir.path(), "precious.txt", "outside file", true);

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) {
            ready = true;
        }
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "cancel-single", dir, "", outsideDecoy.path}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");

    // Unrelated files saved *during* the download (fresh modification time)
    const QVector<Decoy> freshDecoys = {
        plantDecoy(dir, "Screenshot 2026-12-14.png", "unrelated screenshot", false),
        plantDecoy(dir, "shopping list.txt", "milk, bread", false),
    };

    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted after cancel");
    TEST_ASSERT(!res.success && res.exitCode == -1, "cancel must report failure with exit code -1");

    assertRemoved(dir, "Song.mp4.part");
    assertRemoved(dir, "Song.mp4.ytdl");
    assertRemoved(dir, "Song.mp4.part-Frag3");
    assertRemoved(dir, "Song.temp.mp4");
    assertRemoved(dir, "Song.webp");
    assertRemoved(dir, "Song.jpg");

    for (const Decoy &d : decoys) assertDecoyUntouched(d);
    for (const Decoy &d : freshDecoys) assertDecoyUntouched(d);
    assertDecoyUntouched(outsideDecoy);
}

void testCancelBrackets(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    // Names with "[1080p]" must not be mangled by glob matching
    const Decoy notes = plantDecoy(dir, "Clip [1080p] notes.txt", "keep me", true);
    const Decoy foreignPart = plantDecoy(dir, "Clip [720p].mp4.part", "foreign", true);

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "cancel-brackets", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");
    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");

    assertRemoved(dir, "Clip [1080p].mp4.part");
    assertRemoved(dir, "Clip [1080p].mp4.part-Frag7");
    assertDecoyUntouched(notes);
    assertDecoyUntouched(foreignPart);
}

void testFinishRemovesOnlyReportedImages(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    QVector<Decoy> decoys = {
        plantDecoy(dir, "Song lyrics.txt", "my old lyrics", true),
        plantDecoy(dir, "Song (cover).jpg", "my old cover", true),
        plantDecoy(dir, "vacation photo.png", "my old photo", true),
    };

    ProcessRunner runner;
    RunResult res;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("[Merger]")) {
            // Unrelated images and texts saved *during* the download (fresh modification time)
            decoys << plantDecoy(dir, "Screenshot 2026-12-14.png", "unrelated screenshot", false);
            decoys << plantDecoy(dir, "notes.txt", "unrelated notes", false);
        }
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "finish-single", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");
    TEST_ASSERT(res.success && res.exitCode == 0, "expected successful finish");

    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Song.mp4")), "final media file missing");
    // Reported thumbnail/cover leftovers are removed after success
    assertRemoved(dir, "Song.webp");
    assertRemoved(dir, "Song.jpg");

    for (const Decoy &d : decoys) assertDecoyUntouched(d);
}

void testCancelPlaylistKeepsFinishedItem(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    const QVector<Decoy> decoys = {
        plantDecoy(dir, "Item 2 [1080p] notes.txt", "keep", true),
        plantDecoy(dir, "foreign.part", "foreign", true),
    };

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "cancel-playlist", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");
    const Decoy freshShot = plantDecoy(dir, "Screenshot.png", "shot", false);

    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");
    TEST_ASSERT(!res.success && res.exitCode == -1, "cancel must report exit code -1");

    // Finished item 1 stays; unfinished item 2 and its temp siblings are removed
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Item 1 [1080p].mp4")), "finished playlist item was deleted");
    assertRemoved(dir, "Item 2 [1080p].mp4.part");
    assertRemoved(dir, "Item 2 [1080p].mp4.ytdl");
    assertRemoved(dir, "Item 2 [1080p].mp4.part-Frag2");

    for (const Decoy &d : decoys) assertDecoyUntouched(d);
    assertDecoyUntouched(freshShot);
}

void testCancelWhilePausedWithUnreadOutput(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    QTemporaryDir markerDir;
    TEST_ASSERT(outputDir.isValid() && markerDir.isValid(), "temp dirs");
    const QString dir = outputDir.path();
    const QString marker = QDir(markerDir.path()).filePath("ready.marker");

    ProcessRunner runner;
    RunResult res;
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "cancel-playlist", dir, marker}, dir);

    // Wait for the engine to print and create its files *without* pumping our event loop, so the
    // lines are still unread when we pause and then cancel. Cleanup must still know item 2's files.
    QElapsedTimer timer;
    timer.start();
    while (!QFileInfo::exists(marker)) {
        TEST_ASSERT(timer.elapsed() < 10000, "fake engine never wrote ready marker");
        QThread::msleep(10);
    }
    TEST_ASSERT(runner.pause(), "pause failed");
    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");

    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Item 1 [1080p].mp4")), "finished item 1 deleted");
    assertRemoved(dir, "Item 2 [1080p].mp4.part");
    assertRemoved(dir, "Item 2 [1080p].mp4.ytdl");
    assertRemoved(dir, "Item 2 [1080p].mp4.part-Frag2");
}

void testCancelExtractKeepsPreexistingFile(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    // A file the user already had: yt-dlp reports it as "already downloaded" (no Destination line)
    const Decoy existing = plantDecoy(dir, "OldName.mp4", "user's existing video", true);

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "cancel-extract", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");
    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");

    assertRemoved(dir, "OldName.mp3");
    assertRemoved(dir, "OldName.temp.mp3");
    assertDecoyUntouched(existing);
}

void testExactTemplatePreexistingFileSurvives(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    // Pre-existing user file matching an exact -o template (without "%(")
    const QString targetPath = QDir(dir).filePath("CustomExact.mp4");
    const Decoy existing = plantDecoy(dir, "CustomExact.mp4", "user pre-existing exact file", true);
    const Decoy foreignPart = plantDecoy(dir, "foreign.part", "foreign", true);

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "exact-preexisting", dir, "-o", targetPath}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");
    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");

    assertDecoyUntouched(existing);
    assertDecoyUntouched(foreignPart);
}

void testExactTemplateNewFileCleanedOnCancel(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    // Target does not exist before start: its partial file must be cleaned on cancel
    const QString targetPath = QDir(dir).filePath("CustomNew.mp4");
    const Decoy decoy = plantDecoy(dir, "CustomNew lyrics.txt", "keep", true);

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "exact-new", dir, "-o", targetPath}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");
    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");

    assertRemoved(dir, "CustomNew.mp4.part");
    assertDecoyUntouched(decoy);
}

void testCancelSeparateStreams(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    const QVector<Decoy> decoys = {
        plantDecoy(dir, "Clip [240p] notes.txt", "keep notes", true),
        plantDecoy(dir, "foreign download.part", "foreign partial", true),
    };

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "cancel-separate-streams", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");
    const Decoy freshShot = plantDecoy(dir, "Screenshot.png", "fresh screenshot", false);

    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");
    TEST_ASSERT(!res.success && res.exitCode == -1, "cancel must report exit code -1");

    assertRemoved(dir, "Clip [240p].f133.mp4");
    assertRemoved(dir, "Clip [240p].f140.m4a.part");
    assertRemoved(dir, "Clip [240p].f140.m4a.ytdl");
    assertRemoved(dir, "Song.webp");
    assertRemoved(dir, "Song.jpg");

    for (const Decoy &d : decoys) assertDecoyUntouched(d);
    assertDecoyUntouched(freshShot);
}

void testCancelCyrillic(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    const Decoy notes = plantDecoy(dir, QStringLiteral("Тест кириллица заметки.txt"), "keep cyrillic notes", true);

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "cancel-cyrillic", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");
    const Decoy freshShot = plantDecoy(dir, QStringLiteral("Тест.png"), "fresh cyrillic png", false);

    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");
    TEST_ASSERT(!res.success && res.exitCode == -1, "cancel must report exit code -1");

    assertRemoved(dir, QStringLiteral("Тест кириллица [360p].mp4.part"));
    assertRemoved(dir, QStringLiteral("Тест кириллица [360p].mp4.part-Frag1"));
    assertRemoved(dir, QStringLiteral("Тест кириллица [360p].webp"));

    assertDecoyUntouched(notes);
    assertDecoyUntouched(freshShot);
}

void testCancelCombiningAccent(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    const Decoy plainNotes = plantDecoy(dir, QStringLiteral("ROSE notes.txt"), "plain E notes", true);
    const Decoy accentLyrics = plantDecoy(dir, QStringLiteral("ROSE\u0301 lyrics.txt"), "combining accent lyrics", true);

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "cancel-combining-accent", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");

    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");
    TEST_ASSERT(!res.success && res.exitCode == -1, "cancel must report exit code -1");

    assertRemoved(dir, QStringLiteral("ROSE\u0301 & Bruno Mars [360p].webp"));
    assertRemoved(dir, QStringLiteral("ROSE\u0301 & Bruno Mars [360p].mp4.part"));
    assertRemoved(dir, QStringLiteral("ROSE\u0301 & Bruno Mars [360p].mp4.part-Frag1"));

    assertDecoyUntouched(plainNotes);
    assertDecoyUntouched(accentLyrics);
}

void testCancelMixedPath(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    const Decoy notes = plantDecoy(dir, "Mixed Case notes.txt", "keep notes", true);

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "cancel-mixed-path", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");
    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");

    assertRemoved(dir, "Mixed Case.mp4.part");
    assertDecoyUntouched(notes);
}

void testAlreadyDownloadedEmbedKeepsPreexisting(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    const Decoy existing = plantDecoy(dir, "Old Video.mp4", "user's existing completed video", true);
    const Decoy notes = plantDecoy(dir, "Old Video notes.txt", "keep", true);

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "already-downloaded-embed", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "fake engine never became ready");
    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");

    assertDecoyUntouched(existing);
    assertDecoyUntouched(notes);
    assertRemoved(dir, "Old Video.webp");
    assertRemoved(dir, "Old Video.jpg");
    assertRemoved(dir, "Old Video.temp.mp4");
}

void testFinishPreexistingImageSurvives(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    const Decoy existingVideo = plantDecoy(dir, "Old Video.mp4", "existing mp4", true);
    const Decoy existingImage = plantDecoy(dir, "Old Video.jpg", "user's own cover art", true);

    ProcessRunner runner;
    RunResult res;
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "finish-preexisting-image", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");
    TEST_ASSERT(res.success && res.exitCode == 0, "expected successful finish");

    assertDecoyUntouched(existingVideo);
    assertDecoyUntouched(existingImage);
}

void testErrorAfterThumbnailCleansLeftovers(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    QVector<Decoy> decoys = {
        plantDecoy(dir, "Song lyrics.txt", "old lyrics", true),
        plantDecoy(dir, "foreign download.part", "foreign partial", true),
        plantDecoy(dir, "unrelated photo.jpg", "old unrelated photo", true),
    };

    ProcessRunner runner;
    RunResult res;
    bool freshPlanted = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (!freshPlanted && line.contains("Writing video thumbnail")) {
            decoys << plantDecoy(dir, "Screenshot.png", "fresh screenshot during error run", false);
            freshPlanted = true;
        }
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "error-after-thumbnail", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");
    TEST_ASSERT(!res.success && res.exitCode == 1, "expected error exit code 1");
    TEST_ASSERT(freshPlanted, "fresh decoy trigger line was not observed");

    assertRemoved(dir, "Song.webp");
    assertRemoved(dir, "Song.jpg");
    // Resume state must survive an error exit so yt-dlp can continue on retry
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Song [360p].f134.mp4.part")),
                "partial .part file must be kept on error exit");
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Song [360p].f134.mp4.ytdl")),
                ".ytdl state file must be kept on error exit");
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Song [360p].f134.mp4.part-Frag1")),
                ".part-Frag file must be kept on error exit");

    for (const Decoy &d : decoys) assertDecoyUntouched(d);
}

void testErrorMergeFailedCleansStreamsAndTemp(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    QVector<Decoy> decoys = {
        plantDecoy(dir, "Song lyrics.txt", "old lyrics", true),
        plantDecoy(dir, "foreign download.part", "foreign partial", true),
        plantDecoy(dir, "unrelated photo.jpg", "old unrelated photo", true),
    };

    ProcessRunner runner;
    RunResult res;
    bool freshPlanted = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (!freshPlanted && line.contains("[Merger]")) {
            decoys << plantDecoy(dir, "Screenshot.png", "fresh screenshot during merge failure", false);
            freshPlanted = true;
        }
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "error-merge-failed", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");
    TEST_ASSERT(!res.success && res.exitCode == 1, "expected error exit code 1");
    TEST_ASSERT(freshPlanted, "fresh decoy trigger line was not observed");

    // Completed intermediate streams are kept for reuse; post-processor temps and standalone covers are removed
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Song [360p].f134.mp4")),
                "completed .f134 stream must be kept on merge error");
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Song [360p].f140.m4a")),
                "completed .f140 stream must be kept on merge error");
    assertRemoved(dir, "Song [360p].temp.mp4");
    assertRemoved(dir, "Song [360p].keyframes.temp.mp4");
    assertRemoved(dir, "Song.webp");
    assertRemoved(dir, "Song.jpg");

    for (const Decoy &d : decoys) assertDecoyUntouched(d);
}

void testErrorEmbedFailedKeepsMergedOutput(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    QVector<Decoy> decoys = {
        plantDecoy(dir, "Song lyrics.txt", "old lyrics", true),
        plantDecoy(dir, "foreign download.part", "foreign partial", true),
        plantDecoy(dir, "unrelated photo.jpg", "old unrelated photo", true),
    };

    ProcessRunner runner;
    RunResult res;
    bool freshPlanted = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (!freshPlanted && line.contains("[EmbedThumbnail]")) {
            decoys << plantDecoy(dir, "Screenshot.png", "fresh screenshot during embed failure", false);
            freshPlanted = true;
        }
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "error-embed-failed", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");
    TEST_ASSERT(!res.success && res.exitCode == 1, "expected error exit code 1");
    TEST_ASSERT(freshPlanted, "fresh decoy trigger line was not observed");

    // Completed merged media file must survive an embed post-processing failure
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Song [360p].mp4")), "merged final mp4 must be kept on embed failure");
    assertRemoved(dir, "Song [360p].temp.mp4");
    assertRemoved(dir, "Song.webp");
    assertRemoved(dir, "Song.jpg");

    for (const Decoy &d : decoys) assertDecoyUntouched(d);
}

void testErrorThumbnailModeKeepsPreview(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    const QVector<Decoy> decoys = {
        plantDecoy(dir, "Song lyrics.txt", "old lyrics", true),
        plantDecoy(dir, "unrelated photo.jpg", "old unrelated photo", true),
    };

    ProcessRunner runner;
    RunResult res;
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "error-thumbnail-mode", dir, "--skip-download"}, dir);
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished signal not emitted");
    TEST_ASSERT(!res.success && res.exitCode == 1, "expected error exit code 1");

    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Song_preview.webp")),
                "preview image must not be deleted on error in thumbnail mode");
    for (const Decoy &d : decoys) assertDecoyUntouched(d);
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);

    const QString fakeEngine = resolveFakeEngine(argc, argv);
    if (!QFileInfo::exists(fakeEngine)) {
        std::cerr << "FAIL: fake_ytdlp helper executable not found: " << fakeEngine.toStdString() << std::endl;
        return 1;
    }

    struct Scenario {
        const char *name;
        std::function<void(const QString &)> fn;
    };

    const std::vector<Scenario> scenarios = {
        {"cancel-single", testCancelSingle},
        {"cancel-brackets", testCancelBrackets},
        {"finish-single", testFinishRemovesOnlyReportedImages},
        {"cancel-playlist", testCancelPlaylistKeepsFinishedItem},
        {"cancel-paused-unread-output", testCancelWhilePausedWithUnreadOutput},
        {"cancel-extract-preexisting", testCancelExtractKeepsPreexistingFile},
        {"exact-template-preexisting-survives", testExactTemplatePreexistingFileSurvives},
        {"exact-template-new-cleaned", testExactTemplateNewFileCleanedOnCancel},
        {"cancel-separate-streams", testCancelSeparateStreams},
        {"cancel-cyrillic", testCancelCyrillic},
        {"cancel-combining-accent", testCancelCombiningAccent},
        {"cancel-mixed-path", testCancelMixedPath},
        {"already-downloaded-embed", testAlreadyDownloadedEmbedKeepsPreexisting},
        {"finish-preexisting-image", testFinishPreexistingImageSurvives},
        {"error-after-thumbnail", testErrorAfterThumbnailCleansLeftovers},
        {"error-merge-failed", testErrorMergeFailedCleansStreamsAndTemp},
        {"error-embed-failed", testErrorEmbedFailedKeepsMergedOutput},
        {"error-thumbnail-mode", testErrorThumbnailModeKeepsPreview},
    };

    int passed = 0;
    int failed = 0;
    for (const Scenario &s : scenarios) {
        std::cout << "[RUN] " << s.name << std::endl;
        try {
            s.fn(fakeEngine);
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
