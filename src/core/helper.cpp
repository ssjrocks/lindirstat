#include "helper.h"
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>

// The stream: blocks of [u32 length][content]. Content starts with a type byte:
//   'B' one folder: u32 number, i32 errno, u32 children, then the children
//   'E' the end: u64 items left out by the filter
// A child is [u8 kind][u16 flags][i64 size][i64 alloc][i64 time][u64 inode][u32 dev, mode, uid, gid, links][name, zero
// byte]. Folders that get a block of their own are numbered in the order they appear in the stream; the chosen places
// come first, from 0.
namespace {
template <class T> void put(QByteArray &b, T v) {
    b.append(reinterpret_cast<const char *>(&v), sizeof v);
}
bool writeAll(const QByteArray &b) {
    for (qsizetype at = 0; at < b.size();) {
        const ssize_t n = ::write(STDOUT_FILENO, b.constData() + at, size_t(b.size() - at));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        at += n;
    }
    return true;
}
} // namespace

int helper::run() {
    std::string line;
    if (!std::getline(std::cin, line))
        return 2;
    const QJsonObject o = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
    std::vector<QByteArray> paths;
    for (const auto &p : o["places"].toArray())
        paths.push_back(QByteArray::fromBase64(p.toString().toLatin1()));
    if (paths.empty())
        return 2;
    ScanOptions opt;
    opt.crossMounts = o["crossMounts"].toBool();
    opt.group = false; // the window's side groups the files itself
    opt.threads = o["threads"].toInt();
    opt.nice = o["nice"].toInt();
    opt.ioClass = o["ioClass"].toInt();
    const QJsonObject f = o["filter"].toObject();
    opt.filter.regex = f["regex"].toBool();
    for (const auto &x : f["folders"].toArray())
        opt.filter.folders << x.toString();
    for (const auto &x : f["files"].toArray())
        opt.filter.files << x.toString();
    opt.filter.sizeOp = Compare(f["sizeOp"].toInt());
    opt.filter.size = f["size"].toInteger();
    opt.filter.ageOp = Compare(f["ageOp"].toInt());
    opt.filter.days = f["days"].toInt();
    opt.filter.hidden = f["hidden"].toBool();

    Tree tree;
    const auto places = tree.setPlaces(paths);
    std::unordered_map<const Node *, uint32_t> number;
    for (Node *n : places)
        number.emplace(n, uint32_t(number.size()));
    uint32_t next = uint32_t(places.size());
    Scanner scan(tree, opt);
    scan.start(places);
    std::vector<Batch> batches;
    while (!scan.done()) {
        batches.clear();
        scan.take(batches, 256, 100);
        QByteArray out;
        for (const Batch &b : batches) {
            QByteArray c;
            const auto it = number.find(b.dir);
            c += 'B';
            put(c, it->second);
            put(c, int32_t(b.error));
            put(c, uint32_t(b.children.size()));
            number.erase(it);
            for (const Node *n : b.children) {
                put(c, uint8_t(n->kind));
                put(c, n->flags);
                put(c, n->size);
                put(c, n->alloc);
                put(c, n->time);
                put(c, n->ino);
                for (const uint32_t v : {n->dev, n->mode, n->uid, n->gid, n->links})
                    put(c, v);
                c.append(n->name, qsizetype(strlen(n->name)) + 1);
                if (n->kind == Kind::Dir && n->dir->pending)
                    number.emplace(n, next++);
            }
            put(out, uint32_t(c.size()));
            out += c;
        }
        if (!writeAll(out))
            return 1; // the window is gone
        // 'p' pause, 'r' resume; the end of the input means stop. A user's process can't signal one of root's.
        pollfd p{STDIN_FILENO, POLLIN, 0};
        char key = 0;
        while (::poll(&p, 1, 0) > 0) {
            if (::read(STDIN_FILENO, &key, 1) != 1)
                return 1;
            if (key == 'p' || key == 'r')
                scan.pause(key == 'p');
        }
    }
    QByteArray end;
    put(end, uint32_t(9));
    end += 'E';
    put(end, uint64_t(scan.excluded()));
    return writeAll(end) ? 0 : 1;
}

