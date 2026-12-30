#include "watch.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <dirent.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

QString changeName(Change::Type t) {
    static const char *const names[] = {QT_TRANSLATE_NOOP("Watcher", "Created"), QT_TRANSLATE_NOOP("Watcher", "Deleted"), QT_TRANSLATE_NOOP("Watcher", "Changed"),
                                        QT_TRANSLATE_NOOP("Watcher", "Moved here"), QT_TRANSLATE_NOOP("Watcher", "Moved away"),
                                        QT_TRANSLATE_NOOP("Watcher", "Permissions"), QT_TRANSLATE_NOOP("Watcher", "Some changes were missed")};
    return QCoreApplication::translate("Watcher", names[t]);
}

int64_t Watcher::limit() {
    QFile f("/proc/sys/fs/inotify/max_user_watches");
    return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed().toLongLong() : 0;
}

Watcher::Watcher(QObject *parent) : QObject(parent) {}
Watcher::~Watcher() {
    stop();
}

void Watcher::start(std::vector<QByteArray> folders) {
    stop();
    failure = 0;
    count = 0;
    asked = folders.size();
    fd = ::inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (fd < 0) {
        failure = errno;
        return;
    }
    wake = ::eventfd(0, EFD_CLOEXEC);
    quit = false;
    on = true;
    thread = std::thread([this, f = std::move(folders)]() mutable { run(std::move(f)); });
}

void Watcher::stop() {
    if (!thread.joinable())
        return;
    quit = true;
    const uint64_t one = 1;
    [[maybe_unused]] const auto n = ::write(wake, &one, sizeof one);
    thread.join();
    ::close(fd);
    ::close(wake);
    fd = wake = -1;
    byWatch.clear();
    on = false;
}

std::vector<Change> Watcher::take() {
    std::lock_guard g(lock);
    return std::exchange(pending, {});
}

void Watcher::push(Change c) {
    std::lock_guard g(lock);
    // A file being written gives many reports in a row; one line is enough.
    if (c.type == Change::Modified && !pending.empty() && pending.back().type == Change::Modified && pending.back().path == c.path) {
        pending.back() = std::move(c);
        return;
    }
    pending.push_back(std::move(c));
}

bool Watcher::watch(const QByteArray &folder) {
    const int w = ::inotify_add_watch(fd, folder.constData(),
                                      IN_CREATE | IN_DELETE | IN_CLOSE_WRITE | IN_MODIFY | IN_MOVED_FROM | IN_MOVED_TO | IN_ATTRIB | IN_ONLYDIR | IN_DONT_FOLLOW | IN_EXCL_UNLINK);
    if (w < 0) {
        if (errno == ENOSPC || errno == ENOMEM)
            failure = errno;
        return errno != ENOSPC && errno != ENOMEM;
    }
    byWatch[w] = folder;
    count = byWatch.size();
    return true;
}

void Watcher::run(std::vector<QByteArray> folders) {
    for (const QByteArray &f : folders) {
        if (quit)
            return;
        if (!watch(f))
            break; // the limit is reached: the rest would fail as well
    }
    folders = {};
    alignas(inotify_event) char buffer[64 * 1024];
    pollfd p[2] = {{fd, POLLIN, 0}, {wake, POLLIN, 0}};
    while (!quit) {
        if (::poll(p, 2, -1) < 0 && errno != EINTR)
            return;
        if (quit)
            return;
        bool any = false;
        for (;;) {
            const ssize_t n = ::read(fd, buffer, sizeof buffer);
            if (n <= 0)
                break;
            for (ssize_t at = 0; at < n;) {
                const auto *e = reinterpret_cast<const inotify_event *>(buffer + at);
                at += ssize_t(sizeof *e) + e->len;
                Change c;
                c.time = QDateTime::currentMSecsSinceEpoch();
                if (e->mask & IN_Q_OVERFLOW) {
                    c.type = Change::Lost;
                    push(c);
                    any = true;
                    continue;
                }
                if (e->mask & IN_IGNORED) {
                    byWatch.erase(e->wd);
                    count = byWatch.size();
                    continue;
                }
                const auto it = byWatch.find(e->wd);
                if (it == byWatch.end() || !e->len)
                    continue; // about the watched folder itself: its parent reports the same with a name
                c.folder = e->mask & IN_ISDIR;
                c.path = it->second + (it->second.endsWith('/') ? "" : "/") + e->name;
                c.type = e->mask & IN_CREATE       ? Change::Created
                         : e->mask & IN_DELETE     ? Change::Deleted
                         : e->mask & IN_MOVED_TO   ? Change::MovedIn
                         : e->mask & IN_MOVED_FROM ? Change::MovedOut
                         : e->mask & IN_ATTRIB     ? Change::Attributes
                                                   : Change::Modified;
                struct stat st;
                if (!c.folder && c.type != Change::Deleted && c.type != Change::MovedOut && ::lstat(c.path.constData(), &st) == 0)
                    c.size = st.st_size;
                if (c.folder && (c.type == Change::Created || c.type == Change::MovedIn)) {
                    // Watch new folders too, and what was put into them before the watch was in place.
                    std::vector<QByteArray> todo{c.path};
                    while (!todo.empty() && !quit) {
                        const QByteArray dir = todo.back();
                        todo.pop_back();
                        if (!watch(dir))
                            break;
                        if (DIR *d = ::opendir(dir.constData())) {
                            while (const dirent *x = ::readdir(d))
                                if (x->d_type == DT_DIR && strcmp(x->d_name, ".") && strcmp(x->d_name, ".."))
                                    todo.push_back(dir + '/' + x->d_name);
                            ::closedir(d);
                        }
                    }
                }
                push(std::move(c));
                any = true;
            }
        }
        if (any) {
            emit changed();
            ::poll(&p[1], 1, 200); // gather for a moment, so a busy folder doesn't flood the window
        }
    }
}
