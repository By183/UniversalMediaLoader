#ifndef PROCESSRUNNER_H
#define PROCESSRUNNER_H

#include <QObject>
#include <QProcess>
#include <QVector>
#include <QSet>
#include "ProgressParser.h"
#include "DownloadProgressAggregator.h"

class ProcessRunner : public QObject {
    Q_OBJECT

public:
    explicit ProcessRunner(QObject *parent = nullptr);
    ~ProcessRunner();

    bool isRunning() const;
    bool isPaused() const { return m_isPaused; }
    qint64 processId() const;

    void startDownload(const QStringList &args, const QString &outputDir);
    bool pause();
    bool resume();
    void cancel();

signals:
    void progressUpdated(const ParsedProgress &progress);
    void logOutputEmitted(const QString &rawLine);
    void finished(bool success, int exitCode);
    void pauseStateChanged(bool isPaused);

private slots:
    void onReadyReadStandardOutput();
    void onReadyReadStandardError();
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);

private:
    void processLineBuffer(QString &buffer, bool isErrorStream);
    void collectPendingOutput();
    void registerSessionFile(const QString &path);
    void deleteSessionFiles(const QSet<QString> &paths);
    void cleanupTempFiles();
    void cleanupAudioCoverTempFiles();
    void cleanupFailedSessionFiles();
    bool isPreexistingFile(const QString &path) const;
    QVector<unsigned long> getProcessTreePids(unsigned long parentPid);
    void suspendProcessTree(unsigned long parentPid);
    void resumeProcessTree(unsigned long parentPid);
    void killProcessTree(unsigned long parentPid);

    QProcess *m_process;
    void *m_jobObject;
    QString m_outputDir;
    // Absolute paths of the files yt-dlp reported creating in this session (Destination, Merger,
    // ExtractAudio, thumbnail/embed steps). Cleanup may only ever touch these and their temp siblings.
    QSet<QString> m_createdFiles;
    // Case-folded paths of files that were in the output dir before yt-dlp started; never deleted
    QSet<QString> m_preexistingFiles;
    QString m_stdoutBuffer;
    QString m_stderrBuffer;
    bool m_isPaused;
    bool m_isCancelled;
    bool m_isThumbnailMode;
    bool m_isPlaylist;
    bool m_jsRuntimeHintEmitted;
    bool m_hasJsRuntimeForSession;
    bool m_sawYoutubeSession;
    bool m_sawHttp403;
    // Subset of m_createdFiles belonging to the playlist item being downloaded right now
    QSet<QString> m_currentPlaylistItemFiles;
    DownloadProgressAggregator m_aggregator;
};

#endif // PROCESSRUNNER_H
