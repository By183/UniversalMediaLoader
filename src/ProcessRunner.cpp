#include "ProcessRunner.h"
#include "CommandBuilder.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <QUrl>
#include <windows.h>
#include <tlhelp32.h>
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
const QString kArchiveFileName = QStringLiteral(".uml.archive");

double parseTimeToSecondsHelper(const QString &tsStr) {
    if (tsStr.trimmed().isEmpty()) return -1.0;
    QString str = tsStr.trimmed();

    if (!str.contains(':')) {
        bool ok = false;
        double mins = str.toDouble(&ok);
        if (ok && mins >= 0) {
            return mins * 60.0;
        }
        return -1.0;
    }

    QStringList parts = str.split(':');
    if (parts.size() == 3) {
        return parts[0].toDouble() * 3600.0 + parts[1].toDouble() * 60.0 + parts[2].toDouble();
    }
    if (parts.size() == 2) {
        return parts[0].toDouble() * 60.0 + parts[1].toDouble();
    }
    return -1.0;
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

    if (trimmed.startsWith(QLatin1Char('['))) {
        parseJsonArray(trimmed.toUtf8());
        return out;
    }

    out.filePaths.append(trimmed);
    return out;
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
      m_removalTimer(new QTimer(this))
{
    m_process->setProcessChannelMode(QProcess::SeparateChannels);

    m_cancelWatchdog->setSingleShot(true);
    connect(m_cancelWatchdog, &QTimer::timeout, this, &ProcessRunner::onCancelWatchdog);

    m_removalTimer->setSingleShot(true);
    connect(m_removalTimer, &QTimer::timeout, this, &ProcessRunner::continueStagingRemoval);

    connect(m_process, &QProcess::started, this, &ProcessRunner::onProcessStarted);
    connect(m_process, &QProcess::readyReadStandardOutput, this, &ProcessRunner::onReadyReadStandardOutput);
    connect(m_process, &QProcess::readyReadStandardError, this, &ProcessRunner::onReadyReadStandardError);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, &ProcessRunner::onProcessFinished);
    connect(m_process, &QProcess::errorOccurred, this, &ProcessRunner::onProcessErrorOccurred);
}

ProcessRunner::~ProcessRunner() {
    blockSignals(true);
    m_destroying = true;
    if (m_cancelWatchdog) m_cancelWatchdog->stop();
    if (m_removalTimer) m_removalTimer->stop();
    releaseSuspendedHandles(true);
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_isCancelled = true;
        const qint64 pid = processId();
        if (m_jobObject) {
            TerminateJobObject(static_cast<HANDLE>(m_jobObject), 1);
        }
        if (pid > 0) {
            killProcessTree(static_cast<unsigned long>(pid));
        }
        m_process->kill();
        m_process->waitForFinished(3000);
    }
    if (!m_sessionFinalized) {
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
    return (m_process && m_process->state() != QProcess::NotRunning) || m_cleanupInProgress;
}