QByteArray helper::eraseRequest(const std::vector<fsops::Target> &items, bool contentOnly) {
    QJsonArray l;
    for (const fsops::Target &t : items) {
        QJsonArray known;
        for (const QByteArray &k : t.known)
            known.append(QString::fromLatin1(k.toBase64()));
        l.append(QJsonObject{{"path", QString::fromLatin1(t.path.toBase64())}, {"ino", QString::number(t.ino)}, {"dev", qint64(t.dev)}, {"folder", t.folder}, {"known", known}});
    }
    return QJsonDocument(QJsonObject{{"items", l}, {"contentOnly", contentOnly}}).toJson(QJsonDocument::Compact) + '\n';
}
fsops::Result helper::eraseAnswer(const QByteArray &json) {
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    fsops::Result r;
    r.done = o["done"].toInt();
    r.bytes = o["bytes"].toInteger();
    for (const auto &p : o["problems"].toArray())
        r.problems << p.toString();
    return r;
}
QString helper::program() {
    const QString image = qEnvironmentVariable("APPIMAGE");
    return image.isEmpty() ? QCoreApplication::applicationFilePath() : image;
}
int helper::erase() {
    std::string line;
    if (!std::getline(std::cin, line))
        return 2;
    const QJsonObject o = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
    std::vector<fsops::Target> items;
    for (const auto &v : o["items"].toArray()) {
        const QJsonObject t = v.toObject();
        fsops::Target x{QByteArray::fromBase64(t["path"].toString().toLatin1()), t["ino"].toString().toULongLong(), uint32_t(t["dev"].toInteger()), t["folder"].toBool(), {}};
        if (!x.path.startsWith('/') || !x.ino)
            return 2;
        for (const auto &k : t["known"].toArray())
            x.known.push_back(QByteArray::fromBase64(k.toString().toLatin1()));
        items.push_back(std::move(x));
    }
    const std::atomic<bool> go = false;
    const fsops::Result r = fsops::erase(items, o["contentOnly"].toBool(), go, [](const QByteArray &) {});
    writeAll(QJsonDocument(QJsonObject{{"done", r.done}, {"bytes", qint64(r.bytes)}, {"problems", QJsonArray::fromStringList(r.problems)}}).toJson(QJsonDocument::Compact));
    return 0;
}

AdminScan::AdminScan(Tree &t, const ScanOptions &o, const QString &prog, bool up) : tree(t), options(o), program(prog), elevate(up) {
    process.setReadChannel(QProcess::StandardOutput);
}
AdminScan::~AdminScan() {
    cancel();
}

void AdminScan::start(const std::vector<Node *> &dirs) {
    folders = dirs;
    QJsonArray places;
    for (const Node *n : dirs) {
        // The helper has another working folder.
        const QByteArray p = Tree::path(n);
        places.append(QString::fromLatin1(p.toBase64()));
    }
    const FilterSettings &f = options.filter;
    const QJsonObject o{{"places", places}, {"crossMounts", options.crossMounts}, {"threads", options.threads}, {"nice", options.nice}, {"ioClass", options.ioClass},
                        {"filter", QJsonObject{{"regex", f.regex}, {"folders", QJsonArray::fromStringList(f.folders)}, {"files", QJsonArray::fromStringList(f.files)},
                                               {"sizeOp", int(f.sizeOp)}, {"size", qint64(f.size)}, {"ageOp", int(f.ageOp)}, {"days", f.days}, {"hidden", f.hidden}}}};
    if (elevate)
        process.start("pkexec", {program, "--scan-helper"});
    else
        process.start(program, {"--scan-helper"});
    process.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
}

