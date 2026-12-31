// Stage H2 offscreen Qt UI regression tests (F-13 UI cancel/close, F-16, F-17).
// Uses ONLY the public API present in base 7853447 plus findChild by objectName
// so this exact source compiles unmodified on 7853447 (failing-before proof)
// and on Stage H2 (passing-after verification).
// Uses UML_CONFIG_PATH and QTemporaryDir exclusively; never touches ~/.uml_config.json.

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLibraryInfo>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTemporaryDir>
#include <QTimer>
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>
#include "CommandBuilder.h"
#include "MainPanel.h"
#include "MainWindow.h"
#include "ProcessRunner.h"
#include "SidebarWidget.h"
#include "test_helpers.h"

namespace {

int maybeRunFakeYtDlpMode(int argc, char *argv[]) {
    if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
        std::printf("2026.99.01\n");
        std::fflush(stdout);
        return 0;
    }
    if (argc >= 2 && std::strncmp(argv[argc - 1], "https://example.test/", 21) == 0) {
        const char *url = argv[argc - 1];
        if (std::strstr(url, "/hang-staged") != nullptr) {
            std::string stageDir;
            for (int i = 1; i < argc; ++i) {
                if (std::strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
                    stageDir = argv[++i];
                    break;
                }
            }
            if (!stageDir.empty()) {
                const std::string partFile = stageDir + "\\Locked.mp4.part";
                if (FILE *fp = std::fopen(partFile.c_str(), "wb")) {
                    std::fwrite("locked partial bytes", 1, 20, fp);
                    std::fclose(fp);
                }
                std::printf("[download] Destination: %s\\Locked.mp4\n", stageDir.c_str());
            }
            std::printf("[download]   5.0%% of 10.00MiB at 1.00MiB/s ETA 00:09\n");
            std::fflush(stdout);
            for (;;) {
                Sleep(60000);
            }
        }
        if (std::strstr(url, "/hang") != nullptr) {
            std::printf("[download]   5.0%% of 10.00MiB at 1.00MiB/s ETA 00:09\n");
            std::fflush(stdout);
            for (;;) {
                Sleep(60000);
            }
        }
        return 2;
    }
    return -1;
}

struct FileLockGuard {
    HANDLE handle = INVALID_HANDLE_VALUE;
    void lockExclusive(const QString &path) {
        const std::wstring wPath = QDir::toNativeSeparators(path).toStdWString();
        handle = CreateFileW(wPath.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        TEST_ASSERT(handle != INVALID_HANDLE_VALUE, "failed to lock file: " + path.toStdString());
    }
    void unlock() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }
    ~FileLockGuard() { unlock(); }
};

struct ConnectionGuard {
    QMetaObject::Connection conn;
    ~ConnectionGuard() {
        if (conn) {
            QObject::disconnect(conn);
        }
    }
};

void assertAllIdleEnabled(SidebarWidget *sidebar, MainPanel *panel, const std::string &ctx) {
    TEST_ASSERT(sidebar->updateEngineButton()->isEnabled(), ctx + ": update button must be enabled");
    TEST_ASSERT(panel->downloadButton()->isEnabled(), ctx + ": download button must be enabled");
    TEST_ASSERT(panel->audioOnlyButton()->isEnabled(), ctx + ": MP3 button must be enabled");
    TEST_ASSERT(panel->thumbnailButton()->isEnabled(), ctx + ": preview button must be enabled");
    TEST_ASSERT(!panel->pauseButton()->isEnabled(), ctx + ": pause button must be disabled");
    TEST_ASSERT(!panel->cancelButton()->isEnabled(), ctx + ": cancel button must be disabled");
}

} // namespace

