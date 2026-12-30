// Tests of everything below the interface, on real files in a temporary folder.
#include "core/dupes.h"
#include "core/filter.h"
#include "core/format.h"
#include "core/fsops.h"
#include "core/helper.h"
#include "core/perms.h"
#include "core/report.h"
#include "core/scanner.h"
#include "core/watch.h"
#include <QBuffer>
#include <QDir>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QtTest>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

static const std::atomic<bool> go = false;
static const fsops::Step quiet = [](const QByteArray &) {};

class CoreTest : public QObject {
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> dir;
    QByteArray base;

    void write(const QByteArray &name, const QByteArray &data) {
        QDir().mkpath(QFileInfo(QFile::decodeName(base + '/' + name)).path());
        const int fd = ::open((base + '/' + name).constData(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        QVERIFY2(fd >= 0, name.constData());
        QCOMPARE(::write(fd, data.constData(), size_t(data.size())), ssize_t(data.size()));
        ::close(fd);
    }
    bool there(const QByteArray &name) {
        struct stat st;
        return ::lstat((base + '/' + name).constData(), &st) == 0;
    }
    static void drain(ScanSource &s, Tree &t) {
        std::vector<Batch> b;
        QElapsedTimer limit;
        limit.start();
        while (!s.done() && limit.elapsed() < 20000) {
            b.clear();
            s.take(b, 100, 50);
            for (Batch &x : b)
                t.attach(x);
        }
        QVERIFY(s.done());
    }
    std::unique_ptr<Tree> scan(ScanOptions o = {}, bool group = true) {
        auto t = std::make_unique<Tree>();
        o.group = group;
        t->setGroupingForScan(group);
        Scanner s(*t, o);
        s.start(t->setPlaces({base}));
        drain(s, *t);
        t->finish(false);
        return t;
    }
    Node *at(Tree &t, const QByteArray &name) { return t.find(base + '/' + name); }

    // Every total recomputed from the files must equal what the tree kept up to date.
    static void check(const Tree &t) {
        struct Sum {
            int64_t size = 0, alloc = 0;
            uint64_t files = 0, dirs = 0;
        };
        std::function<Sum(const Node *)> sum = [&](const Node *n) {
            Sum s;
            for (const Node *c : n->dir->children) {
                if (c->parent != n)
                    qFatal("wrong parent at %s", c->name);
                if (c->dir) {
                    const Sum x = sum(c);
                    s.size += x.size, s.alloc += x.alloc, s.files += x.files, s.dirs += x.dirs + (c->kind == Kind::Group ? 0 : 1);
                } else {
                    s.size += Tree::weight(c, Basis::Apparent), s.alloc += Tree::weight(c, Basis::Disk);
                    s.files += c->isFileLike();
                }
            }
            if (s.size != n->size || s.alloc != n->alloc || s.files != n->dir->files || s.dirs != n->dir->dirs || n->dir->pending)
                qFatal("totals of %s: size %lld/%lld alloc %lld/%lld files %llu/%llu dirs %llu/%llu pending %u", Tree::path(n).constData(), (long long)n->size, (long long)s.size,
                       (long long)n->alloc, (long long)s.alloc, (unsigned long long)n->dir->files, (unsigned long long)s.files, (unsigned long long)n->dir->dirs,
                       (unsigned long long)s.dirs, n->dir->pending);
            return s;
        };
        sum(t.root());
    }

private slots:
    void init() {
        dir = std::make_unique<QTemporaryDir>();
        base = QFile::encodeName(QDir(dir->path()).canonicalPath());
        write("a/one.txt", QByteArray(5000, 'x'));
        write("a/two.TXT", QByteArray(3000, 'y'));
        write("a/deep/er/three.bin", QByteArray(100000, 'z'));
        write("b/copy.bin", QByteArray(100000, 'z'));
        write("b/other.bin", QByteArray(99999, 'z') + 'q');
        write("top", "no extension");
    }
    void cleanup() {
        ::chmod((base + "/locked").constData(), 0755);
        // Qt can't remove names that aren't UTF-8.
        auto t = scan();
        fsops::erase({fsops::target(t->root(), true)}, true, go, quiet);
        dir.reset();
    }

    void totals() {
        auto t = scan();
        check(*t);
        QCOMPARE(t->root()->size, 5000 + 3000 + 100000 * 3 + 12);
        QCOMPARE(t->root()->dir->files, 6u);
        QCOMPARE(t->root()->dir->dirs, 4u);
        QCOMPARE(at(*t, "a/deep/er")->size, 100000);
        QVERIFY(!at(*t, "a/nothing"));
        t->setGrouping(false);
        check(*t);
        QCOMPARE(Tree::path(at(*t, "a/one.txt")), base + "/a/one.txt");
        t->setGrouping(true);
        check(*t);
        QCOMPARE(at(*t, "a/one.txt")->parent->kind, Kind::Group);
        QCOMPARE(Tree::path(at(*t, "a/one.txt")), base + "/a/one.txt");
    }
    void extensions() {
        auto t = scan();
        std::map<QString, uint64_t> n;
        for (const Extension &e : t->extensions())
            n[e.name] = e.files;
        QCOMPARE(n[".txt"], 2u);
        QCOMPARE(n[".bin"], 3u);
        QCOMPARE(n[""], 1u);
    }
    void hardLinks() {
        QCOMPARE(::link((base + "/b/copy.bin").constData(), (base + "/a/again.bin").constData()), 0);
        QCOMPARE(::link((base + "/b/copy.bin").constData(), (base + "/b/z.bin").constData()), 0);
        auto t = scan();
        check(*t);
        QCOMPARE(t->root()->size, 308012); // the extra names add nothing
        QVERIFY(!at(*t, "a/again.bin")->has(LinkCopy)); // the first in path order counts
        QVERIFY(at(*t, "b/copy.bin")->has(LinkCopy));
        QCOMPARE(t->otherNames(at(*t, "b/z.bin")).size(), 2u);
        t->remove(at(*t, "a/again.bin")); // another name takes over
        check(*t);
        QCOMPARE(t->root()->size, 308012);
        t->remove(at(*t, "b"));
        check(*t);
        QCOMPARE(t->root()->size, 108012);
    }
    void sparse() {
        const int fd = ::open((base + "/hole").constData(), O_WRONLY | O_CREAT, 0644);
        QCOMPARE(::ftruncate(fd, 50 << 20), 0);
        ::close(fd);
        auto t = scan();
        QCOMPARE(at(*t, "hole")->size, 50 << 20);
        QVERIFY(at(*t, "hole")->alloc < 65536);
        QVERIFY(at(*t, "hole")->has(Sparse));
    }
    void oddNames() {
        write("odd/new\nline", "1");
        write("odd/comma, \"quote\"", "22");
        write("odd/b\xff\xfe" "ad", "333"); // not UTF-8
        write("odd/.hidden", "4444");
        QVERIFY(::symlink("/", (base + "/odd/link").constData()) == 0); // must not be followed
        ::mkfifo((base + "/odd/pipe").constData(), 0600);               // must not block
        auto t = scan();
        check(*t);
        QCOMPARE(at(*t, "odd")->dir->files, 6u);
        QCOMPARE(at(*t, "odd/b\xff\xfe" "ad")->size, 3);
        QCOMPARE(at(*t, "odd/link")->kind, Kind::Link);
        for (const auto f : {report::Format::Csv, report::Format::Json}) {
            QBuffer b;
            b.open(QIODevice::ReadWrite);
            QVERIFY(report::saveTree(b, *t, f));
            b.seek(0);
            QString why;
            auto u = report::load(b, true, &why);
            QVERIFY2(u != nullptr, qPrintable(why));
            check(*u);
            QCOMPARE(u->root()->size, t->root()->size);
            QCOMPARE(u->root()->alloc, t->root()->alloc);
            QCOMPARE(u->root()->time, t->root()->time);
            QCOMPARE(u->root()->dir->files, t->root()->dir->files);
            QCOMPARE(at(*u, "odd/b\xff\xfe" "ad")->size, 3);
            QCOMPARE(at(*u, "odd/new\nline")->mode & 07777, at(*t, "odd/new\nline")->mode & 07777);
        }
    }
    void damagedReports() {
        auto t = scan();
        QBuffer whole;
        whole.open(QIODevice::ReadWrite);
        report::saveTree(whole, *t, report::Format::Json);
        const QByteArray good = whole.data();
        for (const QByteArray &bad : {QByteArray(), QByteArray("hello"), QByteArray("{}"), QByteArray("Path,Kind,Allocated\nx"), good.left(good.size() / 2),
                                      QByteArray("Path,Kind,Allocated\r\n/x/y,file,3\r\n"), QByteArray("\"")}) {
            QBuffer b;
            b.setData(bad);
            b.open(QIODevice::ReadOnly);
            QString why;
            QVERIFY(!report::load(b, true, &why));
            QVERIFY(!why.isEmpty());
        }
    }
    void unreadable() {
        if (!::getuid())
            QSKIP("root can read everything");
        write("locked/secret", "1");
        ::chmod((base + "/locked").constData(), 0);
        auto t = scan();
        QVERIFY(at(*t, "locked")->has(ReadError));
        QCOMPARE(t->root()->dir->errors, 1u);
        ::chmod((base + "/locked").constData(), 0755);
        t->clear(at(*t, "locked"));
        QCOMPARE(t->root()->dir->errors, 0u);
        ScanOptions o;
        Scanner s(*t, o);
        s.start({at(*t, "locked")});
        drain(s, *t);
        t->finish(false);
        check(*t);
        QVERIFY(at(*t, "locked/secret"));
    }
    void veryLongPaths() {
        // Longer than PATH_MAX: made step by step, as such paths come about.
        const QByteArray part(200, 'd');
        const int start = ::open(".", O_RDONLY);
        QCOMPARE(::chdir(base.constData()), 0);
        for (int i = 0; i < 30; ++i) {
            QCOMPARE(::mkdir(part.constData(), 0755), 0);
            QCOMPARE(::chdir(part.constData()), 0);
        }
        const int fd = ::open("end", O_WRONLY | O_CREAT, 0644);
        QCOMPARE(::write(fd, "abc", 3), 3);
        ::close(fd);
        QCOMPARE(::fchdir(start), 0);
        ::close(start);
        auto t = scan();
        check(*t);
        QCOMPARE(t->root()->dir->errors, 0u);
        QCOMPARE(t->root()->size, 308012 + 3);
        fsops::Result r = fsops::erase({fsops::target(at(*t, part), true)}, false, go, quiet);
        QVERIFY2(r.ok(), qPrintable(r.problems.join('\n')));
        QVERIFY(!there(part));
    }
    void filters() {
        write("a/node_modules/x/y.js", "1");
        ScanOptions o;
        o.filter.folders = {"node_modules", base + "/b"};
        o.filter.files = {"*.TXT"};
        auto t = scan(o);
        check(*t);
        QVERIFY(!at(*t, "a/node_modules") && !at(*t, "b") && !at(*t, "a/two.TXT"));
        QVERIFY(at(*t, "a/one.txt"));
        o.filter = {};
        o.filter.regex = true;
        o.filter.files = {R"(\.(txt|TXT)$)"};
        t = scan(o);
        QVERIFY(!at(*t, "a/two.TXT") && !at(*t, "a/one.txt") && at(*t, "top"));
        o.filter = {};
        o.filter.sizeOp = Compare::Less;
        o.filter.size = 4000;
        t = scan(o);
        QCOMPARE(t->root()->dir->files, 4u);
        QVERIFY(Filter::problem({true, {"("}, {}}).contains("("));
        QVERIFY(Filter::problem({false, {"("}, {}}).isEmpty());
    }
    void addAndChange() {
        auto t = scan();
        Node *n = t->arena()->node();
        n->kind = Kind::File;
        n->name = "new";
        n->size = 10;
        n->alloc = 4096;
        t->add(at(*t, "a"), n);
        check(*t);
        t->setFile(n, 20, 8192, 5);
        check(*t);
        t->remove(n);
        check(*t);
        t->remove(at(*t, "a/one.txt"));
        t->remove(at(*t, "a/two.TXT")); // the files group goes with its last file
        check(*t);
        QCOMPARE(at(*t, "a")->dir->children.size(), 1u);
    }
    void administratorHelper() {
        write("a/one more", "12");
        QCOMPARE(::link((base + "/b/copy.bin").constData(), (base + "/a/again.bin").constData()), 0);
        auto want = scan();
        Tree t;
        ScanOptions o;
        AdminScan s(t, o, HELPER_PROGRAM, false);
        s.start(t.setPlaces({base}));
        drain(s, t);
        t.finish(false);
        QCOMPARE(s.problem(), QString());
        check(t);
        QCOMPARE(t.root()->size, want->root()->size);
        QCOMPARE(t.root()->alloc, want->root()->alloc);
        QCOMPARE(t.root()->dir->files, want->root()->dir->files);
        QCOMPARE(t.root()->time, want->root()->time);
        QVERIFY(at(t, "a/deep/er/three.bin"));
        // A helper that dies must end the scan with a message, not hang it.
        Tree u;
        AdminScan dead(u, o, "/bin/false", false);
        dead.start(u.setPlaces({base}));
        std::vector<Batch> b;
        for (int i = 0; i < 100 && !dead.done(); ++i)
            dead.take(b, 10, 50);
        QVERIFY(dead.done());
        QVERIFY(!dead.problem().isEmpty());
    }
    void duplicates() {
        write("small1", "same");
        write("c/small2", "same");
        QCOMPARE(::link((base + "/b/copy.bin").constData(), (base + "/b/link.bin").constData()), 0); // not a duplicate: one file
        auto t = scan();
        for (const Hash h : {Hash::XXH3, Hash::SHA256, Hash::SHA512, Hash::SHA1, Hash::MD5, Hash::BLAKE2b}) {
            DupeOptions o;
            o.hash = h;
            DupeFinder d(*t, t->root(), o);
            d.start();
            d.wait();
            QVERIFY(d.progress().done);
            QCOMPARE(d.progress().filesDone, d.progress().filesTotal);
            QCOMPARE(d.progress().bytesDone, d.progress().bytesTotal);
            auto g = d.take();
            std::sort(g.begin(), g.end(), [](auto &a, auto &b) { return a.size < b.size; });
            QCOMPARE(g.size(), 2u);
            QCOMPARE(g[0].size, 4);
            QCOMPARE(g[1].files.size(), 2u);
            QCOMPARE(g[1].size, 100000);
        }
        QCOMPARE(hashFile(base + "/small1", Hash::SHA256), QByteArray("0967115f2813a3541eaef77de9d9d5773f1c0c04314b0bbfe4ff3b3b1c55b5d5"));
    }
    void sampledDuplicates() {
        // The same start, end and samples, but one byte differs in between: only a full read tells them apart.
        QByteArray big(70 << 20, 'a');
        write("big1", big);
        big[int(300 * 1024)] = 'b';
        write("big2", big);
        auto t = scan();
        for (const bool sampled : {false, true}) {
            DupeOptions o;
            o.smallest = 1 << 20;
            o.sparse = sampled;
            DupeFinder d(*t, t->root(), o);
            d.start();
            d.wait();
            const auto g = d.take();
            QCOMPARE(g.size(), sampled ? 1u : 0u);
            if (sampled)
                QVERIFY(g[0].probable);
        }
    }
    void permissions() {
        ::chmod((base + "/a/one.txt").constData(), 04755);
        ::chmod((base + "/b").constData(), 0777);
        ::chmod((base + "/a").constData(), 0755);
        ::chmod((base + "/a/two.TXT").constData(), 0644);
        auto t = scan();
        PermReader r(t->root(), {true, true});
        r.start();
        r.wait();
        std::map<QByteArray, uint16_t> found;
        for (const PermEntry &e : r.take())
            found[Tree::path(e.node).mid(base.size())] = e.notes;
        QVERIFY(found["/a/one.txt"] & SetUid);
        QVERIFY(found["/b"] & WorldWritable);
        QVERIFY(!found.count("/a/two.TXT"));
        QCOMPARE(format::mode(0104755), QString("-rwsr-xr-x"));
        QCOMPARE(format::mode(0041777), QString("drwxrwxrwt"));
        // user::rwx user:0:r-x group::r-- mask::r-x other::---
        const QByteArray acl = QByteArray::fromHex("02000000" "01000700ffffffff" "0200050000000000" "04000400ffffffff" "10000500ffffffff" "20000000ffffffff");
        QCOMPARE(aclText(acl), QString("user:root:r-x, mask:r-x"));
        QCOMPARE(aclText("x"), QString());
    }
    void erasing() {
        auto t = scan();
        const auto target = fsops::target(at(*t, "a"), true);
        write("a/deep/late", "made after the scan");
        fsops::Result r = fsops::erase({target}, false, go, quiet);
        QCOMPARE(r.problems.size(), 1); // the new file was kept, and said so
        QVERIFY(there("a/deep/late") && !there("a/one.txt") && !there("a/deep/er"));
        // Something else at the same path is not what was chosen.
        t = scan();
        const auto file = fsops::target(at(*t, "top"), true);
        ::rename((base + "/b/copy.bin").constData(), (base + "/top").constData());
        r = fsops::erase({file}, false, go, quiet);
        QCOMPARE(r.problems.size(), 1);
        QVERIFY(there("top"));
        // A link to a folder goes, the folder stays.
        QCOMPARE(::symlink((base + "/b").constData(), (base + "/tob").constData()), 0);
        t = scan();
        r = fsops::erase({fsops::target(at(*t, "tob"), true)}, false, go, quiet);
        QVERIFY(r.ok() && !there("tob") && there("b/other.bin"));
        r = fsops::erase({fsops::target(at(*t, "b"), true)}, true, go, quiet);
        QVERIFY(r.ok() && there("b") && !there("b/other.bin"));
        for (const char *p : {"/", "/usr", "/etc", "/home", "/usr/", "//"})
            QVERIFY2(fsops::isProtected(p), p);
        QVERIFY(fsops::isProtected(QFile::encodeName(QDir::homePath())));
        QVERIFY(!fsops::isProtected(base));
    }
    void moving() {
        auto t = scan();
        ::mkdir((base + "/to").constData(), 0755);
        write("to/top", "in the way");
        fsops::Result r = fsops::move({fsops::target(at(*t, "a"), true), fsops::target(at(*t, "top"), true)}, base + "/to", go, quiet);
        QCOMPARE(r.done, 1);
        QCOMPARE(r.problems.size(), 1);
        QVERIFY(there("to/a/deep/er/three.bin") && !there("a") && there("top"));
        r = fsops::move({fsops::target(at(*t, "b"), true)}, base + "/b", go, quiet);
        QCOMPARE(r.problems.size(), 1);
        QVERIFY(there("b/copy.bin"));
        // To another file system, which means copying.
        QTemporaryDir other("/dev/shm/lindirstat-test-XXXXXX");
        struct stat x, y;
        if (!other.isValid() || ::stat(base.constData(), &x) || ::stat(QFile::encodeName(other.path()).constData(), &y) || x.st_dev == y.st_dev)
            QSKIP("no second file system to move to");
        QCOMPARE(::symlink("copy.bin", (base + "/b/rel").constData()), 0);
        t = scan();
        const int64_t time = at(*t, "b/copy.bin")->time;
        r = fsops::move({fsops::target(at(*t, "b"), true)}, QFile::encodeName(other.path()), go, quiet);
        QVERIFY2(r.ok(), qPrintable(r.problems.join('\n')));
        QVERIFY(!there("b"));
        const QByteArray moved = QFile::encodeName(other.path()) + "/b/";
        QVERIFY(::lstat((moved + "copy.bin").constData(), &x) == 0 && x.st_size == 100000 && x.st_mtime == time);
        QCOMPARE(QFile::symLinkTarget(QFile::decodeName(moved + "rel")), QFile::decodeName(moved + "copy.bin"));
    }
    void smallCleanups() {
        QDir().mkpath(QFile::decodeName(base) + "/e/f/g");
        QDir().mkpath(QFile::decodeName(base) + "/a/h/i");
        fsops::Result r = fsops::removeEmptyFolders(base, go, quiet);
        QVERIFY(r.ok());
        QCOMPARE(r.done, 5);
        QVERIFY(!there("e") && !there("a/h") && there("a/deep/er"));

        const timespec old[2] = {{1000000, 0}, {1000000, 0}};
        for (const char *f : {"/a/deep/er/three.bin", "/a/one.txt", "/a/two.TXT"})
            ::utimensat(AT_FDCWD, (base + f).constData(), old, 0);
        r = fsops::datesFromContent(base + "/a", go, quiet);
        struct stat st;
        ::stat((base + "/a").constData(), &st);
        QCOMPARE(st.st_mtime, 1000000);

        write("zeros", QByteArray(4 << 20, 0) + "end");
        r = fsops::punchZeros({base + "/zeros"}, go, quiet);
        QVERIFY(r.ok());
        ::stat((base + "/zeros").constData(), &st);
        QCOMPARE(st.st_size, (4 << 20) + 3);
        QFile f(QFile::decodeName(base + "/zeros"));
        QVERIFY(f.open(QIODevice::ReadOnly) && f.readAll() == QByteArray(4 << 20, 0) + "end");
        QVERIFY(st.st_blocks * 512 < 1 << 20);
    }
    void linkingDuplicates() {
        fsops::Result r = fsops::hardLink({base + "/a/deep/er/three.bin", base + "/b/copy.bin", base + "/b/other.bin"}, go, quiet);
        QCOMPARE(r.done, 1);
        QCOMPARE(r.problems.size(), 1); // other.bin differs in its last byte
        struct stat x, y;
        ::stat((base + "/a/deep/er/three.bin").constData(), &x);
        ::stat((base + "/b/copy.bin").constData(), &y);
        QCOMPARE(x.st_ino, y.st_ino);
        QCOMPARE(QDir(QFile::decodeName(base + "/b")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).size(), 2);
    }
    void watching() {
        Watcher w;
        w.start({base, base + "/a"});
        QTRY_COMPARE(w.watched(), 2u);
        write("a/fresh", "123");
        QDir().mkpath(QFile::decodeName(base) + "/n/m");
        QTRY_COMPARE(w.watched(), 4u);
        write("n/m/inside", "4");
        QFile::remove(QFile::decodeName(base + "/top"));
        QSet<QByteArray> seen;
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                     for (const Change &c : w.take())
                                         seen.insert(changeName(c.type).toUtf8() + ' ' + c.path.mid(base.size()));
                                     return seen.contains("Created /a/fresh") && seen.contains("Created /n") && seen.contains("Created /n/m/inside") && seen.contains("Deleted /top");
                                 }()),
                                 5000);
        w.stop();
        QVERIFY(!w.running());
    }
    void sizes() {
        QCOMPARE(format::parseSize("1.5 KiB"), 1536);
        QCOMPARE(format::parseSize("2M"), 2 << 20);
        QCOMPARE(format::parseSize("42"), 42);
        bool ok = true;
        format::parseSize("many", &ok);
        QVERIFY(!ok);
        QVERIFY(!format::size(1048575).contains("1024"));
    }
    void pauseAndCancel() {
        for (int i = 0; i < 300; ++i)
            write("many/" + QByteArray::number(i) + "/f", "1");
        Tree t;
        Scanner s(t, {});
        s.pause(true);
        s.start(t.setPlaces({base}));
        std::vector<Batch> b;
        QCOMPARE(s.take(b, 100, 100), 0u);
        s.pause(false);
        QVERIFY(s.take(b, 1, 2000) == 1);
        t.attach(b[0]);
        s.cancel();
        t.markUnfinished();
        QCOMPARE(t.root()->dir->pending, 0u);
        QVERIFY(t.find(base + "/a")->has(Unfinished));
    }

    // Needs a file system with shared blocks (btrfs, XFS): REFLINK_DIR=/a/folder/on/it
    void sharing() {
        const QByteArray place = qgetenv("REFLINK_DIR");
        if (place.isEmpty())
            QSKIP("REFLINK_DIR isn't set");
        QVERIFY(fsops::canShareBlocks(place));
        const QByteArray keep = std::exchange(base, place);
        const auto back = qScopeGuard([&] { base = keep; });
        QByteArray data(8 << 20, 0);
        for (qsizetype i = 0; i < data.size(); ++i)
            data[i] = char(i * 2654435761u >> 13);
        QByteArray other = data;
        other[5000000] = char(other[5000000] + 1);
        write("one", data), write("two", data), write("three", other);
        ::sync();
        struct statvfs a, b;
        QVERIFY(!::statvfs(place.constData(), &a));
        const fsops::Result r = fsops::shareBlocks({base + "/one", base + "/two"}, go, quiet);
        QVERIFY2(r.ok(), qPrintable(r.problems.join('\n')));
        QCOMPARE(r.done, 1);
        QCOMPARE(r.bytes, int64_t(data.size()));
        // A file that differs in one byte must stay as it is.
        fsops::shareBlocks({base + "/one", base + "/three"}, go, quiet);
        ::sync();
        for (int i = 0; i < 100 && (::statvfs(place.constData(), &b), int64_t(b.f_bfree - a.f_bfree) * int64_t(b.f_bsize) < data.size() * 9 / 10); ++i)
            ::sync(), QTest::qWait(100);
        QVERIFY2(int64_t(b.f_bfree - a.f_bfree) * int64_t(b.f_bsize) >= data.size() * 9 / 10, "the file system has no more room than before");
        for (const auto &[n, want] : {std::pair{"/one", &data}, {"/two", &data}, {"/three", &other}}) {
            QFile f(QFile::decodeName(base + n));
            QVERIFY(f.open(QIODevice::ReadOnly) && f.readAll() == *want);
        }
        // Still two files: a change in one doesn't show in the other.
        write("two", "changed");
        QFile f(QFile::decodeName(base + "/one"));
        QVERIFY(f.open(QIODevice::ReadOnly) && f.readAll() == data);
    }

    void trash() {
        // One trash on the same file system, one that has to go to a trash folder on the item's own file system.
        const QByteArray other = QFile::encodeName(QCoreApplication::applicationDirPath() + "/test-data");
        struct stat a, b;
        for (const QByteArray &data : {base + "/data", other}) {
            QVERIFY(QDir().mkpath(QFile::decodeName(data)));
            qputenv("XDG_DATA_HOME", data);
            QVERIFY(!::stat(base.constData(), &a) && !::stat(data.constData(), &b));
            const bool same = a.st_dev == b.st_dev;
            const QByteArray name = "trashtest-" + QByteArray::number(::getpid());
            write(name + "/one", "abc");
            fsops::Target t{base + '/' + name};
            QVERIFY(!::stat(t.path.constData(), &a));
            t.ino = a.st_ino, t.dev = uint32_t(a.st_dev), t.folder = true;
            const fsops::Result r = fsops::trash({t}, go, quiet);
            QVERIFY2(r.ok() && r.done == 1, qPrintable(r.problems.join('\n')));
            QVERIFY(!there(name));
            QByteArray found;
            for (const auto &x : fsops::trashes())
                if (QFileInfo::exists(QFile::decodeName(x.folder + "/files/" + name + "/one")))
                    found = x.folder;
            QVERIFY(!found.isEmpty());
            QCOMPARE(found.startsWith(data), same);
            QVERIFY(QFile::remove(QFile::decodeName(found + "/files/" + name + "/one")) && QDir().rmdir(QFile::decodeName(found + "/files/" + name)));
            QVERIFY(QFile::remove(QFile::decodeName(found + "/info/" + name + ".trashinfo")));
            if (!same) // leave nothing behind if it was made for this
                for (const char *part : {"/files", "/info", ""})
                    ::rmdir((found + part).constData());
        }
        QDir(QFile::decodeName(other)).removeRecursively();
    }
};
int main(int argc, char **argv) {
    const rlimit none{1, 1}; // a crash here is for the terminal, not for the desktop's crash reporter
    ::setrlimit(RLIMIT_CORE, &none);
    QCoreApplication app(argc, argv);
    CoreTest t;
    return QTest::qExec(&t, argc, argv);
}
#include "coretest.moc"
