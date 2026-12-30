// Deterministic offscreen Qt tests for startup theme toggle sync and atomic QSaveFile config save (Fix 4).
// Runs under QT_QPA_PLATFORM=offscreen and points UML_CONFIG_PATH exclusively inside QTemporaryDir;
// never touches real ~/.uml_config.json or Downloads.
// Intentionally uses only public APIs present on pre-fix commit aba46a1 so the exact same test
// compiles and fails on aba46a1 (reproducing the light-theme toggle desync and startup rewrite).

#include <QAbstractAnimation>
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPropertyAnimation>
#include <QTemporaryDir>
#include <cmath>
#include <functional>
#include <iostream>
#include <string>
#include <vector>
#include <windows.h>
#include "AppVersion.h"
#include "MainWindow.h"
#include "SidebarWidget.h"
#include "ToggleSwitch.h"
#include "test_helpers.h"

namespace {

constexpr double kEps = 1e-6;

QByteArray readAllBytes(const QString &path) {
    QFile f(path);
    TEST_ASSERT(f.open(QIODevice::ReadOnly), "cannot open for read: " + path.toStdString());
    return f.readAll();
}

void writeExactBytes(const QString &path, const QByteArray &data) {
    const QFileInfo fi(path);
    TEST_ASSERT(fi.dir().mkpath(QStringLiteral(".")), "mkpath failed for " + path.toStdString());
    QFile f(path);
    TEST_ASSERT(f.open(QIODevice::WriteOnly | QIODevice::Truncate),
                "cannot open for write: " + path.toStdString());
    TEST_ASSERT(f.write(data) == data.size(), "short write to " + path.toStdString());
    f.close();
}

void backdateFileMtime(const QString &path, int secondsAgo) {
    QFile f(path);
    TEST_ASSERT(f.open(QIODevice::ReadWrite), "cannot open to set mtime: " + path.toStdString());
    const QDateTime past = QDateTime::currentDateTimeUtc().addSecs(-secondsAgo);
    TEST_ASSERT(f.setFileTime(past, QFileDevice::FileModificationTime),
                "setFileTime failed: " + path.toStdString());
    f.close();
}

QDateTime fileMtimeUtc(const QString &path) {
    QFileInfo fi(path);
    fi.refresh();
    return fi.lastModified().toUTC();
}

QStringList listDirFiles(const QString &dirPath) {
    QDir dir(dirPath);
    return dir.entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name);
}

void setConfigEnv(const QString &path) {
    TEST_ASSERT(qputenv("UML_CONFIG_PATH", QFile::encodeName(path)), "qputenv UML_CONFIG_PATH failed");
}

struct ThemeWidgets {
    SidebarWidget *sidebar = nullptr;
    ToggleSwitch *toggle = nullptr;
    QPropertyAnimation *anim = nullptr;
};

ThemeWidgets findThemeWidgets(MainWindow &win) {
    ThemeWidgets w;
    w.sidebar = win.findChild<SidebarWidget *>();
    TEST_ASSERT(w.sidebar != nullptr, "SidebarWidget child not found");
    w.toggle = w.sidebar->findChild<ToggleSwitch *>();
    TEST_ASSERT(w.toggle != nullptr, "ToggleSwitch child not found");
    w.anim = w.toggle->findChild<QPropertyAnimation *>();
    TEST_ASSERT(w.anim != nullptr, "QPropertyAnimation child not found on ToggleSwitch");
    return w;
}

