#include "mainwindow.h"
#include "cli.h"
#include "core/helper.h"
#include "dialogs.h"
#include "settingsdialog.h"
#include "theme.h"
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QProcess>
#include <QProgressDialog>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStatusBar>
#include <QVBoxLayout>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

static const char *const arrangementNames[] = {QT_TRANSLATE_NOOP("MainWindow", "Graph below"), QT_TRANSLATE_NOOP("MainWindow", "Graph on the right"),
                                               QT_TRANSLATE_NOOP("MainWindow", "File types on the left"), QT_TRANSLATE_NOOP("MainWindow", "File types beside the graph"),
                                               QT_TRANSLATE_NOOP("MainWindow", "Graph on top")};

MainWindow::MainWindow() : data(new Session(this)), center(new QWidget), tabs(new QTabWidget), tree(new QTreeView), model(new TreeModel(data, this)), strip(new JobStrip(this)), updater(new Updater(this)) {
    setWindowTitle("LinDirStat");
    setWindowIcon(QIcon(":/icons/lindirstat.svg"));
    setAcceptDrops(true);
    auto *l = new QVBoxLayout(center);
    l->setContentsMargins(4, 4, 4, 0);
    l->setSpacing(0);
    setCentralWidget(center);

    tree->setModel(model);
    tree->setUniformRowHeights(true);
    tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree->setSortingEnabled(true);
    tree->setItemDelegateForColumn(TreeModel::Share, new ShareDelegate(tree));
    tree->setFrameShape(QFrame::NoFrame);
    tree->setContextMenuPolicy(Qt::CustomContextMenu);
    tree->setDragEnabled(true);
    tree->setExpandsOnDoubleClick(true);
    tree->installEventFilter(this);
    setUpHeader(tree, "tree", {TreeModel::Items, TreeModel::Folders, TreeModel::Mode, TreeModel::Owner, TreeModel::GroupName, TreeModel::Links, TreeModel::Inode},
                {{0, 300}, {1, 150}, {2, 70}, {3, 85}, {4, 85}, {6, 75}, {8, 125}}, TreeModel::Disk);

    largest = new LargestPane(data, tabs);
    dupes = new DupePane(data, tabs);
    search = new SearchPane(data, tabs);
    perms = new PermPane(data, tabs);
    watch = new WatchPane(data, tabs);
    costs = new CostPane(data, tabs);
    tabs->setDocumentMode(true);
    tabs->addTab(tree, tr("Folders"));
    tabs->addTab(largest, tr("Largest files"));
    tabs->addTab(dupes, tr("Duplicates"));
    tabs->addTab(search, tr("Search"));
    tabs->addTab(perms, tr("Permissions"));
    tabs->addTab(watch, tr("Changes"));
    tabs->addTab(costs, tr("Storage costs"));
    types = new TypeList(data, this);
    graph = new GraphPane(data, this);

    where = new QLabel;
    amount = new QLabel;
    memory = new QLabel;
    where->setMinimumWidth(50);
    where->setTextFormat(Qt::PlainText);
    statusBar()->addWidget(where, 1);
    statusBar()->addPermanentWidget(amount);
    statusBar()->addPermanentWidget(memory);
    l->addWidget(strip);

    makeActions();
    makeMenus();
    makeToolbar();
    arrange();
    applySettings();
    QSettings &s = Settings::get().store();
    if (!restoreGeometry(s.value("window/geometry").toByteArray()))
        resize(1180, 820);

    // The tree view and the shared selection.
    connect(tree->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        if (selecting)
            return;
        std::vector<Node *> n;
        for (const QModelIndex &i : tree->selectionModel()->selectedRows())
            n.push_back(model->node(i));
        data->select(n, tree);
    });
    connect(data, &Session::selectionChanged, this, [this](QObject *from) {
        if (from != tree) {
            selecting = true;
            QItemSelection rows;
            QModelIndex last;
            size_t count = 0;
            for (Node *n : data->selection()) {
                if (++count > 5000)
                    break; // showing tens of thousands of scattered rows helps nobody
                last = model->indexOf(n);
                if (last.isValid())
                    rows.select(last, last.siblingAtColumn(TreeModel::ColumnCount - 1));
            }
            // Rows are ordered anew when folders open, so indexes are only good after all of them are open.
            if (count > 1) {
                rows.clear();
                for (size_t i = 0; i < std::min(count, data->selection().size()); ++i) {
                    last = model->indexOf(data->selection()[i]);
                    if (last.isValid())
                        rows.select(last, last.siblingAtColumn(TreeModel::ColumnCount - 1));
                }
            }
            tree->selectionModel()->select(rows, QItemSelectionModel::ClearAndSelect);
            if (last.isValid()) {
                tree->selectionModel()->setCurrentIndex(last, QItemSelectionModel::NoUpdate);
                tree->scrollTo(last);
            }
            selecting = false;
        }
        updateActions();
        updateStatus();
    });
    connect(tree, &QTreeView::customContextMenuRequested, this, [this](const QPoint &p) {
        if (tree->indexAt(p).isValid())
            itemMenu(tree->viewport()->mapToGlobal(p));
    });
    connect(graph, &GraphPane::menuWanted, this, &MainWindow::itemMenu);
    connect(graph, &GraphPane::openWanted, this, &MainWindow::openNode);
    connect(graph, &GraphPane::hovered, this, [this](Node *n) {
        if (!n)
            return updateStatus();
        where->setText(where->fontMetrics().elidedText(QString::fromUtf8(Tree::path(n)) + (n->kind == Kind::Free || n->kind == Kind::Unknown ? "  " + TreeModel::nameOf(n) : QString()), Qt::ElideMiddle, where->width()));
    });
    for (ListPane *p : std::initializer_list<ListPane *>{largest, dupes, search, perms, watch}) {
        connect(p, &ListPane::menuWanted, this, &MainWindow::itemMenu);
        connect(p, &ListPane::reveal, this, &MainWindow::reveal);
    }
    connect(types, &TypeList::searchWanted, this, [this](const QString &p) {
        tabs->setCurrentWidget(search);
        search->searchFor(p);
    });
    connect(dupes, &DupePane::linkWanted, this, &MainWindow::linkCopies);
    connect(dupes, &DupePane::saveWanted, this, &MainWindow::saveDupes);
    connect(perms, &PermPane::saveWanted, this, &MainWindow::savePerms);

    // The rows follow the scan a few times a second; more often would only take time from it.
    syncTimer.setInterval(50);
    connect(&syncTimer, &QTimer::timeout, this, [this] {
        if (!data->scanning())
            return;
        if (lastSync.elapsed() > 600) {
            QElapsedTimer t;
            t.start();
            model->sync();
            lastSync.start();
            syncTimer.setInterval(int(std::clamp<int64_t>(t.elapsed() * 2, 50, 1000)));
            updateStatus();
        }
        tree->viewport()->update();
    });
    connect(data, &Session::reset, this, [this] {
        lastSync.start();
        if (data->scanning())
            syncTimer.start();
        tree->expand(model->index(0, 0));
        updateActions();
    });
    connect(data, &Session::stateChanged, this, [this] {
        data->scanning() ? syncTimer.start() : syncTimer.stop();
        lastSync.start();
        updateActions();
        updateStatus();
        for (ListPane *p : std::initializer_list<ListPane *>{largest, dupes, search, perms, watch})
            p->restart();
        costs->restart();
    });
    connect(data, &Session::contentChanged, this, &MainWindow::updateStatus);
    connect(data, &Session::zoomChanged, this, &MainWindow::updateActions);
    connect(data, &Session::finished, this, &MainWindow::finished);
    connect(data, &Session::problem, this, [this](const QString &t) { QMessageBox::warning(this, "LinDirStat", t); });

    connect(updater, &Updater::available, this, &MainWindow::updateFound);
    connect(updater, &Updater::nothing, this, [this](const QString &t) { QMessageBox::information(this, tr("Updates"), t); });
    connect(updater, &Updater::failed, this, [this](const QString &t) { QMessageBox::warning(this, tr("Updates"), t); });
    connect(updater, &Updater::installed, this, [this] { QMessageBox::information(this, tr("Updates"), tr("LinDirStat %1 is installed. It runs the next time you start the program.").arg(updater->version)); });
    if (Settings::get().checkUpdates && s.value("update/last").toDate() != QDate::currentDate() && qEnvironmentVariable("LINDIRSTAT_NO_UPDATE_CHECK").isEmpty())
        QTimer::singleShot(4000, this, [this] {
            Settings::get().store().setValue("update/last", QDate::currentDate());
            updater->check(false);
        });
    updateActions();
    updateStatus();
}
MainWindow::~MainWindow() {
    // The views look at the tree until they are gone, so the session goes last.
    delete takeCentralWidget();
}

