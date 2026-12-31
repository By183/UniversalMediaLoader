#include "ProcessRunner.h"
#include "CommandBuilder.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QThread>
#include <QUrl>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

typedef LONG (NTAPI *pfnNtSuspendProcess)(HANDLE ProcessHandle);
typedef LONG (NTAPI *pfnNtResumeProcess)(HANDLE ProcessHandle);

static pfnNtSuspendProcess g_NtSuspendProcess = nullptr;
static pfnNtResumeProcess g_NtResumeProcess = nullptr;

namespace {

constexpr const wchar_t *kLockFileNameW = L".uml.lock";
const QString kLockFileName = QStringLiteral(".uml.lock");
const QString kDoneFileName = QStringLiteral(".uml.done");
const QString kFullSrcDoneFileName = QStringLiteral(".uml.fullsrc");
const QString kArchiveFileName = QStringLiteral(".uml.archive");
const QString kFallbackSrcPrefix = QStringLiteral("_umlsrc_");

double parseTimeToSecondsHelper(const QString &tsStr) {
    if (tsStr.trimmed().isEmpty()) return -1.0;
    QString str = tsStr.trimmed();
    if (str.compare(QStringLiteral("inf"), Qt::CaseInsensitive) == 0) {
        return -1.0;
    }

    if (!str.contains(':')) {
        bool ok = false;
        double mins = str.toDouble(&ok);
        if (ok && std::isfinite(mins) && mins >= 0.0) {
            return mins * 60.0;
        }
        return -1.0;
    }

    QStringList parts = str.split(':');
    if (parts.size() == 3) {
        bool ok0 = false, ok1 = false, ok2 = false;
        const double v = parts[0].toDouble(&ok0) * 3600.0 +
                         parts[1].toDouble(&ok1) * 60.0 +
                         parts[2].toDouble(&ok2);
        return (ok0 && ok1 && ok2 && std::isfinite(v) && v >= 0.0) ? v : -1.0;
    }
    if (parts.size() == 2) {
        bool ok0 = false, ok1 = false;
        const double v = parts[0].toDouble(&ok0) * 60.0 + parts[1].toDouble(&ok1);
        return (ok0 && ok1 && std::isfinite(v) && v >= 0.0) ? v : -1.0;
    }
    return -1.0;
}

bool isHostInDomain(const QString &hostLower, const QString &domainLower) {
    return hostLower == domainLower || hostLower.endsWith(QLatin1Char('.') + domainLower);
}

bool isDirectSingleMediaUrl(const QString &urlStr) {
    const QUrl u(urlStr.trimmed());
    if (!u.isValid()) return false;
    const QString scheme = u.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https")) {
        return false;
    }
    const QString host = u.host().toLower();
    if (host.isEmpty()) return false;
    if (isHostInDomain(host, QStringLiteral("youtube.com")) ||
        isHostInDomain(host, QStringLiteral("youtu.be")) ||
        isHostInDomain(host, QStringLiteral("twitch.tv")) ||
        isHostInDomain(host, QStringLiteral("tiktok.com"))) {
        return false;
    }
    const QString pathLower = u.path().toLower();
    static const QStringList directExts = {
        QStringLiteral(".mp4"), QStringLiteral(".m4v"), QStringLiteral(".mov"),
        QStringLiteral(".webm"), QStringLiteral(".mkv"), QStringLiteral(".avi"),
        QStringLiteral(".flv"), QStringLiteral(".ts"), QStringLiteral(".mp3"),
        QStringLiteral(".m4a"), QStringLiteral(".aac"), QStringLiteral(".wav"),
        QStringLiteral(".ogg"), QStringLiteral(".opus"), QStringLiteral(".flac")
    };
    for (const QString &ext : directExts) {
        if (pathLower.endsWith(ext)) {
            return true;
        }
    }
    return false;
}

bool isKnownNonExtractorTag(const QString &tagLower) {
    static const QSet<QString> known = {
        QStringLiteral("info"),
        QStringLiteral("download"),
        QStringLiteral("merger"),
        QStringLiteral("extractaudio"),
        QStringLiteral("embedthumbnail"),
        QStringLiteral("thumbnailsconvertor"),
        QStringLiteral("metadata"),
        QStringLiteral("fixupm4a"),
        QStringLiteral("fixupm3u8"),
        QStringLiteral("fixuptimestamp"),
        QStringLiteral("movefiles"),
        QStringLiteral("videoremuxer"),
        QStringLiteral("videoconvertor"),
        QStringLiteral("modifychapters"),
        QStringLiteral("sponsorblock"),
        QStringLiteral("splitchapters"),
        QStringLiteral("ffmpeg")
    };
    return known.contains(tagLower);
}

void initNtApis() {
    if (!g_NtSuspendProcess) {
        HMODULE hNtdll = GetModuleHandleW(L"ntdll.dll");
        if (hNtdll) {
            g_NtSuspendProcess = (pfnNtSuspendProcess)GetProcAddress(hNtdll, "NtSuspendProcess");
            g_NtResumeProcess = (pfnNtResumeProcess)GetProcAddress(hNtdll, "NtResumeProcess");
        }
    }
}

QString decodeProcessOutput(const QByteArray &data) {
    QString utf8Str = QString::fromUtf8(data);
    if (!utf8Str.contains(QChar(0xFFFD))) {
        return utf8Str;
    }
    return QString::fromLocal8Bit(data);
}

QString pathKey(const QString &path) {
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).toCaseFolded();
}

QString cleanAbsolutePath(const QString &path) {
    QString norm = QDir::cleanPath(QDir::fromNativeSeparators(path));
    if (!QFileInfo(norm).isAbsolute()) {
        norm = QDir::cleanPath(QDir(QDir::currentPath()).filePath(norm));
    }
    return norm;
}

std::wstring toWinLongPath(const QString &path) {
    QString native = QDir::toNativeSeparators(cleanAbsolutePath(path));
    while (native.length() > 3 && native.endsWith(QLatin1Char('\\'))) {
        native.chop(1);
    }
    std::wstring wide = native.toStdWString();
    if (wide.rfind(L"\\\\?\\", 0) == 0) {
        return wide;
    }
    if (wide.rfind(L"\\\\", 0) == 0) {
        return L"\\\\?\\UNC\\" + wide.substr(2);
    }
    if (wide.size() >= 2 && wide[1] == L':') {
        return L"\\\\?\\" + wide;
    }
    return wide;
}

QString stripWinLongPrefix(const std::wstring &wide) {
    if (wide.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        return QString::fromStdWString(L"\\\\" + wide.substr(8));
    }
    if (wide.rfind(L"\\\\?\\", 0) == 0) {
        return QString::fromStdWString(wide.substr(4));
    }
    return QString::fromStdWString(wide);
}

