#ifndef EMBEDDEDTOOLSMANAGER_H
#define EMBEDDEDTOOLSMANAGER_H

#include <QString>

struct StartupToolsCheckResult {
    bool ok = true;
    bool hadEmbeddedResources = false;
    bool extractionFailed = false;
    bool toolsFound = false;
    QString targetDir;
    QString errorDetail;
    QString warningTitle;
    QString warningMessage;
};

class EmbeddedToolsManager {
public:
    static QString getToolsDir();
    static QString peekToolsDirPath();
    static bool hasEmbeddedResources();
    static bool ensureToolsExtracted();
    static StartupToolsCheckResult ensureToolsAvailable(bool allowEmbedded = true);
    static bool extractResourceIfMissing(int resourceId, const QString &targetFilePath, QString *errorDetail = nullptr);
    static bool areToolsAvailableOnSystem(const QString &toolsDir = QString());

private:
    static QString resolveToolsDirPath();
};

#endif // EMBEDDEDTOOLSMANAGER_H