// ---- actions and menus

void MainWindow::makeActions() {
    const auto make = [this](const QString &text, const char *icon, const QKeySequence &key, auto slot) {
        auto *x = new QAction(text, this);
        if (icon)
            x->setProperty("drawing", icon);
        if (!key.isEmpty())
            x->setShortcut(key);
        connect(x, &QAction::triggered, this, slot);
        addAction(x);
        return x;
    };
    a.choose = make(tr("&Scan…"), "scan", QKeySequence::Open, [this] { choosePlaces(); });
    a.openFile = make(tr("&Open saved scan…"), "open", QKeySequence("Ctrl+Shift+O"), [this] {
        const QString n = QFileDialog::getOpenFileName(this, tr("Open a saved scan"), QDir::homePath(), tr("Saved scans (*.csv *.json);;All files (*)"));
        if (!n.isEmpty())
            open(n);
    });
    a.saveScan = make(tr("&Save scan…"), "save", QKeySequence::Save, [this] { saveScan(); });
    a.saveDupes = make(tr("Save &duplicates…"), nullptr, {}, [this] { saveDupes(); });
    a.savePerms = make(tr("Save &permissions…"), nullptr, {}, [this] { savePerms(); });
    a.savePicture = make(tr("Save &graph as a picture…"), nullptr, {}, [this] { savePicture(); });
    a.window = make(tr("Scan in a &new window"), nullptr, QKeySequence::New, [this] {
        QStringList args;
        for (const Node *n : chosen())
            if (n->isFolder())
                args << QFile::decodeName(Tree::path(n));
        QProcess::startDetached(helper::program(), args);
    });
    a.admin = make(tr("Scan again as &administrator"), "shield", {}, [this] {
        QStringList l;
        for (const Node *n : data->tree()->places())
            l << QFile::decodeName(n->name);
        scan(l, true);
    });
    a.refresh = make(tr("&Read selection again"), "refresh", QKeySequence(Qt::Key_F5), [this] {
        auto n = data->selection();
        data->refresh(n.empty() ? std::vector<Node *>{data->root()} : n);
    });
    a.refreshAll = make(tr("Read &everything again"), nullptr, QKeySequence("Shift+F5"), [this] { data->refreshAll(); });
    a.pause = make(tr("&Pause"), "pause", {}, [this] { data->setPaused(!data->paused()); });
    a.stop = make(tr("S&top"), "stop", {}, [this] { data->stop(); });
    a.quit = make(tr("&Quit"), nullptr, QKeySequence("Ctrl+Q"), [this] { close(); });

    a.copy = make(tr("&Copy path"), "copy", QKeySequence::Copy, [this] {
        QStringList l;
        for (const Node *n : data->selection())
            l << QString::fromUtf8(Tree::path(n));
        QApplication::clipboard()->setText(l.join('\n'));
    });
    a.find = make(tr("&Find…"), "search", QKeySequence::Find, [this] {
        tabs->setCurrentWidget(search);
        search->focusInput();
    });
    a.showInTree = make(tr("Show in the folder &tree"), nullptr, QKeySequence("Ctrl+T"), [this] {
        if (data->current())
            reveal(data->current());
    });
    a.properties = make(tr("P&roperties"), "info", QKeySequence("Alt+Return"), [this] {
        if (!data->selection().empty())
            (new PropertiesDialog(data, data->selection(), this))->show();
    });

    a.open = make(tr("&Open"), "open", {}, [this] {
        for (Node *n : chosen())
            openNode(n);
    });
    a.openWith = make(tr("Open &with…"), nullptr, {}, [this] {
        if (const auto c = chosen(); !c.empty())
            launch::openWith(Tree::path(c.front()), this);
    });
    a.files = make(tr("Show in the file &manager"), "folder-open", QKeySequence("Ctrl+E"), [this] {
        std::vector<QByteArray> p;
        for (const Node *n : chosen())
            p.push_back(Tree::path(n));
        if (!p.empty())
            launch::showInFiles(p);
    });
    a.terminal = make(tr("Open a &terminal here"), "terminal", QKeySequence("Ctrl+Shift+T"), [this] {
        if (const auto c = chosen(); !c.empty() && !launch::terminal(Tree::path(c.front()->isFolder() ? c.front() : Tree::folderOf(c.front()))))
            QMessageBox::information(this, "LinDirStat", tr("No terminal program was found."));
    });
    a.trash = make(tr("Move to the t&rash"), "trash", QKeySequence::Delete, [this] { trashItems(chosen()); });
    a.erase = make(tr("&Delete for good"), "erase", QKeySequence("Shift+Del"), [this] { eraseItems(chosen(), false); });
    a.empty = make(tr("Delete the &content of the folder"), nullptr, {}, [this] { eraseItems(chosen(), true); });
    a.move = make(tr("Mo&ve to…"), nullptr, {}, [this] { moveItems(); });
    a.noEmpty = make(tr("Remove &empty folders inside"), nullptr, {}, [this] { emptyFolders(); });
    a.dates = make(tr("Set folder &dates to the newest change inside"), nullptr, {}, [this] { datesFromContent(); });
    a.zeros = make(tr("Give back blocks of &zeros (make sparse)"), nullptr, {}, [this] { punchZeros(); });
    a.compress = make(tr("&Compress (btrfs)"), nullptr, {}, [this] { compress(); });
    a.emptyTrash = make(tr("Empty the trash…"), nullptr, {}, [this] { emptyTrash(); });

    a.zoomIn = make(tr("Zoom &in"), "zoom-in", QKeySequence::ZoomIn, [this] { graph->view()->zoomIn(); });
    a.zoomOut = make(tr("Zoom &out"), "zoom-out", QKeySequence::ZoomOut, [this] { graph->view()->zoomOut(); });
    a.zoomAll = make(tr("Show &all"), nullptr, QKeySequence("Ctrl+0"), [this] { data->setZoom(data->root()); });
    a.parent = make(tr("Select the folder &around"), "up", QKeySequence("Alt+Up"), [this] {
        if (Node *n = data->current(); n && n->parent)
            data->select({n->parent}, nullptr);
    });
    const auto toggle = [this, make](const QString &text, const QKeySequence &key, bool Settings::*field, auto then) {
        QAction *x = make(text, nullptr, key, [this, field, then](bool on) {
            Settings::get().*field = on;
            then(this);
        });
        x->setCheckable(true);
        x->setChecked(Settings::get().*field);
        return x;
    };
    const auto lay = [](MainWindow *w) { w->arrange(); };
    a.types = toggle(tr("File &types"), QKeySequence(Qt::Key_F8), &Settings::showTypes, lay);
    a.graph = toggle(tr("&Graph"), QKeySequence(Qt::Key_F9), &Settings::showGraph, lay);
    a.toolbar = toggle(tr("Tool&bar"), {}, &Settings::showToolbar, [](MainWindow *w) { w->bar->setVisible(Settings::get().showToolbar); });
    a.status = toggle(tr("&Status bar"), {}, &Settings::showStatus, [](MainWindow *w) { w->statusBar()->setVisible(Settings::get().showStatus); });
    a.free = toggle(tr("&Free space"), QKeySequence(Qt::Key_F6), &Settings::showFree, [](MainWindow *w) { w->data->updateSpace(); });
    a.unknown = toggle(tr("Space &not accounted for"), QKeySequence(Qt::Key_F7), &Settings::showUnknown, [](MainWindow *w) { w->data->updateSpace(); });
    a.ofAll = toggle(tr("Shares of the &whole scan"), {}, &Settings::percentOfAll, [](MainWindow *w) { w->tree->viewport()->update(); });
    auto *basis = new QActionGroup(this);
    a.disk = make(tr("Measure room on the &disk"), nullptr, {}, [this] { data->setBasis(Basis::Disk); });
    a.apparent = make(tr("Measure the &size of the content"), nullptr, {}, [this] { data->setBasis(Basis::Apparent); });
    for (QAction *x : {a.disk, a.apparent}) {
        x->setCheckable(true);
        basis->addAction(x);
    }
    a.kinds = new QActionGroup(this);
    for (const auto &[text, icon, key] : {std::tuple{tr("&Treemap"), "treemap", "Ctrl+1"}, {tr("S&unburst"), "sunburst", "Ctrl+2"}, {tr("F&lame graph"), "flame", "Ctrl+3"}}) {
        QAction *x = make(text, icon, QKeySequence(key), [this] { setGraph(GraphKind(a.kinds->actions().indexOf(a.kinds->checkedAction()))); });
        x->setCheckable(true);
        a.kinds->addAction(x);
    }
    a.arrangements = new QActionGroup(this);
    for (const char *name : arrangementNames) {
        QAction *x = make(tr(name), nullptr, {}, [this] { setArrangement(Arrangement(a.arrangements->actions().indexOf(a.arrangements->checkedAction()))); });
        x->setCheckable(true);
        a.arrangements->addAction(x);
    }
    a.settings = make(tr("&Settings…"), "settings", QKeySequence("Ctrl+,"), [this] { openSettings(); });
    a.about = make(tr("&About LinDirStat"), nullptr, {}, [this] { showAbout(this); });
    a.update = make(tr("Look for &updates"), nullptr, {}, [this] { updater->check(true); });
    a.commandLine = make(tr("&Command line options"), nullptr, QKeySequence::HelpContents, [this] { showProblems(this, tr("LinDirStat can also work without a window, for scripts:"), cli::help().split('\n')); });
}

