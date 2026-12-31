#include "EngineUpdater.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

constexpr qint64 kMaxChecksumsBytes = 1024 * 1024; // 1 MiB safety cap for SHA2-256SUMS
constexpr int kNetworkTransferTimeoutMs = 30000;
constexpr int kDefaultVerifyTimeoutMs = 20000;
constexpr qint64 kMinPeFileBytes = 256;
const QString kAppBackupSuffix = QStringLiteral(".uml-bak");

QUrl buildReleaseFileUrl(const QUrl &baseUrl, const QString &fileName) {
    QString baseStr = baseUrl.toString();
    while (baseStr.endsWith('/')) {
        baseStr.chop(1);
    }
    return QUrl(baseStr + QLatin1Char('/') + fileName);
}

bool isStructurallyValidPe(const QString &filePath) {
    const QFileInfo fi(filePath);
    const qint64 fileSize = fi.size();
    if (!fi.exists() || !fi.isFile() || fileSize < kMinPeFileBytes) {
        return false;
    }
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray head = f.read(4096);
    f.close();
    if (head.size() < 64 || head[0] != 'M' || head[1] != 'Z') {
        return false;
    }
    const quint32 peOffset =
        static_cast<quint8>(head[0x3C]) |
        (static_cast<quint32>(static_cast<quint8>(head[0x3D])) << 8) |
        (static_cast<quint32>(static_cast<quint8>(head[0x3E])) << 16) |
        (static_cast<quint32>(static_cast<quint8>(head[0x3F])) << 24);
    if (peOffset < 64 || static_cast<qint64>(peOffset) + 24 > head.size()) {
        return false;
    }
    if (head[peOffset] != 'P' || head[peOffset + 1] != 'E' ||
        head[peOffset + 2] != '\0' || head[peOffset + 3] != '\0') {
        return false;
    }
    const quint16 numSections =
        static_cast<quint8>(head[peOffset + 6]) |
        (static_cast<quint16>(static_cast<quint8>(head[peOffset + 7])) << 8);
    const quint16 optHeaderSize =
        static_cast<quint8>(head[peOffset + 20]) |
        (static_cast<quint16>(static_cast<quint8>(head[peOffset + 21])) << 8);
    if (numSections == 0 || numSections > 96 || optHeaderSize < 96) {
        return false;
    }
    const qint64 secTableOffset = static_cast<qint64>(peOffset) + 24 + optHeaderSize;
    const qint64 secTableEnd = secTableOffset + static_cast<qint64>(numSections) * 40;
    if (secTableEnd > head.size() || secTableEnd > fileSize) {
        return false;
    }
    qint64 minRequiredSize = secTableEnd;
    for (quint16 i = 0; i < numSections; ++i) {
        const qint64 sh = secTableOffset + static_cast<qint64>(i) * 40;
        const quint32 rawSize =
            static_cast<quint8>(head[sh + 16]) |
            (static_cast<quint32>(static_cast<quint8>(head[sh + 17])) << 8) |
            (static_cast<quint32>(static_cast<quint8>(head[sh + 18])) << 16) |
            (static_cast<quint32>(static_cast<quint8>(head[sh + 19])) << 24);
        const quint32 rawPtr =
            static_cast<quint8>(head[sh + 20]) |
            (static_cast<quint32>(static_cast<quint8>(head[sh + 21])) << 8) |
            (static_cast<quint32>(static_cast<quint8>(head[sh + 22])) << 16) |
            (static_cast<quint32>(static_cast<quint8>(head[sh + 23])) << 24);
        if (rawSize > 0) {
            const qint64 secEnd = static_cast<qint64>(rawPtr) + static_cast<qint64>(rawSize);
            if (secEnd > minRequiredSize) {
                minRequiredSize = secEnd;
            }
        }
    }
    return fileSize >= minRequiredSize;
}

