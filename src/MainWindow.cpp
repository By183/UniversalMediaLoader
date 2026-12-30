#include "MainWindow.h"
#include <QHBoxLayout>
#include <QFile>
#include <QTextStream>
#include <QApplication>
#include <QIcon>
#include <QMetaObject>
#include <QPixmap>
#include <QLabel>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QFileDialog>
#include <QDesktopServices>
#include <QUrl>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTimer>
#include "CommandBuilder.h"

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent), m_isDark(true), m_isDownloadActive(false),
      m_closeAfterCancel(false),
      m_runner(new ProcessRunner(this)),
      m_updater(new EngineUpdater(this))
{
    setWindowTitle("Universal Media Loader by Timur");
    resize(1050, 620);
    setMinimumSize(950, 580);
    setWindowIcon(QIcon(":/icon.ico"));

    m_centralWidget = new QWidget(this);
    m_centralWidget->setObjectName("MainContentWidget");
    m_centralWidget->setAttribute(Qt::WA_StyledBackground, true);
    setCentralWidget(m_centralWidget);

    QHBoxLayout *mainLayout = new QHBoxLayout(m_centralWidget);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    m_sidebar = new SidebarWidget(m_centralWidget);
    mainLayout->addWidget(m_sidebar);

    m_mainPanel = new MainPanel(m_centralWidget);
    mainLayout->addWidget(m_mainPanel, 1);

    connect(m_sidebar, &SidebarWidget::themeToggled, this, &MainWindow::setTheme);
    connect(m_sidebar, &SidebarWidget::selectFolderRequested, this, &MainWindow::onSelectFolder);
    connect(m_sidebar, &SidebarWidget::openFolderRequested, this, &MainWindow::onOpenFolder);
    connect(m_sidebar, &SidebarWidget::updateEngineRequested, this, &MainWindow::onUpdateEngineRequested);

    connect(m_mainPanel, &MainPanel::downloadRequested, this, &MainWindow::onStartDownload);
    connect(m_mainPanel, &MainPanel::pauseRequested, this, &MainWindow::onPauseRequested);
    connect(m_mainPanel, &MainPanel::cancelRequested, this, &MainWindow::onCancelRequested);
    connect(m_mainPanel, &MainPanel::qualityChanged, this, [this](const QString &) {
        saveConfig();
    });

    connect(m_runner, &ProcessRunner::pauseStateChanged, this, &MainWindow::onPauseStateChanged);
    connect(m_runner, &ProcessRunner::progressUpdated, this, &MainWindow::onProgressUpdated);
    connect(m_runner, &ProcessRunner::logOutputEmitted, this, &MainWindow::onLogEmitted);
    connect(m_runner, &ProcessRunner::finished, this, &MainWindow::onProcessFinished);

    connect(m_updater, &EngineUpdater::statusEmitted, m_mainPanel, &MainPanel::setStatus);
    connect(m_updater, &EngineUpdater::logEmitted, m_mainPanel, &MainPanel::appendLog);
    connect(m_updater, &EngineUpdater::finished, this, [this](bool success, const QString &message) {
        Q_UNUSED(success);
        m_sidebar->setUpdatingEngineState(false);
        m_mainPanel->setUpdatingEngineState(false);
        m_mainPanel->setStatus(message);
        m_mainPanel->appendLog(message);
        if (m_closeAfterCancel && (!m_runner || (!m_runner->isRunning() && !m_runner->isPaused()))) {
            m_closeAfterCancel = false;
            QTimer::singleShot(0, this, &QWidget::close);
        }
    });

    m_updater->setDownloadActiveChecker([this]() {
        return m_isDownloadActive || (m_runner && (m_runner->isRunning() || m_runner->isPaused()));
    });
    EngineUpdater::recoverFromBackupIfNeeded(QCoreApplication::applicationDirPath());

    loadConfig();
    m_sidebar->setThemeChecked(m_isDark);
    applyThemeStylesheet(m_isDark);
}

