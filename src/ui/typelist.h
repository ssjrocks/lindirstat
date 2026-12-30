// The file types by the room they take, with their colours in the graphs.
#pragma once
#include "session.h"
#include <QAbstractTableModel>
#include <QTreeView>

class TypeModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Type, Colour, Bytes, Percent, Files, Description, ColumnCount };
    TypeModel(Session *session, QObject *parent);
    void reload();
    uint32_t typeAt(int row) const { return rows[size_t(row)]; }
    int rowOf(uint32_t ext) const;
    int rowCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : int(rows.size()); }
    int columnCount(const QModelIndex & = {}) const override { return ColumnCount; }
    QVariant data(const QModelIndex &i, int role) const override;
    QVariant headerData(int s, Qt::Orientation o, int role) const override;
    void sort(int column, Qt::SortOrder order) override;

private:
    void arrange();
    Session *session;
    std::vector<uint32_t> rows;
    int sortColumn = Bytes;
    bool descending = true;
};

class TypeList : public QTreeView {
    Q_OBJECT
public:
    TypeList(Session *session, QWidget *parent);

signals:
    void searchWanted(const QString &pattern);

protected:
    void contextMenuEvent(QContextMenuEvent *e) override;

private:
    Session *session;
    TypeModel *model;
};
