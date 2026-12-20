// Deterministic offscreen Qt UI tests for the quality selector ("Макс", 1080p, 720p, 480p, 360p),
// config persistence with backward-compatible "1080p" default, CommandBuilder integration,
// and consistent enable/disable behavior during download and engine update.
// Runs under QT_QPA_PLATFORM=offscreen and points UML_CONFIG_PATH exclusively inside QTemporaryDir.

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <iostream>
#include "CommandBuilder.h"
#include "MainPanel.h"
#include "MainWindow.h"
#include "test_helpers.h"

namespace {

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

QStringList listDirFiles(const QString &dirPath) {
    QDir dir(dirPath);
    return dir.entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name);
}

void setConfigEnv(const QString &path) {
    TEST_ASSERT(qputenv("UML_CONFIG_PATH", QFile::encodeName(path)), "qputenv UML_CONFIG_PATH failed");
}

struct QualityWidgets {
    MainPanel *panel = nullptr;
    QComboBox *combo = nullptr;
};

QualityWidgets findQualityWidgets(MainWindow &win) {
    QualityWidgets w;
    w.panel = win.findChild<MainPanel *>();
    TEST_ASSERT(w.panel != nullptr, "MainPanel child not found");
    w.combo = w.panel->findChild<QComboBox *>(QStringLiteral("QualityComboBox"));
    TEST_ASSERT(w.combo != nullptr, "QualityComboBox child not found");
    return w;
}

void testItemsOrderAndTokens() {
    QTemporaryDir tempDir;
    TEST_ASSERT(tempDir.isValid(), "temp dir");
    setConfigEnv(QDir(tempDir.path()).filePath(QStringLiteral("missing_config.json")));

    MainWindow win;
    const QualityWidgets w = findQualityWidgets(win);

    const QStringList expectedLabels = {
        QString::fromUtf8("Макс"),
        QStringLiteral("1080p"),
        QStringLiteral("720p"),
        QStringLiteral("480p"),
        QStringLiteral("360p")
    };
    const QStringList expectedTokens = {
        QStringLiteral("max"),
        QStringLiteral("1080p"),
        QStringLiteral("720p"),
        QStringLiteral("480p"),
        QStringLiteral("360p")
    };

    TEST_ASSERT(w.combo->count() == expectedLabels.size(),
                "expected 5 quality options, got " + std::to_string(w.combo->count()));

    for (int i = 0; i < expectedLabels.size(); ++i) {
        TEST_ASSERT(w.combo->itemText(i) == expectedLabels[i],
                    "unexpected label at index " + std::to_string(i) + ": got " +
                    w.combo->itemText(i).toStdString());
        TEST_ASSERT(w.combo->itemData(i, Qt::UserRole).toString() == expectedTokens[i],
                    "unexpected UserRole token at index " + std::to_string(i) + ": got " +
                    w.combo->itemData(i, Qt::UserRole).toString().toStdString());
    }

    // Default selection without config must stay 1080p (index 1) for backward compatibility.
    TEST_ASSERT(w.combo->currentIndex() == 1,
                "default quality index must be 1 (1080p), got " + std::to_string(w.combo->currentIndex()));
    TEST_ASSERT(w.panel->selectedQuality() == QStringLiteral("1080p"),
                "default selectedQuality() must be 1080p, got " + w.panel->selectedQuality().toStdString());
}

void testMaxSelectionCommandWiring() {
    QTemporaryDir tempDir;
    TEST_ASSERT(tempDir.isValid(), "temp dir");
    const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("cfg.json"));
    setConfigEnv(cfgPath);

    MainWindow win;
    const QualityWidgets w = findQualityWidgets(win);

    w.combo->setCurrentIndex(0);
    QApplication::processEvents();

    TEST_ASSERT(w.combo->currentText() == QString::fromUtf8("Макс"),
                "index 0 must display Макс");
    TEST_ASSERT(w.panel->selectedQuality() == QStringLiteral("max"),
                "selecting Макс must return internal token 'max', got " +
                w.panel->selectedQuality().toStdString());

    const QStringList args = CommandBuilder::buildCommand(
        QStringLiteral("https://example.com/watch?v=sample"),
        w.panel->selectedQuality(),
        DownloadMode::Video,
        tempDir.path());

    const int fIdx = args.indexOf(QStringLiteral("-f"));
    TEST_ASSERT(fIdx >= 0 && fIdx + 1 < args.size() &&
                args[fIdx + 1] == QStringLiteral("bestvideo+bestaudio/best"),
                "Max UI selection must wire to uncapped bestvideo+bestaudio/best");

    const int oIdx = args.indexOf(QStringLiteral("-o"));
    TEST_ASSERT(oIdx >= 0 && oIdx + 1 < args.size() &&
                args[oIdx + 1].endsWith(QStringLiteral("%(title).120s%(height& [{}p]|)s.%(ext)s")),
                "Max UI selection must use conditional height output template");
}