void MainWindow::closeEvent(QCloseEvent *event) {
    if (m_runner && (m_runner->isRunning() || m_runner->isPaused())) {
        m_closeAfterCancel = true;
        if (!m_runner->isCancelling()) {
            onCancelRequested();
        }
        event->ignore();
        return;
    }
    if (m_updater && m_updater->isUpdating()) {
        m_closeAfterCancel = true;
        if (!m_updater->isCancelling()) {
            m_updater->cancelUpdate();
        }
        event->ignore();
        return;
    }
    QMainWindow::closeEvent(event);
}

QString MainWindow::getConfigPath() const {
    const QString envPath = qEnvironmentVariable("UML_CONFIG_PATH");
    if (!envPath.isEmpty()) {
        return envPath;
    }
    return QDir::homePath() + "/.uml_config.json";
}

void MainWindow::loadConfig() {
    QString path = getConfigPath();
    QFile file(path);
    if (file.open(QFile::ReadOnly)) {
        QJsonParseError parseErr;
        QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseErr);
        file.close();
        if (parseErr.error == QJsonParseError::NoError && doc.isObject()) {
            QJsonObject obj = doc.object();
            if (obj.value("output_dir").isString()) {
                QString dir = obj.value("output_dir").toString();
                if (!dir.isEmpty()) {
                    m_sidebar->setSavePath(dir);
                }
            }
            if (obj.value("is_dark").isBool()) {
                m_isDark = obj.value("is_dark").toBool(true);
            }
            if (obj.value("quality").isString() && m_mainPanel) {
                m_mainPanel->setSelectedQuality(obj.value("quality").toString());
            }
        }
    }
}

void MainWindow::saveConfig() {
    const QString finalPath = getConfigPath();
    if (finalPath.isEmpty()) {
        return;
    }

    auto logSaveFailure = [&]() {
        if (m_mainPanel) {
            m_mainPanel->appendLog(
                QStringLiteral("⚠  Не удалось сохранить настройки: %1")
                    .arg(QDir::toNativeSeparators(finalPath)));
        }
    };

    const QFileInfo fi(finalPath);
    QDir parentDir = fi.dir();
    if (!parentDir.exists() && !parentDir.mkpath(QStringLiteral("."))) {
        logSaveFailure();
        return;
    }

    QJsonObject obj;
    {
        QFile existing(finalPath);
        if (existing.open(QFile::ReadOnly)) {
            QJsonParseError parseErr;
            const QJsonDocument existingDoc = QJsonDocument::fromJson(existing.readAll(), &parseErr);
            existing.close();
            if (parseErr.error == QJsonParseError::NoError && existingDoc.isObject()) {
                obj = existingDoc.object();
            }
        }
    }

    obj[QStringLiteral("output_dir")] = m_sidebar ? m_sidebar->savePath() : QString();
    obj[QStringLiteral("is_dark")] = m_isDark;
    obj[QStringLiteral("quality")] = m_mainPanel ? m_mainPanel->selectedQuality() : QStringLiteral("1080p");
    const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Indented);

    QSaveFile saveFile(finalPath);
    if (!saveFile.open(QIODevice::WriteOnly)) {
        saveFile.cancelWriting();
        logSaveFailure();
        return;
    }

    const qint64 written = saveFile.write(payload);
    if (written != payload.size()) {
        saveFile.cancelWriting();
        logSaveFailure();
        return;
    }

    if (!saveFile.commit()) {
        logSaveFailure();
        return;
    }
}

void MainWindow::onSelectFolder() {
    QString current = m_sidebar->savePath();
    if (current.isEmpty()) {
        current = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    }
    QString dir = QFileDialog::getExistingDirectory(this, "Выберите папку для сохранения", current);
    if (!dir.isEmpty()) {
        m_sidebar->setSavePath(dir);
        saveConfig();
        m_mainPanel->appendLog(QString("📁  Папка сохранения изменена на: %1").arg(dir));
    }
}

