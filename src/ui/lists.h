// The tabs beside the folder tree: largest files, duplicates, search, permissions, changes and costs.
#pragma once
#include "core/dupes.h"
#include "core/perms.h"
#include "core/watch.h"
#include "session.h"
#include <QAbstractItemModel>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QToolButton>
#include <QTreeView>
#include <deque>

// Column widths, order and visibility: remembered under `key`, chosen by right-clicking the header.
void setUpHeader(QTreeView *v, const QString &key, const QList<int> &hidden, const QList<std::pair<int, int>> &widths, int sortBy, Qt::SortOrder order = Qt::DescendingOrder);
void saveHeader(QTreeView *view, const QString &key);

// A flat list of tree items.
class NodeList : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Folder, Disk, Size, Changed, Owner, Mode, ColumnCount };
    explicit NodeList(Session *session, QObject *parent);
    void set(std::vector<Node *> nodes);
    void append(const std::vector<Node *> &nodes);
    const std::vector<Node *> &nodes() const { return rows; }
    void dropGone();

    int rowCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : int(rows.size()); }
    int columnCount(const QModelIndex & = {}) const override { return ColumnCount; }
    QVariant data(const QModelIndex &i, int role) const override;
    QVariant headerData(int s, Qt::Orientation o, int role) const override;
    void sort(int column, Qt::SortOrder order) override;

private:
    void arrange();
    Session *session;
    std::vector<Node *> rows;
    int sortColumn = Disk;
    bool descending = true;
};

// What the tabs have in common: a view whose selection is shared with the graphs.
// Work over the whole tree waits until somebody looks: with millions of files, hidden lists would only hold up the window.
class WhenSeen {
protected:
    bool later(const QWidget *w) { return stale = !w->isVisible(); }
    bool wasPutOff() { return std::exchange(stale, false); }

private:
    bool stale = false;
};

class ListPane : public QWidget, protected WhenSeen {
    Q_OBJECT
public:
    ListPane(Session *session, const QString &key, QWidget *parent);
    virtual void restart() {} // there is another scan, or this one has ended
    virtual void settingsChanged() {}
    QTreeView *view() const { return table; }
    void saveState() { saveHeader(table, key); }

signals:
    void menuWanted(const QPoint &global);
    void openWanted(Node *n);
    void reveal(Node *n); // show it in the folder tree

protected:
    void ready(QAbstractItemModel *m, const QList<int> &hidden, const QList<std::pair<int, int>> &widths, int sortBy, Qt::SortOrder order = Qt::DescendingOrder); // once the model exists
    void changeEvent(QEvent *e) override;
    void showEvent(QShowEvent *) override {
        if (wasPutOff())
            restart();
    }
    Session *session;
    QTreeView *table;
    QString key;
};

class LargestPane : public ListPane {
    Q_OBJECT
public:
    LargestPane(Session *session, QWidget *parent);
    void restart() override;
    void settingsChanged() override { restart(); }

private:
    NodeList *model;
    QLabel *info;
};

class SearchPane : public ListPane {
    Q_OBJECT
public:
    SearchPane(Session *session, QWidget *parent);
    void focusInput();
    void searchFor(const QString &pattern); // e.g. "*.iso"
    void restart() override;
    void find();

signals:
    void found(int count);

private:
    NodeList *model;
    QLineEdit *text, *least, *most;
    QComboBox *mode, *kind, *owner;
    QCheckBox *sensitive;
    QLabel *info;
    bool searched = false;
};