bool isReparsePointWin32(const QString &path) {
    const DWORD attrs = GetFileAttributesW(toWinLongPath(path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool isValidStagingDirName(const QString &name) {
    static const QRegularExpression rx(QStringLiteral(R"(^\.uml_[0-9a-f]{12}(?:_\d+)?$)"));
    return rx.match(name).hasMatch();
}

bool isInternalControlFileName(const QString &name) {
    return name.startsWith(QStringLiteral(".uml."), Qt::CaseInsensitive);
}

bool isDirectSafeStagingChild(const QString &stagingDir, const QString &expectedOutputDir) {
    if (stagingDir.isEmpty() || expectedOutputDir.isEmpty()) {
        return false;
    }
    const QString cleanStage = cleanAbsolutePath(stagingDir);
    const QString cleanOut = cleanAbsolutePath(expectedOutputDir);
    const QFileInfo fi(cleanStage);
    if (!isValidStagingDirName(fi.fileName())) {
        return false;
    }
    const QString parentDir = cleanAbsolutePath(fi.path());
    if (parentDir.compare(cleanOut, Qt::CaseInsensitive) != 0) {
        return false;
    }
    return !isReparsePointWin32(cleanStage);
}

QString resolveShortPathIfLong(const QString &dirPath) {
    QString native = QDir::toNativeSeparators(cleanAbsolutePath(dirPath));
    while (native.length() > 3 && native.endsWith(QLatin1Char('\\'))) {
        native.chop(1);
    }
    if (native.length() <= 120) {
        return native;
    }
    const std::wstring wideLong = toWinLongPath(native);
    const DWORD needed = GetShortPathNameW(wideLong.c_str(), nullptr, 0);
    if (needed == 0) {
        return native;
    }
    std::wstring shortBuf(needed, L'\0');
    const DWORD written = GetShortPathNameW(wideLong.c_str(), shortBuf.data(), needed);
    if (written == 0 || written >= needed) {
        return native;
    }
    shortBuf.resize(written);
    const QString candidate = stripWinLongPrefix(shortBuf);
    if (!candidate.isEmpty() && candidate.length() < native.length()) {
        return candidate;
    }
    return native;
}

QString finalNormalizedWinPath(const QString &path) {
    const std::wstring wPath = toWinLongPath(path);
    HANDLE h = CreateFileW(
        wPath.c_str(),
        0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return QString();
    }
    const DWORD needed = GetFinalPathNameByHandleW(h, nullptr, 0, FILE_NAME_NORMALIZED);
    QString result;
    if (needed > 0) {
        std::wstring buf(needed, L'\0');
        const DWORD written = GetFinalPathNameByHandleW(h, buf.data(), needed, FILE_NAME_NORMALIZED);
        if (written > 0 && written < needed) {
            buf.resize(written);
            result = cleanAbsolutePath(stripWinLongPrefix(buf));
        }
    }
    CloseHandle(h);
    return result;
}

bool deleteFileWithRetryWin32(const QString &filePath, int maxAttempts = 10) {
    const std::wstring wPath = toWinLongPath(filePath);
    const DWORD attrs = GetFileAttributesW(wPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return true;
    }
    const bool isReparse = (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    const int attempts = (maxAttempts > 0) ? maxAttempts : 1;
    for (int attempt = 1; attempt <= attempts; ++attempt) {
        if (!isReparse && (attrs & FILE_ATTRIBUTE_READONLY)) {
            SetFileAttributesW(wPath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        }
        if (DeleteFileW(wPath.c_str())) {
            return true;
        }
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return true;
        }
        if (attempt < attempts) {
            QThread::msleep(100);
        }
    }
    return false;
}

bool removeDirectoryWithRetryWin32(const QString &dirPath, int maxAttempts = 10) {
    const std::wstring wPath = toWinLongPath(dirPath);
    const DWORD attrs = GetFileAttributesW(wPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return true;
    }
    const int attempts = (maxAttempts > 0) ? maxAttempts : 1;
    for (int attempt = 1; attempt <= attempts; ++attempt) {
        if (RemoveDirectoryW(wPath.c_str())) {
            return true;
        }
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return true;
        }
        if (attempt < attempts) {
            QThread::msleep(100);
        }
    }
    return false;
}

// Deletes dirPath and its contents without EVER traversing any NTFS junction or symlink.
bool removeDirTreeNoFollowWin32(const QString &dirPath,
                                int maxAttempts = 10,
                                const QString &skipTopLevelName = QString()) {
    const std::wstring wDir = toWinLongPath(dirPath);
    const DWORD dirAttrs = GetFileAttributesW(wDir.c_str());
    if (dirAttrs == INVALID_FILE_ATTRIBUTES) {
        return true;
    }
    if ((dirAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        // Detach the junction/directory symlink itself; never traverse into its target.
        if ((dirAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return removeDirectoryWithRetryWin32(dirPath, maxAttempts);
        }
        return deleteFileWithRetryWin32(dirPath, maxAttempts);
    }
    if ((dirAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return deleteFileWithRetryWin32(dirPath, maxAttempts);
    }

    WIN32_FIND_DATAW ffd;
    const std::wstring pattern = wDir + L"\\*";
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &ffd);
    bool allOk = true;
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) {
                continue;
            }
            const QString entryName = QString::fromWCharArray(ffd.cFileName);
            if (!skipTopLevelName.isEmpty() &&
                entryName.compare(skipTopLevelName, Qt::CaseInsensitive) == 0) {
                continue;
            }
            const QString childPath = cleanAbsolutePath(dirPath) + QLatin1Char('/') + entryName;
            const bool isDir = (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const bool isReparse = (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
            if (isReparse) {
                // NEVER follow junctions or symlinks into external targets.
                if (isDir) {
                    if (!removeDirectoryWithRetryWin32(childPath, maxAttempts)) allOk = false;
                } else {
                    if (!deleteFileWithRetryWin32(childPath, maxAttempts)) allOk = false;
                }
            } else if (isDir) {
                if (!removeDirTreeNoFollowWin32(childPath, maxAttempts)) allOk = false;
            } else {
                if (!deleteFileWithRetryWin32(childPath, maxAttempts)) allOk = false;
            }
        } while (FindNextFileW(hFind, &ffd));
        FindClose(hFind);
    }

    if (skipTopLevelName.isEmpty()) {
        if (!removeDirectoryWithRetryWin32(dirPath, maxAttempts)) {
            allOk = false;
        }
    }
    return allOk;
}

bool removeStagingDirectorySafe(const QString &stagingDir, const QString &expectedOutputDir, bool requireLockFile = true) {
    if (!isDirectSafeStagingChild(stagingDir, expectedOutputDir)) {
        return false;
    }
    if (requireLockFile) {
        const QString lockPath = QDir(stagingDir).filePath(kLockFileName);
        const DWORD lockAttrs = GetFileAttributesW(toWinLongPath(lockPath).c_str());
        if (lockAttrs == INVALID_FILE_ATTRIBUTES ||
            (lockAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
            (lockAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return false;
        }
    }
    return removeDirTreeNoFollowWin32(stagingDir);
}

bool hasResumableStagingPayload(const QString &stagingDir, const QString &archiveFilePath) {
    if (stagingDir.isEmpty()) return false;
    const DWORD archAttrs = GetFileAttributesW(toWinLongPath(archiveFilePath).c_str());
    if (archAttrs != INVALID_FILE_ATTRIBUTES && (archAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(toWinLongPath(archiveFilePath).c_str(), GetFileExInfoStandard, &fad)) {
            if (fad.nFileSizeHigh > 0 || fad.nFileSizeLow > 0) {
                return true;
            }
        }
    }

    WIN32_FIND_DATAW ffd;
    const std::wstring pattern = toWinLongPath(stagingDir) + L"\\*";
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool found = false;
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) {
            continue;
        }
        const QString name = QString::fromWCharArray(ffd.cFileName);
        if (!isInternalControlFileName(name)) {
            found = true;
            break;
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
    return found;
}

quint64 fileTimeToUint64(const FILETIME &ft) {
    return (static_cast<quint64>(ft.dwHighDateTime) << 32) | static_cast<quint64>(ft.dwLowDateTime);
}

quint64 currentFileTimeUint64() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return fileTimeToUint64(ft);
}

void touchHandleMtimeNow(HANDLE hFile) {
    if (hFile == nullptr || hFile == INVALID_HANDLE_VALUE) return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    SetFileTime(hFile, nullptr, nullptr, &now);
}

QVector<DWORD> collectJobPids(HANDLE job) {
    QVector<DWORD> out;
    if (!job) return out;
    DWORD capacity = 256;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const size_t bytes = sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) +
                             static_cast<size_t>(capacity > 0 ? capacity - 1 : 0) * sizeof(ULONG_PTR);
        std::vector<unsigned char> buf(bytes, 0);
        auto *list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST *>(buf.data());
        DWORD retLen = 0;
        if (QueryInformationJobObject(job, JobObjectBasicProcessIdList, list, static_cast<DWORD>(bytes), &retLen)) {
            for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i) {
                const DWORD pid = static_cast<DWORD>(list->ProcessIdList[i]);
                if (pid != 0) {
                    out.append(pid);
                }
            }
            return out;
        }
        if (GetLastError() == ERROR_MORE_DATA && list->NumberOfAssignedProcesses > capacity) {
            capacity = list->NumberOfAssignedProcesses + 16;
            continue;
        }
        break;
    }
    return out;
}

quint64 processCreationTime(DWORD pid) {
    if (pid == 0) return 0;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    FILETIME creation = {}, exitFt = {}, kernelFt = {}, userFt = {};
    quint64 result = 0;
    if (GetProcessTimes(h, &creation, &exitFt, &kernelFt, &userFt)) {
        result = fileTimeToUint64(creation);
    }
    CloseHandle(h);
    return result;
}

QVector<DWORD> collectDescendantPids(DWORD rootPid) {
    QVector<DWORD> result;
    if (rootPid == 0) return result;
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) {
        result.append(rootPid);
        return result;
    }
    QHash<DWORD, QVector<DWORD>> childrenByParent;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
        do {
            childrenByParent[pe.th32ParentProcessID].append(pe.th32ProcessID);
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);

    QSet<DWORD> visited;
    QVector<DWORD> queue;
    queue.append(rootPid);
    visited.insert(rootPid);
    QHash<DWORD, quint64> creationCache;
    auto getCreation = [&](DWORD p) -> quint64 {
        auto it = creationCache.find(p);
        if (it != creationCache.end()) return it.value();
        const quint64 t = processCreationTime(p);
        creationCache.insert(p, t);
        return t;
    };

    for (int idx = 0; idx < queue.size(); ++idx) {
        const DWORD parent = queue[idx];
        result.append(parent);
        const quint64 parentCreated = getCreation(parent);
        const QVector<DWORD> kids = childrenByParent.value(parent);
        for (DWORD child : kids) {
            if (visited.contains(child)) continue;
            const quint64 childCreated = getCreation(child);
            if (parentCreated > 0 && childCreated > 0 && childCreated < parentCreated) {
                continue;
            }
            visited.insert(child);
            queue.append(child);
        }
    }
    return result;
}

bool isStandaloneImage(const QString &path) {
    static const QStringList imageSuffixes = {"jpg", "jpeg", "png", "webp"};
    return imageSuffixes.contains(QFileInfo(path).suffix(), Qt::CaseInsensitive);
}

// Anchored file announcements from yt-dlp output lines (used for error-exit temp pruning).
QStringList reportedFilePaths(const QString &line) {
    static QRegularExpression rxDestination(R"re(^\[[\w:-]+\]\s+(?:.*?\b)?Destination:\s*(.+)$)re");
    static QRegularExpression rxWritingThumbnail(
        R"re(^\[[\w:-]+\]\s+Writing\s+\S+(?:\s+\S+)?\s+thumbnail(?:\s+\S+)?\s+to:\s*(.+)$)re",
        QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression rxMerging(R"re(^\[[\w:-]+\]\s+Merging\s+formats\s+into\s+"([^"]+)")re", QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression rxThumbnailConvert(R"re(^\[[\w:-]+\]\s+(?:Converting|Correcting)\s+thumbnail\s+"([^"]+)"\s+(?:to|extension\s+to)\s+(\w+))re", QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression rxInPlace(R"re(^\[[\w:-]+\]\s+(?:.*?\b)?(?:Adding|Embedding)\s+(?:thumbnail|metadata|subtitles|chapters)\s+(?:to|in)\s+"([^"]+)")re", QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression rxReencode(R"re(^\[[\w:-]+\]\s+Re-encoding\s+"([^"]+)")re", QRegularExpression::CaseInsensitiveOption);

    QStringList paths;

    QRegularExpressionMatch match = rxDestination.match(line);
    if (match.hasMatch()) {
        paths << match.captured(1).trimmed();
    }
    match = rxWritingThumbnail.match(line);
    if (match.hasMatch()) {
        paths << match.captured(1).trimmed();
    }
    match = rxMerging.match(line);
    if (match.hasMatch()) {
        paths << match.captured(1).trimmed();
    }
    match = rxThumbnailConvert.match(line);
    if (match.hasMatch()) {
        const QString source = match.captured(1).trimmed();
        const QFileInfo sourceInfo(source);
        paths << source
              << sourceInfo.path() + '/' + sourceInfo.completeBaseName() + '.' + match.captured(2).trimmed();
    }
    match = rxInPlace.match(line);
    if (match.hasMatch()) {
        paths << match.captured(1).trimmed();
    }
    match = rxReencode.match(line);
    if (match.hasMatch()) {
        paths << match.captured(1).trimmed();
    }

    return paths;
}

QStringList postProcessorTempSiblings(const QString &finalPath) {
    const QFileInfo info(finalPath);
    QStringList siblings;
    if (!info.suffix().isEmpty()) {
        for (const QString &inserted : {QStringLiteral("temp"), QStringLiteral("keyframes.temp")}) {
            siblings << info.path() + '/' + info.completeBaseName() + '.' + inserted + '.' + info.suffix();
        }
    }
    return siblings;
}

QString deriveJobHashFromArgs(const QStringList &args, const QString &outputDir) {
    QStringList keyParts;
    const bool isThumb = args.contains(QStringLiteral("--skip-download"));
    const bool isAudio = !isThumb && (args.contains(QStringLiteral("-x")) || args.contains(QStringLiteral("--audio-format")));
    keyParts << (isThumb ? QStringLiteral("thumbnail") : (isAudio ? QStringLiteral("audio") : QStringLiteral("video")));

    const int fIdx = args.indexOf(QStringLiteral("-f"));
    if (fIdx >= 0 && fIdx + 1 < args.size()) {
        keyParts << args[fIdx + 1];
    }
    const int secIdx = args.indexOf(QStringLiteral("--download-sections"));
    if (secIdx >= 0 && secIdx + 1 < args.size()) {
        keyParts << args[secIdx + 1];
    }
    const int oIdx = args.indexOf(QStringLiteral("-o"));
    if (oIdx >= 0 && oIdx + 1 < args.size()) {
        keyParts << QFileInfo(args[oIdx + 1]).fileName();
    }

    // Include target URL / scenario arguments (excluding outputDir path itself)
    const QString outKey = pathKey(outputDir);
    for (int i = 1; i < args.size(); ++i) {
        const QString &a = args[i];
        if (a == QStringLiteral("-o") || a == QStringLiteral("--ffmpeg-location") ||
            a == QStringLiteral("--js-runtimes") || a == QStringLiteral("-f") ||
            a == QStringLiteral("--download-sections") || a == QStringLiteral("-P")) {
            ++i;
            continue;
        }
        if (a.startsWith(QLatin1Char('-'))) {
            continue;
        }
        if (pathKey(a) == outKey) {
            continue;
        }
        keyParts << a;
    }

    const QByteArray digest = QCryptographicHash::hash(keyParts.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex();
    return QString::fromLatin1(digest.left(12)).toLower();
}

bool appendUtf8LineWin32(const QString &filePath, const QString &line) {
    const std::wstring wPath = toWinLongPath(filePath);
    HANDLE h = CreateFileW(
        wPath.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    const QByteArray payload = (line + QLatin1Char('\n')).toUtf8();
    DWORD written = 0;
    const BOOL ok = WriteFile(h, payload.constData(), static_cast<DWORD>(payload.size()), &written, nullptr);
    CloseHandle(h);
    return ok && written == static_cast<DWORD>(payload.size());
}

bool writeUtf8LinesWin32(const QString &filePath, const QStringList &lines) {
    const std::wstring wPath = toWinLongPath(filePath);
    HANDLE h = CreateFileW(
        wPath.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    QByteArray payload;
    for (const QString &l : lines) {
        payload += l.toUtf8();
        payload += '\n';
    }
    DWORD written = 0;
    const BOOL ok = payload.isEmpty() ||
        (WriteFile(h, payload.constData(), static_cast<DWORD>(payload.size()), &written, nullptr) &&
         written == static_cast<DWORD>(payload.size()));
    CloseHandle(h);
    return ok;
}

bool readFileSliceWin32(const QString &filePath, qint64 offset, QByteArray &outBytes) {
    outBytes.clear();
    const std::wstring wPath = toWinLongPath(filePath);
    HANDLE h = CreateFileW(
        wPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER li;
    li.QuadPart = offset;
    if (SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
        char buf[8192];
        DWORD bytesRead = 0;
        while (ReadFile(h, buf, sizeof(buf), &bytesRead, nullptr) && bytesRead > 0) {
            outBytes.append(buf, static_cast<int>(bytesRead));
        }
    }
    CloseHandle(h);
    return true;
}

struct DoneLineParsed {
    QString archiveKey;
    QStringList filePaths;
    double sourceDurationSec = -1.0;
};

DoneLineParsed parseDoneLine(const QString &rawLine) {
    DoneLineParsed out;
    const QString trimmed = rawLine.trimmed();
    if (trimmed.isEmpty() || trimmed == QStringLiteral("NA")) {
        return out;
    }

    auto parseJsonArray = [&](const QByteArray &jsonBytes) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
        if (err.error == QJsonParseError::NoError && doc.isArray()) {
            const QJsonArray arr = doc.array();
            for (const QJsonValue &v : arr) {
                if (v.isString()) {
                    const QString p = v.toString().trimmed();
                    if (!p.isEmpty() && p != QStringLiteral("NA")) {
                        out.filePaths.append(p);
                    }
                }
            }
        }
    };

    const int tabIdx = trimmed.indexOf(QLatin1Char('\t'));
    if (tabIdx >= 0) {
        const QString left = trimmed.left(tabIdx).trimmed();
        const QString right = trimmed.mid(tabIdx + 1).trimmed();
        if (right.startsWith(QLatin1Char('['))) {
            static const QRegularExpression rxWhitespace(QStringLiteral("\\s+"));
            const QStringList archiveTokens = left.split(rxWhitespace, Qt::SkipEmptyParts);
            if (archiveTokens.size() == 2 &&
                archiveTokens[0] != QStringLiteral("NA") &&
                archiveTokens[1] != QStringLiteral("NA")) {
                out.archiveKey = archiveTokens[0] + QLatin1Char(' ') + archiveTokens[1];
            }
            parseJsonArray(right.toUtf8());
            return out;
        }

        if (!left.isEmpty() && left.compare(QStringLiteral("NA"), Qt::CaseInsensitive) != 0) {
            bool durOk = false;
            const double dur = left.toDouble(&durOk);
            if (durOk && std::isfinite(dur) && dur > 0.0) {
                out.sourceDurationSec = dur;
            }
        }
        if (!right.isEmpty() && right != QStringLiteral("NA")) {
            out.filePaths.append(right);
        }
        return out;
    }

    if (trimmed.startsWith(QLatin1Char('['))) {
        parseJsonArray(trimmed.toUtf8());
        return out;
    }

    out.filePaths.append(trimmed);
    return out;
}

qint64 saturatingAddInt64(qint64 a, qint64 b) {
    if (a <= 0) return b;
    if (b <= 0) return a;
    if (a > LLONG_MAX - b) return LLONG_MAX;
    return a + b;
}

void deletePrefixedFilesNoFollowWin32(const QString &dirPath, const QString &filePrefix, int maxAttempts = 3) {
    const std::wstring wDir = toWinLongPath(dirPath);
    const DWORD dirAttrs = GetFileAttributesW(wDir.c_str());
    if (dirAttrs == INVALID_FILE_ATTRIBUTES ||
        (dirAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (dirAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return;
    }

    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileW((wDir + L"\\*").c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) {
            continue;
        }
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            continue;
        }
        const QString entryName = QString::fromWCharArray(ffd.cFileName);
        const QString childPath = cleanAbsolutePath(dirPath) + QLatin1Char('/') + entryName;
        if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            deletePrefixedFilesNoFollowWin32(childPath, filePrefix, maxAttempts);
        } else if (entryName.startsWith(filePrefix, Qt::CaseInsensitive)) {
            deleteFileWithRetryWin32(childPath, maxAttempts);
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
}

// Resolves a path reported by yt-dlp into its canonical path inside m_stagingDir, handling
// 8.3 short-path aliasing between m_effectiveStagingDir and m_stagingDir. Rejects anything
// outside m_stagingDir, directories, reparse points, and internal .uml.* control files.
QString resolveReportedStagedFile(const QString &rawReportedPath,
                                  const QString &stagingDir,
                                  const QString &effectiveStagingDir) {
    if (rawReportedPath.trimmed().isEmpty() || stagingDir.isEmpty()) {
        return QString();
    }
    QString candidate = QDir::cleanPath(QDir::fromNativeSeparators(rawReportedPath.trimmed()));
    if (!QFileInfo(candidate).isAbsolute()) {
        candidate = QDir::cleanPath(QDir(stagingDir).filePath(candidate));
    }

    const QFileInfo fi(candidate);
    const QString fileName = fi.fileName();
    if (fileName.isEmpty() || isInternalControlFileName(fileName)) {
        return QString();
    }

    const QString parentNorm = cleanAbsolutePath(fi.path());
    const QString stageNorm = cleanAbsolutePath(stagingDir);
    const QString effNorm = effectiveStagingDir.isEmpty() ? stageNorm : cleanAbsolutePath(effectiveStagingDir);

    bool insideStaging = (parentNorm.compare(stageNorm, Qt::CaseInsensitive) == 0) ||
                         (parentNorm.compare(effNorm, Qt::CaseInsensitive) == 0);
    QString relSubPath = fileName;

    if (!insideStaging) {
        // Handle nested subdir or short/long path alias via Win32 normalized path
        const QString stagePrefix = stageNorm.endsWith('/') ? stageNorm : (stageNorm + '/');
        const QString effPrefix = effNorm.endsWith('/') ? effNorm : (effNorm + '/');
        if (candidate.startsWith(stagePrefix, Qt::CaseInsensitive)) {
            insideStaging = true;
            relSubPath = candidate.mid(stagePrefix.length());
        } else if (candidate.startsWith(effPrefix, Qt::CaseInsensitive)) {
            insideStaging = true;
            relSubPath = candidate.mid(effPrefix.length());
        } else {
            const QString finalParent = finalNormalizedWinPath(parentNorm);
            const QString finalStage = finalNormalizedWinPath(stageNorm);
            if (!finalParent.isEmpty() && !finalStage.isEmpty()) {
                if (finalParent.compare(finalStage, Qt::CaseInsensitive) == 0) {
                    insideStaging = true;
                } else {
                    const QString finalPrefix = finalStage.endsWith('/') ? finalStage : (finalStage + '/');
                    if (finalParent.startsWith(finalPrefix, Qt::CaseInsensitive)) {
                        insideStaging = true;
                        relSubPath = finalParent.mid(finalPrefix.length()) + QLatin1Char('/') + fileName;
                    }
                }
            }
        }
    }

    if (!insideStaging) {
        return QString();
    }

    const QString resolved = cleanAbsolutePath(QDir(stageNorm).filePath(relSubPath));
    // Re-verify no ".." traversal escaped stagingDir
    const QString stagePrefix = stageNorm.endsWith('/') ? stageNorm : (stageNorm + '/');
    if (!resolved.startsWith(stagePrefix, Qt::CaseInsensitive)) {
        return QString();
    }

    const DWORD attrs = GetFileAttributesW(toWinLongPath(resolved).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES ||
        (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return QString();
    }

    return resolved;
}

// Atomically moves stagedFile into outputDir without EVER overwriting an existing file/directory.
// Appends " (1)", " (2)", ... on collision. Returns false on non-collision failure (e.g. ACL/disk).
bool moveStagedFileNoOverwrite(const QString &stagedFile, const QString &outputDir, QString *movedToPath) {
    const QFileInfo fi(stagedFile);
    const QString stem = fi.completeBaseName();
    const QString suffix = fi.suffix();
    const QString extWithDot = suffix.isEmpty() ? QString() : (QLatin1Char('.') + suffix);
    const std::wstring wSrc = toWinLongPath(stagedFile);

    for (int n = 0; n < 10000; ++n) {
        const QString candName = (n == 0)
            ? (stem + extWithDot)
            : QStringLiteral("%1 (%2)%3").arg(stem).arg(n).arg(extWithDot);
        const QString candPath = cleanAbsolutePath(QDir(outputDir).filePath(candName));
        const std::wstring wDst = toWinLongPath(candPath);

        for (int retry = 0; retry < 10; ++retry) {
            // MOVEFILE_COPY_ALLOWED WITHOUT MOVEFILE_REPLACE_EXISTING:
            // instant atomic metadata rename on same volume, never overwrites existing destination.
            if (MoveFileExW(wSrc.c_str(), wDst.c_str(), MOVEFILE_COPY_ALLOWED)) {
                if (movedToPath) {
                    *movedToPath = candPath;
                }
                return true;
            }
            const DWORD err = GetLastError();
            if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS) {
                break; // Try next suffix (n + 1)
            }
            // Existing directory or hidden/read-only file with identical name can return ERROR_ACCESS_DENIED.
            const DWORD dstAttrs = GetFileAttributesW(wDst.c_str());
            if (dstAttrs != INVALID_FILE_ATTRIBUTES) {
                break; // Destination exists -> try next suffix (n + 1)
            }
            if (err == ERROR_SHARING_VIOLATION) {
                // Source file briefly held by antivirus scan right after yt-dlp/ffmpeg closed it
                QThread::msleep(100);
                continue;
            }
            // Genuine failure (e.g. ERROR_ACCESS_DENIED on unwritable outputDir, disk error, etc.)
            return false;
        }
    }
    return false;
}

static const QString kMissingJsRuntimeHint = QStringLiteral(
    "Не найден JS-рантайм (проверьте наличие tools\\qjs.exe в папке программы или установите Node.js / Deno): "
    "часть видео с YouTube может не скачаться (ошибка 403).");

} // namespace

ProcessRunner::ProcessRunner(QObject *parent)
    : QObject(parent),
      m_process(new QProcess(this)),
      m_jobObject(nullptr),
      m_stagingLockHandle(nullptr),
      m_doneReadOffset(0),
      m_promotedCount(0),
      m_anyMoveFailed(false),
      m_sessionFinalized(true),
      m_isPaused(false),
      m_isCancelled(false),
      m_isThumbnailMode(false),
      m_isAudioMode(false),
      m_isPlaylist(false),
      m_jsRuntimeHintEmitted(false),
      m_hasJsRuntimeForSession(false),
      m_sawYoutubeSession(false),
      m_sawHttp403(false),
      m_cancelWatchdog(new QTimer(this)),
      m_removalTimer(new QTimer(this)),
      m_probeProcess(new QProcess(this)),
      m_probeTimeoutTimer(new QTimer(this)),
      m_netManager(nullptr),
      m_headTimeoutTimer(new QTimer(this))
{
    m_process->setProcessChannelMode(QProcess::SeparateChannels);
    m_probeProcess->setProcessChannelMode(QProcess::SeparateChannels);

    m_cancelWatchdog->setSingleShot(true);
    connect(m_cancelWatchdog, &QTimer::timeout, this, &ProcessRunner::onCancelWatchdog);

    m_removalTimer->setSingleShot(true);
    connect(m_removalTimer, &QTimer::timeout, this, &ProcessRunner::continueStagingRemoval);

    m_probeTimeoutTimer->setSingleShot(true);
    connect(m_probeTimeoutTimer, &QTimer::timeout, this, &ProcessRunner::onProbeTimeout);

    m_headTimeoutTimer->setSingleShot(true);
    connect(m_headTimeoutTimer, &QTimer::timeout, this, &ProcessRunner::onFallbackHeadTimeout);

    connect(m_process, &QProcess::started, this, &ProcessRunner::onProcessStarted);
    connect(m_process, &QProcess::readyReadStandardOutput, this, &ProcessRunner::onReadyReadStandardOutput);
    connect(m_process, &QProcess::readyReadStandardError, this, &ProcessRunner::onReadyReadStandardError);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, &ProcessRunner::onProcessFinished);
    connect(m_process, &QProcess::errorOccurred, this, &ProcessRunner::onProcessErrorOccurred);

    connect(m_probeProcess, &QProcess::started, this, &ProcessRunner::onProbeProcessStarted);
    connect(m_probeProcess, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, &ProcessRunner::onProbeProcessFinished);
    connect(m_probeProcess, &QProcess::errorOccurred, this, &ProcessRunner::onProbeProcessErrorOccurred);
}

ProcessRunner::~ProcessRunner() {
    blockSignals(true);
    m_destroying = true;
    if (m_cancelWatchdog) m_cancelWatchdog->stop();
    if (m_removalTimer) m_removalTimer->stop();
    if (m_probeTimeoutTimer) m_probeTimeoutTimer->stop();
    cancelFallbackHeadRequest();
    m_pendingValidations.clear();
    m_probeInFlight = false;
    m_waitingForAsyncValidation = false;
    releaseSuspendedHandles(true);
    const bool mainActive = (m_process && m_process->state() != QProcess::NotRunning);
    const bool probeActive = (m_probeProcess && m_probeProcess->state() != QProcess::NotRunning);
    if (mainActive || probeActive) {
        m_isCancelled = true;
        if (m_jobObject) {
            TerminateJobObject(static_cast<HANDLE>(m_jobObject), 1);
        }
        if (mainActive) {
            const qint64 mainPid = m_process->processId();
            if (mainPid > 0) {
                killProcessTree(static_cast<unsigned long>(mainPid));
            }
            m_process->kill();
            m_process->waitForFinished(3000);
        }
        if (probeActive) {
            const qint64 probePid = m_probeProcess->processId();
            if (probePid > 0) {
                killProcessTree(static_cast<unsigned long>(probePid));
            }
            m_probeProcess->kill();
            m_probeProcess->waitForFinished(2000);
        }
    }
    if (!m_sessionFinalized) {
        m_isCancelled = true;
        finalizeSession(-1, QProcess::CrashExit);
    }
    if (m_cleanupInProgress && m_removalDone) {
        continueStagingRemoval();
    }
    releaseStagingLock();
    if (m_jobObject) {
        CloseHandle(static_cast<HANDLE>(m_jobObject));
        m_jobObject = nullptr;
    }
}

bool ProcessRunner::isRunning() const {
    return (m_process && m_process->state() != QProcess::NotRunning) ||
           (m_probeProcess && m_probeProcess->state() != QProcess::NotRunning) ||
           m_probeInFlight ||
           !m_pendingValidations.isEmpty() ||
           m_waitingForAsyncValidation ||
           (m_headReply != nullptr) ||
           m_cleanupInProgress ||
           m_phaseTransitionInProgress;
}

qint64 ProcessRunner::processId() const {
    if (m_process && m_process->state() != QProcess::NotRunning) {
        return m_process->processId();
    }
    if (m_probeProcess && m_probeProcess->state() != QProcess::NotRunning) {
        return m_probeProcess->processId();
    }
    return 0;
}

void ProcessRunner::releaseStagingLock() {
    if (m_stagingLockHandle) {
        CloseHandle(static_cast<HANDLE>(m_stagingLockHandle));
        m_stagingLockHandle = nullptr;
    }
}

int ProcessRunner::sweepStaleStagingDirs(const QString &outputDir,
                                         const QString &excludePrefix,
                                         qint64 maxAgeSeconds) {
    if (outputDir.trimmed().isEmpty()) {
        return 0;
    }
    const QString cleanOut = cleanAbsolutePath(outputDir);
    const std::wstring pattern = toWinLongPath(cleanOut) + L"\\*";
    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &ffd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return 0;
    }

    const quint64 nowTicks = currentFileTimeUint64();
    const quint64 ttlTicks = (maxAgeSeconds > 0)
        ? (static_cast<quint64>(maxAgeSeconds) * 10000000ULL)
        : 0ULL;
    int removedCount = 0;

    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) {
            continue;
        }
        const bool isDir = (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const bool isReparse = (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        if (!isDir || isReparse) {
            continue;
        }

        const QString entryName = QString::fromWCharArray(ffd.cFileName);
        if (!isValidStagingDirName(entryName)) {
            continue;
        }
        if (!excludePrefix.isEmpty() &&
            (entryName.compare(excludePrefix, Qt::CaseInsensitive) == 0 ||
             entryName.startsWith(excludePrefix + QLatin1Char('_'), Qt::CaseInsensitive))) {
            continue;
        }

        const QString candDir = cleanOut + QLatin1Char('/') + entryName;
        const QString lockPath = candDir + QLatin1Char('/') + kLockFileName;

        // Mandatory safety invariant: NEVER touch a folder without our regular non-reparse .uml.lock file.
        const DWORD lockAttrs = GetFileAttributesW(toWinLongPath(lockPath).c_str());
        if (lockAttrs == INVALID_FILE_ATTRIBUTES ||
            (lockAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
            (lockAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            continue;
        }

        // Try exclusive lock: fails if another app instance is actively using this staging folder.
        HANDLE hLock = CreateFileW(
            toWinLongPath(lockPath).c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (hLock == INVALID_HANDLE_VALUE) {
            continue;
        }

        quint64 newestWrite = 0;
        FILETIME lockWriteTime = {};
        if (GetFileTime(hLock, nullptr, nullptr, &lockWriteTime)) {
            newestWrite = fileTimeToUint64(lockWriteTime);
        }

        // Also inspect direct non-reparse files inside candDir so recent partial writes refresh activity.
        WIN32_FIND_DATAW subFfd;
        HANDLE hSub = FindFirstFileW((toWinLongPath(candDir) + L"\\*").c_str(), &subFfd);
        if (hSub != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(subFfd.cFileName, L".") == 0 || wcscmp(subFfd.cFileName, L"..") == 0) {
                    continue;
                }
                if ((subFfd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    continue;
                }
                const quint64 ft = fileTimeToUint64(subFfd.ftLastWriteTime);
                if (ft > newestWrite) {
                    newestWrite = ft;
                }
            } while (FindNextFileW(hSub, &subFfd));
            FindClose(hSub);
        }

        CloseHandle(hLock);

        const bool isStale = (newestWrite > 0 && nowTicks >= newestWrite && (nowTicks - newestWrite) >= ttlTicks);
        if (isStale) {
            if (removeStagingDirectorySafe(candDir, cleanOut, true)) {
                ++removedCount;
            }
        }
    } while (FindNextFileW(hFind, &ffd));

    FindClose(hFind);
    return removedCount;
}

void ProcessRunner::emitFinished(bool success, int exitCode) {
    m_cleanupInProgress = false;
    m_isCancelling = false;
    if (m_cancelWatchdog) {
        m_cancelWatchdog->stop();
    }
    emit finished(success, exitCode);
}

void ProcessRunner::emitErrorAndFinish(const QString &message, int exitCode) {
    emit logOutputEmitted(message);
    ParsedProgress errProg;
    errProg.type = ProgressType::Error;
    errProg.isError = true;
    errProg.statusMessage = message;
    emit progressUpdated(errProg);
    emitFinished(false, exitCode);
}

void ProcessRunner::startDownload(const QStringList &args, const QString &outputDir, const QString &jobKey) {
    if (isRunning()) return;

    releaseStagingLock();
    releaseSuspendedHandles(false);
    m_outputDir = outputDir.trimmed().isEmpty() ? QString() : cleanAbsolutePath(outputDir);
    m_stagingDir.clear();
    m_effectiveStagingDir.clear();
    m_doneManifestPath.clear();
    m_archiveFilePath.clear();
    m_doneReadOffset = 0;
    m_promotedCount = 0;
    m_anyMoveFailed = false;
    m_sessionFinalized = false;
    m_isCancelling = false;
    m_cleanupInProgress = false;
    m_forceKeepStaging = false;
    m_removalLockReleased = false;
    m_removalAttempts = 0;
    m_removalDone = nullptr;
    m_lastCancelCleanupOk = true;
    m_keptStagingDir.clear();
    m_jobAttached = false;
    m_startedSuspended = false;
    m_cancelWatchdogStage = 0;
    m_failedMovePaths.clear();
    m_promotedSourceKeys.clear();
    m_createdFiles.clear();

    m_runPhase = RunPhase::PrimaryYtDlp;
    m_phaseTransitionInProgress = false;
    m_originalArgs = args;
    m_targetUrl.clear();
    m_relativeOutputTemplate.clear();
    m_ffmpegLocationArg.clear();
    m_hasCropSection = false;
    m_cropStartSec = -1.0;
    m_cropEndSec = -1.0;
    m_hadValidationFailure = false;
    m_validationFailureMessage.clear();
    m_lastVerificationWarning.clear();
    m_sawGenericExtractor = false;
    m_sawNonGenericExtractor = false;
    m_sawNonDirectProtocol = false;
    m_sawHttpError = false;
    m_sawFfmpegDownloaderFailure = false;
    m_fallbackFullSourcePath.clear();
    m_fallbackTrimmedTargetPath.clear();

    if (m_probeTimeoutTimer) m_probeTimeoutTimer->stop();
    m_pendingValidations.clear();
    m_queuedValidationKeys.clear();
    m_activeProbeItem = PendingValidationItem{};
    m_probeInFlight = false;
    m_inProbeStartCall = false;
    m_probeJobAttached = false;
    m_probeStartedSuspended = false;
    m_currentProbeTimedOut = false;
    m_probePausedRemainingMs = 0;
    m_waitingForAsyncValidation = false;
    m_pendingMainExitCode = 0;
    m_pendingMainExitStatus = QProcess::NormalExit;
    m_observedInputDurationSec = -1.0;

    cancelFallbackHeadRequest();
    m_knownFallbackSourceBytes = -1;
    m_fallbackDiskAbortTriggered = false;
    m_fallbackDiskAbortError.clear();

    m_isPaused = false;
    m_isCancelled = false;
    m_isThumbnailMode = args.contains(QStringLiteral("--skip-download"));
    m_isAudioMode = !m_isThumbnailMode &&
                    (args.contains(QStringLiteral("-x")) || args.contains(QStringLiteral("--audio-format")));
    m_isPlaylist = false;
    m_jsRuntimeHintEmitted = false;
    m_hasJsRuntimeForSession = args.contains(QStringLiteral("--js-runtimes")) || CommandBuilder::hasDetectedJsRuntime();
    m_sawYoutubeSession = false;
    for (int i = 1; i < args.size(); ++i) {
        const QString &arg = args[i];
        if (arg == QStringLiteral("--ffmpeg-location") && i + 1 < args.size()) {
            m_ffmpegLocationArg = args[i + 1];
            ++i;
            continue;
        }
        if (!arg.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) &&
            !arg.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
            continue;
        }
        if (m_targetUrl.isEmpty()) {
            m_targetUrl = arg;
        }
        const QString host = QUrl(arg).host().toLower();
        if (host == QStringLiteral("youtube.com") || host.endsWith(QStringLiteral(".youtube.com")) ||
            host == QStringLiteral("youtu.be") || host.endsWith(QStringLiteral(".youtu.be"))) {
            m_sawYoutubeSession = true;
        }
    }
    m_sawHttp403 = false;
    m_aggregator.reset();
    m_aggregator.setAudioOnly(m_isAudioMode);

    // Extract crop range directly from command arguments
    for (int i = 0; i < args.size(); ++i) {
        if (args[i] == QStringLiteral("--download-sections") && i + 1 < args.size()) {
            m_hasCropSection = true;
            QString spec = args[i + 1];
            static QRegularExpression rxSec(R"(\*(\S+)-(\S+))");
            QRegularExpressionMatch m = rxSec.match(spec);
            if (m.hasMatch()) {
                double start = parseTimeToSecondsHelper(m.captured(1));
                double end = parseTimeToSecondsHelper(m.captured(2));
                m_cropStartSec = start;
                m_cropEndSec = end;
                if (start >= 0 || end > 0) {
                    m_aggregator.setCropRange(start, end);
                }
            }
        }
    }

    m_stdoutBuffer.clear();
    m_stderrBuffer.clear();

    if (args.isEmpty()) {
        m_sessionFinalized = true;
        return;
    }

    // Acquire per-job isolated staging folder inside m_outputDir
    QStringList arguments = args.mid(1);
    if (!m_outputDir.isEmpty()) {
        if (!QDir().mkpath(m_outputDir)) {
            m_sessionFinalized = true;
            emitErrorAndFinish(QStringLiteral("❌  Не удалось создать папку сохранения: %1").arg(QDir::toNativeSeparators(m_outputDir)), 1);
            return;
        }

        static const QRegularExpression rxValidKey(QStringLiteral(R"(^[0-9a-f]{12}$)"));
        const QString jobHash = rxValidKey.match(jobKey).hasMatch()
            ? jobKey
            : deriveJobHashFromArgs(args, m_outputDir);
        const QString basePrefix = QStringLiteral(".uml_") + jobHash;

        // Sweep abandoned staging dirs older than 7 days (never touching active locks or dirs without .uml.lock)
        sweepStaleStagingDirs(m_outputDir, basePrefix, kStaleStagingTtlSeconds);

        // Pass 1: try reusing an existing unlocked staging folder belonging to this exact job (resume after error)
        HANDLE acquiredLock = INVALID_HANDLE_VALUE;
        QString acquiredDir;
        for (int slot = 0; slot < 100; ++slot) {
            const QString candName = (slot == 0) ? basePrefix : QStringLiteral("%1_%2").arg(basePrefix).arg(slot);
            const QString candDir = cleanAbsolutePath(QDir(m_outputDir).filePath(candName));
            const DWORD attrs = GetFileAttributesW(toWinLongPath(candDir).c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES) {
                continue;
            }
            if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                continue;
            }
            const QString lockPath = candDir + QLatin1Char('/') + kLockFileName;
            const DWORD lockAttrs = GetFileAttributesW(toWinLongPath(lockPath).c_str());
            if (lockAttrs == INVALID_FILE_ATTRIBUTES ||
                (lockAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
                (lockAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                continue;
            }
            HANDLE h = CreateFileW(
                toWinLongPath(lockPath).c_str(),
                GENERIC_READ | GENERIC_WRITE,
                0, // exclusive lock across processes
                nullptr, // non-inheritable by yt-dlp/ffmpeg child processes
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                touchHandleMtimeNow(h);
                acquiredLock = h;
                acquiredDir = candDir;
                break;
            }
        }

        // Pass 2: allocate a brand-new staging slot (handles first run and concurrent app instances)
        if (acquiredLock == INVALID_HANDLE_VALUE) {
            for (int slot = 0; slot < 100; ++slot) {
                const QString candName = (slot == 0) ? basePrefix : QStringLiteral("%1_%2").arg(basePrefix).arg(slot);
                const QString candDir = cleanAbsolutePath(QDir(m_outputDir).filePath(candName));
                if (GetFileAttributesW(toWinLongPath(candDir).c_str()) != INVALID_FILE_ATTRIBUTES) {
                    continue;
                }
                if (!CreateDirectoryW(toWinLongPath(candDir).c_str(), nullptr)) {
                    const DWORD err = GetLastError();
                    if (err == ERROR_ALREADY_EXISTS) {
                        continue; // Lost race with another instance; try next slot
                    }
                    break; // Unwritable outputDir or OS error
                }
                const QString lockPath = candDir + QLatin1Char('/') + kLockFileName;
                HANDLE h = CreateFileW(
                    toWinLongPath(lockPath).c_str(),
                    GENERIC_READ | GENERIC_WRITE,
                    0,
                    nullptr,
                    CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL,
                    nullptr);
                if (h != INVALID_HANDLE_VALUE) {
                    acquiredLock = h;
                    acquiredDir = candDir;
                    break;
                }
                RemoveDirectoryW(toWinLongPath(candDir).c_str());
            }
        }

        if (acquiredLock == INVALID_HANDLE_VALUE || acquiredDir.isEmpty()) {
            m_sessionFinalized = true;
            emitErrorAndFinish(QStringLiteral("❌  Не удалось создать временную папку загрузки в: %1").arg(QDir::toNativeSeparators(m_outputDir)), 1);
            return;
        }

        m_stagingDir = acquiredDir;
        m_stagingLockHandle = acquiredLock;
        m_effectiveStagingDir = resolveShortPathIfLong(m_stagingDir);
        m_doneManifestPath = m_stagingDir + QLatin1Char('/') + kDoneFileName;
        m_archiveFilePath = m_stagingDir + QLatin1Char('/') + kArchiveFileName;

        // Guard MAX_PATH ceiling for non-longPathAware ffmpeg.exe when 8.3 short paths are unavailable
        if (m_effectiveStagingDir.length() > 235) {
            releaseStagingLock();
            if (!hasResumableStagingPayload(m_stagingDir, m_archiveFilePath)) {
                removeStagingDirectorySafe(m_stagingDir, m_outputDir, true);
            }
            m_sessionFinalized = true;
            emitErrorAndFinish(
                QStringLiteral("❌  Слишком длинный путь к папке сохранения (ограничение Windows MAX_PATH) — выберите папку ближе к корню диска"),
                1);
            return;
        }

        // Handle any leftover .uml.done from an earlier run in this reused staging folder:
        // promote any previously unmoved finished files; otherwise clear stale manifest lines.
        promotePendingDoneEntries();

        // Rewrite -o into a relative template under -P <effectiveStagingDir> so yt-dlp places all
        // outputs, thumbnails, intermediates, and postprocessor temps strictly inside staging.
        const int oIdx = arguments.indexOf(QStringLiteral("-o"));
        if (oIdx >= 0 && oIdx + 1 < arguments.size()) {
            const QString rawOut = QDir::cleanPath(QDir::fromNativeSeparators(arguments[oIdx + 1]));
            const QString outPrefix = m_outputDir.endsWith('/') ? m_outputDir : (m_outputDir + '/');
            if (rawOut.startsWith(outPrefix, Qt::CaseInsensitive)) {
                arguments[oIdx + 1] = QDir::toNativeSeparators(rawOut.mid(outPrefix.length()));
            }
            m_relativeOutputTemplate = arguments[oIdx + 1];
        }

        const QString effDonePath = QDir::toNativeSeparators(QDir(m_effectiveStagingDir).filePath(kDoneFileName));
        const QString effArchivePath = QDir::toNativeSeparators(QDir(m_effectiveStagingDir).filePath(kArchiveFileName));
        const QString printSpec = m_isThumbnailMode
            ? QStringLiteral("after_video:%(extractor)s %(id)s\t%(thumbnails.:.filepath)j")
            : (m_hasCropSection
                   ? QStringLiteral("after_move:%(duration)s\t%(filepath)s")
                   : QStringLiteral("after_move:filepath"));

        const QStringList injected = {
            QStringLiteral("-P"), m_effectiveStagingDir,
            QStringLiteral("--print-to-file"), printSpec, effDonePath,
            QStringLiteral("--download-archive"), effArchivePath
        };

        int insertPos = arguments.size();
        if (oIdx >= 0) {
            insertPos = oIdx;
        } else if (!arguments.isEmpty() &&
                   (arguments.last().startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) ||
                    arguments.last().startsWith(QStringLiteral("https://"), Qt::CaseInsensitive))) {
            insertPos = arguments.size() - 1;
        }

        for (int i = 0; i < injected.size(); ++i) {
            arguments.insert(insertPos + i, injected[i]);
        }

        m_process->setWorkingDirectory(m_effectiveStagingDir);
    }

    if (m_jobObject) {
        CloseHandle((HANDLE)m_jobObject);
        m_jobObject = nullptr;
    }

    HANDLE hJob = CreateJobObjectW(NULL, NULL);
    if (hJob) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = { 0 };
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        m_jobObject = hJob;
    }

    QString program = args.first();

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("PYTHONIOENCODING", "utf-8");
    env.insert("PYTHONUTF8", "1");
    m_process->setProcessEnvironment(env);

    startSubprocessInJob(program, arguments);

    if (m_process->state() == QProcess::NotRunning && !m_sessionFinalized) {
        // Process failed to start (e.g. missing yt-dlp.exe): release lock and remove empty staging dir
        releaseStagingLock();
        if (!m_stagingDir.isEmpty() && !hasResumableStagingPayload(m_stagingDir, m_archiveFilePath)) {
            removeStagingDirectorySafe(m_stagingDir, m_outputDir, true);
        }
        m_sessionFinalized = true;
    }
}

bool ProcessRunner::startSubprocessInJob(const QString &program, const QStringList &arguments) {
    m_jobAttached = false;
    m_stdoutBuffer.clear();
    m_stderrBuffer.clear();

    initNtApis();
    m_startedSuspended = (g_NtResumeProcess != nullptr) && (m_jobObject != nullptr);
    if (m_startedSuspended) {
        m_process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) {
            a->flags |= CREATE_SUSPENDED;
        });
    } else {
        m_process->setCreateProcessArgumentsModifier({});
    }

    DWORD prevErrMode = 0;
    const BOOL savedErrMode = SetThreadErrorMode(SEM_FAILCRITICALERRORS, &prevErrMode);
    m_process->start(program, arguments);
    if (savedErrMode) {
        SetThreadErrorMode(prevErrMode, nullptr);
    }
    if (m_process->state() != QProcess::NotRunning) {
        attachToJobAndResume();
    }

    // Immediately close stdin so non-interactive subprocesses (ffmpeg) never wait for stdin
    m_process->closeWriteChannel();

    if (m_process->state() != QProcess::NotRunning && !m_jobAttached) {
        QTimer::singleShot(0, this, [this]() {
            attachToJobAndResume();
            if (!m_jobAttached && m_process->state() != QProcess::NotRunning && m_startedSuspended) {
                emit logOutputEmitted(QStringLiteral("❌  Не удалось запустить процесс загрузки (не возобновлён после создания)"));
                m_process->kill();
            }
        });
    }

    return m_process->state() != QProcess::NotRunning;
}

QString ProcessRunner::resolveFfToolExecutable(const QString &exeName) const {
    if (!m_ffmpegLocationArg.trimmed().isEmpty()) {
        const QFileInfo locInfo(QDir::fromNativeSeparators(m_ffmpegLocationArg.trimmed()));
        if (locInfo.isDir()) {
            const QString cand = QDir(locInfo.absoluteFilePath()).filePath(exeName);
            if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
                return QDir::toNativeSeparators(cand);
            }
        } else if (locInfo.isFile()) {
            const QString cand = QDir(locInfo.absolutePath()).filePath(exeName);
            if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
                return QDir::toNativeSeparators(cand);
            }
        }
    }

    const QString cmdFfDir = CommandBuilder::findFfmpegDir();
    if (!cmdFfDir.isEmpty()) {
        const QString cand = QDir(cmdFfDir).filePath(exeName);
        if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
            return QDir::toNativeSeparators(cand);
        }
    }

    const QString baseName = QFileInfo(exeName).completeBaseName();
    const QString onPath = QStandardPaths::findExecutable(baseName);
    if (!onPath.isEmpty()) {
        return QDir::toNativeSeparators(onPath);
    }
    return QString();
}