void testStartupSavedLightTheme() {
    QTemporaryDir tempDir;
    TEST_ASSERT(tempDir.isValid(), "temp dir");
    const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("uml_config.json"));
    const QString saveDir = QDir(tempDir.path()).filePath(QStringLiteral("downloads"));

    const QByteArray initialBytes =
        QStringLiteral("{\n  \"is_dark\": false,\n  \"output_dir\": \"%1\",\n  \"startup_sentinel\": \"do-not-rewrite-light\"\n}\n")
            .arg(QDir::fromNativeSeparators(saveDir))
            .toUtf8();
    writeExactBytes(cfgPath, initialBytes);
    backdateFileMtime(cfgPath, 15);
    const QDateTime mtimeBefore = fileMtimeUtc(cfgPath);

    setConfigEnv(cfgPath);
    qApp->setStyleSheet(QString());

    MainWindow win;
    const ThemeWidgets w = findThemeWidgets(win);

    TEST_ASSERT(qApp->styleSheet().contains(QStringLiteral("Light Theme Stylesheet")),
                "light theme stylesheet must be applied on startup");
    TEST_ASSERT(!w.toggle->isChecked(),
                "theme toggle must be unchecked (light) on startup, not stuck on dark");
    TEST_ASSERT(w.anim->state() != QAbstractAnimation::Running,
                "toggle animation must NOT be running after startup initialization");
    TEST_ASSERT(std::abs(w.toggle->handlePosition() - 0.0) <= kEps,
                "visual thumb handlePosition must already be at light endpoint 0.0, got " +
                    std::to_string(w.toggle->handlePosition()));

    const QByteArray bytesAfter = readAllBytes(cfgPath);
    TEST_ASSERT(bytesAfter == initialBytes,
                "config file must NOT be rewritten during startup (sentinel/bytes changed)");
    TEST_ASSERT(fileMtimeUtc(cfgPath) == mtimeBefore,
                "config file mtime must NOT change during startup");
    TEST_ASSERT(listDirFiles(tempDir.path()) == QStringList({QStringLiteral("uml_config.json")}),
                "no stray temp files may appear in config dir during startup");
}

void testStartupSavedDarkTheme() {
    QTemporaryDir tempDir;
    TEST_ASSERT(tempDir.isValid(), "temp dir");
    const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("uml_config.json"));
    const QString saveDir = QDir(tempDir.path()).filePath(QStringLiteral("downloads"));

    const QByteArray initialBytes =
        QStringLiteral("{\n  \"is_dark\": true,\n  \"output_dir\": \"%1\",\n  \"startup_sentinel\": \"do-not-rewrite-dark\"\n}\n")
            .arg(QDir::fromNativeSeparators(saveDir))
            .toUtf8();
    writeExactBytes(cfgPath, initialBytes);
    backdateFileMtime(cfgPath, 15);
    const QDateTime mtimeBefore = fileMtimeUtc(cfgPath);

    setConfigEnv(cfgPath);
    qApp->setStyleSheet(QString());

    MainWindow win;
    const ThemeWidgets w = findThemeWidgets(win);

    TEST_ASSERT(qApp->styleSheet().contains(QStringLiteral("Dark Theme Stylesheet")),
                "dark theme stylesheet must be applied on startup");
    TEST_ASSERT(w.toggle->isChecked(),
                "theme toggle must be checked (dark) on startup");
    TEST_ASSERT(w.anim->state() != QAbstractAnimation::Running,
                "toggle animation must NOT be running after dark-theme startup");
    TEST_ASSERT(std::abs(w.toggle->handlePosition() - 1.0) <= kEps,
                "visual thumb handlePosition must already be at dark endpoint 1.0, got " +
                    std::to_string(w.toggle->handlePosition()));

    const QByteArray bytesAfter = readAllBytes(cfgPath);
    TEST_ASSERT(bytesAfter == initialBytes,
                "config file must NOT be rewritten during dark-theme startup");
    TEST_ASSERT(fileMtimeUtc(cfgPath) == mtimeBefore,
                "config file mtime must NOT change during dark-theme startup");
    TEST_ASSERT(listDirFiles(tempDir.path()) == QStringList({QStringLiteral("uml_config.json")}),
                "no stray temp files may appear in config dir during dark-theme startup");
}

