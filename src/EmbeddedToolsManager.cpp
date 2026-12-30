#include "EmbeddedToolsManager.h"
#include <QCoreApplication>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDebug>
#include <windows.h>

namespace {

bool isStructurallyValidPe(const QString &filePath) {
    const QFileInfo fi(filePath);
    const qint64 fileSize = fi.size();
    if (!fi.exists() || !fi.isFile() || fileSize < 256) {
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

} // namespace

QString EmbeddedToolsManager::resolveToolsDirPath() {
    const QString envOverride = qEnvironmentVariable("UML_TOOLS_DIR").trimmed();
    if (!envOverride.isEmpty()) {
        return QDir::cleanPath(QDir::fromNativeSeparators(envOverride));
    }
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return QDir::cleanPath(appData + QStringLiteral("/bin"));
}

QString EmbeddedToolsManager::getToolsDir() {
    const QString binDir = resolveToolsDirPath();
    QDir().mkpath(binDir);
    return binDir;
}

bool EmbeddedToolsManager::hasEmbeddedResources() {
    HMODULE hModule = GetModuleHandleW(NULL);
    HRSRC hFfmpeg = FindResourceW(hModule, MAKEINTRESOURCEW(101), RT_RCDATA);
    HRSRC hFfprobe = FindResourceW(hModule, MAKEINTRESOURCEW(102), RT_RCDATA);
    return (hFfmpeg != nullptr && hFfprobe != nullptr);
}

bool EmbeddedToolsManager::extractResourceIfMissing(
    int resourceId,
    const QString &targetFilePath,
    QString *errorDetail
) {
    QFileInfo targetInfo(targetFilePath);

    HMODULE hModule = GetModuleHandleW(NULL);
    HRSRC hRes = FindResourceW(hModule, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!hRes) {
        qDebug() << "[EMBEDDED_TOOLS] RCDATA Resource ID" << resourceId
                 << "not found in executable (may be running un-embedded build).";
        if (errorDetail) {
            *errorDetail = QStringLiteral("Встроенный ресурс #%1 не найден в исполняемом файле.").arg(resourceId);
        }
        return false;
    }

    DWORD resSize = SizeofResource(hModule, hRes);
    if (targetInfo.exists() && targetInfo.isFile() && targetInfo.size() == static_cast<qint64>(resSize)) {
        qDebug() << "[EMBEDDED_TOOLS] Tool already extracted & size matches:" << targetFilePath
                 << "(" << resSize << "bytes)";
        return true;
    }

    // Only yt-dlp.exe is user-updatable: preserve an existing structurally valid PE yt-dlp.exe,
    // while repairing/updating all other embedded tools (ffmpeg.exe, ffprobe.exe) whenever size differs.
    if (targetInfo.fileName().compare(QStringLiteral("yt-dlp.exe"), Qt::CaseInsensitive) == 0 &&
        isStructurallyValidPe(targetFilePath)) {
        qDebug() << "[EMBEDDED_TOOLS] Preserving existing valid yt-dlp.exe:" << targetFilePath;
        return true;
    }

    HGLOBAL hMem = LoadResource(hModule, hRes);
    if (!hMem) {
        if (errorDetail) {
            *errorDetail = QStringLiteral("Не удалось загрузить встроенный ресурс #%1.").arg(resourceId);
        }
        return false;
    }

    void *pData = LockResource(hMem);
    if (!pData) {
        if (errorDetail) {
            *errorDetail = QStringLiteral("Не удалось получить доступ к встроенному ресурсу #%1.").arg(resourceId);
        }
        return false;
    }

    QFile outFile(targetFilePath);
    if (!outFile.open(QFile::WriteOnly | QFile::Truncate)) {
        qDebug() << "[EMBEDDED_TOOLS] Failed to open target file for writing:" << targetFilePath
                 << outFile.errorString();
        if (errorDetail) {
            *errorDetail = QStringLiteral("Не удалось записать файл %1: %2")
                               .arg(targetInfo.fileName(), outFile.errorString());
        }
        return false;
    }

    const qint64 written = outFile.write(reinterpret_cast<const char *>(pData), static_cast<qint64>(resSize));
    const bool flushed = outFile.flush();
    const QString writeErr = outFile.errorString();
    outFile.close();

    if (written != static_cast<qint64>(resSize) || !flushed) {
        qDebug() << "[EMBEDDED_TOOLS] Short write for" << targetFilePath << ":" << written << "/" << resSize;
        if (errorDetail) {
            *errorDetail = QStringLiteral("Неполная запись файла %1 (%2 из %3 байт): %4")
                               .arg(targetInfo.fileName())
                               .arg(written)
                               .arg(static_cast<qint64>(resSize))
                               .arg(writeErr);
        }
        return false;
    }

    qDebug() << "[EMBEDDED_TOOLS] Successfully extracted resource ID" << resourceId
             << "to" << targetFilePath << "(" << written << "bytes)";
    return true;
}

bool EmbeddedToolsManager::areToolsAvailableOnSystem(const QString &toolsDir) {
    // 1. Check target tools directory (%APPDATA%\UniversalMediaLoader\bin or UML_TOOLS_DIR)
    if (!toolsDir.isEmpty()) {
        const QFileInfo ff(QDir(toolsDir).filePath(QStringLiteral("ffmpeg.exe")));
        const QFileInfo fp(QDir(toolsDir).filePath(QStringLiteral("ffprobe.exe")));
        if (ff.exists() && ff.isFile() && fp.exists() && fp.isFile()) {
            return true;
        }
    }

    // 2. Check local application directory ffmpeg/ folder
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        const QFileInfo ff(QDir(appDir).filePath(QStringLiteral("ffmpeg/ffmpeg.exe")));
        const QFileInfo fp(QDir(appDir).filePath(QStringLiteral("ffmpeg/ffprobe.exe")));
        if (ff.exists() && ff.isFile() && fp.exists() && fp.isFile()) {
            return true;
        }
    }

    // 3. Check system PATH (both ffmpeg and ffprobe must be reachable)
    const QString sysFfmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    const QString sysFfprobe = QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
    return (!sysFfmpeg.isEmpty() && !sysFfprobe.isEmpty());
}

StartupToolsCheckResult EmbeddedToolsManager::ensureToolsAvailable(bool allowEmbedded) {
    StartupToolsCheckResult res;
    res.targetDir = resolveToolsDirPath();
    res.hadEmbeddedResources = allowEmbedded && hasEmbeddedResources();

    const QString nativeDir = QDir::toNativeSeparators(res.targetDir);

    if (res.hadEmbeddedResources) {
        QDir dir(res.targetDir);
        if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
            res.ok = false;
            res.extractionFailed = true;
            res.toolsFound = areToolsAvailableOnSystem(res.targetDir);
            res.errorDetail = QStringLiteral("Не удалось создать папку назначения (нет прав на запись или путь заблокирован).");
            res.warningTitle = QStringLiteral("Ошибка извлечения FFmpeg");
            res.warningMessage = QStringLiteral(
                "Не удалось извлечь встроенные инструменты ffmpeg.exe и ffprobe.exe.\n\n"
                "Папка: %1\n"
                "Причина: %2\n\n"
                "Проверьте права доступа к папке или настройки антивируса. "
                "Без ffmpeg объединение видео/аудио, конвертация в MP3 и обрезка могут не работать.")
                .arg(nativeDir, res.errorDetail);
            return res;
        }

        const QString ffmpegPath = dir.filePath(QStringLiteral("ffmpeg.exe"));
        const QString ffprobePath = dir.filePath(QStringLiteral("ffprobe.exe"));
        QString errFfmpeg;
        QString errFfprobe;
        const bool okFfmpeg = extractResourceIfMissing(101, ffmpegPath, &errFfmpeg);
        const bool okFfprobe = extractResourceIfMissing(102, ffprobePath, &errFfprobe);

        if (okFfmpeg && okFfprobe) {
            res.ok = true;
            res.extractionFailed = false;
            res.toolsFound = true;
            return res;
        }

        res.ok = false;
        res.extractionFailed = true;
        res.toolsFound = areToolsAvailableOnSystem(res.targetDir);
        res.errorDetail = !errFfmpeg.isEmpty() ? errFfmpeg : errFfprobe;
        res.warningTitle = QStringLiteral("Ошибка извлечения FFmpeg");
        res.warningMessage = QStringLiteral(
            "Не удалось извлечь встроенные инструменты ffmpeg.exe и ffprobe.exe.\n\n"
            "Папка: %1\n"
            "Причина: %2\n\n"
            "Проверьте права доступа к папке или настройки антивируса. "
            "Без ffmpeg объединение видео/аудио, конвертация в MP3 и обрезка могут не работать.")
            .arg(nativeDir, res.errorDetail);
        return res;
    }

    // No embedded RCDATA (e.g. build configured with -DUML_EMBED_FFMPEG=OFF):
    // do not warn if ffmpeg and ffprobe are already available on the machine.
    res.toolsFound = areToolsAvailableOnSystem(res.targetDir);
    if (res.toolsFound) {
        res.ok = true;
        return res;
    }

    res.ok = false;
    res.errorDetail = QStringLiteral(
        "Встроенные ffmpeg.exe и ffprobe.exe отсутствуют в этой сборке и не найдены в системе (AppData, папка ffmpeg рядом с программой или PATH).");
    res.warningTitle = QStringLiteral("FFmpeg не найден");
    res.warningMessage = QStringLiteral(
        "Не удалось найти ffmpeg.exe и ffprobe.exe.\n\n"
        "Ожидаемая папка: %1\n"
        "Причина: %2\n\n"
        "Установите ffmpeg (добавьте в PATH) или поместите ffmpeg.exe и ffprobe.exe в указанную папку; "
        "при проблемах с записью проверьте права доступа к папке или настройки антивируса.")
        .arg(nativeDir, res.errorDetail);
    return res;
}

bool EmbeddedToolsManager::ensureToolsExtracted() {
    return ensureToolsAvailable(true).ok;
}
