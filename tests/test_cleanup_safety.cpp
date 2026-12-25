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
#include <windows.h>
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

    const Decoy plainNotes = plantDecoy(dir, QStringLiteral("Cafe notes.txt"), "plain E notes", true);
    const Decoy accentLyrics = plantDecoy(dir, QStringLiteral("Cafe\u0301 lyrics.txt"), "combining accent lyrics", true);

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

    assertRemoved(dir, QStringLiteral("Cafe\u0301 Song [360p].webp"));
    assertRemoved(dir, QStringLiteral("Cafe\u0301 Song [360p].mp4.part"));
    assertRemoved(dir, QStringLiteral("Cafe\u0301 Song [360p].mp4.part-Frag1"));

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
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Old Video (1).mp4")),
                "new download must be saved as Old Video (1).mp4 without overwriting existing");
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

    // Output directory must stay completely free of temp/partial clutter
    assertRemoved(dir, "Song.webp");
    assertRemoved(dir, "Song.jpg");
    assertRemoved(dir, "Song [360p].f134.mp4.part");

    // Resume state must survive inside the kept per-job staging folder so retry resumes cleanly
    const QString stage = runner.stagingDir();
    TEST_ASSERT(!stage.isEmpty() && QFileInfo::exists(stage), "staging dir must be kept on error");
    assertRemoved(stage, "Song.webp");
    assertRemoved(stage, "Song.jpg");
    TEST_ASSERT(QFileInfo::exists(QDir(stage).filePath("Song [360p].f134.mp4.part")),
                "partial .part file must be kept in staging on error exit");
    TEST_ASSERT(QFileInfo::exists(QDir(stage).filePath("Song [360p].f134.mp4.ytdl")),
                ".ytdl state file must be kept in staging on error exit");
    TEST_ASSERT(QFileInfo::exists(QDir(stage).filePath("Song [360p].f134.mp4.part-Frag1")),
                ".part-Frag file must be kept in staging on error exit");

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

    // Output directory must stay completely clean; completed streams live in kept staging dir
    assertRemoved(dir, "Song [360p].f134.mp4");
    assertRemoved(dir, "Song [360p].f140.m4a");
    const QString stage = runner.stagingDir();
    TEST_ASSERT(!stage.isEmpty() && QFileInfo::exists(stage), "staging dir must be kept on merge error");
    TEST_ASSERT(QFileInfo::exists(QDir(stage).filePath("Song [360p].f134.mp4")),
                "completed .f134 stream must be kept in staging on merge error");
    TEST_ASSERT(QFileInfo::exists(QDir(stage).filePath("Song [360p].f140.m4a")),
                "completed .f140 stream must be kept in staging on merge error");
    assertRemoved(stage, "Song [360p].temp.mp4");
    assertRemoved(stage, "Song [360p].keyframes.temp.mp4");
    assertRemoved(stage, "Song.webp");
    assertRemoved(stage, "Song.jpg");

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

    const QString stage = runner.stagingDir();
    TEST_ASSERT(!stage.isEmpty() && QFileInfo::exists(stage), "staging dir must be kept on embed failure");
    TEST_ASSERT(QFileInfo::exists(QDir(stage).filePath("Song [360p].mp4")),
                "merged mp4 must be kept in staging on embed failure");
    assertRemoved(stage, "Song [360p].temp.mp4");
    assertRemoved(stage, "Song.webp");
    assertRemoved(stage, "Song.jpg");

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

    const QString stage = runner.stagingDir();
    TEST_ASSERT(!stage.isEmpty() && QFileInfo::exists(stage), "staging dir must be kept on thumbnail error");
    TEST_ASSERT(QFileInfo::exists(QDir(stage).filePath("Song_preview.webp")),
                "preview image must not be deleted in staging on error in thumbnail mode");
    for (const Decoy &d : decoys) assertDecoyUntouched(d);
}