void testStartupMissingAndCorruptedConfig() {
    // 3a. Missing config file -> clean fallback to default dark theme, file not created on startup
    {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");
        const QString missingCfg = QDir(tempDir.path()).filePath(QStringLiteral("absent/uml_config.json"));
        setConfigEnv(missingCfg);
        qApp->setStyleSheet(QString());

        MainWindow win;
        const ThemeWidgets w = findThemeWidgets(win);

        TEST_ASSERT(qApp->styleSheet().contains(QStringLiteral("Dark Theme Stylesheet")),
                    "missing config must fall back to default dark theme");
        TEST_ASSERT(w.toggle->isChecked(), "missing config toggle must sync to default dark theme");
        TEST_ASSERT(w.anim->state() != QAbstractAnimation::Running,
                    "missing config startup must not run toggle animation");
        TEST_ASSERT(std::abs(w.toggle->handlePosition() - 1.0) <= kEps,
                    "missing config handlePosition must be 1.0");
        TEST_ASSERT(!QFileInfo::exists(missingCfg),
                    "missing config file must NOT be created during startup");
    }

    // 3b. Corrupted invalid JSON -> clean fallback to default dark theme without crash or overwrite
    {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");
        const QString corruptCfg = QDir(tempDir.path()).filePath(QStringLiteral("corrupt.json"));
        const QByteArray corruptBytes("{invalid_json: [1, 2, ");
        writeExactBytes(corruptCfg, corruptBytes);
        setConfigEnv(corruptCfg);
        qApp->setStyleSheet(QString());

        MainWindow win;
        const ThemeWidgets w = findThemeWidgets(win);

        TEST_ASSERT(qApp->styleSheet().contains(QStringLiteral("Dark Theme Stylesheet")),
                    "corrupted JSON must fall back to default dark theme");
        TEST_ASSERT(w.toggle->isChecked(), "corrupted JSON toggle must sync to default dark theme");
        TEST_ASSERT(w.anim->state() != QAbstractAnimation::Running,
                    "corrupted JSON startup must not run toggle animation");
        TEST_ASSERT(std::abs(w.toggle->handlePosition() - 1.0) <= kEps,
                    "corrupted JSON handlePosition must be 1.0");
        TEST_ASSERT(readAllBytes(corruptCfg) == corruptBytes,
                    "corrupted JSON file must NOT be overwritten during startup");
    }

    // 3c. JSON object with wrong type for is_dark -> clean fallback to default dark theme
    {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");
        const QString badTypeCfg = QDir(tempDir.path()).filePath(QStringLiteral("bad_type.json"));
        writeExactBytes(badTypeCfg, QByteArray("{\"is_dark\": \"not_a_bool\", \"output_dir\": 42}\n"));
        setConfigEnv(badTypeCfg);
        qApp->setStyleSheet(QString());

        MainWindow win;
        const ThemeWidgets w = findThemeWidgets(win);

        TEST_ASSERT(qApp->styleSheet().contains(QStringLiteral("Dark Theme Stylesheet")),
                    "non-bool is_dark must fall back to default dark theme");
        TEST_ASSERT(w.toggle->isChecked(), "non-bool is_dark toggle must be dark");
        TEST_ASSERT(std::abs(w.toggle->handlePosition() - 1.0) <= kEps,
                    "non-bool is_dark handlePosition must be 1.0");
    }
}

