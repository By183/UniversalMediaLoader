// Stage H2 process lifecycle regression tests (F-12, F-13, F-14).
// Uses ONLY the ProcessRunner API present in base 7853447 plus findChild<QProcess*>()
// so this exact source compiles unmodified on 7853447 (for failing-before proof)
// and on Stage H2 (for passing-after verification).

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVector>
#include <windows.h>
#include <cstdio>
#include <cstring>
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
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("FakeYtDlp.exe"));
}

QVector<DWORD> readPids(const QString &pidsFile) {
    QVector<DWORD> out;
    const QByteArray bytes = readTestFile(pidsFile);
    const QString text = QString::fromUtf8(bytes);
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &raw : lines) {
        const QStringList parts = raw.trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() >= 2) {
            bool ok = false;
            const unsigned long pid = parts[1].toULong(&ok);
            if (ok && pid > 0) {
                out.append(static_cast<DWORD>(pid));
            }
        }
    }
    return out;
}

bool readHeartbeat(const QString &hbFile, qint64 &outValue) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() <= 200) {
        const QByteArray bytes = readTestFile(hbFile).trimmed();
        if (!bytes.isEmpty()) {
            bool ok = false;
            const qint64 val = bytes.toLongLong(&ok);
            if (ok) {
                outValue = val;
                return true;
            }
        }
        QThread::msleep(5);
    }
    return false;
}

bool isPidDead(DWORD pid) {
    if (pid == 0) return true;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) {
        return true;
    }
    const DWORD waitRes = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return waitRes == WAIT_OBJECT_0;
}

bool waitAllDead(const QVector<DWORD> &pids, int timeoutMs = 3000) {
    return waitUntil([&]() {
        for (DWORD p : pids) {
            if (!isPidDead(p)) return false;
        }
        return true;
    }, timeoutMs);
}

struct TreeCleanupGuard {
    QString pidsFile;
    ~TreeCleanupGuard() {
        const QVector<DWORD> pids = readPids(pidsFile);
        for (DWORD p : pids) {
            if (!isPidDead(p)) {
                HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, p);
                if (h) {
                    TerminateProcess(h, 1);
                    CloseHandle(h);
                }
            }
        }
    }
};

struct FileLockGuard {
    HANDLE handle = INVALID_HANDLE_VALUE;
    void lockExclusive(const QString &path) {
        const std::wstring wPath = QDir::toNativeSeparators(path).toStdWString();
        handle = CreateFileW(wPath.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        TEST_ASSERT(handle != INVALID_HANDLE_VALUE, "failed to acquire exclusive lock on: " + path.toStdString());
    }
    void unlock() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }
    ~FileLockGuard() { unlock(); }
};

int runHostCrashMode(int argc, char *argv[]) {
    if (argc < 6) {
        return 2;
    }
    QCoreApplication app(argc, argv);
    const QString fakeEngine = QString::fromLocal8Bit(argv[2]);
    const QString workdir = QString::fromLocal8Bit(argv[3]);
    const QString pidsFile = QString::fromLocal8Bit(argv[4]);
    const QString hbFile = QString::fromLocal8Bit(argv[5]);

    ProcessRunner runner;
    QProcess *qp = runner.findChild<QProcess *>();
    if (!qp) {
        std::fprintf(stderr, "HOST: QProcess child not found\n");
        std::fflush(stderr);
        return 4;
    }

    bool startedSync = false;
    QObject::connect(qp, &QProcess::started, &app, [&]() {
        startedSync = true;
        Sleep(300);
    }, Qt::DirectConnection);

    runner.startDownload({fakeEngine, QStringLiteral("h2-tree"), workdir, pidsFile, hbFile}, workdir);
    std::printf("STARTED_SYNC=%d\n", startedSync ? 1 : 0);
    std::fflush(stdout);

    if (!waitUntil([&]() { return readPids(pidsFile).size() >= 3; }, 10000)) {
        std::fprintf(stderr, "HOST: 3 pids never appeared\n");
        std::fflush(stderr);
        return 3;
    }

    // Simulate sudden host crash without running ~ProcessRunner()
    TerminateProcess(GetCurrentProcess(), 99);
    return 99;
}