void testStaleStagingSweep7DaysAndLockGuard(const QString &) {
    QTemporaryDir outputDir;
    QTemporaryDir externalDir;
    TEST_ASSERT(outputDir.isValid() && externalDir.isValid(), "temp dirs");
    const QString dir = outputDir.path();
    const Decoy extFile = plantDecoy(externalDir.path(), "outside.jpg", "keep outside", true);

    const QDateTime now = QDateTime::currentDateTime();
    const QDateTime days8Ago = now.addDays(-8);
    const QDateTime days6Ago = now.addDays(-6);
    const QDateTime days30Ago = now.addDays(-30);

    // 1. 8-day-old staging WITH .uml.lock -> must be swept
    const QString stale8 = QDir(dir).filePath(".uml_111111111111");
    TEST_ASSERT(QDir().mkpath(stale8), "mkpath stale8");
    TEST_ASSERT(writeTestFile(QDir(stale8).filePath(".uml.lock"), ""), "write lock stale8");
    TEST_ASSERT(writeTestFile(QDir(stale8).filePath("old.part"), "old"), "write part stale8");
    TEST_ASSERT(setTestFileModified(QDir(stale8).filePath(".uml.lock"), days8Ago), "mtime lock8");
    TEST_ASSERT(setTestFileModified(QDir(stale8).filePath("old.part"), days8Ago), "mtime part8");

    // 2. 6-day-old (>24h, <7d) staging WITH .uml.lock -> MUST BE KEPT
    const QString fresh6 = QDir(dir).filePath(".uml_222222222222");
    TEST_ASSERT(QDir().mkpath(fresh6), "mkpath fresh6");
    TEST_ASSERT(writeTestFile(QDir(fresh6).filePath(".uml.lock"), ""), "write lock fresh6");
    TEST_ASSERT(writeTestFile(QDir(fresh6).filePath("resume.part"), "multi-gb"), "write part fresh6");
    TEST_ASSERT(setTestFileModified(QDir(fresh6).filePath(".uml.lock"), days6Ago), "mtime lock6");
    TEST_ASSERT(setTestFileModified(QDir(fresh6).filePath("resume.part"), days6Ago), "mtime part6");

    // 3. 30-day-old folder matching .uml_<12hex> WITHOUT .uml.lock -> NEVER TOUCHED
    const QString noLock = QDir(dir).filePath(".uml_333333333333");
    TEST_ASSERT(QDir().mkpath(noLock), "mkpath noLock");
    const Decoy userFileInNoLock = plantDecoy(noLock, "precious.txt", "do not delete", true);
    TEST_ASSERT(setTestFileModified(userFileInNoLock.path, days30Ago), "mtime noLock");

    // 4. 30-day-old staging WITH .uml.lock actively locked -> MUST BE KEPT
    const QString activeLocked = QDir(dir).filePath(".uml_444444444444");
    TEST_ASSERT(QDir().mkpath(activeLocked), "mkpath activeLocked");
    const QString activeLockFile = QDir(activeLocked).filePath(".uml.lock");
    TEST_ASSERT(writeTestFile(activeLockFile, ""), "write active lock");
    TEST_ASSERT(setTestFileModified(activeLockFile, days30Ago), "mtime active lock");
    HANDLE hActive = CreateFileW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(activeLockFile).utf16()),
        GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    TEST_ASSERT(hActive != INVALID_HANDLE_VALUE, "lock active staging");

    // 5. NTFS junction named .uml_555555555555 pointing to externalDir -> externalDir MUST NEVER be touched
    const QString juncPath = QDir(dir).filePath(".uml_555555555555");
    TEST_ASSERT(writeTestFile(QDir(externalDir.path()).filePath(".uml.lock"), ""), "write ext lock");
    TEST_ASSERT(setTestFileModified(QDir(externalDir.path()).filePath(".uml.lock"), days30Ago), "mtime ext lock");
    const int mklinkRc = QProcess::execute(
        QStringLiteral("cmd.exe"),
        {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
         QDir::toNativeSeparators(juncPath), QDir::toNativeSeparators(externalDir.path())});
    TEST_ASSERT(mklinkRc == 0, "mklink /J failed");

    const int swept = ProcessRunner::sweepStaleStagingDirs(dir);
    CloseHandle(hActive);
    // Clean up junction before QTemporaryDir destructor
    QProcess::execute(QStringLiteral("cmd.exe"), {QStringLiteral("/c"), QStringLiteral("rmdir"), QDir::toNativeSeparators(juncPath)});

    TEST_ASSERT(swept == 1, "expected exactly 1 stale staging dir swept, got " + std::to_string(swept));
    TEST_ASSERT(!QFileInfo::exists(stale8), "8-day-old staging must be swept");
    TEST_ASSERT(QFileInfo::exists(QDir(fresh6).filePath("resume.part")), "6-day-old staging must be kept (< 7 days)");
    TEST_ASSERT(QFileInfo::exists(userFileInNoLock.path), "folder without .uml.lock must NEVER be touched");
    TEST_ASSERT(QFileInfo::exists(activeLocked), "actively locked staging must be kept");
    assertDecoyUntouched(extFile);
}