qint64 ProcessRunner::processId() const {
    return m_process ? m_process->processId() : 0;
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
        if (!arg.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) &&
            !arg.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
            continue;
        }
        const QString host = QUrl(arg).host().toLower();
        if (host == QStringLiteral("youtube.com") || host.endsWith(QStringLiteral(".youtube.com")) ||
            host == QStringLiteral("youtu.be") || host.endsWith(QStringLiteral(".youtu.be"))) {
            m_sawYoutubeSession = true;
            break;
        }
    }
    m_sawHttp403 = false;
    m_aggregator.reset();
    m_aggregator.setAudioOnly(m_isAudioMode);

    // Extract crop range directly from command arguments
    for (int i = 0; i < args.size(); ++i) {
        if (args[i] == QStringLiteral("--download-sections") && i + 1 < args.size()) {
            QString spec = args[i + 1];
            static QRegularExpression rxSec(R"(\*(\S+)-(\S+))");
            QRegularExpressionMatch m = rxSec.match(spec);
            if (m.hasMatch()) {
                double start = parseTimeToSecondsHelper(m.captured(1));
                double end = parseTimeToSecondsHelper(m.captured(2));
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
        }

        const QString effDonePath = QDir::toNativeSeparators(QDir(m_effectiveStagingDir).filePath(kDoneFileName));
        const QString effArchivePath = QDir::toNativeSeparators(QDir(m_effectiveStagingDir).filePath(kArchiveFileName));
        const QString printSpec = m_isThumbnailMode
            ? QStringLiteral("after_video:%(extractor)s %(id)s\t%(thumbnails.:.filepath)j")
            : QStringLiteral("after_move:filepath");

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

    initNtApis();
    m_startedSuspended = (g_NtResumeProcess != nullptr) && (m_jobObject != nullptr);
    if (m_startedSuspended) {
        m_process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) {
            a->flags |= CREATE_SUSPENDED;
        });
    } else {
        m_process->setCreateProcessArgumentsModifier({});
    }

    m_process->start(program, arguments);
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

    if (m_process->state() == QProcess::NotRunning && !m_sessionFinalized) {
        // Process failed to start (e.g. missing yt-dlp.exe): release lock and remove empty staging dir
        releaseStagingLock();
        if (!m_stagingDir.isEmpty() && !hasResumableStagingPayload(m_stagingDir, m_archiveFilePath)) {
            removeStagingDirectorySafe(m_stagingDir, m_outputDir, true);
        }
        m_sessionFinalized = true;
    }
}

void ProcessRunner::onProcessStarted() {
    attachToJobAndResume();
}