void MainWindow::makeMenus() {
    QMenu *m = menuBar()->addMenu(tr("&File"));
    m->addAction(a.choose);
    QMenu *recent = m->addMenu(tr("Scanned &lately"));
    connect(recent, &QMenu::aboutToShow, this, [this, recent] {
        recent->clear();
        for (const QString &r : Settings::get().recent)
            connect(recent->addAction(r.split('\n').join(", ")), &QAction::triggered, this, [this, r] { scan(r.split('\n')); });
        recent->setEnabled(true);
        if (recent->isEmpty())
            recent->addAction(tr("(nothing yet)"))->setEnabled(false);
    });
    m->addActions({a.window, a.admin});
    m->addSeparator();
    m->addActions({a.refresh, a.refreshAll, a.pause, a.stop});
    m->addSeparator();
    m->addActions({a.openFile, a.saveScan, a.saveDupes, a.savePerms, a.savePicture});
    m->addSeparator();
    m->addAction(a.quit);

    m = menuBar()->addMenu(tr("&Edit"));
    m->addActions({a.copy, a.find, a.showInTree});
    m->addSeparator();
    m->addActions({a.properties, a.settings});

    m = menuBar()->addMenu(tr("&Clean up"));
    connect(m, &QMenu::aboutToShow, this, [this, m] {
        m->clear();
        fillCleanups(m);
        m->addSeparator();
        m->addAction(a.emptyTrash);
        systemTools(m->addMenu(tr("&System clean-up")));
    });

    m = menuBar()->addMenu(tr("&View"));
    m->addActions(a.kinds->actions());
    m->addSeparator();
    m->addActions({a.zoomIn, a.zoomOut, a.zoomAll, a.parent});
    m->addSeparator();
    m->addActions({a.disk, a.apparent, a.ofAll});
    m->addSeparator();
    m->addActions({a.free, a.unknown});
    m->addSeparator();
    m->addMenu(tr("&Arrangement"))->addActions(a.arrangements->actions());
    m->addActions({a.types, a.graph, a.toolbar, a.status});

    m = menuBar()->addMenu(tr("&Help"));
    m->addActions({a.commandLine, a.update});
    m->addSeparator();
    m->addAction(a.about);
}

void MainWindow::makeToolbar() {
    bar = addToolBar(tr("Toolbar"));
    bar->setMovable(false);
    bar->setContextMenuPolicy(Qt::PreventContextMenu);
    bar->addActions({a.choose, a.openFile, a.saveScan});
    bar->addSeparator();
    bar->addActions({a.refresh, a.pause, a.stop, a.admin});
    bar->addSeparator();
    bar->addActions({a.copy, a.files, a.terminal, a.properties});
    bar->addSeparator();
    bar->addActions({a.trash, a.erase});
    bar->addSeparator();
    bar->addActions({a.zoomIn, a.zoomOut, a.parent});
    bar->addSeparator();
    bar->addActions(a.kinds->actions());
    auto *gap = new QWidget;
    gap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    bar->addWidget(gap);
    bar->addActions({a.find, a.settings});
}

std::vector<Node *> MainWindow::chosen() const {
    const auto &s = data->selection();
    std::unordered_set<const Node *> all(s.begin(), s.end());
    std::vector<Node *> out;
    for (Node *n : s) {
        bool inside = false;
        for (const Node *p = n->parent; p && !inside; p = p->parent)
            inside = all.count(p) > 0;
        if (inside)
            continue;
        if (n->kind == Kind::Group) // stands for its files
            out.insert(out.end(), n->dir->children.begin(), n->dir->children.end());
        else if (n->isReal())
            out.push_back(n);
    }
    return out;
}

