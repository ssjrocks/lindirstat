#include "cli.h"
#include "mainwindow.h"
#include "settings.h"
#include "theme.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QStyleHints>
#include <QTimer>

int gui(int argc, char **argv) {
    QApplication app(argc, argv);
    QApplication::setDesktopFileName("lindirstat");
    QApplication::setApplicationDisplayName("LinDirStat");
    theme::apply(app);
    QCommandLineParser p;
    p.addPositionalArgument("place", "", "[place...]");
    p.addOption({"load-from", "", "file"});
    p.addOption({"other-disks", ""});
    p.process(app);
    if (p.isSet("other-disks"))
        Settings::get().crossMounts = true;
    MainWindow w;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, &w, [&app, &w] {
        if (Settings::get().look == Look::System) {
            theme::apply(app);
            w.themeChanged();
        }
    });
#endif
    w.show();
    QTimer::singleShot(0, &w, [&] {
        if (p.isSet("load-from"))
            w.open(p.value("load-from"));
        else if (!p.positionalArguments().isEmpty())
            w.scan(p.positionalArguments());
        else
            w.choosePlaces();
    });
    return app.exec();
}
