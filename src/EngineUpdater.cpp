#include "EngineUpdater.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QUrl>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

constexpr qint64 kMaxChecksumsBytes = 1024 * 1024; // 1 MiB safety cap for SHA2-256SUMS
constexpr int kNetworkTransferTimeoutMs = 30000;
constexpr int kDefaultVerifyTimeoutMs = 20000;

QUrl buildReleaseFileUrl(const QUrl &baseUrl, const QString &fileName) {
    QString baseStr = baseUrl.toString();
    while (baseStr.endsWith('/')) {
        baseStr.chop(1);
    }
    return QUrl(baseStr + QLatin1Char('/') + fileName);
}

bool removeFileWithRetry(const QString &path, int maxAttempts = 10, int delayMs = 100) {
    if (!QFile::exists(path)) {
        return true;
    }
    for (int attempt = 1; attempt <= maxAttempts; ++attempt) {
        if (QFile::remove(path)) {
            return true;
        }
        if (attempt < maxAttempts) {
            QThread::msleep(static_cast<unsigned long>(delayMs));
        }
    }
    return !QFile::exists(path);
}

bool renameFileWithRetry(const QString &from, const QString &to, int maxAttempts = 10, int delayMs = 100) {
    for (int attempt = 1; attempt <= maxAttempts; ++attempt) {
        if (QFile::rename(from, to)) {
            return true;
        }
        if (attempt < maxAttempts) {
            QThread::msleep(static_cast<unsigned long>(delayMs));
        }
    }
    return false;
}

void cleanupUnlockedStaleBackups(const QString &targetFilePath) {
    const QFileInfo targetInfo(targetFilePath);
    const QDir dir = targetInfo.dir();
    const QString primaryName = targetInfo.fileName() + QStringLiteral(".bak");
    const QString primaryPath = dir.filePath(primaryName);
    if (QFile::exists(primaryPath)) {
        QFile::remove(primaryPath);
    }
    const QFileInfoList extraBaks = dir.entryInfoList(
        {primaryName + QStringLiteral(".*")}, QDir::Files);
    for (const QFileInfo &fi : extraBaks) {
        QFile::remove(fi.absoluteFilePath());
    }
}

// Pick a backup path for the existing yt-dlp.exe without failing if a previous yt-dlp.exe.bak
// is still mapped by an earlier running download process.
QString chooseAvailableBackupPath(const QString &targetFilePath) {
    cleanupUnlockedStaleBackups(targetFilePath);

    const QString primary = targetFilePath + QStringLiteral(".bak");
    if (!QFile::exists(primary) || removeFileWithRetry(primary, 2, 50)) {
        return primary;
    }

    for (int i = 1; i <= 64; ++i) {
        const QString candidate = QStringLiteral("%1.bak.%2").arg(targetFilePath).arg(i);
        if (!QFile::exists(candidate) || QFile::remove(candidate)) {
            return candidate;
        }
    }
    return QString();
}

QString computeFileSha256(const QString &filePath) {
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return QString();
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) {
        return QString();
    }
    return QString::fromLatin1(hash.result().toHex()).toLower();
}

bool isHttpSuccess(QNetworkReply *reply) {
    if (!reply || reply->error() != QNetworkReply::NoError) {
        return false;
    }
    const QVariant statusVar = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    if (statusVar.isValid()) {
        const int code = statusVar.toInt();
        return code >= 200 && code < 300;
    }
    return true;
}