bool AdminScan::parse(std::vector<Batch> &out, size_t max) {
    const auto get = [&](qsizetype &p, auto &v) {
        memcpy(&v, buffer.constData() + p, sizeof v);
        p += sizeof v;
    };
    while (out.size() < max && buffer.size() - at >= 4) {
        uint32_t length;
        qsizetype p = at;
        get(p, length);
        if (buffer.size() - p < qsizetype(length))
            break;
        const qsizetype next = p + length;
        const char type = buffer[p++];
        if (type == 'E') {
            get(p, left);
            ended = true;
            at = next;
            return true;
        }
        uint32_t number, children;
        int32_t error;
        get(p, number);
        get(p, error);
        get(p, children);
        if (type != 'B' || number >= folders.size()) {
            trouble = QCoreApplication::translate("AdminScan", "The administrator scan sent something unreadable.");
            ended = true;
            return false;
        }
        Batch b;
        b.dir = folders[number];
        b.error = error;
        Arena *a = tree.arena();
        std::vector<Node *> files;
        for (uint32_t i = 0; i < children; ++i) {
            Node *n = a->node();
            uint8_t kind;
            get(p, kind);
            n->kind = Kind(kind);
            get(p, n->flags);
            get(p, n->size);
            get(p, n->alloc);
            get(p, n->time);
            get(p, n->ino);
            for (uint32_t *v : {&n->dev, &n->mode, &n->uid, &n->gid, &n->links})
                get(p, *v);
            const char *name = buffer.constData() + p;
            const size_t len = strlen(name);
            n->name = a->name({name, len});
            p += qsizetype(len) + 1;
            n->parent = b.dir;
            b.time = std::max(b.time, n->time);
            if (n->kind == Kind::Dir) {
                n->dir = a->dir();
                n->dir->ownTime = n->time;
                b.dirs++;
                if (!n->has(NotEntered)) {
                    n->dir->pending = 1;
                    b.toRead++;
                    folders.push_back(n);
                }
                b.children.push_back(n);
                continue;
            }
            b.size += n->size;
            b.alloc += n->alloc;
            b.files++;
            if (n->links > 1)
                b.linked.push_back(n);
            files.push_back(n);
        }
        if (options.group && !b.children.empty() && files.size() > 1) {
            Node *g = a->node();
            g->kind = Kind::Group;
            g->parent = b.dir;
            g->dir = a->dir();
            g->size = b.size;
            g->alloc = b.alloc;
            g->dir->files = files.size();
            for (Node *f : files) {
                f->parent = g;
                g->time = std::max(g->time, f->time);
            }
            g->dir->children = std::move(files);
            b.children.push_back(g);
        } else {
            b.children.insert(b.children.end(), files.begin(), files.end());
        }
        out.push_back(std::move(b));
        at = next;
    }
    if (at > (4 << 20) || at == buffer.size()) {
        buffer.remove(0, at);
        at = 0;
    }
    return true;
}

size_t AdminScan::take(std::vector<Batch> &out, size_t max, int ms) {
    if (ended)
        return 0;
    const size_t before = out.size();
    if (!process.bytesAvailable() && buffer.size() - at < 4 && ms > 0)
        process.waitForReadyRead(ms);
    buffer += process.read(8 << 20);
    parse(out, before + max);
    if (!ended && out.size() == before && process.state() == QProcess::NotRunning && !process.bytesAvailable()) {
        ended = true;
        const int code = process.exitCode();
        if (process.error() == QProcess::FailedToStart)
            trouble = QCoreApplication::translate("AdminScan", "The program that asks for administrator rights (pkexec) couldn't be started.");
        else if (code == 126 || code == 127)
            trouble = QCoreApplication::translate("AdminScan", "Administrator rights were not given.");
        else
            trouble = QCoreApplication::translate("AdminScan", "The administrator scan ended early.");
    }
    return out.size() - before;
}

bool AdminScan::done() {
    return ended;
}
void AdminScan::pause(bool on) {
    process.write(on ? "p" : "r");
}
void AdminScan::cancel() {
    if (process.state() == QProcess::NotRunning)
        return;
    process.closeWriteChannel(); // asks it to stop: root's process can't be killed from here
    process.closeReadChannel(QProcess::StandardOutput);
    process.waitForFinished(1500);
}