void MainWindow::updateActions() {
    const bool have = data->root(), still = have && !data->scanning(), live = still && !data->fromFile();
    const auto c = still ? chosen() : std::vector<Node *>{};
    const bool some = !c.empty(), act = some && live;
    const bool folder = some && std::all_of(c.begin(), c.end(), [](Node *n) { return n->isFolder(); });
    const bool place = std::any_of(c.begin(), c.end(), [](Node *n) { return n->kind == Kind::Root; });
    for (QAction *x : {a.saveScan, a.savePicture})
        x->setEnabled(still);
    a.saveDupes->setEnabled(still);
    a.savePerms->setEnabled(still);
    a.refresh->setEnabled(live);
    a.refreshAll->setEnabled(live);
    a.admin->setEnabled(live && ::getuid() != 0 && !QStandardPaths::findExecutable("pkexec").isEmpty());
    a.pause->setEnabled(data->scanning());
    a.pause->setText(data->paused() ? tr("Go &on") : tr("&Pause"));
    a.pause->setIcon(theme::icon(data->paused() ? "resume" : "pause"));
    a.stop->setEnabled(data->scanning());
    for (QAction *x : {a.copy, a.properties, a.showInTree})
        x->setEnabled(still && !data->selection().empty());
    a.parent->setEnabled(still && data->current() && data->current()->parent);
    for (QAction *x : {a.open, a.files, a.terminal})
        x->setEnabled(act);
    a.openWith->setEnabled(act && c.size() == 1 && c[0]->kind == Kind::File);
    for (QAction *x : {a.trash, a.erase, a.move})
        x->setEnabled(act && !place);
    for (QAction *x : {a.empty, a.noEmpty, a.dates})
        x->setEnabled(act && folder);
    a.zeros->setEnabled(act);
    a.compress->setEnabled(act);
    const Node *z = data->zoom();
    a.zoomIn->setEnabled(still && data->current() && data->current() != z && Tree::isInside(data->current(), z));
    a.zoomOut->setEnabled(still && z && z->parent);
    a.zoomAll->setEnabled(still && z && z != data->root());
}

void MainWindow::updateStatus() {
    const Node *r = data->root();
    setWindowTitle(!r ? QString("LinDirStat") : (data->fromFile() ? QFileInfo(data->fileName()).fileName() : TreeModel::nameOf(r)) + " – LinDirStat");
    if (!r) {
        where->setText(tr("Ready"));
        amount->clear();
        memory->clear();
        return;
    }
    if (data->scanning()) {
        where->setText(data->paused() ? tr("Paused") : tr("Scanning for %1 …").arg(format::duration(data->elapsed())));
        amount->setText(tr("%1 files, %2 folders, %3").arg(format::count(r->dir->files), format::count(r->dir->dirs), format::size(r->alloc)));
        return;
    }
    const auto &s = data->selection();
    if (s.size() == 1) {
        where->setText(where->fontMetrics().elidedText(QString::fromUtf8(Tree::path(s[0])), Qt::ElideMiddle, std::max(50, where->width())));
        amount->setText(tr("%1 on disk, %2 long").arg(format::size(s[0]->alloc), format::size(s[0]->size)));
    } else if (!s.empty()) {
        int64_t size = 0, alloc = 0;
        for (const Node *n : chosen())
            size += Tree::weight(n, Basis::Apparent), alloc += Tree::weight(n, Basis::Disk);
        where->setText(tr("%1 items selected").arg(format::count(s.size())));
        amount->setText(tr("%1 on disk, %2 long").arg(format::size(alloc), format::size(size)));
    } else {
        QString t = data->fromFile() ? tr("Saved scan") : tr("Scanned in %1").arg(format::duration(data->elapsed()));
        if (r->dir->errors)
            t += tr("; %1 folders couldn't be read").arg(format::count(r->dir->errors));
        if (data->excluded())
            t += tr("; %1 items left out by the settings").arg(format::count(data->excluded()));
        where->setText(t);
        amount->setText(tr("%1 files, %2 folders, %3").arg(format::count(r->dir->files), format::count(r->dir->dirs), format::size(r->alloc)));
    }
    QFile f("/proc/self/statm");
    if (f.open(QIODevice::ReadOnly))
        memory->setText(tr("Memory: %1").arg(format::size(f.readAll().split(' ').value(1).toLongLong() * ::sysconf(_SC_PAGESIZE))));
}

void MainWindow::itemMenu(const QPoint &at) {
    if (data->scanning() || data->selection().empty())
        return;
    QMenu m(this);
    fillCleanups(&m);
    m.addSeparator();
    m.addActions({a.zoomIn, a.showInTree, a.refresh, a.copy, a.properties});
    m.exec(at);
}
void MainWindow::fillCleanups(QMenu *m) {
    m->addActions({a.open, a.openWith, a.files, a.terminal});
    m->addSeparator();
    m->addActions({a.trash, a.erase, a.empty, a.move});
    m->addSeparator();
    QMenu *more = m->addMenu(tr("More"));
    more->addActions({a.noEmpty, a.dates, a.zeros});
    const auto c = data->scanning() || !data->root() ? std::vector<Node *>{} : chosen();
    if (!c.empty() && !data->fromFile() && fsops::canCompress(Tree::path(c.front())))
        more->addAction(a.compress);
    bool first = true;
    for (const Cleanup &u : Settings::get().cleanups) {
        if (!u.enabled || u.title.isEmpty())
            continue;
        if (first)
            m->addSeparator();
        first = false;
        QAction *x = m->addAction(QString(u.title).replace('&', "&&"));
        x->setEnabled(!c.empty() && !data->fromFile() && std::all_of(c.begin(), c.end(), [&](const Node *n) { return n->kind == Kind::Root ? u.places : n->isFolder() ? u.folders : u.files; }));
        connect(x, &QAction::triggered, this, [this, u] { runCleanup(u); });
    }
    connect(m->addAction(tr("Own commands…")), &QAction::triggered, this, [this] { openSettings(5); });
}

// ---- layout and settings

void MainWindow::keepSizes() {
    if (!outer)
        return;
    QSettings &s = Settings::get().store();
    const QString k = "layout/" + QString::number(int(laidOut));
    // Only worth keeping while every part is shown; hidden ones have no size.
    if (types->isVisibleTo(this) && graph->isVisibleTo(this)) {
        s.setValue(k + "/outer", outer->saveState());
        s.setValue(k + "/inner", innerSplit->saveState());
    }
}
void MainWindow::arrange() {
    keepSizes();
    const Settings &s = Settings::get();
    laidOut = s.arrangement;
    for (QWidget *w : std::initializer_list<QWidget *>{tabs, types, graph})
        w->setParent(center);
    delete outer;
    const bool sideBySide = laidOut == Arrangement::GraphRight;
    outer = new QSplitter(sideBySide ? Qt::Horizontal : Qt::Vertical);
    innerSplit = new QSplitter(laidOut == Arrangement::GraphRight ? Qt::Vertical : Qt::Horizontal);
    outer->setHandleWidth(5);
    innerSplit->setHandleWidth(5);
    switch (laidOut) {
    case Arrangement::GraphBelow:
    case Arrangement::GraphRight:
        innerSplit->addWidget(tabs), innerSplit->addWidget(types);
        outer->addWidget(innerSplit), outer->addWidget(graph);
        break;
    case Arrangement::TypesLeft:
        innerSplit->addWidget(types), innerSplit->addWidget(tabs);
        outer->addWidget(innerSplit), outer->addWidget(graph);
        break;
    case Arrangement::TypesBelow:
        innerSplit->addWidget(types), innerSplit->addWidget(graph);
        outer->addWidget(tabs), outer->addWidget(innerSplit);
        break;
    case Arrangement::GraphTop:
        innerSplit->addWidget(tabs), innerSplit->addWidget(types);
        outer->addWidget(graph), outer->addWidget(innerSplit);
        break;
    }
    static_cast<QVBoxLayout *>(center->layout())->insertWidget(0, outer, 1);
    tabs->show();
    types->setVisible(s.showTypes);
    graph->setVisible(s.showGraph);
    innerSplit->setVisible(laidOut != Arrangement::TypesBelow || s.showTypes || s.showGraph);
    QSettings &store = Settings::get().store();
    const QString k = "layout/" + QString::number(int(laidOut));
    for (int i = 0; i < 2; ++i) {
        innerSplit->setStretchFactor(i, innerSplit->widget(i) == types ? 1 : 3);
        outer->setStretchFactor(i, 1);
    }
    if (!innerSplit->restoreState(store.value(k + "/inner").toByteArray()))
        innerSplit->setSizes(innerSplit->widget(0) == types ? QList<int>{300, 900} : QList<int>{900, 300});
    if (!outer->restoreState(store.value(k + "/outer").toByteArray()))
        outer->setSizes({500, 500});
    a.arrangements->actions()[int(laidOut)]->setChecked(true);
}
void MainWindow::setArrangement(Arrangement x) {
    keepSizes();
    outer->hide();
    Settings::get().arrangement = x;
    arrange();
}
void MainWindow::setGraph(GraphKind k) {
    Settings::get().graph = k;
    graph->setKind(k);
    a.kinds->actions()[int(k)]->setChecked(true);
}