bool probeDirectoryWritable(const QString &dirPath) {
    const QFileInfo dirInfo(dirPath);
    if (!dirInfo.exists() || !dirInfo.isDir()) {
        return false;
    }

    const QString probePath = QDir(dirPath).filePath(
        QStringLiteral(".yt-dlp_write_probe_%1.tmp").arg(QCoreApplication::applicationPid()));
    QFile probe(probePath);
    if (!probe.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const bool written = (probe.write("w", 1) == 1) && probe.flush();
    probe.close();
    const bool removed = QFile::remove(probePath);
    return written && removed;
}

enum class TargetReplaceCheck {
    Ok,
    Locked,
    AccessDenied
};

TargetReplaceCheck checkExistingTargetReplaceable(const QString &targetFilePath) {
    if (!QFile::exists(targetFilePath)) {
        return TargetReplaceCheck::Ok;
    }
#ifdef Q_OS_WIN
    const QString nativePath = QDir::toNativeSeparators(targetFilePath);
    HANDLE hFile = CreateFileW(
        reinterpret_cast<LPCWSTR>(nativePath.utf16()),
        DELETE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) {
            return TargetReplaceCheck::Locked;
        }
        return TargetReplaceCheck::AccessDenied;
    }
    CloseHandle(hFile);
    return TargetReplaceCheck::Ok;
#else
    return QFileInfo(targetFilePath).isWritable() ? TargetReplaceCheck::Ok : TargetReplaceCheck::AccessDenied;
#endif
}

} // namespace

EngineUpdater::EngineUpdater(QObject *parent)
    : QObject(parent),
      m_nam(new QNetworkAccessManager(this)),
      m_reply(nullptr),
      m_file(nullptr),
      m_stage(Stage::Idle),
      m_verifyTimeoutMs(kDefaultVerifyTimeoutMs),
      m_isUpdating(false),
      m_writeError(false)
{
}

EngineUpdater::~EngineUpdater() {
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    if (m_file) {
        m_file->close();
        delete m_file;
        m_file = nullptr;
    }
    if (m_stage == Stage::DownloadingBinary && !m_tempFilePath.isEmpty()) {
        QFile::remove(m_tempFilePath);
    }
}

void EngineUpdater::setTargetDir(const QString &dirPath) {
    m_targetDirOverride = dirPath;
}

void EngineUpdater::setReleaseBaseUrl(const QUrl &baseUrl) {
    m_releaseBaseUrlOverride = baseUrl;
}

void EngineUpdater::setVerifyTimeoutMs(int timeoutMs) {
    m_verifyTimeoutMs = (timeoutMs > 0) ? timeoutMs : kDefaultVerifyTimeoutMs;
}

QString EngineUpdater::effectiveTargetDir() const {
    return m_targetDirOverride.isEmpty() ? QCoreApplication::applicationDirPath() : m_targetDirOverride;
}

QUrl EngineUpdater::effectiveReleaseBaseUrl() const {
    if (m_releaseBaseUrlOverride.isValid() && !m_releaseBaseUrlOverride.isEmpty()) {
        return m_releaseBaseUrlOverride;
    }
    return QUrl(QStringLiteral("https://github.com/yt-dlp/yt-dlp/releases/latest/download"));
}

QString EngineUpdater::parseExpectedSha256(const QByteArray &sumsData, const QString &fileName) {
    static const QRegularExpression rxLine(QStringLiteral(R"(^([0-9a-fA-F]{64})\s+\*?(.+)$)"));
    const QString text = QString::fromUtf8(sumsData);
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty()) {
            continue;
        }
        const QRegularExpressionMatch match = rxLine.match(line);
        if (match.hasMatch() && match.captured(2).trimmed().compare(fileName, Qt::CaseInsensitive) == 0) {
            return match.captured(1).toLower();
        }
    }
    return QString();
}