int main(int argc, char *argv[]) {
    const int fakeRc = maybeRunFakeYtDlpMode(argc, argv);
    if (fakeRc >= 0) {
        return fakeRc;
    }

    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }

    QApplication app(argc, argv);

    QTemporaryDir sandbox;
    if (!sandbox.isValid()) {
        std::cerr << "FAIL: failed to create sandbox temp dir" << std::endl;
        return 1;
    }

    const QString tempConfig = QDir(sandbox.path()).filePath(QStringLiteral("uml_h2_ui_config.json"));
    qputenv("UML_CONFIG_PATH", tempConfig.toUtf8());

    const QString binDir = QDir(sandbox.path()).filePath(QStringLiteral("bin"));
    const QString downloadsDir = QDir(sandbox.path()).filePath(QStringLiteral("downloads"));
    if (!QDir().mkpath(binDir) || !QDir().mkpath(downloadsDir)) {
        std::cerr << "FAIL: failed to create sandbox subdirs" << std::endl;
        return 1;
    }

    const QString selfPath = QCoreApplication::applicationFilePath();
    const QString fakeYtDlpPath = QDir(binDir).filePath(QStringLiteral("yt-dlp.exe"));
    if (!QFile::copy(selfPath, fakeYtDlpPath)) {
        std::cerr << "FAIL: failed to stage fake yt-dlp.exe" << std::endl;
        return 1;
    }

    const QString qtBinDir = QLibraryInfo::path(QLibraryInfo::BinariesPath);
    const QByteArray oldPath = qgetenv("PATH");
    const QString newPath = QDir::toNativeSeparators(binDir) + QLatin1Char(';') +
                            QDir::toNativeSeparators(qtBinDir) + QLatin1Char(';') +
                            QString::fromLocal8Bit(oldPath);
    qputenv("PATH", newPath.toLocal8Bit());

    const QString resolvedYt = QDir::fromNativeSeparators(CommandBuilder::findYtDlpCmd());
    if (resolvedYt.compare(QDir::fromNativeSeparators(fakeYtDlpPath), Qt::CaseInsensitive) != 0) {
        std::cerr << "FAIL: CommandBuilder did not resolve sandbox fake yt-dlp.exe: "
                  << resolvedYt.toStdString() << std::endl;
        return 1;
    }

    MainWindow window;
    window.show();
    QCoreApplication::processEvents();

    SidebarWidget *sidebar = window.findChild<SidebarWidget *>();
    MainPanel *panel = window.findChild<MainPanel *>();
    ProcessRunner *runner = window.findChild<ProcessRunner *>();
    auto *logArea = panel ? panel->findChild<QPlainTextEdit *>(QStringLiteral("LogArea")) : nullptr;
    auto *statusLabel = panel ? panel->findChild<QLabel *>(QStringLiteral("StatusLabel")) : nullptr;
    auto *cropCheckBox = panel ? panel->findChild<QCheckBox *>(QStringLiteral("timeCropCheckbox")) : nullptr;
    auto *timeStartInput = panel ? panel->findChild<QLineEdit *>(QStringLiteral("timeStartInput")) : nullptr;
    auto *timeEndInput = panel ? panel->findChild<QLineEdit *>(QStringLiteral("timeEndInput")) : nullptr;
    auto *urlInput = panel ? panel->findChild<QLineEdit *>(QStringLiteral("UrlInput")) : nullptr;
    QPushButton *pasteBtn = panel ? panel->pasteButton() : nullptr;
    QPushButton *resetCropBtn = panel ? panel->resetCropButton() : nullptr;

    if (!sidebar || !panel || !runner || !logArea || !statusLabel || !cropCheckBox ||
        !timeStartInput || !timeEndInput || !urlInput || !pasteBtn || !resetCropBtn) {
        std::cerr << "FAIL: could not locate required MainWindow/MainPanel child widgets" << std::endl;
        return 1;
    }
    sidebar->setSavePath(downloadsDir);

    struct Scenario {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Scenario> scenarios = {
        {"F16_timestamp_url_prefills_only", [&]() {
            cropCheckBox->setChecked(false);
            timeStartInput->clear();

            const QString urlWithT = QStringLiteral("https://www.youtube.com/watch?v=jNQXAC9IVRw&t=10s");
            panel->setUrlText(urlWithT);
            QCoreApplication::processEvents();

            TEST_ASSERT(!cropCheckBox->isChecked(), "timestamp URL must NOT auto-enable crop checkbox");
            TEST_ASSERT(panel->timeStartText().isEmpty(),
                        "timeStartText() must be empty while checkbox is unchecked");
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("00:10"),
                        "timeStartInput must be prefilled with 00:10, got: " + timeStartInput->text().toStdString());
            TEST_ASSERT(statusLabel->text().contains(QStringLiteral("таймкод")),
                        "status must display timestamp hint, got: " + statusLabel->text().toStdString());

            const QStringList cmd = CommandBuilder::buildCommand(
                urlWithT, QStringLiteral("1080p"), DownloadMode::Video, downloadsDir,
                QString(), panel->timeStartText(), panel->timeEndText());
            TEST_ASSERT(!cmd.contains(QStringLiteral("--download-sections")),
                        "unchecked crop must NOT add --download-sections to command");

            // Switching to URL without t= clears the auto-filled input
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=jNQXAC9IVRw"));
            QCoreApplication::processEvents();
            TEST_ASSERT(!cropCheckBox->isChecked(), "checkbox must remain unchecked");
            TEST_ASSERT(timeStartInput->text().isEmpty(),
                        "auto-filled timeStartInput must be cleared when pasting URL without t=, got: " +
                        timeStartInput->text().toStdString());

            // Manual input is never overwritten by timestamp URL
            timeStartInput->setText(QStringLiteral("00:30"));
            panel->setUrlText(urlWithT);
            QCoreApplication::processEvents();
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("00:30"),
                        "manual timeStartInput must not be overwritten");
            TEST_ASSERT(!cropCheckBox->isChecked(), "checkbox must remain unchecked with manual input");

            // Manual checked checkbox + value are never cleared by URL without t=
            cropCheckBox->setChecked(true);
            timeStartInput->setText(QStringLiteral("00:20"));
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=jNQXAC9IVRw"));
            QCoreApplication::processEvents();
            TEST_ASSERT(cropCheckBox->isChecked(), "manual checked crop checkbox must stay checked");
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("00:20"),
                        "manual crop start must stay 00:20");

            // Reset UI state for subsequent scenarios
            cropCheckBox->setChecked(false);
            timeStartInput->clear();
        }},

        {"H4_crop_autofill_updates_and_clears_when_checked_preserves_user_typed", [&]() {
            cropCheckBox->setChecked(false);
            timeStartInput->clear();

            // 1. Paste URL 1 with &t=10s -> auto-fills 00:10; user checks crop checkbox to use it
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=aaa11111111&t=10s"));
            QCoreApplication::processEvents();
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("00:10"),
                        "URL 1 must auto-fill 00:10");
            cropCheckBox->setChecked(true);
            QCoreApplication::processEvents();
            TEST_ASSERT(panel->timeStartText() == QStringLiteral("00:10"),
                        "checked crop must expose auto-filled 00:10");

            // 2. While crop checkbox is ON, paste URL 2 with &t=45s -> auto-filled start updates to 00:45
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=bbb22222222&t=45s"));
            QCoreApplication::processEvents();
            TEST_ASSERT(cropCheckBox->isChecked(), "crop checkbox must remain checked");
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("00:45"),
                        "stale auto-filled 00:10 must update to 00:45 while crop is checked, got: " +
                        timeStartInput->text().toStdString());
            TEST_ASSERT(panel->timeStartText() == QStringLiteral("00:45"),
                        "timeStartText() must reflect updated 00:45");

            // 3. While crop checkbox is ON, paste URL 3 without t= -> stale auto-filled 00:45 is cleared!
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=ccc33333333"));
            QCoreApplication::processEvents();
            TEST_ASSERT(cropCheckBox->isChecked(), "crop checkbox itself must not be forcefully unchecked");
            TEST_ASSERT(timeStartInput->text().isEmpty(),
                        "stale auto-filled 00:45 must be cleared on URL without t= while crop is checked, got: " +
                        timeStartInput->text().toStdString());
            TEST_ASSERT(panel->timeStartText().isEmpty(),
                        "timeStartText() must be empty after clearing stale auto-filled start");

            // 4. While crop checkbox is ON and start is empty, paste URL with &t=90s -> auto-fills 01:30, then clears on URL without t=
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=ddd44444444&t=90s"));
            QCoreApplication::processEvents();
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("01:30"),
                        "empty start with crop checked must auto-fill 01:30, got: " + timeStartInput->text().toStdString());
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=eee55555555"));
            QCoreApplication::processEvents();
            TEST_ASSERT(timeStartInput->text().isEmpty(),
                        "auto-filled 01:30 must clear when switching to URL without t=");

            // 5. User manually types 00:10 (matching a URL timestamp!) while crop is ON -> NEVER overwritten or cleared
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=fff66666666&t=10s"));
            QCoreApplication::processEvents();
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("00:10"), "precondition: auto-filled 00:10");
            // Simulate user editing the field (clearing & re-typing 00:10)
            timeStartInput->clear();
            timeStartInput->setText(QStringLiteral("00:10"));
            QCoreApplication::processEvents();
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=ggg77777777&t=55s"));
            QCoreApplication::processEvents();
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("00:10"),
                        "user-typed 00:10 must NEVER be overwritten by new URL timestamp");
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=hhh88888888"));
            QCoreApplication::processEvents();
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("00:10"),
                        "user-typed 00:10 must NEVER be cleared by URL without timestamp");

            cropCheckBox->setChecked(false);
            timeStartInput->clear();
        }},

        {"UX_paste_url_and_reset_crop_buttons", [&]() {
            cropCheckBox->setChecked(false);
            timeStartInput->clear();
            timeEndInput->clear();
            panel->setUrlText(QString());
            QCoreApplication::processEvents();

            // Initial disabled state: Paste enabled while idle; Reset disabled while crop unchecked
            TEST_ASSERT(pasteBtn->isEnabled(), "paste button must be enabled while idle");
            TEST_ASSERT(!resetCropBtn->isEnabled(), "reset crop button must be disabled when crop checkbox is unchecked");

            // 1. Paste button inserts trimmed clipboard text and triggers timestamp autofill
            QClipboard *clipboard = QApplication::clipboard();
            TEST_ASSERT(clipboard != nullptr, "clipboard unavailable");
            const QString rawClip = QStringLiteral("   https://www.youtube.com/watch?v=paste123456&t=25s  \r\n");
            clipboard->setText(rawClip);
            pasteBtn->click();
            QCoreApplication::processEvents();

            TEST_ASSERT(panel->urlText() == QStringLiteral("https://www.youtube.com/watch?v=paste123456&t=25s"),
                        "paste button must insert trimmed clipboard URL, got: " + panel->urlText().toStdString());
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("00:25"),
                        "paste button must trigger timestamp autofill (00:25), got: " + timeStartInput->text().toStdString());

            // 2. Empty or whitespace-only clipboard must do nothing (keep existing URL intact)
            clipboard->setText(QStringLiteral("   \t\r\n  "));
            pasteBtn->click();
            QCoreApplication::processEvents();
            TEST_ASSERT(panel->urlText() == QStringLiteral("https://www.youtube.com/watch?v=paste123456&t=25s"),
                        "whitespace clipboard must NOT clear existing URL");

            clipboard->setText(QString());
            pasteBtn->click();
            QCoreApplication::processEvents();
            TEST_ASSERT(panel->urlText() == QStringLiteral("https://www.youtube.com/watch?v=paste123456&t=25s"),
                        "empty clipboard must NOT clear existing URL");

            // 3. Reset button clears both auto-filled Start and End without unchecking crop checkbox, and resets auto-fill state
            cropCheckBox->setChecked(true);
            QCoreApplication::processEvents();
            TEST_ASSERT(resetCropBtn->isEnabled(), "reset crop button must be enabled when crop is checked and idle");
            timeEndInput->setText(QStringLiteral("01:00"));
            QCoreApplication::processEvents();

            resetCropBtn->click();
            QCoreApplication::processEvents();
            TEST_ASSERT(cropCheckBox->isChecked(), "reset crop button must NOT uncheck crop checkbox");
            TEST_ASSERT(timeStartInput->text().isEmpty() && panel->timeStartText().isEmpty(),
                        "reset crop button must clear auto-filled Start field");
            TEST_ASSERT(timeEndInput->text().isEmpty() && panel->timeEndText().isEmpty(),
                        "reset crop button must clear End field");

            // After reset, pasting a new URL with &t=40s must autofill cleanly again
            panel->setUrlText(QStringLiteral("https://www.youtube.com/watch?v=afterreset1&t=40s"));
            QCoreApplication::processEvents();
            TEST_ASSERT(timeStartInput->text() == QStringLiteral("00:40"),
                        "autofill after reset must populate 00:40, got: " + timeStartInput->text().toStdString());

            // 4. Reset button also clears user-typed Start and End without unchecking crop checkbox
            timeStartInput->setText(QStringLiteral("00:12"));
            timeEndInput->setText(QStringLiteral("00:58"));
            QCoreApplication::processEvents();
            resetCropBtn->click();
            QCoreApplication::processEvents();
            TEST_ASSERT(cropCheckBox->isChecked(), "reset must keep crop checkbox checked after clearing manual values");
            TEST_ASSERT(timeStartInput->text().isEmpty() && timeEndInput->text().isEmpty(),
                        "reset must clear user-typed Start and End fields");

            // 5. Disabled states: downloading, cancelling, updating engine
            panel->setGuiDownloadingState(true);
            TEST_ASSERT(!pasteBtn->isEnabled() && !urlInput->isEnabled(),
                        "paste button must be disabled while downloading");
            TEST_ASSERT(!resetCropBtn->isEnabled() && !timeStartInput->isEnabled() && !timeEndInput->isEnabled(),
                        "reset crop button and crop inputs must be disabled while downloading");

            panel->setCancellingState(true);
            TEST_ASSERT(!pasteBtn->isEnabled() && !resetCropBtn->isEnabled(),
                        "paste and reset buttons must stay disabled while cancelling");

            panel->setGuiDownloadingState(false);
            TEST_ASSERT(pasteBtn->isEnabled() && resetCropBtn->isEnabled(),
                        "paste and reset buttons must re-enable after download ends (crop still checked)");

            panel->setUpdatingEngineState(true);
            TEST_ASSERT(!pasteBtn->isEnabled() && !urlInput->isEnabled(),
                        "paste button and URL input must be disabled while updating engine");
            TEST_ASSERT(!resetCropBtn->isEnabled() && !timeStartInput->isEnabled() && !timeEndInput->isEnabled(),
                        "reset crop button and crop inputs must be disabled while updating engine");

            panel->setUpdatingEngineState(false);
            TEST_ASSERT(pasteBtn->isEnabled() && resetCropBtn->isEnabled(),
                        "paste and reset buttons must re-enable after engine update finishes");

            // Unchecking crop disables reset button again
            cropCheckBox->setChecked(false);
            QCoreApplication::processEvents();
            TEST_ASSERT(!resetCropBtn->isEnabled(), "unchecking crop must disable reset crop button");
            panel->setUrlText(QString());
        }},

        {"F17_log_filter_thumbnails_convertor", [&]() {
            panel->clearLog();
            const QString line1 = QStringLiteral("[ThumbnailsConvertor] Converting thumbnail \"C:\\x.webp\" to jpg");
            const QString line2 = QStringLiteral("[EmbedThumbnail] ffmpeg: Adding thumbnail to \"C:\\x.mp4\"");
            window.onLogEmitted(line1);
            window.onLogEmitted(line2);
            QCoreApplication::processEvents();

            const QString text = logArea->toPlainText();
            TEST_ASSERT(text.contains(QStringLiteral("[ThumbnailsConvertor]")),
                        "LogArea must display [ThumbnailsConvertor] lines");
            TEST_ASSERT(text.contains(QStringLiteral("[EmbedThumbnail]")),
                        "LogArea must display [EmbedThumbnail] lines");
        }},

        {"F13_F17_cancel_locked_staging_ui", [&]() {
            bool finished = false;
            int exitCode = 0;
            ConnectionGuard connFin{QObject::connect(runner, &ProcessRunner::finished, [&](bool, int code) {
                finished = true;
                exitCode = code;
            })};

            panel->setUrlText(QStringLiteral("https://example.test/hang-staged"));
            panel->downloadButton()->click();
            TEST_ASSERT(waitUntil([&]() {
                return runner->isRunning() &&
                       !runner->stagingDir().isEmpty() &&
                       QFileInfo::exists(QDir(runner->stagingDir()).filePath(QStringLiteral("Locked.mp4.part")));
            }, 10000), "hang-staged did not create Locked.mp4.part in staging");

            const QString stage = runner->stagingDir();
            const QString partFile = QDir(stage).filePath(QStringLiteral("Locked.mp4.part"));

            FileLockGuard lockGuard;
            lockGuard.lockExclusive(partFile);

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

            QElapsedTimer clickTimer;
            clickTimer.start();
            panel->cancelButton()->click();
            const qint64 clickMs = clickTimer.elapsed();

            const QString statusRightAfterClick = statusLabel->text();
            const bool cancelDisabledRightAfterClick = !panel->cancelButton()->isEnabled();

            TEST_ASSERT(clickMs < 500,
                        "cancelButton()->click() blocked UI thread for " + std::to_string(clickMs) + " ms");
            TEST_ASSERT(statusRightAfterClick.contains(QStringLiteral("Отмена загрузки")),
                        "status must show cancelling state immediately, got: " + statusRightAfterClick.toStdString());
            TEST_ASSERT(cancelDisabledRightAfterClick,
                        "cancel button must be disabled while cancelling");

            const bool doneOk = waitUntil([&]() { return finished; }, 10000);
            pulse.stop();

            TEST_ASSERT(doneOk, "finished not emitted after locked-staging UI cancel");
            TEST_ASSERT(exitCode == -1, "expected exitCode -1");
            TEST_ASSERT(maxGapMs < 500,
                        "UI event loop stalled during cancel cleanup: maxGapMs=" + std::to_string(maxGapMs));

            const QString logText = logArea->toPlainText();
            TEST_ASSERT(!logText.contains(QStringLiteral("Временные файлы удалены")),
                        "must NOT claim temporary files were deleted when staging removal failed");
            TEST_ASSERT(logText.contains(QStringLiteral("часть временных файлов не удалось удалить")),
                        "must warn user that staging removal was incomplete");
            TEST_ASSERT(logText.contains(QFileInfo(stage).fileName(), Qt::CaseInsensitive),
                        "warning log must include staging directory name");
            TEST_ASSERT(statusLabel->text().startsWith(QStringLiteral("⚠")),
                        "status after failed cancel cleanup must start with ⚠, got: " + statusLabel->text().toStdString());
            assertAllIdleEnabled(sidebar, panel, "after-locked-cancel");

            lockGuard.unlock();
        }},

        {"F13_close_during_download_deferred_idempotent", [&]() {
            bool sawOutput = false;
            bool finished = false;
            ConnectionGuard connLog{QObject::connect(runner, &ProcessRunner::logOutputEmitted, [&](const QString &) {
                sawOutput = true;
            })};
            ConnectionGuard connFin{QObject::connect(runner, &ProcessRunner::finished, [&](bool, int) {
                finished = true;
            })};

            panel->setUrlText(QStringLiteral("https://example.test/hang"));
            panel->downloadButton()->click();
            TEST_ASSERT(waitUntil([&]() { return runner->isRunning() && sawOutput; }, 10000),
                        "hang download did not start");

            window.close();
            TEST_ASSERT(window.isVisible(), "window must defer close until async cancel finishes");
            TEST_ASSERT(runner->isRunning(), "runner must still be active/cancelling immediately after close()");

            // Repeated close during cancel must be idempotent (no crash, still deferred)
            window.close();
            TEST_ASSERT(window.isVisible(), "second close() during cancel must stay deferred");

            TEST_ASSERT(waitUntil([&]() { return finished; }, 10000), "cancel triggered by close() never finished");
            TEST_ASSERT(waitUntil([&]() { return !window.isVisible(); }, 5000),
                        "window did not close automatically after deferred cancel finished");
        }},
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
