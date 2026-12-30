#include "typelist.h"
#include "core/format.h"
#include "lists.h"
#include "settings.h"
#include "theme.h"
#include "treemodel.h"
#include <QColorDialog>
#include <QContextMenuEvent>
#include <QHash>
#include <QHeaderView>
#include <QMenu>
#include <QMimeDatabase>
#include <QPainter>
#include <algorithm>
#include <numeric>

static QString describe(const QString &ext) {
    static QHash<QString, QString> known;
    const auto it = known.constFind(ext);
    if (it != known.constEnd())
        return *it;
    static const QMimeDatabase db;
    const QMimeType t = db.mimeTypeForFile("x" + ext, QMimeDatabase::MatchExtension);
    return *known.insert(ext, ext.isEmpty() ? QObject::tr("no ending") : t.isDefault() ? QString() : t.comment());
}

TypeModel::TypeModel(Session *s, QObject *parent) : QAbstractTableModel(parent), session(s) {
    connect(s, &Session::aboutToReset, this, [this] {
        beginResetModel();
        rows.clear();
        endResetModel();
    });
    connect(s, &Session::colorsChanged, this, &TypeModel::reload);
}
void TypeModel::reload() {
    if (!session->tree())
        return;
    const auto n = session->tree()->extensions().size();
    if (n == rows.size() && n) { // only colours or numbers have changed
        emit layoutAboutToBeChanged();
        arrange();
        emit layoutChanged();
        return;
    }
    beginResetModel();
    rows.resize(n);
    std::iota(rows.begin(), rows.end(), 0);
    arrange();
    endResetModel();
}
void TypeModel::arrange() {
    const auto &x = session->tree()->extensions();
    const Basis b = Settings::get().basis;
    const auto bytes = [&](uint32_t i) { return b == Basis::Disk ? x[i].alloc : x[i].size; };
    std::sort(rows.begin(), rows.end(), [&](uint32_t p, uint32_t q) {
        if (descending)
            std::swap(p, q);
        switch (sortColumn) {
        case Type: return x[p].name < x[q].name;
        case Description: return describe(x[p].name).compare(describe(x[q].name), Qt::CaseInsensitive) < 0;
        case Files: return x[p].files != x[q].files ? x[p].files < x[q].files : x[p].name > x[q].name;
        default: return bytes(p) != bytes(q) ? bytes(p) < bytes(q) : x[p].name > x[q].name;
        }
    });
}
void TypeModel::sort(int column, Qt::SortOrder o) {
    sortColumn = column;
    descending = o == Qt::DescendingOrder;
    if (rows.empty())
        return;
    emit layoutAboutToBeChanged();
    arrange();
    emit layoutChanged();
}
int TypeModel::rowOf(uint32_t ext) const {
    const auto it = std::find(rows.begin(), rows.end(), ext);
    return it == rows.end() ? -1 : int(it - rows.begin());
}
QVariant TypeModel::data(const QModelIndex &i, int role) const {
    if (!i.isValid() || size_t(i.row()) >= rows.size() || rows[size_t(i.row())] >= session->tree()->extensions().size())
        return {};
    const uint32_t id = rows[size_t(i.row())];
    const Extension &e = session->tree()->extensions()[id];
    const Basis b = Settings::get().basis;
    const int64_t bytes = b == Basis::Disk ? e.alloc : e.size;
    switch (role) {
    case Qt::DisplayRole:
        switch (i.column()) {
        case Type: return e.name.isEmpty() ? tr("(none)") : e.name;
        case Description: return describe(e.name);
        case Bytes: return format::size(bytes);
        case Percent: return format::percent(double(bytes) / double(std::max<int64_t>(1, Tree::weight(session->root(), b))));
        case Files: return format::count(e.files);
        }
        return {};
    case Qt::DecorationRole: return i.column() == Type ? QVariant(theme::fileIcon(e.name, false)) : QVariant();
    case Qt::BackgroundRole: return i.column() == Colour ? QVariant(QColor(session->colorOfType(id))) : QVariant();
    case Qt::ToolTipRole: return i.column() == Bytes ? format::bytes(bytes) : describe(e.name);
    case Qt::TextAlignmentRole: return int((i.column() >= Bytes && i.column() <= Files ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    }
    return {};
}
QVariant TypeModel::headerData(int s, Qt::Orientation o, int role) const {
    if (o != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    const QString names[] = {tr("Type"), tr("Colour"), Settings::get().basis == Basis::Disk ? tr("On disk") : tr("Size"), tr("Percent"), tr("Files"), tr("Description")};
    return s < ColumnCount ? names[s] : QVariant();
}

namespace {
class Swatch : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p, const QStyleOptionViewItem &o, const QModelIndex &i) const override {
        const QColor c = i.data(Qt::BackgroundRole).value<QColor>();
        if (o.state & QStyle::State_Selected)
            p->fillRect(o.rect, o.palette.color(QPalette::Highlight));
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(o.rect).adjusted(5, 3, -5, -3);
        QLinearGradient g(r.topLeft(), r.bottomRight());
        g.setColorAt(0, c.lighter(128));
        g.setColorAt(1, c.darker(118));
        p->setPen(Qt::NoPen);
        p->setBrush(g);
        p->drawRoundedRect(r, 3, 3);
        p->restore();
    }
};
} // namespace

TypeList::TypeList(Session *s, QWidget *parent) : QTreeView(parent), session(s), model(new TypeModel(s, this)) {
    setRootIsDecorated(false);
    setUniformRowHeights(true);
    setAllColumnsShowFocus(true);
    setFrameShape(QFrame::NoFrame);
    setModel(model);
    setItemDelegateForColumn(TypeModel::Colour, new Swatch(this));
    setSortingEnabled(true);
    setUpHeader(this, "types", {}, {{0, 92}, {1, 46}, {2, 74}, {3, 62}, {4, 62}, {5, 170}}, TypeModel::Bytes);
    // A chosen type stands out in the graphs; choosing it again, or Esc, shows all types.
    connect(selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        const auto l = selectionModel()->selectedRows();
        session->markType(l.isEmpty() ? ~0u : model->typeAt(l.first().row()));
    });
    connect(this, &QTreeView::doubleClicked, this, [this](const QModelIndex &i) {
        const QString e = session->tree()->extensions()[model->typeAt(i.row())].name;
        emit searchWanted(e.isEmpty() ? QString() : "*" + e);
    });
    connect(s, &Session::selectionChanged, this, [this](QObject *from) {
        // Point at the selected file's type without highlighting it.
        const Node *n = session->current();
        if (from != this && n && n->isFileLike() && !session->scanning() && session->markedType() == ~0u) {
            const int r = model->rowOf(n->ext);
            if (r >= 0)
                scrollTo(model->index(r, 0));
        }
    });
}
void TypeList::contextMenuEvent(QContextMenuEvent *e) {
    const QModelIndex i = indexAt(viewport()->mapFromGlobal(e->globalPos()));
    if (!i.isValid() || !session->tree())
        return;
    const uint32_t id = model->typeAt(i.row());
    const QString ext = session->tree()->extensions()[id].name;
    QMenu m;
    if (!ext.isEmpty())
        connect(m.addAction(theme::icon("search"), tr("List all %1 files").arg(ext)), &QAction::triggered, this, [&] { emit searchWanted("*" + ext); });
    connect(m.addAction(tr("Show all types in the graph")), &QAction::triggered, this, [this] { clearSelection(); });
    connect(m.addAction(tr("Choose its colour…")), &QAction::triggered, this, [&] {
        const QColor c = QColorDialog::getColor(QColor(session->colorOfType(id)), this, tr("Colour for %1").arg(ext));
        if (c.isValid())
            session->setTypeColor(id, c.rgb());
    });
    m.exec(e->globalPos());
}
