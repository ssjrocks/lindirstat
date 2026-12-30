#include "jobs.h"
#include "core/format.h"
#include "theme.h"
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusUnixFileDescriptor>
#include <QDesktopServices>
#include <QFile>
#include <QHBoxLayout>
#include <QProcess>
#include <QStandardPaths>
#include <QUrl>
#include <fcntl.h>
#include <unistd.h>

JobStrip::JobStrip(QWidget *parent) : QWidget(parent), text(new QLabel), cancel(new QPushButton(tr("Stop"))) {
    auto *l = new QHBoxLayout(this);
    l->setContentsMargins(8, 4, 8, 4);
    auto *bar = new QProgressBar;
    bar->setRange(0, 0);
    bar->setMaximumWidth(90);
    bar->setTextVisible(false);
    l->addWidget(bar);
    l->addWidget(text, 1);
    l->addWidget(cancel);
    text->setMinimumWidth(50);
    hide();
    timer.setInterval(80);
    connect(&timer, &QTimer::timeout, this, &JobStrip::tick);
    connect(cancel, &QPushButton::clicked, this, [this] {
        queue.clear();
        stop = true;
    });
}
JobStrip::~JobStrip() {
    stop = true;
    if (worker.joinable())
        worker.join();
}
void JobStrip::add(const QString &title, Work work, Done done) {
    queue.push_back({title, std::move(work), std::move(done)});
    if (!busy())
        next();
}
void JobStrip::next() {
    if (queue.empty()) {
        hide();
        timer.stop();
        emit idle();
        return;
    }
    now = std::move(queue.front());
    queue.pop_front();
    stop = false;
    finished = false;
    at.clear();
    worker = std::thread([this] {
        fsops::Result r = now.work(stop, [this](const QByteArray &p) {
            std::lock_guard g(lock);
            at = p;
        });
        std::lock_guard g(lock);
        result = std::move(r);
        finished = true;
    });
    timer.start();
}
void JobStrip::tick() {
    if (!finished) {
        QByteArray p;
        {
            std::lock_guard g(lock);
            p = at;
        }
        // Short jobs come and go without the strip flashing up.
        show();
        QString t = now.title;
        if (!queue.empty())
            t += tr(" (%1 more waiting)").arg(queue.size());
        if (!p.isEmpty())
            t += ":  " + QString::fromUtf8(p);
        text->setText(text->fontMetrics().elidedText(t, Qt::ElideMiddle, std::max(50, text->width())));
        return;
    }
    worker.join();
    worker = {};
    const Job was = std::move(now);
    const fsops::Result r = std::move(result);
    if (was.done)
        was.done(r);
    if (!busy())
        next();
}

namespace launch {
void open(const QByteArray &path) {
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFile::decodeName(path)));
}

void openWith(const QByteArray &path, QWidget *) {
    // The desktop's own "Open with" window, through the portal; it gets the open file, not its name.
    const int fd = ::open(path.constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return open(path);
    QDBusMessage m = QDBusMessage::createMethodCall("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.OpenURI", "OpenFile");
    m << QString() << QVariant::fromValue(QDBusUnixFileDescriptor(fd)) << QVariantMap{{"ask", true}, {"writable", ::access(path.constData(), W_OK) == 0}};
    ::close(fd);
    QDBusConnection::sessionBus().asyncCall(m);
}

void showInFiles(const std::vector<QByteArray> &paths) {
    QStringList urls;
    for (const QByteArray &p : paths)
        urls << QUrl::fromLocalFile(QFile::decodeName(p)).toString(QUrl::FullyEncoded);
    QDBusMessage m = QDBusMessage::createMethodCall("org.freedesktop.FileManager1", "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1", "ShowItems");
    m << urls << QString();
    auto *w = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(m, 5000));
    const QByteArray first = paths.empty() ? QByteArray("/") : paths.front();
    QObject::connect(w, &QDBusPendingCallWatcher::finished, w, [w, first] {
        if (w->isError()) // no file manager offers this: open the folder at least
            open(first.left(std::max<qsizetype>(1, first.lastIndexOf('/'))));
        w->deleteLater();
    });
}

QStringList staying(const QString &command, const QStringList &environment) {
    return QStringList{"env"} + environment +
           QStringList{"sh", "-c", command + "\nstatus=$?\nprintf '\\n%s ' \"" + QObject::tr("Finished (status $status). Press Enter to close.") + "\"\nread -r _"};
}

bool terminal(const QByteArray &folder, const QStringList &command) {
    const QString dir = QFile::decodeName(folder);
    struct Terminal {
        const char *program;
        QStringList place;   // how it is told the folder
        QStringList command; // what goes before a command
    };
    const std::vector<Terminal> known{
        {"ptyxis", {"--new-window", "--working-directory=" + dir}, {"--"}},
        {"gnome-terminal", {"--working-directory=" + dir}, {"--"}},
        {"kgx", {"--working-directory=" + dir}, {"--"}},
        {"konsole", {"--workdir", dir}, {"-e"}},
        {"xfce4-terminal", {"--working-directory=" + dir}, {"-x"}},
        {"mate-terminal", {"--working-directory=" + dir}, {"-x"}},
        {"tilix", {"--working-directory=" + dir}, {"-e"}},
        {"kitty", {"--directory", dir}, {}},
        {"alacritty", {"--working-directory", dir}, {"-e"}},
        {"foot", {"--working-directory=" + dir}, {}},
        {"x-terminal-emulator", {}, {"-e"}},
        {"xterm", {}, {"-e"}},
    };
    for (const Terminal &t : known) {
        const QString exe = QStandardPaths::findExecutable(t.program);
        if (exe.isEmpty())
            continue;
        QStringList args = t.place;
        if (!command.isEmpty())
            args += t.command + command;
        QProcess p;
        p.setProgram(exe);
        p.setArguments(args);
        p.setWorkingDirectory(dir);
        return p.startDetached();
    }
    return false;
}
} // namespace launch