void testJunctionInsideStagingNeverFollowed(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    QTemporaryDir externalDir;
    TEST_ASSERT(outputDir.isValid() && externalDir.isValid(), "temp dirs");
    const QString dir = outputDir.path();
    const Decoy outsidePhoto = plantDecoy(externalDir.path(), "outside_photo.jpg", "precious outside photo", true);

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) {
        res = {true, ok, code};
    });

    runner.startDownload({fakeEngine, "cancel-single", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "never ready");
    const QString stage = runner.stagingDir();
    TEST_ASSERT(!stage.isEmpty() && QFileInfo::exists(stage), "staging dir missing");

    // Plant an NTFS junction INSIDE staging pointing to externalDir
    const QString innerJunc = QDir(stage).filePath("junc_out");
    const int mklinkRc = QProcess::execute(
        QStringLiteral("cmd.exe"),
        {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
         QDir::toNativeSeparators(innerJunc), QDir::toNativeSeparators(externalDir.path())});
    TEST_ASSERT(mklinkRc == 0, "inner mklink /J failed");

    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finished not emitted");
    TEST_ASSERT(!QFileInfo::exists(stage), "staging dir must be removed on cancel");
    assertDecoyUntouched(outsidePhoto);
}

void testTwoInstancesSameJobIsolated(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    QTemporaryDir gateDir;
    TEST_ASSERT(outputDir.isValid() && gateDir.isValid(), "temp dirs");
    const QString dir = outputDir.path();
    const QString gate = QDir(gateDir.path()).filePath("release.gate");
    const QString sameKey = QStringLiteral("abcdef012345");

    ProcessRunner r1;
    ProcessRunner r2;
    RunResult res1, res2;
    bool ready1 = false, ready2 = false;

    QObject::connect(&r1, &ProcessRunner::logOutputEmitted, [&](const QString &l) {
        if (l.contains("FAKE_YTDLP: READY")) ready1 = true;
    });
    QObject::connect(&r2, &ProcessRunner::logOutputEmitted, [&](const QString &l) {
        if (l.contains("FAKE_YTDLP: READY")) ready2 = true;
    });
    QObject::connect(&r1, &ProcessRunner::finished, [&](bool ok, int code) { res1 = {true, ok, code}; });
    QObject::connect(&r2, &ProcessRunner::finished, [&](bool ok, int code) { res2 = {true, ok, code}; });

    r1.startDownload({fakeEngine, "h1-concurrent-gated", dir, gate}, dir, sameKey);
    TEST_ASSERT(waitUntil([&] { return ready1; }), "instance 1 never ready");
    r2.startDownload({fakeEngine, "h1-concurrent-gated", dir, gate}, dir, sameKey);
    TEST_ASSERT(waitUntil([&] { return ready2; }), "instance 2 never ready");

    TEST_ASSERT(!r1.stagingDir().isEmpty() && !r2.stagingDir().isEmpty(), "staging dirs missing");
    TEST_ASSERT(r1.stagingDir().compare(r2.stagingDir(), Qt::CaseInsensitive) != 0,
                "two concurrent instances with same job MUST use distinct staging slots");

    TEST_ASSERT(writeTestFile(gate, "go"), "write gate");
    TEST_ASSERT(waitUntil([&] { return res1.finished && res2.finished; }), "instances did not finish");
    TEST_ASSERT(res1.success && res2.success, "both concurrent instances must succeed");
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Song.mp4")), "Song.mp4 missing");
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("Song (1).mp4")), "Song (1).mp4 missing");
    TEST_ASSERT(!QFileInfo::exists(r1.stagingDir()) && !QFileInfo::exists(r2.stagingDir()),
                "both staging dirs must be cleaned up on success");
}

