#pragma once
#include "core/report.h"
#include "graphs.h"
#include "jobs.h"
#include "lists.h"
#include "session.h"
#include "treemodel.h"
#include "typelist.h"
#include "updater.h"
#include <QActionGroup>
#include <QElapsedTimer>
#include <QMainWindow>
#include <QSplitter>
#include <QTabWidget>
#include <QToolBar>

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow();
    ~MainWindow() override;
    void scan(const QStringList &places, bool admin = false);
    void open(const QString &file);
    void choosePlaces();
    Session *session() { return data; }
    // The parts, for the tests.
    QTreeView *treeView() { return tree; }
    GraphPane *graphPane() { return graph; }
    TypeList *typeList() { return types; }
    QTabWidget *tabWidget() { return tabs; }
    DupePane *dupePane() { return dupes; }
    SearchPane *searchPane() { return search; }
    PermPane *permPane() { return perms; }
    WatchPane *watchPane() { return watch; }
    JobStrip *jobs() { return strip; }
    void eraseItems(const std::vector<Node *> &nodes, bool contentOnly, bool asked = false);
    void trashItems(const std::vector<Node *> &nodes, bool asked = false);
    void setGraph(GraphKind k);
    void setArrangement(Arrangement a);
    void themeChanged() { applySettings(); }

private:
    void makeActions();
    void makeMenus();
    void makeToolbar();
    void arrange();
    void keepSizes();
    void applySettings();
    void updateActions();
    void updateStatus();
    void itemMenu(const QPoint &at);
    void fillCleanups(QMenu *m);
    void reveal(Node *n);
    void openNode(Node *n);
    void openSettings(int page = 0);
    std::vector<Node *> chosen() const; // selected items that exist on the disk, none inside another
    void finished(bool complete);

    void moveItems();
    void emptyFolders();
    void datesFromContent();
    void punchZeros();
    void compress();
    void linkCopies(const std::vector<std::vector<Node *>> &groups, bool share);
    void emptyTrash();
    void runCleanup(const Cleanup &c);
    void systemTools(QMenu *m);
    void saveScan();
    void saveDupes();
    void savePerms();
    void savePicture();
    bool saveTo(const QString &title, const QString &name, const std::function<bool(QIODevice &, report::Format)> &write);
    void report(const QString &done, const fsops::Result &r);
    void updateFound(const QString &version);

    void closeEvent(QCloseEvent *e) override;
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dropEvent(QDropEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;

    struct Actions {
        QAction *choose, *openFile, *saveScan, *saveDupes, *savePerms, *savePicture, *window, *admin, *refresh, *refreshAll, *pause, *stop, *quit;
        QAction *copy, *find, *properties, *showInTree;
        QAction *open, *openWith, *files, *terminal, *trash, *erase, *empty, *move, *noEmpty, *dates, *zeros, *compress, *emptyTrash;
        QAction *zoomIn, *zoomOut, *zoomAll, *parent, *types, *graph, *toolbar, *status, *free, *unknown, *disk, *apparent, *ofAll, *settings;
        QAction *about, *update, *commandLine;
        QActionGroup *kinds, *arrangements;
    } a;

    Session *data;
    QWidget *center;
    QTabWidget *tabs;
    QTreeView *tree;
    TreeModel *model;
    LargestPane *largest;
    DupePane *dupes;
    SearchPane *search;
    PermPane *perms;
    WatchPane *watch;
    CostPane *costs;
    TypeList *types;
    GraphPane *graph;
    QSplitter *outer = nullptr, *innerSplit = nullptr;
    QToolBar *bar;
    JobStrip *strip;
    QLabel *where, *amount, *memory;
    Updater *updater;
    QTimer syncTimer;
    QElapsedTimer lastSync;
    bool selecting = false;
    Arrangement laidOut = Arrangement::GraphBelow;
};