class DupeModel : public QAbstractItemModel {
    Q_OBJECT
public:
    enum Column { Name, Folder, Copies, Size, Wasted, Changed, HashText, ColumnCount };
    using QAbstractItemModel::QAbstractItemModel;
    void clear();
    void add(std::vector<DupeGroup> more);
    void dropGone();
    const std::deque<DupeGroup> &all() const { return groups; }
    int64_t wasted() const;
    Node *node(const QModelIndex &i) const;
    const DupeGroup *group(const QModelIndex &i) const;

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override;
    QModelIndex parent(const QModelIndex &i) const override;
    int rowCount(const QModelIndex &p = {}) const override;
    int columnCount(const QModelIndex & = {}) const override { return ColumnCount; }
    QVariant data(const QModelIndex &i, int role) const override;
    QVariant headerData(int s, Qt::Orientation o, int role) const override;
    void sort(int column, Qt::SortOrder order) override;

private:
    void arrange();
    std::deque<DupeGroup> groups;
    int sortColumn = Wasted;
    bool descending = true;
};

class DupePane : public ListPane {
    Q_OBJECT
public:
    DupePane(Session *session, QWidget *parent);
    void restart() override;
    void start();
    void stop();
    bool running() const { return finder != nullptr; }
    DupeModel *model() const { return dupes; }

signals:
    void linkWanted(const std::vector<std::vector<Node *>> &groups, bool share);
    void saveWanted();

private:
    void tick();
    std::vector<const DupeGroup *> chosenGroups() const;
    DupeModel *dupes;
    std::unique_ptr<DupeFinder> finder;
    QTimer timer;
    QPushButton *go;
    QToolButton *extras, *link, *share;
    QProgressBar *bar;
    QLabel *info;
};

class PermModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Folder, Mode, Octal, Owner, Group, Acl, Notes, ColumnCount };
    using QAbstractTableModel::QAbstractTableModel;
    std::vector<PermEntry> rows;
    void clear();
    void add(std::vector<PermEntry> more);
    void dropGone();
    int rowCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : int(rows.size()); }
    int columnCount(const QModelIndex & = {}) const override { return ColumnCount; }
    QVariant data(const QModelIndex &i, int role) const override;
    QVariant headerData(int s, Qt::Orientation o, int role) const override;
    void sort(int column, Qt::SortOrder order) override;
};

class PermPane : public ListPane {
    Q_OBJECT
public:
    PermPane(Session *session, QWidget *parent);
    void restart() override;
    void settingsChanged() override;
    void start();
    bool running() const { return reader != nullptr; }
    const std::vector<PermEntry> &entries() const { return model->rows; }

signals:
    void saveWanted();

private:
    void tick();
    PermModel *model;
    std::unique_ptr<PermReader> reader;
    QTimer timer;
    QPushButton *go;
    QCheckBox *files, *different;
    QLabel *info;
};

class ChangeModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Time, What, Name, Folder, Size, ColumnCount };
    using QAbstractTableModel::QAbstractTableModel;
    std::deque<Change> rows;
    void clear();
    void add(const std::vector<Change> &more);
    int rowCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : int(rows.size()); }
    int columnCount(const QModelIndex & = {}) const override { return ColumnCount; }
    QVariant data(const QModelIndex &i, int role) const override;
    QVariant headerData(int s, Qt::Orientation o, int role) const override;
    static constexpr size_t Most = 100000;
};

class WatchPane : public ListPane {
    Q_OBJECT
public:
    WatchPane(Session *session, QWidget *parent);
    void restart() override;
    void toggle();

private:
    void collect();
    void showState();
    ChangeModel *model;
    Watcher watcher;
    std::vector<Change> kept; // everything received, before the filter
    QPushButton *go;
    QCheckBox *follow;
    QLineEdit *filter;
    QLabel *info;
};

class CostPane : public QWidget, private WhenSeen {
    Q_OBJECT
public:
    CostPane(Session *session, QWidget *parent);
    void restart();
    void settingsChanged();

private:
    void showEvent(QShowEvent *) override {
        if (wasPutOff())
            restart();
    }
    void fill();
    void sum();
    struct Age {
        const char *name;
        int days; // up to
    };
    static const std::vector<Age> &ages();
    Session *session;
    QTableWidget *prices, *plan;
    QLabel *result;
    QLineEdit *currency;
    std::vector<int64_t> bytes;
    std::vector<uint64_t> files;
    std::vector<int> tierOf;
    bool filling = false;
};
