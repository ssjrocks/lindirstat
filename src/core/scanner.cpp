#include "scanner.h"
#include "volumes.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

struct Scanner::State {
    std::mutex lock;
    std::condition_variable work, ready, resumed;
    std::vector<Node *> todo; // taken from the end, which keeps the list short
    std::deque<Batch> finished;
    size_t outstanding = 0; // folders queued or being read
    size_t live = 0;        // threads running
    std::condition_variable ended;
    bool paused = false;
    std::atomic<bool> cancelled = false;
    std::atomic<uint64_t> excluded = 0;

    std::shared_ptr<ArenaSet> arenas;
    ScanOptions options;
    Filter filter;
    std::unordered_map<uint32_t, QByteArray> typeByDev;
    std::unordered_set<uint32_t> entered; // file systems that are part of this scan already
    bool sortByInode = false;
};

bool readNode(int folder, const char *name, Node &n, uint64_t *attributes) {
    struct statx x;
    if (::statx(folder, name, AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT | AT_STATX_SYNC_AS_STAT | (*name ? 0 : AT_EMPTY_PATH), STATX_BASIC_STATS, &x) != 0)
        return false;
    n.mode = x.stx_mode;
    n.uid = x.stx_uid;
    n.gid = x.stx_gid;
    n.links = x.stx_nlink;
    n.ino = x.stx_ino;
    n.dev = uint32_t(makedev(x.stx_dev_major, x.stx_dev_minor));
    n.time = x.stx_mtime.tv_sec;
    if (attributes)
        *attributes = x.stx_attributes;
    if (S_ISDIR(x.stx_mode)) {
        n.kind = Kind::Dir;
        return true;
    }
    n.kind = S_ISREG(x.stx_mode) ? Kind::File : S_ISLNK(x.stx_mode) ? Kind::Link : Kind::Special;
    n.size = S_ISREG(x.stx_mode) || S_ISLNK(x.stx_mode) ? int64_t(x.stx_size) : 0;
    n.alloc = int64_t(x.stx_blocks) * 512;
    if (S_ISREG(x.stx_mode) && n.alloc + 4096 < n.size)
        n.flags |= Sparse;
    return true;
}