void ProcessRunner::attachToJobAndResume() {
    if (m_jobAttached) return;
    const qint64 pid64 = processId();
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

bool ProcessRunner::pause() {
    if (m_process->state() == QProcess::NotRunning || m_isPaused || m_isCancelling || m_cleanupInProgress) {
        return false;
    }
    if (!suspendProcessTree()) {
        releaseSuspendedHandles(true);
        return false;
    }

    m_isPaused = true;
    emit pauseStateChanged(true);

    ParsedProgress prog;
    prog.statusMessage = "⏸  Загрузка приостановлена";
    emit progressUpdated(prog);

    return true;
}

bool ProcessRunner::resume() {
    if (m_process->state() == QProcess::NotRunning || !m_isPaused) return false;

    releaseSuspendedHandles(true);
    m_isPaused = false;
    emit pauseStateChanged(false);

    ParsedProgress prog;
    prog.statusMessage = "▶  Загрузка возобновлена";
    emit progressUpdated(prog);

    return true;
}

void ProcessRunner::cancel() {
    if (m_isCancelling || m_cleanupInProgress || m_sessionFinalized) return;
    if (m_process->state() == QProcess::NotRunning && !m_isPaused) return;

    m_isCancelled = true;
    m_isCancelling = true;
    releaseSuspendedHandles(true);
    m_isPaused = false;

    const qint64 pid = processId();
    if (m_jobObject) {
        TerminateJobObject(static_cast<HANDLE>(m_jobObject), 1);
    }
    if (pid > 0) {
        killProcessTree(static_cast<unsigned long>(pid));
    }
    if (m_process->state() != QProcess::NotRunning) {
        m_process->kill();
    }

    m_cancelWatchdogStage = 0;
    m_cancelWatchdog->start(3000);

    if (m_process->state() == QProcess::NotRunning) {
        QTimer::singleShot(0, this, [this]() {
            finalizeSession(-1, QProcess::CrashExit);
        });
    }
}

void ProcessRunner::onCancelWatchdog() {
    if (m_sessionFinalized) return;
    if (m_cancelWatchdogStage == 0) {
        m_cancelWatchdogStage = 1;
        const qint64 pid = processId();
        if (m_jobObject) {
            TerminateJobObject(static_cast<HANDLE>(m_jobObject), 1);
        }
        if (pid > 0) {
            killProcessTree(static_cast<unsigned long>(pid));
        }
        if (m_process->state() != QProcess::NotRunning) {
            m_process->kill();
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
    if (!m_stdoutBuffer.trimmed().isEmpty()) {
        processLineBuffer(m_stdoutBuffer, false);
    }
    if (!m_stderrBuffer.trimmed().isEmpty()) {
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
        for (const QString &rawPath : parsed.filePaths) {
            const QString stagedFile = resolveReportedStagedFile(rawPath, m_stagingDir, m_effectiveStagingDir);
            if (stagedFile.isEmpty()) {
                continue;
            }
            const QString srcKey = pathKey(stagedFile);
            if (m_promotedSourceKeys.contains(srcKey)) {
                continue;
            }
            QString movedTo;
            if (moveStagedFileNoOverwrite(stagedFile, m_outputDir, &movedTo)) {
                m_promotedSourceKeys.insert(srcKey);
                ++m_promotedCount;
                if (m_isThumbnailMode && !parsed.archiveKey.isEmpty()) {
                    appendUtf8LineWin32(m_archiveFilePath, parsed.archiveKey);
                }
            } else {
                m_anyMoveFailed = true;
                if (!m_failedMovePaths.contains(stagedFile, Qt::CaseInsensitive)) {
                    m_failedMovePaths.append(stagedFile);
                }
            }
        }
    }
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

        // Intercept yt-dlp's internal --print-to-file announcement for .uml.done:
        // promote the newly finished item immediately and keep internal bookkeeping out of UI/progress.
        if (!m_doneManifestPath.isEmpty() &&
            line.contains(kDoneFileName, Qt::CaseInsensitive) &&
            line.contains(QStringLiteral("Writing"), Qt::CaseInsensitive)) {
            processReportedFinishedFiles(false);
            continue;
        }

        static QRegularExpression rxPlayItem(R"(\[download\]\s+Downloading\s+(?:video|item|file)\s+(\d+)\s+of\s+(\d+))", QRegularExpression::CaseInsensitiveOption);
        QRegularExpressionMatch playMatch = rxPlayItem.match(line);
        if (playMatch.hasMatch()) {
            m_isPlaylist = true;
            processReportedFinishedFiles(false);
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
    finalizeSession(exitCode, exitStatus);
}

void ProcessRunner::onProcessErrorOccurred(QProcess::ProcessError error) {
    if (error == QProcess::FailedToStart && !m_sessionFinalized) {
        releaseStagingLock();
        if (!m_stagingDir.isEmpty() && !hasResumableStagingPayload(m_stagingDir, m_archiveFilePath)) {
            removeStagingDirectorySafe(m_stagingDir, m_outputDir, true);
        }
        m_sessionFinalized = true;
    }
}

void ProcessRunner::finalizeSession(int exitCode, QProcess::ExitStatus exitStatus) {
    if (m_sessionFinalized) {
        return;
    }
    m_sessionFinalized = true;
    m_cleanupInProgress = true;
    if (m_cancelWatchdog) {
        m_cancelWatchdog->stop();
    }
    releaseSuspendedHandles(true);

    // Drain any remaining stdout/stderr and promote any finished results recorded in .uml.done
    collectPendingOutput();
    processReportedFinishedFiles(true);

    const bool wasCancelled = m_isCancelled;
    m_isPaused = false;
    emit pauseStateChanged(false);

    // 1. Mandatory Rule #1: NEVER delete staging if any finished result failed to move.
    if (m_anyMoveFailed) {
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

    // 2. User cancel: already-finished playlist items were moved above; delete ONLY this staging folder.
    if (wasCancelled) {
        if (m_jobObject) {
            TerminateJobObject(static_cast<HANDLE>(m_jobObject), 1);
            CloseHandle(static_cast<HANDLE>(m_jobObject));
            m_jobObject = nullptr;
        }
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
        // Mandatory Rule #2: exit code 0 with zero finished results is NOT success.
        if (!m_outputDir.isEmpty() && m_promotedCount == 0) {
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

    // 4. Non-cancel error exit: clean non-resumable temps/covers inside staging, keep staging if resumable.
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
    const qint64 rootPid64 = processId();
    if (rootPid64 <= 0) return false;
    const DWORD rootPid = static_cast<DWORD>(rootPid64);

    for (int pass = 0; pass < 2; ++pass) {
        QVector<DWORD> pids = collectDescendantPids(rootPid);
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
