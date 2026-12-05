#include "ui/MainWindow.h"

#include <QApplication>
#include <QFileInfo>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("KaedeZip");
    app.setApplicationVersion("0.1.0");
    app.setOrganizationName("KaedeZip");

    kaedezip::MainWindow window;
    window.show();

    // Support opening a .zip file via command-line argument (e.g. Windows file association)
    const QStringList args = app.arguments();
    if (args.size() >= 2 && QFileInfo::exists(args.at(1))) {
        window.openArchive(args.at(1));
    }

    return app.exec();
}