void MainWindow::applySettings() {
    const Settings &s = Settings::get();
    theme::apply(*qApp);
    for (QAction *x : actions())
        if (const QString i = x->property("drawing").toString(); !i.isEmpty())
            x->setIcon(theme::icon(i));
    bar->setIconSize({s.toolbarIcons, s.toolbarIcons});
    bar->setVisible(s.showToolbar);
    statusBar()->setVisible(s.showStatus);
    tree->setAlternatingRowColors(s.stripes);
    tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    tree->setAllColumnsShowFocus(s.fullRow);
    tree->setStyleSheet(QString(s.gridLines ? "QTreeView::item{border-bottom:1px solid " + palette().color(QPalette::Midlight).name() + ";}" : ""));
    a.types->setChecked(s.showTypes);
    a.graph->setChecked(s.showGraph);
    a.free->setChecked(s.showFree);
    a.unknown->setChecked(s.showUnknown);
    a.ofAll->setChecked(s.percentOfAll);
    (s.basis == Basis::Disk ? a.disk : a.apparent)->setChecked(true);
    setGraph(s.graph);
    if (data->tree() && !data->scanning() && data->tree()->groupsFiles() != s.groupFiles) {
        data->setGrouping(s.groupFiles);
    }
    for (ListPane *p : std::initializer_list<ListPane *>{largest, dupes, search, perms, watch})
        p->settingsChanged();
    costs->settingsChanged();
    graph->invalidate();
    updateActions();
}
void MainWindow::openSettings(int page) {
    SettingsDialog d(this, page);
    connect(&d, &SettingsDialog::applied, this, [this] {
        applySettings();
        if (laidOut != Settings::get().arrangement)
            arrange();
    });
    d.exec();
}

// ---- scanning

void MainWindow::choosePlaces() {
    PlacesDialog d(this);
    if (d.exec() == QDialog::Accepted)
        scan(d.places(), d.asAdmin());
}
void MainWindow::scan(const QStringList &places, bool admin) {
    if (places.isEmpty())
        return;
    if (strip->busy()) {
        QMessageBox::information(this, "LinDirStat", tr("Something is still being changed on the disk. Wait for it, or stop it at the bottom of the window."));
        return;
    }
    auto &recent = Settings::get().recent;
    const QString key = places.join('\n');
    recent.removeAll(key);
    recent.prepend(key);
    while (recent.size() > 10)
        recent.removeLast();
    tabs->setCurrentIndex(0);
    data->scan(places, admin);
}
void MainWindow::open(const QString &file) {
    if (strip->busy())
        return;
    QString why;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = data->open(file, &why);
    QApplication::restoreOverrideCursor();
    if (!ok)
        QMessageBox::warning(this, tr("Open a saved scan"), QFileInfo(file).fileName() + ": " + why);
}
void MainWindow::finished(bool complete) {
    model->sync();
    if (data->root())
        tree->expand(model->index(0, 0));
    updateActions();
    updateStatus();
    if (complete && Settings::get().findDupes && !data->fromFile() && !dupes->running())
        dupes->start();
}

void MainWindow::reveal(Node *n) {
    tabs->setCurrentIndex(0);
    data->select({}, nullptr);
    data->select({n}, nullptr);
    tree->setFocus();
}
void MainWindow::openNode(Node *n) {
    if (n && n->isReal() && !data->fromFile())
        launch::open(Tree::path(n));
}

// ---- changes on the disk

static QStringList names(const std::vector<Node *> &nodes) {
    QStringList l;
    for (const Node *n : nodes)
        l << QString::fromUtf8(Tree::path(n)) + "   " + format::size(Tree::weight(n, Basis::Disk));
    return l;
}
static std::vector<fsops::Target> targets(const std::vector<Node *> &nodes, bool content) {
    std::vector<fsops::Target> t;
    for (const Node *n : nodes)
        t.push_back(fsops::target(n, content));
    return t;
}
static int64_t total(const std::vector<Node *> &nodes) {
    int64_t s = 0;
    for (const Node *n : nodes)
        s += Tree::weight(n, Basis::Disk);
    return s;
}
void MainWindow::report(const QString &done, const fsops::Result &r) {
    statusBar()->showMessage(done, 8000);
    if (!r.ok())
        showProblems(this, tr("%1\n\nThis didn't work for %2 items:").arg(done).arg(r.problems.size()), r.problems);
}

void MainWindow::trashItems(const std::vector<Node *> &nodes, bool asked) {
    if (nodes.empty())
        return;
    Settings &s = Settings::get();
    bool never = false;
    if (!asked && s.askTrash && !askWithList(this, tr("Move to the trash"), tr("Move these %1 items (%2) to the trash?").arg(nodes.size()).arg(format::size(total(nodes))), names(nodes), tr("Move to the trash"), &never))
        return;
    if (never)
        s.askTrash = false;
    auto t = std::make_shared<std::vector<fsops::Target>>(targets(nodes, false));
    strip->add(tr("Moving to the trash"), [t](const auto &stop, const auto &step) { return fsops::trash(*t, stop, step); },
               [this, nodes](const fsops::Result &r) {
                   data->recheck(nodes);
                   report(tr("%1 items moved to the trash. The room is free once the trash is emptied.").arg(r.done), r);
               });
}
void MainWindow::eraseItems(const std::vector<Node *> &nodes, bool contentOnly, bool asked) {
    if (nodes.empty())
        return;
    Settings &s = Settings::get();
    bool never = false;
    const QString q = contentOnly ? tr("Delete everything inside these folders (%1) for good? The folders themselves stay. This can't be undone.") : tr("Delete these items (%1) for good? This can't be undone.");
    if (!asked && s.askErase && !askWithList(this, tr("Delete for good"), q.arg(format::size(total(nodes))), names(nodes), tr("Delete for good"), &never))
        return;
    if (never)
        s.askErase = false;
    auto t = std::make_shared<std::vector<fsops::Target>>(targets(nodes, true));
    strip->add(tr("Deleting"), [t, contentOnly](const auto &stop, const auto &step) { return fsops::erase(*t, contentOnly, stop, step); },
               [this, nodes, contentOnly, t](const fsops::Result &r) {
                   const QString done = tr("%1 files and folders deleted, %2 freed.").arg(format::count(uint64_t(r.done)), format::size(r.bytes));
                   const QString denied = format::error(EACCES), notMine = format::error(EPERM);
                   const bool rights = std::any_of(r.problems.begin(), r.problems.end(), [&](const QString &p) { return p.endsWith(denied) || p.endsWith(notMine); });
                   std::vector<fsops::Target> left;
                   for (const fsops::Target &x : *t)
                       if (struct stat st; ::lstat(x.path.constData(), &st) == 0)
                           left.push_back(x);
                   // Asked before anything is read again: until then the list still says what the scan saw.
                   if (!rights || left.empty() || QStandardPaths::findExecutable("pkexec").isEmpty()) {
                       data->recheck(nodes);
                       return report(done, r);
                   }
                   if (!askWithList(this, tr("Delete for good"), tr("%1\n\nYou have no right to delete some of it:").arg(done), r.problems, tr("Delete as administrator…")))
                       return data->recheck(nodes);
                   const QByteArray request = helper::eraseRequest(left, contentOnly);
                   const QString program = helper::program();
                   strip->add(tr("Deleting as administrator"),
                              [request, program](const auto &, const auto &) {
                                  QProcess p;
                                  p.start("pkexec", {program, "--erase-helper"});
                                  p.write(request);
                                  p.closeWriteChannel();
                                  p.waitForFinished(-1);
                                  if (p.exitStatus() == QProcess::NormalExit && !p.exitCode())
                                      return helper::eraseAnswer(p.readAllStandardOutput());
                                  fsops::Result r;
                                  r.problems << (p.exitCode() == 126 || p.exitCode() == 127 ? tr("Administrator rights were not given.") : tr("The administrator helper couldn't be run."));
                                  return r;
                              },
                              [this, nodes](const fsops::Result &r) {
                                  data->recheck(nodes);
                                  report(tr("%1 files and folders deleted, %2 freed.").arg(format::count(uint64_t(r.done)), format::size(r.bytes)), r);
                              });
               });
}

