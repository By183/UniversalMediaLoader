#include <QApplication>
#include <QIcon>
#include <QMessageBox>
#include "MainWindow.h"
#include "EmbeddedToolsManager.h"
#include "AppVersion.h"

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    app.setApplicationVersion(QStringLiteral(UML_VERSION_STR));
    app.setWindowIcon(QIcon(":/icon.ico"));

    const StartupToolsCheckResult toolsCheck = EmbeddedToolsManager::ensureToolsAvailable();
    if (!toolsCheck.ok && qEnvironmentVariableIsEmpty("UML_SUPPRESS_STARTUP_WARNINGS")) {
        QMessageBox::warning(nullptr, toolsCheck.warningTitle, toolsCheck.warningMessage);
    }

    MainWindow window;
    window.show();

    return app.exec();
}