bool moveFileAtomicReplace(const QString &fromPath, const QString &toPath, unsigned long *winErrOut = nullptr) {
#ifdef Q_OS_WIN
    const std::wstring wFrom = QDir::toNativeSeparators(fromPath).toStdWString();
    const std::wstring wTo = QDir::toNativeSeparators(toPath).toStdWString();
    if (MoveFileExW(wFrom.c_str(), wTo.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
        return true;
    }
    if (winErrOut) {
        *winErrOut = GetLastError();
    }
    return false;
#else
    if (QFile::exists(toPath)) {
        QFile::remove(toPath);
    }
    const bool ok = QFile::rename(fromPath, toPath);
    if (!ok && winErrOut) {
        *winErrOut = 1;
    }
    return ok;
#endif
}

bool moveFileNoOverwrite(const QString &fromPath, const QString &toPath, unsigned long *winErrOut = nullptr) {
#ifdef Q_OS_WIN
    const std::wstring wFrom = QDir::toNativeSeparators(fromPath).toStdWString();
    const std::wstring wTo = QDir::toNativeSeparators(toPath).toStdWString();
    if (MoveFileExW(wFrom.c_str(), wTo.c_str(), MOVEFILE_WRITE_THROUGH) != 0) {
        return true;
    }
    if (winErrOut) {
        *winErrOut = GetLastError();
    }
    return false;
#else
    if (QFileInfo::exists(toPath)) {
        if (winErrOut) *winErrOut = 183;
        return false;
    }
    const bool ok = QFile::rename(fromPath, toPath);
    if (!ok && winErrOut) {
        *winErrOut = 1;
    }
    return ok;
#endif
}

bool copyFileOverwrite(const QString &fromPath, const QString &toPath, unsigned long *winErrOut = nullptr) {
#ifdef Q_OS_WIN
    const std::wstring wFrom = QDir::toNativeSeparators(fromPath).toStdWString();
    const std::wstring wTo = QDir::toNativeSeparators(toPath).toStdWString();
    if (CopyFileW(wFrom.c_str(), wTo.c_str(), FALSE) != 0) {
        return true;
    }
    if (winErrOut) {
        *winErrOut = GetLastError();
    }
    return false;
#else
    if (QFile::exists(toPath)) {
        QFile::remove(toPath);
    }
    const bool ok = QFile::copy(fromPath, toPath);
    if (!ok && winErrOut) {
        *winErrOut = 1;
    }
    return ok;
#endif
}

bool copyFileNoOverwrite(const QString &fromPath, const QString &toPath, unsigned long *winErrOut = nullptr) {
#ifdef Q_OS_WIN
    const std::wstring wFrom = QDir::toNativeSeparators(fromPath).toStdWString();
    const std::wstring wTo = QDir::toNativeSeparators(toPath).toStdWString();
    if (CopyFileW(wFrom.c_str(), wTo.c_str(), TRUE) != 0) {
        return true;
    }
    if (winErrOut) {
        *winErrOut = GetLastError();
    }
    return false;
#else
    if (QFileInfo::exists(toPath)) {
        if (winErrOut) *winErrOut = 183;
        return false;
    }
    const bool ok = QFile::copy(fromPath, toPath);
    if (!ok && winErrOut) {
        *winErrOut = 1;
    }
    return ok;
#endif
}

enum class TargetRecoveryPrep {
    Absent,
    EmptyZeroByte,
    RenamedAside,
    Failed
};

TargetRecoveryPrep prepareTargetForRecovery(const QString &targetFilePath) {
#ifdef Q_OS_WIN
    const std::wstring wTarget = QDir::toNativeSeparators(targetFilePath).toStdWString();
    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (!GetFileAttributesExW(wTarget.c_str(), GetFileExInfoStandard, &fad)) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return TargetRecoveryPrep::Absent;
        }
        return TargetRecoveryPrep::Failed;
    }
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return TargetRecoveryPrep::Failed;
    }
    const quint64 fileSize =
        (static_cast<quint64>(fad.nFileSizeHigh) << 32) |
        static_cast<quint64>(fad.nFileSizeLow);
    const bool isReparse = (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    if (fileSize == 0 && !isReparse) {
        return TargetRecoveryPrep::EmptyZeroByte;
    }

    const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz"));
    for (int i = 0; i < 1000; ++i) {
        const QString asidePath = (i == 0)
            ? QStringLiteral("%1.invalid.%2").arg(targetFilePath, stamp)
            : QStringLiteral("%1.invalid.%2_%3").arg(targetFilePath, stamp).arg(i);
        unsigned long moveErr = 0;
        if (moveFileNoOverwrite(targetFilePath, asidePath, &moveErr)) {
            return TargetRecoveryPrep::RenamedAside;
        }
        if (moveErr == ERROR_ALREADY_EXISTS || moveErr == ERROR_FILE_EXISTS) {
            continue;
        }
        return TargetRecoveryPrep::Failed;
    }
    return TargetRecoveryPrep::Failed;
#else
    const QFileInfo fi(targetFilePath);
    if (!fi.exists() && !fi.isSymLink()) {
        return TargetRecoveryPrep::Absent;
    }
    if (fi.isDir()) {
        return TargetRecoveryPrep::Failed;
    }
    if (fi.size() == 0 && !fi.isSymLink()) {
        return TargetRecoveryPrep::EmptyZeroByte;
    }
    const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz"));
    for (int i = 0; i < 1000; ++i) {
        const QString asidePath = (i == 0)
            ? QStringLiteral("%1.invalid.%2").arg(targetFilePath, stamp)
            : QStringLiteral("%1.invalid.%2_%3").arg(targetFilePath, stamp).arg(i);
        if (moveFileNoOverwrite(targetFilePath, asidePath)) {
            return TargetRecoveryPrep::RenamedAside;
        }
    }
    return TargetRecoveryPrep::Failed;
#endif
}

