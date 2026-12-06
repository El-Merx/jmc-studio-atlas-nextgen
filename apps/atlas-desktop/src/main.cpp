#include "AtlasMainWindow.hpp"

#include <QApplication>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setApplicationName("JMC Studio ATLAS");
    app.setOrganizationName("JMC Studio");
    app.setApplicationVersion("1.0.0");

    atlas::ui::AtlasMainWindow window;
    window.show();
    return app.exec();
}
