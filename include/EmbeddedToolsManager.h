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
    static bool hasEmbeddedResources();
    static bool ensureToolsExtracted();
    static StartupToolsCheckResult ensureToolsAvailable(bool allowEmbedded = true);
    static bool extractResourceIfMissing(int resourceId, const QString &targetFilePath, QString *errorDetail = nullptr);

private:
    static QString resolveToolsDirPath();
    static bool areToolsAvailableOnSystem(const QString &toolsDir);
};

#endif // EMBEDDEDTOOLSMANAGER_H
