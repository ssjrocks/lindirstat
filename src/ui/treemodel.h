// The folder tree for a QTreeView. The scan adds to the tree at any time; the model shows a folder's children as of
// the last sync(), so the view and the model always agree about the rows.
#pragma once
#include "session.h"
#include <QAbstractItemModel>
#include <QStyledItemDelegate>
#include <unordered_map>

class TreeModel : public QAbstractItemModel {
    Q_OBJECT
public:
    enum Column { Name, Share, Percent, Disk, Size, Items, Files, Folders, Changed, Mode, Owner, GroupName, Links, Inode, ColumnCount };
    enum Role { NodeRole = Qt::UserRole, ShareRole, LevelRole, BusyRole };

    explicit TreeModel(Session *session, QObject *parent = nullptr);
    Node *node(const QModelIndex &i) const { return i.isValid() ? static_cast<Node *>(i.internalPointer()) : nullptr; }
    // Makes the rows leading to a node available. Invalid if it isn't in the tree.
    QModelIndex indexOf(Node *n);
    void sync(); // shows what has changed since the last time

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override;
    QModelIndex parent(const QModelIndex &i) const override;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex & = {}) const override { return ColumnCount; }
    bool hasChildren(const QModelIndex &parent = {}) const override;
    bool canFetchMore(const QModelIndex &parent) const override;
    void fetchMore(const QModelIndex &parent) override;
    QVariant data(const QModelIndex &i, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;
    void sort(int column, Qt::SortOrder order) override;
    Qt::ItemFlags flags(const QModelIndex &i) const override;
    QMimeData *mimeData(const QModelIndexList &l) const override;
    QStringList mimeTypes() const override { return {"text/uri-list"}; }

    static QString nameOf(const Node *n);
    static QString text(const Node *n, int column);
    static QVariant iconOf(const Node *n);
    static QString stateOf(const Node *n);
    static double share(const Node *n, const Node *whole);

private:
    bool before(const Node *a, const Node *b) const;
    void order(std::vector<Node *> &rows);
    void clearRows();
    void forget(Node *n);

    Session *session;
    std::unordered_map<Node *, std::vector<Node *>> shown; // rows of the folders the view has opened
    int sortColumn = Disk;
    bool descending = true;
};

// Draws the share bars, with a light passing over the bars of folders that are still being read.
class ShareDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p, const QStyleOptionViewItem &o, const QModelIndex &i) const override;
};