int ProcessRunner::effectiveFfprobeTimeoutMs() const {
    const QVariant prop = property("ffprobeTimeoutMs");
    if (prop.isValid()) {
        bool ok = false;
        const int propMs = prop.toInt(&ok);
        if (ok && propMs > 0) {
            return qBound(100, propMs, 60000);
        }
    }
    return kDefaultFfprobeTimeoutMs;
}

ProcessRunner::ValidationOutcome ProcessRunner::validateThumbnailFile(const QString &stagedFile,
                                                                      QString *outReason) const {
    const QFileInfo fi(stagedFile);
    if (!fi.exists() || !fi.isFile() || fi.size() <= 0) {
        if (outReason) {
            *outReason = QStringLiteral("готовый файл превью отсутствует или пуст (0 байт)");
        }
        return ValidationOutcome::ProvenInvalid;
    }

    QFile f(stagedFile);
    if (!f.open(QIODevice::ReadOnly)) {
        if (outReason) {
            *outReason = QStringLiteral("не удалось открыть файл превью для проверки — файл сохранён без проверки");
        }
        return ValidationOutcome::CannotVerify;
    }
    const QByteArray hdr = f.read(64);
    f.close();

    const qint64 fileSize = fi.size();
    QByteArray headerFormat;
    bool headerProvenCorrupt = false;

    if (hdr.size() >= 3 &&
        static_cast<unsigned char>(hdr[0]) == 0xFF &&
        static_cast<unsigned char>(hdr[1]) == 0xD8 &&
        static_cast<unsigned char>(hdr[2]) == 0xFF) {
        headerFormat = QByteArrayLiteral("jpeg");
    } else if (hdr.size() >= 8 && hdr.startsWith(QByteArrayLiteral("\x89PNG\r\n\x1A\n"))) {
        headerFormat = QByteArrayLiteral("png");
    } else if (hdr.size() >= 6 &&
               (hdr.startsWith(QByteArrayLiteral("GIF87a")) || hdr.startsWith(QByteArrayLiteral("GIF89a")))) {
        headerFormat = QByteArrayLiteral("gif");
    } else if (hdr.size() >= 2 && hdr.startsWith(QByteArrayLiteral("BM"))) {
        headerFormat = QByteArrayLiteral("bmp");
    } else if (hdr.size() >= 12 &&
               hdr.mid(0, 4) == QByteArrayLiteral("RIFF") &&
               hdr.mid(8, 4) == QByteArrayLiteral("WEBP")) {
        const std::uint32_t riffPayload =
            static_cast<std::uint32_t>(static_cast<unsigned char>(hdr[4])) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(hdr[5])) << 8) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(hdr[6])) << 16) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(hdr[7])) << 24);
        const QByteArray chunkTag = (hdr.size() >= 16) ? hdr.mid(12, 4) : QByteArray();
        const bool validVp8Chunk = (chunkTag == QByteArrayLiteral("VP8 ") ||
                                    chunkTag == QByteArrayLiteral("VP8L") ||
                                    chunkTag == QByteArrayLiteral("VP8X"));
        if (fileSize < 20 || riffPayload < 12 ||
            static_cast<qint64>(riffPayload) + 8 > fileSize || !validVp8Chunk) {
            headerProvenCorrupt = true;
        } else {
            headerFormat = QByteArrayLiteral("webp");
        }
    } else if (hdr.size() >= 12 && hdr.mid(4, 4) == QByteArrayLiteral("ftyp")) {
        const QByteArray brand = hdr.mid(8, 4).toLower();
        if (brand == QByteArrayLiteral("avif") || brand == QByteArrayLiteral("avis")) {
            headerFormat = QByteArrayLiteral("avif");
        } else if (brand == QByteArrayLiteral("heic") || brand == QByteArrayLiteral("heix") ||
                   brand == QByteArrayLiteral("mif1")) {
            headerFormat = QByteArrayLiteral("heic");
        }
    } else if (hdr.size() >= 4 &&
               (hdr.startsWith(QByteArray("\x49\x49\x2A\x00", 4)) ||
                hdr.startsWith(QByteArray("\x4D\x4D\x00\x2A", 4)))) {
        headerFormat = QByteArrayLiteral("tiff");
    } else if (hdr.size() >= 4 && hdr.startsWith(QByteArray("\x00\x00\x01\x00", 4))) {
        headerFormat = QByteArrayLiteral("ico");
    }

    if (headerProvenCorrupt) {
        if (outReason) {
            *outReason = QStringLiteral("скачанный файл превью повреждён (нарушена структура контейнера)");
        }
        return ValidationOutcome::ProvenInvalid;
    }

    QSet<QByteArray> supported;
    for (const QByteArray &fmt : QImageReader::supportedImageFormats()) {
        const QByteArray low = fmt.toLower();
        supported.insert(low);
        if (low == QByteArrayLiteral("jpg") || low == QByteArrayLiteral("jpeg")) {
            supported.insert(QByteArrayLiteral("jpg"));
            supported.insert(QByteArrayLiteral("jpeg"));
        }
        if (low == QByteArrayLiteral("tif") || low == QByteArrayLiteral("tiff")) {
            supported.insert(QByteArrayLiteral("tif"));
            supported.insert(QByteArrayLiteral("tiff"));
        }
    }

    QImageReader reader(stagedFile);
    reader.setDecideFormatFromContent(true);
    const QImage img = reader.read();
    if (!img.isNull() && img.width() > 0 && img.height() > 0) {
        return ValidationOutcome::Valid;
    }

    if (!headerFormat.isEmpty() && !supported.contains(headerFormat)) {
        if (outReason) {
            *outReason = QStringLiteral("плагин формата «%1» не загружен — превью сохранено без проверки декодирования")
                             .arg(QString::fromLatin1(headerFormat));
        }
        return ValidationOutcome::CannotVerify;
    }

    const QByteArray extLower = fi.suffix().trimmed().toLower().toLatin1();
    static const QSet<QByteArray> kMagicRequiredExts = {
        QByteArrayLiteral("jpg"), QByteArrayLiteral("jpeg"), QByteArrayLiteral("jfif"),
        QByteArrayLiteral("png"), QByteArrayLiteral("webp"), QByteArrayLiteral("gif"),
        QByteArrayLiteral("bmp"), QByteArrayLiteral("ico"), QByteArrayLiteral("tif"),
        QByteArrayLiteral("tiff"), QByteArrayLiteral("avif"), QByteArrayLiteral("heic")
    };
    if (headerFormat.isEmpty() && !extLower.isEmpty() &&
        !kMagicRequiredExts.contains(extLower) && !supported.contains(extLower)) {
        const QByteArray trimmedHdr = hdr.trimmed().toLower();
        if (!trimmedHdr.startsWith("<!doctype") && !trimmedHdr.startsWith("<html")) {
            if (outReason) {
                *outReason = QStringLiteral("плагин формата «%1» не загружен — превью сохранено без проверки")
                                 .arg(QString::fromLatin1(extLower));
            }
            return ValidationOutcome::CannotVerify;
        }
    }

    if (outReason) {
        *outReason = QStringLiteral("скачанный файл превью повреждён или не является изображением");
    }
    return ValidationOutcome::ProvenInvalid;
}

