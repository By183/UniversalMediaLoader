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

class QNetworkAccessManager;
class QNetworkReply;

class ProcessRunner : public QObject {
    Q_OBJECT

public:
    static constexpr qint64 kStaleStagingTtlSeconds = 7LL * 24 * 3600;
    static constexpr int kDefaultFfprobeTimeoutMs = 15000;

    explicit ProcessRunner(QObject *parent = nullptr);
    ~ProcessRunner();

    bool isRunning() const;
    bool isPaused() const { return m_isPaused; }
    qint64 processId() const;
    QString stagingDir() const { return m_stagingDir; }
    bool isCancelling() const { return m_isCancelling; }
    bool lastCancelCleanupOk() const { return m_lastCancelCleanupOk; }
    QString keptStagingDir() const { return m_keptStagingDir; }
    QString lastVerificationWarning() const { return m_lastVerificationWarning; }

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
    void onProbeProcessStarted();
    void onProbeProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProbeProcessErrorOccurred(QProcess::ProcessError error);
    void onProbeTimeout();
    void onFallbackHeadFinished();
    void onFallbackHeadTimeout();
    void onCancelWatchdog();
    void continueStagingRemoval();

private:
    enum class RunPhase {
        PrimaryYtDlp,
        FallbackPreflightHead,
        FallbackFullDownload,
        FallbackLocalFfmpeg
    };

    enum class ValidationOutcome {
        Valid,
        ProvenInvalid,
        CannotVerify
    };

    struct PendingValidationItem {
        QString stagedFile;
        QString archiveKey;
        double sourceDurationSec = -1.0;
    };

    void processLineBuffer(QString &buffer, bool isErrorStream);
    void collectPendingOutput();
    void registerSessionFile(const QString &path);
    QString resolveFfToolExecutable(const QString &exeName) const;
    ValidationOutcome validateThumbnailFile(const QString &stagedFile, QString *outReason) const;
    ValidationOutcome evaluateFfprobeOutput(int exitCode,
                                            QProcess::ExitStatus exitStatus,
                                            const QByteArray &stdoutBytes,
                                            const QByteArray &stderrBytes,
                                            double sourceDurationSec,
                                            QString *outReason) const;
    void applyValidationOutcome(const PendingValidationItem &item,
                                ValidationOutcome outcome,
                                const QString &reason);
    void enqueueOrValidateStagedFile(const PendingValidationItem &item);
    void startNextAsyncValidation();
    void attachProbeToJobAndResume();
    int effectiveFfprobeTimeoutMs() const;
    void processReportedFinishedFiles(bool isFinalFlush);
    void promotePendingDoneEntries();
    void promoteFinishedFilesOnCancel();
    void cleanupStagingOnError();
    void cleanupFallbackArtifactsInStaging(bool deleteTrimmedTarget);
    void removeZeroBytePartFilesInStaging();
    void releaseStagingLock();
    void finalizeSession(int exitCode, QProcess::ExitStatus exitStatus);
    void emitErrorAndFinish(const QString &message, int exitCode);
    bool suspendProcessTree();
    void releaseSuspendedHandles(bool resumeFirst);
    void killProcessTree(unsigned long parentPid);
    bool startSubprocessInJob(const QString &program, const QStringList &arguments);
    void attachToJobAndResume();
    bool canStartDirectMediaTrimFallback(int exitCode, QProcess::ExitStatus exitStatus) const;
    qint64 estimateTrimmedOutputBytes(qint64 sourceBytes) const;
    qint64 computeFallbackRequiredDiskBytes(qint64 sourceBytes) const;
    bool checkAvailableDiskSpaceForStage(qint64 requiredBytes, QString *outErrorMessage) const;
    void startFallbackPreflightHead();
    void cancelFallbackHeadRequest();
    void abortFallbackForInsufficientDisk(const QString &errorMessage);
    bool startFallbackFullDownload();
    bool startFallbackLocalFfmpeg();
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

    RunPhase m_runPhase = RunPhase::PrimaryYtDlp;
    bool m_phaseTransitionInProgress = false;
    QStringList m_originalArgs;
    QString m_targetUrl;
    QString m_relativeOutputTemplate;
    QString m_ffmpegLocationArg;
    bool m_hasCropSection = false;
    double m_cropStartSec = -1.0;
    double m_cropEndSec = -1.0;
    bool m_hadValidationFailure = false;
    QString m_validationFailureMessage;
    QString m_lastVerificationWarning;
    bool m_sawGenericExtractor = false;
    bool m_sawNonGenericExtractor = false;
    bool m_sawNonDirectProtocol = false;
    bool m_sawHttpError = false;
    bool m_sawFfmpegDownloaderFailure = false;
    QString m_fallbackFullSourcePath;
    QString m_fallbackTrimmedTargetPath;

    QProcess *m_probeProcess = nullptr;
    QTimer *m_probeTimeoutTimer = nullptr;
    QVector<PendingValidationItem> m_pendingValidations;
    QSet<QString> m_queuedValidationKeys;
    PendingValidationItem m_activeProbeItem;
    bool m_probeInFlight = false;
    bool m_inProbeStartCall = false;
    bool m_probeJobAttached = false;
    bool m_probeStartedSuspended = false;
    bool m_currentProbeTimedOut = false;
    int m_probePausedRemainingMs = 0;
    bool m_waitingForAsyncValidation = false;
    int m_pendingMainExitCode = 0;
    QProcess::ExitStatus m_pendingMainExitStatus = QProcess::NormalExit;
    double m_observedInputDurationSec = -1.0;

    QNetworkAccessManager *m_netManager = nullptr;
    QNetworkReply *m_headReply = nullptr;
    QTimer *m_headTimeoutTimer = nullptr;
    qint64 m_knownFallbackSourceBytes = -1;
    bool m_fallbackDiskAbortTriggered = false;
    QString m_fallbackDiskAbortError;
};

#endif // PROCESSRUNNER_H