void testRetryAfterErrorResumesAndCancelDeletesKeptStaging(const QString &fakeEngine) {
    // Subcase A: error -> retry resumes same staging -> cancel deletes staging + .part (F-05)
    {
        QTemporaryDir outputDir;
        TEST_ASSERT(outputDir.isValid(), "temp dir");
        const QString dir = outputDir.path();
        const QString jobKey = QStringLiteral("0123456789ab");

        ProcessRunner r1;
        RunResult res1;
        QObject::connect(&r1, &ProcessRunner::finished, [&](bool ok, int code) { res1 = {true, ok, code}; });
        r1.startDownload({fakeEngine, "h1-retry-resume-part", dir, "fail"}, dir, jobKey);
        TEST_ASSERT(waitUntil([&] { return res1.finished; }), "run 1 finish");
        TEST_ASSERT(!res1.success, "run 1 must fail");
        const QString keptStage = r1.stagingDir();
        TEST_ASSERT(QFileInfo::exists(QDir(keptStage).filePath("ResumeClip.mp4.part")), "part kept in staging");

        ProcessRunner r2;
        RunResult res2;
        bool ready2 = false;
        QObject::connect(&r2, &ProcessRunner::logOutputEmitted, [&](const QString &l) {
            if (l.contains("FAKE_YTDLP: READY")) ready2 = true;
        });
        QObject::connect(&r2, &ProcessRunner::finished, [&](bool ok, int code) { res2 = {true, ok, code}; });
        r2.startDownload({fakeEngine, "h1-retry-resume-part", dir, "cancel"}, dir, jobKey);
        TEST_ASSERT(waitUntil([&] { return ready2; }), "retry never ready");
        TEST_ASSERT(r2.stagingDir().compare(keptStage, Qt::CaseInsensitive) == 0, "retry must reuse kept staging");
        r2.cancel();
        TEST_ASSERT(waitUntil([&] { return res2.finished; }), "retry cancel finish");
        TEST_ASSERT(!QFileInfo::exists(keptStage), "cancelling a retry MUST delete the kept staging folder and .part");
    }

    // Subcase B: error -> retry resumes same staging -> finishes & deletes staging
    {
        QTemporaryDir outputDir;
        TEST_ASSERT(outputDir.isValid(), "temp dir");
        const QString dir = outputDir.path();
        const QString jobKey = QStringLiteral("0123456789ac");

        ProcessRunner r1;
        RunResult res1;
        QObject::connect(&r1, &ProcessRunner::finished, [&](bool ok, int code) { res1 = {true, ok, code}; });
        r1.startDownload({fakeEngine, "h1-retry-resume-part", dir, "fail"}, dir, jobKey);
        TEST_ASSERT(waitUntil([&] { return res1.finished; }), "run 1 finish");
        const QString keptStage = r1.stagingDir();

        ProcessRunner r2;
        RunResult res2;
        QObject::connect(&r2, &ProcessRunner::finished, [&](bool ok, int code) { res2 = {true, ok, code}; });
        r2.startDownload({fakeEngine, "h1-retry-resume-part", dir, "succeed"}, dir, jobKey);
        TEST_ASSERT(waitUntil([&] { return res2.finished; }), "run 2 finish");
        TEST_ASSERT(res2.success, "resumed retry must succeed");
        TEST_ASSERT(r2.stagingDir().compare(keptStage, Qt::CaseInsensitive) == 0, "must reuse kept staging");
        TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("ResumeClip.mp4")), "ResumeClip.mp4 missing in outputDir");
        TEST_ASSERT(!QFileInfo::exists(keptStage), "staging must be deleted after resumed success");
    }
}

void testCancelPreviewSubstringInVideoName(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();

    ProcessRunner runner;
    RunResult res;
    bool ready = false;
    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &l) {
        if (l.contains("FAKE_YTDLP: READY")) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) { res = {true, ok, code}; });

    runner.startDownload({fakeEngine, "h1-preview-substring-cancel", dir}, dir);
    TEST_ASSERT(waitUntil([&] { return ready; }), "ready");
    runner.cancel();
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "finish");
    TEST_ASSERT(!QFileInfo::exists(runner.stagingDir()), "staging dir with _preview video name must be deleted");
    assertRemoved(dir, "Game_preview_trailer.jpg");
    assertRemoved(dir, "Game_preview_trailer.mp4.part");
}

