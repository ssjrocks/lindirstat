#include "cli.h"
#include "core/helper.h"
#include <QCoreApplication>
#include <clocale>
#include <cstring>

int gui(int argc, char **argv);

int main(int argc, char **argv) {
    QCoreApplication::setApplicationName("lindirstat");
    QCoreApplication::setApplicationVersion(LINDIRSTAT_VERSION);
    if (argc > 1 && !strcmp(argv[1], "--scan-helper")) {
        QCoreApplication app(argc, argv);
        return helper::run();
    }
    if (argc > 1 && !strcmp(argv[1], "--erase-helper")) {
        QCoreApplication app(argc, argv);
        return helper::erase();
    }
    if (cli::wanted(argc, argv)) {
        QCoreApplication app(argc, argv);
        setlocale(LC_NUMERIC, "C");
        return cli::run(app.arguments());
    }
    return gui(argc, argv);
}