void testUserToggleAtomicSaveAndRestore() {
    QTemporaryDir tempDir;
    TEST_ASSERT(tempDir.isValid(), "temp dir");
    // Nested non-existent parent directory tests mkpath() before QSaveFile::open()
    const QString cfgDir = QDir(tempDir.path()).filePath(QStringLiteral("nested/sub"));
    const QString cfgPath = QDir(cfgDir).filePath(QStringLiteral("uml_config.json"));
    setConfigEnv(cfgPath);

    // 4a. Start dark, user clicks toggle -> light, atomic save creates parent dir & writes valid JSON
    {
        MainWindow win1;
        const ThemeWidgets w1 = findThemeWidgets(win1);
        TEST_ASSERT(w1.toggle->isChecked(), "win1 should start dark");

        int toggleSignals = 0;
        bool lastToggleArg = true;
        QObject::connect(w1.sidebar, &SidebarWidget::themeToggled, [&](bool isDark) {
            toggleSignals++;
            lastToggleArg = isDark;
        });

        w1.toggle->click();
        QApplication::processEvents();

        TEST_ASSERT(toggleSignals == 1 && !lastToggleArg,
                    "user click must emit themeToggled(false) once");
        TEST_ASSERT(qApp->styleSheet().contains(QStringLiteral("Light Theme Stylesheet")),
                    "user toggle to light must apply light stylesheet");
        TEST_ASSERT(QFileInfo::exists(cfgPath),
                    "saveConfig() must create nested parent directories and write config file");

        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(readAllBytes(cfgPath), &err);
        TEST_ASSERT(err.error == QJsonParseError::NoError && doc.isObject(),
                    "saved config must be valid JSON object");
        TEST_ASSERT(doc.object().value(QStringLiteral("is_dark")).isBool() &&
                        !doc.object().value(QStringLiteral("is_dark")).toBool(),
                    "saved config must contain is_dark == false");

        const QStringList files = listDirFiles(cfgDir);
        TEST_ASSERT(files == QStringList({QStringLiteral("uml_config.json")}),
                    "no leftover QSaveFile or .tmp files may remain after atomic save");
    }

    // 4b. Fresh MainWindow restores saved light theme with toggle synced & no animation
    {
        qApp->setStyleSheet(QString());
        MainWindow win2;
        const ThemeWidgets w2 = findThemeWidgets(win2);

        TEST_ASSERT(qApp->styleSheet().contains(QStringLiteral("Light Theme Stylesheet")),
                    "fresh MainWindow must restore saved light theme");
        TEST_ASSERT(!w2.toggle->isChecked(), "fresh MainWindow toggle must restore light state");
        TEST_ASSERT(w2.anim->state() != QAbstractAnimation::Running,
                    "fresh MainWindow restore must not run toggle animation");
        TEST_ASSERT(std::abs(w2.toggle->handlePosition() - 0.0) <= kEps,
                    "fresh MainWindow restore handlePosition must be 0.0");

        // User toggles back to dark
        w2.toggle->click();
        QApplication::processEvents();

        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(readAllBytes(cfgPath), &err);
        TEST_ASSERT(err.error == QJsonParseError::NoError && doc.isObject(),
                    "re-saved config must be valid JSON object");
        TEST_ASSERT(doc.object().value(QStringLiteral("is_dark")).isBool() &&
                        doc.object().value(QStringLiteral("is_dark")).toBool(),
                    "re-saved config must contain is_dark == true");
        TEST_ASSERT(listDirFiles(cfgDir) == QStringList({QStringLiteral("uml_config.json")}),
                    "no leftover temp files after second atomic save");
    }

    // 4c. Fresh MainWindow restores dark theme cleanly
    {
        qApp->setStyleSheet(QString());
        MainWindow win3;
        const ThemeWidgets w3 = findThemeWidgets(win3);
        TEST_ASSERT(qApp->styleSheet().contains(QStringLiteral("Dark Theme Stylesheet")),
                    "third MainWindow must restore dark theme");
        TEST_ASSERT(w3.toggle->isChecked(), "third MainWindow toggle must be dark");
        TEST_ASSERT(w3.anim->state() != QAbstractAnimation::Running,
                    "third MainWindow must not animate on startup");
        TEST_ASSERT(std::abs(w3.toggle->handlePosition() - 1.0) <= kEps,
                    "third MainWindow handlePosition must be 1.0");
    }
}