void MainWindow::onOpenFolder() {
    QString path = m_sidebar->savePath();
    if (path.isEmpty()) {
        path = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    }
    QDir().mkpath(path);
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void MainWindow::onUpdateEngineRequested() {
    if (m_isDownloadActive || m_runner->isRunning() || m_runner->isPaused()) {
        m_mainPanel->setStatus("⚠  Нельзя обновлять движок во время скачивания!");
        return;
    }
    if (m_updater->isUpdating()) {
        m_mainPanel->setStatus("⚠  Обновление движка уже выполняется...");
        return;
    }
    m_sidebar->setUpdatingEngineState(true);
    m_mainPanel->setUpdatingEngineState(true);
    m_mainPanel->clearLog();
    m_updater->startUpdate();
}

void MainWindow::onStartDownload(DownloadMode mode) {
    if (m_updater->isUpdating()) {
        m_mainPanel->setStatus("⚠  Идёт обновление движка, подождите...");
        return;
    }

    if (m_isDownloadActive || m_runner->isRunning() || m_runner->isPaused()) {
        m_mainPanel->setStatus("⚠  Загрузка уже выполняется!");
        return;
    }

    m_lastStatusMessage.clear();
    m_mainPanel->clearLog();

    QString url = m_mainPanel->urlText();
    if (url.isEmpty()) {
        m_mainPanel->setStatus("⚠  Пожалуйста, вставьте ссылку на видео");
        return;
    }

    QUrl qurl(url);
    bool hasValidScheme = url.startsWith("http://", Qt::CaseInsensitive) || url.startsWith("https://", Qt::CaseInsensitive);
    if (!hasValidScheme || !qurl.isValid() || !url.contains(".")) {
        m_mainPanel->setStatus("⚠  Некорректная ссылка — проверьте, что вы вставили правильный адрес");
        return;
    }

    QString quality = m_mainPanel->selectedQuality();
    QString customName = m_mainPanel->customNameText();
    QString timeStart = m_mainPanel->timeStartText();
    QString timeEnd = m_mainPanel->timeEndText();
    QString outputDir = m_sidebar->savePath();

    if (mode != DownloadMode::Thumbnail && m_mainPanel->isCropChecked()) {
        QString cropErr;
        if (timeStart.isEmpty() && timeEnd.isEmpty()) {
            cropErr = QStringLiteral("⚠  Укажите время «От» или «До» для обрезки (либо отключите «Обрезку по времени»)");
        } else {
            CommandBuilder::validateCropTimestamps(timeStart, timeEnd, &cropErr);
        }
        if (!cropErr.isEmpty()) {
            m_mainPanel->setStatus(cropErr);
            m_mainPanel->appendLog(cropErr);
            return;
        }
    }

    if (outputDir.isEmpty()) {
        outputDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    }
    
    QDir targetDir(outputDir);
    if (!targetDir.exists() && !targetDir.mkpath(".")) {
        m_mainPanel->setStatus("❌  Папка сохранения недоступна — выберите другую папку");
        m_mainPanel->appendLog(QString("❌  Не удалось создать или получить доступ к папке: %1").arg(outputDir));
        return;
    }

    const QStorageInfo storage(targetDir);
    if (storage.isValid() && storage.isReady()) {
        const qint64 avail = storage.bytesAvailable();
        if (!CommandBuilder::hasEnoughDiskSpace(avail)) {
            const QString msg = QStringLiteral("❌  Недостаточно свободного места на диске (%1 МБ доступно) — освободите место или выберите другой диск")
                                    .arg(avail / (1024 * 1024));
            m_mainPanel->setStatus(msg);
            m_mainPanel->appendLog(msg);
            return;
        }
    }

    QStringList args = CommandBuilder::buildCommand(url, quality, mode, outputDir, customName, timeStart, timeEnd);
    const QString jobKey = CommandBuilder::computeJobKey(url, quality, mode, customName, timeStart, timeEnd);

    m_isDownloadActive = true;
    m_mainPanel->setGuiDownloadingState(true);
    m_sidebar->setDownloadActiveState(true);
    m_mainPanel->setPausedState(false);
    m_mainPanel->setProgress(0);

    QString modeStr = (mode == DownloadMode::Audio) ? "MP3" : ((mode == DownloadMode::Thumbnail) ? "Превью" : quality);
    m_mainPanel->setStatus(mode == DownloadMode::Thumbnail ? "🖼  Скачивание превью изображения..." : "🔍  Получение информации о видео...");
    m_mainPanel->appendLog(QString("▶  Запуск (%1): %2").arg(modeStr, url));
    if (mode != DownloadMode::Thumbnail && (!timeStart.isEmpty() || !timeEnd.isEmpty())) {
        m_mainPanel->appendLog(QString("⏱  Обрезка фрагмента: От %1 До %2")
                                   .arg(timeStart.isEmpty() ? "0" : timeStart)
                                   .arg(timeEnd.isEmpty() ? "конец" : timeEnd));
    }
    m_mainPanel->appendLog(QString("📂  Папка: %1").arg(outputDir));
    if (mode != DownloadMode::Thumbnail && CommandBuilder::findFfmpegDir().isEmpty()) {
        m_mainPanel->appendLog(QStringLiteral("⚠  Не найден ffmpeg.exe (проверьте папку tools рядом с программой) — объединение потоков, MP3 и обрезка требуют FFmpeg"));
    }

    m_runner->startDownload(args, outputDir, jobKey);

    // If QProcess failed to start (e.g. yt-dlp.exe missing), QProcess::finished will not fire;
    // re-enable buttons immediately so the UI can never stay stuck disabled.
    if (m_isDownloadActive && !m_runner->isRunning() && !m_runner->isPaused()) {
        m_isDownloadActive = false;
        m_mainPanel->setGuiDownloadingState(false);
        m_sidebar->setDownloadActiveState(false);
        m_mainPanel->setStatus("❌  Не удалось запустить yt-dlp.exe — проверьте или обновите движок");
        m_mainPanel->appendLog("❌  Не удалось запустить процесс yt-dlp.exe");
    }
}

void MainWindow::onPauseRequested() {
    if (m_runner->isCancelling() || !m_runner->isRunning()) return;
    if (m_runner->isPaused()) {
        if (m_runner->resume()) {
            m_mainPanel->appendLog("▶  Загрузка возобновлена пользователем");
        }
    } else {
        if (m_runner->pause()) {
            m_mainPanel->appendLog("⏸  Загрузка приостановлена пользователем");
        }
    }
}

void MainWindow::onCancelRequested() {
    if (m_updater && m_updater->isUpdating()) {
        if (!m_updater->isCancelling()) {
            m_mainPanel->appendLog("✕  Отмена обновления движка пользователем...");
            m_updater->cancelUpdate();
        }
        return;
    }
    if (m_runner->isCancelling()) return;
    if (m_runner->isRunning() || m_runner->isPaused()) {
        m_mainPanel->appendLog("✕  Отмена загрузки пользователем...");
        m_runner->cancel();
        if (m_runner->isCancelling()) {
            m_mainPanel->setCancellingState(true);
            m_mainPanel->setStatus("⏳  Отмена загрузки...");
        }
    }
}

void MainWindow::onPauseStateChanged(bool isPaused) {
    m_mainPanel->setPausedState(isPaused);
}

void MainWindow::onProgressUpdated(const ParsedProgress &progress) {
    if (m_runner->isCancelling()) return;
    if (progress.isIndeterminate) {
        m_mainPanel->setProgress(0, true);
    } else if (progress.hasPercentage) {
        m_mainPanel->setProgress(qRound(progress.percentage), false);
    }
    if (!progress.statusMessage.isEmpty()) {
        m_lastStatusMessage = progress.statusMessage;
        m_mainPanel->setStatus(progress.statusMessage);
    }
}

void MainWindow::onLogEmitted(const QString &rawLine) {
    static QStringList keywords = {"[download]", "[Merger]", "ExtractAudio", "ERROR", "WARNING", "has already been downloaded", "[Fixup", "--download-sections", "[youtube:tab]", "Downloading video", "Downloading item", "[ThumbnailsConvertor]", "[EmbedThumbnail]", "Не найден JS-рантайм", "Не найден Node.js или Deno", "❌", "⚠"};
    bool important = false;
    for (const QString &kw : keywords) {
        if (rawLine.contains(kw)) {
            important = true;
            break;
        }
    }
    if (important) {
        m_mainPanel->appendLog(QString("  ▸ %1").arg(rawLine));
        if (rawLine.contains("ERROR", Qt::CaseInsensitive) && (rawLine.contains("410", Qt::CaseInsensitive) || rawLine.contains("Gone", Qt::CaseInsensitive))) {
            m_mainPanel->appendLog("  ▸ 🔒  Контент недоступен: Видео было удалено с сервера (HTTP Error 410: Gone)");
        }
        if (rawLine.contains("ffmpeg not found", Qt::CaseInsensitive) ||
            rawLine.contains("ffmpeg is not installed", Qt::CaseInsensitive) ||
            rawLine.contains("ffprobe and ffmpeg not found", Qt::CaseInsensitive)) {
            m_mainPanel->appendLog(QStringLiteral("  ▸ ❌  Не найден FFmpeg — убедитесь, что папка tools (ffmpeg.exe и ffprobe.exe) распакована рядом с программой."));
        }
    }
}

void MainWindow::onProcessFinished(bool success, int exitCode) {
    m_isDownloadActive = false;
    m_mainPanel->setGuiDownloadingState(false);
    m_mainPanel->setPausedState(false);
    m_sidebar->setDownloadActiveState(false);
    if (exitCode == -1) {
        m_mainPanel->setProgress(0, false);
        const QString verifyWarn = m_runner ? m_runner->lastVerificationWarning() : QString();
        if (m_runner->lastCancelCleanupOk()) {
            if (!verifyWarn.isEmpty()) {
                m_mainPanel->setStatus(verifyWarn);
            } else {
                m_mainPanel->setStatus("✕  Загрузка отменена");
            }
            m_mainPanel->appendLog("✕  Загрузка отменена. Временные файлы удалены.");
        } else {
            m_mainPanel->setStatus("⚠  Загрузка отменена — часть временных файлов не удалось удалить");
            m_mainPanel->appendLog(
                QStringLiteral("⚠  Загрузка отменена, но часть временных файлов не удалось удалить: %1")
                    .arg(QDir::toNativeSeparators(m_runner->keptStagingDir())));
        }
    } else if (success) {
        m_mainPanel->setProgress(100, false);
        const QString verifyWarn = m_runner ? m_runner->lastVerificationWarning() : QString();
        if (!verifyWarn.isEmpty()) {
            m_mainPanel->setStatus(verifyWarn);
            m_mainPanel->appendLog("⚠  Загрузка завершена с предупреждением — файл сохранён.");
        } else {
            m_mainPanel->setStatus("✅  Загрузка завершена!");
            m_mainPanel->appendLog("✅  Загрузка завершена успешно!");
        }
    } else {
        m_mainPanel->setProgress(0, false);
        if (!m_lastStatusMessage.isEmpty() && (m_lastStatusMessage.startsWith("🔒") || m_lastStatusMessage.startsWith("🔄") || m_lastStatusMessage.startsWith("❌") || m_lastStatusMessage.startsWith("⚠"))) {
            m_mainPanel->setStatus(m_lastStatusMessage);
        } else {
            m_mainPanel->setStatus("❌  Ошибка загрузки — подробности в логе ниже");
        }
        m_mainPanel->appendLog(QString("❌  Процесс завершился с ошибкой (код выхода %1)").arg(exitCode));
    }

    if (m_closeAfterCancel) {
        m_closeAfterCancel = false;
        QTimer::singleShot(0, this, &QWidget::close);
    }
}

void MainWindow::applyThemeStylesheet(bool isDark) {
    QString qssFile = isDark ? ":/styles/dark.qss" : ":/styles/light.qss";
    QFile file(qssFile);
    if (file.open(QFile::ReadOnly | QFile::Text)) {
        QTextStream stream(&file);
        qApp->setStyleSheet(stream.readAll());
        file.close();
    }
}

void MainWindow::setTheme(bool isDark) {
    m_isDark = isDark;
    if (m_sidebar && m_sidebar->isThemeChecked() != isDark) {
        m_sidebar->setThemeChecked(isDark);
    }
    applyThemeStylesheet(isDark);
    saveConfig();
}
