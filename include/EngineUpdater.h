#ifndef ENGINEUPDATER_H
#define ENGINEUPDATER_H

#include <QByteArray>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <functional>

class EngineUpdater : public QObject {
    Q_OBJECT

public:
    explicit EngineUpdater(QObject *parent = nullptr);
    ~EngineUpdater();

    bool isUpdating() const { return m_isUpdating; }
    bool isCancelling() const { return m_stage == Stage::Cancelling; }
    void startUpdate();

    // Optional overrides used by deterministic tests (default to app dir, official GitHub release, 20 s)
    void setTargetDir(const QString &dirPath);
    void setReleaseBaseUrl(const QUrl &baseUrl);
    void setVerifyTimeoutMs(int timeoutMs);
    void setDownloadActiveChecker(std::function<bool()> checker);
    void setSimulatedMaxDownloadBytesForTesting(qint64 maxBytes);

    // Restores yt-dlp.exe from a valid app-owned (.uml-bak/.uml-bak.N) or legacy (.bak/.bak.N)
    // backup ONLY when yt-dlp.exe is missing, 0 bytes, or structurally invalid.
    // Never overwrites a valid yt-dlp.exe, never deletes legacy .bak files, and renames any
    // non-empty invalid yt-dlp.exe aside to a unique filename before replacing it.
    static bool recoverFromBackupIfNeeded(const QString &targetDir, QString *recoveredFromOut = nullptr);

    static QString parseExpectedSha256(const QByteArray &sumsData,
                                       const QString &fileName = QStringLiteral("yt-dlp.exe"));

public slots:
    void cancelUpdate();

signals:
    void progressUpdated(qint64 bytesReceived, qint64 bytesTotal);
    void statusEmitted(const QString &status);
    void logEmitted(const QString &message);
    void finished(bool success, const QString &message);

private slots:
    void onDownloadProgress(qint64 bytesReceived, qint64 bytesTotal);
    void onReplyFinished();
    void onReadyRead();

private:
    enum class Stage {
        Idle,
        FetchingChecksums,
        DownloadingBinary,
        VerifyingBinary,
        Cancelling
    };

    QString effectiveTargetDir() const;
    QUrl effectiveReleaseBaseUrl() const;
    void startBinaryDownload();
    void handleChecksumsFinished();
    void handleBinaryFinished();
    void startVerifyBinary();
    void onVerifyProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onVerifyProcessError(QProcess::ProcessError error);
    void onVerifyTimeout();
    void tryFinishTimeoutVerify(int attempt);
    void trySwapWhenVerifyUnlocked(const QString &versionStr, bool verifyTimedOut, int attempt);
    void commitVerifiedBinarySwap(const QString &versionStr, bool verifyTimedOut);
    void tryCleanupCancelledVerify(int attempt);
    void failUpdate(const QString &message);

    QNetworkAccessManager *m_nam;
    QNetworkReply *m_reply;
    QFile *m_file;
    QProcess *m_verifyProcess;
    QTimer *m_verifyTimer;
    Stage m_stage;
    QByteArray m_checksumBuffer;
    QString m_expectedSha256;
    QString m_targetDirOverride;
    QUrl m_releaseBaseUrlOverride;
    int m_verifyTimeoutMs;
    QString m_tempFilePath;
    QString m_verifyFilePath;
    QString m_targetFilePath;
    QString m_initialTargetSha256;
    bool m_initialTargetExisted;
    bool m_isUpdating;
    bool m_writeError;
    bool m_verifyHandled;
    bool m_swapStarted;
    qint64 m_simulatedMaxDownloadBytes;
    qint64 m_downloadedBytesWritten;
    std::function<bool()> m_downloadActiveChecker;
};

#endif // ENGINEUPDATER_H