void EngineUpdater::startUpdate() {
    if (m_isUpdating) return;

    const QString targetDir = effectiveTargetDir();
    m_targetFilePath = QDir(targetDir).filePath(QStringLiteral("yt-dlp.exe"));
    m_tempFilePath = QDir(targetDir).filePath(QStringLiteral("yt-dlp.exe.download"));

    const QString unwritableError = QString(
        "❌  Папка приложения недоступна для записи (%1). "
        "Запустите программу от имени администратора или перенесите её из защищённой папки (например, Program Files).")
        .arg(QDir::toNativeSeparators(targetDir));

    // Pre-download permission & lock check: fail with a clear message before hitting the network
    if (!probeDirectoryWritable(targetDir)) {
        emit finished(false, unwritableError);
        return;
    }

    if (QFile::exists(m_tempFilePath) && !QFile::remove(m_tempFilePath)) {
        emit finished(false, unwritableError);
        return;
    }

    const TargetReplaceCheck targetCheck = checkExistingTargetReplaceable(m_targetFilePath);
    if (targetCheck == TargetReplaceCheck::Locked) {
        emit finished(false, "❌  Файл yt-dlp.exe сейчас занят другим процессом. Дождитесь завершения всех загрузок и повторите попытку.");
        return;
    }
    if (targetCheck == TargetReplaceCheck::AccessDenied) {
        emit finished(false, unwritableError);
        return;
    }

    if (m_file) {
        m_file->close();
        delete m_file;
        m_file = nullptr;
    }

    m_isUpdating = true;
    m_stage = Stage::FetchingChecksums;
    m_checksumBuffer.clear();
    m_expectedSha256.clear();
    m_writeError = false;

    emit logEmitted("🔄  Запуск обновления движка (yt-dlp)...");
    emit statusEmitted("🔐  Получение контрольных сумм SHA2-256SUMS...");

    const QUrl sumsUrl = buildReleaseFileUrl(effectiveReleaseBaseUrl(), QStringLiteral("SHA2-256SUMS"));
    QNetworkRequest request(sumsUrl);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(kNetworkTransferTimeoutMs);

    m_reply = m_nam->get(request);
    connect(m_reply, &QNetworkReply::readyRead, this, &EngineUpdater::onReadyRead);
    connect(m_reply, &QNetworkReply::finished, this, &EngineUpdater::onReplyFinished);
}

void EngineUpdater::startBinaryDownload() {
    if (m_file) {
        m_file->close();
        delete m_file;
        m_file = nullptr;
    }

    m_file = new QFile(m_tempFilePath, this);
    if (!m_file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        delete m_file;
        m_file = nullptr;
        failUpdate("❌  Не удалось создать временный файл yt-dlp.exe.download для скачивания.");
        return;
    }

    m_stage = Stage::DownloadingBinary;
    m_writeError = false;
    emit statusEmitted("🔄  Скачивание yt-dlp.exe...");

    const QUrl binaryUrl = buildReleaseFileUrl(effectiveReleaseBaseUrl(), QStringLiteral("yt-dlp.exe"));
    QNetworkRequest request(binaryUrl);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(kNetworkTransferTimeoutMs);

    m_reply = m_nam->get(request);
    connect(m_reply, &QNetworkReply::downloadProgress, this, &EngineUpdater::onDownloadProgress);
    connect(m_reply, &QNetworkReply::readyRead, this, &EngineUpdater::onReadyRead);
    connect(m_reply, &QNetworkReply::finished, this, &EngineUpdater::onReplyFinished);
}

void EngineUpdater::onDownloadProgress(qint64 bytesReceived, qint64 bytesTotal) {
    if (m_stage != Stage::DownloadingBinary) {
        return;
    }
    if (bytesTotal > 0) {
        const int pct = static_cast<int>((bytesReceived * 100) / bytesTotal);
        emit statusEmitted(QString("🔄  Скачивание нового движка... %1%").arg(pct));
        emit progressUpdated(bytesReceived, bytesTotal);
    }
}

void EngineUpdater::onReadyRead() {
    if (!m_reply) {
        return;
    }
    if (m_stage == Stage::FetchingChecksums) {
        const QByteArray chunk = m_reply->readAll();
        if (m_checksumBuffer.size() + chunk.size() <= kMaxChecksumsBytes) {
            m_checksumBuffer.append(chunk);
        } else {
            m_writeError = true;
            m_reply->abort();
        }
    } else if (m_stage == Stage::DownloadingBinary && m_file) {
        const QByteArray chunk = m_reply->readAll();
        if (!chunk.isEmpty() && m_file->write(chunk) != chunk.size()) {
            m_writeError = true;
            m_reply->abort();
        }
    }
}

