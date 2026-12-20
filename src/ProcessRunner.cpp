#include "ProcessRunner.h"
#include "CommandBuilder.h"
#include <QDir>
#include <QFileInfo>
#include <QThread>
#include <QSet>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <windows.h>
#include <tlhelp32.h>

typedef LONG (NTAPI *pfnNtSuspendProcess)(HANDLE ProcessHandle);
typedef LONG (NTAPI *pfnNtResumeProcess)(HANDLE ProcessHandle);

static pfnNtSuspendProcess g_NtSuspendProcess = nullptr;
static pfnNtResumeProcess g_NtResumeProcess = nullptr;

static double parseTimeToSecondsHelper(const QString &tsStr) {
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

static void initNtApis() {
    if (!g_NtSuspendProcess) {
        HMODULE hNtdll = GetModuleHandleW(L"ntdll.dll");
        if (hNtdll) {
            g_NtSuspendProcess = (pfnNtSuspendProcess)GetProcAddress(hNtdll, "NtSuspendProcess");
            g_NtResumeProcess = (pfnNtResumeProcess)GetProcAddress(hNtdll, "NtResumeProcess");
        }
    }
}

static QString decodeProcessOutput(const QByteArray &data) {
    QString utf8Str = QString::fromUtf8(data);
    if (!utf8Str.contains(QChar(0xFFFD))) {
        return utf8Str;
    }
    return QString::fromLocal8Bit(data);
}

static bool tryRemoveFileWithRetry(const QString &filePath) {
    if (!QFile::exists(filePath)) return true;

    for (int attempt = 1; attempt <= 10; ++attempt) {
        if (QFile::remove(filePath)) {
            return true;
        }
        QThread::msleep(150);
    }
    return false;
}

// ---- File tracking used by cleanup -------------------------------------------------------
// yt-dlp prints the final path of every file it creates. Cleanup relies exclusively on these
// reported paths plus their well-known temporary siblings, so it can never touch files that do
// not belong to the current download: no directory globbing, no modification-time heuristics.

// Absolute, '/'-separated form of a path printed by yt-dlp
static QString normalizeReportedPath(const QString &path) {
    QString normalized = QDir::cleanPath(QDir::fromNativeSeparators(path));
    if (QFileInfo(normalized).isAbsolute()) {
        return normalized;
    }
    // yt-dlp inherits our working directory
    return QDir::cleanPath(QDir(QDir::currentPath()).filePath(normalized));
}

// Case-insensitive identity of a path (NTFS is case-insensitive)
static QString pathKey(const QString &path) {
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).toCaseFolded();
}

static bool isStandaloneImage(const QString &path) {
    static const QStringList imageSuffixes = {"jpg", "jpeg", "png", "webp"};
    return imageSuffixes.contains(QFileInfo(path).suffix(), Qt::CaseInsensitive);
}

static bool isPathInsideDir(const QString &absPath, const QString &dir) {
    QString prefix = QDir::cleanPath(QDir(QDir::fromNativeSeparators(dir)).absolutePath());
    if (!prefix.endsWith('/')) {
        prefix += '/';
    }
    return absPath.compare(prefix, Qt::CaseInsensitive) == 0
        || absPath.startsWith(prefix, Qt::CaseInsensitive);
}

