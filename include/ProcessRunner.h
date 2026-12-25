#ifndef PROCESSRUNNER_H
#define PROCESSRUNNER_H

#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QVector>
#include <QSet>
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
    void suspendProcessTree(unsigned long parentPid);
    void resumeProcessTree(unsigned long parentPid);
    void killProcessTree(unsigned long parentPid);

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
};

#endif // PROCESSRUNNER_H