void cleanupUnlockedStaleBackups(const QString &targetFilePath) {
    const QFileInfo targetInfo(targetFilePath);
    const QDir dir = targetInfo.dir();
    const QString primaryName = targetInfo.fileName() + kAppBackupSuffix;
    const QString primaryPath = dir.filePath(primaryName);
    if (QFile::exists(primaryPath)) {
        QFile::remove(primaryPath);
    }
    const QRegularExpression rxIndexed(
        QStringLiteral("^%1\\.\\d+$").arg(QRegularExpression::escape(primaryName)),
        QRegularExpression::CaseInsensitiveOption);
    const QFileInfoList extraBaks = dir.entryInfoList(
        {primaryName + QStringLiteral(".*")}, QDir::Files);
    for (const QFileInfo &fi : extraBaks) {
        if (rxIndexed.match(fi.fileName()).hasMatch()) {
            QFile::remove(fi.absoluteFilePath());
        }
    }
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

    for (int n = 0; n < 64; ++n) {
        const QString probePath = QDir(dirPath).filePath(
            QStringLiteral(".uml_write_probe_%1_%2.tmp").arg(QCoreApplication::applicationPid()).arg(n));
        if (QFileInfo::exists(probePath)) {
            continue;
        }
        QFile probe(probePath);
        if (!probe.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            if (QFileInfo::exists(probePath)) {
                continue;
            }
            return false;
        }
        const bool written = (probe.write("w", 1) == 1) && probe.flush();
        probe.close();
        const bool removed = QFile::remove(probePath);
        return written && removed;
    }
    return false;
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
      m_verifyProcess(nullptr),
      m_verifyTimer(nullptr),
      m_stage(Stage::Idle),
      m_verifyTimeoutMs(kDefaultVerifyTimeoutMs),
      m_initialTargetExisted(false),
      m_isUpdating(false),
      m_writeError(false),
      m_verifyHandled(false),
      m_swapStarted(false),
      m_simulatedMaxDownloadBytes(-1),
      m_downloadedBytesWritten(0)
{
}

EngineUpdater::~EngineUpdater() {
    if (m_verifyTimer) {
        m_verifyTimer->stop();
        delete m_verifyTimer;
        m_verifyTimer = nullptr;
    }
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
    if (m_verifyProcess) {
        m_verifyProcess->disconnect(this);
        if (m_verifyProcess->state() != QProcess::NotRunning) {
            m_verifyProcess->kill();
            m_verifyProcess->waitForFinished(500);
        }
        delete m_verifyProcess;
        m_verifyProcess = nullptr;
    }
    if (m_stage != Stage::Idle) {
        if (!m_tempFilePath.isEmpty()) {
            QFile::remove(m_tempFilePath);
        }
        if (!m_verifyFilePath.isEmpty()) {
            QFile::remove(m_verifyFilePath);
        }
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

void EngineUpdater::setDownloadActiveChecker(std::function<bool()> checker) {
    m_downloadActiveChecker = std::move(checker);
}

void EngineUpdater::setSimulatedMaxDownloadBytesForTesting(qint64 maxBytes) {
    m_simulatedMaxDownloadBytes = maxBytes;
}

bool EngineUpdater::recoverFromBackupIfNeeded(const QString &targetDir, QString *recoveredFromOut) {
    if (targetDir.isEmpty()) {
        return false;
    }
    const QDir dir(targetDir);
    const QString targetFilePath = dir.filePath(QStringLiteral("yt-dlp.exe"));

    // Req 3: NEVER overwrite an existing structurally valid yt-dlp.exe with a backup copy.
    // A missing, 0-byte, or invalid yt-dlp.exe CAN be auto-recovered from a valid app-owned (.uml-bak*)
    // or legacy (.bak*) backup. Any non-empty invalid yt-dlp.exe is renamed aside before replacement,
    // and legacy .bak* files are read-only (never deleted or moved away).
    if (isStructurallyValidPe(targetFilePath)) {
        return false;
    }

    struct BackupCandidate {
        QString path;
        bool appOwned = false;
    };
    QList<BackupCandidate> candidates;
    candidates.append({targetFilePath + kAppBackupSuffix, true});
    for (int i = 1; i <= 64; ++i) {
        candidates.append({QStringLiteral("%1%2.%3").arg(targetFilePath, kAppBackupSuffix).arg(i), true});
    }
    candidates.append({targetFilePath + QStringLiteral(".bak"), false});
    for (int i = 1; i <= 64; ++i) {
        candidates.append({QStringLiteral("%1.bak.%2").arg(targetFilePath).arg(i), false});
    }

    QString bestBakPath;
    bool bestBakIsAppOwned = false;
    qint64 bestBakMtime = -1;
    qint64 bestBakSize = 0;

    for (const BackupCandidate &cand : candidates) {
        if (!isStructurallyValidPe(cand.path)) {
            continue;
        }
        const QFileInfo fi(cand.path);
        const qint64 mtime = fi.lastModified().toMSecsSinceEpoch();
        if (bestBakPath.isEmpty() ||
            mtime > bestBakMtime ||
            (mtime == bestBakMtime && cand.appOwned && !bestBakIsAppOwned)) {
            bestBakPath = cand.path;
            bestBakIsAppOwned = cand.appOwned;
            bestBakMtime = mtime;
            bestBakSize = fi.size();
        }
    }

    if (bestBakPath.isEmpty()) {
        return false;
    }

    // Copy to a unique non-existing temporary file first so we never clobber user files or lose the last
    // working copy. Only delete/move app-owned (.uml-bak*) backups; NEVER delete or move legacy .bak*.
    QString recoverTmp;
    bool copiedToTmp = false;
    for (int i = 0; i < 64; ++i) {
        const QString candTmp = QStringLiteral("%1.uml-recover.%2_%3.tmp")
                                    .arg(targetFilePath)
                                    .arg(QCoreApplication::applicationPid())
                                    .arg(i);
        if (QFileInfo::exists(candTmp)) {
            continue;
        }
        unsigned long copyErr = 0;
        if (copyFileNoOverwrite(bestBakPath, candTmp, &copyErr)) {
            const QFileInfo tmpInfo(candTmp);
            if (tmpInfo.exists() && tmpInfo.size() == bestBakSize && isStructurallyValidPe(candTmp)) {
                recoverTmp = candTmp;
                copiedToTmp = true;
                break;
            }
            QFile::remove(candTmp);
            break;
        }
#ifdef Q_OS_WIN
        if (copyErr == ERROR_FILE_EXISTS || copyErr == ERROR_ALREADY_EXISTS) {
            continue;
        }
#endif
        if (QFileInfo::exists(candTmp)) {
            QFile::remove(candTmp);
        }
        break;
    }

    bool restored = false;
    if (copiedToTmp) {
        const TargetRecoveryPrep prep = prepareTargetForRecovery(targetFilePath);
        if (prep == TargetRecoveryPrep::Failed) {
            QFile::remove(recoverTmp);
            return false;
        }
        const bool moved = (prep == TargetRecoveryPrep::EmptyZeroByte)
            ? moveFileAtomicReplace(recoverTmp, targetFilePath)
            : moveFileNoOverwrite(recoverTmp, targetFilePath);
        if (moved) {
            const QFileInfo afterInfo(targetFilePath);
            if (afterInfo.exists() && afterInfo.size() == bestBakSize) {
                restored = true;
                if (bestBakIsAppOwned) {
                    QFile::remove(bestBakPath); // Non-fatal if locked by an older process
                }
            }
        }
        if (!restored && !recoverTmp.isEmpty() && QFileInfo::exists(recoverTmp)) {
            QFile::remove(recoverTmp);
        }
    } else if (bestBakIsAppOwned) {
        // Disk-full fallback (0 extra blocks): allowed ONLY for app-owned .uml-bak* backups,
        // and only after safely renaming any non-empty invalid yt-dlp.exe aside.
        const TargetRecoveryPrep prep = prepareTargetForRecovery(targetFilePath);
        if (prep == TargetRecoveryPrep::Failed) {
            return false;
        }
        const bool moved = (prep == TargetRecoveryPrep::EmptyZeroByte)
            ? moveFileAtomicReplace(bestBakPath, targetFilePath)
            : moveFileNoOverwrite(bestBakPath, targetFilePath);
        if (moved) {
            const QFileInfo afterInfo(targetFilePath);
            restored = (afterInfo.exists() && afterInfo.size() == bestBakSize);
        }
    }

    if (restored && recoveredFromOut) {
        *recoveredFromOut = bestBakPath;
    }
    return restored;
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

    // Req 4: Never update or replace yt-dlp.exe while a download is running.
    if (m_downloadActiveChecker && m_downloadActiveChecker()) {
        emit finished(false, QStringLiteral("⚠  Нельзя обновлять движок во время активной загрузки!"));
        return;
    }

    const QString targetDir = effectiveTargetDir();
    m_targetFilePath = QDir(targetDir).filePath(QStringLiteral("yt-dlp.exe"));
    m_tempFilePath = QDir(targetDir).filePath(QStringLiteral("yt-dlp.exe.download"));
    m_verifyFilePath = QDir(targetDir).filePath(QStringLiteral("yt-dlp.verify.exe"));

    const QString unwritableError = QString(
        "❌  Папка приложения недоступна для записи (%1). "
        "Запустите программу от имени администратора или перенесите её из защищённой папки (например, Program Files).")
        .arg(QDir::toNativeSeparators(targetDir));

    // Pre-download permission check: fail with a clear message before touching files or network.
    if (!probeDirectoryWritable(targetDir)) {
        emit finished(false, unwritableError);
        return;
    }

    // Auto-recover yt-dlp.exe from .bak if a previous crash left yt-dlp.exe missing or 0-byte.
    QString recoveredFrom;
    if (recoverFromBackupIfNeeded(targetDir, &recoveredFrom)) {
        emit logEmitted(QStringLiteral("♻  Восстановлен рабочий yt-dlp.exe из резервной копии после прерванного обновления."));
    }

    if (QFile::exists(m_tempFilePath) && !QFile::remove(m_tempFilePath)) {
        emit finished(false, unwritableError);
        return;
    }
    if (QFile::exists(m_verifyFilePath) && !QFile::remove(m_verifyFilePath)) {
        emit finished(false, QStringLiteral("❌  Временный файл проверки yt-dlp.verify.exe занят другим процессом."));
        return;
    }

    const TargetReplaceCheck targetCheck = checkExistingTargetReplaceable(m_targetFilePath);
    if (targetCheck == TargetReplaceCheck::Locked) {
        emit finished(false, QStringLiteral("❌  Файл yt-dlp.exe сейчас занят другим процессом. Дождитесь завершения всех загрузок и повторите попытку."));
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

    const QFileInfo initInfo(m_targetFilePath);
    m_initialTargetExisted = initInfo.exists() && initInfo.isFile() && initInfo.size() > 0;
    m_initialTargetSha256 = m_initialTargetExisted ? computeFileSha256(m_targetFilePath) : QString();

    m_isUpdating = true;
    m_stage = Stage::FetchingChecksums;
    m_checksumBuffer.clear();
    m_expectedSha256.clear();
    m_writeError = false;
    m_verifyHandled = false;
    m_swapStarted = false;
    m_downloadedBytesWritten = 0;

    emit logEmitted(QStringLiteral("🔄  Запуск обновления движка (yt-dlp)..."));
    emit statusEmitted(QStringLiteral("🔐  Получение контрольных сумм SHA2-256SUMS..."));

    const QUrl sumsUrl = buildReleaseFileUrl(effectiveReleaseBaseUrl(), QStringLiteral("SHA2-256SUMS"));
    QNetworkRequest request(sumsUrl);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(kNetworkTransferTimeoutMs);

    m_reply = m_nam->get(request);
    connect(m_reply, &QNetworkReply::readyRead, this, &EngineUpdater::onReadyRead);
    connect(m_reply, &QNetworkReply::finished, this, &EngineUpdater::onReplyFinished);
}

void EngineUpdater::cancelUpdate() {
    if (!m_isUpdating || m_stage == Stage::Idle || m_stage == Stage::Cancelling) {
        return;
    }

    const Stage prevStage = m_stage;
    m_stage = Stage::Cancelling;

    if (m_verifyTimer) {
        m_verifyTimer->stop();
    }

    if (prevStage == Stage::FetchingChecksums || prevStage == Stage::DownloadingBinary) {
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
        if (!m_tempFilePath.isEmpty()) {
            QFile::remove(m_tempFilePath);
        }
        m_checksumBuffer.clear();
        failUpdate(QStringLiteral("✕  Обновление движка отменено."));
        return;
    }

    // Stage::VerifyingBinary: kill probe asynchronously and clean up yt-dlp.verify.exe without blocking GUI.
    m_verifyHandled = true;
    if (m_verifyProcess && m_verifyProcess->state() != QProcess::NotRunning) {
        m_verifyProcess->disconnect(this);
        connect(m_verifyProcess,
                QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this,
                [this](int, QProcess::ExitStatus) { tryCleanupCancelledVerify(0); });
        m_verifyProcess->kill();
        QTimer::singleShot(300, this, [this]() { tryCleanupCancelledVerify(0); });
    } else {
        tryCleanupCancelledVerify(0);
    }
}

void EngineUpdater::tryCleanupCancelledVerify(int attempt) {
    if (m_stage != Stage::Cancelling) {
        return;
    }
    if (m_verifyProcess) {
        if (m_verifyProcess->state() != QProcess::NotRunning && attempt < 25) {
            QTimer::singleShot(40, this, [this, attempt]() { tryCleanupCancelledVerify(attempt + 1); });
            return;
        }
        m_verifyProcess->disconnect(this);
        m_verifyProcess->deleteLater();
        m_verifyProcess = nullptr;
    }
    if (!m_verifyFilePath.isEmpty() && QFile::exists(m_verifyFilePath)) {
        if (!QFile::remove(m_verifyFilePath) && attempt < 25) {
            QTimer::singleShot(40, this, [this, attempt]() { tryCleanupCancelledVerify(attempt + 1); });
            return;
        }
    }
    if (!m_tempFilePath.isEmpty() && QFile::exists(m_tempFilePath)) {
        QFile::remove(m_tempFilePath);
    }
    failUpdate(QStringLiteral("✕  Обновление движка отменено."));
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
        failUpdate(QStringLiteral("❌  Не удалось создать временный файл yt-dlp.exe.download для скачивания."));
        return;
    }

    m_stage = Stage::DownloadingBinary;
    m_writeError = false;
    m_downloadedBytesWritten = 0;
    emit statusEmitted(QStringLiteral("🔄  Скачивание yt-dlp.exe..."));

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
    if (!m_reply || m_stage == Stage::Cancelling) {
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
        if (!chunk.isEmpty()) {
            if (m_simulatedMaxDownloadBytes >= 0 &&
                m_downloadedBytesWritten + chunk.size() > m_simulatedMaxDownloadBytes) {
                m_writeError = true;
                m_reply->abort();
                return;
            }
            if (m_file->write(chunk) != chunk.size()) {
                m_writeError = true;
                m_reply->abort();
                return;
            }
            m_downloadedBytesWritten += chunk.size();
        }
    }
}

void EngineUpdater::onReplyFinished() {
    if (m_stage == Stage::Cancelling) {
        return;
    }
    if (!m_reply) {
        failUpdate(QStringLiteral("❌  Неизвестная ошибка загрузки."));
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
        failUpdate(QStringLiteral("❌  В файле SHA2-256SUMS не найдена контрольная сумма для yt-dlp.exe. Обновление отменено."));
        return;
    }

    // Local SHA-256 skip check: if existing yt-dlp.exe already matches official SHA2-256SUMS, skip download.
    // Keep any existing .bak intact here (e.g. a backup intentionally retained after a --version timeout).
    const QFileInfo targetInfo(m_targetFilePath);
    if (targetInfo.exists() && targetInfo.isFile() && targetInfo.size() > 0) {
        const QString localSha = computeFileSha256(m_targetFilePath);
        if (!localSha.isEmpty() && localSha == m_expectedSha256) {
            m_stage = Stage::Idle;
            m_isUpdating = false;
            emit logEmitted(QStringLiteral("✅  Движок (yt-dlp) уже обновлён до актуальной версии (SHA-256 совпадает)."));
            emit finished(true, QStringLiteral("✅  Движок уже актуален"));
            return;
        }
    }

    startBinaryDownload();
}

void EngineUpdater::handleBinaryFinished() {
    QNetworkReply *reply = m_reply;
    m_reply = nullptr;

    if (!m_file) {
        reply->deleteLater();
        failUpdate(QStringLiteral("❌  Неизвестная ошибка записи временного файла."));
        return;
    }

    if (reply->bytesAvailable() > 0 && !m_writeError) {
        const QByteArray rest = reply->readAll();
        if (!rest.isEmpty()) {
            if (m_simulatedMaxDownloadBytes >= 0 &&
                m_downloadedBytesWritten + rest.size() > m_simulatedMaxDownloadBytes) {
                m_writeError = true;
            } else if (m_file->write(rest) != rest.size()) {
                m_writeError = true;
            } else {
                m_downloadedBytesWritten += rest.size();
            }
        }
    }
    if (!m_writeError && !m_file->flush()) {
        m_writeError = true;
    }
    m_file->close();
    delete m_file;
    m_file = nullptr;

    const bool httpOk = isHttpSuccess(reply);
    const QVariant contentLengthVar = reply->header(QNetworkRequest::ContentLengthHeader);
    const qint64 expectedContentLength = contentLengthVar.isValid() ? contentLengthVar.toLongLong() : -1;
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (!httpOk || m_writeError) {
        QFile::remove(m_tempFilePath);
        failUpdate(QString("❌  Не удалось скачать новый yt-dlp.exe — %1")
                       .arg(m_writeError ? QStringLiteral("ошибка записи на диск") : errStr));
        return;
    }

    const qint64 downloadedSize = QFileInfo(m_tempFilePath).size();
    if (downloadedSize <= 0 || (expectedContentLength > 0 && downloadedSize != expectedContentLength)) {
        QFile::remove(m_tempFilePath);
        failUpdate(QStringLiteral("❌  Скачанный файл yt-dlp.exe неполон или пуст. Старая версия сохранена."));
        return;
    }

    // Req 2: Verify SHA-256 against SHA2-256SUMS BEFORE launching --version or touching yt-dlp.exe.
    emit statusEmitted(QStringLiteral("🔐  Проверка контрольной суммы SHA-256..."));
    const QString actualSha256 = computeFileSha256(m_tempFilePath);
    if (actualSha256.isEmpty() || actualSha256 != m_expectedSha256) {
        QFile::remove(m_tempFilePath);
        failUpdate(QString("❌  Контрольная сумма SHA-256 скачанного yt-dlp.exe не совпала (ожидалась %1..., получена %2...). Старая версия сохранена.")
                       .arg(m_expectedSha256.left(12), actualSha256.isEmpty() ? QStringLiteral("<ошибка чтения>") : actualSha256.left(12)));
        return;
    }

    // Stage as .exe for asynchronous --version verification without touching existing yt-dlp.exe.
    QFile::remove(m_verifyFilePath);
    if (!moveFileAtomicReplace(m_tempFilePath, m_verifyFilePath)) {
        QFile::remove(m_tempFilePath);
        failUpdate(QStringLiteral("❌  Не удалось подготовить временный файл проверки yt-dlp.verify.exe. Старая версия сохранена."));
        return;
    }

    startVerifyBinary();
}

void EngineUpdater::startVerifyBinary() {
    m_stage = Stage::VerifyingBinary;
    m_verifyHandled = false;
    m_swapStarted = false;
    emit statusEmitted(QStringLiteral("🧪  Проверка запуска нового yt-dlp.exe (--version)..."));

    if (m_verifyProcess) {
        m_verifyProcess->disconnect(this);
        m_verifyProcess->deleteLater();
        m_verifyProcess = nullptr;
    }
    if (!m_verifyTimer) {
        m_verifyTimer = new QTimer(this);
        m_verifyTimer->setSingleShot(true);
        connect(m_verifyTimer, &QTimer::timeout, this, &EngineUpdater::onVerifyTimeout);
    }

    m_verifyProcess = new QProcess(this);
    m_verifyProcess->setProcessChannelMode(QProcess::SeparateChannels);
#ifdef Q_OS_WIN
    m_verifyProcess->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif

    connect(m_verifyProcess, &QProcess::started, m_verifyProcess, [proc = m_verifyProcess]() {
        proc->closeWriteChannel();
    });
    connect(m_verifyProcess, &QProcess::errorOccurred, this, &EngineUpdater::onVerifyProcessError);
    connect(m_verifyProcess,
            QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this,
            &EngineUpdater::onVerifyProcessFinished);

    m_verifyTimer->start(m_verifyTimeoutMs);

    // Req 5: Suppress Windows error popups (both 16-bit MZ CreateProcessInternalW popup on calling
    // thread and child loader/GPF popups inherited by the child process) with zero GUI blocking.
#ifdef Q_OS_WIN
    DWORD prevThreadMode = 0;
    const BOOL hadThreadMode = SetThreadErrorMode(SEM_FAILCRITICALERRORS, &prevThreadMode);
    const UINT prevProcMode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
    m_verifyProcess->start(m_verifyFilePath, {QStringLiteral("--version")});
#ifdef Q_OS_WIN
    SetErrorMode(prevProcMode);
    if (hadThreadMode) {
        SetThreadErrorMode(prevThreadMode, nullptr);
    }
#endif
}

void EngineUpdater::onVerifyProcessError(QProcess::ProcessError error) {
    if (error != QProcess::FailedToStart) {
        return;
    }
    if (m_stage != Stage::VerifyingBinary || m_verifyHandled) {
        return;
    }
    m_verifyHandled = true;
    if (m_verifyTimer) {
        m_verifyTimer->stop();
    }
    if (m_verifyProcess) {
        m_verifyProcess->disconnect(this);
        m_verifyProcess->deleteLater();
        m_verifyProcess = nullptr;
    }

    QFile::remove(m_verifyFilePath);
    const bool hasExisting = QFileInfo::exists(m_targetFilePath) && QFileInfo(m_targetFilePath).size() > 0;
    failUpdate(hasExisting
        ? QStringLiteral("❌  Новый yt-dlp.exe не прошёл проверку запуска (не удалось запустить процесс). Предыдущая рабочая версия сохранена.")
        : QStringLiteral("❌  Скачанный yt-dlp.exe не прошёл проверку запуска (не удалось запустить процесс) и был удалён."));
}

void EngineUpdater::onVerifyProcessFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    if (m_stage != Stage::VerifyingBinary || m_verifyHandled) {
        return;
    }
    m_verifyHandled = true;
    if (m_verifyTimer) {
        m_verifyTimer->stop();
    }

    QString versionStr;
    if (m_verifyProcess) {
        versionStr = QString::fromUtf8(m_verifyProcess->readAllStandardOutput()).trimmed();
        m_verifyProcess->disconnect(this);
        m_verifyProcess->deleteLater();
        m_verifyProcess = nullptr;
    }

    if (exitStatus != QProcess::NormalExit || exitCode != 0 || versionStr.isEmpty()) {
        QFile::remove(m_verifyFilePath);
        const QString reason = (exitStatus != QProcess::NormalExit)
            ? QStringLiteral("аварийное завершение процесса")
            : ((exitCode != 0) ? QStringLiteral("код выхода %1").arg(exitCode) : QStringLiteral("пустой вывод --version"));
        const bool hasExisting = QFileInfo::exists(m_targetFilePath) && QFileInfo(m_targetFilePath).size() > 0;
        failUpdate(hasExisting
            ? QString("❌  Новый yt-dlp.exe не прошёл проверку запуска (%1). Предыдущая рабочая версия сохранена.").arg(reason)
            : QString("❌  Скачанный yt-dlp.exe не прошёл проверку запуска (%1) и был удалён.").arg(reason));
        return;
    }

    trySwapWhenVerifyUnlocked(versionStr, false, 0);
}

void EngineUpdater::onVerifyTimeout() {
    if (m_stage != Stage::VerifyingBinary || m_verifyHandled) {
        return;
    }
    m_verifyHandled = true;

    // Req 5: A timeout alone (e.g. antivirus scan / slow disk) on a SHA-256-verified binary
    // must NOT trigger deletion or rollback. Kill the probe asynchronously and keep/install the verified binary.
    if (m_verifyProcess && m_verifyProcess->state() != QProcess::NotRunning) {
        m_verifyProcess->disconnect(this);
        connect(m_verifyProcess,
                QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this,
                [this](int, QProcess::ExitStatus) { tryFinishTimeoutVerify(0); });
        m_verifyProcess->kill();
        QTimer::singleShot(300, this, [this]() { tryFinishTimeoutVerify(0); });
    } else {
        tryFinishTimeoutVerify(0);
    }
}

void EngineUpdater::tryFinishTimeoutVerify(int attempt) {
    if (m_stage == Stage::Cancelling) {
        tryCleanupCancelledVerify(0);
        return;
    }
    if (!m_isUpdating || m_stage != Stage::VerifyingBinary || m_swapStarted) {
        return;
    }
    if (m_verifyProcess) {
        if (m_verifyProcess->state() != QProcess::NotRunning && attempt < 25) {
            QTimer::singleShot(40, this, [this, attempt]() { tryFinishTimeoutVerify(attempt + 1); });
            return;
        }
        m_verifyProcess->disconnect(this);
        m_verifyProcess->deleteLater();
        m_verifyProcess = nullptr;
    }
    m_swapStarted = true;
    trySwapWhenVerifyUnlocked(QString(), true, 0);
}

void EngineUpdater::trySwapWhenVerifyUnlocked(const QString &versionStr, bool verifyTimedOut, int attempt) {
    if (m_stage == Stage::Cancelling) {
        tryCleanupCancelledVerify(0);
        return;
    }
    if (!m_isUpdating || m_stage != Stage::VerifyingBinary) {
        return;
    }
    if (checkExistingTargetReplaceable(m_verifyFilePath) == TargetReplaceCheck::Locked && attempt < 25) {
        QTimer::singleShot(40, this, [this, versionStr, verifyTimedOut, attempt]() {
            trySwapWhenVerifyUnlocked(versionStr, verifyTimedOut, attempt + 1);
        });
        return;
    }
    commitVerifiedBinarySwap(versionStr, verifyTimedOut);
}

void EngineUpdater::commitVerifiedBinarySwap(const QString &versionStr, bool verifyTimedOut) {
    if (m_stage == Stage::Cancelling) {
        tryCleanupCancelledVerify(0);
        return;
    }
    if (!m_isUpdating || m_stage != Stage::VerifyingBinary) {
        return;
    }

    // Req 4: Re-check that no download became active while we were downloading/verifying.
    if (m_downloadActiveChecker && m_downloadActiveChecker()) {
        QFile::remove(m_verifyFilePath);
        failUpdate(QStringLiteral("⚠  Нельзя заменять yt-dlp.exe во время активной загрузки. Старая версия сохранена."));
        return;
    }

    const TargetReplaceCheck targetCheck = checkExistingTargetReplaceable(m_targetFilePath);
    if (targetCheck == TargetReplaceCheck::Locked) {
        QFile::remove(m_verifyFilePath);
        failUpdate(QStringLiteral("❌  Файл yt-dlp.exe сейчас занят другим процессом. Старая версия сохранена."));
        return;
    }
    if (targetCheck == TargetReplaceCheck::AccessDenied) {
        QFile::remove(m_verifyFilePath);
        failUpdate(QStringLiteral("❌  Нет прав доступа для замены yt-dlp.exe. Старая версия сохранена."));
        return;
    }

    const QFileInfo curTargetInfo(m_targetFilePath);
    const bool hadExisting = curTargetInfo.exists() && curTargetInfo.isFile() && curTargetInfo.size() > 0;
    if (hadExisting) {
        const QString curSha = computeFileSha256(m_targetFilePath);
        if (!curSha.isEmpty() && curSha == m_expectedSha256) {
            QFile::remove(m_verifyFilePath);
            cleanupUnlockedStaleBackups(m_targetFilePath);
            m_stage = Stage::Idle;
            m_isUpdating = false;
            emit logEmitted(QStringLiteral("✅  Движок (yt-dlp) уже обновлён до актуальной версии."));
            emit finished(true, QStringLiteral("✅  Движок уже актуален"));
            return;
        }
        // Req 3: If the user manually replaced yt-dlp.exe while this update was running, never overwrite it.
        if (m_initialTargetExisted && !m_initialTargetSha256.isEmpty() && !curSha.isEmpty() &&
            curSha != m_initialTargetSha256) {
            QFile::remove(m_verifyFilePath);
            failUpdate(QStringLiteral("⚠  Файл yt-dlp.exe был обновлён извне во время загрузки. Новая пользовательская версия сохранена."));
            return;
        }
    }

    // Conditional CopyFileW backup using app-owned backup names (.uml-bak / .uml-bak.N):
    // - Never overwrite or delete any user-created yt-dlp.exe.bak / .bak.N.
    // - If yt-dlp.exe does not exist yet (fresh install), skip CopyFileW.
    // - If yt-dlp.exe exists, copy it into .uml-bak (or .uml-bak.N if locked); if CopyFileW fails,
    //   abort BEFORE MoveFileExW so the existing working yt-dlp.exe is never touched.
    QString backupPath;
    if (hadExisting) {
        QStringList candidates;
        candidates.append(m_targetFilePath + kAppBackupSuffix);
        for (int i = 1; i <= 64; ++i) {
            candidates.append(QStringLiteral("%1%2.%3").arg(m_targetFilePath, kAppBackupSuffix).arg(i));
        }

        const qint64 expectedBackupSize = curTargetInfo.size();
        for (const QString &cand : candidates) {
            const QFileInfo candInfo(cand);
            const bool existedBefore = candInfo.exists();
            if (existedBefore && candInfo.isDir()) {
                continue;
            }
            unsigned long copyErr = 0;
            if (copyFileOverwrite(m_targetFilePath, cand, &copyErr)) {
                const QFileInfo copiedInfo(cand);
                if (copiedInfo.exists() && copiedInfo.size() == expectedBackupSize) {
                    backupPath = cand;
                    break;
                }
                if (!existedBefore) {
                    QFile::remove(cand);
                }
            } else {
                if (!existedBefore && QFileInfo::exists(cand)) {
                    QFile::remove(cand);
                }
#ifdef Q_OS_WIN
                if (copyErr == ERROR_DISK_FULL || copyErr == ERROR_HANDLE_DISK_FULL) {
                    break;
                }
#endif
            }
        }

        if (backupPath.isEmpty()) {
            QFile::remove(m_verifyFilePath);
            failUpdate(QStringLiteral("❌  Не удалось создать резервную копию yt-dlp.exe.uml-bak (недостаточно места или нет доступа). Текущая рабочая версия сохранена."));
            return;
        }
    }

    // Atomic replacement via MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH).
    unsigned long moveErr = 0;
    if (!moveFileAtomicReplace(m_verifyFilePath, m_targetFilePath, &moveErr)) {
        QFile::remove(m_verifyFilePath);
        const QFileInfo afterFailInfo(m_targetFilePath);
        if (!afterFailInfo.exists() || afterFailInfo.size() <= 0) {
            recoverFromBackupIfNeeded(effectiveTargetDir());
        } else if (!backupPath.isEmpty()) {
            QFile::remove(backupPath);
        }
        failUpdate(QString("❌  Не удалось заменить yt-dlp.exe (код ошибки %1). Предыдущая рабочая версия сохранена.").arg(moveErr));
        return;
    }

    // Keep .bak when verifyTimedOut=true because the newly installed binary never completed --version.
    if (!verifyTimedOut) {
        if (!backupPath.isEmpty() && QFile::exists(backupPath)) {
            // Non-fatal if an older process is still mapped on a stale backup
            QFile::remove(backupPath);
        }
        cleanupUnlockedStaleBackups(m_targetFilePath);
    }

    m_stage = Stage::Idle;
    m_isUpdating = false;
    if (verifyTimedOut) {
        emit logEmitted(QStringLiteral("⚠  Проверка --version превысила время ожидания (возможна проверка антивирусом), но SHA-256 проверен — новая версия установлена."));
        emit finished(true, QStringLiteral("✅  Движок обновлён (SHA-256 проверен; таймаут --version)"));
    } else {
        emit logEmitted(QString("✅  Движок (yt-dlp) успешно обновлён до версии %1!").arg(versionStr));
        emit finished(true, QString("✅  Движок обновлён (%1)").arg(versionStr));
    }
}

void EngineUpdater::failUpdate(const QString &message) {
    if (m_verifyTimer) {
        m_verifyTimer->stop();
    }
    m_stage = Stage::Idle;
    m_isUpdating = false;
    emit finished(false, message);
}
