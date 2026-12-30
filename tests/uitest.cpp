// Tests of the window, on the invisible "offscreen" platform and in a temporary folder of their own.
// With SHOTS=folder in the environment they also save pictures of every view (SHOTS_LOAD=scan.csv: of that scan).
#include "core/fsops.h"
#include "core/helper.h"
#include "core/report.h"
#include "ui/dialogs.h"
#include "ui/mainwindow.h"
#include "ui/settingsdialog.h"
#include "ui/theme.h"
#include "ui/treemap.h"
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QHeaderView>
#include <QLabel>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QProcess>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QtTest>
#include <cmath>
#include <set>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

class UiTest : public QObject {
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> made;
    struct {
        QString at;
        const QString &path() const { return at; }
    } dir;
    QString base;
    QStringList asked; // what dialogs said that opened in a test; nobody is there to close them
    QTimer closer;
    int agree = 0; // so many dialogs get a yes, the others are closed

    void write(const QString &name, qint64 size, char fill = 'x') {
        QDir().mkpath(QFileInfo(base + '/' + name).path());
        QFile f(base + '/' + name);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QCOMPARE(f.write(QByteArray(size, fill)), size);
    }
    bool there(const QString &name) { return QFileInfo::exists(base + '/' + name); }
    static void scanned(MainWindow &w, const QString &place) {
        QSignalSpy done(w.session(), &Session::finished);
        w.scan({place});
        QVERIFY(done.count() || done.wait(20000));
        QVERIFY(!w.session()->scanning());
    }
    Node *at(MainWindow &w, const QString &name) { return w.session()->tree()->find(QFile::encodeName(base + (name.isEmpty() ? "" : "/" + name))); }
    static void settle(MainWindow &w) {
        QTRY_VERIFY_WITH_TIMEOUT(!w.jobs()->busy(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w.session()->scanning(), 10000);
        QCoreApplication::processEvents();
    }
    static void rows(QTreeView *v, const QModelIndex &parent, const std::function<void(const QModelIndex &)> &f) {
        for (int i = 0; i < v->model()->rowCount(parent); ++i) {
            const QModelIndex x = v->model()->index(i, 0, parent);
            f(x);
            if (v->isExpanded(x))
                rows(v, x, f);
        }
    }
    static void shot(QWidget &w, const QString &name) {
        const QString to = qEnvironmentVariable("SHOTS");
        if (to.isEmpty())
            return;
        QDir().mkpath(to);
        QTest::qWait(60);
        QVERIFY(w.grab().save(to + '/' + name + ".png"));
    }

private slots:
    void initTestCase() {
        made = std::make_unique<QTemporaryDir>();
        QVERIFY(made->isValid());
        dir.at = made->path();
        connect(&closer, &QTimer::timeout, this, [this] {
            QWidget *d = QApplication::activeModalWidget();
            if (!d)
                return;
            QStringList t;
            for (const QLabel *l : d->findChildren<QLabel *>())
                t << l->text();
            for (const QPlainTextEdit *l : d->findChildren<QPlainTextEdit *>())
                t << l->toPlainText();
            asked << t.join(" | ");
            if (agree > 0) {
                --agree;
                for (auto *b : d->findChildren<QDialogButtonBox *>())
                    for (QAbstractButton *x : b->buttons())
                        if (b->buttonRole(x) == QDialogButtonBox::AcceptRole)
                            return x->click();
            }
            qWarning("Dialog: %s", qPrintable(asked.last()));
            d->close();
        });
        closer.start(150);
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir.path() + "/data")); // the trash the tests use
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(dir.path() + "/config"));
        qputenv("LINDIRSTAT_NO_UPDATE_CHECK", "1");
        QVERIFY(Settings::fileName().startsWith(QCoreApplication::applicationDirPath()) && Settings::get().store().fileName() == Settings::fileName());
        Settings::get().askErase = Settings::get().askTrash = Settings::get().askCleanup = false;
    }
    void init() {
        asked.clear();
        base = dir.path() + "/files";
        QDir().mkpath(base);
        QDir().mkpath(dir.path() + "/data");
        write("big.iso", 900000);
        write("docs/letter.txt", 5000);
        write("docs/notes.txt", 15000, 'n');
        write("docs/deep/er/book.pdf", 200000);
        write("photos/a.jpg", 120000, 'a');
        write("photos/b.jpg", 120000, 'a'); // the same content
        write("photos/c.jpg", 80000, 'c');
        QDir().mkpath(base + "/nothing/here");
    }
    void cleanup() {
        QCOMPARE(asked, QStringList()); // the tests that expect one empty the list themselves
        QVERIFY(base.startsWith(dir.path() + "/"));
        QVERIFY(QDir(base).removeRecursively());
    }

    void splits_data() {
        QTest::addColumn<int>("layout");
        for (int i = 0; i < int(treemap::Layout::Count); ++i)
            QTest::addRow("layout %d", i) << i;
    }
    // Shares neither overlap nor leave gaps, and each gets the area its weight asks for.
    void splits() {
        QFETCH(int, layout);
        QRandomGenerator rnd(7);
        for (int round = 0; round < 60; ++round) {
            const QRect r(rnd.bounded(50), rnd.bounded(50), 40 + rnd.bounded(500), 40 + rnd.bounded(400));
            std::vector<int64_t> w(size_t(1 + rnd.bounded(60)));
            int64_t total = 0;
            for (int64_t &x : w)
                total += x = 1 + int64_t(std::pow(2.0, rnd.bounded(20.0)));
            std::sort(w.rbegin(), w.rend());
            for (int turn = 0; turn < 4; ++turn) {
                const auto parts = treemap::split(r, w, total, treemap::Layout(layout), round % 3, turn);
                QCOMPARE(parts.size(), w.size());
                std::vector<uint8_t> hit(size_t(r.width() * r.height()));
                for (size_t i = 0; i < parts.size(); ++i) {
                    const QRect &p = parts[i];
                    if (p.isEmpty())
                        continue;
                    QVERIFY(r.contains(p));
                    for (int y = p.top(); y <= p.bottom(); ++y)
                        for (int x = p.left(); x <= p.right(); ++x)
                            hit[size_t((y - r.top()) * r.width() + x - r.left())]++;
                    const double want = double(w[i]) / double(total) * r.width() * r.height();
                    // ends lie on whole pixels, so an area may be off by its edges
                    QVERIFY2(std::abs(p.width() * p.height() - want) <= 2.0 * (p.width() + p.height()) + 4, qPrintable(QString("area %1 instead of %2").arg(p.width() * p.height()).arg(want)));
                }
                QCOMPARE(std::count(hit.begin(), hit.end(), 1), qsizetype(hit.size()));
            }
        }
    }
    // Neighbours along the two curves touch each other: that's what they are for.
    void curves() {
        for (const auto l : {treemap::Layout::Hilbert, treemap::Layout::Moore}) {
            const std::vector<int64_t> w(64, 1);
            const auto p = treemap::split(QRect(0, 0, 512, 512), w, 64, l, 0, 0);
            for (size_t i = 0; i < p.size(); ++i) {
                QCOMPARE(p[i].size(), QSize(64, 64));
                if (i || l == treemap::Layout::Moore) {
                    const QPoint d = p[i].topLeft() - p[(i + p.size() - 1) % p.size()].topLeft();
                    QVERIFY2(d.manhattanLength() == 64, qPrintable(QString("layout %1, step %2: %3,%4").arg(int(l)).arg(i).arg(d.x()).arg(d.y())));
                }
            }
        }
    }

    void scanAndSelect() {
        MainWindow w;
        w.show();
        scanned(w, base);
        Session *s = w.session();
        QCOMPARE(s->root()->dir->files, 7u);
        auto *m = static_cast<TreeModel *>(w.treeView()->model());
        // biggest first, below the scanned folder
        const QModelIndex top = m->index(0, 0);
        QVERIFY(w.treeView()->isExpanded(top));
        QCOMPARE(m->node(m->index(0, 0, top))->name, std::string("big.iso").c_str());
        // graph -> tree
        Node *book = at(w, "docs/deep/er/book.pdf");
        QVERIFY(book);
        s->select({book}, w.graphPane());
        QCOMPARE(m->node(w.treeView()->currentIndex()), book);
        QVERIFY(w.treeView()->selectionModel()->isSelected(w.treeView()->currentIndex()));
        // tree -> session
        w.treeView()->setCurrentIndex(m->indexOf(at(w, "photos")));
        QCOMPARE(s->current(), at(w, "photos"));
        // all graphs know what lies where
        for (const auto k : {GraphKind::Treemap, GraphKind::Sunburst, GraphKind::Flame}) {
            w.setGraph(k);
            QCoreApplication::processEvents();
            w.graphPane()->view()->picture();
            std::set<Node *> seen;
            for (int y = 0; y < w.graphPane()->view()->height(); y += 3)
                for (int x = 0; x < w.graphPane()->view()->width(); x += 3)
                    if (Node *n = w.graphPane()->view()->nodeAt(QPointF(x, y)))
                        seen.insert(n);
            QVERIFY2(seen.count(at(w, "big.iso")), qPrintable(QString::number(int(k))));
            QVERIFY(seen.count(book) || k != GraphKind::Treemap);
        }
        // zoom
        w.setGraph(GraphKind::Treemap);
        s->select({book}, nullptr);
        w.graphPane()->view()->zoomIn();
        QCOMPARE(s->zoom(), at(w, "docs"));
        w.graphPane()->view()->zoomOut();
        QCOMPARE(s->zoom(), s->root());
    }
    void sorting() {
        MainWindow w;
        w.show();
        scanned(w, base);
        w.treeView()->expandAll();
        QCoreApplication::processEvents();
        for (int c = 0; c < w.treeView()->model()->columnCount(); ++c)
            for (const auto o : {Qt::AscendingOrder, Qt::DescendingOrder}) {
                w.treeView()->sortByColumn(c, o);
                size_t n = 0;
                rows(w.treeView(), {}, [&](const QModelIndex &i) {
                    ++n;
                    for (int k = 0; k < w.treeView()->model()->columnCount(); ++k)
                        i.siblingAtColumn(k).data();
                });
                QVERIFY(n >= 10);
            }
        w.treeView()->sortByColumn(0, Qt::AscendingOrder);
        QStringList l;
        const QModelIndex top = w.treeView()->model()->index(0, 0);
        for (int i = 0; i < w.treeView()->model()->rowCount(top); ++i)
            l << w.treeView()->model()->index(i, 0, top).data().toString();
        QCOMPARE(l.mid(0, 4), QStringList({"big.iso", "docs", "nothing", "photos"}));
        w.treeView()->sortByColumn(TreeModel::Disk, Qt::DescendingOrder);
    }
    void refresh() {
        MainWindow w;
        w.show();
        scanned(w, base);
        write("docs/new.bin", 300000);
        QVERIFY(QFile::remove(base + "/photos/c.jpg"));
        QSignalSpy done(w.session(), &Session::finished);
        w.session()->refresh({w.session()->root()});
        QVERIFY(done.count() || done.wait(10000));
        QVERIFY(at(w, "docs/new.bin"));
        QVERIFY(!at(w, "photos/c.jpg"));
        QCOMPARE(w.session()->root()->dir->files, 7u);
        QCOMPARE(w.session()->root()->size, 900000 + 5000 + 15000 + 200000 + 240000 + 300000);
    }
    void erasing() {
        MainWindow w;
        w.show();
        scanned(w, base);
        w.treeView()->expandAll();
        w.eraseItems({at(w, "docs"), at(w, "big.iso")}, false, true);
        settle(w);
        QVERIFY(!there("docs") && !there("big.iso") && there("photos/a.jpg"));
        QVERIFY(!at(w, "docs"));
        QCOMPARE(w.session()->root()->size, 320000);
        w.eraseItems({at(w, "photos")}, true, true);
        settle(w);
        QVERIFY(there("photos") && !there("photos/a.jpg"));
        QCOMPARE(at(w, "photos")->dir->files, 0u);
        QCOMPARE(w.session()->root()->size, 0);
    }
    void trashing() {
        MainWindow w;
        w.show();
        scanned(w, base);
        w.trashItems({at(w, "docs")}, true);
        settle(w);
        QVERIFY(!there("docs") && !at(w, "docs"));
        QVERIFY(QFileInfo::exists(dir.path() + "/data/Trash/files/docs/letter.txt"));
        QVERIFY(QFileInfo::exists(dir.path() + "/data/Trash/info/docs.trashinfo"));
    }
    void duplicates() {
        MainWindow w;
        w.show();
        scanned(w, base);
        w.dupePane()->start();
        QTRY_VERIFY_WITH_TIMEOUT(!w.dupePane()->running(), 10000);
        QCOMPARE(w.dupePane()->model()->all().size(), size_t(1));
        const auto &g = *w.dupePane()->model()->all().begin();
        QCOMPARE(g.files.size(), size_t(2));
        emit w.dupePane()->linkWanted({{at(w, "photos/a.jpg"), at(w, "photos/b.jpg")}}, false);
        settle(w);
        struct stat a, b;
        QVERIFY(!::stat(QFile::encodeName(base + "/photos/a.jpg"), &a) && !::stat(QFile::encodeName(base + "/photos/b.jpg"), &b));
        QCOMPARE(a.st_ino, b.st_ino);
        QCOMPARE(at(w, "photos")->size, 200000); // counted once now
    }
    void searching() {
        MainWindow w;
        w.show();
        scanned(w, base);
        w.tabWidget()->setCurrentWidget(w.searchPane());
        QSignalSpy found(w.searchPane(), &SearchPane::found);
        w.searchPane()->searchFor("*.jpg");
        QTRY_COMPARE_WITH_TIMEOUT(found.count(), 1, 5000);
        QCOMPARE(found[0][0].toInt(), 3);
        w.searchPane()->searchFor("er");
        QTRY_COMPARE_WITH_TIMEOUT(found.count(), 2, 5000);
        QCOMPARE(found[1][0].toInt(), 1); // letter.txt
    }
    void grouping() {
        MainWindow w;
        w.show();
        write("mixed/one", 10);
        write("mixed/two", 10);
        write("mixed/sub/three", 10);
        for (int i = 0; i < 3; ++i)
            write(QString("mixed/f%1").arg(i), 100);
        scanned(w, base);
        const int64_t size = w.session()->root()->size;
        const uint32_t files = w.session()->root()->dir->files;
        for (const bool on : {false, true, false, true}) {
            w.treeView()->expandAll();
            w.session()->setGrouping(on);
            QCoreApplication::processEvents();
            QCOMPARE(w.session()->root()->size, size);
            QCOMPARE(w.session()->root()->dir->files, files);
            QVERIFY(at(w, "mixed/one"));
            rows(w.treeView(), {}, [&](const QModelIndex &i) { i.data(); });
        }
    }
    void scanWhileScanning() {
        MainWindow w;
        w.show();
        for (int i = 0; i < 12; ++i) {
            w.scan({i % 2 ? base : QString("/usr/include")});
            QTest::qWait(i * 7);
            if (i == 5)
                w.session()->stop();
            if (i == 7) {
                w.session()->setPaused(true);
                QTest::qWait(30);
                w.session()->setPaused(false);
            }
            w.setGraph(GraphKind(i % 3));
            w.setArrangement(Arrangement(i % 5));
        }
        QTRY_VERIFY_WITH_TIMEOUT(!w.session()->scanning(), 20000);
        QCOMPARE(w.session()->root()->dir->files, 7u);
        w.setGraph(GraphKind::Treemap);
        w.setArrangement(Arrangement::GraphBelow);
    }
    void closeWhileScanning() {
        for (int i = 0; i < 4; ++i) {
            auto w = std::make_unique<MainWindow>();
            w->show();
            w->scan({"/usr/share"});
            QTest::qWait(20 + 40 * i);
        }
    }
    void savedScan() {
        MainWindow w;
        w.show();
        scanned(w, base);
        for (const QString ending : {"csv", "json"}) {
            const QString n = dir.path() + "/scan." + ending;
            QFile f(n);
            QVERIFY(f.open(QIODevice::WriteOnly) && report::saveTree(f, *w.session()->tree(), report::formatFor(n)));
            f.close();
            MainWindow v;
            v.show();
            v.open(n);
            QVERIFY(v.session()->fromFile());
            QCOMPARE(v.session()->root()->size, w.session()->root()->size);
            QCOMPARE(v.session()->root()->dir->files, 7u);
        }
    }
    void ownCommand() {
        MainWindow w;
        w.show();
        write("odd '$(touch hacked)' name.txt", 100);
        scanned(w, base);
        Cleanup c;
        c.title = "Copy";
        c.command = "cp \"$ITEM\" \"$PARENT/copy of $NAME\"";
        c.ask = false;
        c.after = 2;
        Settings::get().cleanups = {c};
        w.session()->select({at(w, "odd '$(touch hacked)' name.txt")}, nullptr);
        QMenu *clean = nullptr;
        for (QAction *x : w.menuBar()->actions())
            if (x->text().contains("lean"))
                clean = x->menu();
        QVERIFY(clean);
        emit clean->aboutToShow();
        QAction *mine = nullptr;
        for (QAction *x : clean->actions())
            if (x->text() == "Copy")
                mine = x;
        QVERIFY(mine && mine->isEnabled());
        mine->trigger();
        settle(w);
        QVERIFY(there("copy of odd '$(touch hacked)' name.txt"));
        QVERIFY(!there("hacked"));
        QVERIFY(at(w, "copy of odd '$(touch hacked)' name.txt"));
    }
    void watching() {
        MainWindow w;
        w.show();
        scanned(w, base);
        w.watchPane()->toggle();
        auto *v = w.watchPane()->findChild<QTreeView *>();
        QVERIFY(v);
        QTest::qWait(300);
        write("docs/fresh.txt", 10);
        QVERIFY(QFile::rename(base + "/photos/c.jpg", base + "/photos/d.jpg"));
        QDir().mkpath(base + "/docs/newer");
        QTest::qWait(300);
        write("docs/newer/inside.txt", 10); // in a folder that didn't exist when the watch began
        const auto has = [&](const QString &n) {
            for (int i = 0; i < v->model()->rowCount(); ++i)
                if (v->model()->index(i, 2).data().toString().contains(n))
                    return true;
            return false;
        };
        QTRY_VERIFY(has("fresh.txt") && has("d.jpg") && has("inside.txt"));
        w.watchPane()->toggle();
    }
    void permissions() {
        MainWindow w;
        w.show();
        QVERIFY(QFile::setPermissions(base + "/docs/notes.txt", QFile::Permissions(0x7777)));
        scanned(w, base);
        w.permPane()->start();
        QTRY_VERIFY(!w.permPane()->entries().empty());
        QTRY_VERIFY(std::any_of(w.permPane()->entries().begin(), w.permPane()->entries().end(), [](const PermEntry &e) { return !strcmp(e.node->name, "notes.txt") && e.notes; }));
    }
    // Reading and deleting what belongs to root, through a stand-in for pkexec that needs no password.
    void administrator() {
        const auto away = qScopeGuard([&] { QProcess::execute("sudo", {"-n", "rm", "-rf", "--", base + "/vault"}); });
        if (QProcess::execute("sudo", {"-n", "true"}))
            QSKIP("sudo needs a password here");
        write("bin/pkexec", 0);
        QFile f(base + "/bin/pkexec");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("#!/bin/sh\nexec sudo -n \"$@\"\n");
        f.close();
        QVERIFY(f.setPermissions(QFile::Permissions(0x7755)));
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", QFile::encodeName(base + "/bin:") + path);
        write("vault/secret.bin", 70000);
        write("vault/deep/other.bin", 30000);
        QCOMPARE(QProcess::execute("sudo", {"-n", "chown", "-R", "root:root", base + "/vault"}), 0);
        QCOMPARE(QProcess::execute("sudo", {"-n", "chmod", "700", base + "/vault"}), 0);
        MainWindow w;
        w.show();
        scanned(w, base);
        QVERIFY(at(w, "vault")->has(ReadError));
        QVERIFY(!at(w, "vault/secret.bin"));
        QSignalSpy done(w.session(), &Session::finished);
        w.scan({base}, true);
        QVERIFY(done.count() || done.wait(20000));
        QVERIFY(at(w, "vault/secret.bin") && at(w, "vault/deep/other.bin"));
        QCOMPARE(at(w, "vault")->size, 100000);
        agree = 1; // "Delete as administrator"
        w.eraseItems({at(w, "vault")}, false, true);
        settle(w);
        QTRY_VERIFY_WITH_TIMEOUT(!there("vault") && !w.jobs()->busy(), 10000);
        settle(w);
        QCOMPARE(agree, 0);
        QCOMPARE(asked.size(), 1);
        QVERIFY(!at(w, "vault"));
        QVERIFY(there("docs/letter.txt"));
        asked.clear();
        qputenv("PATH", path);
    }
    void updating() {
        const QByteArray good = QByteArray(300000, 'q') + "new version";
        QByteArray sent = good;
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QString url = QString("http://127.0.0.1:%1").arg(server.serverPort());
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            QTcpSocket *c = server.nextPendingConnection();
            connect(c, &QTcpSocket::readyRead, c, [&, c] {
                const QByteArray ask = c->readAll();
                const QByteArray body = ask.startsWith("GET /app") ? sent
                    : QString(R"({"tag_name":"v99.1","html_url":"%1/page","body":"Better.","assets":[
                        {"name":"lindirstat_99.1_amd64.deb","browser_download_url":"%1/deb","digest":"sha256:0"},
                        {"name":"LinDirStat-99.1-x86_64.AppImage","browser_download_url":"%1/app","digest":"sha256:%2"}]})")
                          .arg(url, QString::fromLatin1(QCryptographicHash::hash(good, QCryptographicHash::Sha256).toHex())).toUtf8();
                c->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                c->disconnectFromHost();
            });
        });
        const QString app = base + "/LinDirStat.AppImage";
        write("LinDirStat.AppImage", 1000);
        qputenv("LINDIRSTAT_UPDATE_URL", url.toUtf8() + "/latest");
        QVERIFY(Updater::newer("1.10", "1.9.3") && !Updater::newer("1.0.0", "1.0.0") && !Updater::newer("0.9", "1.0"));
        for (const bool damaged : {true, false}) {
            Updater plain(nullptr);
            QSignalSpy seen(&plain, &Updater::available);
            plain.check(true);
            QVERIFY(seen.wait(5000));
            QCOMPARE(plain.version, "99.1");
            QVERIFY(!plain.canInstall()); // run from a build folder
            qputenv("APPIMAGE", QFile::encodeName(app));
            Updater u(nullptr);
            QSignalSpy found(&u, &Updater::available), failed(&u, &Updater::failed), installed(&u, &Updater::installed);
            u.check(false);
            QVERIFY(found.wait(5000) && u.canInstall());
            sent = damaged ? good.left(good.size() - 1) + "!" : good;
            u.install();
            QTRY_COMPARE(failed.count() + installed.count(), 1);
            QCOMPARE(installed.count(), damaged ? 0 : 1);
            QCOMPARE(QFileInfo(app).size(), damaged ? 1000 : good.size());
            QVERIFY(!QFile::exists(app + ".new"));
            qunsetenv("APPIMAGE");
        }
        QVERIFY(QFileInfo(app).isExecutable());
        qunsetenv("LINDIRSTAT_UPDATE_URL");
    }
    void fileManagers() {
        QString why;
        QVERIFY(!integration::installed());
        QVERIFY2(integration::set(true, &why), qPrintable(why));
        QVERIFY(integration::installed());
        const QString data = dir.path() + "/data";
        QStringList l = QDir(data + "/nautilus/scripts").entryList(QDir::Files);
        QCOMPARE(l.size(), 1);
        QCOMPARE(QProcess::execute("bash", {"-n", data + "/nautilus/scripts/" + l[0]}), 0);
        QVERIFY(QFileInfo(data + "/nautilus/scripts/" + l[0]).isExecutable());
        QVERIFY(QFile::exists(data + "/kio/servicemenus/lindirstat.desktop") && QFile::exists(data + "/nemo/actions/lindirstat.nemo_action"));
        QVERIFY(integration::set(false, &why));
        QVERIFY(!integration::installed() && QDir(data + "/nautilus/scripts").entryList(QDir::Files).isEmpty());
    }
    void settingsPages() {
        for (int i = 0; i < 9; ++i) {
            SettingsDialog d(nullptr, i);
            d.show();
            QCoreApplication::processEvents();
            shot(d, QString("settings-%1").arg(i));
        }
    }

    // BIG=/ measures how long the window stands still with a really large scan.
    void large() {
        const QString place = qEnvironmentVariable("BIG");
        if (place.isEmpty())
            QSKIP("BIG isn't set");
        MainWindow w;
        w.resize(1600, 1000);
        w.show();
        QElapsedTimer beat;
        qint64 longest = 0;
        QTimer pulse;
        connect(&pulse, &QTimer::timeout, this, [&] { longest = std::max(longest, beat.restart()); });
        const auto measure = [&](const char *what, const std::function<void()> &f, const std::function<bool()> &over) {
            QCoreApplication::processEvents();
            longest = 0;
            beat.start();
            pulse.start(0);
            QElapsedTimer t;
            t.start();
            f();
            while (!over() && t.elapsed() < 200000)
                QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
            QTest::qWait(300);
            longest = std::max(longest, beat.elapsed());
            pulse.stop();
            fprintf(stderr, "%-28s %7lld ms, longest standstill %lld ms\n", what, (long long)t.elapsed() - 300, (long long)longest);
        };
        const auto now = [] { return true; };
        Session *s = w.session();
        bool done = false;
        connect(s, &Session::finished, this, [&] { done = true; });
        measure("scan", [&] { w.scan({place}); }, [&] { return done; });
        fprintf(stderr, "%s files\n", qPrintable(format::count(s->root()->dir->files)));
        measure("sunburst", [&] { w.setGraph(GraphKind::Sunburst); }, now);
        measure("flame", [&] { w.setGraph(GraphKind::Flame); }, now);
        measure("treemap", [&] { w.setGraph(GraphKind::Treemap); }, now);
        measure("sort by name", [&] { w.treeView()->sortByColumn(0, Qt::AscendingOrder); }, now);
        measure("sort by size", [&] { w.treeView()->sortByColumn(TreeModel::Disk, Qt::DescendingOrder); }, now);
        w.tabWidget()->setCurrentWidget(w.searchPane());
        measure("search *.png", [&] { w.searchPane()->searchFor("*.png"); }, now);
        measure("search everything", [&] { w.searchPane()->searchFor("e"); }, now);
        w.tabWidget()->setCurrentIndex(0);
        measure("switch to size", [&] { s->setBasis(Basis::Apparent); }, now);
        measure("switch to disk", [&] { s->setBasis(Basis::Disk); }, now);
        measure("ungroup files", [&] { s->setGrouping(false); }, now);
        measure("group files", [&] { s->setGrouping(true); }, now);
        measure("permissions", [&] { w.permPane()->start(); }, [&] { return !w.permPane()->running(); });
        QFile f("/proc/self/status");
        if (f.open(QIODevice::ReadOnly))
            for (const QByteArray &l : f.readAll().split('\n'))
                if (l.startsWith("VmHWM"))
                    fprintf(stderr, "%s\n", l.constData());
        measure("close the scan", [&] { w.scan({base}); }, [&] { return !s->scanning(); });
    }

    void pictures() {
        if (qEnvironmentVariable("SHOTS").isEmpty())
            QSKIP("SHOTS isn't set");
        for (const auto &[look, name] : {std::pair{Look::Light, "light"}, {Look::Dark, "dark"}}) {
            Settings::get().look = look;
            Settings::get().recent.clear();
            MainWindow w;
            w.resize(1280, 860);
            w.show();
            if (qEnvironmentVariableIsSet("SHOTS_LOAD"))
                w.open(qEnvironmentVariable("SHOTS_LOAD"));
            else
                scanned(w, qEnvironmentVariable("SHOTS_SCAN", base));
            // a big file inside a folder is a good thing to have selected
            Node *n = w.session()->root();
            for (int i = 0; i < 3 && n->dir && !n->dir->children.empty(); ++i)
                n = w.session()->tree()->largestFirst(n, Basis::Disk).front();
            w.session()->select({n}, nullptr);
            const QString p = name;
            shot(w, p + "-treemap");
            w.setGraph(GraphKind::Sunburst);
            shot(w, p + "-sunburst");
            w.setGraph(GraphKind::Flame);
            shot(w, p + "-flame");
            w.setGraph(GraphKind::Treemap);
            for (int i = 1; i < w.tabWidget()->count(); ++i) {
                w.tabWidget()->setCurrentIndex(i);
                if (i == 3)
                    w.searchPane()->searchFor("*.jpg");
                if (i == 4)
                    w.permPane()->start();
                QTest::qWait(400);
                shot(w, p + QString("-tab%1").arg(i));
            }
            w.tabWidget()->setCurrentIndex(0);
            for (int i = 1; i < 5; ++i) {
                w.setArrangement(Arrangement(i));
                shot(w, p + QString("-layout%1").arg(i));
            }
            w.setArrangement(Arrangement::GraphBelow);
            for (int i = 1; i < int(treemap::Layout::Count); ++i) {
                Settings::get().map.layout = treemap::Layout(i);
                w.graphPane()->invalidate();
                shot(*w.graphPane(), p + QString("-map%1").arg(i));
            }
            Settings::get().map.layout = treemap::Layout::Squarified;
            Settings::get().map.frames = true;
            w.graphPane()->invalidate();
            shot(*w.graphPane(), p + "-frames");
            Settings::get().map.frames = false;
            PropertiesDialog props(w.session(), {n}, &w);
            props.show();
            shot(props, p + "-properties");
            PlacesDialog places(&w);
            places.show();
            QTest::qWait(500);
            shot(places, p + "-places");
            w.scan({"/usr"});
            QTest::qWait(45);
            w.session()->setPaused(true);
            QTest::qWait(700);
            shot(w, p + "-scanning");
            w.session()->stop();
        }
    }
};