void EngineUpdater::onReplyFinished() {
    if (!m_reply) {
        failUpdate("❌  Неизвестная ошибка загрузки.");
        return;
    }
    if (m_stage == Stage::FetchingChecksums) {
        handleChecksumsFinished();
    } else if (m_stage == Stage::DownloadingBinary) {
        handleBinaryFinished();
    }
}

void EngineUpdater::handleChecksumsFinished() {
    QNetworkReply *reply = m_reply;
    m_reply = nullptr;

    if (reply->bytesAvailable() > 0 && !m_writeError) {
        const QByteArray rest = reply->readAll();
        if (m_checksumBuffer.size() + rest.size() <= kMaxChecksumsBytes) {
            m_checksumBuffer.append(rest);
        } else {
            m_writeError = true;
        }
    }

    const bool ok = isHttpSuccess(reply) && !m_writeError;
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (!ok) {
        failUpdate(QString("❌  Не удалось загрузить SHA2-256SUMS для проверки движка — %1").arg(errStr));
        return;
    }

    m_expectedSha256 = parseExpectedSha256(m_checksumBuffer, QStringLiteral("yt-dlp.exe"));
    if (m_expectedSha256.isEmpty()) {
        failUpdate("❌  В файле SHA2-256SUMS не найдена контрольная сумма для yt-dlp.exe. Обновление отменено.");
        return;
    }

    startBinaryDownload();
}