void testF12PauseSuspendsWholeTreeInclGrandchild(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    QTemporaryDir metaDir;
    TEST_ASSERT(outputDir.isValid() && metaDir.isValid(), "temp dirs");

    const QString pidsFile = QDir(metaDir.path()).filePath(QStringLiteral("pids.txt"));
    const QString hbFile = QDir(metaDir.path()).filePath(QStringLiteral("heartbeat.txt"));
    TreeCleanupGuard treeGuard{pidsFile};

    ProcessRunner runner;
    bool ready = false;
    bool finished = false;
    int exitCode = 0;

    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains(QStringLiteral("FAKE_YTDLP: READY"))) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool, int code) {
        finished = true;
        exitCode = code;
    });

    runner.startDownload({fakeEngine, QStringLiteral("h2-tree"), outputDir.path(), pidsFile, hbFile}, outputDir.path());
    TEST_ASSERT(waitUntil([&]() { return ready && readPids(pidsFile).size() >= 3; }, 10000),
                "h2-tree did not reach READY with 3 PIDs");
    const QVector<DWORD> pids = readPids(pidsFile);
    TEST_ASSERT(pids.size() == 3, "expected exactly 3 PIDs in tree");
    const QString stage = runner.stagingDir();

    // Sanity: grandchild heartbeat is actively incrementing before pause
    qint64 hb0 = 0;
    TEST_ASSERT(readHeartbeat(hbFile, hb0), "failed to read initial heartbeat");
    TEST_ASSERT(waitUntil([&]() {
        qint64 cur = 0;
        return readHeartbeat(hbFile, cur) && cur > hb0;
    }, 3000), "grandchild heartbeat was not advancing before pause");

    TEST_ASSERT(runner.pause(), "pause() returned false");
    // Short settle window for in-flight write, then snapshot heartbeat
    QElapsedTimer settle;
    settle.start();
    while (settle.elapsed() < 150) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(10);
    }

    qint64 h1 = 0;
    TEST_ASSERT(readHeartbeat(hbFile, h1), "failed to read heartbeat h1 after pause");

    QElapsedTimer hold;
    hold.start();
    while (hold.elapsed() < 600) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(10);
    }

    qint64 h2 = 0;
    TEST_ASSERT(readHeartbeat(hbFile, h2), "failed to read heartbeat h2 during pause");
    TEST_ASSERT(h1 == h2,
                "grandchild kept running while paused: h1=" + std::to_string(h1) +
                " h2=" + std::to_string(h2));

    TEST_ASSERT(runner.resume(), "resume() returned false");
    TEST_ASSERT(waitUntil([&]() {
        qint64 cur = 0;
        return readHeartbeat(hbFile, cur) && cur > h2;
    }, 3000), "grandchild did not resume advancing heartbeat");

    runner.cancel();
    TEST_ASSERT(waitUntil([&]() { return finished; }, 10000), "finished not emitted after cancel");
    TEST_ASSERT(exitCode == -1, "cancel must emit exitCode -1");
    TEST_ASSERT(waitAllDead(pids, 3000), "some tree PIDs survived cancel");
    if (!stage.isEmpty()) {
        TEST_ASSERT(!QFileInfo::exists(stage), "staging dir leaked after cancel");
    }
}

void testF12CancelWhilePausedKillsTree(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    QTemporaryDir metaDir;
    TEST_ASSERT(outputDir.isValid() && metaDir.isValid(), "temp dirs");

    const QString pidsFile = QDir(metaDir.path()).filePath(QStringLiteral("pids.txt"));
    const QString hbFile = QDir(metaDir.path()).filePath(QStringLiteral("heartbeat.txt"));
    TreeCleanupGuard treeGuard{pidsFile};

    ProcessRunner runner;
    bool ready = false;
    bool finished = false;
    int exitCode = 0;

    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains(QStringLiteral("FAKE_YTDLP: READY"))) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool, int code) {
        finished = true;
        exitCode = code;
    });

    runner.startDownload({fakeEngine, QStringLiteral("h2-tree"), outputDir.path(), pidsFile, hbFile}, outputDir.path());
    TEST_ASSERT(waitUntil([&]() { return ready && readPids(pidsFile).size() >= 3; }, 10000),
                "h2-tree did not reach READY with 3 PIDs");
    const QVector<DWORD> pids = readPids(pidsFile);
    const QString stage = runner.stagingDir();

    TEST_ASSERT(runner.pause(), "pause() failed");
    runner.cancel();
    TEST_ASSERT(waitUntil([&]() { return finished; }, 10000), "finished not emitted after cancel while paused");
    TEST_ASSERT(exitCode == -1, "cancel while paused must emit exitCode -1");
    TEST_ASSERT(waitAllDead(pids, 3000), "tree PIDs survived cancel while paused");
    if (!stage.isEmpty()) {
        TEST_ASSERT(!QFileInfo::exists(stage), "staging dir leaked after cancel while paused");
    }
}

