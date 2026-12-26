#ifndef PROCESSRUNNER_H
#define PROCESSRUNNER_H

#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QVector>
#include <QSet>
#include <QTimer>
#include <functional>
#include "ProgressParser.h"
#include "DownloadProgressAggregator.h"

class ProcessRunner : public QObject {
    Q_OBJECT

public:
    static constexpr qint64 kStaleStagingTtlSeconds = 7LL * 24 * 3600;

    explicit ProcessRunner(QObject *parent = nullptr);
    ~ProcessRunner();

    bool isRunning() const;
    bool isPaused() const { return m_isPaused; }
    qint64 processId() const;
    QString stagingDir() const { return m_stagingDir; }
    bool isCancelling() const { return m_isCancelling; }
    bool lastCancelCleanupOk() const { return m_lastCancelCleanupOk; }
    QString keptStagingDir() const { return m_keptStagingDir; }

    void startDownload(const QStringList &args,
                       const QString &outputDir,
                       const QString &jobKey = QString());
    bool pause();
    bool resume();
    void cancel();

    static int sweepStaleStagingDirs(const QString &outputDir,
                                     const QString &excludePrefix = QString(),
                                     qint64 maxAgeSeconds = kStaleStagingTtlSeconds);

signals:
    void progressUpdated(const ParsedProgress &progress);
    void logOutputEmitted(const QString &rawLine);
    void finished(bool success, int exitCode);
    void pauseStateChanged(bool isPaused);

private slots:
    void onReadyReadStandardOutput();
    void onReadyReadStandardError();
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProcessErrorOccurred(QProcess::ProcessError error);
    void onProcessStarted();
    void onCancelWatchdog();
    void continueStagingRemoval();

private:
    void processLineBuffer(QString &buffer, bool isErrorStream);
    void collectPendingOutput();
    void registerSessionFile(const QString &path);
    void processReportedFinishedFiles(bool isFinalFlush);
    void promotePendingDoneEntries();
    void cleanupStagingOnError();
    void releaseStagingLock();
    void finalizeSession(int exitCode, QProcess::ExitStatus exitStatus);
    void emitErrorAndFinish(const QString &message, int exitCode);
    bool suspendProcessTree();
    void releaseSuspendedHandles(bool resumeFirst);
    void killProcessTree(unsigned long parentPid);
    void attachToJobAndResume();
    void beginStagingRemoval(std::function<void(bool removed)> onDone);
    void finishStagingRemoval(bool removed);
    void emitFinished(bool success, int exitCode);

    QProcess *m_process;
    void *m_jobObject;
    void *m_stagingLockHandle;
    QString m_outputDir;
    QString m_stagingDir;
    QString m_effectiveStagingDir;
    QString m_doneManifestPath;
    QString m_archiveFilePath;
    qint64 m_doneReadOffset;
    int m_promotedCount;
    bool m_anyMoveFailed;
    bool m_sessionFinalized;
    QStringList m_failedMovePaths;
    QSet<QString> m_promotedSourceKeys;
    // Reported files inside the staging directory (used on error exit to prune cover/postprocessor temps).
    QSet<QString> m_createdFiles;
    QString m_stdoutBuffer;
    QString m_stderrBuffer;
    bool m_isPaused;
    bool m_isCancelled;
    bool m_isThumbnailMode;
    bool m_isAudioMode;
    bool m_isPlaylist;
    bool m_jsRuntimeHintEmitted;
    bool m_hasJsRuntimeForSession;
    bool m_sawYoutubeSession;
    bool m_sawHttp403;
    DownloadProgressAggregator m_aggregator;

    QVector<void*> m_suspendedHandles;
    QSet<unsigned long> m_suspendedPids;
    QTimer *m_cancelWatchdog = nullptr;
    int m_cancelWatchdogStage = 0;
    QTimer *m_removalTimer = nullptr;
    int m_removalAttempts = 0;
    bool m_removalLockReleased = false;
    std::function<void(bool)> m_removalDone;
    bool m_jobAttached = false;
    bool m_startedSuspended = false;
    bool m_isCancelling = false;
    bool m_cleanupInProgress = false;
    bool m_forceKeepStaging = false;
    bool m_destroying = false;
    bool m_lastCancelCleanupOk = true;
    QString m_keptStagingDir;
};

#endif // PROCESSRUNNER_H