void testPlaylistRetryArchiveSkipsAlreadyMoved(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();
    const QString jobKey = QStringLiteral("fedcba987654");

    // Run 1: item 1 moves out to outputDir/pl_1.mp4 & records in .uml.archive; item 2 fails
    ProcessRunner r1;
    RunResult res1;
    QObject::connect(&r1, &ProcessRunner::finished, [&](bool ok, int code) { res1 = {true, ok, code}; });
    r1.startDownload({fakeEngine, "h1-playlist-archive-retry", dir, "fail2"}, dir, jobKey);
    TEST_ASSERT(waitUntil([&] { return res1.finished; }), "run 1 finish");
    TEST_ASSERT(!res1.success, "run 1 must fail on item 2");
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("pl_1.mp4")), "pl_1.mp4 must already be in outputDir");
    const QString keptStage = r1.stagingDir();
    TEST_ASSERT(QFileInfo::exists(keptStage), "staging with .uml.archive must be kept for playlist retry");

    // Run 2: retry skips item 1 via .uml.archive (NO pl_1 (1).mp4 duplicate!) and downloads item 2
    ProcessRunner r2;
    RunResult res2;
    QObject::connect(&r2, &ProcessRunner::finished, [&](bool ok, int code) { res2 = {true, ok, code}; });
    r2.startDownload({fakeEngine, "h1-playlist-archive-retry", dir, "ok2"}, dir, jobKey);
    TEST_ASSERT(waitUntil([&] { return res2.finished; }), "run 2 finish");
    TEST_ASSERT(res2.success, "run 2 must succeed");
    TEST_ASSERT(r2.stagingDir().compare(keptStage, Qt::CaseInsensitive) == 0, "must reuse staging dir");
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("pl_1.mp4")), "pl_1.mp4 must stay");
    TEST_ASSERT(!QFileInfo::exists(QDir(dir).filePath("pl_1 (1).mp4")), "item 1 must NOT be re-downloaded as duplicate!");
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("pl_2.mp4")), "pl_2.mp4 must be created");
    TEST_ASSERT(!QFileInfo::exists(keptStage), "staging must be deleted after retry succeeds");
}

void testThumbnailArchiveKeyWithNaSubstring(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");
    const QString dir = outputDir.path();
    const QString jobKey = QStringLiteral("aabbccddeeff");

    ProcessRunner runner;
    RunResult res;
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool ok, int code) { res = {true, ok, code}; });

    runner.startDownload({fakeEngine, "h1-thumb-na-id-archive", dir, "--skip-download"}, dir, jobKey);
    TEST_ASSERT(waitUntil([&] { return res.finished; }), "thumb archive test did not finish");
    TEST_ASSERT(!res.success && res.exitCode == 1, "expected exit code 1 from item 2 error");
    TEST_ASSERT(QFileInfo::exists(QDir(dir).filePath("p1_preview.jpg")),
                "item 1 preview must be moved to outputDir");

    const QString keptStage = runner.stagingDir();
    TEST_ASSERT(!keptStage.isEmpty() && QFileInfo::exists(keptStage),
                "staging with .uml.archive must be kept after partial thumbnail playlist error");
    const QString archiveContent = QString::fromUtf8(readTestFile(QDir(keptStage).filePath(".uml.archive")));
    TEST_ASSERT(archiveContent.contains(QStringLiteral("youtube aB3NA9kLmPq")),
                "valid video ID containing 'NA' must be recorded in .uml.archive, got: " + archiveContent.toStdString());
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
        {"stale-staging-sweep-7days-and-lock-guard", testStaleStagingSweep7DaysAndLockGuard},
        {"junction-inside-staging-never-followed", testJunctionInsideStagingNeverFollowed},
        {"two-instances-same-job-isolated", testTwoInstancesSameJobIsolated},
        {"retry-resume-and-retry-cancel", testRetryAfterErrorResumesAndCancelDeletesKeptStaging},
        {"cancel-preview-substring-in-video-name", testCancelPreviewSubstringInVideoName},
        {"playlist-retry-archive-skips-already-moved", testPlaylistRetryArchiveSkipsAlreadyMoved},
        {"thumbnail-archive-key-with-na-substring", testThumbnailArchiveKeyWithNaSubstring},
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