void MainWindow::moveItems() {
    const auto nodes = chosen();
    if (nodes.empty())
        return;
    const QString to = QFileDialog::getExistingDirectory(this, tr("Move %1 items to").arg(nodes.size()), QFile::decodeName(Tree::path(Tree::folderOf(nodes[0]))));
    if (to.isEmpty())
        return;
    auto t = std::make_shared<std::vector<fsops::Target>>(targets(nodes, true));
    strip->add(tr("Moving"), [t, to](const auto &stop, const auto &step) { return fsops::move(*t, QFile::encodeName(to), stop, step); },
               [this, nodes, to](const fsops::Result &r) {
                   auto again = nodes;
                   Node *dest = data->tree() ? data->tree()->find(QFile::encodeName(QDir::cleanPath(to))) : nullptr;
                   if (dest)
                       again.push_back(dest);
                   data->recheck(again);
                   report(tr("%1 items moved to %2.").arg(r.done).arg(to), r);
               });
}

static bool sure(MainWindow *w, const QString &title, const QString &text, const std::vector<Node *> &nodes) {
    bool never = false;
    if (Settings::get().askCleanup && !askWithList(w, title, text, names(nodes), QObject::tr("Go ahead"), &never))
        return false;
    if (never)
        Settings::get().askCleanup = false;
    return true;
}
static std::vector<QByteArray> paths(const std::vector<Node *> &nodes) {
    std::vector<QByteArray> p;
    for (const Node *n : nodes)
        p.push_back(Tree::path(n));
    return p;
}
static fsops::Result each(const std::vector<QByteArray> &paths, const std::function<fsops::Result(const QByteArray &)> &f) {
    fsops::Result all;
    for (const QByteArray &p : paths) {
        const fsops::Result r = f(p);
        all.done += r.done;
        all.bytes += r.bytes;
        all.problems << r.problems;
    }
    return all;
}
void MainWindow::emptyFolders() {
    const auto nodes = chosen();
    if (nodes.empty() || !sure(this, tr("Remove empty folders"), tr("Remove all folders inside these that hold no files?"), nodes))
        return;
    strip->add(tr("Removing empty folders"), [p = paths(nodes)](const auto &stop, const auto &step) { return each(p, [&](const QByteArray &x) { return fsops::removeEmptyFolders(x, stop, step); }); },
               [this, nodes](const fsops::Result &r) {
                   data->recheck(nodes);
                   report(tr("%1 empty folders removed.").arg(format::count(uint64_t(r.done))), r);
               });
}
void MainWindow::datesFromContent() {
    const auto nodes = chosen();
    if (nodes.empty() || !sure(this, tr("Set folder dates"), tr("Set the date of these folders, and of all folders inside, to the newest change of a file in them?"), nodes))
        return;
    strip->add(tr("Setting dates"), [p = paths(nodes)](const auto &stop, const auto &step) { return each(p, [&](const QByteArray &x) { return fsops::datesFromContent(x, stop, step); }); },
               [this, nodes](const fsops::Result &r) {
                   data->recheck(nodes);
                   report(tr("The dates of %1 folders were set.").arg(format::count(uint64_t(r.done))), r);
               });
}
void MainWindow::punchZeros() {
    const auto nodes = chosen();
    if (nodes.empty() || !sure(this, tr("Give back blocks of zeros"), tr("Look through these files for blocks that hold only zeros and give their room back? The content stays the same. "
                                                                          "Best for disk images; files that are open in other programs should be left out."), nodes))
        return;
    std::vector<QByteArray> files;
    for (Node *n : nodes)
        Tree::walk(n, [&](Node *x) {
            if (x->kind == Kind::File && !x->has(LinkCopy) && x->size >= (1 << 16))
                files.push_back(Tree::path(x));
            return true;
        });
    strip->add(tr("Looking for zeros"), [files](const auto &stop, const auto &step) { return fsops::punchZeros(files, stop, step); },
               [this, nodes](const fsops::Result &r) {
                   data->recheck(nodes);
                   report(tr("%1 files looked through, %2 freed.").arg(format::count(uint64_t(r.done)), format::size(r.bytes)), r);
               });
}
void MainWindow::compress() {
    const auto nodes = chosen();
    if (nodes.empty() || !sure(this, tr("Compress"), tr("Turn on zstd compression for these items and rewrite what is there? Programs notice nothing. Snapshots of the old content keep their room."), nodes))
        return;
    strip->add(tr("Compressing"), [p = paths(nodes)](const auto &stop, const auto &step) {
        return each(p, [&](const QByteArray &x) {
            fsops::Result r;
            if (stop)
                return r;
            step(x);
            QProcess::execute("btrfs", {"property", "set", QFile::decodeName(x), "compression", "zstd"});
            QProcess q;
            q.setProcessChannelMode(QProcess::MergedChannels);
            q.start("btrfs", {"filesystem", "defragment", "-r", "-czstd", QFile::decodeName(x)});
            while (!q.waitForFinished(200) && q.state() != QProcess::NotRunning)
                if (stop)
                    q.terminate();
            if (q.exitCode())
                r.problems << QString::fromUtf8(q.readAll()).trimmed();
            else
                r.done++;
            return r;
        });
    }, [this, nodes](const fsops::Result &r) {
        data->recheck(nodes);
        report(tr("%1 items compressed.").arg(r.done), r);
    });
}