ProcessRunner::ValidationOutcome ProcessRunner::evaluateFfprobeOutput(
    int exitCode,
    QProcess::ExitStatus exitStatus,
    const QByteArray &stdoutBytes,
    const QByteArray &stderrBytes,
    double sourceDurationSec,
    QString *outReason) const
{
    if (exitStatus != QProcess::NormalExit) {
        if (outReason) {
            *outReason = QStringLiteral("сбой процесса ffprobe — обрезанный файл сохранён без проверки");
        }
        return ValidationOutcome::CannotVerify;
    }

    QJsonParseError jsonErr;
    const QJsonDocument doc = QJsonDocument::fromJson(stdoutBytes, &jsonErr);
    const QString errText = decodeProcessOutput(stderrBytes);

    if (exitCode != 0) {
        // Inspect only ffprobe diagnostic clauses (excluding user file paths/names).
        QStringList diagLines;
        for (const QString &rawErrLine : errText.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            const QString line = rawErrLine.trimmed();
            if (line.isEmpty()) continue;
            if (line.startsWith(QLatin1Char('['))) {
                const int closeBracket = line.indexOf(QLatin1Char(']'));
                diagLines.append((closeBracket >= 0) ? line.mid(closeBracket + 1).trimmed() : line);
            } else {
                const int colonIdx = line.lastIndexOf(QStringLiteral(": "));
                diagLines.append((colonIdx >= 0) ? line.mid(colonIdx + 2).trimmed() : line);
            }
        }
        const QString diagText = diagLines.join(QLatin1Char('\n'));

        const bool accessOrLockError =
            diagText.contains(QStringLiteral("Permission denied"), Qt::CaseInsensitive) ||
            diagText.contains(QStringLiteral("Access is denied"), Qt::CaseInsensitive) ||
            diagText.contains(QStringLiteral("being used by another process"), Qt::CaseInsensitive) ||
            diagText.contains(QStringLiteral("Resource temporarily unavailable"), Qt::CaseInsensitive) ||
            diagText.contains(QStringLiteral("Input/output error"), Qt::CaseInsensitive) ||
            diagText.contains(QStringLiteral("I/O error"), Qt::CaseInsensitive) ||
            diagText.contains(QStringLiteral("No such file"), Qt::CaseInsensitive) ||
            diagText.contains(QStringLiteral("Invalid argument"), Qt::CaseInsensitive);
        if (accessOrLockError) {
            if (outReason) {
                *outReason = QStringLiteral("не удалось прочитать готовый файл через ffprobe (файл занят или нет доступа) — файл сохранён без проверки");
            }
            return ValidationOutcome::CannotVerify;
        }

        const bool provenCorruptContainer =
            diagText.contains(QStringLiteral("Invalid data found when processing input"), Qt::CaseInsensitive) ||
            diagText.contains(QStringLiteral("moov atom not found"), Qt::CaseInsensitive) ||
            diagText.contains(QStringLiteral("EBML header parsing failed"), Qt::CaseInsensitive) ||
            diagText.contains(QStringLiteral("misdetection possible"), Qt::CaseInsensitive);
        if (provenCorruptContainer) {
            if (outReason) {
                *outReason = QStringLiteral("обрезанный файл повреждён (ffprobe не смог прочитать контейнер)");
            }
            return ValidationOutcome::ProvenInvalid;
        }
        if (outReason) {
            *outReason = QStringLiteral("ffprobe завершился с кодом %1 — обрезанный файл сохранён без проверки")
                             .arg(exitCode);
        }
        return ValidationOutcome::CannotVerify;
    }

    if (jsonErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (outReason) {
            *outReason = QStringLiteral("ffprobe вернул некорректный отчёт — обрезанный файл сохранён без проверки");
        }
        return ValidationOutcome::CannotVerify;
    }

    const QJsonObject root = doc.object();
    if (!root.contains(QStringLiteral("streams")) && !root.contains(QStringLiteral("format"))) {
        if (outReason) {
            *outReason = QStringLiteral("отчёт ffprobe не содержит метаданных — обрезанный файл сохранён без проверки");
        }
        return ValidationOutcome::CannotVerify;
    }

    const QJsonArray streams = root.value(QStringLiteral("streams")).toArray();
    int realVideoStreams = 0;
    int realAudioStreams = 0;
    bool hasStreamDuration = false;
    double maxStreamDuration = -1.0;

    for (const QJsonValue &sv : streams) {
        if (!sv.isObject()) continue;
        const QJsonObject so = sv.toObject();
        const int attachedPic = so.value(QStringLiteral("disposition")).toObject()
                                    .value(QStringLiteral("attached_pic")).toInt(0);
        if (attachedPic != 0) {
            continue;
        }
        const QString codecType = so.value(QStringLiteral("codec_type")).toString();
        if (codecType == QStringLiteral("video")) {
            ++realVideoStreams;
        } else if (codecType == QStringLiteral("audio")) {
            ++realAudioStreams;
        } else {
            continue;
        }
        if (so.contains(QStringLiteral("duration"))) {
            bool sDurOk = false;
            const double sDur = so.value(QStringLiteral("duration")).toString().toDouble(&sDurOk);
            if (sDurOk && std::isfinite(sDur) && sDur >= 0.0) {
                hasStreamDuration = true;
                if (sDur > maxStreamDuration) {
                    maxStreamDuration = sDur;
                }
            }
        }
    }

    if (!m_isAudioMode && realVideoStreams < 1) {
        if (outReason) {
            *outReason = QStringLiteral("в обрезанном файле отсутствует видеопоток (выбранный интервал может выходить за пределы длительности видео)");
        }
        return ValidationOutcome::ProvenInvalid;
    }
    if (m_isAudioMode && realAudioStreams < 1) {
        if (outReason) {
            *outReason = QStringLiteral("в обрезанном файле отсутствует аудиопоток (выбранный интервал может выходить за пределы длительности)");
        }
        return ValidationOutcome::ProvenInvalid;
    }

    bool hasFormatDuration = false;
    double fmtDur = -1.0;
    const QJsonObject fmtObj = root.value(QStringLiteral("format")).toObject();
    if (fmtObj.contains(QStringLiteral("duration"))) {
        bool fmtDurOk = false;
        const double parsedFmtDur = fmtObj.value(QStringLiteral("duration")).toString().toDouble(&fmtDurOk);
        if (fmtDurOk && std::isfinite(parsedFmtDur) && parsedFmtDur >= 0.0) {
            hasFormatDuration = true;
            fmtDur = parsedFmtDur;
        }
    }

    bool hasKnownDuration = false;
    double duration = -1.0;
    if (hasFormatDuration && fmtDur > 0.0) {
        hasKnownDuration = true;
        duration = fmtDur;
    } else if (hasStreamDuration && maxStreamDuration > 0.0) {
        hasKnownDuration = true;
        duration = maxStreamDuration;
    } else if (hasFormatDuration || hasStreamDuration) {
        hasKnownDuration = true;
        duration = 0.0;
    }

    if (!hasKnownDuration) {
        if (outReason) {
            *outReason = QStringLiteral("длительность готового файла не определена в метаданных — файл сохранён");
        }
        return ValidationOutcome::CannotVerify;
    }

    if (duration <= 0.05) {
        if (outReason) {
            *outReason = QStringLiteral("обрезанный файл имеет нулевую длительность (интервал вне длительности источника)");
        }
        return ValidationOutcome::ProvenInvalid;
    }

    const double startSec = (m_cropStartSec > 0.0 && std::isfinite(m_cropStartSec)) ? m_cropStartSec : 0.0;
    const bool hasFiniteEnd = (m_cropEndSec > 0.0 && std::isfinite(m_cropEndSec));
    const bool hasSourceDuration = (sourceDurationSec > 0.0 && std::isfinite(sourceDurationSec));

    if (hasSourceDuration) {
        if (startSec >= sourceDurationSec) {
            if (outReason) {
                *outReason = QStringLiteral("начало обрезки (%1 с) превышает заявленную длительность источника (%2 с), фактическая длительность %3 с — файл сохранён")
                                 .arg(startSec, 0, 'f', 1)
                                 .arg(sourceDurationSec, 0, 'f', 1)
                                 .arg(duration, 0, 'f', 1);
            }
            return ValidationOutcome::CannotVerify;
        }
        const double effectiveEndSec = hasFiniteEnd ? std::min(m_cropEndSec, sourceDurationSec) : sourceDurationSec;
        const double expectedSec = effectiveEndSec - startSec;
        if (expectedSec > 0.0) {
            const double maxShortfall = std::max(1.5, expectedSec * 0.05);
            const double minAllowedSec = std::max(0.05, std::max(expectedSec * 0.5, expectedSec - maxShortfall));
            const double maxAllowedSec = expectedSec + 2.5;
            if (duration < minAllowedSec) {
                if (outReason) {
                    *outReason = QStringLiteral("длительность файла (%1 с) меньше ожидаемой (%2 с) — файл сохранён")
                                     .arg(duration, 0, 'f', 1)
                                     .arg(expectedSec, 0, 'f', 1);
                }
                return ValidationOutcome::CannotVerify;
            }
            if (duration > maxAllowedSec) {
                if (outReason) {
                    *outReason = QStringLiteral("длительность файла (%1 с) превышает ожидаемую (%2 с) — файл сохранён")
                                     .arg(duration, 0, 'f', 1)
                                     .arg(expectedSec, 0, 'f', 1);
                }
                return ValidationOutcome::CannotVerify;
            }
        }
    } else if (hasFiniteEnd) {
        const double requestedSec = m_cropEndSec - startSec;
        if (requestedSec > 0.0) {
            if (duration > requestedSec + 2.5) {
                if (outReason) {
                    *outReason = QStringLiteral("длительность файла (%1 с) превышает ожидаемую (%2 с) — файл сохранён")
                                     .arg(duration, 0, 'f', 1)
                                     .arg(requestedSec, 0, 'f', 1);
                }
                return ValidationOutcome::CannotVerify;
            }
            const double maxShortfall = std::max(1.5, requestedSec * 0.05);
            const double minAllowedSec = std::max(0.05, std::max(requestedSec * 0.5, requestedSec - maxShortfall));
            if (duration < minAllowedSec) {
                if (outReason) {
                    *outReason = QStringLiteral(
                        "длительность фрагмента (%1 с) меньше запрошенной (%2 с), а длительность источника неизвестна — файл сохранён")
                        .arg(duration, 0, 'f', 1)
                        .arg(requestedSec, 0, 'f', 1);
                }
                return ValidationOutcome::CannotVerify;
            }
        }
    } else {
        if (outReason) {
            *outReason = QStringLiteral("длительность источника неизвестна — обрезанный файл сохранён без проверки нижней границы");
        }
        return ValidationOutcome::CannotVerify;
    }

    return ValidationOutcome::Valid;
}

