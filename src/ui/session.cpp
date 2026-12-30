#include "session.h"
#include "core/helper.h"
#include "core/report.h"
#include "core/volumes.h"
#include "settings.h"
#include "theme.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <fcntl.h>
#include <numeric>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unordered_set>

Session::Session(QObject *parent) : QObject(parent) {
    timer.setInterval(40);
    connect(&timer, &QTimer::timeout, this, &Session::drain);
}
Session::~Session() {
    source.reset();
}

static ScanOptions scanOptions() {
    const Settings &s = Settings::get();
    ScanOptions o;
    o.crossMounts = s.crossMounts;
    o.group = s.groupFiles;
    o.filter = s.filter;
    o.threads = s.threads;
    o.nice = s.nice;
    o.ioClass = s.ioClass;
    return o;
}

void Session::scan(const QStringList &wanted, bool asAdmin) {
    std::vector<QByteArray> next;
    for (const QString &p : wanted) {
        const QByteArray b = QFile::encodeName(QDir::cleanPath(QFileInfo(p).absoluteFilePath()));
        // A place inside another chosen one would be counted twice.
        const auto holds = [](const QByteArray &a, const QByteArray &x) { return a == x || x.startsWith(a.endsWith('/') ? a : a + '/'); };
        if (std::any_of(next.begin(), next.end(), [&](const QByteArray &a) { return holds(a, b) && (a == b || deviceOf(a) == deviceOf(b)); }))
            continue;
        std::erase_if(next, [&](const QByteArray &a) { return holds(b, a) && deviceOf(a) == deviceOf(b); });
        next.push_back(b);
    }
    if (next.empty())
        return;
    source.reset();
    timer.stop();
    emit aboutToReset();
    selected.clear();
    zoomed = nullptr;
    marked = ~0u;
    colors.clear();
    places = next;
    loaded = false;
    file.clear();
    data = std::make_unique<Tree>();
    data->setGroupingForScan(Settings::get().groupFiles);
    const auto nodes = data->setPlaces(places);
    expect = 0;
    for (Node *n : nodes) {
        // Only a whole file system has a size to compare with.
        struct statvfs v;
        bool mount = false;
        for (const Mount &m : readMounts())
            mount = mount || m.point == n->name;
        if (!mount || ::statvfs(n->name, &v) != 0) {
            expect = 0;
            break;
        }
        expect += int64_t(v.f_blocks - v.f_bfree) * int64_t(v.f_frsize);
    }
    emit reset();
    begin(nodes, asAdmin);
}

void Session::begin(const std::vector<Node *> &folders, bool asAdmin) {
    admin = asAdmin;
    const ScanOptions o = scanOptions();
    if (admin) {
        auto s = std::make_unique<AdminScan>(*data, o, helper::program());
        s->start(folders);
        source = std::move(s);
    } else {
        auto s = std::make_unique<Scanner>(*data, o);
        s->start(folders);
        source = std::move(s);
    }
    isPaused = false;
    pausedFor = 0;
    clock.start();
    timer.start();
    emit stateChanged();
}

double Session::progress() const {
    if (!source || !expect || !root())
        return -1;
    return std::min(0.99, double(root()->alloc) / double(expect));
}
int64_t Session::elapsed() const {
    if (!source)
        return lastTime;
    return clock.elapsed() - pausedFor - (isPaused ? pauseClock.elapsed() : 0);
}

void Session::drain() {
    if (!source)
        return;
    // Take at most half of the time, so the window stays responsive during the scan.
    QElapsedTimer t;
    t.start();
    std::vector<Batch> batches;
    bool any = false;
    while (t.elapsed() < 20) {
        batches.clear();
        if (!source->take(batches, 500, 0))
            break;
        for (Batch &b : batches)
            data->attach(b);
        any = true;
    }
    if (any)
        emit grown();
    if (source->done())
        end(source->problem().isEmpty());
}

void Session::end(bool complete) {
    timer.stop();
    lastTime = elapsed();
    leftOut = source->excluded();
    const QString trouble = source->problem();
    source.reset();
    isPaused = false;
    if (!complete)
        data->markUnfinished();
    data->finish(false);
    assignColors();
    updateSpace();
    emit stateChanged();
    emit finished(complete);
    if (!trouble.isEmpty())
        emit problem(trouble);
}