void testConfigPersistenceAndBackwardCompatibility() {
    // 1. Legacy config without "quality" -> defaults to "1080p" and does NOT rewrite config on startup.
    {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");
        const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("legacy.json"));
        const QByteArray legacyBytes("{\n  \"is_dark\": false,\n  \"output_dir\": \"C:/Temp/Legacy\"\n}\n");
        writeExactBytes(cfgPath, legacyBytes);
        setConfigEnv(cfgPath);

        MainWindow win;
        const QualityWidgets w = findQualityWidgets(win);
        TEST_ASSERT(w.panel->selectedQuality() == QStringLiteral("1080p"),
                    "legacy config without quality must default to 1080p");
        TEST_ASSERT(readAllBytes(cfgPath) == legacyBytes,
                    "legacy config must NOT be rewritten during startup");
    }

    // 2. Unknown or wrong-type "quality" -> clean fallback to "1080p" without startup rewrite.
    for (const QByteArray &rawJson : {
             QByteArray("{\n  \"is_dark\": true,\n  \"quality\": \"999p\"\n}\n"),
             QByteArray("{\n  \"is_dark\": true,\n  \"quality\": 1080\n}\n")
         }) {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");
        const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("bad_quality.json"));
        writeExactBytes(cfgPath, rawJson);
        setConfigEnv(cfgPath);

        MainWindow win;
        const QualityWidgets w = findQualityWidgets(win);
        TEST_ASSERT(w.panel->selectedQuality() == QStringLiteral("1080p"),
                    "invalid quality value in config must fall back to 1080p");
        TEST_ASSERT(readAllBytes(cfgPath) == rawJson,
                    "invalid quality config must NOT be rewritten during startup");
    }

    // 3. Round-trip save and restore ("max" -> reload -> "720p" -> reload), atomic write without stray files.
    {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");
        const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("uml_config.json"));
        setConfigEnv(cfgPath);

        {
            MainWindow win1;
            const QualityWidgets w1 = findQualityWidgets(win1);
            w1.combo->setCurrentIndex(0); // "Макс" -> "max"
            QApplication::processEvents();

            TEST_ASSERT(QFileInfo::exists(cfgPath), "changing quality must persist config");
            QJsonParseError err;
            const QJsonDocument doc = QJsonDocument::fromJson(readAllBytes(cfgPath), &err);
            TEST_ASSERT(err.error == QJsonParseError::NoError && doc.isObject(),
                        "persisted config must be valid JSON object");
            TEST_ASSERT(doc.object().value(QStringLiteral("quality")).toString() == QStringLiteral("max"),
                        "persisted quality token must be 'max', got " +
                        doc.object().value(QStringLiteral("quality")).toString().toStdString());
            TEST_ASSERT(listDirFiles(tempDir.path()) == QStringList({QStringLiteral("uml_config.json")}),
                        "no leftover temp files after quality save");
        }

        {
            MainWindow win2;
            const QualityWidgets w2 = findQualityWidgets(win2);
            TEST_ASSERT(w2.combo->currentIndex() == 0 &&
                        w2.combo->currentText() == QString::fromUtf8("Макс") &&
                        w2.panel->selectedQuality() == QStringLiteral("max"),
                        "fresh MainWindow must restore saved 'max' quality");

            w2.combo->setCurrentIndex(2); // "720p"
            QApplication::processEvents();
        }

        {
            MainWindow win3;
            const QualityWidgets w3 = findQualityWidgets(win3);
            TEST_ASSERT(w3.combo->currentIndex() == 2 &&
                        w3.panel->selectedQuality() == QStringLiteral("720p"),
                        "fresh MainWindow must restore saved '720p' quality");
        }
    }
}

void testEnableDisableDuringDownloadAndUpdate() {
    QTemporaryDir tempDir;
    TEST_ASSERT(tempDir.isValid(), "temp dir");
    setConfigEnv(QDir(tempDir.path()).filePath(QStringLiteral("guards.json")));

    MainWindow win;
    const QualityWidgets w = findQualityWidgets(win);

    TEST_ASSERT(w.combo->isEnabled(), "quality combo must be enabled initially");

    // Disabled during download, re-enabled after.
    w.panel->setGuiDownloadingState(true);
    TEST_ASSERT(!w.combo->isEnabled(), "quality combo must be disabled while downloading");
    w.panel->setGuiDownloadingState(false);
    TEST_ASSERT(w.combo->isEnabled(), "quality combo must re-enable after download finishes");

    // Disabled during engine update, re-enabled after.
    w.panel->setUpdatingEngineState(true);
    TEST_ASSERT(!w.combo->isEnabled(), "quality combo must be disabled while updating engine");
    w.panel->setUpdatingEngineState(false);
    TEST_ASSERT(w.combo->isEnabled(), "quality combo must re-enable after engine update finishes");

    // Overlapping states: stays disabled until BOTH downloading and updating are false.
    w.panel->setGuiDownloadingState(true);
    w.panel->setUpdatingEngineState(true);
    TEST_ASSERT(!w.combo->isEnabled(), "quality combo must be disabled when both downloading and updating");
    w.panel->setGuiDownloadingState(false);
    TEST_ASSERT(!w.combo->isEnabled(), "quality combo must remain disabled while engine update is still active");
    w.panel->setUpdatingEngineState(false);
    TEST_ASSERT(w.combo->isEnabled(), "quality combo must re-enable once both states clear");
}

} // namespace

int main(int argc, char *argv[]) {
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", QByteArray("offscreen"));
    }
    QApplication app(argc, argv);

    try {
        testItemsOrderAndTokens();
        testMaxSelectionCommandWiring();
        testConfigPersistenceAndBackwardCompatibility();
        testEnableDisableDuringDownloadAndUpdate();

        std::cout << "QUALITY SELECTOR UI TEST PASSED" << std::endl;
        return 0;
    } catch (const TestFailure &failure) {
        std::cerr << "FAIL: " << failure.what() << std::endl;
        return 1;
    }
}