void MainWindow::linkCopies(const std::vector<std::vector<Node *>> &groups, bool share) {
    std::vector<std::vector<QByteArray>> p;
    std::vector<Node *> folders;
    std::unordered_set<Node *> seen;
    int64_t could = 0;
    size_t copies = 0;
    for (const auto &g : groups) {
        std::vector<QByteArray> x;
        for (Node *n : g) {
            x.push_back(Tree::path(n));
            if (Node *f = Tree::folderOf(n); seen.insert(f).second)
                folders.push_back(f);
        }
        std::sort(x.begin(), x.end());
        could += g.front()->alloc * int64_t(g.size() - 1);
        copies += g.size() - 1;
        p.push_back(std::move(x));
    }
    QStringList list;
    for (const auto &g : p) {
        list << QString::fromUtf8(g.front());
        for (size_t i = 1; i < g.size(); ++i)
            list << "    " + QString::fromUtf8(g[i]);
    }
    bool never = false;
    const QString text = share ? tr("Let these %1 copies share their blocks with the first file of each group? Up to %2 become free. The files stay separate.")
                               : tr("Replace these %1 copies by hard links to the first file of each group? Up to %2 become free.\n\nAfterwards they are one file with several names: changing it under one name changes it under all.");
    if (Settings::get().askCleanup && !askWithList(this, tr("Duplicates"), text.arg(format::count(copies), format::size(could)), list, share ? tr("Share blocks") : tr("Replace by hard links"), &never))
        return;
    if (never)
        Settings::get().askCleanup = false;
    strip->add(share ? tr("Sharing blocks") : tr("Linking copies"), [p, share](const auto &stop, const auto &step) {
        fsops::Result all;
        for (const auto &g : p) {
            if (stop)
                break;
            const fsops::Result r = share ? fsops::shareBlocks(g, stop, step) : fsops::hardLink(g, stop, step);
            all.done += r.done;
            all.bytes += r.bytes;
            all.problems << r.problems;
        }
        return all;
    }, [this, folders, share](const fsops::Result &r) {
        data->recheck(folders);
        report((share ? tr("%1 copies share their blocks now, %2 freed.") : tr("%1 copies replaced by links, %2 freed.")).arg(format::count(uint64_t(r.done)), format::size(r.bytes)), r);
    });
}

void MainWindow::emptyTrash() {
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto t = fsops::trashes();
    QApplication::restoreOverrideCursor();
    if (t.empty()) {
        QMessageBox::information(this, tr("Empty the trash"), tr("The trash is empty."));
        return;
    }
    QStringList l;
    int64_t bytes = 0;
    for (const auto &x : t) {
        l << tr("%1   %2 in %3 items").arg(QString::fromUtf8(x.folder), format::size(x.bytes), format::count(x.items));
        bytes += x.bytes;
    }
    if (!askWithList(this, tr("Empty the trash"), tr("Delete everything in the trash (%1) for good? This can't be undone.").arg(format::size(bytes)), l, tr("Empty the trash")))
        return;
    strip->add(tr("Emptying the trash"), [](const auto &stop, const auto &step) { return fsops::emptyTrash(stop, step); },
               [this, t](const fsops::Result &r) {
                   std::vector<Node *> again;
                   if (data->tree() && !data->scanning() && !data->fromFile())
                       for (const auto &x : t)
                           if (Node *n = data->tree()->find(x.folder))
                               again.push_back(n);
                   if (!again.empty())
                       data->recheck(again);
                   report(tr("The trash is empty, %1 freed.").arg(format::size(r.bytes)), r);
               });
}

void MainWindow::runCleanup(const Cleanup &c) {
    const auto nodes = chosen();
    if (nodes.empty())
        return;
    bool never = false;
    if (c.ask && Settings::get().askCleanup && !askWithList(this, c.title, tr("Run this for the items below?\n\n%1").arg(c.command), names(nodes), tr("Run"), &never))
        return;
    if (never)
        Settings::get().askCleanup = false;
    struct Run {
        QByteArray item, name, parent, folder;
    };
    auto runs = std::make_shared<std::vector<Run>>();
    std::vector<Node *> again;
    for (Node *n : nodes) {
        const auto add = [&](Node *x) {
            const QByteArray p = Tree::path(x);
            const auto cut = p.lastIndexOf('/');
            const QByteArray up = cut > 0 ? p.left(cut) : QByteArray("/");
            runs->push_back({p, p.mid(cut + 1), up, x->isFolder() ? p : up});
        };
        add(n);
        if (c.each && n->isFolder())
            Tree::walk(n, [&](Node *x) {
                if (x != n && x->isFolder() && !x->has(NotEntered))
                    add(x);
                return true;
            });
        if (c.after)
            again.push_back(c.after == 2 && Tree::folderOf(n) ? Tree::folderOf(n) : n);
    }
    // The paths travel as variables, never as part of the command, so no file name can become a command.
    if (c.terminal) {
        bool ok = true;
        for (const Run &r : *runs) {
            ok = launch::terminal(r.folder, launch::staying(c.command, {"ITEM=" + QFile::decodeName(r.item), "NAME=" + QFile::decodeName(r.name), "PARENT=" + QFile::decodeName(r.parent)}));
            if (!ok)
                break;
        }
        if (!ok)
            QMessageBox::warning(this, c.title, tr("No terminal program was found."));
        else
            statusBar()->showMessage(tr("Started in a terminal. Press F5 when it's done to read the item again."), 8000);
        return;
    }
    strip->add(c.title, [runs, command = c.command](const auto &stop, const auto &step) {
        fsops::Result all;
        for (const Run &r : *runs) {
            if (stop)
                break;
            step(r.item);
            QProcess p;
            QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
            e.insert("ITEM", QFile::decodeName(r.item));
            e.insert("NAME", QFile::decodeName(r.name));
            e.insert("PARENT", QFile::decodeName(r.parent));
            p.setProcessEnvironment(e);
            p.setWorkingDirectory(QFile::decodeName(r.folder));
            p.setProcessChannelMode(QProcess::MergedChannels);
            p.setStandardInputFile(QProcess::nullDevice());
            p.start("sh", {"-c", command});
            while (!p.waitForFinished(200) && p.state() != QProcess::NotRunning)
                if (stop)
                    p.terminate();
            if (p.exitStatus() == QProcess::NormalExit && !p.exitCode())
                all.done++;
            else
                all.problems << QString::fromUtf8(r.item) + ": " + (p.exitStatus() == QProcess::NormalExit ? tr("status %1").arg(p.exitCode()) : tr("ended early")) + "\n" + QString::fromUtf8(p.readAll()).trimmed();
        }
        return all;
    }, [this, again, title = c.title](const fsops::Result &r) {
        data->recheck(again);
        report(tr("%1: run for %2 items.").arg(title).arg(r.done), r);
    });
}

void MainWindow::systemTools(QMenu *m) {
    struct Tool {
        const char *program;
        QString name, what, command;
    };
    const std::vector<Tool> tools{
        {"apt-get", tr("Downloaded packages (apt clean)"), tr("Deletes the installation files of packages that are installed already."), "sudo apt-get clean"},
        {"apt-get", tr("Packages nothing needs any more (apt autoremove)"), tr("Lists packages that came along with others and are no longer needed, and asks before removing them."), "sudo apt-get autoremove"},
        {"dnf", tr("Package cache and unneeded packages (dnf)"), tr("Empties dnf's cache, then lists packages that are no longer needed and asks before removing them."), "sudo dnf clean packages; sudo dnf autoremove"},
        {"pacman", tr("Package cache (pacman)"), tr("Asks which cached packages to delete."), "sudo pacman -Sc"},
        {"zypper", tr("Package cache (zypper)"), tr("Empties zypper's cache."), "sudo zypper clean"},
        {"journalctl", tr("Old system logs (keep 200 MB)"), tr("Deletes the oldest entries of the system's journal until 200 MB are left."), "journalctl --disk-usage; sudo journalctl --vacuum-size=200M"},
        {"flatpak", tr("Flatpak runtimes nothing uses"), tr("Lists runtimes that no installed app needs and asks before removing them."), "flatpak uninstall --unused"},
        {"snap", tr("Old versions of snaps"), tr("Removes versions of snaps that have been replaced by newer ones. You can't go back to them afterwards."),
         "snap list --all | awk '/disabled/{print $1, $3}' | while read -r name rev; do sudo snap remove \"$name\" --revision=\"$rev\" </dev/tty; done"},
        {"docker", tr("Unused Docker data"), tr("Docker lists what it would delete (stopped containers, unused networks, dangling images) and asks first."), "docker system df; docker system prune"},
        {"podman", tr("Unused Podman data"), tr("Podman lists what it would delete and asks first."), "podman system df; podman system prune"},
        {"timeshift", tr("System snapshots (Timeshift)"), tr("Lists the snapshots, so you can delete old ones with “sudo timeshift --delete”."), "sudo timeshift --list"},
        {"snapper", tr("System snapshots (Snapper)"), tr("Deletes snapshots by Snapper's own rules, after listing them."), "sudo snapper list; sudo snapper cleanup number"},
    };
    for (const Tool &t : tools) {
        if (QStandardPaths::findExecutable(t.program, {"/usr/bin", "/usr/sbin", "/bin", "/sbin", "/snap/bin"}).isEmpty())
            continue;
        connect(m->addAction(t.name), &QAction::triggered, this, [this, t] {
            bool never = false;
            if (Settings::get().askTools && !askWithList(this, t.name, t.what + "\n\n" + tr("This opens in a terminal, where you can follow it and enter your password if it's needed:"), {t.command}, tr("Open the terminal"), &never))
                return;
            if (never)
                Settings::get().askTools = false;
            if (!launch::terminal(QFile::encodeName(QDir::homePath()), launch::staying(t.command)))
                QMessageBox::warning(this, t.name, tr("No terminal program was found."));
        });
    }
    m->addSeparator();
    for (const auto &[program, name] : {std::pair{"gnome-disks", tr("Disks…")}, {"partitionmanager", tr("Partitions…")}, {"gnome-software", tr("Software…")}, {"plasma-discover", tr("Software…")}}) {
        const QString exe = QStandardPaths::findExecutable(program);
        if (!exe.isEmpty())
            connect(m->addAction(name), &QAction::triggered, this, [exe] { QProcess::startDetached(exe, {}); });
    }
}