void ProcessRunner::applyValidationOutcome(const PendingValidationItem &item,
                                           ValidationOutcome outcome,
                                           const QString &reason) {
    const QString srcKey = pathKey(item.stagedFile);
    if (m_promotedSourceKeys.contains(srcKey)) {
        return;
    }

    if (outcome == ValidationOutcome::ProvenInvalid) {
        deleteFileWithRetryWin32(item.stagedFile, 2);
        m_hadValidationFailure = true;
        m_validationFailureMessage = QStringLiteral("❌  Ошибка проверки готового файла: %1").arg(reason);
        emit logOutputEmitted(m_validationFailureMessage);
        return;
    }

    if (outcome == ValidationOutcome::CannotVerify) {
        const QString warnMsg = QStringLiteral("⚠  Не удалось полностью проверить готовый файл: %1").arg(reason);
        m_lastVerificationWarning = warnMsg;
        emit logOutputEmitted(warnMsg);
        ParsedProgress warnProg;
        warnProg.type = ProgressType::Warning;
        warnProg.statusMessage = warnMsg;
        emit progressUpdated(warnProg);
    }

    QString movedTo;
    if (moveStagedFileNoOverwrite(item.stagedFile, m_outputDir, &movedTo)) {
        m_promotedSourceKeys.insert(srcKey);
        ++m_promotedCount;
        if (m_isThumbnailMode && !item.archiveKey.isEmpty()) {
            appendUtf8LineWin32(m_archiveFilePath, item.archiveKey);
        }
    } else {
        m_anyMoveFailed = true;
        if (!m_failedMovePaths.contains(item.stagedFile, Qt::CaseInsensitive)) {
            m_failedMovePaths.append(item.stagedFile);
        }
    }
}

void ProcessRunner::enqueueOrValidateStagedFile(const PendingValidationItem &item) {
    const QString srcKey = pathKey(item.stagedFile);
    if (m_promotedSourceKeys.contains(srcKey)) {
        return;
    }

    const QFileInfo fi(item.stagedFile);
    if (!fi.exists() || !fi.isFile() || fi.size() <= 0) {
        applyValidationOutcome(item, ValidationOutcome::ProvenInvalid,
                               QStringLiteral("готовый файл отсутствует или пуст (0 байт)"));
        return;
    }

    if (m_isThumbnailMode) {
        QString reason;
        const ValidationOutcome out = validateThumbnailFile(item.stagedFile, &reason);
        applyValidationOutcome(item, out, reason);
        return;
    }

    if (!m_hasCropSection) {
        applyValidationOutcome(item, ValidationOutcome::Valid, QString());
        return;
    }

    if (m_queuedValidationKeys.contains(srcKey)) {
        return;
    }
    m_queuedValidationKeys.insert(srcKey);
    m_pendingValidations.append(item);
    startNextAsyncValidation();
}

void ProcessRunner::startNextAsyncValidation() {
    if (m_probeInFlight || m_isCancelled || m_isCancelling || m_destroying || m_sessionFinalized) {
        return;
    }

    while (!m_pendingValidations.isEmpty()) {
        PendingValidationItem next = m_pendingValidations.takeFirst();
        if (next.sourceDurationSec <= 0.0 && m_observedInputDurationSec > 0.0) {
            next.sourceDurationSec = m_observedInputDurationSec;
        }

        const QFileInfo fi(next.stagedFile);
        if (!fi.exists() || !fi.isFile() || fi.size() <= 0) {
            applyValidationOutcome(next, ValidationOutcome::ProvenInvalid,
                                   QStringLiteral("готовый файл отсутствует или пуст (0 байт)"));
            continue;
        }

        const QString ffprobeExe = resolveFfToolExecutable(QStringLiteral("ffprobe.exe"));
        if (ffprobeExe.isEmpty()) {
            applyValidationOutcome(next, ValidationOutcome::CannotVerify,
                                   QStringLiteral("не найден ffprobe.exe — обрезанный файл сохранён без проверки"));
            continue;
        }

        m_activeProbeItem = next;
        m_probeInFlight = true;
        m_inProbeStartCall = true;
        m_probeJobAttached = false;
        m_currentProbeTimedOut = false;
        m_probePausedRemainingMs = 0;

        initNtApis();
        m_probeStartedSuspended = (g_NtResumeProcess != nullptr) && (m_jobObject != nullptr);
        if (m_probeStartedSuspended) {
            m_probeProcess->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) {
                a->flags |= CREATE_SUSPENDED;
            });
        } else {
            m_probeProcess->setCreateProcessArgumentsModifier({});
        }

        DWORD prevErrMode = 0;
        const BOOL savedErrMode = SetThreadErrorMode(SEM_FAILCRITICALERRORS, &prevErrMode);
        m_probeProcess->start(ffprobeExe, {
            QStringLiteral("-v"), QStringLiteral("error"),
            QStringLiteral("-print_format"), QStringLiteral("json"),
            QStringLiteral("-show_format"),
            QStringLiteral("-show_streams"),
            QDir::toNativeSeparators(next.stagedFile)
        });
        if (savedErrMode) {
            SetThreadErrorMode(prevErrMode, nullptr);
        }
        m_inProbeStartCall = false;

        if (m_probeProcess->state() == QProcess::NotRunning) {
            m_probeInFlight = false;
            if (m_probeTimeoutTimer) m_probeTimeoutTimer->stop();
            applyValidationOutcome(next, ValidationOutcome::CannotVerify,
                                   QStringLiteral("не удалось запустить ffprobe.exe — обрезанный файл сохранён без проверки"));
            continue;
        }

        attachProbeToJobAndResume();
        m_probeProcess->closeWriteChannel();

        if (!m_probeJobAttached && m_probeProcess->state() != QProcess::NotRunning) {
            QTimer::singleShot(0, this, [this]() {
                attachProbeToJobAndResume();
                if (!m_probeJobAttached && m_probeProcess->state() != QProcess::NotRunning && m_probeStartedSuspended) {
                    m_probeProcess->kill();
                }
            });
        }

        const int timeoutMs = effectiveFfprobeTimeoutMs();
        if (m_isPaused) {
            // Suspend newly launched probe if session is currently paused
            suspendProcessTree();
            m_probePausedRemainingMs = timeoutMs;
        } else {
            m_probeTimeoutTimer->start(timeoutMs);
        }
        return;
    }

    if (m_waitingForAsyncValidation && !m_sessionFinalized && !m_isCancelled) {
        m_waitingForAsyncValidation = false;
        finalizeSession(m_pendingMainExitCode, m_pendingMainExitStatus);
    }
}

void ProcessRunner::onProbeProcessStarted() {
    attachProbeToJobAndResume();
}

void ProcessRunner::attachProbeToJobAndResume() {
    if (m_probeJobAttached || !m_probeProcess) return;
    const qint64 pid64 = m_probeProcess->processId();
    if (pid64 <= 0) return;
    m_probeJobAttached = true;

    HANDLE hProcess = OpenProcess(
        PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_SUSPEND_RESUME | PROCESS_QUERY_LIMITED_INFORMATION,
        FALSE,
        static_cast<DWORD>(pid64));
    if (hProcess) {
        if (m_jobObject) {
            AssignProcessToJobObject(static_cast<HANDLE>(m_jobObject), hProcess);
        }
        if (m_probeStartedSuspended && g_NtResumeProcess) {
            g_NtResumeProcess(hProcess);
        }
        CloseHandle(hProcess);
    } else if (m_probeStartedSuspended) {
        m_probeProcess->kill();
    }
}

void ProcessRunner::onProbeTimeout() {
    if (!m_probeInFlight || !m_probeProcess) return;
    m_currentProbeTimedOut = true;
    const qint64 probePid = m_probeProcess->processId();
    if (probePid > 0) {
        killProcessTree(static_cast<unsigned long>(probePid));
    }
    if (m_probeProcess->state() != QProcess::NotRunning) {
        m_probeProcess->kill();
        return;
    }
    // Process already exited without emitting finished (e.g. failed during Starting)
    const PendingValidationItem item = m_activeProbeItem;
    m_probeInFlight = false;
    m_currentProbeTimedOut = false;
    if (!m_sessionFinalized && !m_isCancelled) {
        applyValidationOutcome(item, ValidationOutcome::CannotVerify,
                               QStringLiteral("превышено время ожидания ffprobe — обрезанный файл сохранён без проверки"));
        startNextAsyncValidation();
    }
}

void ProcessRunner::onProbeProcessErrorOccurred(QProcess::ProcessError error) {
    Q_UNUSED(error);
    if (m_inProbeStartCall || !m_probeInFlight) {
        return;
    }
    // If m_probeProcess is still Running/Starting, onProbeProcessFinished will fire and handle it.
    if (m_probeProcess && m_probeProcess->state() != QProcess::NotRunning) {
        return;
    }
    if (m_probeTimeoutTimer) m_probeTimeoutTimer->stop();
    const PendingValidationItem failedItem = m_activeProbeItem;
    m_probeInFlight = false;
    QTimer::singleShot(0, this, [this, failedItem]() {
        if (m_sessionFinalized || m_isCancelled) {
            if (m_isCancelled && !m_sessionFinalized &&
                (!m_process || m_process->state() == QProcess::NotRunning) &&
                (!m_probeProcess || m_probeProcess->state() == QProcess::NotRunning)) {
                finalizeSession(-1, QProcess::CrashExit);
            }
            return;
        }
        applyValidationOutcome(failedItem, ValidationOutcome::CannotVerify,
                               QStringLiteral("не удалось запустить ffprobe.exe — обрезанный файл сохранён без проверки"));
        startNextAsyncValidation();
    });
}

void ProcessRunner::onProbeProcessFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    if (m_probeTimeoutTimer) m_probeTimeoutTimer->stop();

    if (m_isCancelled) {
        m_probeInFlight = false;
        if (!m_sessionFinalized && (!m_process || m_process->state() == QProcess::NotRunning)) {
            finalizeSession(-1, QProcess::CrashExit);
        }
        return;
    }

    if (!m_probeInFlight || m_sessionFinalized) {
        m_probeInFlight = false;
        return;
    }

    const PendingValidationItem item = m_activeProbeItem;
    const bool timedOut = m_currentProbeTimedOut;
    m_probeInFlight = false;
    m_currentProbeTimedOut = false;

    const QByteArray outBytes = m_probeProcess->readAllStandardOutput();
    const QByteArray errBytes = m_probeProcess->readAllStandardError();

    if (timedOut) {
        applyValidationOutcome(item, ValidationOutcome::CannotVerify,
                               QStringLiteral("превышено время ожидания ffprobe — обрезанный файл сохранён без проверки"));
    } else {
        QString reason;
        const double srcDur = (item.sourceDurationSec > 0.0) ? item.sourceDurationSec : m_observedInputDurationSec;
        const ValidationOutcome outcome = evaluateFfprobeOutput(exitCode, exitStatus, outBytes, errBytes, srcDur, &reason);
        applyValidationOutcome(item, outcome, reason);
    }

    startNextAsyncValidation();
}

void ProcessRunner::onProcessStarted() {
    attachToJobAndResume();
}

void ProcessRunner::attachToJobAndResume() {
    if (m_jobAttached) return;
    const qint64 pid64 = m_process ? m_process->processId() : 0;
    if (pid64 <= 0) return;
    m_jobAttached = true;

    HANDLE hProcess = OpenProcess(
        PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_SUSPEND_RESUME | PROCESS_QUERY_LIMITED_INFORMATION,
        FALSE,
        static_cast<DWORD>(pid64));
    if (hProcess) {
        if (m_jobObject) {
            if (!AssignProcessToJobObject(static_cast<HANDLE>(m_jobObject), hProcess)) {
                emit logOutputEmitted(QStringLiteral("⚠  Не удалось привязать процесс загрузки к Job Object"));
            }
        }
        if (m_startedSuspended && g_NtResumeProcess) {
            g_NtResumeProcess(hProcess);
        }
        CloseHandle(hProcess);
    } else if (m_startedSuspended) {
        emit logOutputEmitted(QStringLiteral("❌  Не удалось запустить процесс загрузки (не удалось открыть процесс)"));
        m_process->kill();
    }
}

void ProcessRunner::promotePendingDoneEntries() {
    if (m_doneManifestPath.isEmpty()) return;
    if (m_hasCropSection) {
        // Defer cropped entries to async m_probeProcess validation inside m_jobObject.
        m_doneReadOffset = 0;
        return;
    }
    QByteArray existing;
    if (!readFileSliceWin32(m_doneManifestPath, 0, existing)) {
        return;
    }
    const QString text = QString::fromUtf8(existing);
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QStringList stillUnmoved;
    for (const QString &line : lines) {
        const DoneLineParsed parsed = parseDoneLine(line);
        for (const QString &rawPath : parsed.filePaths) {
            const QString staged = resolveReportedStagedFile(rawPath, m_stagingDir, m_effectiveStagingDir);
            if (staged.isEmpty()) continue;

            QString valReason;
            ValidationOutcome outcome = ValidationOutcome::Valid;
            const QFileInfo fi(staged);
            if (!fi.exists() || !fi.isFile() || fi.size() <= 0) {
                outcome = ValidationOutcome::ProvenInvalid;
                valReason = QStringLiteral("готовый файл отсутствует или пуст (0 байт)");
            } else if (m_isThumbnailMode) {
                outcome = validateThumbnailFile(staged, &valReason);
            }

            if (outcome == ValidationOutcome::ProvenInvalid) {
                deleteFileWithRetryWin32(staged, 2);
                m_hadValidationFailure = true;
                m_validationFailureMessage = QStringLiteral("❌  Ошибка проверки готового файла: %1").arg(valReason);
                emit logOutputEmitted(m_validationFailureMessage);
                continue;
            }
            if (outcome == ValidationOutcome::CannotVerify) {
                const QString warnMsg = QStringLiteral("⚠  Не удалось полностью проверить готовый файл: %1").arg(valReason);
                m_lastVerificationWarning = warnMsg;
                emit logOutputEmitted(warnMsg);
                ParsedProgress warnProg;
                warnProg.type = ProgressType::Warning;
                warnProg.statusMessage = warnMsg;
                emit progressUpdated(warnProg);
            }
            QString movedTo;
            if (moveStagedFileNoOverwrite(staged, m_outputDir, &movedTo)) {
                m_promotedSourceKeys.insert(pathKey(staged));
                ++m_promotedCount;
                if (m_isThumbnailMode && !parsed.archiveKey.isEmpty()) {
                    appendUtf8LineWin32(m_archiveFilePath, parsed.archiveKey);
                }
            } else {
                stillUnmoved.append(staged);
            }
        }
    }
    if (stillUnmoved.isEmpty()) {
        deleteFileWithRetryWin32(m_doneManifestPath);
    } else {
        writeUtf8LinesWin32(m_doneManifestPath, stillUnmoved);
        m_anyMoveFailed = true;
        m_failedMovePaths.append(stillUnmoved);
    }
    m_doneReadOffset = 0;
}

void ProcessRunner::promoteFinishedFilesOnCancel() {
    if (m_stagingDir.isEmpty() || m_outputDir.isEmpty()) {
        m_pendingValidations.clear();
        m_queuedValidationKeys.clear();
        m_activeProbeItem = PendingValidationItem{};
        return;
    }

    QStringList candidates;
    QSet<QString> seenKeys;
    QSet<QString> fromDoneKeys;
    auto addCandidate = [&](const QString &rawPath, bool reportedInDone) {
        if (rawPath.isEmpty()) return;
        const QString staged = resolveReportedStagedFile(rawPath, m_stagingDir, m_effectiveStagingDir);
        if (staged.isEmpty()) return;
        const QString key = pathKey(staged);
        if (m_promotedSourceKeys.contains(key)) return;
        if (reportedInDone) {
            fromDoneKeys.insert(key);
        }
        if (seenKeys.contains(key)) return;
        seenKeys.insert(key);
        candidates.append(staged);
    };

    if (!m_doneManifestPath.isEmpty()) {
        QByteArray raw;
        if (readFileSliceWin32(m_doneManifestPath, 0, raw) && !raw.isEmpty()) {
            const QStringList lines = QString::fromUtf8(raw).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (const QString &line : lines) {
                const DoneLineParsed parsed = parseDoneLine(line);
                for (const QString &p : parsed.filePaths) {
                    addCandidate(p, true);
                }
            }
        }
    }
    if (!m_activeProbeItem.stagedFile.isEmpty()) {
        addCandidate(m_activeProbeItem.stagedFile, false);
    }
    for (const PendingValidationItem &item : m_pendingValidations) {
        addCandidate(item.stagedFile, false);
    }

    m_pendingValidations.clear();
    m_queuedValidationKeys.clear();
    m_activeProbeItem = PendingValidationItem{};

    for (const QString &stagedFile : candidates) {
        const QFileInfo fi(stagedFile);
        if (!fi.exists() || !fi.isFile() || fi.size() <= 0) {
            continue;
        }
        const QString srcKey = pathKey(stagedFile);
        const QString fn = fi.fileName();
        if (isInternalControlFileName(fn) ||
            fn.startsWith(kFallbackSrcPrefix, Qt::CaseInsensitive)) {
            continue;
        }
        if (!fromDoneKeys.contains(srcKey) &&
            (fn.endsWith(QStringLiteral(".part"), Qt::CaseInsensitive) ||
             fn.endsWith(QStringLiteral(".ytdl"), Qt::CaseInsensitive) ||
             fn.contains(QStringLiteral(".part-Frag"), Qt::CaseInsensitive) ||
             fn.contains(QStringLiteral(".temp."), Qt::CaseInsensitive))) {
            continue;
        }

        QString movedTo;
        if (moveStagedFileNoOverwrite(stagedFile, m_outputDir, &movedTo)) {
            m_promotedSourceKeys.insert(srcKey);
            ++m_promotedCount;
            if (!m_fallbackTrimmedTargetPath.isEmpty() && pathKey(m_fallbackTrimmedTargetPath) == srcKey) {
                m_fallbackTrimmedTargetPath.clear();
            }
            if (m_hasCropSection || m_isThumbnailMode) {
                const QString warnMsg = QStringLiteral(
                    "⚠  Отмена загрузки: готовый файл сохранён без проверки: %1")
                    .arg(QFileInfo(movedTo).fileName());
                m_lastVerificationWarning = warnMsg;
                emit logOutputEmitted(warnMsg);
            }
        } else {
            m_anyMoveFailed = true;
            if (!m_failedMovePaths.contains(stagedFile, Qt::CaseInsensitive)) {
                m_failedMovePaths.append(stagedFile);
            }
        }
    }
}