void testUnwritableErrorPathsPreserveExistingData() {
    // 5a. Locked existing config file (commit() fails on Windows ReplaceFile/MoveFileEx):
    // existing config bytes must remain 100% intact and no temp file may remain.
    {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");
        const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("locked_config.json"));
        const QByteArray origBytes("{\"is_dark\": true, \"output_dir\": \"C:/preserve_me\"}\n");
        writeExactBytes(cfgPath, origBytes);
        setConfigEnv(cfgPath);

        const std::wstring wPath = QDir::toNativeSeparators(cfgPath).toStdWString();
        HANDLE hLock = CreateFileW(
            wPath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ, // allow loadConfig() read, block delete/replace on commit()
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        TEST_ASSERT(hLock != INVALID_HANDLE_VALUE, "failed to acquire read-only share lock");

        MainWindow win;
        const ThemeWidgets w = findThemeWidgets(win);
        w.toggle->click();
        QApplication::processEvents();

        CloseHandle(hLock);

        TEST_ASSERT(QFileInfo::exists(cfgPath),
                    "locked existing config must never be deleted on failed save");
        TEST_ASSERT(readAllBytes(cfgPath) == origBytes,
                    "locked existing config bytes must remain uncorrupted after failed save");
        TEST_ASSERT(listDirFiles(tempDir.path()) == QStringList({QStringLiteral("locked_config.json")}),
                    "no QSaveFile or .tmp leftovers may remain after failed commit");
    }

    // 5b. Target path is an existing directory -> open() fails cleanly without crash or leftovers
    {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");
        const QString dirAsFile = QDir(tempDir.path()).filePath(QStringLiteral("dir_target"));
        TEST_ASSERT(QDir().mkpath(dirAsFile), "mkpath dir_target");
        setConfigEnv(dirAsFile);

        MainWindow win;
        const ThemeWidgets w = findThemeWidgets(win);
        w.toggle->click();
        QApplication::processEvents();

        TEST_ASSERT(QFileInfo(dirAsFile).isDir(), "directory target must remain intact");
        TEST_ASSERT(listDirFiles(tempDir.path()).isEmpty(),
                    "no stray temp files left when target is a directory");
    }

    // 5c. Parent path is an existing regular file -> mkpath() fails cleanly without corrupting file
    {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");
        const QString blockerFile = QDir(tempDir.path()).filePath(QStringLiteral("blocker_file"));
        const QByteArray blockerBytes("sentinel-blocker-bytes");
        writeExactBytes(blockerFile, blockerBytes);
        const QString impossibleCfg = blockerFile + QStringLiteral("/uml_config.json");
        setConfigEnv(impossibleCfg);

        MainWindow win;
        const ThemeWidgets w = findThemeWidgets(win);
        w.toggle->click();
        QApplication::processEvents();

        TEST_ASSERT(readAllBytes(blockerFile) == blockerBytes,
                    "regular file blocking mkpath must remain uncorrupted");
        TEST_ASSERT(listDirFiles(tempDir.path()) == QStringList({QStringLiteral("blocker_file")}),
                    "no stray temp files when mkpath fails");
    }
}

void testUiVersionLabelMatchesAppVersion() {
    TEST_ASSERT(UML_VERSION_MAJOR == 2 && UML_VERSION_MINOR == 0 && UML_VERSION_PATCH == 2,
                "AppVersion numeric macros must be 2.0.2");
    TEST_ASSERT(QStringLiteral(UML_VERSION_STR) == QStringLiteral("2.0.2"),
                "UML_VERSION_STR must be 2.0.2");

    QTemporaryDir tempDir;
    TEST_ASSERT(tempDir.isValid(), "temp dir");
    setConfigEnv(QDir(tempDir.path()).filePath(QStringLiteral("uml_config.json")));

    MainWindow win;
    TEST_ASSERT(win.windowTitle() == QStringLiteral("Universal Media Loader"),
                "MainWindow title must be 'Universal Media Loader', got: " + win.windowTitle().toStdString());
    QLabel *verLabel = win.findChild<QLabel *>(QStringLiteral("VersionLabel"));
    TEST_ASSERT(verLabel != nullptr, "Sidebar VersionLabel not found");
    TEST_ASSERT(verLabel->text() == QStringLiteral("v2.0.2"),
                "UI version label must display v2.0.2, got: " + verLabel->text().toStdString());
}

} // namespace

int main(int argc, char *argv[]) {
    // Fail-safe config isolation before QApplication / any MainWindow construction
    QTemporaryDir guardDir;
    if (guardDir.isValid()) {
        qputenv("UML_CONFIG_PATH",
                QFile::encodeName(QDir(guardDir.path()).filePath(QStringLiteral("guard.json"))));
    }

    QApplication app(argc, argv);

    struct Scenario {
        const char *name;
        std::function<void()> fn;
    };

    const std::vector<Scenario> scenarios = {
        {"startup-saved-light-theme", testStartupSavedLightTheme},
        {"startup-saved-dark-theme", testStartupSavedDarkTheme},
        {"startup-missing-and-corrupted-config", testStartupMissingAndCorruptedConfig},
        {"user-toggle-atomic-save-and-restore", testUserToggleAtomicSaveAndRestore},
        {"unwritable-error-paths-preserve-existing-data", testUnwritableErrorPathsPreserveExistingData},
        {"ui-version-label-matches-app-version", testUiVersionLabelMatchesAppVersion},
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