// Every file a yt-dlp output line announces it creates or rewrites in this session:
//  - "[download] Destination: X", "[ExtractAudio] Destination: X", "...; Destination: X"
//  - "[info] Writing video thumbnail [N] to: X"
//  - "[Merger] Merging formats into \"X\""
//  - thumbnail/embed steps: "Converting thumbnail \"A\" to <ext>" and "Correcting thumbnail
//    \"A\" extension to <ext>" (the result is A with another extension), "Adding thumbnail to
//    \"X\"", "Adding metadata to \"X\"", "Re-encoding \"X\" ..."
// Files that are only mentioned as already downloaded are deliberately not matched.
static QStringList reportedFilePaths(const QString &line) {
    static QRegularExpression rxDestination(R"re(\bDestination:\s*(.+)$)re");
    static QRegularExpression rxWritingThumbnail(
        R"re(\bWriting\s+\S+(?:\s+\S+)?\s+thumbnail(?:\s+\S+)?\s+to:\s*(.+)$)re",
        QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression rxMerging(R"re(Merging\s+formats\s+into\s+"([^"]+)")re", QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression rxThumbnailConvert(R"re((?:Converting|Correcting)\s+thumbnail\s+"([^"]+)"\s+(?:to|extension\s+to)\s+(\w+))re", QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression rxInPlace(R"re((?:Adding|Embedding)\s+(?:thumbnail|metadata|subtitles|chapters)\s+(?:to|in)\s+"([^"]+)")re", QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression rxReencode(R"re(Re-encoding\s+"([^"]+)")re", QRegularExpression::CaseInsensitiveOption);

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

// Post-processor temporary files yt-dlp creates next to a final file: "<name>.temp.<ext>" and
// "<name>.keyframes.temp.<ext>".
static QStringList postProcessorTempSiblings(const QString &finalPath) {
    const QFileInfo info(finalPath);
    QStringList siblings;
    if (!info.suffix().isEmpty()) {
        for (const QString &inserted : {QStringLiteral("temp"), QStringLiteral("keyframes.temp")}) {
            siblings << info.path() + '/' + info.completeBaseName() + '.' + inserted + '.' + info.suffix();
        }
    }
    return siblings;
}

// Temporary files yt-dlp creates next to a final file while producing it: "<final>.part",
// "<final>.ytdl", "<final>.part-Frag<N>" (HLS/DASH fragments) and the "<name>.temp.<ext>" /
// "<name>.keyframes.temp.<ext>" outputs of its ffmpeg post-processors.
static QStringList knownTempSiblings(const QString &finalPath) {
    const QFileInfo info(finalPath);
    QStringList siblings;
    for (const QString &suffix : {QStringLiteral("part"), QStringLiteral("ytdl"), QStringLiteral("temp")}) {
        siblings << finalPath + '.' + suffix;
    }
    siblings << postProcessorTempSiblings(finalPath);

    // Matched by plain prefix on purpose: file names often contain glob metacharacters ("[1080p]")
    const QString fragmentPrefix = info.fileName() + ".part-Frag";
    const QDir dir(info.path());
    const QStringList fileNames = dir.entryList(QDir::Files);
    for (const QString &name : fileNames) {
        if (name.startsWith(fragmentPrefix)) {
            siblings << dir.filePath(name);
        }
    }
    return siblings;
}

static const QString kMissingJsRuntimeHint = QStringLiteral(
    "Не найден Node.js или Deno: часть видео с YouTube может не скачаться (ошибка 403). "
    "Установите Node.js с nodejs.org и перезапустите программу.");

ProcessRunner::ProcessRunner(QObject *parent)
    : QObject(parent), m_process(new QProcess(this)), m_jobObject(nullptr), m_isPaused(false), m_isCancelled(false), m_isThumbnailMode(false), m_isPlaylist(false), m_jsRuntimeHintEmitted(false), m_hasJsRuntimeForSession(false), m_sawYoutubeSession(false), m_sawHttp403(false)
{
    m_process->setProcessChannelMode(QProcess::SeparateChannels);

    connect(m_process, &QProcess::readyReadStandardOutput, this, &ProcessRunner::onReadyReadStandardOutput);
    connect(m_process, &QProcess::readyReadStandardError, this, &ProcessRunner::onReadyReadStandardError);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, &ProcessRunner::onProcessFinished);
}

ProcessRunner::~ProcessRunner() {
    if (m_process && m_process->state() != QProcess::NotRunning) {
        cancel();
    }
    if (m_jobObject) {
        CloseHandle((HANDLE)m_jobObject);
        m_jobObject = nullptr;
    }
}

bool ProcessRunner::isRunning() const {
    return m_process && m_process->state() != QProcess::NotRunning;
}

qint64 ProcessRunner::processId() const {
    return m_process ? m_process->processId() : 0;
}

void ProcessRunner::startDownload(const QStringList &args, const QString &outputDir) {
    if (isRunning()) return;

    m_outputDir = outputDir;
    m_createdFiles.clear();
    // Files present before yt-dlp starts are never deleted, even if yt-dlp later names one of them
    // (e.g. "has already been downloaded" followed by "Adding thumbnail to").
    m_preexistingFiles.clear();
    if (!outputDir.isEmpty()) {
        const QFileInfoList existing = QDir(outputDir).entryInfoList(QDir::Files | QDir::Hidden | QDir::System);
        for (const QFileInfo &fi : existing) {
            m_preexistingFiles.insert(pathKey(fi.absoluteFilePath()));
        }
    }
    m_isPaused = false;
    m_isCancelled = false;
    m_isThumbnailMode = args.contains("--skip-download");
    m_isPlaylist = false;
    m_jsRuntimeHintEmitted = false;
    m_hasJsRuntimeForSession = args.contains(QStringLiteral("--js-runtimes")) || CommandBuilder::hasDetectedJsRuntime();
    m_sawYoutubeSession = false;
    for (const QString &arg : args) {
        if (arg.contains(QStringLiteral("youtube.com"), Qt::CaseInsensitive) ||
            arg.contains(QStringLiteral("youtu.be"), Qt::CaseInsensitive)) {
            m_sawYoutubeSession = true;
            break;
        }
    }
    m_sawHttp403 = false;
    m_currentPlaylistItemFiles.clear();
    m_aggregator.reset();

    bool isAudioOnly = args.contains("-x") || args.contains("--audio-format");
    m_aggregator.setAudioOnly(isAudioOnly);

    // Extract crop range directly from command arguments
    for (int i = 0; i < args.size(); ++i) {
        if (args[i] == "--download-sections" && i + 1 < args.size()) {
            QString spec = args[i + 1];
            static QRegularExpression rxSec(R"(\*(\S+)-(\S+))");
            QRegularExpressionMatch m = rxSec.match(spec);
            if (m.hasMatch()) {
                double start = parseTimeToSecondsHelper(m.captured(1));
                double end = parseTimeToSecondsHelper(m.captured(2));
                if (start >= 0 && end > start) {
                    m_aggregator.setCropRange(start, end);
                }
            }
        }
    }

    m_stdoutBuffer.clear();
    m_stderrBuffer.clear();

    if (args.isEmpty()) return;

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

    int oIndex = args.indexOf("-o");
    if (oIndex >= 0 && oIndex + 1 < args.size()) {
        QString tmpl = args[oIndex + 1];
        if (!tmpl.contains("%(")) {
            // Only register an exact output template when the target does not already exist on
            // disk; a pre-existing user file must survive if the download is cancelled.
            if (!QFileInfo::exists(tmpl)) {
                registerSessionFile(tmpl);
            }
        }
    }

    QString program = args.first();
    QStringList arguments = args.mid(1);

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("PYTHONIOENCODING", "utf-8");
    env.insert("PYTHONUTF8", "1");
    m_process->setProcessEnvironment(env);

    m_process->start(program, arguments);

    // Immediately close stdin so non-interactive subprocesses (ffmpeg) never wait for stdin
    m_process->closeWriteChannel();

    if (m_jobObject && m_process->waitForStarted(1000)) {
        HANDLE hProcess = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(m_process->processId()));
        if (hProcess) {
            AssignProcessToJobObject((HANDLE)m_jobObject, hProcess);
            CloseHandle(hProcess);
        }
    }
}

bool ProcessRunner::pause() {
    if (!isRunning() || m_isPaused) return false;

    qint64 pid = processId();
    if (pid <= 0) return false;

    suspendProcessTree(static_cast<unsigned long>(pid));
    m_isPaused = true;
    emit pauseStateChanged(true);

    ParsedProgress prog;
    prog.statusMessage = "⏸  Загрузка приостановлена";
    emit progressUpdated(prog);

    return true;
}

bool ProcessRunner::resume() {
    if (!isRunning() || !m_isPaused) return false;

    qint64 pid = processId();
    if (pid <= 0) return false;

    resumeProcessTree(static_cast<unsigned long>(pid));
    m_isPaused = false;
    emit pauseStateChanged(false);

    ParsedProgress prog;
    prog.statusMessage = "▶  Загрузка возобновлена";
    emit progressUpdated(prog);

    return true;
}

void ProcessRunner::cancel() {
    if (!isRunning() && !m_isPaused) return;

    m_isCancelled = true;

    qint64 pid = processId();
    if (pid > 0) {
        resumeProcessTree(static_cast<unsigned long>(pid));
        QThread::msleep(50);
    }

    if (m_jobObject) {
        TerminateJobObject((HANDLE)m_jobObject, 1);
        CloseHandle((HANDLE)m_jobObject);
        m_jobObject = nullptr;
    }

    if (pid > 0) {
        killProcessTree(static_cast<unsigned long>(pid));
    }

    if (m_process->state() != QProcess::NotRunning) {
        if (!m_process->waitForFinished(3000)) {
            m_process->kill();
            m_process->waitForFinished(1000);
        }
    }

    QThread::msleep(150);

    // Make sure every line yt-dlp printed was parsed before deciding what to delete
    collectPendingOutput();
    cleanupTempFiles();

    m_isPaused = false;
    emit pauseStateChanged(false);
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
    if (path.isEmpty()) return;

    const QString absPath = normalizeReportedPath(path);
    // Whatever yt-dlp reports outside the output directory was not created by this download
    if (!isPathInsideDir(absPath, m_outputDir)) return;

    m_createdFiles.insert(absPath);
    m_currentPlaylistItemFiles.insert(absPath);
}

bool ProcessRunner::isPreexistingFile(const QString &path) const {
    return m_preexistingFiles.contains(pathKey(path));
}

void ProcessRunner::deleteSessionFiles(const QSet<QString> &paths) {
    for (const QString &filePath : paths) {
        // NEVER delete preview files explicitly downloaded by the user (_preview)
        if (QFileInfo(filePath).fileName().contains("_preview", Qt::CaseInsensitive)) {
            continue;
        }
        if (isPreexistingFile(filePath)) {
            continue;
        }
        if (!QFile::exists(filePath)) {
            continue;
        }

        if (tryRemoveFileWithRetry(filePath)) {
            emit logOutputEmitted(QString("🗑  Удален временный файл: %1").arg(QFileInfo(filePath).fileName()));
        } else {
            emit logOutputEmitted(QString("⚠  Не удалось удалить заблокированный файл: %1").arg(QFileInfo(filePath).fileName()));
        }
    }
}

void ProcessRunner::cleanupAudioCoverTempFiles() {
    // Delete only standalone image files yt-dlp reported in this session (thumbnail/cover
    // leftovers of audio and video downloads). Files it never reported are never touched.
    QSet<QString> images;
    for (const QString &reportedPath : m_createdFiles) {
        if (isStandaloneImage(reportedPath)) {
            images.insert(reportedPath);
        }
    }
    deleteSessionFiles(images);
}

// yt-dlp exited with an error (not user cancel). Keep complete outputs and download resume/reuse
// state (*.part, *.ytdl, *.part-Frag*, and intermediate *.fNNN streams) so a retry does not lose
// multi-GB VOD progress. Remove only post-processor temporaries (*.temp.<ext>,
// *.keyframes.temp.<ext>) and standalone thumbnail/cover images (never in thumbnail/preview mode).
void ProcessRunner::cleanupFailedSessionFiles() {
    if (m_outputDir.isEmpty()) return;

    QSet<QString> filesToDelete;
    for (const QString &reportedPath : m_createdFiles) {
        for (const QString &sibling : postProcessorTempSiblings(reportedPath)) {
            filesToDelete.insert(sibling);
        }
        if (!m_isThumbnailMode && isStandaloneImage(reportedPath)) {
            filesToDelete.insert(reportedPath);
        }
    }
    deleteSessionFiles(filesToDelete);
}

void ProcessRunner::cleanupTempFiles() {
    if (m_outputDir.isEmpty()) return;

    // Only files yt-dlp itself reported may be removed. For a playlist that is the item being
    // downloaded (finished items are kept), otherwise everything reported in this session.
    const QSet<QString> reported = m_isPlaylist ? m_currentPlaylistItemFiles : m_createdFiles;

    QSet<QString> filesToDelete;
    for (const QString &reportedPath : reported) {
        filesToDelete.insert(reportedPath);
        for (const QString &sibling : knownTempSiblings(reportedPath)) {
            filesToDelete.insert(sibling);
        }
    }

    deleteSessionFiles(filesToDelete);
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

        static QRegularExpression rxPlayItem(R"(\[download\]\s+Downloading\s+(?:video|item|file)\s+(\d+)\s+of\s+(\d+))", QRegularExpression::CaseInsensitiveOption);
        QRegularExpressionMatch playMatch = rxPlayItem.match(line);
        if (playMatch.hasMatch()) {
            m_isPlaylist = true;
            m_currentPlaylistItemFiles.clear();
        }

        // Remember every file yt-dlp reports for this session - cleanup may delete nothing else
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
    // Read and parse everything yt-dlp wrote before it exited, so cleanup knows every reported file
    collectPendingOutput();

    bool wasCancelled = m_isCancelled;
    m_isPaused = false;
    emit pauseStateChanged(false);

    if (wasCancelled) {
        cleanupTempFiles();
        if (!m_isThumbnailMode) {
            cleanupAudioCoverTempFiles();
        }
        emit finished(false, -1);
    } else {
        bool success = (exitStatus == QProcess::NormalExit && exitCode == 0);
        if (success) {
            if (!m_isThumbnailMode) {
                // Clean up standalone image cover files created during audio/video downloads
                cleanupAudioCoverTempFiles();
            }
        } else {
            cleanupFailedSessionFiles();
            if (!m_jsRuntimeHintEmitted && m_sawYoutubeSession && m_sawHttp403 && !m_hasJsRuntimeForSession) {
                m_jsRuntimeHintEmitted = true;
                emit logOutputEmitted(kMissingJsRuntimeHint);
            }
        }
        emit finished(success, exitCode);
    }
}

void ProcessRunner::suspendProcessTree(unsigned long pid) {
    initNtApis();
    if (!g_NtSuspendProcess) return;

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe = { 0 };
    pe.dwSize = sizeof(pe);

    QList<DWORD> pids;
    pids.append(pid);

    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (pe.th32ParentProcessID == pid) {
                pids.append(pe.th32ProcessID);
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);

    for (DWORD p : pids) {
        HANDLE hProcess = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, p);
        if (hProcess) {
            g_NtSuspendProcess(hProcess);
            CloseHandle(hProcess);
        }
    }
}

void ProcessRunner::resumeProcessTree(unsigned long pid) {
    initNtApis();
    if (!g_NtResumeProcess) return;

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe = { 0 };
    pe.dwSize = sizeof(pe);

    QList<DWORD> pids;
    pids.append(pid);

    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (pe.th32ParentProcessID == pid) {
                pids.append(pe.th32ProcessID);
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);

    for (DWORD p : pids) {
        HANDLE hProcess = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, p);
        if (hProcess) {
            g_NtResumeProcess(hProcess);
            CloseHandle(hProcess);
        }
    }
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