bool ProcessRunner::pause() {
    const bool anyProcessActive =
        (m_process && m_process->state() != QProcess::NotRunning) ||
        (m_probeProcess && m_probeProcess->state() != QProcess::NotRunning);
    if (!anyProcessActive || m_isPaused || m_isCancelling || m_cleanupInProgress) {
        return false;
    }
    if (!suspendProcessTree()) {
        releaseSuspendedHandles(true);
        return false;
    }

    if (m_probeTimeoutTimer && m_probeTimeoutTimer->isActive()) {
        m_probePausedRemainingMs = qMax(100, m_probeTimeoutTimer->remainingTime());
        m_probeTimeoutTimer->stop();
    }

    m_isPaused = true;
    emit pauseStateChanged(true);

    ParsedProgress prog;
    prog.statusMessage = "⏸  Загрузка приостановлена";
    emit progressUpdated(prog);

    return true;
}

bool ProcessRunner::resume() {
    const bool anyProcessActive =
        (m_process && m_process->state() != QProcess::NotRunning) ||
        (m_probeProcess && m_probeProcess->state() != QProcess::NotRunning);
    if ((!anyProcessActive && m_suspendedHandles.isEmpty()) || !m_isPaused) return false;

    releaseSuspendedHandles(true);
    m_isPaused = false;
    if (m_probeInFlight && m_probeProcess && m_probeProcess->state() != QProcess::NotRunning) {
        const int resumeMs = (m_probePausedRemainingMs > 0) ? m_probePausedRemainingMs : effectiveFfprobeTimeoutMs();
        m_probePausedRemainingMs = 0;
        m_probeTimeoutTimer->start(resumeMs);
    }
    emit pauseStateChanged(false);

    ParsedProgress prog;
    prog.statusMessage = "▶  Загрузка возобновлена";
    emit progressUpdated(prog);

    return true;
}

void ProcessRunner::cancel() {
    if (m_isCancelling || m_cleanupInProgress || m_sessionFinalized) return;
    if (!isRunning() && !m_isPaused) return;

    m_isCancelled = true;
    m_isCancelling = true;
    m_waitingForAsyncValidation = false;
    if (m_probeTimeoutTimer) m_probeTimeoutTimer->stop();
    m_probeInFlight = false;
    cancelFallbackHeadRequest();
    releaseSuspendedHandles(true);
    m_isPaused = false;

    const qint64 mainPid = m_process ? m_process->processId() : 0;
    const qint64 probePid = m_probeProcess ? m_probeProcess->processId() : 0;
    if (m_jobObject) {
        TerminateJobObject(static_cast<HANDLE>(m_jobObject), 1);
    }
    if (mainPid > 0) {
        killProcessTree(static_cast<unsigned long>(mainPid));
    }
    if (probePid > 0) {
        killProcessTree(static_cast<unsigned long>(probePid));
    }
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->kill();
    }
    if (m_probeProcess && m_probeProcess->state() != QProcess::NotRunning) {
        m_probeProcess->kill();
    }

    m_cancelWatchdogStage = 0;
    m_cancelWatchdog->start(3000);

    const bool mainStopped = (!m_process || m_process->state() == QProcess::NotRunning);
    const bool probeStopped = (!m_probeProcess || m_probeProcess->state() == QProcess::NotRunning);
    if (mainStopped && probeStopped) {
        QTimer::singleShot(0, this, [this]() {
            finalizeSession(-1, QProcess::CrashExit);
        });
    }
}

void ProcessRunner::onCancelWatchdog() {
    if (m_sessionFinalized) return;
    if (m_cancelWatchdogStage == 0) {
        m_cancelWatchdogStage = 1;
        const qint64 mainPid = m_process ? m_process->processId() : 0;
        const qint64 probePid = m_probeProcess ? m_probeProcess->processId() : 0;
        if (m_jobObject) {
            TerminateJobObject(static_cast<HANDLE>(m_jobObject), 1);
        }
        if (mainPid > 0) {
            killProcessTree(static_cast<unsigned long>(mainPid));
        }
        if (probePid > 0) {
            killProcessTree(static_cast<unsigned long>(probePid));
        }
        if (m_process && m_process->state() != QProcess::NotRunning) {
            m_process->kill();
        }
        if (m_probeProcess && m_probeProcess->state() != QProcess::NotRunning) {
            m_probeProcess->kill();
        }
        m_cancelWatchdog->start(3000);
        return;
    }

    m_forceKeepStaging = true;
    emit logOutputEmitted(
        QStringLiteral("⚠  Процесс загрузки не завершился вовремя — временная папка сохранена: %1")
            .arg(QDir::toNativeSeparators(m_stagingDir)));
    finalizeSession(-1, QProcess::CrashExit);
}

void ProcessRunner::beginStagingRemoval(std::function<void(bool removed)> onDone) {
    if (m_stagingDir.isEmpty()) {
        releaseStagingLock();
        if (onDone) onDone(true);
        return;
    }
    if (!isDirectSafeStagingChild(m_stagingDir, m_outputDir)) {
        releaseStagingLock();
        if (onDone) onDone(false);
        return;
    }
    m_removalDone = std::move(onDone);
    m_removalAttempts = 0;
    m_removalLockReleased = false;
    continueStagingRemoval();
}

void ProcessRunner::continueStagingRemoval() {
    const int per = m_destroying ? 10 : 1;
    bool ok = false;
    for (;;) {
        ++m_removalAttempts;
        if (!m_removalLockReleased) {
            ok = removeDirTreeNoFollowWin32(m_stagingDir, per, kLockFileName);
            if (ok) {
                releaseStagingLock();
                m_removalLockReleased = true;
            }
        }
        if (m_removalLockReleased) {
            const QString lockPath = QDir(m_stagingDir).filePath(kLockFileName);
            ok = deleteFileWithRetryWin32(lockPath, per) &&
                 removeDirectoryWithRetryWin32(m_stagingDir, per);
        }
        if (ok || !m_destroying || m_removalAttempts >= 10) {
            break;
        }
    }

    if (ok) {
        finishStagingRemoval(true);
        return;
    }
    if (!m_destroying && m_removalAttempts < 10) {
        m_removalTimer->start(200);
        return;
    }
    releaseStagingLock();
    finishStagingRemoval(false);
}

void ProcessRunner::finishStagingRemoval(bool removed) {
    auto cb = std::move(m_removalDone);
    m_removalDone = nullptr;
    if (cb) {
        cb(removed);
    }
}

void ProcessRunner::collectPendingOutput() {
    m_stdoutBuffer += decodeProcessOutput(m_process->readAllStandardOutput());
    m_stderrBuffer += decodeProcessOutput(m_process->readAllStandardError());
    const bool procStopped = (!m_process || m_process->state() == QProcess::NotRunning);
    if (!m_stdoutBuffer.trimmed().isEmpty()) {
        if (procStopped && !m_stdoutBuffer.endsWith(QLatin1Char('\n')) && !m_stdoutBuffer.endsWith(QLatin1Char('\r'))) {
            m_stdoutBuffer.append(QLatin1Char('\n'));
        }
        processLineBuffer(m_stdoutBuffer, false);
    }
    if (!m_stderrBuffer.trimmed().isEmpty()) {
        if (procStopped && !m_stderrBuffer.endsWith(QLatin1Char('\n')) && !m_stderrBuffer.endsWith(QLatin1Char('\r'))) {
            m_stderrBuffer.append(QLatin1Char('\n'));
        }
        processLineBuffer(m_stderrBuffer, true);
    }
}

void ProcessRunner::registerSessionFile(const QString &path) {
    if (path.isEmpty() || m_stagingDir.isEmpty()) return;
    const QString resolved = resolveReportedStagedFile(path, m_stagingDir, m_effectiveStagingDir);
    if (!resolved.isEmpty()) {
        m_createdFiles.insert(resolved);
        return;
    }
    // Also record normalized path inside m_stagingDir even if not yet created on disk (e.g. Destination before write)
    QString norm = QDir::cleanPath(QDir::fromNativeSeparators(path));
    if (!QFileInfo(norm).isAbsolute()) {
        norm = cleanAbsolutePath(QDir(m_stagingDir).filePath(norm));
    }
    const QString stagePrefix = m_stagingDir.endsWith('/') ? m_stagingDir : (m_stagingDir + '/');
    const QString effNorm = cleanAbsolutePath(m_effectiveStagingDir);
    const QString effPrefix = effNorm.endsWith('/') ? effNorm : (effNorm + '/');
    if (norm.startsWith(stagePrefix, Qt::CaseInsensitive)) {
        m_createdFiles.insert(norm);
    } else if (!effNorm.isEmpty() && norm.startsWith(effPrefix, Qt::CaseInsensitive)) {
        m_createdFiles.insert(cleanAbsolutePath(QDir(m_stagingDir).filePath(norm.mid(effPrefix.length()))));
    }
}

void ProcessRunner::processReportedFinishedFiles(bool isFinalFlush) {
    if (m_doneManifestPath.isEmpty() || m_stagingDir.isEmpty() || m_outputDir.isEmpty()) {
        return;
    }

    QByteArray chunk;
    if (!readFileSliceWin32(m_doneManifestPath, m_doneReadOffset, chunk) || chunk.isEmpty()) {
        return;
    }

    int usableLen = chunk.size();
    if (!isFinalFlush) {
        const int lastNl = chunk.lastIndexOf('\n');
        if (lastNl < 0) {
            return; // Wait for newline-terminated record
        }
        usableLen = lastNl + 1;
    }

    const QByteArray slice = chunk.left(usableLen);
    m_doneReadOffset += usableLen;

    const QString text = QString::fromUtf8(slice);
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const DoneLineParsed parsed = parseDoneLine(line);
        const double srcDur = (parsed.sourceDurationSec > 0.0)
            ? parsed.sourceDurationSec
            : m_observedInputDurationSec;
        for (const QString &rawPath : parsed.filePaths) {
            const QString stagedFile = resolveReportedStagedFile(rawPath, m_stagingDir, m_effectiveStagingDir);
            if (stagedFile.isEmpty()) {
                continue;
            }
            PendingValidationItem item;
            item.stagedFile = stagedFile;
            item.archiveKey = parsed.archiveKey;
            item.sourceDurationSec = srcDur;
            enqueueOrValidateStagedFile(item);
        }
    }
}

void ProcessRunner::cleanupFallbackArtifactsInStaging(bool deleteTrimmedTarget) {
    if (!m_fallbackFullSourcePath.isEmpty()) {
        deleteFileWithRetryWin32(m_fallbackFullSourcePath, 3);
        m_fallbackFullSourcePath.clear();
    }
    if (deleteTrimmedTarget && !m_fallbackTrimmedTargetPath.isEmpty()) {
        deleteFileWithRetryWin32(m_fallbackTrimmedTargetPath, 3);
        m_fallbackTrimmedTargetPath.clear();
    }
    if (m_stagingDir.isEmpty() || !isDirectSafeStagingChild(m_stagingDir, m_outputDir)) {
        return;
    }
    deleteFileWithRetryWin32(m_stagingDir + QLatin1Char('/') + kFullSrcDoneFileName, 3);
    // Remove all _umlsrc_* files (including _umlsrc_*.part, _umlsrc_*.ytdl, _umlsrc_*.part-Frag*, etc.)
    deletePrefixedFilesNoFollowWin32(m_stagingDir, kFallbackSrcPrefix, 3);
}

void ProcessRunner::cleanupStagingOnError() {
    if (m_stagingDir.isEmpty()) return;

    // Inside staging ONLY: remove post-processor temporaries (*.temp.<ext>, *.keyframes.temp.<ext>)
    // and standalone cover images (never in Thumbnail mode), keeping .part/.ytdl/.part-Frag*/.fNNN
    // and .uml.archive so a retry of the same job resumes cleanly.
    QSet<QString> toDelete;
    for (const QString &reportedPath : m_createdFiles) {
        for (const QString &sibling : postProcessorTempSiblings(reportedPath)) {
            const QString safeSibling = resolveReportedStagedFile(sibling, m_stagingDir, m_effectiveStagingDir);
            if (!safeSibling.isEmpty()) {
                toDelete.insert(safeSibling);
            }
        }
        if (!m_isThumbnailMode && isStandaloneImage(reportedPath)) {
            const QString safeImg = resolveReportedStagedFile(reportedPath, m_stagingDir, m_effectiveStagingDir);
            if (!safeImg.isEmpty()) {
                toDelete.insert(safeImg);
            }
        }
    }

    for (const QString &path : toDelete) {
        deleteFileWithRetryWin32(path, 1);
    }
}

void ProcessRunner::removeZeroBytePartFilesInStaging() {
    if (m_stagingDir.isEmpty()) return;
    const QDir dir(m_stagingDir);
    const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : entries) {
        const QString name = fi.fileName();
        if (isInternalControlFileName(name) || isReparsePointWin32(fi.absoluteFilePath())) {
            continue;
        }
        if ((name.endsWith(QStringLiteral(".part"), Qt::CaseInsensitive) ||
             name.endsWith(QStringLiteral(".ytdl"), Qt::CaseInsensitive)) &&
            fi.size() == 0) {
            deleteFileWithRetryWin32(fi.absoluteFilePath(), 2);
        }
    }
}

bool ProcessRunner::canStartDirectMediaTrimFallback(int exitCode, QProcess::ExitStatus exitStatus) const {
    if (m_runPhase != RunPhase::PrimaryYtDlp) return false;
    if (m_isCancelled || m_isCancelling || m_destroying) return false;
    if (exitStatus != QProcess::NormalExit || exitCode == 0) return false;
    if (!m_hasCropSection || m_isThumbnailMode || m_isPlaylist) return false;
    if (m_promotedCount != 0 || m_anyMoveFailed || m_stagingDir.isEmpty() || m_originalArgs.isEmpty()) return false;
    if (!m_sawGenericExtractor || m_sawNonGenericExtractor || m_sawNonDirectProtocol || m_sawYoutubeSession) {
        return false;
    }
    if (!m_sawFfmpegDownloaderFailure || m_sawHttpError || m_sawHttp403) {
        return false;
    }
    if (!isDirectSingleMediaUrl(m_targetUrl)) {
        return false;
    }
    return !resolveFfToolExecutable(QStringLiteral("ffmpeg.exe")).isEmpty();
}

qint64 ProcessRunner::estimateTrimmedOutputBytes(qint64 sourceBytes) const {
    const double startSec = (m_cropStartSec > 0.0 && std::isfinite(m_cropStartSec)) ? m_cropStartSec : 0.0;
    const double cropWindowSec = (m_cropEndSec > 0.0 && std::isfinite(m_cropEndSec) && m_cropEndSec > startSec)
        ? (m_cropEndSec - startSec)
        : -1.0;

    if (m_isAudioMode) {
        if (cropWindowSec > 0.0) {
            // MP3 -q:a 0 peaks below 320 kbps (~40 KiB/s); reserve 48 KiB/s + 2 MiB container/ID3 margin.
            const double est = std::ceil(cropWindowSec * 48.0 * 1024.0) + (2.0 * 1024.0 * 1024.0);
            if (est >= static_cast<double>(LLONG_MAX / 4)) return LLONG_MAX / 4;
            return static_cast<qint64>(est);
        }
        if (sourceBytes > 0) {
            return std::max<qint64>(sourceBytes / 2, 4LL * 1024 * 1024);
        }
        return CommandBuilder::kMinFreeDiskBytes;
    }

    if (sourceBytes > 0) {
        if (cropWindowSec > 0.0) {
            // Reserve up to 8 MiB/s (64 Mbps) for finite video clips, bounded by sourceBytes and >= 10% of sourceBytes.
            const double rateEst = std::ceil(cropWindowSec * 8.0 * 1024.0 * 1024.0);
            const qint64 rateBytes = (rateEst >= static_cast<double>(LLONG_MAX / 4))
                ? (LLONG_MAX / 4)
                : static_cast<qint64>(rateEst);
            return std::max<qint64>(std::min<qint64>(sourceBytes, rateBytes), sourceBytes / 10);
        }
        // end=inf: trimmed output can be nearly as large as the full source.
        return sourceBytes;
    }

    return CommandBuilder::kMinFreeDiskBytes;
}

qint64 ProcessRunner::computeFallbackRequiredDiskBytes(qint64 sourceBytes) const {
    if (sourceBytes > 0) {
        const qint64 trimmedEst = estimateTrimmedOutputBytes(sourceBytes);
        return saturatingAddInt64(saturatingAddInt64(sourceBytes, trimmedEst), CommandBuilder::kMinFreeDiskBytes);
    }
    return saturatingAddInt64(CommandBuilder::kMinFreeDiskBytes, CommandBuilder::kMinFreeDiskBytes);
}

bool ProcessRunner::checkAvailableDiskSpaceForStage(qint64 requiredBytes, QString *outErrorMessage) const {
    const QString probeDir = !m_stagingDir.isEmpty() ? m_stagingDir : m_outputDir;
    if (probeDir.isEmpty()) {
        return true;
    }

    qint64 avail = -1;
    bool haveAvail = false;
    ULARGE_INTEGER freeBytesAvail = {};
    if (GetDiskFreeSpaceExW(toWinLongPath(probeDir).c_str(), &freeBytesAvail, nullptr, nullptr) != 0) {
        avail = (freeBytesAvail.QuadPart > static_cast<ULONGLONG>(LLONG_MAX))
            ? LLONG_MAX
            : static_cast<qint64>(freeBytesAvail.QuadPart);
        haveAvail = true;
    } else {
        const QStorageInfo storage(probeDir);
        if (storage.isValid() && storage.isReady()) {
            avail = storage.bytesAvailable();
            haveAvail = (avail >= 0);
        }
    }

    if (requiredBytes >= LLONG_MAX) {
        if (outErrorMessage) {
            const qint64 availMb = haveAvail ? qMax<qint64>(0, avail / (1024LL * 1024LL)) : 0;
            *outErrorMessage = QStringLiteral(
                "❌  Недостаточно свободного места на диске для скачивания источника и локальной обрезки "
                "(%1 МБ доступно)")
                .arg(availMb);
        }
        return false;
    }

    if (!haveAvail) {
        return true;
    }
    if (CommandBuilder::hasEnoughDiskSpace(avail, requiredBytes)) {
        return true;
    }
    if (outErrorMessage) {
        const qint64 availMb = qMax<qint64>(0, avail / (1024LL * 1024LL));
        const qint64 reqMb = qMax<qint64>(1, (requiredBytes + (1024LL * 1024LL - 1)) / (1024LL * 1024LL));
        *outErrorMessage = QStringLiteral(
            "❌  Недостаточно свободного места на диске для скачивания источника и локальной обрезки "
            "(%1 МБ доступно, требуется не менее %2 МБ)")
            .arg(availMb)
            .arg(reqMb);
    }
    return false;
}