void testF13CancelNonblockingWithLockedStagingFile(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    QTemporaryDir secondOutDir;
    TEST_ASSERT(outputDir.isValid() && secondOutDir.isValid(), "temp dirs");

    ProcessRunner runner;
    bool ready = false;
    bool finished = false;
    int exitCode = 0;
    QStringList logs;

    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        logs.append(line);
        if (line.contains(QStringLiteral("FAKE_YTDLP: READY"))) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool, int code) {
        finished = true;
        exitCode = code;
    });

    runner.startDownload({fakeEngine, QStringLiteral("cancel-single"), outputDir.path()}, outputDir.path());
    TEST_ASSERT(waitUntil([&]() { return ready; }, 10000), "cancel-single never became READY");

    const QString stage = runner.stagingDir();
    TEST_ASSERT(!stage.isEmpty(), "staging dir empty");
    const QString partFile = QDir(stage).filePath(QStringLiteral("Song.mp4.part"));
    TEST_ASSERT(QFileInfo::exists(partFile), "Song.mp4.part missing in staging");

    FileLockGuard lockGuard;
    lockGuard.lockExclusive(partFile);

    // 20 ms heartbeat timer to detect any GUI-thread freeze during cancel & async cleanup
    QTimer pulse;
    pulse.setInterval(20);
    QElapsedTimer tickTimer;
    tickTimer.start();
    qint64 maxGapMs = 0;
    QObject::connect(&pulse, &QTimer::timeout, [&]() {
        const qint64 gap = tickTimer.restart();
        if (gap > maxGapMs) maxGapMs = gap;
    });
    pulse.start();

    const DWORD rootPid = static_cast<DWORD>(runner.processId());
    TEST_ASSERT(rootPid > 0, "root PID must be valid");

    QElapsedTimer cancelTimer;
    cancelTimer.start();
    runner.cancel();
    const qint64 cancelCallMs = cancelTimer.elapsed();
    TEST_ASSERT(cancelCallMs < 500,
                "cancel() blocked calling thread for " + std::to_string(cancelCallMs) + " ms");

    bool cleanupWindowSeen = false;
    bool checkedReject = false;

    const bool doneOk = waitUntil([&]() {
        if (!finished && isPidDead(rootPid) && runner.processId() == 0) {
            cleanupWindowSeen = true;
            TEST_ASSERT(runner.isRunning(), "isRunning() must remain true while async staging cleanup is active");
            if (!checkedReject) {
                checkedReject = true;
                runner.startDownload({fakeEngine, QStringLiteral("finish-single"), secondOutDir.path()}, secondOutDir.path());
                TEST_ASSERT(runner.stagingDir().compare(stage, Qt::CaseInsensitive) == 0,
                            "startDownload() must be rejected during async cleanup window");
                TEST_ASSERT(runner.processId() == 0, "rejected startDownload() must not spawn a new process");
            }
        }
        return finished;
    }, 10000);
    pulse.stop();

    TEST_ASSERT(doneOk, "finished not emitted after async cancel with locked staging file");
    TEST_ASSERT(exitCode == -1, "expected exitCode -1");
    TEST_ASSERT(cleanupWindowSeen, "expected to observe async cleanup window after root process exit");
    TEST_ASSERT(maxGapMs < 500, "event loop stalled during async cancel cleanup: maxGapMs=" + std::to_string(maxGapMs));
    TEST_ASSERT(!QFileInfo::exists(QDir(secondOutDir.path()).filePath(QStringLiteral("Song.mp4"))),
                "rejected second download unexpectedly ran");

    bool sawWarn = false;
    for (const QString &l : logs) {
        if (l.contains(QStringLiteral("Не удалось полностью удалить временную папку"))) {
            sawWarn = true;
            break;
        }
    }
    TEST_ASSERT(sawWarn, "missing warning about locked staging directory");
    TEST_ASSERT(QFileInfo::exists(stage) && QFileInfo::exists(partFile),
                "locked staging dir and Song.mp4.part must still exist");

    lockGuard.unlock();
}