// Paths can be longer than the system accepts in one call; then the way is walked in pieces.
static int openFolder(const QByteArray &path) {
    const int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NONBLOCK;
    int fd = ::open(path.constData(), flags | O_NOATIME);
    if (fd < 0 && errno == EPERM)
        fd = ::open(path.constData(), flags);
    if (fd >= 0 || errno != ENAMETOOLONG)
        return fd;
    int at = ::open("/", O_PATH | O_DIRECTORY | O_CLOEXEC);
    for (const QByteArray &part : path.split('/')) {
        if (part.isEmpty() || at < 0)
            continue;
        const int next = ::openat(at, part.constData(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        const int e = errno;
        ::close(at);
        errno = e;
        at = next;
    }
    if (at < 0)
        return -1;
    fd = ::openat(at, ".", flags);
    const int e = errno;
    ::close(at);
    errno = e;
    return fd;
}

static void readFolder(Scanner::State &s, Arena &arena, Node *dir, Batch &b) {
    b.dir = dir;
    const QByteArray path = Tree::path(dir);
    const int fd = openFolder(path);
    if (fd < 0) {
        b.error = errno;
        return;
    }
    DIR *d = ::fdopendir(fd);
    if (!d) {
        b.error = errno;
        ::close(fd);
        return;
    }
    struct Entry {
        uint64_t ino;
        const char *name;
    };
    std::vector<Entry> entries;
    for (;;) {
        errno = 0;
        const dirent *e = ::readdir(d);
        if (!e) {
            b.error = errno;
            break;
        }
        if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2])))
            continue;
        entries.push_back({e->d_ino, arena.name(e->d_name)});
        if (!(entries.size() & 1023) && s.cancelled)
            break;
    }
    if (s.sortByInode) // close to the order on the disk, so the heads move less
        std::sort(entries.begin(), entries.end(), [](const Entry &x, const Entry &y) { return x.ino < y.ino; });

    const bool filtering = s.filter.active();
    const bool wantsPaths = s.filter.wantsPaths();
    QByteArray full = path.endsWith('/') ? path : path + '/';
    const qsizetype base = full.size();
    std::vector<Node *> folders, files;
    size_t seen = 0;
    for (const Entry &e : entries) {
        if (!(++seen & 255)) {
            if (s.cancelled)
                break;
            std::unique_lock g(s.lock);
            s.resumed.wait(g, [&] { return !s.paused || s.cancelled; });
        }
        Node x;
        uint64_t attributes = 0;
        if (!readNode(fd, e.name, x, &attributes)) {
            if (errno != ENOENT && !b.error) // gone since the listing: nothing to report
                b.error = errno;
            continue;
        }
        if (wantsPaths) {
            full.truncate(base);
            full += e.name;
        }
        if (filtering && (x.kind == Kind::Dir ? s.filter.skipFolder(full.constData(), e.name) : s.filter.skipFile(full.constData(), e.name, x.size, x.time))) {
            s.excluded++;
            continue;
        }
        x.name = e.name;
        x.parent = dir;
        Node *n = arena.node();
        if (x.kind != Kind::Dir) {
            *n = x;
            files.push_back(n);
            if (x.links > 1)
                b.linked.push_back(n);
            b.size += x.size;
            b.alloc += x.alloc;
            b.time = std::max(b.time, x.time);
            b.files++;
            continue;
        }
        // A folder's own list of names takes room too, but counting it would make folder totals differ from the sum
        // of the files people see. So folders only add up their content.
        x.dir = arena.dir();
        x.dir->ownTime = x.time;
        bool enter = true;
        if (attributes & STATX_ATTR_MOUNT_ROOT) {
            x.flags |= MountPoint;
            const auto type = s.typeByDev.find(x.dev);
            enter = s.options.crossMounts && !(type != s.typeByDev.end() && isVirtualType(type->second));
            if (enter) {
                std::lock_guard g(s.lock);
                enter = s.entered.insert(x.dev).second;
            }
        }
        if (enter) {
            x.dir->pending = 1;
            b.toRead++;
        } else {
            x.flags |= NotEntered;
        }
        *n = x;
        folders.push_back(n);
        b.dirs++;
        b.time = std::max(b.time, x.time);
    }
    ::closedir(d);

    if (s.options.group && !folders.empty() && files.size() > 1) {
        Node *g = arena.node();
        g->kind = Kind::Group;
        g->parent = dir;
        g->dir = arena.dir();
        g->size = b.size;
        g->alloc = b.alloc;
        g->dir->files = files.size();
        for (Node *f : files) {
            f->parent = g;
            g->time = std::max(g->time, f->time);
        }
        g->dir->children = std::move(files);
        folders.push_back(g);
        b.children = std::move(folders);
    } else {
        b.children = std::move(folders);
        b.children.insert(b.children.end(), files.begin(), files.end());
    }
}

static void applyPriority(const ScanOptions &o) {
    const auto tid = id_t(::syscall(SYS_gettid));
    if (o.nice > 0)
        ::setpriority(PRIO_PROCESS, tid, std::min(o.nice, 19));
    if (o.ioClass > 0) // (1 "process", the class in the upper bits, level 7 within "low")
        ::syscall(SYS_ioprio_set, 1, 0, (o.ioClass << 13) | (o.ioClass == 2 ? 7 : 0));
}