void ProcessRunner::cancelFallbackHeadRequest() {
    if (m_headTimeoutTimer) {
        m_headTimeoutTimer->stop();
    }
    if (m_headReply) {
        m_headReply->disconnect(this);
        m_headReply->abort();
        m_headReply->deleteLater();
        m_headReply = nullptr;
    }
}

void ProcessRunner::startFallbackPreflightHead() {
    QString diskErr;
    if (!checkAvailableDiskSpaceForStage(computeFallbackRequiredDiskBytes(-1), &diskErr)) {
        cleanupFallbackArtifactsInStaging(true);
        removeZeroBytePartFilesInStaging();
        m_phaseTransitionInProgress = false;
        emit logOutputEmitted(diskErr);
        ParsedProgress errProg;
        errProg.type = ProgressType::Error;
        errProg.isError = true;
        errProg.statusMessage = diskErr;
        emit progressUpdated(errProg);
        finalizeSession(1, QProcess::NormalExit);
        return;
    }

    cancelFallbackHeadRequest();
    m_knownFallbackSourceBytes = -1;
    m_runPhase = RunPhase::FallbackPreflightHead;

    if (!m_netManager) {
        m_netManager = new QNetworkAccessManager(this);
    }
    const QUrl targetQurl(m_targetUrl);
    const QString hostLower = targetQurl.host().toLower();
    if (hostLower == QStringLiteral("127.0.0.1") ||
        hostLower == QStringLiteral("localhost") ||
        hostLower == QStringLiteral("::1")) {
        m_netManager->setProxy(QNetworkProxy::NoProxy);
    } else {
        m_netManager->setProxy(QNetworkProxy::DefaultProxy);
    }

    QNetworkRequest req{targetQurl};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent",
                     "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                     "(KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36");
    m_headReply = m_netManager->head(req);
    connect(m_headReply, &QNetworkReply::finished, this, &ProcessRunner::onFallbackHeadFinished);
    m_headTimeoutTimer->start(5000);
    m_phaseTransitionInProgress = false;
}

void ProcessRunner::onFallbackHeadTimeout() {
    if (!m_headReply) return;
    // Aborting triggers QNetworkReply::finished -> onFallbackHeadFinished()
    m_headReply->abort();
}

void ProcessRunner::onFallbackHeadFinished() {
    if (m_headTimeoutTimer) {
        m_headTimeoutTimer->stop();
    }
    QNetworkReply *reply = m_headReply;
    m_headReply = nullptr;
    if (!reply) {
        return;
    }

    qint64 contentLen = -1;
    const bool replyUsable = (reply->error() == QNetworkReply::NoError ||
                              reply->error() == QNetworkReply::RemoteHostClosedError);
    if (replyUsable) {
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (httpStatus >= 200 && httpStatus < 300) {
            const QVariant lenVar = reply->header(QNetworkRequest::ContentLengthHeader);
            if (lenVar.isValid()) {
                bool ok = false;
                const qint64 parsed = lenVar.toLongLong(&ok);
                if (ok && parsed > 0) {
                    contentLen = parsed;
                }
            }
            if (contentLen <= 0) {
                const QByteArray rawLen = reply->rawHeader("Content-Length").trimmed();
                if (!rawLen.isEmpty()) {
                    const QList<QByteArray> parts = rawLen.split(',');
                    qint64 candidate = -1;
                    bool allSameValid = !parts.isEmpty();
                    for (const QByteArray &part : parts) {
                        bool ok = false;
                        const qint64 v = part.trimmed().toLongLong(&ok);
                        if (!ok || v <= 0) {
                            allSameValid = false;
                            break;
                        }
                        if (candidate < 0) {
                            candidate = v;
                        } else if (v != candidate) {
                            allSameValid = false;
                            break;
                        }
                    }
                    if (allSameValid && candidate > 0) {
                        contentLen = candidate;
                    }
                }
            }
        }
    }
    reply->deleteLater();

    if (m_sessionFinalized || m_isCancelled) {
        return;
    }

    m_knownFallbackSourceBytes = contentLen;
    QString diskErr;
    if (!checkAvailableDiskSpaceForStage(computeFallbackRequiredDiskBytes(contentLen), &diskErr)) {
        cleanupFallbackArtifactsInStaging(true);
        removeZeroBytePartFilesInStaging();
        emit logOutputEmitted(diskErr);
        ParsedProgress errProg;
        errProg.type = ProgressType::Error;
        errProg.isError = true;
        errProg.statusMessage = diskErr;
        emit progressUpdated(errProg);
        finalizeSession(1, QProcess::NormalExit);
        return;
    }

    if (!startFallbackFullDownload()) {
        cleanupFallbackArtifactsInStaging(true);
        removeZeroBytePartFilesInStaging();
        finalizeSession(1, QProcess::NormalExit);
    }
}

void ProcessRunner::abortFallbackForInsufficientDisk(const QString &errorMessage) {
    if (m_sessionFinalized || m_isCancelled) {
        return;
    }
    m_fallbackDiskAbortTriggered = true;
    m_fallbackDiskAbortError = errorMessage;

    const qint64 pid = m_process ? m_process->processId() : 0;
    if (pid > 0) {
        killProcessTree(static_cast<unsigned long>(pid));
    }
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->kill();
    } else {
        cleanupFallbackArtifactsInStaging(true);
        removeZeroBytePartFilesInStaging();
        emit logOutputEmitted(errorMessage);
        ParsedProgress errProg;
        errProg.type = ProgressType::Error;
        errProg.isError = true;
        errProg.statusMessage = errorMessage;
        emit progressUpdated(errProg);
        finalizeSession(1, QProcess::NormalExit);
    }
}

bool ProcessRunner::startFallbackFullDownload() {
    if (m_stagingDir.isEmpty() || m_originalArgs.isEmpty()) {
        return false;
    }
    cleanupFallbackArtifactsInStaging(true);
    removeZeroBytePartFilesInStaging();
    if (!m_doneManifestPath.isEmpty()) {
        deleteFileWithRetryWin32(m_doneManifestPath, 2);
    }
    m_doneReadOffset = 0;

    QStringList step2aArgs;
    const QStringList origTail = m_originalArgs.mid(1);
    bool hasOutFlag = false;
    QString fallbackOutTemplate = m_relativeOutputTemplate.isEmpty()
        ? QStringLiteral("%(title).120s.%(ext)s")
        : m_relativeOutputTemplate;
    {
        const QString normTpl = QDir::fromNativeSeparators(fallbackOutTemplate);
        const int slashIdx = normTpl.lastIndexOf(QLatin1Char('/'));
        if (slashIdx >= 0) {
            fallbackOutTemplate = QDir::toNativeSeparators(
                normTpl.left(slashIdx + 1) + kFallbackSrcPrefix + normTpl.mid(slashIdx + 1));
        } else {
            fallbackOutTemplate = kFallbackSrcPrefix + fallbackOutTemplate;
        }
    }

    for (int i = 0; i < origTail.size(); ++i) {
        const QString &a = origTail[i];
        if (a == QStringLiteral("--download-sections") ||
            a == QStringLiteral("--audio-format") ||
            a == QStringLiteral("--audio-quality") ||
            a == QStringLiteral("--convert-thumbnails") ||
            a == QStringLiteral("--merge-output-format")) {
            ++i;
            continue;
        }
        if (a == QStringLiteral("--force-keyframes-at-cuts") ||
            a == QStringLiteral("-x") ||
            a == QStringLiteral("--extract-audio") ||
            a == QStringLiteral("--embed-thumbnail") ||
            a == QStringLiteral("--no-embed-thumbnail") ||
            a == QStringLiteral("--write-thumbnail") ||
            a == QStringLiteral("--no-write-thumbnail")) {
            continue;
        }
        if (a == QStringLiteral("-o") && i + 1 < origTail.size()) {
            step2aArgs << QStringLiteral("-o") << fallbackOutTemplate;
            hasOutFlag = true;
            ++i;
            continue;
        }
        step2aArgs << a;
    }

    const QString effFullSrcManifest = QDir::toNativeSeparators(
        QDir(m_effectiveStagingDir).filePath(kFullSrcDoneFileName));
    QStringList injected = {
        QStringLiteral("-P"), m_effectiveStagingDir,
        QStringLiteral("--print-to-file"), QStringLiteral("after_move:filepath"), effFullSrcManifest
    };
    if (!hasOutFlag) {
        injected << QStringLiteral("-o") << fallbackOutTemplate;
    }

    int insertPos = step2aArgs.size();
    const int oIdx = step2aArgs.indexOf(QStringLiteral("-o"));
    if (oIdx >= 0) {
        insertPos = oIdx;
    } else if (!step2aArgs.isEmpty() &&
               (step2aArgs.last().startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) ||
                step2aArgs.last().startsWith(QStringLiteral("https://"), Qt::CaseInsensitive))) {
        insertPos = step2aArgs.size() - 1;
    }
    for (int i = 0; i < injected.size(); ++i) {
        step2aArgs.insert(insertPos + i, injected[i]);
    }

    m_aggregator.reset();
    m_aggregator.setAudioOnly(false);

    emit logOutputEmitted(QStringLiteral(
        "🔄  Сервер не поддерживает потоковую обрезку (HTTP Range) — скачивание файла целиком для локальной обрезки..."));
    ParsedProgress prog;
    prog.type = ProgressType::ExtractingInfo;
    prog.hasPercentage = true;
    prog.percentage = 0.0;
    prog.statusMessage = QStringLiteral("🔄  Докачка файла для локальной обрезки...");
    emit progressUpdated(prog);

    m_runPhase = RunPhase::FallbackFullDownload;
    return startSubprocessInJob(m_originalArgs.first(), step2aArgs);
}

bool ProcessRunner::startFallbackLocalFfmpeg() {
    if (m_stagingDir.isEmpty()) return false;
    const QString fullSrcManifest = m_stagingDir + QLatin1Char('/') + kFullSrcDoneFileName;
    QByteArray raw;
    if (!readFileSliceWin32(fullSrcManifest, 0, raw) || raw.isEmpty()) {
        return false;
    }

    QString resolvedSrc;
    const QStringList lines = QString::fromUtf8(raw).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const DoneLineParsed parsed = parseDoneLine(line);
        for (const QString &p : parsed.filePaths) {
            const QString cand = resolveReportedStagedFile(p, m_stagingDir, m_effectiveStagingDir);
            if (!cand.isEmpty() && QFileInfo(cand).size() > 0) {
                resolvedSrc = cand;
                break;
            }
        }
        if (!resolvedSrc.isEmpty()) break;
    }
    if (resolvedSrc.isEmpty()) {
        return false;
    }

    m_fallbackFullSourcePath = resolvedSrc;

    // Source is already written on disk; verify remaining free disk space for the trimmed output + safety margin.
    const qint64 actualSourceBytes = QFileInfo(resolvedSrc).size();
    const qint64 requiredRemaining = saturatingAddInt64(
        estimateTrimmedOutputBytes(actualSourceBytes),
        CommandBuilder::kMinFreeDiskBytes);
    QString diskErr;
    if (!checkAvailableDiskSpaceForStage(requiredRemaining, &diskErr)) {
        emit logOutputEmitted(diskErr);
        ParsedProgress errProg;
        errProg.type = ProgressType::Error;
        errProg.isError = true;
        errProg.statusMessage = diskErr;
        emit progressUpdated(errProg);
        return false;
    }

    const QString ffmpegExe = resolveFfToolExecutable(QStringLiteral("ffmpeg.exe"));
    if (ffmpegExe.isEmpty()) {
        return false;
    }

    QString stem = QFileInfo(resolvedSrc).completeBaseName();
    if (stem.startsWith(kFallbackSrcPrefix, Qt::CaseInsensitive)) {
        stem = stem.mid(kFallbackSrcPrefix.length());
    }
    if (stem.isEmpty()) {
        stem = QStringLiteral("trimmed");
    }
    const QString targetExt = m_isAudioMode ? QStringLiteral("mp3") : QStringLiteral("mp4");
    m_fallbackTrimmedTargetPath = cleanAbsolutePath(
        QDir(m_stagingDir).filePath(stem + QLatin1Char('.') + targetExt));
    if (pathKey(m_fallbackTrimmedTargetPath) == pathKey(m_fallbackFullSourcePath)) {
        m_fallbackTrimmedTargetPath = cleanAbsolutePath(
            QDir(m_stagingDir).filePath(stem + QStringLiteral("_trimmed.") + targetExt));
    }

    // Use -loglevel info so FFmpeg emits Input #0 Duration: HH:MM:SS.xx for source-aware duration bounds.
    QStringList ffmpegArgs = {
        QStringLiteral("-hide_banner"),
        QStringLiteral("-loglevel"), QStringLiteral("info"),
        QStringLiteral("-nostdin"),
        QStringLiteral("-y")
    };
    const double startSec = (m_cropStartSec > 0.0 && std::isfinite(m_cropStartSec)) ? m_cropStartSec : 0.0;
    if (startSec > 0.0) {
        ffmpegArgs << QStringLiteral("-ss") << QString::number(startSec, 'f', 3);
    }
    if (m_cropEndSec > 0.0 && std::isfinite(m_cropEndSec) && m_cropEndSec > startSec) {
        ffmpegArgs << QStringLiteral("-t") << QString::number(m_cropEndSec - startSec, 'f', 3);
    }
    ffmpegArgs << QStringLiteral("-i") << QDir::toNativeSeparators(m_fallbackFullSourcePath);

    if (m_isAudioMode) {
        ffmpegArgs << QStringLiteral("-vn")
                   << QStringLiteral("-c:a") << QStringLiteral("libmp3lame")
                   << QStringLiteral("-q:a") << QStringLiteral("0");
    } else {
        ffmpegArgs << QStringLiteral("-map") << QStringLiteral("0:v:0")
                   << QStringLiteral("-map") << QStringLiteral("0:a:0?")
                   << QStringLiteral("-c:v") << QStringLiteral("libx264")
                   << QStringLiteral("-preset") << QStringLiteral("veryfast")
                   << QStringLiteral("-crf") << QStringLiteral("18")
                   << QStringLiteral("-pix_fmt") << QStringLiteral("yuv420p")
                   << QStringLiteral("-c:a") << QStringLiteral("aac")
                   << QStringLiteral("-b:a") << QStringLiteral("192k")
                   << QStringLiteral("-movflags") << QStringLiteral("+faststart");
    }
    ffmpegArgs << QDir::toNativeSeparators(m_fallbackTrimmedTargetPath);

    m_observedInputDurationSec = -1.0;
    m_aggregator.reset();
    m_aggregator.setAudioOnly(m_isAudioMode);
    if (m_cropStartSec >= 0.0 || m_cropEndSec > 0.0) {
        m_aggregator.setCropRange(m_cropStartSec, m_cropEndSec);
    }

    emit logOutputEmitted(QStringLiteral("✂️  Выполняется локальная обрезка через FFmpeg..."));
    ParsedProgress prog;
    prog.type = ProgressType::Merger;
    prog.isIndeterminate = true;
    prog.statusMessage = QStringLiteral("✂️  Локальная обрезка скачанного файла...");
    emit progressUpdated(prog);

    m_runPhase = RunPhase::FallbackLocalFfmpeg;
    return startSubprocessInJob(ffmpegExe, ffmpegArgs);
}

void ProcessRunner::onReadyReadStandardOutput() {
    if (m_isPaused) return;
    QByteArray data = m_process->readAllStandardOutput();
    m_stdoutBuffer += decodeProcessOutput(data);
    processLineBuffer(m_stdoutBuffer, false);
}

void ProcessRunner::onReadyReadStandardError() {
    if (m_isPaused) return;
    QByteArray data = m_process->readAllStandardError();
    m_stderrBuffer += decodeProcessOutput(data);
    processLineBuffer(m_stderrBuffer, true);
}

