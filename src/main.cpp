#include <QApplication>
#include <QIcon>
#include "MainWindow.h"
#include "EmbeddedToolsManager.h"
#include "AppVersion.h"

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    app.setApplicationVersion(QStringLiteral(UML_VERSION_STR));
    app.setWindowIcon(QIcon(":/icon.ico"));

    EmbeddedToolsManager::ensureToolsExtracted();

    MainWindow window;
    window.show();

    return app.exec();
}