static void runThread(std::shared_ptr<Scanner::State> s) {
    applyPriority(s->options);
    Arena *arena = s->arenas->add();
    std::unique_lock g(s->lock);
    struct Leave {
        Scanner::State &s;
        ~Leave() { // (the lock is held whenever the loop is left)
            s.live--;
            s.ended.notify_all();
        }
    } leave{*s};
    for (;;) {
        s->work.wait(g, [&] { return s->cancelled || (!s->paused && !s->todo.empty()) || (!s->outstanding && s->todo.empty()); });
        if (s->cancelled || s->todo.empty())
            return;
        Node *dir = s->todo.back();
        s->todo.pop_back();
        g.unlock();
        Batch b;
        readFolder(*s, *arena, dir, b);
        g.lock();
        if (s->cancelled)
            return;
        for (Node *c : b.children)
            if (c->kind == Kind::Dir && c->dir->pending)
                s->todo.push_back(c);
        s->outstanding += b.toRead;
        s->outstanding--;
        if (b.toRead > 1 || (!s->outstanding && s->todo.empty()))
            s->work.notify_all();
        s->finished.push_back(std::move(b));
        s->ready.notify_one();
    }
}

int Scanner::threadsFor(const ScanOptions &o, uint32_t dev) {
    if (o.threads > 0)
        return std::min(o.threads, 64);
    if (isSpinning(dev))
        return 2; // more only makes the heads jump around
    return std::clamp(int(std::thread::hardware_concurrency()), 2, 16);
}

Scanner::Scanner(Tree &tree, const ScanOptions &options) : s(std::make_shared<State>()) {
    s->arenas = tree.arenaSet();
    s->options = options;
    s->filter = Filter(options.filter);
    for (const Mount &m : readMounts())
        s->typeByDev[m.dev] = m.type;
}

void Scanner::start(const std::vector<Node *> &folders) {
    int count = 2;
    for (Node *n : folders) {
        Node x;
        uint64_t attributes = 0;
        const QByteArray p = Tree::path(n);
        if (n->kind == Kind::Root && ::access(p.constData(), F_OK) == 0) {
            const int fd = ::open(p.constData(), O_PATH | O_CLOEXEC); // (follows a link given as the place itself)
            if (fd >= 0) {
                if (readNode(fd, "", x, &attributes) && (attributes & STATX_ATTR_MOUNT_ROOT))
                    n->flags |= MountPoint;
                ::close(fd);
            }
        }
        const uint32_t dev = n->dev ? n->dev : deviceOf(p);
        s->entered.insert(dev);
        s->sortByInode = s->sortByInode || isSpinning(dev);
        count = std::max(count, threadsFor(s->options, dev));
    }
    s->todo.assign(folders.rbegin(), folders.rend());
    s->outstanding = folders.size();
    s->live = size_t(count);
    for (int i = 0; i < count; ++i)
        threads.emplace_back(runThread, s);
}

size_t Scanner::take(std::vector<Batch> &out, size_t max, int ms) {
    std::unique_lock g(s->lock);
    if (s->finished.empty() && ms > 0)
        s->ready.wait_for(g, std::chrono::milliseconds(ms), [&] { return !s->finished.empty() || !s->outstanding; });
    const size_t n = std::min(max, s->finished.size());
    for (size_t i = 0; i < n; ++i) {
        out.push_back(std::move(s->finished.front()));
        s->finished.pop_front();
    }
    return n;
}

bool Scanner::done() {
    std::lock_guard g(s->lock);
    return !s->outstanding && s->finished.empty();
}

void Scanner::pause(bool on) {
    {
        std::lock_guard g(s->lock);
        s->paused = on;
    }
    s->resumed.notify_all();
    s->work.notify_all();
}

void Scanner::cancel() {
    {
        std::lock_guard g(s->lock);
        s->cancelled = true;
    }
    s->work.notify_all();
    s->resumed.notify_all();
}

uint64_t Scanner::excluded() {
    return s->excluded;
}

Scanner::~Scanner() {
    cancel();
    std::unique_lock g(s->lock);
    const bool all = s->ended.wait_for(g, std::chrono::milliseconds(500), [&] { return !s->live; });
    g.unlock();
    // A thread waiting for a network drive that is gone can't be woken. Leave such threads behind: what they use is
    // kept alive by the shared state, and they end as soon as the system lets them.
    for (std::thread &t : threads)
        all ? t.join() : t.detach();
}