void testF13CancelUnlockedFastAndClean(const QString &fakeEngine) {
    QTemporaryDir outputDir;
    TEST_ASSERT(outputDir.isValid(), "temp dir");

    ProcessRunner runner;
    bool ready = false;
    bool finished = false;
    int exitCode = 0;

    QObject::connect(&runner, &ProcessRunner::logOutputEmitted, [&](const QString &line) {
        if (line.contains(QStringLiteral("FAKE_YTDLP: READY"))) ready = true;
    });
    QObject::connect(&runner, &ProcessRunner::finished, [&](bool, int code) {
        finished = true;
        exitCode = code;
    });

    runner.startDownload({fakeEngine, QStringLiteral("cancel-single"), outputDir.path()}, outputDir.path());
    TEST_ASSERT(waitUntil([&]() { return ready; }, 10000), "cancel-single never became READY");
    const QString stage = runner.stagingDir();

    QElapsedTimer t;
    t.start();
    runner.cancel();
    const qint64 callMs = t.elapsed();
    TEST_ASSERT(callMs < 500, "cancel() blocked for " + std::to_string(callMs) + " ms");

    TEST_ASSERT(waitUntil([&]() { return finished; }, 5000), "finished not emitted after unlocked cancel");
    TEST_ASSERT(exitCode == -1, "expected exitCode -1");
    TEST_ASSERT(!QFileInfo::exists(stage), "staging dir was not removed after unlocked cancel");
}

void testF14TreeInJobDespiteSlowStartHostCrash(const QString &fakeEngine) {
    QTemporaryDir workDir;
    QTemporaryDir metaDir;
    TEST_ASSERT(workDir.isValid() && metaDir.isValid(), "temp dirs");

    const QString pidsFile = QDir(metaDir.path()).filePath(QStringLiteral("pids.txt"));
    const QString hbFile = QDir(metaDir.path()).filePath(QStringLiteral("heartbeat.txt"));
    TreeCleanupGuard treeGuard{pidsFile};

    QProcess host;
    const QString selfExe = QCoreApplication::applicationFilePath();
    host.start(selfExe, {QStringLiteral("--host-crash"), fakeEngine, workDir.path(), pidsFile, hbFile});
    TEST_ASSERT(host.waitForFinished(20000), "host-crash subprocess timed out");

    const QString hostOut = QString::fromUtf8(host.readAllStandardOutput()).trimmed();
    const QString hostErr = QString::fromUtf8(host.readAllStandardError()).trimmed();
    std::cout << "  [HOST_OUTPUT] " << hostOut.toStdString() << std::endl;
    if (!hostErr.isEmpty()) {
        std::cout << "  [HOST_STDERR] " << hostErr.toStdString() << std::endl;
    }

    TEST_ASSERT(host.exitCode() == 99,
                "expected host crash exit code 99, got " + std::to_string(host.exitCode()));

    const QVector<DWORD> pids = readPids(pidsFile);
    TEST_ASSERT(pids.size() == 3, "expected 3 tree PIDs written before host crash, got " + std::to_string(pids.size()));
    TEST_ASSERT(waitAllDead(pids, 3000),
                "child/grandchild escaped Job Object and survived host TerminateProcess (F-14)");
}

} // namespace

int main(int argc, char *argv[]) {
    if (argc >= 2 && std::strcmp(argv[1], "--host-crash") == 0) {
        return runHostCrashMode(argc, argv);
    }

    QCoreApplication app(argc, argv);
    const QString fakeEngine = resolveFakeEngine(argc, argv);
    if (!QFileInfo::exists(fakeEngine)) {
        std::cerr << "FAIL: FakeYtDlp.exe not found: " << fakeEngine.toStdString() << std::endl;
        return 1;
    }

    struct Scenario {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Scenario> scenarios = {
        {"F12_pause_suspends_whole_tree_incl_grandchild", [&]() { testF12PauseSuspendsWholeTreeInclGrandchild(fakeEngine); }},
        {"F12_cancel_while_paused_kills_tree", [&]() { testF12CancelWhilePausedKillsTree(fakeEngine); }},
        {"F13_cancel_nonblocking_with_locked_staging_file", [&]() { testF13CancelNonblockingWithLockedStagingFile(fakeEngine); }},
        {"F13_cancel_unlocked_fast_and_clean", [&]() { testF13CancelUnlockedFastAndClean(fakeEngine); }},
        {"F14_tree_in_job_despite_slow_start_hostcrash", [&]() { testF14TreeInJobDespiteSlowStartHostCrash(fakeEngine); }},
    };

    int passed = 0;
    int failed = 0;
    for (const Scenario &s : scenarios) {
        std::cout << "[RUN] " << s.name << std::endl;
        try {
            s.fn();
            std::cout << "[PASS] " << s.name << std::endl;
            ++passed;
        } catch (const TestFailure &f) {
            std::cerr << "[FAIL] " << s.name << ": " << f.what() << std::endl;
            ++failed;
        } catch (const std::exception &ex) {
            std::cerr << "[FAIL] " << s.name << ": unexpected exception: " << ex.what() << std::endl;
            ++failed;
        }
    }

    std::cout << passed << " passed, " << failed << " failed" << std::endl;
    return failed == 0 ? 0 : 1;
}
