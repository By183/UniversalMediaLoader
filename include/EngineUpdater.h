#ifndef ENGINEUPDATER_H
#define ENGINEUPDATER_H

#include <QByteArray>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QString>
#include <QUrl>

class EngineUpdater : public QObject {
    Q_OBJECT

public:
    explicit EngineUpdater(QObject *parent = nullptr);
    ~EngineUpdater();

    bool isUpdating() const { return m_isUpdating; }
    void startUpdate();

    // Optional overrides used by deterministic tests (default to app dir, official GitHub release, 20 s)
    void setTargetDir(const QString &dirPath);
    void setReleaseBaseUrl(const QUrl &baseUrl);
    void setVerifyTimeoutMs(int timeoutMs);

    static QString parseExpectedSha256(const QByteArray &sumsData,
                                       const QString &fileName = QStringLiteral("yt-dlp.exe"));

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
        DownloadingBinary
    };

    QString effectiveTargetDir() const;
    QUrl effectiveReleaseBaseUrl() const;
    void startBinaryDownload();
    void handleChecksumsFinished();
    void handleBinaryFinished();
    bool verifyDownloadedBinary(const QString &binaryPath, QString &versionOut, QString &errorDetail) const;
    void failUpdate(const QString &message);

    QNetworkAccessManager *m_nam;
    QNetworkReply *m_reply;
    QFile *m_file;
    Stage m_stage;
    QByteArray m_checksumBuffer;
    QString m_expectedSha256;
    QString m_targetDirOverride;
    QUrl m_releaseBaseUrlOverride;
    int m_verifyTimeoutMs;
    QString m_tempFilePath;
    QString m_targetFilePath;
    bool m_isUpdating;
    bool m_writeError;
};

#endif // ENGINEUPDATER_H