void Session::stop() {
    if (!source)
        return;
    source->cancel();
    end(false);
}

void Session::setPaused(bool on) {
    if (!source || on == isPaused)
        return;
    source->pause(on);
    if (on)
        pauseClock.start();
    else
        pausedFor += pauseClock.elapsed();
    isPaused = on;
    emit stateChanged();
}

bool Session::open(const QString &name, QString *why) {
    QFile f(name);
    if (!f.open(QIODevice::ReadOnly)) {
        *why = f.errorString();
        return false;
    }
    auto next = report::load(f, Settings::get().groupFiles, why);
    if (!next)
        return false;
    source.reset();
    timer.stop();
    emit aboutToReset();
    selected.clear();
    zoomed = nullptr;
    marked = ~0u;
    data = std::move(next);
    places.clear();
    for (Node *n : data->places())
        places.emplace_back(n->name);
    loaded = true;
    file = name;
    lastTime = 0;
    leftOut = 0;
    assignColors();
    emit reset();
    emit stateChanged();
    emit finished(true);
    return true;
}

void Session::refreshAll() {
    QStringList l;
    for (const QByteArray &p : places)
        l << QFile::decodeName(p);
    scan(l, admin);
}

void Session::refresh(const std::vector<Node *> &nodes) {
    if (source || !data)
        return;
    std::vector<Node *> folders, gone;
    std::vector<Node *> wanted;
    for (Node *n : nodes) {
        if (n->kind == Kind::Places) {
            refreshAll();
            return;
        }
        if (n->has(Gone) || n->kind == Kind::Free || n->kind == Kind::Unknown)
            continue;
        if (n->kind == Kind::Group)
            n = n->parent;
        wanted.push_back(n);
    }
    // Items inside another chosen folder are read along with it.
    const std::unordered_set<Node *> chosen(wanted.begin(), wanted.end());
    std::unordered_set<Node *> again; // folders to read
    const auto covered = [&](const Node *n) {
        for (Node *p = n->parent; p; p = p->parent)
            if (chosen.count(p) || again.count(p))
                return true;
        return false;
    };
    for (Node *n : chosen) {
        if (n->has(Gone) || covered(n))
            continue;
        const QByteArray p = Tree::path(n);
        struct stat st;
        Node x;
        if (::lstat(p.constData(), &st) != 0) {
            gone.push_back(n);
        } else if (n->isFolder()) {
            again.insert(n);
        } else if (readNode(AT_FDCWD, p.constData(), x)) {
            if (x.kind != n->kind || x.ino != n->ino || x.links != n->links) {
                again.insert(Tree::folderOf(n)); // another file, or other names of it: the folder sorts that out
                continue;
            }
            data->setFile(n, x.size, x.alloc, x.time);
            n->mode = x.mode, n->uid = x.uid, n->gid = x.gid;
        }
    }
    for (Node *n : again)
        if (!covered(n))
            folders.push_back(n);
    removeNodes(gone);
    if (folders.empty()) {
        data->countExtensions();
        assignColors();
        emit contentChanged();
        return;
    }
    // Views let go of everything below the folders before it is replaced.
    std::vector<Node *> below;
    for (Node *f : folders)
        below.insert(below.end(), f->dir->children.begin(), f->dir->children.end());
    for (Node *f : folders)
        data->clear(f);
    dropGone();
    emit removed(below);
    begin(folders, admin);
}

void Session::dropGone() {
    const auto before = selected.size();
    std::erase_if(selected, [](Node *n) { return n->has(Gone); });
    if (before != selected.size())
        emit selectionChanged(nullptr);
    if (zoomed && zoomed->has(Gone)) {
        while (zoomed && zoomed->has(Gone))
            zoomed = zoomed->parent;
        emit zoomChanged();
    }
}

void Session::removeNodes(const std::vector<Node *> &nodes) {
    std::vector<Node *> done;
    Node *next = nullptr;
    for (Node *n : nodes) {
        if (n->has(Gone) || n == root())
            continue;
        if (!next)
            next = Tree::folderOf(n);
        Node *group = n->parent;
        data->remove(n);
        done.push_back(n);
        if (group->kind == Kind::Group && group->has(Gone)) // went with its last file
            done.push_back(group);
    }
    if (done.empty())
        return;
    dropGone();
    emit removed(done);
    if (!source) {
        data->countExtensions();
        assignColors();
        updateSpace();
    }
    if (selected.empty() && next && !next->has(Gone))
        select({next}, nullptr);
    emit contentChanged();
}