void ProcessRunner::processLineBuffer(QString &buffer, bool isErrorStream) {
    int idx;
    while ((idx = buffer.indexOf('\n')) != -1 || (idx = buffer.indexOf('\r')) != -1) {
        QString line = buffer.left(idx).trimmed();
        buffer.remove(0, idx + 1);

        if (line.isEmpty()) continue;

        // Capture FFmpeg input container duration ("Duration: HH:MM:SS.xx, ...") during cropped runs.
        if (isErrorStream && m_hasCropSection && !line.startsWith(QLatin1Char('['))) {
            static const QRegularExpression rxFfmpegDuration(
                QStringLiteral(R"(^Duration:\s*(\d{2,}):(\d{2}):(\d{2}(?:\.\d+)?)\s*(?:,|$))"));
            const QRegularExpressionMatch dm = rxFfmpegDuration.match(line);
            if (dm.hasMatch()) {
                bool okH = false, okM = false, okS = false;
                const double dur = dm.captured(1).toDouble(&okH) * 3600.0 +
                                   dm.captured(2).toDouble(&okM) * 60.0 +
                                   dm.captured(3).toDouble(&okS);
                if (okH && okM && okS && std::isfinite(dur) && dur > m_observedInputDurationSec) {
                    m_observedInputDurationSec = dur;
                }
            }
        }

        // Intercept yt-dlp's internal --print-to-file announcement for .uml.done / .uml.fullsrc:
        // promote the newly finished item immediately and keep internal bookkeeping out of UI/progress.
        if (!m_doneManifestPath.isEmpty() &&
            line.contains(kDoneFileName, Qt::CaseInsensitive) &&
            line.contains(QStringLiteral("Writing"), Qt::CaseInsensitive)) {
            if (!isErrorStream && m_process) {
                const QByteArray pendingErr = m_process->readAllStandardError();
                if (!pendingErr.isEmpty()) {
                    m_stderrBuffer += decodeProcessOutput(pendingErr);
                    processLineBuffer(m_stderrBuffer, true);
                }
            }
            processReportedFinishedFiles(false);
            continue;
        }
        if (line.contains(kFullSrcDoneFileName, Qt::CaseInsensitive) &&
            line.contains(QStringLiteral("Writing"), Qt::CaseInsensitive)) {
            continue;
        }

        if (m_runPhase == RunPhase::PrimaryYtDlp) {
            static const QRegularExpression rxTag(QStringLiteral(R"(^\[([A-Za-z][A-Za-z0-9_.:-]*)\]\s)"));
            const QRegularExpressionMatch tagMatch = rxTag.match(line);
            if (tagMatch.hasMatch()) {
                const QString tagLower = tagMatch.captured(1).toLower();
                if (tagLower == QStringLiteral("generic")) {
                    m_sawGenericExtractor = true;
                } else if (tagLower == QStringLiteral("hlsnative") ||
                           tagLower == QStringLiteral("dashsegments")) {
                    m_sawNonDirectProtocol = true;
                } else if (!isKnownNonExtractorTag(tagLower)) {
                    m_sawNonGenericExtractor = true;
                }
            }
            if (line.contains(QStringLiteral("ffmpeg exited with code"), Qt::CaseInsensitive)) {
                m_sawFfmpegDownloaderFailure = true;
            }
            if (line.contains(QStringLiteral("HTTP Error 4"), Qt::CaseInsensitive) ||
                line.contains(QStringLiteral("HTTP Error 5"), Qt::CaseInsensitive) ||
                line.contains(QStringLiteral("Unable to download webpage"), Qt::CaseInsensitive) ||
                line.contains(QStringLiteral("Connection refused"), Qt::CaseInsensitive) ||
                line.contains(QStringLiteral("URLError"), Qt::CaseInsensitive)) {
                m_sawHttpError = true;
            }
        }

        static QRegularExpression rxPlayItem(R"(\[download\]\s+Downloading\s+(?:video|item|file)\s+(\d+)\s+of\s+(\d+))", QRegularExpression::CaseInsensitiveOption);
        QRegularExpressionMatch playMatch = rxPlayItem.match(line);
        if (playMatch.hasMatch()) {
            m_isPlaylist = true;
            processReportedFinishedFiles(false);
            m_observedInputDurationSec = -1.0;
        }

        for (const QString &reportedPath : reportedFilePaths(line)) {
            registerSessionFile(reportedPath);
        }

        if (line.contains(QStringLiteral("[youtube"), Qt::CaseInsensitive)) {
            m_sawYoutubeSession = true;
        }
        if (line.contains(QStringLiteral("403")) &&
            (line.contains(QStringLiteral("ERROR"), Qt::CaseInsensitive) ||
             line.contains(QStringLiteral("Forbidden"), Qt::CaseInsensitive))) {
            m_sawHttp403 = true;
        }

        ParsedProgress progress = m_aggregator.processLine(line);

        // If HTTP HEAD before Step 2a did not reveal Content-Length, verify free disk space as soon
        // as yt-dlp's Step 2a progress line reports total source size (for remaining source + trimmed output).
        if (m_runPhase == RunPhase::FallbackFullDownload &&
            !m_fallbackDiskAbortTriggered &&
            m_knownFallbackSourceBytes <= 0 &&
            !progress.sizeStr.isEmpty()) {
            const double parsedTotal = DownloadProgressAggregator::parseBytes(progress.sizeStr);
            if (parsedTotal > 0.0 && std::isfinite(parsedTotal)) {
                const qint64 estSourceBytes = (parsedTotal >= static_cast<double>(LLONG_MAX / 4))
                    ? (LLONG_MAX / 4)
                    : static_cast<qint64>(std::ceil(parsedTotal));
                m_knownFallbackSourceBytes = estSourceBytes;
                const double pctDone = progress.hasPercentage ? qBound(0.0, progress.percentage, 100.0) : 0.0;
                const qint64 writtenEst = static_cast<qint64>((static_cast<double>(estSourceBytes) * pctDone) / 100.0);
                const qint64 remainingSource = qMax<qint64>(0, estSourceBytes - writtenEst);
                const qint64 requiredRemaining = saturatingAddInt64(
                    saturatingAddInt64(remainingSource, estimateTrimmedOutputBytes(estSourceBytes)),
                    CommandBuilder::kMinFreeDiskBytes);
                QString diskErr;
                if (!checkAvailableDiskSpaceForStage(requiredRemaining, &diskErr)) {
                    m_fallbackDiskAbortTriggered = true;
                    m_fallbackDiskAbortError = diskErr;
                    QTimer::singleShot(0, this, [this, diskErr]() {
                        abortFallbackForInsufficientDisk(diskErr);
                    });
                    return;
                }
            }
        }

        if (progress.type == ProgressType::IgnoredLine) {
            if (!m_jsRuntimeHintEmitted &&
                line.contains(QStringLiteral("No supported JavaScript runtime could be found"), Qt::CaseInsensitive)) {
                m_jsRuntimeHintEmitted = true;
                emit logOutputEmitted(kMissingJsRuntimeHint);
            }
            continue;
        }

        emit logOutputEmitted(line);

        if (isErrorStream && !progress.isError && progress.type == ProgressType::GenericInfo) {
            progress.type = ProgressType::Warning;
        }
        emit progressUpdated(progress);
    }
}

void ProcessRunner::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    if (m_sessionFinalized) {
        return;
    }

    m_phaseTransitionInProgress = true;
    collectPendingOutput();

    if (m_isCancelled) {
        m_phaseTransitionInProgress = false;
        if (!m_probeProcess || m_probeProcess->state() == QProcess::NotRunning) {
            finalizeSession(-1, QProcess::CrashExit);
        }
        return;
    }

    if (m_fallbackDiskAbortTriggered) {
        cleanupFallbackArtifactsInStaging(true);
        removeZeroBytePartFilesInStaging();
        m_phaseTransitionInProgress = false;
        const QString msg = m_fallbackDiskAbortError.isEmpty()
            ? QStringLiteral("❌  Недостаточно свободного места на диске для скачивания источника и локальной обрезки")
            : m_fallbackDiskAbortError;
        emit logOutputEmitted(msg);
        ParsedProgress errProg;
        errProg.type = ProgressType::Error;
        errProg.isError = true;
        errProg.statusMessage = msg;
        emit progressUpdated(errProg);
        finalizeSession(1, QProcess::NormalExit);
        return;
    }

    if (m_runPhase == RunPhase::PrimaryYtDlp &&
        canStartDirectMediaTrimFallback(exitCode, exitStatus)) {
        startFallbackPreflightHead();
        return;
    }

    if (m_runPhase == RunPhase::FallbackFullDownload) {
        if (exitStatus == QProcess::NormalExit && exitCode == 0) {
            if (startFallbackLocalFfmpeg()) {
                m_phaseTransitionInProgress = false;
                return;
            }
            cleanupFallbackArtifactsInStaging(true);
            removeZeroBytePartFilesInStaging();
            m_phaseTransitionInProgress = false;
            finalizeSession(1, QProcess::NormalExit);
            return;
        }
        cleanupFallbackArtifactsInStaging(true);
        removeZeroBytePartFilesInStaging();
        m_phaseTransitionInProgress = false;
        finalizeSession((exitCode != 0) ? exitCode : 1, exitStatus);
        return;
    }

    if (m_runPhase == RunPhase::FallbackLocalFfmpeg) {
        cleanupFallbackArtifactsInStaging(false);
        if (exitStatus == QProcess::NormalExit &&
            exitCode == 0 &&
            !m_fallbackTrimmedTargetPath.isEmpty() &&
            QFileInfo::exists(m_fallbackTrimmedTargetPath)) {
            const QString doneLine = (m_observedInputDurationSec > 0.0 && std::isfinite(m_observedInputDurationSec))
                ? QStringLiteral("%1\t%2").arg(QString::number(m_observedInputDurationSec, 'f', 3), m_fallbackTrimmedTargetPath)
                : m_fallbackTrimmedTargetPath;
            writeUtf8LinesWin32(m_doneManifestPath, {doneLine});
            m_doneReadOffset = 0;
            processReportedFinishedFiles(true);
            if (m_probeInFlight || !m_pendingValidations.isEmpty()) {
                m_waitingForAsyncValidation = true;
                m_pendingMainExitCode = 0;
                m_pendingMainExitStatus = QProcess::NormalExit;
                m_phaseTransitionInProgress = false;
                return;
            }
            m_phaseTransitionInProgress = false;
            finalizeSession(0, QProcess::NormalExit);
            return;
        }
        cleanupFallbackArtifactsInStaging(true);
        removeZeroBytePartFilesInStaging();
        m_phaseTransitionInProgress = false;
        finalizeSession((exitCode != 0) ? exitCode : 1, exitStatus);
        return;
    }

    processReportedFinishedFiles(true);
    if (m_probeInFlight || !m_pendingValidations.isEmpty()) {
        m_waitingForAsyncValidation = true;
        m_pendingMainExitCode = exitCode;
        m_pendingMainExitStatus = exitStatus;
        m_phaseTransitionInProgress = false;
        return;
    }

    m_phaseTransitionInProgress = false;
    finalizeSession(exitCode, exitStatus);
}

void ProcessRunner::onProcessErrorOccurred(QProcess::ProcessError error) {
    if (error != QProcess::FailedToStart || m_sessionFinalized) {
        return;
    }
    if (m_runPhase == RunPhase::PrimaryYtDlp) {
        releaseStagingLock();
        if (!m_stagingDir.isEmpty() && !hasResumableStagingPayload(m_stagingDir, m_archiveFilePath)) {
            removeStagingDirectorySafe(m_stagingDir, m_outputDir, true);
        }
        m_sessionFinalized = true;
        return;
    }
    QTimer::singleShot(0, this, [this]() {
        if (m_sessionFinalized) return;
        cleanupFallbackArtifactsInStaging(true);
        removeZeroBytePartFilesInStaging();
        finalizeSession(1, QProcess::CrashExit);
    });
}

void ProcessRunner::finalizeSession(int exitCode, QProcess::ExitStatus exitStatus) {
    if (m_sessionFinalized) {
        return;
    }
    m_sessionFinalized = true;
    m_cleanupInProgress = true;
    m_waitingForAsyncValidation = false;
    if (m_cancelWatchdog) {
        m_cancelWatchdog->stop();
    }
    if (m_probeTimeoutTimer) {
        m_probeTimeoutTimer->stop();
    }
    cancelFallbackHeadRequest();
    releaseSuspendedHandles(true);

    // Drain any remaining stdout/stderr; on cancel, terminate child job handles first and
    // promote any already-finished files (unverified, with warning, never overwriting) before cleanup.
    collectPendingOutput();
    const bool wasCancelled = m_isCancelled;
    if (wasCancelled) {
        if (m_jobObject) {
            TerminateJobObject(static_cast<HANDLE>(m_jobObject), 1);
            CloseHandle(static_cast<HANDLE>(m_jobObject));
            m_jobObject = nullptr;
        }
        promoteFinishedFilesOnCancel();
    } else if (!m_hasCropSection) {
        processReportedFinishedFiles(true);
    }

    m_isPaused = false;
    emit pauseStateChanged(false);

    // 1. Mandatory Rule #1: NEVER delete staging if any finished result failed to move.
    if (m_anyMoveFailed) {
        if (wasCancelled) {
            cleanupFallbackArtifactsInStaging(true);
        }
        if (!m_doneManifestPath.isEmpty()) {
            writeUtf8LinesWin32(m_doneManifestPath, m_failedMovePaths);
        }
        releaseStagingLock();
        if (wasCancelled) {
            m_lastCancelCleanupOk = false;
            m_keptStagingDir = m_stagingDir;
        }
        const QString nativeStaging = QDir::toNativeSeparators(m_stagingDir);
        const QString msg = QStringLiteral(
            "❌  Не удалось переместить готовый файл в папку сохранения. Готовые файлы сохранены в: %1")
            .arg(nativeStaging);
        emitErrorAndFinish(msg, (exitCode > 0) ? exitCode : 1);
        return;
    }

    // 2. User cancel: already-finished files were moved above; delete ONLY this staging folder.
    if (wasCancelled) {
        cleanupFallbackArtifactsInStaging(true);
        if (m_forceKeepStaging) {
            releaseStagingLock();
            m_lastCancelCleanupOk = false;
            m_keptStagingDir = m_stagingDir;
            emitFinished(false, -1);
            return;
        }
        beginStagingRemoval([this](bool removed) {
            if (!removed) {
                m_lastCancelCleanupOk = false;
                m_keptStagingDir = m_stagingDir;
                emit logOutputEmitted(QStringLiteral("⚠  Не удалось полностью удалить временную папку: %1")
                                          .arg(QDir::toNativeSeparators(m_stagingDir)));
            } else {
                m_lastCancelCleanupOk = true;
            }
            emitFinished(false, -1);
        });
        return;
    }

    // 3. Process exited normally with exitCode == 0.
    if (exitStatus == QProcess::NormalExit && exitCode == 0) {
        // Validation failure (e.g. farCrop empty streams, wrong duration, corrupt thumbnail) is NEVER success.
        if (m_hadValidationFailure) {
            cleanupFallbackArtifactsInStaging(true);
            cleanupStagingOnError();
            if (!m_doneManifestPath.isEmpty()) {
                deleteFileWithRetryWin32(m_doneManifestPath, 1);
            }
            if (m_promotedCount == 0 && !m_archiveFilePath.isEmpty()) {
                deleteFileWithRetryWin32(m_archiveFilePath, 2);
            }
            const QString errMsg = m_validationFailureMessage.isEmpty()
                ? QStringLiteral("❌  Ошибка проверки готового файла")
                : m_validationFailureMessage;
            if (!m_stagingDir.isEmpty() && hasResumableStagingPayload(m_stagingDir, m_archiveFilePath)) {
                releaseStagingLock();
                emitErrorAndFinish(errMsg, 1);
                return;
            }
            beginStagingRemoval([this, errMsg](bool) {
                emitErrorAndFinish(errMsg, 1);
            });
            return;
        }

        // Mandatory Rule #2: exit code 0 with zero finished results is NOT success.
        if (!m_outputDir.isEmpty() && m_promotedCount == 0) {
            cleanupFallbackArtifactsInStaging(true);
            cleanupStagingOnError();
            if (!m_doneManifestPath.isEmpty()) {
                deleteFileWithRetryWin32(m_doneManifestPath, 1);
            }
            if (!m_stagingDir.isEmpty() && hasResumableStagingPayload(m_stagingDir, m_archiveFilePath)) {
                releaseStagingLock();
                const QString msg = QStringLiteral("❌  Ошибка загрузки: готовый файл не был перемещён. Файлы остались в: %1")
                                        .arg(QDir::toNativeSeparators(m_stagingDir));
                emitErrorAndFinish(msg, 1);
                return;
            }
            beginStagingRemoval([this](bool) {
                emitErrorAndFinish(QStringLiteral("❌  Ошибка загрузки: готовый файл не был создан"), 1);
            });
            return;
        }

        // Every finished result was moved successfully: remove staging folder and report success.
        beginStagingRemoval([this](bool removed) {
            if (!removed && !m_stagingDir.isEmpty()) {
                emit logOutputEmitted(QStringLiteral("⚠  Не удалось удалить временную папку: %1")
                                          .arg(QDir::toNativeSeparators(m_stagingDir)));
            }
            emitFinished(true, 0);
        });
        return;
    }

    // 4. Non-cancel error exit: clean fallback _umlsrc_* & non-resumable temps/covers inside staging, keep staging if resumable.
    cleanupFallbackArtifactsInStaging(true);
    cleanupStagingOnError();
    if (!m_doneManifestPath.isEmpty()) {
        deleteFileWithRetryWin32(m_doneManifestPath, 1);
    }
    const int reportedExit = (exitCode != 0) ? exitCode : 1;
    auto finishErr = [this, reportedExit]() {
        if (!m_jsRuntimeHintEmitted && m_sawYoutubeSession && m_sawHttp403 && !m_hasJsRuntimeForSession) {
            m_jsRuntimeHintEmitted = true;
            emit logOutputEmitted(kMissingJsRuntimeHint);
        }
        emitFinished(false, reportedExit);
    };
    if (!m_stagingDir.isEmpty() && !hasResumableStagingPayload(m_stagingDir, m_archiveFilePath)) {
        beginStagingRemoval([finishErr](bool) {
            finishErr();
        });
    } else {
        releaseStagingLock();
        finishErr();
    }
}

bool ProcessRunner::suspendProcessTree() {
    initNtApis();
    if (!g_NtSuspendProcess) return false;
    const qint64 mainPid64 = (m_process && m_process->state() != QProcess::NotRunning) ? m_process->processId() : 0;
    const qint64 probePid64 = (m_probeProcess && m_probeProcess->state() != QProcess::NotRunning) ? m_probeProcess->processId() : 0;
    if (mainPid64 <= 0 && probePid64 <= 0) return false;

    for (int pass = 0; pass < 2; ++pass) {
        QVector<DWORD> pids;
        if (mainPid64 > 0) {
            pids.append(collectDescendantPids(static_cast<DWORD>(mainPid64)));
        }
        if (probePid64 > 0) {
            const QVector<DWORD> probePids = collectDescendantPids(static_cast<DWORD>(probePid64));
            for (DWORD pp : probePids) {
                if (!pids.contains(pp)) {
                    pids.append(pp);
                }
            }
        }
        if (m_jobObject) {
            const QVector<DWORD> jobPids = collectJobPids(static_cast<HANDLE>(m_jobObject));
            for (DWORD jp : jobPids) {
                if (!pids.contains(jp)) {
                    pids.append(jp);
                }
            }
        }
        for (DWORD p : pids) {
            if (m_suspendedPids.contains(static_cast<unsigned long>(p))) {
                continue;
            }
            HANDLE hProcess = OpenProcess(PROCESS_SUSPEND_RESUME | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p);
            if (!hProcess) {
                continue;
            }
            if (g_NtSuspendProcess(hProcess) >= 0) {
                m_suspendedHandles.append(hProcess);
                m_suspendedPids.insert(static_cast<unsigned long>(p));
            } else {
                CloseHandle(hProcess);
            }
        }
    }
    return !m_suspendedHandles.isEmpty();
}

void ProcessRunner::releaseSuspendedHandles(bool resumeFirst) {
    initNtApis();
    for (int i = m_suspendedHandles.size() - 1; i >= 0; --i) {
        HANDLE hProcess = static_cast<HANDLE>(m_suspendedHandles[i]);
        if (hProcess) {
            if (resumeFirst && g_NtResumeProcess) {
                g_NtResumeProcess(hProcess);
            }
            CloseHandle(hProcess);
        }
    }
    m_suspendedHandles.clear();
    m_suspendedPids.clear();
}

void ProcessRunner::killProcessTree(unsigned long pid) {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe = { 0 };
    pe.dwSize = sizeof(pe);

    QList<DWORD> children;

    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (pe.th32ParentProcessID == pid) {
                children.append(pe.th32ProcessID);
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);

    for (DWORD childPid : children) {
        killProcessTree(childPid);
    }

    HANDLE hProcess = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (hProcess) {
        TerminateProcess(hProcess, 1);
        CloseHandle(hProcess);
    }
}