void EngineUpdater::handleBinaryFinished() {
    QNetworkReply *reply = m_reply;
    m_reply = nullptr;

    if (!m_file) {
        reply->deleteLater();
        failUpdate("❌  Неизвестная ошибка записи временного файла.");
        return;
    }

    if (reply->bytesAvailable() > 0 && !m_writeError) {
        const QByteArray rest = reply->readAll();
        if (!rest.isEmpty() && m_file->write(rest) != rest.size()) {
            m_writeError = true;
        }
    }
    if (!m_file->flush()) {
        m_writeError = true;
    }
    m_file->close();
    delete m_file;
    m_file = nullptr;

    const bool httpOk = isHttpSuccess(reply);
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (!httpOk || m_writeError) {
        removeFileWithRetry(m_tempFilePath);
        failUpdate(QString("❌  Не удалось скачать новый yt-dlp.exe — %1").arg(m_writeError ? QStringLiteral("ошибка записи на диск") : errStr));
        return;
    }

    if (QFileInfo(m_tempFilePath).size() <= 0) {
        removeFileWithRetry(m_tempFilePath);
        failUpdate("❌  Скачанный файл yt-dlp.exe пуст. Старая версия сохранена.");
        return;
    }

    // Verify SHA-256 against SHA2-256SUMS from the same release BEFORE touching the installed binary
    emit statusEmitted("🔐  Проверка контрольной суммы SHA-256...");
    const QString actualSha256 = computeFileSha256(m_tempFilePath);
    if (actualSha256.isEmpty() || actualSha256 != m_expectedSha256) {
        removeFileWithRetry(m_tempFilePath);
        failUpdate(QString("❌  Контрольная сумма SHA-256 скачанного yt-dlp.exe не совпала (ожидалась %1..., получена %2...). Старая версия сохранена.")
                       .arg(m_expectedSha256.left(12), actualSha256.isEmpty() ? QStringLiteral("<ошибка чтения>") : actualSha256.left(12)));
        return;
    }

    // Safe swap: rename existing yt-dlp.exe -> .bak (or fallback .bak.N if a stale .bak is locked
    // by a still-running older process), move new binary in, verify --version, then clean up backups.
    const bool hadExisting = QFile::exists(m_targetFilePath);
    QString backupPath;

    if (hadExisting) {
        backupPath = chooseAvailableBackupPath(m_targetFilePath);
        if (backupPath.isEmpty()) {
            removeFileWithRetry(m_tempFilePath);
            failUpdate("❌  Не удалось выбрать свободное имя резервной копии yt-dlp.exe.bak. Старая версия сохранена.");
            return;
        }
        if (!renameFileWithRetry(m_targetFilePath, backupPath)) {
            removeFileWithRetry(m_tempFilePath);
            failUpdate("❌  Не удалось переименовать текущий yt-dlp.exe в резервную копию (возможно, файл занят). Старая версия сохранена.");
            return;
        }
    }

    if (!renameFileWithRetry(m_tempFilePath, m_targetFilePath)) {
        removeFileWithRetry(m_tempFilePath);
        const bool restored = !hadExisting || renameFileWithRetry(backupPath, m_targetFilePath);
        failUpdate(restored
            ? "❌  Не удалось переместить новый yt-dlp.exe; предыдущая версия восстановлена."
            : "❌  Ошибка при замене yt-dlp.exe и не удалось восстановить резервную копию.");
        return;
    }

    emit statusEmitted("🧪  Проверка запуска нового yt-dlp.exe (--version)...");
    QString versionStr;
    QString verifyErr;
    if (!verifyDownloadedBinary(m_targetFilePath, versionStr, verifyErr)) {
        const bool removedBad = removeFileWithRetry(m_targetFilePath);
        if (hadExisting) {
            const bool restored = removedBad && renameFileWithRetry(backupPath, m_targetFilePath);
            failUpdate(restored
                ? QString("❌  Новый yt-dlp.exe не прошёл проверку запуска (%1). Восстановлена предыдущая рабочая версия.").arg(verifyErr)
                : QString("❌  Новый yt-dlp.exe не прошёл проверку запуска (%1), и не удалось восстановить резервную копию.").arg(verifyErr));
        } else {
            failUpdate(QString("❌  Скачанный yt-dlp.exe не прошёл проверку запуска (%1) и был удалён.").arg(verifyErr));
        }
        return;
    }

    if (!backupPath.isEmpty() && QFile::exists(backupPath)) {
        // Non-fatal if the old process is still running from the renamed backup image
        removeFileWithRetry(backupPath, 2, 50);
    }
    cleanupUnlockedStaleBackups(m_targetFilePath);

    m_stage = Stage::Idle;
    m_isUpdating = false;
    emit logEmitted(QString("✅  Движок (yt-dlp) успешно обновлён до версии %1!").arg(versionStr));
    emit finished(true, QString("✅  Движок обновлён (%1)").arg(versionStr));
}

bool EngineUpdater::verifyDownloadedBinary(const QString &binaryPath, QString &versionOut, QString &errorDetail) const {
    QProcess proc;
    proc.setProcessChannelMode(QProcess::SeparateChannels);

#ifdef Q_OS_WIN
    const UINT prevErrorMode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
    proc.start(binaryPath, {QStringLiteral("--version")});
    const bool started = proc.waitForStarted(5000);
#ifdef Q_OS_WIN
    SetErrorMode(prevErrorMode);
#endif

    if (!started) {
        errorDetail = QStringLiteral("не удалось запустить процесс");
        return false;
    }

    proc.closeWriteChannel();

    if (!proc.waitForFinished(m_verifyTimeoutMs)) {
        proc.kill();
        proc.waitForFinished(2000);
        errorDetail = QStringLiteral("превышено время ожидания --version");
        return false;
    }

    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        errorDetail = QStringLiteral("код выхода %1").arg(proc.exitCode());
        return false;
    }

    versionOut = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    if (versionOut.isEmpty()) {
        errorDetail = QStringLiteral("пустой вывод --version");
        return false;
    }
    return true;
}

void EngineUpdater::failUpdate(const QString &message) {
    m_stage = Stage::Idle;
    m_isUpdating = false;
    emit finished(false, message);
}