void Session::recheck(const std::vector<Node *> &nodes) {
    std::vector<Node *> live;
    for (Node *n : nodes)
        if (!n->has(Gone))
            live.push_back(n);
    if (!live.empty())
        refresh(live);
}

void Session::select(const std::vector<Node *> &nodes, QObject *from) {
    if (nodes == selected)
        return;
    selected = nodes;
    emit selectionChanged(from);
}

void Session::setZoom(Node *n) {
    while (n && (!n->dir || n->kind == Kind::Group))
        n = n->parent;
    if (!n || n == zoom())
        return;
    zoomed = n;
    emit zoomChanged();
}

void Session::assignColors() {
    const auto &exts = data->extensions();
    std::vector<uint32_t> order(exts.size());
    std::iota(order.begin(), order.end(), 0);
    const Basis b = Settings::get().basis;
    const auto w = [&](uint32_t i) { return b == Basis::Disk ? exts[i].alloc : exts[i].size; };
    std::sort(order.begin(), order.end(), [&](uint32_t x, uint32_t y) { return w(x) != w(y) ? w(x) > w(y) : exts[x].name < exts[y].name; });
    const auto palette = theme::typeColors();
    QSettings &store = Settings::get().store();
    colors.assign(exts.size(), 0);
    int free = 0;
    for (size_t i = 0; i < order.size(); ++i) {
        const QString own = store.value("typeColors/" + (exts[order[i]].name.isEmpty() ? QString("none") : exts[order[i]].name.mid(1))).toString();
        colors[order[i]] = QColor(own).isValid() && !own.isEmpty() ? QColor(own).rgb()
                           : free < palette.size()                 ? palette[free++]
                                                                   : theme::otherType(uint32_t(i));
    }
    marked = ~0u; // the numbers have changed
    emit colorsChanged();
}

void Session::setTypeColor(uint32_t ext, QRgb c) {
    if (!data || ext >= data->extensions().size())
        return;
    const QString name = data->extensions()[ext].name;
    Settings::get().store().setValue("typeColors/" + (name.isEmpty() ? QString("none") : name.mid(1)), QColor(c).name());
    assignColors();
}

QRgb Session::colorOf(const Node *n) const {
    switch (n->kind) {
    case Kind::Free: return theme::freeColor();
    case Kind::Unknown: return theme::unknownColor();
    case Kind::File:
    case Kind::Link:
    case Kind::Special: return colorOfType(n->ext);
    default: return theme::otherType(0);
    }
}

void Session::markType(uint32_t ext) {
    if (marked == ext)
        return;
    marked = ext;
    emit colorsChanged();
}

void Session::updateSpace() {
    if (!data || source || loaded)
        return;
    const Settings &s = Settings::get();
    std::vector<Node *> old;
    for (Node *p : data->places())
        for (Node *c : p->dir->children)
            if (c->kind == Kind::Free || c->kind == Kind::Unknown)
                old.push_back(c);
    data->updateSpace(s.showFree || s.showUnknown);
    if (s.showFree != s.showUnknown)
        for (Node *p : data->places()) {
            const auto kids = p->dir->children;
            for (Node *c : kids)
                if (c->kind == (s.showFree ? Kind::Unknown : Kind::Free))
                    data->remove(c);
        }
    dropGone();
    if (!old.empty())
        emit removed(old);
    emit contentChanged();
}

void Session::setBasis(Basis b) {
    Settings::get().basis = b;
    if (data && !source)
        assignColors();
    emit contentChanged();
}

void Session::setGrouping(bool on) {
    if (!data || source)
        return;
    // Files move under another parent: the views start over with the same tree.
    emit aboutToReset();
    selected.clear();
    zoomed = nullptr;
    data->setGrouping(on);
    emit reset();
    emit selectionChanged(nullptr);
    emit zoomChanged();
    emit colorsChanged();
    emit contentChanged();
}