int main(int argc, char **argv) {
    // The window starts its own program as the administrator's helper; here that's this test.
    if (argc == 2 && !strcmp(argv[1], "--scan-helper")) {
        QCoreApplication app(argc, argv);
        return helper::run();
    }
    if (argc == 2 && !strcmp(argv[1], "--erase-helper")) {
        QCoreApplication app(argc, argv);
        return helper::erase();
    }
    const rlimit none{1, 1}; // a crash here is for the terminal, not for the desktop's crash reporter
    ::setrlimit(RLIMIT_CORE, &none);
    qputenv("QTEST_FUNCTION_TIMEOUT", qEnvironmentVariableIsSet("BIG") ? "280000" : "40000");
    qputenv("QT_QPA_PLATFORM", "offscreen"); // never on the desktop
    QApplication app(argc, argv);
    // Before anything reads the settings: the tests switch questions off, which must never reach the user's own file.
    const QString settings = QCoreApplication::applicationDirPath() + QString("/test-settings-%1.ini").arg(QCoreApplication::applicationPid());
    qputenv("LINDIRSTAT_SETTINGS", QFile::encodeName(settings));
    theme::apply(app);
    UiTest t;
    const int failed = QTest::qExec(&t, argc, argv);
    QFile::remove(settings);
    return failed;
}
#include "uitest.moc"