// ---- reports

bool MainWindow::saveTo(const QString &title, const QString &name, const std::function<bool(QIODevice &, report::Format)> &write) {
    QString filter = tr("CSV table (*.csv)");
    QString n = QFileDialog::getSaveFileName(this, title, QDir::homePath() + '/' + name + ".csv", filter + ";;" + tr("JSON (*.json)"), &filter);
    if (n.isEmpty())
        return false;
    if (QFileInfo(n).suffix().isEmpty())
        n += filter.contains("json") ? ".json" : ".csv";
    QSaveFile f(n);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = f.open(QIODevice::WriteOnly) && write(f, report::formatFor(n)) && f.commit();
    QApplication::restoreOverrideCursor();
    if (ok)
        statusBar()->showMessage(tr("Saved as %1").arg(n), 8000);
    else
        QMessageBox::warning(this, title, tr("%1 couldn't be written: %2").arg(n, f.errorString()));
    return ok;
}
void MainWindow::saveScan() {
    saveTo(tr("Save the scan"), tr("scan-%1").arg(QDate::currentDate().toString(Qt::ISODate)), [this](QIODevice &d, report::Format f) { return report::saveTree(d, *data->tree(), f); });
}
void MainWindow::saveDupes() {
    if (dupes->model()->all().empty()) {
        tabs->setCurrentWidget(dupes);
        QMessageBox::information(this, tr("Save duplicates"), tr("There are none to save. Look for duplicates first."));
        return;
    }
    const std::vector<DupeGroup> g(dupes->model()->all().begin(), dupes->model()->all().end());
    saveTo(tr("Save duplicates"), tr("duplicates"), [&](QIODevice &d, report::Format f) { return report::saveDupes(d, g, f); });
}
void MainWindow::savePerms() {
    if (perms->entries().empty()) {
        tabs->setCurrentWidget(perms);
        QMessageBox::information(this, tr("Save permissions"), tr("There are none to save. Read the permissions first."));
        return;
    }
    saveTo(tr("Save permissions"), tr("permissions"), [this](QIODevice &d, report::Format f) { return report::savePerms(d, perms->entries(), f); });
}
void MainWindow::savePicture() {
    QString n = QFileDialog::getSaveFileName(this, tr("Save the graph"), QDir::homePath() + "/graph.png", tr("Pictures (*.png)"));
    if (n.isEmpty())
        return;
    if (!n.endsWith(".png", Qt::CaseInsensitive))
        n += ".png";
    if (!graph->view()->picture().save(n))
        QMessageBox::warning(this, tr("Save the graph"), tr("%1 couldn't be written.").arg(n));
}

void MainWindow::updateFound(const QString &version) {
    const QStringList notes = updater->notes.trimmed().split('\n');
    if (!updater->canInstall()) {
        if (askWithList(this, tr("Updates"), tr("LinDirStat %1 is out; this is %2. This copy can't update itself.").arg(version, LINDIRSTAT_VERSION), notes, tr("Open the download page"), nullptr, tr("Later")))
            QDesktopServices::openUrl(updater->page);
        return;
    }
    if (!askWithList(this, tr("Updates"), tr("LinDirStat %1 is out; this is %2.").arg(version, LINDIRSTAT_VERSION), notes, tr("Update now"), nullptr, tr("Later")))
        return;
    auto *p = new QProgressDialog(tr("Downloading LinDirStat %1 …").arg(version), tr("Cancel"), 0, 1000, this);
    p->setAttribute(Qt::WA_DeleteOnClose);
    p->setMinimumDuration(0);
    p->setAutoReset(false);
    connect(p, &QProgressDialog::canceled, updater, &Updater::cancel);
    connect(updater, &Updater::progress, p, [p](double x) {
        p->setValue(int(x * 1000));
        if (x >= 1) {
            p->setLabelText(tr("Installing …"));
            p->setRange(0, 0);
        }
    });
    connect(updater, &Updater::failed, p, &QWidget::close);
    connect(updater, &Updater::installed, p, &QWidget::close);
    updater->install();
}

// ---- window

void MainWindow::closeEvent(QCloseEvent *e) {
    if (strip->busy() && QMessageBox::question(this, "LinDirStat", tr("Something is still being changed on the disk. Stop it and quit?")) != QMessageBox::Yes) {
        e->ignore();
        return;
    }
    keepSizes();
    QSettings &s = Settings::get().store();
    s.setValue("window/geometry", saveGeometry());
    saveHeader(tree, "tree");
    saveHeader(types, "types");
    for (ListPane *p : std::initializer_list<ListPane *>{largest, dupes, search, perms, watch})
        p->saveState();
    Settings::get().save();
    if (data->scanning())
        data->stop();
    e->accept();
}
void MainWindow::dragEnterEvent(QDragEnterEvent *e) {
    if (e->mimeData()->hasUrls() && !e->source())
        e->acceptProposedAction();
}
void MainWindow::dropEvent(QDropEvent *e) {
    QStringList folders;
    for (const QUrl &u : e->mimeData()->urls()) {
        const QString p = u.toLocalFile();
        if (QFileInfo(p).isDir())
            folders << p;
        else if (e->mimeData()->urls().size() == 1 && (p.endsWith(".csv") || p.endsWith(".json")))
            return open(p);
    }
    scan(folders);
}
bool MainWindow::eventFilter(QObject *o, QEvent *e) {
    if (o == tree && e->type() == QEvent::KeyPress) {
        const auto *k = static_cast<QKeyEvent *>(e);
        if ((k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) && !k->modifiers()) {
            const QModelIndex i = tree->currentIndex();
            const Node *n = model->node(i);
            if (n && n->dir)
                tree->setExpanded(i.siblingAtColumn(0), !tree->isExpanded(i.siblingAtColumn(0)));
            else if (n)
                openNode(const_cast<Node *>(n));
            return true;
        }
    }
    return QMainWindow::eventFilter(o, e);
}
